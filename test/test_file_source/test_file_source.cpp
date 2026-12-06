// Host-native unit tests for file_source_policy.h (/api/file source routing).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "file_source_policy.h"

void setUp(void) {}
void tearDown(void) {}

// sd is the default, as the dashboard and older clients expect.
void test_parse_defaults_to_sd(void) {
  TEST_ASSERT_EQUAL_INT(FILE_SOURCE_SD, fileSourceParse(nullptr));
  TEST_ASSERT_EQUAL_INT(FILE_SOURCE_SD, fileSourceParse("sd"));
  TEST_ASSERT_EQUAL_INT(FILE_SOURCE_SD, fileSourceParse("other"));
  TEST_ASSERT_EQUAL_INT(FILE_SOURCE_LITTLEFS, fileSourceParse("littlefs"));
  TEST_ASSERT_EQUAL_INT(FILE_SOURCE_SCRIPTS, fileSourceParse("scripts"));
}

// sd goes under the mount prefix, so resolveFS picks the card on any bus.
void test_shell_path_per_source(void) {
  char out[32];
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_SD, "/log001.csv", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/sd/log001.csv", out);
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_SCRIPTS, "/main.lua", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/scripts/main.lua", out);
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_LITTLEFS, "/sd/x", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/sd/x", out);
}

// A root listing is the bare prefix, never "/sd/".
void test_shell_path_root(void) {
  char out[32];
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_SD, "/", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/sd", out);
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_SCRIPTS, "/", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/scripts", out);
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_LITTLEFS, "/", out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("/", out);
}

// A path that does not fit is refused, never clipped.
void test_shell_path_refuses_overflow(void) {
  char out[8];
  TEST_ASSERT_TRUE(fileSourceShellPath(FILE_SOURCE_SD, "/abc", out, sizeof(out)));
  TEST_ASSERT_FALSE(fileSourceShellPath(FILE_SOURCE_SD, "/abcd", out, sizeof(out)));
  TEST_ASSERT_FALSE(fileSourceShellPath(FILE_SOURCE_SD, nullptr, out, sizeof(out)));
  TEST_ASSERT_FALSE(fileSourceShellPath(FILE_SOURCE_SD, "/a", nullptr, 4));
  TEST_ASSERT_FALSE(fileSourceShellPath(FILE_SOURCE_SD, "/a", out, 0));
}

// No card mounted: resolveFS falls through to LittleFS, and sd must refuse.
void test_sd_refused_without_mount(void) {
  TEST_ASSERT_FALSE(fileSourceServed(FILE_SOURCE_SD, true));
  TEST_ASSERT_TRUE(fileSourceServed(FILE_SOURCE_SD, false));
  TEST_ASSERT_TRUE(fileSourceServed(FILE_SOURCE_LITTLEFS, true));
  TEST_ASSERT_TRUE(fileSourceServed(FILE_SOURCE_SCRIPTS, true));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_parse_defaults_to_sd);
  RUN_TEST(test_shell_path_per_source);
  RUN_TEST(test_shell_path_root);
  RUN_TEST(test_shell_path_refuses_overflow);
  RUN_TEST(test_sd_refused_without_mount);
  return UNITY_END();
}
