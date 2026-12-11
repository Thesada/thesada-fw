// thesada-fw - main_heap.h
// Internal 8-bit heap, the pool lwIP and small mbedTLS blocks draw from. PSRAM is not in it.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <esp_heap_caps.h>

static constexpr uint32_t MAIN_HEAP_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

// out: largest single block a TLS buffer can get now.
inline uint32_t mainHeapLargest() { return heap_caps_get_largest_free_block(MAIN_HEAP_CAPS); }

// out: internal free bytes now.
inline uint32_t mainHeapFree() { return heap_caps_get_free_size(MAIN_HEAP_CAPS); }
