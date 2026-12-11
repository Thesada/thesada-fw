// Host-native unit tests for module_gate_policy.h (module config gate).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <ArduinoJson.h>
#include "module_gate_policy.h"

void setUp(void) {}
void tearDown(void) {}

// Fills d from json, so no JsonDocument is returned by value.
static void doc(JsonDocument& d, const char* json) { deserializeJson(d, json); }

// An absent key takes the tier default, an explicit key wins either way.
void test_gate_defaults_by_tier(void) {
  JsonDocument d;
  doc(d, "{\"a\":{},\"on\":{\"enabled\":true},\"off\":{\"enabled\":false}}");
  TEST_ASSERT_FALSE(moduleGateOn(d["a"], false));
  TEST_ASSERT_TRUE(moduleGateOn(d["a"], true));
  TEST_ASSERT_FALSE(moduleGateOn(d["missing"], false));
  TEST_ASSERT_TRUE(moduleGateOn(d["missing"], true));
  TEST_ASSERT_TRUE(moduleGateOn(d["on"], false));
  TEST_ASSERT_FALSE(moduleGateOn(d["off"], true));
}

// BatteryModule is optional: no battery key means no battery entities.
void test_battery_discovery_off_without_key(void) {
  JsonDocument d;
  doc(d, "{}");
  TEST_ASSERT_FALSE(haBatteryDiscoveryOn(d.as<JsonVariantConst>()));
  doc(d, "{\"battery\":{}}");
  TEST_ASSERT_FALSE(haBatteryDiscoveryOn(d.as<JsonVariantConst>()));
}

// Negative control: an explicit gate decides, as the registry does.
void test_battery_discovery_follows_explicit_gate(void) {
  JsonDocument d;
  doc(d, "{\"battery\":{\"enabled\":true}}");
  TEST_ASSERT_TRUE(haBatteryDiscoveryOn(d.as<JsonVariantConst>()));
  doc(d, "{\"battery\":{\"enabled\":false}}");
  TEST_ASSERT_FALSE(haBatteryDiscoveryOn(d.as<JsonVariantConst>()));
  // The callers hand a JsonObject and a member of one, as the firmware does.
  JsonObject root = d.as<JsonObject>();
  root["battery"]["enabled"] = true;
  TEST_ASSERT_TRUE(haBatteryDiscoveryOn(root));
  TEST_ASSERT_TRUE(moduleGateOn(root["battery"], false));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gate_defaults_by_tier);
  RUN_TEST(test_battery_discovery_off_without_key);
  RUN_TEST(test_battery_discovery_follows_explicit_gate);
  return UNITY_END();
}
