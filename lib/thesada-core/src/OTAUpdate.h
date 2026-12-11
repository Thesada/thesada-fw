// thesada-fw - OTAUpdate.h
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Arduino.h>
#include "ota_sig_policy.h"

class OTAUpdate {
public:
  // in: none. out: none.
  static void begin();

  // Register the optional ota.cmd_topic MQTT subscription. begin() calls it;
  // MQTTClient::begin() calls it again after resetting its table.
  static void registerCommandTopic();

  // in: none. out: none.
  static void loop();

  // Remember that a broker session came up this boot. confirmIfHealthy then
  // confirms a pending image and records this image as proven on the broker.
  static void noteMqttUp();

  // Record this boot in crash_n and brownout_n (one NVS session), consume the restart marker.
  // in: reset reason, brownout out (nullable). out: streak, or the crash limit when unread (confirm shut).
  static uint32_t recordBootStreak(int resetReason, uint32_t* brownoutsOut);

  // Restart on purpose. When the running image is valid the next boot holds
  // the crash streak instead of counting it. in: none. out: does not return.
  [[noreturn]] static void plannedRestart();

  // Reboot from the MQTT budget. Holds the streak only on a valid image that
  // has reached the broker since it was installed. out: does not return.
  [[noreturn]] static void brokerRestart();

  // If the streak is at the limit, boot the other valid image, recording a
  // valid image's release as fled. in: none. out: none; no return on a switch.
  static void rollbackIfCrashLoop();

  // Age the fled skip, record a first broker session, confirm a pending image
  // or leave it pending. Call every main-loop turn, even when loop() is skipped.
  static void confirmIfHealthy();

  // in: none. out: true while the running image is pending and not yet
  // confirmed, so the next bootloader run would roll it back.
  // How long a pending image may wait for its confirm: 15 min with a proven slot behind it, else 5.
  static uint32_t confirmGateMs();
  static bool awaitingConfirm();

  // Fetch manifest, download, verify, flash, reboot. Refuses fled releases for 24 h and http:// unless
  // ota.allow_insecure. force skips both and isNewer(). Blocks and reboots: CLI callers use triggerCheck().
  static void check(const char* manifestOverride = nullptr, bool force = false);

  // Schedule check() on the main loop so the CLI reply publishes before the reboot.
  // in: manifest URL override or nullptr, force re-flash. out: none.
  static void triggerCheck(const char* manifestOverride = nullptr, bool force = false);

  // One writer of the global Update at a time, pull OTA or /ota upload (OTA_OWNER_*). Any task.
  // in: who. out: true when who now drives Update.
  static bool claimUpdate(uint32_t who);
  // in: who. out: true when who held the claim, which is now free.
  static bool releaseUpdate(uint32_t who);

  // Boot-time check before MQTT and modules load, while the heap is contiguous.
  // out: reboots on an update, returns on none, error or OTA disabled.
  static void checkNow();

  // Signed OTA check for pull and /ota upload. Any task. out: UNCHECKED (no key, rescue),
  // DEV_UNSIGNED (dev mode), OBSERVED (no OTA_SIG_ENFORCE), else ACCEPTED or REFUSED, reason in why.
  static OtaSigVerdict verifySignature(const OtaSigFields& f, OtaSigResult* why);

  // in: none. out: true on a dev-mode build that takes unsigned images.
  static bool sigDevMode();

  // in: none. out: "off" (no key), "observe" (checked, logged) or "enforce".
  static const char* sigMode();

private:
  static bool fetchManifest(const char* url, String& version, String& binUrl, String& sha256,
                            size_t& size, OtaSigVerdict& sigVerdict, OtaSigResult& sigWhy);
  static bool applyUpdate(const String& binUrl, const String& expectedSha256, size_t expectedSize,
                          bool exactSize, bool observeSize = false);
  static bool isNewer(const char* remote, const char* local);

  static uint32_t _lastCheck;
  static uint32_t _checkIntervalMs;
  static bool     _enabled;
  static bool     _checkRequested;
  static bool     _forceRequested;
  static String   _pendingManifestUrl;
};
