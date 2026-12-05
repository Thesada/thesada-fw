// Host-native unit tests for tls_policy.h (handshake result code).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "tls_policy.h"

void setUp(void) {}
void tearDown(void) {}

static const int kWantRead  = -0x6900;
static const int kWantWrite = -0x6880;
static const int kTimeout   = -0x6800;

// A handshake still waiting on the peer when its budget ran out is a timeout.
void test_handshake_out_of_time_reads_as_timeout(void) {
  TEST_ASSERT_EQUAL_INT(kTimeout, tlsHandshakeResult(kWantRead, kWantRead, kWantWrite, kTimeout));
  TEST_ASSERT_EQUAL_INT(kTimeout, tlsHandshakeResult(kWantWrite, kWantRead, kWantWrite, kTimeout));
}

// A real protocol error and a success keep their own code.
void test_handshake_error_keeps_its_code(void) {
  TEST_ASSERT_EQUAL_INT(-0x2700, tlsHandshakeResult(-0x2700, kWantRead, kWantWrite, kTimeout));
  TEST_ASSERT_EQUAL_INT(0, tlsHandshakeResult(0, kWantRead, kWantWrite, kTimeout));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_handshake_out_of_time_reads_as_timeout);
  RUN_TEST(test_handshake_error_keeps_its_code);
  return UNITY_END();
}
