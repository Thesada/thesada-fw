// thesada-fw - UpsMode.h
// power.ups: mains (VBUS) watch, on-battery and restored alerts, and the
// low-battery read / publish / deep sleep cycle. Decisions in ups_policy.h.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Arduino.h>

class UpsMode {
public:
  // Read power.ups and the persisted state. Called by PowerManager::begin.
  // in: none. out: none.
  static void begin();

  // Poll VBUS once a second and run the low-battery cycle. Main loop only.
  // in: none. out: none. May not return (deep sleep).
  static void loop();

  // Record battery in NVS before a reserve power-off, so the next boot with
  // VBUS raises power_restored. A failed save is retried on each later call.
  // in: none. out: none. With UPS off it only retries a failed save.
  static void persistBattery();

  // in: none. out: "off", "mains", "battery" or "low".
  static const char* stateName();
};
