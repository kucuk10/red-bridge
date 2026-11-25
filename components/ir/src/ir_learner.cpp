#include "ir/ir_learner.hpp"

#include "esp_log.h"
#include "esp_timer.h"

namespace rb::ir {
namespace {

constexpr const char* kTag = "ir_learn";
/// Frames shorter than this are noise (sunlight, fluorescent lamps), not a remote.
constexpr std::size_t kMinFrameLength = 7;
/// How long to keep listening for repeats after the first frame.
constexpr std::int64_t kRepeatWindowUs = 400'000;
constexpr std::uint8_t kMaxFrames = 5;

bool isNoise(const Timings& frame)
{
    return frame.size() < kMinFrameLength;
}

} // namespace

Result<Capture> IrLearner::learn(std::uint32_t timeoutMs)
{
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        return fail(ErrorCode::Busy, "another scan is in progress");
    }

    receiver_.reset();
    const std::int64_t deadline = esp_timer_get_time() + std::int64_t{timeoutMs} * 1000;

    Timings first;
    while (first.empty()) {
        const std::int64_t left = deadline - esp_timer_get_time();
        if (left <= 0) {
            receiver_.reset();
            return fail(ErrorCode::Timeout, "no IR signal received");
        }
        auto frame = receiver_.receive(pdMS_TO_TICKS(left / 1000) + 1);
        if (!frame) {
            receiver_.reset();
            return std::unexpected(frame.error());
        }
        if (!isNoise(*frame) && !nec::isRepeat(*frame)) {
            first = std::move(*frame);
        }
    }

    Capture capture{.signal = classify(first), .frame = first, .framesSeen = 1, .framesMatching = 1};
    const bool isNec = capture.signal.protocol == IrProtocol::Nec;
    const std::int64_t windowEnd = esp_timer_get_time() + kRepeatWindowUs;
    while (capture.framesSeen < kMaxFrames) {
        const std::int64_t left = windowEnd - esp_timer_get_time();
        if (left <= 0) {
            break;
        }
        auto frame = receiver_.receive(pdMS_TO_TICKS(left / 1000) + 1);
        if (!frame) {
            break; // Timeout: the button was released.
        }
        if (isNoise(*frame)) {
            continue;
        }
        ++capture.framesSeen;
        // NEC remotes send short repeat frames while held; those confirm the press.
        if (equivalent(first, *frame) || (isNec && nec::isRepeat(*frame))) {
            ++capture.framesMatching;
        }
    }
    receiver_.reset();

    ESP_LOGI(kTag, "captured %s frame, %u timings, %u/%u frames match",
             isNec ? "NEC" : "raw", static_cast<unsigned>(first.size()), capture.framesMatching, capture.framesSeen);
    return capture;
}

} // namespace rb::ir
