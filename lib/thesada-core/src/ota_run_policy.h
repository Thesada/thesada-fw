// thesada-fw - ota_run_policy.h
// Who drives the one global Update object, and when the periodic OTA check
// first runs. Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include "http_fetch_policy.h"

// The pull OTA (loop task) and the /ota upload (async_tcp) both write Update.
enum : uint32_t { OTA_OWNER_NONE = 0, OTA_OWNER_PULL = 1, OTA_OWNER_UPLOAD = 2 };

// in: owner word, who asks. out: true when who now drives Update. Not
// re-entrant, so a second upload is refused like a pull.
inline bool otaUpdateClaim(std::atomic<uint32_t>& owner, uint32_t who) {
  uint32_t none = OTA_OWNER_NONE;
  return owner.compare_exchange_strong(none, who);
}

// in: owner word, who lets go. out: true when who held it. Another owner's
// claim stays.
inline bool otaUpdateRelease(std::atomic<uint32_t>& owner, uint32_t who) {
  uint32_t held = who;
  return owner.compare_exchange_strong(held, OTA_OWNER_NONE);
}

// in: now, check interval, boot settle. out: the _lastCheck that makes the
// first check fire settle ms from now, or now for an interval within settle.
inline uint32_t otaFirstCheckBase(uint32_t nowMs, uint32_t intervalMs, uint32_t settleMs) {
  return intervalMs > settleMs ? nowMs - (intervalMs - settleMs) : nowMs;
}

// in: MQTT session up, largest free block. out: true when the check drops the
// session first, so the manifest's TLS session fits. Periodic or forced, either transport.
inline bool otaCheckDropsMqtt(bool mqttUp, uint32_t maxAlloc) {
  return mqttUp && maxAlloc < TLS_SECOND_SESSION_MIN_ALLOC;
}

// begin() runs again from every MQTT reinit. Only the first sets the schedule.
inline void otaScheduleOnBegin(bool* scheduled, uint32_t* lastCheck, uint32_t nowMs,
                               uint32_t intervalMs, uint32_t settleMs) {
  if (*scheduled) return;
  *lastCheck = otaFirstCheckBase(nowMs, intervalMs, settleMs);
  *scheduled = true;
}

// The one terminal status/ota record of a failed apply. in: out[cap], running
// and manifest version. out: true when it fitted, else out holds "".
inline bool otaFailedRecord(char* out, size_t cap, const char* from, const char* to) {
  if (!out || cap == 0) return false;
  const char* f = from ? from : "";
  int n = snprintf(out, cap, "{\"state\":\"failed\",\"from\":\"%s\",\"to\":\"%s\",\"version\":\"%s\"}",
                   f, to ? to : "", f);
  if (n <= 0 || (size_t)n >= cap) { out[0] = '\0'; return false; }
  return true;
}
