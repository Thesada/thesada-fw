// thesada-fw - TelegramModule.h
// Telegram Bot API and webhook.url sender for Lua alert rules. send() publishes
// EventBus ("alert") at once, chat and webhook sends queue for loop().
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "psram_static.h"
#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <Module.h>
#include <telegram_send_policy.h>
#include <http_fetch_policy.h>

// lastError() outlives stop() and a DNS miss inside connect(): a send clears it first.
class TelegramTlsClient : public WiFiClientSecure {
public:
  void clearLastError() { if (sslclient) sslclient->last_error = 0; }
};

class TelegramModule : public Module {
public:
  void begin() override;
  void loop() override;
  const char* name() override { return "TelegramModule"; }
  const char* configKey() override { return "telegram"; }
  void status(const ShellOutput& out) override;

  static bool send(const char* message, const char* code = "telegram", const char* severity = "warn");
  static bool sendTo(const char* chatId, const char* message);

private:
  static bool _deliverTo(const char* chatId, const char* message, TelegramOutcome& o);
  static void _deliverAll(const char* message, TelegramOutcome& o);
  static void _latch(const TelegramOutcome& o);
  static void _publishStatus();
  static bool _enqueue(const char* chatId, const char* message);
  static void _runProbe();
  static bool _wantsYield(const char* chat);

  // telegram.test: one getMe on the send path, latched for telegram.last.
  struct Probe {
    uint32_t id;
    bool     yield, yielded, mqttBefore, done;
    int      http, tlsErr;
    uint32_t maxBefore, freeBefore, minDuring, maxAfter, psramFree, ms, hwmBefore, loopHwm;
  };
  static Probe _probe;
  static bool  _probeQueued;

  // Last queue item's result, retained on <prefix>/status/telegram.
  static TelegramOutcome _last;
  static bool            _lastDirty;
  static bool            _lastFailed;
  static uint32_t        _seq;
  static uint32_t        _lastUptimeS;  // uptime when _last's item ended
  static TlsPinWait      _pinWait;      // queue waits for another owner's TLS pin
  static bool            _holdOpen;     // MQTT stays down for the next queued item

  // Loop task only: Lua, the shell and rules all run there.
  static constexpr uint8_t QUEUE_LEN = 4;
  struct Pending { char chat[24]; char msg[512]; };
  static PsramArray<Pending, QUEUE_LEN> _queue;
  static uint8_t _head;
  static uint8_t _queued;

  static bool _ready;
  // Telegram Bot API client - CA-verified against the Telegram API root
  // (see telegram_ca_progmem.h). stop() frees each session, a send builds a new one.
  static TelegramTlsClient _secClient;
  // PEM CA root kept live for the lifetime of _secClient: setCACert()
  // stores the pointer, not a copy, so the buffer must outlive every
  // handshake. Loaded once in begin().
  static String _caCert;
  // Separate client for the optional user-configured HTTPS webhook.
  // Verified against /webhook-ca.crt when the operator uploads one;
  // otherwise unverified - the endpoint is arbitrary (possibly
  // self-signed or internal), so it cannot be forced to chain to the
  // Telegram CA. Also single-instance.
  static WiFiClientSecure _webhookClient;
  // PEM CA for the webhook client - same pointer-lifetime contract as
  // _caCert. Empty = no /webhook-ca.crt uploaded, client stays insecure.
  static String _webhookCaCert;
};
