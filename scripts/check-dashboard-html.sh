#!/usr/bin/env bash

# Every innerHTML assignment (=, +=, ||=, &&=, ??=) in the dashboard is a string literal, or a
# reviewed statement below whose dynamic parts go through esc(). Exit 0 clean, 1 an unlisted one.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

DASH="${1:-lib/thesada-mod-httpserver/src/dashboard.html.h}"
[ -f "$DASH" ] || { echo "check-dashboard-html: $DASH not found" >&2; exit 1; }

# Quote-aware: each assignment runs to its own ";" at depth 0 or to end of file,
# and a reviewed statement must match an entry exactly, whitespace collapsed.
exec python3 -I - "$DASH" <<'PY'
import html, re, sys

ALLOWED = [
    # mqtt.connected picks a literal, last_publish is the device's own clock string
    "statusEl.innerHTML = `<span style=\"color:${col}\">&#9679;</span> MQTT ${mqtt.connected ? 'connected' : 'disconnected'} &nbsp;·&nbsp; ${lp}`;",
    # html is built by row() and group(), every value escaped at the source
    "tbody.innerHTML = html || '<tr><td colspan=\"3\" style=\"color:#888\">No data yet - waiting for first sensor read</td></tr>';",
    "tbody.innerHTML = '<tr><td colspan=\"3\" style=\"color:#f88\">Error: ' + esc(e.message) + '</td></tr>';",
    "document.getElementById('cfgMsg').innerHTML = '<span class=\"err\">Invalid JSON: ' + esc(e.message) + '</span>';",
    "document.getElementById('cfgMsg').innerHTML = '<span class=\"err\">' + esc(e) + '</span>';",
    "msg.innerHTML = '<span class=\"err\">' + esc(e) + '</span>';",
]

path = sys.argv[1]
text_all = open(path, encoding="utf-8").read()
scripts = [(m.start(1), m.group(1)) for m in re.finditer(r"<script[^>]*>(.*?)</script>", text_all, re.S | re.I)]
inside = lambda pos: any(b <= pos < b + len(t) for b, t in scripts)
TAG = re.compile(r"<[A-Za-z][^\s/>]*")
ATTR = re.compile(r"""[\s/]*([^\s"'>/=]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?""")


def tag_handlers():
    # out: (start, entity-decoded value, raw length) of every on* attribute, tag by tag.
    out, done = [], 0
    for t in TAG.finditer(text_all):
        if t.start() < done or inside(t.start()):
            continue
        pos = t.end()
        while pos < len(text_all) and text_all[pos] != ">":
            a = ATTR.match(text_all, pos)
            if not a or a.end() == pos:
                pos += 1
                continue
            v = next((g for g in (2, 3, 4) if a.group(g) is not None), 0)
            if v and a.group(1).lower().startswith("on"):
                out.append((a.start(v), html.unescape(a.group(v)), len(a.group(v))))
            pos = a.end()
        done = pos
    return out


handlers = tag_handlers()
blocks = [(b, t, len(t)) for b, t in scripts] + handlers
JS_SPACE = "\ufeff\u00a0\u2028\u2029"
REGEX_BEFORE = set("(,=:[!&|?{};+-*%<>~^")
REGEX_WORDS = ("return", "typeof", "case", "else", "await", "do", "in", "of", "void", "delete", "throw", "yield", "instanceof")


def skip_string(s, i):
    # in: index of the opening quote. out: index past the closing quote, or len(s).
    q = s[i]
    i += 1
    while i < len(s):
        c = s[i]
        if c == "\\":
            i += 2
            continue
        if q == "`" and s.startswith("${", i):
            i = scan(s, i + 2, False)
            continue
        if c == q:
            return i + 1
        i += 1
    return i


def skip_regex(s, i):
    # out: index past a regex literal that starts at i, or -1 if "/" is division.
    k = i - 1
    while k >= 0 and s[k].isspace():
        k -= 1
    word = re.search(r"[A-Za-z_$][\w$]*$", s[: k + 1])
    postfix = k >= 1 and s[k] in "+-" and s[k - 1] == s[k]
    if k >= 0 and (s[k] not in REGEX_BEFORE or postfix) and not (word and word.group(0) in REGEX_WORDS):
        return -1
    j, cls = i + 1, False
    while j < len(s) and s[j] != "\n":
        c = s[j]
        if c == "\\":
            j += 2
            continue
        if c == "/" and not cls:
            j += 1
            while j < len(s) and s[j].isalpha():
                j += 1
            return j
        cls = (cls or c == "[") and c != "]"
        j += 1
    return -1


def skip_comment(s, i):
    # out: index past a comment or regex literal that starts at i, or -1 if none does.
    if s.startswith("//", i):
        j = s.find("\n", i)
        return len(s) if j < 0 else j
    if s.startswith("/*", i):
        j = s.find("*/", i + 2)
        return len(s) if j < 0 else j + 2
    return skip_regex(s, i) if s[i] == "/" else -1


def scan(s, i, stop_semicolon):
    # out: index past the closer that ends depth 0 (")", "]", "}" or ";"), or len(s).
    depth = 0
    while i < len(s):
        c = s[i]
        j = skip_comment(s, i)
        if j >= 0:
            i = j
        elif c in "'\"`":
            i = skip_string(s, i)
        elif c in "([{":
            depth += 1
            i += 1
        elif c in ")]}":
            if depth == 0:
                return i if stop_semicolon else i + 1
            depth -= 1
            i += 1
        elif c == ";" and depth == 0 and stop_semicolon:
            return i + 1
        else:
            i += 1
    return i


def is_literal(rhs):
    # out: True when rhs is only string literals joined by "+", templates without ${.
    seen = False
    i = 0
    while i < len(rhs):
        c = rhs[i]
        if c.isspace() or c in "+;":
            i += 1
        elif c in "'\"`":
            j = skip_string(rhs, i)
            if c == "`" and "${" in rhs[i:j]:
                return False
            seen = True
            i = j
        else:
            return False
    return seen


NAME = "innerHTML"
OP = re.compile(r"(\+|\|\||&&|\?\?)?=(?!=)")


def op_after(s, j):
    # out: the assignment operator match after whitespace and comments at j, or None.
    while j < len(s):
        if s[j].isspace() or s[j] in JS_SPACE:
            j += 1
        elif s.startswith("//", j) or s.startswith("/*", j):
            j = skip_comment(s, j)
        else:
            break
    return OP.match(s, j)


allowed = {" ".join(a.split()) for a in ALLOWED}
found = bad = 0
seen = set()


def check_template(n, base, src, i):
    # in: index of the opening backtick. Each ${...} is checked as code.
    # out: index past the closing backtick, or len(src).
    i += 1
    while i < len(src):
        if src[i] == "\\":
            i += 2
        elif src.startswith("${", i):
            end = scan(src, i + 2, False)
            check(n, base, src, i + 2, end - 1)
            i = end
        elif src[i] == "`":
            return i + 1
        else:
            i += 1
    return i


def check(n, base, src, i, hi):
    # Checks code in src[i:hi] of block n, which starts at base in the file.
    global found, bad
    while i < hi:
        j = skip_comment(src, i)
        if j >= 0:
            i = j
            continue
        if src[i] == "`":
            i = check_template(n, base, src, i)
            continue
        if src[i] in "'\"":
            i = skip_string(src, i)
            continue
        if src[i] == "\\":
            line = text_all.count("\n", 0, base) + src.count("\n", 0, i) + 1
            print(f"check-dashboard-html: escape outside a string at {path}:{line}", file=sys.stderr)
            bad += 1
        word = src.startswith(NAME, i) and not re.match(r"[\w$]", src[i - 1 : i] or " ")
        m = op_after(src, i + len(NAME)) if word else None
        if not m:
            if word:
                seen.add((n, i))
            i += len(NAME) if word else 1
            continue
        found += 1
        start = max(src.rfind(ch, 0, i) for ch in ";{}\n") + 1
        end = scan(src, m.end(), True)
        text = " ".join(src[start:end].split())
        if not is_literal(src[m.end():end]) and text not in allowed:
            line = text_all.count("\n", 0, base) + src.count("\n", 0, i) + 1
            print(f"check-dashboard-html: unreviewed innerHTML at {path}:{line}: {text}", file=sys.stderr)
            bad += 1
        seen.update((n, i + k.start()) for k in re.finditer(NAME, src[i:end]))
        i = end


for n, (base, src, _) in enumerate(blocks or [(0, text_all, len(text_all))]):
    check(n, base, src, 0, len(src))

# Text the scanner took for a string, comment or regex, or never scanned, hides no innerHTML.
spans = sorted((b, b + raw) for b, _, raw in blocks)
lines = []
if blocks:
    # Outside the blocks, entities are decoded first, so an encoded name is found too.
    edges = [0] + [x for s in spans for x in s] + [len(text_all)]
    for lo, hi in zip(edges[::2], edges[1::2]):
        lines += [text_all.count("\n", 0, lo) + html.unescape(text_all[lo:hi]).count("\n", 0, k.start()) + 1
                  for k in re.finditer(NAME, html.unescape(text_all[lo:hi]))]
for n, (base, src, _) in enumerate(blocks or [(0, text_all, len(text_all))]):
    lines += [text_all.count("\n", 0, base) + src.count("\n", 0, k.start()) + 1
              for k in re.finditer(NAME, src) if (n, k.start()) not in seen]
for line in lines:
    print(f"check-dashboard-html: innerHTML outside scanned code at {path}:{line}", file=sys.stderr)
    bad += 1

if found == 0:
    print(f"check-dashboard-html: no innerHTML assignment found in {path}", file=sys.stderr)
    sys.exit(1)
if bad:
    print("Set text with textContent, or escape every dynamic part with esc() and list the statement here.", file=sys.stderr)
    sys.exit(1)
print(f"check-dashboard-html: ok ({found} innerHTML assignment(s))")
PY
