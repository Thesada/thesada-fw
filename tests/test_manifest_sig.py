#!/usr/bin/env python3
# tests/test_manifest_sig.py - the manifest signed-bytes encoder in
# scripts/generate_manifest.py against the shared vector, which the native
# suite test/test_ota_sig checks on the device side. Stdlib only.
#
# Usage: python3 tests/test_manifest_sig.py
#
# SPDX-License-Identifier: GPL-3.0-only

import contextlib
import hashlib
import io
import json
import os
import re
import runpy
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "generate_manifest.py")
VECTOR = os.path.join(ROOT, "tests", "vectors", "ota_sig_v1.json")
NATIVE = os.path.join(ROOT, "test", "test_ota_sig", "test_ota_sig.cpp")
FIELDS = ("alg", "key_id", "target", "version", "size", "sha256")


def load_script(extra=None):
    return runpy.run_path(SCRIPT, init_globals=extra or {})


class FakeEnv:
    def __init__(self, project):
        self.project = project
        self.actions = []

    def subst(self, s):
        return self.project if s == "$PROJECT_DIR" else s

    def __getitem__(self, key):
        if key != "PIOENV":
            raise KeyError(key)
        return "esp32-owb-debug"

    def AddPostAction(self, target, fn):
        self.actions.append((target, fn))


class EncoderTest(unittest.TestCase):
    def setUp(self):
        self.encode = load_script()["encode_signed_bytes"]
        with open(VECTOR) as f:
            self.vector = json.load(f)

    def args(self, **over):
        a = {k: self.vector[k] for k in FIELDS}
        a.update(over)
        return a

    def test_vector_matches(self):
        out = self.encode(**self.args())
        self.assertEqual(out.hex(), self.vector["signed_hex"])

    def test_native_suite_carries_same_vector(self):
        with open(NATIVE) as f:
            src = f.read()
        m = re.search(r"VECTOR_HEX\s*=\s*((?:\s*\"[0-9a-f]*\")+)\s*;", src)
        self.assertIsNotNone(m, "VECTOR_HEX not found in the native suite")
        native_hex = "".join(re.findall(r"\"([0-9a-f]*)\"", m.group(1)))
        self.assertEqual(native_hex, self.vector["signed_hex"])

    def test_sha_case_does_not_change_bytes(self):
        upper = self.encode(**self.args(sha256=self.vector["sha256"].upper()))
        self.assertEqual(upper.hex(), self.vector["signed_hex"])

    def test_each_signed_value_changes_bytes(self):
        base = self.encode(**self.args())
        for over in ({"alg": "ed25518"}, {"key_id": "test-1"}, {"target": "esp32-owc"},
                     {"version": "26.12.2"}, {"size": 1234568},
                     {"sha256": self.vector["sha256"][:-1] + "4"}):
            self.assertNotEqual(self.encode(**self.args(**over)), base, over)

    def test_refuses_what_the_device_refuses(self):
        bad = [
            {"alg": ""}, {"key_id": None}, {"target": "esp32 owb"}, {"target": "esp32/owb"},
            {"target": "a" * 65}, {"target": "é"},
            {"version": "26.12"}, {"version": "26.12.1.1"}, {"version": "99999999999.1.1"},
            {"size": 0}, {"size": 0x100000000}, {"size": True}, {"size": "1"},
            {"sha256": ""}, {"sha256": "e3b0"}, {"sha256": "g" * 64}, {"sha256": None},
        ]
        for over in bad:
            with self.assertRaises(ValueError, msg=over):
                self.encode(**self.args(**over))

    def test_limits_accepted(self):
        self.encode(**self.args(target="a" * 64, size=0xFFFFFFFF))


class ManifestUnchangedTest(unittest.TestCase):
    def test_import_without_scons_registers_nothing(self):
        self.assertIsNone(load_script()["env"])

    def test_manifest_keeps_its_fields(self):
        with tempfile.TemporaryDirectory() as project:
            os.makedirs(os.path.join(project, "build"))
            os.makedirs(os.path.join(project, "src"))
            with open(os.path.join(project, "build", "firmware.bin"), "wb") as f:
                f.write(b"\x00" * 16)
            with open(os.path.join(project, "src", "thesada_config.h"), "w") as f:
                f.write('#define FIRMWARE_VERSION "26.12.1"\n')
            env = FakeEnv(project)
            load_script({"Import": lambda name: None, "env": env})
            self.assertEqual(len(env.actions), 1)
            with contextlib.redirect_stdout(io.StringIO()):
                env.actions[0][1](None, None, env)
            with open(os.path.join(project, "build", "firmware.json")) as f:
                manifest = json.load(f)
        self.assertEqual(set(manifest), {"version", "url", "sha256", "size", "target"})
        self.assertEqual(manifest["size"], 16)
        self.assertEqual(manifest["target"], "esp32-owb-debug")

    def test_cli_writes_manifest_for_the_given_bin(self):
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "fw.bin")
            out = os.path.join(d, "fw.json")
            with open(bin_path, "wb") as f:
                f.write(b"\x01" * 32)
            subprocess.run([sys.executable, SCRIPT, bin_path, out, "esp32-owb"], check=True,
                           stdout=subprocess.DEVNULL)
            with open(out) as f:
                manifest = json.load(f)
        self.assertEqual(set(manifest), {"version", "url", "sha256", "size", "target"})
        self.assertEqual(manifest["target"], "esp32-owb")
        self.assertEqual(manifest["size"], 32)
        self.assertEqual(manifest["sha256"], hashlib.sha256(b"\x01" * 32).hexdigest())

    # A bare file name has no directory part, so the manifest lands in the working directory.
    def test_cli_writes_manifest_to_a_bare_name(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "fw.bin"), "wb") as f:
                f.write(b"\x02" * 8)
            r = subprocess.run([sys.executable, SCRIPT, "fw.bin", "fw.json", "esp32-owb"],
                               cwd=d, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(os.path.join(d, "fw.json")) as f:
                self.assertEqual(json.load(f)["size"], 8)

    def test_cli_fails_on_missing_bin(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([sys.executable, SCRIPT, os.path.join(d, "none.bin"),
                                os.path.join(d, "fw.json"), "esp32-owb"], capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse(os.path.exists(os.path.join(d, "fw.json")))

    # The device refuses a signed manifest for another env, so a manifest
    # without its target, or with one the encoder refuses, is never written.
    def test_cli_refuses_missing_or_bad_target(self):
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "fw.bin")
            out = os.path.join(d, "fw.json")
            with open(bin_path, "wb") as f:
                f.write(b"\x01" * 32)
            for extra in ([], ["esp32 owb"], ["a" * 65]):
                r = subprocess.run([sys.executable, SCRIPT, bin_path, out, *extra],
                                   capture_output=True)
                self.assertNotEqual(r.returncode, 0, extra)
                self.assertFalse(os.path.exists(out), extra)


if __name__ == "__main__":
    unittest.main()
