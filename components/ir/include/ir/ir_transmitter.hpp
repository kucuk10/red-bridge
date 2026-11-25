#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "redbridge/error.hpp"
#include "redbridge/ir_signal.hpp"

namespace rb::ir {

/// Sends IR frames on an LED through the RMT peripheral, modulated onto a carrier.
/// Not thread-safe: own it from a single task (see IrExecutor).
class IrTransmitter {
public:
    struct Config {
        gpio_num_t gpio = GPIO_NUM_NC;
        /// RMT memory in symbols. On the original ESP32 each block is 64 symbols and
        /// transmit refills it on the fly, so 2 blocks are plenty even for long AC frames.
        std::size_t memBlockSymbols = 128;
        float dutyCycle = 0.33F;
    };

    [[nodiscard]] static Result<std::unique_ptr<IrTransmitter>> create(const Config& config);
    ~IrTransmitter();

    IrTransmitter(const IrTransmitter&) = delete;
    IrTransmitter& operator=(const IrTransmitter&) = delete;

    /// Sends `signal` `frames` times, `frameGapMs` apart, and blocks until the last frame is out.
    [[nodiscard]] Result<void> send(const IrSignal& signal, std::uint8_t frames = 1, std::uint32_t frameGapMs = 40);

private:
    IrTransmitter(rmt_channel_handle_t channel, rmt_encoder_handle_t encoder, float dutyCycle);
    [[nodiscard]] Result<void> applyCarrier(std::uint32_t hz);

    rmt_channel_handle_t channel_;
    rmt_encoder_handle_t encoder_;
    float dutyCycle_;
    std::uint32_t carrierHz_ = 0;
    std::vector<rmt_symbol_word_t> symbols_;
};

} // namespace rb::ir
