// Host-native unit tests for client_call_policy.h (MQTT client call guard).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <atomic>
#include <type_traits>
#include "client_call_policy.h"

void setUp(void) {}
void tearDown(void) {}

// The count is atomic, so a scope on a second task cannot lose an update
// and leave the count stuck above zero.
void test_count_is_atomic(void) {
  TEST_ASSERT_TRUE((std::is_same<decltype(ClientCallCount::n), std::atomic<int>>::value));
}

void test_idle_count_is_not_busy(void) {
  ClientCallCount c;
  TEST_ASSERT_FALSE(c.busy());
}

// Nested scopes count up and back down to idle.
void test_nested_scopes(void) {
  ClientCallCount c;
  {
    ClientCallScope a(c);
    TEST_ASSERT_TRUE(c.busy());
    {
      ClientCallScope b(c);
      TEST_ASSERT_EQUAL(2, (int)c.n);
    }
    TEST_ASSERT_EQUAL(1, (int)c.n);
    TEST_ASSERT_TRUE(c.busy());
  }
  TEST_ASSERT_FALSE(c.busy());
  TEST_ASSERT_EQUAL(0, (int)c.n);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_count_is_atomic);
  RUN_TEST(test_idle_count_is_not_busy);
  RUN_TEST(test_nested_scopes);
  return UNITY_END();
}
