use std::io::Write;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    // Pass ESP-IDF's linker arguments and cfg flags on to the binary.
    embuild::espidf::sysenv::output();

    let out = PathBuf::from(std::env::var("OUT_DIR").unwrap());

    // The setup UI is a single HTML file, gzipped here and served as-is (Content-Encoding:
    // gzip), so the browser does the decompression. No timestamp in the header, so the
    // output and its ETag only change when the page does.
    let page = std::fs::read("web/index.html").expect("read web/index.html");
    let mut gz = flate2::GzBuilder::new().mtime(0).write(Vec::new(), flate2::Compression::best());
    gz.write_all(&page).unwrap();
    let gz = gz.finish().unwrap();
    // Strong validator: FNV-1a of the compressed bytes.
    let etag = gz.iter().fold(2_166_136_261u32, |h, &b| (h ^ u32::from(b)).wrapping_mul(16_777_619));
    std::fs::write(out.join("index.html.gz"), &gz).unwrap();
    std::fs::write(out.join("index.etag"), format!("\"{etag:08x}\"")).unwrap();
    println!("cargo:rerun-if-changed=web/index.html");

    // Firmware version from `git describe`, like ESP-IDF's PROJECT_VER.
    let version = Command::new("git")
        .args(["describe", "--always", "--tags", "--dirty"])
        .output()
        .ok()
        .filter(|o| o.status.success())
        .and_then(|o| String::from_utf8(o.stdout).ok())
        .map(|s| s.trim().to_owned())
        .unwrap_or_else(|| std::env::var("CARGO_PKG_VERSION").unwrap());
    println!("cargo:rustc-env=RB_FIRMWARE_VERSION={version}");
    println!("cargo:rerun-if-changed=../.git/HEAD");
    println!("cargo:rerun-if-changed=../.git/index");

    // Bridge name, Wi-Fi credentials and GPIOs come from cfg.toml (see cfg.toml.example).
    println!("cargo:rerun-if-changed=cfg.toml");
}
