# thesada-fw code guidelines

How to write firmware in this repo. Reference material for PR review.
Sibling to [docs/invariants.md](docs/invariants.md) (the load-bearing
rules).

Dated 2026-11-20. Bump on every edit.

---

## Comments

### Default: no comment

Names do the talking. `bool isMTLSActive = ...` does not need a
comment.

### Comment only WHY, not WHAT

The code already shows what. Comments cover hidden constraints,
subtle invariants, workarounds for specific bugs, or behaviour that
would surprise a reader. If removing the comment would not confuse
the next reader, do not write it.

Good:
```cpp
// arduino-esp32 WiFiClientSecure retains the mbedtls context across
// failed connects; a subsequent setCertificate/setPrivateKey on a
// still-allocated context is silently ignored and the next handshake
// reuses stale config. stop() releases the context.
_wifiClient.stop();
```

Bad:
```cpp
// Stop the wifi client
_wifiClient.stop();
```

### Function header comments

Every public method (and large file-local helpers) gets a multi-line
header: what it does, inputs, outputs. The in/out lines are the
contract.

```cpp
// Validate a filesystem path before any LittleFS call. Centralised
// so every transport (Shell, HTTP, MQTT cli) shares one policy.
// Policy: leading '/' required, reject "..", reject "//", empty.
// in:  null-terminated path. out: true if safe.
static bool Shell::pathSafe(const char* path);
```

Big functions get split into helpers. Three similar lines is better
than a premature abstraction; a 200-line function with five
responsibilities is not.

### Do NOT comment

- WHAT the code does (names do that).
- The current task / fix / callers ("used by X", "added for Y flow") -
  these rot as the codebase evolves and belong in the commit body.
- TODOs without an owner.

### Density is a smell test, not a quota

No hard ratio. But a core file whose comments restate the code or run
multi-paragraph has drifted. Implementation `.cpp` files trend low
(~10-15% comment lines); headers run higher only because the in/out
contracts dominate, not because of prose.

---

## Logging

### Structured key=value, never interpolated

Every `Log::info` / `Log::warn` / `Log::error` call uses structured
fields, not `snprintf` into a freeform message.

Today many call sites still do snprintf; this is migration territory.
New code lands structured.

Target form (helper TBD):
```cpp
Log::kv(TAG, "cellular.state_change",
        "from", "ACTIVATING", "to", "ACTIVE", "elapsed_ms", elapsed);
```

Current form (acceptable until helper lands, mark with TODO):
```cpp
char msg[80];
snprintf(msg, sizeof(msg), "state_change from=%s to=%s elapsed_ms=%lu",
         "ACTIVATING", "ACTIVE", (unsigned long)elapsed);
Log::info(TAG, msg);
```

Event names are dotted: `subsystem.action`. Stable across releases.

### State machine transitions ALWAYS emit `<subsystem>.state_change`

Cellular (`STANDBY` -> `ACTIVATING` -> `ACTIVE`), MQTT reconnect, OTA
progress, alert delivery - any state machine emits a transition log
on every edge. At 3am with no debugger, the log is the only path.

### Level discipline

- `Log::debug` - tracing during development; opt-in via build flag.
- `Log::info` - normal lifecycle events.
- `Log::warn` - system continues but a human should know.
- `Log::error` - something failed; include diagnostic in fields.

Do not log raw key material, raw bearer tokens, or PEM bodies at
any level. Cert metadata (CN, serial, validity) is fine; the bytes
are not.

---

## Silent fallbacks: reject them

Every `setInsecure()`, every default value passed to a TLS / OTA
path, every "this probably never happens" branch: ask "is this
hiding a real condition?"

### Prefer loud failure with a clear error log

OTA used to fall back to `setInsecure()` when `/ca.crt` was missing.
SHA256 verification of the binary is NOT MITM protection because the
manifest comes over the same insecure HTTPS connection. The fix was
to refuse OTA bring-up entirely unless `ota.allow_insecure=true` is
set in config.

```cpp
if (_otaCaCert.isEmpty() && !allowInsecure) {
  Log::error(TAG, "OTA disabled - no /ca.crt and ota.allow_insecure not set");
  _enabled = false;
  return;
}
```

### Document any fallback you keep

If a fallback is the right choice, write the comment that explains
why. Otherwise the next reader will think it is sloppy and "improve"
it into a bug.

```cpp
// NTP not synced yet - cert validation will fail (clock at epoch =
// every cert looks expired). Temporary insecure mode; restore once
// NTP syncs in the background. Without this the device cannot reach
// any MQTT broker on cold boot before NTP fires.
_wifiClient.setInsecure();
_insecureFallback = true;
```

---

## Memory discipline

### Zero key material before `free()`

Every transient buffer that held a private key or other secret gets
`mbedtls_platform_zeroize(buf, len)` before the `free()` call.
`memset` is legal for the compiler to elide on a soon-to-be-freed
buffer; the mbedtls helper has a volatile pointer that defeats
elision.

```cpp
#include <mbedtls/platform_util.h>

mbedtls_platform_zeroize(keyBuf, maxLen);
free(keyBuf);
```

The client cert and key buffers (`_clientCert`, `_clientKey` in
`MQTTClient`) stay allocated while `TlsClient` holds the raw pointer,
and `connect()` frees them when a load or an allocation fails. They
come from `secretAlloc` and go back through `secretFree`, which wipes
the whole block. On the MQTT CLI path a `JsonDocument` that may hold a
key is built on `secretJsonAllocator()`, and a heap copy of the payload
is a `SecretString` (`secret_heap.h`). The HTTP command path does not
do this yet (see the zeroize rule in the ledger).

Trim a `String` that holds a secret in place with `remove()`. An
assignment from `substring()` frees the temporary's copy unwiped.

### Use `String::reserve` for known-size growth

Avoids reallocation churn on hot paths. Especially the dashboard
output assembly and MQTT response builders.

### LittleFS handles must be closed

Every `LittleFS.open()` pairs with a `f.close()` on every exit path.
Holding a file handle across a long async operation will leak descriptors.

---

## Shell deferred dispatch

### Any handler that runs a shell command uses `Shell::enqueue` or `Shell::enqueueDeferred`

Never `Shell::execute` from a callback that runs on the AsyncTCP
task, the PubSubClient callback task, or any FreeRTOS task with a
small stack. The deferred ring runs the command on the main-loop
task with full stack.

```cpp
// AsyncTCP onRequest handler - small stack, must defer
auto output = std::make_shared<String>("");
bool ok = Shell::enqueueDeferred([cmdStr, output]() {
  Shell::execute(cmdStr.c_str(), [output](const char* line) {
    *output += line;
  });
});
```

The exception: the serial reader's `Shell::pumpConsole` calls
`execute()` directly because it runs on the main loop already.

---

## Path safety

### All filesystem paths from external sources go through `Shell::pathSafe()` before any `LittleFS.open()`

Centralised in [lib/thesada-core/src/Shell.h](lib/thesada-core/src/Shell.h).
Policy: leading `/` required, reject `..`, reject `//`, reject empty.
Applies at every transport: HTTP, Shell over serial/WS, MQTT cli binary
handlers.

```cpp
if (!Shell::pathSafe(argv[1])) { out("Invalid path"); return; }
```

If you add a new handler that takes a path, the check is the first
line of the handler. No exceptions.

---

## Concurrency

### Config and EventBus are single-task only

Today every reader and writer is on the main-loop task. When a new
module runs on a dedicated FreeRTOS task (likely BLE), this breaks.
The fix at that point is a recursive mutex modelled on `ATGuard` in
`Cellular.cpp`. Until then, the headers document the constraint and
reviewers reject any new task-spawning module that calls into these
singletons.

### Cellular AT bus is protected by ATGuard

Recursive mutex around the SIM7080 serial line. Every AT exchange
takes the guard for the duration of `sendAT` / `waitResponse`.
`pause()` releases-sleeps-reacquires for long backoffs so other
tasks can preempt.

```cpp
ATGuard g(pdMS_TO_TICKS(2000));
if (!g.ok()) {
  Log::warn(TAG, "AT bus busy - retry next tick");
  return;
}
```

---

## Native unit harness

### Extract tricky logic to a pure header, test it off-board

The host-native test env is real and gating, not aspirational. Decision
logic that is worth getting right - security predicates, parsers, byte
layouts - lives in pure headers with no Arduino/IDF/NVS includes, so it
compiles and runs on the host:

- `*_policy.h` - decision predicates (`mqtt_rollback_policy.h`,
  `clock_floor_policy.h`, `web_auth_policy.h`). Pure inputs, small output,
  no side effects.
- `*_payload.h` - wire/payload parsing and shaping (`cli_payload.h`).
- `*_keymap.h` - static lookup/mapping tables (`secret_keymap.h`).

The board-side `.cpp` includes the header and wraps the I/O around it; the
host test includes the same header directly. When a bug lives in logic
that currently only exists inside a `.cpp`, extract the logic to a pure
header first, then test it - that extraction is the fix, not an
afterthought.

Run them:

```bash
make test-native                      # all native suites
make test-native TEST=test_rollback   # one suite
make test-native TEST=test_lua_stdlibs  # the Lua fork, built on the host (also test_lua_budget_hooks)
```

Static analysis gates the same units. `scripts/static-check.sh` runs
cppcheck over every `*_policy.h` / `*_payload.h` / `*_keymap.h`;
`scripts/tidy-check.sh` runs clang-tidy (`.clang-tidy`: bugprone, cert,
clang-analyzer, performance, misc) through the native test units so the
host compiler sees the headers as `pio test` does. Both run under
`make lint` and in the `static-analysis` CI job, warnings as errors. They
catch the buffer-over-read class the on-device bench never exercises.
The gate is the ubuntu apt clang-tidy; a local brew LLVM can differ and
is advisory, `CLANG_TIDY=/path make tidy` runs a specific one.
On a pull request CI sets `TIDY_BASE` to the base commit, and clang-tidy
runs only on the units that include a file changed since the merge base
(`c++ -MM` with the tidy flags). A change to `.clang-tidy`, the tidy
script, `platformio.ini`, the Makefile or the CI image and runner script
runs every unit. Pushes to dev and main always run every unit.

To add a suite: create `test/test_<name>/test_<name>.cpp`, `#include` the
pure header, write Unity `TEST_ASSERT_*` cases, and wire a `main()` that
calls `UNITY_BEGIN()` / `RUN_TEST` / `UNITY_END()` (copy an existing
suite's `main`). It joins `pio test -e native` automatically.

### Tests are documentation of the contract

Test names describe what the system promises.

Good:
```
test_pathSafe_RejectsParentTraversal
test_pathSafe_RejectsRelativePath
test_OtaCheck_RefusesWithoutCaCert
```

Bad:
```
test_thing
test_pathsafe1
```

### Security-sensitive code: write the contract test even when nothing is broken

Coverage is gated per file. `scripts/coverage-floors.txt` lists every
pure policy header with its floor (90-95 %); `scripts/check-coverage.sh`
enforces it in the `coverage` CI job, and a listed file that yields no
coverage data fails the gate. New pure unit: add it to the floors file.

---

## When you find a bug, find its siblings

Before fixing one occurrence, grep for the same pattern across the
codebase.

Example: a path-traversal review found `_pathSafe()` was only applied
at one of three transports. Fixing only the HTTP path would have left
MQTT and Shell wide open. The fix was to centralise the policy + apply
at every transport in one commit.

Process:
1. Find the bug.
2. Read the surrounding code for the pattern that allowed it.
3. Grep the rest of the codebase for the same pattern.
4. Fix all instances in one PR (or document why some are different).
5. Update [docs/invariants.md](docs/invariants.md) in the SAME commit -
   add the pattern if missing, with the entry's own `Dated` line. See "Ledger
   discipline" below.

---

## Ledger discipline

### The invariants ledger is updated in the same commit that establishes the invariant

[docs/invariants.md](docs/invariants.md) lists load-bearing rules this
firmware relies on. Every commit that establishes a new invariant -
or relies on one not already there - updates the ledger in the same
commit. Not in a follow-up. Not in the next PR.

The documentation and the fix are the same deliverable. If the ledger
drifts behind the code, it stops being load-bearing: a reviewer six
months from now cannot tell which rules the code currently depends on
versus which ones got quietly removed.

How enforced (layered):

- Pre-commit hook (`scripts/hooks/pre-commit`) refuses commits that
  touch a file the ledger cites on a `Source:` line unless
  `docs/invariants.md` is also staged. Bypass
  is explicit: `INVARIANT_OK=1 git commit ...` (audit-traceable).
  Install via `./scripts/hooks/install.sh` after clone.
- CI workflow (`.github/workflows/ci.yml` job `invariant-ledger`) runs
  the same check against the push or PR commit range, so a contributor
  who has not installed the local hook still hits the guard. Bypass
  trailer: include `INVARIANT_OK: 1` in any commit message in the range.
- Both call into `scripts/check-invariant-ledger.sh`, which reads its
  file list from the ledger's `Source:` lines (`--list` prints it). When
  a new file becomes load-bearing, cite it on a `Source:` line. A cited
  name that matches no file fails the gate's self-test in CI. Name a
  file every release or dependency bump changes (`src/thesada_config.h`,
  `platformio.ini`, `scripts/coverage-floors.txt`) in the prose instead,
  or every bump trips the gate.

What counts as "establishes a new invariant":

- New silent fallback you're keeping (document why - see "Silent
  fallbacks" above).
- New security-sensitive code path (TLS, cert handling, path
  validation, deferred dispatch, key zeroing).
- New cross-module assumption that would break if violated
  (single-task readers, retained-message semantics, hash provenance).
- Refactor that moves an existing invariant to a new file or function -
  update the `Source:` pointer in the ledger.

What does not need a ledger entry (use the `INVARIANT_OK=1` bypass):

- Doc-only changes to source comments.
- Pure refactor that preserves all invariants in their existing files.
- New feature behind a flag that has no security/correctness coupling.

Dates: an entry you add or change carries its own `Dated YYYY-MM-DD`
line, on its own line above its `Source:` line. The ledger has no
file-wide date line, so two PRs that change different entries merge
without a conflict. The gate fails a `Dated` line above the first `##`
heading. The file's heartbeat is `git log -1 docs/invariants.md`.

---

## Board-specific code

### S3-only as of 2026-05-12

thesada-fw targets the ESP32-S3 family. Classic ESP32 (WROOM-32 /
CYD / WT32-ETH01) support lives in a separate fork. New code does
not need to compile on classic ESP32; existing classic-only paths
are being removed.

### Adding a board env

`framework = arduino` ships a precompiled IDF; there is no per-env
sdkconfig to tune. A new board is an `[env:...]` in `platformio.ini`
(extend `esp32-owb` or `esp32-s3-debug`), its own partition table if
the flash size differs, a `pio run -e` line next to the other envs in
the CI build (the Makefile `dist` target), and a row in the README
boards table. The `sdkconfig` shell command prints the OTA/boot-relevant
CONFIG_* subset the build carries.

---

## OTA discipline

### Pull-based with SHA256 verification + signed CA

Manifest at known URL, JSON with `version` + `url` + `sha256`. Device
polls at `ota.check_interval_s`. Manifest must be served over HTTPS
verified by `/ca.crt`; refuse insecure unless `ota.allow_insecure=true`
in config.

### Rescue partitions exist for a reason

`esp32-owb-rescue` + `esp32-s3-debug-rescue` envs strip every
optional module so the binary is small enough to complete OTA on a
weak link. Use them when the full binary is failing mid-download.

### Never push a build to production OTA without flashing it locally first

Build + bench-flash before deploy is the only thing that catches a
binary that bricks the device on first boot.

---

## Stop-doings

### Stop treating "I know this works" as documentation

The implicit knowledge in your head is the single biggest gap
between "this code works" and "this code stays defensible." If
something would surprise a reader 6 months from now, comment it.

### Stop deferring small fixes when you're already in the file

When you touch a file, fix any open low-priority polish item that
lives in it. Leaves the codebase cleaner than you found it.

### Stop letting test coverage drift on security paths

`pathSafe`, OTA verification, cert validation - if you change these,
the test changes with them. Hard rule.

### Stop pushing without testing all supported boards

The supported-board matrix is small (S3-family). Smoke-flash each
target before tagging a release.

---

## What this list is not

- Not a style guide (clang-format covers style).
- Not architecture documentation
  ([docs/invariants.md](docs/invariants.md) covers load-bearing
  rules).
- Not a tutorial.

It is the set of habits that distinguish firmware that ships from
firmware that holds up. Read it on the way into a new file.

Related: [docs/invariants.md](docs/invariants.md).
