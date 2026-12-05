// thesada-fw - SDModule.cpp
// SD card logger with dual mode support: SD_MMC (LILYGO) or SPI (CYD).
// SPDX-License-Identifier: GPL-3.0-only
#include <thesada_config.h>
#include "SDModule.h"
#include <Config.h>
#include <EventBus.h>
#include <Log.h>
#include <Shell.h>
#include <SD_MMC.h>
#include <SD.h>
#include <SPI.h>
#include <ArduinoJson.h>
#include <time.h>
#include <ModuleRegistry.h>
#include <sd_log_policy.h>

static const char* TAG = "SD";

bool     SDModule::_mounted   = false;
bool     SDModule::_spiMode   = false;
String   SDModule::_logPath   = "";
uint32_t SDModule::_logBytes  = 0;
uint32_t SDModule::_maxBytes  = 0;

// ---------------------------------------------------------------------------

// Return the active filesystem (SD or SD_MMC depending on mode)
fs::FS* SDModule::fs() {
  if (_spiMode) return &SD;
  return &SD_MMC;
}

// fs.df probes for the SD volume. The fs::FS base class has no byte-count
// API - totalBytes()/usedBytes() live on the SD / SD_MMC subclasses - so
// these wrappers pick the right concrete object by _spiMode and get
// registered with the FS mount so Shell::cmd_df can report SD without
// core depending on this module. Returns 0 when no card is mounted.
uint64_t SDModule::_dfTotal() {
  return _spiMode ? SD.totalBytes() : SD_MMC.totalBytes();
}
uint64_t SDModule::_dfUsed() {
  return _spiMode ? SD.usedBytes() : SD_MMC.usedBytes();
}

// One root listing marks every /logNNN.csv. Probing all 999 names with
// exists() re-walks the directory per call: ~29 s on a 694-file card.
bool SDModule::_scanLogs(SdLogSlots& slots) {
  sdLogSlotsClear(slots);
  File root = fs()->open("/");
  if (!root || !root.isDirectory()) {
    Log::error(TAG, "sd.log_scan_failed reason=root_open");
    return false;
  }
  bool isDir = false;
  for (String n = root.getNextFileName(&isDir); n.length(); n = root.getNextFileName(&isDir))
    sdLogSlotsAdd(slots, n.c_str(), isDir);
  root.close();
  return true;
}

// Claim the lowest free slot (log001-log999) and create a CSV with header.
// exists() still guards FILE_WRITE so a missed entry is never truncated.
bool SDModule::_openNextLog(const SdLogSlots& slots) {
  static const char* HEADER = "timestamp,sensor,data\n";
  fs::FS* sdfs = fs();
  for (int i = sdLogSlotsNextFree(slots, 1); i; i = sdLogSlotsNextFree(slots, i + 1)) {
    char path[20];
    snprintf(path, sizeof(path), "/log%03d.csv", i);
    if (sdfs->exists(path)) continue;
    File f = sdfs->open(path, FILE_WRITE);
    if (!f) return false;
    f.print(HEADER);
    f.close();
    _logPath  = path;
    _logBytes = strlen(HEADER);
    return true;
  }
  return false;
}

// Pick the active log file on boot.
//
// Resume the highest-numbered regular log file if under _maxBytes:
// _logPath = path, _logBytes = on-disk size. Avoids the per-boot empty-file
// pile-up. If the highest file is at/over the limit, or none exist, fall
// back to _openNextLog() to claim the lowest free slot.
//
// Returns true on success (either resumed or new slot opened).
bool SDModule::_resumeOrOpen() {
  SdLogSlots slots;
  if (!_scanLogs(slots)) return false;
  int hi = sdLogSlotsHighest(slots);
  if (hi == 0) return _openNextLog(slots);

  char path[20];
  snprintf(path, sizeof(path), "/log%03d.csv", hi);
  File f = fs()->open(path, FILE_READ);
  if (!f) return _openNextLog(slots);
  uint32_t sz = (uint32_t)f.size();
  f.close();

  if (_maxBytes == 0 || sz < _maxBytes) {
    _logPath  = path;
    _logBytes = sz;
    return true;
  }
  return _openNextLog(slots);
}

// Rotate to a new log file when the current one exceeds the size limit
void SDModule::_rotate() {
  Log::kvf(TAG, "sd.log_rotate reason=file_full path=%s", _logPath.c_str());
  SdLogSlots slots;
  if (!_scanLogs(slots) || !_openNextLog(slots)) {
    Log::error(TAG, "sd.log_rotate_failed reason=no_free_slot action=stop_rotation");
    _maxBytes = 0;
    return;
  }
  Log::kvf(TAG, "sd.log_open path=%s", _logPath.c_str());
}

// Mount the SD card, open the first log file, and subscribe to sensor events
void SDModule::begin() {
  JsonObject cfg = Config::get();

  const char* mode = cfg["sd"]["mode"] | "sdmmc";
  _spiMode = (strcmp(mode, "spi") == 0);

  uint32_t maxKb = cfg["sd"]["max_file_kb"] | 1024;
  _maxBytes = maxKb > 0 ? maxKb * 1024 : 0;

  if (_spiMode) {
    // SPI mode - CYD and other boards with SD on the shared SPI bus.
    // Pass the existing SPI instance so we don't re-init the bus
    // (TFT may have already claimed it).
    uint8_t cs = cfg["sd"]["pin_cs"] | 5;
    // Deselect SD CS before init to avoid bus contention with TFT
    pinMode(cs, OUTPUT);
    digitalWrite(cs, HIGH);
    delay(10);
    if (!SD.begin(cs, SPI, 4000000)) {
      Log::error(TAG, "sd.mount_failed mode=spi hint=wiring_or_card");
      return;
    }
    uint8_t cardType = SD.cardType();
    if (cardType == CARD_NONE) {
      Log::error(TAG, "sd.no_card mode=spi");
      SD.end();
      return;
    }
    _mounted = true;
    Log::kvf(TAG, "sd.mounted mode=spi cs=%d size_mb=%.1f",
             cs, (float)SD.totalBytes() / (1024.0f * 1024.0f));
    Shell::registerFS("/sd", &SD, _dfUsed, _dfTotal);
  } else {
    // SD_MMC mode - LILYGO and boards with dedicated SDMMC pins
    uint8_t pinClk  = cfg["sd"]["pin_clk"]  | 38;
    uint8_t pinCmd  = cfg["sd"]["pin_cmd"]  | 39;
    uint8_t pinData = cfg["sd"]["pin_data"] | 40;
    SD_MMC.setPins(pinClk, pinCmd, pinData);
    if (!SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT)) {
      Log::error(TAG, "sd.mount_failed mode=sdmmc hint=wiring_or_card");
      return;
    }
    uint8_t cardType = SD_MMC.cardType();
    if (cardType == CARD_NONE) {
      Log::error(TAG, "sd.no_card mode=sdmmc");
      SD_MMC.end();
      return;
    }
    _mounted = true;
    Log::kvf(TAG, "sd.mounted mode=sdmmc size_mb=%.1f",
             (float)SD_MMC.totalBytes() / (1024.0f * 1024.0f));
    Shell::registerFS("/sd", &SD_MMC, _dfUsed, _dfTotal);
  }

  if (!_resumeOrOpen()) {
    Log::error(TAG, "sd.log_open_failed reason=no_free_slot range=log001-log999");
    return;
  }

  if (_maxBytes > 0)
    Log::kvf(TAG, "sd.log_open path=%s bytes=%lu max_kb=%lu",
             _logPath.c_str(), (unsigned long)_logBytes, (unsigned long)maxKb);
  else
    Log::kvf(TAG, "sd.log_open path=%s bytes=%lu max_kb=unlimited",
             _logPath.c_str(), (unsigned long)_logBytes);

  subscribeEvents();
}

// ---------------------------------------------------------------------------

// No periodic work - logging is event-driven
void SDModule::loop() {}

// Return true if the SD card is mounted and ready
bool SDModule::mounted() { return _mounted; }

// Append a timestamped CSV row to the current log file, rotating if needed
void SDModule::logEvent(const char* sensor, const char* json) {
  if (!_mounted || _logPath.isEmpty()) return;

  time_t now = time(nullptr);
  char ts[24];
  if (now > 1704067200UL) {
    struct tm ti;
    gmtime_r(&now, &ti);
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &ti);
  } else {
    snprintf(ts, sizeof(ts), "ms/%lu", millis());
  }

  uint32_t rowSize = strlen(ts) + 1 + strlen(sensor) + 1 + strlen(json) + 1;

  if (_maxBytes > 0 && _logBytes + rowSize > _maxBytes) {
    _rotate();
    if (_logPath.isEmpty()) return;
  }

  static uint32_t lastWarnMs = 0;
  static bool warned = false;
  static uint32_t rowsSince = 0;
  // One open per row. The real write is in close(), so the file size is read
  // back every SD_LOG_VERIFY_ROWS rows, and at once after a short write call.
  String row = String(ts) + "," + sensor + "," + json + "\n";
  size_t written = 0;
  File f = fs()->open(_logPath.c_str(), FILE_APPEND);
  if (f) {
    written = f.write((const uint8_t*)row.c_str(), row.length());
    f.close();
  }
  const uint32_t want = _logBytes + rowSize;
  _logBytes += written;
  if (!sdLogVerifyNow(&rowsSince, written == rowSize)) return;
  File chk = fs()->open(_logPath.c_str(), FILE_READ);
  const uint32_t onDisk = chk ? (uint32_t)chk.size() : 0;
  if (chk) {
    chk.close();
    if (onDisk == want) return;
    _logBytes = onDisk;
  }
  if (!warned || millis() - lastWarnMs >= 60000UL) {
    warned = true;
    lastWarnMs = millis();
    Log::kvfw("SD", "sd.log_write_failed path=%s on_disk=%u want=%u",
              _logPath.c_str(), (unsigned)onDisk, (unsigned)want);
  }
}

// Subscribe to temperature, current, and battery EventBus events for SD logging
void SDModule::subscribeEvents() {
  EventBus::subscribe("temperature", [](JsonObject data) {
    String out;
    serializeJson(data, out);
    SDModule::logEvent("temperature", out.c_str());
  });

  EventBus::subscribe("current", [](JsonObject data) {
    String out;
    serializeJson(data, out);
    SDModule::logEvent("current", out.c_str());
  });

  EventBus::subscribe("battery", [](JsonObject data) {
    String out;
    serializeJson(data, out);
    SDModule::logEvent("battery", out.c_str());
  });
}

// Report SD card module status
void SDModule::status(const ShellOutput& out) {
  uint64_t total = _spiMode ? SD.totalBytes() : SD_MMC.totalBytes();
  char line[64];
  if (_mounted && total > 0) {
    snprintf(line, sizeof(line), "mounted (%s)  %llu MB",
             _spiMode ? "SPI" : "SD_MMC", (unsigned long long)(total / 1048576));
  } else {
    snprintf(line, sizeof(line), "not mounted");
  }
  out(line);
}

// Run SD card self-test
void SDModule::selftest(const ShellOutput& out) {
  if (_mounted) {
    out("[PASS] SD card mounted");
  } else {
    out("[WARN] SD card not mounted (optional)");
  }
}

#ifdef ENABLE_SD
MODULE_REGISTER(SDModule, PRIORITY_NETWORK)  // before TFT(SERVICE) to init SPI bus first
#endif
