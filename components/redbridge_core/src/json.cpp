#include "redbridge/json.hpp"

#include <charconv>
#include <cmath>
#include <format>
#include <limits>

namespace rb::json {
namespace {

// ---- reading helpers ------------------------------------------------------------------------

Result<const cJSON*> member(const cJSON& obj, const char* key)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(&obj, key);
    if (item == nullptr) {
        return fail(ErrorCode::Malformed, std::format("missing '{}'", key));
    }
    return item;
}

Result<std::string> getString(const cJSON& obj, const char* key)
{
    auto item = member(obj, key);
    if (!item) {
        return std::unexpected(item.error());
    }
    if (!cJSON_IsString(*item)) {
        return fail(ErrorCode::Malformed, std::format("'{}' must be a string", key));
    }
    return std::string((*item)->valuestring);
}

std::string getStringOr(const cJSON& obj, const char* key, std::string fallback)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(&obj, key);
    return cJSON_IsString(item) ? std::string(item->valuestring) : std::move(fallback);
}

template <class T>
Result<T> toInteger(const cJSON* item, const char* key)
{
    if (!cJSON_IsNumber(item)) {
        return fail(ErrorCode::Malformed, std::format("'{}' must be a number", key));
    }
    const double v = item->valuedouble;
    if (v != std::floor(v) || v < static_cast<double>(std::numeric_limits<T>::min()) ||
        v > static_cast<double>(std::numeric_limits<T>::max())) {
        return fail(ErrorCode::Malformed, std::format("'{}' is out of range", key));
    }
    return static_cast<T>(v);
}

template <class T>
Result<T> getInteger(const cJSON& obj, const char* key)
{
    auto item = member(obj, key);
    if (!item) {
        return std::unexpected(item.error());
    }
    return toInteger<T>(*item, key);
}

template <class T>
Result<T> getIntegerOr(const cJSON& obj, const char* key, T fallback)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(&obj, key);
    return item == nullptr ? Result<T>(fallback) : toInteger<T>(item, key);
}

bool getBoolOr(const cJSON& obj, const char* key, bool fallback)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(&obj, key);
    return cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback;
}

Result<std::uint32_t> parseHex32(std::string_view text)
{
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    std::uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (ec != std::errc{} || end != text.data() + text.size() || text.empty() || text.size() > 8) {
        return fail(ErrorCode::Malformed, "code must be a 32-bit hex number like 0x807F02FD");
    }
    return value;
}

Result<Sequence> parseSequence(const cJSON& node)
{
    auto steps = member(node, "steps");
    if (!steps) {
        return std::unexpected(steps.error());
    }
    if (!cJSON_IsArray(*steps)) {
        return fail(ErrorCode::Malformed, "'steps' must be an array");
    }
    Sequence seq;
    const cJSON* s = nullptr;
    cJSON_ArrayForEach(s, *steps)
    {
        auto command = getString(*s, "command");
        auto repeat = getIntegerOr<std::uint8_t>(*s, "repeat", 1);
        auto wait = getIntegerOr<std::uint16_t>(*s, "waitMs", 0);
        if (!command) return std::unexpected(command.error());
        if (!repeat) return std::unexpected(repeat.error());
        if (!wait) return std::unexpected(wait.error());
        seq.steps.push_back(Step{.command = std::move(*command), .repeat = *repeat, .waitMs = *wait});
    }
    return seq;
}

Result<LevelBinding> levelBindingFromJson(const cJSON& node)
{
    LevelBinding b;
    const std::string mode = getStringOr(node, "mode", "perLevel");
    if (mode == "perLevel") {
        b.mode = LevelBinding::Mode::PerLevel;
        auto levels = member(node, "levels");
        if (!levels) return std::unexpected(levels.error());
        if (!cJSON_IsArray(*levels)) return fail(ErrorCode::Malformed, "'levels' must be an array");
        const cJSON* l = nullptr;
        cJSON_ArrayForEach(l, *levels)
        {
            auto value = getInteger<int>(*l, "value");
            if (!value) return std::unexpected(value.error());
            auto seq = parseSequence(*l);
            if (!seq) return std::unexpected(seq.error());
            b.levels.push_back(Level{.value = *value, .sequence = std::move(*seq)});
        }
    } else if (mode == "stepped") {
        b.mode = LevelBinding::Mode::Stepped;
        auto values = member(node, "values");
        if (!values) return std::unexpected(values.error());
        if (!cJSON_IsArray(*values)) return fail(ErrorCode::Malformed, "'values' must be an array");
        const cJSON* v = nullptr;
        cJSON_ArrayForEach(v, *values)
        {
            auto value = toInteger<int>(v, "values[]");
            if (!value) return std::unexpected(value.error());
            b.levels.push_back(Level{.value = *value});
        }
        b.up = getStringOr(node, "up", "");
        b.down = getStringOr(node, "down", "");
        auto wait = getIntegerOr<std::uint16_t>(node, "stepWaitMs", 250);
        if (!wait) return std::unexpected(wait.error());
        b.stepWaitMs = *wait;
        b.resetFirst = getBoolOr(node, "resetFirst", true);
    } else {
        return fail(ErrorCode::Malformed, std::format("unknown level mode '{}'", mode));
    }
    return b;
}

// ---- writing helpers ------------------------------------------------------------------------

Ptr sequenceToJson(const Sequence& seq)
{
    Ptr obj(cJSON_CreateObject());
    cJSON* steps = cJSON_AddArrayToObject(obj.get(), "steps");
    for (const Step& s : seq.steps) {
        cJSON* step = cJSON_CreateObject();
        cJSON_AddStringToObject(step, "command", s.command.c_str());
        cJSON_AddNumberToObject(step, "repeat", s.repeat);
        cJSON_AddNumberToObject(step, "waitMs", s.waitMs);
        cJSON_AddItemToArray(steps, step);
    }
    return obj;
}

Ptr levelBindingToJson(const LevelBinding& b)
{
    if (b.mode == LevelBinding::Mode::PerLevel) {
        Ptr obj(cJSON_CreateObject());
        cJSON_AddStringToObject(obj.get(), "mode", "perLevel");
        cJSON* levels = cJSON_AddArrayToObject(obj.get(), "levels");
        for (const Level& l : b.levels) {
            Ptr level = sequenceToJson(l.sequence);
            cJSON_AddNumberToObject(level.get(), "value", l.value);
            cJSON_AddItemToArray(levels, level.release());
        }
        return obj;
    }
    Ptr obj(cJSON_CreateObject());
    cJSON_AddStringToObject(obj.get(), "mode", "stepped");
    cJSON* values = cJSON_AddArrayToObject(obj.get(), "values");
    for (const Level& l : b.levels) {
        cJSON_AddItemToArray(values, cJSON_CreateNumber(l.value));
    }
    cJSON_AddStringToObject(obj.get(), "up", b.up.c_str());
    cJSON_AddStringToObject(obj.get(), "down", b.down.c_str());
    cJSON_AddNumberToObject(obj.get(), "stepWaitMs", b.stepWaitMs);
    cJSON_AddBoolToObject(obj.get(), "resetFirst", b.resetFirst);
    return obj;
}

void addOptionalAction(cJSON* obj, const char* key, const std::optional<ActionId>& action)
{
    if (action) {
        cJSON_AddStringToObject(obj, key, std::string(toKey(*action)).c_str());
    } else {
        cJSON_AddNullToObject(obj, key);
    }
}

Result<std::optional<ActionId>> optionalActionFromJson(const cJSON& obj, const char* key)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(&obj, key);
    if (item == nullptr || cJSON_IsNull(item)) {
        return std::optional<ActionId>{};
    }
    if (!cJSON_IsString(item)) {
        return fail(ErrorCode::Malformed, std::format("'{}' must be a string or null", key));
    }
    const auto action = actionFromKey(item->valuestring);
    if (!action) {
        return fail(ErrorCode::Malformed, std::format("unknown action '{}'", item->valuestring));
    }
    return std::optional{*action};
}

} // namespace

// ---- public ---------------------------------------------------------------------------------

Result<Sequence> sequenceFromJson(const cJSON& node)
{
    return parseSequence(node);
}

Result<Ptr> parse(std::string_view text)
{
    Ptr root(cJSON_ParseWithLength(text.data(), text.size()));
    if (!root) {
        return fail(ErrorCode::Malformed, "body is not valid JSON");
    }
    return root;
}

std::string print(const cJSON& node, bool pretty)
{
    char* text = pretty ? cJSON_Print(&node) : cJSON_PrintUnformatted(&node);
    if (text == nullptr) {
        return {};
    }
    std::string out(text);
    cJSON_free(text);
    return out;
}

std::string formatNecCode(std::uint32_t code)
{
    return std::format("0x{:08X}", code);
}

Ptr toJson(const IrSignal& signal)
{
    Ptr obj(cJSON_CreateObject());
    if (signal.protocol == IrProtocol::Nec) {
        cJSON_AddStringToObject(obj.get(), "protocol", "nec");
        cJSON_AddStringToObject(obj.get(), "code", formatNecCode(signal.code).c_str());
    } else {
        cJSON_AddStringToObject(obj.get(), "protocol", "raw");
        cJSON* timings = cJSON_AddArrayToObject(obj.get(), "timings");
        for (const std::uint16_t t : signal.raw) {
            cJSON_AddItemToArray(timings, cJSON_CreateNumber(t));
        }
    }
    cJSON_AddNumberToObject(obj.get(), "carrierHz", signal.carrierHz);
    return obj;
}

Result<IrSignal> signalFromJson(const cJSON& node)
{
    auto protocol = getString(node, "protocol");
    if (!protocol) return std::unexpected(protocol.error());
    auto carrier = getIntegerOr<std::uint32_t>(node, "carrierHz", kDefaultCarrierHz);
    if (!carrier) return std::unexpected(carrier.error());

    if (*protocol == "nec") {
        auto code = getString(node, "code");
        if (!code) return std::unexpected(code.error());
        auto value = parseHex32(*code);
        if (!value) return std::unexpected(value.error());
        IrSignal s = IrSignal::nec(*value);
        s.carrierHz = *carrier;
        return s;
    }
    if (*protocol == "raw") {
        auto timings = member(node, "timings");
        if (!timings) return std::unexpected(timings.error());
        if (!cJSON_IsArray(*timings)) return fail(ErrorCode::Malformed, "'timings' must be an array");
        Timings raw;
        raw.reserve(static_cast<std::size_t>(cJSON_GetArraySize(*timings)));
        const cJSON* t = nullptr;
        cJSON_ArrayForEach(t, *timings)
        {
            auto v = toInteger<std::uint16_t>(t, "timings[]");
            if (!v) return std::unexpected(v.error());
            raw.push_back(*v);
        }
        return IrSignal::fromRaw(std::move(raw), *carrier);
    }
    return fail(ErrorCode::Malformed, std::format("unknown protocol '{}'", *protocol));
}

Ptr toJson(const IrCommand& command)
{
    Ptr obj(cJSON_CreateObject());
    cJSON_AddStringToObject(obj.get(), "id", command.id.c_str());
    cJSON_AddStringToObject(obj.get(), "name", command.name.c_str());
    cJSON_AddItemToObject(obj.get(), "signal", toJson(command.signal).release());
    return obj;
}

Ptr toJson(const AssumedState& state)
{
    Ptr obj(cJSON_CreateObject());
    cJSON_AddBoolToObject(obj.get(), "on", state.on);
    cJSON_AddBoolToObject(obj.get(), "swing", state.swing);
    addOptionalAction(obj.get(), "mode", state.mode);
    addOptionalAction(obj.get(), "input", state.input);
    cJSON_AddBoolToObject(obj.get(), "open", state.open);
    cJSON* levels = cJSON_AddObjectToObject(obj.get(), "levels");
    for (const auto& [action, value] : state.levels) {
        cJSON_AddNumberToObject(levels, std::string(toKey(action)).c_str(), value);
    }
    return obj;
}

Result<AssumedState> stateFromJson(const cJSON& node)
{
    AssumedState s;
    s.on = getBoolOr(node, "on", false);
    s.swing = getBoolOr(node, "swing", false);
    s.open = getBoolOr(node, "open", false);
    auto mode = optionalActionFromJson(node, "mode");
    if (!mode) return std::unexpected(mode.error());
    auto input = optionalActionFromJson(node, "input");
    if (!input) return std::unexpected(input.error());
    s.mode = *mode;
    s.input = *input;
    if (const cJSON* levels = cJSON_GetObjectItemCaseSensitive(&node, "levels"); cJSON_IsObject(levels)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, levels)
        {
            const auto action = actionFromKey(item->string);
            if (!action) return fail(ErrorCode::Malformed, std::format("unknown level '{}'", item->string));
            auto v = toInteger<int>(item, item->string);
            if (!v) return std::unexpected(v.error());
            s.levels[*action] = *v;
        }
    }
    return s;
}

Ptr actionsToJson(const Device& device)
{
    Ptr obj(cJSON_CreateObject());
    for (const auto& [action, seq] : device.triggers) {
        cJSON_AddItemToObject(obj.get(), std::string(toKey(action)).c_str(), sequenceToJson(seq).release());
    }
    for (const auto& [action, binding] : device.levels) {
        cJSON_AddItemToObject(obj.get(), std::string(toKey(action)).c_str(), levelBindingToJson(binding).release());
    }
    return obj;
}

Result<void> actionsFromJson(const cJSON& node, Device& device)
{
    if (!cJSON_IsObject(&node)) {
        return fail(ErrorCode::Malformed, "'actions' must be an object");
    }
    std::map<ActionId, Sequence> triggers;
    std::map<ActionId, LevelBinding> levels;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, &node)
    {
        const auto action = actionFromKey(item->string);
        if (!action) {
            return fail(ErrorCode::Malformed, std::format("unknown action '{}'", item->string));
        }
        if (cJSON_IsNull(item)) {
            continue; // Explicitly unbound.
        }
        if (specOf(*action).kind == ActionKind::Level) {
            auto b = levelBindingFromJson(*item);
            if (!b) return std::unexpected(Error{b.error().code, std::format("{}: {}", item->string, b.error().message)});
            levels.emplace(*action, std::move(*b));
        } else {
            auto seq = parseSequence(*item);
            if (!seq) return std::unexpected(Error{seq.error().code, std::format("{}: {}", item->string, seq.error().message)});
            triggers.emplace(*action, std::move(*seq));
        }
    }
    device.triggers = std::move(triggers);
    device.levels = std::move(levels);
    return {};
}

Ptr toJson(const Device& device)
{
    Ptr obj(cJSON_CreateObject());
    cJSON_AddStringToObject(obj.get(), "id", device.id.c_str());
    cJSON_AddStringToObject(obj.get(), "name", device.name.c_str());
    cJSON_AddStringToObject(obj.get(), "room", device.room.c_str());
    cJSON_AddStringToObject(obj.get(), "type", std::string(toKey(device.type)).c_str());
    cJSON_AddBoolToObject(obj.get(), "skipMatchingState", device.skipMatchingState);
    cJSON_AddNumberToObject(obj.get(), "frameRepeat", device.frameRepeat);
    cJSON* commands = cJSON_AddArrayToObject(obj.get(), "commands");
    for (const IrCommand& c : device.commands) {
        cJSON_AddItemToArray(commands, toJson(c).release());
    }
    cJSON_AddItemToObject(obj.get(), "actions", actionsToJson(device).release());
    cJSON_AddItemToObject(obj.get(), "state", toJson(device.state).release());
    return obj;
}

Result<Device> deviceFromJson(const cJSON& node)
{
    Device d;
    auto id = getString(node, "id");
    auto name = getString(node, "name");
    auto type = getString(node, "type");
    if (!id) return std::unexpected(id.error());
    if (!name) return std::unexpected(name.error());
    if (!type) return std::unexpected(type.error());
    const auto accessory = accessoryTypeFromKey(*type);
    if (!accessory) {
        return fail(ErrorCode::Malformed, std::format("unknown device type '{}'", *type));
    }
    d.id = std::move(*id);
    d.name = std::move(*name);
    d.type = *accessory;
    d.room = getStringOr(node, "room", "");
    d.skipMatchingState = getBoolOr(node, "skipMatchingState", true);
    auto repeat = getIntegerOr<std::uint8_t>(node, "frameRepeat", 1);
    if (!repeat) return std::unexpected(repeat.error());
    d.frameRepeat = *repeat;

    if (const cJSON* commands = cJSON_GetObjectItemCaseSensitive(&node, "commands"); cJSON_IsArray(commands)) {
        const cJSON* c = nullptr;
        cJSON_ArrayForEach(c, commands)
        {
            auto cid = getString(*c, "id");
            auto cname = getString(*c, "name");
            auto sig = member(*c, "signal");
            if (!cid) return std::unexpected(cid.error());
            if (!cname) return std::unexpected(cname.error());
            if (!sig) return std::unexpected(sig.error());
            auto signal = signalFromJson(**sig);
            if (!signal) return std::unexpected(signal.error());
            d.commands.push_back(IrCommand{.id = std::move(*cid), .name = std::move(*cname), .signal = std::move(*signal)});
        }
    }
    if (const cJSON* actions = cJSON_GetObjectItemCaseSensitive(&node, "actions"); actions != nullptr) {
        if (auto r = actionsFromJson(*actions, d); !r) return std::unexpected(r.error());
    }
    if (const cJSON* state = cJSON_GetObjectItemCaseSensitive(&node, "state"); cJSON_IsObject(state)) {
        auto s = stateFromJson(*state);
        if (!s) return std::unexpected(s.error());
        d.state = std::move(*s);
    }
    if (auto r = validate(d); !r) {
        return std::unexpected(r.error());
    }
    return d;
}

} // namespace rb::json
