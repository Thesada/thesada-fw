// thesada-fw - secret_cli_policy.h
// secret.set and secret.clear: the shell argument split and the reply lines,
// shared by the serial shell and the MQTT binary path. No Arduino deps.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <string.h>

inline bool secretCliSep(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Strips one surrounding pair of double quotes, in place, so no copy of the
// value is made. in: s. out: s.
inline char* secretUnquote(char* s) {
  if (!s) return s;
  size_t n = strlen(s);
  if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
    memmove(s, s + 1, n - 2);
    s[n - 2] = '\0';
  }
  return s;
}

// Splits the rest of a shell secret.set line, "<field> <value>", in place. A
// field with a space is quoted: "wifi.password:My SSID" pw. The value loses
// one pair of quotes, so "" is a clear. Separators are the ones the authz gate
// stops a field at. in: rest. out: false = usage, nothing to store.
inline bool secretSplitShellArgs(char* rest, char** field, char** value) {
  if (!rest || !field || !value) return false;
  char* p = rest;
  while (secretCliSep(*p)) p++;
  char* f = p;
  if (*p == '"') {
    f = ++p;
    while (*p && *p != '"') p++;
    if (*p != '"' || p == f || !secretCliSep(p[1])) return false;
    *p++ = '\0';
  } else {
    while (*p && !secretCliSep(*p)) p++;
    if (!*p || p == f) return false;
    *p++ = '\0';
  }
  while (secretCliSep(*p)) p++;
  if (!*p) return false;
  *field = f;
  *value = secretUnquote(p);
  return true;
}

static const char SECRET_REPLY_CLEARED[] = "secret cleared (falls back to config.json/empty)";

// An empty value is a clear (Secret::set), and the reply says which one ran.
// in: set result, the value handed to it. out: reply line.
inline const char* secretSetReply(bool ok, const char* value) {
  if (!ok) return "unknown field or NVS write failed";
  return (value && *value) ? "secret stored in NVS" : SECRET_REPLY_CLEARED;
}

// in: clear result. out: reply line, the caller fails the command on false.
inline const char* secretClearReply(bool ok) {
  return ok ? SECRET_REPLY_CLEARED : "unknown field or NVS erase failed";
}

// MQTT binary path: a value of exactly "" is the clear the shell spells the
// same way. Any other value is stored as sent. in: value, length. out: length.
inline size_t secretMqttValueLen(const char* v, size_t len) {
  if (v && len == 2 && v[0] == '"' && v[1] == '"') return 0;
  return v ? len : 0;
}
