#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace rb {

/// IR frame as alternating mark/space durations in microseconds, starting with a mark.
/// A captured frame normally ends with a mark: the trailing space is the idle gap.
using Timings = std::vector<std::uint16_t>;

enum class IrProtocol : std::uint8_t {
    Raw, ///< Replayed exactly as captured.
    Nec, ///< Stored as a 32-bit code and re-encoded on send, which gives clean timing.
};

inline constexpr std::uint32_t kDefaultCarrierHz = 38'000;

struct IrSignal {
    IrProtocol protocol = IrProtocol::Raw;
    std::uint32_t carrierHz = kDefaultCarrierHz;
    /// NEC only. Bytes in transmit order, first byte in bits 31..24: address, ~address, command, ~command.
    std::uint32_t code = 0;
    /// Raw only.
    Timings raw;

    [[nodiscard]] static IrSignal nec(std::uint32_t code);
    [[nodiscard]] static IrSignal fromRaw(Timings timings, std::uint32_t carrierHz = kDefaultCarrierHz);

    /// Timings to transmit for one frame.
    [[nodiscard]] Timings timings() const;

    bool operator==(const IrSignal&) const = default;
};

/// Decodes a captured frame as NEC when it fits, and keeps it raw otherwise.
[[nodiscard]] IrSignal classify(std::span<const std::uint16_t> frame);

/// True when both frames have the same shape and every duration matches within
/// `tolerancePercent` (or 120 µs, whichever is larger). Used to confirm repeated captures.
[[nodiscard]] bool equivalent(std::span<const std::uint16_t> a, std::span<const std::uint16_t> b,
                              unsigned tolerancePercent = 25);

namespace nec {

inline constexpr std::uint16_t kLeaderMarkUs = 9000;
inline constexpr std::uint16_t kLeaderSpaceUs = 4500;
inline constexpr std::uint16_t kRepeatSpaceUs = 2250;
inline constexpr std::uint16_t kBitMarkUs = 562;
inline constexpr std::uint16_t kZeroSpaceUs = 562;
inline constexpr std::uint16_t kOneSpaceUs = 1687;
inline constexpr std::size_t kFrameLength = 2 + 32 * 2 + 1; ///< leader + 32 bits + stop mark

[[nodiscard]] Timings encode(std::uint32_t code);
[[nodiscard]] std::optional<std::uint32_t> decode(std::span<const std::uint16_t> frame);
/// The short "button still held" frame NEC remotes send after the first full frame.
[[nodiscard]] bool isRepeat(std::span<const std::uint16_t> frame);

} // namespace nec
} // namespace rb
