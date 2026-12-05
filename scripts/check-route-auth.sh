#!/usr/bin/env bash

# Every HTTP route authenticates through _authCounted (lockout first, one count per guess)
# or is listed public. Raw auth:
# the _checkAuth and authenticate identifiers may appear in code only on the lines below, once each.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

HS=lib/thesada-mod-httpserver/src/HttpServer.cpp
ALLOWED=(
  "static bool _checkAuth(AsyncWebServerRequest* req, bool hasSideEffect = false,"
  "if (!_checkAuth(req, hasSideEffect, &guessed, chunk0Accepted)) {"
)

[ -f "$HS" ] || { echo "check-route-auth: $HS not found" >&2; exit 1; }

# Token match on code with // comments cut, so a call split across lines or taken by address still counts.
# Every route lives in the HTTP server module, an unrelated authenticate() elsewhere is not a route.
hits="$(find lib/thesada-mod-httpserver -type f \( -name '*.cpp' -o -name '*.h' \) -print0 2>/dev/null |
  xargs -0 awk '{ line = $0; sub(/\/\/.*$/, "", line); print FILENAME ":" FNR ":" line }' |
  grep -wE '_checkAuth|authenticate' | sort || true)"

status=0
seen=0
count=()
for i in "${!ALLOWED[@]}"; do count[$i]=0; done
while IFS= read -r hit; do
  [ -z "$hit" ] && continue
  seen=$((seen + 1))
  file="${hit%%:*}"
  text="$(printf '%s' "${hit#*:*:}" | sed -E 's/^[[:space:]]+//;s/[[:space:]]+$//')"
  ok=0
  if [ "$file" = "$HS" ]; then
    for i in "${!ALLOWED[@]}"; do
      [ "$text" = "${ALLOWED[$i]}" ] && { ok=1; count[$i]=$((count[$i] + 1)); break; }
    done
  fi
  if [ "$ok" -eq 0 ]; then
    echo "check-route-auth: raw auth use outside the lockout path: $hit" >&2
    status=1
  fi
done <<< "$hits"

for i in "${!ALLOWED[@]}"; do
  if [ "${count[$i]}" -ne 1 ]; then
    echo "check-route-auth: expected the allowed line once, found ${count[$i]}: ${ALLOWED[$i]}" >&2
    status=1
  fi
done
# Every route registered in HS reaches _authOrReply, _bodyOrReply or _authCounted
# before the next registration, unless it is public on purpose below.
PUBLIC=(
  "/ HTTP_GET"
  "/setup HTTP_GET"
  "/setup HTTP_POST"
  "/api/info HTTP_GET"
  "/api/state HTTP_GET"
)
routes="$(awk '
  function flush() { if (route != "") print route "\t" authed }
  { line = $0; sub(/\/\/.*$/, "", line) }
  match(line, /server\.on\("[^"]*", *HTTP_[A-Z]+/) {
    flush(); r = substr(line, RSTART, RLENGTH); sub(/^server\.on\("/, "", r); sub(/", */, " ", r)
    route = r; authed = 0
  }
  match(line, /setUri\("[^"]*"\)/) {
    flush(); r = substr(line, RSTART + 8, RLENGTH - 10); route = r " handler"; authed = 0
  }
  /_authOrReply\(|_bodyOrReply\(|_authCounted\(/ { if (route != "") authed = 1 }
  END { flush() }
' "$HS")"
[ -n "$routes" ] || { echo "check-route-auth: no routes found in $HS" >&2; exit 1; }
nroutes=0
pubseen=()
for i in "${!PUBLIC[@]}"; do pubseen[$i]=0; done
while IFS=$'\t' read -r route authed; do
  nroutes=$((nroutes + 1))
  pub=0
  for i in "${!PUBLIC[@]}"; do
    [ "$route" = "${PUBLIC[$i]}" ] && { pub=1; pubseen[$i]=1; }
  done
  if [ "$authed" != 1 ] && [ "$pub" -eq 0 ]; then
    echo "check-route-auth: route with no auth call before the next route: $route" >&2
    status=1
  fi
done <<< "$routes"
for i in "${!PUBLIC[@]}"; do
  if [ "${pubseen[$i]}" -ne 1 ]; then
    echo "check-route-auth: public entry matches no route: ${PUBLIC[$i]}" >&2
    status=1
  fi
done

[ "$status" -eq 0 ] && echo "check-route-auth: ok ($seen uses, all on the lockout path, $nroutes routes authenticate or are public)"
exit "$status"
