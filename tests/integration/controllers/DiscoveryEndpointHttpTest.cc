// tests/integration/controllers/DiscoveryEndpointHttpTest.cc
//
// HTTP integration tests for the OIDC/OAuth2 discovery endpoints
// (libs/drogon/src/controllers/DiscoveryController.cc, 259 LOC). These are
// MEMORY-SAFE and unauthenticated -- they run in every CI leg.
//
// Route map (DiscoveryController.h):
//   GET /.well-known/openid-configuration   -> openidConfiguration (OIDC metadata)
//   GET /.well-known/oauth-authorization-server -> oauthAuthorizationServer (RFC 8414)
//   GET /.well-known/jwks.json              -> jwks (JWK Set)

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>

#include "HttpTestClient.h"
#include <fulla/drogon/adapters/VaultKvKeySource.h>
#include <fulla/drogon/controllers/DiscoveryController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/oauth2/jwk/KeyRotationCoordinator.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

using fulla::test::http::parseJsonBody;
using fulla::test::http::sendGet;
using fulla::test::http::statusIs;

// OIDC discovery metadata: assert the RFC 8414 / OIDC required fields are
// present and well-formed. Covers the openidConfiguration happy path.
DROGON_TEST(Integration_P0_Discovery_OpenIdConfiguration_ReturnsRequiredFields)
{
    auto resp = sendGet("/.well-known/openid-configuration");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    // Required OIDC discovery fields.
    CHECK(body.isMember("issuer"));
    CHECK(body.isMember("authorization_endpoint"));
    CHECK(body.isMember("token_endpoint"));
    CHECK(body.isMember("jwks_uri"));
    CHECK(body.isMember("response_types_supported"));
    CHECK(body.isMember("grant_types_supported"));
    CHECK(body.isMember("subject_types_supported"));
    CHECK(body.isMember("id_token_signing_alg_values_supported"));
    // grant_types_supported must include the core grant types.
    const auto grants = body["grant_types_supported"];
    CHECK(grants.isArray());
    bool hasAuthCode = false;
    for (const auto &g : grants)
    {
        if (g.asString() == "authorization_code")
            hasAuthCode = true;
    }
    CHECK(hasAuthCode);
}

// RFC 8414 oauth-authorization-server metadata: same shape family. Covers
// the oauthAuthorizationServer handler (a separate code path that builds a
// similar but RFC-8414-shaped document).
DROGON_TEST(Integration_P0_Discovery_OAuthAuthorizationServer_ReturnsRequiredFields)
{
    auto resp = sendGet("/.well-known/oauth-authorization-server");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body.isMember("issuer"));
    CHECK(body.isMember("authorization_endpoint"));
    CHECK(body.isMember("token_endpoint"));
    // RFC 8414 requires grant_types_supported.
    CHECK(body.isMember("grant_types_supported"));
}

// JWKS endpoint: returns a JWK Set with at least one key. Covers the jwks
// handler, which serializes the current signing keys.
DROGON_TEST(Integration_P0_Discovery_Jwks_ReturnsKeySet)
{
    auto resp = sendGet("/.well-known/jwks.json");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body.isMember("keys"));
    CHECK(body["keys"].isArray());
    CHECK(body["keys"].size() >= 1);
    // Each key should carry kty + kid at minimum.
    const auto firstKey = body["keys"][0];
    CHECK(firstKey.isMember("kty"));
    CHECK(firstKey.isMember("kid"));
}

namespace
{
std::string generateIntegrationTestRsaPem()
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    EVP_PKEY *pkey = nullptr;
    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);
    EVP_PKEY_keygen(ctx, &pkey);
    EVP_PKEY_CTX_free(ctx);

    BIO *bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    char *data = nullptr;
    long len = BIO_get_mem_data(bio, &data);
    std::string pem(data, static_cast<size_t>(len));
    BIO_free(bio);
    EVP_PKEY_free(pkey);
    return pem;
}
}  // namespace

DROGON_TEST(Integration_P0_Discovery_JwksDynamicMaxAgeAndEtag304)
{
    namespace fs = std::filesystem;
    const auto tmpDir =
      fs::temp_directory_path() /
      ("fulla_jwks_etag_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(tmpDir);

    const std::string pem1 = generateIntegrationTestRsaPem();
    const std::string pem2 = generateIntegrationTestRsaPem();
    auto writeFile = [&](const std::string &name, const std::string &content) {
        std::ofstream ofs(tmpDir / name, std::ios::binary | std::ios::trunc);
        ofs << content;
    };
    writeFile("rot-k1.pem", pem1);
    writeFile("active_kid", "rot-k1\n");

    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "https://jwks-rot.example.test";
    cfg["oidc"]["key_rotation"]["enabled"] = true;
    cfg["oidc"]["key_rotation"]["source"] = "file";
    cfg["oidc"]["key_rotation"]["keystore_dir"] = tmpDir.string();
    cfg["oidc"]["key_rotation"]["poll_interval_seconds"] = 3600;
    cfg["oidc"]["key_rotation"]["jwks_cache_max_age_seconds"] = 300;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    fulla::drogon::controllers::DiscoveryController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. Initial JWKS response carries max-age=300 and a non-empty ETag.
    std::string etag1;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/.well-known/jwks.json");
        drogon::HttpResponsePtr resp;
        ctrl.jwks(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        CHECK(resp->getHeader("Cache-Control") == "public, max-age=300");
        etag1 = resp->getHeader("ETag");
        CHECK(!etag1.empty());
    }

    // 2. Conditional GET with matching If-None-Match -> 304 Not Modified.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/.well-known/jwks.json");
        req->addHeader("If-None-Match", etag1);
        drogon::HttpResponsePtr resp;
        ctrl.jwks(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k304NotModified);
        CHECK(resp->getHeader("ETag") == etag1);
    }

    // 3. Hot-rotate by adding rot-k2.pem and refreshing coordinator -> ETag changes.
    writeFile("rot-k2.pem", pem2);
    REQUIRE(plugin->getKeyRotationCoordinator() != nullptr);
    REQUIRE(plugin->getKeyRotationCoordinator()->refreshOnce(1700000100));
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/.well-known/jwks.json");
        req->addHeader("If-None-Match", etag1);
        drogon::HttpResponsePtr resp;
        ctrl.jwks(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        CHECK(resp->getHeader("ETag") != etag1);
    }

    plugin->shutdown();
    std::error_code ec;
    fs::remove_all(tmpDir, ec);
}

DROGON_TEST(Integration_P0_KeyRotation_VaultKvKeySourceAppRoleRenewAndFailClosed)
{
    using namespace fulla::drogon::adapters;
    const std::string pem1 = generateIntegrationTestRsaPem();
    const std::string pem2 = generateIntegrationTestRsaPem();

    int64_t fakeNow = 1000;
    int loginCalls = 0;
    int renewCalls = 0;
    int kvCalls = 0;
    uint64_t kvVersion = 1;
    bool force403Once = false;
    bool forceTimeout = false;

    auto transport = [&](const VaultHttpRequest &req) -> VaultHttpResponse {
        VaultHttpResponse resp;
        if (forceTimeout)
        {
            resp.transportError = "Operation timed out";
            return resp;
        }
        if (req.url.find("/v1/auth/approle/login") != std::string::npos)
        {
            loginCalls++;
            Json::Value r;
            r["auth"]["client_token"] = "s.vault-token-" + std::to_string(loginCalls);
            r["auth"]["lease_duration"] = 100;
            r["auth"]["renewable"] = true;
            Json::StreamWriterBuilder sw;
            sw["indentation"] = "";
            resp.statusCode = 200;
            resp.body = Json::writeString(sw, r);
            return resp;
        }
        if (req.url.find("/v1/auth/token/renew-self") != std::string::npos)
        {
            renewCalls++;
            Json::Value r;
            r["auth"]["lease_duration"] = 100;
            r["auth"]["renewable"] = true;
            Json::StreamWriterBuilder sw;
            sw["indentation"] = "";
            resp.statusCode = 200;
            resp.body = Json::writeString(sw, r);
            return resp;
        }
        if (req.url.find("/v1/secret/data/fulla/oidc/signing") != std::string::npos)
        {
            kvCalls++;
            if (force403Once)
            {
                force403Once = false;
                resp.statusCode = 403;
                resp.body = "{\"errors\":[\"permission denied\"]}";
                return resp;
            }
            Json::Value r;
            r["data"]["metadata"]["version"] = static_cast<Json::UInt64>(kvVersion);
            r["data"]["data"]["active_kid"] = (kvVersion == 1 ? "vk1" : "vk2");
            r["data"]["data"]["keys"]["vk1"]["pem"] = pem1;
            r["data"]["data"]["keys"]["vk1"]["state"] =
              (kvVersion == 1 ? "active" : "emergency_revoked");
            if (kvVersion >= 2)
            {
                r["data"]["data"]["keys"]["vk2"]["pem"] = pem2;
                r["data"]["data"]["keys"]["vk2"]["state"] = "active";
            }
            Json::StreamWriterBuilder sw;
            sw["indentation"] = "";
            resp.statusCode = 200;
            resp.body = Json::writeString(sw, r);
            return resp;
        }
        resp.statusCode = 404;
        return resp;
    };

    // 1. Non-HTTPS addr without allowInsecureHttp -> rejected fail-closed.
    {
        VaultKvKeySourceConfig badCfg;
        badCfg.addr = "http://vault.internal:8200";
        badCfg.secretPath = "fulla/oidc/signing";
        badCfg.roleId = "role-1";
        badCfg.secretId = "sec-1";
        VaultKvKeySource badSrc(badCfg, transport, [&]() { return fakeNow; });
        std::string err;
        CHECK(!badSrc.fetchSnapshot(err).has_value());
        CHECK(err.find("https://") != std::string::npos);
    }

    // 2. Full AppRole login -> KV v2 fetch -> 70% lease renew -> 403 re-login -> emergency_revoked.
    VaultKvKeySourceConfig cfg;
    cfg.addr = "https://vault.internal:8200";
    cfg.secretPath = "fulla/oidc/signing";
    cfg.roleId = "role-1";
    cfg.secretId = "sec-1";
    auto src = std::make_shared<VaultKvKeySource>(cfg, transport, [&]() { return fakeNow; });
    auto jwk = std::make_shared<fulla::oauth2::JwkManager>();
    fulla::oauth2::KeyRotationCoordinator coord(jwk, src);

    REQUIRE(coord.refreshOnce(fakeNow));
    CHECK(loginCalls == 1);
    CHECK(renewCalls == 0);
    CHECK(jwk->getActiveKeyId() == "vk1");

    // Advance past 70% of 100s lease -> triggers renew-self (no extra login).
    fakeNow += 75;
    REQUIRE(coord.refreshOnce(fakeNow));
    CHECK(loginCalls == 1);
    CHECK(renewCalls == 1);

    // Simulate out-of-band 403 revocation + Vault KV v2 rotation to v2 (vk1 emergency_revoked).
    kvVersion = 2;
    force403Once = true;
    fakeNow += 10;
    REQUIRE(coord.refreshOnce(fakeNow));
    CHECK(loginCalls == 2);
    CHECK(jwk->getActiveKeyId() == "vk2");
    // vk1 was emergency_revoked so only vk2 remains published in JWKS!
    CHECK(jwk->getJwks()["keys"].size() == 1u);

    // Simulate network timeout -> coordinator keeps existing vk2 snapshot intact.
    forceTimeout = true;
    fakeNow += 10;
    CHECK(!coord.refreshOnce(fakeNow));
    CHECK(jwk->getActiveKeyId() == "vk2");
}
