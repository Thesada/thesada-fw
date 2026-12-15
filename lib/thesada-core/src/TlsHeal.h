// thesada-fw - TlsHeal.h
// Turns tls.psram off when TLS keeps failing with allocator-class errors.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#include "tls_alloc_policy.h"

class TlsClient;

class TlsHeal {
public:
  // in: the allocator main chose at boot. Loads the counted failures from NVS.
  static void begin(TlsAlloc mode);
  static TlsAlloc mode() { return _mode; }
  // After each TLS open. Counts or clears. Restarts, or moves mbedTLS to internal heap at runtime.
  static void note(const TlsClient& c);

private:
  // out: true when both counters were stored.
  static bool save();
  static void psramOff(const char* why);
  static TlsAlloc     _mode;
  static TlsHealState _state;
  static bool         _countedThisBoot;
  static bool         _acted;
  // The last save() failed, so NVS may hold other counters than RAM.
  static bool         _unsaved;
};
