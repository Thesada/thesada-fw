// thesada-fw - SleepManager.cpp
// SPDX-License-Identifier: GPL-3.0-only

#include "SleepManager.h"
#include "Config.h"
#include "Log.h"
#include "Shell.h"
#include "MQTTClient.h"
#include "WiFiManager.h"
#include "OTAUpdate.h"
#include "ota_health_policy.h"
#include "sleep_policy.h"
#include <WiFi.h>
#include <esp_sleep.h>

static const char* TAG = "Sleep";

// RTC slow memory - persists across deep sleep, cleared on power cycle.
RTC_DATA_ATTR static RtcData _rtc;

bool     SleepManager::_enabled      = false;
bool     SleepManager::_shuttingDown = false;
uint64_t SleepManager::_sleepUs      = 0;
uint32_t SleepManager::_wakeStart    = 0;
uint32_t SleepManager::_wakeSpanMs   = 0;
void   (*SleepManager::_beforeSleep)() = nullptr;
SleepHoldFn SleepManager::_holds[SLEEP_HOLDS_MAX] = {};
size_t      SleepManager::_holdCount = 0;

// Initialize RTC data, read sleep config, and set wake deadline
void SleepManager::begin() {
  // Init RTC data on first boot (power cycle).
  if (_rtc.magic != 0xDEADBEEF) {
    _rtc.magic        = 0xDEADBEEF;
    _rtc.bootCount    = 0;
    _rtc.lastOtaCheck = 0;
  }
  _rtc.bootCount++;

  JsonObject cfg = Config::get();
  _enabled = cfg["sleep"]["enabled"] | false;
  // A dropSession left "online" without a will: wake until MQTT is back to say "sleeping".
  if (_enabled && !addHold([]() { return MQTTClient::rejoinOwed(); })) {
    Log::warn(TAG, "sleep.hold_refused owner=mqtt_rejoin");
  }

  // Register sleep shell command
  Shell::registerCommand("sleep", "Sleep config, boot count",
      [](int argc, char** argv, const ShellOutput& out) {
        char line[80];
        snprintf(line, sizeof(line), "Sleep: %s  boot #%lu",
                 SleepManager::enabled() ? "enabled" : "disabled",
                 (unsigned long)SleepManager::bootCount());
        out(line);
        if (SleepManager::enabled()) {
          JsonObject cfg = Config::get();
          uint32_t sleepS = cfg["sleep"]["sleep_s"] | 300;
          uint32_t wakeS  = sleepWakeSpanMs(cfg["sleep"]["wake_s"] | 30u) / 1000;
          snprintf(line, sizeof(line), "  wake %lus  sleep %lus", (unsigned long)wakeS, (unsigned long)sleepS);
          out(line);
          time_t lastOta = SleepManager::lastOtaCheck();
          if (lastOta > 0) {
            snprintf(line, sizeof(line), "  last OTA check: %ld", (long)lastOta);
            out(line);
          }
        }
      });

  if (!_enabled) return;

  uint32_t sleepS = cfg["sleep"]["sleep_s"] | 300;
  uint32_t wakeS  = cfg["sleep"]["wake_s"]  | 30u;

  if (sleepS < 10)  sleepS = 10;   // minimum 10s sleep

  _sleepUs    = (uint64_t)sleepS * 1000000ULL;
  _wakeSpanMs = sleepWakeSpanMs(wakeS);
  _wakeStart  = millis();
  if (wakeS > SLEEP_WAKE_S_MAX) {
    Log::kvf(TAG, "sleep.wake_clamped wake_s=%lu max=%lu",
             (unsigned long)wakeS, (unsigned long)SLEEP_WAKE_S_MAX);
  }

  Log::kvf(TAG, "sleep.enabled awake_s=%lu sleep_s=%lu boot=%lu",
           (unsigned long)(_wakeSpanMs / 1000), (unsigned long)sleepS, (unsigned long)_rtc.bootCount);
}

// Enter deep sleep when the wake deadline has passed, no pending OTA image
// still waits for its confirm (sleepHeldForOta) and no module hold is on.
void SleepManager::loop() {
  if (!_enabled) return;
  if (!sleepWakeDone(millis(), _wakeStart, _wakeSpanMs)) return;

  if (heldForOta()) return;
  if (heldByModule()) return;
  gracefulShutdown();
}

bool SleepManager::addHold(SleepHoldFn fn) {
  return sleepHoldAdd(_holds, _holdCount, SLEEP_HOLDS_MAX, fn);
}

// True while a registered hook keeps the timed sleep off. Logs each edge.
bool SleepManager::heldByModule() {
  static bool heldLogged = false;
  const bool held = sleepHeldByAny(_holds, _holdCount);
  if (held != heldLogged) {
    Log::kvf(TAG, "sleep.state_change from=%s to=%s reason=module_hold",
             held ? "awake" : "held", held ? "held" : "awake");
    heldLogged = held;
  }
  return held;
}

// True while a pending OTA image still waits for its confirm (sleepHeldForOta)
bool SleepManager::heldForOta() {
  static bool heldLogged = false;
  bool pending = false;
  if (sleepHeldForOtaNow<OTAUpdate>(millis(), OTAUpdate::confirmGateMs(), pending)) {
    if (!heldLogged) {
      Log::kvf(TAG, "sleep.state_change from=awake to=held reason=ota_pending max_uptime_s=%lu",
               (unsigned long)((OTAUpdate::confirmGateMs() + SLEEP_OTA_GRACE_MS) / 1000));
      heldLogged = true;
    }
    return true;
  }
  if (pending) Log::kvfw(TAG, "sleep.ota_unconfirmed action=sleep result=rollback_at_wake");
  return false;
}

// Return whether deep sleep mode is enabled
bool SleepManager::enabled() {
  return _enabled;
}

// Return the number of boots since last power cycle
uint32_t SleepManager::bootCount() {
  return _rtc.bootCount;
}

// Return the RTC-persisted timestamp of the last OTA check
time_t SleepManager::lastOtaCheck() {
  return _rtc.lastOtaCheck;
}

// Store the last OTA check timestamp in RTC memory
void SleepManager::setLastOtaCheck(time_t t) {
  _rtc.lastOtaCheck = t;
}

bool SleepManager::shuttingDown() {
  return _shuttingDown;
}

// Sleep for sleepS right away, whatever sleep.enabled says (UPS mode).
// Held like loop() while a pending OTA image waits for its confirm.
bool SleepManager::sleepNow(uint32_t sleepS) {
  if (heldForOta()) return false;
  if (sleepS < 10) sleepS = 10;
  _sleepUs = (uint64_t)sleepS * 1000000ULL;
  gracefulShutdown();
  return true;
}

// Register the pre-sleep hook
void SleepManager::onBeforeSleep(void (*fn)()) {
  _beforeSleep = fn;
}

// Flush MQTT, disconnect WiFi, and enter deep sleep
void SleepManager::gracefulShutdown() {
  _shuttingDown = true;
  Log::info(TAG, "sleep.shutdown_start");

  // Publish sleep status and flush the MQTT queue.
  if (MQTTClient::connected()) {
    JsonObject cfg     = Config::get();
    const char* prefix = cfg["mqtt"]["topic_prefix"] | "thesada/node";
    char topic[MQTT_TOPIC_CAP];
    if (MQTTClient::formatTopic(topic, sizeof(topic), "%s/status", prefix)) {
      MQTTClient::publish(topic, "sleeping");
    }

    // Give PubSubClient time to send the queued messages.
    for (int i = 0; i < 20; i++) {
      MQTTClient::loop();
      delay(50);
    }
  }

  // Disconnect WiFi cleanly.
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  if (_beforeSleep) _beforeSleep();

  // Configure wake source: RTC timer.
  esp_sleep_enable_timer_wakeup(_sleepUs);

  Log::info(TAG, "sleep.enter");
  delay(100);  // let serial flush

  esp_deep_sleep_start();
  // Does not return - next boot starts from setup().
}
