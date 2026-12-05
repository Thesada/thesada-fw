// Host-native unit tests for json_payload_policy.h (whole-or-nothing JSON
// into a fixed publish buffer).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string>
#include <string.h>
#include <ArduinoJson.h>
#include "json_payload_policy.h"

void setUp(void) {}
void tearDown(void) {}

void test_fitting_doc_serializes_whole(void) {
  JsonDocument doc;
  doc["percent"] = 87;
  doc["charging"] = true;
  char buf[64];
  size_t n = jsonSerializeWhole(doc, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT(strlen("{\"percent\":87,\"charging\":true}"), (unsigned)n);
  TEST_ASSERT_EQUAL_STRING("{\"percent\":87,\"charging\":true}", buf);
}

// L34: serializeJson would clip to cap-1 bytes and publish broken JSON.
void test_doc_past_cap_is_refused_not_clipped(void) {
  JsonDocument doc;
  doc["k"] = "0123456789abcdef";
  char buf[16];
  memset(buf, 'x', sizeof(buf));
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)jsonSerializeWhole(doc, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("", buf);
}

// Exactly cap-1 bytes fits with its terminator, cap bytes does not.
void test_boundary(void) {
  JsonDocument doc;
  doc["a"] = 1;  // {"a":1} = 7 bytes
  char buf[8];
  TEST_ASSERT_EQUAL_UINT(7, (unsigned)jsonSerializeWhole(doc, buf, 8));
  TEST_ASSERT_EQUAL_STRING("{\"a\":1}", buf);
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)jsonSerializeWhole(doc, buf, 7));
}

void test_null_or_zero_cap(void) {
  JsonDocument doc;
  doc["a"] = 1;
  char buf[4] = "zz";
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)jsonSerializeWhole(doc, nullptr, 8));
  TEST_ASSERT_EQUAL_UINT(0, (unsigned)jsonSerializeWhole(doc, buf, 0));
  TEST_ASSERT_EQUAL_STRING("zz", buf);
}

// A file name with a quote, a backslash or a control byte still lists as valid JSON.
void test_escaped_names_parse_back(void) {
  const char* names[] = {"plain.txt", "a\"b.txt", "c\\d.lua", "tab\there", "\x01x"};
  for (const char* n : names) {
    std::string out = "{\"name\":\"";
    jsonAppendEscaped(out, n);
    out += "\"}";
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, out));
    TEST_ASSERT_EQUAL_STRING(n, doc["name"].as<const char*>());
  }
}

// Null in, nothing out.
void test_escape_of_null_appends_nothing(void) {
  std::string out = "x";
  jsonAppendEscaped(out, nullptr);
  TEST_ASSERT_EQUAL_STRING("x", out.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fitting_doc_serializes_whole);
  RUN_TEST(test_doc_past_cap_is_refused_not_clipped);
  RUN_TEST(test_boundary);
  RUN_TEST(test_null_or_zero_cap);
  RUN_TEST(test_escaped_names_parse_back);
  RUN_TEST(test_escape_of_null_appends_nothing);
  return UNITY_END();
}
