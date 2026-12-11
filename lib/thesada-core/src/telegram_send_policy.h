// thesada-fw - telegram_send_policy.h
// Pure Telegram send decisions: the gate before a POST, one queue item's outcome,
// its status/telegram JSON, and when a failure raises the crit telegram_failed alert.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum TelegramReason : uint8_t {
  TG_OK = 0,
  TG_SKIP_WIFI_DOWN,
  TG_SKIP_HEAP_LOW,
  TG_SKIP_NO_TOKEN,
  TG_SKIP_BAD_CHAT,
  TG_SKIP_DNS,
  TG_SKIP_NO_CHATS,
  TG_FAIL_HTTP,      // the server answered, not 200, or not HTTP
  TG_FAIL_TLS,       // connect or handshake failed, tls_err holds the code
  TG_FAIL_NO_REPLY,  // no status line: deadline passed or the peer closed
};

// boundedPost results below zero. Under TG_POST_CONNECT, tls_err -1 is a failed TCP connect
// or a handshake past TELEGRAM_HANDSHAKE_S, 0 a DNS miss inside connect().
static const int TG_POST_CONNECT   = -1;
static const int TG_POST_NO_REPLY  = -2;
static const int TG_POST_BAD_REPLY = -3;

// out: the log and JSON name of a reason.
inline const char* telegramReasonName(TelegramReason r) {
  switch (r) {
    case TG_OK:             return "none";
    case TG_SKIP_WIFI_DOWN: return "wifi_down";
    case TG_SKIP_HEAP_LOW:  return "heap_low";
    case TG_SKIP_NO_TOKEN:  return "no_bot_token";
    case TG_SKIP_BAD_CHAT:  return "bad_chat_id";
    case TG_SKIP_DNS:       return "dns";
    case TG_SKIP_NO_CHATS:  return "no_chats";
    case TG_FAIL_HTTP:      return "http";
    case TG_FAIL_TLS:       return "tls";
    case TG_FAIL_NO_REPLY:  return "no_reply";
  }
  return "unknown";
}

// Checks before a POST. in: wifi up, free internal heap, floor (0 = off), token set.
// out: TG_OK to send, else the skip reason.
inline TelegramReason telegramGate(bool wifiUp, uint32_t freeHeap, uint32_t floorBytes, bool hasToken) {
  if (!wifiUp) return TG_SKIP_WIFI_DOWN;
  if (floorBytes > 0 && freeHeap < floorBytes) return TG_SKIP_HEAP_LOW;
  if (!hasToken) return TG_SKIP_NO_TOKEN;
  return TG_OK;
}

// in: this item yielded MQTT, items still queued after it. out: keep the hold for the next one,
// so a burst costs one drop and one reconnect.
inline bool telegramKeepHold(bool yielded, size_t queuedAfter) { return yielded && queuedAfter > 0; }

// Drop MQTT only for a TLS POST that will run. in: wifi up, token set, chats, https webhook set.
inline bool telegramWantsYield(bool wifiUp, bool hasToken, size_t chats, bool webhookTls) {
  return wifiUp && ((hasToken && chats > 0) || webhookTls);
}

// in: boundedPost result (HTTP status or TG_POST_*). out: TG_OK or the failure.
inline TelegramReason telegramPostReason(int status) {
  if (status == 200) return TG_OK;
  if (status == TG_POST_CONNECT) return TG_FAIL_TLS;
  if (status == TG_POST_NO_REPLY) return TG_FAIL_NO_REPLY;
  return TG_FAIL_HTTP;
}

// One queue item over all its chats.
struct TelegramOutcome {
  uint32_t       seq;      // item number since boot
  uint8_t        sent;
  uint8_t        failed;   // POST tried and not 200
  uint8_t        skipped;  // gate or config said no
  int            status;   // last failed POST's status, 200 when all sent, else 0
  int            tlsErr;   // code of the last TLS failure, 0 if none
  TelegramReason reason;   // last failure or skip
};

// Count one chat's result into the item. in: outcome, reason, status, tls error. out: none.
inline void telegramCount(TelegramOutcome& o, TelegramReason r, int status, int tlsErr) {
  if (r == TG_OK) {
    if (o.sent < 255) o.sent++;
    if (o.failed == 0 && o.skipped == 0) o.status = 200;
    return;
  }
  const bool skip = r == TG_SKIP_WIFI_DOWN || r == TG_SKIP_HEAP_LOW || r == TG_SKIP_NO_TOKEN ||
                    r == TG_SKIP_BAD_CHAT || r == TG_SKIP_DNS || r == TG_SKIP_NO_CHATS;
  if (skip) {
    if (o.skipped < 255) o.skipped++;
    if (o.status == 200) o.status = 0;
  } else {
    if (o.failed < 255) o.failed++;
    o.status = status;
    if (r == TG_FAIL_TLS) o.tlsErr = tlsErr;
  }
  o.reason = r;
}

// out: every configured chat got the message.
inline bool telegramOutcomeOk(const TelegramOutcome& o) {
  return o.sent > 0 && o.failed == 0 && o.skipped == 0;
}

// A chat was meant to get it and did not. No chats configured is not a failure.
inline bool telegramOutcomeFailed(const TelegramOutcome& o) {
  return o.failed > 0 || (o.skipped > 0 && o.reason != TG_SKIP_NO_CHATS);
}

// Crit telegram_failed once per break: the first failed item after boot or after an ok one.
// An item neither ok nor failed (no chats) leaves the latch. in/out: last failed. out: raise now.
inline bool telegramLatch(bool& lastFailed, const TelegramOutcome& o) {
  const bool failed = telegramOutcomeFailed(o);
  if (!failed && !telegramOutcomeOk(o)) return false;
  const bool raise = failed && !lastFailed;
  lastFailed       = failed;
  return raise;
}

// status/telegram payload. in: outcome, uptime s, buffer. out: bytes written, 0 if it did not fit.
inline size_t telegramStatusJson(const TelegramOutcome& o, uint32_t uptimeS, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  const int n = snprintf(out, cap,
                         "{\"ok\":%s,\"seq\":%lu,\"sent\":%u,\"failed\":%u,\"skipped\":%u,"
                         "\"status\":%d,\"tls_err\":%d,\"reason\":\"%s\",\"uptime_s\":%lu}",
                         telegramOutcomeOk(o) ? "true" : "false", (unsigned long)o.seq,
                         (unsigned)o.sent, (unsigned)o.failed, (unsigned)o.skipped, o.status,
                         o.tlsErr, telegramReasonName(o.reason), (unsigned long)uptimeS);
  if (n < 0 || (size_t)n >= cap) {
    out[0] = '\0';
    return 0;
  }
  return (size_t)n;
}
