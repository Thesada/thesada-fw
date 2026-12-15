// tls_alloc_policy.h: where mbedTLS allocates. Pure, host-tested in test/test_tls_alloc.
#pragma once
#include <stdint.h>
#include <ArduinoJson.h>

enum TlsAlloc : uint8_t { TLS_ALLOC_INTERNAL = 0, TLS_ALLOC_PSRAM = 1 };

// in: tls.psram present, is a JSON bool, its value. out: wanted, true when absent or bad.
// *bad is set when the key holds anything but a bool, so the boot log can name it.
inline bool tlsPsramWant(bool present, bool isBool, bool value, bool* bad) {
  const bool wrong = present && !isBool;
  if (bad) *bad = wrong;
  return (present && isBool) ? value : true;
}

// in: tls.psram config (absent reads as true), PSRAM found at boot. out: allocator, reason for the log.
inline TlsAlloc tlsAllocMode(bool want, bool psramFound, const char** reason) {
  const char* r = "config";
  TlsAlloc    m = TLS_ALLOC_PSRAM;
  if (!want) {
    r = "config_off";
    m = TLS_ALLOC_INTERNAL;
  } else if (!psramFound) {
    r = "no_psram";
    m = TLS_ALLOC_INTERNAL;
  }
  if (reason) *reason = r;
  return m;
}

// Where a TLS session stopped. Set by TlsClient on every open.
enum TlsStage : uint8_t {
  TLS_STAGE_NONE = 0, TLS_STAGE_SETUP, TLS_STAGE_DIAL, TLS_STAGE_HANDSHAKE, TLS_STAGE_OK
};

// mbedTLS codes a PSRAM allocator can cause: out of memory, or a corrupted record.
// Network, verify and alert codes stay out, so a slow link or a bad cert never trips the heal.
inline bool tlsErrorFromAlloc(int rc) {
  switch (rc) {
    case -0x7F00:  // SSL_ALLOC_FAILED
    case -0x0010:  // MPI_ALLOC_FAILED
    case -0x2880:  // X509_ALLOC_FAILED
    case -0x3F80:  // PK_ALLOC_FAILED
    case -0x4D80:  // ECP_ALLOC_FAILED
    case -0x1180:  // PEM_ALLOC_FAILED
    case -0x7180:  // SSL_INVALID_MAC
    case -0x0012:  // GCM_AUTH_FAILED
      return true;
    default:
      return false;
  }
}

// in: stage the open stopped at, its mbedTLS code. out: counts toward the heal.
inline bool tlsHealCounts(uint8_t stage, int rc) {
  return (stage == TLS_STAGE_SETUP || stage == TLS_STAGE_HANDSHAKE) && tlsErrorFromAlloc(rc);
}

static constexpr uint8_t TLS_HEAL_FAILS = 3;
static constexpr uint8_t TLS_HEAL_BOOTS = 2;

// Counted failures and the boots they span since the last good handshake. Kept in NVS.
struct TlsHealState {
  uint8_t fails;
  uint8_t boots;
};

enum TlsHealAction : uint8_t { TLS_HEAL_NONE = 0, TLS_HEAL_RESTART, TLS_HEAL_PSRAM_OFF };

// One counted failure. in/out: state. in: first counted failure this boot.
// out: restart for a second boot, then turn PSRAM off once a second boot fails too.
inline TlsHealAction tlsHealOnFailure(TlsHealState& s, bool firstThisBoot) {
  if (s.fails < 255) s.fails++;
  if (firstThisBoot && s.boots < 255) s.boots++;
  if (s.fails < TLS_HEAL_FAILS) return TLS_HEAL_NONE;
  return s.boots >= TLS_HEAL_BOOTS ? TLS_HEAL_PSRAM_OFF : TLS_HEAL_RESTART;
}

// A good handshake. in/out: state, first failure this boot already counted.
// in: an earlier store failed. out: true when NVS needs the write.
inline bool tlsHealOnOk(TlsHealState& s, bool& countedThisBoot, bool unsaved = false) {
  countedThisBoot = false;
  if (s.fails == 0 && s.boots == 0) return unsaved;
  s = {};
  return true;
}

// in: action from tlsHealOnFailure, image pending confirm. out: store the counters before acting.
inline bool tlsHealSaveFirst(TlsHealAction act, bool pending) {
  return act == TLS_HEAL_NONE || (act == TLS_HEAL_RESTART && !pending);
}

// A restart on a pending image rolls it back, one with unstored counters loops: both go PSRAM off.
// in: action, pending, counters stored. out: action to take, reason for the log.
inline TlsHealAction tlsHealResolve(TlsHealAction act, bool pending, bool saved, const char** why) {
  const char* r = "boots";
  TlsHealAction out = act;
  if (act == TLS_HEAL_RESTART && pending) {
    r = "pending";
    out = TLS_HEAL_PSRAM_OFF;
  } else if (act == TLS_HEAL_RESTART && !saved) {
    r = "unsaved";
    out = TLS_HEAL_PSRAM_OFF;
  }
  if (why) *why = r;
  return out;
}

// After PSRAM went off at runtime. in/out: state, counted flag. in: tls.psram=false stored.
// out: true when the counters were cleared.
inline bool tlsHealAfterOff(TlsHealState& s, bool& countedThisBoot, bool configSaved) {
  if (!configSaved) return false;
  s = {};
  countedThisBoot = false;
  return true;
}

// Config::edit body for tls.psram=false. A scalar "tls" becomes an object.
// in: config root. out: true once the key is stored.
inline bool tlsPsramStoreOff(JsonObject cfg) {
  JsonObject tls = cfg["tls"].is<JsonObject>() ? cfg["tls"].as<JsonObject>() : cfg["tls"].to<JsonObject>();
  return tls["psram"].set(false);
}
