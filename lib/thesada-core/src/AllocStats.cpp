// thesada-fw - AllocStats.cpp
// SPDX-License-Identifier: GPL-3.0-only
#include "AllocStats.h"
#include <esp_attr.h>
#include <esp_heap_caps.h>

// The hook runs inside the allocator on any task: IRAM code, DRAM data, no logging.
static DRAM_ATTR uint32_t s_count    = 0;
static DRAM_ATTR uint32_t s_lastCaps = 0;
static DRAM_ATTR uint32_t s_lastSize = 0;

static void IRAM_ATTR onAllocFailed(size_t size, uint32_t caps, const char* fn) {
  (void)fn;
  __atomic_fetch_add(&s_count, 1, __ATOMIC_RELAXED);
  __atomic_store_n(&s_lastCaps, caps, __ATOMIC_RELAXED);
  __atomic_store_n(&s_lastSize, (uint32_t)size, __ATOMIC_RELAXED);
}

void AllocStats::begin() { heap_caps_register_failed_alloc_callback(onAllocFailed); }
uint32_t AllocStats::count() { return __atomic_load_n(&s_count, __ATOMIC_RELAXED); }
uint32_t AllocStats::lastCaps() { return __atomic_load_n(&s_lastCaps, __ATOMIC_RELAXED); }
uint32_t AllocStats::lastSize() { return __atomic_load_n(&s_lastSize, __ATOMIC_RELAXED); }
