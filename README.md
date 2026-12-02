# RedBridge

An ESP32 bridge that puts IR-controlled appliances (fans, air conditioners, TVs, lights) into Apple HomeKit.

You create a device of a HomeKit type, scan the buttons of its remote, then assign each HomeKit action a single IR command or a sequence of them. When someone uses the Home app, RedBridge sends those IR presses. IR is one-way, so RedBridge tracks an *assumed* state: whatever it last sent.

The firmware is written in Rust on top of ESP-IDF ([esp-idf-svc](https://github.com/esp-rs/esp-idf-svc)). HomeKit comes from Espressif's [esp-homekit-sdk](https://github.com/espressif/esp-homekit-sdk), a C library the firmware binds to.

## Hardware

- ESP32 (4 MB flash)
- IR receiver module (TSOP38238 or similar), output on `ir_rx_gpio` (default 34)
- IR LED driven through a transistor, on `ir_tx_gpio` (default 4)

The GPIO defaults are placeholders until the board is final. Change them in `firmware/cfg.toml`.

## Build

You need three things:

1. **ESP-IDF v6.1**, installed as `~/esp/esp-idf` with `./install.sh esp32`. ESP-IDF 6 needs Python 3.10 or newer; on macOS the system Python is older, so put a newer one (e.g. Homebrew's `python@3.12`) first on `PATH` before installing and before loading the environment.
2. **Rust with the Xtensa toolchain.** The ESP32 is not an ARM or RISC-V chip, so it needs Espressif's Rust fork:
   ```sh
   brew install rustup          # or the installer from rustup.rs
   cargo install espup ldproxy espflash --locked
   espup install --targets esp32 --export-file ~/export-esp.sh
   ```
3. **Settings.** Copy `firmware/cfg.toml.example` to `firmware/cfg.toml` and fill in your Wi-Fi network. `cfg.toml` is gitignored.

Load both toolchains once per terminal session, in this order. espup also installs a GCC, and ESP-IDF refuses any version but its own, so ESP-IDF's environment has to be loaded last:

```sh
export PATH="/opt/homebrew/opt/python@3.12/libexec/bin:/opt/homebrew/opt/rustup/bin:$HOME/.cargo/bin:$PATH"  # macOS + Homebrew only
. ~/export-esp.sh
. ~/esp/esp-idf/export.sh
```

Then build and flash from `firmware/`:

```sh
cd firmware
cargo build --release
cargo run --release          # flashes with espflash and opens the serial monitor
```

The first build compiles ESP-IDF and downloads esp-homekit-sdk, LittleFS and mDNS through the ESP-IDF component manager, which takes several minutes. Later builds are incremental. `Ctrl+R` resets the board in the monitor, `Ctrl+C` leaves it.

Each unit generates its own random HomeKit setup code on first boot and keeps it in NVS. The serial log prints it on every boot.

## Setup UI

Open `http://redbridge.local/` (or the IP from the serial log) on a phone or computer on the same network.

1. **Devices → New device:** pick how it appears in Home (fan, air conditioner, TV, light, switch, blinds), and name it.
2. **Buttons:** scan each remote button you need. RedBridge shows the decoded code and how many repeat frames matched, then you name it. *Save and scan next* keeps the scanner open.
3. **Actions:** for each HomeKit action, list the button presses to send, with presses per step and a wait after. Speed, temperature and brightness use levels, either a sequence per level or stepping up/down. *Test* sends without changing the state; *Run* behaves exactly as the Home app would.
4. **Bridge:** while unpaired, shows the setup code to enter in Home (*+ → Add Accessory → More options*). Once paired, the code is hidden from the page.

**Settings** on each device corrects the assumed state if someone used the physical remote. Nothing is sent.

The UI is a single file, [firmware/web/index.html](firmware/web/index.html): plain HTML, CSS and JavaScript with no dependencies, so it works with no internet connection. The build gzips it into the firmware (about 12 KB), and it is served with an ETag, so reloads are a bodyless 304.

## Tests

The device model, NEC codec, action planner and JSON format live in the `core` crate with no ESP-IDF dependency, and are unit-tested on the development machine:

```sh
cd core && cargo test
```

## Layout

```
core/                   redbridge-core: platform-independent, host-tested.
  src/accessory.rs      Device types and the HomeKit actions each one offers.
  src/device.rs         Device model and validation.
  src/ir_signal.rs      IR frames and the NEC codec.
  src/planner.rs        HomeKit request + assumed state → IR presses.
  src/json.rs           JSON format shared by storage and the API.
firmware/               The ESP32 binary (target xtensa-esp32-espidf).
  src/ir/               RMT drivers: IrTransmitter (38 kHz carrier), IrReceiver, IrLearner.
  src/registry.rs       Single owner of all devices. Validates, persists, notifies HomeKit.
  src/store.rs          One JSON file per device on LittleFS, written atomically.
  src/executor.rs       Task that sends queued presses in order, with the waits between them.
  src/homekit.rs        One bridged accessory per device; exposes only bound characteristics.
  src/web.rs            Setup UI + JSON API on port 80 (HAP runs on 5556).
  src/wifi.rs           Station connection with reconnect backoff.
  src/setup_info.rs     Per-unit HomeKit setup code.
  src/ffi.h             C headers bound for esp-homekit-sdk, LittleFS and mDNS.
  components/           Pulls those C components into the ESP-IDF build.
  web/index.html        The setup UI, gzipped into the firmware at build time.
```

## How actions work

Every HomeKit action is bound to a **sequence**: a list of steps, each one *press this command N times, then wait M ms*. A single command is a one-step sequence.

Numeric actions (fan speed, AC temperature, brightness) use a **level binding**, in one of two modes:

- **Per level**: each level (e.g. 25/50/75/100 %) has its own sequence. Use it when the setting lives in a menu. The Home slider snaps to the nearest level, and Home shows exactly those stops when they are evenly spaced.
- **Stepped**: press *up* or *down* by the difference from the assumed level. With *reset first*, press *down* to the lowest level before stepping up, which stays correct even after someone used the physical remote.

With **skip matching state** on (the default), a request that matches the assumed state sends nothing. This is what makes a single Power toggle usable for both on and off.

## JSON API

| Method | Path | |
|---|---|---|
| GET | `/api/bridge` | Status, firmware, IP, GPIOs, HomeKit pairing |
| GET | `/api/types` | Device types and their actions |
| GET / POST | `/api/devices` | List / create `{name, room, type}` |
| GET / PATCH / DELETE | `/api/devices/{id}` | PATCH takes `name`, `room`, `skipMatchingState`, `frameRepeat`, `actions` |
| PUT | `/api/devices/{id}/state` | Correct the assumed state (sends nothing) |
| POST | `/api/devices/{id}/actions/{action}` | Run an action as HomeKit would, `{value}` for levels |
| POST | `/api/devices/{id}/test` | Send `{steps}` without changing state |
| POST | `/api/devices/{id}/commands` | Add a scanned command `{name, signal}` |
| PATCH / DELETE | `/api/devices/{id}/commands/{cmd}` | Rename / delete (409 while in use) |
| POST | `/api/devices/{id}/commands/{cmd}/send` | Send one command |
| POST | `/api/ir/learn` | Wait for a button press, returns the decoded signal |

Errors are `{"error": {"code": "...", "message": "..."}}` with a matching HTTP status. The JSON shapes are documented in [core/src/json.rs](core/src/json.rs).

## Known limitations

- **Television in a bridge:** the Home app has historically rendered only standalone TV accessories well. Bridged TVs may show limited controls.
- **Long AC frames:** the original ESP32 can't refill RMT receive memory mid-frame, which caps captures at 384 symbols. That's enough for most AC remotes.
- **Scanning occupies the setup server.** The UI polls in 4 s windows, so other requests wait at most that long while the scanner is open.
- **Wi-Fi credentials** come from `cfg.toml` at build time for now. On-device provisioning isn't done yet.
