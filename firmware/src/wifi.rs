//! Station connection with the credentials from cfg.toml, reconnecting with backoff
//! whenever the link drops.

use std::ffi::CString;
use std::sync::atomic::{AtomicPtr, AtomicU32, Ordering};
use std::sync::mpsc::sync_channel;
use std::sync::{Condvar, Mutex};
use std::time::Duration;

use esp_idf_svc::eventloop::EspSystemEventLoop;
use esp_idf_svc::hal::modem::Modem;
use esp_idf_svc::handle::RawHandle;
use esp_idf_svc::netif::IpEvent;
use esp_idf_svc::nvs::EspDefaultNvsPartition;
use esp_idf_svc::sys::{self, EspError};
use esp_idf_svc::wifi::{AuthMethod, ClientConfiguration, Configuration, EspWifi, WifiEvent};
use log::{info, warn};
use redbridge_core::{Error, ErrorCode, Result, fail};

use crate::config::CONFIG;
use crate::esp;

const MAX_BACKOFF_MS: u32 = 30_000;

static NETIF: AtomicPtr<sys::esp_netif_t> = AtomicPtr::new(std::ptr::null_mut());
static BACKOFF_MS: AtomicU32 = AtomicU32::new(1000);
static CONNECTED: (Mutex<bool>, Condvar) = (Mutex::new(false), Condvar::new());

fn set_connected(value: bool) {
    *CONNECTED.0.lock().unwrap_or_else(|p| p.into_inner()) = value;
    CONNECTED.1.notify_all();
}

fn wifi_error(what: &'static str) -> impl Fn(EspError) -> Error {
    move |e| esp::error(e.code(), what)
}

/// Brings up the Wi-Fi driver and the TCP/IP stack. Call before starting any server.
pub fn init(modem: Modem<'static>, sysloop: EspSystemEventLoop, nvs: EspDefaultNvsPartition) -> Result<()> {
    if CONFIG.wifi_ssid.is_empty() {
        // The web server still needs the TCP/IP stack.
        unsafe { sys::esp_netif_init() };
        return fail(ErrorCode::InvalidArgument, "Wi-Fi SSID is not set: add wifi_ssid to firmware/cfg.toml");
    }
    let mut wifi = EspWifi::new(modem, sysloop.clone(), Some(nvs)).map_err(wifi_error("esp_wifi_init"))?;

    let netif = wifi.sta_netif().handle();
    NETIF.store(netif, Ordering::Release);
    let hostname = CString::new(CONFIG.hostname).unwrap_or_default();
    unsafe { sys::esp_netif_set_hostname(netif, hostname.as_ptr()) };

    let config = ClientConfiguration {
        ssid: CONFIG
            .wifi_ssid
            .try_into()
            .map_err(|_| Error::new(ErrorCode::InvalidArgument, "Wi-Fi SSID is too long"))?,
        password: CONFIG
            .wifi_password
            .try_into()
            .map_err(|_| Error::new(ErrorCode::InvalidArgument, "Wi-Fi password is too long"))?,
        auth_method: if CONFIG.wifi_password.is_empty() { AuthMethod::None } else { AuthMethod::WPA2Personal },
        ..Default::default()
    };
    wifi.set_configuration(&Configuration::Client(config)).map_err(wifi_error("esp_wifi_set_config"))?;

    // Reconnects run on their own thread: the event handler must not block.
    let (retry, retries) = sync_channel::<()>(1);
    std::thread::Builder::new()
        .stack_size(3072)
        .spawn(move || {
            for () in retries {
                let wait = BACKOFF_MS.load(Ordering::Relaxed);
                std::thread::sleep(Duration::from_millis(wait.into()));
                BACKOFF_MS.store((wait * 2).min(MAX_BACKOFF_MS), Ordering::Relaxed);
                unsafe { sys::esp_wifi_connect() };
            }
        })
        .map_err(|e| Error::new(ErrorCode::Io, format!("cannot start Wi-Fi task: {e}")))?;

    let wifi_events = sysloop
        .subscribe::<WifiEvent, _>(move |event| {
            if let WifiEvent::StaDisconnected(info) = event {
                set_connected(false);
                warn!("disconnected (reason {}), retrying in {} ms", info.reason(), BACKOFF_MS.load(Ordering::Relaxed));
                let _ = retry.try_send(());
            }
        })
        .map_err(wifi_error("subscribe to Wi-Fi events"))?;
    let ip_events = sysloop
        .subscribe::<IpEvent, _>(|event| {
            if let IpEvent::DhcpIpAssigned(assignment) = event {
                info!("connected, IP {}", assignment.ip());
                BACKOFF_MS.store(1000, Ordering::Relaxed);
                set_connected(true);
            }
        })
        .map_err(wifi_error("subscribe to IP events"))?;

    wifi.start().map_err(wifi_error("esp_wifi_start"))?;
    // HomeKit needs low latency; modem sleep adds 100+ ms to every request.
    esp::check(unsafe { sys::esp_wifi_set_ps(sys::wifi_ps_type_t_WIFI_PS_NONE) }, "esp_wifi_set_ps")?;
    info!("connecting to '{}'", CONFIG.wifi_ssid);
    wifi.connect().map_err(wifi_error("esp_wifi_connect"))?;

    // The driver and the subscriptions run for the rest of the program.
    std::mem::forget(wifi_events);
    std::mem::forget(ip_events);
    Box::leak(Box::new(wifi));
    Ok(())
}

/// Blocks until an IP is assigned or `timeout` passes; on timeout it keeps trying in the
/// background and returns `ErrorCode::Timeout`.
pub fn wait_connected(timeout: Duration) -> Result<()> {
    let guard = CONNECTED.0.lock().unwrap_or_else(|p| p.into_inner());
    let (connected, _) = CONNECTED.1.wait_timeout_while(guard, timeout, |c| !*c).unwrap_or_else(|p| p.into_inner());
    if *connected {
        Ok(())
    } else {
        fail(ErrorCode::Timeout, format!("not connected to '{}' yet, still trying", CONFIG.wifi_ssid))
    }
}

/// Dotted IPv4 address, or empty when not connected.
pub fn ip_address() -> String {
    let netif = NETIF.load(Ordering::Acquire);
    if netif.is_null() {
        return String::new();
    }
    let mut info = sys::esp_netif_ip_info_t::default();
    if unsafe { sys::esp_netif_get_ip_info(netif, &mut info) } != 0 || info.ip.addr == 0 {
        return String::new();
    }
    // lwIP keeps the address in network byte order: memory order is octet order.
    std::net::Ipv4Addr::from(info.ip.addr.to_le_bytes()).to_string()
}

pub fn rssi() -> i32 {
    let mut value = 0;
    if unsafe { sys::esp_wifi_sta_get_rssi(&mut value) } == 0 { value } else { 0 }
}
