#!/usr/bin/env python3

# Self-test for scripts/check-sd-access.py: SD tokens in code fail, the same text
# in comments, strings and raw strings passes.
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GATE = os.path.join(ROOT, "scripts", "check-sd-access.py")

CASES = [
    ("member call", 'void f() { SD.open("/x"); }', 1),
    ("space before dot", 'void f() { SD .open("/x"); }', 1),
    ("alias", 'void f() { auto& card = SD; card.open("/x"); }', 1),
    ("sd_mmc", "void f() { SD_MMC.begin(); }", 1),
    ("line comment", "// SD.open is not allowed here", 0),
    ("block comment", "/* SD and SD_MMC */ int x;", 0),
    ("string", 'const char* s = "Backup to SD";', 0),
    ("escaped quote", 'const char* s = "a \\" SD";', 0),
    ("raw string", 'const char* p = R"html(\n<b>SD card</b>\n)html";', 0),
    ("longer identifiers", "int SD_CARD_PIN = 4; bool isSD = false;", 0),
    ("prefixed raw with quote", 'auto p = LR"(a"b)"; SD.end();', 1),
    ("u8 raw with quote", 'auto p = u8R"(")"; SD.open("/x");', 1),
    ("non-ascii identifier", "int caf\u00e9 = 0; int SD_x = caf\u00e9;", 0),
    ("sd after non-ascii", "int caf\u00e9 = 0; auto& c = SD;", 1),
    ("dollar in identifier", "int a$SD = 0, SD$b = 1;", 0),
    ("prefixed raw multi-line", 'auto p = u8R"x(\nSD card\n)x";', 0),
]


def main():
    fail = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, src, want in CASES:
            path = os.path.join(tmp, "case.cpp")
            with open(path, "w", encoding="utf-8") as f:
                f.write(src + "\n")
            rc = subprocess.run([sys.executable, "-I", GATE, path], capture_output=True).returncode
            ok = rc == want
            print(("ok   " if ok else "FAIL ") + f"{name}: exit {rc}, want {want}")
            fail |= not ok
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
