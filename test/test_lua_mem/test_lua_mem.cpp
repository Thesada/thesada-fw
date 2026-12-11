// Host-native unit tests for lua_mem_policy.h (the Lua state byte cap).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "lua_mem_policy.h"

void setUp(void) {}
void tearDown(void) {}

// A new block (null ptr) has no old size, whatever tag Lua passes in osize.
void test_old_size_ignores_tag(void) {
  int x = 0;
  TEST_ASSERT_EQUAL_UINT32(0, luaMemOld(nullptr, 5));
  TEST_ASSERT_EQUAL_UINT32(64, luaMemOld(&x, 64));
}

// Growth fits up to the cap exactly, one byte more is refused.
void test_growth_stops_at_cap(void) {
  LuaMem m = {1000, 0, 0};
  TEST_ASSERT_TRUE(luaMemFits(m, 0, 24, 1024));
  TEST_ASSERT_FALSE(luaMemFits(m, 0, 25, 1024));
  TEST_ASSERT_TRUE(luaMemFits(m, 100, 124, 1024));
  TEST_ASSERT_FALSE(luaMemFits(m, 100, 125, 1024));
}

// Shrinks and same-size reallocs pass even over the cap.
void test_shrink_always_fits(void) {
  LuaMem m = {2000, 0, 0};
  TEST_ASSERT_TRUE(luaMemFits(m, 100, 50, 1024));
  TEST_ASSERT_TRUE(luaMemFits(m, 100, 100, 1024));
  TEST_ASSERT_FALSE(luaMemFits(m, 100, 101, 1024));
}

// A new block, a resize and a free return to zero with no drift.
void test_book_round_trip(void) {
  LuaMem m = {0, 0, 0};
  luaMemBook(m, 0, 300);
  luaMemBook(m, 300, 500);
  TEST_ASSERT_EQUAL_UINT32(500, m.used);
  luaMemBook(m, 500, 0);
  TEST_ASSERT_EQUAL_UINT32(0, m.used);
  TEST_ASSERT_EQUAL_UINT32(0, m.drift);
}

// Freeing more than the count is flagged as drift, and the count stops at zero.
void test_book_flags_drift(void) {
  LuaMem m = {30, 0, 0};
  luaMemBook(m, 40, 0);
  TEST_ASSERT_EQUAL_UINT32(0, m.used);
  TEST_ASSERT_EQUAL_UINT32(1, m.drift);
}

// The real cap is 512 KB.
void test_cap_value(void) {
  TEST_ASSERT_EQUAL_UINT32(512u * 1024u, LUA_MEM_CAP);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_old_size_ignores_tag);
  RUN_TEST(test_growth_stops_at_cap);
  RUN_TEST(test_shrink_always_fits);
  RUN_TEST(test_book_round_trip);
  RUN_TEST(test_book_flags_drift);
  RUN_TEST(test_cap_value);
  return UNITY_END();
}
