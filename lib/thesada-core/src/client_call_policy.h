// Count of PubSubClient calls under way, and the scope that holds one.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>

// Atomic so a scope entered from a second task cannot lose an update and
// leave the count stuck above zero, which would stop MQTTClient::tick for good.
struct ClientCallCount {
  std::atomic<int> n{0};
  bool busy() const { return n.load() > 0; }
};

struct ClientCallScope {
  explicit ClientCallScope(ClientCallCount& c) : _c(c) { ++_c.n; }
  ~ClientCallScope() { --_c.n; }
  ClientCallScope(const ClientCallScope&) = delete;
  ClientCallScope& operator=(const ClientCallScope&) = delete;

 private:
  ClientCallCount& _c;
};
