// thesada-fw - WiFiManager.cpp
// Scans visible networks, matches against the configured "wifi.networks" list,
// ranks matches by RSSI (strongest first), and tries each for
// "wifi.timeout_per_ssid_s" seconds (default 10, max 60). On total failure sets status
// ALL_FAILED so the cellular path can take over. While on cellular,
// recheckWiFi() re-runs the scan/connect cycle every
// "wifi.wifi_check_interval_s" seconds (default 900 = 15 min).
// SPDX-License-Identifier: GPL-3.0-only

#include <lwip/opt.h>
#include "WiFiManager.h"
#include "Identity.h"
#include "ap_policy.h"
#include "Config.h"
#include "Secret.h"
#include "secret_heap.h"
#include "Log.h"
#include "Watchdog.h"
#include "boot_wait_policy.h"
#include "config_wifi_policy.h"
#include <WiFi.h>
#include <DNSServer.h>
#include <time.h>
#include <esp_sntp.h>

static const char* TAG = "WiFi";
static DNSServer   _dnsServer;

static const char* wifiStateName(WiFiStatus s) {
  switch (s) {
    case WiFiStatus::CONNECTED:  return "connected";
    case WiFiStatus::SCANNING:   return "scanning";
    case WiFiStatus::ALL_FAILED: return "all_failed";
    default:                     return "unknown";
  }
}

WiFiStatus WiFiManager::_status            = WiFiStatus::SCANNING;
bool       WiFiManager::_apActive          = false;
uint32_t   WiFiManager::_lastRecheck       = 0;
uint32_t   WiFiManager::_recheckIntervalMs = 900000UL;
uint32_t   WiFiManager::_apStartTime       = 0;
uint32_t   WiFiManager::_apTimeoutMs       = 300000UL;

// Written from the SNTP task, read from the main loop.
static volatile bool s_ntpSynced = false;

// SNTP completion hook. in: new time (unused). out: none.
static void onNtpSync(struct timeval*) { s_ntpSynced = true; }

// lwIP SNTP stores the server name pointers and re-resolves them every poll.
// Two slots: configTime moves SNTP onto the fresh one before the old is reused.
static constexpr size_t NTP_HOST_CAP = DNS_MAX_NAME_LENGTH;  // lwIP refuses longer names itself
static char    s_ntpHost[2][2][NTP_HOST_CAP];
static uint8_t s_ntpSlot = 0;

// Copy an NTP host into dst, the default when it does not fit (never clipped).
// in: dst (NTP_HOST_CAP), configured host, default, config key for the log.
static void copyNtpHost(char* dst, const char* host, const char* def, const char* key) {
  if (strlen(host) >= NTP_HOST_CAP) {
    Log::kvfw(TAG, "wifi.ntp_server_refused key=%s reason=too_long fallback=%s", key, def);
    host = def;
  }
  strncpy(dst, host, NTP_HOST_CAP - 1);
  dst[NTP_HOST_CAP - 1] = '\0';
}

// ---------------------------------------------------------------------------

// Initialize WiFi in station mode and start connection
void WiFiManager::begin() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  // Modem sleep holds inbound frames until the next DTIM beacon. Every STA start applies it.
  const char* ps    = Config::get()["wifi"]["power_save"] | "min_modem";
  bool        known = true;
  const WifiPowerSave mode = wifiPowerSaveMode(ps, &known);
  WiFi.setSleep((wifi_ps_type_t)mode);
  if (known) Log::kvf(TAG, "wifi.power_save mode=%s", ps);
  else Log::kvfw(TAG, "wifi.power_save mode=min_modem reason=unknown_value");
  scanAndConnect();
}

// ---------------------------------------------------------------------------

// Scan visible networks, rank by RSSI, and connect to the best match
void WiFiManager::scanAndConnect() {
  _status = WiFiStatus::SCANNING;

  JsonObject cfg      = Config::get();
  JsonArray  networks = cfg["wifi"]["networks"].as<JsonArray>();
  uint32_t   timeout  = wifiSsidTimeoutMs(cfg["wifi"]["timeout_per_ssid_s"] | WIFI_SSID_TIMEOUT_DEF_S);
  _recheckIntervalMs  = (uint32_t)(cfg["wifi"]["wifi_check_interval_s"] | 900) * 1000UL;

  if (networks.isNull() || networks.size() == 0) {
    Log::warn(TAG, "wifi.no_networks action=fallback_ap");
    startFallbackAP();
    return;
  }

  // Passive scan of visible APs.
  Log::info(TAG, "wifi.scan_start");
  int found = WiFi.scanNetworks();
  Watchdog::feed();
  Log::kvf(TAG, "wifi.scan_done visible=%d", found);

  // Match configured networks against scan results; record best RSSI per SSID.
  // Up to 8 networks. ssid and password are copies: tryConnect pumps the
  // console, and a config.set there rebuilds the doc they came from.
  struct Candidate { char ssid[33]; char password[Secret::MAX_LEN]; int32_t rssi; };
  Candidate candidates[8];
  SecretScrub candidatesScrub(candidates, sizeof(candidates));
  uint8_t   count = 0;

  for (JsonObject net : networks) {
    const char* ssid = net["ssid"] | "";
    if (strlen(ssid) == 0 || count >= 8) continue;

    int32_t bestRssi = INT32_MIN;
    for (int i = 0; i < found; i++) {
      if (WiFi.SSID(i) == ssid && WiFi.RSSI(i) > bestRssi)
        bestRssi = WiFi.RSSI(i);
    }

    if (bestRssi == INT32_MIN) {
      // Debug level has no kv helper; format the event line by hand.
      char msg[64];
      snprintf(msg, sizeof(msg), "wifi.ssid_not_in_range ssid=%s", ssid);
      Log::debug(TAG, msg);
      continue;
    }

    // Resolve the per-network password: NVS (app-provisioned) -> config.json.
    // A match equals a scanned SSID, at most 32 bytes, so the copy is whole.
    Candidate& c = candidates[count];
    strncpy(c.ssid, ssid, sizeof(c.ssid) - 1);
    c.ssid[sizeof(c.ssid) - 1] = '\0';
    c.rssi = bestRssi;
    char nvsKey[16];
    Secret::wifiKey(ssid, nvsKey, sizeof(nvsKey));
    Secret::resolve(nvsKey, net["password"] | "", c.password, sizeof(c.password));
    count++;
  }

  WiFi.scanDelete();

  if (count == 0) {
    Log::kvfw(TAG, "wifi.state_change from=scanning to=all_failed reason=none_in_range");
    startFallbackAP();
    _status = WiFiStatus::ALL_FAILED;
    return;
  }

  // Sort by RSSI descending (strongest signal first).
  for (uint8_t i = 0; i < count - 1; i++) {
    for (uint8_t j = i + 1; j < count; j++) {
      if (candidates[j].rssi > candidates[i].rssi) {
        Candidate tmp  = candidates[i];
        candidates[i]  = candidates[j];
        candidates[j]  = tmp;
        secretWipe(&tmp, sizeof(tmp));
      }
    }
  }

  // Try each candidate, with retries. Default 2 attempts per SSID, max 5.
  uint8_t maxRetries = wifiRetries(cfg["wifi"]["retries"] | WIFI_RETRIES_DEF);

  for (uint8_t attempt = 1; attempt <= maxRetries; attempt++) {
    for (uint8_t i = 0; i < count; i++) {
      Log::kvf(TAG, "wifi.connect_attempt ssid=%s rssi=%d attempt=%d max=%d timeout_s=%lu",
               candidates[i].ssid, candidates[i].rssi, attempt, maxRetries, timeout / 1000UL);

      if (tryConnect(candidates[i].ssid, candidates[i].password, timeout)) {
        _status   = WiFiStatus::CONNECTED;
        _apActive = false;
        Log::kvf(TAG, "wifi.state_change from=scanning to=connected ssid=%s ip=%s",
                 candidates[i].ssid, WiFi.localIP().toString().c_str());

        // Start NTP sync and wait up to NTP_WAIT_MS.
        {
          JsonObject  cfg     = Config::get();
          s_ntpSlot ^= 1;
          char*       ntpSrv  = s_ntpHost[s_ntpSlot][0];
          char*       ntpFb   = s_ntpHost[s_ntpSlot][1];
          copyNtpHost(ntpSrv, cfg["ntp"]["server"]  | "pool.ntp.org", "pool.ntp.org", "server");
          copyNtpHost(ntpFb,  cfg["ntp"]["server2"] | "time.cloudflare.com", "time.cloudflare.com", "server2");
          int32_t     tzOff   = cfg["ntp"]["tz_offset_s"] | 0;
          sntp_set_time_sync_notification_cb(onNtpSync);
          configTime(tzOff, 0, ntpSrv, ntpFb);
          uint32_t t0 = millis();
          while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED &&
                 !waitBudgetSpent(t0, millis(), NTP_WAIT_MS)) {
            Watchdog::waitStep(NTP_POLL_STEP_MS);
          }
          if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            Log::info(TAG, "wifi.ntp_synced");
          } else {
            Log::warn(TAG, "wifi.ntp_pending sync=background");
          }
        }
        return;
      }

      Log::warn(TAG, "wifi.connect_timeout action=try_next");
    }
  }

  Log::kvfw(TAG, "wifi.state_change from=scanning to=all_failed reason=all_ssids_failed");
  _status = WiFiStatus::ALL_FAILED;
  startFallbackAP();
}

// ---------------------------------------------------------------------------

// Try connecting to a single SSID with a timeout
bool WiFiManager::tryConnect(const char* ssid, const char* password, uint32_t timeoutMs) {
  // Apply static IP if configured (must be done before WiFi.begin()).
  {
    JsonObject  cfg      = Config::get();
    const char* staticIp = cfg["wifi"]["static_ip"] | "";
    if (strlen(staticIp) > 0) {
      IPAddress ip, gw, sn, dns;
      ip.fromString(staticIp);
      gw.fromString(cfg["wifi"]["gateway"] | "192.168.1.1");
      sn.fromString(cfg["wifi"]["subnet"]  | "255.255.255.0");
      dns.fromString(cfg["wifi"]["dns"]    | "8.8.8.8");
      WiFi.config(ip, gw, sn, dns);
      Log::info(TAG, "wifi.static_ip_configured");
    }
  }
  WiFi.begin(ssid, password);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (waitBudgetSpent(start, millis(), timeoutMs)) {
      WiFi.disconnect(true);
      return false;
    }
    Watchdog::waitStep(WIFI_POLL_STEP_MS);
  }
  return true;
}

// ---------------------------------------------------------------------------

// Start a captive-portal AP for initial setup
void WiFiManager::startFallbackAP() {
  if (_apActive) return;

  JsonObject  cfg      = Config::get();
  const char* name     = Identity::nodeName();
  char        apPassBuf[Secret::MAX_LEN];
  SecretScrub apPassScrub(apPassBuf, sizeof(apPassBuf));
  const char* apPass   = Secret::resolve("ap_password", cfg["wifi"]["ap_password"] | "",
                                         apPassBuf, sizeof(apPassBuf));
  _apTimeoutMs         = (uint32_t)(cfg["wifi"]["ap_timeout_s"] | 300) * 1000UL;

  // Refuse rather than degrade. The portal behind this AP writes WiFi
  // credentials, and the AP is raised on any WiFi failure for the device's
  // whole life - an open one is an unauthenticated console, not a fallback.
  if (!apMayStart(apPass)) {
    Log::kvfw(TAG, "wifi.ap_refused reason=%s hint=\"seed via secret.set wifi.ap_password\"",
              (!apPass || !*apPass) ? "no_password" : "default_or_short_password");
    return;
  }

  char apSSID[32];
  // Device id, not the operator label: the label ships as a fixed string, so
  // every unit would broadcast the same SSID and a per-device join QR would be
  // ambiguous with two units in range.
  if (!apSsidFor(apSSID, sizeof(apSSID), Identity::deviceId(), name)) {
    Log::kvfw(TAG, "wifi.ap_refused reason=ssid_truncated");
    return;
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(apSSID, apPass);
  _apActive    = true;
  _apStartTime = millis();

  // Captive portal: redirect all DNS queries to AP IP.
  _dnsServer.start(53, "*", WiFi.softAPIP());

  Log::kvfw(TAG, "wifi.fallback_ap_started ssid=%s ip=%s timeout_s=%lu",
            apSSID, WiFi.softAPIP().toString().c_str(), _apTimeoutMs / 1000UL);
}

// ---------------------------------------------------------------------------

// Stop the fallback AP and return to station mode
void WiFiManager::stopFallbackAP() {
  if (!_apActive) return;
  _dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  _apActive = false;
  Log::info(TAG, "wifi.fallback_ap_stopped");
}

// ---------------------------------------------------------------------------

// Return whether the fallback AP is currently running
bool WiFiManager::isAPActive() {
  return _apActive;
}

// ---------------------------------------------------------------------------

// Handle AP timeout and reconnection on WiFi loss
void WiFiManager::loop() {
  if (_apActive) {
    _dnsServer.processNextRequest();

    // AP timeout: stop AP and retry WiFi scan.
    if (_apTimeoutMs > 0 && millis() - _apStartTime >= _apTimeoutMs) {
      Log::kvf(TAG, "wifi.state_change from=%s to=scanning reason=ap_timeout",
               wifiStateName(_status));
      stopFallbackAP();
      scanAndConnect();
    }
    return;
  }

  // While on cellular, recheckWiFi() handles the re-scan on a timer.
  if (_status == WiFiStatus::ALL_FAILED) return;

  if (WiFi.status() != WL_CONNECTED) {
    Log::kvfw(TAG, "wifi.state_change from=connected to=scanning reason=link_lost");
    scanAndConnect();
  }
}

// ---------------------------------------------------------------------------

// Return whether WiFi is connected and in CONNECTED state
bool WiFiManager::ntpSynced() { return s_ntpSynced; }
void WiFiManager::noteNtpSync() { s_ntpSynced = true; }

bool WiFiManager::connected() {
  return _status == WiFiStatus::CONNECTED && WiFi.status() == WL_CONNECTED;
}

// Return the current WiFi connection status enum
WiFiStatus WiFiManager::status() {
  return _status;
}

// ---------------------------------------------------------------------------

// Re-scan and reconnect to WiFi on a periodic timer
bool WiFiManager::recheckWiFi() {
  uint32_t now = millis();
  if (now - _lastRecheck < _recheckIntervalMs) return false;
  _lastRecheck = now;

  Log::kvf(TAG, "wifi.state_change from=%s to=scanning reason=periodic_recheck",
           wifiStateName(_status));
  scanAndConnect();
  return _status == WiFiStatus::CONNECTED;
}
