// thesada-fw - Identity.h
// First-boot device_id (from the base MAC) and Ed25519 keypair in NVS "thesada-ident".
// Own namespace so no cli secret.* command can read or overwrite these keys.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "device_identity_policy.h"
#include <stddef.h>
#include <stdint.h>

class Identity {
 public:
  // Load NVS, minting on first boot when this build can. Reading needs no libsodium, so
  // rescue images have it too. Repeatable. out: true when a usable identity is in NVS.
  static bool begin();

  // Stable device id, e.g. "thesada-dcb4d91acd28". Empty until begin() succeeded.
  static const char* deviceId();

  // Public key as lowercase hex. Empty string until begin() has succeeded.
  static const char* publicKeyHex();

  // mTLS client cert present (MQTTClient::hasClientCert). Reported as factory-provisioned:
  // the cert is the only durable trace a pairing leaves.
  static bool hasClientCert();

  // Sign msg into sig (64 bytes). The private key is loaded and zeroed inside this call.
  // out: true on success, always false where canMint() is false.
  static bool sign(const uint8_t* msg, size_t len, uint8_t* sig);

  // Wipe identity from NVS. Used by the re-pair path, not by normal operation.
  static bool erase();

  // Per-unit name: device.name when set, else device_id. Never the shared literal default,
  // since two units on one MQTT clientId evict each other.
  static const char* nodeName();

  // false when nodeName() is the shared literal: every broker transport then stays down
  // rather than evict a sibling.
  static bool brokerNameUsable();

  // Can this build create or use a keypair? Rescue images drop ~97 KB of libsodium, so
  // they read the stored id and key but never mint or sign.
  static bool canMint();
};
