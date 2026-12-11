// thesada-fw - psram_static.h
// A static object or array that lives in PSRAM, made on first use and never freed.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <esp_heap_caps.h>
#include <new>
#include <stdlib.h>

// out: a zeroed block in PSRAM, internal when PSRAM has none. Aborts when neither has room.
inline void* psramStaticAlloc(size_t bytes) {
  void* p = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = calloc(1, bytes);
  if (!p) abort();
  return p;
}

// Constant-initialised. First get() allocates: never inside a critical section or an ISR.
// Racing first uses each run T() and destroy the loser, so make a T with side effects early.
template <typename T>
class PsramStatic {
public:
  constexpr PsramStatic() = default;
  T* get() {
    T* p = __atomic_load_n(&_p, __ATOMIC_ACQUIRE);
    if (p) return p;
    T* fresh    = new (psramStaticAlloc(sizeof(T))) T();
    T* expected = nullptr;
    if (__atomic_compare_exchange_n(&_p, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      return fresh;
    }
    fresh->~T();
    free(fresh);
    return expected;
  }
  T* operator->() { return get(); }
  T& operator*() { return *get(); }

private:
  T* _p = nullptr;
};

template <typename T, size_t N>
class PsramArray {
  struct Block { T v[N]; };

public:
  constexpr PsramArray() = default;
  T& operator[](size_t i) { return _b->v[i]; }
  T* data() { return _b->v; }
  static constexpr size_t size() { return N; }

private:
  PsramStatic<Block> _b;
};
