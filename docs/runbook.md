# Operational runbook (firmware)

Recovery procedures for a device in the field. Numbered steps, real shell commands where confirmed; a step whose exact command is unverified says so rather than guess. Failure signals are in [`failure-modes/`](failure-modes/).

Access to a device: MQTT CLI (verified TLS, primary), the serial console (physical), or the HTTP dashboard if `web.enabled`. Commands below are firmware shell commands unless noted.

---

## Device certificate revoked

What the user sees: the device drops mTLS and the app has pushed it into **password-recovery mode** (the revoke flow deletes the dynsec client + pushes the device to recover). It reconnects with password auth if provisioned, otherwise it cannot reach the broker.

1. Confirm on the device: fw logs `mTLS: ... password fallback` (`MQTTClient.cpp:614`) or repeated connect failures.
2. Re-pair from the app: `/admin/devices/{id}/pair/issue` (signs a fresh cert, pushes cert+key+secrets, re-creates the dynsec client, marks paired).
3. On the device, confirm the new identity: `ota.status` / device `info`, and a clean MQTT connect in the logs.
4. If the device also needs a restart to pick up the new port: the pair flow sends `cli/restart`; if that publish was lost (`pair issue: cli/restart publish failed`), restart manually.

## OTA bricked the device (factory recovery)

1. First check it is actually bricked vs mid-recovery: on serial, read the boot line `Boot reset=<reason>` (`main.cpp:35`) and `ota.status` (`pending_verify` / `valid` / `invalid`, `Shell.cpp:1550`).
2. Bootloader rollback is compiled in (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`) and health-gated: a new OTA image is marked valid on its first MQTT session or after five minutes up (with a proven image in the other slot: MQTT only, and `reason=broker_never` rolls back after 15 min), and three crash resets in a row switch back to the other slot (26.10.1 and later, see [invariants](invariants.md)). A USB-flashed image is never rolled back. If the device rolled back on its own to the prior image, it may already be recovering.
3. If it is boot-looping on a bad image: there is **no OTA-side recovery** - recover over **serial/USB reflash** with a known-good build. *(Exact flash command/board target: use the project's standard PlatformIO upload for that board; verify the port first.)*
4. After reflash, re-pair (cert was not affected unless you erased NVS).
5. Note: no dedicated boot-loop counter exists (only a monotonic brownout counter, `main.cpp:52`).

## /config.json corrupt

1. Symptom: device fails to apply config, or connects with wrong/empty settings.
2. Critical `mqtt.*` keys self-heal: boot-time `rollbackIfUncommitted()` compares live config against the last-good NVS snapshot and restores it (`Log::warn "mqtt.config_rollback"`, `MQTTClient.cpp:523`). It restores broker, port and user, never the password. Let it reboot once and check for that log. If the bad edit also changed the password, the restored broker still gets the new one and keeps refusing. Run the password step below.

   | Old password | Step, on serial or the web terminal |
   |---|---|
   | set | `secret.set mqtt.password <old>`, then `restart` |
   | empty | `config.del mqtt.password`, then `secret.clear mqtt.password`, then `restart`. An empty `secret.set` clears only NVS, and the read then falls back to the `/config.json` password |

   With `shell.mode` `mqtt-only` or `off`, serial and the web terminal refuse commands, and MQTT is the session that fails. If you have authenticated web access, read `GET /api/config`, note the current `shell.mode`, set it to `full`, and send the whole config back with `POST /api/config` (masked secrets stay as stored). The device restarts. Then do the password step. Keep `full` until the last step below that needs the shell is done. With no web access either, no shell path is left.
3. Inspect on-device: `fs.cat /config.json` (or the mounted path); `fs.ls /` to see what is present.
   An older file is migrated at boot (`config.schema_migrated` in the log). The file before that migration is `/config.json.bak`. `config.schema_migrate_failed`, `config.schema_newer` or `config.schema_invalid` means the device runs the file as it was and the app got a `config_schema` alert.
4. If only non-critical keys are bad: fix with `config.set <key> <value>` and commit. *(Confirm the exact config command names on the running build.)*
5. If the file is unrecoverable: reformat LittleFS (`fs.format --yes` - LittleFS) and re-provision from the app pairing flow. Secrets in NVS (via `secret.set`) survive an FS reformat; a full NVS erase does not.
6. If step 2 changed `shell.mode` to `full`, set it the same way to the mode the unit should run in, after every inspection, repair and reformat step above is done. That is the value you noted there, unless that value was what you repaired. After the restart the shell transports are:

   | Final `shell.mode` | Serial | Web terminal |
   |---|---|---|
   | `full` | accepts | accepts |
   | `serial-only` | accepts | refuses |
   | `mqtt-only` | refuses | refuses |
   | `off` | refuses | refuses |

## mTLS provisioning failed mid-flow

1. Symptom (from the app): pair page shows `?error=...`; the device may hold a partial NVS write while the app shows it **unpaired** (the non-transactional pair gap; see the app-side pairing failure-mode doc).
2. Recovery is a clean **re-click of Issue** - the flow is idempotent (`secret.set` overwrites, dynsec "already exists" tolerated). It pushes cert/config/secret again then persists.
3. If Issue keeps failing at cert-sign: check the CA is initialized/unlocked on the app host (`CA not initialized` error); fix the CA passphrase, retry.
4. Verify: device `info` shows the cert; broker accepts the mTLS connect.

## Cellular: SIM blocked / quota exhausted

1. Symptom: registration may pass but PDP/MQTT connect fails; fw logs generic `cellular.bearer_failed` / `tls.dial_failed` - **there is no quota/billing detection** (see [`failure-modes/cellular.md`](failure-modes/cellular.md)).
2. Rule out signal vs SIM: `Registration DENIED` / `timeout` points to coverage/registration; a `SIM not ready` points to the SIM itself (note: blocked vs absent are not distinguished).
3. Check the SIM with the carrier (quota, block, activation). OneSimCard SIMs need handset-first activation before they work in the modem.
4. On the device, a wedged modem self-recovers: an activation timeout triggers a DC3 hard power-cycle (`Cellular::hardReset`), and `cell.reset` forces one from the shell. Rebooting the device works too.
5. Failover: the MQTT session moves back to WiFi as soon as WiFi is up. The 60 s is the cellular teardown after that. Cellular is the fallback path.

## Heap-reboot loop

1. Symptom: device reboots repeatedly; boot line shows heap-floor or watchdog reboots.
2. The heap watchdog reboots when free heap sits below the floor (`MQTTClient.cpp:787`). This **masks a leak** rather than fixing it - the known follow-up is to persist the counter and surface it via `/info`.
3. Read the reboot/heap counters via device `info` / `/info` to see the trend. A steady decline between reboots = a leak, not a transient.
4. Mitigate in the field: disable non-essential modules (`config.set` the module `enabled` flags off) to cut heap pressure, reboot, observe.
5. If it persists, capture logs and file against the leaking subsystem; a firmware fix is required - the watchdog only buys time.

## Telegram bot token rotated

1. Symptom: Telegram alerts stop. `<prefix>/status/telegram` shows `"ok":false,"reason":"http","status":401` and the app gets one crit `telegram_failed` alert. Alerts still reach the app over MQTT.
2. Update the token on the device: `secret.set` (or `config.set`) the `bot_token`, then re-provision / restart. *(Confirm the exact key name on the running build.)*
3. Verify: `telegram.test`, then `telegram.last` after the reconnect shows `http=200`. The next alert sets `status/telegram` to `"ok":true`.

## Telegram alerts stop with tls_err

1. Symptom: `<prefix>/status/telegram` shows `"reason":"tls"`. Read `tls_err`.
2. `-32512` (`-0x7F00`): the handshake ran out of internal heap.
   1. Find `mqtt.tls_heap_yield by=telegram` in the log before the send. `drop=1`: MQTT was closed first. `drop=0`: MQTT was already down. No such line: MQTT stayed up beside the handshake (internal block 40000 B or more, or `tls.psram` on with a PSRAM block that size).
   2. Run `telegram.test`, then `telegram.last`. Read `max_before`, `free_before` and `min_during`.
   3. A `min_during` near 0 with MQTT closed or down means something else holds internal heap. Note the numbers in the board's issue.
3. `-9984` (`-0x2700`): the Telegram chain no longer verifies against the board's root. Upload the new root as `/telegram-ca.crt` and restart.
4. `-1`: the TCP connect to api.telegram.org failed, or the handshake ran past 8 s. Run `telegram.test` again. A second `-1` points at the site's internet path.
5. `0`: the name did not resolve inside the connect. Run `telegram.test` again, then check the site's DNS.
6. Any other code: check that `/telegram-ca.crt`, if present, is one PEM root, then run `telegram.test` again.
7. Verify: `telegram.test`, then `telegram.last` shows `http=200`.

No `status/telegram` at all: the board has sent nothing since it got 26.12.4, or it runs an older build. `boot.info` shows the version.

## Site power outage (UPS mode)

Needs the board fed 5 V on USB-C. On the LILYGO T-SIM7080G the solar plug charges the cell through a separate CN3065, so the AXP2101 never sees it: no VBUS loss to detect, and no VBUS insert to power the board back on after a drained shutdown.

| Key | Default | Meaning |
|---|---|---|
| `power.ups.enabled` | `false` | Watch VBUS. Off: nothing changes |
| `power.ups.pct` | `50` | On battery and below this: read, publish, deep sleep |
| `power.ups.sleep_s` | `900` | Deep sleep per low-battery cycle, 60 s .. 1 day |

| Log / alert | Meaning |
|---|---|
| `power.state_change from=mains to=battery reason=vbus_lost`, alert `power_on_battery` (crit) | VBUS gone for 3 s |
| `power.state_change from=battery to=low reason=below_pct` | Cycle starts: wait for MQTT (at most 240 s), `power.ups_read`, 15 s, `power.ups_sleep`, `power.modem_off`, deep sleep |
| `power.state_change from=<battery,low> to=mains reason=vbus_back`, alert `power_restored` (warn) | VBUS back for 3 s, normal operation. Also raised by the first boot after a drained shutdown |
| `power.pmu_boot on_src= on= off_src= off= vbus=` | AXP2101 REG 0x20 / 0x21 raw and by name: why this power-on (`pwron_key`, `vbus_insert`, ...) and the last power-off (`software` = the reserve below, `vsys_uv` = VSYS under voltage, `pwron_long`, ...) |
| `power.pmu_reserve shutdown_pct=a->b voff_mv=c->d` | Chip value before and after the reserve PowerManager pins (10 %, 3000 mV) |
| `power.reserve_reached`, alert `power_reserve_shutdown` (crit) | Gauge at the 10 % reserve on battery. Any PMU board, UPS mode or not. One reading goes out, then `power.reserve_shutdown` 10 s after MQTT is up (at most 120 s) and the PMU powers off |
| `power.reserve_cancel reason=vbus_back` | VBUS came back during that wait, the board stays up |

1. Check: `ups` on the shell prints state, VBUS, battery % and thresholds.
2. A board in the low cycle answers only during its wake. Restored VBUS is seen at the next wake, at most `sleep_s` later.
3. A board that powered off at the reserve stays off until a power-on source fires. VBUS insert is one only if the chip's OTP says so, so plug USB-C back in and, if nothing boots within a minute, press PWR for about 2 s (under the 6 s long press that powers it off). The boot raises `power_restored` and logs `off=software`.
4. To update a board in the low cycle, pull it (`ota.check` in a wake) or push it over HTTP and then run `restart` in the same wake. A pushed image is not held against the low-cycle sleep, and a deep-sleep wake boots the old slot again.

---

Related: [`failure-modes/`](failure-modes/), [`../SECURITY.md`](../SECURITY.md), and the app-side runbook.
