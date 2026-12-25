// tests/unit/controllers/WebAuthnRpConfigTest.cc
//
// #586: pins the truth table of the WebAuthn BEGIN fail-closed guard
// (webAuthnRpConfigured). The audited v1.9.0 prod shape (explicit empty
// rp_id + empty rp_origins) must read as unconfigured so the begin
// endpoints answer WEBAUTHN_NOT_CONFIGURED instead of serving options with
// an empty rp.id; shipped dev/CI shapes (rp_id=localhost + one origin) must
// stay configured so existing deployments are unaffected.

#include <drogon/drogon_test.h>
#include <json/json.h>

#include "../../../libs/drogon/src/controllers/WebAuthnRpConfig.h"

namespace
{
Json::Value makeConfig(const std::string &rpId, bool withOrigins)
{
    Json::Value cfg;
    if (!rpId.empty() || withOrigins)
    {
        Json::Value wa;
        if (!rpId.empty())
            wa["rp_id"] = rpId;
        if (withOrigins)
        {
            Json::Value origins(Json::arrayValue);
            origins.append("http://localhost:5173");
            wa["rp_origins"] = origins;
        }
        cfg["webauthn"] = wa;
    }
    return cfg;
}
}  // namespace

DROGON_TEST(Unit_P1_WebAuthnRpConfig_UnconfiguredShape_FailsClosed)
{
    using fulla::drogon::webAuthnRpConfigured;

    // No webauthn section at all: passkeys are disabled (#142).
    CHECK(!webAuthnRpConfigured(Json::Value()));

    // The audited v1.9.0 prod shape: explicit empty rp_id + empty origins.
    Json::Value audited;
    audited["webauthn"]["rp_id"] = "";
    audited["webauthn"]["rp_origins"] = Json::Value(Json::arrayValue);
    CHECK(!webAuthnRpConfigured(audited));

    // rp_id set but the origin allowlist missing/empty: finish would reject
    // every origin, so begin must refuse too.
    CHECK(!webAuthnRpConfigured(makeConfig("localhost", false)));
    Json::Value emptyOrigins;
    emptyOrigins["webauthn"]["rp_id"] = "example.com";
    emptyOrigins["webauthn"]["rp_origins"] = Json::Value(Json::arrayValue);
    CHECK(!webAuthnRpConfigured(emptyOrigins));

    // rp_origins present but rp_id explicitly empty: the audited begin
    // failure shape.
    Json::Value emptyId;
    emptyId["webauthn"]["rp_id"] = "";
    emptyId["webauthn"]["rp_origins"].append("http://localhost:5173");
    CHECK(!webAuthnRpConfigured(emptyId));

    // rp_origins not an array (misconfiguration).
    Json::Value scalarOrigins;
    scalarOrigins["webauthn"]["rp_id"] = "example.com";
    scalarOrigins["webauthn"]["rp_origins"] = "http://localhost:5173";
    CHECK(!webAuthnRpConfigured(scalarOrigins));

    // Codex P2 (PR #589): an array carrying NO usable origin must fail too —
    // IdentityAssembly filters non-string entries, so these shapes construct
    // an empty origin allowlist and every finish would be rejected.
    Json::Value onlyEmpty;
    onlyEmpty["webauthn"]["rp_id"] = "example.com";
    onlyEmpty["webauthn"]["rp_origins"].append("");
    onlyEmpty["webauthn"]["rp_origins"].append("");
    CHECK(!webAuthnRpConfigured(onlyEmpty));

    Json::Value onlyNonStrings;
    onlyNonStrings["webauthn"]["rp_id"] = "example.com";
    onlyNonStrings["webauthn"]["rp_origins"].append(42);
    onlyNonStrings["webauthn"]["rp_origins"].append(true);
    CHECK(!webAuthnRpConfigured(onlyNonStrings));

    Json::Value mixedUnusable;
    mixedUnusable["webauthn"]["rp_id"] = "example.com";
    mixedUnusable["webauthn"]["rp_origins"].append("");
    mixedUnusable["webauthn"]["rp_origins"].append(7);
    CHECK(!webAuthnRpConfigured(mixedUnusable));
}

DROGON_TEST(Unit_P1_WebAuthnRpConfig_ConfiguredShape_AcceptsOptions)
{
    using fulla::drogon::webAuthnRpConfigured;

    // Shipped dev/CI shape: rp_id + one origin.
    CHECK(webAuthnRpConfigured(makeConfig("localhost", true)));
    CHECK(webAuthnRpConfigured(makeConfig("example.com", true)));

    // Missing rp_id key + origins set: the documented "localhost" default
    // applies (same default as the option builders), so origins alone
    // decide — configured.
    Json::Value defaultId;
    defaultId["webauthn"]["rp_origins"].append("http://localhost:5173");
    CHECK(webAuthnRpConfigured(defaultId));
}
