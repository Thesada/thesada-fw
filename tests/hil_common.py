# tests/hil_common.py - Shells, runner, constants and port discovery shared by the HIL groups.
# SPDX-License-Identifier: GPL-3.0-only

import sys
import time
import re
import glob
import json
import base64
import urllib.request
import urllib.error


try:
    import serial
    import serial.tools.list_ports
    _SERIAL_AVAILABLE = True
except ImportError:
    _SERIAL_AVAILABLE = False
    serial = None

# ── ANSI colors ───────────────────────────────────────────────────────────────
RED    = "\033[91m"
GREEN  = "\033[92m"
YELLOW = "\033[93m"
CYAN   = "\033[96m"
BOLD   = "\033[1m"
DIM    = "\033[2m"
RESET  = "\033[0m"

# ── ESP32-S3 native USB (VID 0x303A) ─────────────────────────────────────────
ESP32_S3_VID = 0x303A

# Common USB-serial adapter VIDs (CP210x, CH340, FTDI)
ADAPTER_VIDS = (0x10C4, 0x1A86, 0x0403)

BAUD         = 115200
CMD_WAIT     = 1.5   # default seconds to wait per command

# ── Module activation gate ─────────────────────────────────────────────
# Maps a module.status display name to its (config.json subtree key, is_core).
# Core modules default ENABLED when the key is absent; optional modules default
# DISABLED. Mirror of the firmware configKey()/coreModule() overrides - keep in
# sync when adding a module.
MODULE_GATES = {
    "TemperatureModule": ("temperature", False),
    "ADS1115":           ("ads1115",     False),
    "PWMModule":         ("pwm",         False),
    "SDModule":          ("sd",          False),
    "CellularModule":    ("cellular",    True),
    "BatteryModule":     ("battery",     False),
    "GNSS":              ("gnss",        False),
    "SHT31":             ("sht31",       False),
    "TelegramModule":    ("telegram",    False),
    "HttpServer":        ("web",         False),
    "ScriptEngine":      ("lua",         False),
    "PowerManager":      ("power",       True),
}

# ── Per-board HIL profile ──────────────────────────────────────────────
# Keyed by device_id. flash_mb matches chip.info's "(N MB)" string.
# require_status lists module.status names that must be present + active for the
# board (module.status reports running modules with live state, e.g.
# "SHT31 addr=0x44 23.2C"; module.list is a separate, narrower view).
BOARD_PROFILES = {
    "node":      {"flash_mb": "8.00",  "require_status": []},
    "sht31":     {"flash_mb": "8.00",  "require_status": ["SHT31"]},
    "owb-debug": {"flash_mb": "16.00", "require_status": ["CellularModule"]},
}

# Reset reasons that mean a crash/instability rather than a clean start.
BAD_RESET_REASONS = ("panic", "int_wdt", "task_wdt", "wdt", "brownout")


# ── Port discovery ────────────────────────────────────────────────────────────

def discover_port():
    """
    Return a single serial port for an ESP32 device, or None if ambiguous.
    Priority:
      1. ESP32-S3 native USB (VID 0x303A)
      2. Common USB-serial adapters (CP210x / CH340 / FTDI)
      3. /dev/cu.usbmodem* / ttyACM* / ttyUSB* name patterns
    """
    ports = list(serial.tools.list_ports.comports())

    for p in ports:
        if p.vid == ESP32_S3_VID:
            return p.device

    for vid in ADAPTER_VIDS:
        matches = [p.device for p in ports if p.vid == vid]
        if len(matches) == 1:
            return matches[0]

    candidates = (
        glob.glob("/dev/cu.usbmodem*") +
        glob.glob("/dev/ttyACM*") +
        glob.glob("/dev/ttyUSB*")
    )
    if len(candidates) == 1:
        return candidates[0]

    return None   # ambiguous - caller will ask


def pick_port_interactive():
    ports = list(serial.tools.list_ports.comports())
    if not ports:
        print(f"{RED}No serial ports found. Connect device and retry.{RESET}")
        sys.exit(1)
    print("Available serial ports:")
    for i, p in enumerate(ports):
        desc = f"  {p.description}" if p.description else ""
        print(f"  {i + 1}. {p.device}{desc}")
    choice = input("Select port number: ").strip()
    try:
        return ports[int(choice) - 1].device
    except (ValueError, IndexError):
        print("Invalid selection.")
        sys.exit(1)


# ── Serial shell wrapper ──────────────────────────────────────────────────────

# Log lines from the firmware look like [INF][TAG] or [WRN][TAG] - two pairs
# of brackets. Shell command output uses plain text or [PASS]/[FAIL]/[WARN]
# (only one pair of brackets, no TAG). This regex matches firmware log lines.
_LOG_RE = re.compile(r'^\[(INF|WRN|ERR|DBG)\]\[')


# Firmware frame marker after each command response in console command-mode.
# First byte is EOT (0x04).
DONE_MARKER = "\x04CMD-DONE"


class DeviceShell:
    # command_mode drives the firmware's `console.mode command`: async logs are
    # suppressed on serial and each response ends with DONE_MARKER, so reads
    # frame deterministically instead of racing interleaved log output. The HIL
    # harness uses it; interactive/manual runs leave it False.
    def __init__(self, port, baud=BAUD, command_mode=False):
        print(f"{DIM}Connecting to {port} at {baud} baud...{RESET}")
        self.ser = serial.Serial(port, baud, timeout=0.1)
        self.command_mode = command_mode
        self._last_seq = -1   # last frame sequence consumed in command mode
        time.sleep(1.0)   # let device settle after DTR toggle
        self._flush()
        if command_mode:
            self._sync()
        print(f"{DIM}Connected.{RESET}\n")

    def _flush(self):
        self.ser.read_all()

    # Read one framed block. Returns (lines, seq): seq is the marker's sequence
    # number, or None on timeout without a marker. In command mode async logs
    # are off serial, so there is nothing to filter here.
    def _read_block(self, timeout):
        end = time.time() + timeout
        buf = b""
        lines = []
        while time.time() < end:
            chunk = self.ser.read(4096)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.rstrip(b"\r").decode(errors="replace")
                    if DONE_MARKER in line:
                        tail = line.split(DONE_MARKER, 1)[1].strip()
                        try:
                            return lines, int(tail)
                        except ValueError:
                            return lines, -1   # marker without parseable seq
                    if line:
                        lines.append(line)
            else:
                time.sleep(0.03)
        return lines, None

    # Read framed blocks until the marker seq == target, discarding earlier
    # blocks (a late response from a timed-out prior command). Returns
    # (lines, ok). ok=False means the target marker never arrived.
    def _read_response(self, target, timeout):
        end = time.time() + timeout
        while time.time() < end:
            lines, seq = self._read_block(end - time.time())
            if seq is None:
                return [], False                  # timed out, no marker
            if seq >= 0 and seq < target:
                continue                          # stale late block - discard
            self._last_seq = seq
            return lines, True
        return [], False

    # Re-assert command mode and prime with `version`, syncing _last_seq to the
    # device's frame counter. A freshly booted board may still be in early setup
    # (WiFi/MQTT) when the first command lands, so retry until clean.
    def _sync(self, tries=6):
        for _ in range(tries):
            self.ser.reset_input_buffer()
            self.ser.write(b"console.mode command\n")
            self.ser.flush()
            _, seq = self._read_block(8.0)
            if seq is not None:
                self._last_seq = seq
                self._flush()
                self.ser.write(b"version\n")
                self.ser.flush()
                vlines, vseq = self._read_block(6.0)
                if vseq is not None and any("thesada-fw" in l for l in vlines):
                    self._last_seq = vseq
                    return True
            time.sleep(1.0)
        return False

    def send_raw(self, cmd, wait=CMD_WAIT):
        """Send a command and return its output lines."""
        if self.command_mode:
            timeout = max(wait * 4, 8.0)
            # One retry: a transient slow response times out, but seq-discard
            # keeps the channel synced, so the resend reads cleanly. A real hang
            # fails both attempts (fail-closed).
            for attempt in range(2):
                self._flush()
                target = self._last_seq + 1
                self.ser.write((cmd + "\n").encode())
                lines, ok = self._read_response(target, timeout)
                if ok:
                    return lines
                self._last_seq = target   # device will emit this seq late; skip it
            return lines
        self._flush()
        self.ser.write((cmd + "\n").encode())
        time.sleep(wait)
        raw = self.ser.read_all().decode(errors="replace")
        lines = [l.rstrip() for l in raw.splitlines()]
        # Drop blank lines and echo of the command itself.
        return [l for l in lines if l and l != cmd]

    def cmd(self, command, wait=CMD_WAIT):
        """Send command, return only non-firmware-log output lines."""
        return [l for l in self.send_raw(command, wait) if not _LOG_RE.match(l)]

    def close(self):
        if self.command_mode:
            try:
                self.ser.write(b"console.mode normal\n")
                self.ser.flush()
                time.sleep(0.3)
            except Exception:
                pass
        self.ser.close()


class HttpShell:
    """Shell interface over HTTP /api/cmd - same API as DeviceShell.

    Sends each command as POST /api/cmd and returns the output lines.
    No serial port or pyserial required.
    """

    def __init__(self, host: str, user: str, password: str):
        self.host  = host
        self._url  = f"http://{host}/api/cmd"
        self._auth = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()

        print(f"{DIM}Connecting to http://{host} ...{RESET}", end=" ", flush=True)
        try:
            req = urllib.request.Request(
                f"http://{host}/api/info",
                headers={"User-Agent": "thesada-fw-test/1.0"},
            )
            with urllib.request.urlopen(req, timeout=5) as resp:
                info = json.loads(resp.read())
            print(f"{GREEN}OK{RESET}")
            print(f"{DIM}  Device : {info.get('device', '?')}")
            print(f"  Version: v{info.get('version', '?')}{RESET}\n")
        except Exception as e:
            print(f"{RED}FAILED{RESET}")
            print(f"{RED}Cannot reach {host}: {e}{RESET}")
            sys.exit(1)

    def cmd(self, command: str, wait: float = CMD_WAIT) -> list:
        """POST command to /api/cmd, return output lines."""
        body    = json.dumps({"cmd": command}).encode()
        timeout = max(15, int(wait * 4))
        req = urllib.request.Request(
            self._url,
            data=body,
            headers={
                "Content-Type":  "application/json",
                "Authorization": self._auth,
            },
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                data = json.loads(resp.read())
                return data.get("output", [])
        except urllib.error.HTTPError as e:
            if e.code == 401:
                print(f"{RED}HTTP 401 - check --web-user / --web-pass.{RESET}")
                sys.exit(1)
            return [f"HTTP error {e.code}"]
        except Exception as e:
            return [f"Error: {e}"]

    def send_raw(self, command: str, wait: float = CMD_WAIT) -> list:
        """Alias for cmd() - HttpShell has no log-line mixing."""
        return self.cmd(command, wait)

    def close(self):
        pass  # no connection to close


# ── MQTT CLI shell ────────────────────────────────────────────────────────────

class MqttShell:
    """Shell interface over MQTT CLI - publishes to <prefix>/cli/<cmd>,
    reads response from <prefix>/cli_response.

    Requires: paho-mqtt (pip install paho-mqtt) or mosquitto_pub/sub on PATH.
    """

    def __init__(self, broker: str, port: int, user: str, password: str,
                 prefix: str, use_tls: bool = True):
        self.broker  = broker
        self.port    = port
        self.user    = user
        self.password = password
        self.prefix  = prefix
        self.use_tls = use_tls
        self._resp_topic = f"{prefix}/cli_response"

        print(f"{DIM}Testing MQTT CLI via {broker}:{port} prefix={prefix} ...{RESET}")

        # Test connectivity with a version command
        resp = self.cmd("version", wait=15)
        if resp and any("thesada-fw" in l for l in resp):
            version = resp[0] if resp else "?"
            print(f"{GREEN}OK{RESET} - {version}\n")
        else:
            print(f"{RED}FAILED - no response to version command{RESET}")
            sys.exit(1)

    def cmd(self, command: str, wait: float = CMD_WAIT) -> list:
        """Publish command to MQTT CLI, wait for response."""
        import subprocess

        # Split command into topic part and payload part
        # e.g. "config.get mqtt" -> topic=config.get, payload=mqtt
        parts = command.split(" ", 1)
        cmd_name = parts[0]
        payload = parts[1] if len(parts) > 1 else ""

        pub_topic = f"{self.prefix}/cli/{cmd_name}"
        timeout = max(15, int(wait * 4))

        tls_args = ["--capath", "/etc/ssl/certs"] if self.use_tls else []

        # Subscribe for response in background
        sub_proc = subprocess.Popen(
            ["mosquitto_sub",
             "-h", self.broker, "-p", str(self.port),
             "-u", self.user, "-P", self.password,
             *tls_args,
             "-t", self._resp_topic, "-C", "1",
             "-W", str(timeout)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )

        time.sleep(1)

        # Publish command
        subprocess.run(
            ["mosquitto_pub",
             "-h", self.broker, "-p", str(self.port),
             "-u", self.user, "-P", self.password,
             *tls_args,
             "-t", pub_topic, "-m", payload],
            capture_output=True, timeout=10
        )

        try:
            stdout, _ = sub_proc.communicate(timeout=timeout)
            if stdout:
                data = json.loads(stdout.decode())
                return data.get("output", [])
        except (subprocess.TimeoutExpired, json.JSONDecodeError):
            sub_proc.kill()
        return []

    def send_raw(self, command: str, wait: float = CMD_WAIT) -> list:
        return self.cmd(command, wait)

    def close(self):
        pass

# ── Test runner ───────────────────────────────────────────────────────────────

class Runner:
    def __init__(self, shell, skips):
        self.sh      = shell
        self.skips   = {s.lower().strip() for s in skips}
        self.results = []   # (group, name, status, detail)
        self._group  = ""

    # ── Recording ──

    def group(self, title):
        self._group = title
        print(f"\n{BOLD}{title}{RESET}")
        print("─" * 54)

    def _record(self, status, name, detail=""):
        self.results.append((self._group, name, status, detail))
        icons = {
            "pass": f"{GREEN}[PASS]{RESET}",
            "fail": f"{RED}[FAIL]{RESET}",
            "warn": f"{YELLOW}[WARN]{RESET}",
            "skip": f"{CYAN}[SKIP]{RESET}",
            "man":  f"{YELLOW}[MAN ]{RESET}",
        }
        icon   = icons.get(status, "      ")
        suffix = f" {DIM}- {detail}{RESET}" if detail else ""
        print(f"  {icon} {name}{suffix}")

    def ok(self,   name, detail=""): self._record("pass", name, detail)
    def fail(self, name, detail=""): self._record("fail", name, detail)
    def warn(self, name, detail=""): self._record("warn", name, detail)
    def skip(self, name):            self._record("skip", name)
    def man(self,  name, detail=""): self._record("man",  name, detail)

    # ── User interaction ──

    def ask(self, prompt, default=None):
        hint = " [Y/n]" if default == "y" else " [y/N]" if default == "n" else " [y/n]"
        try:
            ans = input(f"    {CYAN}>{RESET} {prompt}{hint}: ").strip().lower()
        except EOFError:
            ans = default or "n"
            print(f"{DIM}(non-interactive - defaulting to '{ans}'){RESET}")
        if not ans and default:
            return default == "y"
        return ans in ("y", "yes")

    def ask_value(self, prompt):
        try:
            return input(f"    {CYAN}>{RESET} {prompt}: ").strip()
        except EOFError:
            print(f"{DIM}(non-interactive - skipping){RESET}")
            return ""

    def pause(self, prompt):
        try:
            input(f"    {CYAN}>{RESET} {prompt} [press Enter]")
        except EOFError:
            print(f"{DIM}(non-interactive - continuing){RESET}")

    def is_skipped(self, key):
        return key.lower() in self.skips

    # ── Summary ──

    def summary(self):
        counts = {s: sum(1 for _, _, st, _ in self.results if st == s)
                  for s in ("pass", "fail", "warn", "skip", "man")}

        print(f"\n{'═' * 54}")
        print(f"{BOLD}Test Summary{RESET}")
        print(f"  {GREEN}Passed{RESET}:  {counts['pass']}")
        if counts["fail"]: print(f"  {RED}Failed{RESET}:  {counts['fail']}")
        if counts["warn"]: print(f"  {YELLOW}Warned{RESET}:  {counts['warn']}")
        if counts["man"]:  print(f"  {YELLOW}Manual{RESET}:  {counts['man']}")
        if counts["skip"]: print(f"  {CYAN}Skipped{RESET}: {counts['skip']}")
        print(f"{'═' * 54}")

        if counts["fail"] == 0:
            print(f"{GREEN}All automated checks passed.{RESET}")
        else:
            print(f"{RED}{counts['fail']} check(s) failed:{RESET}")
            for g, n, st, d in self.results:
                if st == "fail":
                    print(f"  {RED}x{RESET} [{g}] {n}" + (f" - {d}" if d else ""))

        return counts["fail"]
