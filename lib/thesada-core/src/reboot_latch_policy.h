// thesada-fw - reboot_latch_policy.h
// A reboot a command asks for, run a few seconds later from the main loop so
// the command's reply goes out first. Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

struct RebootLatch {
  bool        pending = false;
  uint32_t    atMs    = 0;
  const char* reason  = "";

  // in: now, delay, reason (static string). The first deadline stands, so a
  // stream of commands cannot hold a reboot off.
  void schedule(uint32_t nowMs, uint32_t delayMs, const char* why) {
    if (pending) return;
    reason  = why ? why : "unknown";
    atMs    = nowMs + delayMs;
    pending = true;
  }
  // in: now. out: true once the deadline passed, across the millis() wrap.
  bool due(uint32_t nowMs) const { return pending && (int32_t)(nowMs - atMs) >= 0; }
};
