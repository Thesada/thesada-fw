// thesada-fw - main.cpp
// Boot sequence: Config -> Network -> MQTT -> OTA -> Shell -> modules.
// Network priority: WiFi -> AP fallback.
// If WiFi is down, CellularModule (PRIORITY_NETWORK) handles cellular fallback.
// SPDX-License-Identifier: GPL-3.0-only

#include <Arduino.h>
#include <esp_task_wdt.h>
#include <esp_log.h>
#include <esp_system.h>
#include <rom/rtc.h>
#include <soc/soc_caps.h>
#include "thesada_config.h"
#include <Config.h>
#include <EventBus.h>
#include <Identity.h>
#include <Enroll.h>
#include <ModuleRegistry.h>
#include <WiFiManager.h>
#include <MQTTClient.h>
#include <OTAUpdate.h>
#include <Shell.h>
#include <Log.h>
#include <Console.h>
#include <SleepManager.h>
#include <HeartbeatLED.h>
#include <boot_wait_policy.h>
#include <tls_alloc_policy.h>
#include <TlsHeal.h>
#include <AllocStats.h>
#include <mbedtls/platform.h>
#ifdef ENABLE_CELLULAR
#include <Cellular.h>
#endif

// Emit a single line at cold boot summarising why the chip restarted.
// Helps debrief outages: pairs esp_reset_reason() with
// per-core rtc_get_reset_reason() (legacy ROM API; covers panic faults
// that the unified API maps to ESP_RST_PANIC) and a persistent brownout
// counter in NVS namespace "boot" key "brownout_n". The counter only
// ever increments, never resets - rolling baseline for field units.
static void logBootCause() {
  esp_reset_reason_t reason = esp_reset_reason();
  const char* reasonStr;
  switch (reason) {
    case ESP_RST_POWERON:   reasonStr = "power_on"; break;
    case ESP_RST_EXT:       reasonStr = "external_pin"; break;
    case ESP_RST_SW:        reasonStr = "sw"; break;
    case ESP_RST_PANIC:     reasonStr = "panic"; break;
    case ESP_RST_INT_WDT:   reasonStr = "int_wdt"; break;
    case ESP_RST_TASK_WDT:  reasonStr = "task_wdt"; break;
    case ESP_RST_WDT:       reasonStr = "wdt"; break;
    case ESP_RST_DEEPSLEEP: reasonStr = "deep_sleep_wake"; break;
    case ESP_RST_BROWNOUT:  reasonStr = "brownout"; break;
    case ESP_RST_SDIO:      reasonStr = "sdio"; break;
    default:                reasonStr = "unknown"; break;
  }

  uint32_t brownouts = 0;
  uint32_t crashes = OTAUpdate::recordBootStreak((int)reason, &brownouts);

  int rtc0 = (int)rtc_get_reset_reason(0);
#if SOC_CPU_CORES_NUM > 1
  int rtc1 = (int)rtc_get_reset_reason(1);
#else
  int rtc1 = -1;
#endif

  Log::kvf("Boot", "boot.reset_info reason=%s code=%d rtc_core0=%d rtc_core1=%d brownout_total=%lu crash_streak=%lu",
           reasonStr, (int)reason, rtc0, rtc1, (unsigned long)brownouts,
           (unsigned long)crashes);
}

// Return true if WiFi (or the AP fallback) reports a usable link
static bool networkConnected() {
  return WiFiManager::connected();
}

// Return true if any OTA-capable transport is up. Wider than
// networkConnected(): includes the cellular path so OTAUpdate::loop()
// still ticks when WiFi is down and the modem holds the link.
static bool otaTransportUp() {
  if (networkConnected()) return true;
#ifdef ENABLE_CELLULAR
  if (Cellular::connected()) return true;
#endif
  return false;
}

// Core statics aren't ModuleRegistry modules, so they carry their own
// <key>.enabled gate here (default on). wifi.enabled:false forces cellular.
static bool _wifiEnabled      = true;
static bool _mqttEnabled      = true;
static bool _otaEnabled       = true;
static bool _heartbeatEnabled = true;

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  // Bounded wait when no host reads: 0 cut every line past the 256 B buffer,
  // an unbounded write starves the task watchdog.
  Serial.setTxTimeoutMs(50);
#endif
  logBootCause();
  OTAUpdate::rollbackIfCrashLoop();
  // Don't block waiting for serial - CDC boards hang here without USB host
  uint32_t serialWait = millis();
  while (!Serial && millis() - serialWait < 3000) delay(10);
  Console::begin();

  // Task watchdog: reboot if loop() doesn't feed within 30 s. Every setup()
  // wait below feeds per bounded step (Watchdog::waitStep), never globally.
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  // IDF 5 pre-initializes TWDT; reconfigure drops idle tasks not in the
  // mask, so keep the CPU0 idle watch core 2 kept from sdkconfig.
  esp_task_wdt_config_t wdt_cfg = {
    .timeout_ms = TASK_WDT_TIMEOUT_MS,
    .idle_core_mask = 1 << 0,
    .trigger_panic = true,
  };
  esp_task_wdt_reconfigure(&wdt_cfg);
#else
  esp_task_wdt_init(TASK_WDT_TIMEOUT_MS / 1000, true);
#endif
  esp_task_wdt_add(NULL);

  Log::info("Boot", "boot.start fw=thesada-fw version=" FIRMWARE_VERSION " built=\"" __DATE__ " " __TIME__ "\"");

  // Quiet the IDF VFS layer's "file does not exist" ERROR logs. Every
  // LittleFS.exists("/foo") for a missing file emits one, even when our
  // application code handles the not-found case immediately. Suppressing
  // the tag turns the noise off without hiding real VFS issues - real
  // mount/IO failures are reported by our own module code.
  esp_log_level_set("vfs_api", ESP_LOG_NONE);

  AllocStats::begin();
  Config::load();

  // Before any TLS: mbedTLS record buffers (2 x 16.7 KB per session) go to PSRAM
  // through plain calloc, which keeps blocks up to 4 KB internal. Next boot applies a change.
  {
    const char*    why  = nullptr;
    JsonVariantConst want = Config::get()["tls"]["psram"];
    bool           bad  = false;
    const bool     on   = tlsPsramWant(!want.isNull(), want.is<bool>(), want | true, &bad);
    if (bad) Log::warn("Boot", "tls.psram_bad_value use=true");
    const TlsAlloc mode = tlsAllocMode(on, psramFound(), &why);
#ifdef THESADA_FAULT_TLS_ALLOC
    // Bench fault build only: every PSRAM-sized mbedTLS block fails, so the heal must trip.
    if (mode == TLS_ALLOC_PSRAM) {
      mbedtls_platform_set_calloc_free(
          [](size_t n, size_t sz) -> void* { return n * sz > 4096 ? nullptr : calloc(n, sz); }, free);
    }
#else
    if (mode == TLS_ALLOC_PSRAM) mbedtls_platform_set_calloc_free(calloc, free);
#endif
    TlsHeal::begin(mode);
    Log::kvf("Boot", "tls.alloc mode=%s reason=%s", mode == TLS_ALLOC_PSRAM ? "psram" : "internal", why);
  }

  // Before any transport: a factory-fresh unit must have an identity to
  // announce itself with, and it must survive a firmware reflash.
  if (!Identity::begin()) Log::warn("Boot", "boot.identity_unavailable");

  {
    JsonObject cfg    = Config::get();
    _wifiEnabled      = cfg["wifi"]["enabled"]      | true;
    _mqttEnabled      = cfg["mqtt"]["enabled"]      | true;
    _otaEnabled       = cfg["ota"]["enabled"]       | true;
    _heartbeatEnabled = cfg["heartbeat"]["enabled"] | true;
    if (!_wifiEnabled) Log::info("Boot", "boot.wifi_disabled primary_transport=cellular");
  }

  // Without a minted identity the MQTT clientId is the shared literal, and
  // two units on it evict each other from the broker. Stay off every broker
  // path; Shell still comes up below, which is the recovery route.
  if (_mqttEnabled && !Identity::brokerNameUsable()) {
    _mqttEnabled = false;
    Log::error("Boot", "boot.mqtt_disabled reason=node_name_not_unique");
  }

  // Bring WiFi up. CellularModule registers later via PRIORITY_NETWORK
  // and handles the fallback path if WiFi never associates.
  if (_wifiEnabled && !networkConnected()) {
    WiFiManager::begin();
  }

  if (_otaEnabled && networkConnected()) {
    // OTA check BEFORE MQTT - heap is still contiguous here (~80KB max alloc).
    // After MQTT + modules load, heap fragments and a second TLS session
    // for the OTA manifest fetch can't allocate on WROOM-32 boards.
    // If an update is found, the device flashes and reboots - never reaches MQTT.
    OTAUpdate::begin();
    OTAUpdate::checkNow();  // immediate check while heap is clean
  }
  // Registers the subscription set every session resubscribes. connect() is
  // a no-op until a transport is up.
  if (_mqttEnabled) {
    // Roll back mqtt.* to last-good if a bad config rebooted us without ever
    // connecting; no-op otherwise. Must precede the first connect attempt.
    MQTTClient::rollbackIfUncommitted();
    MQTTClient::begin();
  }

  Shell::begin();
  Enroll::begin();
  if (_heartbeatEnabled) HeartbeatLED::begin();

  // All modules self-registered via MODULE_REGISTER. beginAll() sorts by priority.
  ModuleRegistry::beginAll();

  // A config schema migration that could not run reaches the app as an alert.
  // MQTT queues it until the first session.
  if (const char* why = Config::schemaAlert()) {
    JsonDocument alert;
    alert["severity"] = "warn";
    alert["code"]     = "config_schema";
    alert["message"]  = why;
    EventBus::publish("alert", alert.as<JsonObject>());
  }

  SleepManager::begin();

  Log::info("Boot", "boot.ready hint=help");
}

void loop() {
  esp_task_wdt_reset();

  // Serial shell - drain console input. Same helper is reused inside
  // long-running blocking loops (e.g. cellular registration polling) so
  // the shell stays interactive during failover bring-up.
  Shell::pumpConsole();

  // WiFi management runs even with Ethernet - keeps fallback ready
  if (_wifiEnabled) WiFiManager::loop();

  // MQTTClient::loop runs on every tick regardless of WiFi/Eth state.
  // The heap-stats trigger and other transport-agnostic work inside it
  // need to fire when cellular fallback is active even though
  // networkConnected() (WiFi/Eth-only) is false. The WiFi-specific
  // reconnect path inside loop() is no-op when WiFi is down.
  if (_mqttEnabled) MQTTClient::loop();
  MQTTClient::serviceCertReboot();
  Enroll::loop();
  OTAUpdate::confirmIfHealthy();
  if (_otaEnabled && otaTransportUp()) {
    OTAUpdate::loop();
  }

  // Drain the deferred Shell ring. Commands enqueued from non-main
  // task contexts (WS serial, future BLE/Telegram CLIs) execute here with
  // full main-loop stack instead of inside an AsyncTCP / mbedtls callback.
  Shell::loop();

  if (_heartbeatEnabled) HeartbeatLED::loop();
  ModuleRegistry::loopAll();
  SleepManager::loop();
}
