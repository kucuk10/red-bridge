#include "homekit_bridge.hpp"

#include <cmath>
#include <format>
#include <numeric>

#include "esp_log.h"
#include "hap_apple_chars.h"
#include "hap_apple_servs.h"

namespace rb {
namespace {

constexpr const char* kTag = "homekit";
constexpr const char* kManufacturer = "RedBridge";
constexpr const char* kProtocolVersion = "1.1.0";

// Television profile UUIDs that esp_hap_apple_profiles has no helpers for.
constexpr const char* kServTelevision = "D8";
constexpr const char* kServInputSource = "D9";
constexpr const char* kServTelevisionSpeaker = "113";
constexpr const char* kCharActiveIdentifier = "E7";
constexpr const char* kCharConfiguredName = "E3";
constexpr const char* kCharSleepDiscoveryMode = "E8";
constexpr const char* kCharRemoteKey = "E1";
constexpr const char* kCharIdentifier = "E6";
constexpr const char* kCharInputSourceType = "DB";
constexpr const char* kCharCurrentVisibilityState = "135";
constexpr const char* kCharMute = "11A";
constexpr const char* kCharVolumeControlType = "E9";
constexpr const char* kCharVolumeSelector = "EA";
constexpr hap_cid_t kCidTelevision = static_cast<hap_cid_t>(31);

// HAP enums
constexpr std::uint8_t kHeaterCoolerAuto = 0;
constexpr std::uint8_t kHeaterCoolerHeat = 1;
constexpr std::uint8_t kHeaterCoolerCool = 2;
constexpr std::uint8_t kCurrentInactive = 0;
constexpr std::uint8_t kCurrentIdle = 1;
constexpr std::uint8_t kCurrentHeating = 2;
constexpr std::uint8_t kCurrentCooling = 3;
constexpr std::uint8_t kPositionStopped = 2;
constexpr std::uint8_t kInputSourceHdmi = 3;

/// The esp-homekit API takes `char*` for strings it only reads (and copies).
char* cstr(const char* s)
{
    return const_cast<char*>(s);
}

hap_char_t* makeUint8(const char* uuid, std::uint16_t perms, std::uint8_t value)
{
    return hap_char_uint8_create(cstr(uuid), perms, value);
}

hap_char_t* makeUint32(const char* uuid, std::uint16_t perms, std::uint32_t value)
{
    return hap_char_uint32_create(cstr(uuid), perms, value);
}

hap_char_t* makeString(const char* uuid, std::uint16_t perms, const std::string& value)
{
    return hap_char_string_create(cstr(uuid), perms, cstr(value.c_str()));
}

void setU8(hap_char_t* hc, std::uint32_t value)
{
    if (hc != nullptr) {
        hap_val_t v{};
        v.u = value;
        hap_char_update_val(hc, &v);
    }
}

void setBool(hap_char_t* hc, bool value)
{
    if (hc != nullptr) {
        hap_val_t v{};
        v.b = value;
        hap_char_update_val(hc, &v);
    }
}

void setFloat(hap_char_t* hc, float value)
{
    if (hc != nullptr) {
        hap_val_t v{};
        v.f = value;
        hap_char_update_val(hc, &v);
    }
}

void setInt(hap_char_t* hc, int value)
{
    if (hc != nullptr) {
        hap_val_t v{};
        v.i = value;
        hap_char_update_val(hc, &v);
    }
}

bool hasTrigger(const Device& d, ActionId a)
{
    const auto it = d.triggers.find(a);
    return it != d.triggers.end() && !it->second.empty();
}

const LevelBinding* levelBinding(const Device& d, ActionId a)
{
    const auto it = d.levels.find(a);
    return it == d.levels.end() || it->second.levels.empty() ? nullptr : &it->second;
}

/// Slider step for evenly spaced levels starting at one step (25/50/75/100 → 25),
/// so Home shows exactly the stops the device has. 1 otherwise.
int sliderStep(const LevelBinding& b)
{
    const int step = b.levels.front().value;
    for (std::size_t i = 0; i < b.levels.size(); ++i) {
        if (b.levels[i].value != step * static_cast<int>(i + 1)) {
            return 1;
        }
    }
    return step;
}

std::optional<ActionId> remoteKeyAction(std::uint32_t key)
{
    switch (key) {
    case 4: return ActionId::KeyUp;
    case 5: return ActionId::KeyDown;
    case 6: return ActionId::KeyLeft;
    case 7: return ActionId::KeyRight;
    case 8: return ActionId::KeySelect;
    case 9: return ActionId::KeyBack;
    case 11: return ActionId::KeyPlayPause;
    case 15: return ActionId::KeyInfo;
    default: return std::nullopt;
    }
}

/// Everything that decides which services and characteristics an accessory has.
/// When this changes the accessory is rebuilt; otherwise only values are updated.
std::string shapeOf(const Device& d)
{
    std::string s = std::format("{}|{}|", toKey(d.type), d.name);
    for (const ActionSpec& spec : actionsFor(d.type)) {
        if (spec.kind == ActionKind::Level) {
            if (const LevelBinding* b = levelBinding(d, spec.id)) {
                s += std::format("{}:{}-{}/{},", spec.key, b->levels.front().value, b->levels.back().value, sliderStep(*b));
            }
        } else if (hasTrigger(d, spec.id)) {
            s += std::format("{},", spec.key);
        }
    }
    return s;
}

std::uint8_t heaterCoolerTarget(const std::optional<ActionId>& mode)
{
    if (mode == ActionId::ModeHeat) return kHeaterCoolerHeat;
    if (mode == ActionId::ModeCool) return kHeaterCoolerCool;
    return kHeaterCoolerAuto;
}

std::uint8_t heaterCoolerCurrent(const AssumedState& s)
{
    if (!s.on) return kCurrentInactive;
    if (s.mode == ActionId::ModeHeat) return kCurrentHeating;
    if (s.mode == ActionId::ModeCool) return kCurrentCooling;
    return kCurrentIdle;
}

int levelOr(const AssumedState& s, ActionId a, int fallback)
{
    const auto it = s.levels.find(a);
    return it == s.levels.end() ? fallback : it->second;
}

} // namespace

/// Per-device HAP objects. Characteristic pointers are null when not exposed.
struct HomeKitBridge::Accessory {
    HomeKitBridge* owner = nullptr;
    DeviceId id;
    std::string shape;
    hap_acc_t* acc = nullptr;
    int aid = 0;

    hap_char_t* power = nullptr; // Active (uint8) or On (bool)
    bool powerIsBool = false;
    hap_char_t* speed = nullptr;
    hap_char_t* swing = nullptr;
    hap_char_t* targetMode = nullptr;
    hap_char_t* currentMode = nullptr;
    hap_char_t* currentTemp = nullptr;
    hap_char_t* coolThreshold = nullptr;
    hap_char_t* heatThreshold = nullptr;
    hap_char_t* brightness = nullptr;
    hap_char_t* targetPosition = nullptr;
    hap_char_t* currentPosition = nullptr;
    hap_char_t* positionState = nullptr;
    hap_char_t* holdPosition = nullptr;
    hap_char_t* activeIdentifier = nullptr;
    hap_char_t* remoteKey = nullptr;
    hap_char_t* mute = nullptr;
    hap_char_t* volumeSelector = nullptr;
};

Result<std::unique_ptr<HomeKitBridge>> HomeKitBridge::start(DeviceRegistry& registry, const Config& config)
{
    if (hap_init(HAP_TRANSPORT_WIFI) != HAP_SUCCESS) {
        return fail(ErrorCode::Io, "hap_init failed");
    }

    std::unique_ptr<HomeKitBridge> bridge(new HomeKitBridge(registry, config));

    hap_acc_cfg_t cfg{};
    cfg.name = cstr(bridge->config_.name.c_str());
    cfg.manufacturer = cstr(kManufacturer);
    cfg.model = cstr("RedBridge IR");
    cfg.serial_num = cstr(bridge->config_.serialNumber.c_str());
    cfg.fw_rev = cstr(bridge->config_.firmwareVersion.c_str());
    cfg.pv = cstr(kProtocolVersion);
    cfg.identify_routine = &HomeKitBridge::onIdentify;
    cfg.cid = HAP_CID_BRIDGE;
    hap_acc_t* root = hap_acc_create(&cfg);
    if (root == nullptr) {
        return fail(ErrorCode::Io, "cannot create bridge accessory");
    }
    hap_acc_add_wifi_transport_service(root, 0);
    hap_add_accessory(root);

    {
        std::lock_guard lock(bridge->mutex_);
        for (const Device& d : registry.list()) {
            bridge->addLocked(d);
        }
    }

    hap_set_setup_code(bridge->config_.setupCode.c_str());
    hap_set_setup_id(bridge->config_.setupId.c_str());
    if (hap_start() != HAP_SUCCESS) {
        return fail(ErrorCode::Io, "hap_start failed");
    }
    ESP_LOGI(kTag, "HomeKit bridge started with %u accessories, %d controllers paired",
             static_cast<unsigned>(bridge->accessories_.size()), hap_get_paired_controller_count());
    return bridge;
}

HomeKitBridge::HomeKitBridge(DeviceRegistry& registry, Config config)
    : registry_(registry), config_(std::move(config))
{
}

HomeKitBridge::~HomeKitBridge() = default;

int HomeKitBridge::pairedControllers() const
{
    return hap_get_paired_controller_count();
}

std::string HomeKitBridge::setupPayload() const
{
    char* payload = esp_hap_get_setup_payload(cstr(config_.setupCode.c_str()), cstr(config_.setupId.c_str()), false,
                                              HAP_CID_BRIDGE);
    if (payload == nullptr) {
        return {};
    }
    std::string out(payload);
    free(payload);
    return out;
}

void HomeKitBridge::onRegistryChange(DeviceRegistry::Change change, const Device& device)
{
    std::lock_guard lock(mutex_);
    switch (change) {
    case DeviceRegistry::Change::Added:
        addLocked(device);
        hap_update_config_number();
        break;
    case DeviceRegistry::Change::Removed:
        removeLocked(device.id);
        hap_update_config_number();
        break;
    case DeviceRegistry::Change::Updated: {
        const auto it = accessories_.find(device.id);
        if (it != accessories_.end() && it->second->shape == shapeOf(device)) {
            reflectState(*it->second, device);
            break;
        }
        removeLocked(device.id);
        addLocked(device);
        hap_update_config_number();
        break;
    }
    case DeviceRegistry::Change::StateChanged: {
        const auto it = accessories_.find(device.id);
        if (it != accessories_.end()) {
            reflectState(*it->second, device);
        }
        break;
    }
    }
}

void HomeKitBridge::addLocked(const Device& d)
{
    auto acc = std::make_unique<Accessory>();
    acc->owner = this;
    acc->id = d.id;
    acc->shape = shapeOf(d);

    hap_acc_cfg_t cfg{};
    cfg.name = cstr(d.name.c_str());
    cfg.manufacturer = cstr(kManufacturer);
    cfg.model = cstr(std::string(toKey(d.type)).c_str());
    cfg.serial_num = cstr(d.id.c_str());
    cfg.fw_rev = cstr(config_.firmwareVersion.c_str());
    cfg.pv = cstr(kProtocolVersion);
    cfg.identify_routine = &HomeKitBridge::onIdentify;
    cfg.cid = HAP_CID_BRIDGE;
    acc->acc = hap_acc_create(&cfg);
    if (acc->acc == nullptr) {
        ESP_LOGE(kTag, "cannot create accessory for %s", d.id.c_str());
        return;
    }

    const auto rw = static_cast<std::uint16_t>(HAP_CHAR_PERM_PR | HAP_CHAR_PERM_PW | HAP_CHAR_PERM_EV);
    const auto ro = static_cast<std::uint16_t>(HAP_CHAR_PERM_PR | HAP_CHAR_PERM_EV);
    const auto wo = static_cast<std::uint16_t>(HAP_CHAR_PERM_PW);
    const AssumedState& st = d.state;
    hap_serv_t* primary = nullptr;

    switch (d.type) {
    case AccessoryType::Fan: {
        primary = hap_serv_fan_v2_create(st.on ? 1 : 0);
        acc->power = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_ACTIVE);
        if (const LevelBinding* b = levelBinding(d, ActionId::Speed)) {
            acc->speed = hap_char_rotation_speed_create(static_cast<float>(levelOr(st, ActionId::Speed, 0)));
            hap_char_float_set_constraints(acc->speed, 0, 100, static_cast<float>(sliderStep(*b)));
            hap_serv_add_char(primary, acc->speed);
        }
        if (hasTrigger(d, ActionId::SwingOn) || hasTrigger(d, ActionId::SwingOff)) {
            acc->swing = hap_char_swing_mode_create(st.swing ? 1 : 0);
            hap_serv_add_char(primary, acc->swing);
        }
        break;
    }
    case AccessoryType::AirConditioner: {
        const LevelBinding* temp = levelBinding(d, ActionId::TargetTemperature);
        const float t = static_cast<float>(levelOr(st, ActionId::TargetTemperature, temp ? temp->levels.front().value : 22));
        primary = hap_serv_heater_cooler_create(st.on ? 1 : 0, t, heaterCoolerCurrent(st), heaterCoolerTarget(st.mode));
        acc->power = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_ACTIVE);
        acc->currentTemp = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_CURRENT_TEMPERATURE);
        acc->currentMode = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_CURRENT_HEATER_COOLER_STATE);
        acc->targetMode = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE);
        // Offer only the modes that have an IR binding.
        std::vector<std::uint8_t> modes;
        if (hasTrigger(d, ActionId::ModeAuto)) modes.push_back(kHeaterCoolerAuto);
        if (hasTrigger(d, ActionId::ModeHeat)) modes.push_back(kHeaterCoolerHeat);
        if (hasTrigger(d, ActionId::ModeCool)) modes.push_back(kHeaterCoolerCool);
        if (!modes.empty()) {
            hap_char_add_valid_vals(acc->targetMode, modes.data(), modes.size());
        }
        if (temp != nullptr) {
            // A single IR setpoint serves both thresholds; Home shows whichever the mode uses.
            const auto lo = static_cast<float>(temp->levels.front().value);
            const auto hi = static_cast<float>(temp->levels.back().value);
            acc->coolThreshold = hap_char_cooling_threshold_temperature_create(t);
            acc->heatThreshold = hap_char_heating_threshold_temperature_create(t);
            hap_char_float_set_constraints(acc->coolThreshold, lo, hi, 1);
            hap_char_float_set_constraints(acc->heatThreshold, lo, hi, 1);
            hap_serv_add_char(primary, acc->coolThreshold);
            hap_serv_add_char(primary, acc->heatThreshold);
        }
        if (hasTrigger(d, ActionId::SwingOn) || hasTrigger(d, ActionId::SwingOff)) {
            acc->swing = hap_char_swing_mode_create(st.swing ? 1 : 0);
            hap_serv_add_char(primary, acc->swing);
        }
        break;
    }
    case AccessoryType::Light: {
        primary = hap_serv_lightbulb_create(st.on);
        acc->power = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_ON);
        acc->powerIsBool = true;
        if (const LevelBinding* b = levelBinding(d, ActionId::Brightness)) {
            acc->brightness = hap_char_brightness_create(levelOr(st, ActionId::Brightness, 100));
            hap_char_int_set_constraints(acc->brightness, 0, 100, sliderStep(*b));
            hap_serv_add_char(primary, acc->brightness);
        }
        break;
    }
    case AccessoryType::Switch: {
        primary = hap_serv_switch_create(st.on);
        acc->power = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_ON);
        acc->powerIsBool = true;
        break;
    }
    case AccessoryType::WindowCovering: {
        const std::uint8_t pos = st.open ? 100 : 0;
        primary = hap_serv_window_covering_create(pos, pos, kPositionStopped);
        acc->targetPosition = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_TARGET_POSITION);
        acc->currentPosition = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_CURRENT_POSITION);
        acc->positionState = hap_serv_get_char_by_uuid(primary, HAP_CHAR_UUID_POSITION_STATE);
        if (hasTrigger(d, ActionId::Stop)) {
            acc->holdPosition = hap_char_hold_position_create(false);
            hap_serv_add_char(primary, acc->holdPosition);
        }
        break;
    }
    case AccessoryType::Television: {
        primary = hap_serv_create(cstr(kServTelevision));
        acc->power = hap_char_active_create(st.on ? 1 : 0);
        hap_serv_add_char(primary, acc->power);
        acc->activeIdentifier = makeUint32(kCharActiveIdentifier, rw, static_cast<std::uint32_t>(st.input ? inputNumber(*st.input) : 0));
        hap_serv_add_char(primary, acc->activeIdentifier);
        hap_serv_add_char(primary, makeString(kCharConfiguredName, rw, d.name));
        hap_serv_add_char(primary, makeUint8(kCharSleepDiscoveryMode, ro, 1));
        acc->remoteKey = makeUint8(kCharRemoteKey, wo, 0);
        hap_serv_add_char(primary, acc->remoteKey);
        hap_serv_mark_primary(primary);

        for (const ActionId input : {ActionId::Input1, ActionId::Input2, ActionId::Input3, ActionId::Input4}) {
            if (!hasTrigger(d, input)) {
                continue;
            }
            const std::string label(specOf(input).label);
            hap_serv_t* source = hap_serv_create(cstr(kServInputSource));
            hap_serv_add_char(source, hap_char_name_create(cstr(label.c_str())));
            hap_serv_add_char(source, makeString(kCharConfiguredName, rw, label));
            hap_serv_add_char(source, makeUint8(kCharInputSourceType, ro, kInputSourceHdmi));
            hap_serv_add_char(source, hap_char_is_configured_create(1));
            hap_serv_add_char(source, makeUint8(kCharCurrentVisibilityState, ro, 0));
            hap_serv_add_char(source, makeUint32(kCharIdentifier, HAP_CHAR_PERM_PR, static_cast<std::uint32_t>(inputNumber(input))));
            hap_acc_add_serv(acc->acc, source);
            hap_serv_link_serv(primary, source);
        }
        if (hasTrigger(d, ActionId::VolumeUp) || hasTrigger(d, ActionId::VolumeDown) || hasTrigger(d, ActionId::Mute)) {
            hap_serv_t* speaker = hap_serv_create(cstr(kServTelevisionSpeaker));
            acc->mute = hap_char_bool_create(cstr(kCharMute), rw, false);
            hap_serv_add_char(speaker, acc->mute);
            hap_serv_add_char(speaker, hap_char_active_create(1));
            hap_serv_add_char(speaker, makeUint8(kCharVolumeControlType, ro, 1)); // relative
            acc->volumeSelector = makeUint8(kCharVolumeSelector, wo, 0);
            hap_serv_add_char(speaker, acc->volumeSelector);
            hap_serv_set_priv(speaker, acc.get());
            hap_serv_set_write_cb(speaker, &HomeKitBridge::onWrite);
            hap_acc_add_serv(acc->acc, speaker);
            hap_serv_link_serv(primary, speaker);
        }
        break;
    }
    }

    if (d.type != AccessoryType::Television) {
        hap_serv_add_char(primary, hap_char_name_create(cstr(d.name.c_str())));
    }
    hap_serv_set_priv(primary, acc.get());
    hap_serv_set_write_cb(primary, &HomeKitBridge::onWrite);
    hap_acc_add_serv(acc->acc, primary);

    acc->aid = hap_get_unique_aid(d.id.c_str()); // keyed by id, so renames keep Home's room and scenes
    hap_add_bridged_accessory(acc->acc, acc->aid);
    accessories_[d.id] = std::move(acc);
}

void HomeKitBridge::removeLocked(const DeviceId& id)
{
    const auto it = accessories_.find(id);
    if (it == accessories_.end()) {
        return;
    }
    if (it->second->acc != nullptr) {
        hap_remove_bridged_accessory(it->second->acc);
        hap_acc_delete(it->second->acc);
    }
    accessories_.erase(it);
}

void HomeKitBridge::reflectState(Accessory& acc, const Device& d)
{
    const AssumedState& st = d.state;
    if (acc.powerIsBool) {
        setBool(acc.power, st.on);
    } else {
        setU8(acc.power, st.on ? 1 : 0);
    }
    setU8(acc.swing, st.swing ? 1 : 0);
    if (acc.speed != nullptr) setFloat(acc.speed, static_cast<float>(levelOr(st, ActionId::Speed, 0)));
    if (acc.brightness != nullptr) setInt(acc.brightness, levelOr(st, ActionId::Brightness, 100));
    if (acc.targetMode != nullptr) {
        setU8(acc.targetMode, heaterCoolerTarget(st.mode));
        setU8(acc.currentMode, heaterCoolerCurrent(st));
    }
    if (acc.coolThreshold != nullptr) {
        const auto t = static_cast<float>(levelOr(st, ActionId::TargetTemperature, 22));
        setFloat(acc.coolThreshold, t);
        setFloat(acc.heatThreshold, t);
        setFloat(acc.currentTemp, t); // no sensor: report the setpoint
    }
    if (acc.targetPosition != nullptr) {
        setU8(acc.targetPosition, st.open ? 100 : 0);
        setU8(acc.currentPosition, st.open ? 100 : 0);
    }
    if (acc.activeIdentifier != nullptr) {
        setU8(acc.activeIdentifier, static_cast<std::uint32_t>(st.input ? inputNumber(*st.input) : 0));
    }
}

int HomeKitBridge::onWrite(hap_write_data_t writes[], int count, void* servicePriv, void*)
{
    auto* acc = static_cast<Accessory*>(servicePriv);
    std::lock_guard lock(acc->owner->mutex_);
    int result = HAP_SUCCESS;
    for (int i = 0; i < count; ++i) {
        if (acc->owner->handleWrite(*acc, writes[i]) != HAP_SUCCESS) {
            result = HAP_FAIL;
        }
    }
    return result;
}

int HomeKitBridge::handleWrite(Accessory& acc, hap_write_data_t& w)
{
    hap_val_t value = w.val;
    std::optional<Request> request;
    hap_char_t* hc = w.hc;

    if (hc == acc.power) {
        request = SetPower{acc.powerIsBool ? value.b : value.u != 0};
    } else if (hc == acc.speed || hc == acc.brightness) {
        const int level = hc == acc.speed ? static_cast<int>(std::lround(value.f)) : value.i;
        // Home sends 0 together with Active/On = 0; the power write handles that.
        if (level > 0) {
            request = SetLevel{hc == acc.speed ? ActionId::Speed : ActionId::Brightness, level};
        }
    } else if (hc == acc.swing) {
        request = Trigger{value.u != 0 ? ActionId::SwingOn : ActionId::SwingOff};
    } else if (hc == acc.targetMode) {
        request = Trigger{value.u == kHeaterCoolerHeat   ? ActionId::ModeHeat
                          : value.u == kHeaterCoolerCool ? ActionId::ModeCool
                                                         : ActionId::ModeAuto};
    } else if (hc == acc.coolThreshold || hc == acc.heatThreshold) {
        request = SetLevel{ActionId::TargetTemperature, static_cast<int>(std::lround(value.f))};
    } else if (hc == acc.targetPosition) {
        request = SetPower{value.u >= 50};
        value.u = value.u >= 50 ? 100 : 0; // IR blinds only know fully open or closed
    } else if (hc == acc.holdPosition) {
        if (value.b) request = Trigger{ActionId::Stop};
    } else if (hc == acc.activeIdentifier) {
        static constexpr ActionId kInputs[] = {ActionId::Input1, ActionId::Input2, ActionId::Input3, ActionId::Input4};
        if (value.u >= 1 && value.u <= 4) request = Trigger{kInputs[value.u - 1]};
    } else if (hc == acc.remoteKey) {
        if (const auto key = remoteKeyAction(value.u)) request = Trigger{*key};
    } else if (hc == acc.volumeSelector) {
        request = Trigger{value.u == 0 ? ActionId::VolumeUp : ActionId::VolumeDown};
    } else if (hc == acc.mute) {
        request = Trigger{ActionId::Mute};
    } else {
        *w.status = HAP_STATUS_SUCCESS; // e.g. ConfiguredName: accept and store
        hap_char_update_val(hc, &value);
        return HAP_SUCCESS;
    }

    if (request) {
        auto plan = registry_.perform(acc.id, *request, DeviceRegistry::Origin::HomeKit);
        if (!plan) {
            ESP_LOGW(kTag, "%s: %s", acc.id.c_str(), plan.error().message.c_str());
            *w.status = plan.error().code == ErrorCode::Busy ? HAP_STATUS_RES_BUSY : HAP_STATUS_VAL_INVALID;
            return HAP_FAIL;
        }
        // Show the level the device actually went to, not the raw slider position.
        if (plan->appliedLevel) {
            if (hc == acc.brightness) value.i = *plan->appliedLevel;
            else value.f = static_cast<float>(*plan->appliedLevel);
        }
    }
    *w.status = HAP_STATUS_SUCCESS;
    if (hc != acc.remoteKey && hc != acc.volumeSelector) { // write-only: nothing to store
        hap_char_update_val(hc, &value);
    }
    // Keep derived characteristics in step (current position, AC current state, ...).
    if (hc == acc.targetPosition) setU8(acc.currentPosition, value.u);
    if (hc == acc.coolThreshold || hc == acc.heatThreshold) {
        setFloat(acc.coolThreshold, value.f);
        setFloat(acc.heatThreshold, value.f);
        setFloat(acc.currentTemp, value.f);
    }
    if (acc.currentMode != nullptr && (hc == acc.power || hc == acc.targetMode)) {
        if (const auto d = registry_.get(acc.id)) setU8(acc.currentMode, heaterCoolerCurrent(d->state));
    }
    return HAP_SUCCESS;
}

int HomeKitBridge::onIdentify(hap_acc_t*)
{
    ESP_LOGI(kTag, "identify requested");
    return HAP_SUCCESS;
}

} // namespace rb
