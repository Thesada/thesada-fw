// Host-native unit tests for telegram_send_policy.h (gate, outcome, status JSON, alert).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "telegram_send_policy.h"

void setUp(void) {}
void tearDown(void) {}

// Skips come in a fixed order: link, heap, token. A floor of 0 is off.
void test_gate_order_and_floor(void) {
  TEST_ASSERT_EQUAL(TG_SKIP_WIFI_DOWN, telegramGate(false, 1000, 35000, false));
  TEST_ASSERT_EQUAL(TG_SKIP_HEAP_LOW, telegramGate(true, 34999, 35000, false));
  TEST_ASSERT_EQUAL(TG_SKIP_NO_TOKEN, telegramGate(true, 35000, 35000, false));
  TEST_ASSERT_EQUAL(TG_OK, telegramGate(true, 35000, 35000, true));
  TEST_ASSERT_EQUAL(TG_OK, telegramGate(true, 10, 0, true));
}

// boundedPost codes map to their failure class.
void test_post_reason(void) {
  TEST_ASSERT_EQUAL(TG_OK, telegramPostReason(200));
  TEST_ASSERT_EQUAL(TG_FAIL_TLS, telegramPostReason(TG_POST_CONNECT));
  TEST_ASSERT_EQUAL(TG_FAIL_NO_REPLY, telegramPostReason(TG_POST_NO_REPLY));
  // A reply that is not HTTP is the server's answer, never a TLS failure.
  TEST_ASSERT_EQUAL(TG_FAIL_HTTP, telegramPostReason(TG_POST_BAD_REPLY));
  TEST_ASSERT_EQUAL(TG_FAIL_HTTP, telegramPostReason(400));
  TEST_ASSERT_EQUAL(TG_FAIL_HTTP, telegramPostReason(0));
}

// The MQTT session drops only for a POST that runs: link up and a chat with a token, or a webhook.
void test_wants_yield(void) {
  TEST_ASSERT_TRUE(telegramWantsYield(true, true, 1, false));
  TEST_ASSERT_TRUE(telegramWantsYield(true, false, 0, true));
  TEST_ASSERT_FALSE(telegramWantsYield(false, true, 3, true));
  TEST_ASSERT_FALSE(telegramWantsYield(true, false, 2, false));
  TEST_ASSERT_FALSE(telegramWantsYield(true, true, 0, false));
}

// Every reason has its own name, and an unknown value does not crash.
void test_reason_names(void) {
  TEST_ASSERT_EQUAL_STRING("none", telegramReasonName(TG_OK));
  TEST_ASSERT_EQUAL_STRING("wifi_down", telegramReasonName(TG_SKIP_WIFI_DOWN));
  TEST_ASSERT_EQUAL_STRING("heap_low", telegramReasonName(TG_SKIP_HEAP_LOW));
  TEST_ASSERT_EQUAL_STRING("no_bot_token", telegramReasonName(TG_SKIP_NO_TOKEN));
  TEST_ASSERT_EQUAL_STRING("bad_chat_id", telegramReasonName(TG_SKIP_BAD_CHAT));
  TEST_ASSERT_EQUAL_STRING("dns", telegramReasonName(TG_SKIP_DNS));
  TEST_ASSERT_EQUAL_STRING("no_chats", telegramReasonName(TG_SKIP_NO_CHATS));
  TEST_ASSERT_EQUAL_STRING("http", telegramReasonName(TG_FAIL_HTTP));
  TEST_ASSERT_EQUAL_STRING("tls", telegramReasonName(TG_FAIL_TLS));
  TEST_ASSERT_EQUAL_STRING("no_reply", telegramReasonName(TG_FAIL_NO_REPLY));
  // Out of range on purpose: the name lookup must not index past its table.
  TEST_ASSERT_EQUAL_STRING("unknown", telegramReasonName((TelegramReason)99));  // NOLINT(clang-analyzer-optin.core.EnumCastOutOfRange)
}

// Two chats delivered: ok, nothing to raise.
void test_all_sent_is_ok(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_OK, 200, 0);
  telegramCount(o, TG_OK, 200, 0);
  TEST_ASSERT_TRUE(telegramOutcomeOk(o));
  TEST_ASSERT_FALSE(telegramOutcomeFailed(o));
  TEST_ASSERT_EQUAL_INT(200, o.status);
  bool last = false;
  TEST_ASSERT_FALSE(telegramLatch(last, o));
  TEST_ASSERT_FALSE(last);
}

// The production bug: the handshake runs out of heap. Not ok, the TLS code is kept, raise once.
void test_tls_alloc_failure_raises_once(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_FAIL_TLS, -1, -0x7F00);
  TEST_ASSERT_FALSE(telegramOutcomeOk(o));
  TEST_ASSERT_TRUE(telegramOutcomeFailed(o));
  TEST_ASSERT_EQUAL_INT(-0x7F00, o.tlsErr);
  TEST_ASSERT_EQUAL_INT(-1, o.status);
  bool last = false;
  TEST_ASSERT_TRUE(telegramLatch(last, o));
  TEST_ASSERT_FALSE(telegramLatch(last, o));
}

// fail, fail, ok, fail raises on the first and the last only.
void test_latch_rearms_after_ok(void) {
  TelegramOutcome bad = {};
  telegramCount(bad, TG_FAIL_HTTP, 401, 0);
  TelegramOutcome good = {};
  telegramCount(good, TG_OK, 200, 0);
  bool last = false;
  TEST_ASSERT_TRUE(telegramLatch(last, bad));
  TEST_ASSERT_FALSE(telegramLatch(last, bad));
  TEST_ASSERT_FALSE(telegramLatch(last, good));
  TEST_ASSERT_FALSE(last);
  TEST_ASSERT_TRUE(telegramLatch(last, bad));
}

// Chat A fails the handshake, chat B answers 403: the TLS code survives, the status is the last failure.
void test_tls_code_survives_http_failure(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_FAIL_TLS, TG_POST_CONNECT, -0x7F00);
  telegramCount(o, TG_FAIL_HTTP, 403, 0);
  telegramCount(o, TG_FAIL_NO_REPLY, TG_POST_NO_REPLY, 0);
  TEST_ASSERT_EQUAL_INT(-0x7F00, o.tlsErr);
  TEST_ASSERT_EQUAL_INT(TG_POST_NO_REPLY, o.status);
  TEST_ASSERT_EQUAL_UINT8(3, o.failed);
}

// A later 200 in the same item keeps the failure's reason and status.
void test_reason_sticks_after_success(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_FAIL_TLS, TG_POST_CONNECT, -1);
  telegramCount(o, TG_OK, 200, 0);
  TEST_ASSERT_EQUAL(TG_FAIL_TLS, o.reason);
  TEST_ASSERT_EQUAL_INT(TG_POST_CONNECT, o.status);
  TEST_ASSERT_FALSE(telegramOutcomeOk(o));
}

// One chat sent, one refused: a partial delivery is a failure, and a later 200 keeps the failure status.
void test_partial_is_failed(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_FAIL_HTTP, 403, 0);
  telegramCount(o, TG_OK, 200, 0);
  TEST_ASSERT_EQUAL_UINT8(1, o.sent);
  TEST_ASSERT_EQUAL_UINT8(1, o.failed);
  TEST_ASSERT_EQUAL_INT(403, o.status);
  TEST_ASSERT_FALSE(telegramOutcomeOk(o));
  TEST_ASSERT_TRUE(telegramOutcomeFailed(o));
}

// A gate skip fails the item. No chats configured does not.
void test_skips(void) {
  TelegramOutcome o = {};
  telegramCount(o, TG_SKIP_WIFI_DOWN, 0, 0);
  TEST_ASSERT_EQUAL_UINT8(1, o.skipped);
  TEST_ASSERT_TRUE(telegramOutcomeFailed(o));
  TelegramOutcome none = {};
  telegramCount(none, TG_SKIP_NO_CHATS, 0, 0);
  TEST_ASSERT_FALSE(telegramOutcomeOk(none));
  TEST_ASSERT_FALSE(telegramOutcomeFailed(none));
  bool last = false;
  TEST_ASSERT_FALSE(telegramLatch(last, none));
  // One chat sent, one with a bad id: not ok.
  TelegramOutcome half = {};
  telegramCount(half, TG_OK, 200, 0);
  telegramCount(half, TG_SKIP_BAD_CHAT, 0, 0);
  TEST_ASSERT_FALSE(telegramOutcomeOk(half));
  TEST_ASSERT_TRUE(telegramOutcomeFailed(half));
  TEST_ASSERT_EQUAL_INT(0, half.status);
  // The same chats in the other order give the same status.
  TelegramOutcome flip = {};
  telegramCount(flip, TG_SKIP_BAD_CHAT, 0, 0);
  telegramCount(flip, TG_OK, 200, 0);
  TEST_ASSERT_EQUAL_INT(0, flip.status);
}

// A no-chats item between two failures neither raises nor re-arms the latch.
void test_latch_holds_over_no_chats(void) {
  TelegramOutcome bad = {}, none = {}, good = {};
  telegramCount(bad, TG_FAIL_HTTP, 401, 0);
  telegramCount(none, TG_SKIP_NO_CHATS, 0, 0);
  telegramCount(good, TG_OK, 200, 0);
  bool last = false;
  TEST_ASSERT_TRUE(telegramLatch(last, bad));
  TEST_ASSERT_FALSE(telegramLatch(last, none));
  TEST_ASSERT_FALSE(telegramLatch(last, bad));
  TEST_ASSERT_FALSE(telegramLatch(last, good));
  TEST_ASSERT_TRUE(telegramLatch(last, bad));
}

// Counters stop at 255 instead of wrapping to 0.
void test_counters_saturate(void) {
  TelegramOutcome o = {};
  for (int i = 0; i < 300; i++) {
    telegramCount(o, TG_OK, 200, 0);
    telegramCount(o, TG_FAIL_HTTP, 500, 0);
    telegramCount(o, TG_SKIP_DNS, 0, 0);
  }
  TEST_ASSERT_EQUAL_UINT8(255, o.sent);
  TEST_ASSERT_EQUAL_UINT8(255, o.failed);
  TEST_ASSERT_EQUAL_UINT8(255, o.skipped);
}

// The retained payload carries every field, and a short buffer gives 0 and an empty string.
void test_status_json(void) {
  TelegramOutcome o = {};
  o.seq = 7;
  telegramCount(o, TG_FAIL_TLS, -1, -0x7F00);
  char buf[192];
  const size_t n = telegramStatusJson(o, 3600, buf, sizeof(buf));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_STRING(
      "{\"ok\":false,\"seq\":7,\"sent\":0,\"failed\":1,\"skipped\":0,\"status\":-1,"
      "\"tls_err\":-32512,\"reason\":\"tls\",\"uptime_s\":3600}",
      buf);
  char tiny[16];
  TEST_ASSERT_EQUAL_UINT32(0, telegramStatusJson(o, 1, tiny, sizeof(tiny)));
  TEST_ASSERT_EQUAL_STRING("", tiny);
  TEST_ASSERT_EQUAL_UINT32(0, telegramStatusJson(o, 1, nullptr, 8));
  TEST_ASSERT_EQUAL_UINT32(0, telegramStatusJson(o, 1, buf, 0));
}

// A burst keeps MQTT down until the last queued item is out.
void test_keep_hold_over_a_burst(void) {
  TEST_ASSERT_TRUE(telegramKeepHold(true, 2));
  TEST_ASSERT_TRUE(telegramKeepHold(true, 1));
  TEST_ASSERT_FALSE(telegramKeepHold(true, 0));
  TEST_ASSERT_FALSE(telegramKeepHold(false, 3));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gate_order_and_floor);
  RUN_TEST(test_post_reason);
  RUN_TEST(test_wants_yield);
  RUN_TEST(test_keep_hold_over_a_burst);
  RUN_TEST(test_reason_names);
  RUN_TEST(test_all_sent_is_ok);
  RUN_TEST(test_tls_alloc_failure_raises_once);
  RUN_TEST(test_latch_rearms_after_ok);
  RUN_TEST(test_tls_code_survives_http_failure);
  RUN_TEST(test_reason_sticks_after_success);
  RUN_TEST(test_partial_is_failed);
  RUN_TEST(test_skips);
  RUN_TEST(test_latch_holds_over_no_chats);
  RUN_TEST(test_counters_saturate);
  RUN_TEST(test_status_json);
  return UNITY_END();
}
