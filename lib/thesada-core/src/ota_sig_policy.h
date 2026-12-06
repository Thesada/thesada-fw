// thesada-fw - ota_sig_policy.h
// Pure decisions for a signed OTA manifest: the alg allowlist, the trusted key
// lookup, the board target match, the signed-bytes encoder and the strict
// base64 signature decode. The signature check itself is injected, so the
// header needs no crypto library and is host unit-testable.
//
// SCOPE: policy only. Nothing on the OTA path calls it yet, and no key ships.
// The encoder must match encode_signed_bytes in scripts/generate_manifest.py
// byte for byte. tests/vectors/ota_sig_v1.json is the shared vector.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ota_verify_policy.h"

#define OTA_SIG_LEN 64
#define OTA_SIG_PK_LEN 32
#define OTA_SIG_FIELD_MAX 64
#define OTA_SIG_DOMAIN "thesada-ota-manifest-v1"
#define OTA_SIG_ALG_ED25519 "ed25519"

// Domain tag with its NUL, four length-prefixed fields, u32 size, raw sha256.
#define OTA_SIG_MSG_MAX (sizeof(OTA_SIG_DOMAIN) + 4u * (1u + OTA_SIG_FIELD_MAX) + 4u + 32u)

enum OtaSigResult : uint8_t {
  OTA_SIG_OK = 0,
  OTA_SIG_ALG_MISSING,
  OTA_SIG_ALG_REFUSED,
  OTA_SIG_KEY_ID_MISSING,
  OTA_SIG_KEY_UNKNOWN,
  OTA_SIG_TARGET_MISSING,
  OTA_SIG_TARGET_MISMATCH,
  OTA_SIG_FIELD_BAD,
  OTA_SIG_VERSION_BAD,
  OTA_SIG_SIZE_BAD,
  OTA_SIG_SHA_BAD,
  OTA_SIG_SIG_MISSING,
  OTA_SIG_SIG_MALFORMED,
  OTA_SIG_ENCODE_CAP,
  OTA_SIG_INVALID,
};

// The manifest values a signature covers, plus the signature. url is left out
// so a mirror can rewrite it. size 0 means the manifest had none.
struct OtaSigFields {
  const char* alg;
  const char* keyId;
  const char* target;
  const char* version;
  uint64_t size;
  const char* sha256;
  const char* sig;
};

// A trusted public key, compiled into the image.
struct OtaSigKey {
  const char* id;
  uint8_t pk[OTA_SIG_PK_LEN];
};

// in: public key, signed bytes, their length, the 64-byte signature.
// out: true only for a valid signature.
typedef bool (*OtaSigVerifyFn)(const uint8_t* pk, const uint8_t* msg, size_t msgLen,
                               const uint8_t* sig);

// in: result. out: stable reason name for status/ota, "unknown" off the enum.
inline const char* otaSigReason(OtaSigResult r) {
  switch (r) {
    case OTA_SIG_OK: return "ok";
    case OTA_SIG_ALG_MISSING: return "alg_missing";
    case OTA_SIG_ALG_REFUSED: return "alg_refused";
    case OTA_SIG_KEY_ID_MISSING: return "key_id_missing";
    case OTA_SIG_KEY_UNKNOWN: return "key_unknown";
    case OTA_SIG_TARGET_MISSING: return "target_missing";
    case OTA_SIG_TARGET_MISMATCH: return "target_mismatch";
    case OTA_SIG_FIELD_BAD: return "field_bad";
    case OTA_SIG_VERSION_BAD: return "version_bad";
    case OTA_SIG_SIZE_BAD: return "size_bad";
    case OTA_SIG_SHA_BAD: return "sha256_bad";
    case OTA_SIG_SIG_MISSING: return "sig_missing";
    case OTA_SIG_SIG_MALFORMED: return "sig_malformed";
    case OTA_SIG_ENCODE_CAP: return "encode_cap";
    case OTA_SIG_INVALID: return "sig_invalid";
  }
  return "unknown";
}

// in: a text field. out: length 1..OTA_SIG_FIELD_MAX of [A-Za-z0-9._-], else 0.
inline size_t otaSigFieldLen(const char* s) {
  if (!s) return 0;
  size_t n = 0;
  for (; s[n]; n++) {
    if (n >= OTA_SIG_FIELD_MAX) return 0;
    char c = s[n];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-';
    if (!ok) return 0;
  }
  return n;
}

// in: hex char. out: 0..15, or -1.
inline int otaSigHexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Signed bytes: domain tag and NUL, then alg, keyId, target and version as a
// one-byte length and the text, size as u32 big-endian, sha256 as 32 raw bytes.
// in: fields, buffer, its capacity, length out. out: OTA_SIG_OK and *outLen.
inline OtaSigResult otaSigEncode(const OtaSigFields& f, uint8_t* out, size_t cap,
                                 size_t* outLen) {
  if (outLen) *outLen = 0;
  if (!out || !outLen) return OTA_SIG_ENCODE_CAP;
  const char* text[4] = {f.alg, f.keyId, f.target, f.version};
  size_t lens[4];
  size_t need = sizeof(OTA_SIG_DOMAIN) + 4u + 32u;
  for (int i = 0; i < 4; i++) {
    lens[i] = otaSigFieldLen(text[i]);
    if (lens[i] == 0) return OTA_SIG_FIELD_BAD;
    need += 1u + lens[i];
  }
  int major = 0, minor = 0, patch = 0;
  if (!otaParseVersion(f.version, &major, &minor, &patch)) return OTA_SIG_VERSION_BAD;
  if (f.size == 0 || f.size > 0xFFFFFFFFull) return OTA_SIG_SIZE_BAD;
  if (!f.sha256 || strlen(f.sha256) != OTA_SHA256_HEX_LEN) return OTA_SIG_SHA_BAD;
  uint8_t sha[32];
  for (int i = 0; i < 32; i++) {
    int hi = otaSigHexNibble(f.sha256[2 * i]);
    int lo = otaSigHexNibble(f.sha256[2 * i + 1]);
    if (hi < 0 || lo < 0) return OTA_SIG_SHA_BAD;
    sha[i] = (uint8_t)((hi << 4) | lo);
  }
  if (cap < need) return OTA_SIG_ENCODE_CAP;

  size_t n = 0;
  memcpy(out, OTA_SIG_DOMAIN, sizeof(OTA_SIG_DOMAIN));
  n += sizeof(OTA_SIG_DOMAIN);
  for (int i = 0; i < 4; i++) {
    out[n++] = (uint8_t)lens[i];
    memcpy(out + n, text[i], lens[i]);
    n += lens[i];
  }
  const uint32_t size = (uint32_t)f.size;
  out[n++] = (uint8_t)(size >> 24);
  out[n++] = (uint8_t)(size >> 16);
  out[n++] = (uint8_t)(size >> 8);
  out[n++] = (uint8_t)size;
  memcpy(out + n, sha, sizeof(sha));
  n += sizeof(sha);
  *outLen = n;
  return OTA_SIG_OK;
}

// in: base64 char. out: 0..63, or -1. Standard alphabet only.
inline int otaSigB64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

// Strict padded base64: no whitespace, unused bits zero, so one signature has
// exactly one text form. in: text, buffer, wanted length. out: true on exactly want bytes.
inline bool otaSigB64Decode(const char* in, uint8_t* out, size_t want) {
  if (!in || !out) return false;
  const size_t len = strlen(in);
  if (len == 0 || len % 4 != 0) return false;
  const size_t pad = (in[len - 1] == '=') + (in[len - 2] == '=');
  if (len / 4 * 3 - pad != want) return false;
  size_t n = 0;
  for (size_t i = 0; i < len; i += 4) {
    const bool last = i + 4 == len;
    int v[4];
    for (int k = 0; k < 4; k++) {
      const bool padSlot = last && k >= 4 - (int)pad;
      v[k] = padSlot ? 0 : otaSigB64Value(in[i + k]);
      if (v[k] < 0) return false;
    }
    const uint32_t w = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) | ((uint32_t)v[2] << 6) | (uint32_t)v[3];
    if (last && pad == 2 && (w & 0xFFFFu) != 0) return false;
    if (last && pad == 1 && (w & 0xFFu) != 0) return false;
    out[n++] = (uint8_t)(w >> 16);
    if (n < want) out[n++] = (uint8_t)(w >> 8);
    if (n < want) out[n++] = (uint8_t)w;
  }
  return true;
}

// in: key id, trusted table, its length. out: the key, or nullptr.
inline const OtaSigKey* otaSigFindKey(const char* id, const OtaSigKey* keys, size_t n) {
  if (!id || !keys) return nullptr;
  for (size_t i = 0; i < n; i++) {
    if (keys[i].id && strcmp(keys[i].id, id) == 0) return &keys[i];
  }
  return nullptr;
}

// Whole manifest check, cheapest refusals first, the verifier last. A null
// verifier refuses. in: fields, this build's target, trusted keys, verifier.
// out: OTA_SIG_OK only for an allowed alg, a known key, this board and a valid signature.
inline OtaSigResult otaSigCheck(const OtaSigFields& f, const char* deviceTarget,
                                const OtaSigKey* keys, size_t nKeys, OtaSigVerifyFn verify) {
  if (!f.alg || !*f.alg) return OTA_SIG_ALG_MISSING;
  if (strcmp(f.alg, OTA_SIG_ALG_ED25519) != 0) return OTA_SIG_ALG_REFUSED;
  if (!f.keyId || !*f.keyId) return OTA_SIG_KEY_ID_MISSING;
  const OtaSigKey* key = otaSigFindKey(f.keyId, keys, nKeys);
  if (!key) return OTA_SIG_KEY_UNKNOWN;
  if (!f.target || !*f.target) return OTA_SIG_TARGET_MISSING;
  if (!deviceTarget || strcmp(f.target, deviceTarget) != 0) return OTA_SIG_TARGET_MISMATCH;
  if (!f.sig || !*f.sig) return OTA_SIG_SIG_MISSING;
  uint8_t sig[OTA_SIG_LEN];
  if (!otaSigB64Decode(f.sig, sig, sizeof(sig))) return OTA_SIG_SIG_MALFORMED;
  uint8_t msg[OTA_SIG_MSG_MAX];
  size_t msgLen = 0;
  const OtaSigResult enc = otaSigEncode(f, msg, sizeof(msg), &msgLen);
  if (enc != OTA_SIG_OK) return enc;
  if (!verify || !verify(key->pk, msg, msgLen, sig)) return OTA_SIG_INVALID;
  return OTA_SIG_OK;
}
