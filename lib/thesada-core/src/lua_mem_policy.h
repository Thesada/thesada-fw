// thesada-fw - lua_mem_policy.h
// Byte cap on one Lua state, counted in its allocator. Shrinks and frees always pass.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

#define LUA_MEM_CAP (512u * 1024u)

struct LuaMem {
  size_t used;       // bytes the state holds now
  uint32_t capHits;  // growths refused at the cap since the state was made
  uint32_t drift;    // frees larger than the count, a booking bug if ever non-zero
};

// in: Lua's osize for ptr. Lua passes a type tag, not a size, when ptr is null.
inline size_t luaMemOld(const void* ptr, size_t osize) { return ptr ? osize : 0; }

// in: tracker, old block size, wanted size, cap. out: true when the change fits the cap.
inline bool luaMemFits(const LuaMem& m, size_t oldSize, size_t nsize, size_t cap) {
  if (nsize <= oldSize) return true;
  const size_t grow = nsize - oldSize;
  return m.used <= cap && grow <= cap - m.used;
}

// Books a change that went through: the old block is gone, the new one is held.
inline void luaMemBook(LuaMem& m, size_t oldSize, size_t nsize) {
  if (m.used < oldSize) m.drift++;
  m.used = (m.used >= oldSize ? m.used - oldSize : 0) + nsize;
}
