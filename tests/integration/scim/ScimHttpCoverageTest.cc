// SCIM HTTP contracts backed by the existing test server and PostgreSQL.
#include "../../common/HttpTestClient.h"

#include <drogon/drogon_test.h>
#include <fulla/drogon/adapters/OpenSslUuidGenerator.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>

#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace http = fulla::test::http;
using Params = std::map<std::string, std::string>;

std::string formEncode(const std::string &value)
{
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : value)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            result.push_back(static_cast<char>(c));
        else
        {
            result.push_back('%');
            result.push_back(hex[c >> 4]);
            result.push_back(hex[c & 15]);
        }
    }
    return result;
}

::drogon::HttpResponsePtr sendOnce(::drogon::HttpMethod method, const std::string &path,
                                  const std::string &token = "",
                                  const Json::Value *body = nullptr,
                                  const Params &params = {}, bool form = false)
{
    auto request = body ? ::drogon::HttpRequest::newHttpJsonRequest(*body)
                        : ::drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(path);
    if (!token.empty()) request->addHeader("Authorization", "Bearer " + token);
    if (form)
    {
        std::string encoded;
        for (const auto &entry : params)
        {
            if (!encoded.empty()) encoded += '&';
            encoded += formEncode(entry.first) + '=' + formEncode(entry.second);
        }
        request->setContentTypeCode(::drogon::CT_APPLICATION_X_FORM);
        request->setBody(encoded);
    }
    else
    {
        for (const auto &entry : params) request->setParameter(entry.first, entry.second);
    }
    const auto result = http::sharedTestHttpClient()->sendRequest(request, http::fullaTestHttpTimeout());
    return result.first == ::drogon::ReqResult::Ok ? result.second : nullptr;
}

Json::Value document(const ::drogon::HttpResponsePtr &response)
{
    Json::Value value;
    if (!response) return value;
    Json::CharReaderBuilder builder;
    std::string errors;
    auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
    const auto body = response->getBody();
    if (!reader->parse(body.data(), body.data() + body.size(), &value, &errors)) return {};
    return value;
}

bool isScim(const ::drogon::HttpResponsePtr &response, int status)
{
    return response && static_cast<int>(response->getStatusCode()) == status &&
           response->getHeader("content-type").find("application/scim+json") == 0;
}

Json::Value oneMember(const std::string &id)
{
    Json::Value array(Json::arrayValue), member(Json::objectValue);
    member["value"] = id;
    array.append(member);
    return array;
}

Json::Value singlePatch(const std::string &op, const std::string &path, const Json::Value &value)
{
    Json::Value body(Json::objectValue), operation(Json::objectValue);
    operation["op"] = op;
    operation["path"] = path;
    if (op != "remove") operation["value"] = value;
    body["schemas"].append("urn:ietf:params:scim:api:messages:2.0:PatchOp");
    body["Operations"].append(operation);
    return body;
}

std::set<std::string> referenceIds(const Json::Value &array)
{
    std::set<std::string> result;
    for (const auto &entry : array) result.insert(entry["value"].asString());
    return result;
}

// Registration precedes POST. Unknown outcomes permit only an ownership-checked read.
class OwnedScimResources
{
  public:
    explicit OwnedScimResources(std::string token) : token_(std::move(token)) {}
    struct Resource
    {
        std::string collection;
        std::string externalId;
        std::string name;
        std::string id;
        bool attempted = false;
        bool removed = false;
    };
    std::vector<Resource> resources;

    ::drogon::HttpResponsePtr create(const std::string &collection, const Json::Value &body)
    {
        resources.push_back({collection, body["externalId"].asString(),
                             body[collection == "Users" ? "userName" : "displayName"].asString(),
                             "", false, false});
        auto &resource = resources.back();
        auto response = sendOnce(::drogon::Post, "/scim/v2/" + collection, token_, &body);
        const auto value = document(response);
        if (response && response->getStatusCode() == ::drogon::k201Created &&
            value["id"].isString() && !value["id"].asString().empty() &&
            value["externalId"].asString() == resource.externalId &&
            value[collection == "Users" ? "userName" : "displayName"].asString() == resource.name)
            resource.id = value["id"].asString();
        else if (!response || response->getStatusCode() == ::drogon::k201Created)
            recover(resource);
        return response;
    }

    ::drogon::HttpResponsePtr remove(size_t index)
    {
        auto &resource = resources.at(index);
        if (resource.attempted || resource.id.empty()) return nullptr;
        resource.attempted = true;
        auto response = sendOnce(::drogon::Delete,
                                 "/scim/v2/" + resource.collection + "/" + resource.id, token_);
        if (response && response->getStatusCode() == ::drogon::k204NoContent) resource.removed = true;
        return response;
    }

    ~OwnedScimResources() noexcept
    {
        // Groups first; never resend a DELETE with an unknown outcome.
        for (size_t i = resources.size(); i > 0; --i)
        {
            try
            {
                auto &resource = resources[i - 1];
                if (resource.removed || resource.attempted) continue;
                if (resource.id.empty()) recover(resource);
                if (!resource.id.empty()) remove(i - 1);
                if (!resource.removed)
                    std::cerr << "[scim-coverage] cleanup unconfirmed for " << resource.externalId << '\n';
            }
            catch (...)
            {
                std::cerr << "[scim-coverage] cleanup exception for owned resource\n";
            }
        }
    }

  private:
    void recover(Resource &resource)
    {
        auto response = sendOnce(::drogon::Get, "/scim/v2/" + resource.collection, token_, nullptr,
                                 {{"filter", "externalId eq \"" + resource.externalId + "\""}});
        if (!isScim(response, 200)) return;
        const auto value = document(response);
        const auto &rows = value["Resources"];
        if (!rows.isArray() || rows.size() != 1U) return;
        const auto &row = rows[0];
        const auto nameKey = resource.collection == "Users" ? "userName" : "displayName";
        if (row["externalId"].asString() == resource.externalId && row[nameKey].asString() == resource.name &&
            row["id"].isString() && !row["id"].asString().empty())
            resource.id = row["id"].asString();
    }
    std::string token_;
};
}  // namespace

DROGON_TEST(Integration_P2_Scim_PublicMetadata)
{
    auto response = sendOnce(::drogon::Get, "/scim/v2/ServiceProviderConfig");
    REQUIRE(isScim(response, 200));
    auto value = document(response);
    CHECK(value["schemas"][0].asString() == "urn:ietf:params:scim:schemas:core:2.0:ServiceProviderConfig");
    CHECK(value["patch"]["supported"].asBool());
    CHECK(value["filter"]["supported"].asBool());
    CHECK(value["filter"]["maxResults"].asInt() == 200);
    response = sendOnce(::drogon::Get, "/scim/v2/ResourceTypes");
    REQUIRE(isScim(response, 200));
    value = document(response);
    REQUIRE(value["Resources"].size() == 2U);
    std::set<std::string> types;
    for (const auto &row : value["Resources"]) types.insert(row["id"].asString());
    CHECK(types == (std::set<std::string>{"User", "Group"}));
    response = sendOnce(::drogon::Get, "/scim/v2/Schemas");
    REQUIRE(isScim(response, 200));
    value = document(response);
    REQUIRE(value["Resources"].size() == 2U);
    std::set<std::string> schemas;
    for (const auto &row : value["Resources"]) schemas.insert(row["id"].asString());
    CHECK(schemas == (std::set<std::string>{"urn:ietf:params:scim:schemas:core:2.0:User",
                                          "urn:ietf:params:scim:schemas:core:2.0:Group"}));
}

DROGON_TEST(Integration_P2_Scim_PostgresOwnedLifecycle)
{
    auto *plugin = ::drogon::app().getPlugin<OAuth2Plugin>();
    REQUIRE(plugin != nullptr);
    if (plugin->getStorageType() == "memory")
    {
        std::cout << "[scim-coverage] skipped PostgreSQL lifecycle: explicit memory backend\n";
        CHECK(true);
        return;
    }
    REQUIRE(plugin->getStorageType() == "postgres");
    const auto verifier = fulla::drogon::utils::generateSecureToken(32);
    auto response = sendOnce(::drogon::Post, "/oauth2/login?json=true", "", nullptr,
      {{"username", "admin"}, {"password", "admin"}, {"client_id", http::kAdminClientId},
       {"redirect_uri", http::kAdminRedirectUri}, {"scope", "openid profile admin"},
       {"state", "scim-coverage-state"}, {"response_type", "code"},
       {"code_challenge", fulla::drogon::utils::computeCodeChallenge(verifier, "S256")},
       {"code_challenge_method", "S256"}}, true);
    REQUIRE(response != nullptr);
    REQUIRE(response->getStatusCode() == ::drogon::k200OK);
    auto value = document(response);
    REQUIRE(value["code"].isString());
    REQUIRE(!value["code"].asString().empty());
    response = sendOnce(::drogon::Post, "/oauth2/token", "", nullptr,
      {{"grant_type", "authorization_code"}, {"code", value["code"].asString()},
       {"client_id", http::kAdminClientId}, {"client_secret", ""},
       {"redirect_uri", http::kAdminRedirectUri}, {"code_verifier", verifier}}, true);
    REQUIRE(response != nullptr);
    REQUIRE(response->getStatusCode() == ::drogon::k200OK);
    const auto token = document(response)["access_token"].asString();
    REQUIRE(!token.empty());
    response = sendOnce(::drogon::Get, "/.well-known/openid-configuration");
    REQUIRE(response != nullptr);
    REQUIRE(response->getStatusCode() == ::drogon::k200OK);
    std::string issuer = document(response)["issuer"].asString();
    REQUIRE(!issuer.empty());
    if (issuer.back() == '/') issuer.pop_back();

    OwnedScimResources owned(token);
    fulla::drogon::adapters::OpenSslUuidGenerator uuidGenerator;
    const auto suffix = uuidGenerator.generate();
    std::vector<std::string> userIds;
    for (int i = 0; i < 2; ++i)
    {
        Json::Value body(Json::objectValue);
        body["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:User");
        body["userName"] = "cov_" + suffix + std::to_string(i) + "@x.test";
        body["externalId"] = "cov-" + suffix + std::to_string(i);
        body["displayName"] = "Coverage user " + std::to_string(i);
        body["active"] = true;
        REQUIRE(body["userName"].asString().size() <= 50U);
        response = owned.create("Users", body);
        REQUIRE(isScim(response, 201));
        value = document(response);
        const auto id = owned.resources.back().id;
        REQUIRE(!id.empty());
        userIds.push_back(id);
        CHECK(response->getHeader("location") == issuer + "/scim/v2/Users/" + id);
        CHECK(value["userName"].asString() == body["userName"].asString());
        CHECK(!value.isMember("password"));
        CHECK(!value.isMember("passwordHash"));
        response = sendOnce(::drogon::Get, "/scim/v2/Users", token, nullptr,
          {{"filter", "externalId eq \"" + body["externalId"].asString() + "\""},
           {"startIndex", "1"}, {"count", "1"}});
        REQUIRE(isScim(response, 200));
        value = document(response);
        CHECK(value["totalResults"].asUInt64() == 1U);
        REQUIRE(value["Resources"].size() == 1U);
        CHECK(value["Resources"][0]["id"].asString() == id);
        if (i == 0)
        {
            response = sendOnce(::drogon::Post, "/scim/v2/Users", token, &body);
            REQUIRE(isScim(response, 409));
            CHECK(document(response)["scimType"].asString() == "uniqueness");
        }
        body["displayName"] = "Replaced coverage user";
        response = sendOnce(::drogon::Put, "/scim/v2/Users/" + id, token, &body);
        REQUIRE(isScim(response, 200));
        CHECK(document(response)["displayName"].asString() == "Replaced coverage user");
        auto patch = singlePatch("replace", "displayName", "Patched coverage user");
        response = sendOnce(::drogon::Patch, "/scim/v2/Users/" + id, token, &patch);
        REQUIRE(isScim(response, 200));
        response = sendOnce(::drogon::Get, "/scim/v2/Users/" + id, token);
        REQUIRE(isScim(response, 200));
        CHECK(document(response)["displayName"].asString() == "Patched coverage user");
    }

    // #584: a meta.* sub-attribute filter evaluates against the SAME base
    // URL the serializer uses (no more silent empty match), and an attribute
    // path the server neither persists nor advertises answers 400
    // scimType: invalidPath instead of a silent empty ListResponse.
    response = sendOnce(::drogon::Get, "/scim/v2/Users", token, nullptr,
      {{"filter", "meta.location co \"/scim/v2/Users/" + userIds[0] + "\""},
       {"startIndex", "1"}, {"count", "5"}});
    REQUIRE(isScim(response, 200));
    value = document(response);
    CHECK(value["totalResults"].asUInt64() == 1U);
    REQUIRE(value["Resources"].size() == 1U);
    CHECK(value["Resources"][0]["id"].asString() == userIds[0]);

    response = sendOnce(::drogon::Get, "/scim/v2/Users", token, nullptr,
      {{"filter", "name.givenName eq \"Given\""}});
    REQUIRE(response != nullptr);
    CHECK(response->getStatusCode() == ::drogon::k400BadRequest);
    CHECK(document(response)["scimType"].asString() == "invalidPath");

    Json::Value group(Json::objectValue);
    group["schemas"].append("urn:ietf:params:scim:schemas:core:2.0:Group");
    group["displayName"] = "cov-group-" + suffix;
    group["externalId"] = "cov-group-" + suffix;
    group["members"] = oneMember(userIds[0]);
    response = owned.create("Groups", group);
    REQUIRE(isScim(response, 201));
    const auto groupId = owned.resources.back().id;
    REQUIRE(!groupId.empty());
    const std::string groupPath = "/scim/v2/Groups/" + groupId;
    CHECK(response->getHeader("location") == issuer + groupPath);
    CHECK(document(response)["members"].isArray());
    CHECK(document(response)["members"].size() == 1U);
    CHECK(referenceIds(document(response)["members"]) == std::set<std::string>{userIds[0]});
    response = sendOnce(::drogon::Get, "/scim/v2/Users/" + userIds[0], token);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["groups"].isArray());
    CHECK(document(response)["groups"].size() == 1U);
    CHECK(referenceIds(document(response)["groups"]) == std::set<std::string>{groupId});
    response = sendOnce(::drogon::Get, "/scim/v2/Groups", token, nullptr,
      {{"filter", "externalId eq \"" + group["externalId"].asString() + "\""}});
    REQUIRE(isScim(response, 200));
    REQUIRE(document(response)["Resources"].size() == 1U);
    CHECK(document(response)["Resources"][0]["id"].asString() == groupId);

    group["members"] = oneMember(userIds[1]);
    response = sendOnce(::drogon::Put, groupPath, token, &group);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["members"].isArray());
    CHECK(document(response)["members"].size() == 1U);
    CHECK(referenceIds(document(response)["members"]) == std::set<std::string>{userIds[1]});
    auto invalid = group;
    invalid["displayName"] = "must-not-persist-" + suffix;
    invalid["externalId"] = "must-not-persist-" + suffix;
    invalid["members"] = oneMember(uuidGenerator.generate());
    response = sendOnce(::drogon::Put, groupPath, token, &invalid);
    REQUIRE(isScim(response, 400));
    CHECK(document(response)["scimType"].asString() == "invalidValue");
    response = sendOnce(::drogon::Get, groupPath, token);
    REQUIRE(isScim(response, 200));
    value = document(response);
    CHECK(value["displayName"] == group["displayName"]);
    CHECK(value["externalId"] == group["externalId"]);
    CHECK(value["members"].isArray());
    CHECK(value["members"].size() == 1U);
    CHECK(referenceIds(value["members"]) == std::set<std::string>{userIds[1]});

    auto patch = singlePatch("add", "members", oneMember(userIds[0]));
    response = sendOnce(::drogon::Patch, groupPath, token, &patch);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["members"].isArray());
    CHECK(document(response)["members"].size() == 2U);
    CHECK(referenceIds(document(response)["members"]) == (std::set<std::string>{userIds[0], userIds[1]}));
    patch = singlePatch("remove", "members[value eq \"" + userIds[1] + "\"]", Json::Value());
    response = sendOnce(::drogon::Patch, groupPath, token, &patch);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["members"].isArray());
    CHECK(document(response)["members"].size() == 1U);
    CHECK(referenceIds(document(response)["members"]) == std::set<std::string>{userIds[0]});
    patch = singlePatch("remove", "members", Json::Value());
    response = sendOnce(::drogon::Patch, groupPath, token, &patch);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["members"].isArray());
    CHECK(document(response)["members"].empty());
    response = sendOnce(::drogon::Get, "/scim/v2/Users/" + userIds[0], token);
    REQUIRE(isScim(response, 200));
    CHECK(document(response)["groups"].isArray());
    CHECK(document(response)["groups"].empty());

    patch = singlePatch("replace", "active", false);
    response = sendOnce(::drogon::Patch, "/scim/v2/Users/" + userIds[0], token, &patch);
    REQUIRE(isScim(response, 200));
    response = sendOnce(::drogon::Get, "/scim/v2/Users/" + userIds[0], token);
    REQUIRE(isScim(response, 200));
    CHECK(!document(response)["active"].asBool());
    response = owned.remove(2);
    REQUIRE(response != nullptr);
    CHECK(response->getStatusCode() == ::drogon::k204NoContent);
    response = sendOnce(::drogon::Get, groupPath, token);
    REQUIRE(isScim(response, 404));
    CHECK(document(response)["status"].asString() == "404");
    for (size_t i = 0; i < userIds.size(); ++i)
    {
        response = owned.remove(i);
        REQUIRE(response != nullptr);
        CHECK(response->getStatusCode() == ::drogon::k204NoContent);
        response = sendOnce(::drogon::Get, "/scim/v2/Users/" + userIds[i], token);
        REQUIRE(isScim(response, 404));
    }
    for (const auto &resource : owned.resources) CHECK(resource.removed);
    std::cout << "[scim-coverage] PostgreSQL owned lifecycle completed and cleanup confirmed\n";
}
