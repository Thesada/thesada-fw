// thesada-fw - BatteryModule.cpp
// SPDX-License-Identifier: GPL-3.0-only
#include <thesada_config.h>
#include "BatteryModule.h"
#include <Config.h>
#include <EventBus.h>
#include <MQTTClient.h>
#include <Log.h>
#include <Shell.h>
#include <SensorRegistry.h>
#include <PowerManager.h>
#include <ArduinoJson.h>
#include <json_payload_policy.h>
#include <ModuleRegistry.h>

static const char* TAG = "Battery";

// Load battery config and publish initial state if PMU is available
void BatteryModule::begin() {
  if (!PowerManager::isPmuOk()) {
    Log::error(TAG, "battery.disabled reason=pmu_unavailable");
    return;
  }

  JsonObject cfg = Config::get();
  _intervalMs    = (uint32_t)(cfg["battery"]["interval_s"] | 60) * 1000;

  Log::kvf(TAG, "battery.ready interval_s=%lu", (unsigned long)(_intervalMs / 1000));

  // UPS mode asks for one reading per low-battery wake: due on the next loop.
  EventBus::subscribe("sensors.read", [this](JsonObject) { _lastRead = millis() - _intervalMs; });

  // Register under the unified `sensors` CLI. Use `sensors battery`.
  SensorRegistry::add("battery", "voltage, percent, charging state (PMU)",
    [](const ShellOutput& out, void* /*ctx*/) {
      if (!PowerManager::isPmuOk())         { out("  PMU not available"); return; }
      if (!PowerManager::isBatteryPresent()) { out("  not detected"); return; }
      char line[64];
      snprintf(line, sizeof(line), "  voltage:  %.2f V",    PowerManager::getVoltage());
      out(line);
      snprintf(line, sizeof(line), "  percent:  %d %%",     PowerManager::getPercent());
      out(line);
      snprintf(line, sizeof(line), "  state:    %s",
               PowerManager::isCharging() ? "charging" : "discharging");
      out(line);
    }, nullptr, true);

  // Publish initial state immediately on boot.
  readAndPublish();
}

// Periodically read and publish battery status at the configured interval
void BatteryModule::loop() {
  if (!PowerManager::isPmuOk()) return;

  uint32_t now = millis();
  if (now - _lastRead >= _intervalMs) {
    _lastRead = now;
    readAndPublish();
  }
}

// Read battery voltage/percent/charging state and publish via MQTT and EventBus
void BatteryModule::readAndPublish() {
  float voltage  = PowerManager::getVoltage();
  int   percent  = PowerManager::getPercent();
  bool  charging = PowerManager::isCharging();
  bool  present  = PowerManager::isBatteryPresent();

  JsonDocument doc;
  doc["present"]    = present;
  doc["voltage_v"]  = present ? (float)(roundf(voltage * 100.0f) / 100.0f) : 0.0f;
  doc["percent"]    = present ? percent : -1;
  doc["charging"]   = charging;
  doc["vbus"]       = PowerManager::vbusPresent();

  // MQTT publish
  JsonObject cfg     = Config::get();
  const char* prefix = cfg["mqtt"]["topic_prefix"] | "thesada/node";

  // Per-sensor topics for HA discovery
  if (present) {
    char perTopic[MQTT_TOPIC_CAP], val[16];
    if (MQTTClient::formatTopic(perTopic, sizeof(perTopic), "%s/sensor/battery/percent", prefix)) {
      snprintf(val, sizeof(val), "%d", percent);
      MQTTClient::publish(perTopic, val);
    }

    if (MQTTClient::formatTopic(perTopic, sizeof(perTopic), "%s/sensor/battery/voltage", prefix)) {
      snprintf(val, sizeof(val), "%.2f", voltage);
      MQTTClient::publish(perTopic, val);
    }

    if (MQTTClient::formatTopic(perTopic, sizeof(perTopic), "%s/sensor/battery/charging", prefix))
      MQTTClient::publish(perTopic, charging ? "Charging" : "Discharging");
  }

  // Combined JSON topic (for Lua EventBus, backwards compat)
  char topic[MQTT_TOPIC_CAP];
  if (MQTTClient::formatTopic(topic, sizeof(topic), "%s/sensor/battery", prefix)) {
    char payload[128];
    if (jsonSerializeWhole(doc, payload, sizeof(payload)) > 0) {
      MQTTClient::publish(topic, payload);
    } else {
      Log::kvfw(TAG, "battery.publish_skipped reason=payload_too_large bytes=%u cap=%u",
                (unsigned)measureJson(doc), (unsigned)sizeof(payload));
    }
  }

  // EventBus - Lua rules read it for low-battery alerts
  EventBus::publish("battery", doc.as<JsonObject>());

  // Log summary
  if (present) {
    Log::kvf(TAG, "battery.reading volts=%.2f pct=%d state=%s",
             voltage, percent, charging ? "charging" : "discharging");
  } else {
    Log::warn(TAG, "battery.not_detected");
  }
}

// Report battery status for module.status command
void BatteryModule::status(const ShellOutput& out) {
  char line[96];
  snprintf(line, sizeof(line), "pmu=%s  present=%s  %.2fV %d%% %s",
           PowerManager::isPmuOk() ? "ok" : "fail",
           PowerManager::isBatteryPresent() ? "yes" : "no",
           PowerManager::getVoltage(), PowerManager::getPercent(),
           PowerManager::isCharging() ? "CHG" : "DSG");
  out(line);
}

// Run battery self-test checks
void BatteryModule::selftest(const ShellOutput& out) {
  if (!PowerManager::isPmuOk()) { out("[WARN] PMU not available"); return; }
  if (PowerManager::isBatteryPresent()) {
    char line[64];
    snprintf(line, sizeof(line), "[PASS] Battery: %.2fV %d%% %s",
             PowerManager::getVoltage(), PowerManager::getPercent(),
             PowerManager::isCharging() ? "charging" : "discharging");
    out(line);
  } else {
    out("[WARN] Battery not detected");
  }
}

#ifdef ENABLE_BATTERY
MODULE_REGISTER(BatteryModule, PRIORITY_SENSOR)
#endif
