#include <drogon/drogon_test.h>
#include <fulla/common/error/ErrorCatalog.h>

#include <string>
#include <vector>

using namespace fulla::common::error;

// Feature: error-code-message-standardization
// Example/regression test (specific preserved values, not a randomized property
// test) guarding Requirements 3.6 and 11.5: the 14 existing Numeric_Error_Code
// integer values MUST stay unchanged, every Application numeric code MUST fall
// inside its Error_Category segment, and the full OAuth2 protocol error-code set
// MUST remain registered with no omissions.

// --- Requirement 3.6 / 11.5: preserved numeric values for the 14 existing codes.
DROGON_TEST(Unit_P0_ErrorCatalog_Regression_ExistingNumericCodesUnchanged)
{
    struct Expected
    {
        const char *code;
        int numericCode;
    };

    // Exact integer values that pre-date the standardization and must be preserved.
    const std::vector<Expected> kExpected = {
      {"NET_CONNECTION_FAILED", 1001},
      {"NET_TIMEOUT", 1002},
      {"DB_CONNECTION_ERROR", 2001},
      {"DB_QUERY_ERROR", 2002},
      {"DB_CONSTRAINT_VIOLATION", 2003},
      {"VALIDATION_INVALID_INPUT", 3001},
      {"VALIDATION_MISSING_REQUIRED_FIELD", 3002},
      {"VALIDATION_FORMAT_ERROR", 3003},
      {"AUTH_INVALID_CREDENTIALS", 4001},
      {"AUTH_TOKEN_EXPIRED", 4002},
      {"AUTH_TOKEN_INVALID", 4003},
      {"AUTHZ_ACCESS_DENIED", 5001},
      {"AUTHZ_INSUFFICIENT_PERMISSIONS", 5002},
      {"INTERNAL_ERROR", 6001},
    };

    for (const auto &exp : kExpected)
    {
        const CatalogEntry *entry = ErrorCatalog::find(exp.code);
        REQUIRE(entry != nullptr);
        // Numeric_Error_Code must equal the preserved baseline value.
        CHECK(entry->numericCode == exp.numericCode);
        // Reverse lookup by numeric code must resolve back to the same entry.
        const CatalogEntry *byNumeric = ErrorCatalog::findByNumeric(exp.numericCode);
        REQUIRE(byNumeric != nullptr);
        CHECK(std::string(byNumeric->code) == std::string(exp.code));
    }

    // The 14 pre-existing codes above keep their integer values (verified in the
    // loop). 方案 A adds exactly 2 resource-oriented VALIDATION codes
    // (VALIDATION_RESOURCE_NOT_FOUND/CONFLICT, Requirement 11.4) to preserve the
    // pre-migration 404/409 statuses. The auth-flow-error-code-gaps feature adds
    // a further 9 codes (G1-G6). #78 adds AUTH_INVALID_ID_TOKEN_HINT (end_session
    // id_token_hint verification failure, HTTP 400). #88 adds
    // VALIDATION_REDIRECT_URI_NOT_REGISTERED (end_session unregistered
    // post_logout_redirect_uri, HTTP 400), for a total of 27 registered
    // Application codes; no others may be introduced silently.
    // #70 adds AUTH_SOCIAL_ACCOUNT_NOT_LINKED (403, social identity not
    // linked + auto-create disabled); #142 adds WEBAUTHN_INVALID_
    // ATTESTATION / WEBAUTHN_CHALLENGE_MISMATCH (registration-side
    // verification failures). Issues batch #144/#145 add
    // AUTH_MFA_REQUIRED (401, MFA-pending session blocked at consent) and
    // AUTH_PASSWORD_CHANGE_REQUIRED (403, forced first-login password
    // change gate). P1-2 (#278) adds the four email-template admin codes
    // (3017-3020: NOT_FOUND 404 / CONTENT_REJECTED 400 / RECIPIENT_DENIED
    // 403 / QUOTA_EXCEEDED 429). P1-6 (#283) adds the two audit-export
    // guard codes (3021-3022, both 400). P1-3 (#280) adds the four
    // claims-mapping/custom-attributes codes (3023-3026, all 400).
    // The WeKnora integration report adds
    // VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED (3027, an unregistered
    // redirect_uri on the code-issuance paths, 400) -- 3013 stays
    // end_session-only. P2-5c adds the two invite-only registration codes
    // (3028-3029, both 400): REQUIRED when the gate is on and the member is
    // missing, INVALID for every unusable code (unknown / expired / revoked /
    // exhausted / bound-email mismatch share one code -- anti-enumeration).
    // #586 adds WEBAUTHN_NOT_CONFIGURED (3030, 400): the WebAuthn begin
    // surface refuses to hand out options while rp_id/rp_origins are
    // unconfigured (fail-closed at begin).
    CHECK(
      ErrorCatalog::allEntries().size() == kExpected.size() + 2 + 9 + 1 + 1 + 2 + 1 + 2 + 2 + 4 + 2 + 4 + 3 + 1);
    // #144: AUTHENTICATION segment, next free numeric 4008, default 401.
    const CatalogEntry *mfaGateEntry = ErrorCatalog::find("AUTH_MFA_REQUIRED");
    REQUIRE(mfaGateEntry != nullptr);
    CHECK(mfaGateEntry->numericCode == 4008);
    CHECK(mfaGateEntry->category == ErrorCategory::AUTHENTICATION);
    CHECK(mfaGateEntry->httpStatus == 401);
    // #145: AUTHENTICATION segment, numeric 4009, explicit 403 override.
    const CatalogEntry *pwdGateEntry = ErrorCatalog::find("AUTH_PASSWORD_CHANGE_REQUIRED");
    REQUIRE(pwdGateEntry != nullptr);
    CHECK(pwdGateEntry->numericCode == 4009);
    CHECK(pwdGateEntry->category == ErrorCategory::AUTHENTICATION);
    CHECK(pwdGateEntry->httpStatus == 403);
    // #78: the new entry is registered exactly once, in the AUTHENTICATION
    // segment, with the explicit 400 status override.
    const CatalogEntry *hintEntry = ErrorCatalog::find("AUTH_INVALID_ID_TOKEN_HINT");
    REQUIRE(hintEntry != nullptr);
    CHECK(hintEntry->numericCode == 4006);
    CHECK(hintEntry->category == ErrorCategory::AUTHENTICATION);
    CHECK(hintEntry->httpStatus == 400);
    // #88: VALIDATION segment, next free numeric 3013, explicit 400.
    const CatalogEntry *redirectEntry = ErrorCatalog::find("VALIDATION_REDIRECT_URI_NOT_REGISTERED");
    REQUIRE(redirectEntry != nullptr);
    CHECK(redirectEntry->numericCode == 3013);
    CHECK(redirectEntry->category == ErrorCategory::VALIDATION);
    CHECK(redirectEntry->httpStatus == 400);
    // WeKnora integration report: the code-issuance redirect_uri rejection
    // gets its own VALIDATION entry (3013's message is end_session-specific).
    const CatalogEntry *clientRedirectEntry =
      ErrorCatalog::find("VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED");
    REQUIRE(clientRedirectEntry != nullptr);
    CHECK(clientRedirectEntry->numericCode == 3027);
    CHECK(clientRedirectEntry->category == ErrorCategory::VALIDATION);
    CHECK(clientRedirectEntry->httpStatus == 400);
    // P2-5c: the invite-only registration pair (both 400; the INVALID code
    // deliberately folds every unusable-code reason into one -- the same
    // anti-enumeration discipline as AUTH_INVALID_CREDENTIALS).
    const CatalogEntry *inviteRequiredEntry = ErrorCatalog::find("VALIDATION_INVITE_CODE_REQUIRED");
    REQUIRE(inviteRequiredEntry != nullptr);
    CHECK(inviteRequiredEntry->numericCode == 3028);
    CHECK(inviteRequiredEntry->category == ErrorCategory::VALIDATION);
    CHECK(inviteRequiredEntry->httpStatus == 400);
    const CatalogEntry *inviteInvalidEntry = ErrorCatalog::find("VALIDATION_INVITE_CODE_INVALID");
    REQUIRE(inviteInvalidEntry != nullptr);
    CHECK(inviteInvalidEntry->numericCode == 3029);
    CHECK(inviteInvalidEntry->category == ErrorCategory::VALIDATION);
    CHECK(inviteInvalidEntry->httpStatus == 400);
    // #586: the WebAuthn begin fail-closed guard (plain VALIDATION 400).
    const CatalogEntry *webauthnConfigEntry = ErrorCatalog::find("WEBAUTHN_NOT_CONFIGURED");
    REQUIRE(webauthnConfigEntry != nullptr);
    CHECK(webauthnConfigEntry->numericCode == 3030);
    CHECK(webauthnConfigEntry->category == ErrorCategory::VALIDATION);
    CHECK(webauthnConfigEntry->httpStatus == 400);
}

// --- Requirement 3.6: every Application numeric code falls inside its segment.
DROGON_TEST(Unit_P0_ErrorCatalog_Regression_NumericCodesWithinCategorySegment)
{
    for (const auto &entry : ErrorCatalog::allEntries())
    {
        const NumericSegment seg = ErrorCatalog::segmentFor(entry.category);
        // The numeric code must lie within [seg.min, seg.max] for its category.
        CHECK(entry.numericCode >= seg.min);
        CHECK(entry.numericCode <= seg.max);
    }
}

// --- Requirement 11.5 / 3.6: OAuth2 protocol code set present with no omissions.
DROGON_TEST(Unit_P0_ErrorCatalog_Regression_OAuthProtocolCodeSetComplete)
{
    // RFC 6749 §5.2 base set plus RFC 7009/8628 codes and the RFC 8707 §2.1
    // resource-indicator code that must all be registered.
    const std::vector<std::string> kRequiredOAuthCodes = {
      "invalid_request",
      "invalid_client",
      "invalid_grant",
      "unauthorized_client",
      "unsupported_grant_type",
      "invalid_scope",
      "invalid_target",
      "server_error",
      "temporarily_unavailable",
      "access_denied",
      "unsupported_token_type",
      "authorization_pending",
      "slow_down",
      "expired_token",
    };

    for (const auto &code : kRequiredOAuthCodes)
    {
        const OAuthCatalogEntry *entry = ErrorCatalog::findOAuth(code);
        // No omissions: each required protocol code resolves to a catalog entry.
        REQUIRE(entry != nullptr);
        CHECK(std::string(entry->error) == code);
    }

    // The catalog registers exactly the required protocol codes (no omissions).
    CHECK(ErrorCatalog::allOAuthEntries().size() == kRequiredOAuthCodes.size());
}
