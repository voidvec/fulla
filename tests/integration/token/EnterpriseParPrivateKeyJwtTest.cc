#include <drogon/drogon_test.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <fulla/drogon/controllers/AuthorizationEndpointController.h>
#include <fulla/drogon/controllers/DelegationPolicyAdminController.h>
#include <fulla/drogon/controllers/DeviceAuthController.h>
#include <fulla/drogon/controllers/DiscoveryController.h>
#include <fulla/drogon/controllers/SessionController.h>
#include <fulla/drogon/controllers/TokenEndpointController.h>
#include <fulla/drogon/filters/AuthorizationFilter.h>
#include <fulla/drogon/filters/OAuth2AuthFilter.h>
#include "../../common/HttpTestClient.h"
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/oauth2/protocol/ClientAssertionVerifier.h>
#include <fulla/oauth2/protocol/ParService.h>

#include <json/json.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace
{

std::string b64UrlEncode(const unsigned char *data, size_t len)
{
    static const char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3)
    {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len)
            v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len)
            v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        if (i + 1 < len)
            out.push_back(kTable[(v >> 6) & 0x3F]);
        if (i + 2 < len)
            out.push_back(kTable[v & 0x3F]);
    }
    return out;
}

std::string b64UrlEncodeStr(const std::string &s)
{
    return b64UrlEncode(reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

std::string bnToB64Url(const BIGNUM *bn)
{
    int len = BN_num_bytes(bn);
    std::vector<unsigned char> buf(static_cast<size_t>(len));
    BN_bn2bin(bn, buf.data());
    return b64UrlEncode(buf.data(), buf.size());
}

std::string toCompactJson(const Json::Value &v)
{
    Json::StreamWriterBuilder w;
    w["indentation"] = "";
    return Json::writeString(w, v);
}

struct TestRsaKeyPair
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey{nullptr, EVP_PKEY_free};
    Json::Value jwksObj;
    std::string kid;

    explicit TestRsaKeyPair(std::string keyId) : kid(std::move(keyId))
    {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
        EVP_PKEY_keygen_init(ctx);
        EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);
        EVP_PKEY *raw = nullptr;
        EVP_PKEY_keygen(ctx, &raw);
        EVP_PKEY_CTX_free(ctx);
        pkey.reset(raw);

        BIGNUM *n = nullptr;
        BIGNUM *e = nullptr;
        EVP_PKEY_get_bn_param(pkey.get(), "n", &n);
        EVP_PKEY_get_bn_param(pkey.get(), "e", &e);

        Json::Value jwk;
        jwk["kty"] = "RSA";
        jwk["kid"] = kid;
        jwk["use"] = "sig";
        jwk["alg"] = "RS256";
        jwk["n"] = bnToB64Url(n);
        jwk["e"] = bnToB64Url(e);
        BN_free(n);
        BN_free(e);

        jwksObj["keys"] = Json::Value(Json::arrayValue);
        jwksObj["keys"].append(jwk);
    }

    std::string signAssertion(
      const std::string &clientId,
      const std::string &audience,
      const std::string &jti
    ) const
    {
        const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
        Json::Value hdr;
        hdr["alg"] = "RS256";
        hdr["typ"] = "JWT";
        hdr["kid"] = kid;

        Json::Value payload;
        payload["iss"] = clientId;
        payload["sub"] = clientId;
        payload["aud"] = audience;
        payload["iat"] = static_cast<Json::Int64>(now);
        payload["exp"] = static_cast<Json::Int64>(now + 60);
        payload["jti"] = jti;

        std::string input =
          b64UrlEncodeStr(toCompactJson(hdr)) + "." + b64UrlEncodeStr(toCompactJson(payload));
        EVP_MD_CTX *mctx = EVP_MD_CTX_new();
        EVP_DigestSignInit(mctx, nullptr, EVP_sha256(), nullptr, pkey.get());
        size_t sigLen = 0;
        EVP_DigestSign(
          mctx,
          nullptr,
          &sigLen,
          reinterpret_cast<const unsigned char *>(input.data()),
          input.size()
        );
        std::vector<unsigned char> sig(sigLen);
        EVP_DigestSign(
          mctx,
          sig.data(),
          &sigLen,
          reinterpret_cast<const unsigned char *>(input.data()),
          input.size()
        );
        EVP_MD_CTX_free(mctx);
        return input + "." + b64UrlEncode(sig.data(), sigLen);
    }
};

std::unique_ptr<::OAuth2Plugin> makeEnterpriseMemoryPlugin(const TestRsaKeyPair &keyPair)
{
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "http://localhost:5555";
    cfg["access_token_ttl"] = 3600;
    cfg["refresh_token_ttl"] = 7200;

    Json::Value jwtClient;
    jwtClient["client_type"] = "CONFIDENTIAL";
    jwtClient["token_endpoint_auth_method"] = "private_key_jwt";
    jwtClient["jwks"] = keyPair.jwksObj;
    jwtClient["redirect_uri"] = "https://enterprise.example.com/callback";
    jwtClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    jwtClient["allowed_scopes"].append("openid");
    jwtClient["allowed_scopes"].append("profile");
    jwtClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    jwtClient["allowed_grant_types"].append("authorization_code");
    jwtClient["allowed_grant_types"].append("client_credentials");
    jwtClient["require_pushed_authorization_requests"] = true;

    cfg["clients"]["enterprise-jwt-client"] = jwtClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);
    return plugin;
}

bool jsonArrayContains(const Json::Value &arr, const std::string &needle)
{
    if (!arr.isArray())
        return false;
    for (const auto &v : arr)
    {
        if (v.isString() && v.asString() == needle)
            return true;
    }
    return false;
}

}  // namespace

DROGON_TEST(Integration_P0_Discovery_AdvertisesParAndPrivateKeyJwt)
{
    TestRsaKeyPair keyPair("disc-kid-1");
    auto plugin = makeEnterpriseMemoryPlugin(keyPair);

    fulla::drogon::controllers::DiscoveryController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. RFC 8414 Authorization Server Metadata
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        ctrl.metadata(req, [prom](const drogon::HttpResponsePtr &r) { prom->set_value(r); });
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto captured = fut.get();
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(jsonArrayContains((*json)["token_endpoint_auth_methods_supported"], "private_key_jwt"));
        CHECK(jsonArrayContains(
          (*json)["introspection_endpoint_auth_methods_supported"], "private_key_jwt"
        ));
        CHECK(jsonArrayContains(
          (*json)["revocation_endpoint_auth_methods_supported"], "private_key_jwt"
        ));
        CHECK(jsonArrayContains(
          (*json)["token_endpoint_auth_signing_alg_values_supported"], "RS256"
        ));
        CHECK(jsonArrayContains(
          (*json)["token_endpoint_auth_signing_alg_values_supported"], "ES256"
        ));
        CHECK((*json)["pushed_authorization_request_endpoint"].asString().find("/oauth2/par") !=
              std::string::npos);
        CHECK((*json)["require_pushed_authorization_requests"].asBool() == false);
    }

    // 2. OIDC Discovery Metadata
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        ctrl.oidcDiscovery(req, [prom](const drogon::HttpResponsePtr &r) { prom->set_value(r); });
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto captured = fut.get();
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(jsonArrayContains((*json)["token_endpoint_auth_methods_supported"], "private_key_jwt"));
        CHECK(jsonArrayContains(
          (*json)["token_endpoint_auth_signing_alg_values_supported"], "RS256"
        ));
        CHECK((*json)["pushed_authorization_request_endpoint"].asString().find("/oauth2/par") !=
              std::string::npos);
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P0_PrivateKeyJwt_TokenIntrospectRevokeAndReplay)
{
    TestRsaKeyPair keyPair("jwt-kid-1");
    auto plugin = makeEnterpriseMemoryPlugin(keyPair);

    fulla::drogon::controllers::TokenEndpointController ctrl;
    ctrl.setPlugin(plugin.get());

    const std::string tokenAud = "http://localhost:5555/oauth2/token";
    const std::string assertion1 =
      keyPair.signAssertion("enterprise-jwt-client", tokenAud, "jti-cc-001");

    // 1. Valid private_key_jwt client_credentials (client_id omitted per RFC 7523 section 2.2)
    std::string issuedAccessToken;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("grant_type", "client_credentials");
        req->setParameter("scope", "openid");
        req->setParameter(
          "client_assertion_type", fulla::oauth2::protocol::kJwtBearerClientAssertionType
        );
        req->setParameter("client_assertion", assertion1);

        drogon::HttpResponsePtr captured;
        ctrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        issuedAccessToken = (*json)["access_token"].asString();
        CHECK(!issuedAccessToken.empty());
    }

    // 2. Replaying exact same assertion (same jti) MUST fail with 401 invalid_client
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("grant_type", "client_credentials");
        req->setParameter(
          "client_assertion_type", fulla::oauth2::protocol::kJwtBearerClientAssertionType
        );
        req->setParameter("client_assertion", assertion1);

        drogon::HttpResponsePtr captured;
        ctrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k401Unauthorized);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_client");
    }

    // 3. Attempting client_secret on a private_key_jwt client MUST fail with 401
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("grant_type", "client_credentials");
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("client_secret", "some-secret");

        drogon::HttpResponsePtr captured;
        ctrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k401Unauthorized);
    }

    // 4. Introspect using a fresh private_key_jwt assertion succeeds (active=true)
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("token", issuedAccessToken);
        req->setParameter(
          "client_assertion_type", fulla::oauth2::protocol::kJwtBearerClientAssertionType
        );
        req->setParameter(
          "client_assertion",
          keyPair.signAssertion(
            "enterprise-jwt-client", "http://localhost:5555/oauth2/introspect", "jti-intro-001"
          )
        );

        drogon::HttpResponsePtr captured;
        ctrl.introspect(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["active"].asBool() == true);
    }

    // 5. Revoke using a fresh private_key_jwt assertion succeeds (200)
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("token", issuedAccessToken);
        req->setParameter(
          "client_assertion_type", fulla::oauth2::protocol::kJwtBearerClientAssertionType
        );
        req->setParameter(
          "client_assertion",
          keyPair.signAssertion(
            "enterprise-jwt-client", "http://localhost:5555/oauth2/revoke", "jti-rev-001"
          )
        );

        drogon::HttpResponsePtr captured;
        ctrl.revoke(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P0_Par_PushConsumeReplayAndRequireEnforced)
{
    TestRsaKeyPair keyPair("par-kid-1");
    auto plugin = makeEnterpriseMemoryPlugin(keyPair);

    fulla::drogon::controllers::AuthorizationEndpointController ctrl;
    ctrl.setPlugin(plugin.get());

    // 1. Direct /oauth2/authorize without PAR MUST be rejected when
    // require_pushed_authorization_requests=true
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("response_type", "code");
        req->setParameter("redirect_uri", "https://enterprise.example.com/callback");
        req->setParameter("scope", "openid");
        req->setParameter("state", "direct-state-123456");

        drogon::HttpResponsePtr captured;
        ctrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request");
    }

    // 2. Push authorization request via PAR with private_key_jwt -> 201 Created
    std::string requestUri;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("response_type", "code");
        req->setParameter("redirect_uri", "https://enterprise.example.com/callback");
        req->setParameter("scope", "openid profile");
        req->setParameter("state", "par-state-987654321");
        req->setParameter("code_challenge", "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
        req->setParameter("code_challenge_method", "S256");
        req->setParameter(
          "client_assertion_type", fulla::oauth2::protocol::kJwtBearerClientAssertionType
        );
        req->setParameter(
          "client_assertion",
          keyPair.signAssertion(
            "enterprise-jwt-client", "http://localhost:5555/oauth2/par", "jti-par-001"
          )
        );

        drogon::HttpResponsePtr captured;
        ctrl.pushedAuthorizationRequest(req, [&](const drogon::HttpResponsePtr &r) {
            captured = r;
        });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k201Created);
        CHECK(captured->getHeader("Cache-Control") == "no-store");
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        requestUri = (*json)["request_uri"].asString();
        CHECK(requestUri.rfind(fulla::oauth2::protocol::kParRequestUriPrefix, 0) == 0u);
        CHECK((*json)["expires_in"].asInt64() == 60);
    }

    // 2b. Combining request_uri with extra authorization params (RFC 9126 §4 / N3) MUST fail
    //     with 400 invalid_request WITHOUT consuming the request_uri.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("request_uri", requestUri);
        req->setParameter("org_id", "999");

        drogon::HttpResponsePtr captured;
        ctrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request");
    }

    // 3. Consume request_uri at /oauth2/authorize -> 302 redirect to login carrying ONLY opaque
    //    par_tx + client_id (N3 fix: pushed params must NOT be echoed back via browser URL).
    std::string parTx;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("request_uri", requestUri);

        drogon::HttpResponsePtr captured;
        ctrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k302Found);
        std::string loc = captured->getHeader("Location");
        CHECK(loc.find("par_tx=") != std::string::npos);
        CHECK(loc.find("par-state-987654321") == std::string::npos);
        CHECK(loc.find("code_challenge=") == std::string::npos);
        CHECK(loc.find("redirect_uri=") == std::string::npos);
        const auto pos = loc.find("par_tx=");
        if (pos != std::string::npos)
        {
            const auto start = pos + 7;
            const auto end = loc.find('&', start);
            parTx = loc.substr(start, end == std::string::npos ? std::string::npos : end - start);
        }
        CHECK(!parTx.empty());
    }

    // 3b. Direct POST /oauth2/login without par_tx for a require_par client MUST be rejected (N3).
    {
        fulla::drogon::controllers::SessionController sessionCtrl;
        sessionCtrl.setPlugin(plugin.get());

        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setParameter("username", "admin");
        req->setParameter("password", "admin");
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("redirect_uri", "https://enterprise.example.com/callback");
        req->setParameter("scope", "openid");
        req->setParameter("state", "bypass-state-123456");

        drogon::HttpResponsePtr captured;
        sessionCtrl.login(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
    }

    // 4. Replaying the same request_uri MUST fail with 400 invalid_request_uri
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "enterprise-jwt-client");
        req->setParameter("request_uri", requestUri);

        drogon::HttpResponsePtr captured;
        ctrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request_uri");
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P1_Postgres_DynamicRegisterPrivateKeyJwtAndParPersistence)
{
    if (!fulla::test::http::postgresAvailable() || !fulla::test::http::serverReachable())
    {
        CHECK(true);
        return;
    }

    auto adminLogin = fulla::test::http::loginAsAdminWithScope("openid profile admin");
    REQUIRE(adminLogin.has_value());
    const std::string &adminToken = *adminLogin;

    TestRsaKeyPair keyPair("pg-jwt-kid-1");

    // 1. Registering private_key_jwt WITHOUT jwks MUST be rejected with 400 (N2 fix).
    {
        Json::Value badBody;
        badBody["client_name"] = "Missing JWKS Client";
        badBody["client_type"] = "CONFIDENTIAL";
        badBody["token_endpoint_auth_method"] = "private_key_jwt";
        badBody["redirect_uris"] = Json::Value(Json::arrayValue);
        badBody["redirect_uris"].append("https://pg-par.example.com/cb");
        auto resp = fulla::test::http::sendPostJson("/oauth2/register", badBody, adminToken);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == ::drogon::k400BadRequest);
    }

    // 2. Registering private_key_jwt WITH jwks + require_par succeeds (201) and omits client_secret.
    std::string clientId;
    {
        Json::Value regBody;
        regBody["client_name"] = "PG PAR JWT Client";
        regBody["client_type"] = "CONFIDENTIAL";
        regBody["token_endpoint_auth_method"] = "private_key_jwt";
        regBody["jwks"] = keyPair.jwksObj;
        regBody["require_pushed_authorization_requests"] = true;
        regBody["redirect_uris"] = Json::Value(Json::arrayValue);
        regBody["redirect_uris"].append("https://pg-par.example.com/cb");
        regBody["grant_types"] = Json::Value(Json::arrayValue);
        regBody["grant_types"].append("authorization_code");
        regBody["grant_types"].append("client_credentials");
        auto resp = fulla::test::http::sendPostJson("/oauth2/register", regBody, adminToken);
        REQUIRE(resp != nullptr);
        REQUIRE(resp->getStatusCode() == ::drogon::k201Created);
        Json::Value regJson;
        REQUIRE(fulla::test::http::parseJsonBody(resp, regJson));
        clientId = regJson["client_id"].asString();
        REQUIRE(!clientId.empty());
        CHECK(!regJson.isMember("client_secret"));
        CHECK(regJson["require_pushed_authorization_requests"].asBool() == true);
        CHECK(regJson["jwks"]["keys"].isArray());
    }

    // 3. Push PAR using private_key_jwt against live Postgres-backed server -> 201 Created.
    const std::string jti = "pg-jti-" + ::fulla::drogon::utils::generateSecureToken(12);
    const std::string assertion =
      keyPair.signAssertion(clientId, "http://localhost:5555/oauth2/par", jti);
    const std::string parForm =
      "response_type=code"
      "&redirect_uri=" + ::drogon::utils::urlEncodeComponent("https://pg-par.example.com/cb") +
      "&state=pg-par-state-123456"
      "&code_challenge=E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"
      "&code_challenge_method=S256"
      "&client_assertion_type=" +
      ::drogon::utils::urlEncodeComponent(fulla::oauth2::protocol::kJwtBearerClientAssertionType) +
      "&client_assertion=" + ::drogon::utils::urlEncodeComponent(assertion);

    auto parResp = fulla::test::http::sendPostForm("/oauth2/par", parForm);
    REQUIRE(parResp != nullptr);
    REQUIRE(parResp->getStatusCode() == ::drogon::k201Created);
    Json::Value parJson;
    REQUIRE(fulla::test::http::parseJsonBody(parResp, parJson));
    const std::string requestUri = parJson["request_uri"].asString();
    CHECK(requestUri.rfind(fulla::oauth2::protocol::kParRequestUriPrefix, 0) == 0u);

    // 4. Replaying the same JTI against live Postgres/Redis JTI cache MUST fail with 401.
    auto replayResp = fulla::test::http::sendPostForm("/oauth2/par", parForm);
    REQUIRE(replayResp != nullptr);
    CHECK(replayResp->getStatusCode() == ::drogon::k401Unauthorized);

    // 5. Direct /oauth2/authorize without PAR MUST fail with 400 (require_par persisted in PG).
    auto directAuthResp = fulla::test::http::sendGet(
      "/oauth2/authorize?client_id=" + ::drogon::utils::urlEncodeComponent(clientId) +
      "&response_type=code&redirect_uri=" +
      ::drogon::utils::urlEncodeComponent("https://pg-par.example.com/cb") +
      "&state=direct-pg-123456");
    REQUIRE(directAuthResp != nullptr);
    CHECK(directAuthResp->getStatusCode() == ::drogon::k400BadRequest);
}

DROGON_TEST(Integration_P0_Rfc8707_ParAuthorizeAndDeviceResources)
{
    TestRsaKeyPair keyPair("r2b-kid-1");
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "http://localhost:5555";
    cfg["access_token_ttl"] = 3600;
    cfg["refresh_token_ttl"] = 7200;

    Json::Value jwtClient;
    jwtClient["client_type"] = "CONFIDENTIAL";
    jwtClient["token_endpoint_auth_method"] = "private_key_jwt";
    jwtClient["jwks"] = keyPair.jwksObj;
    jwtClient["redirect_uri"] = "https://enterprise.example.com/callback";
    jwtClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    jwtClient["allowed_scopes"].append("openid");
    jwtClient["allowed_scopes"].append("profile");
    jwtClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    jwtClient["allowed_grant_types"].append("authorization_code");
    jwtClient["allowed_grant_types"].append("urn:ietf:params:oauth:grant-type:device_code");
    jwtClient["require_pushed_authorization_requests"] = true;
    cfg["clients"]["r2b-par-client"] = jwtClient;

    Json::Value directClient;
    directClient["client_type"] = "PUBLIC";
    directClient["token_endpoint_auth_method"] = "none";
    directClient["redirect_uri"] = "https://direct.example.com/cb";
    directClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    directClient["allowed_scopes"].append("openid");
    directClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    directClient["allowed_grant_types"].append("authorization_code");
    directClient["allowed_grant_types"].append("urn:ietf:params:oauth:grant-type:device_code");
    cfg["clients"]["r2b-direct-client"] = directClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    fulla::drogon::controllers::AuthorizationEndpointController authCtrl;
    authCtrl.setPlugin(plugin.get());

    // 1. PAR with multi-resource in form body -> 201 Created.
    std::string requestUri;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        const std::string assertion =
          keyPair.signAssertion("r2b-par-client", "http://localhost:5555/oauth2/par", "jti-r2b-1");
        req->setBody(
          "response_type=code"
          "&redirect_uri=https%3A%2F%2Fenterprise.example.com%2Fcallback"
          "&scope=openid+profile"
          "&state=r2b-par-state-123456"
          "&code_challenge=E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"
          "&code_challenge_method=S256"
          "&resource=https%3A%2F%2Frs-b.example.test%3A443"
          "&resource=https%3A%2F%2Frs-a.example.test"
          "&client_assertion_type=" +
          ::drogon::utils::urlEncodeComponent(fulla::oauth2::protocol::kJwtBearerClientAssertionType) +
          "&client_assertion=" + ::drogon::utils::urlEncodeComponent(assertion)
        );
        drogon::HttpResponsePtr captured;
        authCtrl.pushedAuthorizationRequest(req, [&](const drogon::HttpResponsePtr &r) {
            captured = r;
        });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k201Created);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        requestUri = (*json)["request_uri"].asString();
        CHECK(!requestUri.empty());
    }

    // 2. PAR authorize with extra `resource` override -> 400 invalid_request without consuming request_uri.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "r2b-par-client");
        req->setParameter("request_uri", requestUri);
        req->setParameter("resource", "https://evil.example.test");
        drogon::HttpResponsePtr captured;
        authCtrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request");
    }

    // 3. Valid PAR authorize still succeeds (request_uri was NOT consumed by the rejected override).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "r2b-par-client");
        req->setParameter("request_uri", requestUri);
        drogon::HttpResponsePtr captured;
        authCtrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k302Found);
        CHECK(captured->getHeader("Location").find("par_tx=") != std::string::npos);
    }

    // 4. PAR with invalid resource fragment -> 400 invalid_target.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        const std::string assertion =
          keyPair.signAssertion("r2b-par-client", "http://localhost:5555/oauth2/par", "jti-r2b-2");
        req->setBody(
          "response_type=code"
          "&redirect_uri=https%3A%2F%2Fenterprise.example.com%2Fcallback"
          "&scope=openid"
          "&state=r2b-par-state-123456"
          "&code_challenge=E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"
          "&code_challenge_method=S256"
          "&resource=https%3A%2F%2Frs-a.example.test%23frag"
          "&client_assertion_type=" +
          ::drogon::utils::urlEncodeComponent(fulla::oauth2::protocol::kJwtBearerClientAssertionType) +
          "&client_assertion=" + ::drogon::utils::urlEncodeComponent(assertion)
        );
        drogon::HttpResponsePtr captured;
        authCtrl.pushedAuthorizationRequest(req, [&](const drogon::HttpResponsePtr &r) {
            captured = r;
        });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    // 5. Non-PAR authorize with invalid resource + valid redirect_uri -> 302 invalid_target (F-007).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "r2b-direct-client");
        req->setParameter("response_type", "code");
        req->setParameter("redirect_uri", "https://direct.example.com/cb");
        req->setParameter("scope", "openid");
        req->setParameter("state", "r2b-direct-state-1234");
        req->setParameter("resource", "https://rs-a.example.test#frag");
        drogon::HttpResponsePtr captured;
        authCtrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k302Found);
        const std::string loc = captured->getHeader("Location");
        CHECK(loc.rfind("https://direct.example.com/cb", 0) == 0u);
        CHECK(loc.find("error=invalid_target") != std::string::npos);
    }

    // 6. Non-PAR authorize with invalid resource + INVALID redirect_uri -> 400 Bad Request (never redirect).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "r2b-direct-client");
        req->setParameter("response_type", "code");
        req->setParameter("redirect_uri", "https://attacker.example.com/cb");
        req->setParameter("scope", "openid");
        req->setParameter("state", "r2b-direct-state-1234");
        req->setParameter("resource", "https://rs-a.example.test#frag");
        drogon::HttpResponsePtr captured;
        authCtrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
    }

    // 7. Non-PAR authorize with valid resource -> redirects to login with opaque par_tx (not raw resource),
    //    and a failed password login MUST NOT burn par_tx (R2 P2 fix).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("client_id", "r2b-direct-client");
        req->setParameter("response_type", "code");
        req->setParameter("redirect_uri", "https://direct.example.com/cb");
        req->setParameter("scope", "openid");
        req->setParameter("state", "r2b-direct-state-1234");
        req->setParameter("resource", "https://rs-a.example.test");
        drogon::HttpResponsePtr captured;
        authCtrl.authorize(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k302Found);
        const std::string loc = captured->getHeader("Location");
        const auto pos = loc.find("par_tx=");
        REQUIRE(pos != std::string::npos);
        CHECK(loc.find("rs-a.example.test") == std::string::npos);

        const auto valStart = pos + 7;
        const auto valEnd = loc.find('&', valStart);
        const std::string parTx =
          valEnd == std::string::npos ? loc.substr(valStart) : loc.substr(valStart, valEnd - valStart);
        REQUIRE(!parTx.empty());

        // Submit wrong credentials twice against the same par_tx: neither attempt
        // may fail with "invalid or expired PAR authorization transaction".
        fulla::drogon::controllers::SessionController sessCtrl;
        sessCtrl.setPlugin(plugin.get());
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            auto loginReq = drogon::HttpRequest::newHttpRequest();
            loginReq->setMethod(drogon::Post);
            loginReq->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
            loginReq->setParameter("username", "nonexistent_user");
            loginReq->setParameter("password", "wrong_password");
            loginReq->setParameter("par_tx", parTx);
            auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
            auto fut = prom->get_future();
            sessCtrl.login(loginReq, [prom](const drogon::HttpResponsePtr &r) {
                prom->set_value(r);
            });
            REQUIRE(fut.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
            auto loginResp = fut.get();
            REQUIRE(loginResp != nullptr);
            CHECK(loginResp->getStatusCode() != drogon::k200OK);
            CHECK(
              std::string(loginResp->getBody()).find("invalid or expired PAR") == std::string::npos
            );
        }
    }

    // 8. POST /oauth2/device_authorization with malformed resource in body -> 400 invalid_target.
    {
        fulla::drogon::controllers::DeviceAuthController devCtrl;
        devCtrl.setPlugin(plugin.get());
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody("client_id=r2b-direct-client&scope=openid&resource=https%3A%2F%2Fbad.example.test%23frag");
        drogon::HttpResponsePtr captured;
        devCtrl.deviceAuthorization(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P0_Rfc8707_DualRsAudienceAndTokenEndpointEnforcement)
{
    TestRsaKeyPair keyPair("r2c-kid-1");
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "http://localhost:5555";
    cfg["access_token_ttl"] = 3600;
    cfg["refresh_token_ttl"] = 7200;

    Json::Value rsClient;
    rsClient["client_type"] = "CONFIDENTIAL";
    rsClient["secret"] = "r2c-secret-123";
    rsClient["token_endpoint_auth_method"] = "client_secret_post";
    rsClient["redirect_uri"] = "https://client.example.test/cb";
    rsClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    rsClient["allowed_scopes"].append("openid");
    rsClient["allowed_scopes"].append("profile");
    rsClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    rsClient["allowed_grant_types"].append("authorization_code");
    rsClient["allowed_grant_types"].append("refresh_token");
    rsClient["allowed_grant_types"].append("client_credentials");
    rsClient["allowed_resources"] = Json::Value(Json::arrayValue);
    rsClient["allowed_resources"].append("https://rs-a.example.test");
    rsClient["allowed_resources"].append("https://rs-b.example.test");
    rsClient["allowed_resources"].append("http://localhost:5555");
    cfg["clients"]["r2c-client"] = rsClient;

    Json::Value unboundClient;
    unboundClient["client_type"] = "CONFIDENTIAL";
    unboundClient["secret"] = "r2c-unbound-secret";
    unboundClient["token_endpoint_auth_method"] = "client_secret_post";
    unboundClient["redirect_uri"] = "https://unbound.example.test/cb";
    unboundClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    unboundClient["allowed_scopes"].append("openid");
    unboundClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    unboundClient["allowed_grant_types"].append("client_credentials");
    cfg["clients"]["r2c-unbound-client"] = unboundClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    fulla::drogon::controllers::TokenEndpointController tokenCtrl;
    tokenCtrl.setPlugin(plugin.get());

    // 1. client_credentials with allowed resource -> 200 OK, aud == rs-a.
    std::string ccTokenA;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&scope=openid"
          "&resource=HTTPS%3A%2F%2FRS-A.EXAMPLE.TEST%3A443"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        ccTokenA = (*json)["access_token"].asString();
        CHECK(!ccTokenA.empty());
    }

    // 2. client_credentials with disallowed resource -> 400 invalid_target.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&scope=openid"
          "&resource=https%3A%2F%2Frs-c.example.test"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    // 3. client_credentials with multiple resource params -> 400 invalid_target.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&scope=openid"
          "&resource=https%3A%2F%2Frs-a.example.test"
          "&resource=https%3A%2F%2Frs-b.example.test"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    // 4a. client_credentials without resource on multi-resource allowlist client -> 400 invalid_target.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&scope=openid"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    // 4b. client_credentials without resource on unrestricted client -> 200 OK (aud == client_id).
    std::string ccTokenUnbound;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r2c-unbound-client"
          "&client_secret=r2c-unbound-secret"
          "&scope=openid"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        ccTokenUnbound = (*json)["access_token"].asString();
        CHECK(!ccTokenUnbound.empty());
    }

    // 5. Dual-RS OAuth2AuthFilter isolation (fail-closed cross-RS protection).
    fulla::drogon::filters::OAuth2AuthFilter filterRsA;
    filterRsA.setPlugin(plugin.get());
    filterRsA.setExpectedAudience("https://rs-a.example.test");

    fulla::drogon::filters::OAuth2AuthFilter filterRsB;
    filterRsB.setPlugin(plugin.get());
    filterRsB.setExpectedAudience("https://rs-b.example.test");

    fulla::drogon::filters::OAuth2AuthFilter filterDefaultAs;
    filterDefaultAs.setPlugin(plugin.get());

    auto runFilter = [](fulla::drogon::filters::OAuth2AuthFilter &filter,
                        const std::string &token,
                        std::string &outAttrAud,
                        drogon::HttpResponsePtr &outDenied) -> bool {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/api/resource");
        req->addHeader("Authorization", "Bearer " + token);
        bool passed = false;
        filter.doFilter(
          req,
          [&](const drogon::HttpResponsePtr &r) { outDenied = r; },
          [&]() {
              passed = true;
              if (req->getAttributes()->find("audience"))
                  outAttrAud = req->getAttributes()->get<std::string>("audience");
          }
        );
        return passed;
    };

    // Token A accepted by RS-A, rejected by RS-B and default AS filter!
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterRsA, ccTokenA, attrAud, denied) == true);
        CHECK(attrAud == "https://rs-a.example.test");
    }
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterRsB, ccTokenA, attrAud, denied) == false);
        REQUIRE(denied != nullptr);
        CHECK(denied->getStatusCode() == drogon::k401Unauthorized);
        CHECK(denied->getHeader("WWW-Authenticate").find("invalid_token") != std::string::npos);
    }
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterDefaultAs, ccTokenA, attrAud, denied) == false);
        REQUIRE(denied != nullptr);
        CHECK(denied->getStatusCode() == drogon::k401Unauthorized);
    }
    // Unbound token (aud == client_id) accepted by default AS filter, rejected by RS-A!
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterDefaultAs, ccTokenUnbound, attrAud, denied) == true);
        CHECK(attrAud == "r2c-unbound-client");
    }
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterRsA, ccTokenUnbound, attrAud, denied) == false);
        REQUIRE(denied != nullptr);
        CHECK(denied->getStatusCode() == drogon::k401Unauthorized);
    }

    // 5b. AuthorizationFilter (/api/admin/*) uses the same shared audience check:
    //     external-RS token MUST be rejected with 401 Token audience mismatch,
    //     while unbound token passes the audience gate.
    {
        fulla::drogon::filters::AuthorizationFilter authzFilter;
        authzFilter.setPlugin(plugin.get());

        {
            auto req = drogon::HttpRequest::newHttpRequest();
            req->setMethod(drogon::Get);
            req->setPath("/api/admin/clients");
            req->addHeader("Authorization", "Bearer " + ccTokenA);
            bool passed = false;
            drogon::HttpResponsePtr denied;
            authzFilter.doFilter(
              req,
              [&](const drogon::HttpResponsePtr &r) { denied = r; },
              [&]() { passed = true; }
            );
            CHECK(passed == false);
            REQUIRE(denied != nullptr);
            CHECK(denied->getStatusCode() == drogon::k401Unauthorized);
            CHECK(
              denied->getHeader("WWW-Authenticate").find("Token audience mismatch") !=
              std::string::npos
            );
        }
        {
            auto req = drogon::HttpRequest::newHttpRequest();
            req->setMethod(drogon::Get);
            req->setPath("/api/admin/clients");
            req->addHeader("Authorization", "Bearer " + ccTokenUnbound);
            drogon::HttpResponsePtr denied;
            authzFilter.doFilter(
              req,
              [&](const drogon::HttpResponsePtr &r) { denied = r; },
              [&]() {}
            );
            if (denied != nullptr)
            {
                CHECK(
                  denied->getHeader("WWW-Authenticate").find("Token audience mismatch") ==
                  std::string::npos
                );
            }
        }
    }

    // 6. Multi-resource authorization_code -> exchange -> refresh narrowing across RS-A & RS-B.
    std::string authCode;
    plugin->generateAuthorizationCodeWithResources(
      "r2c-client",
      "user-sub-1",
      "openid profile",
      "https://client.example.test/cb",
      "",
      "",
      "",
      [&](bool ok, std::string code, std::string) {
          if (ok)
              authCode = std::move(code);
      },
      0,
      "",
      std::nullopt,
      std::vector<std::string>{"https://rs-a.example.test", "https://rs-b.example.test"}
    );
    REQUIRE(!authCode.empty());

    // Exchange for RS-A -> 200 OK + RT.
    std::string codeAtA;
    std::string rt1;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&redirect_uri=https%3A%2F%2Fclient.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(authCode) +
          "&resource=https%3A%2F%2Frs-a.example.test"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        codeAtA = (*json)["access_token"].asString();
        rt1 = (*json)["refresh_token"].asString();
        CHECK(!codeAtA.empty());
        CHECK(!rt1.empty());
    }

    // Invalid refresh target (rs-c) MUST fail with 400 invalid_target WITHOUT consuming rt1.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=refresh_token"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&refresh_token=" + ::drogon::utils::urlEncodeComponent(rt1) +
          "&resource=https%3A%2F%2Frs-c.example.test"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_target");
    }

    // Valid refresh narrowing to RS-B MUST succeed using unconsumed rt1!
    std::string refreshedAtB;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=refresh_token"
          "&client_id=r2c-client"
          "&client_secret=r2c-secret-123"
          "&refresh_token=" + ::drogon::utils::urlEncodeComponent(rt1) +
          "&resource=https%3A%2F%2Frs-b.example.test"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        refreshedAtB = (*json)["access_token"].asString();
        CHECK(!refreshedAtB.empty());
    }

    // Refreshed token B passes Filter B and is rejected by Filter A!
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterRsB, refreshedAtB, attrAud, denied) == true);
        CHECK(attrAud == "https://rs-b.example.test");
    }
    {
        std::string attrAud;
        drogon::HttpResponsePtr denied;
        CHECK(runFilter(filterRsA, refreshedAtB, attrAud, denied) == false);
        REQUIRE(denied != nullptr);
        CHECK(denied->getStatusCode() == drogon::k401Unauthorized);
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P0_OfflineAccessPolicy_OidcSection11StrictAndLegacy)
{
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "http://localhost:5555";
    cfg["access_token_ttl"] = 3600;
    cfg["refresh_token_ttl"] = 7200;

    Json::Value strictClient;
    strictClient["client_type"] = "CONFIDENTIAL";
    strictClient["secret"] = "r3-strict-secret";
    strictClient["token_endpoint_auth_method"] = "client_secret_post";
    strictClient["redirect_uri"] = "https://strict.example.test/cb";
    strictClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    strictClient["allowed_scopes"].append("openid");
    strictClient["allowed_scopes"].append("profile");
    strictClient["allowed_scopes"].append("offline_access");
    strictClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    strictClient["allowed_grant_types"].append("authorization_code");
    strictClient["allowed_grant_types"].append("refresh_token");
    strictClient["allowed_grant_types"].append("client_credentials");
    strictClient["offline_access_policy"] = "strict";
    cfg["clients"]["r3-strict-client"] = strictClient;

    Json::Value strictNoRtGrant = strictClient;
    strictNoRtGrant["allowed_grant_types"] = Json::Value(Json::arrayValue);
    strictNoRtGrant["allowed_grant_types"].append("authorization_code");
    cfg["clients"]["r3-strict-no-rt-grant"] = strictNoRtGrant;

    Json::Value legacyClient;
    legacyClient["client_type"] = "CONFIDENTIAL";
    legacyClient["secret"] = "r3-legacy-secret";
    legacyClient["token_endpoint_auth_method"] = "client_secret_post";
    legacyClient["redirect_uri"] = "https://legacy.example.test/cb";
    legacyClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    legacyClient["allowed_scopes"].append("openid");
    legacyClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    legacyClient["allowed_grant_types"].append("authorization_code");
    legacyClient["offline_access_policy"] = "legacy";
    cfg["clients"]["r3-legacy-client"] = legacyClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    // 1. Discovery metadata advertises offline_access in scopes_supported.
    {
        fulla::drogon::controllers::DiscoveryController discCtrl;
        discCtrl.setPlugin(plugin.get());
        auto req = drogon::HttpRequest::newHttpRequest();
        auto prom = std::make_shared<std::promise<drogon::HttpResponsePtr>>();
        auto fut = prom->get_future();
        discCtrl.oidcDiscovery(req, [prom](const drogon::HttpResponsePtr &r) { prom->set_value(r); });
        REQUIRE(fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        auto resp = fut.get();
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(jsonArrayContains((*json)["scopes_supported"], "offline_access"));
    }

    fulla::drogon::controllers::TokenEndpointController tokenCtrl;
    tokenCtrl.setPlugin(plugin.get());

    // 2. client_credentials requesting offline_access -> 400 invalid_scope.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r3-strict-client"
          "&client_secret=r3-strict-secret"
          "&scope=openid+offline_access"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k400BadRequest);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_scope");
    }

    // 3. client_credentials omitting scope filters out offline_access from default allowed_scopes.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=client_credentials"
          "&client_id=r3-strict-client"
          "&client_secret=r3-strict-secret"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["scope"].asString().find("offline_access") == std::string::npos);
        CHECK((*json)["scope"].asString().find("openid") != std::string::npos);
    }

    // 4. Strict client without refresh_token in allowed_grant_types cannot use refresh_token grant.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=refresh_token"
          "&client_id=r3-strict-no-rt-grant"
          "&client_secret=r3-strict-secret"
          "&refresh_token=dummy-refresh-token-1234567890abcdef"
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "unauthorized_client");
    }

    // 5. Strict client code without offline_access -> AT only (no refresh_token).
    {
        std::string code;
        plugin->generateAuthorizationCodeWithPolicy(
          "r3-strict-client",
          "user-sub-r3",
          "openid profile",
          "https://strict.example.test/cb",
          "",
          "",
          "",
          [&](bool ok, std::string c, std::string) {
              if (ok)
                  code = std::move(c);
          },
          0,
          "",
          std::nullopt,
          std::vector<std::string>{},
          false
        );
        REQUIRE(!code.empty());
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=r3-strict-client"
          "&client_secret=r3-strict-secret"
          "&redirect_uri=https%3A%2F%2Fstrict.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(code)
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(json->isMember("access_token"));
        CHECK(!json->isMember("refresh_token"));
    }

    // 6. Strict client code WITH offline_access + offlineGranted=true -> AT + RT!
    {
        std::string code;
        plugin->generateAuthorizationCodeWithPolicy(
          "r3-strict-client",
          "user-sub-r3",
          "openid offline_access",
          "https://strict.example.test/cb",
          "",
          "",
          "",
          [&](bool ok, std::string c, std::string) {
              if (ok)
                  code = std::move(c);
          },
          0,
          "",
          std::nullopt,
          std::vector<std::string>{},
          true
        );
        REQUIRE(!code.empty());
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=r3-strict-client"
          "&client_secret=r3-strict-secret"
          "&redirect_uri=https%3A%2F%2Fstrict.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(code)
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(json->isMember("access_token"));
        CHECK(json->isMember("refresh_token"));
    }

    // 7. Legacy client without offline_access STILL receives RT (100% backward compatible).
    {
        std::string code;
        plugin->generateAuthorizationCodeWithPolicy(
          "r3-legacy-client",
          "user-sub-r3",
          "openid",
          "https://legacy.example.test/cb",
          "",
          "",
          "",
          [&](bool ok, std::string c, std::string) {
              if (ok)
                  code = std::move(c);
          },
          0,
          "",
          std::nullopt,
          std::vector<std::string>{},
          std::nullopt
        );
        REQUIRE(!code.empty());
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->addHeader("Content-Type", "application/x-www-form-urlencoded");
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=r3-legacy-client"
          "&client_secret=r3-legacy-secret"
          "&redirect_uri=https%3A%2F%2Flegacy.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(code)
        );
        drogon::HttpResponsePtr captured;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        auto json = captured->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(json->isMember("access_token"));
        CHECK(json->isMember("refresh_token"));
    }

    // 8. R3 Codex P2: hosted login page preserves prompt=consent as a hidden form
    //    field so non-PAR strict clients can trigger offline_access consent after login.
    {
        fulla::drogon::controllers::SessionController sessCtrl;
        sessCtrl.setPlugin(plugin.get());
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/login");
        req->setParameter("client_id", "r3-strict-client");
        req->setParameter("redirect_uri", "https://strict.example.test/cb");
        req->setParameter("scope", "openid offline_access");
        req->setParameter("response_type", "code");
        req->setParameter("prompt", "consent");
        drogon::HttpResponsePtr captured;
        sessCtrl.showLoginPage(req, [&](const drogon::HttpResponsePtr &r) { captured = r; });
        REQUIRE(captured != nullptr);
        CHECK(captured->getStatusCode() == drogon::k200OK);
        const std::string html(captured->getBody());
        CHECK(html.find("name=\"prompt\" value=\"consent\"") != std::string::npos);
    }

    plugin->shutdown();
}

DROGON_TEST(Integration_P0_TokenExchange_D1EndToEndAndAdminCrud)
{
    TestRsaKeyPair keyPair("p34-d1-kid-1");
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "http://localhost:5555";
    cfg["access_token_ttl"] = 3600;
    cfg["refresh_token_ttl"] = 7200;
    cfg["token_exchange"]["enabled"] = false;
    cfg["token_exchange"]["max_ttl_seconds"] = 300;

    Json::Value frontendClient;
    frontendClient["client_type"] = "CONFIDENTIAL";
    frontendClient["secret"] = "fe-secret-123";
    frontendClient["token_endpoint_auth_method"] = "client_secret_post";
    frontendClient["redirect_uri"] = "https://fe.example.test/cb";
    frontendClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    frontendClient["allowed_scopes"].append("openid");
    frontendClient["allowed_scopes"].append("read:orders");
    frontendClient["allowed_scopes"].append("write:orders");
    frontendClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    frontendClient["allowed_grant_types"].append("authorization_code");
    frontendClient["allowed_resources"] = Json::Value(Json::arrayValue);
    frontendClient["allowed_resources"].append("https://bff.example.test");
    cfg["clients"]["d1-fe-client"] = frontendClient;

    Json::Value bffClient;
    bffClient["client_type"] = "CONFIDENTIAL";
    bffClient["secret"] = "bff-secret-123";
    bffClient["token_endpoint_auth_method"] = "client_secret_post";
    bffClient["redirect_uri"] = "https://bff.example.test/cb";
    bffClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    bffClient["allowed_scopes"].append("read:orders");
    bffClient["allowed_scopes"].append("write:orders");
    bffClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    bffClient["allowed_grant_types"].append("urn:ietf:params:oauth:grant-type:token-exchange");
    bffClient["allowed_resources"] = Json::Value(Json::arrayValue);
    bffClient["allowed_resources"].append("https://rs-downstream.example.test");
    cfg["clients"]["d1-bff-actor"] = bffClient;

    Json::Value emptyGrantsClient;
    emptyGrantsClient["client_type"] = "CONFIDENTIAL";
    emptyGrantsClient["secret"] = "empty-secret-123";
    emptyGrantsClient["token_endpoint_auth_method"] = "client_secret_post";
    emptyGrantsClient["redirect_uri"] = "https://legacy.example.test/cb";
    cfg["clients"]["d1-empty-grants"] = emptyGrantsClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    fulla::drogon::controllers::DiscoveryController discCtrl;
    discCtrl.setPlugin(plugin.get());
    fulla::drogon::controllers::TokenEndpointController tokenCtrl;
    tokenCtrl.setPlugin(plugin.get());
    fulla::drogon::controllers::DelegationPolicyAdminController adminCtrl;
    adminCtrl.setPlugin(plugin.get());

    // 1. Disabled by default: Discovery omits token-exchange & token endpoint returns unsupported_grant_type.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/.well-known/openid-configuration");
        drogon::HttpResponsePtr resp;
        discCtrl.oidcDiscovery(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(!jsonArrayContains(
          (*json)["grant_types_supported"], "urn:ietf:params:oauth:grant-type:token-exchange"
        ));
    }
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d1-bff-actor&client_secret=bff-secret-123"
          "&subject_token=dummy&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&resource=https%3A%2F%2Frs-downstream.example.test"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "unsupported_grant_type");
    }

    // 2. Unknown grant_type returns RFC 6749 §5.2 unsupported_grant_type (not invalid_request).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody("grant_type=urn:example:bogus_grant&client_id=d1-bff-actor");
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "unsupported_grant_type");
    }

    // 3. Enable token_exchange -> Discovery advertises URN.
    plugin->setTokenExchangeEnabled(true);
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/.well-known/openid-configuration");
        drogon::HttpResponsePtr resp;
        discCtrl.oidcDiscovery(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK(jsonArrayContains(
          (*json)["grant_types_supported"], "urn:ietf:params:oauth:grant-type:token-exchange"
        ));
    }

    // 4. Admin CRUD for delegation policies (reject offline_access; create/list/delete).
    int64_t createdPolicyId = 0;
    {
        Json::Value badBody;
        badBody["actor_client_id"] = "d1-bff-actor";
        badBody["allowed_subject_audiences"].append("https://bff.example.test");
        badBody["allowed_target_resources"].append("https://rs-downstream.example.test");
        badBody["allowed_scopes"] = "read:orders offline_access";
        auto req = drogon::HttpRequest::newHttpJsonRequest(badBody);
        req->setMethod(drogon::Post);
        drogon::HttpResponsePtr resp;
        adminCtrl.createPolicy(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
    }
    {
        Json::Value body;
        body["actor_client_id"] = "d1-bff-actor";
        body["allowed_subject_audiences"].append("https://bff.example.test");
        body["allowed_target_resources"].append("https://rs-downstream.example.test");
        body["allowed_scopes"] = "read:orders";
        body["max_ttl_seconds"] = 180;
        auto req = drogon::HttpRequest::newHttpJsonRequest(body);
        req->setMethod(drogon::Post);
        drogon::HttpResponsePtr resp;
        adminCtrl.createPolicy(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k201Created);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        createdPolicyId = (*json)["id"].asInt64();
        CHECK(createdPolicyId > 0);
    }
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setParameter("actor_client_id", "d1-bff-actor");
        drogon::HttpResponsePtr resp;
        adminCtrl.listPolicies(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["total"].asUInt64() == 1u);
    }

    // 5. Issue a real user subject_token bound to https://bff.example.test.
    std::string authCode;
    plugin->generateAuthorizationCodeWithResources(
      "d1-fe-client",
      "user-sub-d1-alice",
      "openid read:orders write:orders",
      "https://fe.example.test/cb",
      "",
      "",
      "",
      [&](bool ok, std::string c, std::string) {
          if (ok)
              authCode = std::move(c);
      },
      0,
      "",
      std::nullopt,
      std::vector<std::string>{"https://bff.example.test"}
    );
    REQUIRE(!authCode.empty());

    std::string subjectAt;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=d1-fe-client&client_secret=fe-secret-123"
          "&redirect_uri=https%3A%2F%2Ffe.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(authCode) +
          "&resource=https%3A%2F%2Fbff.example.test"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        REQUIRE(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        subjectAt = (*json)["access_token"].asString();
        REQUIRE(!subjectAt.empty());
    }

    // 6. Empty allowed_grant_types client MUST be rejected (P0 red-line).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d1-empty-grants&client_secret=empty-secret-123"
          "&subject_token=" + ::drogon::utils::urlEncodeComponent(subjectAt) +
          "&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&resource=https%3A%2F%2Frs-downstream.example.test"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "unauthorized_client");
    }

    // 7. Valid RFC 8693 exchange (using audience param per Decision 2A) -> 200 OK + cross-RS isolation!
    std::string exchangedAt;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d1-bff-actor&client_secret=bff-secret-123"
          "&subject_token=" + ::drogon::utils::urlEncodeComponent(subjectAt) +
          "&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&audience=https%3A%2F%2Frs-downstream.example.test"
          "&scope=read%3Aorders"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        CHECK(resp->getHeader("Cache-Control").find("no-store") != std::string::npos);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "");
        CHECK((*json)["error_description"].asString() == "");
        CHECK((*json)["issued_token_type"].asString() == "urn:ietf:params:oauth:token-type:access_token");
        CHECK((*json)["token_type"].asString() == "Bearer");
        CHECK((*json)["scope"].asString() == "read:orders");
        CHECK((*json)["expires_in"].asInt64() <= 180);
        CHECK(!json->isMember("refresh_token"));
        exchangedAt = (*json)["access_token"].asString();
        REQUIRE(!exchangedAt.empty());
    }

    // 8. Cross-RS filter verification: exchanged AT accepted by downstream RS, rejected by BFF RS;
    //    original subject AT remains accepted by BFF RS (non-consuming).
    fulla::drogon::filters::OAuth2AuthFilter filterDownstream;
    filterDownstream.setPlugin(plugin.get());
    filterDownstream.setExpectedAudience("https://rs-downstream.example.test");

    fulla::drogon::filters::OAuth2AuthFilter filterBff;
    filterBff.setPlugin(plugin.get());
    filterBff.setExpectedAudience("https://bff.example.test");

    auto checkFilter = [](fulla::drogon::filters::OAuth2AuthFilter &f, const std::string &tok) {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Get);
        req->setPath("/api/orders");
        req->addHeader("Authorization", "Bearer " + tok);
        bool ok = false;
        f.doFilter(req, [](const drogon::HttpResponsePtr &) {}, [&]() { ok = true; });
        return ok;
    };
    CHECK(checkFilter(filterDownstream, exchangedAt) == true);
    CHECK(checkFilter(filterBff, exchangedAt) == false);
    CHECK(checkFilter(filterBff, subjectAt) == true);
    CHECK(checkFilter(filterDownstream, subjectAt) == false);

    // 9. Delete policy -> clean 200 OK.
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Delete);
        drogon::HttpResponsePtr resp;
        adminCtrl.deletePolicy(
          req, [&](const drogon::HttpResponsePtr &r) { resp = r; }, std::to_string(createdPolicyId)
        );
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
    }

    plugin->shutdown();
}

// ============================================================================
// P3-4 D2 (RFC 8693 §4.1 Single-Hop Actor Claim / AI Wave 3):
// End-to-end verification of single-hop delegation attribution:
//   1. Non-exchanged user AT introspects WITHOUT "act" claim.
//   2. Confidential MCP/Agent client exchanges user AT for narrowed downstream RS AT.
//   3. Exchanged AT introspects with sub == original user, client_id == agent,
//      aud == downstream RS, org_id preserved, and act.sub == agent.
//   4. Attempting a second chained exchange using the exchanged AT is rejected
//      with 400 invalid_grant (single-hop invariant), even when a policy exists.
//   5. Original user AT remains active after exchange (non-consuming).
// ============================================================================
DROGON_TEST(Integration_P0_TokenExchange_D2SingleHopActorClaimAiWave3)
{
    Json::Value cfg;
    cfg["storage_type"] = "memory";
    cfg["issuer"] = "https://auth.example.test";
    cfg["token_exchange"]["enabled"] = true;
    cfg["token_exchange"]["max_ttl_seconds"] = 300;
    // Rely on D2 default: emit_actor_claim == true.

    // 1. Frontend client (mints initial user AT for MCP gateway).
    Json::Value feClient;
    feClient["client_type"] = "CONFIDENTIAL";
    feClient["secret"] = "fe-secret-d2";
    feClient["token_endpoint_auth_method"] = "client_secret_post";
    feClient["redirect_uri"] = "https://fe.example.test/cb";
    feClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    feClient["allowed_scopes"].append("openid");
    feClient["allowed_scopes"].append("read:orders");
    feClient["allowed_scopes"].append("write:orders");
    feClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    feClient["allowed_grant_types"].append("authorization_code");
    feClient["allowed_resources"] = Json::Value(Json::arrayValue);
    feClient["allowed_resources"].append("https://mcp.example.test");
    cfg["clients"]["d2-fe-client"] = feClient;

    // 2. MCP/Agent actor client (explicit token-exchange grant).
    Json::Value agentClient;
    agentClient["client_type"] = "CONFIDENTIAL";
    agentClient["secret"] = "agent-secret-d2";
    agentClient["token_endpoint_auth_method"] = "client_secret_post";
    agentClient["redirect_uri"] = "https://mcp.example.test/cb";
    agentClient["allowed_scopes"] = Json::Value(Json::arrayValue);
    agentClient["allowed_scopes"].append("read:orders");
    agentClient["allowed_scopes"].append("write:orders");
    agentClient["allowed_grant_types"] = Json::Value(Json::arrayValue);
    agentClient["allowed_grant_types"].append("urn:ietf:params:oauth:grant-type:token-exchange");
    agentClient["allowed_resources"] = Json::Value(Json::arrayValue);
    agentClient["allowed_resources"].append("https://orders-rs.example.test");
    agentClient["allowed_resources"].append("https://billing-rs.example.test");
    cfg["clients"]["d2-mcp-agent"] = agentClient;

    auto plugin = std::make_unique<::OAuth2Plugin>();
    plugin->initAndStart(cfg);

    // 3. Register hop-1 policy (mcp -> orders-rs) and hop-2 policy (orders-rs -> billing-rs)
    //    to prove single-hop enforcement blocks chained exchange regardless of policies.
    auto policyRepo = plugin->getDelegationPolicyRepository();
    REQUIRE(policyRepo != nullptr);
    {
        fulla::oauth2::repository::DelegationPolicy p1;
        p1.actorClientId = "d2-mcp-agent";
        p1.allowedSubjectAudiences = {"https://mcp.example.test"};
        p1.allowedTargetResources = {"https://orders-rs.example.test"};
        p1.allowedScopes = "read:orders";
        p1.maxTtlSeconds = 180;
        p1.orgId = 77;
        p1.enabled = true;
        policyRepo->createPolicy(p1, [](std::optional<fulla::oauth2::repository::DelegationPolicy>) {});

        fulla::oauth2::repository::DelegationPolicy p2;
        p2.actorClientId = "d2-mcp-agent";
        p2.allowedSubjectAudiences = {"https://orders-rs.example.test"};
        p2.allowedTargetResources = {"https://billing-rs.example.test"};
        p2.allowedScopes = "read:orders";
        p2.maxTtlSeconds = 120;
        p2.orgId = 77;
        p2.enabled = true;
        policyRepo->createPolicy(p2, [](std::optional<fulla::oauth2::repository::DelegationPolicy>) {});
    }

    fulla::drogon::controllers::TokenEndpointController tokenCtrl;
    tokenCtrl.setPlugin(plugin.get());

    // 4. Issue original user AT (user-sub-wave3-bob, org_id=77, aud=https://mcp.example.test).
    std::string authCode;
    plugin->generateAuthorizationCodeWithResources(
      "d2-fe-client",
      "user-sub-wave3-bob",
      "openid read:orders write:orders",
      "https://fe.example.test/cb",
      "",
      "",
      "",
      [&](bool ok, std::string c, std::string) {
          if (ok)
              authCode = std::move(c);
      },
      0,
      "",
      std::optional<int>(77),
      std::vector<std::string>{"https://mcp.example.test"}
    );
    REQUIRE(!authCode.empty());

    std::string subjectAt;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=authorization_code"
          "&client_id=d2-fe-client&client_secret=fe-secret-d2"
          "&redirect_uri=https%3A%2F%2Ffe.example.test%2Fcb"
          "&code=" + ::drogon::utils::urlEncodeComponent(authCode) +
          "&resource=https%3A%2F%2Fmcp.example.test"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        REQUIRE(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        subjectAt = (*json)["access_token"].asString();
        REQUIRE(!subjectAt.empty());
    }

    auto callIntrospect = [&](const std::string &tok, const std::string &cid, const std::string &sec) {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "token=" + ::drogon::utils::urlEncodeComponent(tok) +
          "&client_id=" + ::drogon::utils::urlEncodeComponent(cid) +
          "&client_secret=" + ::drogon::utils::urlEncodeComponent(sec)
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.introspect(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        return resp;
    };

    // 5. Original non-exchanged AT introspects WITHOUT "act".
    {
        auto resp = callIntrospect(subjectAt, "d2-fe-client", "fe-secret-d2");
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["active"].asBool() == true);
        CHECK((*json)["sub"].asString() == "user-sub-wave3-bob");
        CHECK((*json)["org_id"].asInt() == 77);
        CHECK(!json->isMember("act"));
    }

    // 6. Single-hop exchange by MCP agent -> 200 OK.
    std::string delegatedAt;
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d2-mcp-agent&client_secret=agent-secret-d2"
          "&subject_token=" + ::drogon::utils::urlEncodeComponent(subjectAt) +
          "&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&resource=https%3A%2F%2Forders-rs.example.test"
          "&scope=read%3Aorders"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        REQUIRE(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        delegatedAt = (*json)["access_token"].asString();
        REQUIRE(!delegatedAt.empty());
    }

    // 7. Introspect delegated AT -> sub == original user, act.sub == d2-mcp-agent,
    //    aud == orders-rs, scope == read:orders, org_id == 77.
    {
        auto resp = callIntrospect(delegatedAt, "d2-mcp-agent", "agent-secret-d2");
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["active"].asBool() == true);
        CHECK((*json)["sub"].asString() == "user-sub-wave3-bob");
        CHECK((*json)["client_id"].asString() == "d2-mcp-agent");
        CHECK((*json)["aud"].asString() == "https://orders-rs.example.test");
        CHECK((*json)["scope"].asString() == "read:orders");
        CHECK((*json)["org_id"].asInt() == 77);
        REQUIRE(json->isMember("act"));
        CHECK((*json)["act"].isObject());
        CHECK((*json)["act"]["sub"].asString() == "d2-mcp-agent");
    }

    // 8. Chained second-hop exchange MUST be rejected (400 invalid_request, RFC 8693 §2.2.2).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d2-mcp-agent&client_secret=agent-secret-d2"
          "&subject_token=" + ::drogon::utils::urlEncodeComponent(delegatedAt) +
          "&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&resource=https%3A%2F%2Fbilling-rs.example.test"
          "&scope=read%3Aorders"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request");
    }

    // 8b. Duplicate audience parameter MUST be rejected (400 invalid_request).
    {
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setMethod(drogon::Post);
        req->setContentTypeCode(drogon::CT_APPLICATION_X_FORM);
        req->setBody(
          "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange"
          "&client_id=d2-mcp-agent&client_secret=agent-secret-d2"
          "&subject_token=" + ::drogon::utils::urlEncodeComponent(subjectAt) +
          "&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token"
          "&audience=https%3A%2F%2Forders-rs.example.test"
          "&audience=https%3A%2F%2Fbilling-rs.example.test"
        );
        drogon::HttpResponsePtr resp;
        tokenCtrl.token(req, [&](const drogon::HttpResponsePtr &r) { resp = r; });
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["error"].asString() == "invalid_request");
    }

    // 9. Original user AT remains active (non-consuming).
    {
        auto resp = callIntrospect(subjectAt, "d2-fe-client", "fe-secret-d2");
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["active"].asBool() == true);
        CHECK(!json->isMember("act"));
    }

    plugin->shutdown();
}
