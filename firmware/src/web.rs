//! HTTP server for the setup UI: serves the page at / and a JSON API under /api.
//!
//! ```text
//! GET    /api/bridge                              bridge status, setup code, hardware
//! GET    /api/types                               device types and their actions
//! GET    /api/devices                             all devices
//! POST   /api/devices                             {name, room, type}
//! GET    /api/devices/{id}
//! PATCH  /api/devices/{id}                        {name?, room?, skipMatchingState?, frameRepeat?, actions?}
//! DELETE /api/devices/{id}
//! PUT    /api/devices/{id}/state                  correct the assumed state, sends nothing
//! POST   /api/devices/{id}/actions/{action}       {value?} run an action as HomeKit would
//! POST   /api/devices/{id}/test                   {steps} send a sequence without changing state
//! POST   /api/devices/{id}/commands               {name, signal} add a scanned command
//! PATCH  /api/devices/{id}/commands/{cmd}         {name}
//! DELETE /api/devices/{id}/commands/{cmd}         409 while an action uses it
//! POST   /api/devices/{id}/commands/{cmd}/send
//! POST   /api/ir/learn                            {timeoutMs?} wait for one button press
//! ```

use std::sync::OnceLock;
use std::time::Duration;

use esp_idf_svc::http::Method;
use esp_idf_svc::http::server::{Configuration, EspHttpConnection, EspHttpServer, Request};
use esp_idf_svc::io::{EspIOError, Write};
use esp_idf_svc::sys::{self, EspError};
use log::info;
use redbridge_core::device::generate_id;
use redbridge_core::{
    AccessoryType, ActionId, ActionKind, Device, Error, ErrorCode, IrCommand, Result, Sequence, Step, fail, json,
};
use serde_json::{Map, Value, json};

use crate::config::{CONFIG, FIRMWARE_VERSION};
use crate::homekit::HomeKitBridge;
use crate::ir::IrLearner;
use crate::registry::{DeviceRegistry, Origin};
use crate::{esp, wifi};

const MAX_BODY_BYTES: usize = 64 * 1024;
const DEFAULT_LEARN_TIMEOUT_MS: f64 = 10_000.0;
const MAX_LEARN_TIMEOUT_MS: f64 = 20_000.0;

static INDEX_GZ: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/index.html.gz"));
static INDEX_ETAG: &str = include_str!(concat!(env!("OUT_DIR"), "/index.etag"));

type Req<'a, 'b> = Request<&'a mut EspHttpConnection<'b>>;

#[derive(Debug, Clone, Copy)]
pub struct Hardware {
    pub rx_gpio: i32,
    pub tx_gpio: i32,
}

pub struct WebApi {
    registry: &'static DeviceRegistry,
    learner: &'static IrLearner,
    hardware: Hardware,
    /// HomeKit starts after the web server, and may fail; the API reports it as unavailable until set.
    homekit: OnceLock<&'static HomeKitBridge>,
}

/// What a route answers with.
enum Reply {
    Json(u16, &'static str, Value),
    NoContent,
    Error(Error),
}

impl From<Result<Device>> for Reply {
    fn from(r: Result<Device>) -> Self {
        match r {
            Ok(d) => Reply::Json(200, "OK", device_json(&d, Detail::Full)),
            Err(e) => Reply::Error(e),
        }
    }
}

fn ok(body: Value) -> Reply {
    Reply::Json(200, "OK", body)
}

fn created(r: Result<Device>) -> Reply {
    match Reply::from(r) {
        Reply::Json(_, _, body) => Reply::Json(201, "Created", body),
        other => other,
    }
}

fn done(r: Result<()>) -> Reply {
    r.map_or_else(Reply::Error, |()| Reply::NoContent)
}

fn not_found(message: &str) -> Reply {
    Reply::Error(Error::new(ErrorCode::NotFound, message))
}

fn http_status(code: ErrorCode) -> (u16, &'static str) {
    match code {
        ErrorCode::InvalidArgument | ErrorCode::Malformed => (400, "Bad Request"),
        ErrorCode::NotFound => (404, "Not Found"),
        ErrorCode::Conflict => (409, "Conflict"),
        ErrorCode::Timeout => (408, "Request Timeout"),
        ErrorCode::Busy => (503, "Service Unavailable"),
        ErrorCode::Io => (500, "Internal Server Error"),
    }
}

fn send(req: Req<'_, '_>, reply: Reply) -> std::result::Result<(), EspIOError> {
    let (status, message, body) = match reply {
        Reply::NoContent => {
            req.into_response(204, Some("No Content"), &[])?;
            return Ok(());
        }
        Reply::Json(status, message, body) => (status, message, body),
        Reply::Error(e) => {
            let (status, message) = http_status(e.code);
            (status, message, json!({"error": {"code": e.code.as_str(), "message": e.message}}))
        }
    };
    let headers = [("Content-Type", "application/json"), ("Cache-Control", "no-store")];
    req.into_response(status, Some(message), &headers)?.write_all(json::print(&body).as_bytes())?;
    Ok(())
}

fn read_body(req: &mut Req<'_, '_>) -> Result<Value> {
    let len: usize = req.header("Content-Length").and_then(|v| v.trim().parse().ok()).unwrap_or(0);
    if len > MAX_BODY_BYTES {
        return fail(ErrorCode::InvalidArgument, format!("body is larger than {} KB", MAX_BODY_BYTES / 1024));
    }
    let mut body = vec![0u8; len];
    let mut received = 0;
    while received < len {
        match req.read(&mut body[received..]) {
            Ok(0) => return fail(ErrorCode::Io, "connection closed while reading the body"),
            Ok(n) => received += n,
            Err(e) if e.0.code() == sys::HTTPD_SOCK_ERR_TIMEOUT => {}
            Err(_) => return fail(ErrorCode::Io, "connection closed while reading the body"),
        }
    }
    if body.is_empty() {
        return Ok(Value::Object(Map::new()));
    }
    json::parse(&body)
}

/// "/api/devices/abc/commands?x=1" → ["devices", "abc", "commands"]
fn path_segments(uri: &str) -> Vec<&str> {
    let path = uri.split('?').next().unwrap_or("");
    let path = path.strip_prefix("/api/").unwrap_or(path);
    path.split('/').filter(|s| !s.is_empty()).collect()
}

fn require_string(obj: &Value, key: &str) -> Result<String> {
    match obj.get(key) {
        Some(Value::String(s)) => Ok(s.clone()),
        _ => fail(ErrorCode::InvalidArgument, format!("'{key}' must be a string")),
    }
}

fn types_json() -> Value {
    let types: Vec<Value> = AccessoryType::ALL
        .into_iter()
        .map(|t| {
            let actions: Vec<Value> = t
                .actions()
                .iter()
                .map(|spec| {
                    let mut a = json!({
                        "key": spec.key,
                        "label": spec.label,
                        "kind": if spec.kind == ActionKind::Level { "level" } else { "trigger" },
                    });
                    if spec.kind == ActionKind::Level {
                        let obj = a.as_object_mut().unwrap();
                        obj.insert("unit".into(), spec.level.unit.into());
                        obj.insert("min".into(), spec.level.min.into());
                        obj.insert("max".into(), spec.level.max.into());
                        obj.insert("defaults".into(), json!(spec.level.defaults));
                    }
                    a
                })
                .collect();
            json!({"key": t.key(), "actions": actions})
        })
        .collect();
    Value::Array(types)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Detail {
    /// For lists: drops raw IR timings, which can be hundreds of numbers per button.
    Summary,
    Full,
}

/// Device JSON plus fields only the UI needs.
fn device_json(d: &Device, detail: Detail) -> Value {
    let mut obj = json::device_to_json(d);
    let map = obj.as_object_mut().unwrap();
    map.insert("boundActions".into(), d.bound_action_count().into());
    map.insert("totalActions".into(), d.kind.actions().len().into());
    // Annotate commands with the actions that use them.
    if let Some(Value::Array(commands)) = map.get_mut("commands") {
        for (c, command) in commands.iter_mut().zip(&d.commands) {
            let c = c.as_object_mut().unwrap();
            c.insert("usedBy".into(), json!(d.actions_using(&command.id)));
            if let Some(Value::Object(signal)) = c.get_mut("signal")
                && let Some(len) = signal.get("timings").and_then(Value::as_array).map(Vec::len)
            {
                signal.insert("length".into(), len.into());
                if detail == Detail::Summary {
                    signal.remove("timings");
                }
            }
        }
    }
    obj
}

impl WebApi {
    pub fn start(
        registry: &'static DeviceRegistry,
        learner: &'static IrLearner,
        hardware: Hardware,
    ) -> Result<&'static Self> {
        let api: &'static Self = Box::leak(Box::new(Self { registry, learner, hardware, homekit: OnceLock::new() }));
        let http = |e: EspError| esp::error(e.code(), "httpd_start");

        let config = Configuration {
            http_port: 80,
            ctrl_port: 32770, // HAP's server uses the default
            uri_match_wildcard: true,
            max_uri_handlers: 8,
            max_open_sockets: 4,
            stack_size: 10240,
            lru_purge_enable: true,
            ..Default::default()
        };
        let mut server = EspHttpServer::new(&config).map_err(|e| esp::error(e.0.code(), "httpd_start"))?;
        server.fn_handler("/", Method::Get, on_index).map_err(http)?;
        for method in [Method::Get, Method::Post, Method::Put, Method::Patch, Method::Delete] {
            server
                .fn_handler("/api/*", method, move |mut req| {
                    let reply = api.route(&mut req);
                    send(req, reply)
                })
                .map_err(http)?;
        }
        // The server runs for the rest of the program; its handlers only borrow 'static data.
        Box::leak(Box::new(server));
        info!("web UI on http://{}.local/", CONFIG.hostname);
        Ok(api)
    }

    pub fn set_homekit(&self, bridge: &'static HomeKitBridge) {
        let _ = self.homekit.set(bridge);
    }

    fn bridge_json(&self) -> Value {
        let mut homekit = Map::new();
        let bridge = self.homekit.get();
        homekit.insert("running".into(), bridge.is_some().into());
        if let Some(bridge) = bridge {
            let paired = bridge.paired_controllers();
            homekit.insert("pairedControllers".into(), paired.into());
            // Anyone on the LAN can read this API, so only reveal the code while there is
            // nothing to protect yet. Once paired, it is in the serial log only.
            if paired == 0 {
                homekit.insert("setupCode".into(), bridge.setup_code().into());
                homekit.insert("setupPayload".into(), bridge.setup_payload().into());
            }
        }
        json!({
            "name": CONFIG.bridge_name,
            "firmware": FIRMWARE_VERSION,
            "hostname": CONFIG.hostname,
            "ip": wifi::ip_address(),
            "rssi": wifi::rssi(),
            "freeHeap": unsafe { sys::esp_get_free_heap_size() },
            "rxGpio": self.hardware.rx_gpio,
            "txGpio": self.hardware.tx_gpio,
            "homekit": homekit,
        })
    }

    fn learn(&self, body: &Value) -> Reply {
        let timeout_ms = body
            .get("timeoutMs")
            .and_then(Value::as_f64)
            .map_or(DEFAULT_LEARN_TIMEOUT_MS, |t| t.clamp(1000.0, MAX_LEARN_TIMEOUT_MS));
        match self.learner.learn(Duration::from_millis(timeout_ms as u64)) {
            Ok(capture) => ok(json!({
                "signal": json::signal_to_json(&capture.signal),
                "frame": capture.frame,
                "framesSeen": capture.frames_seen,
                "framesMatching": capture.frames_matching,
            })),
            Err(e) => Reply::Error(e),
        }
    }

    fn route(&self, req: &mut Req<'_, '_>) -> Reply {
        let uri = req.uri().to_owned();
        let seg = path_segments(&uri);
        let method = req.method();
        let is = |m: Method, pattern: &[&str]| {
            method == m && seg.len() == pattern.len() && seg.iter().zip(pattern).all(|(s, p)| *p == "*" || s == p)
        };

        // ---- bridge & metadata ----
        if is(Method::Get, &["bridge"]) {
            return ok(self.bridge_json());
        }
        if is(Method::Get, &["types"]) {
            return ok(types_json());
        }
        if is(Method::Post, &["ir", "learn"]) {
            return match read_body(req) {
                Ok(body) => self.learn(&body),
                Err(e) => Reply::Error(e),
            };
        }

        // ---- devices ----
        if is(Method::Get, &["devices"]) {
            return ok(self.registry.list().iter().map(|d| device_json(d, Detail::Summary)).collect());
        }
        if is(Method::Post, &["devices"]) {
            return match read_body(req).and_then(|body| self.create_device(&body)) {
                Ok(d) => created(Ok(d)),
                Err(e) => Reply::Error(e),
            };
        }
        if seg.len() < 2 || seg[0] != "devices" {
            return not_found("no such endpoint");
        }
        let id = seg[1];

        if is(Method::Get, &["devices", "*"]) {
            return match self.registry.get(id) {
                Some(d) => ok(device_json(&d, Detail::Full)),
                None => not_found("device not found"),
            };
        }
        if is(Method::Delete, &["devices", "*"]) {
            return done(self.registry.remove(id));
        }

        let input = match read_body(req) {
            Ok(body) => body,
            Err(e) => return Reply::Error(e),
        };

        if is(Method::Patch, &["devices", "*"]) {
            return self.registry.update(id, &mut |d| patch_device(d, &input)).into();
        }
        if is(Method::Put, &["devices", "*", "state"]) {
            return match json::state_from_json(&input) {
                Ok(state) => self.registry.correct_state(id, state).into(),
                Err(e) => Reply::Error(e),
            };
        }
        if is(Method::Post, &["devices", "*", "actions", "*"]) {
            return self.run_action(id, seg[3], &input);
        }
        if is(Method::Post, &["devices", "*", "test"]) {
            // expand() rejects unknown commands
            return done(json::sequence_from_json(&input).and_then(|seq| self.registry.test(id, &seq)));
        }
        if is(Method::Post, &["devices", "*", "commands"]) {
            return created(self.add_command(id, &input));
        }
        if seg.len() >= 4 && seg[2] == "commands" {
            let cid = seg[3];
            if is(Method::Patch, &["devices", "*", "commands", "*"]) {
                let name = match require_string(&input, "name") {
                    Ok(name) => name,
                    Err(e) => return Reply::Error(e),
                };
                return self
                    .registry
                    .update(id, &mut |d| match d.find_command_mut(cid) {
                        Some(c) => {
                            c.name = name.clone();
                            Ok(())
                        }
                        None => fail(ErrorCode::NotFound, "command not found"),
                    })
                    .into();
            }
            if is(Method::Delete, &["devices", "*", "commands", "*"]) {
                return self.registry.update(id, &mut |d| delete_command(d, cid)).into();
            }
            if is(Method::Post, &["devices", "*", "commands", "*", "send"]) {
                return done(self.registry.test(id, &Sequence::new(vec![Step::new(cid, 1, 0)])));
            }
        }
        not_found("no such endpoint")
    }

    fn create_device(&self, body: &Value) -> Result<Device> {
        let name = require_string(body, "name")?;
        let kind = require_string(body, "type")?;
        let Some(kind) = AccessoryType::from_key(&kind) else {
            return fail(ErrorCode::InvalidArgument, format!("unknown type '{kind}'"));
        };
        let room = body.get("room").and_then(Value::as_str).unwrap_or_default().to_owned();
        self.registry.create(name, room, kind)
    }

    fn run_action(&self, id: &str, key: &str, input: &Value) -> Reply {
        let Some(action) = ActionId::from_key(key) else {
            return not_found(&format!("unknown action '{key}'"));
        };
        let request = if action.kind() == ActionKind::Level {
            let Some(value) = input.get("value").and_then(Value::as_f64) else {
                return Reply::Error(Error::new(ErrorCode::InvalidArgument, "'value' is required"));
            };
            redbridge_core::Request::SetLevel { action, value: value as i32 }
        } else {
            redbridge_core::Request::Trigger(action)
        };
        match self.registry.perform(id, &request, Origin::Api) {
            Ok(plan) => {
                let mut out = json!({"presses": plan.presses.len(), "skipped": plan.skipped});
                let obj = out.as_object_mut().unwrap();
                if let Some(level) = plan.applied_level {
                    obj.insert("appliedLevel".into(), level.into());
                }
                obj.insert("state".into(), json::state_to_json(&plan.next));
                ok(out)
            }
            Err(e) => Reply::Error(e),
        }
    }

    fn add_command(&self, id: &str, input: &Value) -> Result<Device> {
        let name = require_string(input, "name")?;
        let Some(signal) = input.get("signal") else {
            return fail(ErrorCode::InvalidArgument, "'signal' is required");
        };
        let signal = json::signal_from_json(signal)?;
        self.registry.update(id, &mut |d| {
            let cid = loop {
                let cid = generate_id(&mut esp::random);
                if d.find_command(&cid).is_none() {
                    break cid;
                }
            };
            d.commands.push(IrCommand { id: cid, name: name.clone(), signal: signal.clone() });
            Ok(())
        })
    }
}

fn patch_device(d: &mut Device, input: &Value) -> Result<()> {
    if let Some(v) = input.get("name").and_then(Value::as_str) {
        d.name = v.to_owned();
    }
    if let Some(v) = input.get("room").and_then(Value::as_str) {
        d.room = v.to_owned();
    }
    if let Some(v) = input.get("skipMatchingState").and_then(Value::as_bool) {
        d.skip_matching_state = v;
    }
    if let Some(v) = input.get("frameRepeat").and_then(Value::as_f64) {
        d.frame_repeat = v.clamp(0.0, 255.0) as u8;
    }
    if let Some(v) = input.get("actions") {
        return json::actions_from_json(v, d);
    }
    Ok(())
}

fn delete_command(d: &mut Device, cid: &str) -> Result<()> {
    if d.find_command(cid).is_none() {
        return fail(ErrorCode::NotFound, "command not found");
    }
    if let Some(user) = d.actions_using(cid).first() {
        return fail(ErrorCode::Conflict, format!("used by {user}; reassign those actions first"));
    }
    d.commands.retain(|c| c.id != cid);
    Ok(())
}

fn on_index(req: Req<'_, '_>) -> std::result::Result<(), EspIOError> {
    // Revalidate every load, but answer with an empty 304 when the page has not changed.
    if req.header("If-None-Match") == Some(INDEX_ETAG) {
        req.into_response(304, Some("Not Modified"), &[])?;
        return Ok(());
    }
    let headers = [
        ("Content-Type", "text/html; charset=utf-8"),
        ("Content-Encoding", "gzip"),
        ("Cache-Control", "no-cache"),
        ("ETag", INDEX_ETAG),
    ];
    req.into_response(200, Some("OK"), &headers)?.write_all(INDEX_GZ)?;
    Ok(())
}
