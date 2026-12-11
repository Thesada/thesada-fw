# tests/hil_device.py - Automated HIL groups over the device shell.
# SPDX-License-Identifier: GPL-3.0-only

import time
import re
import json
import base64
import urllib.request
import urllib.error
from hil_common import (
    BAD_RESET_REASONS,
    BOARD_PROFILES,
    DIM,
    MODULE_GATES,
    RED,
    RESET,
    YELLOW,
    _LOG_RE,
)


# ── Test groups ───────────────────────────────────────────────────────────────

def test_board_profile(r, board):
    """Per-board HIL asserts: identity, flash size, PSRAM, reset reason, and any
    board-specific modules. selftest + heap are covered by test_system."""
    r.group(f"0 · Board profile ({board})")
    prof = BOARD_PROFILES.get(board)
    if prof is None:
        r.fail("board profile", f"unknown board '{board}' (add to BOARD_PROFILES)")
        return
    sh = r.sh

    # identity: `version` reports "device: thesada-<id>  topic: ..."
    lines  = sh.cmd("version")
    idline = next((l for l in lines if "device:" in l), "")
    if f"thesada-{board}" in idline:
        r.ok("identity", idline.strip())
    else:
        r.fail("identity", f"expected thesada-{board}, got: {idline or lines}")

    # chip.info: flash size + PSRAM present
    lines = sh.cmd("chip.info")
    blob  = " ".join(lines)
    if f"({prof['flash_mb']} MB)" in blob:
        r.ok("flash size", f"{prof['flash_mb']} MB")
    else:
        r.fail("flash size", f"expected {prof['flash_mb']} MB: {lines}")
    psram = next((l for l in lines if l.strip().startswith("psram:")), "")
    if psram and "0 bytes total" not in psram:
        r.ok("PSRAM", psram.strip())
    else:
        r.fail("PSRAM", f"not present: {psram or lines}")

    # reset reason must not indicate a crash
    lines = sh.cmd("boot.info")
    rr    = next((l for l in lines if "reset reason:" in l), "")
    if rr and not any(b in rr for b in BAD_RESET_REASONS):
        r.ok("reset reason", rr.split("reset reason:")[1].strip())
    else:
        r.fail("reset reason", f"crash/unstable or missing: {rr or lines}")

    # board-specific modules must be active (module.status reports running
    # modules with live state, e.g. "SHT31 addr=0x44 23.2C")
    if prof["require_status"]:
        lines = sh.cmd("module.status")
        for mod in prof["require_status"]:
            row = next((l for l in lines if l.strip().startswith(mod)), None)
            if row:
                r.ok(f"module {mod}", row.strip())
            else:
                r.fail(f"module {mod}", "not active in module.status")


def test_system(r):
    r.group("1 · System")
    sh = r.sh

    # version
    lines = sh.cmd("version")
    if lines and "thesada-fw" in lines[0]:
        r.ok("version", lines[0])
    else:
        r.fail("version", f"unexpected: {lines}")

    # heap
    lines = sh.cmd("heap")
    m = re.search(r'Free:\s+(\d+)\s+B', lines[0] if lines else "")
    if m:
        free = int(m.group(1))
        detail = f"{free // 1024} KB free"
        r.ok("heap", detail) if free > 50_000 else r.warn("heap", f"low - {detail}")
    else:
        r.fail("heap", f"unexpected: {lines}")

    # uptime
    lines = sh.cmd("uptime")
    if lines and re.match(r'\d+d \d{2}:\d{2}:\d{2}', lines[0]):
        r.ok("uptime", lines[0])
    else:
        r.fail("uptime", f"unexpected: {lines}")

    # heartbeat LED - read config, visual check if enabled
    lines = sh.cmd("config.get device.heartbeat_s")
    hb_val = lines[0].strip() if lines else "-1"
    try:
        hb_s = int(hb_val)
    except ValueError:
        hb_s = -1
    if hb_s < 0:
        r.ok("heartbeat LED", "disabled in config (device.heartbeat_s = -1)")
    else:
        interval = max(hb_s, 5)
        print(f"  {DIM}Heartbeat configured: every {interval} s. Waiting {interval + 2} s...{RESET}")
        time.sleep(interval + 2)
        if r.ask(f"Did the blue LED (CHGLED) pulse once in the last {interval} s?"):
            r.man("heartbeat LED", f"every {interval} s")
        else:
            r.warn("heartbeat LED", "no pulse observed - check device.heartbeat_s and PMU wiring")

    # selftest - runs last; parses its own [PASS]/[FAIL]/[WARN] lines
    lines = sh.cmd("selftest", wait=4.0)
    summary_line = next((l for l in lines if re.match(r'=== \d+ passed', l)), None)
    if summary_line:
        m = re.match(r'=== (\d+) passed, (\d+) failed', summary_line)
        passed, failed = int(m.group(1)), int(m.group(2))
        warns = [l for l in lines if l.startswith("[WARN]")]
        if failed == 0:
            r.ok("selftest", f"{passed} passed" + (f", {len(warns)} warned" if warns else ""))
        else:
            r.fail("selftest", f"{passed} passed, {failed} failed")
            for l in lines:
                if l.startswith("[FAIL]"):
                    print(f"      {RED}{l}{RESET}")
        for w in warns:
            print(f"      {YELLOW}{w}{RESET}")
    else:
        r.fail("selftest", f"no summary line - raw: {lines[:4]}")


def test_filesystem(r):
    r.group("2 · Filesystem")
    sh = r.sh

    # ls /
    lines = sh.cmd("fs.ls /")
    if lines and not any("error" in l.lower() for l in lines):
        r.ok("fs.ls /", f"{len(lines)} entries")
    else:
        r.warn("fs.ls /", f"empty or error: {lines}")

    # fs.cat /config.json
    lines = sh.cmd("fs.cat /config.json", wait=2.0)
    combined = " ".join(lines)
    if "{" in combined and '"broker"' in combined:
        r.ok("fs.cat /config.json", "valid JSON content")
    else:
        r.fail("fs.cat /config.json", "missing expected content")

    # write / cat / rm cycle
    path    = "/test_fw_check.txt"
    payload = "thesada-test-ok"

    lines = sh.cmd(f"fs.write {path} {payload}")
    if lines and "Wrote" in lines[0]:
        r.ok(f"fs.write {path}")
    else:
        r.fail(f"fs.write {path}", f"output: {lines}")

    lines = sh.cmd(f"fs.cat {path}")
    if lines and payload in lines[0]:
        r.ok(f"fs.cat {path} (verify content)")
    else:
        r.fail(f"fs.cat {path} (verify content)", f"got: {lines}")

    lines = sh.cmd(f"fs.rm {path}")
    if lines and "Removed" in lines[0]:
        r.ok(f"fs.rm {path}")
    else:
        r.fail(f"fs.rm {path}", f"output: {lines}")

    # df
    lines = sh.cmd("fs.df")
    lfs_line = next((l for l in lines if "LittleFS:" in l), None)
    sd_line  = next((l for l in lines if l.lstrip().startswith("/sd:") or "SD card:" in l), None)

    if lfs_line:
        r.ok("fs.df (LittleFS)", lfs_line.strip())
    else:
        r.fail("fs.df (LittleFS)", f"no LittleFS line: {lines}")

    if sd_line and "not mounted" not in sd_line:
        r.ok("df (SD card)", sd_line.strip())
    elif sd_line:
        r.warn("df (SD card)", "not mounted")
    else:
        r.warn("df (SD card)", "no SD line in df output")


def test_chunked_io(r):
    """Test chunked file I/O: fs.write, fs.append, chunked fs.cat."""
    r.group("2b · Chunked I/O")
    sh = r.sh

    path = "/test_chunked.txt"
    part1 = "hello-chunk-one"
    part2 = "-appended"

    # fs.write creates file (truncate mode)
    lines = sh.cmd(f"fs.write {path} {part1}")
    if lines and "Wrote" in lines[0]:
        r.ok(f"fs.write {path}", lines[0])
    else:
        r.fail(f"fs.write {path}", f"output: {lines}")

    # fs.append adds to existing file
    lines = sh.cmd(f"fs.append {path} {part2}")
    if lines and "Appended" in lines[0]:
        r.ok(f"fs.append {path}", lines[0])
    else:
        r.fail(f"fs.append {path}", f"output: {lines}")

    # fs.cat (line-by-line) should show combined content
    lines = sh.cmd(f"fs.cat {path}")
    combined = " ".join(lines) if lines else ""
    expected = part1 + part2
    if expected in combined:
        r.ok(f"fs.cat {path} (combined)", f"content matches: {expected}")
    else:
        r.fail(f"fs.cat {path} (combined)", f"expected '{expected}', got: {lines}")

    # fs.write again should truncate (not append)
    lines = sh.cmd(f"fs.write {path} overwritten")
    lines = sh.cmd(f"fs.cat {path}")
    content = lines[0] if lines else ""
    if content == "overwritten":
        r.ok("fs.write truncates", "content replaced on second write")
    else:
        r.fail("fs.write truncates", f"expected 'overwritten', got: {content}")

    # Clean up
    sh.cmd(f"fs.rm {path}")

    # Chunked fs.cat on config.json (known to exist and be >50 bytes)
    # Note: chunked mode (offset+length) only works over MQTT CLI.
    # Serial/HTTP fs.cat returns line-by-line output without chunking metadata.
    # This test verifies the line-by-line path still works after the chunked
    # code was added (regression check).
    lines = sh.cmd("fs.cat /config.json", wait=2.0)
    combined = " ".join(lines)
    if "{" in combined and "}" in combined:
        r.ok("fs.cat /config.json (regression)", f"{len(lines)} lines")
    else:
        r.fail("fs.cat /config.json (regression)", f"unexpected: {lines[:3]}")


def test_config(r):
    r.group("3 · Config")
    sh = r.sh

    for key in ("device.name", "mqtt.broker", "mqtt.topic_prefix"):
        lines = sh.cmd(f"config.get {key}")
        val   = lines[0].strip('"') if lines else ""
        if val and val not in ("null", "Key not found"):
            r.ok(f"config.get {key}", val)
        else:
            r.warn(f"config.get {key}", "null or missing")

    lines = sh.cmd("config.dump", wait=2.0)
    combined = " ".join(lines)
    if "{" in combined and "mqtt" in combined and "device" in combined:
        r.ok("config.dump", f"{len(lines)} lines")
    else:
        r.fail("config.dump", "no JSON or missing expected keys")


def test_secrets(r):
    r.group("3b · Secrets")
    sh = r.sh
    FIELD = "mqtt.password"

    def secret_info():
        # A prior group's large output (config.dump) can leave stale lines in
        # the serial buffer; retry until the presence table actually appears.
        lines = []
        for _ in range(3):
            lines = sh.cmd("secret.info")
            if any(l.split() and l.split()[-1] in ("nvs", "config/none") for l in lines):
                break
        return lines

    def info_state(field):
        for l in secret_info():
            parts = l.split()
            if len(parts) >= 2 and parts[0] == field:
                return parts[-1]
        return None

    # Non-credential-looking probe; never passed to a printed detail so no
    # secret-shaped data reaches the result log.
    PROBE = "benchValue123"

    # Drains/resyncs the buffer before the first assertion below.
    base = info_state(FIELD)

    # An unknown field must be rejected, never silently written to a wrong key.
    if "unknown field" in " ".join(sh.cmd("secret.set bogus.field x")).lower():
        r.ok("secret.set rejects unknown field")
    else:
        r.fail("secret.set rejects unknown field")

    if base == "config/none":
        # Unprovisioned: safe to run the full cycle and restore to config/none.
        sh.cmd(f"secret.set {FIELD} {PROBE}")
        r.ok("secret.set -> info=nvs") if info_state(FIELD) == "nvs" \
            else r.fail("secret.set -> info=nvs")

        # secret.info must report presence only, never echo the stored value.
        if PROBE not in " ".join(secret_info()):
            r.ok("secret.info hides value")
        else:
            r.fail("secret.info hides value")

        sh.cmd(f"secret.clear {FIELD}")
        r.ok("secret.clear -> info=config/none") if info_state(FIELD) == "config/none" \
            else r.fail("secret.clear -> info=config/none")
    elif base == "nvs":
        r.warn("secret set/clear cycle skipped", "field already provisioned")
    else:
        r.warn("secret.info unavailable", "field not listed")


def _uptime_secs(sh):
    """Parse `uptime` (e.g. '0d 00:02:25') to total seconds, or None."""
    for l in sh.cmd("uptime"):
        m = re.search(r'(\d+)d\s+(\d+):(\d+):(\d+)', l)
        if m:
            d, h, mi, s = map(int, m.groups())
            return d * 86400 + h * 3600 + mi * 60 + s
    return None


def test_network(r):
    r.group("4 · Network")
    sh = r.sh

    # net.ip - WiFi block
    lines = sh.cmd("net.ip")
    wifi_line = lines[0] if lines else ""
    if "connected" in wifi_line and "disconnected" not in wifi_line:
        ip_line = next((l for l in lines if "IP:" in l), "")
        r.ok("net.ip WiFi", ip_line.strip() if ip_line else wifi_line)
    else:
        r.fail("net.ip WiFi", wifi_line)

    # net.ip - cellular stack reported separately (v1.4.7+). On a build
    # with the cellular module a "Cellular:" line is always present
    # (connected or down); builds without it omit the line entirely.
    cell_line = next((l for l in lines if "Cellular:" in l), "")
    if cell_line:
        r.ok("net.ip cellular line", cell_line.strip())
    else:
        r.warn("net.ip cellular line", "no Cellular line (cellular module not built in?)")

    # net.ping (DNS resolve) - output now tags the transport (via WiFi /
    # via cellular).
    lines = sh.cmd("net.ping 8.8.8.8", wait=3.0)
    ping_line = lines[0] if lines else ""
    if "resolved to" in ping_line and "via" in ping_line:
        r.ok("net.ping (DNS resolve)", ping_line)
    elif "resolved to" in ping_line:
        r.warn("net.ping (DNS resolve)", f"resolved but no transport tag: {ping_line}")
    else:
        r.fail("net.ping (DNS resolve)", f"output: {lines}")

    # ntp
    lines = sh.cmd("net.ntp")
    ntp_line = lines[0] if lines else ""
    ts_line  = next((l for l in lines if "log timestamps:" in l), "")
    if "synced" in ntp_line:
        utc = re.search(r'UTC: (\S+)', ntp_line)
        detail = utc.group(1) if utc else ntp_line
        if "active" in ts_line:
            detail += "  (log timestamps active)"
        r.ok("net.ntp", detail)
    else:
        r.warn("net.ntp", ntp_line)

    # net.ntp set (manual time)
    import time as _time
    epoch = str(int(_time.time()))
    lines = sh.cmd(f"net.ntp set {epoch}")
    set_line = lines[0] if lines else ""
    if "Time set to" in set_line:
        r.ok("net.ntp set (epoch)", set_line)
    else:
        r.fail("net.ntp set (epoch)", set_line)

    lines = sh.cmd("net.ntp set 0")
    err_line = lines[0] if lines else ""
    if "Invalid" in err_line:
        r.ok("net.ntp set (invalid)", "rejects epoch 0")
    else:
        r.fail("net.ntp set (invalid)", err_line)

    # net.ntp sync (v1.4.7+) - with WiFi up the device reports the SNTP
    # client is already handling it; with WiFi down + cellular it would
    # drive AT+CNTP. Either acknowledgement line is a pass.
    lines = sh.cmd("net.ntp sync", wait=5.0)
    sync_line = lines[0] if lines else ""
    if any(k in sync_line for k in ("WiFi up", "Synced", "Syncing", "No transport")):
        r.ok("net.ntp sync", sync_line)
    else:
        r.fail("net.ntp sync", f"output: {lines}")

    # mqtt
    lines = sh.cmd("net.mqtt")
    mqtt_line = lines[0] if lines else ""
    if "connected" in mqtt_line and "disconnected" not in mqtt_line:
        broker_line = next((l for l in lines if "broker:" in l), "")
        r.ok("net.mqtt", broker_line.strip() if broker_line else mqtt_line)
    else:
        r.fail("net.mqtt", mqtt_line)

    # net.mqtt transport line (v1.4.7+)
    transport_line = next((l for l in lines if "transport:" in l), "")
    if transport_line:
        r.ok("net.mqtt transport", transport_line.strip())
    else:
        r.fail("net.mqtt transport", "no transport line")

    # net.http (v1.4.7+) - single auto-routing HTTPS GET command. The
    # WiFi path runs on a dedicated deep-stack task; before that fix the
    # TLS handshake overflowed the main-loop stack and silently reset the
    # board. --insecure keeps the test CA-agnostic. The command must
    # return a clean status line + done marker, AND the device must not
    # reset (uptime must not go backwards).
    before = _uptime_secs(sh)
    lines = sh.cmd("net.http --insecure https://example.com", wait=30.0)
    status_line = next((l for l in lines if "status=" in l), "")
    got_done    = any("--- done ---" in l for l in lines)
    after = _uptime_secs(sh)
    reset = before is not None and after is not None and after < before
    if reset or after is None:
        r.fail("net.http", "device reset during net.http (stack overflow regression?)")
    elif status_line and got_done:
        r.ok("net.http", status_line.strip())
    else:
        r.fail("net.http", f"output: {lines[:3]}")


def test_shell(r):
    r.group("5 · Shell")
    sh = r.sh

    # help
    lines = sh.cmd("help")
    if lines and "thesada-fw shell" in lines[0]:
        cmd_lines = [l for l in lines if re.match(r'\s{2}\S', l)]
        r.ok("help", f"{len(cmd_lines)} commands listed")
    else:
        r.fail("help", f"unexpected: {lines[:2]}")

    # module.list
    lines = sh.cmd("module.list")
    rows = [l for l in lines[1:] if "[x]" in l or "[ ]" in l] if lines else []
    if lines and "Registered modules" in lines[0] and rows:
        enabled = [l.split("[x]")[1].strip() for l in rows if "[x]" in l]
        r.ok("module.list", f"enabled: {', '.join(enabled)}" if enabled else "none enabled")
    else:
        r.fail("module.list", f"output: {lines[:2]}")


def _config_enabled(sh, key):
    """Return True/False for <key>.enabled, or None when the key is absent."""
    lines = sh.cmd(f"config.get {key}.enabled")
    val   = lines[0].strip().strip('"').lower() if lines else ""
    if val in ("true", "1"):
        return True
    if val in ("false", "0"):
        return False
    return None   # null / Key not found


def test_module_gating(r):
    """Runtime enabled-gate invariant.

    For every module reported by `module.status`, its runtime activation
    (active vs 'disabled') must agree with config[<key>].enabled, defaulting
    to the module's tier (core = on, optional = off) when the key is absent.
    Read-only - no reflash; validates whatever config is on the device now.
    """
    r.group("5b · Module gating")
    if r.is_skipped("gating"):
        r.skip("module gating")
        return
    sh = r.sh

    lines = sh.cmd("module.status")
    rows  = [l for l in lines if l.startswith("  ") and l.strip()
             and not _LOG_RE.match(l.strip())]
    if not rows:
        r.fail("module.status", f"no module rows: {lines[:2]}")
        return

    for l in rows:
        name      = l.strip().split()[0]
        remainder = l.strip()[len(name):].strip()
        disabled  = (remainder == "disabled")   # exact match - registry text
        gate      = MODULE_GATES.get(name)
        if gate is None:
            r.warn(name, "unknown module - add to MODULE_GATES")
            continue
        key, is_core = gate
        cfg = _config_enabled(sh, key)
        # Absent key -> tier default: core on (not disabled), optional off.
        expected_disabled = (cfg is False) if cfg is not None else (not is_core)
        cfgstr = {True: "true", False: "false", None: "absent"}[cfg]
        if disabled == expected_disabled:
            state = "disabled" if disabled else "active"
            r.ok(name, f"{state} ({key}.enabled={cfgstr})")
        else:
            want = "disabled" if expected_disabled else "active"
            r.fail(name, f"runtime {'disabled' if disabled else 'active'} but "
                         f"config implies {want} ({key}.enabled={cfgstr}, core={is_core})")


def _get_device_ip(sh):
    """Parse device IP from ifconfig output."""
    lines = sh.cmd("net.ip")
    for l in lines:
        m = re.search(r'IP:\s+(\d+\.\d+\.\d+\.\d+)', l)
        if m:
            return m.group(1)
    return None


def test_api_cmd(r, ip, web_user, web_pass):
    r.group("6b · /api/cmd (HTTP)")

    if not ip:
        r.warn("api/cmd", "device IP unknown - run ifconfig manually")
        return
    if not web_pass:
        r.skip("api/cmd (pass --web-pass to enable)")
        return

    url = f"http://{ip}/api/cmd"
    good_auth = "Basic " + base64.b64encode(f"{web_user}:{web_pass}".encode()).decode()
    bad_auth  = "Basic " + base64.b64encode(b"admin:wrongpassword").decode()

    def post(cmd, auth=good_auth):
        body = json.dumps({"cmd": cmd}).encode()
        req = urllib.request.Request(url, data=body, headers={
            "Content-Type":  "application/json",
            "Authorization": auth,
        })
        try:
            with urllib.request.urlopen(req, timeout=5) as resp:
                return resp.status, json.loads(resp.read())
        except urllib.error.HTTPError as e:
            return e.code, {}
        except Exception as e:
            return 0, {"error": str(e)}

    # version command returns firmware version string
    status, data = post("version")
    if status == 200 and data.get("ok") and data.get("output") and "thesada-fw" in data["output"][0]:
        r.ok("api/cmd version", data["output"][0])
    else:
        r.fail("api/cmd version", f"status={status} data={data}")

    # heap command returns free heap info
    status, data = post("heap")
    if status == 200 and data.get("ok") and data.get("output") and "Free:" in data["output"][0]:
        r.ok("api/cmd heap", data["output"][0])
    else:
        r.fail("api/cmd heap", f"status={status} data={data}")

    # unknown command replies ok:false with "Unknown command" (ledger 2026-11-01)
    status, data = post("xyzzy_not_a_command")
    if status == 200 and data.get("ok") is False and data.get("output") and "Unknown" in data["output"][0]:
        r.ok("api/cmd unknown command error")
    else:
        r.fail("api/cmd unknown command error", f"status={status} data={data}")

    # wrong password → 401
    status, _ = post("version", auth=bad_auth)
    if status == 401:
        r.ok("api/cmd auth required", "401 on wrong password")
    else:
        r.fail("api/cmd auth required", f"expected 401, got {status}")

    # malformed body → 400
    body = b"not json at all"
    req  = urllib.request.Request(url, data=body, headers={
        "Content-Type":  "application/json",
        "Authorization": good_auth,
    })
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            data = json.loads(resp.read())
            if not data.get("ok"):
                r.ok("api/cmd bad body → error", data.get("error", "ok:false"))
            else:
                r.fail("api/cmd bad body", "expected ok:false")
    except urllib.error.HTTPError as e:
        if e.code == 400:
            r.ok("api/cmd bad body → 400")
        else:
            r.fail("api/cmd bad body", f"unexpected {e.code}")
    except Exception as e:
        r.warn("api/cmd bad body", str(e))


def _module_disabled(sh, display_name):
    """True if `module.status` reports the named module as gated off."""
    for l in sh.cmd("module.status"):
        s = l.strip()
        if s.startswith(display_name):
            return s[len(display_name):].strip() == "disabled"
    return False   # not registered (not compiled in) - treat as not-disabled


def test_lua(r):
    r.group("6 · Lua")
    sh = r.sh

    # Lua commands only exist when ScriptEngine is compiled AND active. Skip
    # (not fail) when the module is absent from this build or gated off - a
    # build/gate choice is not a Lua regression.
    statuses = sh.cmd("module.status")
    se = next((l for l in statuses if l.strip().startswith("ScriptEngine")), None)
    if se is None:
        r.skip("lua (ScriptEngine not compiled in this build)")
        return
    if se.strip()[len("ScriptEngine"):].strip() == "disabled":
        r.skip("lua (ScriptEngine disabled - set lua.enabled:true to test)")
        return

    # return value
    lines = sh.cmd("lua.exec return 42")
    if lines and "42" in lines[0]:
        r.ok("lua.exec return value", "return 42 → 42")
    else:
        r.fail("lua.exec return value", f"got: {lines}")

    # no-return value → OK
    lines = sh.cmd('lua.exec Log.info("fw-test-ping")')
    if lines and lines[0] == "OK":
        r.ok("lua.exec no-return (OK)")
    else:
        r.fail("lua.exec no-return", f"expected 'OK', got: {lines}")

    # error handling
    lines = sh.cmd("lua.exec this_is_not!!valid_lua")
    if lines and "Error:" in lines[0]:
        r.ok("lua.exec error handling")
    else:
        r.fail("lua.exec error handling", f"expected Error:, got: {lines}")

    # string, table and math are the library tables, not their names
    lines = sh.cmd("lua.exec return type(math)..type(table)..type(string)..table.concat({math.floor(2.7)})")
    if lines and lines[0] == "tabletabletable2":
        r.ok("lua stdlib globals", "math, table, string are tables")
    else:
        r.fail("lua stdlib globals", f"expected tabletabletable2, got: {lines}")

    # reload
    lines = sh.cmd("lua.reload", wait=4.0)
    if lines and "reloaded" in lines[-1].lower():
        r.ok("lua.reload")
    else:
        r.warn("lua.reload", f"output: {lines}")
