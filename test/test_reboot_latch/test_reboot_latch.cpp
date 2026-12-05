// Host-native unit tests for reboot_latch_policy.h (a reboot deferred past the reply).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "reboot_latch_policy.h"

void setUp(void) {}
void tearDown(void) {}

// Nothing scheduled is never due.
void test_idle_latch_is_never_due(void) {
  RebootLatch l;
  TEST_ASSERT_FALSE(l.pending);
  TEST_ASSERT_FALSE(l.due(0));
  TEST_ASSERT_FALSE(l.due(0xFFFFFFFFu));
}

// A scheduled reboot waits out its delay, so the command reply goes out first.
void test_reboot_waits_for_the_reply(void) {
  RebootLatch l;
  l.schedule(1000, 3000, "restart");
  TEST_ASSERT_TRUE(l.pending);
  TEST_ASSERT_FALSE(l.due(1000));
  TEST_ASSERT_FALSE(l.due(3999));
  TEST_ASSERT_TRUE(l.due(4000));
  TEST_ASSERT_TRUE(l.due(9000));
  TEST_ASSERT_EQUAL_STRING("restart", l.reason);
}

// The deadline holds across the millis() wrap.
void test_reboot_due_across_the_wrap(void) {
  RebootLatch l;
  l.schedule(0xFFFFFC00u, 3000, "fs_format");
  TEST_ASSERT_FALSE(l.due(0xFFFFFFFFu));
  TEST_ASSERT_FALSE(l.due(0x00000100u));
  TEST_ASSERT_FALSE(l.due(0x000007B7u));
  TEST_ASSERT_TRUE(l.due(0x000007B8u));
}

// A later schedule keeps the first deadline, so a stream of commands cannot hold the reboot off.
void test_first_deadline_wins(void) {
  RebootLatch l;
  l.schedule(1000, 3000, "identity_reset");
  l.schedule(3500, 3000, "restart");
  TEST_ASSERT_TRUE(l.due(4000));
  TEST_ASSERT_EQUAL_STRING("identity_reset", l.reason);
}

// A null reason still logs something.
void test_null_reason_reads_as_unknown(void) {
  RebootLatch l;
  l.schedule(0, 0, nullptr);
  TEST_ASSERT_TRUE(l.due(0));
  TEST_ASSERT_EQUAL_STRING("unknown", l.reason);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_idle_latch_is_never_due);
  RUN_TEST(test_reboot_waits_for_the_reply);
  RUN_TEST(test_reboot_due_across_the_wrap);
  RUN_TEST(test_first_deadline_wins);
  RUN_TEST(test_null_reason_reads_as_unknown);
  return UNITY_END();
}
