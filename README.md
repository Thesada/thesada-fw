# thesada-fw

Know when your wood boiler runs dry or your well pump quits, on properties where WiFi does not reach.

<img src="docs/img/field-install.png" alt="Monitoring node wired in at the boiler, sensors clamped to the supply line" width="400">

A node sits on the equipment and watches it. Temperature on the lines, current draw on the pump. When something goes wrong it messages your phone. When the WiFi is out of range, which out here it usually is, it falls back to the cell network and keeps reporting.

Currently deployed on an outdoor wood boiler, reporting temperature, pump current and battery, plus indoor climate on a second sensor. Running 24/7 in the field.

Underneath: modular ESP32 firmware, C++17 on Arduino via PlatformIO, targeting the ESP32-S3 family. Primary board is the LILYGO T-SIM7080G-S3, which is where the LTE-M/NB-IoT fallback comes from.

Full documentation: [thesada.io/firmware](https://thesada.io/firmware/)

---

## Features

**Connectivity**
- WiFi across multiple SSIDs, ranked by signal. When none of them answer, LTE-M/NB-IoT takes over.
- No network in range at all? It raises its own AP with a captive portal so you can point it at one.
- TLS MQTT over both paths. On cellular that runs through the modem's own AT stack rather than a socket library, which is most of why the cellular module is the size it is.
- A watchdog forces a reconnect after 10 minutes of silence. Half-open TCP sockets do not announce themselves, and NAT timeouts were eating connections, so there is also a keepalive at 30s idle / 10s interval / 3 probes.
- CA cert is read off the filesystem, so rotating it is a file push rather than a reflash. There is a baked-in root bundle underneath as a floor, for the case where someone flashes firmware without the data partition.
- Cert upgrade is skipped below 40 KB free heap, because a TLS allocation on a constrained board takes the whole node down with it.

**Sensors and power**
- DS18B20 temperature over OneWire. Multi-sensor, auto-discovered. A probe that stops answering is published as `stale` with no value, never its last reading (Home Assistant shows it unavailable after three missed intervals), and a jump past `max_delta_c` counts once the next reading confirms it.
- SHT31 temperature and humidity, driven directly, no external library.
- ADS1115 RMS current. 30 samples across two 60 Hz cycles, reported in amps and watts for the SCT-013-030 clamp. This is the pump-is-running signal.
- Celsius or Fahrenheit, and the choice follows through to MQTT, the dashboard and Home Assistant.
- AXP2101 battery and solar charging: voltage, percent, charge state, configurable charge current and cutoff.
- UPS mode (`power.ups`, off by default): alerts when USB-C power goes and comes back, and below a battery threshold reads, publishes and deep sleeps with the modem off.
- Deep sleep, with boot count and last OTA check surviving in RTC memory.

**Data**
- MQTT publish queue with a ring buffer and a minimum send interval.
- Full shell over MQTT. The topic is the command, the payload is the arguments, the answer comes back on `cli_response`.
- Remote config: set one key, or push a whole `config.json` and reload it.
- File operations over MQTT, including chunked reads with offset and length so a large file does not have to arrive in one piece.
- Home Assistant auto-discovery, per sensor, with availability driven off the LWT.
- Lua 5.3 on board. Rules are hot-reloadable, so changing alert logic does not mean a reflash.
- SD card CSV logging, one file per boot, rotated.
- Heap and PSRAM published every 5 minutes, each with its own HA entity. Config and script hashes ride along in device info so you can spot drift. Every Telegram alert is tagged with the heap at send time, which is what made a slow leak visible.

**Web interface**
- Live sensor dashboard, no login for read-only data.
- Admin panel behind auth: config editor, OTA upload, file browser, terminal.
- The terminal is a real WebSocket shell. It replays the last 50 log lines when you connect, which matters when you are trying to catch something intermittent.

**Shell**
- 35+ commands, reachable over serial, WebSocket, HTTP and MQTT. One handler each, no duplicated implementations.
- Filesystem, config, network diagnostics, Lua, OTA, selftest, sensors, module status. Plus a debug set for remote sessions with no serial access: `boot.info`, `partitions`, `chip.info`, `net.mqtt` for the subscription table and recent traffic.

<a href="docs/img/mqtt-shell.cast"><img src="docs/img/mqtt-shell.svg" alt="Shell over MQTT: chip.info, heap, fs.ls, config.get" width="420"></a> <a href="docs/img/boot-shell.cast"><img src="docs/img/boot-shell.svg" alt="Serial boot through boot.ready, then version, heap, uptime, fs.ls" width="420"></a>

**OTA**
- Push a `.bin` from the dashboard or curl it up.
- Or pull: JSON manifest, SHA256 checked before it is applied, on a timer or triggered over MQTT.
- The download loop yields and pets the task watchdog after every chunk. Flaky links used to stall it long enough to trip the watchdog mid-update.

**Security**
- Bearer tokens from `POST /api/login`, one hour, four concurrent, oldest evicted.
- Basic auth still works on admin endpoints for curl and scripts.
- Per-IP rate limiting, 5 failed logins then a 30-second lockout. WebSocket access needs a pre-granted token, so the terminal is not an unauthenticated shell.

**Alerting**
- Alert logic lives in Lua, not in the firmware. Edit the rule, reload, done.
- Sustain counters, so a single bad reading does not page you. Cooldowns, so a real fault does not page you forty times.
- Telegram to one recipient or many, MQTT, or an HTTP webhook.
- `Node.setTimeout(ms, fn)` for delayed actions, which is how boot alerts wait for the network to come up.

<img src="docs/img/telegram-alert.png" alt="Telegram alert from the boiler node" width="260">

## Known limitations and ugly corners

Honest list. Some of these are on the way out, some have been sitting there a while.

- **Firmware signing is off until a build adds release keys.** The OTA check for an Ed25519 signature over the manifest is in place on both the pull and the `POST /ota` upload path, but the key list in `ota_sig_keys.h` is empty by default. A build with keys only logs the result, and only `-DOTA_SIG_ENFORCE` makes it refuse. The MQTT `info` payload shows which (`ota_sig`: `off`, `observe` or `enforce`). Until then the SHA256 check proves only that the download arrived intact, and anyone who controls the manifest origin can push a build. Rescue builds, USB and serial flashing stay unsigned. A bench build with `-DOTA_SIG_DEV_MODE` (dev mode, only envs with `custom_ota_sig_dev = yes`) also takes unsigned images and says so in `version` and the MQTT `info` payload (`ota_dev_mode`). Secure boot is off.
- **The cellular reconnect path is hairy.** Roughly 1500 lines of state machine, and LTE and GNSS have to time-share one radio, so the recovery layers stack up: soft reset, re-register, then a power cycle. It works, and I do not love reading it. PRs welcome.
- **Some payloads truncate silently at 256 bytes.** A few buffers just stop copying and nothing says so. On the list.
- **Rollback covers OTA images only.** A new OTA image is confirmed on its first MQTT session or after five minutes up, and a crash loop switches back to the other slot. A USB-flashed image is not pending, so the bootloader never rolls it back, and a unit with no good image in the other slot has no OTA-side recovery, only a serial reflash.
- **Telegram delivery failures are log-only.** If the bot token gets rotated out from under it, the node keeps thinking it sent the alert.
- **UPS mode needs 5 V on USB-C.** On the T-SIM7080G the solar plug charges the cell through its own charger, which the PMU never sees. A board fed that way always reads as on battery, so UPS mode cannot tell mains from battery.
- **The 10 % cell reserve powers off any PMU board on battery, UPS mode or not.** It then stays off until a power-on source fires. VBUS insert is one only if the chip's OTP enables it, so a remote board may need someone to press PWR. A board with no VBUS that is switched on below 10 % can power off again after one alert.
- **An image pushed over HTTP to a board in the UPS low cycle may not boot.** Nothing holds the low-cycle sleep for an upload, so the sleep can cut the upload or beat the restart after it, and a deep-sleep wake boots the old slot again. Restart the board from the shell after the upload, or push while it is on mains. A pulled update runs on the main loop, so the sleep cannot cut it.
- **No well pump install yet.** Current sensing is the same mechanism either way and the boiler node has been running on it for a season, but the pump case is a build I have not finished writing up.

Deeper per-subsystem writeups, including the detection and recovery paths for each failure: [docs/failure-modes/](docs/failure-modes/).

---

## Architecture

```
+-- Optional modules (ENABLE_*) -------------------------+
|  Temperature  SHT31  ADS1115  Battery  SD  PowerManager |
|  HttpServer  ScriptEngine  Cellular                     |
|  Telegram  PWM                                          |
+---------------------------------------------------------+
|  Core (always compiled)                                 |
|  WiFiManager + NTP  MQTTClient  OTAUpdate               |
|  Shell (35+ cmds)   EventBus    SleepManager            |
|  ModuleRegistry     Config      Log  HeartbeatLED       |
+---------------------------------------------------------+
```

Modules self-register via `MODULE_REGISTER(Class, Priority)` at the bottom of each .cpp file, so main.cpp has zero module includes and just calls `ModuleRegistry::beginAll()` / `loopAll()`. Priorities control init order: POWER(10), NETWORK(20), SERVICE(30), SCRIPT(40), SENSOR(50), OUTPUT(60). Modules communicate via EventBus, never direct calls. Lua bindings are also self-registering: modules call `ScriptEngine::addBindings()` in their `begin()`, so ScriptEngine has no module includes either.

Config is split: `thesada_config.h` for compile-time module enables, `config.json` on LittleFS for all runtime values.

**Core (always compiled):** Config, EventBus, Log, Shell, ModuleRegistry, WiFiManager, MQTTClient, OTAUpdate, SleepManager, HeartbeatLED

**Optional modules (ENABLE_* guards):** Temperature, SHT31, ADS1115, Battery, PMU, SD, Cellular, Telegram, HttpServer, ScriptEngine, PWM, PowerManager

Minimal build (core only) saves ~313 KB flash. Full build with all modules: 1.4 MB. Release includes both `firmware.bin` (full) and `firmware_minimal.bin` (core only).

---

## Examples

Three modules exist only to be read: `lib/thesada-mod-example-blink-led/` (blink an LED on a configurable timer, the periodic output shape), `lib/thesada-mod-example-temperature-mqtt/` (one DS18B20, published every interval, the sensor shape), and `lib/thesada-mod-example-remote-relay/` (a GPIO driven by `relay.set on|off|toggle` over serial, HTTP or MQTT, the actuator shape). Each is one header and one source file, and each is off in every build until you uncomment its `ENABLE_EXAMPLE_*` line in `src/thesada_config.h` and set `"enabled": true` in its `config.json` block. Copy one, rename it, and you have a module.

## Hardware

| Board | PIO environment | Notes |
|---|---|---|
| LILYGO T-SIM7080G-S3 | `esp32-owb` | Primary target - all modules, PSRAM, cellular |
| LILYGO T-SIM7080G-S3 | `esp32-owb-debug` | Same hardware, verbose logging + DEBUG_AT_COMMANDS |
| LILYGO T-SIM7080G-S3 | `esp32-owb-rescue` | Stripped rescue build (~1070 KB) for remote recovery |
| ESP32-S3 bare devkit | `esp32-s3-debug` | USB CDC serial, SHT31 enabled (`BOARD_S3_BARE`) |
| ESP32-S3 bare devkit | `esp32-s3-debug-rescue` | Rescue twin for lab validation |
| ESP32-S3 bare devkit + ADS1115 / DS18B20 | `esp32-s3-carrier` | Prototype sensor carrier (`BOARD_S3_CARRIER`), no modem/PMU/SD |

Rescue builds strip all optional modules except PMU via `BOARD_OWB_RESCUE`. That build exists for OTA recovery on weak links, where the full binary fails mid-download. Bare-S3 builds (`BOARD_S3_BARE`) drop the LILYGO-specific hardware (cellular, PMU, battery, SD) and switch the default sensor to SHT31 for desk testing.

---

## Quick start

```bash
make setup                           # PlatformIO, gcovr, cppcheck, clang-tidy, Lua, git hooks
cp examples/config.json.example data/config.json
# edit data/config.json (WiFi, MQTT, sensor pins)
# optionally copy example scripts:
#   cp examples/scripts/rules.lua.example data/scripts/rules.lua
make flash ENV=esp32-owb             # or ENV=esp32-s3-debug for bare-S3
make flashfs ENV=esp32-owb
```

Bare `make` lists every target: build, test, lint, coverage, flash,
monitor, provision. CI runs the same targets.

The fallback AP will not start without a real passphrase, so flash a new board
through the provisioning wrapper instead - it uploads, seeds a random per-device
passphrase and an 8-digit claim code over the serial shell, points `enroll.url`
at the app, and writes the sticker payloads (AP join QR, claim link) to
gitignored 0600 files:

```bash
./scripts/flash-provision.sh --env esp32-owb --port /dev/cu.usbmodem1101
```

A self-hosted app passes its own base with `--app-url https://app.example.org`.

---

## Structure

```
thesada-fw/
  src/
    main.cpp                  # entry point - no module includes
    thesada_config.h          # compile-time ENABLE_* flags, pin maps
  lib/
    thesada-core/src/         # Config, EventBus, Log, Shell, ModuleRegistry, ...
    thesada-mod-temperature/  # each module is a PlatformIO library
    thesada-mod-ads1115/
    thesada-mod-battery/
    thesada-mod-cellular/
    thesada-mod-httpserver/
    thesada-mod-powermanager/
    thesada-mod-pwm/
    thesada-mod-scriptengine/
    thesada-mod-sd/
    thesada-mod-telegram/
  scripts/
    add_framework_libs.py     # PlatformIO framework lib discovery
    flash-provision.sh        # flash + seed the fallback-AP passphrase and claim code
    ota_upload.py             # push OTA to a device over HTTP
    deploy-ota.sh             # deploy to self-hosted OTA server (gitignored)
  examples/                   # config.json.example and Lua script examples
  tests/                      # hardware-in-the-loop test suite (test_firmware.py)
  data/                       # LittleFS filesystem (config.json, scripts/, ca.crt)
  platformio.ini              # board environments + library deps
```

Each `thesada-mod-*` directory is a standalone PlatformIO library with its own `library.json` (`libCompatMode: off`). All includes use angle brackets, `#include <Log.h>`, never relative paths. Modules that wrap a static class (PowerManager, HttpServer, ScriptEngine) have thin `*Module` wrappers that handle the MODULE_REGISTER glue.

---

## Development

Install the local git hooks once after clone:

```bash
./scripts/hooks/install.sh
```

This symlinks `scripts/hooks/pre-commit`, `commit-msg`, and `pre-push`
into `.git/hooks/`. The pre-commit hook refuses a commit that touches
a file [docs/invariants.md](docs/invariants.md) cites on a `Source:` line
(`scripts/check-invariant-ledger.sh --list`) without an update to the
ledger.
The same check runs server side in CI (`.github/workflows/ci.yml` job
`invariant-ledger`).

The `pre-push` hook is a reminder only (never blocks): when pushing
`main` it prompts to run the HIL bench smoke on the board rack first.
Set `THESADA_HIL_CMD` to your orchestrator command, or `THESADA_HIL_SKIP=1`
to silence it.

Bypass when the touch genuinely does not establish or rely on an
invariant:

```bash
INVARIANT_OK=1 git commit ...                     # env-set, no audit trail
git commit -m "... \n\nINVARIANT_OK: 1"           # trailer, greppable in git log
```

See [CODE-GUIDELINES.md](CODE-GUIDELINES.md) "Ledger discipline" for
what counts as establishing an invariant.

---

## License

SPDX-License-Identifier: GPL-3.0-only

## Part of Thesada

Thesada is one product in three open parts. [thesada.io](https://thesada.io) shows how they fit
together, with the docs for each.

| Part | Repository | Licence |
|---|---|---|
| Hardware: the base carrier board and the printed node case | [Thesada/thesada-hw](https://github.com/Thesada/thesada-hw) | CERN-OHL-P-2.0 |
| Firmware: the ESP32 nodes that measure and alert | **this repo** | GPL-3.0 |
| Web app: stores readings, sends alerts, manages devices | [Thesada/thesada-app](https://github.com/Thesada/thesada-app) | AGPL-3.0 |
| Docs | [thesada.io](https://thesada.io), source in [Thesada/thesada-doc](https://github.com/Thesada/thesada-doc) | CC BY-NC-SA 4.0 |
