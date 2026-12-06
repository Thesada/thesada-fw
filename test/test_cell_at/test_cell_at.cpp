// Host-native unit tests for cell_at_policy.h (console nesting on the AT bus,
// modem line reads and the URCs a raw read hands back to the sockets).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "cell_at_policy.h"

void setUp(void) {}
void tearDown(void) {}

// --- console nested inside a held exchange ----------------------------------------

// #112 M7: a cell.at typed during the +CNTP: wait re-took the recursive mutex
// on the same task and ran in the middle of the exchange.
void test_console_inside_a_held_exchange_is_refused_the_bus(void) {
  int loopTask = 0;
  TEST_ASSERT_TRUE(cellAtNestedRefused(1, &loopTask, &loopTask));
  TEST_ASSERT_TRUE(cellAtNestedRefused(2, &loopTask, &loopTask));
}

// Outside a held pump the same task re-takes the guard, as every nested
// exchange in the driver does.
void test_recursion_outside_a_console_pump_is_allowed(void) {
  int loopTask = 0;
  TEST_ASSERT_FALSE(cellAtNestedRefused(0, &loopTask, &loopTask));
}

// pause() gives the bus back before it pumps, and another task waits as usual.
void test_free_bus_or_other_holder_is_not_refused(void) {
  int loopTask = 0, fetchTask = 0;
  TEST_ASSERT_FALSE(cellAtNestedRefused(1, nullptr, &loopTask));
  TEST_ASSERT_FALSE(cellAtNestedRefused(1, &loopTask, &fetchTask));
}

// --- line reader ---------------------------------------------------------------------

static bool feedAll(CellLine<16>& r, const char* s, int* lines) {
  bool last = false;
  for (; *s; ++s) {
    last = r.feed(*s);
    if (last) ++*lines;
  }
  return last;
}

void test_line_reader_strips_cr_and_skips_empty_lines(void) {
  CellLine<16> r;
  int lines = 0;
  TEST_ASSERT_TRUE(feedAll(r, "\r\n\r\n+CNTP: 1\r\n", &lines));
  TEST_ASSERT_EQUAL_INT(1, lines);
  TEST_ASSERT_EQUAL_STRING("+CNTP: 1", r.buf);
}

// A line longer than the buffer is dropped whole, never parsed from its tail.
void test_line_reader_drops_an_overlong_line_whole(void) {
  CellLine<16> r;
  int lines = 0;
  feedAll(r, "+CDNSGIP: 1,\"0123456789\",\"+CNTP: 1\"\n", &lines);
  TEST_ASSERT_EQUAL_INT(0, lines);
  TEST_ASSERT_TRUE(feedAll(r, "OK\n", &lines));
  TEST_ASSERT_EQUAL_STRING("OK", r.buf);
}

void test_line_reader_takes_a_line_that_just_fits(void) {
  CellLine<16> r;
  int lines = 0;
  TEST_ASSERT_TRUE(feedAll(r, "123456789012345\n", &lines));
  TEST_ASSERT_EQUAL_STRING("123456789012345", r.buf);
  TEST_ASSERT_FALSE(feedAll(r, "1234567890123456\n", &lines));
  TEST_ASSERT_EQUAL_INT(1, lines);
}

// --- socket URCs -----------------------------------------------------------------------

// #112 L21: these arrived inside a raw read and never reached the socket.
void test_castate_not_connected_closes_its_slot(void) {
  CellUrc u = cellSocketUrc("+CASTATE: 1,0", 2);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_CLOSED, u.kind);
  TEST_ASSERT_EQUAL_UINT8(1, u.mux);
  u = cellSocketUrc("+CASTATE: 0,2", 2);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_CLOSED, u.kind);
  TEST_ASSERT_EQUAL_UINT8(0, u.mux);
}

void test_castate_connected_changes_nothing(void) {
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CASTATE: 0,1", 2).kind);
}

void test_cadataind_marks_data_on_its_slot(void) {
  CellUrc u = cellSocketUrc("+CADATAIND: 1", 2);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_DATA, u.kind);
  TEST_ASSERT_EQUAL_UINT8(1, u.mux);
}

void test_urc_for_a_slot_out_of_range_or_malformed_is_ignored(void) {
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CADATAIND: 2", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CASTATE: 5,0", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CASTATE: -1,0", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CASTATE: 0", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CASTATE: x,0", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CADATAIND:", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("+CADATAIND: 1x", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc("OK", 2).kind);
  TEST_ASSERT_EQUAL_UINT8(CELL_URC_NONE, cellSocketUrc(nullptr, 2).kind);
}

// --- +CNTP: and +CDNSGIP: ---------------------------------------------------------------

void test_ntp_code_reads_the_result(void) {
  TEST_ASSERT_EQUAL_INT(1, cellNtpCode("+CNTP: 1"));
  TEST_ASSERT_EQUAL_INT(61, cellNtpCode("+CNTP: 61"));
  TEST_ASSERT_EQUAL_INT(0, cellNtpCode("+CNTP: x"));
  TEST_ASSERT_EQUAL_INT(-1, cellNtpCode("+CASTATE: 0,0"));
  TEST_ASSERT_EQUAL_INT(-1, cellNtpCode(nullptr));
}

void test_dnsgip_takes_the_first_address_on_success(void) {
  char ip[48];
  TEST_ASSERT_TRUE(cellDnsgipIp("+CDNSGIP: 1,\"a.example\",\"192.0.2.7\",\"192.0.2.8\"", ip, sizeof(ip)));
  TEST_ASSERT_EQUAL_STRING("192.0.2.7", ip);
}

void test_dnsgip_failure_or_malformed_resolves_nothing(void) {
  char ip[48] = "keep";
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 0,8", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 1,\"a.example\"", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 1,\"a.example\",\"\"", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 1,\"a.example\",\"192.0.2.7", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 1", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp("+CNTP: 1", ip, sizeof(ip)));
  TEST_ASSERT_FALSE(cellDnsgipIp(nullptr, ip, sizeof(ip)));
  TEST_ASSERT_EQUAL_STRING("keep", ip);
}

// An address that does not fit is refused, never clipped.
void test_dnsgip_address_that_does_not_fit_is_refused(void) {
  char ip[8] = "keep";
  TEST_ASSERT_FALSE(cellDnsgipIp("+CDNSGIP: 1,\"a\",\"192.0.2.77\"", ip, sizeof(ip)));
  TEST_ASSERT_EQUAL_STRING("keep", ip);
  TEST_ASSERT_TRUE(cellDnsgipIp("+CDNSGIP: 1,\"a\",\"1.2.3.4\"", ip, sizeof(ip)));
  TEST_ASSERT_EQUAL_STRING("1.2.3.4", ip);
}

// A wait reads whole lines: OK and the error finals end it, others do not.
void test_final_code_reads_ok_and_errors(void) {
  TEST_ASSERT_EQUAL_INT(1, cellFinalCode("OK"));
  TEST_ASSERT_EQUAL_INT(2, cellFinalCode("ERROR"));
  TEST_ASSERT_EQUAL_INT(2, cellFinalCode("+CME ERROR: operation not allowed"));
  TEST_ASSERT_EQUAL_INT(0, cellFinalCode("+APP PDP: 0,ACTIVE"));
  TEST_ASSERT_EQUAL_INT(0, cellFinalCode("OKAY"));
  TEST_ASSERT_EQUAL_INT(0, cellFinalCode(""));
  TEST_ASSERT_EQUAL_INT(0, cellFinalCode(nullptr));
}

// An OK split across two read slices is still one line, so the wait sees it.
void test_final_code_survives_a_split_line(void) {
  CellLine<16> line;
  const char* first  = "\r\nO";
  const char* second = "K\r\n";
  int code = 0;
  for (const char* p = first; *p; ++p) if (line.feed(*p)) code = cellFinalCode(line.buf);
  TEST_ASSERT_EQUAL_INT(0, code);
  for (const char* p = second; *p; ++p) if (line.feed(*p)) code = cellFinalCode(line.buf);
  TEST_ASSERT_EQUAL_INT(1, code);
}

// --- final-code wait --------------------------------------------------------------

// Modem side of cellWaitFinal: a byte script, a clock that moves on sleep.
struct WaitIo {
  uint32_t    t = 0;
  const char* in = "";
  uint32_t    feeds = 0, pumps = 0, urcs = 0;
  uint32_t    lastPump = 0, maxPumpGap = 0, lastFeed = 0, maxFeedGap = 0;
  uint32_t now() { return t; }
  bool available() { return *in != '\0'; }
  char read() { return *in++; }
  void sleep(uint32_t ms) { t += ms; }
  void feed() {
    if (t - lastFeed > maxFeedGap) maxFeedGap = t - lastFeed;
    lastFeed = t;
    ++feeds;
  }
  void pump() {
    if (t - lastPump > maxPumpGap) maxPumpGap = t - lastPump;
    lastPump = t;
    ++pumps;
  }
  void urc(const char*) { ++urcs; }
};

// A silent modem held the console for the whole 30 s bearer wait.
void test_wait_pumps_the_console_through_a_silent_timeout(void) {
  WaitIo io;
  TEST_ASSERT_EQUAL_INT(0, cellWaitFinal(io, 30000UL));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(30000UL, io.t);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2900, io.pumps);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10, io.maxPumpGap);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(30000UL - 10, io.lastPump);
}

// The watchdog stays fed every slice, as before the pump.
void test_wait_feeds_the_watchdog_every_slice(void) {
  WaitIo io;
  cellWaitFinal(io, 30000UL);
  TEST_ASSERT_EQUAL_UINT32(io.pumps, io.feeds);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10, io.maxFeedGap);
}

void test_wait_returns_the_final_code_and_passes_urcs_on(void) {
  WaitIo ok;
  ok.in = "\r\n+CADATAIND: 0\r\n\r\nOK\r\n";
  TEST_ASSERT_EQUAL_INT(1, cellWaitFinal(ok, 30000UL));
  TEST_ASSERT_EQUAL_UINT32(1, ok.urcs);
  TEST_ASSERT_EQUAL_UINT32(0, ok.t);
  WaitIo err;
  err.in = "+CME ERROR: 3\r\n";
  TEST_ASSERT_EQUAL_INT(2, cellWaitFinal(err, 30000UL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_console_inside_a_held_exchange_is_refused_the_bus);
  RUN_TEST(test_recursion_outside_a_console_pump_is_allowed);
  RUN_TEST(test_free_bus_or_other_holder_is_not_refused);
  RUN_TEST(test_line_reader_strips_cr_and_skips_empty_lines);
  RUN_TEST(test_line_reader_drops_an_overlong_line_whole);
  RUN_TEST(test_line_reader_takes_a_line_that_just_fits);
  RUN_TEST(test_castate_not_connected_closes_its_slot);
  RUN_TEST(test_castate_connected_changes_nothing);
  RUN_TEST(test_cadataind_marks_data_on_its_slot);
  RUN_TEST(test_urc_for_a_slot_out_of_range_or_malformed_is_ignored);
  RUN_TEST(test_ntp_code_reads_the_result);
  RUN_TEST(test_dnsgip_takes_the_first_address_on_success);
  RUN_TEST(test_dnsgip_failure_or_malformed_resolves_nothing);
  RUN_TEST(test_dnsgip_address_that_does_not_fit_is_refused);
  RUN_TEST(test_final_code_reads_ok_and_errors);
  RUN_TEST(test_final_code_survives_a_split_line);
  RUN_TEST(test_wait_pumps_the_console_through_a_silent_timeout);
  RUN_TEST(test_wait_feeds_the_watchdog_every_slice);
  RUN_TEST(test_wait_returns_the_final_code_and_passes_urcs_on);
  return UNITY_END();
}
