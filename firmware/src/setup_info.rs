//! This unit's HomeKit setup code, generated on first boot so every RedBridge has its own
//! code instead of a shared default.

use esp_idf_svc::nvs::{EspDefaultNvsPartition, EspNvs, NvsDefault};
use log::info;
use redbridge_core::{Error, ErrorCode, Result};

use crate::esp;

const NAMESPACE: &str = "redbridge";
const CODE_KEY: &str = "setup_code";
const ID_KEY: &str = "setup_id";

pub struct SetupInfo {
    /// "XXX-XX-XXX"
    pub code: String,
    /// 4 characters, A-Z0-9
    pub id: String,
}

/// True for the codes HomeKit rejects: all one digit, 12345678 and 87654321.
fn is_trivial_setup_code(digits: &str) -> bool {
    let all_same = digits.bytes().all(|c| Some(c) == digits.bytes().next());
    all_same || digits == "12345678" || digits == "87654321"
}

fn random_code() -> String {
    let digits = loop {
        let digits = format!("{:08}", esp::random() % 100_000_000);
        if !is_trivial_setup_code(&digits) {
            break digits;
        }
    };
    format!("{}-{}-{}", &digits[0..3], &digits[3..5], &digits[5..8])
}

fn random_id() -> String {
    const CHARS: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    (0..4).map(|_| char::from(CHARS[esp::random() as usize % CHARS.len()])).collect()
}

pub fn load_or_create(partition: EspDefaultNvsPartition) -> Result<SetupInfo> {
    let nvs_error = |what: &str, e: esp_idf_svc::sys::EspError| esp::error(e.code(), what);
    let nvs: EspNvs<NvsDefault> = EspNvs::new(partition, NAMESPACE, true).map_err(|e| nvs_error("nvs_open", e))?;

    let read = |key: &str| {
        let mut buf = [0u8; 16];
        nvs.get_str(key, &mut buf).ok().flatten().map(str::to_owned).unwrap_or_default()
    };
    let stored = SetupInfo { code: read(CODE_KEY), id: read(ID_KEY) };
    if !stored.code.is_empty() && stored.id.len() == 4 {
        return Ok(stored);
    }

    let info = SetupInfo { code: random_code(), id: random_id() };
    nvs.set_str(CODE_KEY, &info.code)
        .and_then(|()| nvs.set_str(ID_KEY, &info.id))
        .map_err(|_| Error::new(ErrorCode::Io, "could not store the HomeKit setup code"))?;
    info!("generated a new HomeKit setup code");
    Ok(info)
}
