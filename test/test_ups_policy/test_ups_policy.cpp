// Host-native unit tests for ups_policy.h (UPS mode decisions).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "ups_policy.h"
#include "ota_health_policy.h"
#include "sleep_policy.h"

void setUp(void) {}
void tearDown(void) {}

static constexpr UpsConfig ON = upsConfig(true, UPS_PCT_DEFAULT, UPS_SLEEP_S_DEFAULT);

// Feed n identical reads, return the last event.
static UpsEvent feed(const UpsConfig& c, UpsState& s, bool vbus, int pct, int n) {
  UpsEvent ev = UPS_EV_NONE;
  for (int i = 0; i < n; i++) ev = upsStep(c, s, vbus, pct);
  return ev;
}

void test_config_defaults_and_bounds(void) {
  TEST_ASSERT_EQUAL_INT(50, ON.pct);
  TEST_ASSERT_EQUAL_UINT32(900, ON.sleepS);
  TEST_ASSERT_EQUAL_INT(0, upsConfig(true, -5, 900).pct);
  TEST_ASSERT_EQUAL_INT(100, upsConfig(true, 250, 900).pct);
  TEST_ASSERT_EQUAL_UINT32(UPS_SLEEP_S_MIN, upsConfig(true, 50, 0).sleepS);
  TEST_ASSERT_EQUAL_UINT32(UPS_SLEEP_S_MIN, upsConfig(true, 50, -1).sleepS);
  TEST_ASSERT_EQUAL_UINT32(UPS_SLEEP_S_MAX, upsConfig(true, 50, 5000000000LL).sleepS);
  TEST_ASSERT_EQUAL_UINT32(1800, upsConfig(true, 50, 1800).sleepS);
}

void test_disabled_never_leaves_mains(void) {
  UpsConfig off = upsConfig(false, 50, 900);
  UpsState s = {UPS_LOW, 2};
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(off, s, false, 5, 10));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
  TEST_ASSERT_EQUAL_UINT8(0, s.disagree);
}

void test_vbus_loss_debounced_then_one_event(void) {
  UpsState s = {UPS_MAINS, 0};
  for (int i = 0; i < UPS_DEBOUNCE - 1; i++) {
    TEST_ASSERT_EQUAL(UPS_EV_NONE, upsStep(ON, s, false, 90));
  }
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
  TEST_ASSERT_EQUAL(UPS_EV_ON_BATTERY, upsStep(ON, s, false, 90));
  TEST_ASSERT_EQUAL(UPS_BATTERY, s.power);
  // Staying on battery above pct raises nothing more.
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, false, 80, 20));
  TEST_ASSERT_EQUAL(UPS_BATTERY, s.power);
}

void test_glitch_resets_debounce(void) {
  UpsState s = {UPS_MAINS, 0};
  feed(ON, s, false, 90, UPS_DEBOUNCE - 1);
  TEST_ASSERT_EQUAL(UPS_EV_NONE, upsStep(ON, s, true, 90));
  TEST_ASSERT_EQUAL_UINT8(0, s.disagree);
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, false, 90, UPS_DEBOUNCE - 1));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
}

void test_below_pct_goes_low_and_latches(void) {
  UpsState s = {UPS_BATTERY, 0};
  TEST_ASSERT_EQUAL(UPS_EV_NONE, upsStep(ON, s, false, 50));  // at pct is not below
  TEST_ASSERT_EQUAL(UPS_EV_LOW, upsStep(ON, s, false, 49));
  TEST_ASSERT_EQUAL(UPS_LOW, s.power);
  // A gauge that bounces back above pct does not leave low.
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, false, 60, 10));
  TEST_ASSERT_EQUAL(UPS_LOW, s.power);
}

void test_unknown_pct_never_goes_low(void) {
  UpsState s = {UPS_BATTERY, 0};
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, false, -1, 10));
  TEST_ASSERT_EQUAL(UPS_BATTERY, s.power);
}

void test_low_on_mains_is_not_possible(void) {
  UpsState s = {UPS_MAINS, 0};
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, true, 3, 10));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
}

void test_restore_from_battery_and_low(void) {
  UpsState s = {UPS_LOW, 0};
  TEST_ASSERT_EQUAL(UPS_EV_NONE, feed(ON, s, true, 20, UPS_DEBOUNCE - 1));
  TEST_ASSERT_EQUAL(UPS_LOW, s.power);
  TEST_ASSERT_EQUAL(UPS_EV_RESTORED, upsStep(ON, s, true, 20));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);

  s = {UPS_BATTERY, 0};
  TEST_ASSERT_EQUAL(UPS_EV_RESTORED, feed(ON, s, true, 70, UPS_DEBOUNCE));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
}

// The 2026-11-08 case: drained on battery, then VBUS back after a power-off.
// The persisted state comes back as battery, so the boot raises restored.
void test_cold_boot_after_drain_raises_restored(void) {
  UpsState s = {upsPowerFromByte(UPS_LOW), 0};
  TEST_ASSERT_EQUAL(UPS_EV_RESTORED, feed(ON, s, true, 4, UPS_DEBOUNCE));
}

void test_full_outage_sequence(void) {
  UpsState s = {UPS_MAINS, 0};
  int onBat = 0, low = 0, restored = 0;
  for (int pct = 90; pct >= 30; pct--) {
    switch (upsStep(ON, s, false, pct)) {
      case UPS_EV_ON_BATTERY: onBat++; break;
      case UPS_EV_LOW:        low++; break;
      case UPS_EV_RESTORED:   restored++; break;
      default: break;
    }
  }
  for (int i = 0; i < 10; i++) if (upsStep(ON, s, true, 30) == UPS_EV_RESTORED) restored++;
  TEST_ASSERT_EQUAL_INT(1, onBat);
  TEST_ASSERT_EQUAL_INT(1, low);
  TEST_ASSERT_EQUAL_INT(1, restored);
}

void test_power_byte_round_trip(void) {
  TEST_ASSERT_EQUAL(UPS_MAINS, upsPowerFromByte(0));
  TEST_ASSERT_EQUAL(UPS_BATTERY, upsPowerFromByte(1));
  TEST_ASSERT_EQUAL(UPS_LOW, upsPowerFromByte(2));
  TEST_ASSERT_EQUAL(UPS_MAINS, upsPowerFromByte(0xFF));  // erased NVS
  TEST_ASSERT_EQUAL_STRING("mains", upsPowerName(UPS_MAINS));
  TEST_ASSERT_EQUAL_STRING("battery", upsPowerName(UPS_BATTERY));
  TEST_ASSERT_EQUAL_STRING("low", upsPowerName(UPS_LOW));
}

void test_cycle_waits_for_link_then_reads(void) {
  TEST_ASSERT_EQUAL(UPS_CYC_WAIT, upsCycle(0, false, false, 0));
  TEST_ASSERT_EQUAL(UPS_CYC_WAIT, upsCycle(UPS_WAKE_MAX_MS - 1, false, false, 0));
  TEST_ASSERT_EQUAL(UPS_CYC_READ, upsCycle(5000, true, false, 0));
  TEST_ASSERT_EQUAL(UPS_CYC_READ, upsCycle(UPS_WAKE_MAX_MS, false, false, 0));
}

void test_cycle_settles_then_sleeps(void) {
  TEST_ASSERT_EQUAL(UPS_CYC_WAIT, upsCycle(9000, true, true, 0));
  TEST_ASSERT_EQUAL(UPS_CYC_WAIT, upsCycle(9000, true, true, UPS_SETTLE_MS - 1));
  TEST_ASSERT_EQUAL(UPS_CYC_SLEEP, upsCycle(9000, true, true, UPS_SETTLE_MS));
  TEST_ASSERT_EQUAL(UPS_CYC_SLEEP, upsCycle(UPS_WAKE_MAX_MS + UPS_SETTLE_MS, false, true, UPS_SETTLE_MS));
}

// A pending OTA image holds sleepNow: the cycle must keep asking until it lets go.
void test_cycle_retries_a_held_sleep(void) {
  const uint32_t hold = OTA_HEALTH_MIN_MS + SLEEP_OTA_GRACE_MS;
  uint32_t slept = 0;
  for (uint32_t up = 0; up <= hold + 60000; up += 1000) {
    UpsCycleAction a = upsCycle(up, true, up >= 5000, up >= 5000 ? up - 5000 : 0);
    if (a == UPS_CYC_SLEEP && !sleepHeldForOta(true, up, OTA_HEALTH_MIN_MS)) {
      slept = up;
      break;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(hold, slept);
}

void test_reserve_constants_in_register_range(void) {
  TEST_ASSERT_TRUE(PMU_SHUTDOWN_PCT <= 15);
  TEST_ASSERT_TRUE(PMU_VOFF_MV >= 2600 && PMU_VOFF_MV <= 3300);
  TEST_ASSERT_EQUAL_UINT16(0, PMU_VOFF_MV % 100);
  TEST_ASSERT_TRUE(PMU_SHUTDOWN_PCT < UPS_PCT_DEFAULT);
}

void test_alert_severity_per_event(void) {
  TEST_ASSERT_EQUAL_STRING("crit", upsAlertSeverity(UPS_EV_ON_BATTERY));
  TEST_ASSERT_EQUAL_STRING("warn", upsAlertSeverity(UPS_EV_RESTORED));
  TEST_ASSERT_NULL(upsAlertSeverity(UPS_EV_LOW));
  TEST_ASSERT_NULL(upsAlertSeverity(UPS_EV_NONE));
}

// AXP2101 gauge reserve: REG 0x48 bit 6 only flags it, the host powers off.
void test_reserve_irq_on_battery_alerts_then_shuts_down(void) {
  PmuReserve r = {};
  TEST_ASSERT_EQUAL(PMU_RES_ALERT, pmuReserveStep(r, true, false, true, 1000));
  TEST_ASSERT_TRUE(r.pending);
  // One alert per reserve: the latched bit keeps reading true.
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, true, 2000));
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, true, 1000 + PMU_RESERVE_SETTLE_MS - 1));
  TEST_ASSERT_EQUAL(PMU_RES_SHUTDOWN, pmuReserveStep(r, true, false, true, 1000 + PMU_RESERVE_SETTLE_MS));
}

void test_reserve_irq_on_vbus_never_shuts_down(void) {
  PmuReserve r = {};
  for (uint32_t t = 0; t <= 2 * PMU_RESERVE_MAX_MS; t += 1000) {
    PmuReserveAction a = pmuReserveStep(r, true, true, true, t);
    TEST_ASSERT_EQUAL(PMU_RES_CLEAR, a);
  }
  TEST_ASSERT_FALSE(r.pending);
}

void test_reserve_no_irq_does_nothing(void) {
  PmuReserve r = {};
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, false, false, true, 0));
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, false, true, true, PMU_RESERVE_MAX_MS));
  TEST_ASSERT_FALSE(r.pending);
}

void test_reserve_vbus_back_cancels_the_flush(void) {
  PmuReserve r = {};
  TEST_ASSERT_EQUAL(PMU_RES_ALERT, pmuReserveStep(r, true, false, true, 0));
  TEST_ASSERT_EQUAL(PMU_RES_CLEAR, pmuReserveStep(r, true, true, true, 1000));
  TEST_ASSERT_FALSE(r.pending);
  TEST_ASSERT_EQUAL(PMU_RES_CLEAR, pmuReserveStep(r, true, true, true, PMU_RESERVE_MAX_MS + 1000));
}

void test_reserve_waits_for_a_link_then_gives_up(void) {
  PmuReserve r = {};
  TEST_ASSERT_EQUAL(PMU_RES_ALERT, pmuReserveStep(r, true, false, false, 0));
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, false, PMU_RESERVE_SETTLE_MS * 2));
  // Link comes up late: the settle counts from there.
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, true, 30000));
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, false, 30000 + PMU_RESERVE_SETTLE_MS - 1));
  TEST_ASSERT_EQUAL(PMU_RES_SHUTDOWN, pmuReserveStep(r, true, false, false, 30000 + PMU_RESERVE_SETTLE_MS));

  r = {};
  pmuReserveStep(r, true, false, false, 5000);
  TEST_ASSERT_EQUAL(PMU_RES_NONE, pmuReserveStep(r, true, false, false, 5000 + PMU_RESERVE_MAX_MS - 1));
  TEST_ASSERT_EQUAL(PMU_RES_SHUTDOWN, pmuReserveStep(r, true, false, false, 5000 + PMU_RESERVE_MAX_MS));
}

void test_reserve_timing_bounds(void) {
  TEST_ASSERT_TRUE(PMU_RESERVE_SETTLE_MS < PMU_RESERVE_MAX_MS);
  TEST_ASSERT_TRUE(PMU_RESERVE_MAX_MS <= UPS_WAKE_MAX_MS);
}

void test_pmu_source_names(void) {
  char b[96];
  TEST_ASSERT_EQUAL_STRING("none", pmuSrcNames(0x00, PMU_ON_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("vbus_insert", pmuSrcNames(0x04, PMU_ON_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("pwron_key+vbus_insert", pmuSrcNames(0x05, PMU_ON_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("software", pmuSrcNames(0x02, PMU_OFF_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("vsys_uv", pmuSrcNames(0x08, PMU_OFF_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("bit6+bit7", pmuSrcNames(0xC0, PMU_ON_SRC_NAMES, b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING(
      "pwron_long+software+en_low+vsys_uv+vbus_ov+dcdc_uv+dcdc_ov+die_ot",
      pmuSrcNames(0xFF, PMU_OFF_SRC_NAMES, b, sizeof(b)));
  // A short buffer is cut, never overrun.
  char s[8];
  TEST_ASSERT_EQUAL_STRING("pwron_", pmuSrcNames(0x05, PMU_ON_SRC_NAMES, s, sizeof(s) - 1));
  TEST_ASSERT_EQUAL_STRING("", pmuSrcNames(0x05, PMU_ON_SRC_NAMES, s, 1));
  TEST_ASSERT_NULL(pmuSrcNames(0x05, PMU_ON_SRC_NAMES, nullptr, 0));
}

// A reserve power-off inside the VBUS debounce still saves battery, so the
// next boot with VBUS raises power_restored.
void test_reserve_on_mains_state_saves_battery(void) {
  UpsState s = {UPS_MAINS, 2};
  TEST_ASSERT_TRUE(upsReserveOnBattery(ON, s));
  TEST_ASSERT_EQUAL(UPS_BATTERY, s.power);
  TEST_ASSERT_EQUAL_UINT8(0, s.disagree);
  TEST_ASSERT_EQUAL(UPS_EV_RESTORED, feed(ON, s, true, 50, UPS_DEBOUNCE));
}

// Disabled, battery and low are left alone and need no save.
void test_reserve_persist_leaves_other_states(void) {
  UpsState s = {UPS_MAINS, 0};
  TEST_ASSERT_FALSE(upsReserveOnBattery(upsConfig(false, 50, 900), s));
  TEST_ASSERT_EQUAL(UPS_MAINS, s.power);
  s = {UPS_BATTERY, 1};
  TEST_ASSERT_FALSE(upsReserveOnBattery(ON, s));
  TEST_ASSERT_EQUAL(UPS_BATTERY, s.power);
  TEST_ASSERT_EQUAL_UINT8(1, s.disagree);
  s = {UPS_LOW, 0};
  TEST_ASSERT_FALSE(upsReserveOnBattery(ON, s));
  TEST_ASSERT_EQUAL(UPS_LOW, s.power);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reserve_on_mains_state_saves_battery);
  RUN_TEST(test_reserve_persist_leaves_other_states);
  RUN_TEST(test_config_defaults_and_bounds);
  RUN_TEST(test_disabled_never_leaves_mains);
  RUN_TEST(test_vbus_loss_debounced_then_one_event);
  RUN_TEST(test_glitch_resets_debounce);
  RUN_TEST(test_below_pct_goes_low_and_latches);
  RUN_TEST(test_unknown_pct_never_goes_low);
  RUN_TEST(test_low_on_mains_is_not_possible);
  RUN_TEST(test_restore_from_battery_and_low);
  RUN_TEST(test_cold_boot_after_drain_raises_restored);
  RUN_TEST(test_full_outage_sequence);
  RUN_TEST(test_power_byte_round_trip);
  RUN_TEST(test_cycle_waits_for_link_then_reads);
  RUN_TEST(test_cycle_settles_then_sleeps);
  RUN_TEST(test_cycle_retries_a_held_sleep);
  RUN_TEST(test_reserve_constants_in_register_range);
  RUN_TEST(test_alert_severity_per_event);
  RUN_TEST(test_reserve_irq_on_battery_alerts_then_shuts_down);
  RUN_TEST(test_reserve_irq_on_vbus_never_shuts_down);
  RUN_TEST(test_reserve_no_irq_does_nothing);
  RUN_TEST(test_reserve_vbus_back_cancels_the_flush);
  RUN_TEST(test_reserve_waits_for_a_link_then_gives_up);
  RUN_TEST(test_reserve_timing_bounds);
  RUN_TEST(test_pmu_source_names);
  return UNITY_END();
}
