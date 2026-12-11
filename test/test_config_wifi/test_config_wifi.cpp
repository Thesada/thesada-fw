// Host-native unit tests for config_wifi_policy.h (duplicate SSIDs refused on write).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include <ArduinoJson.h>
#include "config_wifi_policy.h"

void setUp(void) {}
void tearDown(void) {}

// Fills d from json, so no JsonDocument is returned by value.
static void doc(JsonDocument& d, const char* json) { deserializeJson(d, json); }

// Distinct SSIDs, a missing wifi section and a non-string ssid all pass.
void test_distinct_networks_pass(void) {
  JsonDocument live;
  doc(live, "{}");
  int at = -1;
  JsonDocument a;
  doc(a, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"barn\"}]}}");
  TEST_ASSERT_FALSE(configWifiDupNew(a.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
  JsonDocument b;
  doc(b, "{\"mqtt\":{}}");
  TEST_ASSERT_FALSE(configWifiDupNew(b.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
  JsonDocument c;
  doc(c, "{\"wifi\":{\"networks\":[{\"ssid\":3},{\"ssid\":3},{\"password\":\"x\"}]}}");
  TEST_ASSERT_FALSE(configWifiDupNew(c.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
}

// Two networks with one SSID share one stored password, so the write is refused.
void test_same_ssid_twice_is_refused(void) {
  JsonDocument live;
  doc(live, "{}");
  JsonDocument s;
  doc(s, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"barn\"},{\"ssid\":\"home\"}]}}");
  int at = -1;
  TEST_ASSERT_TRUE(configWifiDupNew(s.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
  TEST_ASSERT_EQUAL_INT(2, at);
}

// Two SSIDs whose 24-bit key collides share one NVS key too, refused the same way.
void test_colliding_key_is_refused(void) {
  char k1[16], k2[16];
  secretWifiKey("net-3j8", k1, sizeof(k1));
  secretWifiKey("net-aj1a", k2, sizeof(k2));
  TEST_ASSERT_EQUAL_STRING(k1, k2);
  JsonDocument live;
  doc(live, "{}");
  JsonDocument s;
  doc(s, "{\"wifi\":{\"networks\":[{\"ssid\":\"net-3j8\"},{\"ssid\":\"net-aj1a\"}]}}");
  int at = -1;
  TEST_ASSERT_TRUE(configWifiDupNew(s.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
  TEST_ASSERT_EQUAL_INT(1, at);
}

// A device that already holds a duplicate keeps every other edit working.
void test_duplicate_already_live_does_not_block_edits(void) {
  JsonDocument live;
  doc(live, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"home\"}]}}");
  JsonDocument s;
  doc(s, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"home\"}]},\"mqtt\":{\"port\":8884}}");
  int at = -1;
  TEST_ASSERT_FALSE(configWifiDupNew(s.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
}

// A new duplicate beside an old one is still refused.
void test_new_duplicate_beside_a_live_one_is_refused(void) {
  JsonDocument live;
  doc(live, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"home\"}]}}");
  JsonDocument s;
  doc(s, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"home\"},{\"ssid\":\"barn\"},{\"ssid\":\"barn\"}]}}");
  int at = -1;
  TEST_ASSERT_TRUE(configWifiDupNew(s.as<JsonVariantConst>(), live.as<JsonVariantConst>(), &at));
  TEST_ASSERT_EQUAL_INT(3, at);
}

// A null index pointer is fine.
void test_null_index_is_allowed(void) {
  JsonDocument live;
  doc(live, "{}");
  JsonDocument s;
  doc(s, "{\"wifi\":{\"networks\":[{\"ssid\":\"a\"},{\"ssid\":\"a\"}]}}");
  TEST_ASSERT_TRUE(configWifiDupNew(s.as<JsonVariantConst>(), live.as<JsonVariantConst>(), nullptr));
}

// wifi.power_save maps each name, and anything else falls back to the core default.
void test_power_save_mode(void) {
  bool known = false;
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_NONE, wifiPowerSaveMode("none", &known));
  TEST_ASSERT_TRUE(known);
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_MAX, wifiPowerSaveMode("max_modem", &known));
  TEST_ASSERT_TRUE(known);
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_MIN, wifiPowerSaveMode("min_modem", &known));
  TEST_ASSERT_TRUE(known);
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_MIN, wifiPowerSaveMode("off", &known));
  TEST_ASSERT_FALSE(known);
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_MIN, wifiPowerSaveMode(nullptr, &known));
  TEST_ASSERT_FALSE(known);
  TEST_ASSERT_EQUAL(WIFI_POWER_SAVE_NONE, wifiPowerSaveMode("none", nullptr));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_distinct_networks_pass);
  RUN_TEST(test_same_ssid_twice_is_refused);
  RUN_TEST(test_colliding_key_is_refused);
  RUN_TEST(test_duplicate_already_live_does_not_block_edits);
  RUN_TEST(test_new_duplicate_beside_a_live_one_is_refused);
  RUN_TEST(test_null_index_is_allowed);
  RUN_TEST(test_power_save_mode);
  return UNITY_END();
}
