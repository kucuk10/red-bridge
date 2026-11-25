#include "redbridge/ir_signal.hpp"

#include <algorithm>
#include <cstdlib>

namespace rb {
namespace {

/// IR receiver modules stretch marks and shorten spaces by up to ~150 µs, so
/// a fixed slack is needed on top of the percentage for short pulses.
constexpr unsigned kMinSlackUs = 200;

[[nodiscard]] bool near(std::uint16_t measured, std::uint16_t expected, unsigned percent = 30)
{
    const unsigned slack = std::max(kMinSlackUs, expected * percent / 100U);
    return static_cast<unsigned>(std::abs(int{measured} - int{expected})) <= slack;
}

} // namespace

IrSignal IrSignal::nec(std::uint32_t code)
{
    IrSignal s;
    s.protocol = IrProtocol::Nec;
    s.code = code;
    return s;
}

IrSignal IrSignal::fromRaw(Timings timings, std::uint32_t carrierHz)
{
    IrSignal s;
    s.protocol = IrProtocol::Raw;
    s.carrierHz = carrierHz;
    s.raw = std::move(timings);
    return s;
}

Timings IrSignal::timings() const
{
    return protocol == IrProtocol::Nec ? nec::encode(code) : raw;
}

IrSignal classify(std::span<const std::uint16_t> frame)
{
    if (const auto code = nec::decode(frame)) {
        return IrSignal::nec(*code);
    }
    return IrSignal::fromRaw(Timings(frame.begin(), frame.end()));
}

bool equivalent(std::span<const std::uint16_t> a, std::span<const std::uint16_t> b, unsigned tolerancePercent)
{
    if (a.size() != b.size() || a.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const unsigned ref = std::max(a[i], b[i]);
        const unsigned slack = std::max(120U, ref * tolerancePercent / 100U);
        if (static_cast<unsigned>(std::abs(int{a[i]} - int{b[i]})) > slack) {
            return false;
        }
    }
    return true;
}

namespace nec {

Timings encode(std::uint32_t code)
{
    Timings t;
    t.reserve(kFrameLength);
    t.push_back(kLeaderMarkUs);
    t.push_back(kLeaderSpaceUs);
    for (int byte = 3; byte >= 0; --byte) {
        const auto value = static_cast<std::uint8_t>(code >> (byte * 8));
        for (int bit = 0; bit < 8; ++bit) { // LSB first on the wire
            t.push_back(kBitMarkUs);
            t.push_back(((value >> bit) & 1U) != 0 ? kOneSpaceUs : kZeroSpaceUs);
        }
    }
    t.push_back(kBitMarkUs);
    return t;
}

std::optional<std::uint32_t> decode(std::span<const std::uint16_t> frame)
{
    // Allow one trailing idle space. Anything longer is a different protocol that happens to
    // share NEC's leader (many AC remotes do) and must stay raw so no bits are lost.
    if (frame.size() != kFrameLength && frame.size() != kFrameLength + 1) {
        return std::nullopt;
    }
    if (!near(frame[0], kLeaderMarkUs, 15) || !near(frame[1], kLeaderSpaceUs, 15)) {
        return std::nullopt;
    }
    constexpr std::uint16_t kBitThresholdUs = (kZeroSpaceUs + kOneSpaceUs) / 2;
    std::uint32_t code = 0;
    for (std::size_t i = 0; i < 32; ++i) {
        const std::uint16_t mark = frame[2 + 2 * i];
        const std::uint16_t space = frame[3 + 2 * i];
        if (!near(mark, kBitMarkUs) || space > kOneSpaceUs + 600) {
            return std::nullopt;
        }
        if (space > kBitThresholdUs) {
            const std::size_t byte = i / 8;
            const std::size_t bit = i % 8;
            code |= 1U << ((3 - byte) * 8 + bit);
        }
    }
    if (!near(frame[kFrameLength - 1], kBitMarkUs)) {
        return std::nullopt;
    }
    return code;
}

bool isRepeat(std::span<const std::uint16_t> frame)
{
    return frame.size() >= 3 && near(frame[0], kLeaderMarkUs, 15) && near(frame[1], kRepeatSpaceUs, 20) &&
           near(frame[2], kBitMarkUs);
}

} // namespace nec
} // namespace rb
