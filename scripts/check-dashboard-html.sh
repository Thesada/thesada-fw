#!/usr/bin/env bash

# Every innerHTML assignment (= or +=) in the dashboard is a string literal, or a reviewed
# statement listed below whose dynamic parts go through esc(). Anything else fails.
# Usage: scripts/check-dashboard-html.sh [file]   Exit 0 clean, 1 an unlisted assignment.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

DASH="${1:-lib/thesada-mod-httpserver/src/dashboard.html.h}"
ALLOWED=(
  # mqtt.connected picks a literal, last_publish is the device's own clock string
  "statusEl.innerHTML = \`<span style=\"color:\${col}\">&#9679;</span> MQTT \${mqtt.connected ? 'connected' : 'disconnected'} &nbsp;·&nbsp; \${lp}\`;"
  # html is built by row() and group(), every value escaped at the source
  "tbody.innerHTML = html || '<tr><td colspan=\"3\" style=\"color:#888\">No data yet - waiting for first sensor read</td></tr>';"
  "tbody.innerHTML = '<tr><td colspan=\"3\" style=\"color:#f88\">Error: ' + esc(e.message) + '</td></tr>';"
  "document.getElementById('cfgMsg').innerHTML = '<span class=\"err\">Invalid JSON: ' + esc(e.message) + '</span>';"
  "document.getElementById('cfgMsg').innerHTML = '<span class=\"err\">' + esc(e) + '</span>';"
  ".catch(e => { msg.innerHTML = '<span class=\"err\">' + esc(e) + '</span>'; });"
)

[ -f "$DASH" ] || { echo "check-dashboard-html: $DASH not found" >&2; exit 1; }

# One record per assignment: line number, tab, the statement from its line to
# the first ";" outside a string, whitespace collapsed. Then a literal flag.
stmts="$(awk '
  function strip(s) { gsub(/\x27[^\x27]*\x27/, "", s); gsub(/"[^"]*"/, "", s); return s }
  /\.innerHTML[ \t]*\+?=([^=]|$)/ && !open { open = 1; start = FNR; buf = "" }
  open {
    buf = buf (buf == "" ? "" : " ") $0
    rhs = buf; sub(/^.*\.innerHTML[ \t]*\+?=/, "", rhs)
    if (index(rhs, "`") == 0 && index(strip(rhs), ";") == 0) next
    if (index(rhs, "`") && gsub(/`/, "`", rhs) < 2) next
    if (index(rhs, "`") == 0 || index(rhs, ";") > 0) {
      lit = (index(rhs, "`") == 0)
      if (lit) { r = strip(rhs); sub(/;.*$/, "", r); if (r !~ /^[ \t]*$/) lit = 0 }
      gsub(/[ \t]+/, " ", buf); sub(/^ /, "", buf); sub(/ $/, "", buf)
      print start "\t" lit "\t" buf
      open = 0
    }
  }
' "$DASH")"

status=0
n=0
while IFS=$'\t' read -r line lit text; do
  [ -z "$line" ] && continue
  n=$((n + 1))
  [ "$lit" = "1" ] && continue
  ok=0
  for a in "${ALLOWED[@]}"; do
    case "$text" in *"$a"*) ok=1; break ;; esac
  done
  if [ "$ok" -eq 0 ]; then
    echo "check-dashboard-html: unreviewed innerHTML at $DASH:$line: $text" >&2
    status=1
  fi
done <<STMTS
$stmts
STMTS

[ "$n" -gt 0 ] || { echo "check-dashboard-html: no innerHTML assignment found in $DASH" >&2; exit 1; }
if [ "$status" -ne 0 ]; then
  echo "Set text with textContent, or escape every dynamic part with esc() and list the statement here." >&2
  exit 1
fi
echo "check-dashboard-html: ok ($n innerHTML assignment(s))"
