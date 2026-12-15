// thesada-fw - TlsHeal.cpp
// SPDX-License-Identifier: GPL-3.0-only
#include "TlsHeal.h"
#include "TlsClient.h"
#include "Config.h"
#include "Log.h"
#include "MQTTClient.h"
#include "OTAUpdate.h"
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <Preferences.h>

static const char* TAG = "TLS";

TlsAlloc     TlsHeal::_mode            = TLS_ALLOC_INTERNAL;
TlsHealState TlsHeal::_state           = {};
bool         TlsHeal::_countedThisBoot = false;
bool         TlsHeal::_acted           = false;
bool         TlsHeal::_unsaved         = false;

void TlsHeal::begin(TlsAlloc mode) {
  _mode = mode;
  if (mode != TLS_ALLOC_PSRAM) return;
  Preferences prefs;
  if (!prefs.begin("tls", true)) return;
  _state.fails = prefs.getUChar("heal_fails", 0);
  _state.boots = prefs.getUChar("heal_boots", 0);
  prefs.end();
  if (_state.fails) {
    Log::kvfw(TAG, "tls.heal_state fails=%u boots=%u", (unsigned)_state.fails, (unsigned)_state.boots);
  }
}

bool TlsHeal::save() {
  Preferences prefs;
  if (!prefs.begin("tls", false)) {
    _unsaved = true;
    Log::kvfe(TAG, "tls.heal_unsaved reason=nvs");
    return false;
  }
  const bool ok = prefs.putUChar("heal_fails", _state.fails) != 0 &&
                  prefs.putUChar("heal_boots", _state.boots) != 0;
  prefs.end();
  _unsaved = !ok;
  if (!ok) Log::kvfe(TAG, "tls.heal_unsaved reason=nvs_write");
  return ok;
}

void TlsHeal::note(const TlsClient& c) {
  if (_mode != TLS_ALLOC_PSRAM || _acted) return;
  if (c.lastStage() == TLS_STAGE_OK) {
    if (!tlsHealOnOk(_state, _countedThisBoot, _unsaved)) return;
    if (!save()) return;
    Log::kvf(TAG, "tls.heal_cleared reason=handshake_ok");
    return;
  }
  if (!tlsHealCounts(c.lastStage(), c.lastError())) return;
  const TlsHealAction act = tlsHealOnFailure(_state, !_countedThisBoot);
  _countedThisBoot = true;
  Log::kvfw(TAG, "tls.heal_counted rc=-0x%04x stage=%u fails=%u boots=%u", -c.lastError(),
            (unsigned)c.lastStage(), (unsigned)_state.fails, (unsigned)_state.boots);
  const bool pending = OTAUpdate::awaitingConfirm();
  const bool saved = tlsHealSaveFirst(act, pending) && save();
  const char* why = nullptr;
  switch (tlsHealResolve(act, pending, saved, &why)) {
    case TLS_HEAL_PSRAM_OFF:
      psramOff(why);
      return;
    case TLS_HEAL_RESTART:
      _acted = true;
      Log::kvfw(TAG, "tls.heal action=restart fails=%u", (unsigned)_state.fails);
      MQTTClient::scheduleReboot("tls_heal");
      return;
    default:
      return;
  }
}

void TlsHeal::psramOff(const char* why) {
  // As IDF's CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC. free() frees blocks from either heap.
  mbedtls_platform_set_calloc_free(
      [](size_t n, size_t sz) { return heap_caps_calloc(n, sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); },
      free);
  _mode  = TLS_ALLOC_INTERNAL;
  _acted = true;
  const bool saved = Config::edit(tlsPsramStoreOff);
  // Cleared once the config holds, else the counts stay so the next boot trips again.
  tlsHealAfterOff(_state, _countedThisBoot, saved);
  save();
  Log::kvfe(TAG, "tls.heal action=psram_off why=%s saved=%d", why, saved ? 1 : 0);
}
