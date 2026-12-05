// Host-native unit tests for secret_cli_policy.h (secret.set and secret.clear
// argument split and replies).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "secret_cli_policy.h"

void setUp(void) {}
void tearDown(void) {}

static bool split(const char* in, char* buf, size_t cap, char** f, char** v) {
  strncpy(buf, in, cap - 1);
  buf[cap - 1] = '\0';
  return secretSplitShellArgs(buf, f, v);
}

void test_plain_field_and_value(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_TRUE(split("mqtt.password hunter2", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("mqtt.password", f);
  TEST_ASSERT_EQUAL_STRING("hunter2", v);
}

void test_value_keeps_inner_spaces_and_loses_one_quote_pair(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_TRUE(split("web.password \"a b \"\"c\"", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("web.password", f);
  TEST_ASSERT_EQUAL_STRING("a b \"\"c", v);
  TEST_ASSERT_TRUE(split("web.password a b", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("a b", v);
}

// L2: an SSID with a space is addressed by quoting the field.
void test_quoted_field_holds_an_ssid_with_a_space(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_TRUE(split("\"wifi.password:My SSID\" pw x", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("wifi.password:My SSID", f);
  TEST_ASSERT_EQUAL_STRING("pw x", v);
}

void test_quoted_empty_value_is_a_clear(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_TRUE(split("mqtt.password \"\"", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("", v);
}

// Same separators the authz gate stops a field at.
void test_newline_and_tab_separate_like_the_gate(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_TRUE(split("mqtt.password\nhunter2", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("mqtt.password", f);
  TEST_ASSERT_EQUAL_STRING("hunter2", v);
  TEST_ASSERT_TRUE(split("mqtt.password\t \r\nhunter2", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_EQUAL_STRING("hunter2", v);
}

void test_usage_cases_refused(void) {
  char buf[64]; char* f; char* v;
  TEST_ASSERT_FALSE(split("mqtt.password", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(split("", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(split("\"wifi.password:My SSID pw", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(split("\"\" pw", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(split("\"wifi.password:x\"", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(split("\"wifi.password:x\"pw", buf, sizeof(buf), &f, &v));
  TEST_ASSERT_FALSE(secretSplitShellArgs(nullptr, &f, &v));
}

void test_unquote_only_a_full_pair(void) {
  char a[] = "\"x\"";
  TEST_ASSERT_EQUAL_STRING("x", secretUnquote(a));
  char b[] = "\"x";
  TEST_ASSERT_EQUAL_STRING("\"x", secretUnquote(b));
  char c[] = "\"";
  TEST_ASSERT_EQUAL_STRING("\"", secretUnquote(c));
  char d[] = "x\"";
  TEST_ASSERT_EQUAL_STRING("x\"", secretUnquote(d));
  TEST_ASSERT_NULL(secretUnquote(nullptr));
}

// L3: a clear never answers "stored".
void test_set_reply_names_a_clear(void) {
  TEST_ASSERT_EQUAL_STRING("secret stored in NVS", secretSetReply(true, "pw"));
  TEST_ASSERT_EQUAL_STRING("secret cleared (falls back to config.json/empty)",
                           secretSetReply(true, ""));
  TEST_ASSERT_EQUAL_STRING("secret cleared (falls back to config.json/empty)",
                           secretSetReply(true, nullptr));
  TEST_ASSERT_EQUAL_STRING("unknown field or NVS write failed", secretSetReply(false, "pw"));
  TEST_ASSERT_EQUAL_STRING("unknown field or NVS write failed", secretSetReply(false, ""));
}

// L4: a refused clear says so, the caller fails the command on it.
void test_clear_reply(void) {
  TEST_ASSERT_EQUAL_STRING("secret cleared (falls back to config.json/empty)",
                           secretClearReply(true));
  TEST_ASSERT_EQUAL_STRING("unknown field or NVS erase failed", secretClearReply(false));
}

// L3, MQTT: a payload value of exactly "" is the clear the shell spells the
// same way, never the two quote characters. Any other value is stored as sent.
void test_mqtt_value_quoted_empty_is_a_clear(void) {
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)secretMqttValueLen("\"\"", 2));
  TEST_ASSERT_EQUAL_UINT(3, (unsigned)secretMqttValueLen("\"a\"", 3));
  TEST_ASSERT_EQUAL_UINT(2, (unsigned)secretMqttValueLen("ab", 2));
  TEST_ASSERT_EQUAL_UINT(1, (unsigned)secretMqttValueLen("\"", 1));
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)secretMqttValueLen(nullptr, 0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_plain_field_and_value);
  RUN_TEST(test_value_keeps_inner_spaces_and_loses_one_quote_pair);
  RUN_TEST(test_quoted_field_holds_an_ssid_with_a_space);
  RUN_TEST(test_quoted_empty_value_is_a_clear);
  RUN_TEST(test_newline_and_tab_separate_like_the_gate);
  RUN_TEST(test_usage_cases_refused);
  RUN_TEST(test_unquote_only_a_full_pair);
  RUN_TEST(test_set_reply_names_a_clear);
  RUN_TEST(test_clear_reply);
  RUN_TEST(test_mqtt_value_quoted_empty_is_a_clear);
  return UNITY_END();
}
