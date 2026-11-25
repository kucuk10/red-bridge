#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "redbridge/device.hpp"

namespace rb {

/// Turn the device on or off (PowerOn / PowerOff, or Open / Close for window coverings).
struct SetPower {
    bool on;
};
/// Fire a trigger action (mode, input, swing, remote key, ...).
struct Trigger {
    ActionId action;
};
/// Set a level action to a value in the action's unit. The value snaps to the nearest level.
struct SetLevel {
    ActionId action;
    int value;
};

using Request = std::variant<SetPower, Trigger, SetLevel>;

/// One IR button press: send the signal, then wait.
struct Press {
    IrSignal signal;
    std::uint16_t waitMs = 0;
    std::string commandName; ///< For logs.

    bool operator==(const Press&) const = default;
};

struct Plan {
    std::vector<Press> presses;
    /// State after the presses have been sent. Commit it once they are queued.
    AssumedState next;
    /// For level requests, the value the request snapped to. HomeKit should show this.
    std::optional<int> appliedLevel;
    /// True when the request was skipped because the state already matched.
    bool skipped = false;

    [[nodiscard]] std::uint32_t durationMs(std::uint32_t perPressMs) const;
};

/// Works out which IR presses fulfil `request`, given the device's bindings and assumed state.
/// Pure: has no side effects and does not modify the device.
[[nodiscard]] Result<Plan> plan(const Device& device, const Request& request);

/// Expands a sequence into presses. Exposed so the UI's "Test" button sends exactly what HomeKit would.
[[nodiscard]] Result<std::vector<Press>> expand(const Device& device, const Sequence& sequence);

} // namespace rb
