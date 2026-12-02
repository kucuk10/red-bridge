//! Publishes every device as a bridged HomeKit accessory (esp-homekit-sdk) and turns Home app
//! writes into registry requests. Only characteristics that have an IR binding are exposed,
//! so Home never shows a control that would do nothing.

use std::collections::BTreeMap;
use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::ptr::{self, null_mut};
use std::sync::{Mutex, MutexGuard, OnceLock, PoisonError};

use esp_idf_svc::sys::ffi::{self, hap_acc_t, hap_char_t, hap_serv_t, hap_val_t, hap_write_data_t};
use log::{error, info, warn};
use redbridge_core::{
    AccessoryType, ActionId, ActionKind, AssumedState, Device, DeviceId, ErrorCode, LevelBinding, Request, Result, fail,
};

use crate::registry::{Change, DeviceRegistry, Origin};

const MANUFACTURER: &CStr = c"RedBridge";
const PROTOCOL_VERSION: &CStr = c"1.1.0";

const HAP_SUCCESS: c_int = 0;
const HAP_FAIL: c_int = -1;
const HAP_TRANSPORT_WIFI: u32 = 0x01;
const HAP_CID_BRIDGE: u32 = 2;
const HAP_STATUS_SUCCESS: i32 = 0;
const HAP_STATUS_RES_BUSY: i32 = -70403;
const HAP_STATUS_VAL_INVALID: i32 = -70410;
const PERM_PR: u16 = 1 << 0;
const PERM_PW: u16 = 1 << 1;
const PERM_EV: u16 = 1 << 2;
const RW: u16 = PERM_PR | PERM_PW | PERM_EV;
const RO: u16 = PERM_PR | PERM_EV;
const WO: u16 = PERM_PW;

// Characteristic UUIDs (hap_apple_chars.h)
const CHAR_ON: &CStr = c"25";
const CHAR_ACTIVE: &CStr = c"B0";
const CHAR_CURRENT_TEMPERATURE: &CStr = c"11";
const CHAR_CURRENT_HEATER_COOLER_STATE: &CStr = c"B1";
const CHAR_TARGET_HEATER_COOLER_STATE: &CStr = c"B2";
const CHAR_TARGET_POSITION: &CStr = c"7C";
const CHAR_CURRENT_POSITION: &CStr = c"6D";
const CHAR_POSITION_STATE: &CStr = c"72";

// Television profile UUIDs that esp_hap_apple_profiles has no helpers for.
const SERV_TELEVISION: &CStr = c"D8";
const SERV_INPUT_SOURCE: &CStr = c"D9";
const SERV_TELEVISION_SPEAKER: &CStr = c"113";
const CHAR_ACTIVE_IDENTIFIER: &CStr = c"E7";
const CHAR_CONFIGURED_NAME: &CStr = c"E3";
const CHAR_SLEEP_DISCOVERY_MODE: &CStr = c"E8";
const CHAR_REMOTE_KEY: &CStr = c"E1";
const CHAR_IDENTIFIER: &CStr = c"E6";
const CHAR_INPUT_SOURCE_TYPE: &CStr = c"DB";
const CHAR_CURRENT_VISIBILITY_STATE: &CStr = c"135";
const CHAR_MUTE: &CStr = c"11A";
const CHAR_VOLUME_CONTROL_TYPE: &CStr = c"E9";
const CHAR_VOLUME_SELECTOR: &CStr = c"EA";

// HAP enums
const HEATER_COOLER_AUTO: u8 = 0;
const HEATER_COOLER_HEAT: u8 = 1;
const HEATER_COOLER_COOL: u8 = 2;
const CURRENT_INACTIVE: u8 = 0;
const CURRENT_IDLE: u8 = 1;
const CURRENT_HEATING: u8 = 2;
const CURRENT_COOLING: u8 = 3;
const POSITION_STOPPED: u8 = 2;
const INPUT_SOURCE_HDMI: u8 = 3;

#[derive(Debug, Clone)]
pub struct Config {
    pub name: String,
    pub serial_number: String,
    pub firmware_version: String,
    /// "XXX-XX-XXX"
    pub setup_code: String,
    /// 4 characters, used in the QR payload
    pub setup_id: String,
}

/// The esp-homekit API takes `char*` for strings it only reads (and copies).
fn cstr(s: &CStr) -> *mut c_char {
    s.as_ptr().cast_mut()
}

/// Interior NULs cannot occur in validated names; drop them rather than fail.
fn cstring(s: &str) -> CString {
    CString::new(s.replace('\0', "")).unwrap_or_default()
}

fn zero_val() -> hap_val_t {
    // SAFETY: hap_val_t is a plain C union; all-zero is a valid value of every member.
    unsafe { std::mem::zeroed() }
}

fn update(hc: *mut hap_char_t, mut v: hap_val_t) {
    if !hc.is_null() {
        unsafe { ffi::hap_char_update_val(hc, &mut v) };
    }
}

fn set_u32(hc: *mut hap_char_t, value: u32) {
    let mut v = zero_val();
    v.u = value;
    update(hc, v);
}

fn set_bool(hc: *mut hap_char_t, value: bool) {
    let mut v = zero_val();
    v.b = value;
    update(hc, v);
}

fn set_float(hc: *mut hap_char_t, value: f32) {
    let mut v = zero_val();
    v.f = value;
    update(hc, v);
}

fn set_int(hc: *mut hap_char_t, value: i32) {
    let mut v = zero_val();
    v.i = value;
    update(hc, v);
}

/// Slider step for evenly spaced levels starting at one step (25/50/75/100 → 25),
/// so Home shows exactly the stops the device has. 1 otherwise.
fn slider_step(b: &LevelBinding) -> i32 {
    let step = b.levels[0].value;
    let even = b.levels.iter().enumerate().all(|(i, l)| l.value == step * (i as i32 + 1));
    if even { step } else { 1 }
}

fn remote_key_action(key: u32) -> Option<ActionId> {
    Some(match key {
        4 => ActionId::KeyUp,
        5 => ActionId::KeyDown,
        6 => ActionId::KeyLeft,
        7 => ActionId::KeyRight,
        8 => ActionId::KeySelect,
        9 => ActionId::KeyBack,
        11 => ActionId::KeyPlayPause,
        15 => ActionId::KeyInfo,
        _ => return None,
    })
}

/// Everything that decides which services and characteristics an accessory has.
/// When this changes the accessory is rebuilt; otherwise only values are updated.
fn shape_of(d: &Device) -> String {
    let mut s = format!("{}|{}|", d.kind.key(), d.name);
    for spec in d.kind.actions() {
        if spec.kind == ActionKind::Level {
            if let Some(b) = d.level_binding(spec.id) {
                let (lo, hi) = (b.levels[0].value, b.levels[b.levels.len() - 1].value);
                s += &format!("{}:{lo}-{hi}/{},", spec.key, slider_step(b));
            }
        } else if d.has_trigger(spec.id) {
            s += &format!("{},", spec.key);
        }
    }
    s
}

fn heater_cooler_target(mode: Option<ActionId>) -> u8 {
    match mode {
        Some(ActionId::ModeHeat) => HEATER_COOLER_HEAT,
        Some(ActionId::ModeCool) => HEATER_COOLER_COOL,
        _ => HEATER_COOLER_AUTO,
    }
}

fn heater_cooler_current(s: &AssumedState) -> u8 {
    match s.mode {
        _ if !s.on => CURRENT_INACTIVE,
        Some(ActionId::ModeHeat) => CURRENT_HEATING,
        Some(ActionId::ModeCool) => CURRENT_COOLING,
        _ => CURRENT_IDLE,
    }
}

fn level_or(s: &AssumedState, action: ActionId, fallback: i32) -> i32 {
    s.levels.get(&action).copied().unwrap_or(fallback)
}

fn input_number(s: &AssumedState) -> u32 {
    s.input.map_or(0, ActionId::input_number)
}

/// Per-device HAP objects. Characteristic pointers are null when not exposed.
struct Accessory {
    id: DeviceId,
    shape: String,
    acc: *mut hap_acc_t,

    /// Active (uint8) or On (bool)
    power: *mut hap_char_t,
    power_is_bool: bool,
    speed: *mut hap_char_t,
    swing: *mut hap_char_t,
    target_mode: *mut hap_char_t,
    current_mode: *mut hap_char_t,
    current_temp: *mut hap_char_t,
    cool_threshold: *mut hap_char_t,
    heat_threshold: *mut hap_char_t,
    brightness: *mut hap_char_t,
    target_position: *mut hap_char_t,
    current_position: *mut hap_char_t,
    position_state: *mut hap_char_t,
    hold_position: *mut hap_char_t,
    active_identifier: *mut hap_char_t,
    remote_key: *mut hap_char_t,
    mute: *mut hap_char_t,
    volume_selector: *mut hap_char_t,
}

// The HAP objects are only touched while holding the bridge's mutex (or by HAP itself).
unsafe impl Send for Accessory {}

impl Accessory {
    fn new(d: &Device) -> Self {
        Self {
            id: d.id.clone(),
            shape: shape_of(d),
            acc: null_mut(),
            power: null_mut(),
            power_is_bool: false,
            speed: null_mut(),
            swing: null_mut(),
            target_mode: null_mut(),
            current_mode: null_mut(),
            current_temp: null_mut(),
            cool_threshold: null_mut(),
            heat_threshold: null_mut(),
            brightness: null_mut(),
            target_position: null_mut(),
            current_position: null_mut(),
            position_state: null_mut(),
            hold_position: null_mut(),
            active_identifier: null_mut(),
            remote_key: null_mut(),
            mute: null_mut(),
            volume_selector: null_mut(),
        }
    }
}

/// The one bridge, for HAP's callbacks.
static BRIDGE: OnceLock<&'static HomeKitBridge> = OnceLock::new();

pub struct HomeKitBridge {
    registry: &'static DeviceRegistry,
    config: Config,
    /// Boxed so the address handed to HAP as service private data never moves.
    accessories: Mutex<BTreeMap<DeviceId, Box<Accessory>>>,
}

impl HomeKitBridge {
    /// Builds the accessory database and starts the HAP server. Call once, after Wi-Fi is up.
    pub fn start(registry: &'static DeviceRegistry, config: Config) -> Result<&'static Self> {
        if unsafe { ffi::hap_init(HAP_TRANSPORT_WIFI as _) } != HAP_SUCCESS {
            return fail(ErrorCode::Io, "hap_init failed");
        }
        let bridge: &'static Self =
            Box::leak(Box::new(Self { registry, config, accessories: Mutex::new(BTreeMap::new()) }));
        if BRIDGE.set(bridge).is_err() {
            return fail(ErrorCode::Conflict, "HomeKit is already running");
        }

        let name = cstring(&bridge.config.name);
        let serial = cstring(&bridge.config.serial_number);
        let firmware = cstring(&bridge.config.firmware_version);
        let mut cfg = ffi::hap_acc_cfg_t {
            name: name.as_ptr().cast_mut(),
            model: cstr(c"RedBridge IR"),
            manufacturer: cstr(MANUFACTURER),
            serial_num: serial.as_ptr().cast_mut(),
            fw_rev: firmware.as_ptr().cast_mut(),
            hw_rev: null_mut(),
            pv: cstr(PROTOCOL_VERSION),
            cid: HAP_CID_BRIDGE as _,
            identify_routine: Some(on_identify),
        };
        let root = unsafe { ffi::hap_acc_create(&mut cfg) };
        if root.is_null() {
            return fail(ErrorCode::Io, "cannot create bridge accessory");
        }
        unsafe {
            ffi::hap_acc_add_wifi_transport_service(root, 0);
            ffi::hap_add_accessory(root);
        }

        {
            let mut accessories = bridge.lock();
            for d in registry.list() {
                bridge.add_locked(&mut accessories, &d);
            }
        }

        let code = cstring(&bridge.config.setup_code);
        let id = cstring(&bridge.config.setup_id);
        unsafe {
            ffi::hap_set_setup_code(code.as_ptr());
            ffi::hap_set_setup_id(id.as_ptr());
        }
        if unsafe { ffi::hap_start() } != HAP_SUCCESS {
            return fail(ErrorCode::Io, "hap_start failed");
        }
        info!(
            "HomeKit bridge started with {} accessories, {} controllers paired",
            bridge.lock().len(),
            bridge.paired_controllers()
        );
        Ok(bridge)
    }

    fn lock(&self) -> MutexGuard<'_, BTreeMap<DeviceId, Box<Accessory>>> {
        self.accessories.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn paired_controllers(&self) -> i32 {
        unsafe { ffi::hap_get_paired_controller_count() }
    }

    pub fn setup_code(&self) -> &str {
        &self.config.setup_code
    }

    /// The "X-HM://..." payload to encode in the pairing QR code.
    pub fn setup_payload(&self) -> String {
        let code = cstring(&self.config.setup_code);
        let id = cstring(&self.config.setup_id);
        let payload = unsafe {
            ffi::esp_hap_get_setup_payload(code.as_ptr().cast_mut(), id.as_ptr().cast_mut(), false, HAP_CID_BRIDGE as _)
        };
        if payload.is_null() {
            return String::new();
        }
        let out = unsafe { CStr::from_ptr(payload) }.to_string_lossy().into_owned();
        unsafe { esp_idf_svc::sys::free(payload.cast()) };
        out
    }

    /// Registry listener: keeps the accessory database in step with device changes.
    pub fn on_registry_change(&self, change: Change, device: &Device) {
        let mut accessories = self.lock();
        match change {
            Change::Added => {
                self.add_locked(&mut accessories, device);
                unsafe { ffi::hap_update_config_number() };
            }
            Change::Removed => {
                remove_locked(&mut accessories, &device.id);
                unsafe { ffi::hap_update_config_number() };
            }
            Change::Updated => {
                if let Some(acc) = accessories.get(&device.id)
                    && acc.shape == shape_of(device)
                {
                    reflect_state(acc, device);
                    return;
                }
                remove_locked(&mut accessories, &device.id);
                self.add_locked(&mut accessories, device);
                unsafe { ffi::hap_update_config_number() };
            }
            Change::StateChanged => {
                if let Some(acc) = accessories.get(&device.id) {
                    reflect_state(acc, device);
                }
            }
        }
    }

    fn add_locked(&self, accessories: &mut BTreeMap<DeviceId, Box<Accessory>>, d: &Device) {
        let mut acc = Box::new(Accessory::new(d));

        let name = cstring(&d.name);
        let model = cstring(d.kind.key());
        let serial = cstring(&d.id);
        let firmware = cstring(&self.config.firmware_version);
        let mut cfg = ffi::hap_acc_cfg_t {
            name: name.as_ptr().cast_mut(),
            model: model.as_ptr().cast_mut(),
            manufacturer: cstr(MANUFACTURER),
            serial_num: serial.as_ptr().cast_mut(),
            fw_rev: firmware.as_ptr().cast_mut(),
            hw_rev: null_mut(),
            pv: cstr(PROTOCOL_VERSION),
            cid: HAP_CID_BRIDGE as _,
            identify_routine: Some(on_identify),
        };
        acc.acc = unsafe { ffi::hap_acc_create(&mut cfg) };
        if acc.acc.is_null() {
            error!("cannot create accessory for {}", d.id);
            return;
        }

        // SAFETY (whole block): HAP copies the strings it is given, and every object created
        // here is attached to `acc.acc`, which owns it from then on.
        let primary = unsafe { build_services(&mut acc, d) };
        unsafe {
            if d.kind != AccessoryType::Television {
                ffi::hap_serv_add_char(primary, ffi::hap_char_name_create(name.as_ptr().cast_mut()));
            }
            ffi::hap_serv_set_priv(primary, ptr::from_mut::<Accessory>(&mut acc).cast());
            ffi::hap_serv_set_write_cb(primary, Some(on_write));
            ffi::hap_acc_add_serv(acc.acc, primary);

            // Keyed by id, so renames keep Home's room and scenes.
            let aid = ffi::hap_get_unique_aid(serial.as_ptr());
            ffi::hap_add_bridged_accessory(acc.acc, aid);
        }
        accessories.insert(d.id.clone(), acc);
    }

    fn handle_write(&self, acc: &Accessory, w: &mut hap_write_data_t) -> c_int {
        let mut value = w.val;
        let hc = w.hc;
        // SAFETY: HAP fills the union member that matches the characteristic's format,
        // which is the one read for each characteristic below.
        let (u, b, f, i) = unsafe { (value.u, value.b, value.f, value.i) };
        let mut request = None;

        if hc == acc.power {
            request = Some(Request::SetPower { on: if acc.power_is_bool { b } else { u != 0 } });
        } else if hc == acc.speed || hc == acc.brightness {
            let level = if hc == acc.speed { f.round() as i32 } else { i };
            // Home sends 0 together with Active/On = 0; the power write handles that.
            if level > 0 {
                let action = if hc == acc.speed { ActionId::Speed } else { ActionId::Brightness };
                request = Some(Request::SetLevel { action, value: level });
            }
        } else if hc == acc.swing {
            request = Some(Request::Trigger(if u != 0 { ActionId::SwingOn } else { ActionId::SwingOff }));
        } else if hc == acc.target_mode {
            request = Some(Request::Trigger(match u as u8 {
                HEATER_COOLER_HEAT => ActionId::ModeHeat,
                HEATER_COOLER_COOL => ActionId::ModeCool,
                _ => ActionId::ModeAuto,
            }));
        } else if hc == acc.cool_threshold || hc == acc.heat_threshold {
            request = Some(Request::SetLevel { action: ActionId::TargetTemperature, value: f.round() as i32 });
        } else if hc == acc.target_position {
            request = Some(Request::SetPower { on: u >= 50 });
            value.u = if u >= 50 { 100 } else { 0 }; // IR blinds only know fully open or closed
        } else if hc == acc.hold_position {
            if b {
                request = Some(Request::Trigger(ActionId::Stop));
            }
        } else if hc == acc.active_identifier {
            if (1..=4).contains(&u) {
                request = Some(Request::Trigger(ActionId::INPUTS[u as usize - 1]));
            }
        } else if hc == acc.remote_key {
            request = remote_key_action(u).map(Request::Trigger);
        } else if hc == acc.volume_selector {
            request = Some(Request::Trigger(if u == 0 { ActionId::VolumeUp } else { ActionId::VolumeDown }));
        } else if hc == acc.mute {
            request = Some(Request::Trigger(ActionId::Mute));
        } else {
            // e.g. ConfiguredName: accept and store
            unsafe {
                *w.status = HAP_STATUS_SUCCESS as _;
                ffi::hap_char_update_val(hc, &mut value);
            }
            return HAP_SUCCESS;
        }

        if let Some(request) = request {
            match self.registry.perform(&acc.id, &request, Origin::HomeKit) {
                Err(e) => {
                    warn!("{}: {e}", acc.id);
                    let status = if e.code == ErrorCode::Busy { HAP_STATUS_RES_BUSY } else { HAP_STATUS_VAL_INVALID };
                    unsafe { *w.status = status as _ };
                    return HAP_FAIL;
                }
                // Show the level the device actually went to, not the raw slider position.
                Ok(plan) => {
                    if let Some(level) = plan.applied_level {
                        if hc == acc.brightness {
                            value.i = level;
                        } else {
                            value.f = level as f32;
                        }
                    }
                }
            }
        }
        unsafe { *w.status = HAP_STATUS_SUCCESS as _ };
        if hc != acc.remote_key && hc != acc.volume_selector {
            // write-only: nothing to store
            unsafe { ffi::hap_char_update_val(hc, &mut value) };
        }
        // Keep derived characteristics in step (current position, AC current state, ...).
        if hc == acc.target_position {
            set_u32(acc.current_position, unsafe { value.u });
        }
        if hc == acc.cool_threshold || hc == acc.heat_threshold {
            let t = unsafe { value.f };
            set_float(acc.cool_threshold, t);
            set_float(acc.heat_threshold, t);
            set_float(acc.current_temp, t);
        }
        if !acc.current_mode.is_null()
            && (hc == acc.power || hc == acc.target_mode)
            && let Some(d) = self.registry.get(&acc.id)
        {
            set_u32(acc.current_mode, heater_cooler_current(&d.state).into());
        }
        HAP_SUCCESS
    }
}

/// Creates the device's primary service and any linked services, and records the
/// characteristics that writes will be matched against.
unsafe fn build_services(acc: &mut Accessory, d: &Device) -> *mut hap_serv_t {
    let st = &d.state;
    unsafe {
        let primary;
        let add_swing = |acc: &mut Accessory, primary| {
            if d.has_trigger(ActionId::SwingOn) || d.has_trigger(ActionId::SwingOff) {
                acc.swing = ffi::hap_char_swing_mode_create(st.swing.into());
                ffi::hap_serv_add_char(primary, acc.swing);
            }
        };
        match d.kind {
            AccessoryType::Fan => {
                primary = ffi::hap_serv_fan_v2_create(st.on.into());
                acc.power = ffi::hap_serv_get_char_by_uuid(primary, CHAR_ACTIVE.as_ptr());
                if let Some(b) = d.level_binding(ActionId::Speed) {
                    acc.speed = ffi::hap_char_rotation_speed_create(level_or(st, ActionId::Speed, 0) as f32);
                    ffi::hap_char_float_set_constraints(acc.speed, 0.0, 100.0, slider_step(b) as f32);
                    ffi::hap_serv_add_char(primary, acc.speed);
                }
                add_swing(acc, primary);
            }
            AccessoryType::AirConditioner => {
                let temp = d.level_binding(ActionId::TargetTemperature);
                let t = level_or(st, ActionId::TargetTemperature, temp.map_or(22, |b| b.levels[0].value)) as f32;
                primary = ffi::hap_serv_heater_cooler_create(
                    st.on.into(),
                    t,
                    heater_cooler_current(st),
                    heater_cooler_target(st.mode),
                );
                acc.power = ffi::hap_serv_get_char_by_uuid(primary, CHAR_ACTIVE.as_ptr());
                acc.current_temp = ffi::hap_serv_get_char_by_uuid(primary, CHAR_CURRENT_TEMPERATURE.as_ptr());
                acc.current_mode = ffi::hap_serv_get_char_by_uuid(primary, CHAR_CURRENT_HEATER_COOLER_STATE.as_ptr());
                acc.target_mode = ffi::hap_serv_get_char_by_uuid(primary, CHAR_TARGET_HEATER_COOLER_STATE.as_ptr());
                // Offer only the modes that have an IR binding.
                let modes: Vec<u8> = [
                    (ActionId::ModeAuto, HEATER_COOLER_AUTO),
                    (ActionId::ModeHeat, HEATER_COOLER_HEAT),
                    (ActionId::ModeCool, HEATER_COOLER_COOL),
                ]
                .into_iter()
                .filter(|(action, _)| d.has_trigger(*action))
                .map(|(_, mode)| mode)
                .collect();
                if !modes.is_empty() {
                    ffi::hap_char_add_valid_vals(acc.target_mode, modes.as_ptr(), modes.len());
                }
                if let Some(temp) = temp {
                    // A single IR setpoint serves both thresholds; Home shows whichever the mode uses.
                    let lo = temp.levels[0].value as f32;
                    let hi = temp.levels[temp.levels.len() - 1].value as f32;
                    acc.cool_threshold = ffi::hap_char_cooling_threshold_temperature_create(t);
                    acc.heat_threshold = ffi::hap_char_heating_threshold_temperature_create(t);
                    ffi::hap_char_float_set_constraints(acc.cool_threshold, lo, hi, 1.0);
                    ffi::hap_char_float_set_constraints(acc.heat_threshold, lo, hi, 1.0);
                    ffi::hap_serv_add_char(primary, acc.cool_threshold);
                    ffi::hap_serv_add_char(primary, acc.heat_threshold);
                }
                add_swing(acc, primary);
            }
            AccessoryType::Light => {
                primary = ffi::hap_serv_lightbulb_create(st.on);
                acc.power = ffi::hap_serv_get_char_by_uuid(primary, CHAR_ON.as_ptr());
                acc.power_is_bool = true;
                if let Some(b) = d.level_binding(ActionId::Brightness) {
                    acc.brightness = ffi::hap_char_brightness_create(level_or(st, ActionId::Brightness, 100));
                    ffi::hap_char_int_set_constraints(acc.brightness, 0, 100, slider_step(b));
                    ffi::hap_serv_add_char(primary, acc.brightness);
                }
            }
            AccessoryType::Switch => {
                primary = ffi::hap_serv_switch_create(st.on);
                acc.power = ffi::hap_serv_get_char_by_uuid(primary, CHAR_ON.as_ptr());
                acc.power_is_bool = true;
            }
            AccessoryType::WindowCovering => {
                let pos = if st.open { 100 } else { 0 };
                primary = ffi::hap_serv_window_covering_create(pos, pos, POSITION_STOPPED);
                acc.target_position = ffi::hap_serv_get_char_by_uuid(primary, CHAR_TARGET_POSITION.as_ptr());
                acc.current_position = ffi::hap_serv_get_char_by_uuid(primary, CHAR_CURRENT_POSITION.as_ptr());
                acc.position_state = ffi::hap_serv_get_char_by_uuid(primary, CHAR_POSITION_STATE.as_ptr());
                if d.has_trigger(ActionId::Stop) {
                    acc.hold_position = ffi::hap_char_hold_position_create(false);
                    ffi::hap_serv_add_char(primary, acc.hold_position);
                }
            }
            AccessoryType::Television => {
                primary = ffi::hap_serv_create(cstr(SERV_TELEVISION));
                acc.power = ffi::hap_char_active_create(st.on.into());
                ffi::hap_serv_add_char(primary, acc.power);
                acc.active_identifier = ffi::hap_char_uint32_create(cstr(CHAR_ACTIVE_IDENTIFIER), RW, input_number(st));
                ffi::hap_serv_add_char(primary, acc.active_identifier);
                let name = cstring(&d.name);
                ffi::hap_serv_add_char(
                    primary,
                    ffi::hap_char_string_create(cstr(CHAR_CONFIGURED_NAME), RW, name.as_ptr().cast_mut()),
                );
                ffi::hap_serv_add_char(primary, ffi::hap_char_uint8_create(cstr(CHAR_SLEEP_DISCOVERY_MODE), RO, 1));
                acc.remote_key = ffi::hap_char_uint8_create(cstr(CHAR_REMOTE_KEY), WO, 0);
                ffi::hap_serv_add_char(primary, acc.remote_key);
                ffi::hap_serv_mark_primary(primary);

                for input in ActionId::INPUTS.into_iter().filter(|&i| d.has_trigger(i)) {
                    let label = cstring(input.label());
                    let source = ffi::hap_serv_create(cstr(SERV_INPUT_SOURCE));
                    ffi::hap_serv_add_char(source, ffi::hap_char_name_create(label.as_ptr().cast_mut()));
                    ffi::hap_serv_add_char(
                        source,
                        ffi::hap_char_string_create(cstr(CHAR_CONFIGURED_NAME), RW, label.as_ptr().cast_mut()),
                    );
                    ffi::hap_serv_add_char(
                        source,
                        ffi::hap_char_uint8_create(cstr(CHAR_INPUT_SOURCE_TYPE), RO, INPUT_SOURCE_HDMI),
                    );
                    ffi::hap_serv_add_char(source, ffi::hap_char_is_configured_create(1));
                    ffi::hap_serv_add_char(
                        source,
                        ffi::hap_char_uint8_create(cstr(CHAR_CURRENT_VISIBILITY_STATE), RO, 0),
                    );
                    ffi::hap_serv_add_char(
                        source,
                        ffi::hap_char_uint32_create(cstr(CHAR_IDENTIFIER), PERM_PR, input.input_number()),
                    );
                    ffi::hap_acc_add_serv(acc.acc, source);
                    ffi::hap_serv_link_serv(primary, source);
                }
                if [ActionId::VolumeUp, ActionId::VolumeDown, ActionId::Mute].into_iter().any(|a| d.has_trigger(a)) {
                    let speaker = ffi::hap_serv_create(cstr(SERV_TELEVISION_SPEAKER));
                    acc.mute = ffi::hap_char_bool_create(cstr(CHAR_MUTE), RW, false);
                    ffi::hap_serv_add_char(speaker, acc.mute);
                    ffi::hap_serv_add_char(speaker, ffi::hap_char_active_create(1));
                    // relative
                    ffi::hap_serv_add_char(speaker, ffi::hap_char_uint8_create(cstr(CHAR_VOLUME_CONTROL_TYPE), RO, 1));
                    acc.volume_selector = ffi::hap_char_uint8_create(cstr(CHAR_VOLUME_SELECTOR), WO, 0);
                    ffi::hap_serv_add_char(speaker, acc.volume_selector);
                    ffi::hap_serv_set_priv(speaker, ptr::from_mut(acc).cast());
                    ffi::hap_serv_set_write_cb(speaker, Some(on_write));
                    ffi::hap_acc_add_serv(acc.acc, speaker);
                    ffi::hap_serv_link_serv(primary, speaker);
                }
            }
        }
        primary
    }
}

fn remove_locked(accessories: &mut BTreeMap<DeviceId, Box<Accessory>>, id: &str) {
    if let Some(acc) = accessories.remove(id)
        && !acc.acc.is_null()
    {
        unsafe {
            ffi::hap_remove_bridged_accessory(acc.acc);
            ffi::hap_acc_delete(acc.acc);
        }
    }
}

fn reflect_state(acc: &Accessory, d: &Device) {
    let st = &d.state;
    if acc.power_is_bool {
        set_bool(acc.power, st.on);
    } else {
        set_u32(acc.power, st.on.into());
    }
    set_u32(acc.swing, st.swing.into());
    if !acc.speed.is_null() {
        set_float(acc.speed, level_or(st, ActionId::Speed, 0) as f32);
    }
    if !acc.brightness.is_null() {
        set_int(acc.brightness, level_or(st, ActionId::Brightness, 100));
    }
    if !acc.target_mode.is_null() {
        set_u32(acc.target_mode, heater_cooler_target(st.mode).into());
        set_u32(acc.current_mode, heater_cooler_current(st).into());
    }
    if !acc.cool_threshold.is_null() {
        let t = level_or(st, ActionId::TargetTemperature, 22) as f32;
        set_float(acc.cool_threshold, t);
        set_float(acc.heat_threshold, t);
        set_float(acc.current_temp, t); // no sensor: report the setpoint
    }
    if !acc.target_position.is_null() {
        let pos = if st.open { 100 } else { 0 };
        set_u32(acc.target_position, pos);
        set_u32(acc.current_position, pos);
    }
    if !acc.active_identifier.is_null() {
        set_u32(acc.active_identifier, input_number(st));
    }
}

unsafe extern "C" fn on_write(
    writes: *mut hap_write_data_t,
    count: c_int,
    serv_priv: *mut c_void,
    _write_priv: *mut c_void,
) -> c_int {
    let Some(owner) = BRIDGE.get() else { return HAP_FAIL };
    let _guard = owner.lock();
    // SAFETY: serv_priv is the boxed Accessory set in add_locked. It stays valid while the
    // bridge's mutex is held, because accessories are only removed under that mutex.
    let acc = unsafe { &*serv_priv.cast::<Accessory>() };
    let writes = unsafe { std::slice::from_raw_parts_mut(writes, count.max(0) as usize) };
    let mut result = HAP_SUCCESS;
    for w in writes {
        if owner.handle_write(acc, w) != HAP_SUCCESS {
            result = HAP_FAIL;
        }
    }
    result
}

unsafe extern "C" fn on_identify(_acc: *mut hap_acc_t) -> c_int {
    info!("identify requested");
    HAP_SUCCESS
}
