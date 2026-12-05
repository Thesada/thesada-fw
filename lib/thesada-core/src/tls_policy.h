// thesada-fw - tls_policy.h
// TLS session results as the log reports them. Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// in: last mbedtls_ssl_handshake rc, the two "would block" codes, the timeout
// code. out: the timeout code when the loop ran out of time still waiting.
inline int tlsHandshakeResult(int rc, int wantRead, int wantWrite, int timeoutCode) {
  return (rc == wantRead || rc == wantWrite) ? timeoutCode : rc;
}
