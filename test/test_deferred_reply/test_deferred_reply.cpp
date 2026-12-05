// Host-native unit tests for deferred_reply_policy.h (HTTP replies built on the loop task).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <cstring>
#include "deferred_reply_policy.h"

void setUp(void) {}
void tearDown(void) {}

// The poll waits while the job has not run and the ceiling is not reached.
void test_poll_waits_while_pending(void) {
  DeferredState s;
  TEST_ASSERT_EQUAL(DEFERRED_WAIT, deferredPoll(s, 0, 5000));
  TEST_ASSERT_EQUAL(DEFERRED_WAIT, deferredPoll(s, 4999, 5000));
}

// A job that published before the poll gets its own reply sent.
void test_published_reply_is_sent(void) {
  DeferredState s;
  TEST_ASSERT_TRUE(deferredPublish(s));
  TEST_ASSERT_EQUAL(DEFERRED_SEND_RESULT, deferredPoll(s, 10, 5000));
}

// At the ceiling a finished job still wins over the timeout.
void test_published_reply_beats_ceiling(void) {
  DeferredState s;
  TEST_ASSERT_TRUE(deferredPublish(s));
  TEST_ASSERT_EQUAL(DEFERRED_SEND_RESULT, deferredPoll(s, 9000, 5000));
}

// Past the ceiling the poll sends the timeout once, and a late job learns
// that nobody reads its reply.
void test_timeout_then_late_job(void) {
  DeferredState s;
  TEST_ASSERT_EQUAL(DEFERRED_SEND_TIMEOUT, deferredPoll(s, 5000, 5000));
  TEST_ASSERT_FALSE(deferredPublish(s));
  TEST_ASSERT_EQUAL(DEFERRED_WAIT, deferredPoll(s, 6000, 5000));
}

// A job publishes once: a second publish is refused.
void test_publish_once(void) {
  DeferredState s;
  TEST_ASSERT_TRUE(deferredPublish(s));
  TEST_ASSERT_FALSE(deferredPublish(s));
}

// The handler-to-job shape: the handler only queues, the reply appears
// after the queued job ran.
void test_handler_returns_before_job(void) {
  DeferredState s;
  bool ran = false;
  auto job = [&]() { ran = true; deferredPublish(s); };
  TEST_ASSERT_EQUAL(DEFERRED_WAIT, deferredPoll(s, 0, 5000));
  TEST_ASSERT_FALSE(ran);
  job();
  TEST_ASSERT_EQUAL(DEFERRED_SEND_RESULT, deferredPoll(s, 500, 5000));
}

// The config write replies keep the HTTP contract of both routes.
void test_config_write_reply_contract(void) {
  char out[64];
  TEST_ASSERT_EQUAL(200, configWriteReply(false, 1234, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"ok\":true}", out);
  TEST_ASSERT_EQUAL(200, configWriteReply(true, 1234, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"ok\":true,\"bytes\":1234}", out);
  TEST_ASSERT_EQUAL(500, configWriteReply(false, 0, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"ok\":false,\"error\":\"config write failed\"}", out);
  TEST_ASSERT_EQUAL(500, configWriteReply(true, 0, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"ok\":false,\"error\":\"config write failed\"}", out);
}

// A short buffer is cut and terminated, never overrun.
void test_config_write_reply_short_buffer(void) {
  char out[8];
  memset(out, 'x', sizeof(out));
  TEST_ASSERT_EQUAL(200, configWriteReply(true, 99, out, sizeof(out)));
  TEST_ASSERT_EQUAL('\0', out[7]);
  TEST_ASSERT_EQUAL(500, configWriteReply(true, 0, out, sizeof(out)));
  TEST_ASSERT_EQUAL('\0', out[7]);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_poll_waits_while_pending);
  RUN_TEST(test_published_reply_is_sent);
  RUN_TEST(test_published_reply_beats_ceiling);
  RUN_TEST(test_timeout_then_late_job);
  RUN_TEST(test_publish_once);
  RUN_TEST(test_handler_returns_before_job);
  RUN_TEST(test_config_write_reply_contract);
  RUN_TEST(test_config_write_reply_short_buffer);
  return UNITY_END();
}
