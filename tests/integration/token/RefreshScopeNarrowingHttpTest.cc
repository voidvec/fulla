#include "../../common/HttpTestClient.h"

#include <fulla/drogon/adapters/OpenSslCryptoProvider.h>
#include <fulla/oauth2/protocol/TokenCrypto.h>
#include <fulla/storage/postgres/PostgresTokenRepository.h>
#include <fulla/storage/postgres/models/Users.h>
#include <fulla/storage/postgres/models/Oauth2Clients.h>
#include <fulla/storage/postgres/models/Oauth2AccessTokens.h>
#include <fulla/storage/postgres/models/Oauth2RefreshTokens.h>
#include <drogon/orm/Mapper.h>
#include <drogon/drogon_test.h>

#include <atomic>
#include <future>
#include <iostream>
#include <set>

namespace
{
using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;
using fulla::oauth2::model::OAuth2AccessToken;
using fulla::oauth2::model::OAuth2RefreshToken;
using Repo = fulla::storage::postgres::PostgresTokenRepository;
using Rows = std::vector<Oauth2RefreshTokens>;

// Tests run on the main thread; only the I/O loop executes Mapper callbacks.
template <typename T, typename Op>
std::optional<T> awaitOwned(Op op)
{
    auto promise = std::make_shared<std::promise<std::optional<T>>>();
    auto future = promise->get_future();
    auto once = std::make_shared<std::atomic<bool>>(false);
    auto sharedCb =
      std::make_shared<std::function<void(std::optional<T>)>>([promise,
                                                               once](std::optional<T> value) {
          if (!once->exchange(true))
              promise->set_value(std::move(value));
      });
    try
    {
        op(sharedCb);
    }
    catch (const std::exception &)
    {
        (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        (*sharedCb)(std::nullopt);
    }
    if (future.wait_for(std::chrono::duration<double>(fulla::test::http::fullaTestHttpTimeout())) !=
        std::future_status::ready)
        return std::nullopt;
    return future.get();
}

template <typename Model>
std::optional<std::vector<Model>> ownedRows(const DbClientPtr &db, Criteria criteria)
{
    return awaitOwned<std::vector<Model>>([db, criteria](auto sharedCb) {
        try
        {
            Mapper<Model> mapper(db);
            mapper.findBy(
              criteria,
              [sharedCb](const std::vector<Model> &rows) { (*sharedCb)(rows); },
              [sharedCb](const DrogonDbException &) { (*sharedCb)(std::nullopt); }
            );
        }
        catch (const std::exception &)
        {
            (*sharedCb)(std::nullopt);
        }
        catch (...)
        {
            (*sharedCb)(std::nullopt);
        }
    });
}

template <typename Model>
bool deleteOwnedRows(const DbClientPtr &db, Criteria criteria)
{
    const auto result = awaitOwned<bool>([db, criteria](auto sharedCb) {
        try
        {
            Mapper<Model> mapper(db);
            mapper.deleteBy(
              criteria,
              [sharedCb](std::size_t) { (*sharedCb)(true); },
              [sharedCb](const DrogonDbException &) { (*sharedCb)(std::nullopt); }
            );
        }
        catch (const std::exception &)
        {
            (*sharedCb)(std::nullopt);
        }
        catch (...)
        {
            (*sharedCb)(std::nullopt);
        }
    });
    return result.value_or(false);
}

::drogon::HttpResponsePtr sendOnce(
  ::drogon::HttpMethod method,
  const std::string &path,
  const std::string &body,
  ::drogon::ContentType type,
  const std::string &authorization
)
{
    auto request = ::drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(path);
    request->setContentTypeCode(type);
    request->setBody(body);
    if (!authorization.empty())
        request->addHeader("Authorization", authorization);
    auto client = ::drogon::HttpClient::newHttpClient(
      fulla::test::http::kTestBaseUrl, ::drogon::app().getLoop()
    );
    const auto response = client->sendRequest(request, fulla::test::http::fullaTestHttpTimeout());
    return response.first == ::drogon::ReqResult::Ok ? response.second : nullptr;
}

struct ScopeHttpFixture
{
    ::OAuth2Plugin *plugin;
    DbClientPtr db;
    std::shared_ptr<Repo> repo;
    const std::string nonce = ::drogon::utils::getUuid();
    const std::string username = "r1-" + nonce;
    const std::string email = username + "@example.test";
    const std::string clientName = "r1-scope-" + nonce;
    const std::string redirect = "http://127.0.0.1:9999/" + nonce;
    const std::string adminFamily = "r1-admin-" + nonce;
    const std::string family = "r1-user-" + nonce;
    std::string clientId;
    std::string clientSecret;
    std::string adminToken;
    std::string originalRefresh;
    std::string userId;
    std::string publicSubject;
    bool pendingUser = false;
    bool pendingClient = false;
    bool unknownPair = false;
    bool adminSaved = false;
    bool businessSaved = false;
    bool cleaned = false;
    bool cleanupResult = false;
    std::string stage = "bootstrap";
    std::set<std::string> adminAccessHashes;
    std::set<std::string> accessHashes;
    fulla::drogon::adapters::OpenSslCryptoProvider crypto;
    const std::string originalScope = "profile openid email";

    ScopeHttpFixture(::OAuth2Plugin *configuredPlugin, DbClientPtr database)
        : plugin(configuredPlugin), db(std::move(database)), repo(std::make_shared<Repo>())
    {
        repo->initFromConfig(Json::Value());
    }

    ~ScopeHttpFixture() noexcept
    {
        if (!cleaned)
            cleanup();
    }

    std::string hash(const std::string &raw)
    {
        return fulla::oauth2::protocol::hashToken(crypto, raw);
    }

    bool seed(
      const std::string &client,
      const std::string &subject,
      const std::string &scope,
      const std::string &familyId,
      std::string &rawAccess,
      std::string &rawRefresh,
      std::set<std::string> &known
    )
    {
        rawAccess = "r1-at-" + ::drogon::utils::getUuid();
        rawRefresh = "r1-rt-" + ::drogon::utils::getUuid();
        OAuth2AccessToken at;
        at.token = hash(rawAccess);
        at.clientId = client;
        at.userId = subject;
        at.scope = scope;
        at.issuedAt = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()
        )
                        .count();
        at.expiresAt = at.issuedAt + 600;
        at.issuer = plugin->getIssuer();
        at.audience = client;
        OAuth2RefreshToken rt;
        rt.token = hash(rawRefresh);
        rt.accessToken = at.token;
        rt.clientId = client;
        rt.userId = subject;
        rt.scope = scope;
        rt.expiresAt = at.expiresAt;
        rt.familyId = familyId;
        known.insert(at.token);
        const auto saved = awaitOwned<bool>([this, at, rt](auto sharedCb) {
            plugin->saveTokenPair(at, rt, [sharedCb](bool ok) { (*sharedCb)(ok); });
        });
        if (!saved || !*saved)
        {
            unknownPair = true;
            return false;
        }
        return true;
    }

    ::drogon::HttpResponsePtr adminRequest(
      ::drogon::HttpMethod method,
      const std::string &path,
      const Json::Value &body = Json::Value()
    )
    {
        return sendOnce(
          method,
          path,
          body.isNull() ? "" : Json::writeString(Json::StreamWriterBuilder(), body),
          ::drogon::CT_APPLICATION_JSON,
          "Bearer " + adminToken
        );
    }

    bool setup()
    {
        const auto admins = ownedRows<Users>(
          db,
          Criteria(Users::Cols::_username, CompareOperator::EQ, "admin") &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull)
        );
        if (!admins || admins->size() != 1 || admins->front().getValueOfPublicSub().empty())
            return false;
        std::string adminRefresh;
        if (!seed(
              fulla::test::http::kAdminClientId,
              admins->front().getValueOfPublicSub(),
              "admin",
              adminFamily,
              adminToken,
              adminRefresh,
              adminAccessHashes
            ))
            return false;
        adminSaved = true;
        stage = "create-user";
        Json::Value user;
        user["username"] = username;
        user["email"] = email;
        user["password"] = "Fixture-Aa1!" + nonce;
        user["roles"] = Json::Value(Json::arrayValue);
        user["roles"].append("user");
        pendingUser = true;
        auto response = adminRequest(::drogon::Post, "/api/admin/users", user);
        Json::Value body;
        if (!response || response->getStatusCode() != ::drogon::k201Created ||
            !fulla::test::http::parseJsonBody(response, body) || !body["user"]["id"].isInt())
            return false;
        userId = std::to_string(body["user"]["id"].asInt());
        const auto ownedUser = ownedRows<Users>(
          db,
          Criteria(Users::Cols::_id, CompareOperator::EQ, std::stoi(userId)) &&
            Criteria(Users::Cols::_username, CompareOperator::EQ, username) &&
            Criteria(Users::Cols::_email, CompareOperator::EQ, email)
        );
        if (!ownedUser || ownedUser->size() != 1 ||
            ownedUser->front().getValueOfPublicSub().empty())
            return false;
        publicSubject = ownedUser->front().getValueOfPublicSub();
        pendingUser = false;
        stage = "create-client";
        Json::Value client;
        client["name"] = clientName;
        client["redirect_uris"] = redirect;
        client["allowed_grant_types"] = "authorization_code,refresh_token";
        client["client_type"] = "CONFIDENTIAL";
        client["token_endpoint_auth_method"] = "client_secret_basic";
        pendingClient = true;
        response = adminRequest(::drogon::Post, "/api/admin/clients", client);
        if (!response || response->getStatusCode() != ::drogon::k201Created ||
            !fulla::test::http::parseJsonBody(response, body) || !body["client_id"].isString() ||
            !body["client_secret"].isString())
            return false;
        clientId = body["client_id"].asString();
        clientSecret = body["client_secret"].asString();
        if (clientId.empty() || clientSecret.empty())
            return false;
        const auto ownedClient = ownedRows<Oauth2Clients>(
          db,
          Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::EQ, clientId) &&
            Criteria(Oauth2Clients::Cols::_name, CompareOperator::EQ, clientName) &&
            Criteria(Oauth2Clients::Cols::_redirect_uris, CompareOperator::EQ, redirect)
        );
        if (!ownedClient || ownedClient->size() != 1)
            return false;
        pendingClient = false;
        stage = "seed-business";
        std::string firstAccess;
        if (!seed(
              clientId, userId, originalScope, family, firstAccess, originalRefresh, accessHashes
            ))
            return false;
        businessSaved = true;
        stage = "refresh";
        return true;
    }

    std::string basic(bool valid = true) const
    {
        const auto credentials = clientId + ":" + (valid ? clientSecret : "wrong-secret");
        return "Basic " + ::drogon::utils::base64Encode(credentials);
    }

    ::drogon::HttpResponsePtr refresh(
      const std::string &raw,
      const std::string &extra,
      const std::string &query = "",
      bool validClient = true
    )
    {
        return sendOnce(
          ::drogon::Post,
          "/oauth2/token" + query,
          "grant_type=refresh_token&refresh_token=" + ::drogon::utils::urlEncodeComponent(raw) +
            extra,
          ::drogon::CT_APPLICATION_X_FORM,
          basic(validClient)
        );
    }

    bool observeRotation(const Json::Value &response, const std::string &expectedScope, bool echo)
    {
        if (!response["access_token"].isString() || !response["refresh_token"].isString() ||
            response.isMember("scope") != echo)
            return false;
        if (echo && response["scope"].asString() != expectedScope)
            return false;
        const auto raw = response["access_token"].asString();
        accessHashes.insert(hash(raw));
        const auto introspection = sendOnce(
          ::drogon::Post,
          "/oauth2/introspect",
          "token=" + ::drogon::utils::urlEncodeComponent(raw),
          ::drogon::CT_APPLICATION_X_FORM,
          basic()
        );
        Json::Value info;
        if (!introspection || introspection->getStatusCode() != ::drogon::k200OK ||
            !fulla::test::http::parseJsonBody(introspection, info) || !info["active"].asBool() ||
            info["scope"].asString() != expectedScope || info["sub"].asString() != publicSubject)
            return false;
        const auto rtHash = hash(response["refresh_token"].asString());
        const auto stored =
          awaitOwned<fulla::oauth2::repository::RefreshTokenResult>([this, rtHash](auto sharedCb) {
              repo->inspectRefreshToken(rtHash, clientId, [sharedCb](auto value) {
                  (*sharedCb)(std::move(value));
              });
          });
        return stored && stored->status == fulla::oauth2::repository::RefreshTokenStatus::Ready &&
               stored->token && stored->token->scope == originalScope &&
               stored->token->clientId == clientId && stored->token->familyId == family &&
               stored->token->userId == publicSubject;
    }

    bool retireFamily(
      const std::string &familyId,
      const std::string &client,
      std::set<std::string> known
    )
    {
        const auto revoked = awaitOwned<bool>([this, familyId](auto sharedCb) {
            repo->revokeTokenFamilyChecked(familyId, [sharedCb](bool ok) { (*sharedCb)(ok); });
        });
        if (!revoked.value_or(false))
            return false;
        const auto filter =
          Criteria(Oauth2RefreshTokens::Cols::_family_id, CompareOperator::EQ, familyId) &&
          Criteria(Oauth2RefreshTokens::Cols::_client_id, CompareOperator::EQ, client);
        // Read the whole owned family before filtering so a wrong binding fails closed.
        const auto rows = ownedRows<Oauth2RefreshTokens>(
          db, Criteria(Oauth2RefreshTokens::Cols::_family_id, CompareOperator::EQ, familyId)
        );
        if (!rows)
            return false;
        for (const auto &row : *rows)
        {
            if (row.getValueOfClientId() != client)
                return false;
            known.insert(row.getValueOfAccessToken());
        }
        auto transactionResult = awaitOwned<std::shared_ptr<Transaction>>([this](auto sharedCb) {
            db->newTransactionAsync([sharedCb](const std::shared_ptr<Transaction> &txn) {
                (*sharedCb)(txn);
            });
        });
        if (!transactionResult || !*transactionResult)
            return false;
        auto transaction = std::move(*transactionResult);
        transactionResult.reset();
        auto committed = std::make_shared<std::promise<bool>>();
        auto future = committed->get_future();
        transaction->setCommitCallback([committed](bool ok) { committed->set_value(ok); });
        const std::vector<std::string> hashes(known.begin(), known.end());
        const auto accessFilter =
          Criteria(Oauth2AccessTokens::Cols::_token, CompareOperator::In, hashes) &&
          Criteria(Oauth2AccessTokens::Cols::_client_id, CompareOperator::EQ, client);
        const bool removed = deleteOwnedRows<Oauth2RefreshTokens>(transaction, filter) &&
                             deleteOwnedRows<Oauth2AccessTokens>(transaction, accessFilter);
        if (!removed)
            transaction->rollback();
        transaction.reset();
        if (!removed ||
            future.wait_for(
              std::chrono::duration<double>(fulla::test::http::fullaTestHttpTimeout())
            ) != std::future_status::ready ||
            !future.get())
            return false;
        const auto remainingRefresh = ownedRows<Oauth2RefreshTokens>(db, filter);
        const auto remainingAccess = ownedRows<Oauth2AccessTokens>(db, accessFilter);
        return remainingRefresh && remainingRefresh->empty() && remainingAccess &&
               remainingAccess->empty();
    }

    void reportCleanupFailure() const noexcept
    {
        try
        {
            std::cerr << "[r1-scope] cleanup UNKNOWN/failed stage=" << stage << " family=" << family
                      << " client=" << clientId << " user=" << userId << '\n';
        }
        catch (...)
        {
        }
    }

    bool cleanup() noexcept
    {
        try
        {
            return cleanupOnce();
        }
        catch (...)
        {
            cleaned = true;
            cleanupResult = false;
            reportCleanupFailure();
            return false;
        }
    }

    bool cleanupOnce()
    {
        if (cleaned)
            return cleanupResult;
        cleaned = true;
        bool ok = !unknownPair;
        if (pendingUser)
        {
            const auto rows = ownedRows<Users>(
              db,
              Criteria(Users::Cols::_username, CompareOperator::EQ, username) &&
                Criteria(Users::Cols::_email, CompareOperator::EQ, email)
            );
            if (rows && rows->size() == 1)
                userId = std::to_string(rows->front().getValueOfId());
            else
            {
                userId.clear();
                ok = false;
            }
        }
        if (pendingClient)
        {
            const auto rows = ownedRows<Oauth2Clients>(
              db,
              Criteria(Oauth2Clients::Cols::_name, CompareOperator::EQ, clientName) &&
                Criteria(Oauth2Clients::Cols::_redirect_uris, CompareOperator::EQ, redirect)
            );
            if (rows && rows->size() == 1)
                clientId = rows->front().getValueOfClientId();
            else
            {
                clientId.clear();
                ok = false;
            }
        }
        bool businessRetired = !businessSaved;
        if (businessSaved)
            businessRetired = retireFamily(family, clientId, accessHashes);
        ok = businessRetired && ok;
        if (!unknownPair && businessRetired && !clientId.empty())
        {
            auto removed = adminRequest(::drogon::Delete, "/api/admin/clients/" + clientId);
            auto absent = adminRequest(::drogon::Get, "/api/admin/clients/" + clientId);
            ok = removed && removed->getStatusCode() == ::drogon::k200OK && absent &&
                 absent->getStatusCode() == ::drogon::k404NotFound && ok;
        }
        if (!unknownPair && businessRetired && !userId.empty())
        {
            auto removed = adminRequest(::drogon::Delete, "/api/admin/users/" + userId);
            Json::Value result;
            const bool retired = removed && removed->getStatusCode() == ::drogon::k200OK &&
                                 fulla::test::http::parseJsonBody(removed, result) &&
                                 result["tokens_revoked"].isBool() &&
                                 result["tokens_revoked"].asBool();
            auto absent = adminRequest(::drogon::Get, "/api/admin/users/" + userId);
            ok = retired && absent && absent->getStatusCode() == ::drogon::k404NotFound && ok;
        }
        if (adminSaved)
            ok =
              retireFamily(adminFamily, fulla::test::http::kAdminClientId, adminAccessHashes) && ok;
        cleanupResult = ok;
        if (!ok)
            reportCleanupFailure();
        return ok;
    }
};
}  // namespace

DROGON_TEST(Integration_P0_RefreshScope_Postgres_HttpNarrowingPreservesGrantAndReplay)
{
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    REQUIRE(plugin != nullptr);
    if (plugin->getStorageType() == "memory")
    {
        std::cout << "[r1-scope] PG HTTP fixture skipped: memory configuration\n";
        return;
    }
    REQUIRE(plugin->getStorageType() == "postgres");
    auto db = ::drogon::app().getDbClient();
    REQUIRE(db != nullptr);
    ScopeHttpFixture fixture(plugin, db);
    REQUIRE(fixture.setup());
    Json::Value body;
    for (const auto &bad :
         {"&scope=admin",
          "&scope=profile%20admin",
          "&scope=%20profile",
          "&scope=profile%20%20email",
          "&scope=profile%09",
          "&scope=%00",
          "&scope=profile&scope=profile",
          "&scope=%xx"})
    {
        auto response = fixture.refresh(fixture.originalRefresh, bad);
        REQUIRE(response != nullptr);
        CHECK(response->getStatusCode() == ::drogon::k400BadRequest);
        REQUIRE(fulla::test::http::parseJsonBody(response, body));
        const std::string expected =
          std::string(bad).find("&scope=profile&scope") != std::string::npos ||
              std::string(bad).find("%xx") != std::string::npos
            ? "invalid_request"
            : "invalid_scope";
        CHECK(body["error"].asString() == expected);
    }
    auto response = fixture.refresh(fixture.originalRefresh, "&scope=" + std::string(257, 'a'));
    REQUIRE(response != nullptr);
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    CHECK(body["error"].asString() == "invalid_scope");
    response = fixture.refresh(fixture.originalRefresh, "&scope=profile&scope=email", "", false);
    REQUIRE(response != nullptr);
    CHECK(response->getStatusCode() == ::drogon::k401Unauthorized);
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    CHECK(body["error"].asString() == "invalid_client");
    std::string current = fixture.originalRefresh;
    const std::vector<std::pair<std::string, std::string>> steps{
      {"&scope=", fixture.originalScope},
      {"&scope=profile%20profile", "profile"},
      {"&scope=email%20openid", "email openid"},
      {"", fixture.originalScope}
    };
    std::string latestAccess;
    for (std::size_t i = 0; i < steps.size(); ++i)
    {
        response = fixture.refresh(current, steps[i].first);
        REQUIRE(response != nullptr);
        REQUIRE(response->getStatusCode() == ::drogon::k200OK);
        REQUIRE(fulla::test::http::parseJsonBody(response, body));
        CHECK(response->getHeader("Cache-Control") == "no-store");
        CHECK(response->getHeader("Pragma") == "no-cache");
        REQUIRE(fixture.observeRotation(body, steps[i].second, i == 1 || i == 2));
        if (i == 1)
            CHECK(!body.isMember("id_token"));
        current = body["refresh_token"].asString();
        latestAccess = body["access_token"].asString();
    }
    response = fixture.refresh(current, "", "?scope=email");
    REQUIRE(response != nullptr);
    REQUIRE(response->getStatusCode() == ::drogon::k200OK);
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    REQUIRE(fixture.observeRotation(body, "email", true));
    latestAccess = body["access_token"].asString();
    response = fixture.refresh(fixture.originalRefresh, "&scope=admin");
    REQUIRE(response != nullptr);
    REQUIRE(fulla::test::http::parseJsonBody(response, body));
    CHECK(body["error"].asString() == "invalid_grant");
    // Family revocation is authoritative; existing caches converge within their TTL.
    const auto revoked = ownedRows<Oauth2AccessTokens>(
      fixture.db,
      Criteria(Oauth2AccessTokens::Cols::_token, CompareOperator::EQ, fixture.hash(latestAccess)) &&
        Criteria(Oauth2AccessTokens::Cols::_client_id, CompareOperator::EQ, fixture.clientId)
    );
    REQUIRE(revoked.has_value());
    REQUIRE(revoked->size() == 1);
    CHECK(revoked->front().getValueOfRevoked());
    REQUIRE(fixture.cleanup());
    std::cout << "[r1-scope] PG HTTP fixture retired\n";
}
