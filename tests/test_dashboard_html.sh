#!/usr/bin/env bash
# Self-test for scripts/check-dashboard-html.sh: the real page passes, seeded copies fail.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

gate="$PWD/scripts/check-dashboard-html.sh"
page=lib/thesada-mod-httpserver/src/dashboard.html.h
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
fail=0

# in: name, expected exit, file, optional text the gate must print.
expect() {
  local rc=0 out
  out="$("$gate" "$3" 2>&1)" || rc=$?
  if [ "$rc" -ne "$2" ]; then echo "FAIL $1: exit $rc, want $2"; fail=1
  elif [ -n "${4:-}" ] && [[ "$out" != *"$4"* ]]; then echo "FAIL $1: no \"$4\""; fail=1
  else echo "ok   $1"; fi
}

expect "page as shipped" 0 "$page"

# in: name, JS to plant just before the page's </script>, optional text the gate must print.
seed() {
  printf '%s\n' "$2" >"$tmp/seed.js"
  awk -v f="$tmp/seed.js" '/<\/script>/ { while ((getline l < f) > 0) print l } { print }' "$page" >"$tmp/$1.h"
  expect "$1" 1 "$tmp/$1.h" "${3:-}"
}
seed concat "el.innerHTML = '<b>' + e.message + '</b>';"
seed template 'el.innerHTML = `<b>${e}</b>`;'
seed append "el.innerHTML += name;"
seed split "el.innerHTML =
  name;"
seed multiline 'el.innerHTML =
  `<b>${e}</b>`;'
seed quotes "el.innerHTML = \"it's\" + name + \"'\";"
seed shared "el.innerHTML = name; other.innerHTML = '';"
seed regex-quote "const r = /'/g; el.innerHTML = name;"
seed regex-slashes "const r = /\/\//; el.innerHTML = name;"
seed postfix-division "let q = n++ / 2; el.innerHTML = name; let r = q / 2;"
seed keyword-regex "if (a) x = 1; else /'/.test(s); el.innerHTML = name; t = s.replace(/'/g, '');"
seed logical-assign "el.innerHTML ||= name;"
seed bracket "el['innerHTML'] = name;"
seed spaced "el. /**/ innerHTML = name;"
seed comment-before-op "el.innerHTML /**/ = name;"
seed unicode-escape 'el.\u0069nnerHTML = name;'
seed template-substitution 'x = `${(el.innerHTML = name)}`;' "unreviewed innerHTML"
seed template-escape 'x = `${el.\u0069nnerHTML}`;'
seed allowed-later "el.innerHTML = name; msg.innerHTML = '<span class=\"err\">' + esc(e) + '</span>';"

awk '/<\/body>/ { print "<button onclick=\"el.innerHTML=location.hash;\">x</button>" } { print }' "$page" >"$tmp/handler.h"
expect "inline handler" 1 "$tmp/handler.h"
awk '/<\/body>/ { print "<button onClick=el.innerHTML=location.hash>x</button>" } { print }' "$page" >"$tmp/unquoted.h"
expect "unquoted handler" 1 "$tmp/unquoted.h"
awk '/<\/body>/ { print "<button onclick=\"el.inner&#72;TML=location.hash\">x</button>" } { print }' "$page" >"$tmp/entity.h"
expect "entity in handler" 1 "$tmp/entity.h"
printf '%s\n' "<button onclick=\"el.innerHTML=location.hash\">x</button>" >"$tmp/noscript.h"
expect "handler with no script block" 1 "$tmp/noscript.h" "unreviewed innerHTML"
printf '%s\n' "<button onclick=\"el.innerHTML='ok'\">x</button>" >"$tmp/noscript-lit.h"
expect "literal handler with no script block" 0 "$tmp/noscript-lit.h"
printf '%s\n' "<button onclick=el.inner&#72;TML=location.hash>x</button>" "<button onclick=\"el.innerHTML='ok'\">x</button>" >"$tmp/unquoted-entity.h"
expect "entity in unquoted handler" 1 "$tmp/unquoted-entity.h" "unreviewed innerHTML"
printf '%s\n' "<button id=\"a\"onclick=\"el.inner&#72;TML=location.hash\">x</button>" "<button onclick=\"el.innerHTML='ok'\">x</button>" >"$tmp/after-quote.h"
expect "handler right after a quote" 1 "$tmp/after-quote.h" "unreviewed innerHTML"
printf '%s\n' "<a title=\"onx=\" onclick=\"el.inner&#72;TML=location.hash\">x</a>" "<button onclick=\"el.innerHTML='ok'\">x</button>" >"$tmp/attr-value.h"
expect "on= inside another attribute value" 1 "$tmp/attr-value.h" "unreviewed innerHTML"
printf '%s\n' "<script>el.innerHTML = 'a';</script>" "<p>el.inner&#72;TML</p>" >"$tmp/encoded-text.h"
expect "encoded name outside a block" 1 "$tmp/encoded-text.h" "outside scanned code"
printf '%s\n' "<button onclick=\"el.innerHTML='<span onclick=\\u0061()>x</span>'\">x</button>" >"$tmp/tag-in-value.h"
expect "tag inside an attribute value" 0 "$tmp/tag-in-value.h"
printf '%s\n' "<script>el.innerHTML = 'a';</script>" "<!-- <div title=\" --><button onclick=\"el.\\u0069nnerHTML=location.hash\">x</button>" >"$tmp/html-comment.h"
expect "tag in an HTML comment" 1 "$tmp/html-comment.h" "escape outside a string"
printf '%s\n' "<!-- <div title=\" --><button onclick=\"el.innerHTML='ok'\">x</button>" >"$tmp/html-comment-lit.h"
expect "literal handler after an HTML comment" 0 "$tmp/html-comment-lit.h"
printf '%s\n' "<script>el.innerHTML = 'a';</script>" "<p>el.\\u0069nnerHTML</p>" >"$tmp/escaped-text.h"
expect "JS escape in a name outside a block" 1 "$tmp/escaped-text.h" "outside scanned code"
# in: name, expected exit, optional text the gate must print. The case is read from stdin, kept literal.
page_case() {
  cat >"$tmp/case.h"
  expect "$1" "$2" "$tmp/case.h" "${3:-}"
}
page_case "comment opener in an attribute value" 1 <<'EOF'
<script>el.innerHTML = 'a';</script>
<a title="<!--">a</a><b title='--> <i onx=' onclick="el.innerHTML=location.hash" z='x'>x</b>
EOF
page_case "comment closed by --!>" 1 <<'EOF'
<script>el.innerHTML = 'a';</script>
<!-- --!> <b title='--> <i onx=' onclick="el.innerHTML=location.hash" z='x'>x</b>
EOF
page_case "tag inside a textarea" 1 <<'EOF'
<script>el.innerHTML = 'a';</script>
<textarea><i onx="/*</textarea><button onclick='el.innerHTML=location.hash'>x</button><b z='*/"'>y</b>
EOF
page_case "script tag inside a comment" 1 <<'EOF'
<script>el.innerHTML = 'a';</script>
<!-- <script>' -->
<script>el.innerHTML = location.hash; //'</script>
EOF
page_case "with block" 1 <<'EOF'
<script>el.innerHTML = 'a'; with (el) { innerHTML = name; }</script>
EOF
page_case "literal handler on a later line of its tag" 0 <<'EOF'
<script>el.innerHTML = 'a';</script>
<button
  onclick="document.getElementById('m').innerHTML = ''">clear</button>
EOF
page_case "line of a handler on a later line" 1 "case.h:4: el.innerHTML" <<'EOF'
<script>el.innerHTML = 'a';</script>
<button
  id="b"
  onclick="el.innerHTML = location.hash">x</button>
EOF
page_case "entity newline ends a line comment" 1 <<'EOF'
<script>el.innerHTML = 'a';</script>
<button onclick="a=1; //&#10;el.innerHTML = location.hash">x</button>
EOF
page_case "comment opener in a script string" 0 <<'EOF'
<script>var s='<!--'; el.innerHTML = 'a';</script>
<button onclick="el.innerHTML='ok'">b</button>
EOF
printf '%s\n' "<script>" "const r = a / b / c; el.innerHTML = '<b>' + 'x';" "</script>" >"$tmp/div.h"
expect "division is not a regex" 0 "$tmp/div.h"
printf '%s\n' "<script>" "x = \`\${(el.innerHTML = 'a')}\`;" "</script>" >"$tmp/sub-lit.h"
expect "literal write in a substitution" 0 "$tmp/sub-lit.h"

printf '%s\n' "el.innerHTML = '<b>ok;</b>';" "el.innerHTML = '';" "el.innerHTML = \"it's\" + 'x';" >"$tmp/lit.h"
expect "literals only" 0 "$tmp/lit.h"
printf '%s\n' "el.innerHTML = '';" "el.innerHTML = name" >"$tmp/eof.h"
expect "assignment open at end of file" 1 "$tmp/eof.h"
: >"$tmp/empty.h"
expect "no assignment found" 1 "$tmp/empty.h"

exit "$fail"
