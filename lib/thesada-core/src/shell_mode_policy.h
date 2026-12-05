// thesada-fw - shell_mode_policy.h
// Which command transports a device accepts. Pure, so the parse and the two
// gates are host-testable without a serial port or a broker.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <string.h>
#include <ArduinoJson.h>

enum ShellMode {
  SHELL_MODE_FULL = 0,   // serial + MQTT CLI (default)
  SHELL_MODE_SERIAL_ONLY,
  SHELL_MODE_MQTT_ONLY,
  SHELL_MODE_OFF,
};

// Name to mode. nullptr is the absent key: behave as before the key existed.
// A value that was typed but not understood closes instead, so a misspelt
// hardening request never silently serves the full surface.
inline ShellMode shellModeParse(const char* s) {
  if (!s) return SHELL_MODE_FULL;
  if (strcmp(s, "full") == 0)        return SHELL_MODE_FULL;
  if (strcmp(s, "serial-only") == 0) return SHELL_MODE_SERIAL_ONLY;
  if (strcmp(s, "mqtt-only") == 0)   return SHELL_MODE_MQTT_ONLY;
  return SHELL_MODE_OFF;
}

inline bool shellModeSerialAllowed(ShellMode m) {
  return m == SHELL_MODE_FULL || m == SHELL_MODE_SERIAL_ONLY;
}

inline bool shellModeMqttAllowed(ShellMode m) {
  return m == SHELL_MODE_FULL || m == SHELL_MODE_MQTT_ONLY;
}

// POST /api/cmd and the /ws/serial terminal are a third way into Shell, and
// the broadest one. Any mode but full is a hardening request, so it closes.
inline bool shellModeHttpAllowed(ShellMode m) {
  return m == SHELL_MODE_FULL;
}

enum HttpSurface {
  HTTP_SURFACE_CMD = 0,      // POST /api/cmd
  HTTP_SURFACE_TERMINAL,     // /ws/serial
  HTTP_SURFACE_FILE_WRITE,   // POST and DELETE /api/file, the fs.write / fs.rm twin
  HTTP_SURFACE_CONFIG_PUSH,  // POST /api/config
  HTTP_SURFACE_OTA,          // POST /ota
};

// Config push and OTA stay open in every mode: they are how a narrowed device
// is changed back. Everything that reaches Shell or its fs commands closes.
inline bool shellModeHttpSurfaceAllowed(ShellMode m, HttpSurface s) {
  if (s == HTTP_SURFACE_CONFIG_PUSH || s == HTTP_SURFACE_OTA) return true;
  return shellModeHttpAllowed(m);
}

// Resolve from the two facts the config layer can see. A key that is present
// but not a usable string (null, "", a bool, a number, an object) is a
// hardening request we cannot read, so it closes - only an absent key means full.
inline ShellMode shellModeResolve(bool keyPresent, const char* stringValue) {
  if (!keyPresent) return SHELL_MODE_FULL;
  if (!stringValue) return SHELL_MODE_OFF;
  return shellModeParse(stringValue);
}

// in: the config root. out: its shell.mode, read fresh. An explicit
// "mode": null is present, so the key is found by walking the section.
// A "shell" that is set but not an object cannot hold a mode, so it closes.
inline ShellMode shellModeOf(JsonVariantConst root) {
  JsonVariantConst section = root["shell"];
  if (!section.isNull() && !section.is<JsonObjectConst>()) return SHELL_MODE_OFF;
  JsonObjectConst shell = section.as<JsonObjectConst>();
  bool present = false;
  if (!shell.isNull()) {
    for (JsonPairConst kv : shell) {
      if (strcmp(kv.key().c_str(), "mode") == 0) { present = true; break; }
    }
  }
  JsonVariantConst v = root["shell"]["mode"];
  return shellModeResolve(present, v.is<const char*>() ? v.as<const char*>() : nullptr);
}

// True when the parsed value did not come from a name we know, so the caller
// can say so once at boot rather than leaving the operator guessing.
inline bool shellModeUnrecognised(const char* s) {
  return s && shellModeParse(s) == SHELL_MODE_OFF && strcmp(s, "off") != 0;
}

// in: mode. out: its config name, for the log.
inline const char* shellModeName(ShellMode m) {
  switch (m) {
    case SHELL_MODE_FULL:        return "full";
    case SHELL_MODE_SERIAL_ONLY: return "serial-only";
    case SHELL_MODE_MQTT_ONLY:   return "mqtt-only";
    default:                     return "off";
  }
}
