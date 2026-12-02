//! Persists devices as one JSON file each on the LittleFS "storage" partition.

use std::fs;
use std::io::{ErrorKind, Write};

use esp_idf_svc::sys::ffi;
use log::{error, info};
use redbridge_core::{Device, Error, ErrorCode, Result, json};

use crate::esp;

const MOUNT_POINT: &std::ffi::CStr = c"/data";
const PARTITION: &std::ffi::CStr = c"storage";
const DEVICE_DIR: &str = "/data/devices";
const EXTENSION: &str = ".json";
const MAX_FILE_SIZE: u64 = 256 * 1024;

fn io_error(what: &str, path: &str, e: &std::io::Error) -> Error {
    Error::new(ErrorCode::Io, format!("{what} {path}: {e}"))
}

/// Writes go to a temp file first and are renamed into place, so a power cut never
/// leaves a half-written device behind.
pub struct DeviceStore(());

impl DeviceStore {
    /// Mounts the partition (formatting it on first boot) and creates the device folder.
    pub fn mount() -> Result<Self> {
        let mut conf = ffi::esp_vfs_littlefs_conf_t {
            base_path: MOUNT_POINT.as_ptr(),
            partition_label: PARTITION.as_ptr(),
            ..Default::default()
        };
        conf.set_format_if_mount_failed(1);
        let err = unsafe { ffi::esp_vfs_littlefs_register(&conf) };
        if err != 0 {
            return Err(Error::new(ErrorCode::Io, format!("mount LittleFS: {}", esp::error_name(err))));
        }
        match fs::create_dir(DEVICE_DIR) {
            Ok(()) => {}
            Err(e) if e.kind() == ErrorKind::AlreadyExists => {}
            Err(e) => return Err(io_error("mkdir", DEVICE_DIR, &e)),
        }
        let (mut total, mut used) = (0usize, 0usize);
        unsafe { ffi::esp_littlefs_info(PARTITION.as_ptr(), &mut total, &mut used) };
        info!("storage mounted, {} of {} KB used", used / 1024, total / 1024);
        Ok(Self(()))
    }

    fn path_for(id: &str) -> String {
        format!("{DEVICE_DIR}/{id}{EXTENSION}")
    }

    /// Loads every device. Files that fail to parse are logged and skipped, not fatal.
    pub fn load_all(&self) -> Vec<Device> {
        let entries = match fs::read_dir(DEVICE_DIR) {
            Ok(entries) => entries,
            Err(e) => {
                error!("cannot open {DEVICE_DIR}: {e}");
                return Vec::new();
            }
        };
        let mut devices = Vec::new();
        for entry in entries.flatten() {
            let name = entry.file_name();
            let Some(name) = name.to_str().filter(|n| n.ends_with(EXTENSION)) else {
                continue; // includes leftover .tmp files from an interrupted save
            };
            let path = format!("{DEVICE_DIR}/{name}");
            match read_device(&path) {
                Ok(device) => devices.push(device),
                Err(e) => error!("skipping {path}: {e}"),
            }
        }
        info!("loaded {} devices", devices.len());
        devices
    }

    pub fn save(&self, device: &Device) -> Result<()> {
        let path = Self::path_for(&device.id);
        let tmp = format!("{path}.tmp");
        let text = json::print(&json::device_to_json(device));
        let write = || -> std::io::Result<()> {
            let mut f = fs::File::create(&tmp)?;
            f.write_all(text.as_bytes())?;
            f.flush()
        };
        write().map_err(|e| io_error("write", &tmp, &e))?;
        // LittleFS renames atomically, replacing the old file.
        if let Err(e) = fs::rename(&tmp, &path) {
            let _ = fs::remove_file(&tmp);
            return Err(io_error("rename", &tmp, &e));
        }
        Ok(())
    }

    pub fn remove(&self, id: &str) -> Result<()> {
        let path = Self::path_for(id);
        match fs::remove_file(&path) {
            Err(e) if e.kind() != ErrorKind::NotFound => Err(io_error("remove", &path, &e)),
            _ => Ok(()),
        }
    }
}

fn read_device(path: &str) -> Result<Device> {
    let size = fs::metadata(path).map_err(|e| io_error("stat", path, &e))?.len();
    if size > MAX_FILE_SIZE {
        return Err(Error::new(ErrorCode::Io, format!("{path} has an unexpected size")));
    }
    let text = fs::read(path).map_err(|e| io_error("read", path, &e))?;
    json::device_from_json(&json::parse(&text)?)
}
