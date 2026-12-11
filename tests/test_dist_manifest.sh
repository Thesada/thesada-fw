#!/usr/bin/env bash
# Self-test for make dist: build/firmware.json must match the shipped bin, cold or warm cache.
# A fake pio rebuilds an env only when its config changed, and runs the post actions then only.

set -euo pipefail
cd "$(cd "$(dirname "$0")/.." && pwd)"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
fail=0

work="$tmp/fw"
mkdir -p "$work/src" "$tmp/bin"
cp -R Makefile scripts "$work/"
printf '#define FIRMWARE_VERSION "26.12.1"\n#define ENABLE_SD\n' >"$work/src/thesada_config.h"

cat >"$tmp/bin/pio" <<'PIO'
#!/usr/bin/env bash
set -euo pipefail
[ "$1" = run ] || exit 2
shift
cfg="$(sha256sum src/thesada_config.h | cut -c1-16)"
while [ $# -gt 0 ]; do
  [ "$1" = -e ] || exit 2
  env="$2"; shift 2
  out=".pio/build/$env/firmware.bin"
  want="$env $cfg"
  if [ -f "$out" ] && [ "$(cat "$out")" = "$want" ]; then
    echo "fake-pio: $env unchanged, no post action"
    continue
  fi
  mkdir -p "$(dirname "$out")" build
  printf '%s' "$want" >"$out"
  cp "$out" build/firmware.bin
  python3 - <<'PY'
import hashlib, json
b = open("build/firmware.bin", "rb").read()
json.dump({"sha256": hashlib.sha256(b).hexdigest(), "size": len(b)}, open("build/firmware.json", "w"))
PY
done
PIO
chmod +x "$tmp/bin/pio"

dist() {
  make -s -C "$work" PIO="$tmp/bin/pio" "${target:-dist}" >"$tmp/log" 2>&1
}

# The manifest describes the bin it sits next to, and that bin is the owb build.
check() {
  local name="$1"
  if ! python3 - "$work" <<'PY'
import hashlib, json, sys
w = sys.argv[1] + "/build/"
for b, j in (("firmware.bin", "firmware.json"), ("boards/firmware-owb.bin", "boards/firmware-owb.json")):
    data = open(w + b, "rb").read()
    m = json.load(open(w + j))
    assert m["sha256"] == hashlib.sha256(data).hexdigest(), j
    assert m["size"] == len(data), j
    assert m.get("target") == "esp32-owb", j
assert open(w + "firmware.bin").read().startswith("esp32-owb "), "firmware.bin is not owb"
PY
  then
    echo "FAIL $name: manifest does not match the shipped bin"; fail=1
  else
    echo "ok   $name"
  fi
}

run() {
  local name="$1"
  if dist; then check "$name"; else echo "FAIL $name: make dist failed"; tail -3 "$tmp/log"; fail=1; fi
}

run "clean cache"

rm -rf "$work/build"
run "second run, warm cache, fresh build/"

# A cancelled run: owb built, minimal never ran, the next checkout has no build/.
rm -rf "$work/.pio" "$work/build"
(cd "$work" && "$tmp/bin/pio" run -e esp32-owb >/dev/null)
rm -rf "$work/build"
run "owb cache warm and unchanged"

# CI builds the shipped half alone, on a cache the bench half never touched.
rm -rf "$work/.pio" "$work/build"
target=dist-owb run "dist-owb alone, clean cache"

exit "$fail"
