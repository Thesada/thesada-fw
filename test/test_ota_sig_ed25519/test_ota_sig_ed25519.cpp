// Host-native tests for the signed-OTA gate in ota_sig_policy.h with real
// Ed25519 from libsodium, the library the device verifies with. Throwaway test
// keys are made here from in-test seeds, no key leaves the test.
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include <string.h>
#include "ota_sig_policy.h"
#include <sodium.h>

static const char* SHA_A = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
static const char* SHA_B = "f3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

static OtaSigKey KEYS[3];
static uint8_t SK[3][64];
static char g_sig[96];
static char g_sigOther[96];
static char g_sigReserve[96];

static bool hostVerify(const uint8_t* pk, const uint8_t* msg, size_t msgLen, const uint8_t* sig) {
  return crypto_sign_verify_detached(sig, msg, msgLen, pk) == 0;
}

static void b64(const uint8_t* in, size_t n, char* out) {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t w = (uint32_t)in[i] << 16;
    if (i + 1 < n) w |= (uint32_t)in[i + 1] << 8;
    if (i + 2 < n) w |= in[i + 2];
    out[o++] = A[(w >> 18) & 63];
    out[o++] = A[(w >> 12) & 63];
    out[o++] = i + 1 < n ? A[(w >> 6) & 63] : '=';
    out[o++] = i + 2 < n ? A[w & 63] : '=';
  }
  out[o] = '\0';
}

static OtaSigFields fields(void) {
  OtaSigFields f;
  f.alg = "ed25519";
  f.keyId = "daily-1";
  f.target = "esp32-owb";
  f.version = "26.12.4";
  f.size = 1700000;
  f.sha256 = SHA_A;
  f.sig = nullptr;
  return f;
}

// in: fields, signing key index, out buffer. Signs the device encoding of f.
static void sign(const OtaSigFields& f, int k, char* out) {
  uint8_t msg[OTA_SIG_MSG_MAX];
  size_t n = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(f, msg, sizeof(msg), &n));
  uint8_t sig[OTA_SIG_LEN];
  TEST_ASSERT_EQUAL_INT(0, crypto_sign_detached(sig, nullptr, msg, n, SK[k]));
  b64(sig, sizeof(sig), out);
}

static OtaSigVerdict verdict(const OtaSigFields& f, OtaSigResult* why,
                             const char* device = "esp32-owb", bool devMode = false) {
  return otaSigVerdict(f, device, KEYS, 3, hostVerify, devMode, why);
}

void setUp(void) {
  TEST_ASSERT_TRUE(sodium_init() >= 0);
  static const char* ids[3] = {"daily-1", "spare-1", "reserve-1"};
  for (int k = 0; k < 3; k++) {
    uint8_t seed[32];
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(i * 7 + 13 * k + 1);
    TEST_ASSERT_EQUAL_INT(0, crypto_sign_seed_keypair(KEYS[k].pk, SK[k], seed));
    KEYS[k].id = ids[k];
  }
  OtaSigFields f = fields();
  sign(f, 0, g_sig);
  f.keyId = "spare-1";
  sign(f, 1, g_sigOther);
  f.keyId = "reserve-1";
  sign(f, 2, g_sigReserve);
}
void tearDown(void) {}

// RFC 8032 section 7.1 test 1: the host verifier is plain Ed25519.
void test_host_verifier_is_rfc8032_ed25519(void) {
  static const uint8_t pk[32] = {
      0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b, 0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a,
      0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6, 0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a};
  uint8_t sig[64] = {
      0xe5, 0x56, 0x43, 0x00, 0xc3, 0x60, 0xac, 0x72, 0x90, 0x86, 0xe2, 0xcc, 0x80, 0x6e, 0x82, 0x8a,
      0x84, 0x87, 0x7f, 0x1e, 0xb8, 0xe5, 0xd9, 0x74, 0xd8, 0x73, 0xe0, 0x65, 0x22, 0x49, 0x01, 0x55,
      0x5f, 0xb8, 0x82, 0x15, 0x90, 0xa3, 0x3b, 0xac, 0xc6, 0x1e, 0x39, 0x70, 0x1c, 0xf9, 0xb4, 0x6b,
      0xd2, 0x5b, 0xf5, 0xf0, 0x59, 0x5b, 0xbe, 0x24, 0x65, 0x51, 0x41, 0x43, 0x8e, 0x7a, 0x10, 0x0b};
  static const uint8_t empty[1] = {0};
  TEST_ASSERT_TRUE(hostVerify(pk, empty, 0, sig));
  sig[0] ^= 1;
  TEST_ASSERT_FALSE(hostVerify(pk, empty, 0, sig));
}

void test_signed_manifest_is_accepted(void) {
  OtaSigFields f = fields();
  f.sig = g_sig;
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
}

void test_second_trusted_key_is_accepted(void) {
  OtaSigFields f = fields();
  f.keyId = "spare-1";
  f.sig = g_sigOther;
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED, verdict(f, &why));
}

// Negative control: each signed value changed after signing is refused.
void test_changed_signed_value_is_refused(void) {
  OtaSigResult why = OTA_SIG_OK;
  OtaSigFields f = fields();
  f.sig = g_sig;
  f.sha256 = SHA_B;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);

  f = fields();
  f.sig = g_sig;
  f.version = "26.12.5";
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);

  f = fields();
  f.sig = g_sig;
  f.size = 1700001;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);

  f = fields();
  f.sig = g_sig;
  f.target = "esp32-owb-debug";
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb-debug"));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);
}

void test_flipped_signature_byte_is_refused(void) {
  char bad[96];
  memcpy(bad, g_sig, sizeof(bad));
  bad[5] = bad[5] == 'A' ? 'B' : 'A';
  OtaSigFields f = fields();
  f.sig = bad;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);
}

// A signature by one trusted key named as the other is refused.
void test_signature_under_other_key_id_is_refused(void) {
  OtaSigFields f = fields();
  f.keyId = "spare-1";
  f.sig = g_sig;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);
}

// A manifest validly signed for another env is refused on this one, and the
// same manifest is accepted on the env it names (the control).
void test_signed_for_other_target_is_refused(void) {
  OtaSigFields f = fields();
  f.target = "esp32-owb-debug";
  char sig[96];
  sign(f, 0, sig);
  f.sig = sig;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb"));
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISMATCH, why);
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb-rescue"));
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISMATCH, why);
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED, verdict(f, &why, "esp32-owb-debug"));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
}

// Dev mode takes a manifest that carries no signature fields at all. size and
// target may be there, the generator always writes them.
void test_dev_mode_takes_unsigned_manifest(void) {
  OtaSigFields f;
  memset(&f, 0, sizeof(f));
  f.version = "26.12.4";
  f.sha256 = SHA_A;
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_DEV_UNSIGNED, verdict(f, &why, "esp32-owb", true));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
  f.target = "esp32-owb";
  f.size = 1700000;
  f.alg = "";
  f.keyId = "";
  f.sig = "";
  TEST_ASSERT_EQUAL(OTA_SIG_DEV_UNSIGNED, verdict(f, &why, "esp32-owb", true));
  TEST_ASSERT_TRUE(otaSigUnsigned(f));
}

// Negative control: the same unsigned manifest without dev mode is refused.
void test_dev_mode_off_refuses_unsigned_manifest(void) {
  OtaSigFields f;
  memset(&f, 0, sizeof(f));
  f.version = "26.12.4";
  f.sha256 = SHA_A;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb", false));
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_MISSING, why);
}

// Dev mode is not "accept anything": a manifest that carries any signature
// field is checked in full, so a bad signature or another target is refused.
void test_dev_mode_still_checks_signed_manifest(void) {
  OtaSigResult why = OTA_SIG_OK;
  OtaSigFields f = fields();
  f.sig = g_sig;
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED, verdict(f, &why, "esp32-owb", true));

  char bad[96];
  memcpy(bad, g_sig, sizeof(bad));
  bad[5] = bad[5] == 'A' ? 'B' : 'A';
  f.sig = bad;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb", true));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);

  f = fields();
  f.sig = g_sig;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb-debug", true));
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISMATCH, why);

  f = fields();
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb", true));
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MISSING, why);
  TEST_ASSERT_FALSE(otaSigUnsigned(f));

  f = fields();
  f.alg = nullptr;
  f.keyId = nullptr;
  f.sig = g_sig;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why, "esp32-owb", true));
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_MISSING, why);
}

// A key-free dev build stays UNCHECKED, as every key-free build.
void test_dev_mode_without_key_is_unchecked(void) {
  OtaSigFields f;
  memset(&f, 0, sizeof(f));
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED,
                    otaSigVerdict(f, "esp32-owb", nullptr, 0, nullptr, true, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
}

// A key-free build installs exactly what it installs today.
void test_no_trusted_key_leaves_manifest_unchecked(void) {
  OtaSigFields f;
  memset(&f, 0, sizeof(f));
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED,
                    otaSigVerdict(f, "esp32-owb", nullptr, 0, nullptr, false, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED, otaSigVerdict(f, nullptr, KEYS, 0, hostVerify, false, nullptr));
}

// With a key compiled in, nothing on the manifest switches the check off.
void test_key_set_refuses_unsigned_manifest(void) {
  OtaSigFields f;
  memset(&f, 0, sizeof(f));
  f.version = "26.12.4";
  f.sha256 = SHA_A;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_MISSING, why);

  f = fields();
  f.alg = "none";
  f.sig = g_sig;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_REFUSED, why);

  f = fields();
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MISSING, why);

  f = fields();
  f.sig = g_sig;
  f.size = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_SIZE_BAD, why);
}

// A count with no table, or no verifier, fails closed.
void test_broken_key_table_or_verifier_fails_closed(void) {
  OtaSigFields f = fields();
  f.sig = g_sig;
  OtaSigResult why = OTA_SIG_OK;
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, otaSigVerdict(f, "esp32-owb", nullptr, 2, hostVerify, false, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_UNKNOWN, why);
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, otaSigVerdict(f, "esp32-owb", KEYS, 2, nullptr, false, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, why);
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, otaSigVerdict(f, nullptr, KEYS, 2, hostVerify, false, nullptr));
}

void test_refusal_reasons_are_kebab_case(void) {
  TEST_ASSERT_EQUAL_STRING("sig-invalid", otaSigRefusal(OTA_SIG_INVALID));
  TEST_ASSERT_EQUAL_STRING("sig-alg-missing", otaSigRefusal(OTA_SIG_ALG_MISSING));
  TEST_ASSERT_EQUAL_STRING("sig-key-unknown", otaSigRefusal(OTA_SIG_KEY_UNKNOWN));
  TEST_ASSERT_EQUAL_STRING("sig-target-mismatch", otaSigRefusal(OTA_SIG_TARGET_MISMATCH));
  TEST_ASSERT_EQUAL_STRING("sig-image-mismatch", otaSigRefusal(OTA_SIG_IMAGE_MISMATCH));
  for (int r = OTA_SIG_OK; r <= OTA_SIG_IMAGE_MISMATCH; r++) {
    const char* s = otaSigRefusal((OtaSigResult)r);
    TEST_ASSERT_EQUAL_INT(0, strncmp(s, "sig-", 4));
    for (const char* p = s; *p; p++) {
      TEST_ASSERT_TRUE((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-');
    }
  }
  TEST_ASSERT_EQUAL_STRING("sig-unknown", otaSigRefusal((OtaSigResult)200));
}

// The upload path: what arrived must be the signed size and digest.
void test_image_matches_signed_size_and_digest(void) {
  uint8_t d[32];
  for (int i = 0; i < 32; i++) {
    d[i] = (uint8_t)((otaSigHexNibble(SHA_A[2 * i]) << 4) | otaSigHexNibble(SHA_A[2 * i + 1]));
  }
  TEST_ASSERT_TRUE(otaSigImageMatches(SHA_A, 1700000, d, 1700000));
  TEST_ASSERT_TRUE(otaSigImageMatches(
      "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855", 1700000, d, 1700000));
  TEST_ASSERT_FALSE(otaSigImageMatches(SHA_A, 1700000, d, 1699999));
  TEST_ASSERT_FALSE(otaSigImageMatches(SHA_B, 1700000, d, 1700000));
  d[31] ^= 1;
  TEST_ASSERT_FALSE(otaSigImageMatches(SHA_A, 1700000, d, 1700000));
  d[31] ^= 1;
  TEST_ASSERT_FALSE(otaSigImageMatches(SHA_A, 0, d, 0));
  TEST_ASSERT_FALSE(otaSigImageMatches(nullptr, 1700000, d, 1700000));
  TEST_ASSERT_FALSE(otaSigImageMatches(SHA_A, 1700000, nullptr, 1700000));
  TEST_ASSERT_FALSE(otaSigImageMatches("e3b0", 1700000, d, 1700000));
  TEST_ASSERT_FALSE(otaSigImageMatches(
      "g3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", 1700000, d, 1700000));
}

void test_size_text_parse(void) {
  TEST_ASSERT_EQUAL_UINT64(1700000, otaSigParseSize("1700000"));
  TEST_ASSERT_EQUAL_UINT64(4294967295ull, otaSigParseSize("4294967295"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize("4294967296"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize("99999999999"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize(""));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize(nullptr));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize("-1"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize("+5"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize("12a"));
  TEST_ASSERT_EQUAL_UINT64(0, otaSigParseSize(" 12"));
}

// Manifest text into a fixed buffer: one that does not fit can never verify.
void test_copy_field_marks_overlong_text(void) {
  char buf[8];
  TEST_ASSERT_TRUE(otaSigCopyField(buf, sizeof(buf), "daily-1"));
  TEST_ASSERT_EQUAL_STRING("daily-1", buf);
  TEST_ASSERT_TRUE(otaSigCopyField(buf, sizeof(buf), nullptr));
  TEST_ASSERT_EQUAL_STRING("", buf);
  TEST_ASSERT_FALSE(otaSigCopyField(buf, sizeof(buf), "daily-12"));
  TEST_ASSERT_EQUAL_STRING("!", buf);
  TEST_ASSERT_EQUAL_size_t(0, otaSigFieldLen(buf));
  TEST_ASSERT_FALSE(otaSigCopyField(nullptr, 4, "a"));
  TEST_ASSERT_FALSE(otaSigCopyField(buf, 1, "a"));
  TEST_ASSERT_EQUAL_STRING("", buf);
}

// Daily, spare and the break-glass reserve are each trusted on their own.
void test_reserve_key_is_accepted(void) {
  OtaSigFields f = fields();
  f.keyId = "reserve-1";
  f.sig = g_sigReserve;
  OtaSigResult why = OTA_SIG_INVALID;
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
  f.keyId = "reserve-2";
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, verdict(f, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_UNKNOWN, why);
}

// Rollout step 2: a keyed build without OTA_SIG_ENFORCE runs the full check,
// keeps the reason and installs as a key-free build. Enforce keeps the verdict.
void test_observe_mode_records_and_does_not_refuse(void) {
  char bad[96];
  memcpy(bad, g_sig, sizeof(bad));
  bad[5] = bad[5] == 'A' ? 'B' : 'A';
  OtaSigFields good = fields();
  good.sig = g_sig;
  OtaSigFields badSig = fields();
  badSig.sig = bad;
  OtaSigFields noneAlg = fields();
  noneAlg.alg = "none";
  noneAlg.sig = g_sig;
  OtaSigFields unknownAlg = fields();
  unknownAlg.alg = "ml-dsa-65";
  unknownAlg.sig = g_sig;
  OtaSigFields noAlg = fields();
  noAlg.alg = nullptr;
  noAlg.sig = g_sig;
  OtaSigFields unknownKey = fields();
  unknownKey.keyId = "daily-9";
  unknownKey.sig = g_sig;
  OtaSigFields unsignedF;
  memset(&unsignedF, 0, sizeof(unsignedF));
  unsignedF.version = "26.12.4";
  unsignedF.sha256 = SHA_A;
  OtaSigFields otherSha = fields();
  otherSha.sig = g_sig;
  otherSha.sha256 = SHA_B;
  struct Case {
    const OtaSigFields* f;
    const char* device;
    OtaSigVerdict enforced;
    OtaSigResult why;
  } cases[] = {
      {&good, "esp32-owb", OTA_SIG_ACCEPTED, OTA_SIG_OK},
      {&badSig, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_INVALID},
      {&noneAlg, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_ALG_REFUSED},
      {&unknownAlg, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_ALG_REFUSED},
      {&noAlg, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_ALG_MISSING},
      {&unknownKey, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_KEY_UNKNOWN},
      {&unsignedF, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_ALG_MISSING},
      {&otherSha, "esp32-owb", OTA_SIG_REFUSED, OTA_SIG_INVALID},
      {&good, "esp32-owb-rescue", OTA_SIG_REFUSED, OTA_SIG_TARGET_MISMATCH},
  };
  for (const Case& c : cases) {
    OtaSigResult why = OTA_SIG_ENCODE_CAP;
    const OtaSigVerdict v = verdict(*c.f, &why, c.device);
    TEST_ASSERT_EQUAL(c.enforced, v);
    TEST_ASSERT_EQUAL(c.why, why);
    TEST_ASSERT_EQUAL(c.enforced, otaSigApplyMode(v, true));
    TEST_ASSERT_EQUAL(OTA_SIG_OBSERVED, otaSigApplyMode(v, false));
  }
}

// Observe changes only ACCEPTED and REFUSED. A key-free or dev-unsigned verdict
// is the same in both modes.
void test_observe_mode_keeps_other_verdicts(void) {
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED, otaSigApplyMode(OTA_SIG_UNCHECKED, false));
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED, otaSigApplyMode(OTA_SIG_UNCHECKED, true));
  TEST_ASSERT_EQUAL(OTA_SIG_DEV_UNSIGNED, otaSigApplyMode(OTA_SIG_DEV_UNSIGNED, false));
  TEST_ASSERT_EQUAL(OTA_SIG_DEV_UNSIGNED, otaSigApplyMode(OTA_SIG_DEV_UNSIGNED, true));
  TEST_ASSERT_EQUAL(OTA_SIG_OBSERVED, otaSigApplyMode(OTA_SIG_OBSERVED, false));
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED, otaSigApplyMode(OTA_SIG_OBSERVED, true));
}

// The composed device verdict: the same fixtures observe without the flag and
// keep their verdict with it, a key-free build stays UNCHECKED either way.
void test_device_verdict_applies_the_mode(void) {
  OtaSigFields good = fields();
  good.sig = g_sig;
  OtaSigFields bad = fields();
  OtaSigResult why = OTA_SIG_ENCODE_CAP;
  TEST_ASSERT_EQUAL(OTA_SIG_ACCEPTED,
                    otaSigDeviceVerdict(good, "esp32-owb", KEYS, 3, hostVerify, false, true, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OBSERVED,
                    otaSigDeviceVerdict(good, "esp32-owb", KEYS, 3, hostVerify, false, false, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OK, why);
  TEST_ASSERT_EQUAL(OTA_SIG_REFUSED,
                    otaSigDeviceVerdict(bad, "esp32-owb", KEYS, 3, hostVerify, false, true, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_OBSERVED,
                    otaSigDeviceVerdict(bad, "esp32-owb", KEYS, 3, hostVerify, false, false, &why));
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MISSING, why);
  TEST_ASSERT_EQUAL(OTA_SIG_UNCHECKED,
                    otaSigDeviceVerdict(bad, "esp32-owb", nullptr, 0, hostVerify, false, true, &why));
}

// The mode name for device info: off without keys, else observe or enforce.
void test_sig_mode_name(void) {
  TEST_ASSERT_EQUAL_STRING("off", otaSigModeName(0, false));
  TEST_ASSERT_EQUAL_STRING("off", otaSigModeName(0, true));
  TEST_ASSERT_EQUAL_STRING("observe", otaSigModeName(3, false));
  TEST_ASSERT_EQUAL_STRING("enforce", otaSigModeName(3, true));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_host_verifier_is_rfc8032_ed25519);
  RUN_TEST(test_signed_manifest_is_accepted);
  RUN_TEST(test_second_trusted_key_is_accepted);
  RUN_TEST(test_reserve_key_is_accepted);
  RUN_TEST(test_observe_mode_records_and_does_not_refuse);
  RUN_TEST(test_observe_mode_keeps_other_verdicts);
  RUN_TEST(test_sig_mode_name);
  RUN_TEST(test_device_verdict_applies_the_mode);
  RUN_TEST(test_changed_signed_value_is_refused);
  RUN_TEST(test_flipped_signature_byte_is_refused);
  RUN_TEST(test_signature_under_other_key_id_is_refused);
  RUN_TEST(test_signed_for_other_target_is_refused);
  RUN_TEST(test_dev_mode_takes_unsigned_manifest);
  RUN_TEST(test_dev_mode_off_refuses_unsigned_manifest);
  RUN_TEST(test_dev_mode_still_checks_signed_manifest);
  RUN_TEST(test_dev_mode_without_key_is_unchecked);
  RUN_TEST(test_no_trusted_key_leaves_manifest_unchecked);
  RUN_TEST(test_key_set_refuses_unsigned_manifest);
  RUN_TEST(test_broken_key_table_or_verifier_fails_closed);
  RUN_TEST(test_refusal_reasons_are_kebab_case);
  RUN_TEST(test_image_matches_signed_size_and_digest);
  RUN_TEST(test_size_text_parse);
  RUN_TEST(test_copy_field_marks_overlong_text);
  return UNITY_END();
}
