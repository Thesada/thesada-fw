#!/usr/bin/env python3
# tests/test_ota_sig_dev.py - the signed OTA build gates:
# ota_sig_keys.h refuses OTA_SIG_ENFORCE without a key list, and
# OTA_SIG_DEV_MODE without OTA_SIG_DEV_ALLOWED,
# scripts/ota_sig_target.py sets that only for custom_ota_sig_dev = yes, and
# only bench envs carry it in platformio.ini. Stdlib plus a C++ compiler.
#
# Usage: python3 tests/test_ota_sig_dev.py
#
# SPDX-License-Identifier: GPL-3.0-only

import configparser
import os
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEYS_H = os.path.join(ROOT, "lib", "thesada-core", "src", "ota_sig_keys.h")
TARGET_PY = os.path.join(ROOT, "scripts", "ota_sig_target.py")
PIO_INI = os.path.join(ROOT, "platformio.ini")
DEV_ENVS = {"esp32-owb-debug", "esp32-s3-debug", "esp32-s3-debug-rescue"}


# A throwaway test key list, the shape a release key header has.
TEST_KEYS = 'static const OtaSigKey OTA_SIG_KEY_TABLE[] = {{"test-0", {0}}};\n'


def compile_keys_h(*defines, probe="", keys=TEST_KEYS):
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("c++")
    if not cxx:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, "test_keys.h"), "w") as f:
            f.write(keys)
        src = os.path.join(tmp, "probe.cpp")
        with open(src, "w") as f:
            f.write('#include "ota_sig_keys.h"\n' + probe)
        cmd = [cxx, "-std=gnu++14", "-fsyntax-only", "-I", os.path.dirname(KEYS_H),
               "-I", tmp, *("-D" + d for d in defines), src]
        return subprocess.run(cmd, capture_output=True, text=True)


KEYED = ('OTA_SIG_KEYS_FILE="test_keys.h"', 'OTA_SIG_TARGET="esp32-owb"')


class HeaderGateTest(unittest.TestCase):
    def test_plain_build_compiles(self):
        r = compile_keys_h()
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_dev_mode_without_allowed_env_fails(self):
        r = compile_keys_h("OTA_SIG_DEV_MODE")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("bench envs only", r.stderr)

    def test_dev_mode_on_allowed_env_compiles(self):
        r = compile_keys_h("OTA_SIG_DEV_MODE", "OTA_SIG_DEV_ALLOWED")
        self.assertEqual(r.returncode, 0, r.stderr)

    # An enforcing build with no keys would check nothing, so it does not compile.
    def test_enforce_without_keys_fails(self):
        r = compile_keys_h("OTA_SIG_ENFORCE")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("OTA_SIG_ENFORCE needs OTA_SIG_KEYS_FILE", r.stderr)

    # A key file with an empty table checks nothing either.
    def test_enforce_with_empty_key_table_fails(self):
        r = compile_keys_h(*KEYED, "OTA_SIG_ENFORCE",
                           keys="static const OtaSigKey OTA_SIG_KEY_TABLE[] = {};\n")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("OTA_SIG_ENFORCE needs at least one release key", r.stderr)

    # Keys alone observe (rollout step 2), OTA_SIG_ENFORCE refuses (step 3).
    def test_keys_default_to_observe(self):
        r = compile_keys_h(*KEYED, probe='static_assert(!kOtaSigEnforce, "observe");\n'
                                          'static_assert(kOtaSigKeyCount == 1, "keys");\n')
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_enforce_with_keys_compiles(self):
        r = compile_keys_h(*KEYED, "OTA_SIG_ENFORCE",
                           probe='static_assert(kOtaSigEnforce, "enforce");\n')
        self.assertEqual(r.returncode, 0, r.stderr)

    # Negative control: the probe fires on a wrong claim.
    def test_probe_fires(self):
        r = compile_keys_h(*KEYED, probe='static_assert(kOtaSigEnforce, "enforce");\n')
        self.assertNotEqual(r.returncode, 0)


class FakeEnv(dict):
    def __init__(self, name, options):
        super().__init__(PIOENV=name)
        self.options = options
        self.defines = []

    def GetProjectOption(self, key, default=None):
        return self.options.get(key, default)

    def StringifyMacro(self, s):
        return '\\"%s\\"' % s

    def Append(self, CPPDEFINES):
        self.defines += CPPDEFINES


def run_target_script(name, options):
    env = FakeEnv(name, options)
    runpy.run_path(TARGET_PY, init_globals={"Import": lambda _: None, "env": env})
    return env.defines


class TargetScriptTest(unittest.TestCase):
    def test_target_is_the_env_name(self):
        defines = run_target_script("esp32-owb", {})
        self.assertIn(("OTA_SIG_TARGET", '\\"esp32-owb\\"'), defines)
        self.assertNotIn("OTA_SIG_DEV_ALLOWED", defines)

    def test_only_yes_allows_dev_mode(self):
        self.assertIn("OTA_SIG_DEV_ALLOWED",
                      run_target_script("esp32-s3-debug", {"custom_ota_sig_dev": "yes"}))
        for value in ("no", "", "true", "1"):
            self.assertNotIn("OTA_SIG_DEV_ALLOWED",
                             run_target_script("esp32-s3-debug", {"custom_ota_sig_dev": value}),
                             value)


def resolved_option(cfg, env, key):
    """The option as PlatformIO resolves it through `extends`, then [env], or None."""
    section = f"env:{env}"
    seen = set()
    while section and section not in seen:
        seen.add(section)
        if cfg.has_option(section, key):
            return cfg.get(section, key).strip()
        section = cfg.get(section, "extends", fallback="").strip() or None
    if cfg.has_option("env", key):
        return cfg.get("env", key).strip()
    return None


class PlatformioTest(unittest.TestCase):
    # Release and field envs never allow dev mode. A new bench env that should
    # allow it is a conscious change to DEV_ENVS here.
    def test_only_bench_envs_allow_dev_mode(self):
        cfg = configparser.ConfigParser(interpolation=None, strict=False)
        cfg.read(PIO_INI)
        envs = [s[4:] for s in cfg.sections() if s.startswith("env:")]
        allowed = {e for e in envs if resolved_option(cfg, e, "custom_ota_sig_dev") == "yes"}
        self.assertEqual(allowed, DEV_ENVS)
        for release in ("esp32-owb", "esp32-owb-rescue", "esp32-s3-carrier"):
            self.assertIn(release, envs)
            self.assertNotIn(release, allowed)


if __name__ == "__main__":
    unittest.main()
