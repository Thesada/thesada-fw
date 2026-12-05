// Host-native unit tests for shell_mode_policy.h (headless command surface).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <ArduinoJson.h>
#include "shell_mode_policy.h"

void setUp(void) {}
void tearDown(void) {}

// --- shellModeParse -----------------------------------------------------------

void test_each_mode_name_parses(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL,        shellModeParse("full"));
  TEST_ASSERT_EQUAL(SHELL_MODE_SERIAL_ONLY, shellModeParse("serial-only"));
  TEST_ASSERT_EQUAL(SHELL_MODE_MQTT_ONLY,   shellModeParse("mqtt-only"));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF,         shellModeParse("off"));
}

// An old config has no key at all, and must behave exactly as it did before
// the mode existed - a fleet mid-upgrade must not go quiet.
void test_absent_key_is_full(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeParse(nullptr));
}

// A value that was typed but not understood is a hardening request we cannot
// honour precisely, so it closes rather than silently serving everything.
void test_unrecognised_value_closes_everything(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeParse("of"));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeParse("Full"));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeParse("serial_only"));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeParse("true"));
}

// --- transport gates ----------------------------------------------------------

void test_full_allows_both(void) {
  TEST_ASSERT_TRUE(shellModeSerialAllowed(SHELL_MODE_FULL));
  TEST_ASSERT_TRUE(shellModeMqttAllowed(SHELL_MODE_FULL));
}

void test_serial_only_drops_mqtt(void) {
  TEST_ASSERT_TRUE(shellModeSerialAllowed(SHELL_MODE_SERIAL_ONLY));
  TEST_ASSERT_FALSE(shellModeMqttAllowed(SHELL_MODE_SERIAL_ONLY));
}

void test_mqtt_only_drops_serial(void) {
  TEST_ASSERT_FALSE(shellModeSerialAllowed(SHELL_MODE_MQTT_ONLY));
  TEST_ASSERT_TRUE(shellModeMqttAllowed(SHELL_MODE_MQTT_ONLY));
}

void test_off_drops_both(void) {
  TEST_ASSERT_FALSE(shellModeSerialAllowed(SHELL_MODE_OFF));
  TEST_ASSERT_FALSE(shellModeMqttAllowed(SHELL_MODE_OFF));
}

// --- shellModeUnrecognised ----------------------------------------------------

// A typo or a blank value is worth warning about, since both close: a real
// "off" and an absent key are deliberate, and neither should nag every boot.
void test_only_a_typo_is_unrecognised(void) {
  TEST_ASSERT_TRUE(shellModeUnrecognised("of"));
  TEST_ASSERT_TRUE(shellModeUnrecognised("Full"));
  TEST_ASSERT_FALSE(shellModeUnrecognised("off"));
  TEST_ASSERT_FALSE(shellModeUnrecognised("full"));
  TEST_ASSERT_FALSE(shellModeUnrecognised(nullptr));
  TEST_ASSERT_TRUE(shellModeUnrecognised(""));
}

// --- shellModeHttpAllowed -----------------------------------------------------

// POST /api/cmd and /ws/serial reach the same Shell. A device asked to narrow
// its command surface must not keep the widest transport open.
void test_only_full_allows_the_http_surface(void) {
  TEST_ASSERT_TRUE(shellModeHttpAllowed(SHELL_MODE_FULL));
  TEST_ASSERT_FALSE(shellModeHttpAllowed(SHELL_MODE_SERIAL_ONLY));
  TEST_ASSERT_FALSE(shellModeHttpAllowed(SHELL_MODE_MQTT_ONLY));
  TEST_ASSERT_FALSE(shellModeHttpAllowed(SHELL_MODE_OFF));
}

// off means off on every transport - the acceptance criterion for headless.
void test_off_closes_every_transport(void) {
  TEST_ASSERT_FALSE(shellModeSerialAllowed(SHELL_MODE_OFF));
  TEST_ASSERT_FALSE(shellModeMqttAllowed(SHELL_MODE_OFF));
  TEST_ASSERT_FALSE(shellModeHttpAllowed(SHELL_MODE_OFF));
}

// --- shellModeResolve ---------------------------------------------------------

// No key at all is a config written before the mode existed.
void test_missing_key_resolves_full(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeResolve(false, nullptr));
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeResolve(false, "off"));
}

// "mode": true / 0 / {} reaches the config layer as a non-string. Treating
// that as absent would serve the whole surface to someone asking to close it.
void test_present_non_string_resolves_off(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeResolve(true, nullptr));
}

// An empty string or a JSON null is a present key we cannot read, so it
// closes like any other unreadable value. A blank UI field must not open
// the HTTP cmd, file and terminal routes.
void test_present_empty_or_null_resolves_off(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeResolve(true, ""));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeResolve(true, nullptr));
  TEST_ASSERT_TRUE(shellModeUnrecognised(""));
}

// shell.ready logs the mode applied, not the raw value ("" logged as mode=).
void test_mode_names_round_trip(void) {
  const char* names[] = {"full", "serial-only", "mqtt-only", "off"};
  for (const char* n : names) TEST_ASSERT_EQUAL_STRING(n, shellModeName(shellModeParse(n)));
  TEST_ASSERT_EQUAL_STRING("off", shellModeName(shellModeResolve(true, "")));
}

void test_present_string_parses_normally(void) {
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL,        shellModeResolve(true, "full"));
  TEST_ASSERT_EQUAL(SHELL_MODE_SERIAL_ONLY, shellModeResolve(true, "serial-only"));
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF,         shellModeResolve(true, "nonsense"));
}

// --- shellModeHttpSurfaceAllowed (#15) ---------------------------------------

// POST and DELETE /api/file are fs.write / fs.rm over HTTP, so a narrowed mode
// closes them with the command surface.
void test_narrowed_modes_close_http_file_writes(void) {
  const ShellMode narrowed[] = {SHELL_MODE_SERIAL_ONLY, SHELL_MODE_MQTT_ONLY, SHELL_MODE_OFF};
  for (ShellMode m : narrowed) {
    TEST_ASSERT_FALSE(shellModeHttpSurfaceAllowed(m, HTTP_SURFACE_FILE_WRITE));
    TEST_ASSERT_FALSE(shellModeHttpSurfaceAllowed(m, HTTP_SURFACE_CMD));
    TEST_ASSERT_FALSE(shellModeHttpSurfaceAllowed(m, HTTP_SURFACE_TERMINAL));
  }
}

// Config push and OTA are how a narrowed device is changed back.
void test_config_push_and_ota_stay_open_in_every_mode(void) {
  const ShellMode all[] = {SHELL_MODE_FULL, SHELL_MODE_SERIAL_ONLY, SHELL_MODE_MQTT_ONLY, SHELL_MODE_OFF};
  for (ShellMode m : all) {
    TEST_ASSERT_TRUE(shellModeHttpSurfaceAllowed(m, HTTP_SURFACE_CONFIG_PUSH));
    TEST_ASSERT_TRUE(shellModeHttpSurfaceAllowed(m, HTTP_SURFACE_OTA));
  }
}

void test_full_opens_every_http_surface(void) {
  TEST_ASSERT_TRUE(shellModeHttpSurfaceAllowed(SHELL_MODE_FULL, HTTP_SURFACE_FILE_WRITE));
  TEST_ASSERT_TRUE(shellModeHttpSurfaceAllowed(SHELL_MODE_FULL, HTTP_SURFACE_CMD));
  TEST_ASSERT_TRUE(shellModeHttpSurfaceAllowed(SHELL_MODE_FULL, HTTP_SURFACE_TERMINAL));
}

// --- shellModeOf: read from the live doc each time ---------------------------

// Absent key or section is full, a present non-string closes, names parse.
void test_mode_of_reads_the_doc(void) {
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":{}}");
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":{\"mode\":null}}");
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":{\"mode\":3}}");
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":{\"mode\":\"serial-only\"}}");
  TEST_ASSERT_EQUAL(SHELL_MODE_SERIAL_ONLY, shellModeOf(doc.as<JsonVariantConst>()));
}

// A "shell" that is set but not an object closes, an explicit null is absent.
void test_mode_of_non_object_section_closes(void) {
  JsonDocument doc;
  deserializeJson(doc, "{\"shell\":\"full\"}");
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":true}");
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":[\"full\"]}");
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
  deserializeJson(doc, "{\"shell\":null}");
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeOf(doc.as<JsonVariantConst>()));
}

// A config.set shell.mode off plus reload is read on the next resolve, not latched.
void test_mode_of_follows_a_changed_doc(void) {
  JsonDocument doc;
  deserializeJson(doc, "{\"shell\":{\"mode\":\"full\"}}");
  TEST_ASSERT_EQUAL(SHELL_MODE_FULL, shellModeOf(doc.as<JsonVariantConst>()));
  doc["shell"]["mode"] = "off";
  TEST_ASSERT_EQUAL(SHELL_MODE_OFF, shellModeOf(doc.as<JsonVariantConst>()));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_each_mode_name_parses);
  RUN_TEST(test_absent_key_is_full);
  RUN_TEST(test_unrecognised_value_closes_everything);
  RUN_TEST(test_full_allows_both);
  RUN_TEST(test_serial_only_drops_mqtt);
  RUN_TEST(test_mqtt_only_drops_serial);
  RUN_TEST(test_off_drops_both);
  RUN_TEST(test_only_a_typo_is_unrecognised);
  RUN_TEST(test_only_full_allows_the_http_surface);
  RUN_TEST(test_off_closes_every_transport);
  RUN_TEST(test_missing_key_resolves_full);
  RUN_TEST(test_present_non_string_resolves_off);
  RUN_TEST(test_present_string_parses_normally);
  RUN_TEST(test_narrowed_modes_close_http_file_writes);
  RUN_TEST(test_config_push_and_ota_stay_open_in_every_mode);
  RUN_TEST(test_full_opens_every_http_surface);
  RUN_TEST(test_present_empty_or_null_resolves_off);
  RUN_TEST(test_mode_names_round_trip);
  RUN_TEST(test_mode_of_reads_the_doc);
  RUN_TEST(test_mode_of_follows_a_changed_doc);
  RUN_TEST(test_mode_of_non_object_section_closes);
  return UNITY_END();
}
