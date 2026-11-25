#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "redbridge/accessory.hpp"
#include "redbridge/error.hpp"
#include "redbridge/ir_signal.hpp"

namespace rb {

using DeviceId = std::string;
using CommandId = std::string;

inline constexpr std::size_t kMaxNameLength = 48;
inline constexpr std::uint8_t kMaxStepRepeat = 30;
inline constexpr std::uint16_t kMaxStepWaitMs = 10'000;
inline constexpr std::uint8_t kMaxFrameRepeat = 3;

/// An IR button scanned from the device's remote.
struct IrCommand {
    CommandId id;
    std::string name;
    IrSignal signal;

    bool operator==(const IrCommand&) const = default;
};

/// Press `command` `repeat` times, waiting `waitMs` after each press.
struct Step {
    CommandId command;
    std::uint8_t repeat = 1;
    std::uint16_t waitMs = 0;

    bool operator==(const Step&) const = default;
};

/// What a trigger action sends. An empty sequence means "send nothing".
struct Sequence {
    std::vector<Step> steps;

    [[nodiscard]] bool empty() const { return steps.empty(); }
    bool operator==(const Sequence&) const = default;
};

struct Level {
    int value = 0;
    Sequence sequence; ///< Used in PerLevel mode only.

    bool operator==(const Level&) const = default;
};

/// How a numeric HomeKit value (fan speed, temperature, brightness) becomes IR presses.
struct LevelBinding {
    enum class Mode : std::uint8_t {
        PerLevel, ///< Each level has its own sequence (e.g. navigate a menu).
        Stepped,  ///< Press `up` / `down` to move between adjacent levels.
    };

    Mode mode = Mode::PerLevel;
    std::vector<Level> levels; ///< Sorted ascending by value, values unique.

    // Stepped mode only.
    CommandId up;
    CommandId down;
    std::uint16_t stepWaitMs = 250;
    /// Press `down` enough times to reach the lowest level before stepping up.
    /// Slower, but correct even if the physical remote changed the level.
    bool resetFirst = true;

    bool operator==(const LevelBinding&) const = default;
};

/// What RedBridge believes the device is doing. IR has no feedback channel, so this is
/// only ever the result of what RedBridge itself last sent.
struct AssumedState {
    bool on = false;
    bool swing = false;
    std::optional<ActionId> mode;  ///< ModeCool / ModeHeat / ModeAuto
    std::optional<ActionId> input; ///< Input1..Input4
    bool open = false;             ///< Window coverings
    std::map<ActionId, int> levels;

    bool operator==(const AssumedState&) const = default;
};

struct Device {
    DeviceId id;
    std::string name;
    std::string room;
    AccessoryType type = AccessoryType::Switch;
    std::vector<IrCommand> commands;
    std::map<ActionId, Sequence> triggers;
    std::map<ActionId, LevelBinding> levels;
    /// Skip sending when the assumed state already matches the request. Required when
    /// on and off share one toggle button, or a toggle would turn the device back off.
    bool skipMatchingState = true;
    /// How many times each IR frame is sent per press, for devices that miss single frames.
    std::uint8_t frameRepeat = 1;
    AssumedState state;

    [[nodiscard]] const IrCommand* findCommand(const CommandId& commandId) const;
    [[nodiscard]] IrCommand* findCommand(const CommandId& commandId);
    /// Names of the actions that reference `id`, for "used by" hints and delete protection.
    [[nodiscard]] std::vector<std::string_view> actionsUsing(const CommandId& commandId) const;
    /// Number of the type's actions that will send something.
    [[nodiscard]] std::size_t boundActionCount() const;

    bool operator==(const Device&) const = default;
};

/// Checks every invariant the rest of the system relies on: references resolve,
/// actions belong to the type, and numbers are in range.
[[nodiscard]] Result<void> validate(const Device& device);

using RandomSource = std::function<std::uint32_t()>;
/// Short, URL-safe identifier (8 chars of base32), e.g. "k3f9q2ma".
[[nodiscard]] std::string generateId(const RandomSource& random);

} // namespace rb
