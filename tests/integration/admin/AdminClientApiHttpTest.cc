// tests/integration/admin/AdminClientApiHttpTest.cc
//
// HTTP integration tests for the client-management admin API
// (libs/drogon/src/admin/ClientManagementService.cc + the controller at
// libs/drogon/src/controllers/ClientAdminController.cc). Drives the real
// in-process Drogon app (booted by tests/test_main.cc on port 5555) through
// the 2-step admin OAuth2 login recipe in tests/common/HttpTestClient.h.
//
// Coverage target: ClientManagementService (568 LOC, 0% today) +
// ClientAdminController (188 LOC) + the AuthorizationFilter admin-branch.
// Each case below maps to one branch of the service so the line/branch gain
// is explicit (docs/history/design/http-integration-test-coverage-plan.md
// Phase 2.4 branch matrix).
//
// Storage: Postgres-only. The admin services call drogon::app().getDbClient()
// directly and have no memory path, and memory mode has no admin user that
// can log in. loginAsAdmin() returns nullopt under memory, so every case
// no-ops cleanly with CHECK(true) -- Windows/macOS CI legs stay green while
// contributing zero admin coverage (admin coverage is a Linux-leg concern;
// see plan §B2).
//
// Test-data isolation: create-cases use the service's own UUID-generating
// createClient() (no fixed client_id), then DELETE the created row in the
// test body (no transaction-rollback pattern exists in this suite; see plan
// §I3). The created client_id is captured from the create response.

#include <drogon/drogon_test.h>
#include <drogon/drogon.h>
#include <json/json.h>

#include "HttpTestClient.h"  // tests/common/

#include <string>

using fulla::test::http::loginAsAdmin;
using fulla::test::http::parseJsonBody;
using fulla::test::http::postgresAvailable;
using fulla::test::http::sendDelete;
using fulla::test::http::sendGet;
using fulla::test::http::sendPostJson;
using fulla::test::http::sendPutJson;
using fulla::test::http::serverReachable;
using fulla::test::http::statusIs;

// Common guard for every admin client case: skip cleanly when there is no
// Postgres-backed server reachable (memory mode, Windows/macOS CI, or a local
// run without Docker). Returns true when the case should proceed.
#define ADMIN_CLIENT_SKIP_GUARD                                  \
    do                                                           \
    {                                                            \
        if (!postgresAvailable() || !serverReachable())          \
        {                                                        \
            CHECK(true);                                         \
            return;                                              \
        }                                                        \
    } while (0)

// ---------------------------------------------------------------------------
// Phase 1.4 smoke test + Phase 2.4 list branch: GET /api/admin/clients with a
// valid admin token returns 200 and a JSON array body. This is the proof
// point that the whole Phase 1 foundation (HttpTestClient + in-process
// seeder + admin login recipe) works end-to-end against Postgres.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminClient_List_WithAdminToken_Returns200)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/clients", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k200OK));
    Json::Value body;
    REQUIRE(parseJsonBody(resp, body));
    CHECK(body["status"].asString() == "success");
    CHECK(body.isMember("clients"));
    CHECK(body["clients"].isArray());
    CHECK(body.isMember("total"));
}

// ---------------------------------------------------------------------------
// No Authorization header -> AuthorizationFilter rejects before the handler
// runs (VALIDATION/AUTH path -> 401 AUTH_TOKEN_INVALID). Covers the filter's
// missing-token branch and confirms the route is actually guarded.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_List_NoToken_Returns401)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto resp = sendGet("/api/admin/clients");  // no bearer token
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k401Unauthorized));
}

// ---------------------------------------------------------------------------
// Invalid bearer token -> AuthorizationFilter rejects (validateAccessToken
// fails) with 401 AUTH_TOKEN_INVALID. Covers the filter's invalid-token
// branch without needing to mint a non-admin token.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_List_InvalidToken_Returns401)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto resp = sendGet("/api/admin/clients", "not-a-real-token");
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k401Unauthorized));
}

// ---------------------------------------------------------------------------
// Create -> Get -> Delete round-trip (the happy path for the three mutating
// endpoints). Uses the service's own UUID-generating createClient (no
// client_id in the request body), captures the returned client_id, then GETs
// and DELETEs it. Covers createClient + getClient + deleteClient branches.
//
// Combined into one case (rather than three) because they share fixture state
// (the created client_id): splitting would require re-creating the client in
// each case, and the create-then-delete lifecycle is naturally sequential.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P0_AdminClient_CreateGetDelete_RoundTrip)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // Derive a unique-ish name from the token so repeated runs / parallel
    // cases do not collide on a fixed literal. The service assigns client_id
    // itself (a fresh UUID per call), so client_id collisions are impossible;
    // the name just needs to be human-identifiable in the list endpoint.
    Json::Value createBody;
    createBody["name"] = "test-client-" + token->substr(0, 8);
    createBody["redirect_uris"] = "http://localhost:9999/callback";
    createBody["allowed_grant_types"] = "authorization_code";
    createBody["client_type"] = "CONFIDENTIAL";

    auto createResp = sendPostJson("/api/admin/clients", createBody, *token);
    REQUIRE(createResp != nullptr);
    CHECK(statusIs(createResp, drogon::k201Created));
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    REQUIRE(created.isMember("client_id"));
    REQUIRE(created.isMember("client_secret"));
    const std::string clientId = created["client_id"].asString();
    CHECK(!clientId.empty());

    // GET the created client -> 200 with matching fields.
    auto getResp = sendGet("/api/admin/clients/" + clientId, *token);
    REQUIRE(getResp != nullptr);
    CHECK(statusIs(getResp, drogon::k200OK));
    Json::Value fetched;
    REQUIRE(parseJsonBody(getResp, fetched));
    CHECK(fetched["client_id"].asString() == clientId);
    CHECK(fetched["name"].asString() == createBody["name"].asString());

    // DELETE the created client -> 200 success.
    auto delResp = sendDelete("/api/admin/clients/" + clientId, *token);
    REQUIRE(delResp != nullptr);
    CHECK(statusIs(delResp, drogon::k200OK));

    // Confirm the delete stuck: a follow-up GET now 404s. Also covers the
    // not-found branch of getClient.
    auto afterResp = sendGet("/api/admin/clients/" + clientId, *token);
    REQUIRE(afterResp != nullptr);
    CHECK(statusIs(afterResp, drogon::k404NotFound));
}

// ---------------------------------------------------------------------------
// #577: PUBLIC clients authenticate without a secret — creating one must NOT
// mint/echo a client_secret (the old unconditional mint produced a credential
// with NO lifecycle: never sent on the wire, never rotatable, echoed once),
// and a PUBLIC create with a secret-bearing auth method is rejected 400
// (the same contract DCR's registerClient enforces). CONFIDENTIAL creation
// is unchanged (the RoundTrip test above pins client_secret's presence).
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_PublicCreate_NoSecretLifecycle)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // PUBLIC create with the method OMITTED: defaults to "none", no secret.
    Json::Value publicBody;
    publicBody["name"] = "public-no-secret-" + token->substr(0, 8);
    publicBody["redirect_uris"] = "http://localhost:9999/callback";
    publicBody["allowed_grant_types"] = "authorization_code";
    publicBody["client_type"] = "PUBLIC";
    auto createResp = sendPostJson("/api/admin/clients", publicBody, *token);
    REQUIRE(createResp != nullptr);
    CHECK(statusIs(createResp, drogon::k201Created));
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    REQUIRE(created.isMember("client_id"));
    CHECK(created.isMember("client_secret") == false);
    CHECK(created.get("token_endpoint_auth_method", "").asString() == "none");
    CHECK(created.isMember("note") == false);
    const std::string publicClientId = created["client_id"].asString();
    REQUIRE(!publicClientId.empty());

    // The client row carries no usable credential: GET echoes the type and
    // the "none" method; cleanup via DELETE.
    auto getResp = sendGet("/api/admin/clients/" + publicClientId, *token);
    REQUIRE(getResp != nullptr);
    CHECK(statusIs(getResp, drogon::k200OK));
    Json::Value fetched;
    REQUIRE(parseJsonBody(getResp, fetched));
    CHECK(fetched["client_type"].asString() == "PUBLIC");
    CHECK(fetched.get("token_endpoint_auth_method", "").asString() == "none");
    auto delResp = sendDelete("/api/admin/clients/" + publicClientId, *token);
    REQUIRE(delResp != nullptr);
    CHECK(statusIs(delResp, drogon::k200OK));

    // PUBLIC + secret-bearing method -> 400 (fail closed, nothing created).
    Json::Value mismatchBody;
    mismatchBody["name"] = "public-secret-mismatch-" + token->substr(0, 8);
    mismatchBody["redirect_uris"] = "http://localhost:9999/callback";
    mismatchBody["client_type"] = "PUBLIC";
    mismatchBody["token_endpoint_auth_method"] = "client_secret_basic";
    auto mismatchResp = sendPostJson("/api/admin/clients", mismatchBody, *token);
    REQUIRE(mismatchResp != nullptr);
    CHECK(statusIs(mismatchResp, drogon::k400BadRequest));
}

// ---------------------------------------------------------------------------
// getClient not-found branch (independent of the round-trip, for ctest -r
// filtering): an unknown client_id returns 404 VALIDATION_RESOURCE_NOT_FOUND.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_Get_UnknownId_Returns404)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendGet("/api/admin/clients/nonexistent-client-id-xyz", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k404NotFound));
}

// ---------------------------------------------------------------------------
// deleteClient not-found branch: deleting an unknown client_id returns 404
// (the service's `if (affected == 0)` branch).
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_Delete_UnknownId_Returns404)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto resp = sendDelete("/api/admin/clients/nonexistent-client-id-xyz", *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k404NotFound));
}

// ---------------------------------------------------------------------------
// updateClient happy path + the "no fields to update" 400 branch. Creates a
// throwaway client, updates its name, then PUTs an empty body (400), then
// cleans up. Covers the update findOne -> update -> success path and the
// early VALIDATION_INVALID_INPUT rejection.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_Update_AndEmptyBody_Returns200Then400)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // Create throwaway client.
    Json::Value createBody;
    createBody["name"] = "update-target";
    createBody["redirect_uris"] = "http://localhost:9998/callback";
    createBody["client_type"] = "CONFIDENTIAL";
    auto createResp = sendPostJson("/api/admin/clients", createBody, *token);
    REQUIRE(createResp != nullptr);
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    const std::string clientId = created["client_id"].asString();
    REQUIRE(!clientId.empty());

    // Update name -> 200.
    Json::Value updateBody;
    updateBody["name"] = "updated-name";
    auto updResp = sendPutJson("/api/admin/clients/" + clientId, updateBody, *token);
    REQUIRE(updResp != nullptr);
    CHECK(statusIs(updResp, drogon::k200OK));

    // Empty JSON object (no updatable fields) -> 400 VALIDATION_INVALID_INPUT.
    Json::Value emptyBody;
    auto badResp = sendPutJson("/api/admin/clients/" + clientId, emptyBody, *token);
    REQUIRE(badResp != nullptr);
    CHECK(statusIs(badResp, drogon::k400BadRequest));

    // Cleanup.
    sendDelete("/api/admin/clients/" + clientId, *token);
}

// ---------------------------------------------------------------------------
// token_endpoint_auth_method is an updatable field.
//   * CONFIDENTIAL client -> client_secret_post: 200, and a follow-up GET
//     shows the new value (the seeded default was client_secret_basic, which
//     is exactly why the WeKnora token exchange 401'd and had no API surface
//     to fix).
//   * Unknown value -> 400 VALIDATION_INVALID_INPUT.
//   * Illegal combination (CONFIDENTIAL row cannot become "none") -> 400.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_Update_AuthMethod_EnforcedCombinations)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // CONFIDENTIAL throwaway client.
    Json::Value createBody;
    createBody["name"] = "auth-method-target";
    createBody["redirect_uris"] = "http://localhost:9996/callback";
    createBody["client_type"] = "CONFIDENTIAL";
    auto createResp = sendPostJson("/api/admin/clients", createBody, *token);
    REQUIRE(createResp != nullptr);
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    const std::string clientId = created["client_id"].asString();
    REQUIRE(!clientId.empty());

    // Switch the RP to client_secret_post -> 200, persisted.
    Json::Value postBody;
    postBody["token_endpoint_auth_method"] = "client_secret_post";
    auto postResp = sendPutJson("/api/admin/clients/" + clientId, postBody, *token);
    REQUIRE(postResp != nullptr);
    CHECK(statusIs(postResp, drogon::k200OK));
    auto getResp = sendGet("/api/admin/clients/" + clientId, *token);
    REQUIRE(getResp != nullptr);
    Json::Value fetched;
    REQUIRE(parseJsonBody(getResp, fetched));
    CHECK(fetched.get("token_endpoint_auth_method", "").asString() == "client_secret_post");

    // Unknown value -> 400.
    Json::Value bogusBody;
    bogusBody["token_endpoint_auth_method"] = "client_secret_header";
    auto bogusResp = sendPutJson("/api/admin/clients/" + clientId, bogusBody, *token);
    REQUIRE(bogusResp != nullptr);
    CHECK(statusIs(bogusResp, drogon::k400BadRequest));

    // Combination violation: a CONFIDENTIAL row cannot declare "none".
    Json::Value noneBody;
    noneBody["token_endpoint_auth_method"] = "none";
    auto noneResp = sendPutJson("/api/admin/clients/" + clientId, noneBody, *token);
    REQUIRE(noneResp != nullptr);
    CHECK(statusIs(noneResp, drogon::k400BadRequest));

    // Cleanup.
    sendDelete("/api/admin/clients/" + clientId, *token);
}

// ---------------------------------------------------------------------------
// resetClientSecret happy path: creates a client, resets its secret, asserts
// a new secret is returned. Covers the findOne -> update secret -> success
// branch and the not-found branch (delegated to the Get_UnknownId case above
// for getClient; resetClientSecret's own not-found is structurally identical).
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_ResetSecret_ReturnsNewSecret)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // Create throwaway client.
    Json::Value createBody;
    createBody["name"] = "reset-target";
    createBody["redirect_uris"] = "http://localhost:9997/callback";
    createBody["client_type"] = "CONFIDENTIAL";
    auto createResp = sendPostJson("/api/admin/clients", createBody, *token);
    REQUIRE(createResp != nullptr);
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    const std::string clientId = created["client_id"].asString();
    const std::string originalSecret = created["client_secret"].asString();
    REQUIRE(!clientId.empty());

    // Reset secret -> 200 with a NEW secret that differs from the original.
    auto resetResp = sendPostJson(
      "/api/admin/clients/" + clientId + "/reset-secret", Json::Value::nullSingleton(), *token);
    REQUIRE(resetResp != nullptr);
    CHECK(statusIs(resetResp, drogon::k200OK));
    Json::Value resetBody;
    REQUIRE(parseJsonBody(resetResp, resetBody));
    CHECK(resetBody["client_secret"].isString());
    CHECK(resetBody["client_secret"].asString() != originalSecret);

    // Cleanup.
    sendDelete("/api/admin/clients/" + clientId, *token);
}

// ---------------------------------------------------------------------------
// #327 (part 1): DELETE /api/admin/clients/{id} must succeed even when the
// client has issued tokens, authorization codes, and device codes (tables
// without ON DELETE CASCADE in V002/V014).
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_DeleteWithIssuedTokens_Succeeds)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    Json::Value createBody;
    createBody["name"] = "delete-with-tokens-327";
    createBody["redirect_uris"] = "http://localhost:9996/callback";
    createBody["client_type"] = "CONFIDENTIAL";
    auto createResp = sendPostJson("/api/admin/clients", createBody, *token);
    REQUIRE(createResp != nullptr);
    REQUIRE(statusIs(createResp, drogon::k201Created));
    Json::Value created;
    REQUIRE(parseJsonBody(createResp, created));
    const std::string clientId = created["client_id"].asString();
    REQUIRE(!clientId.empty());

    auto db = drogon::app().getDbClient();
    const int64_t futureExp =
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      )
        .count() +
      3600;
    const std::string suffix = clientId.substr(0, 8);
    db->execSqlSync(
      "INSERT INTO oauth2_access_tokens (token, client_id, user_id, scope, expires_at) "
      "VALUES ($1, $2, '1', 'openid', $3)",
      "at_327_" + suffix,
      clientId,
      futureExp
    );
    db->execSqlSync(
      "INSERT INTO oauth2_refresh_tokens (token, access_token, client_id, user_id, scope, expires_at) "
      "VALUES ($1, $2, $3, '1', 'openid', $4)",
      "rt_327_" + suffix,
      "at_327_" + suffix,
      clientId,
      futureExp
    );
    db->execSqlSync(
      "INSERT INTO oauth2_codes (code, client_id, user_id, scope, redirect_uri, expires_at) "
      "VALUES ($1, $2, '1', 'openid', 'http://localhost:9996/callback', $3)",
      "code_327_" + suffix,
      clientId,
      futureExp
    );
    db->execSqlSync(
      "INSERT INTO oauth2_device_codes (device_code_hash, user_code, client_id, scope, status, expires_at) "
      "VALUES ($1, $2, $3, 'openid', 'pending', $4)",
      "dc_hash_327_" + suffix,
      "D327" + suffix.substr(0, 4),
      clientId,
      futureExp
    );

    auto delResp = sendDelete("/api/admin/clients/" + clientId, *token);
    REQUIRE(delResp != nullptr);
    CHECK(statusIs(delResp, drogon::k200OK));

    auto getResp = sendGet("/api/admin/clients/" + clientId, *token);
    REQUIRE(getResp != nullptr);
    CHECK(statusIs(getResp, drogon::k404NotFound));
}

// ---------------------------------------------------------------------------
// #327 (part 2): POST /oauth2/register (RFC 7591 DCR) seeds default "openid"
// scope when omitted, honors allowed self-service non-admin scopes when
// provided, and rejects privileged/unknown scopes.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_Dcr_Register_GrantsDefaultAndExplicitScopes)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    // 1. Omitted scope -> defaults to "openid" and persists into oauth2_client_scopes.
    Json::Value regDefault;
    regDefault["client_name"] = "dcr-default-scope-327";
    regDefault["redirect_uris"] = Json::Value(Json::arrayValue);
    regDefault["redirect_uris"].append("http://localhost:9995/cb");
    auto r1 = sendPostJson("/oauth2/register", regDefault, *token);
    REQUIRE(r1 != nullptr);
    REQUIRE(statusIs(r1, drogon::k201Created));
    Json::Value b1;
    REQUIRE(parseJsonBody(r1, b1));
    const std::string cid1 = b1["client_id"].asString();
    REQUIRE(!cid1.empty());
    CHECK(b1["scope"].asString() == "openid");

    auto db = drogon::app().getDbClient();
    auto rows1 = db->execSqlSync(
      "SELECT scope_name FROM oauth2_client_scopes WHERE client_id = $1 ORDER BY scope_name", cid1
    );
    REQUIRE(rows1.size() == 1);
    CHECK(rows1[0]["scope_name"].as<std::string>() == "openid");
    sendDelete("/api/admin/clients/" + cid1, *token);

    // 2. Explicit self-service scopes -> granted and persisted.
    Json::Value regExplicit = regDefault;
    regExplicit["client_name"] = "dcr-explicit-scope-327";
    regExplicit["scope"] = "openid profile";
    auto r2 = sendPostJson("/oauth2/register", regExplicit, *token);
    REQUIRE(r2 != nullptr);
    REQUIRE(statusIs(r2, drogon::k201Created));
    Json::Value b2;
    REQUIRE(parseJsonBody(r2, b2));
    const std::string cid2 = b2["client_id"].asString();
    REQUIRE(!cid2.empty());
    CHECK(b2["scope"].asString() == "openid profile");

    auto rows2 = db->execSqlSync(
      "SELECT scope_name FROM oauth2_client_scopes WHERE client_id = $1 ORDER BY scope_name", cid2
    );
    REQUIRE(rows2.size() == 2);
    CHECK(rows2[0]["scope_name"].as<std::string>() == "openid");
    CHECK(rows2[1]["scope_name"].as<std::string>() == "profile");
    sendDelete("/api/admin/clients/" + cid2, *token);

    // 3. Privileged scope ("admin") -> rejected with 400.
    Json::Value regPriv = regDefault;
    regPriv["client_name"] = "dcr-priv-scope-327";
    regPriv["scope"] = "openid admin";
    auto r3 = sendPostJson("/oauth2/register", regPriv, *token);
    REQUIRE(r3 != nullptr);
    CHECK(statusIs(r3, drogon::k400BadRequest));
}

// ---------------------------------------------------------------------------
// #541 (B10): GET /api/admin/clients supports page & per_page pagination and
// returns total matching count alongside page/per_page metadata.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_ListClients_Pagination)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    auto page1 = sendGet("/api/admin/clients?page=1&per_page=1", *token);
    REQUIRE(page1 != nullptr);
    REQUIRE(statusIs(page1, drogon::k200OK));
    Json::Value b1;
    REQUIRE(parseJsonBody(page1, b1));
    CHECK(b1["page"].asInt() == 1);
    CHECK(b1["per_page"].asInt() == 1);
    CHECK(b1["clients"].isArray());
    CHECK(b1["clients"].size() <= 1u);
    CHECK(b1["total"].asUInt64() >= b1["clients"].size());

    if (b1["total"].asUInt64() >= 2)
    {
        auto page2 = sendGet("/api/admin/clients?page=2&per_page=1", *token);
        REQUIRE(page2 != nullptr);
        REQUIRE(statusIs(page2, drogon::k200OK));
        Json::Value b2;
        REQUIRE(parseJsonBody(page2, b2));
        CHECK(b2["page"].asInt() == 2);
        CHECK(b2["clients"].size() == 1u);
        CHECK(
          b2["clients"][0]["client_id"].asString() != b1["clients"][0]["client_id"].asString()
        );
    }
}

// ---------------------------------------------------------------------------
// #573 regression: redirect_uris sent as a JSON array (the API contract is a
// comma-separated string) used to escape as an unhandled jsoncpp conversion
// exception (500 INTERNAL_ERROR). Must be a 400 validation error naming the
// field. Also covers the non-object body guard on the same handler.
// ---------------------------------------------------------------------------
DROGON_TEST(Integration_P1_AdminClient_Create_WrongTypedField_Returns400)
{
    ADMIN_CLIENT_SKIP_GUARD;

    auto token = loginAsAdmin();
    REQUIRE(token.has_value());

    Json::Value badBody;
    badBody["name"] = "test-array-uris-" + std::to_string(
      std::chrono::high_resolution_clock::now().time_since_epoch().count() % 1000000);
    Json::Value uris(Json::arrayValue);
    uris.append("https://example.com/cb");
    badBody["redirect_uris"] = uris;
    auto resp = sendPostJson("/api/admin/clients", badBody, *token);
    REQUIRE(resp != nullptr);
    CHECK(statusIs(resp, drogon::k400BadRequest));

    // A bare non-object body must also be a 400 (the isObject guard), not 500.
    Json::Value arrayBody = Json::Value(Json::arrayValue);
    auto resp2 = sendPostJson("/api/admin/clients", arrayBody, *token);
    REQUIRE(resp2 != nullptr);
    CHECK(statusIs(resp2, drogon::k400BadRequest));
}
