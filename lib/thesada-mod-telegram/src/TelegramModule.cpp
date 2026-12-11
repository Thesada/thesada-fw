// thesada-fw - TelegramModule.cpp
// Telegram Bot API and webhook send functions. Alert rules live in Lua
// (/scripts/rules.lua, see examples/scripts/rules.lua.example).
#include <thesada_config.h>
#ifdef ENABLE_TELEGRAM
//
//   TelegramModule::send(message)          - send to all configured chat_ids
//   TelegramModule::sendTo(chatId, message) - send to a specific chat_id
// send() also publishes to EventBus("alert") for the MQTT relay.
// SPDX-License-Identifier: GPL-3.0-only
#include "TelegramModule.h"
#include <alert_payload_policy.h>
#include <Config.h>
#include <Secret.h>
#include <secret_heap.h>
#include <EventBus.h>
#include <WiFiManager.h>
#include <MQTTClient.h>
#include <Log.h>
#include <Watchdog.h>
#include <boot_wait_policy.h>
#include <http_url_policy.h>
#include <main_heap.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <LittleFS.h>
#include "telegram_ca_progmem.h"
#ifdef ENABLE_SCRIPTENGINE
#include <ScriptEngine.h>
extern "C" {
#include <lua/lua.h>
#include <lua/lualib.h>
#include <lua/lauxlib.h>
}
#endif
#include <ModuleRegistry.h>
#include <Shell.h>

static const char* TAG = "Telegram";

bool TelegramModule::_ready = false;
PsramArray<TelegramModule::Pending, TelegramModule::QUEUE_LEN> TelegramModule::_queue;
uint8_t TelegramModule::_head   = 0;
uint8_t TelegramModule::_queued = 0;
TelegramTlsClient TelegramModule::_secClient;
String TelegramModule::_caCert;
String TelegramModule::_webhookCaCert;
WiFiClientSecure TelegramModule::_webhookClient;
TelegramModule::Probe TelegramModule::_probe = {};
bool TelegramModule::_probeQueued = false;
TelegramOutcome TelegramModule::_last = {};
bool TelegramModule::_lastDirty  = false;
bool TelegramModule::_lastFailed = false;
uint32_t TelegramModule::_seq    = 0;
uint32_t   TelegramModule::_lastUptimeS = 0;
TlsPinWait TelegramModule::_pinWait     = {};
bool       TelegramModule::_holdOpen    = false;

// A probe is one POST, so it holds the MQTT reconnect as long as a send does.
static constexpr uint32_t TELEGRAM_PROBE_HOLD_MS = TELEGRAM_POST_BOUND_MS;

// ---------------------------------------------------------------------------

// Mark module as ready and log the bot token and chat count
void TelegramModule::begin() {
  _ready = true;
  // Listed every session, so a decommission sweep clears a status from before a restart.
  MQTTClient::listEverySession("status/telegram");

  JsonObject cfg    = Config::get();
  char tokenBuf[Secret::MAX_LEN];
  SecretScrub tokenScrub(tokenBuf, sizeof(tokenBuf));
  const char* token = Secret::resolve("telegram_token", cfg["telegram"]["bot_token"] | "",
                                      tokenBuf, sizeof(tokenBuf));
  JsonVariant chatIds = cfg["telegram"]["chat_ids"];
  int nChats = 0;
  if (chatIds.is<JsonArray>()) nChats = (int)chatIds.as<JsonArray>().size();
  else if (chatIds.is<JsonObject>()) nChats = (int)chatIds.as<JsonObject>().size();
  bool hasToken = strlen(token) > 0;

  // Configure both TLS clients once. Each send opens and frees its own session.
  //
  // Bot API client: CA-verified. Load the Telegram API root - LittleFS
  // /telegram-ca.crt wins (rotation without a reflash), else the baked
  // PROGMEM Go Daddy Root G2. Verified TLS replaces the old setInsecure()
  // call - that left every request open to a MITM lifting the bot token
  // out of the request URL.
  _caCert = "";
  if (LittleFS.exists("/telegram-ca.crt")) {
    File cf = LittleFS.open("/telegram-ca.crt", "r");
    if (cf) {
      _caCert = cf.readString();
      cf.close();
      Log::info(TAG, "telegram.ca_loaded path=/telegram-ca.crt");
    }
  }
  if (_caCert.isEmpty()) {
    _caCert = String(FPSTR(TELEGRAM_CA_PROGMEM));
    if (!_caCert.isEmpty()) {
      Log::warn(TAG, "telegram.ca_fallback source=progmem");
    }
  }
  if (!_caCert.isEmpty()) {
    _secClient.setCACert(_caCert.c_str());
  } else {
    // No CA at all: leave the client unconfigured so the handshake
    // fails closed. Refusing to send beats leaking the token insecurely.
    Log::error(TAG, "telegram.ca_missing sends=fail_closed");
  }
  _secClient.setConnectionTimeout(TELEGRAM_IO_MS);  // ms: TCP connect and each write
  _secClient.setHandshakeTimeout(TELEGRAM_HANDSHAKE_S);

  // Webhook client: /webhook-ca.crt on LittleFS enables verified TLS
  // (upload the endpoint's root, self-signed certs included - same
  // override pattern as /telegram-ca.crt). Without it the endpoint is
  // an arbitrary operator-chosen URL we cannot pin, so it stays
  // unverified - documented fallback, not an oversight.
  _webhookCaCert = "";
  bool webhookCaFileExists = LittleFS.exists("/webhook-ca.crt");
  if (webhookCaFileExists) {
    File wf = LittleFS.open("/webhook-ca.crt", "r");
    if (wf) {
      _webhookCaCert = wf.readString();
      wf.close();
    }
  }
  if (!_webhookCaCert.isEmpty()) {
    _webhookClient.setCACert(_webhookCaCert.c_str());
    Log::info(TAG, "telegram.webhook_ca_loaded path=/webhook-ca.crt tls=verified");
  } else {
    _webhookClient.setInsecure();
    if (webhookCaFileExists) {
      // The operator uploaded a CA expecting verified TLS; a quiet insecure
      // fallback here would misreport the security posture, so shout.
      Log::kvfw(TAG, "telegram.webhook_ca_invalid reason=unreadable tls=unverified");
    } else {
      Log::warn(TAG, "telegram.webhook_ca_missing tls=unverified");
    }
  }
  _webhookClient.setConnectionTimeout(TELEGRAM_IO_MS);
  _webhookClient.setHandshakeTimeout(TELEGRAM_HANDSHAKE_S);

  Log::kvf(TAG, "telegram.ready token=%s chats=%d", hasToken ? "yes" : "no", nChats);

  Shell::registerCommand("telegram.test",
    "getMe on the send path, no message (telegram.test [--no-yield]), then telegram.last",
    [](int argc, char** argv, const ShellOutput& out) {
      if (_probeQueued) { Shell::fail(out, "telegram.test: busy"); return; }
      const bool noYield = argc > 1 && argv[1] && strcmp(argv[1], "--no-yield") == 0;
      const uint32_t id = _probe.id + 1;
      _probe = {};
      _probe.id    = id;
      _probe.yield = !noYield;
      _probeQueued = true;
      char line[48];
      snprintf(line, sizeof(line), "queued id=%lu yield=%d", (unsigned long)id, noYield ? 0 : 1);
      out(line);
    });
  Shell::registerCommand("telegram.last", "Result of the last telegram.test",
    [](int, char**, const ShellOutput& out) {
      const Probe& p = _probe;
      char line[256];
      if (p.id == 0) { out("no probe yet"); return; }
      if (!p.done) {
        snprintf(line, sizeof(line), "id=%lu running", (unsigned long)p.id);
        out(line);
        return;
      }
      snprintf(line, sizeof(line),
               "id=%lu http=%d tls_err=%d yield=%d yielded=%d mqtt_before=%d ms=%lu "
               "max_before=%lu free_before=%lu min_during=%lu max_after=%lu psram_free=%lu hwm_before=%lu loop_hwm=%lu",
               (unsigned long)p.id, p.http, p.tlsErr, p.yield, p.yielded, p.mqttBefore,
               (unsigned long)p.ms, (unsigned long)p.maxBefore, (unsigned long)p.freeBefore,
               (unsigned long)p.minDuring, (unsigned long)p.maxAfter, (unsigned long)p.psramFree,
               (unsigned long)p.hwmBefore, (unsigned long)p.loopHwm);
      out(line);
    });

  // Register Lua bindings (Telegram.send, Telegram.broadcast)
  #ifdef ENABLE_SCRIPTENGINE
  ScriptEngine::addBindings([](lua_State* L) {
    static const luaL_Reg telegramLib[] = {
      {"send", [](lua_State* L) -> int {
        const char* chatId = luaL_checkstring(L, 1);
        const char* msg = luaL_checkstring(L, 2);
        const uint32_t t0 = millis();
        bool ok = TelegramModule::sendTo(chatId, msg);
        ScriptEngine::creditNative(millis() - t0);
        lua_pushboolean(L, ok);
        return 1;
      }},
      {"broadcast", [](lua_State* L) -> int {
        const char* msg = luaL_checkstring(L, 1);
        const char* code = luaL_optstring(L, 2, "telegram");
        const char* sev = luaL_optstring(L, 3, "warn");
        const uint32_t t0 = millis();
        bool ok = TelegramModule::send(msg, code, sev);
        ScriptEngine::creditNative(millis() - t0);
        lua_pushboolean(L, ok);
        return 1;
      }},
      {nullptr, nullptr}
    };
    luaL_newlib(L, telegramLib);
    lua_setglobal(L, "Telegram");
  });
  #endif
}

// ---------------------------------------------------------------------------

// One queued send per pass, at the loop's own shallow stack.
void TelegramModule::loop() {
  if (_lastDirty && MQTTClient::connected()) _publishStatus();
  if (!_probeQueued && _queued == 0) {
    _pinWait.waiting = false;
    return;
  }
  // Another owner's TLS session is up (enroll, net.http): ours does not fit beside it.
  const uint32_t   now  = millis();
  const TlsPinStep step = tlsPinWaitStep(_pinWait, MQTTClient::tlsPinned(), now);
  if (step == TLS_PIN_WAIT_START) {
    Log::kvf(TAG, "telegram.wait_tls_pin queued=%u probe=%d", (unsigned)_queued, _probeQueued ? 1 : 0);
  }
  if (step == TLS_PIN_WAIT_START || step == TLS_PIN_WAIT) return;
  if (step == TLS_PIN_EXPIRED) Log::kvfw(TAG, "telegram.wait_tls_pin_expired waited_ms=%lu", (unsigned long)TLS_PIN_WAIT_MS);
  if (_probeQueued) {
    _runProbe();
    _probeQueued = false;
    return;
  }
  if (_queued == 0) return;
  Pending& p = _queue[_head];
  // MQTT's TLS session and a Telegram handshake do not both fit in internal heap.
  const bool yielded = _wantsYield(p.chat) && MQTTClient::yieldTlsHeap("telegram", TELEGRAM_POST_BOUND_MS);
  if (yielded) MQTTClient::pinTlsHold();
  TelegramOutcome o = {};
  if (p.chat[0]) _deliverTo(p.chat, p.msg, o);
  else _deliverAll(p.msg, o);
  _latch(o);
  _head = (_head + 1) % QUEUE_LEN;
  _queued--;
  if (yielded) MQTTClient::unpinTlsHold();
  const bool keep = telegramKeepHold(yielded, _queued);
  if ((yielded || _holdOpen) && !keep) MQTTClient::releaseTlsHeap();
  _holdOpen = keep;
}

// ---------------------------------------------------------------------------

// Core 3 DNS is uncapped: resolve first and feed, so connect() only hits the cache.
static bool resolveFed(const char* host) {
  IPAddress ip;
  const bool ok = WiFi.hostByName(host, ip) == 1;
  Watchdog::feed();
  return ok;
}

// One POST, status line only. HTTPClient bounds inactivity, not the total, so a
// slow-drip reply could outlast the TWDT; this reads under a hard deadline.
static int boundedPost(Client& c, const char* host, uint16_t port, bool tls, const char* path,
                       const String& body) {
  if (!c.connect(host, port)) { c.stop(); Watchdog::feed(); return TG_POST_CONNECT; }
  Watchdog::feed();
  String req = String("POST ") + httpTargetLead(path) + path + " HTTP/1.1\r\nHost: " + host;
  if (port != (tls ? 443 : 80)) { req += ':'; req += String(port); }
  req += "\r\nContent-Type: application/json\r\nContent-Length: " + String(body.length()) +
         "\r\nConnection: close\r\n\r\n";
  c.print(req);
  Watchdog::feed();
  c.print(body);
  Watchdog::feed();
  char line[48];
  size_t n = 0;
  const uint32_t t0 = millis();
  while (millis() - t0 < TELEGRAM_HTTP_TIMEOUT_MS) {
    const int ch = c.read();
    if (ch < 0) {
      if (!c.connected()) break;
      delay(10);
      Watchdog::feed();
      continue;
    }
    if (ch == '\n') {
      line[n] = '\0';
      c.stop();
      const int code = httpStatusCode(line);
      return code < 0 ? TG_POST_BAD_REPLY : code;
    }
    if (ch != '\r' && n < sizeof(line) - 1) line[n++] = (char)ch;
  }
  c.stop();
  return TG_POST_NO_REPLY;
}

// One chat's POST. The gate (WiFi, heap floor after the MQTT yield, token) runs
// first, and the result is counted into o.
bool TelegramModule::_deliverTo(const char* chatId, const char* message, TelegramOutcome& o) {
  if (!chatId || strlen(chatId) == 0 || !message || strlen(message) == 0) {
    telegramCount(o, TG_SKIP_BAD_CHAT, 0, 0);
    return false;
  }
  JsonObject cfg    = Config::get();
  char tokenBuf[Secret::MAX_LEN];
  SecretScrub tokenScrub(tokenBuf, sizeof(tokenBuf));
  const char* token = Secret::resolve("telegram_token", cfg["telegram"]["bot_token"] | "",
                                      tokenBuf, sizeof(tokenBuf));
  const uint32_t freeHeap = mainHeapFree();
  const TelegramReason gate = telegramGate(WiFiManager::connected(), freeHeap,
                                           TELEGRAM_HEAP_FLOOR_BYTES, *token != '\0');
  if (gate != TG_OK) {
    Log::kvfw(TAG, "telegram.send_skipped reason=%s free_b=%lu floor_b=%d", telegramReasonName(gate),
              (unsigned long)freeHeap, (int)TELEGRAM_HEAP_FLOOR_BYTES);
    telegramCount(o, gate, 0, 0);
    return false;
  }

  char path[112];
  SecretScrub pathScrub(path, sizeof(path));
  snprintf(path, sizeof(path), "/bot%s/sendMessage", token);

  JsonDocument tdoc;
  tdoc["chat_id"] = chatId;
  tdoc["text"]    = message;
  String body;
  serializeJson(tdoc, body);

  // Frees the last session's mbedTLS buffers before the new handshake.
  _secClient.stop();
  _secClient.clearLastError();

  if (!resolveFed("api.telegram.org")) {
    Log::warn(TAG, "telegram.send_skipped reason=dns");
    telegramCount(o, TG_SKIP_DNS, 0, 0);
    return false;
  }
  int code = boundedPost(_secClient, "api.telegram.org", 443, true, path, body);
  Watchdog::feed();

  if (code == 200) {
    Log::kvf(TAG, "telegram.sent chat_id=%s", chatId);
    telegramCount(o, TG_OK, 200, 0);
    return true;
  }
  char ebuf[8];
  const int tlsErr = code == TG_POST_CONNECT ? _secClient.lastError(ebuf, sizeof(ebuf)) : 0;
  telegramCount(o, telegramPostReason(code), code, tlsErr);
  Log::kvfw(TAG, "telegram.send_failed status=%d tls_err=%d main_max=%u main_free=%u loop_hwm=%u chat_id=%s",
            code, tlsErr, (unsigned)mainHeapLargest(), (unsigned)mainHeapFree(),
            (unsigned)uxTaskGetStackHighWaterMark(nullptr), chatId);
  return false;
}

// ---------------------------------------------------------------------------

// The telegram.test probe: getMe through _secClient and boundedPost, as a send.
// Loop task only. Sends no message. The result waits in _probe for telegram.last.
void TelegramModule::_runProbe() {
  Probe& p     = _probe;
  p.mqttBefore = MQTTClient::connected();
  p.hwmBefore  = uxTaskGetStackHighWaterMark(nullptr);
  p.maxBefore  = mainHeapLargest();
  p.freeBefore = mainHeapFree();
  p.http       = 0;

  JsonObject cfg = Config::get();
  char tokenBuf[Secret::MAX_LEN];
  SecretScrub tokenScrub(tokenBuf, sizeof(tokenBuf));
  const char* token = Secret::resolve("telegram_token", cfg["telegram"]["bot_token"] | "",
                                      tokenBuf, sizeof(tokenBuf));
  char path[112];
  SecretScrub pathScrub(path, sizeof(path));
  snprintf(path, sizeof(path), "/bot%s/getMe", token);

  if (!*token) {
    p.http = -4;
  } else if (!WiFiManager::connected()) {
    p.http = -5;
  } else {
    p.yielded = p.yield && MQTTClient::yieldTlsHeap("telegram.test", TELEGRAM_PROBE_HOLD_MS);
    if (p.yielded) MQTTClient::pinTlsHold();
    const bool mon   = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
    if (!mon) Log::warn(TAG, "telegram.test_monitor_busy min_during=boot_min");
    const uint32_t t0 = millis();
    _secClient.stop();
    _secClient.clearLastError();
    if (resolveFed("api.telegram.org")) {
      p.http = boundedPost(_secClient, "api.telegram.org", 443, true, path, String("{}"));
      char ebuf[8];
      if (p.http == TG_POST_CONNECT) p.tlsErr = _secClient.lastError(ebuf, sizeof(ebuf));
    } else {
      p.http = -6;
    }
    Watchdog::feed();
    p.ms        = millis() - t0;
    p.minDuring = heap_caps_get_minimum_free_size(MAIN_HEAP_CAPS);
    if (mon) heap_caps_monitor_local_minimum_free_size_stop();
    if (p.yielded) {
      MQTTClient::unpinTlsHold();
      MQTTClient::releaseTlsHeap();
    }
  }
  p.maxAfter  = mainHeapLargest();
  p.psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  p.loopHwm   = uxTaskGetStackHighWaterMark(nullptr);
  p.done      = true;
  Log::kvf(TAG, "telegram.test_done id=%lu http=%d tls_err=%d yielded=%d ms=%lu max_before=%lu min_during=%lu",
           (unsigned long)p.id, p.http, p.tlsErr, p.yielded, (unsigned long)p.ms,
           (unsigned long)p.maxBefore, (unsigned long)p.minDuring);
}

// Keep one item's result for status/telegram. A new break raises crit telegram_failed
// on the alert path once, the next ok item re-arms it (telegramLatch). No retry.
void TelegramModule::_latch(const TelegramOutcome& item) {
  TelegramOutcome o = item;
  o.seq = ++_seq;
  Log::kvf(TAG, "telegram.item_done seq=%lu ok=%d sent=%u failed=%u skipped=%u reason=%s status=%d tls_err=%d",
           (unsigned long)o.seq, telegramOutcomeOk(o) ? 1 : 0, (unsigned)o.sent, (unsigned)o.failed,
           (unsigned)o.skipped, telegramReasonName(o.reason), o.status, o.tlsErr);
  if (telegramLatch(_lastFailed, o)) {
    char msg[128];
    snprintf(msg, sizeof(msg), "Telegram delivery failed: reason=%s status=%d tls_err=%d sent=%u failed=%u",
             telegramReasonName(o.reason), o.status, o.tlsErr, (unsigned)o.sent,
             (unsigned)(o.failed + o.skipped));
    JsonDocument doc;
    doc["severity"] = "crit";
    doc["code"]     = "telegram_failed";
    doc["message"]  = String(msg).substring(0, alertMessageFit("crit", "telegram_failed", msg, 256));
    EventBus::publish("alert", doc.as<JsonObject>());
  }
  _last        = o;
  _lastUptimeS = millis() / 1000;
  _lastDirty   = true;
}

// Retained <prefix>/status/telegram from the latch. Loop task, MQTT connected.
// Stays dirty until the MQTT client takes the write. QoS 0, so the broker does not confirm it.
void TelegramModule::_publishStatus() {
  char payload[192];
  const char* prefix = Config::get()["mqtt"]["topic_prefix"] | "thesada/node";
  char topic[MQTT_TOPIC_CAP];
  if (telegramStatusJson(_last, _lastUptimeS, payload, sizeof(payload)) == 0 ||
      !MQTTClient::formatTopic(topic, sizeof(topic), "%s/status/telegram", prefix)) {
    _lastDirty = false;
    return;
  }
  if (MQTTClient::publishRetained(topic, payload)) _lastDirty = false;
}

// A TLS POST will run for this item: WiFi up and a chat with a token, or an https webhook.
bool TelegramModule::_wantsYield(const char* chat) {
  JsonObject cfg = Config::get();
  char tokenBuf[Secret::MAX_LEN];
  SecretScrub tokenScrub(tokenBuf, sizeof(tokenBuf));
  const char* token = Secret::resolve("telegram_token", cfg["telegram"]["bot_token"] | "",
                                      tokenBuf, sizeof(tokenBuf));
  const size_t chats = (chat && *chat) ? 1 : cfg["telegram"]["chat_ids"].size();
  const bool webhook = !(chat && *chat) && strncmp(cfg["webhook"]["url"] | "", "https://", 8) == 0;
  return telegramWantsYield(WiFiManager::connected(), *token != '\0', chats, webhook);
}

// ---------------------------------------------------------------------------

// Publishes the app alert (EventBus "alert", with the [heap=N] breadcrumb) and
// queues the plain message for every chat and the webhook. true = the app alert
// went out. Chat delivery is best effort, every skip is logged.
bool TelegramModule::send(const char* message, const char* code, const char* severity) {
  if (!message || !*message) return false;
  if (!code || !*code) code = "telegram";
  // A caller's code past 32 bytes would leave no room for the message.
  char codeBuf[33];
  const size_t codeLen = alertUtf8Cut(code, sizeof(codeBuf) - 1);
  memcpy(codeBuf, code, codeLen);
  codeBuf[codeLen] = '\0';
  alertScrubControls(codeBuf);
  code = codeBuf;

  char body[256];
  strncpy(body, message ? message : "", sizeof(body) - 1);
  body[sizeof(body) - 1] = '\0';
  alertScrubControls(body);
  char crumb[24];
  snprintf(crumb, sizeof(crumb), " [heap=%lu]", (unsigned long)MQTTClient::currentFreeHeap());

  // The app's alert contract in the 256 B MQTT alert slot, breadcrumb kept (alert_payload_policy.h).
  const char* sev = alertSeverity(severity);
  JsonDocument doc;
  doc["severity"] = sev;
  doc["code"]     = code;
  doc["message"]  = String(body).substring(0, alertMessageFit(sev, code, body, 256 - strlen(crumb))) + crumb;
  EventBus::publish("alert", doc.as<JsonObject>());
  if (!_ready) Log::warn(TAG, "telegram.send_skipped reason=not_ready");
  else _enqueue("", message);
  return true;
}

// Every configured chat, then the optional webhook. Runs from loop() only.
void TelegramModule::_deliverAll(const char* message, TelegramOutcome& o) {
  // Send to all configured chat_ids (supports both array and object format).
  JsonObject cfg    = Config::get();
  JsonVariant ids   = cfg["telegram"]["chat_ids"];
  // A chat id is a string or an integer (group ids are negative numbers).
  auto sendToId = [message, &o](JsonVariant v) {
    char num[24];
    const char* chatId = v.as<const char*>();
    // A 13-digit id is held as a double here: print it as a decimal integer.
    if (!chatId && v.is<double>()) {
      const double d = v.as<double>();
      if (d == (double)(long long)d && d > -1e15 && d < 1e15) {
        snprintf(num, sizeof(num), "%lld", (long long)d);
        chatId = num;
      }
    }
    if (chatId && *chatId) {
      _deliverTo(chatId, message, o);
    } else {
      Log::warn(TAG, "telegram.send_skipped reason=bad_chat_id");
      telegramCount(o, TG_SKIP_BAD_CHAT, 0, 0);
    }
  };
  if (ids.is<JsonArray>()) {
    for (JsonVariant v : ids.as<JsonArray>()) sendToId(v);
  } else if (ids.is<JsonObject>()) {
    for (JsonPair kv : ids.as<JsonObject>()) sendToId(kv.value());
  }
  if (o.sent == 0 && o.failed == 0 && o.skipped == 0) telegramCount(o, TG_SKIP_NO_CHATS, 0, 0);

  // Optional HTTP webhook.
  {
    const char* url = cfg["webhook"]["url"] | "";
    if (strlen(url) > 0 && WiFiManager::connected()) {
      const char* tmpl = cfg["webhook"]["message_template"] | "{{value}}";
      String wbody = String(tmpl);
      wbody.replace("{{value}}", message);

      JsonDocument wdoc;
      wdoc["value"] = wbody;
      String postBody;
      serializeJson(wdoc, postBody);

      char host[96];
      const char* wpath;
      uint16_t port;
      bool isHttps = false;
      if (!httpUrlSplit(url, host, sizeof(host), &wpath, &port, &isHttps)) {
        Log::warn(TAG, "telegram.webhook_post_failed reason=bad_url");
      } else if (!resolveFed(host)) {
        Log::warn(TAG, "telegram.webhook_post_failed reason=dns");
      } else {
        WiFiClient pc;
        pc.setConnectionTimeout(TELEGRAM_IO_MS);
        if (isHttps) _webhookClient.stop();
        int code = isHttps ? boundedPost(_webhookClient, host, port, true, wpath, postBody)
                           : boundedPost(pc, host, port, false, wpath, postBody);
        Watchdog::feed();
        if (code > 0) {
          Log::kvf(TAG, "telegram.webhook_response status=%d", code);
        } else {
          Log::warn(TAG, "telegram.webhook_post_failed");
        }
      }
    }
  }
}

// Lua and rules callers sit deep in shell, MQTT or timer chains, too deep for a
// TLS handshake on the loop task, so sends queue here and loop() delivers them.
bool TelegramModule::sendTo(const char* chatId, const char* message) {
  if (!chatId || !*chatId) return false;
  return _enqueue(chatId, message);
}

bool TelegramModule::_enqueue(const char* chatId, const char* message) {
  if (!message || !*message) return false;
  if (strlen(chatId) >= sizeof(_queue[0].chat)) {
    Log::warn(TAG, "telegram.send_skipped reason=bad_chat_id");
    return false;
  }
  if (_queued >= QUEUE_LEN) {
    Log::warn(TAG, "telegram.send_skipped reason=queue_full");
    return false;
  }
  Pending& p = _queue[(_head + _queued) % QUEUE_LEN];
  strcpy(p.chat, chatId);
  const size_t n = alertUtf8Cut(message, sizeof(p.msg) - 1);
  if (message[n]) Log::kvfw(TAG, "telegram.message_cut bytes=%u kept=%u",
                            (unsigned)strlen(message), (unsigned)n);
  memcpy(p.msg, message, n);
  p.msg[n] = '\0';
  _queued++;
  return true;
}

// Report Telegram module status
void TelegramModule::status(const ShellOutput& out) {
  JsonObject cfg = Config::get();
  char tokenBuf[Secret::MAX_LEN];
  SecretScrub tokenScrub(tokenBuf, sizeof(tokenBuf));
  const char* token = Secret::resolve("telegram_token", cfg["telegram"]["bot_token"] | "",
                                      tokenBuf, sizeof(tokenBuf));
  JsonArray chatIds = cfg["telegram"]["chat_ids"].as<JsonArray>();
  int nChats = chatIds.isNull() ? 0 : (int)chatIds.size();
  char line[96];
  snprintf(line, sizeof(line), "token=%s  %d chat(s)", strlen(token) > 0 ? "yes" : "no", nChats);
  out(line);
}

MODULE_REGISTER(TelegramModule, PRIORITY_SERVICE)  // before ScriptEngine(40) so Lua bindings are registered first

#endif // ENABLE_TELEGRAM
