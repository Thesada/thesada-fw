// thesada-fw - UpsMode.cpp
// SPDX-License-Identifier: GPL-3.0-only

#include <thesada_config.h>
#ifdef ENABLE_PMU
#include "UpsMode.h"
#include "PowerManager.h"
#include <Config.h>
#include <EventBus.h>
#include <Log.h>
#include <MQTTClient.h>
#include <Shell.h>
#include <SleepManager.h>
#include <ups_policy.h>
#include <ArduinoJson.h>
#include <Preferences.h>

static const char* TAG = "PowerManager";
static const char* NVS_NS  = "power";
static const char* NVS_KEY = "ups";

static UpsConfig _cfg       = {false, UPS_PCT_DEFAULT, UPS_SLEEP_S_DEFAULT};
static UpsState  _state     = {UPS_MAINS, 0};
static uint32_t  _lastPoll  = 0;
static uint32_t  _cycleAt   = 0;      // millis() the low cycle began
static uint32_t  _readAt    = 0;
static bool      _readAsked = false;
static bool      _sleepLogged = false;
static bool      _saveDue   = false;  // last save failed: retry on the next poll

// Persist the state so a power-off on battery reports restored on the next boot.
// A failed save leaves _saveDue set for the next poll to retry. Logs once per failure run.
static void saveState() {
  const bool wasDue = _saveDue;
  Preferences prefs;
  if (prefs.begin(NVS_NS, false)) {
    _saveDue = prefs.putUChar(NVS_KEY, (uint8_t)_state.power) == 0;
    prefs.end();
  } else {
    _saveDue = true;
  }
  if (_saveDue && !wasDue) Log::kvfw(TAG, "power.ups_save_failed state=%s", upsPowerName(_state.power));
  if (!_saveDue && wasDue) Log::kvf(TAG, "power.ups_save_recovered state=%s", upsPowerName(_state.power));
}

// in: none. out: persisted state, mains when unset or unreadable.
static UpsPower loadState() {
  Preferences prefs;
  if (!prefs.begin(NVS_NS, true)) return UPS_MAINS;
  uint8_t b = prefs.getUChar(NVS_KEY, UPS_MAINS);
  prefs.end();
  return upsPowerFromByte(b);
}

static void startCycle(uint32_t now) {
  _cycleAt   = now;
  _readAsked = false;
  _sleepLogged = false;
}

#ifdef ENABLE_CELLULAR
// Pre-sleep hook: no modem draw through the sleep while on low battery.
static void modemOffForSleep() {
  if (_state.power == UPS_LOW && PowerManager::modemRailsOff()) {
    Log::info(TAG, "power.modem_off reason=ups_sleep");
  }
}
#endif

// Act on one transition from upsStep.
static void onEvent(UpsEvent ev, UpsPower from, int pct, uint32_t now) {
  char msg[96];
  switch (ev) {
    case UPS_EV_ON_BATTERY:
      Log::kvfw(TAG, "power.state_change from=%s to=battery reason=vbus_lost pct=%d",
                upsPowerName(from), pct);
      snprintf(msg, sizeof(msg), "On battery: mains (VBUS) lost, battery %d%%", pct);
      PowerManager::alert(upsAlertSeverity(ev), "power_on_battery", msg);
      break;
    case UPS_EV_LOW:
      Log::kvfw(TAG, "power.state_change from=battery to=low reason=below_pct pct=%d threshold=%d sleep_s=%lu",
                pct, _cfg.pct, (unsigned long)_cfg.sleepS);
      startCycle(now);
      break;
    case UPS_EV_RESTORED:
      Log::kvf(TAG, "power.state_change from=%s to=mains reason=vbus_back pct=%d",
               upsPowerName(from), pct);
      snprintf(msg, sizeof(msg), "Power restored: mains (VBUS) back, battery %d%%", pct);
      PowerManager::alert(upsAlertSeverity(ev), "power_restored", msg);
      break;
    default:
      return;
  }
  saveState();
}

// Low cycle: wait for a link, read every sensor once, settle, deep sleep.
static void runCycle(uint32_t now) {
  UpsCycleAction a = upsCycle(now - _cycleAt, MQTTClient::connected(), _readAsked, now - _readAt);
  if (a == UPS_CYC_READ) {
    _readAsked = true;
    _readAt    = now;
    Log::kvf(TAG, "power.ups_read link=%d", MQTTClient::connected() ? 1 : 0);
    JsonDocument doc;
    EventBus::publish("sensors.read", doc.to<JsonObject>());
  } else if (a == UPS_CYC_SLEEP) {
    if (!_sleepLogged) {
      Log::kvf(TAG, "power.ups_sleep sleep_s=%lu pct=%d",
               (unsigned long)_cfg.sleepS, PowerManager::getPercent());
      _sleepLogged = true;
    }
    SleepManager::sleepNow(_cfg.sleepS);  // false while an OTA image holds: next loop
  }
}

void UpsMode::begin() {
  JsonObject cfg = Config::get();
  JsonObject ups = cfg["power"]["ups"];
  _cfg = upsConfig(ups["enabled"] | false,
                   ups["pct"]     | (long long)UPS_PCT_DEFAULT,
                   ups["sleep_s"] | (long long)UPS_SLEEP_S_DEFAULT);

  Shell::registerCommand("ups", "UPS mode: state, VBUS, battery, thresholds",
      [](int, char**, ShellOutput out) {
        char line[112];
        snprintf(line, sizeof(line), "ups=%s  vbus=%s  batt=%d%%  pct=%d  sleep_s=%lu",
                 UpsMode::stateName(), PowerManager::vbusPresent() ? "yes" : "no",
                 PowerManager::getPercent(), _cfg.pct, (unsigned long)_cfg.sleepS);
        out(line);
      });

  UpsPower saved = loadState();
  if (!_cfg.enabled) {
    if (saved != UPS_MAINS) saveState();  // _state is mains
    return;
  }
  _state.power = saved;
  if (!SleepManager::addHold([]() { return _state.power == UPS_LOW; })) {
    Log::error(TAG, "power.sleep_hold_failed reason=ups_low");
  }
#ifdef ENABLE_CELLULAR
  SleepManager::onBeforeSleep(modemOffForSleep);
#endif
  if (_state.power == UPS_LOW) startCycle(millis());
  Log::kvf(TAG, "power.ups_ready state=%s pct=%d sleep_s=%lu vbus=%d",
           upsPowerName(_state.power), _cfg.pct, (unsigned long)_cfg.sleepS,
           PowerManager::vbusPresent() ? 1 : 0);
}

void UpsMode::loop() {
  if (!_cfg.enabled) return;
  uint32_t now = millis();
  if (now - _lastPoll >= UPS_POLL_MS) {
    _lastPoll = now;
    UpsPower from = _state.power;
    int pct = PowerManager::getPercent();
    const bool retry = _saveDue;
    onEvent(upsStep(_cfg, _state, PowerManager::vbusPresent(), pct), from, pct, now);
    if (retry && _saveDue) saveState();
  }
  if (_state.power == UPS_LOW) runCycle(now);
}

void UpsMode::persistBattery() {
  if (upsReserveOnBattery(_cfg, _state)) {
    Log::kvfw(TAG, "power.state_change from=mains to=battery reason=reserve_reached");
    saveState();
  } else if (_saveDue) {
    saveState();
  }
}

const char* UpsMode::stateName() {
  return _cfg.enabled ? upsPowerName(_state.power) : "off";
}

#endif // ENABLE_PMU
