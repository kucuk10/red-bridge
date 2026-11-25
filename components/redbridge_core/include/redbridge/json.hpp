#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "cJSON.h"
#include "redbridge/device.hpp"

/// JSON form of the model. The same shapes are used on flash and in the REST API, so the
/// web UI and a stored device file look identical. Example device:
///
/// {
///   "id": "k3f9q2ma", "name": "Living Room Fan", "room": "Living Room", "type": "fan",
///   "skipMatchingState": true, "frameRepeat": 1,
///   "commands": [{"id": "p8x2", "name": "Power", "signal": {"protocol": "nec", "code": "0x807F02FD"}}],
///   "actions": {
///     "powerOn": {"steps": [{"command": "p8x2", "repeat": 1, "waitMs": 0}]},
///     "speed": {"mode": "perLevel", "levels": [{"value": 25, "steps": [...]}, ...]},
///     "targetTemperature": {"mode": "stepped", "values": [16, 17, ...], "up": "...", "down": "...",
///                           "stepWaitMs": 300, "resetFirst": true}
///   },
///   "state": {"on": false, "swing": false, "mode": "modeCool", "input": null, "open": false,
///             "levels": {"speed": 50}}
/// }
namespace rb::json {

struct Deleter {
    void operator()(cJSON* p) const { cJSON_Delete(p); }
};
using Ptr = std::unique_ptr<cJSON, Deleter>;

[[nodiscard]] Result<Ptr> parse(std::string_view text);
[[nodiscard]] std::string print(const cJSON& node, bool pretty = false);

[[nodiscard]] Ptr toJson(const Device& device);
[[nodiscard]] Ptr toJson(const IrCommand& command);
[[nodiscard]] Ptr toJson(const IrSignal& signal);
[[nodiscard]] Ptr toJson(const AssumedState& state);
[[nodiscard]] Ptr actionsToJson(const Device& device);

[[nodiscard]] Result<Device> deviceFromJson(const cJSON& node);
[[nodiscard]] Result<IrSignal> signalFromJson(const cJSON& node);
[[nodiscard]] Result<AssumedState> stateFromJson(const cJSON& node);
/// {"steps": [{"command": "...", "repeat": 1, "waitMs": 0}, ...]}. References are not checked here.
[[nodiscard]] Result<Sequence> sequenceFromJson(const cJSON& node);
/// Replaces `device.triggers` and `device.levels` with the bindings in `node`.
/// The device is left unchanged on error.
[[nodiscard]] Result<void> actionsFromJson(const cJSON& node, Device& device);

/// "0x807F02FD"
[[nodiscard]] std::string formatNecCode(std::uint32_t code);

} // namespace rb::json
