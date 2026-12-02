//! RedBridge: exposes IR-controlled appliances to Apple HomeKit.
//!
//! Boot order: NVS → storage → IR hardware → device registry → Wi-Fi driver → web UI →
//! Wi-Fi connection → HomeKit. The web UI starts before the connection so it is ready the
//! moment an IP is assigned, and HomeKit starts last because it needs the device list and
//! a network. Everything started here runs for the rest of the program.

mod config;
mod esp;
mod executor;
mod homekit;
mod ir;
mod registry;
mod setup_info;
mod store;
mod web;
mod wifi;

use std::ffi::CString;
use std::sync::OnceLock;
use std::time::Duration;

use esp_idf_svc::eventloop::EspSystemEventLoop;
use esp_idf_svc::hal::peripherals::Peripherals;
use esp_idf_svc::log::EspLogger;
use esp_idf_svc::nvs::EspDefaultNvsPartition;
use esp_idf_svc::sys::{self, ffi};
use log::{error, info, warn};

use crate::config::{CONFIG, FIRMWARE_VERSION};
use crate::executor::IrExecutor;
use crate::homekit::HomeKitBridge;
use crate::ir::{IrLearner, IrReceiver, IrTransmitter, ReceiverConfig};
use crate::registry::DeviceRegistry;
use crate::store::DeviceStore;
use crate::web::{Hardware, WebApi};

const WIFI_WAIT: Duration = Duration::from_secs(20);

/// Logs and parks. Used for failures the bridge cannot run without; the task watchdog
/// is off for HAP, so park the task instead of spinning.
fn halt(what: &str, error: &dyn std::fmt::Display) -> ! {
    error!("{what}: {error}");
    loop {
        std::thread::park();
    }
}

fn must<T, E: std::fmt::Display>(result: Result<T, E>, what: &str) -> T {
    result.unwrap_or_else(|e| halt(what, &e))
}

fn serial_number() -> String {
    let mut mac = [0u8; 6];
    unsafe { sys::esp_read_mac(mac.as_mut_ptr(), sys::esp_mac_type_t_ESP_MAC_WIFI_STA) };
    format!("RB-{:02X}{:02X}{:02X}", mac[3], mac[4], mac[5])
}

/// Publishes http://<hostname>.local/ for the setup UI. Must run after HomeKit starts:
/// esp-homekit-sdk initialises mDNS inside hap_start() and sets the hostname to "MyHost".
fn start_mdns() {
    // Already initialised by HAP when HomeKit is up; initialise it here when HomeKit failed.
    let err = unsafe { ffi::mdns_init() };
    if err != 0 && err != sys::ESP_ERR_INVALID_STATE {
        warn!("mDNS unavailable ({}), use the IP address instead", esp::error_name(err));
        return;
    }
    let hostname = CString::new(CONFIG.hostname).unwrap_or_default();
    let instance = CString::new(CONFIG.bridge_name).unwrap_or_default();
    unsafe {
        ffi::mdns_hostname_set(hostname.as_ptr());
        ffi::mdns_instance_name_set(instance.as_ptr());
        ffi::mdns_service_add(std::ptr::null(), c"_http".as_ptr(), c"_tcp".as_ptr(), 80, std::ptr::null_mut(), 0);
    }
}

fn main() {
    sys::link_patches();
    EspLogger::initialize_default();
    info!("RedBridge {FIRMWARE_VERSION} starting");

    let peripherals = must(Peripherals::take(), "peripherals");
    let sysloop = must(EspSystemEventLoop::take(), "event loop");
    let nvs = must(EspDefaultNvsPartition::take(), "NVS");

    let store = must(DeviceStore::mount(), "storage");
    let transmitter = must(IrTransmitter::new(CONFIG.ir_tx_gpio), "IR emitter");
    let receiver = must(IrReceiver::new(ReceiverConfig::new(CONFIG.ir_rx_gpio)), "IR receiver");
    let learner: &'static IrLearner = Box::leak(Box::new(IrLearner::new(receiver)));
    let executor = must(IrExecutor::start(transmitter), "IR executor");

    // HomeKit starts last, but the listener has to be in place before the web server can
    // change devices from another task. Forward through a cell that is set once it is up.
    static HOMEKIT: OnceLock<&'static HomeKitBridge> = OnceLock::new();
    let listener = Box::new(|change, device: &redbridge_core::Device| {
        if let Some(bridge) = HOMEKIT.get() {
            bridge.on_registry_change(change, device);
        }
    });
    let registry = must(DeviceRegistry::start(store, executor, listener), "device registry");

    // The TCP/IP stack must exist before any socket is opened, so the Wi-Fi driver comes up
    // before the web server even though the connection is awaited after it.
    let wifi = wifi::init(peripherals.modem, sysloop, nvs.clone());
    let hardware = Hardware { rx_gpio: CONFIG.ir_rx_gpio, tx_gpio: CONFIG.ir_tx_gpio };
    let web = must(WebApi::start(registry, learner, hardware), "web server");
    match wifi.and_then(|()| wifi::wait_connected(WIFI_WAIT)) {
        Ok(()) => {}
        Err(e) => warn!("{e}"),
    }

    let setup = must(setup_info::load_or_create(nvs), "HomeKit setup code");
    let homekit = HomeKitBridge::start(
        registry,
        homekit::Config {
            name: CONFIG.bridge_name.to_owned(),
            serial_number: serial_number(),
            firmware_version: FIRMWARE_VERSION.to_owned(),
            setup_code: setup.code.clone(),
            setup_id: setup.id,
        },
    );
    start_mdns();
    let bridge = match homekit {
        Ok(bridge) => bridge,
        Err(e) => {
            // The web UI keeps working for setup and testing.
            error!("HomeKit unavailable: {e}");
            return;
        }
    };
    let _ = HOMEKIT.set(bridge);
    web.set_homekit(bridge);
    info!("HomeKit setup code {}, ready on http://{}.local/", setup.code, CONFIG.hostname);
}
