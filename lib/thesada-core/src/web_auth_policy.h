// thesada-fw - web_auth_policy.h
// Pure decision logic for HTTP admin auth. No Arduino deps, so it is
// host-unit-testable. Default (or empty) credentials must never serve the
// authenticated surface (F2) - the veto beats Bearer tokens too, so a token
// minted before a password reset cannot outlive the reset.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

// The shipped default password. A missing or empty web.password resolves to
// this via the config fallback, and an explicit "" must not authenticate.
inline bool webAuthPassIsDefault(const char* pass) {
  return !pass || !*pass || strcmp(pass, "changeme") == 0;
}

// Admit iff a real password is set AND one of the two schemes verified.
// Default password vetoes everything, including a valid Bearer token.
inline bool webAuthAllowed(bool passIsDefault, bool bearerValid, bool basicOk) {
  if (passIsDefault) return false;
  return bearerValid || basicOk;
}

// Safe methods per RFC 9110. Anything else - unknown or missing included -
// counts as state-changing, so a new verb is refused rather than waved through.
inline bool webAuthMethodChangesState(const char* method) {
  if (!method) return true;
  return !(strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 ||
           strcmp(method, "OPTIONS") == 0);
}

// A cross-site request replays cached Basic credentials; Bearer cannot ride
// along that way. Refuse Basic for that one shape - curl sends no header.
// stateChanging is the caller's verdict: the method, OR a route whose GET has
// a side effect (/api/ws/token mints a WS grant, so it counts).
// What the login rate limiter counts. A refusal by policy, or a request that
// carried no credential at all, is not a guess - counting either lets a
// foreign page lock the operator out of a device it cannot even read.
// A body whose chunk 0 already passed auth (chunk0Accepted) is no guess when
// its token expires before the last byte.
inline bool webAuthCountsAsGuess(bool allowed, bool basicAllowed,
                                 bool credentialOffered, bool chunk0Accepted = false) {
  return !allowed && basicAllowed && credentialOffered && !chunk0Accepted;
}

// in: decoded Basic credential and its length, the configured pair.
// out: true only for exactly "user:pass". Time depends on the configured
// pair's length only, never on where the first wrong byte is.
inline bool webAuthBasicEq(const char* got, size_t gotLen, const char* user, const char* pass) {
  if (!got || !user || !pass) return false;
  const size_t ul = strlen(user), pl = strlen(pass), el = ul + 1 + pl;
  unsigned diff = gotLen != el ? 1u : 0u;
  for (size_t i = 0; i < el; i++) {
    const char e = i < ul ? user[i] : i == ul ? ':' : pass[i - ul - 1];
    const char g = i < gotLen ? got[i] : '\0';
    diff |= (unsigned)(uint8_t)(e ^ g);
  }
  return diff == 0;
}

inline bool webAuthBasicAllowed(bool stateChanging, const char* secFetchSite) {
  if (!secFetchSite || !*secFetchSite) return true;
  if (!stateChanging) return true;
  return strcmp(secFetchSite, "cross-site") != 0;
}

enum WebAuthScheme { WEB_AUTH_NONE = 0, WEB_AUTH_BEARER, WEB_AUTH_BASIC };

// The scheme name is case-insensitive (RFC 9110). in: Authorization value,
// rest out. out: the scheme, rest set past "<scheme> " or nullptr.
inline WebAuthScheme webAuthScheme(const char* header, const char** rest) {
  if (rest) *rest = nullptr;
  if (!header) return WEB_AUTH_NONE;
  if (strncasecmp(header, "Bearer ", 7) == 0) {
    if (rest) *rest = header + 7;
    return WEB_AUTH_BEARER;
  }
  if (strncasecmp(header, "Basic ", 6) == 0) {
    if (rest) *rest = header + 6;
    return WEB_AUTH_BASIC;
  }
  return WEB_AUTH_NONE;
}
