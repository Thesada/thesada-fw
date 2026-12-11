# tests/hil_manual.py - Manual and assisted HIL groups.
# SPDX-License-Identifier: GPL-3.0-only

import time
import re
import json
import os
import ssl
import urllib.request
import urllib.error
from hil_common import (
    CYAN,
    DIM,
    RESET,
    YELLOW,
)


# ── Manual test groups ────────────────────────────────────────────────────────

def test_manual_sensors(r):
    key = "sensors"
    r.group("7 · Sensors (manual)")
    if r.is_skipped(key):
        r.skip("temperature readings")
        r.skip("ADS1115 current readings")
        return

    print(f"  {DIM}Sensor readings publish to MQTT every interval_s.")
    print(f"  Check your broker or the web dashboard at /api/state.{RESET}\n")

    if r.ask("Are temperature sensor readings visible and reasonable?"):
        count = r.ask_value("How many sensors reporting?")
        r.man("temperature readings", f"{count} sensor(s) visible")
    else:
        r.warn("temperature readings", "not confirmed")

    if r.ask("Are ADS1115 current readings visible on MQTT?"):
        r.man("ADS1115 readings", "readings visible")
    else:
        r.warn("ADS1115 readings", "not confirmed")


def test_manual_ads1115(r):
    key = "ads1115"
    r.group("8 · ADS1115 load test (manual)")
    if r.is_skipped(key):
        r.skip("ads1115 load test")
        return

    print(f"  {DIM}Requires a known electrical load connected to a pump channel.{RESET}\n")

    if not r.ask("Do you have a load available to connect?"):
        r.skip("ads1115 load test (no hardware)")
        return

    r.pause("Connect load to house_pump channel, then press Enter")
    print(f"  {DIM}Waiting 70 s for next ADS1115 read cycle (interval_s = 60)...{RESET}")
    time.sleep(70)

    if r.ask("Is the ADS1115 current reading non-zero and expected for your load?"):
        val = r.ask_value("Observed reading (V)")
        r.man("ads1115 load test", f"{val} V")
    else:
        r.fail("ads1115 load test", "reading zero or unexpected with load connected")


def test_manual_mqtt_publish(r):
    key = "mqtt"   # matches the documented --skip group name
    r.group("9 · MQTT publish (manual)")
    if r.is_skipped(key):
        r.skip("mqtt publish test")
        return

    sh = r.sh

    lines  = sh.cmd("config.get mqtt.topic_prefix")
    prefix = lines[0].strip('"') if lines and lines[0] not in ("null", "") else "thesada/node"
    topic  = f"{prefix}/test/fw-check"

    lines = sh.cmd(f'lua.exec MQTT.publish("{topic}", "fw-test-ok")')
    print(f"\n  Topic:   {CYAN}{topic}{RESET}")
    print(f"  Payload: {CYAN}fw-test-ok{RESET}\n")

    if r.ask("Did your MQTT broker receive the message?"):
        r.man("mqtt publish (Lua)", f"topic: {topic}")
    else:
        r.fail("mqtt publish (Lua)", "message not received at broker")


def test_manual_live_alert(r):
    # Sends a real Telegram message and app alert, so it runs only with --live-alert.
    r.group("9b · Live alert (manual, opt-in)")
    if r.is_skipped("live_alert"):
        r.skip("live alert test (needs --live-alert)")
        return
    lines = r.sh.cmd('lua.exec if not Telegram.broadcast("thesada-fw bench test, please ignore", "bench_test") then error("broadcast refused") end')
    if not lines or "OK" not in " ".join(lines):
        r.fail("live alert (Lua)", f"broadcast refused: {lines}")
        return
    if r.ask("Did Telegram and the app alert history (code bench_test) both get it?"):
        r.man("live alert (Lua)", "code bench_test")
    else:
        r.fail("live alert (Lua)", "not received")


def test_manual_ota(r):
    key = "ota"
    r.group("10 · OTA")
    if r.is_skipped(key):
        r.skip("ota test")
        return

    sh = r.sh

    # ── Part 1: automated manifest URL reachability check ─────────────────────
    lines        = sh.cmd("config.get ota.manifest_url")
    manifest_url = lines[0].strip('"') if lines else ""

    if not manifest_url or manifest_url in ("null", ""):
        r.warn("ota manifest_url", "not configured - add ota.manifest_url to config")
    else:
        try:
            req = urllib.request.Request(manifest_url,
                                         headers={"User-Agent": "thesada-fw-test/1.0"})
            # Python builds without a CA bundle (macOS PlatformIO) also get the system file.
            ctx = ssl.create_default_context()
            if os.path.exists("/etc/ssl/cert.pem"):
                try:
                    ctx.load_verify_locations(cafile="/etc/ssl/cert.pem")
                except (ssl.SSLError, OSError):
                    ctx = ssl.create_default_context()
            with urllib.request.urlopen(req, timeout=10, context=ctx) as resp:
                body = resp.read()
                if resp.status == 200:
                    try:
                        manifest = json.loads(body)
                        ver      = manifest.get("version", "?")
                        sha      = manifest.get("sha256", "")
                        url_ok   = bool(manifest.get("url", ""))
                        if sha and url_ok:
                            r.ok("ota manifest reachable",
                                 f"v{ver}  sha256: {sha[:16]}...")
                        else:
                            r.warn("ota manifest reachable",
                                   f"v{ver} - missing url or sha256 fields")
                    except json.JSONDecodeError:
                        r.warn("ota manifest reachable", "200 OK but not valid JSON")
                else:
                    r.fail("ota manifest reachable", f"HTTP {resp.status}")
        except urllib.error.HTTPError as e:
            r.fail("ota manifest reachable", f"HTTP {e.code}")
        except Exception as e:
            r.fail("ota manifest reachable", str(e))

    # ── Part 2: optional MQTT trigger ─────────────────────────────────────────
    lines  = sh.cmd("config.get mqtt.topic_prefix")
    prefix = lines[0].strip('"') if lines and lines[0] not in ("null", "") else "thesada/node"
    topic  = f"{prefix}/cli/ota.check"

    print(f"\n  {DIM}Optional: publish to {topic} to trigger a live OTA check on the device.")
    print(f"  Skip this if you have no broker access or manifest_url is not set.{RESET}\n")

    if r.ask("Trigger OTA via MQTT now?", default="n"):
        print(f"  Topic:   {CYAN}{topic}{RESET}")
        print(f"  Payload: {CYAN}check{RESET}\n")
        r.pause("Publish the MQTT message, then press Enter")
        time.sleep(3.0)
        print(f"  {DIM}Check serial log for [INF][OTA] or [WRN][OTA].{RESET}\n")
        if r.ask("Did the device log an OTA check attempt?"):
            r.man("ota trigger", "OTA check initiated")
        else:
            r.warn("ota trigger", "no OTA activity observed")


def test_manual_websocket(r):
    key = "websocket"
    r.group("11 · WebSocket terminal (manual)")
    if r.is_skipped(key):
        r.skip("websocket terminal test")
        return

    sh = r.sh

    lines = sh.cmd("net.ip")
    ip    = ""
    for l in lines:
        m = re.search(r'IP:\s+(\d+\.\d+\.\d+\.\d+)', l)
        if m:
            ip = m.group(1)
            break

    print(f"  {DIM}Open the web admin panel and use the Terminal tab.{RESET}\n")
    if ip:
        print(f"  URL: {CYAN}http://{ip}/{RESET}  → Admin → Terminal\n")

    r.pause("Navigate to the terminal tab, press Enter when ready")
    print(f"  Type {CYAN}version{RESET} in the web terminal.\n")

    if r.ask("Did the web terminal respond with the firmware version?"):
        r.man("websocket terminal", f"IP: {ip}")
    else:
        r.fail("websocket terminal", "no response in web terminal")

    print(f"  Type {CYAN}help{RESET} in the web terminal.\n")
    if r.ask("Did the help command list all commands?"):
        r.man("websocket help command")
    else:
        r.warn("websocket help command", "not confirmed")


def test_manual_sd_log(r):
    key = "sd"
    r.group("12 · SD logging (manual)")
    if r.is_skipped(key):
        r.skip("sd log check")
        return

    sh = r.sh

    lines     = sh.cmd("fs.ls /sd/", wait=10.0)  # a card with hundreds of logs lists slowly
    log_files = [l for l in lines if ".csv" in l.lower()]

    if not log_files:
        r.warn("sd log files", "no .csv files found on /sd/")
        return

    r.ok("sd log files present", f"{len(log_files)} log file(s)")

    # Inspect the newest log small enough to read: serial fs.cat sends the whole file.
    sized = []
    for l in log_files:
        parts = l.strip().split()
        if parts and parts[0].isdigit():
            sized.append((int(parts[0]), parts[-1]))
    if not sized:
        r.skip(f"sd log content ({log_files[-1].strip().split()[-1]}: no size in the listing)")
        return
    readable = [(size, name) for size, name in sized if size <= 64 * 1024]
    if not readable:
        r.skip("sd log content (every log is over 64 KiB, too big to read over serial)")
        return
    last_size, last_name = readable[-1]
    last_path = last_name if last_name.startswith("/") else f"/sd/{last_name}"
    # 115200 baud moves about 11.5 KB/s, so wait for the whole file with margin.
    lines     = sh.cmd(f"fs.cat {last_path}", wait=max(3.0, last_size / 11520 * 1.5 + 1.0))
    received  = sum(len(l) + 1 for l in lines)
    if lines and received < last_size * 0.9:
        r.warn("sd log content", f"{last_name}: read {received} of {last_size} bytes, output incomplete")
        return

    if lines and len(lines) >= 2:
        print(f"\n  {DIM}Last 3 lines of {last_name}:{RESET}")
        for l in lines[-3:]:
            print(f"    {DIM}{l}{RESET}")
        print()
        if r.ask("Do the log entries look correct (timestamps, sensor values)?"):
            r.man("sd log content", f"{len(lines)} lines in {last_name}")
        else:
            r.warn("sd log content", "content not confirmed")
    else:
        r.warn("sd log content", f"{last_name} is empty or unreadable")


def test_manual_cellular(r):
    key = "cellular"
    r.group("13 · Cellular fallback (manual)")
    if r.is_skipped(key):
        r.skip("cellular fallback test")
        return

    sh = r.sh

    # WiFi is always primary. Cellular activates only when ALL WiFi networks fail.
    # To trigger fallback without disconnecting the antenna, set a wrong WiFi
    # password in config.json temporarily - the device will fail all SSID attempts
    # and hand off to cellular.
    print(f"  {DIM}WiFi is primary. Cellular activates when all WiFi networks fail.")
    print(f"  Two ways to trigger fallback:{RESET}")
    print(f"    {CYAN}A){RESET} {DIM}Physically disconnect the WiFi antenna, restart.")
    print(f"    {CYAN}B){RESET} {DIM}Set a wrong WiFi password in config.json, restart, then restore.{RESET}\n")

    method = r.ask_value("Choose method A or B (or press Enter to skip)")
    if method.upper() not in ("A", "B"):
        r.skip("cellular fallback (skipped)")
        return

    if method.upper() == "B":
        print(f"\n  {DIM}Edit config.json → wifi.networks[0].password to an invalid value.")
        print(f"  Save (Admin → Config → Save), the device will restart automatically.{RESET}\n")
        r.pause("Set wrong WiFi password and wait for restart, then press Enter")
    else:
        r.pause("Disconnect WiFi antenna, then press Enter")
        print(f"  {DIM}Sending restart command...{RESET}")
        sh.cmd("restart", wait=0.5)

    print(f"  {DIM}Waiting 45 s for boot + WiFi timeout + cellular attach...{RESET}")
    time.sleep(45)

    if r.ask("Did the device attach via cellular (check serial log for [INF][Cellular])?"):
        r.man("cellular fallback", "cellular connection established")
    else:
        r.warn("cellular fallback", "cellular connection not confirmed")

    print(f"\n  {YELLOW}Restore WiFi config and restart to return to normal operation.{RESET}")
    if method.upper() == "B":
        print(f"  {DIM}Restore the correct WiFi password in Admin → Config → Save.{RESET}\n")
        r.pause("Restore WiFi config, then press Enter")
    else:
        r.pause("Reconnect WiFi antenna, then press Enter to send restart")
        sh.cmd("restart", wait=0.5)


def test_manual_config_mqtt(r):
    key = "config_mqtt"
    r.group("14 · MQTT config set/push (manual)")
    if r.is_skipped(key):
        r.skip("MQTT config set/push test")
        return

    sh = r.sh

    # Read current prefix
    lines = sh.cmd("net.mqtt")
    prefix_line = next((l for l in lines if "prefix:" in l), "")
    prefix = "thesada/node"
    m = re.search(r'prefix:\s*(\S+)', prefix_line)
    if m:
        prefix = m.group(1)

    print(f"  {DIM}MQTT prefix: {prefix}")
    print(f"  Requires mosquitto_pub on this machine and broker access.{RESET}\n")

    if not r.ask("Ready to test MQTT config set? (requires mosquitto_pub)"):
        r.skip("MQTT config set/push (skipped)")
        return

    # Test config/set on a scratch section, deleted afterwards
    if r.ask("Publish cli/config.set to set test.mqtt_set to 999?"):
        r.man("config/set", f"Publish to {prefix}/cli/config.set with payload: "
              'test.mqtt_set 999')
        r.pause("Publish the message, then press Enter")
        lines = sh.cmd("config.get test.mqtt_set")
        val = lines[0].strip('"') if lines else ""
        if val == "999":
            r.ok("config/set verify", f"test.mqtt_set set to {val}")
        else:
            r.fail("config/set verify", f"expected 999, got {val}")

        sh.cmd("config.del test")
        r.ok("config/set cleanup", "test section deleted")


def test_manual_fallback_ap(r):
    key = "fallback_ap"
    r.group("15 · Fallback AP (manual)")
    if r.is_skipped(key):
        r.skip("fallback AP test")
        return

    sh = r.sh

    print(f"  {DIM}This test temporarily breaks WiFi to trigger the fallback AP.")
    print(f"  You need a phone or laptop to connect to the AP SSID.{RESET}\n")

    if not r.ask("Ready to test fallback AP?"):
        r.skip("fallback AP (skipped)")
        return

    print(f"  {DIM}Set an invalid WiFi SSID in config.json via the web UI.")
    print(f"  Save and restart. The device should start a setup AP.{RESET}\n")
    r.pause("Set invalid WiFi SSID, save + restart, then press Enter")

    if r.ask("Did a <device-name>-setup AP appear?"):
        r.man("fallback AP started", "AP SSID visible")
    else:
        r.fail("fallback AP", "AP not detected")
        return

    if r.ask("Can you connect and access the dashboard at 192.168.4.1?"):
        r.man("captive portal", "dashboard accessible in AP mode")
    else:
        r.warn("captive portal", "dashboard not accessible")

    print(f"\n  {YELLOW}Restore the correct WiFi SSID via the AP dashboard config editor.{RESET}")
    r.pause("Restore WiFi config, then press Enter")
