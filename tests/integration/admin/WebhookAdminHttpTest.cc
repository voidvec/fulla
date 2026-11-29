// WebhookAdminHttpTest.cc
//
// P2-2b integration tests for /api/admin/webhooks CRUD, URL/event-vocabulary
// validation, and secret write-once / rotate-secret behavior against Postgres.

#include "HttpTestClient.h"

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <json/json.h>

#include <string>
#include <vector>

DROGON_TEST(Integration_P2_Webhooks_AdminCrudAndValidation)
{
    if (!fulla::test::http::postgresAvailable())
    {
        LOG_INFO << "Skipping P2 webhooks admin CRUD test (memory storage)";
        return;
    }

    // Unauthenticated request must be rejected.
    {
        auto unauth = fulla::test::http::sendGet("/api/admin/webhooks");
        REQUIRE(unauth != nullptr);
        CHECK(unauth->getStatusCode() == drogon::k401Unauthorized);
    }

    auto token = fulla::test::http::loginAsAdmin();
    REQUIRE(token.has_value());

    std::vector<int32_t> createdIds;
    auto cleanup = [&createdIds, &token]() {
        for (int32_t id : createdIds)
        {
            fulla::test::http::sendDelete("/api/admin/webhooks/" + std::to_string(id), *token);
        }
    };

    // Validation: reject non-https endpoint_url.
    {
        Json::Value badUrl;
        badUrl["endpoint_url"] = "http://hooks.example.invalid/events";
        auto resp = fulla::test::http::sendPostJson("/api/admin/webhooks", badUrl, *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
    }

    // Validation: reject unknown audit event names.
    {
        Json::Value badEvent;
        badEvent["endpoint_url"] = "https://hooks.example.invalid/events";
        badEvent["events"].append("login_success");
        badEvent["events"].append("not_a_real_audit_event");
        auto resp = fulla::test::http::sendPostJson("/api/admin/webhooks", badEvent, *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k400BadRequest);
    }

    // Create filtered subscription: secret returned once on create.
    std::string initialSecret;
    int32_t subId = 0;
    {
        Json::Value createBody;
        createBody["endpoint_url"] = "https://hooks.example.invalid/audit";
        createBody["events"].append("login_success");
        createBody["events"].append("user_create");
        createBody["description"] = "QA webhook";
        createBody["enabled"] = true;

        auto resp = fulla::test::http::sendPostJson("/api/admin/webhooks", createBody, *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k201Created);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        subId = (*json)["id"].asInt();
        REQUIRE(subId > 0);
        createdIds.push_back(subId);

        CHECK((*json)["endpoint_url"].asString() == "https://hooks.example.invalid/audit");
        CHECK((*json)["secret_set"].asBool());
        CHECK((*json)["enabled"].asBool());
        CHECK((*json)["description"].asString() == "QA webhook");
        REQUIRE((*json)["events"].isArray());
        CHECK((*json)["events"].size() == 2u);

        initialSecret = (*json).get("secret", "").asString();
        CHECK(initialSecret.rfind("whsec_", 0) == 0);
        CHECK(initialSecret.size() == 70u);
    }

    // Create wildcard subscription (empty events array = subscribe to all).
    {
        Json::Value wildcardBody;
        wildcardBody["endpoint_url"] = "https://hooks.example.invalid/all";
        wildcardBody["events"] = Json::Value(Json::arrayValue);
        auto resp = fulla::test::http::sendPostJson("/api/admin/webhooks", wildcardBody, *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k201Created);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        const int32_t wildcardId = (*json)["id"].asInt();
        REQUIRE(wildcardId > 0);
        createdIds.push_back(wildcardId);
        CHECK((*json)["events"].isArray());
        CHECK((*json)["events"].empty());
    }

    // List and getOne must NOT echo the plaintext secret.
    {
        auto listResp = fulla::test::http::sendGet("/api/admin/webhooks", *token);
        REQUIRE(listResp != nullptr);
        CHECK(listResp->getStatusCode() == drogon::k200OK);
        CHECK(listResp->getBody().find(initialSecret) == std::string::npos);
        auto listJson = listResp->getJsonObject();
        REQUIRE(listJson != nullptr);
        bool found = false;
        for (const auto &item : (*listJson)["webhooks"])
        {
            if (item["id"].asInt() == subId)
            {
                found = true;
                CHECK(item["secret_set"].asBool());
                CHECK(!item.isMember("secret"));
            }
        }
        CHECK(found);

        auto getResp =
          fulla::test::http::sendGet("/api/admin/webhooks/" + std::to_string(subId), *token);
        REQUIRE(getResp != nullptr);
        CHECK(getResp->getStatusCode() == drogon::k200OK);
        CHECK(getResp->getBody().find(initialSecret) == std::string::npos);
        auto getJson = getResp->getJsonObject();
        REQUIRE(getJson != nullptr);
        CHECK((*getJson)["secret_set"].asBool());
        CHECK(!(*getJson).isMember("secret"));
    }

    // Update endpoint, events, description, enabled.
    {
        Json::Value updateBody;
        updateBody["endpoint_url"] = "https://hooks.example.invalid/v2";
        updateBody["events"].append("SOCIAL_LOGIN_TOKEN_ISSUED");
        updateBody["description"] = "Updated QA webhook";
        updateBody["enabled"] = false;

        auto resp = fulla::test::http::sendPutJson(
          "/api/admin/webhooks/" + std::to_string(subId), updateBody, *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        CHECK(resp->getBody().find(initialSecret) == std::string::npos);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        CHECK((*json)["endpoint_url"].asString() == "https://hooks.example.invalid/v2");
        CHECK(!(*json)["enabled"].asBool());
        CHECK((*json)["description"].asString() == "Updated QA webhook");
        REQUIRE((*json)["events"].isArray());
        REQUIRE((*json)["events"].size() == 1u);
        CHECK((*json)["events"][0].asString() == "SOCIAL_LOGIN_TOKEN_ISSUED");
    }

    // Rotate secret: new plaintext secret returned once, never echoed on GET.
    std::string rotatedSecret;
    {
        auto resp = fulla::test::http::sendPostJson(
          "/api/admin/webhooks/" + std::to_string(subId) + "/rotate-secret",
          Json::Value(Json::objectValue),
          *token);
        REQUIRE(resp != nullptr);
        CHECK(resp->getStatusCode() == drogon::k200OK);
        auto json = resp->getJsonObject();
        REQUIRE(json != nullptr);
        rotatedSecret = (*json).get("secret", "").asString();
        CHECK(rotatedSecret.rfind("whsec_", 0) == 0);
        CHECK(rotatedSecret.size() == 70u);
        CHECK(rotatedSecret != initialSecret);

        auto getResp =
          fulla::test::http::sendGet("/api/admin/webhooks/" + std::to_string(subId), *token);
        REQUIRE(getResp != nullptr);
        CHECK(getResp->getStatusCode() == drogon::k200OK);
        CHECK(getResp->getBody().find(rotatedSecret) == std::string::npos);
        CHECK(getResp->getBody().find(initialSecret) == std::string::npos);
    }

    // Invalid ID -> 400; nonexistent ID -> 404.
    {
        auto badId = fulla::test::http::sendGet("/api/admin/webhooks/not-a-number", *token);
        REQUIRE(badId != nullptr);
        CHECK(badId->getStatusCode() == drogon::k400BadRequest);

        auto missing = fulla::test::http::sendGet("/api/admin/webhooks/99999999", *token);
        REQUIRE(missing != nullptr);
        CHECK(missing->getStatusCode() == drogon::k404NotFound);
    }

    // Delete and verify 404.
    {
        auto delResp =
          fulla::test::http::sendDelete("/api/admin/webhooks/" + std::to_string(subId), *token);
        REQUIRE(delResp != nullptr);
        CHECK(delResp->getStatusCode() == drogon::k200OK);

        auto gone =
          fulla::test::http::sendGet("/api/admin/webhooks/" + std::to_string(subId), *token);
        REQUIRE(gone != nullptr);
        CHECK(gone->getStatusCode() == drogon::k404NotFound);
    }

    cleanup();
}
