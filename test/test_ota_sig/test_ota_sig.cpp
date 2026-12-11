// Host-native unit tests for ota_sig_policy.h - the manifest signature policy:
// alg allowlist, key lookup, target match, the signed-bytes encoder and the
// strict base64 signature decode. The verifier is a fake: the real Ed25519
// check runs on device.
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "ota_sig_policy.h"
#include <string.h>

// Same bytes as tests/vectors/ota_sig_v1.json signed_hex. tests/test_manifest_sig.py
// checks the two agree and that scripts/generate_manifest.py encodes the same.
static const char* VECTOR_HEX =
    "746865736164612d6f74612d6d616e69666573742d763100076564323535313906746573742d30"
    "0965737033322d6f77620732362e31322e310012d687e3b0c44298fc1c149afbf4c8996fb92427"
    "ae41e4649b934ca495991b7852b855";

static const char* SHA_EMPTY =
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
static const char* SHA_EMPTY_UPPER =
    "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855";

// Synthetic, not key material: sig is 0x40..0x7f, pk is 0x00..0x1f.
static const char* SIG_B64 =
    "QEFCQ0RFRkdISUpLTE1OT1BRUlNUVVZXWFlaW1xdXl9gYWJjZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXp7fH1+fw==";

static OtaSigKey KEYS[2];
static uint8_t g_expectMsg[OTA_SIG_MSG_MAX];
static size_t g_expectLen = 0;
static int g_calls = 0;

static size_t hexToBytes(const char* hex, uint8_t* out, size_t cap) {
  size_t n = strlen(hex) / 2;
  if (n > cap) return 0;
  for (size_t i = 0; i < n; i++) {
    out[i] = (uint8_t)((otaSigHexNibble(hex[2 * i]) << 4) | otaSigHexNibble(hex[2 * i + 1]));
  }
  return n;
}

// Accepts only the fixture key, the vector bytes and the fixture signature.
static bool fakeVerify(const uint8_t* pk, const uint8_t* msg, size_t msgLen, const uint8_t* sig) {
  g_calls++;
  for (int i = 0; i < OTA_SIG_PK_LEN; i++) {
    if (pk[i] != (uint8_t)i) return false;
  }
  for (int i = 0; i < OTA_SIG_LEN; i++) {
    if (sig[i] != (uint8_t)(0x40 + i)) return false;
  }
  return msgLen == g_expectLen && memcmp(msg, g_expectMsg, msgLen) == 0;
}

static OtaSigFields good(void) {
  OtaSigFields f;
  f.alg = "ed25519";
  f.keyId = "test-0";
  f.target = "esp32-owb";
  f.version = "26.12.1";
  f.size = 1234567;
  f.sha256 = SHA_EMPTY;
  f.sig = SIG_B64;
  return f;
}

static OtaSigResult check(const OtaSigFields& f, const char* device = "esp32-owb") {
  return otaSigCheck(f, device, KEYS, 2, fakeVerify);
}

void setUp(void) {
  g_calls = 0;
  g_expectLen = hexToBytes(VECTOR_HEX, g_expectMsg, sizeof(g_expectMsg));
  KEYS[0].id = "spare-1";
  memset(KEYS[0].pk, 0xAA, OTA_SIG_PK_LEN);
  KEYS[1].id = "test-0";
  for (int i = 0; i < OTA_SIG_PK_LEN; i++) KEYS[1].pk[i] = (uint8_t)i;
}
void tearDown(void) {}

// ---- Encoder ---------------------------------------------------------------

void test_vector_encodes_to_shared_bytes(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(good(), out, sizeof(out), &n));
  TEST_ASSERT_EQUAL_UINT(g_expectLen, n);
  TEST_ASSERT_EQUAL_MEMORY(g_expectMsg, out, n);
}

void test_sha_case_does_not_change_bytes(void) {
  OtaSigFields f = good();
  f.sha256 = SHA_EMPTY_UPPER;
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(f, out, sizeof(out), &n));
  TEST_ASSERT_EQUAL_MEMORY(g_expectMsg, out, n);
}

void test_encode_refuses_small_buffer(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 7;
  TEST_ASSERT_EQUAL(OTA_SIG_ENCODE_CAP, otaSigEncode(good(), out, g_expectLen - 1, &n));
  TEST_ASSERT_EQUAL_UINT(0, n);
  TEST_ASSERT_EQUAL(OTA_SIG_ENCODE_CAP, otaSigEncode(good(), nullptr, sizeof(out), &n));
  TEST_ASSERT_EQUAL(OTA_SIG_ENCODE_CAP, otaSigEncode(good(), out, sizeof(out), nullptr));
}

void test_encode_exact_buffer_fits(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(good(), out, g_expectLen, &n));
  TEST_ASSERT_EQUAL_UINT(g_expectLen, n);
}

void test_encode_refuses_bad_text_fields(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  char longField[OTA_SIG_FIELD_MAX + 2];
  memset(longField, 'a', sizeof(longField) - 1);
  longField[sizeof(longField) - 1] = '\0';
  const char* bad[] = {longField, "esp32 owb", "esp32/owb", "\xc3\xa9", ""};
  for (const char* b : bad) {
    OtaSigFields f = good();
    f.target = b;
    TEST_ASSERT_EQUAL(OTA_SIG_FIELD_BAD, otaSigEncode(f, out, sizeof(out), &n));
  }
  OtaSigFields f = good();
  f.keyId = nullptr;
  TEST_ASSERT_EQUAL(OTA_SIG_FIELD_BAD, otaSigEncode(f, out, sizeof(out), &n));
  longField[OTA_SIG_FIELD_MAX] = '\0';
  f = good();
  f.target = longField;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(f, out, sizeof(out), &n));
}

void test_encode_refuses_bad_version(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  const char* bad[] = {"26.12", "26.12.1.1", "26.12.x", "26..1", "99999999999.1.1"};
  for (const char* b : bad) {
    OtaSigFields f = good();
    f.version = b;
    TEST_ASSERT_EQUAL(OTA_SIG_VERSION_BAD, otaSigEncode(f, out, sizeof(out), &n));
  }
}

void test_encode_refuses_bad_size(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  OtaSigFields f = good();
  f.size = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_SIZE_BAD, otaSigEncode(f, out, sizeof(out), &n));
  f.size = 0x100000000ull;
  TEST_ASSERT_EQUAL(OTA_SIG_SIZE_BAD, otaSigEncode(f, out, sizeof(out), &n));
  f.size = 0xFFFFFFFFull;
  TEST_ASSERT_EQUAL(OTA_SIG_OK, otaSigEncode(f, out, sizeof(out), &n));
}

void test_encode_refuses_bad_sha(void) {
  uint8_t out[OTA_SIG_MSG_MAX];
  size_t n = 0;
  const char* bad[] = {nullptr, "", "e3b0", "g3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                       "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b8550"};
  for (const char* b : bad) {
    OtaSigFields f = good();
    f.sha256 = b;
    TEST_ASSERT_EQUAL(OTA_SIG_SHA_BAD, otaSigEncode(f, out, sizeof(out), &n));
  }
}

// ---- Check -----------------------------------------------------------------

void test_good_fixture_is_accepted(void) {
  TEST_ASSERT_EQUAL(OTA_SIG_OK, check(good()));
  TEST_ASSERT_EQUAL(1, g_calls);
}

// Negative control: one flipped byte in each signed value fails the signature.
void test_flipped_signed_values_are_refused(void) {
  OtaSigFields f = good();
  f.sha256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b854";
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f));
  f = good();
  f.version = "26.12.2";
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f));
  f = good();
  f.size = 1234568;
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f));
  f = good();
  f.target = "esp32-owc";
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f, "esp32-owc"));
  f = good();
  f.sig = "QEFCQ0RFRkdISUpLTE1OT1BRUlNUVVZXWFlaW1xdXl9gYWJjZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXp7fH1+fg==";
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f));
  TEST_ASSERT_EQUAL(5, g_calls);
}

void test_other_board_is_refused_before_verify(void) {
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISMATCH, check(good(), "esp32-s3-carrier"));
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISMATCH, check(good(), nullptr));
  OtaSigFields f = good();
  f.target = nullptr;
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISSING, check(f));
  f.target = "";
  TEST_ASSERT_EQUAL(OTA_SIG_TARGET_MISSING, check(f));
  TEST_ASSERT_EQUAL(0, g_calls);
}

void test_alg_allowlist(void) {
  OtaSigFields f = good();
  f.alg = nullptr;
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_MISSING, check(f));
  f.alg = "";
  TEST_ASSERT_EQUAL(OTA_SIG_ALG_MISSING, check(f));
  const char* refused[] = {"none", "ED25519", "ed25519ph", "ed25519 ", "ml-dsa-65"};
  for (const char* a : refused) {
    f.alg = a;
    TEST_ASSERT_EQUAL(OTA_SIG_ALG_REFUSED, check(f));
  }
  TEST_ASSERT_EQUAL(0, g_calls);
}

void test_key_lookup(void) {
  OtaSigFields f = good();
  f.keyId = nullptr;
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_ID_MISSING, check(f));
  f.keyId = "";
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_ID_MISSING, check(f));
  f.keyId = "test-9";
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_UNKNOWN, check(f));
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_UNKNOWN, otaSigCheck(good(), "esp32-owb", KEYS, 0, fakeVerify));
  TEST_ASSERT_EQUAL(OTA_SIG_KEY_UNKNOWN, otaSigCheck(good(), "esp32-owb", nullptr, 2, fakeVerify));
  TEST_ASSERT_EQUAL(0, g_calls);
}

// The key id names a trusted key, but a different one signed: the fake refuses it.
void test_wrong_key_is_refused(void) {
  OtaSigFields f = good();
  f.keyId = "spare-1";
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, check(f));
  TEST_ASSERT_EQUAL(1, g_calls);
}

void test_missing_or_malformed_sig(void) {
  OtaSigFields f = good();
  f.sig = nullptr;
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MISSING, check(f));
  f.sig = "";
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MISSING, check(f));
  f.sig = "QEFC";
  TEST_ASSERT_EQUAL(OTA_SIG_SIG_MALFORMED, check(f));
  TEST_ASSERT_EQUAL(0, g_calls);
}

void test_encode_errors_reach_check(void) {
  OtaSigFields f = good();
  f.size = 0;
  TEST_ASSERT_EQUAL(OTA_SIG_SIZE_BAD, check(f));
  f = good();
  f.version = "26.12";
  TEST_ASSERT_EQUAL(OTA_SIG_VERSION_BAD, check(f));
  TEST_ASSERT_EQUAL(0, g_calls);
}

void test_no_verifier_fails_closed(void) {
  TEST_ASSERT_EQUAL(OTA_SIG_INVALID, otaSigCheck(good(), "esp32-owb", KEYS, 2, nullptr));
}

// ---- Base64 ----------------------------------------------------------------

void test_b64_strict(void) {
  uint8_t out[OTA_SIG_LEN];
  TEST_ASSERT_TRUE(otaSigB64Decode(SIG_B64, out, OTA_SIG_LEN));
  for (int i = 0; i < OTA_SIG_LEN; i++) TEST_ASSERT_EQUAL_HEX8(0x40 + i, out[i]);
  uint8_t three[3];
  TEST_ASSERT_TRUE(otaSigB64Decode("QEFC", three, 3));
  TEST_ASSERT_EQUAL_HEX8(0x42, three[2]);
  uint8_t two[2];
  TEST_ASSERT_TRUE(otaSigB64Decode("QEE=", two, 2));
  TEST_ASSERT_EQUAL_HEX8(0x41, two[1]);
  uint8_t one[1];
  TEST_ASSERT_TRUE(otaSigB64Decode("+w==", one, 1));
  TEST_ASSERT_EQUAL_HEX8(0xFB, one[0]);
  TEST_ASSERT_TRUE(otaSigB64Decode("/w==", one, 1));
  TEST_ASSERT_EQUAL_HEX8(0xFF, one[0]);
}

void test_b64_refuses_noncanonical(void) {
  uint8_t out[OTA_SIG_LEN];
  uint8_t two[2];
  uint8_t one[1];
  TEST_ASSERT_FALSE(otaSigB64Decode(nullptr, out, OTA_SIG_LEN));
  TEST_ASSERT_FALSE(otaSigB64Decode(SIG_B64, nullptr, OTA_SIG_LEN));
  TEST_ASSERT_FALSE(otaSigB64Decode(SIG_B64, out, OTA_SIG_LEN - 1));
  TEST_ASSERT_FALSE(otaSigB64Decode("QEFC", out, 4));
  TEST_ASSERT_FALSE(otaSigB64Decode("QEE", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("QEF=", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("QR==", one, 1));
  TEST_ASSERT_FALSE(otaSigB64Decode("QE-=", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("QE E", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("=EE=", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("Q=E=", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("QEE==", two, 2));
  TEST_ASSERT_FALSE(otaSigB64Decode("QEFCQ===", out, 4));
}

// ---- Reasons ---------------------------------------------------------------

void test_every_result_has_its_own_reason(void) {
  const OtaSigResult all[] = {OTA_SIG_OK, OTA_SIG_ALG_MISSING, OTA_SIG_ALG_REFUSED,
                              OTA_SIG_KEY_ID_MISSING, OTA_SIG_KEY_UNKNOWN, OTA_SIG_TARGET_MISSING,
                              OTA_SIG_TARGET_MISMATCH, OTA_SIG_FIELD_BAD, OTA_SIG_VERSION_BAD,
                              OTA_SIG_SIZE_BAD, OTA_SIG_SHA_BAD, OTA_SIG_SIG_MISSING,
                              OTA_SIG_SIG_MALFORMED, OTA_SIG_ENCODE_CAP, OTA_SIG_INVALID,
                              OTA_SIG_IMAGE_MISMATCH};
  const size_t n = sizeof(all) / sizeof(all[0]);
  for (size_t i = 0; i < n; i++) {
    const char* r = otaSigReason(all[i]);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_TRUE(*r);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(r, "unknown"));
    for (size_t j = 0; j < i; j++) TEST_ASSERT_NOT_EQUAL(0, strcmp(r, otaSigReason(all[j])));
  }
  TEST_ASSERT_EQUAL_STRING("unknown", otaSigReason((OtaSigResult)200));
}

// Observe checks the image only for a valid signature, never for a refusal or another mode.
void test_observe_image_gate(void) {
  TEST_ASSERT_TRUE(otaSigObserveImage(OTA_SIG_OBSERVED, OTA_SIG_OK));
  TEST_ASSERT_FALSE(otaSigObserveImage(OTA_SIG_OBSERVED, OTA_SIG_INVALID));
  TEST_ASSERT_FALSE(otaSigObserveImage(OTA_SIG_ACCEPTED, OTA_SIG_OK));
  TEST_ASSERT_FALSE(otaSigObserveImage(OTA_SIG_REFUSED, OTA_SIG_INVALID));
  TEST_ASSERT_FALSE(otaSigObserveImage(OTA_SIG_UNCHECKED, OTA_SIG_OK));
  TEST_ASSERT_FALSE(otaSigObserveImage(OTA_SIG_DEV_UNSIGNED, OTA_SIG_OK));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_vector_encodes_to_shared_bytes);
  RUN_TEST(test_sha_case_does_not_change_bytes);
  RUN_TEST(test_encode_refuses_small_buffer);
  RUN_TEST(test_encode_exact_buffer_fits);
  RUN_TEST(test_encode_refuses_bad_text_fields);
  RUN_TEST(test_encode_refuses_bad_version);
  RUN_TEST(test_encode_refuses_bad_size);
  RUN_TEST(test_encode_refuses_bad_sha);
  RUN_TEST(test_good_fixture_is_accepted);
  RUN_TEST(test_flipped_signed_values_are_refused);
  RUN_TEST(test_other_board_is_refused_before_verify);
  RUN_TEST(test_alg_allowlist);
  RUN_TEST(test_key_lookup);
  RUN_TEST(test_wrong_key_is_refused);
  RUN_TEST(test_missing_or_malformed_sig);
  RUN_TEST(test_encode_errors_reach_check);
  RUN_TEST(test_no_verifier_fails_closed);
  RUN_TEST(test_b64_strict);
  RUN_TEST(test_b64_refuses_noncanonical);
  RUN_TEST(test_every_result_has_its_own_reason);
  RUN_TEST(test_observe_image_gate);
  return UNITY_END();
}
