#include "ir/ir_transmitter.hpp"

#include <format>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace rb::ir {
namespace {

constexpr const char* kTag = "ir_tx";
constexpr std::uint32_t kResolutionHz = 1'000'000; // 1 tick = 1 µs
constexpr std::uint16_t kMaxTicks = 0x7FFF;         // 15-bit duration field
constexpr int kSendTimeoutMs = 1000;

Error espError(esp_err_t err, std::string_view what)
{
    return Error{ErrorCode::Io, std::format("{}: {}", what, esp_err_to_name(err))};
}

/// Packs alternating mark/space durations into RMT symbols, splitting anything longer than
/// the 15-bit field. A zero duration would end the transmission early, so an odd tail is
/// padded with a short space.
void encodeSymbols(const Timings& timings, std::vector<rmt_symbol_word_t>& out)
{
    out.clear();
    bool pending = false;
    rmt_symbol_word_t current{};
    const auto push = [&](std::uint32_t level, std::uint16_t ticks) {
        if (!pending) {
            current.level0 = level;
            current.duration0 = ticks;
            pending = true;
        } else {
            current.level1 = level;
            current.duration1 = ticks;
            out.push_back(current);
            pending = false;
        }
    };
    for (std::size_t i = 0; i < timings.size(); ++i) {
        const std::uint32_t level = i % 2 == 0 ? 1 : 0; // marks carry the carrier
        std::uint32_t remaining = timings[i];
        while (remaining > 0) {
            const auto chunk = static_cast<std::uint16_t>(std::min<std::uint32_t>(remaining, kMaxTicks));
            push(level, chunk);
            remaining -= chunk;
        }
    }
    if (pending) {
        push(0, 100);
    }
}

} // namespace

Result<std::unique_ptr<IrTransmitter>> IrTransmitter::create(const Config& config)
{
    rmt_tx_channel_config_t channelConfig{};
    channelConfig.gpio_num = config.gpio;
    channelConfig.clk_src = RMT_CLK_SRC_DEFAULT;
    channelConfig.resolution_hz = kResolutionHz;
    channelConfig.mem_block_symbols = config.memBlockSymbols;
    channelConfig.trans_queue_depth = 4;

    rmt_channel_handle_t channel = nullptr;
    if (const esp_err_t err = rmt_new_tx_channel(&channelConfig, &channel); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_new_tx_channel"));
    }

    rmt_copy_encoder_config_t encoderConfig{};
    rmt_encoder_handle_t encoder = nullptr;
    if (const esp_err_t err = rmt_new_copy_encoder(&encoderConfig, &encoder); err != ESP_OK) {
        rmt_del_channel(channel);
        return std::unexpected(espError(err, "rmt_new_copy_encoder"));
    }

    std::unique_ptr<IrTransmitter> tx(new IrTransmitter(channel, encoder, config.dutyCycle));
    if (auto r = tx->applyCarrier(kDefaultCarrierHz); !r) {
        return std::unexpected(r.error());
    }
    if (const esp_err_t err = rmt_enable(channel); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_enable"));
    }
    ESP_LOGI(kTag, "IR emitter on GPIO %d", config.gpio);
    return tx;
}

IrTransmitter::IrTransmitter(rmt_channel_handle_t channel, rmt_encoder_handle_t encoder, float dutyCycle)
    : channel_(channel), encoder_(encoder), dutyCycle_(dutyCycle)
{
}

IrTransmitter::~IrTransmitter()
{
    rmt_disable(channel_);
    rmt_del_encoder(encoder_);
    rmt_del_channel(channel_);
}

Result<void> IrTransmitter::applyCarrier(std::uint32_t hz)
{
    if (hz == carrierHz_) {
        return {};
    }
    rmt_carrier_config_t carrier{};
    carrier.frequency_hz = hz;
    carrier.duty_cycle = dutyCycle_;
    if (const esp_err_t err = rmt_apply_carrier(channel_, &carrier); err != ESP_OK) {
        return std::unexpected(espError(err, "rmt_apply_carrier"));
    }
    carrierHz_ = hz;
    return {};
}

Result<void> IrTransmitter::send(const IrSignal& signal, std::uint8_t frames, std::uint32_t frameGapMs)
{
    if (auto r = applyCarrier(signal.carrierHz); !r) {
        return r;
    }
    encodeSymbols(signal.timings(), symbols_);
    if (symbols_.empty()) {
        return fail(ErrorCode::InvalidArgument, "signal has no timings");
    }

    rmt_transmit_config_t transmitConfig{};
    transmitConfig.loop_count = 0;
    for (std::uint8_t i = 0; i < frames; ++i) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(frameGapMs));
        }
        if (const esp_err_t err = rmt_transmit(channel_, encoder_, symbols_.data(),
                                               symbols_.size() * sizeof(rmt_symbol_word_t), &transmitConfig);
            err != ESP_OK) {
            return std::unexpected(espError(err, "rmt_transmit"));
        }
        // Wait per frame: symbols_ must stay untouched until the encoder has copied it out.
        if (const esp_err_t err = rmt_tx_wait_all_done(channel_, kSendTimeoutMs); err != ESP_OK) {
            return std::unexpected(espError(err, "rmt_tx_wait_all_done"));
        }
    }
    return {};
}

} // namespace rb::ir
