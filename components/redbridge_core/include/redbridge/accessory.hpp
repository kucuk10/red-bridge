#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rb {

/// How a device appears in the Home app. Each type maps to one HomeKit service.
enum class AccessoryType : std::uint8_t {
    Fan,            ///< Fan v2
    AirConditioner, ///< Heater Cooler
    Television,     ///< Television (+ Input Source, Television Speaker)
    Light,          ///< Lightbulb
    Switch,         ///< Switch
    WindowCovering, ///< Window Covering
};

/// Everything a HomeKit controller can ask a device to do. Which ones apply depends on the type.
enum class ActionId : std::uint8_t {
    PowerOn,
    PowerOff,
    Speed,
    SwingOn,
    SwingOff,
    ModeCool,
    ModeHeat,
    ModeAuto,
    TargetTemperature,
    Input1,
    Input2,
    Input3,
    Input4,
    VolumeUp,
    VolumeDown,
    Mute,
    KeyUp,
    KeyDown,
    KeyLeft,
    KeyRight,
    KeySelect,
    KeyBack,
    KeyPlayPause,
    KeyInfo,
    Brightness,
    Open,
    Close,
    Stop,
};

enum class ActionKind : std::uint8_t {
    Trigger, ///< Sends a sequence when HomeKit sets a discrete value.
    Level,   ///< Maps a numeric HomeKit value (speed, temperature) onto a set of levels.
};

struct LevelSpec {
    std::string_view unit;
    int min = 0;
    int max = 0;
    std::span<const int> defaults; ///< Suggested levels for a new binding.
};

struct ActionSpec {
    ActionId id;
    std::string_view key;   ///< Stable identifier used in storage and the API.
    std::string_view label; ///< Name shown in the UI.
    ActionKind kind = ActionKind::Trigger;
    LevelSpec level{};      ///< Only meaningful for ActionKind::Level.
};

[[nodiscard]] std::span<const ActionSpec> actionsFor(AccessoryType type);
[[nodiscard]] const ActionSpec* findAction(AccessoryType type, ActionId id);
[[nodiscard]] const ActionSpec& specOf(ActionId id);

[[nodiscard]] std::string_view toKey(ActionId id);
[[nodiscard]] std::optional<ActionId> actionFromKey(std::string_view key);

[[nodiscard]] std::string_view toKey(AccessoryType type);
[[nodiscard]] std::optional<AccessoryType> accessoryTypeFromKey(std::string_view key);

/// Index of an input action (Input1 → 1), or 0 if `id` is not an input.
[[nodiscard]] int inputNumber(ActionId id);

} // namespace rb
