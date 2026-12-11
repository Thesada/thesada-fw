// Host-native unit tests for cell_recover_policy.h (modem socket-failure
// recovery step).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "cell_recover_policy.h"

void setUp(void) {}
void tearDown(void) {}

// --- step per streak ------------------------------------------------------------

// Three failures in a row recycle the bearer once, six power-cycle the modem.
void test_streak_earns_recycle_at_three_and_reset_at_six(void) {
  const uint8_t want[] = {CELL_RECOVER_NONE, CELL_RECOVER_NONE, CELL_RECOVER_NONE,
                          CELL_RECOVER_RECYCLE, CELL_RECOVER_NONE, CELL_RECOVER_NONE,
                          CELL_RECOVER_RESET};
  for (size_t s = 0; s < sizeof(want); ++s) {
    TEST_ASSERT_EQUAL_UINT8(want[s], cellRecoverStep((uint8_t)s));
  }
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RESET, cellRecoverStep(255));
}

// --- queued steps -----------------------------------------------------------------

void test_pick_runs_a_reset_over_a_recycle(void) {
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, cellRecoverPick(CELL_RECOVER_NONE));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RECYCLE, cellRecoverPick(CELL_RECOVER_RECYCLE));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RESET, cellRecoverPick(CELL_RECOVER_RESET));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RESET,
                          cellRecoverPick(CELL_RECOVER_RECYCLE | CELL_RECOVER_RESET));
}

// A queued step retries a few seconds after a busy bus, not a period later.
void test_probe_due_skips_the_period_for_a_queued_step(void) {
  TEST_ASSERT_TRUE(cellProbeDue(0, 5, 60000, false));
  TEST_ASSERT_TRUE(cellProbeDue(0, 5, 60000, true));
  TEST_ASSERT_FALSE(cellProbeDue(1000, 2000, 60000, false));
  TEST_ASSERT_FALSE(cellProbeDue(1000, 1000 + CELL_QUEUED_RETRY_MS - 1, 60000, true));
  TEST_ASSERT_TRUE(cellProbeDue(1000, 1000 + CELL_QUEUED_RETRY_MS, 60000, true));
  TEST_ASSERT_TRUE(cellProbeDue(1000, 61000, 60000, false));
  TEST_ASSERT_FALSE(cellProbeDue(0xFFFFFF00u, 0x100u, 60000, false));
  TEST_ASSERT_TRUE(cellProbeDue(0xFFFFFF00u, 60000u, 60000, false));
}

// --- per slot ----------------------------------------------------------------------

// fw #73: an HTTPS success on slot 1 cleared the open streak of a failing MQTT slot 0.
void test_success_on_one_slot_keeps_the_other_streak(void) {
  CellFailStreaks<2> s;
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, s.fail(0));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, s.fail(0));
  s.ok(1);
  TEST_ASSERT_EQUAL_UINT8(2, s.streak(0));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RECYCLE, s.fail(0));
  TEST_ASSERT_EQUAL_UINT8(0, s.streak(1));
}

void test_success_clears_its_own_slot(void) {
  CellFailStreaks<2> s;
  s.fail(1);
  s.fail(1);
  s.ok(1);
  TEST_ASSERT_EQUAL_UINT8(0, s.streak(1));
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, s.fail(1));
}

// The power cycle a slot earns resets the modem under every slot.
void test_reset_clears_every_slot(void) {
  CellFailStreaks<2> s;
  s.fail(1);
  for (int i = 0; i < 5; i++) s.fail(0);
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_RESET, s.fail(0));
  TEST_ASSERT_EQUAL_UINT8(0, s.streak(0));
  TEST_ASSERT_EQUAL_UINT8(0, s.streak(1));
}

void test_out_of_range_slot_is_ignored(void) {
  CellFailStreaks<2> s;
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, s.fail(7));
  s.ok(7);
  TEST_ASSERT_EQUAL_UINT8(0, s.streak(7));
}

// --- one stalled send counts once ------------------------------------------------

// The TLS retry every 2 ms is one stalled send: only its first short write counts.
void test_stalled_send_counts_once(void) {
  CellSendStall<2> st;
  TEST_ASSERT_TRUE(st.count(0, 1000));
  TEST_ASSERT_FALSE(st.count(0, 1002));
  TEST_ASSERT_FALSE(st.count(0, 1000 + CELL_SEND_STALL_MS - 1));
}

// A send that lands, or a fresh socket, ends the stall: the next short write counts.
void test_success_or_reopen_ends_the_stall(void) {
  CellSendStall<2> st;
  TEST_ASSERT_TRUE(st.count(0, 1000));
  st.clear(0);
  TEST_ASSERT_TRUE(st.count(0, 1002));
}

// A stall that outlasts the TLS write timeout counts again.
void test_stall_past_the_window_counts_again(void) {
  CellSendStall<2> st;
  TEST_ASSERT_TRUE(st.count(0, 1000));
  TEST_ASSERT_TRUE(st.count(0, 1000 + CELL_SEND_STALL_MS));
  TEST_ASSERT_FALSE(st.count(0, 1001 + CELL_SEND_STALL_MS));
}

// Each slot stalls on its own, and the window holds across the millis() wrap.
void test_stall_is_per_slot_and_wrap_safe(void) {
  CellSendStall<2> st;
  TEST_ASSERT_TRUE(st.count(0, 0xFFFFFFF0u));
  TEST_ASSERT_TRUE(st.count(1, 0xFFFFFFF0u));
  TEST_ASSERT_FALSE(st.count(0, 0x10u));
  st.clear(1);
  TEST_ASSERT_TRUE(st.count(1, 0x10u));
  TEST_ASSERT_FALSE(st.count(0, 0x20u));
}

// A slot past the table is never counted, and clearing it is harmless.
void test_stall_out_of_range_slot_is_ignored(void) {
  CellSendStall<2> st;
  TEST_ASSERT_FALSE(st.count(2, 1000));
  st.clear(2);
  TEST_ASSERT_TRUE(st.count(1, 1000));
}

// Thirty retries of one refused send no longer reach the bearer recycle.
void test_retried_send_stays_below_the_recycle(void) {
  CellSendStall<2> st;
  CellFailStreaks<2> f;
  uint8_t step = CELL_RECOVER_NONE;
  for (uint32_t t = 0; t < 30; ++t) {
    if (st.count(0, 1000 + 2 * t)) step |= f.fail(0);
  }
  TEST_ASSERT_EQUAL_UINT8(CELL_RECOVER_NONE, step);
  TEST_ASSERT_EQUAL_UINT8(1, f.streak(0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_streak_earns_recycle_at_three_and_reset_at_six);
  RUN_TEST(test_pick_runs_a_reset_over_a_recycle);
  RUN_TEST(test_success_on_one_slot_keeps_the_other_streak);
  RUN_TEST(test_success_clears_its_own_slot);
  RUN_TEST(test_reset_clears_every_slot);
  RUN_TEST(test_out_of_range_slot_is_ignored);
  RUN_TEST(test_stalled_send_counts_once);
  RUN_TEST(test_success_or_reopen_ends_the_stall);
  RUN_TEST(test_stall_past_the_window_counts_again);
  RUN_TEST(test_stall_is_per_slot_and_wrap_safe);
  RUN_TEST(test_stall_out_of_range_slot_is_ignored);
  RUN_TEST(test_retried_send_stays_below_the_recycle);
  RUN_TEST(test_probe_due_skips_the_period_for_a_queued_step);
  return UNITY_END();
}
