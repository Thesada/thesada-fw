// thesada-fw - module_gate_policy.h
// The config gate that decides whether a module runs, shared by the registry
// and by anything that advertises a module's output. Pure, host-tested.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <ArduinoJson.h>

// in: the module's config section, its tier (core on, optional off).
// out: true when the module runs.
inline bool moduleGateOn(JsonVariantConst section, bool core) {
  return section["enabled"] | core;
}

// in: the whole config. out: true when HA discovery advertises battery entities.
// BatteryModule is optional, so it follows the optional gate.
inline bool haBatteryDiscoveryOn(JsonVariantConst cfg) {
  return moduleGateOn(cfg["battery"], false);
}
