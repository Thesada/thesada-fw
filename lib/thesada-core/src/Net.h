// thesada-fw - Net.h
// Cellular hook for net.* and MQTTClient, so core never depends on the optional cellular module.
// The module registers a CellularProvider in begin(), net.* uses it while WiFi is down.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Arduino.h>
#include <Client.h>
#include <functional>
#include <cstddef>

namespace Net {

// Filled by the cellular module. Any member may be null, so callers null-check. Plain function
// pointers keep the table trivially copyable and wired from captureless lambdas.
struct CellularProvider {
  // True when the modem is registered AND the data context (CNACT) is up.
  bool (*linkUp)();

  // Best-effort human-readable lines about the cellular link.
  // in: output sink. out: none.
  void (*linkInfo)(std::function<void(const char*)> emit);

  // Resolve host to a dotted-quad string via the modem DNS (AT+CDNSGIP).
  // in: host, output buffer, buffer length. out: true on success.
  bool (*resolve)(const char* host, char* out, size_t outLen);

  // Sync the ESP32 system clock via modem NTP (AT+CNTP + AT+CCLK).
  // in: NTP server, timeout ms. out: true once settimeofday() has been called.
  bool (*ntpSync)(const char* server, uint32_t timeoutMs);

  // HTTPS GET on a modem socket. in: host, path, port, CA PEM (nullptr = insecure), body
  // callback, budget ms (0 = none). out: true on success, httpStatus, budgetCut when it ended it.
  bool (*httpsGet)(const char* host, const char* path, uint16_t port,
                   const char* caPem,
                   std::function<bool(const uint8_t*, size_t)> onBody,
                   int* httpStatus, uint32_t budgetMs, bool* budgetCut);

  // Plain modem TCP socket for a TLS session, slot 0 is MQTT.
  // in: slot. out: client, or nullptr for an unknown slot.
  Client* (*tcp)(uint8_t slot);
};

// Register the provider. Call once from the cellular module's begin().
// in: populated CellularProvider. out: none.
void setCellularProvider(const CellularProvider& provider);

// out: the registered provider, or nullptr when no cellular module has registered.
const CellularProvider* cellular();

}  // namespace Net
