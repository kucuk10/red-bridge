//! Build-time settings, read from `cfg.toml` (see `cfg.toml.example`).

/// Firmware version from `git describe`, set by build.rs.
pub const FIRMWARE_VERSION: &str = env!("RB_FIRMWARE_VERSION");

#[toml_cfg::toml_config]
pub struct Config {
    /// Name of the bridge in the Home app.
    #[default("RedBridge")]
    bridge_name: &'static str,
    /// The setup UI is served at http://<hostname>.local/.
    #[default("redbridge")]
    hostname: &'static str,
    #[default("")]
    wifi_ssid: &'static str,
    #[default("")]
    wifi_password: &'static str,
    /// Output pin of the IR receiver module (e.g. TSOP38238). Placeholder until the board is final.
    #[default(34)]
    ir_rx_gpio: i32,
    /// Drives the IR LED, normally through a transistor. Placeholder until the board is final.
    #[default(4)]
    ir_tx_gpio: i32,
}
