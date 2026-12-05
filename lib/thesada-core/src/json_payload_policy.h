// thesada-fw - json_payload_policy.h
// JSON into a fixed publish buffer, whole or not at all. No Arduino deps
// beyond ArduinoJson.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <ArduinoJson.h>

// serializeJson clips to the buffer and the clipped JSON would be published.
// in: doc, buf, cap. out: bytes written, 0 = does not fit (buf then "").
inline size_t jsonSerializeWhole(JsonVariantConst doc, char* buf, size_t cap) {
  if (!buf || cap == 0) return 0;
  buf[0] = '\0';
  if (measureJson(doc) >= cap) return 0;
  return serializeJson(doc, buf, cap);
}

// in/out: a string with += (Arduino String, std::string), in: text.
// Appends text as the inside of a JSON string: quote, backslash and control
// bytes escaped, everything else as is.
template <class S>
inline void jsonAppendEscaped(S& out, const char* in) {
  static const char kHex[] = "0123456789abcdef";
  for (const char* p = in; p && *p; ++p) {
    const unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      out += "\\u00";
      out += kHex[c >> 4];
      out += kHex[c & 0xF];
    } else {
      out += (char)c;
    }
  }
}
