// thesada-fw - AllocStats.h
// Counts failed heap allocations from every caller, mbedTLS and lwIP included.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

class AllocStats {
public:
  // Registers the failed-alloc hook. Call once, early in boot.
  static void begin();
  static uint32_t count();
  // Caps and size of the last failed allocation, 0 when none.
  static uint32_t lastCaps();
  static uint32_t lastSize();
};
