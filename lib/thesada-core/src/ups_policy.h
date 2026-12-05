// thesada-fw - ups_policy.h
// UPS mode: mains (VBUS) vs battery state, the low-battery sleep cycle, and
// the AXP2101 reserve PowerManager pins and acts on. Pure, host-unit-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

// AXP2101 reserve, written by PowerManager::begin on every PMU board.
// REG 0x1A bits 3:0, fuel-gauge shutdown 0..15 %.
constexpr uint8_t  PMU_SHUTDOWN_PCT = 10;
// REG 0x24 bits 2:0, VSYS power-down 2600..3300 mV in 100 mV steps.
constexpr uint16_t PMU_VOFF_MV      = 3000;
// The gauge only latches REG 0x48 bit 6. After it the host flushes MQTT and
// powers off (REG 0x10 bit 0): settle once a link is up, give up at MAX.
constexpr uint32_t PMU_RESERVE_SETTLE_MS = 10000;
constexpr uint32_t PMU_RESERVE_MAX_MS    = 120000;

constexpr int      UPS_PCT_DEFAULT     = 50;
constexpr uint32_t UPS_SLEEP_S_DEFAULT = 900;
constexpr uint32_t UPS_SLEEP_S_MIN     = 60;
constexpr uint32_t UPS_SLEEP_S_MAX     = 86400;
constexpr uint8_t  UPS_DEBOUNCE        = 3;       // agreeing VBUS reads before a flip
constexpr uint32_t UPS_POLL_MS         = 1000;
constexpr uint32_t UPS_SETTLE_MS       = 15000;   // read request to sleep
constexpr uint32_t UPS_WAKE_MAX_MS     = 240000;  // no link by then: read and sleep anyway

struct UpsConfig {
  bool     enabled;
  int      pct;
  uint32_t sleepS;
};

// in: raw power.ups values. out: pct held to 0..100, sleep_s to MIN..MAX.
constexpr UpsConfig upsConfig(bool enabled, long long pct, long long sleepS) {
  return UpsConfig{enabled,
                   pct < 0 ? 0 : (pct > 100 ? 100 : (int)pct),
                   sleepS < (long long)UPS_SLEEP_S_MIN   ? UPS_SLEEP_S_MIN
                   : sleepS > (long long)UPS_SLEEP_S_MAX ? UPS_SLEEP_S_MAX
                                                         : (uint32_t)sleepS};
}

enum UpsPower : uint8_t {
  UPS_MAINS   = 0,  // VBUS present, normal operation
  UPS_BATTERY = 1,  // VBUS lost, at or above pct: normal operation
  UPS_LOW     = 2,  // VBUS lost, went below pct: read, publish, deep sleep. Latched until VBUS
};

enum UpsEvent : uint8_t {
  UPS_EV_NONE,
  UPS_EV_ON_BATTERY,  // mains -> battery
  UPS_EV_LOW,         // battery -> low
  UPS_EV_RESTORED,    // battery or low -> mains
};

// in: event. out: alert severity, NULL when the event raises no alert.
inline const char* upsAlertSeverity(UpsEvent ev) {
  return ev == UPS_EV_ON_BATTERY ? "crit" : (ev == UPS_EV_RESTORED ? "warn" : nullptr);
}

struct UpsState {
  UpsPower power;
  uint8_t  disagree;  // consecutive reads against the current state
};

// in: persisted byte. out: that state, an unknown byte reads as mains.
inline UpsPower upsPowerFromByte(uint8_t b) {
  return b == UPS_BATTERY ? UPS_BATTERY : (b == UPS_LOW ? UPS_LOW : UPS_MAINS);
}

inline const char* upsPowerName(UpsPower p) {
  return p == UPS_BATTERY ? "battery" : (p == UPS_LOW ? "low" : "mains");
}

// in: config, state (updated), VBUS read now, battery pct (-1 unknown).
// out: the transition this read caused. Disabled always reads as mains.
inline UpsEvent upsStep(const UpsConfig& c, UpsState& s, bool vbus, int pct) {
  if (!c.enabled) {
    s.power    = UPS_MAINS;
    s.disagree = 0;
    return UPS_EV_NONE;
  }
  const bool onMains = s.power == UPS_MAINS;
  if (vbus == onMains) {
    s.disagree = 0;
    if (s.power == UPS_BATTERY && pct >= 0 && pct < c.pct) {
      s.power = UPS_LOW;
      return UPS_EV_LOW;
    }
    return UPS_EV_NONE;
  }
  if (++s.disagree < UPS_DEBOUNCE) return UPS_EV_NONE;
  s.disagree = 0;
  s.power    = vbus ? UPS_MAINS : UPS_BATTERY;
  return vbus ? UPS_EV_RESTORED : UPS_EV_ON_BATTERY;
}

// A reserve power-off on battery before the debounce flipped the state.
// in: config, state (updated). out: true when it moved mains to battery and
// needs saving. Disabled, battery and low stay as they are.
inline bool upsReserveOnBattery(const UpsConfig& c, UpsState& s) {
  if (!c.enabled || s.power != UPS_MAINS) return false;
  s = UpsState{UPS_BATTERY, 0};
  return true;
}

enum UpsCycleAction : uint8_t {
  UPS_CYC_WAIT,   // keep running
  UPS_CYC_READ,   // ask every sensor for one reading now
  UPS_CYC_SLEEP,  // graceful shutdown, modem off, deep sleep sleep_s
};

// One low-power wake: wait for a link (or WAKE_MAX), read once, settle, sleep.
// in: ms since the cycle began, link up, read already requested, ms since it.
inline UpsCycleAction upsCycle(uint32_t sinceStartMs, bool linkUp, bool readAsked,
                               uint32_t sinceReadMs) {
  if (!readAsked) {
    return (linkUp || sinceStartMs >= UPS_WAKE_MAX_MS) ? UPS_CYC_READ : UPS_CYC_WAIT;
  }
  return sinceReadMs >= UPS_SETTLE_MS ? UPS_CYC_SLEEP : UPS_CYC_WAIT;
}

enum PmuReserveAction : uint8_t {
  PMU_RES_NONE,      // nothing to do
  PMU_RES_CLEAR,     // VBUS in: clear the bit, stay up, drop a pending flush
  PMU_RES_ALERT,     // reserve reached on battery: alert, one reading, flush
  PMU_RES_SHUTDOWN,  // flush done: PMU off
};

struct PmuReserve {
  bool     pending;
  bool     linkSeen;
  uint32_t since;   // millis() of the alert
  uint32_t linkAt;  // millis() a link was first up after it
};

// in: state (updated), REG 0x48 bit 6 latched, VBUS in, MQTT link up, millis().
// out: what to do now. VBUS in never shuts down.
inline PmuReserveAction pmuReserveStep(PmuReserve& r, bool irq, bool vbus, bool linkUp,
                                       uint32_t now) {
  if (vbus) {
    const bool act = irq || r.pending;
    r = PmuReserve{};
    return act ? PMU_RES_CLEAR : PMU_RES_NONE;
  }
  if (!r.pending) {
    if (!irq) return PMU_RES_NONE;
    r = PmuReserve{true, linkUp, now, now};
    return PMU_RES_ALERT;
  }
  if (linkUp && !r.linkSeen) {
    r.linkSeen = true;
    r.linkAt   = now;
  }
  if (now - r.since >= PMU_RESERVE_MAX_MS) return PMU_RES_SHUTDOWN;
  if (r.linkSeen && now - r.linkAt >= PMU_RESERVE_SETTLE_MS) return PMU_RES_SHUTDOWN;
  return PMU_RES_NONE;
}

// REG 0x20 power-on and REG 0x21 power-off source bits, bit 0 first.
constexpr const char* PMU_ON_SRC_NAMES[8] = {
    "pwron_key", "irq_low", "vbus_insert", "bat_charge", "bat_insert", "en_mode", "bit6", "bit7"};
constexpr const char* PMU_OFF_SRC_NAMES[8] = {
    "pwron_long", "software", "en_low", "vsys_uv", "vbus_ov", "dcdc_uv", "dcdc_ov", "die_ot"};

// in: register value, its bit names, buffer. out: buf, names joined by '+',
// "none" for 0, cut at cap. NULL when buf is NULL or cap is 0.
inline const char* pmuSrcNames(uint8_t bits, const char* const names[8], char* buf, size_t cap) {
  if (!buf || cap == 0) return nullptr;
  size_t n = 0;
  auto put = [&](const char* p) {
    while (*p && n + 1 < cap) buf[n++] = *p++;
  };
  if (bits == 0) put("none");
  for (int i = 0; i < 8; i++) {
    if (!(bits & (1u << i))) continue;
    if (n > 0) put("+");
    put(names[i]);
  }
  buf[n] = '\0';
  return buf;
}
