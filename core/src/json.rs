//! JSON form of the model. The same shapes are used on flash and in the REST API, so the
//! web UI and a stored device file look identical. Example device:
//!
//! ```json
//! {
//!   "id": "k3f9q2ma", "name": "Living Room Fan", "room": "Living Room", "type": "fan",
//!   "skipMatchingState": true, "frameRepeat": 1,
//!   "commands": [{"id": "p8x2", "name": "Power", "signal": {"protocol": "nec", "code": "0x807F02FD"}}],
//!   "actions": {
//!     "powerOn": {"steps": [{"command": "p8x2", "repeat": 1, "waitMs": 0}]},
//!     "speed": {"mode": "perLevel", "levels": [{"value": 25, "steps": [...]}, ...]},
//!     "targetTemperature": {"mode": "stepped", "values": [16, 17, ...], "up": "...", "down": "...",
//!                           "stepWaitMs": 300, "resetFirst": true}
//!   },
//!   "state": {"on": false, "swing": false, "mode": "modeCool", "input": null, "open": false,
//!             "levels": {"speed": 50}}
//! }
//! ```

use std::collections::BTreeMap;

use serde_json::{Map, Value, json};

use crate::accessory::{AccessoryType, ActionId, ActionKind};
use crate::device::{AssumedState, Device, IrCommand, Level, LevelBinding, LevelMode, Sequence, Step, validate};
use crate::error::{Error, ErrorCode, Result, fail};
use crate::ir_signal::{DEFAULT_CARRIER_HZ, IrProtocol, IrSignal};

// ---- reading helpers ----------------------------------------------------------------------------

fn malformed<T>(message: impl Into<String>) -> Result<T> {
    fail(ErrorCode::Malformed, message)
}

fn member<'a>(obj: &'a Value, key: &str) -> Result<&'a Value> {
    obj.get(key).ok_or_else(|| Error::new(ErrorCode::Malformed, format!("missing '{key}'")))
}

fn get_string(obj: &Value, key: &str) -> Result<String> {
    match member(obj, key)? {
        Value::String(s) => Ok(s.clone()),
        _ => malformed(format!("'{key}' must be a string")),
    }
}

fn get_string_or(obj: &Value, key: &str, fallback: &str) -> String {
    obj.get(key).and_then(Value::as_str).unwrap_or(fallback).to_owned()
}

fn get_bool_or(obj: &Value, key: &str, fallback: bool) -> bool {
    obj.get(key).and_then(Value::as_bool).unwrap_or(fallback)
}

/// Integer types JSON numbers are narrowed to.
trait Integer: Copy {
    const MIN: f64;
    const MAX: f64;
    fn from_f64(v: f64) -> Self;
}

macro_rules! integer {
    ($($t:ty),*) => {$(
        impl Integer for $t {
            const MIN: f64 = <$t>::MIN as f64;
            const MAX: f64 = <$t>::MAX as f64;
            fn from_f64(v: f64) -> Self { v as $t }
        }
    )*};
}
integer!(u8, u16, u32, i32);

fn to_integer<T: Integer>(item: &Value, key: &str) -> Result<T> {
    let Some(v) = item.as_f64() else {
        return malformed(format!("'{key}' must be a number"));
    };
    if v != v.floor() || v < T::MIN || v > T::MAX {
        return malformed(format!("'{key}' is out of range"));
    }
    Ok(T::from_f64(v))
}

fn get_integer<T: Integer>(obj: &Value, key: &str) -> Result<T> {
    to_integer(member(obj, key)?, key)
}

fn get_integer_or<T: Integer>(obj: &Value, key: &str, fallback: T) -> Result<T> {
    obj.get(key).map_or(Ok(fallback), |item| to_integer(item, key))
}

fn get_array<'a>(obj: &'a Value, key: &str) -> Result<&'a Vec<Value>> {
    member(obj, key)?.as_array().ok_or_else(|| Error::new(ErrorCode::Malformed, format!("'{key}' must be an array")))
}

fn parse_hex32(text: &str) -> Result<u32> {
    let digits = text.strip_prefix("0x").or_else(|| text.strip_prefix("0X")).unwrap_or(text);
    let valid = !digits.is_empty() && digits.len() <= 8 && digits.bytes().all(|b| b.is_ascii_hexdigit());
    match u32::from_str_radix(digits, 16) {
        Ok(v) if valid => Ok(v),
        _ => malformed("code must be a 32-bit hex number like 0x807F02FD"),
    }
}

fn level_binding_from_json(node: &Value) -> Result<LevelBinding> {
    let mut b = LevelBinding::default();
    match get_string_or(node, "mode", "perLevel").as_str() {
        "perLevel" => {
            b.mode = LevelMode::PerLevel;
            for l in get_array(node, "levels")? {
                let value = get_integer(l, "value")?;
                b.levels.push(Level { value, sequence: sequence_from_json(l)? });
            }
        }
        "stepped" => {
            b.mode = LevelMode::Stepped;
            for v in get_array(node, "values")? {
                b.levels.push(Level { value: to_integer(v, "values[]")?, sequence: Sequence::default() });
            }
            b.up = get_string_or(node, "up", "");
            b.down = get_string_or(node, "down", "");
            b.step_wait_ms = get_integer_or(node, "stepWaitMs", 250)?;
            b.reset_first = get_bool_or(node, "resetFirst", true);
        }
        other => return malformed(format!("unknown level mode '{other}'")),
    }
    Ok(b)
}

fn optional_action_from_json(obj: &Value, key: &str) -> Result<Option<ActionId>> {
    match obj.get(key) {
        None | Some(Value::Null) => Ok(None),
        Some(Value::String(s)) => match ActionId::from_key(s) {
            Some(action) => Ok(Some(action)),
            None => malformed(format!("unknown action '{s}'")),
        },
        Some(_) => malformed(format!("'{key}' must be a string or null")),
    }
}

// ---- writing helpers ----------------------------------------------------------------------------

fn sequence_to_json(seq: &Sequence) -> Map<String, Value> {
    let steps: Vec<Value> =
        seq.steps.iter().map(|s| json!({"command": s.command, "repeat": s.repeat, "waitMs": s.wait_ms})).collect();
    let mut obj = Map::new();
    obj.insert("steps".into(), Value::Array(steps));
    obj
}

fn level_binding_to_json(b: &LevelBinding) -> Value {
    match b.mode {
        LevelMode::PerLevel => {
            let levels: Vec<Value> = b
                .levels
                .iter()
                .map(|l| {
                    let mut level = sequence_to_json(&l.sequence);
                    level.insert("value".into(), json!(l.value));
                    Value::Object(level)
                })
                .collect();
            json!({"mode": "perLevel", "levels": levels})
        }
        LevelMode::Stepped => {
            let values: Vec<i32> = b.levels.iter().map(|l| l.value).collect();
            json!({
                "mode": "stepped",
                "values": values,
                "up": b.up,
                "down": b.down,
                "stepWaitMs": b.step_wait_ms,
                "resetFirst": b.reset_first,
            })
        }
    }
}

fn optional_action_to_json(action: Option<ActionId>) -> Value {
    action.map_or(Value::Null, |a| Value::from(a.key()))
}

// ---- public -------------------------------------------------------------------------------------

pub fn parse(text: &[u8]) -> Result<Value> {
    serde_json::from_slice(text).map_err(|_| Error::new(ErrorCode::Malformed, "body is not valid JSON"))
}

pub fn print(node: &Value) -> String {
    node.to_string()
}

/// "0x807F02FD"
pub fn format_nec_code(code: u32) -> String {
    format!("0x{code:08X}")
}

/// `{"steps": [{"command": "...", "repeat": 1, "waitMs": 0}, ...]}`. References are not checked here.
pub fn sequence_from_json(node: &Value) -> Result<Sequence> {
    let mut seq = Sequence::default();
    for s in get_array(node, "steps")? {
        let command = get_string(s, "command")?;
        let repeat = get_integer_or(s, "repeat", 1u8)?;
        let wait_ms = get_integer_or(s, "waitMs", 0u16)?;
        seq.steps.push(Step { command, repeat, wait_ms });
    }
    Ok(seq)
}

pub fn signal_to_json(signal: &IrSignal) -> Value {
    let mut obj = Map::new();
    match signal.protocol {
        IrProtocol::Nec => {
            obj.insert("protocol".into(), "nec".into());
            obj.insert("code".into(), format_nec_code(signal.code).into());
        }
        IrProtocol::Raw => {
            obj.insert("protocol".into(), "raw".into());
            obj.insert("timings".into(), json!(signal.raw));
        }
    }
    obj.insert("carrierHz".into(), signal.carrier_hz.into());
    Value::Object(obj)
}

pub fn signal_from_json(node: &Value) -> Result<IrSignal> {
    let protocol = get_string(node, "protocol")?;
    let carrier_hz = get_integer_or(node, "carrierHz", DEFAULT_CARRIER_HZ)?;
    match protocol.as_str() {
        "nec" => {
            let code = parse_hex32(&get_string(node, "code")?)?;
            Ok(IrSignal { carrier_hz, ..IrSignal::nec(code) })
        }
        "raw" => {
            let raw = get_array(node, "timings")?
                .iter()
                .map(|t| to_integer::<u16>(t, "timings[]"))
                .collect::<Result<Vec<_>>>()?;
            Ok(IrSignal::from_raw_with_carrier(raw, carrier_hz))
        }
        other => malformed(format!("unknown protocol '{other}'")),
    }
}

pub fn command_to_json(command: &IrCommand) -> Value {
    json!({"id": command.id, "name": command.name, "signal": signal_to_json(&command.signal)})
}

pub fn state_to_json(state: &AssumedState) -> Value {
    let levels: Map<String, Value> = state.levels.iter().map(|(a, v)| (a.key().to_owned(), json!(v))).collect();
    json!({
        "on": state.on,
        "swing": state.swing,
        "mode": optional_action_to_json(state.mode),
        "input": optional_action_to_json(state.input),
        "open": state.open,
        "levels": levels,
    })
}

pub fn state_from_json(node: &Value) -> Result<AssumedState> {
    let mut s = AssumedState {
        on: get_bool_or(node, "on", false),
        swing: get_bool_or(node, "swing", false),
        open: get_bool_or(node, "open", false),
        mode: optional_action_from_json(node, "mode")?,
        input: optional_action_from_json(node, "input")?,
        levels: BTreeMap::new(),
    };
    if let Some(levels) = node.get("levels").and_then(Value::as_object) {
        for (key, item) in levels {
            let Some(action) = ActionId::from_key(key) else {
                return malformed(format!("unknown level '{key}'"));
            };
            s.levels.insert(action, to_integer(item, key)?);
        }
    }
    Ok(s)
}

pub fn actions_to_json(device: &Device) -> Value {
    let mut obj = Map::new();
    for (action, seq) in &device.triggers {
        obj.insert(action.key().into(), Value::Object(sequence_to_json(seq)));
    }
    for (action, binding) in &device.levels {
        obj.insert(action.key().into(), level_binding_to_json(binding));
    }
    Value::Object(obj)
}

/// Replaces `device.triggers` and `device.levels` with the bindings in `node`.
/// The device is left unchanged on error.
pub fn actions_from_json(node: &Value, device: &mut Device) -> Result<()> {
    let Some(entries) = node.as_object() else {
        return malformed("'actions' must be an object");
    };
    let mut triggers = BTreeMap::new();
    let mut levels = BTreeMap::new();
    for (key, item) in entries {
        let Some(action) = ActionId::from_key(key) else {
            return malformed(format!("unknown action '{key}'"));
        };
        if item.is_null() {
            continue; // Explicitly unbound.
        }
        if action.kind() == ActionKind::Level {
            levels.insert(action, level_binding_from_json(item).map_err(|e| e.context(key))?);
        } else {
            triggers.insert(action, sequence_from_json(item).map_err(|e| e.context(key))?);
        }
    }
    device.triggers = triggers;
    device.levels = levels;
    Ok(())
}

pub fn device_to_json(device: &Device) -> Value {
    let commands: Vec<Value> = device.commands.iter().map(command_to_json).collect();
    json!({
        "id": device.id,
        "name": device.name,
        "room": device.room,
        "type": device.kind.key(),
        "skipMatchingState": device.skip_matching_state,
        "frameRepeat": device.frame_repeat,
        "commands": commands,
        "actions": actions_to_json(device),
        "state": state_to_json(&device.state),
    })
}

pub fn device_from_json(node: &Value) -> Result<Device> {
    let id = get_string(node, "id")?;
    let name = get_string(node, "name")?;
    let kind = get_string(node, "type")?;
    let Some(kind) = AccessoryType::from_key(&kind) else {
        return malformed(format!("unknown device type '{kind}'"));
    };
    let mut d = Device {
        id,
        name,
        kind,
        room: get_string_or(node, "room", ""),
        skip_matching_state: get_bool_or(node, "skipMatchingState", true),
        frame_repeat: get_integer_or(node, "frameRepeat", 1u8)?,
        ..Device::default()
    };

    if let Some(commands) = node.get("commands").and_then(Value::as_array) {
        for c in commands {
            let id = get_string(c, "id")?;
            let name = get_string(c, "name")?;
            let signal = signal_from_json(member(c, "signal")?)?;
            d.commands.push(IrCommand { id, name, signal });
        }
    }
    if let Some(actions) = node.get("actions") {
        actions_from_json(actions, &mut d)?;
    }
    if let Some(state) = node.get("state").filter(|s| s.is_object()) {
        d.state = state_from_json(state)?;
    }
    validate(&d)?;
    Ok(d)
}
