#!/usr/bin/env python3
# tests/test_firmware.py - thesada-fw firmware test suite
#
# Runs automated and manual/assisted tests over the device serial shell.
# Auto-detects the serial port (ESP32-S3 native USB VID/PID, then common
# patterns), or use --port to override.
#
# Usage:
#   python tests/test_firmware.py
#   python tests/test_firmware.py --port /dev/cu.usbmodem1101
#   python tests/test_firmware.py --skip ota,cellular,ads1115
#
# Requires: pyserial
#   pip install pyserial
#
# SPDX-License-Identifier: GPL-3.0-only


import sys
import argparse
from hil_common import (
    BAUD,
    BOLD,
    CYAN,
    DeviceShell,
    HttpShell,
    MqttShell,
    RED,
    RESET,
    Runner,
    YELLOW,
    _SERIAL_AVAILABLE,
    discover_port,
    pick_port_interactive,
    serial,
)
from hil_mqtt import (
    test_mqtt_cli,
)
from hil_device import (
    _get_device_ip,
    test_api_cmd,
    test_board_profile,
    test_chunked_io,
    test_config,
    test_filesystem,
    test_lua,
    test_module_gating,
    test_network,
    test_secrets,
    test_shell,
    test_system,
)
from hil_manual import (
    test_manual_ads1115,
    test_manual_cellular,
    test_manual_config_mqtt,
    test_manual_fallback_ap,
    test_manual_live_alert,
    test_manual_mqtt_publish,
    test_manual_ota,
    test_manual_sd_log,
    test_manual_sensors,
    test_manual_websocket,
)


# ── Entry point ───────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(
        description="thesada-fw firmware test suite",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Skippable groups (--skip a,b,c):
  gating       Module enabled-gate invariant (automated)
  sensors      Manual sensor reading confirmation
  ads1115      Load test (requires physical load + 70 s wait)
  mqtt         MQTT publish test (requires broker access to verify)
  live_alert   Real Telegram + app alert, off unless --live-alert
  ota          OTA trigger (requires broker + manifest_url in config)
  websocket    Web terminal test (requires browser)
  sd           SD card log file check
  cellular     Cellular fallback (requires restart + SIM card)
  config_mqtt  MQTT config set/push (requires mosquitto_pub)
  fallback_ap  Fallback AP + captive portal (requires WiFi disconnect)

Examples:
  python tests/test_firmware.py
  python tests/test_firmware.py --port /dev/cu.usbmodem1101
  python tests/test_firmware.py --http 192.0.2.10 --web-pass changeme
  python tests/test_firmware.py --http 192.0.2.10 --web-pass changeme --skip ota,cellular,ads1115
  python tests/test_firmware.py --skip sensors,ads1115,mqtt,ota,websocket,sd,cellular
  python tests/test_firmware.py --web-pass changeme   # enables /api/cmd HTTP test (serial mode)
""")

    parser.add_argument("--port",      help="Serial port (auto-detected if omitted)")
    parser.add_argument("--baud",      type=int, default=BAUD,
                        help=f"Baud rate (default: {BAUD})")
    parser.add_argument("--command-mode", action="store_true",
                        help="Drive the device console in command mode (HIL): logs "
                             "off serial, framed responses. Serial only.")
    parser.add_argument("--board",
                        help="Board device_id for per-board HIL profile asserts "
                             "(node|sht31|owb-debug)")
    parser.add_argument("--http",      metavar="HOST",
                        help="Use HTTP shell instead of serial (e.g. 192.0.2.10). "
                             "Requires --web-pass.")
    parser.add_argument("--live-alert", action="store_true",
                        help="Send one real Telegram + app alert (off by default, never in CI)")
    parser.add_argument("--skip",      default="",
                        help="Comma-separated manual test groups to skip")
    parser.add_argument("--web-user",  default="admin",
                        help="Web dashboard username (default: admin)")
    parser.add_argument("--web-pass",  default="",
                        help="Web dashboard password (enables /api/cmd tests; "
                             "required with --http)")
    parser.add_argument("--mqtt-broker", metavar="HOST",
                        help="MQTT broker for CLI tests (e.g. mqtt.example.com)")
    parser.add_argument("--mqtt-port",  type=int, default=8883,
                        help="MQTT broker port (default: 8883)")
    parser.add_argument("--mqtt-user",  default="",
                        help="MQTT username")
    parser.add_argument("--mqtt-pass",  default="",
                        help="MQTT password")
    parser.add_argument("--mqtt-prefix", default="thesada/node",
                        help="MQTT topic prefix (default: thesada/node)")
    parser.add_argument("--mqtt-no-tls", action="store_true",
                        help="Disable TLS for MQTT connection")
    args  = parser.parse_args()
    skips = [s.strip() for s in args.skip.split(",") if s.strip()]
    if not args.live_alert:
        skips.append("live_alert")

    # ── Shell ──
    if args.http:
        if not args.web_pass:
            print(f"{RED}--http requires --web-pass{RESET}")
            sys.exit(1)
        print(f"\n{BOLD}thesada-fw Firmware Test Suite{RESET}")
        print(f"Mode: HTTP  Host: {args.http}  User: {args.web_user}")
        if skips:
            print(f"Skipping: {', '.join(skips)}")
        print()
        sh = HttpShell(args.http, args.web_user, args.web_pass)
        device_ip = args.http
    else:
        if not _SERIAL_AVAILABLE:
            print(f"{RED}pyserial not installed. Run: pip install pyserial{RESET}")
            print(f"{RED}Or use --http <host> to test over HTTP without serial.{RESET}")
            sys.exit(1)
        port = args.port
        if not port:
            port = discover_port()
            if port:
                print(f"Auto-detected port: {CYAN}{port}{RESET}")
            else:
                port = pick_port_interactive()
        print(f"\n{BOLD}thesada-fw Firmware Test Suite{RESET}")
        print(f"Mode: Serial  Port: {port}  Baud: {args.baud}")
        if skips:
            print(f"Skipping: {', '.join(skips)}")
        print()
        try:
            sh = DeviceShell(port, args.baud, command_mode=args.command_mode)
        except serial.SerialException as e:
            print(f"{RED}Failed to open {port}: {e}{RESET}")
            sys.exit(1)
        device_ip = None  # resolved later via ifconfig

    r = Runner(sh, skips)
    mqtt_failed = 0
    interrupted = False

    try:
        if args.board:
            test_board_profile(r, args.board)
        test_system(r)
        test_filesystem(r)
        test_chunked_io(r)
        test_config(r)
        test_secrets(r)
        test_network(r)
        test_shell(r)
        test_module_gating(r)
        test_lua(r)
        if device_ip is None:
            device_ip = _get_device_ip(sh)
        test_api_cmd(r, device_ip, args.web_user, args.web_pass)
        test_manual_sensors(r)
        test_manual_ads1115(r)
        test_manual_mqtt_publish(r)
        test_manual_live_alert(r)
        test_manual_ota(r)
        test_manual_websocket(r)
        test_manual_sd_log(r)
        test_manual_cellular(r)
        test_manual_config_mqtt(r)
        test_manual_fallback_ap(r)

        # MQTT CLI tests (optional - only if --mqtt-broker provided)
        if args.mqtt_broker:
            mqtt_sh = MqttShell(
                broker=args.mqtt_broker,
                port=args.mqtt_port,
                user=args.mqtt_user,
                password=args.mqtt_pass,
                prefix=args.mqtt_prefix,
                use_tls=not args.mqtt_no_tls,
            )
            mqtt_r = Runner(mqtt_sh, skips)
            test_mqtt_cli(mqtt_r)
            mqtt_sh.close()
            mqtt_failed = mqtt_r.summary()

    except KeyboardInterrupt:
        print(f"\n{YELLOW}Interrupted.{RESET}")
        interrupted = True

    finally:
        sh.close()

    failed = r.summary()
    sys.exit(0 if failed == 0 and mqtt_failed == 0 and not interrupted else 1)


if __name__ == "__main__":
    main()
