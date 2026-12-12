// thesada-fw - ota_sig_keys.h
// Release keys this image trusts, empty by default. Keys alone log, -DOTA_SIG_ENFORCE refuses.
// -DOTA_SIG_KEYS_FILE=\"<header>\" defines OTA_SIG_KEY_TABLE[]. Keys live in the image only.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>

#include "ota_sig_policy.h"

#ifdef OTA_SIG_KEYS_FILE
#include OTA_SIG_KEYS_FILE
static const OtaSigKey* const kOtaSigKeys = OTA_SIG_KEY_TABLE;
static const size_t kOtaSigKeyCount = sizeof(OTA_SIG_KEY_TABLE) / sizeof(OTA_SIG_KEY_TABLE[0]);
#ifndef OTA_SIG_TARGET
#error "OTA_SIG_KEYS_FILE needs OTA_SIG_TARGET (scripts/ota_sig_target.py)"
#endif
#else
static const OtaSigKey* const kOtaSigKeys = nullptr;
static const size_t kOtaSigKeyCount = 0;
#endif

#ifndef OTA_SIG_TARGET
#define OTA_SIG_TARGET ""
#endif

// A keyed build only logs the check (rollout step 2) until -DOTA_SIG_ENFORCE.
#ifdef OTA_SIG_ENFORCE
#ifndef OTA_SIG_KEYS_FILE
#error "OTA_SIG_ENFORCE needs OTA_SIG_KEYS_FILE, without keys it checks nothing"
#endif
static const bool kOtaSigEnforce = true;
#else
static const bool kOtaSigEnforce = false;
#endif

static_assert(!kOtaSigEnforce || kOtaSigKeyCount > 0,
              "OTA_SIG_ENFORCE needs at least one release key in OTA_SIG_KEY_TABLE");

// Dev mode (-DOTA_SIG_DEV_MODE) takes unsigned images on both paths. Only an
// env with custom_ota_sig_dev = yes gets OTA_SIG_DEV_ALLOWED (ota_sig_target.py).
#ifdef OTA_SIG_DEV_MODE
#ifndef OTA_SIG_DEV_ALLOWED
#error "OTA_SIG_DEV_MODE is for bench envs only (custom_ota_sig_dev in platformio.ini)"
#endif
static const bool kOtaSigDevMode = true;
#else
static const bool kOtaSigDevMode = false;
#endif
