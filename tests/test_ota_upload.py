#!/usr/bin/env python3
# tests/test_ota_upload.py - the signed-upload headers scripts/ota_upload.py
# sends with --manifest, which HttpServer's POST /ota reads. Stdlib only.
#
# Usage: python3 tests/test_ota_upload.py
#
# SPDX-License-Identifier: GPL-3.0-only

import hashlib
import os
import runpy
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "ota_upload.py")
HTTP = os.path.join(ROOT, "lib", "thesada-mod-httpserver", "src", "HttpServer.cpp")

IMAGE = b"\x01thesada image bytes"
SIGNED = {
    "version": "26.12.4",
    "url": "https://example.com/firmware.bin",
    "sha256": hashlib.sha256(IMAGE).hexdigest(),
    "size": len(IMAGE),
    "alg": "ed25519",
    "key_id": "daily-1",
    "target": "esp32-owb",
    "sig": "A" * 86 + "==",
}


class SigHeaders(unittest.TestCase):
    def setUp(self):
        self.mod = runpy.run_path(SCRIPT)
        self.tmp = tempfile.TemporaryDirectory()
        self.bin = os.path.join(self.tmp.name, "firmware.bin")
        with open(self.bin, "wb") as f:
            f.write(IMAGE)

    def tearDown(self):
        self.tmp.cleanup()

    def test_signed_manifest_becomes_headers(self):
        h = self.mod["sig_headers"](SIGNED, self.bin)
        self.assertEqual(h["X-OTA-Alg"], "ed25519")
        self.assertEqual(h["X-OTA-Key-Id"], "daily-1")
        self.assertEqual(h["X-OTA-Target"], "esp32-owb")
        self.assertEqual(h["X-OTA-Version"], "26.12.4")
        self.assertEqual(h["X-OTA-Size"], str(len(IMAGE)))
        self.assertEqual(h["X-OTA-Sha256"], SIGNED["sha256"])
        self.assertEqual(h["X-OTA-Sig"], SIGNED["sig"])
        self.assertEqual(len(h), 7)

    def test_header_names_match_the_device(self):
        with open(HTTP) as f:
            src = f.read()
        for name in self.mod["sig_headers"](SIGNED, self.bin):
            self.assertIn(f'"{name}"', src)

    def test_missing_field_is_refused(self):
        for field in ("alg", "key_id", "target", "version", "size", "sha256", "sig"):
            m = dict(SIGNED)
            del m[field]
            with self.assertRaises(ValueError):
                self.mod["sig_headers"](m, self.bin)

    def test_manifest_for_another_binary_is_refused(self):
        m = dict(SIGNED, sha256="0" * 64)
        with self.assertRaises(ValueError):
            self.mod["sig_headers"](m, self.bin)
        m = dict(SIGNED, size=len(IMAGE) + 1)
        with self.assertRaises(ValueError):
            self.mod["sig_headers"](m, self.bin)


if __name__ == "__main__":
    unittest.main()
