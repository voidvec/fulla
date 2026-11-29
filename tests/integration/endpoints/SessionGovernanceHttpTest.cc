// SessionGovernanceHttpTest.cc
//
// P2-3a: HTTP integration test for user session governance endpoints
// (GET /api/me/sessions, DELETE /api/me/sessions/{sessionId},
//  DELETE /api/me/sessions?exclude_current=true|false) and cross-endpoint
// eviction on /oauth2/authorize?prompt=none.

#include "../../common/HttpTestClient.h"

#include <drogon/drogon_test.h>

#include <optional>
#include <string>

namespace
{

struct BrowserLoginSession
{
    std::string sessionCookie;
    std::string authCode;
    std::string codeVerifier;
};

std::string extractSessionCookie(const ::drogon::HttpResponsePtr &resp)
{
    if (!resp)
        return {};
    for (const auto &entry : resp->cookies())
    {
        if (entry.first == "JSESSIONID" && !entry.second.value().empty())
            return entry.second.value();
    }
    return {};
}

std::optional<BrowserLoginSession> openBrowserSession(const std::string &userAgent)
{
    const std::string verifier = ::fulla::drogon::utils::generateSecureToken(32);
    const std::string challenge =
      ::fulla::drogon::utils::computeCodeChallenge(verifier, "S256");

    const std::string form =
      "username=admin&password=admin"
      "&client_id=" +
      std::string(fulla::test::http::kAdminClientId) +
      "&redirect_uri=" + std::string(fulla::test::http::kAdminRedirectUri) +
      "&scope=openid%20profile&state=session_test_s1"
      "&code_challenge=" +
      challenge + "&code_challenge_method=S256";

    auto client = ::drogon::HttpClient::newHttpClient(
      fulla::test::http::kTestBaseUrl, ::drogon::app().getLoop());
    client->setUserAgent(userAgent);
    auto req = ::drogon::HttpRequest::newHttpRequest();
    req->setMethod(::drogon::Post);
    req->setPath("/oauth2/login?json=true");
    req->setContentTypeCode(::drogon::CT_APPLICATION_X_FORM);
    req->setBody(form);

    auto [result, resp] =
      client->sendRequest(req, fulla::test::http::fullaTestHttpTimeout());
    if (result != ::drogon::ReqResult::Ok || !resp || resp->getStatusCode() != ::drogon::k200OK)
        return std::nullopt;

    Json::Value body;
    if (!fulla::test::http::parseJsonBody(resp, body))
        return std::nullopt;

    BrowserLoginSession out;
    out.sessionCookie = extractSessionCookie(resp);
    out.authCode = body.get("code", "").asString();
    out.codeVerifier = verifier;
    if (out.sessionCookie.empty() || out.authCode.empty())
        return std::nullopt;
    return out;
}

std::string exchangeCodeForAccessToken(const BrowserLoginSession &session)
{
    const std::string tokenForm =
      "grant_type=authorization_code"
      "&code=" +
      session.authCode + "&redirect_uri=" + std::string(fulla::test::http::kAdminRedirectUri) +
      "&client_id=" + std::string(fulla::test::http::kAdminClientId) +
      "&client_secret="
      "&code_verifier=" +
      session.codeVerifier;

    auto resp = fulla::test::http::sendPostForm("/oauth2/token", tokenForm);
    if (!resp || resp->getStatusCode() != ::drogon::k200OK)
        return {};
    Json::Value json;
    if (!fulla::test::http::parseJsonBody(resp, json))
        return {};
    return json.get("access_token", "").asString();
}

::drogon::HttpResponsePtr sendAuthedWithCookie(::drogon::HttpMethod method,
                                               const std::string &path,
                                               const std::string &bearer,
                                               const std::string &sessionCookie)
{
    auto client = fulla::test::http::sharedTestHttpClient();
    auto req = ::drogon::HttpRequest::newHttpRequest();
    req->setMethod(method);
    req->setPath(path);
    if (!bearer.empty())
        req->addHeader("Authorization", "Bearer " + bearer);
    if (!sessionCookie.empty())
        req->addHeader("Cookie", "JSESSIONID=" + sessionCookie);
    auto [result, resp] = fulla::test::http::sendWithRetry(
      client, req, fulla::test::http::fullaTestHttpTimeout());
    if (result != ::drogon::ReqResult::Ok)
        return nullptr;
    return resp;
}

::drogon::HttpResponsePtr sendAuthorizePromptNone(const std::string &sessionCookie)
{
    const std::string verifier = ::fulla::drogon::utils::generateSecureToken(32);
    const std::string challenge =
      ::fulla::drogon::utils::computeCodeChallenge(verifier, "S256");

    auto client = fulla::test::http::sharedTestHttpClient();
    auto req = ::drogon::HttpRequest::newHttpRequest();
    req->setMethod(::drogon::Get);
    req->setPath("/oauth2/authorize");
    req->setParameter("response_type", "code");
    req->setParameter("client_id", std::string(fulla::test::http::kAdminClientId));
    req->setParameter("redirect_uri", std::string(fulla::test::http::kAdminRedirectUri));
    req->setParameter("scope", "openid");
    req->setParameter("state", "session_test_pn1");
    req->setParameter("prompt", "none");
    req->setParameter("code_challenge", challenge);
    req->setParameter("code_challenge_method", "S256");
    if (!sessionCookie.empty())
        req->addHeader("Cookie", "JSESSIONID=" + sessionCookie);
    auto [result, resp] = fulla::test::http::sendWithRetry(
      client, req, fulla::test::http::fullaTestHttpTimeout());
    if (result != ::drogon::ReqResult::Ok)
        return nullptr;
    return resp;
}

}  // namespace

DROGON_TEST(Integration_P2_Sessions_ListKickAndRevokeAll)
{
    if (!fulla::test::http::postgresAvailable() || !fulla::test::http::serverReachable())
    {
        CHECK(true);
        return;
    }

    // Ensure admin counters are clear before opening browser sessions.
    REQUIRE(fulla::test::http::loginAsAdminWithScope("openid profile").has_value());

    // 1. Unauthenticated access must be rejected with 401.
    auto unauthResp = fulla::test::http::sendGet("/api/me/sessions");
    REQUIRE(unauthResp != nullptr);
    CHECK(unauthResp->getStatusCode() == ::drogon::k401Unauthorized);

    // 2. Open two independent browser sessions A and B.
    auto sessionA = openBrowserSession("FullaSessionTest-A/1.0");
    REQUIRE(sessionA.has_value());
    auto sessionB = openBrowserSession("FullaSessionTest-B/1.0");
    REQUIRE(sessionB.has_value());

    const std::string tokenA = exchangeCodeForAccessToken(*sessionA);
    REQUIRE(!tokenA.empty());

    // 3. List sessions from session A and identify both A (is_current=true) and B.
    auto listResp = sendAuthedWithCookie(
      ::drogon::Get, "/api/me/sessions", tokenA, sessionA->sessionCookie);
    REQUIRE(listResp != nullptr);
    REQUIRE(listResp->getStatusCode() == ::drogon::k200OK);

    Json::Value listJson;
    REQUIRE(fulla::test::http::parseJsonBody(listResp, listJson));
    CHECK(listJson["status"].asString() == "success");
    REQUIRE(listJson["sessions"].isArray());

    std::string sidA;
    std::string sidB;
    bool foundACurrent = false;
    bool foundBNotCurrent = false;
    for (const auto &item : listJson["sessions"])
    {
        const std::string ua = item["user_agent"].asString();
        const std::string sid = item["session_id"].asString();
        if (sid == sessionA->sessionCookie && ua == "FullaSessionTest-A/1.0" &&
            item["is_current"].asBool())
        {
            sidA = sid;
            foundACurrent = true;
        }
        if (sid == sessionB->sessionCookie && ua == "FullaSessionTest-B/1.0" &&
            !item["is_current"].asBool())
        {
            sidB = sid;
            foundBNotCurrent = true;
        }
    }
    REQUIRE(foundACurrent);
    REQUIRE(foundBNotCurrent);
    REQUIRE(!sidA.empty());
    REQUIRE(!sidB.empty());

    // 4. Kick session B and verify prompt=none with session B cookie reports login_required.
    auto kickResp = sendAuthedWithCookie(
      ::drogon::Delete, "/api/me/sessions/" + sidB, tokenA, sessionA->sessionCookie);
    REQUIRE(kickResp != nullptr);
    REQUIRE(kickResp->getStatusCode() == ::drogon::k200OK);

    auto authBResp = sendAuthorizePromptNone(sessionB->sessionCookie);
    REQUIRE(authBResp != nullptr);
    CHECK(authBResp->getStatusCode() == ::drogon::k302Found);
    CHECK(authBResp->getHeader("location").find("error=login_required") != std::string::npos);

    // 5. Revoking a missing session returns 404.
    auto missingResp = sendAuthedWithCookie(
      ::drogon::Delete, "/api/me/sessions/does-not-exist-sid", tokenA, sessionA->sessionCookie);
    REQUIRE(missingResp != nullptr);
    CHECK(missingResp->getStatusCode() == ::drogon::k404NotFound);

    // 6. Revoke all except current keeps session A alive.
    auto revokeOthersResp = sendAuthedWithCookie(
      ::drogon::Delete, "/api/me/sessions?exclude_current=true", tokenA, sessionA->sessionCookie);
    REQUIRE(revokeOthersResp != nullptr);
    REQUIRE(revokeOthersResp->getStatusCode() == ::drogon::k200OK);

    auto listAfterKeep = sendAuthedWithCookie(
      ::drogon::Get, "/api/me/sessions", tokenA, sessionA->sessionCookie);
    REQUIRE(listAfterKeep != nullptr);
    REQUIRE(listAfterKeep->getStatusCode() == ::drogon::k200OK);
    Json::Value keepJson;
    REQUIRE(fulla::test::http::parseJsonBody(listAfterKeep, keepJson));
    bool stillHasA = false;
    for (const auto &item : keepJson["sessions"])
    {
        if (item["session_id"].asString() == sidA && item["is_current"].asBool())
            stillHasA = true;
    }
    CHECK(stillHasA);

    // 7. Revoke all (without exclude_current) evicts session A as well.
    auto revokeAllResp = sendAuthedWithCookie(
      ::drogon::Delete, "/api/me/sessions", tokenA, sessionA->sessionCookie);
    REQUIRE(revokeAllResp != nullptr);
    REQUIRE(revokeAllResp->getStatusCode() == ::drogon::k200OK);

    auto authAResp = sendAuthorizePromptNone(sessionA->sessionCookie);
    REQUIRE(authAResp != nullptr);
    CHECK(authAResp->getStatusCode() == ::drogon::k302Found);
    CHECK(authAResp->getHeader("location").find("error=login_required") != std::string::npos);
}
