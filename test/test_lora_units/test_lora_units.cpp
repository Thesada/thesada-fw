// Host-native unit tests for lora_units_policy.h (config MHz/kHz to RadioLib 8 Hz).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <math.h>
#include "lora_units_policy.h"
#include "meshtastic_radio.h"

void setUp(void) {}
void tearDown(void) {}

void test_longfast_us_exact_hz(void) {
  TEST_ASSERT_EQUAL_UINT32(906875000u, lora::mhzToHz(906.875f));
  const mesh::Region* us = mesh::regionFind("US");
  uint16_t slot = 0;
  float f = mesh::slotFreqMhz(*us, 250.0f, "LongFast", slot);
  TEST_ASSERT_EQUAL_UINT32(906875000u, lora::mhzToHz(f));
}

void test_config_defaults_exact_hz(void) {
  TEST_ASSERT_EQUAL_UINT32(915000000u, lora::mhzToHz(915.0f));
  TEST_ASSERT_EQUAL_UINT32(868000000u, lora::mhzToHz(868.0f));
  TEST_ASSERT_EQUAL_UINT32(433000000u, lora::mhzToHz(433.0f));
}

// Every bandwidth SX126x::setBandwidth accepts, from its kHz config form.
void test_every_sx126x_bandwidth_exact(void) {
  const float    khz[] = {7.8f, 10.4f, 15.6f, 20.8f, 31.25f, 41.7f,
                          62.5f, 125.0f, 250.0f, 500.0f};
  const uint32_t hz[]  = {7800, 10400, 15600, 20800, 31250, 41700,
                          62500, 125000, 250000, 500000};
  for (size_t i = 0; i < sizeof(hz) / sizeof(hz[0]); i++) {
    TEST_ASSERT_EQUAL_UINT32(hz[i], lora::khzToHz(khz[i]));
  }
}

void test_meshtastic_preset_bandwidths_exact(void) {
  const char* names[] = {"ShortTurbo", "ShortFast", "LongFast", "LongMod"};
  const uint32_t hz[] = {500000, 250000, 250000, 125000};
  for (size_t i = 0; i < sizeof(hz) / sizeof(hz[0]); i++) {
    const mesh::Preset* p = mesh::presetFind(names[i]);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_UINT32(hz[i], lora::khzToHz(p->bwKhz));
  }
}

void test_invalid_values_give_zero(void) {
  TEST_ASSERT_EQUAL_UINT32(0, lora::mhzToHz(0.0f));
  TEST_ASSERT_EQUAL_UINT32(0, lora::mhzToHz(-915.0f));
  TEST_ASSERT_EQUAL_UINT32(0, lora::mhzToHz(NAN));
  TEST_ASSERT_EQUAL_UINT32(0, lora::mhzToHz(INFINITY));
  TEST_ASSERT_EQUAL_UINT32(0, lora::mhzToHz(5000.0f));  // past uint32 Hz
  TEST_ASSERT_EQUAL_UINT32(0, lora::khzToHz(-125.0f));
  TEST_ASSERT_EQUAL_UINT32(4294967000u, lora::khzToHz(4294967.0f));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_longfast_us_exact_hz);
  RUN_TEST(test_config_defaults_exact_hz);
  RUN_TEST(test_every_sx126x_bandwidth_exact);
  RUN_TEST(test_meshtastic_preset_bandwidths_exact);
  RUN_TEST(test_invalid_values_give_zero);
  return UNITY_END();
}
