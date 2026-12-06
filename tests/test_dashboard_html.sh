#!/usr/bin/env bash
# Self-test for scripts/check-dashboard-html.sh: the real page passes, seeded copies fail.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

gate="$PWD/scripts/check-dashboard-html.sh"
page=lib/thesada-mod-httpserver/src/dashboard.html.h
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
fail=0

# in: name, expected exit, file.
expect() {
  local rc=0
  "$gate" "$3" >/dev/null 2>&1 || rc=$?
  if [ "$rc" -ne "$2" ]; then echo "FAIL $1: exit $rc, want $2"; fail=1; else echo "ok   $1"; fi
}

expect "page as shipped" 0 "$page"

# in: name, JS to plant just before the page's </script>.
seed() {
  printf '%s\n' "$2" >"$tmp/seed.js"
  awk -v f="$tmp/seed.js" '/<\/script>/ { while ((getline l < f) > 0) print l } { print }' "$page" >"$tmp/$1.h"
  expect "$1" 1 "$tmp/$1.h"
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
seed allowed-later "el.innerHTML = name; msg.innerHTML = '<span class=\"err\">' + esc(e) + '</span>';"

awk '/<\/body>/ { print "<button onclick=\"el.innerHTML=location.hash;\">x</button>" } { print }' "$page" >"$tmp/handler.h"
expect "inline handler" 1 "$tmp/handler.h"
awk '/<\/body>/ { print "<button onClick=el.innerHTML=location.hash>x</button>" } { print }' "$page" >"$tmp/unquoted.h"
expect "unquoted handler" 1 "$tmp/unquoted.h"
awk '/<\/body>/ { print "<button onclick=\"el.inner&#72;TML=location.hash\">x</button>" } { print }' "$page" >"$tmp/entity.h"
expect "entity in handler" 1 "$tmp/entity.h"
printf '%s\n' "<!-- el.innerHTML = ''; -->" "<button onclick=\"el.innerHTML=location.hash\">x</button>" >"$tmp/noscript.h"
expect "handler with no script block" 1 "$tmp/noscript.h"
printf '%s\n' "<script>" "const r = a / b / c; el.innerHTML = '<b>' + 'x';" "</script>" >"$tmp/div.h"
expect "division is not a regex" 0 "$tmp/div.h"

printf '%s\n' "el.innerHTML = '<b>ok;</b>';" "el.innerHTML = '';" "el.innerHTML = \"it's\" + 'x';" >"$tmp/lit.h"
expect "literals only" 0 "$tmp/lit.h"
printf '%s\n' "el.innerHTML = '';" "el.innerHTML = name" >"$tmp/eof.h"
expect "assignment open at end of file" 1 "$tmp/eof.h"
: >"$tmp/empty.h"
expect "no assignment found" 1 "$tmp/empty.h"

exit "$fail"
