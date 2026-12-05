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

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_one_owner_drives_update);
  RUN_TEST(test_second_upload_is_refused);
  RUN_TEST(test_release_by_another_owner_is_ignored);
  RUN_TEST(test_first_check_base);
  RUN_TEST(test_reinit_keeps_the_schedule);
  return UNITY_END();
}
