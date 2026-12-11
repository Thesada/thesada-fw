// Host-native unit tests for http_fetch_policy.h (net.http preview, read
// budget, bounds, job hand-off, modem HTTPS slot claim).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "http_fetch_policy.h"

void setUp(void) {}
void tearDown(void) {}

static uint8_t chunk[2048];

static void fillChunk(void) {
  for (size_t i = 0; i < sizeof(chunk); ++i) chunk[i] = (uint8_t)('a' + i % 26);
}

// --- preview ------------------------------------------------------------------

void test_keep_counts_every_byte_and_stops_copying_at_the_cap(void) {
  fillChunk();
  HttpPreview p = {};
  httpPreviewKeep(p, chunk, 1000);
  TEST_ASSERT_EQUAL_UINT32(1000, p.len);
  httpPreviewKeep(p, chunk + 1000, 1000);
  TEST_ASSERT_EQUAL_UINT32(HTTP_PREVIEW_CAP, p.len);
  TEST_ASSERT_EQUAL_UINT32(2000, p.total);
  TEST_ASSERT_EQUAL_MEMORY(chunk, p.data, HTTP_PREVIEW_CAP);
  httpPreviewKeep(p, chunk, 10);
  TEST_ASSERT_EQUAL_UINT32(HTTP_PREVIEW_CAP, p.len);
  TEST_ASSERT_EQUAL_UINT32(2010, p.total);
  TEST_ASSERT_FALSE(p.cut);
}

void test_budget_holds_the_read_open_inside_it(void) {
  TEST_ASSERT_FALSE(httpReadBudgetSpent(0, HTTP_CELL_READ_MS));
  TEST_ASSERT_FALSE(httpReadBudgetSpent(HTTP_CELL_READ_MS - 1, HTTP_CELL_READ_MS));
}

// #69: a budget in the body sink never ran for a stalled body, which then
// read on for the 15 s idle timeout. The GET loop checks it, bytes or not.
void test_budget_stops_the_read_once_spent(void) {
  TEST_ASSERT_TRUE(httpReadBudgetSpent(HTTP_CELL_READ_MS, HTTP_CELL_READ_MS));
  TEST_ASSERT_TRUE(httpReadBudgetSpent(HTTP_CELL_READ_MS + 15000, HTTP_CELL_READ_MS));
}

// OTA passes no budget: its chunks run to httpsGet's own 5 min cap.
void test_no_budget_never_stops_the_read(void) {
  TEST_ASSERT_FALSE(httpReadBudgetSpent(0, 0));
  TEST_ASSERT_FALSE(httpReadBudgetSpent(5UL * 60UL * 1000UL, 0));
  TEST_ASSERT_FALSE(httpReadBudgetSpent(0xFFFFFFFFUL, 0));
}

// --- bounds -------------------------------------------------------------------

void test_each_read_ends_inside_its_wait(void) {
  TEST_ASSERT_TRUE(HTTP_CELL_READ_MS < HTTP_CELL_WAIT_MS);
  TEST_ASSERT_TRUE(HTTP_WIFI_READ_MS < HTTP_WIFI_WAIT_MS);
}

// --- MQTT tick in the wait ----------------------------------------------------

// Cellular keepalive, the broker's 1.5x grace, the slot-0 write's AT-bus guard.
static const uint32_t CELL_KEEPALIVE_MS = 30000;
static const uint32_t BROKER_GRACE_MS   = CELL_KEEPALIVE_MS * 3 / 2;
static const uint32_t SLOT0_WRITE_MS    = 10000;

// Walks cmd_http's wait in its 20 ms steps. out: ticks, longest gap between them.
static uint32_t walkWait(uint32_t t0, uint32_t waitMs, uint32_t* maxGap) {
  uint32_t ticks = 0, lastTick = t0;
  *maxGap = 0;
  for (uint32_t now = t0; now - t0 < waitMs; now += 20) {
    if (!httpWaitTickDue(lastTick, now)) continue;
    if (now - lastTick > *maxGap) *maxGap = now - lastTick;
    lastTick = now;
    ++ticks;
  }
  return ticks;
}

// #69: the wait never ticked MQTT. The last packet the broker heard can be a
// keepalive old when the command starts, so a held loop passed the grace.
void test_untouched_wait_outlasts_the_broker_grace(void) {
  TEST_ASSERT_TRUE(CELL_KEEPALIVE_MS + HTTP_CELL_WAIT_MS > BROKER_GRACE_MS);
}

void test_wait_ticks_mqtt_once_a_second(void) {
  uint32_t gap   = 0;
  uint32_t ticks = walkWait(0, HTTP_CELL_WAIT_MS, &gap);
  TEST_ASSERT_EQUAL_UINT32(HTTP_CELL_WAIT_MS / HTTP_WAIT_TICK_MS - 1, ticks);
  TEST_ASSERT_EQUAL_UINT32(HTTP_WAIT_TICK_MS, gap);
}

void test_wait_ticks_across_the_millis_wrap(void) {
  uint32_t gap   = 0;
  uint32_t ticks = walkWait(0xFFFFFFFFUL - 4990UL, HTTP_CELL_WAIT_MS, &gap);
  TEST_ASSERT_EQUAL_UINT32(HTTP_CELL_WAIT_MS / HTTP_WAIT_TICK_MS - 1, ticks);
  TEST_ASSERT_EQUAL_UINT32(HTTP_WAIT_TICK_MS, gap);
  TEST_ASSERT_TRUE(httpWaitTickDue(0xFFFFFC18UL, 0));
  TEST_ASSERT_FALSE(httpWaitTickDue(0xFFFFFC19UL, 0));
}

// A ping falls due at the keepalive, goes out by the next tick, and its write
// waits on the bus at most the slot-0 guard: still inside the broker grace.
void test_ticked_ping_lands_inside_the_broker_grace(void) {
  uint32_t gap = 0;
  walkWait(0, HTTP_CELL_WAIT_MS, &gap);
  TEST_ASSERT_TRUE(CELL_KEEPALIVE_MS + gap + SLOT0_WRITE_MS < BROKER_GRACE_MS);
}

// --- job hand-off -------------------------------------------------------------

void test_task_done_first_leaves_the_job_to_the_shell(void) {
  std::atomic<uint32_t> s{HTTP_JOB_RUNNING};
  TEST_ASSERT_FALSE(httpJobFinish(s));
  TEST_ASSERT_EQUAL_UINT32(HTTP_JOB_DONE, s.load());
}

void test_shell_gives_up_first_hands_the_job_to_the_task(void) {
  std::atomic<uint32_t> s{HTTP_JOB_RUNNING};
  TEST_ASSERT_FALSE(httpJobAbandon(s));
  TEST_ASSERT_TRUE(httpJobFinish(s));
}

// The task finished between the shell's last poll and its give-up: the shell
// still owns the job and the task does not free it.
void test_finish_racing_the_give_up_keeps_one_owner(void) {
  std::atomic<uint32_t> s{HTTP_JOB_RUNNING};
  TEST_ASSERT_FALSE(httpJobFinish(s));
  TEST_ASSERT_TRUE(httpJobAbandon(s));
}

// --- slot claim ---------------------------------------------------------------

void test_second_claim_is_refused_while_the_first_holds(void) {
  std::atomic<uint32_t> busy{0};
  HttpSlotClaim first(busy);
  TEST_ASSERT_TRUE(first.held());
  HttpSlotClaim second(busy);
  TEST_ASSERT_FALSE(second.held());
}

void test_claim_frees_the_slot_when_it_ends(void) {
  std::atomic<uint32_t> busy{0};
  {
    HttpSlotClaim first(busy);
    TEST_ASSERT_TRUE(first.held());
    {
      HttpSlotClaim refused(busy);
      TEST_ASSERT_FALSE(refused.held());
    }
    // A refused claim does not free the slot it never held.
    TEST_ASSERT_EQUAL_UINT32(1, busy.load());
  }
  TEST_ASSERT_EQUAL_UINT32(0, busy.load());
  HttpSlotClaim next(busy);
  TEST_ASSERT_TRUE(next.held());
}

// A second TLS session on a fragmented heap OOMs: drop MQTT first, but never
// from inside a client call, and only when the session is up and heap is short.
void test_tls_heap_yield_only_when_mqtt_up_and_heap_short(void) {
  TEST_ASSERT_TRUE(tlsHeapYieldDue(true, TLS_SECOND_SESSION_MIN_ALLOC - 1, false));
  TEST_ASSERT_TRUE(tlsHeapYieldDue(true, 31732, false));
  TEST_ASSERT_FALSE(tlsHeapYieldDue(true, TLS_SECOND_SESSION_MIN_ALLOC, false));
  TEST_ASSERT_FALSE(tlsHeapYieldDue(false, 1000, false));
  TEST_ASSERT_FALSE(tlsHeapYieldDue(true, 1000, true));
}

// The reconnect hold is rollover-safe and a zero hold holds nothing.
void test_tls_hold_ends_after_its_span(void) {
  TEST_ASSERT_TRUE(tlsHoldActive(1000, 1000, 500));
  TEST_ASSERT_TRUE(tlsHoldActive(1499, 1000, 500));
  TEST_ASSERT_FALSE(tlsHoldActive(1500, 1000, 500));
  TEST_ASSERT_FALSE(tlsHoldActive(1000, 1000, 0));
  TEST_ASSERT_TRUE(tlsHoldActive(100, 0xFFFFFF00u, 0x1000));
  TEST_ASSERT_FALSE(tlsHoldActive(0x2000, 0xFFFFFF00u, 0x1000));
}


// No session to drop still holds the reconnect, so none starts beside the caller's TLS.
void test_tls_yield_plan(void) {
  TEST_ASSERT_EQUAL(TLS_YIELD_HOLD, tlsHeapYieldPlan(false, 100000, false));
  TEST_ASSERT_EQUAL(TLS_YIELD_HOLD, tlsHeapYieldPlan(false, 1000, false));
  TEST_ASSERT_EQUAL(TLS_YIELD_DROP, tlsHeapYieldPlan(true, TLS_SECOND_SESSION_MIN_ALLOC - 1, false));
  TEST_ASSERT_EQUAL(TLS_YIELD_NONE, tlsHeapYieldPlan(true, TLS_SECOND_SESSION_MIN_ALLOC, false));
  TEST_ASSERT_EQUAL(TLS_YIELD_NONE, tlsHeapYieldPlan(true, 1000, true));
  // mbedTLS on PSRAM: no drop and no hold while PSRAM has room.
  TEST_ASSERT_EQUAL(TLS_YIELD_NONE, tlsHeapYieldPlan(true, 1000, false, TLS_SECOND_SESSION_MIN_ALLOC));
  TEST_ASSERT_EQUAL(TLS_YIELD_NONE, tlsHeapYieldPlan(false, 1000, false, 8000000));
  TEST_ASSERT_EQUAL(TLS_YIELD_DROP, tlsHeapYieldPlan(true, 1000, false, TLS_SECOND_SESSION_MIN_ALLOC - 1));
}

// A pinned hold outlasts its timer: an abandoned fetch still owns its TLS.
void test_tls_reconnect_held_by_pin(void) {
  TEST_ASSERT_TRUE(tlsReconnectHeld(1, 5000, 1000, 500));
  TEST_ASSERT_TRUE(tlsReconnectHeld(1, 1000, 1000, 0));
  TEST_ASSERT_TRUE(tlsReconnectHeld(0, 1200, 1000, 500));
  TEST_ASSERT_FALSE(tlsReconnectHeld(0, 5000, 1000, 500));
}

// A pinned session holds a Telegram item, but not past the wait bound, and a gap restarts the wait.
void test_tls_pin_wait_is_bounded(void) {
  TlsPinWait w = {};
  TEST_ASSERT_EQUAL(TLS_PIN_RUN, tlsPinWaitStep(w, false, 0));
  TEST_ASSERT_EQUAL(TLS_PIN_WAIT_START, tlsPinWaitStep(w, true, 1000));
  TEST_ASSERT_EQUAL(TLS_PIN_WAIT, tlsPinWaitStep(w, true, 1000 + TLS_PIN_WAIT_MS - 1));
  TEST_ASSERT_EQUAL(TLS_PIN_EXPIRED, tlsPinWaitStep(w, true, 1000 + TLS_PIN_WAIT_MS));
  TEST_ASSERT_FALSE(w.waiting);
  // The next item after an expiry waits afresh.
  TEST_ASSERT_EQUAL(TLS_PIN_WAIT_START, tlsPinWaitStep(w, true, 70000));
  // An unpinned pass ends the wait, a later pin starts a new one.
  TEST_ASSERT_EQUAL(TLS_PIN_RUN, tlsPinWaitStep(w, false, 80000));
  TEST_ASSERT_EQUAL(TLS_PIN_WAIT_START, tlsPinWaitStep(w, true, 200000));
  TEST_ASSERT_EQUAL(TLS_PIN_WAIT, tlsPinWaitStep(w, true, 200000 + TLS_PIN_WAIT_MS - 1));
}

// Sleep holds for a rejoin after a planned drop, bounded.
void test_rejoin_owed_is_bounded(void) {
  TEST_ASSERT_TRUE(mqttRejoinOwed(true, 0));
  TEST_ASSERT_TRUE(mqttRejoinOwed(true, MQTT_REJOIN_HOLD_MS - 1));
  TEST_ASSERT_FALSE(mqttRejoinOwed(true, MQTT_REJOIN_HOLD_MS));
  TEST_ASSERT_FALSE(mqttRejoinOwed(false, 0));
}

// A Transfer-Encoding other than identity is framing the cellular reader cannot strip.
void test_transfer_encoding_header_is_refused(void) {
  TEST_ASSERT_TRUE(httpHeaderFramed("Transfer-Encoding: chunked"));
  TEST_ASSERT_TRUE(httpHeaderFramed("transfer-encoding:chunked"));
  TEST_ASSERT_TRUE(httpHeaderFramed("TRANSFER-ENCODING:  gzip, chunked"));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encoding: identity"));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encoding: Identity"));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encoding: IDENTITY \t "));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encoding:identity\t"));
  TEST_ASSERT_TRUE(httpHeaderFramed("Transfer-Encoding: identityx"));
  TEST_ASSERT_TRUE(httpHeaderFramed("Transfer-Encoding: identit"));
  TEST_ASSERT_TRUE(httpHeaderFramed("Transfer-Encoding:   "));
  TEST_ASSERT_FALSE(httpHeaderFramed("Content-Length: 1024"));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encodings: chunked"));
  TEST_ASSERT_FALSE(httpHeaderFramed(""));
  TEST_ASSERT_FALSE(httpHeaderFramed(nullptr));
}

// A Transfer-Encoding line cut at the line buffer is refused, never read as its prefix.
void test_transfer_encoding_truncated_is_refused(void) {
  TEST_ASSERT_TRUE(httpHeaderFramed("Transfer-Encoding: identity", true));
  TEST_ASSERT_TRUE(httpHeaderFramed("transfer-encoding: identity      ", true));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encoding: identity", false));
  TEST_ASSERT_FALSE(httpHeaderFramed("Content-Length: 1024", true));
  TEST_ASSERT_FALSE(httpHeaderFramed("Transfer-Encodin", true));
}

// A claim held by a heap job frees the slot when whoever owns the job deletes it.
struct ClaimJob {
  explicit ClaimJob(std::atomic<uint32_t>& b) : claim(b) {}
  HttpSlotClaim claim;
};
void test_claim_in_a_job_lives_as_long_as_the_job(void) {
  std::atomic<uint32_t> busy{0};
  ClaimJob* first = new ClaimJob(busy);
  TEST_ASSERT_TRUE(first->claim.held());
  ClaimJob* second = new ClaimJob(busy);
  TEST_ASSERT_FALSE(second->claim.held());
  delete second;
  TEST_ASSERT_EQUAL_UINT32(1, busy.load());
  delete first;
  TEST_ASSERT_EQUAL_UINT32(0, busy.load());
}

// --- long transfer loop service ----------------------------------------------------

struct LoopIo {
  uint32_t t = 0;
  uint32_t feeds = 0, pumps = 0;
  uint32_t lastFeed = 0, maxFeedGap = 0;
  uint32_t now() { return t; }
  void feed() {
    if (t - lastFeed > maxFeedGap) maxFeedGap = t - lastFeed;
    lastFeed = t;
    ++feeds;
  }
  void pump() { ++pumps; }
};

// The cellular body loop held typed lines for up to its 5 min cap.
void test_loop_service_pumps_the_console_every_pass(void) {
  LoopIo   io;
  uint32_t last = 0;
  uint32_t passes = 0;
  for (; io.t < 5UL * 60UL * 1000UL; io.t += 20, ++passes) httpLoopService(io, last);
  TEST_ASSERT_EQUAL_UINT32(passes, io.pumps);
}

// Data flowing back to back: no sleep between passes, still one pump each.
void test_loop_service_pumps_while_data_flows(void) {
  LoopIo   io;
  uint32_t last = 0;
  for (int i = 0; i < 500; ++i) httpLoopService(io, last);
  TEST_ASSERT_EQUAL_UINT32(500, io.pumps);
  TEST_ASSERT_EQUAL_UINT32(0, io.feeds);
}

// The watchdog cadence is the 200 ms the loop had before the pump.
void test_loop_service_feeds_the_watchdog_every_200_ms(void) {
  LoopIo   io;
  uint32_t last = 0;
  for (; io.t < 60000UL; io.t += 20) httpLoopService(io, last);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(220, io.maxFeedGap);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(60000UL / 220, io.feeds);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(60000UL / 200, io.feeds);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_loop_service_pumps_the_console_every_pass);
  RUN_TEST(test_loop_service_pumps_while_data_flows);
  RUN_TEST(test_loop_service_feeds_the_watchdog_every_200_ms);
  RUN_TEST(test_keep_counts_every_byte_and_stops_copying_at_the_cap);
  RUN_TEST(test_budget_holds_the_read_open_inside_it);
  RUN_TEST(test_budget_stops_the_read_once_spent);
  RUN_TEST(test_no_budget_never_stops_the_read);
  RUN_TEST(test_each_read_ends_inside_its_wait);
  RUN_TEST(test_untouched_wait_outlasts_the_broker_grace);
  RUN_TEST(test_wait_ticks_mqtt_once_a_second);
  RUN_TEST(test_wait_ticks_across_the_millis_wrap);
  RUN_TEST(test_ticked_ping_lands_inside_the_broker_grace);
  RUN_TEST(test_task_done_first_leaves_the_job_to_the_shell);
  RUN_TEST(test_shell_gives_up_first_hands_the_job_to_the_task);
  RUN_TEST(test_finish_racing_the_give_up_keeps_one_owner);
  RUN_TEST(test_second_claim_is_refused_while_the_first_holds);
  RUN_TEST(test_claim_frees_the_slot_when_it_ends);
  RUN_TEST(test_tls_heap_yield_only_when_mqtt_up_and_heap_short);
  RUN_TEST(test_tls_hold_ends_after_its_span);
  RUN_TEST(test_tls_yield_plan);
  RUN_TEST(test_tls_reconnect_held_by_pin);
  RUN_TEST(test_tls_pin_wait_is_bounded);
  RUN_TEST(test_rejoin_owed_is_bounded);
  RUN_TEST(test_transfer_encoding_header_is_refused);
  RUN_TEST(test_transfer_encoding_truncated_is_refused);
  RUN_TEST(test_claim_in_a_job_lives_as_long_as_the_job);
  return UNITY_END();
}
