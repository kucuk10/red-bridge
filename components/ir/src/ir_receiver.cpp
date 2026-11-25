#include "ir/ir_receiver.hpp"

#include <format>

#include "esp_attr.h"
#include "esp_log.h"

namespace rb::ir {
namespace {

constexpr const char* kTag = "ir_rx";
constexpr std::uint32_t kResolutionHz = 1'000'000; // 1 tick = 1 µs

Error espError(esp_err_t err, std::string_view what)
{
    return Error{ErrorCode::Io, std::format("{}: {}", what, esp_err_to_name(err))};
}

} // namespace

Result<std::unique_ptr<IrReceiver>> IrReceiver::create(const Config& config)
{
    if (config.idleThresholdUs > 32'000) {
        return fail(ErrorCode::InvalidArgument, "idle threshold must be at most 32 ms");
    }

    rmt_rx_channel_config_t channelConfig{};
    channelConfig.gpio_num = config.gpio;
    channelConfig.clk_src = RMT_CLK_SRC_DEFAULT;
    channelConfig.resolution_hz = kResolutionHz;
    channelConfig.mem_block_symbols = config.memBlockSymbols;

    rmt_channel_handle_t channel = nullptr;
    if (const esp_err_t err = rmt_new_rx_channel(&channelConfig, &channel); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_new_rx_channel"));
    }

    QueueHandle_t events = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    if (events == nullptr) {
        rmt_del_channel(channel);
        return fail(ErrorCode::Io, "out of memory for RX queue");
    }

    std::unique_ptr<IrReceiver> rx(new IrReceiver(channel, events, config));
    rmt_rx_event_callbacks_t callbacks{};
    callbacks.on_recv_done = &IrReceiver::onReceiveDone;
    if (const esp_err_t err = rmt_rx_register_event_callbacks(channel, &callbacks, rx.get()); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_rx_register_event_callbacks"));
    }
    if (const esp_err_t err = rmt_enable(channel); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_enable"));
    }
    ESP_LOGI(kTag, "IR receiver on GPIO %d", config.gpio);
    return rx;
}

IrReceiver::IrReceiver(rmt_channel_handle_t channel, QueueHandle_t events, const Config& config)
    : channel_(channel), events_(events), config_(config), buffer_(config.memBlockSymbols)
{
}

IrReceiver::~IrReceiver()
{
    rmt_disable(channel_);
    rmt_del_channel(channel_);
    vQueueDelete(events_);
}

bool IRAM_ATTR IrReceiver::onReceiveDone(rmt_channel_handle_t, const rmt_rx_done_event_data_t* event, void* ctx)
{
    auto* self = static_cast<IrReceiver*>(ctx);
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(self->events_, event, &woken);
    return woken == pdTRUE;
}

void IrReceiver::reset()
{
    if (armed_) {
        // Disabling aborts the pending reception; re-enable so the next receive() can arm.
        rmt_disable(channel_);
        rmt_enable(channel_);
        armed_ = false;
    }
    xQueueReset(events_);
}

Result<Timings> IrReceiver::receive(TickType_t timeout)
{
    if (!armed_) {
        rmt_receive_config_t receiveConfig{};
        receiveConfig.signal_range_min_ns = config_.glitchFilterNs;
        receiveConfig.signal_range_max_ns = config_.idleThresholdUs * 1000U;
        if (const esp_err_t err = rmt_receive(channel_, buffer_.data(), buffer_.size() * sizeof(rmt_symbol_word_t),
                                              &receiveConfig);
            err != ESP_OK) {
            return std::unexpected(espError(err, "rmt_receive"));
        }
        armed_ = true;
    }

    rmt_rx_done_event_data_t event{};
    if (xQueueReceive(events_, &event, timeout) != pdTRUE) {
        return fail(ErrorCode::Timeout, "no IR signal received");
    }
    armed_ = false;
    return toTimings(event.received_symbols, event.num_symbols);
}

Timings IrReceiver::toTimings(const rmt_symbol_word_t* symbols, std::size_t count) const
{
    // Flatten symbols to level runs, merging neighbours with the same level and dropping
    // the zero-length terminator. The frame then starts at the first mark.
    const std::uint32_t markLevel = config_.activeLow ? 0 : 1;
    Timings out;
    out.reserve(count * 2);
    std::uint32_t lastLevel = 2; // none yet
    const auto add = [&](std::uint32_t level, std::uint32_t duration) {
        if (duration == 0) {
            return;
        }
        if (out.empty() && level != markLevel) {
            return; // leading idle
        }
        if (level == lastLevel && !out.empty()) {
            out.back() = static_cast<std::uint16_t>(std::min<std::uint32_t>(out.back() + duration, 0xFFFF));
        } else {
            out.push_back(static_cast<std::uint16_t>(duration));
            lastLevel = level;
        }
    };
    for (std::size_t i = 0; i < count; ++i) {
        add(symbols[i].level0, symbols[i].duration0);
        add(symbols[i].level1, symbols[i].duration1);
    }
    // A trailing space is the idle gap, not part of the frame.
    if (!out.empty() && out.size() % 2 == 0) {
        out.pop_back();
    }
    return out;
}

} // namespace rb::ir
