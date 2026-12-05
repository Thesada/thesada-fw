// thesada-fw - ota_run_policy.h
// Who drives the one global Update object, and when the periodic OTA check
// first runs. Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#include <atomic>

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

// begin() runs again from every MQTT reinit. Only the first sets the schedule.
inline void otaScheduleOnBegin(bool* scheduled, uint32_t* lastCheck, uint32_t nowMs,
                               uint32_t intervalMs, uint32_t settleMs) {
  if (*scheduled) return;
  *lastCheck = otaFirstCheckBase(nowMs, intervalMs, settleMs);
  *scheduled = true;
}
