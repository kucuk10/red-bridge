#include "redbridge/accessory.hpp"

#include <algorithm>
#include <array>
#include <cassert>

namespace rb {
namespace {

constexpr std::array kPercentQuarters{25, 50, 75, 100};
constexpr std::array kPercentFifths{20, 40, 60, 80, 100};
constexpr std::array kCelsius{16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30};

constexpr ActionSpec trig(ActionId id, std::string_view key, std::string_view label)
{
    return {.id = id, .key = key, .label = label};
}

constexpr ActionSpec level(ActionId id, std::string_view key, std::string_view label, LevelSpec spec)
{
    return {.id = id, .key = key, .label = label, .kind = ActionKind::Level, .level = spec};
}

// One entry per ActionId, in enum order, so specOf() can index directly.
constexpr std::array kSpecs{
    trig(ActionId::PowerOn, "powerOn", "Turn on"),
    trig(ActionId::PowerOff, "powerOff", "Turn off"),
    level(ActionId::Speed, "speed", "Rotation speed", {"%", 1, 100, kPercentQuarters}),
    trig(ActionId::SwingOn, "swingOn", "Swing on"),
    trig(ActionId::SwingOff, "swingOff", "Swing off"),
    trig(ActionId::ModeCool, "modeCool", "Cool"),
    trig(ActionId::ModeHeat, "modeHeat", "Heat"),
    trig(ActionId::ModeAuto, "modeAuto", "Auto"),
    level(ActionId::TargetTemperature, "targetTemperature", "Target temperature", {"°C", 10, 35, kCelsius}),
    trig(ActionId::Input1, "input1", "Input 1"),
    trig(ActionId::Input2, "input2", "Input 2"),
    trig(ActionId::Input3, "input3", "Input 3"),
    trig(ActionId::Input4, "input4", "Input 4"),
    trig(ActionId::VolumeUp, "volumeUp", "Volume up"),
    trig(ActionId::VolumeDown, "volumeDown", "Volume down"),
    trig(ActionId::Mute, "mute", "Mute"),
    trig(ActionId::KeyUp, "keyUp", "Arrow up"),
    trig(ActionId::KeyDown, "keyDown", "Arrow down"),
    trig(ActionId::KeyLeft, "keyLeft", "Arrow left"),
    trig(ActionId::KeyRight, "keyRight", "Arrow right"),
    trig(ActionId::KeySelect, "keySelect", "Select"),
    trig(ActionId::KeyBack, "keyBack", "Back"),
    trig(ActionId::KeyPlayPause, "keyPlayPause", "Play / pause"),
    trig(ActionId::KeyInfo, "keyInfo", "Info"),
    level(ActionId::Brightness, "brightness", "Brightness", {"%", 1, 100, kPercentFifths}),
    trig(ActionId::Open, "open", "Open"),
    trig(ActionId::Close, "close", "Close"),
    trig(ActionId::Stop, "stop", "Stop"),
};

constexpr bool specsInEnumOrder()
{
    for (std::size_t i = 0; i < kSpecs.size(); ++i) {
        if (static_cast<std::size_t>(kSpecs[i].id) != i) {
            return false;
        }
    }
    return true;
}
static_assert(specsInEnumOrder(), "kSpecs must list every ActionId in declaration order");
static_assert(kSpecs.size() == static_cast<std::size_t>(ActionId::Stop) + 1);

using enum ActionId;
constexpr std::array kFan{PowerOn, PowerOff, Speed, SwingOn, SwingOff};
constexpr std::array kAirConditioner{PowerOn, PowerOff, ModeCool, ModeHeat, ModeAuto, TargetTemperature, SwingOn, SwingOff};
constexpr std::array kTelevision{PowerOn, PowerOff, Input1,  Input2,  Input3,   Input4,    VolumeUp,     VolumeDown,
                                 Mute,    KeyUp,    KeyDown, KeyLeft, KeyRight, KeySelect, KeyBack, KeyPlayPause, KeyInfo};
constexpr std::array kLight{PowerOn, PowerOff, Brightness};
constexpr std::array kSwitch{PowerOn, PowerOff};
constexpr std::array kWindowCovering{Open, Close, Stop};

template <std::size_t N>
constexpr std::array<ActionSpec, N> specsFor(const std::array<ActionId, N>& ids)
{
    std::array<ActionSpec, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = kSpecs[static_cast<std::size_t>(ids[i])];
    }
    return out;
}

constexpr auto kFanSpecs = specsFor(kFan);
constexpr auto kAirConditionerSpecs = specsFor(kAirConditioner);
constexpr auto kTelevisionSpecs = specsFor(kTelevision);
constexpr auto kLightSpecs = specsFor(kLight);
constexpr auto kSwitchSpecs = specsFor(kSwitch);
constexpr auto kWindowCoveringSpecs = specsFor(kWindowCovering);

struct TypeKey {
    AccessoryType type;
    std::string_view key;
};
constexpr std::array kTypeKeys{
    TypeKey{AccessoryType::Fan, "fan"},
    TypeKey{AccessoryType::AirConditioner, "airConditioner"},
    TypeKey{AccessoryType::Television, "television"},
    TypeKey{AccessoryType::Light, "light"},
    TypeKey{AccessoryType::Switch, "switch"},
    TypeKey{AccessoryType::WindowCovering, "windowCovering"},
};

} // namespace

std::span<const ActionSpec> actionsFor(AccessoryType type)
{
    switch (type) {
    case AccessoryType::Fan: return kFanSpecs;
    case AccessoryType::AirConditioner: return kAirConditionerSpecs;
    case AccessoryType::Television: return kTelevisionSpecs;
    case AccessoryType::Light: return kLightSpecs;
    case AccessoryType::Switch: return kSwitchSpecs;
    case AccessoryType::WindowCovering: return kWindowCoveringSpecs;
    }
    return {};
}

const ActionSpec* findAction(AccessoryType type, ActionId id)
{
    const auto specs = actionsFor(type);
    const auto it = std::ranges::find(specs, id, &ActionSpec::id);
    return it == specs.end() ? nullptr : &*it;
}

const ActionSpec& specOf(ActionId id)
{
    const auto index = static_cast<std::size_t>(id);
    assert(index < kSpecs.size());
    return kSpecs[index];
}

std::string_view toKey(ActionId id)
{
    return specOf(id).key;
}

std::optional<ActionId> actionFromKey(std::string_view key)
{
    const auto it = std::ranges::find(kSpecs, key, &ActionSpec::key);
    return it == kSpecs.end() ? std::nullopt : std::optional{it->id};
}

std::string_view toKey(AccessoryType type)
{
    const auto it = std::ranges::find(kTypeKeys, type, &TypeKey::type);
    return it == kTypeKeys.end() ? std::string_view{} : it->key;
}

std::optional<AccessoryType> accessoryTypeFromKey(std::string_view key)
{
    const auto it = std::ranges::find(kTypeKeys, key, &TypeKey::key);
    return it == kTypeKeys.end() ? std::nullopt : std::optional{it->type};
}

int inputNumber(ActionId id)
{
    switch (id) {
    case ActionId::Input1: return 1;
    case ActionId::Input2: return 2;
    case ActionId::Input3: return 3;
    case ActionId::Input4: return 4;
    default: return 0;
    }
}

} // namespace rb
