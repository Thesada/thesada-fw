// HTTP replies whose work runs on the loop task: the job publishes the reply,
// async_tcp sends it from its own poll, so no handler waits for the loop.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>

enum : uint8_t { DEFERRED_PENDING, DEFERRED_DONE, DEFERRED_ABANDONED };

enum DeferredPoll { DEFERRED_WAIT, DEFERRED_SEND_RESULT, DEFERRED_SEND_TIMEOUT };

// One reply between the job (loop task) and the response (async_tcp).
struct DeferredState {
  std::atomic<uint8_t> v{DEFERRED_PENDING};
};

// Job side, after it wrote the reply. out: false when the request already
// timed out, so nothing will read the reply.
inline bool deferredPublish(DeferredState& s) {
  uint8_t want = DEFERRED_PENDING;
  return s.v.compare_exchange_strong(want, DEFERRED_DONE, std::memory_order_acq_rel);
}

// async_tcp side, on each poll. in: ms since the request was queued, ceiling.
// out: wait, send the job's reply, or send the timeout once.
inline DeferredPoll deferredPoll(DeferredState& s, uint32_t elapsedMs, uint32_t ceilingMs) {
  uint8_t cur = s.v.load(std::memory_order_acquire);
  if (cur == DEFERRED_PENDING && elapsedMs >= ceilingMs &&
      s.v.compare_exchange_strong(cur, DEFERRED_ABANDONED, std::memory_order_acq_rel)) {
    return DEFERRED_SEND_TIMEOUT;
  }
  // A lost exchange leaves the state the job set in cur.
  return cur == DEFERRED_DONE ? DEFERRED_SEND_RESULT : DEFERRED_WAIT;
}

// Status and JSON body of a finished config write. in: /api/file route,
// bytes on disk (0 = failed), out buffer. out: HTTP status.
inline int configWriteReply(bool fileRoute, size_t bytes, char* out, size_t cap) {
  if (bytes == 0) {
    (void)snprintf(out, cap, "%s", "{\"ok\":false,\"error\":\"config write failed\"}");
    return 500;
  }
  if (fileRoute) {
    (void)snprintf(out, cap, "{\"ok\":true,\"bytes\":%u}", (unsigned)bytes);
  } else {
    (void)snprintf(out, cap, "%s", "{\"ok\":true}");
  }
  return 200;
}
