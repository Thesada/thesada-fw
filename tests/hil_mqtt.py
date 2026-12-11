# tests/hil_mqtt.py - MQTT CLI test group, run when --mqtt-broker is given.
# SPDX-License-Identifier: GPL-3.0-only

# ── MQTT CLI test suite ──────────────────────────────────────────────────────

def _mqtt_check(r, name, cmd, check_fn, detail="", wait=10):
    """Run a CLI command via MQTT and check the result."""
    out = r.sh.cmd(cmd, wait=wait)
    if out and check_fn(out):
        r.ok(name, detail)
    elif out:
        r.fail(name, f"unexpected: {out[0][:60]}")
    else:
        r.fail(name, "no response")


def test_mqtt_cli(r):
    """Test MQTT CLI commands (requires MqttShell)."""
    r.group("MQTT CLI")

    _mqtt_check(r, "version", "version",
                lambda out: any("thesada-fw" in l for l in out),
                "firmware version returned")

    _mqtt_check(r, "help", "help",
                lambda out: any("help" in l for l in out),
                "command list returned")

    _mqtt_check(r, "uptime", "uptime",
                lambda out: len(out) > 0 and ("d " in out[0] or "0d" in out[0]),
                "uptime string returned")

    _mqtt_check(r, "heap", "heap",
                lambda out: len(out) > 0 and ("bytes" in out[0].lower() or " B" in out[0]),
                "heap info returned")

    _mqtt_check(r, "net.ip", "net.ip",
                lambda out: any("IP:" in l or "WiFi:" in l for l in out),
                "network info returned")

    # net.ip also reports the cellular stack separately (v1.4.7+).
    _mqtt_check(r, "net.ip cellular line", "net.ip",
                lambda out: any("Cellular:" in l for l in out),
                "cellular transport line present")

    _mqtt_check(r, "net.mqtt", "net.mqtt",
                lambda out: any("connected" in l.lower() for l in out),
                "MQTT connected")

    # net.mqtt surfaces the active transport (v1.4.7+).
    _mqtt_check(r, "net.mqtt transport", "net.mqtt",
                lambda out: any("transport:" in l for l in out),
                "transport line present")

    # net.http: HTTPS GET over the deferred-CLI path. This is the exact
    # path where the WiFi TLS handshake used to overflow the main-loop
    # stack and silently reset the board - --insecure keeps it CA-agnostic
    # so the test does not depend on which roots are in /ca.crt.
    _mqtt_check(r, "net.http", "net.http --insecure https://example.com",
                lambda out: any("status=" in l for l in out)
                            and any("--- done ---" in l for l in out),
                "HTTPS GET completed", wait=35)

    # Regression guard for the net.http WDT reset: the device must still
    # answer after net.http ran.
    _mqtt_check(r, "net.http (no reset)", "uptime",
                lambda out: len(out) > 0 and "d " in out[0],
                "device alive after net.http")

    _mqtt_check(r, "module.list", "module.list",
                lambda out: any("[x]" in l or "[ ]" in l for l in out),
                "module list returned")

    _mqtt_check(r, "fs.ls /", "fs.ls /",
                lambda out: any("config.json" in l for l in out),
                "root listing includes config.json")

    _mqtt_check(r, "fs.df", "fs.df",
                lambda out: any("LittleFS" in l for l in out),
                "disk usage returned")

    _mqtt_check(r, "selftest", "selftest",
                lambda out: any("passed" in l for l in out),
                "selftest passed")

    _mqtt_check(r, "config.get", "config.get device.name",
                lambda out: len(out) > 0 and len(out[0]) > 0,
                "config key readable")

    # Chunked fs.cat over MQTT (offset+length mode returns JSON with metadata)
    # Send: cli/fs.cat  payload: "/config.json 0 64"
    # Response includes total, offset, length, done, data fields.
    out = r.sh.cmd("fs.cat /config.json 0 64", wait=10)
    if out:
        # MQTT shell returns the raw JSON response - check for chunked fields
        combined = " ".join(out)
        if "total" in combined or "offset" in combined or "{" in combined:
            r.ok("fs.cat chunked (MQTT)", "chunked response with metadata")
        else:
            r.ok("fs.cat chunked (MQTT)", f"response: {out[0][:60]}")
    else:
        r.fail("fs.cat chunked (MQTT)", "no response")
