#include "redbridge/planner.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>

namespace rb {
namespace {

bool isMode(ActionId a)
{
    return a == ActionId::ModeCool || a == ActionId::ModeHeat || a == ActionId::ModeAuto;
}

Result<void> appendPresses(const Device& d, const CommandId& id, unsigned count, std::uint16_t waitMs,
                           std::vector<Press>& out)
{
    const IrCommand* cmd = d.findCommand(id);
    if (cmd == nullptr) {
        return fail(ErrorCode::NotFound, std::format("command '{}' does not exist", id));
    }
    for (unsigned i = 0; i < count; ++i) {
        out.push_back(Press{.signal = cmd->signal, .waitMs = waitMs, .commandName = cmd->name});
    }
    return {};
}

/// Index of the level closest to `value`; ties go to the higher level.
std::size_t nearestLevel(const std::vector<Level>& levels, int value)
{
    std::size_t best = 0;
    for (std::size_t i = 1; i < levels.size(); ++i) {
        if (std::abs(levels[i].value - value) <= std::abs(levels[best].value - value)) {
            best = i;
        }
    }
    return best;
}

std::optional<std::size_t> indexOf(const std::vector<Level>& levels, int value)
{
    const auto it = std::ranges::find(levels, value, &Level::value);
    return it == levels.end() ? std::nullopt : std::optional{static_cast<std::size_t>(it - levels.begin())};
}

Result<Plan> sendTrigger(const Device& d, ActionId action, AssumedState next)
{
    Plan p{.next = std::move(next)};
    const auto it = d.triggers.find(action);
    if (it == d.triggers.end()) {
        return p; // Not bound: HomeKit still gets a success, nothing is sent.
    }
    auto presses = expand(d, it->second);
    if (!presses) {
        return std::unexpected(presses.error());
    }
    p.presses = std::move(*presses);
    return p;
}

Result<Plan> planPower(const Device& d, bool on)
{
    const bool covering = d.type == AccessoryType::WindowCovering;
    const bool current = covering ? d.state.open : d.state.on;
    AssumedState next = d.state;
    (covering ? next.open : next.on) = on;
    if (d.skipMatchingState && current == on) {
        return Plan{.next = std::move(next), .skipped = true};
    }
    const ActionId action = covering ? (on ? ActionId::Open : ActionId::Close)
                                     : (on ? ActionId::PowerOn : ActionId::PowerOff);
    return sendTrigger(d, action, std::move(next));
}

Result<Plan> planTrigger(const Device& d, ActionId action)
{
    const ActionSpec* spec = findAction(d.type, action);
    if (spec == nullptr || spec->kind != ActionKind::Trigger) {
        return fail(ErrorCode::InvalidArgument,
                    std::format("'{}' is not a trigger action of {}", toKey(action), toKey(d.type)));
    }

    switch (action) {
    case ActionId::PowerOn:
    case ActionId::PowerOff: return planPower(d, action == ActionId::PowerOn);
    case ActionId::Open:
    case ActionId::Close: return planPower(d, action == ActionId::Open);
    default: break;
    }

    AssumedState next = d.state;
    bool matches = false;
    if (action == ActionId::SwingOn || action == ActionId::SwingOff) {
        next.swing = action == ActionId::SwingOn;
        matches = d.state.swing == next.swing;
    } else if (isMode(action)) {
        next.mode = action;
        matches = d.state.mode == action;
    } else if (inputNumber(action) != 0) {
        next.input = action;
        matches = d.state.input == action;
    }
    // Remote keys, volume and Stop carry no state: always send.

    if (d.skipMatchingState && matches) {
        return Plan{.next = std::move(next), .skipped = true};
    }
    return sendTrigger(d, action, std::move(next));
}

Result<Plan> planLevel(const Device& d, ActionId action, int value)
{
    const ActionSpec* spec = findAction(d.type, action);
    if (spec == nullptr || spec->kind != ActionKind::Level) {
        return fail(ErrorCode::InvalidArgument,
                    std::format("'{}' is not a level action of {}", toKey(action), toKey(d.type)));
    }
    const auto it = d.levels.find(action);
    if (it == d.levels.end() || it->second.levels.empty()) {
        return Plan{.next = d.state}; // Not bound.
    }
    const LevelBinding& b = it->second;

    const std::size_t target = nearestLevel(b.levels, value);
    const int targetValue = b.levels[target].value;
    const auto current = d.state.levels.find(action);
    const std::optional<std::size_t> currentIndex =
        current == d.state.levels.end() ? std::nullopt : indexOf(b.levels, current->second);

    Plan p{.next = d.state, .appliedLevel = targetValue};
    p.next.levels[action] = targetValue;

    if (d.skipMatchingState && currentIndex == target) {
        p.skipped = true;
        return p;
    }

    if (b.mode == LevelBinding::Mode::PerLevel) {
        auto presses = expand(d, b.levels[target].sequence);
        if (!presses) {
            return std::unexpected(presses.error());
        }
        p.presses = std::move(*presses);
        return p;
    }

    if (b.up.empty() || b.down.empty()) {
        return fail(ErrorCode::InvalidArgument, std::format("{}: up and down commands are not set", spec->key));
    }
    // Without a known starting point stepping is guesswork, so fall back to a reset.
    const bool reset = b.resetFirst || !currentIndex.has_value();
    Result<void> r;
    if (reset) {
        r = appendPresses(d, b.down, static_cast<unsigned>(b.levels.size() - 1), b.stepWaitMs, p.presses);
        if (r) {
            r = appendPresses(d, b.up, static_cast<unsigned>(target), b.stepWaitMs, p.presses);
        }
    } else if (target > *currentIndex) {
        r = appendPresses(d, b.up, static_cast<unsigned>(target - *currentIndex), b.stepWaitMs, p.presses);
    } else {
        r = appendPresses(d, b.down, static_cast<unsigned>(*currentIndex - target), b.stepWaitMs, p.presses);
    }
    if (!r) {
        return std::unexpected(r.error());
    }
    return p;
}

} // namespace

std::uint32_t Plan::durationMs(std::uint32_t perPressMs) const
{
    std::uint32_t total = 0;
    for (const Press& press : presses) {
        total += perPressMs + press.waitMs;
    }
    return total;
}

Result<std::vector<Press>> expand(const Device& device, const Sequence& sequence)
{
    std::vector<Press> out;
    for (const Step& step : sequence.steps) {
        if (auto r = appendPresses(device, step.command, step.repeat, step.waitMs, out); !r) {
            return std::unexpected(r.error());
        }
    }
    return out;
}

Result<Plan> plan(const Device& device, const Request& request)
{
    return std::visit(
        [&](const auto& req) -> Result<Plan> {
            using T = std::decay_t<decltype(req)>;
            if constexpr (std::is_same_v<T, SetPower>) {
                return planPower(device, req.on);
            } else if constexpr (std::is_same_v<T, Trigger>) {
                return planTrigger(device, req.action);
            } else {
                return planLevel(device, req.action, req.value);
            }
        },
        request);
}

} // namespace rb
