# RedBridge

An ESP32 bridge that puts IR-controlled appliances (fans, air conditioners, TVs, lights) into Apple HomeKit.

You create a device of a HomeKit type, scan the buttons of its remote, then assign each HomeKit action a single IR command or a sequence of them. When someone uses the Home app, RedBridge sends those IR presses. IR is one-way, so RedBridge tracks an *assumed* state: whatever it last sent.

## Hardware

- ESP32 (4 MB flash)
- IR receiver module (TSOP38238 or similar), output on `RB_IR_RX_GPIO` (default 34)
- IR LED driven through a transistor, on `RB_IR_TX_GPIO` (default 4)

The GPIO defaults are placeholders until the board is final. Change them in `idf.py menuconfig` → RedBridge.

## Build

Requires [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/), installed here as `~/esp/esp-idf` with `./install.sh esp32`. ESP-IDF 6 needs Python 3.10 or newer, and on macOS the system Python is older. Put a newer one first on `PATH` before installing and before loading the environment, for example Homebrew's `python@3.12`.

Load the toolchain once per terminal session:

```sh
export PATH="/opt/homebrew/opt/python@3.12/libexec/bin:$PATH"   # macOS + Homebrew only
. ~/esp/esp-idf/export.sh
```

Or add an alias to `~/.zshrc` and run `get_idf` instead:

```sh
alias get_idf='export PATH="/opt/homebrew/opt/python@3.12/libexec/bin:$PATH" && . "$HOME/esp/esp-idf/export.sh"'
```

Then configure, build and flash:

```sh
idf.py menuconfig                    # RedBridge → Wi-Fi network/password, IR GPIOs
idf.py build
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

`ls /dev/cu.*` lists serial ports; without `-p`, `idf.py` tries to find the board itself. `Ctrl+]` leaves the monitor. Your Wi-Fi credentials end up in `sdkconfig`, which is gitignored.

Each unit generates its own random HomeKit setup code on first boot and keeps it in NVS. The serial log prints it on every boot.

## Setup UI

Open `http://redbridge.local/` (or the IP from the serial log) on a phone or computer on the same network.

1. **Devices → New device:** pick how it appears in Home (fan, air conditioner, TV, light, switch, blinds), and name it.
2. **Buttons:** scan each remote button you need. RedBridge shows the decoded code and how many repeat frames matched, then you name it. *Save and scan next* keeps the scanner open.
3. **Actions:** for each HomeKit action, list the button presses to send, with presses per step and a wait after. Speed, temperature and brightness use levels, either a sequence per level or stepping up/down. *Test* sends without changing the state; *Run* behaves exactly as the Home app would.
4. **Bridge:** while unpaired, shows the setup code to enter in Home (*+ → Add Accessory → More options*). Once paired, the code is hidden from the page.

**Settings** on each device corrects the assumed state if someone used the physical remote. Nothing is sent.

The UI is a single file, [main/web/index.html](main/web/index.html): plain HTML, CSS and JavaScript with no dependencies, so it works with no internet connection. The build gzips it into the firmware (about 12 KB), and it is served with an ETag, so reloads are a bodyless 304.

### Host tests

The device model, NEC codec, action planner and JSON format live in `components/redbridge_core` with no ESP-IDF dependency, and are unit-tested on the development machine under AddressSanitizer and UBSan:

```sh
cmake -S test/host -B build-host -G Ninja && cmake --build build-host && ./build-host/core_tests
```

## Layout

```
components/
  redbridge_core/   Platform-independent: Device model, validation, NEC codec,
                    action planner (HomeKit request + assumed state → IR presses), JSON.
  ir/               RMT drivers: IrTransmitter (38 kHz carrier), IrReceiver, IrLearner.
main/
  device_registry   Single owner of all devices. Validates, persists, notifies listeners.
  device_store      One JSON file per device on LittleFS, written atomically.
  ir_executor       Task that sends queued presses in order, with the waits between them.
  homekit_bridge    One bridged accessory per device; exposes only bound characteristics.
  web_api           Setup UI + JSON API on port 80 (HAP runs on 5556).
  web/index.html    The setup UI, gzipped into the firmware at build time.
  wifi, setup_info  Station connection with backoff; per-unit HomeKit setup code.
test/host/          doctest unit tests for redbridge_core.
docs/mockups/       Clickable UI mockup.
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

Errors are `{"error": {"code": "...", "message": "..."}}` with a matching HTTP status. The JSON shapes are documented in [json.hpp](components/redbridge_core/include/redbridge/json.hpp).

## Known limitations

- **Television in a bridge:** the Home app has historically rendered only standalone TV accessories well. Bridged TVs may show limited controls.
- **Long AC frames:** the original ESP32 can't refill RMT receive memory mid-frame, which caps captures at 384 symbols. That's enough for most AC remotes.
- **Scanning occupies the setup server.** The UI polls in 4 s windows, so other requests wait at most that long while the scanner is open.
- **Wi-Fi credentials** come from menuconfig for now. On-device provisioning isn't done yet.
