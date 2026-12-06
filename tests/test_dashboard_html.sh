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

seed() {
  cp "$page" "$tmp/$1.h"
  printf '%s\n' "$2" >>"$tmp/$1.h"
  expect "$1" 1 "$tmp/$1.h"
}
seed concat "el.innerHTML = '<b>' + e.message + '</b>';"
seed template 'el.innerHTML = `<b>${e}</b>`;'
seed append "el.innerHTML += name;"
seed split "el.innerHTML =
  name;"
seed multiline 'el.innerHTML =
  `<b>${e}</b>`;'

printf '%s\n' "el.innerHTML = '<b>ok;</b>';" "el.innerHTML = '';" >"$tmp/lit.h"
expect "literals only" 0 "$tmp/lit.h"
: >"$tmp/empty.h"
expect "no assignment found" 1 "$tmp/empty.h"

exit "$fail"
