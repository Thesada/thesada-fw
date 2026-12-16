#include <unity.h>
#include <tls_alloc_policy.h>
#include <string.h>
#include <config_mask_policy.h>

void setUp(void) {}
void tearDown(void) {}

// PSRAM only when the config wants it and the chip has it.
void test_alloc_mode(void) {
  const char* r = nullptr;
  TEST_ASSERT_EQUAL(TLS_ALLOC_PSRAM, tlsAllocMode(true, true, &r));
  TEST_ASSERT_EQUAL_STRING("config", r);
  TEST_ASSERT_EQUAL(TLS_ALLOC_INTERNAL, tlsAllocMode(false, true, &r));
  TEST_ASSERT_EQUAL_STRING("config_off", r);
  TEST_ASSERT_EQUAL(TLS_ALLOC_INTERNAL, tlsAllocMode(true, false, &r));
  TEST_ASSERT_EQUAL_STRING("no_psram", r);
  TEST_ASSERT_EQUAL(TLS_ALLOC_INTERNAL, tlsAllocMode(false, false, nullptr));
}

// Only allocator-class codes at setup or handshake count. A slow link or a bad cert never does.
void test_heal_counts(void) {
  TEST_ASSERT_TRUE(tlsHealCounts(TLS_STAGE_HANDSHAKE, -0x7F00));
  TEST_ASSERT_TRUE(tlsHealCounts(TLS_STAGE_SETUP, -0x0010));
  TEST_ASSERT_TRUE(tlsHealCounts(TLS_STAGE_HANDSHAKE, -0x7180));
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_HANDSHAKE, -0x6800));  // timeout
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_HANDSHAKE, -0x2700));  // verify failed
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_HANDSHAKE, -0x0050));  // reset
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_DIAL, -0x7F00));
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_OK, 0));
}

// Three failures in one boot restart once. A failure on the next boot turns PSRAM off.
void test_heal_two_boots(void) {
  TlsHealState s = {};
  TEST_ASSERT_EQUAL(TLS_HEAL_NONE, tlsHealOnFailure(s, true));
  TEST_ASSERT_EQUAL(TLS_HEAL_NONE, tlsHealOnFailure(s, false));
  TEST_ASSERT_EQUAL(TLS_HEAL_RESTART, tlsHealOnFailure(s, false));
  TEST_ASSERT_EQUAL(1, s.boots);
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealOnFailure(s, true));
  TEST_ASSERT_EQUAL(2, s.boots);
}

// Failures spread over boots trip on the third one.
void test_heal_spread(void) {
  TlsHealState s = {};
  TEST_ASSERT_EQUAL(TLS_HEAL_NONE, tlsHealOnFailure(s, true));
  TEST_ASSERT_EQUAL(TLS_HEAL_NONE, tlsHealOnFailure(s, true));
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealOnFailure(s, true));
  TlsHealState full = {255, 255};
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealOnFailure(full, true));
  TEST_ASSERT_EQUAL(255, full.fails);
}

// A PEM parse that ran out of heap is an allocator fault. A malformed PEM is not.
void test_pem_alloc_counts(void) {
  TEST_ASSERT_TRUE(tlsHealCounts(TLS_STAGE_SETUP, -0x1180));   // PEM_ALLOC_FAILED
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_SETUP, -0x1080));  // PEM_NO_HEADER_FOOTER_PRESENT
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_SETUP, -0x1100));  // PEM_INVALID_DATA
  TEST_ASSERT_FALSE(tlsHealCounts(TLS_STAGE_SETUP, -0x1200));  // PEM_INVALID_ENC_IV
}

// A good handshake opens a new window, so the next failure this boot counts a boot again.
void test_heal_ok_reopens_the_boot(void) {
  TlsHealState s = {};
  bool counted = false;
  tlsHealOnFailure(s, !counted);
  counted = true;
  TEST_ASSERT_TRUE(tlsHealOnOk(s, counted));
  TEST_ASSERT_EQUAL(0, s.fails);
  TEST_ASSERT_EQUAL(0, s.boots);
  TEST_ASSERT_FALSE(counted);
  tlsHealOnFailure(s, !counted);
  TEST_ASSERT_EQUAL(1, s.boots);
  // Nothing counted: nothing to store.
  TlsHealState clean = {};
  bool c2 = true;
  TEST_ASSERT_FALSE(tlsHealOnOk(clean, c2));
  TEST_ASSERT_FALSE(c2);
}

// A restart needs both counters stored. Otherwise, or on a pending image, PSRAM goes off at runtime.
void test_heal_restart_needs_saved_counters(void) {
  const char* why = nullptr;
  TEST_ASSERT_EQUAL(TLS_HEAL_RESTART, tlsHealResolve(TLS_HEAL_RESTART, false, true, &why));
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealResolve(TLS_HEAL_RESTART, false, false, &why));
  TEST_ASSERT_EQUAL_STRING("unsaved", why);
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealResolve(TLS_HEAL_RESTART, true, true, &why));
  TEST_ASSERT_EQUAL_STRING("pending", why);
  TEST_ASSERT_EQUAL(TLS_HEAL_PSRAM_OFF, tlsHealResolve(TLS_HEAL_PSRAM_OFF, false, true, &why));
  TEST_ASSERT_EQUAL_STRING("boots", why);
  TEST_ASSERT_EQUAL(TLS_HEAL_NONE, tlsHealResolve(TLS_HEAL_NONE, false, false, &why));
  // Only a restart off a pending image needs the counters stored first.
  TEST_ASSERT_TRUE(tlsHealSaveFirst(TLS_HEAL_NONE, false));
  TEST_ASSERT_TRUE(tlsHealSaveFirst(TLS_HEAL_RESTART, false));
  TEST_ASSERT_FALSE(tlsHealSaveFirst(TLS_HEAL_RESTART, true));
  TEST_ASSERT_FALSE(tlsHealSaveFirst(TLS_HEAL_PSRAM_OFF, false));
}

// The counters clear only once tls.psram=false is stored, so a failed write trips again next boot.
void test_heal_off_clears_after_config_saved(void) {
  TlsHealState s = {3, 2};
  bool counted = true;
  TEST_ASSERT_FALSE(tlsHealAfterOff(s, counted, false));
  TEST_ASSERT_EQUAL(3, s.fails);
  TEST_ASSERT_EQUAL(2, s.boots);
  TEST_ASSERT_TRUE(counted);
  TEST_ASSERT_TRUE(tlsHealAfterOff(s, counted, true));
  TEST_ASSERT_EQUAL(0, s.fails);
  TEST_ASSERT_EQUAL(0, s.boots);
  TEST_ASSERT_FALSE(counted);
}

// tls.psram: absent or not a bool reads as on, a bool is taken as is.
void test_psram_want_bounds(void) {
  bool bad = true;
  TEST_ASSERT_TRUE(tlsPsramWant(false, false, false, &bad));
  TEST_ASSERT_FALSE(bad);
  TEST_ASSERT_FALSE(tlsPsramWant(true, true, false, &bad));
  TEST_ASSERT_FALSE(bad);
  TEST_ASSERT_TRUE(tlsPsramWant(true, true, true, &bad));
  TEST_ASSERT_FALSE(bad);
  TEST_ASSERT_TRUE(tlsPsramWant(true, false, false, &bad));
  TEST_ASSERT_TRUE(bad);
  TEST_ASSERT_TRUE(tlsPsramWant(true, false, false, nullptr));
}

// tls.psram is not a secret, so config.get and the dashboard show it unmasked.
void test_psram_not_masked(void) {
  TEST_ASSERT_FALSE(configPathIsSecret("tls.psram"));
  TEST_ASSERT_FALSE(configKeyIsSecret("psram"));
}

// A clear whose store failed is stored again by the next good handshake.
void test_heal_ok_retries_unsaved_clear(void) {
  TlsHealState s = {2, 1};
  bool counted = true;
  TEST_ASSERT_TRUE(tlsHealOnOk(s, counted, false));
  TEST_ASSERT_EQUAL_UINT8(0, s.fails);
  TEST_ASSERT_EQUAL_UINT8(0, s.boots);
  TEST_ASSERT_FALSE(counted);
  TEST_ASSERT_TRUE(tlsHealOnOk(s, counted, true));
  TEST_ASSERT_FALSE(tlsHealOnOk(s, counted, false));
}

// tls.psram=false lands whatever "tls" held, so the next boot reads it as off.
void test_psram_store_off_any_tls(void) {
  const char* docs[] = {"{}", "{\"tls\":true}", "{\"tls\":\"x\"}", "{\"tls\":{\"psram\":true,\"k\":1}}"};
  for (const char* in : docs) {
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, in));
    TEST_ASSERT_TRUE(tlsPsramStoreOff(doc.as<JsonObject>()));
    JsonVariantConst want = doc["tls"]["psram"];
    bool bad = true;
    TEST_ASSERT_FALSE_MESSAGE(tlsPsramWant(!want.isNull(), want.is<bool>(), want | true, &bad), in);
    TEST_ASSERT_FALSE(bad);
  }
  JsonDocument doc;
  deserializeJson(doc, "{\"tls\":{\"k\":1}}");
  tlsPsramStoreOff(doc.as<JsonObject>());
  TEST_ASSERT_EQUAL(1, doc["tls"]["k"].as<int>());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_alloc_mode);
  RUN_TEST(test_heal_ok_retries_unsaved_clear);
  RUN_TEST(test_psram_store_off_any_tls);
  RUN_TEST(test_heal_counts);
  RUN_TEST(test_heal_two_boots);
  RUN_TEST(test_heal_spread);
  RUN_TEST(test_pem_alloc_counts);
  RUN_TEST(test_heal_ok_reopens_the_boot);
  RUN_TEST(test_heal_restart_needs_saved_counters);
  RUN_TEST(test_heal_off_clears_after_config_saved);
  RUN_TEST(test_psram_want_bounds);
  RUN_TEST(test_psram_not_masked);
  return UNITY_END();
}
