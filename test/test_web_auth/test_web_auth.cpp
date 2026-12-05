// Host-native unit tests for web_auth_policy.h (default-creds admin veto).
// SPDX-License-Identifier: GPL-3.0-only
#include <unity.h>
#include "web_auth_policy.h"

void setUp(void) {}
void tearDown(void) {}

// --- webAuthPassIsDefault ---------------------------------------------------

void test_shipped_default_is_default(void) {
  TEST_ASSERT_TRUE(webAuthPassIsDefault("changeme"));
}

// Explicit empty and missing passwords must count as default - an empty
// web.password in config.json must not open the admin surface.
void test_empty_and_null_are_default(void) {
  TEST_ASSERT_TRUE(webAuthPassIsDefault(""));
  TEST_ASSERT_TRUE(webAuthPassIsDefault(nullptr));
}

void test_real_password_is_not_default(void) {
  TEST_ASSERT_FALSE(webAuthPassIsDefault("s3cret-Pw"));
  // Near-misses stay non-default: the veto is exact, not a prefix rule.
  TEST_ASSERT_FALSE(webAuthPassIsDefault("changeme2"));
  TEST_ASSERT_FALSE(webAuthPassIsDefault("Changeme"));
}

// --- webAuthAllowed -----------------------------------------------------------

// The F2 case: default password serves nothing, even with correct Basic auth.
void test_default_pass_vetoes_basic(void) {
  TEST_ASSERT_FALSE(webAuthAllowed(true, false, true));
}

// A Bearer token minted before a password reset must not outlive the reset.
void test_default_pass_vetoes_bearer(void) {
  TEST_ASSERT_FALSE(webAuthAllowed(true, true, false));
  TEST_ASSERT_FALSE(webAuthAllowed(true, true, true));
}

void test_real_pass_admits_either_scheme(void) {
  TEST_ASSERT_TRUE(webAuthAllowed(false, true, false));   // Bearer
  TEST_ASSERT_TRUE(webAuthAllowed(false, false, true));   // Basic
  TEST_ASSERT_TRUE(webAuthAllowed(false, true, true));
}

void test_real_pass_rejects_bad_creds(void) {
  TEST_ASSERT_FALSE(webAuthAllowed(false, false, false));
}

// --- webAuthMethodChangesState ------------------------------------------------

void test_read_methods_do_not_change_state(void) {
  TEST_ASSERT_FALSE(webAuthMethodChangesState("GET"));
  TEST_ASSERT_FALSE(webAuthMethodChangesState("HEAD"));
  TEST_ASSERT_FALSE(webAuthMethodChangesState("OPTIONS"));
}

void test_write_methods_change_state(void) {
  TEST_ASSERT_TRUE(webAuthMethodChangesState("POST"));
  TEST_ASSERT_TRUE(webAuthMethodChangesState("DELETE"));
  TEST_ASSERT_TRUE(webAuthMethodChangesState("PUT"));
  TEST_ASSERT_TRUE(webAuthMethodChangesState("PATCH"));
}

// An unknown or missing method is treated as unsafe, never waved through.
void test_unknown_method_counts_as_state_changing(void) {
  TEST_ASSERT_TRUE(webAuthMethodChangesState(nullptr));
  TEST_ASSERT_TRUE(webAuthMethodChangesState(""));
  TEST_ASSERT_TRUE(webAuthMethodChangesState("get"));
}

// --- webAuthBasicAllowed ------------------------------------------------------

// The CSRF case: a cross-site auto-submit form replays cached Basic creds.
void test_cross_site_write_refuses_basic(void) {
  TEST_ASSERT_FALSE(webAuthBasicAllowed(true, "cross-site"));
}

// A cross-site read changes nothing and the response is not readable
// cross-origin, so Basic still applies there.
void test_cross_site_read_keeps_basic(void) {
  TEST_ASSERT_TRUE(webAuthBasicAllowed(false, "cross-site"));
}

// GET /api/ws/token mints a WS grant and /ws/serial reaches the shell, so the
// caller declares the side effect and the rule applies despite the safe method.
void test_side_effect_read_is_refused_when_declared(void) {
  TEST_ASSERT_FALSE(webAuthMethodChangesState("GET"));      // method alone admits
  TEST_ASSERT_FALSE(webAuthBasicAllowed(true, "cross-site"));  // declaration refuses
}

// The device's own UI is same-origin; a bookmark or typed URL sends none.
void test_non_cross_site_values_keep_basic(void) {
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, "same-origin"));
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, "same-site"));
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, "none"));
}

// curl and pre-Sec-Fetch browsers send no header and must keep working.
void test_absent_header_keeps_basic(void) {
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, nullptr));
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, ""));
}

// Only the exact token refuses; a near-miss or case variant does not, so the
// rule never guesses at a value the browser did not send.
void test_near_miss_site_values_keep_basic(void) {
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, "cross-site-ish"));
  TEST_ASSERT_TRUE(webAuthBasicAllowed(true, "Cross-Site"));
}

// --- webAuthCountsAsGuess -----------------------------------------------------

void test_wrong_credential_is_a_guess(void) {
  TEST_ASSERT_TRUE(webAuthCountsAsGuess(false, true, true));
}

// The cross-site refusal never reached the password check, so it says nothing
// about whether the caller knows it - and a foreign page must not lock anyone out.
void test_policy_refusal_is_not_a_guess(void) {
  TEST_ASSERT_FALSE(webAuthCountsAsGuess(false, false, true));
}

// Nothing was attempted, so there is nothing to throttle.
void test_anonymous_request_is_not_a_guess(void) {
  TEST_ASSERT_FALSE(webAuthCountsAsGuess(false, true, false));
}

void test_success_is_never_a_guess(void) {
  TEST_ASSERT_FALSE(webAuthCountsAsGuess(true, true, true));
}

// --- webAuthBasicEq ---------------------------------------------------------

// The decoded user:pass matches only the exact pair.
void test_basic_eq_matches_the_exact_pair(void) {
  TEST_ASSERT_TRUE(webAuthBasicEq("admin:s3cret", 12, "admin", "s3cret"));
  TEST_ASSERT_FALSE(webAuthBasicEq("admin:s3cres", 12, "admin", "s3cret"));
  TEST_ASSERT_FALSE(webAuthBasicEq("admin:s3cre", 11, "admin", "s3cret"));
  TEST_ASSERT_FALSE(webAuthBasicEq("admin:s3cret!", 13, "admin", "s3cret"));
  TEST_ASSERT_FALSE(webAuthBasicEq("admi:ns3cret", 12, "admin", "s3cret"));
  TEST_ASSERT_FALSE(webAuthBasicEq("admin;s3cret", 12, "admin", "s3cret"));
  TEST_ASSERT_TRUE(webAuthBasicEq("a:b:c", 5, "a", "b:c"));
}

// A NUL inside the decoded bytes never shortens the compare.
void test_basic_eq_counts_every_decoded_byte(void) {
  const char got[] = {'a', 'd', 'm', 'i', 'n', ':', 'p', '\0', 'x'};
  TEST_ASSERT_FALSE(webAuthBasicEq(got, sizeof(got), "admin", "p"));
  TEST_ASSERT_FALSE(webAuthBasicEq(nullptr, 0, "admin", "p"));
  TEST_ASSERT_FALSE(webAuthBasicEq("x", 1, nullptr, "p"));
}

// --- a body whose chunk 0 was accepted ----------------------------------------

// A token that expires during the upload is refused at completion but is no guess.
void test_accepted_body_is_no_guess_at_completion(void) {
  TEST_ASSERT_FALSE(webAuthCountsAsGuess(false, true, true, /*chunk0Accepted=*/true));
  TEST_ASSERT_TRUE(webAuthCountsAsGuess(false, true, true, /*chunk0Accepted=*/false));
}

// The scheme name matches in any case, the credential starts past it.
void test_auth_scheme_is_case_insensitive(void) {
  const char* rest = nullptr;
  TEST_ASSERT_EQUAL(WEB_AUTH_BEARER, webAuthScheme("Bearer tok", &rest));
  TEST_ASSERT_EQUAL_STRING("tok", rest);
  TEST_ASSERT_EQUAL(WEB_AUTH_BEARER, webAuthScheme("bearer tok", &rest));
  TEST_ASSERT_EQUAL(WEB_AUTH_BEARER, webAuthScheme("BEARER tok", nullptr));
  TEST_ASSERT_EQUAL(WEB_AUTH_BASIC, webAuthScheme("Basic dTpw", &rest));
  TEST_ASSERT_EQUAL_STRING("dTpw", rest);
  TEST_ASSERT_EQUAL(WEB_AUTH_BASIC, webAuthScheme("bAsIc dTpw", &rest));
  TEST_ASSERT_EQUAL(WEB_AUTH_BASIC, webAuthScheme("Basic x", nullptr));
}

// Negative control: no separator, another scheme or nothing is no scheme.
void test_auth_scheme_refuses_others(void) {
  const char* rest = "stale";
  TEST_ASSERT_EQUAL(WEB_AUTH_NONE, webAuthScheme("Bearertok", &rest));
  TEST_ASSERT_NULL(rest);
  TEST_ASSERT_EQUAL(WEB_AUTH_NONE, webAuthScheme("Digest x", &rest));
  TEST_ASSERT_EQUAL(WEB_AUTH_NONE, webAuthScheme("", &rest));
  TEST_ASSERT_EQUAL(WEB_AUTH_NONE, webAuthScheme(nullptr, &rest));
  TEST_ASSERT_EQUAL(WEB_AUTH_NONE, webAuthScheme(nullptr, nullptr));
  TEST_ASSERT_NULL(rest);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_auth_scheme_is_case_insensitive);
  RUN_TEST(test_auth_scheme_refuses_others);
  RUN_TEST(test_shipped_default_is_default);
  RUN_TEST(test_empty_and_null_are_default);
  RUN_TEST(test_real_password_is_not_default);
  RUN_TEST(test_default_pass_vetoes_basic);
  RUN_TEST(test_default_pass_vetoes_bearer);
  RUN_TEST(test_real_pass_admits_either_scheme);
  RUN_TEST(test_real_pass_rejects_bad_creds);
  RUN_TEST(test_read_methods_do_not_change_state);
  RUN_TEST(test_write_methods_change_state);
  RUN_TEST(test_unknown_method_counts_as_state_changing);
  RUN_TEST(test_cross_site_write_refuses_basic);
  RUN_TEST(test_cross_site_read_keeps_basic);
  RUN_TEST(test_side_effect_read_is_refused_when_declared);
  RUN_TEST(test_non_cross_site_values_keep_basic);
  RUN_TEST(test_absent_header_keeps_basic);
  RUN_TEST(test_near_miss_site_values_keep_basic);
  RUN_TEST(test_wrong_credential_is_a_guess);
  RUN_TEST(test_policy_refusal_is_not_a_guess);
  RUN_TEST(test_anonymous_request_is_not_a_guess);
  RUN_TEST(test_success_is_never_a_guess);
  RUN_TEST(test_basic_eq_matches_the_exact_pair);
  RUN_TEST(test_basic_eq_counts_every_decoded_byte);
  RUN_TEST(test_accepted_body_is_no_guess_at_completion);
  return UNITY_END();
}
