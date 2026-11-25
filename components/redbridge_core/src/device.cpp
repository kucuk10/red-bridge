#include "redbridge/device.hpp"

#include <algorithm>
#include <format>
#include <set>

namespace rb {
namespace {

bool sequenceUses(const Sequence& seq, const CommandId& id)
{
    return std::ranges::any_of(seq.steps, [&](const Step& s) { return s.command == id; });
}

bool levelUses(const LevelBinding& binding, const CommandId& id)
{
    if (binding.mode == LevelBinding::Mode::Stepped) {
        return binding.up == id || binding.down == id;
    }
    return std::ranges::any_of(binding.levels, [&](const Level& l) { return sequenceUses(l.sequence, id); });
}

bool levelBound(const LevelBinding& binding)
{
    if (binding.levels.empty()) {
        return false;
    }
    if (binding.mode == LevelBinding::Mode::Stepped) {
        return !binding.up.empty() && !binding.down.empty();
    }
    return std::ranges::all_of(binding.levels, [](const Level& l) { return !l.sequence.empty(); });
}

Result<void> validateName(std::string_view what, const std::string& name)
{
    if (name.empty()) {
        return fail(ErrorCode::InvalidArgument, std::format("{} name is empty", what));
    }
    if (name.size() > kMaxNameLength) {
        return fail(ErrorCode::InvalidArgument, std::format("{} name is longer than {} bytes", what, kMaxNameLength));
    }
    return {};
}

Result<void> validateSequence(const Device& d, std::string_view where, const Sequence& seq)
{
    for (const Step& step : seq.steps) {
        if (d.findCommand(step.command) == nullptr) {
            return fail(ErrorCode::InvalidArgument,
                        std::format("{}: command '{}' does not exist on this device", where, step.command));
        }
        if (step.repeat == 0 || step.repeat > kMaxStepRepeat) {
            return fail(ErrorCode::InvalidArgument, std::format("{}: repeat must be 1-{}", where, kMaxStepRepeat));
        }
        if (step.waitMs > kMaxStepWaitMs) {
            return fail(ErrorCode::InvalidArgument, std::format("{}: wait must be at most {} ms", where, kMaxStepWaitMs));
        }
    }
    return {};
}

Result<void> validateLevels(const Device& d, const ActionSpec& spec, const LevelBinding& b)
{
    const auto where = spec.key;
    for (std::size_t i = 0; i < b.levels.size(); ++i) {
        const int v = b.levels[i].value;
        if (v < spec.level.min || v > spec.level.max) {
            return fail(ErrorCode::InvalidArgument,
                        std::format("{}: level {} is outside {}-{}", where, v, spec.level.min, spec.level.max));
        }
        if (i > 0 && v <= b.levels[i - 1].value) {
            return fail(ErrorCode::InvalidArgument, std::format("{}: levels must be ascending and unique", where));
        }
    }
    if (b.mode == LevelBinding::Mode::Stepped) {
        for (const auto* cmd : {&b.up, &b.down}) {
            if (!cmd->empty() && d.findCommand(*cmd) == nullptr) {
                return fail(ErrorCode::InvalidArgument,
                            std::format("{}: command '{}' does not exist on this device", where, *cmd));
            }
        }
        if (b.stepWaitMs > kMaxStepWaitMs) {
            return fail(ErrorCode::InvalidArgument, std::format("{}: wait must be at most {} ms", where, kMaxStepWaitMs));
        }
        return {};
    }
    for (const Level& level : b.levels) {
        if (auto r = validateSequence(d, std::format("{} {}", where, level.value), level.sequence); !r) {
            return r;
        }
    }
    return {};
}

} // namespace

const IrCommand* Device::findCommand(const CommandId& commandId) const
{
    const auto it = std::ranges::find(commands, commandId, &IrCommand::id);
    return it == commands.end() ? nullptr : &*it;
}

IrCommand* Device::findCommand(const CommandId& commandId)
{
    const auto it = std::ranges::find(commands, commandId, &IrCommand::id);
    return it == commands.end() ? nullptr : &*it;
}

std::vector<std::string_view> Device::actionsUsing(const CommandId& commandId) const
{
    std::vector<std::string_view> out;
    for (const auto& [action, seq] : triggers) {
        if (sequenceUses(seq, commandId)) {
            out.push_back(specOf(action).label);
        }
    }
    for (const auto& [action, binding] : levels) {
        if (levelUses(binding, commandId)) {
            out.push_back(specOf(action).label);
        }
    }
    return out;
}

std::size_t Device::boundActionCount() const
{
    std::size_t n = 0;
    for (const ActionSpec& spec : actionsFor(type)) {
        if (spec.kind == ActionKind::Level) {
            const auto it = levels.find(spec.id);
            n += it != levels.end() && levelBound(it->second) ? 1 : 0;
        } else {
            const auto it = triggers.find(spec.id);
            n += it != triggers.end() && !it->second.empty() ? 1 : 0;
        }
    }
    return n;
}

Result<void> validate(const Device& d)
{
    if (d.id.empty()) {
        return fail(ErrorCode::InvalidArgument, "device id is empty");
    }
    if (auto r = validateName("device", d.name); !r) {
        return r;
    }
    if (d.room.size() > kMaxNameLength) {
        return fail(ErrorCode::InvalidArgument, std::format("room is longer than {} bytes", kMaxNameLength));
    }
    if (d.frameRepeat == 0 || d.frameRepeat > kMaxFrameRepeat) {
        return fail(ErrorCode::InvalidArgument, std::format("frameRepeat must be 1-{}", kMaxFrameRepeat));
    }

    std::set<std::string_view> ids;
    for (const IrCommand& c : d.commands) {
        if (c.id.empty() || !ids.insert(c.id).second) {
            return fail(ErrorCode::InvalidArgument, std::format("command id '{}' is empty or duplicated", c.id));
        }
        if (auto r = validateName("command", c.name); !r) {
            return r;
        }
        if (c.signal.protocol == IrProtocol::Raw && c.signal.raw.empty()) {
            return fail(ErrorCode::InvalidArgument, std::format("command '{}' has no timings", c.name));
        }
        if (c.signal.carrierHz < 20'000 || c.signal.carrierHz > 60'000) {
            return fail(ErrorCode::InvalidArgument, std::format("command '{}' carrier must be 20-60 kHz", c.name));
        }
    }

    for (const auto& [action, seq] : d.triggers) {
        const ActionSpec* spec = findAction(d.type, action);
        if (spec == nullptr || spec->kind != ActionKind::Trigger) {
            return fail(ErrorCode::InvalidArgument,
                        std::format("action '{}' is not a trigger of {}", toKey(action), toKey(d.type)));
        }
        if (auto r = validateSequence(d, spec->key, seq); !r) {
            return r;
        }
    }
    for (const auto& [action, binding] : d.levels) {
        const ActionSpec* spec = findAction(d.type, action);
        if (spec == nullptr || spec->kind != ActionKind::Level) {
            return fail(ErrorCode::InvalidArgument,
                        std::format("action '{}' is not a level of {}", toKey(action), toKey(d.type)));
        }
        if (auto r = validateLevels(d, *spec, binding); !r) {
            return r;
        }
    }
    return {};
}

std::string generateId(const RandomSource& random)
{
    static constexpr std::string_view kAlphabet = "abcdefghijkmnpqrstuvwxyz23456789"; // no l/o/0/1
    static_assert(kAlphabet.size() == 32);
    std::string id(8, '\0');
    std::uint32_t bits = random();
    for (std::size_t i = 0; i < id.size(); ++i) {
        if (i == 6) {
            bits = random(); // 6 × 5 bits used; refill for the last two characters
        }
        id[i] = kAlphabet[bits & 31U];
        bits >>= 5;
    }
    return id;
}

} // namespace rb
