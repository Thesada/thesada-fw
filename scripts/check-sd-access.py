#!/usr/bin/env python3

# Only lib/thesada-mod-sd names the SD or SD_MMC objects. Any token outside comments,
# strings and raw strings counts, so an alias or "SD .open" is caught too.
import re
import sys

TOKEN = re.compile(r"(?:[^\W\d]|\$)[\w$]*")
NUMBER = re.compile(r"[0-9A-Za-z_.']+")
RAW = re.compile(r'(?:u8|[uUL])?R"([^()\\ ]{0,16})\(')


def code_tokens(src):
    # out: (line, identifier) for every identifier outside comments and literals.
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        raw = RAW.match(src, i) if c in "uULR" and (i == 0 or not (src[i - 1].isalnum() or src[i - 1] == "_")) else None
        if src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif raw:
            end = ")" + raw.group(1) + '"'
            j = src.find(end, raw.end())
            i = n if j < 0 else j + len(end)
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c and src[j] != "\n":
                j += 2 if src[j] == "\\" else 1
            i = j + 1
        elif TOKEN.match(src, i):
            m = TOKEN.match(src, i)
            yield src.count("\n", 0, i) + 1, m.group(0)
            i = m.end()
        elif c in "0123456789":
            i = NUMBER.match(src, i).end()
        else:
            i += 1


def main(paths):
    hits = 0
    for p in paths:
        src = open(p, encoding="utf-8", errors="replace").read()
        lines = src.split("\n")
        for line, tok in code_tokens(src):
            if tok in ("SD", "SD_MMC"):
                print(f"FAIL  {p}:{line}:{lines[line - 1]}", file=sys.stderr)
                hits += 1
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
