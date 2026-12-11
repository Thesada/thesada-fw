// thesada-fw - http_fetch_policy.h
// net.http fetch job: the body preview, the read and wait bounds, who frees
// the job, and one user per modem HTTPS socket. Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

// First body bytes echoed to the shell. The rest is counted, not kept.
static constexpr size_t HTTP_PREVIEW_CAP = 1024;

// WiFi: body read after the headers, and the shell's wait for the task.
static constexpr uint32_t HTTP_WIFI_READ_MS = 20000;
static constexpr uint32_t HTTP_WIFI_WAIT_MS = 60000;

// Cellular: the read loop stops this long after the connect began, and the
// shell hands the loop back after the wait.
static constexpr uint32_t HTTP_CELL_READ_MS = 25000;
static constexpr uint32_t HTTP_CELL_WAIT_MS = 30000;

// The shell's wait services MQTT this often, so a keepalive ping goes out at
// most this late. The wait outlasts the broker grace without it.
static constexpr uint32_t HTTP_WAIT_TICK_MS = 1000;

// Rollover-safe. in: millis of the last MQTT tick, now. out: tick now.
inline bool httpWaitTickDue(uint32_t lastMs, uint32_t nowMs) {
  return (uint32_t)(nowMs - lastMs) >= HTTP_WAIT_TICK_MS;
}

// Under this largest free block a second TLS session next to MQTT's OOMs.
static constexpr uint32_t TLS_SECOND_SESSION_MIN_ALLOC = 40000;

// Drop the MQTT session before another TLS session: up, heap short, and not
// from inside a client call. in: session up, max alloc, in a call. out: drop.
inline bool tlsHeapYieldDue(bool mqttUp, uint32_t maxAlloc, bool inClientCall) {
  return mqttUp && maxAlloc < TLS_SECOND_SESSION_MIN_ALLOC && !inClientCall;
}

// Rollover-safe. in: now, hold start, hold length (0 = none). out: still held.
inline bool tlsHoldActive(uint32_t nowMs, uint32_t sinceMs, uint32_t holdMs) {
  return (uint32_t)(nowMs - sinceMs) < holdMs;
}

enum TlsYield {
  TLS_YIELD_NONE = 0,  // session up with heap to spare, or inside a client call
  TLS_YIELD_HOLD,      // no session: hold the reconnect so none starts beside the caller's
  TLS_YIELD_DROP,      // drop the session and hold the reconnect
};

// in: as tlsHeapYieldDue, largest PSRAM block when mbedTLS allocates there (0 when not).
// out: what the caller's TLS session needs from MQTT. With PSRAM both sessions fit.
inline TlsYield tlsHeapYieldPlan(bool mqttUp, uint32_t maxAlloc, bool inClientCall,
                                 uint32_t psramMax = 0) {
  if (inClientCall) return TLS_YIELD_NONE;
  if (psramMax >= TLS_SECOND_SESSION_MIN_ALLOC) return TLS_YIELD_NONE;
  if (!mqttUp) return TLS_YIELD_HOLD;
  return tlsHeapYieldDue(mqttUp, maxAlloc, inClientCall) ? TLS_YIELD_DROP : TLS_YIELD_NONE;
}

// A pin is a TLS session still running past its hold timer. in: pins, as tlsHoldActive. out: held.
inline bool tlsReconnectHeld(uint32_t pins, uint32_t nowMs, uint32_t sinceMs, uint32_t holdMs) {
  return pins > 0 || tlsHoldActive(nowMs, sinceMs, holdMs);
}

// Sleep waits this long for MQTT to come back after a planned drop, so the
// "sleeping" status replaces the "online" the will-less DISCONNECT left.
static constexpr uint32_t MQTT_REJOIN_HOLD_MS = 120000;

// in: a planned drop has not reconnected yet, ms since it. out: hold sleep.
inline bool mqttRejoinOwed(bool dropped, uint32_t sinceMs) { return dropped && sinceMs < MQTT_REJOIN_HOLD_MS; }

// A loop-task TLS caller waits this long for another owner's pinned session.
static constexpr uint32_t TLS_PIN_WAIT_MS = 60000;

enum TlsPinStep : uint8_t { TLS_PIN_RUN = 0, TLS_PIN_WAIT_START, TLS_PIN_WAIT, TLS_PIN_EXPIRED };

struct TlsPinWait {
  bool     waiting;
  uint32_t sinceMs;
};

// One loop pass of a caller that may not start beside a pinned session.
// in/out: wait state. in: a pin is held, now. out: run, or wait (start, on, expired = run).
inline TlsPinStep tlsPinWaitStep(TlsPinWait& w, bool pinned, uint32_t nowMs) {
  if (!pinned) {
    w.waiting = false;
    return TLS_PIN_RUN;
  }
  if (!w.waiting) {
    w.waiting = true;
    w.sinceMs = nowMs;
    return TLS_PIN_WAIT_START;
  }
  if (nowMs - w.sinceMs < TLS_PIN_WAIT_MS) return TLS_PIN_WAIT;
  w.waiting = false;
  return TLS_PIN_EXPIRED;
}

struct HttpPreview {
  char   data[HTTP_PREVIEW_CAP];
  size_t len;    // bytes kept in data
  size_t total;  // body bytes seen
  bool   cut;    // the read budget ended the GET
};

// Count one body chunk and keep what fits in the preview.
// in: preview, chunk. out: none.
inline void httpPreviewKeep(HttpPreview& p, const uint8_t* buf, size_t n) {
  p.total += n;
  const size_t room = sizeof(p.data) - p.len;
  const size_t copy = n < room ? n : room;
  if (copy > 0) memcpy(p.data + p.len, buf, copy);
  p.len += copy;
}

// Checked by the GET loop each pass, so a stalled body or header stops too.
// in: ms since the connect began, budget ms (0 = none). out: true once spent.
inline bool httpReadBudgetSpent(uint32_t elapsedMs, uint32_t budgetMs) {
  return budgetMs != 0 && elapsedMs >= budgetMs;
}

// One pass of a long transfer loop: the watchdog at most every feedMs and the
// console every pass, so a download never holds typed lines until it ends.
// io: now(), feed(), pump(). lastFeed: time of the last feed, updated.
template <class Io>
void httpLoopService(Io& io, uint32_t& lastFeed, uint32_t feedMs = 200) {
  const uint32_t now = io.now();
  if (now - lastFeed > feedMs) {
    io.feed();
    lastFeed = now;
  }
  io.pump();
}

// Job owner: the shell while it waits, the fetch task once the shell gave up.
enum : uint32_t { HTTP_JOB_RUNNING = 0, HTTP_JOB_DONE = 1, HTTP_JOB_ABANDONED = 2 };

// Task side, its last touch of the job.
// out: true when the shell stopped waiting, so the task frees the job.
inline bool httpJobFinish(std::atomic<uint32_t>& state) {
  return state.exchange(HTTP_JOB_DONE) == HTTP_JOB_ABANDONED;
}

// Shell side, at its wait ceiling.
// out: true when the task finished after all, so the shell keeps the job.
inline bool httpJobAbandon(std::atomic<uint32_t>& state) {
  return state.exchange(HTTP_JOB_ABANDONED) == HTTP_JOB_DONE;
}

// One user of a shared socket at a time, held until it goes out of scope.
class HttpSlotClaim {
 public:
  explicit HttpSlotClaim(std::atomic<uint32_t>& busy)
      : _busy(busy), _held(busy.exchange(1) == 0) {}
  ~HttpSlotClaim() {
    if (_held) _busy.store(0);
  }
  HttpSlotClaim(const HttpSlotClaim&)            = delete;
  HttpSlotClaim& operator=(const HttpSlotClaim&) = delete;
  bool held() const { return _held; }

 private:
  std::atomic<uint32_t>& _busy;
  bool                   _held;
};

// in: one response header line, true when the reader cut it at its buffer.
// out: true for a Transfer-Encoding other than identity (any case, trailing
// blanks ignored) or one cut short, framing the cellular reader does not strip.
inline bool httpHeaderFramed(const char* line, bool truncated = false) {
  static const char kName[] = "transfer-encoding:";
  if (!line) return false;
  for (size_t i = 0; i < sizeof(kName) - 1; ++i) {
    char c = line[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != kName[i]) return false;
  }
  if (truncated) return true;   // the dropped tail may name chunked
  const char* v = line + sizeof(kName) - 1;
  while (*v == ' ' || *v == '\t') ++v;
  size_t n = strlen(v);
  while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\t')) --n;
  return !(n == 8 && strncasecmp(v, "identity", 8) == 0);
}
