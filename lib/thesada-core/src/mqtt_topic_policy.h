// thesada-fw - mqtt_topic_policy.h
// Pure topic and broker-host copies: what does not fit is refused, never clipped.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// MQTTClient's broker host buffer, NUL included. Enrollment stores no longer host.
#define MQTT_BROKER_HOST_CAP 96

// in: host, cap. out: true when host and its NUL fit cap bytes.
inline bool mqttHostFits(const char* host, size_t cap) {
  return host && strnlen(host, cap) < cap;
}

// Copy host into out[cap] only when all of it fits. out: false when it does
// not, and out keeps what it held, so a reinit keeps the previous broker.
inline bool mqttHostCopy(char* out, size_t cap, const char* host) {
  if (!out || !mqttHostFits(host, cap)) return false;
  memcpy(out, host, strlen(host) + 1);
  return true;
}

// Format a topic into out[cap]. out: true when it fitted, else out holds ""
// so a caller that skips the check has no clipped topic to publish.
inline bool mqttTopicVfmt(char* out, size_t cap, const char* fmt, va_list ap) {
  if (!out || cap == 0) return false;
  if (!fmt) { out[0] = '\0'; return false; }
  // Forwarded va_list, va_start'd by the caller. The linux analyser cannot see that.
  // NOLINTNEXTLINE(clang-analyzer-valist.Uninitialized)
  int n = vsnprintf(out, cap, fmt, ap);
  if (n <= 0 || (size_t)n >= cap) { out[0] = '\0'; return false; }
  return true;
}

inline bool mqttTopicFmt(char* out, size_t cap, const char* fmt, ...)  // NOLINT(cert-dcl50-cpp): printf wrapper
    __attribute__((format(printf, 3, 4)));

inline bool mqttTopicFmt(char* out, size_t cap, const char* fmt, ...) {  // NOLINT(cert-dcl50-cpp): printf wrapper
  va_list ap;
  va_start(ap, fmt);
  bool fit = mqttTopicVfmt(out, cap, fmt, ap);
  va_end(ap);
  return fit;
}

// in: topic, cap. out: true for a non-empty topic that fits cap with its NUL,
// so a copy into a cap-byte slot is checked first rather than clipped.
inline bool mqttTopicFits(const char* topic, size_t cap) {
  return topic && *topic && strnlen(topic, cap) < cap;
}

// Released 26.11.1 built HA discovery uids in 48 bytes, so a long slug clipped.
#define HA_LEGACY_UID_CAP 48

// in: uid as built now. out: true when 26.11.1 clipped it, legacy then holds
// the uid that release published under, else legacy is "".
inline bool haLegacyUid(char* legacy, size_t cap, const char* uid) {
  if (!legacy || cap == 0) return false;
  legacy[0] = '\0';
  if (!uid || strnlen(uid, cap) < cap) return false;
  memcpy(legacy, uid, cap - 1);
  legacy[cap - 1] = '\0';
  return true;
}

// in: topic. out: true for one that ends in "/alert", the app alert channel.
inline bool mqttTopicIsAlert(const char* topic) {
  static const char kTail[] = "/alert";
  if (!topic) return false;
  const size_t n = strlen(topic), t = sizeof(kTail) - 1;
  return n >= t && strcmp(topic + n - t, kTail) == 0;
}

// in: topic. out: true for one that ends in "/status/ota", the OTA check result.
inline bool mqttTopicIsOtaStatus(const char* topic) {
  static const char kTail[] = "/status/ota";
  if (!topic) return false;
  const size_t n = strlen(topic), t = sizeof(kTail) - 1;
  return n >= t && strcmp(topic + n - t, kTail) == 0;
}

// Keep only the valid alert and status/ota entries of a ring of cap slots,
// in order, packed from head. Msg: char topic[], bool valid. in: ring, cap, head, tail, count
// (tail and count updated, head kept). out: entries dropped.
template <typename Msg>
inline unsigned mqttQueueKeepAlerts(Msg* q, unsigned cap, uint8_t head, uint8_t& tail,
                                    uint8_t& count) {
  if (!q || cap == 0) return 0;
  unsigned kept = 0;
  for (unsigned i = 0; i < count; ++i) {
    Msg& m = q[(head + i) % cap];
    if (!m.valid || !(mqttTopicIsAlert(m.topic) || mqttTopicIsOtaStatus(m.topic))) continue;
    const unsigned w = (head + kept) % cap;
    if (&q[w] != &m) q[w] = m;
    ++kept;
  }
  for (unsigned i = kept; i < count; ++i) q[(head + i) % cap].valid = false;
  const unsigned dropped = count - kept;
  count = (uint8_t)kept;
  tail  = (uint8_t)((head + kept) % cap);
  return dropped;
}

// Paced extra heap stats behind waiting messages would make drop-oldest evict a queued alert.
// in: pacing interval ms (0 = off), messages queued before the round. out: skip them.
inline bool mqttHeapExtrasSkip(uint32_t minIntervalMs, unsigned queued) {
  return minIntervalMs > 0 && queued > 0;
}
