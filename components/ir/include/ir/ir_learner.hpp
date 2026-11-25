#pragma once

#include <cstdint>
#include <mutex>

#include "ir/ir_receiver.hpp"
#include "redbridge/error.hpp"
#include "redbridge/ir_signal.hpp"

namespace rb::ir {

struct Capture {
    IrSignal signal;
    Timings frame;              ///< The first frame as received, for the waveform preview.
    std::uint8_t framesSeen = 0;     ///< Frames received while the button was held.
    std::uint8_t framesMatching = 0; ///< How many of those agree with the first one.
};

/// Records one button press: waits for a frame, then listens briefly for the repeats
/// remotes send while a button is held, to judge how clean the capture is.
/// Thread-safe; one learn runs at a time and a second caller gets ErrorCode::Busy.
class IrLearner {
public:
    explicit IrLearner(IrReceiver& receiver) : receiver_(receiver) {}

    [[nodiscard]] Result<Capture> learn(std::uint32_t timeoutMs);

private:
    IrReceiver& receiver_;
    std::mutex mutex_;
};

} // namespace rb::ir
