// thesada-fw - Log.h
// Shared logging - Serial now, MQTT later
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "psram_static.h"

#include <thesada_config.h>
#include <Arduino.h>
#include <stdarg.h>

enum class LogLevel {
  DEBUG,
  INFO,
  WARN,
  ERROR
};

class Log {
public:
  static void debug(const char* tag, const char* msg);
  static void info(const char* tag, const char* msg);
  static void warn(const char* tag, const char* msg);
  static void error(const char* tag, const char* msg);

  // Structured key=value events, printf-style ("module.event k=v ...").
  // kvf=info, kvfw=warn, kvfe=error; truncates safely at LOG_LINE_LEN.
  static void kvf(const char* tag, const char* fmt, ...);
  static void kvfw(const char* tag, const char* fmt, ...);
  static void kvfe(const char* tag, const char* fmt, ...);

  // Optional callback for remote log relay (e.g. WebSocket terminal).
  // The formatted line "[INF][Tag] message" is passed to the handler.
  static void setRemoteHandler(void (*handler)(const char* line));

  // Ring buffer: last N log lines kept in memory for replay on WS connect.
  // Defaults here match thesada_config.h; board overrides use #undef/#define.
#ifndef LOG_RING_SIZE
  #define LOG_RING_SIZE 50
#endif
#ifndef LOG_LINE_LEN
  #define LOG_LINE_LEN 220
#endif
  static constexpr uint8_t RING_SIZE = LOG_RING_SIZE;
  static constexpr size_t  RING_SNAPSHOT_CAP = (size_t)RING_SIZE * LOG_LINE_LEN;
  // Copy the ring, oldest first, lines joined by '\n', under the ring lock. Any task.
  // out: bytes written to out (no NUL counted), cut at cap - 1.
  static size_t ringSnapshot(char* out, size_t cap);

private:
  static void write(LogLevel level, const char* tag, const char* msg);
  static void vkvf(LogLevel level, const char* tag, const char* fmt, va_list ap);
  static const char* levelStr(LogLevel level);
  static void (*_remoteHandler)(const char* line);

  // PSRAM. Touch it once outside _ringMux before a first use under the lock.
  static PsramArray<char[LOG_LINE_LEN], RING_SIZE> _ring;
  static uint8_t _ringHead;
  static uint8_t _ringUsed;
};
