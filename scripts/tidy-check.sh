#!/usr/bin/env bash

# clang-tidy over the pure policy headers, reached through the native test
# units so the host compiler sees exactly what pio test -e native compiles.
set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

TIDY="${CLANG_TIDY:-$(command -v clang-tidy || true)}"
if [ -z "$TIDY" ] && command -v brew >/dev/null; then
  p="$(brew --prefix llvm 2>/dev/null)/bin/clang-tidy"
  [ -x "$p" ] && TIDY="$p"
fi
[ -n "$TIDY" ] || { echo "tidy-check: clang-tidy not found - make setup-sys, or CLANG_TIDY=/path/to/clang-tidy"; exit 2; }

UNITY=.pio/libdeps/native/Unity/src
AJSON=.pio/libdeps/native/ArduinoJson/src
if [ ! -f "$UNITY/unity.h" ] || [ ! -f "$AJSON/ArduinoJson.h" ]; then
  echo "tidy-check: fetching Unity and ArduinoJson for the native env"
  pio pkg install -e native >/dev/null
fi
[ -f "$UNITY/unity.h" ] || { echo "tidy-check: Unity missing under $UNITY after pio pkg install"; exit 2; }
[ -f "$AJSON/ArduinoJson.h" ] || { echo "tidy-check: ArduinoJson missing under $AJSON after pio pkg install"; exit 2; }

# Homebrew keeps libsodium off the default paths, as scripts/pio-libsodium.py does for pio.
SODIUM_INC=""
if [ "$(uname -s)" = Darwin ] && command -v brew >/dev/null; then
  sp="$(brew --prefix libsodium 2>/dev/null || true)"
  [ -n "$sp" ] && SODIUM_INC="$sp/include"
fi

shopt -s nullglob
units=()
for u in test/test_*/test_*.cpp; do
  # Need the Lua fork, built only in [env:native-lua].
  case "$u" in
    test/test_lua_stdlibs/*|test/test_lua_budget_hooks/*) continue ;;
  esac
  units+=("$u")
done
[ ${#units[@]} -gt 0 ] || { echo "tidy-check: no test units found"; exit 2; }

# TIDY_BASE (PR runs): only the units that include a file changed since the
# merge base. A changed analyser, flag or config file still runs every unit.
if [ -n "${TIDY_BASE:-}" ]; then
  total=${#units[@]}
  if ! changed="$(git diff --name-only --no-renames "$TIDY_BASE...HEAD")"; then
    echo "tidy-check: no merge base with $TIDY_BASE, analysing every unit" >&2
  elif printf '%s\n' "$changed" | grep -qxE '\.clang-tidy|scripts/tidy-check\.sh|platformio\.ini|Makefile|\.[^/]+/ci\.Dockerfile|\.[^/]+/ci-run\.sh'; then
    echo "tidy-check: analyser setup changed since $TIDY_BASE, analysing every unit"
  else
    picked=()
    for u in "${units[@]}"; do
      if ! deps="$("${CXX:-c++}" -MM -std=gnu++14 -I lib/thesada-core/src -I "$UNITY" -isystem "$AJSON" ${SODIUM_INC:+-isystem "$SODIUM_INC"} "$u")"; then
        picked+=("$u")
        continue
      fi
      deps="$(printf '%s\n' "$deps" | tr -s ' \\' '\n\n' | sed -e '1d' -e '/^$/d' -e 's,^\./,,' -e 's,/\./,/,g')"
      if printf '%s\n' "$deps" | grep -qxF -f <(printf '%s\n' "$changed"); then
        picked+=("$u")
      fi
    done
    echo "tidy-check: ${#picked[@]} of $total units include a file changed since $TIDY_BASE"
    if [ ${#picked[@]} -eq 0 ]; then
      echo "tidy-check: OK, nothing to analyse"
      exit 0
    fi
    units=("${picked[@]}")
  fi
fi

JOBS="${TIDY_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"
echo "tidy-check: $TIDY over ${#units[@]} test units, $JOBS at a time, headers lib/thesada-core/src"
logs="$(mktemp -d)"
trap 'rm -rf "$logs"' EXIT
export TIDY UNITY AJSON logs SODIUM_INC
# The static analyzer skips header-defined functions nobody in the TU calls;
# analyze-headers makes it walk every policy function, reached or not.
printf '%s\n' "${units[@]}" | xargs -P "$JOBS" -I{} bash -c '
  "$TIDY" --quiet --extra-arg=-Xclang --extra-arg=-analyzer-opt-analyze-headers \
    "$1" -- -std=gnu++14 -I lib/thesada-core/src -I "$UNITY" -isystem "$AJSON" ${SODIUM_INC:+-isystem "$SODIUM_INC"} \
    >"$logs/$(basename "$1").log" 2>&1 || echo "$1" >>"$logs/failed"' _ {}
for u in "${units[@]}"; do
  log="$logs/$(basename "$u").log"
  [ -f "$log" ] || { echo "tidy-check: $u never ran" >&2; exit 2; }
  cat "$log"
done
if [ -s "$logs/failed" ]; then
  echo "tidy-check: FAILED in $(sort "$logs/failed" | tr '\n' ' ')" >&2
  exit 1
fi
echo "tidy-check: OK"
