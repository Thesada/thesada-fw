// thesada-fw - config_wifi_policy.h
// Station networks a config write may hold. Each SSID's password lives under
// one NVS key (secretWifiKey), so two networks on one key share a password.
// Pure, host-testable.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <string.h>
#include <ArduinoJson.h>
#include "secret_keymap.h"

// in: config root, network index. out: its NVS password key in key, false
// when the entry has no string ssid.
inline bool configWifiKeyAt(JsonArrayConst nets, size_t i, char* key, size_t cap) {
  JsonVariantConst ssid = nets[i]["ssid"];
  if (!ssid.is<const char*>()) return false;
  const int n = secretWifiKey(ssid.as<const char*>(), key, cap);
  return n > 0 && (size_t)n < cap;
}

// in: config root, key. out: true when two networks share key.
inline bool configWifiKeyDuplicated(JsonVariantConst root, const char* key) {
  JsonArrayConst nets = root["wifi"]["networks"].as<JsonArrayConst>();
  unsigned seen = 0;
  for (size_t i = 0; i < nets.size(); i++) {
    char k[16];
    if (configWifiKeyAt(nets, i, k, sizeof(k)) && strcmp(k, key) == 0 && ++seen > 1) return true;
  }
  return false;
}

// Refuse a write that adds two networks on one key: the same SSID twice, or
// two SSIDs whose 24-bit key collides. A duplicate the live doc already holds
// does not block other edits, so a device that has one stays configurable.
// in: staged root, live root. out: true with the later entry's index in *at.
inline bool configWifiDupNew(JsonVariantConst staged, JsonVariantConst live, int* at) {
  JsonArrayConst nets = staged["wifi"]["networks"].as<JsonArrayConst>();
  for (size_t i = 1; i < nets.size(); i++) {
    char ki[16];
    if (!configWifiKeyAt(nets, i, ki, sizeof(ki))) continue;
    for (size_t j = 0; j < i; j++) {
      char kj[16];
      if (!configWifiKeyAt(nets, j, kj, sizeof(kj)) || strcmp(ki, kj) != 0) continue;
      if (configWifiKeyDuplicated(live, ki)) break;
      if (at) *at = (int)i;
      return true;
    }
  }
  return false;
}

enum WifiPowerSave : uint8_t { WIFI_POWER_SAVE_NONE = 0, WIFI_POWER_SAVE_MIN = 1, WIFI_POWER_SAVE_MAX = 2 };

// wifi.power_save: "none", "min_modem" (core default on the S3) or "max_modem".
// in: config text, out flag for a known value. out: the mode, min_modem when unknown.
inline WifiPowerSave wifiPowerSaveMode(const char* v, bool* known) {
  if (known) *known = true;
  if (v && strcmp(v, "none") == 0) return WIFI_POWER_SAVE_NONE;
  if (v && strcmp(v, "max_modem") == 0) return WIFI_POWER_SAVE_MAX;
  if (known) *known = v && strcmp(v, "min_modem") == 0;
  return WIFI_POWER_SAVE_MIN;
}
