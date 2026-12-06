// Host-native unit tests for ota_run_policy.h (who drives Update, first check time).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "ota_run_policy.h"

void setUp(void) {}
void tearDown(void) {}

// A pull OTA in flight refuses an upload, and the other way round.
void test_one_owner_drives_update(void) {
  std::atomic<uint32_t> o{OTA_OWNER_NONE};
  TEST_ASSERT_TRUE(otaUpdateClaim(o, OTA_OWNER_PULL));
  TEST_ASSERT_FALSE(otaUpdateClaim(o, OTA_OWNER_UPLOAD));
  otaUpdateRelease(o, OTA_OWNER_PULL);
  TEST_ASSERT_TRUE(otaUpdateClaim(o, OTA_OWNER_UPLOAD));
  TEST_ASSERT_FALSE(otaUpdateClaim(o, OTA_OWNER_PULL));
}

// A second upload is refused too, the claim is not re-entrant.
void test_second_upload_is_refused(void) {
  std::atomic<uint32_t> o{OTA_OWNER_NONE};
  TEST_ASSERT_TRUE(otaUpdateClaim(o, OTA_OWNER_UPLOAD));
  TEST_ASSERT_FALSE(otaUpdateClaim(o, OTA_OWNER_UPLOAD));
}

// Only the owner frees the claim, so a late disconnect cannot free a pull's.
void test_release_by_another_owner_is_ignored(void) {
  std::atomic<uint32_t> o{OTA_OWNER_NONE};
  TEST_ASSERT_TRUE(otaUpdateClaim(o, OTA_OWNER_PULL));
  otaUpdateRelease(o, OTA_OWNER_UPLOAD);
  TEST_ASSERT_EQUAL_UINT32(OTA_OWNER_PULL, o.load());
  TEST_ASSERT_TRUE(otaUpdateRelease(o, OTA_OWNER_PULL));
  TEST_ASSERT_FALSE(otaUpdateRelease(o, OTA_OWNER_PULL));
}

// The first periodic check lands settle ms after boot, or at once for a short interval.
void test_first_check_base(void) {
  TEST_ASSERT_EQUAL_UINT32(100000u - (3600000u - 30000u), otaFirstCheckBase(100000u, 3600000u, 30000u));
  TEST_ASSERT_EQUAL_UINT32(100000u, otaFirstCheckBase(100000u, 20000u, 30000u));
  TEST_ASSERT_EQUAL_UINT32(100000u, otaFirstCheckBase(100000u, 30000u, 30000u));
}

// An owb with MQTT up sits at 31732: a periodic check drops the session, never skips.
void test_check_drops_mqtt_under_the_gate(void) {
  TEST_ASSERT_TRUE(otaCheckDropsMqtt(true, 31732u));
  TEST_ASSERT_TRUE(otaCheckDropsMqtt(true, TLS_SECOND_SESSION_MIN_ALLOC - 1));
}

// Enough heap, or no session to drop, and the check keeps MQTT as it is.
void test_check_keeps_mqtt_otherwise(void) {
  TEST_ASSERT_FALSE(otaCheckDropsMqtt(true, TLS_SECOND_SESSION_MIN_ALLOC));
  TEST_ASSERT_FALSE(otaCheckDropsMqtt(true, 80000u));
  TEST_ASSERT_FALSE(otaCheckDropsMqtt(false, 31732u));
}

// A begin() after the first keeps the running schedule, so a reinit adds no early check.
void test_reinit_keeps_the_schedule(void) {
  bool scheduled = false;
  uint32_t last = 0;
  otaScheduleOnBegin(&scheduled, &last, 1000u, 3600000u, 30000u);
  const uint32_t first = last;
  otaScheduleOnBegin(&scheduled, &last, 500000u, 3600000u, 30000u);
  TEST_ASSERT_EQUAL_UINT32(first, last);
  TEST_ASSERT_TRUE(scheduled);
}

// A failed apply sends one record that names both versions, so it reads
// alone without the updating progress record before it.
void test_failed_record_names_both_versions(void) {
  char out[128];
  TEST_ASSERT_TRUE(otaFailedRecord(out, sizeof(out), "26.12.1", "26.12.2"));
  TEST_ASSERT_EQUAL_STRING(
      "{\"state\":\"failed\",\"from\":\"26.12.1\",\"to\":\"26.12.2\",\"version\":\"26.12.1\"}",
      out);
}

// Negative control: a record that does not fit is refused, never clipped.
void test_failed_record_refuses_a_short_buffer(void) {
  char out[16] = "stale";
  TEST_ASSERT_FALSE(otaFailedRecord(out, sizeof(out), "26.12.1", "26.12.2"));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_FALSE(otaFailedRecord(nullptr, 8, "a", "b"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_check_drops_mqtt_under_the_gate);
  RUN_TEST(test_check_keeps_mqtt_otherwise);
  RUN_TEST(test_one_owner_drives_update);
  RUN_TEST(test_second_upload_is_refused);
  RUN_TEST(test_release_by_another_owner_is_ignored);
  RUN_TEST(test_first_check_base);
  RUN_TEST(test_reinit_keeps_the_schedule);
  RUN_TEST(test_failed_record_names_both_versions);
  RUN_TEST(test_failed_record_refuses_a_short_buffer);
  return UNITY_END();
}
