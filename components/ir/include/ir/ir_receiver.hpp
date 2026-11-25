#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "redbridge/error.hpp"
#include "redbridge/ir_signal.hpp"

namespace rb::ir {

/// Captures IR frames from a demodulating receiver module (TSOP38238 or similar) via RMT.
/// Not thread-safe: use from one task at a time (IrLearner serialises access).
class IrReceiver {
public:
    struct Config {
        gpio_num_t gpio = GPIO_NUM_NC;
        /// The original ESP32 cannot refill RX memory during a frame, so this caps the
        /// longest frame. 384 symbols (6 of the 8 blocks) fits AC remotes of ~190 bits.
        std::size_t memBlockSymbols = 384;
        /// A silence longer than this ends the frame. Must stay below 32.7 ms at 1 MHz.
        std::uint32_t idleThresholdUs = 30'000;
        /// Pulses shorter than this are treated as noise. The ESP32 filter caps out near 3 µs.
        std::uint32_t glitchFilterNs = 1'250;
        /// Receiver modules pull the line low while they see a carrier.
        bool activeLow = true;
    };

    [[nodiscard]] static Result<std::unique_ptr<IrReceiver>> create(const Config& config);
    ~IrReceiver();

    IrReceiver(const IrReceiver&) = delete;
    IrReceiver& operator=(const IrReceiver&) = delete;

    /// Waits for the next frame. Returns ErrorCode::Timeout if none arrives in time.
    [[nodiscard]] Result<Timings> receive(TickType_t timeout);

    /// Cancels any pending reception and drops frames that arrived before this call.
    void reset();

private:
    IrReceiver(rmt_channel_handle_t channel, QueueHandle_t events, const Config& config);
    static bool onReceiveDone(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t* event, void* ctx);
    [[nodiscard]] Timings toTimings(const rmt_symbol_word_t* symbols, std::size_t count) const;

    rmt_channel_handle_t channel_;
    QueueHandle_t events_;
    Config config_;
    std::vector<rmt_symbol_word_t> buffer_;
    bool armed_ = false;
};

} // namespace rb::ir
