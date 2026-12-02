//! Small helpers around raw ESP-IDF calls.

use std::ffi::CStr;
use std::time::Duration;

use esp_idf_svc::hal::delay::TickType;
use esp_idf_svc::sys::{self, ESP_OK, esp_err_t};
use redbridge_core::{Error, ErrorCode, Result};

/// Maps an ESP-IDF error to an I/O error naming the call that failed.
pub fn check(err: esp_err_t, what: &str) -> Result<()> {
    if err == ESP_OK as esp_err_t {
        return Ok(());
    }
    Err(error(err, what))
}

pub fn error(err: esp_err_t, what: &str) -> Error {
    Error::new(ErrorCode::Io, format!("{what}: {}", error_name(err)))
}

pub fn error_name(err: esp_err_t) -> String {
    // esp_err_to_name always returns a static, NUL-terminated string.
    unsafe { CStr::from_ptr(sys::esp_err_to_name(err)) }.to_string_lossy().into_owned()
}

/// Hardware random number (the RF subsystem seeds it once Wi-Fi is up).
pub fn random() -> u32 {
    unsafe { sys::esp_random() }
}

/// Microseconds since boot.
pub fn now_us() -> i64 {
    unsafe { sys::esp_timer_get_time() }
}

pub fn ticks(duration: Duration) -> sys::TickType_t {
    TickType::from(duration).0
}
