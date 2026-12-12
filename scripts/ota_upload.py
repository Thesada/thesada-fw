#!/usr/bin/env python3
"""
ota_upload.py - Push firmware binary to a Thesada node via HTTP OTA.

Usage:
    python3 scripts/ota_upload.py <host> [--user USER] [--bin PATH] [--manifest PATH]

    host       Device IP or hostname (required)
    --user     Web admin username (default: admin)
    --bin      Path to firmware binary (default: build/firmware.bin)
    --manifest Signed manifest for this binary. Its signature fields go out as
               X-OTA-* headers. A device built with release keys and
               OTA_SIG_ENFORCE refuses an upload without them. Keys alone
               only log.

Password is read from stdin (hidden input, not echoed).

Must be run from the base/ directory (or adjust --bin path).
"""

import argparse
import getpass
import sys
import urllib.request
import urllib.error
import json
import os
import io
import hashlib

# Manifest field -> header the device reads in HttpServer's POST /ota.
SIG_HEADERS = (
    ("alg", "X-OTA-Alg"),
    ("key_id", "X-OTA-Key-Id"),
    ("target", "X-OTA-Target"),
    ("version", "X-OTA-Version"),
    ("size", "X-OTA-Size"),
    ("sha256", "X-OTA-Sha256"),
    ("sig", "X-OTA-Sig"),
)


def sig_headers(manifest: dict, bin_path: str) -> dict:
    """Signature headers for an upload of bin_path.

    in:  a signed manifest and the binary. out: header dict. Raises ValueError
    on a missing field or a manifest that names another binary.
    """
    headers = {}
    for field, name in SIG_HEADERS:
        value = manifest.get(field)
        if value is None or value == "":
            raise ValueError(f"manifest has no {field}")
        headers[name] = str(value)
    with open(bin_path, "rb") as f:
        data = f.read()
    if str(len(data)) != headers["X-OTA-Size"]:
        raise ValueError("manifest size is not this binary's size")
    if hashlib.sha256(data).hexdigest() != headers["X-OTA-Sha256"].lower():
        raise ValueError("manifest sha256 is not this binary's sha256")
    return headers


def check_access(host: str, user: str, password: str) -> dict:
    """GET /api/info with Basic Auth. Returns parsed JSON or raises."""
    url = f"http://{host}/api/info"
    mgr = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    mgr.add_password(None, url, user, password)
    handler = urllib.request.HTTPBasicAuthHandler(mgr)
    opener = urllib.request.build_opener(handler)

    try:
        with opener.open(url, timeout=8) as resp:
            return json.loads(resp.read().decode())
    except urllib.error.HTTPError as e:
        if e.code == 401:
            raise PermissionError("Authentication failed - wrong username or password")
        raise RuntimeError(f"HTTP {e.code} from {url}")
    except urllib.error.URLError as e:
        raise ConnectionError(f"Cannot reach {host}: {e.reason}")


def upload_firmware(host: str, user: str, password: str, bin_path: str,
                    extra_headers: dict = None) -> bool:
    """POST firmware binary to /ota as multipart/form-data. Returns True on success."""
    url = f"http://{host}/ota"

    with open(bin_path, "rb") as f:
        firmware_data = f.read()

    boundary = "----ThesadaOTABoundary7080"
    body = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="firmware"; filename="firmware.bin"\r\n'
        f"Content-Type: application/octet-stream\r\n\r\n"
    ).encode() + firmware_data + f"\r\n--{boundary}--\r\n".encode()

    import base64
    credentials = base64.b64encode(f"{user}:{password}".encode()).decode()

    headers = {
        "Content-Type": f"multipart/form-data; boundary={boundary}",
        "Content-Length": str(len(body)),
        "Authorization": f"Basic {credentials}",
    }
    headers.update(extra_headers or {})
    req = urllib.request.Request(url, data=body, headers=headers, method="POST")

    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            result = json.loads(resp.read().decode())
            return result.get("ok", False)
    except urllib.error.HTTPError as e:
        if e.code == 401:
            raise PermissionError("Authentication failed")
        if e.code == 403:
            raise RuntimeError(f"Upload refused: {e.read().decode(errors='replace')}")
        raise RuntimeError(f"Upload failed: HTTP {e.code}")


def main():
    parser = argparse.ArgumentParser(description="Push OTA firmware to a Thesada node")
    parser.add_argument("host", help="Device IP or hostname")
    parser.add_argument("--user", default="admin", help="Web admin username")
    parser.add_argument("--bin", default="build/firmware.bin", help="Path to firmware .bin")
    parser.add_argument("--manifest", help="Signed manifest for --bin, sent as X-OTA-* headers")
    args = parser.parse_args()

    if not os.path.isfile(args.bin):
        print(f"ERROR: Firmware binary not found: {args.bin}", file=sys.stderr)
        print("Run 'pio run' first to build the firmware.", file=sys.stderr)
        sys.exit(1)

    extra_headers = {}
    if args.manifest:
        try:
            with open(args.manifest) as f:
                extra_headers = sig_headers(json.load(f), args.bin)
        except (OSError, ValueError) as e:
            print(f"ERROR: {args.manifest}: {e}", file=sys.stderr)
            sys.exit(1)

    bin_size = os.path.getsize(args.bin)

    password = getpass.getpass(f"Password for {args.user}@{args.host}: ")

    # Access check
    print(f"Connecting to {args.host}...", end=" ", flush=True)
    try:
        info = check_access(args.host, args.user, password)
    except (PermissionError, ConnectionError, RuntimeError) as e:
        print("FAILED")
        print(f"ERROR: {e}", file=sys.stderr)
        sys.exit(1)

    current_version = info.get("version", "unknown")
    device_name = info.get("device", "unknown")
    print(f"OK")
    print(f"  Device : {device_name}")
    print(f"  Current: v{current_version}")
    print(f"  Binary : {args.bin} ({bin_size / 1024:.0f} KB)")
    print()

    # Upload
    print("Uploading firmware...", end=" ", flush=True)
    try:
        ok = upload_firmware(args.host, args.user, password, args.bin, extra_headers)
    except (PermissionError, RuntimeError) as e:
        print("FAILED")
        print(f"ERROR: {e}", file=sys.stderr)
        sys.exit(1)

    if ok:
        print("OK")
        print("Device is restarting. Verify with:")
        print(f"  curl http://{args.host}/api/info")
    else:
        print("FAILED")
        print("ERROR: Device reported upload failure.", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
