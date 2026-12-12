#include "../src/controllers/PasswordLoginSessionState.h"
#include "../src/controllers/ForcedPasswordChangeSessionState.h"

#include "InProcessListenerGate.h"
#include "../src/controllers/SessionAuthority.h"
#include <fulla/common/testing/FakeClock.h>
#include <fulla/common/testing/FakeCryptoProvider.h>
#include <fulla/common/testing/FakeClock.h>
#include <fulla/drogon/utils/PasswordHasher.h>
#include <fulla/drogon/adapters/RedisSessionStateBridge.h>
#include <fulla/drogon/adapters/RedisSessionStore.h>
#include <fulla/drogon/controllers/ConsentContextController.h>
#include <fulla/drogon/controllers/MfaController.h>
#include <fulla/drogon/controllers/SessionController.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/identity/AuthService.h>
#include <fulla/identity/IMfaRepository.h>
#include <fulla/identity/MemorySessionStore.h>
#include <fulla/identity/MfaService.h>
#include <fulla/identity/TotpUtils.h>

#include <drogon/drogon.h>
#include <drogon/nosql/RedisException.h>
#include <gtest/gtest.h>

#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <future>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <vector>

namespace
{
namespace state = ::fulla::drogon::controllers::detail;

struct Capture
{
    std::promise<::drogon::SessionPtr> promise;
    std::function<void(::drogon::Session &)> action;
};

std::mutex captureMutex;
std::map<std::string, std::shared_ptr<Capture>> captures;
std::string baseUrl;

class SilentRedisClient : public ::drogon::nosql::RedisClient
{
  public:
    void execCommandAsync(
      ::drogon::nosql::RedisResultCallback &&resultCallback,
      ::drogon::nosql::RedisExceptionCallback &&exceptionCallback,
      std::string_view,
      ...
    ) noexcept override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callbacks_.push_back({std::move(resultCallback), std::move(exceptionCallback)});
    }

    void failAll()
    {
        std::vector<Callbacks> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            callbacks = std::move(callbacks_);
        }
        for (auto &callback : callbacks)
        {
            callback.exception(
              ::drogon::nosql::RedisException(
                ::drogon::nosql::RedisErrorCode::kConnectionBroken, "late test failure"
              )
            );
        }
    }

    std::shared_ptr<::drogon::nosql::RedisSubscriber> newSubscriber() noexcept override
    {
        return nullptr;
    }

    std::shared_ptr<::drogon::nosql::RedisTransaction> newTransaction() noexcept(false) override
    {
        throw ::drogon::nosql::RedisException(
          ::drogon::nosql::RedisErrorCode::kConnectionBroken, "test fault injection"
        );
    }

    void newTransactionAsync(
      const std::function<void(const std::shared_ptr<::drogon::nosql::RedisTransaction> &)>
        &callback
    ) override
    {
        callback(nullptr);
    }

    void setTimeout(double) override
    {
    }

    void closeAll() override
    {
    }

  private:
    struct Callbacks
    {
        ::drogon::nosql::RedisResultCallback result;
        ::drogon::nosql::RedisExceptionCallback exception;
    };

    std::mutex mutex_;
    std::vector<Callbacks> callbacks_;
};

int64_t currentSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

class ControlledSessionStore : public ::fulla::identity::ISessionStore
{
  public:
    ControlledSessionStore()
        : memory_(std::make_shared<::fulla::identity::MemorySessionStore>(
            std::static_pointer_cast<::fulla::common::ports::IClock>(
              std::make_shared<::fulla::common::testing::FakeClock>(currentSeconds()))))
    {
    }

    void put(
      const ::fulla::identity::SessionRecord &record,
      int64_t ttlSeconds,
      StatusCallback &&cb
    ) override
    {
        ++putCalls;
        lastPutSessionId = record.sessionId;
        if (putStatus != ::fulla::identity::SessionStoreStatus::Ok)
        {
            cb(putStatus);
            return;
        }
        memory_->put(record, ttlSeconds, std::move(cb));
    }
    void get(const std::string &sessionId, FindCallback &&cb) override
    {
        memory_->get(sessionId, std::move(cb));
    }
    void touch(
      const std::string &sessionId,
      int64_t lastSeenAt,
      int64_t newExpiresAt,
      StatusCallback &&cb
    ) override
    {
        memory_->touch(sessionId, lastSeenAt, newExpiresAt, std::move(cb));
    }
    void listByUser(const std::string &publicSub, ListCallback &&cb) override
    {
        memory_->listByUser(publicSub, std::move(cb));
    }
    void revoke(const std::string &sessionId, StatusCallback &&cb) override
    {
        memory_->revoke(sessionId, std::move(cb));
    }
    void revokeForUser(
      const std::string &publicSub,
      const std::string &sessionId,
      StatusCallback &&cb
    ) override
    {
        memory_->revokeForUser(publicSub, sessionId, std::move(cb));
    }
    void revokeAllForUser(
      const std::string &publicSub,
      const std::string &sessionId,
      RevokeCountCallback &&cb
    ) override
    {
        memory_->revokeAllForUser(publicSub, sessionId, std::move(cb));
    }

    ::fulla::identity::SessionStoreStatus putStatus =
      ::fulla::identity::SessionStoreStatus::Ok;
    std::atomic<int> putCalls{0};
    std::string lastPutSessionId;

  private:
    std::shared_ptr<::fulla::identity::MemorySessionStore> memory_;
};

class TestUserRepository : public ::fulla::identity::IUserRepository
{
  public:
    TestUserRepository()
    {
        user_.id = 42;
        user_.username = "alice";
        user_.email = "alice@example.test";
        user_.passwordHash =
          ::fulla::common::utils::PasswordHasher::hash("correct horse battery staple");
        user_.publicSub = "public-42";
        user_.emailVerified = true;
    }

    void findByEmail(
      const std::string &email,
      std::function<void(std::optional<::fulla::identity::UserData>)> &&cb
    ) override
    {
        cb(email == user_.email ? std::optional<::fulla::identity::UserData>(user_)
                                : std::nullopt);
    }
    void findByUsername(
      const std::string &username,
      std::function<void(std::optional<::fulla::identity::UserData>)> &&cb
    ) override
    {
        cb(username == user_.username ? std::optional<::fulla::identity::UserData>(user_)
                                      : std::nullopt);
    }
    void findById(
      int32_t userId,
      std::function<void(std::optional<::fulla::identity::UserData>)> &&cb
    ) override
    {
        cb(userId == user_.id ? std::optional<::fulla::identity::UserData>(user_)
                              : std::nullopt);
    }
    void findByPublicSub(
      const std::string &publicSub,
      std::function<void(std::optional<::fulla::identity::UserData>)> &&cb
    ) override
    {
        cb(publicSub == user_.publicSub
             ? std::optional<::fulla::identity::UserData>(user_)
             : std::nullopt);
    }
    void create(
      const ::fulla::identity::UserData &,
      std::function<void(std::optional<int32_t>, std::string)> &&cb
    ) override
    {
        cb(std::nullopt, "INTERNAL_ERROR");
    }
    void updatePasswordHash(int32_t, const std::string &, std::function<void(bool)> &&cb) override
    {
        cb(false);
    }
    void resetFailedLogins(int32_t, std::function<void(bool)> &&cb) override
    {
        cb(false);
    }
    void incrementFailedLogins(int32_t, std::function<void(bool)> &&cb) override
    {
        cb(false);
    }
    void getUserInfoWithRoles(
      int32_t,
      std::function<void(std::optional<Json::Value>)> &&cb
    ) override
    {
        cb(std::nullopt);
    }

  private:
    ::fulla::identity::UserData user_{};
};

class TestMfaRepository : public ::fulla::identity::IMfaRepository
{
  public:
    void getMfaData(int32_t userId, MfaDataCallback &&cb) override
    {
        auto found = data.find(userId);
        cb(found == data.end() ? std::nullopt
                               : std::optional<::fulla::identity::MfaData>(found->second));
    }
    void setSecret(int32_t userId, const std::string &secret, BoolCallback &&cb) override
    {
        data[userId].secret = secret;
        cb(true);
    }
    void enable(
      int32_t userId,
      const std::vector<std::string> &codes,
      BoolCallback &&cb
    ) override
    {
        data[userId].enabled = true;
        data[userId].hashedBackupCodes = codes;
        cb(true);
    }
    void disable(int32_t userId, BoolCallback &&cb) override
    {
        data[userId] = {};
        cb(true);
    }
    void setPendingBinding(
      int32_t userId,
      const std::string &clientId,
      const std::string &redirectUri,
      BoolCallback &&cb
    ) override
    {
        data[userId].pendingClientId = clientId;
        data[userId].pendingRedirectUri = redirectUri;
        cb(true);
    }
    void clearPendingBinding(int32_t userId, BoolCallback &&cb) override
    {
        data[userId].pendingClientId.clear();
        data[userId].pendingRedirectUri.clear();
        cb(true);
    }

    std::map<int32_t, ::fulla::identity::MfaData> data;
};

constexpr const char *kTestClient = "fulla-portal";
constexpr const char *kTestRedirect = "http://127.0.0.1:5173/callback";
constexpr const char *kTestVerifier =
  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
auto testCrypto = std::make_shared<::fulla::common::testing::FakeCryptoProvider>(390);
auto testClock = std::make_shared<::fulla::common::testing::FakeClock>();
auto testUsers = std::make_shared<TestUserRepository>();
auto testMfaRepo = std::make_shared<TestMfaRepository>();
auto testMfa = std::make_shared<::fulla::identity::MfaService>(
  testMfaRepo, testCrypto, testClock
);
auto testAuth = std::make_shared<::fulla::identity::AuthService>(
  testUsers, testCrypto, testClock
);

// Only this dedicated test executable registers the handlers. Sessions are
// created by the framework through its public HTTP API, without private access.
void captureSession(
  const ::drogon::HttpRequestPtr &request,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::shared_ptr<Capture> capture;
    {
        std::lock_guard<std::mutex> lock(captureMutex);
        auto found = captures.find(request->getHeader("X-C1a-Capture"));
        if (found != captures.end())
        {
            capture = found->second;
            captures.erase(found);
        }
    }
    if (!capture)
    {
        auto response = ::drogon::HttpResponse::newHttpResponse();
        response->setStatusCode(::drogon::k400BadRequest);
        callback(response);
        return;
    }
    auto response = ::drogon::HttpResponse::newHttpResponse();
    try
    {
        if (capture->action)
            capture->action(*request->session());
        capture->promise.set_value(request->session());
    }
    catch (...)
    {
        capture->promise.set_exception(std::current_exception());
        response->setStatusCode(::drogon::k500InternalServerError);
    }
    callback(response);
}

class SessionFixture
{
  public:
    SessionFixture()
        : client_(::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop()))
    {
        session = observe();
        if (!session || cookie_.empty())
            throw std::runtime_error("Framework did not create a session/cookie");
    }

    ::drogon::SessionPtr observe(std::function<void(::drogon::Session &)> action = {})
    {
        auto capture = std::make_shared<Capture>();
        auto future = capture->promise.get_future();
        capture->action = std::move(action);
        const auto nonce = ::drogon::utils::getUuid();
        {
            std::lock_guard<std::mutex> lock(captureMutex);
            captures.emplace(nonce, capture);
        }
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setMethod(::drogon::Get);
        request->setPath("/session");
        request->addHeader("X-C1a-Capture", nonce);
        if (!cookie_.empty())
            request->addHeader("Cookie", cookie_);
        const auto result = client_->sendRequest(request, 3.0);
        {
            std::lock_guard<std::mutex> lock(captureMutex);
            captures.erase(nonce);
        }
        if (
          result.first != ::drogon::ReqResult::Ok || !result.second ||
          result.second->getStatusCode() != ::drogon::k200OK ||
          future.wait_for(std::chrono::seconds(1)) != std::future_status::ready
        )
            throw std::runtime_error("Framework session capture failed");
        for (const auto &cookie : result.second->getCookies())
        {
            if (cookie.first == "JSESSIONID")
                cookie_ = cookie.first + "=" + cookie.second.value();
        }
        return future.get();
    }

    const std::string &cookie() const
    {
        return cookie_;
    }

    ::drogon::SessionPtr session;

  protected:
    ::drogon::HttpClientPtr client_;
    std::string cookie_;
};

class AuthenticationFixture : public SessionFixture
{
  public:
    AuthenticationFixture()
        : store(std::make_shared<ControlledSessionStore>())
    {
        cookie_ = cookie();
        auto sessionController =
          ::drogon::DrClassMap::getSingleInstance<::fulla::drogon::controllers::SessionController>();
        auto mfaController =
          ::drogon::DrClassMap::getSingleInstance<::fulla::drogon::controllers::MfaController>();
        if (!sessionController || !mfaController)
            throw std::runtime_error("Authentication controllers are not registered");
        sessionController->setPlugin(::drogon::app().getPlugin<::OAuth2Plugin>());
        sessionController->setIdentityAuthService(testAuth.get());
        sessionController->setSessionStore(store, 3600);
        mfaController->setPlugin(::drogon::app().getPlugin<::OAuth2Plugin>());
        mfaController->setMfaService(testMfa.get());
        mfaController->setUserRepository(testUsers.get());
        mfaController->setSessionStore(store, 3600);
    }

    ~AuthenticationFixture()
    {
        auto sessionController =
          ::drogon::DrClassMap::getSingleInstance<::fulla::drogon::controllers::SessionController>();
        auto mfaController =
          ::drogon::DrClassMap::getSingleInstance<::fulla::drogon::controllers::MfaController>();
        if (sessionController)
        {
            sessionController->setPlugin(nullptr);
            sessionController->setIdentityAuthService(nullptr);
            sessionController->setSessionStore(nullptr);
        }
        if (mfaController)
        {
            mfaController->setPlugin(nullptr);
            mfaController->setMfaService(nullptr);
            mfaController->setUserRepository(nullptr);
            mfaController->setSessionStore(nullptr);
        }
    }

    ::drogon::HttpResponsePtr login()
    {
        return post("/oauth2/login", [](Json::Value &json) {
            json["username"] = "alice";
            json["password"] = "correct horse battery staple";
            json["client_id"] = kTestClient;
            json["redirect_uri"] = kTestRedirect;
            json["code_challenge"] = kTestVerifier;
            json["code_challenge_method"] = "S256";
        });
    }

    ::drogon::HttpResponsePtr verifyMfa()
    {
        return post("/oauth2/mfa/verify", [](Json::Value &json) {
            json["mfa_token"] = "public-42";
            json["code"] = ::fulla::identity::totp::generateCode(
              "JBSWY3DPEHPK3PXP", testClock->nowSeconds());
            json["client_id"] = kTestClient;
            json["redirect_uri"] = kTestRedirect;
            json["code_verifier"] = kTestVerifier;
        });
    }

    std::shared_ptr<ControlledSessionStore> store;

  private:
    ::drogon::HttpResponsePtr post(
      const std::string &path,
      const std::function<void(Json::Value &)> &fill
    )
    {
        Json::Value json(Json::objectValue);
        fill(json);
        auto body = Json::FastWriter().write(json);
        auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setMethod(::drogon::Post);
        request->setPath(path + "?json=true");
        request->addHeader("Cookie", cookie());
        request->setContentTypeString("application/json");
        request->setBody(body);
        const auto result = client->sendRequest(request, 3.0);
        if (result.first == ::drogon::ReqResult::Ok)
        {
            for (const auto &cookieValue : result.second->getCookies())
            {
                if (cookieValue.first == "JSESSIONID")
                    cookie_ = cookieValue.first + "=" + cookieValue.second.value();
            }
        }
        return result.first == ::drogon::ReqResult::Ok ? result.second : nullptr;
    }
};

class ConsentContextFixture : public SessionFixture
{
  public:
    explicit ConsentContextFixture(std::shared_ptr<::fulla::identity::ISessionStore> store)
    {
        controller_ = ::drogon::DrClassMap::getSingleInstance<
          ::fulla::drogon::controllers::ConsentContextController>();
        if (!controller_)
            throw std::runtime_error("ConsentContextController is not registered");
        controller_->setSessionStore(std::move(store));
    }

    ~ConsentContextFixture()
    {
        controller_->setSessionStore(nullptr);
    }

    ::drogon::HttpResponsePtr context(const std::string &userId = "public-42")
    {
        auto client = ::drogon::HttpClient::newHttpClient(baseUrl, ::drogon::app().getLoop());
        auto request = ::drogon::HttpRequest::newHttpRequest();
        request->setMethod(::drogon::Get);
        request->setPath("/oauth2/consent/context");
        request->setParameter("user_id", userId);
        request->setParameter("client_id", "fulla-portal");
        request->setParameter("redirect_uri", "http://127.0.0.1:5173/callback");
        request->addHeader("Cookie", cookie());
        const auto result = client->sendRequest(request, 3.0);
        return result.first == ::drogon::ReqResult::Ok ? result.second : nullptr;
    }

  private:
    std::shared_ptr<::fulla::drogon::controllers::ConsentContextController> controller_;
};

void seedAuthenticatedSession(::drogon::Session &session, bool tracked)
{
    session.insert("userId", std::string("42"));
    session.insert("sub", std::string("public-42"));
    if (tracked)
        session.insert("tracked_in_store", true);
}

TEST(PasswordLoginSessionState, SubjectWritePreservesClaimsFlagsAndSessionId)
{
    SessionFixture fixture;
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([](::drogon::Session &session) {
        session.insert("userId", std::string("old-internal"));
        session.insert("sub", std::string("old-public"));
        session.insert("auth_time", int64_t{73});
        session.insert("amr", std::string("pwd mfa"));
        session.insert("mfa_pending", true);
        session.insert("must_change_password", true);
        state::setPasswordLoginSubject(session, int32_t{42}, "public-A");
    });
    EXPECT_EQ(observed, fixture.session);
    const auto &session = *observed;
    EXPECT_EQ(session.getOptional<std::string>("userId"), "42");
    EXPECT_EQ(session.getOptional<std::string>("sub"), "public-A");
    EXPECT_EQ(session.getOptional<int64_t>("auth_time"), 73);
    EXPECT_EQ(session.getOptional<std::string>("amr"), "pwd mfa");
    EXPECT_EQ(session.getOptional<bool>("mfa_pending"), true);
    EXPECT_EQ(session.getOptional<bool>("must_change_password"), true);
    EXPECT_EQ(fixture.cookie(), cookie);
}

TEST(PasswordLoginSessionState, EmptySessionGetsTypedValuesAndCookieRotation)
{
    SessionFixture fixture;
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([](::drogon::Session &session) {
        state::setPasswordLoginSubject(
          session, (std::numeric_limits<int32_t>::max)(), "public-not-internal"
        );
        state::setPasswordLoginClaimsAndRotate(session, int64_t{2147483799});
    });
    EXPECT_EQ(observed, fixture.session);
    auto &session = *observed;
    EXPECT_EQ(session.getOptional<std::string>("userId"), "2147483647");
    EXPECT_EQ(session.getOptional<std::string>("sub"), "public-not-internal");
    EXPECT_EQ(session.getOptional<int64_t>("auth_time"), int64_t{2147483799});
    EXPECT_EQ(session.getOptional<std::string>("amr"), "pwd");
    EXPECT_FALSE(session.find("mfa_pending"));
    EXPECT_FALSE(session.find("must_change_password"));
    EXPECT_NE(fixture.cookie(), cookie);
}

TEST(PasswordLoginSessionState, ReplacesMfaAccountAndPreservesAllUnownedKeys)
{
    SessionFixture fixture;
    const std::map<std::string, std::string> preserved{
      {"mfa_code_challenge", "old-S256-challenge"},
      {"mfa_code_challenge_method", "S256"},
      {"pending_consent_csrf_slots", "[{\"n\":\"first\",\"t\":17}]"},
      {"pending_org_context_slots", "[{\"s\":\"first\",\"o\":8,\"t\":17}]"},
      {"webauthn_auth_challenge", "independent-challenge"},
      {"unknown-sentinel", "keep-me"}
    };
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([preserved](::drogon::Session &session) {
        session.insert("userId", std::string("7"));
        session.insert("sub", std::string("public-A"));
        session.insert("auth_time", int64_t{12});
        session.insert("amr", std::string("pwd mfa"));
        session.insert("mfa_pending", true);
        session.insert("must_change_password", true);
        for (const auto &entry : preserved)
            session.insert(entry.first, entry.second);
        state::setPasswordLoginSubject(session, int32_t{9}, "public-B");
        state::setPasswordLoginClaimsAndRotate(session, int64_t{3456789012});
    });
    EXPECT_EQ(observed, fixture.session);
    auto &session = *observed;
    EXPECT_EQ(session.getOptional<std::string>("userId"), "9");
    EXPECT_EQ(session.getOptional<std::string>("sub"), "public-B");
    EXPECT_EQ(session.getOptional<int64_t>("auth_time"), int64_t{3456789012});
    EXPECT_EQ(session.getOptional<std::string>("amr"), "pwd");
    EXPECT_FALSE(session.find("mfa_pending"));
    EXPECT_FALSE(session.find("must_change_password"));
    for (const auto &entry : preserved)
        EXPECT_EQ(session.getOptional<std::string>(entry.first), entry.second);
    size_t count = 0;
    session.modify([&count](const ::drogon::Session::SessionMap &values) {
        count = values.size();
    });
    EXPECT_EQ(count, preserved.size() + 4);
    EXPECT_NE(fixture.cookie(), cookie);
}

TEST(AuthenticatedSessionCommit, LoginOkTracksFinalRotatedSessionAndRevokesOldRecord)
{
    AuthenticationFixture fixture;
    const auto oldSessionId = fixture.session->sessionId();
    ::fulla::identity::SessionRecord oldRecord;
    oldRecord.sessionId = oldSessionId;
    oldRecord.userId = "42";
    oldRecord.publicSub = "public-42";
    oldRecord.expiresAt = testClock->nowSeconds() + 3600;
    fixture.store->put(oldRecord, 3600, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });
    fixture.store->putCalls = 0;

    auto response = fixture.login();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k200OK);
    auto session = fixture.session;
    EXPECT_NE(session->sessionId(), oldSessionId);
    EXPECT_EQ(session->getOptional<bool>("tracked_in_store"), true);
    EXPECT_EQ(session->getOptional<std::string>("userId"), "42");
    EXPECT_EQ(session->getOptional<std::string>("sub"), "public-42");
    EXPECT_EQ(session->getOptional<std::string>("amr"), "pwd");
    EXPECT_GT(fixture.store->putCalls.load(), 0);
    const auto storeId = ::fulla::drogon::utils::sessionStoreId(session);
    EXPECT_FALSE(storeId.empty());
    EXPECT_NE(storeId, session->sessionId());
    EXPECT_EQ(fixture.store->lastPutSessionId, storeId);

    bool found = false;
    fixture.store->get(
      storeId,
      [&](::fulla::identity::SessionStoreStatus status,
          std::optional<::fulla::identity::SessionRecord> record) {
          EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
          ASSERT_TRUE(record.has_value());
          EXPECT_EQ(record->sessionId, storeId);
          EXPECT_EQ(record->userId, "42");
          EXPECT_EQ(record->publicSub, "public-42");
          EXPECT_EQ(record->amr, "pwd");
          found = record.has_value();
      });
    EXPECT_TRUE(found);
    found = true;
    fixture.store->get(
      oldSessionId,
      [&](::fulla::identity::SessionStoreStatus,
          std::optional<::fulla::identity::SessionRecord> record) {
          found = record.has_value();
      });
    EXPECT_FALSE(found);
}

TEST(AuthenticatedSessionCommit, LoginUnavailableReturns5xxWithoutAuthenticatedState)
{
    AuthenticationFixture fixture;
    fixture.store->putStatus = ::fulla::identity::SessionStoreStatus::Unavailable;

    auto response = fixture.login();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k500InternalServerError);
    ASSERT_TRUE(response->getJsonObject());
    EXPECT_EQ((*response->getJsonObject())["error"]["code"].asString(), "INTERNAL_ERROR");
    auto session = fixture.session;
    for (const auto *key :
         {"tracked_in_store", "session_store_id", "userId", "sub", "auth_time", "amr", "mfa_pending"})
    {
        EXPECT_FALSE(session->find(key)) << key;
    }
    EXPECT_EQ(fixture.store->putCalls.load(), 1);
    bool found = true;
    fixture.store->get(
      ::fulla::drogon::utils::sessionStoreId(session),
      [&](::fulla::identity::SessionStoreStatus, std::optional<::fulla::identity::SessionRecord> record) {
          found = record.has_value();
      });
    EXPECT_FALSE(found);
}

TEST(AuthenticatedSessionCommit, MfaUnavailableReturns5xxAndPreservesTransitionalState)
{
    AuthenticationFixture fixture;
    const int64_t passwordAuthTime = 1234567890;
    auto observed = fixture.observe([passwordAuthTime](::drogon::Session &session) {
        session.insert("userId", std::string("42"));
        session.insert("sub", std::string("public-42"));
        session.insert("auth_time", passwordAuthTime);
        session.insert("amr", std::string("pwd"));
        session.insert("mfa_pending", true);
        session.insert(
          "mfa_code_challenge",
          ::fulla::drogon::utils::computeCodeChallenge(kTestVerifier, "S256"));
        session.insert("mfa_code_challenge_method", std::string("S256"));
    });
    const auto challenge = observed->getOptional<std::string>("mfa_code_challenge");
    testMfaRepo->data[42].enabled = true;
    testMfaRepo->data[42].secret = "JBSWY3DPEHPK3PXP";
    testMfaRepo->data[42].pendingClientId = kTestClient;
    testMfaRepo->data[42].pendingRedirectUri = kTestRedirect;
    fixture.store->putStatus = ::fulla::identity::SessionStoreStatus::Unavailable;

    auto response = fixture.verifyMfa();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k500InternalServerError);
    ASSERT_TRUE(response->getJsonObject());
    EXPECT_EQ((*response->getJsonObject())["error"]["code"].asString(), "INTERNAL_ERROR");
    EXPECT_EQ(observed->getOptional<bool>("mfa_pending"), true);
    EXPECT_EQ(observed->getOptional<std::string>("amr"), "pwd");
    EXPECT_EQ(observed->getOptional<int64_t>("auth_time"), passwordAuthTime);
    EXPECT_EQ(observed->getOptional<std::string>("mfa_code_challenge"), challenge);
    EXPECT_EQ(observed->getOptional<std::string>("mfa_code_challenge_method"), "S256");
    EXPECT_FALSE(observed->find("tracked_in_store"));
    EXPECT_FALSE(observed->find("session_store_id"));
    EXPECT_EQ(fixture.store->putCalls.load(), 1);
}

TEST(PasswordLoginSessionState, ClearAuthenticationStateRemovesIdentityAndPreservesUnownedKeys)
{
    SessionFixture fixture;
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([](::drogon::Session &session) {
        session.insert("tracked_in_store", true);
        session.insert("session_store_id", std::string("store-42"));
        session.insert("userId", std::string("42"));
        session.insert("sub", std::string("public-42"));
        session.insert("auth_time", int64_t{1000});
        session.insert("amr", std::string("pwd"));
        session.insert("mfa_pending", true);
        session.insert("must_change_password", true);
        session.insert("mfa_code_challenge", std::string("challenge"));
        session.insert("mfa_code_challenge_method", std::string("S256"));
        session.insert("pending_consent_csrf_slots", std::string("consent-state"));
        state::clearPasswordLoginAuthenticationState(session);
    });
    for (const auto *key :
         {"tracked_in_store",
          "session_store_id",
          "userId",
          "sub",
          "auth_time",
          "amr",
          "mfa_pending",
          "must_change_password",
          "mfa_code_challenge",
          "mfa_code_challenge_method"})
    {
        EXPECT_FALSE(observed->find(key)) << key;
    }
    EXPECT_EQ(observed->getOptional<std::string>("pending_consent_csrf_slots"), "consent-state");
    EXPECT_EQ(fixture.cookie(), cookie);
}

TEST(PasswordLoginSessionState, SubjectKeepsFullSignedInternalIdAndPublicSubjectDistinct)
{
    SessionFixture fixture;
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([](::drogon::Session &session) {
        state::setPasswordLoginSubject(session, (std::numeric_limits<int32_t>::min)(), "public-A");
    });
    EXPECT_EQ(observed->getOptional<std::string>("userId"), "-2147483648");
    EXPECT_EQ(observed->getOptional<std::string>("sub"), "public-A");
    EXPECT_FALSE(observed->find("auth_time"));
    EXPECT_FALSE(observed->find("amr"));
    EXPECT_EQ(fixture.cookie(), cookie);
}

TEST(PasswordLoginSessionState, ClaimsKeepSubjectsAndFullSignedTimeRange)
{
    SessionFixture fixture;
    for (const auto time :
         {int64_t{0}, (std::numeric_limits<int64_t>::min)(), (std::numeric_limits<int64_t>::max)()})
    {
        const auto cookie = fixture.cookie();
        const auto observed = fixture.observe([time](::drogon::Session &session) {
            session.insert("userId", std::string("same-internal"));
            session.insert("sub", std::string("same-public"));
            session.erase("amr");
            session.insert("amr", std::string("pwd mfa"));
            session.insert("mfa_pending", true);
            session.insert("must_change_password", true);
            state::setPasswordLoginClaimsAndRotate(session, time);
        });
        EXPECT_EQ(observed, fixture.session);
        auto &session = *observed;
        EXPECT_EQ(session.getOptional<int64_t>("auth_time"), time);
        EXPECT_EQ(session.getOptional<std::string>("amr"), "pwd");
        EXPECT_EQ(session.getOptional<std::string>("userId"), "same-internal");
        EXPECT_EQ(session.getOptional<std::string>("sub"), "same-public");
        EXPECT_FALSE(session.find("mfa_pending"));
        EXPECT_FALSE(session.find("must_change_password"));
        EXPECT_NE(fixture.cookie(), cookie);
    }
}
constexpr std::array<const char *, 10> kForcedChangeKeys{{
  "must_change_password", "userId", "sub", "auth_time", "amr", "mfa_pending",
  "mfa_code_challenge", "mfa_code_challenge_method", "tracked_in_store", "session_store_id"
}};

TEST(ForcedPasswordChangeSessionState, ClearsAllAuthenticationKeysAndRotates)
{
    SessionFixture fixture;
    const auto cookie = fixture.cookie();
    const auto observed = fixture.observe([](::drogon::Session &session) {
        session.insert("must_change_password", true);
        session.insert("userId", std::string("41"));
        session.insert("sub", std::string("public-user"));
        session.insert("auth_time", int64_t{2147483799});
        session.insert("amr", std::string("pwd mfa"));
        session.insert("mfa_pending", true);
        session.insert("mfa_code_challenge", std::string("old-challenge"));
        session.insert("mfa_code_challenge_method", std::string("S256"));
        session.insert("tracked_in_store", true);
        session.insert("session_store_id", std::string("store-41"));
        state::clearForcedPasswordChangeSessionAndRotate(session);
    });
    EXPECT_EQ(observed, fixture.session);
    for (const auto *key : kForcedChangeKeys)
        EXPECT_FALSE(observed->find(key)) << key;
    EXPECT_NE(fixture.cookie(), cookie);
}

TEST(ForcedPasswordChangeSessionState, PreservesUnownedValuesAndTypes)
{
    SessionFixture fixture;
    const auto observed = fixture.observe([](::drogon::Session &session) {
        for (const auto *key : kForcedChangeKeys)
            session.insert(key, std::string("old-authentication"));
        session.insert("code_challenge", std::string("oauth-pkce"));
        session.insert("code_challenge_method", std::string("S256"));
        session.insert("pending_consent_csrf_slots", std::string("consent-state"));
        session.insert("pending_org_context_slots", std::string("org-state"));
        session.insert("webauthn_auth_challenge", std::string("webauthn-state"));
        session.insert("unknown-number", int64_t{2147483799});
        session.insert("unknown-flag", false);
        state::clearForcedPasswordChangeSessionAndRotate(session);
    });
    EXPECT_EQ(observed, fixture.session);
    for (const auto *key : kForcedChangeKeys)
        EXPECT_FALSE(observed->find(key)) << key;
    EXPECT_EQ(observed->getOptional<std::string>("code_challenge"), "oauth-pkce");
    EXPECT_EQ(observed->getOptional<std::string>("code_challenge_method"), "S256");
    EXPECT_EQ(observed->getOptional<std::string>("pending_consent_csrf_slots"), "consent-state");
    EXPECT_EQ(observed->getOptional<std::string>("pending_org_context_slots"), "org-state");
    EXPECT_EQ(observed->getOptional<std::string>("webauthn_auth_challenge"), "webauthn-state");
    EXPECT_EQ(observed->getOptional<int64_t>("unknown-number"), int64_t{2147483799});
    EXPECT_EQ(observed->getOptional<bool>("unknown-flag"), false);
    size_t count = 0;
    observed->modify([&count](const ::drogon::Session::SessionMap &values) {
        count = values.size();
    });
    EXPECT_EQ(count, size_t{7});
}

TEST(ForcedPasswordChangeSessionState, HandlesEmptyPartialAndDifferentlyTypedKeys)
{
    for (int scenario = 0; scenario < 3; ++scenario)
    {
        SessionFixture fixture;
        const auto cookie = fixture.cookie();
        const auto observed = fixture.observe([scenario](::drogon::Session &session) {
            if (scenario == 1)
            {
                session.insert("userId", false);
                session.insert("must_change_password", int64_t{3});
                session.insert("mfa_code_challenge_method", std::string("partial"));
            }
            else if (scenario == 2)
            {
                for (const auto *key : kForcedChangeKeys)
                    session.insert(key, int64_t{9});
            }
            state::clearForcedPasswordChangeSessionAndRotate(session);
        });
        EXPECT_EQ(observed, fixture.session);
        for (const auto *key : kForcedChangeKeys)
            EXPECT_FALSE(observed->find(key)) << key;
        size_t count = 0;
        observed->modify([&count](const ::drogon::Session::SessionMap &values) {
            count = values.size();
        });
        EXPECT_EQ(count, size_t{0});
        EXPECT_NE(fixture.cookie(), cookie);
    }
}

TEST(ForcedPasswordChangeSessionState, RepeatedRequestsRemainAnonymousAndRotateEachTime)
{
    SessionFixture fixture;
    auto cookie = fixture.cookie();
    for (int request = 0; request < 2; ++request)
    {
        const auto observed = fixture.observe([](::drogon::Session &session) {
            session.insert("unknown-number", int64_t{73});
            state::clearForcedPasswordChangeSessionAndRotate(session);
        });
        EXPECT_EQ(observed, fixture.session);
        for (const auto *key : kForcedChangeKeys)
            EXPECT_FALSE(observed->find(key)) << key;
        EXPECT_EQ(observed->getOptional<int64_t>("unknown-number"), int64_t{73});
        EXPECT_NE(fixture.cookie(), cookie);
        cookie = fixture.cookie();
    }
}
TEST(SessionAuthority, ConsentOrgContextUnavailableFailsClosed)
{
    using ::fulla::common::ports::ConsentChallengeStatus;
    bool proceeded = false;
    bool rejected = false;
    std::optional<int32_t> received = 7;
    ::fulla::drogon::controllers::detail::resolveConsentOrgContext(
      ConsentChallengeStatus::Unavailable,
      std::nullopt,
      [&](std::optional<int32_t> orgId) {
          proceeded = true;
          received = orgId;
      },
      [&] { rejected = true; });
    EXPECT_FALSE(proceeded);
    EXPECT_TRUE(rejected);
    EXPECT_EQ(received, 7);
}

TEST(SessionAuthority, ConsentOrgContextOkPreservesBindingAndNotFoundClearsIt)
{
    using ::fulla::common::ports::ConsentChallengeStatus;
    std::optional<int32_t> received;
    ::fulla::drogon::controllers::detail::resolveConsentOrgContext(
      ConsentChallengeStatus::Ok,
      42,
      [&](std::optional<int32_t> orgId) { received = orgId; },
      [] { FAIL() << "successful lookup must not fail closed"; });
    EXPECT_EQ(received, 42);

    ::fulla::drogon::controllers::detail::resolveConsentOrgContext(
      ConsentChallengeStatus::NotFound,
      std::nullopt,
      [&](std::optional<int32_t> orgId) { received = orgId; },
      [] { FAIL() << "missing binding is a valid personal consent"; });
    EXPECT_FALSE(received.has_value());
}

TEST(SessionAuthority, UntrackedTransitionalSessionUsesLocalStateWithoutQueryingStore)
{
    SessionFixture fixture;
    auto session =
      fixture.observe([](::drogon::Session &session) { session.insert("mfa_pending", true); });
    auto unavailableStore = std::make_shared<::fulla::drogon::adapters::RedisSessionStore>(
      nullptr, std::make_shared<::fulla::common::testing::FakeClock>(1000), 1.0
    );
    int localCalls = 0;
    int recordCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      unavailableStore,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &) { ++recordCalls; },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 1);
    EXPECT_EQ(recordCalls, 0);
    EXPECT_EQ(rejectedCalls, 0);
}

TEST(SessionAuthority, UntrackedAuthenticatedIdentityFailsClosed)
{
    SessionFixture fixture;
    auto session = fixture.observe([](::drogon::Session &session) {
        session.insert("userId", std::string("42"));
        session.insert("sub", std::string("public-42"));
        session.insert("auth_time", int64_t{1000});
        session.insert("amr", std::string("pwd"));
    });
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(
      std::make_shared<::fulla::common::testing::FakeClock>(1000)
    );
    int localCalls = 0;
    int recordCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      store,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &) { ++recordCalls; },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(recordCalls, 0);
    EXPECT_EQ(rejectedCalls, 1);
}

TEST(SessionAuthority, UntrackedPartialIdentityFailsClosed)
{
    SessionFixture fixture;
    auto session = fixture.observe([](::drogon::Session &session) {
        session.insert("userId", std::string("42"));
    });
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(
      std::make_shared<::fulla::common::testing::FakeClock>(1000)
    );
    int localCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      store,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &) {},
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(rejectedCalls, 1);
}

TEST(SessionAuthority, TrackedSessionUsesAuthoritativeRecord)
{
    SessionFixture fixture;
    auto session =
      fixture.observe([](::drogon::Session &session) { session.insert("tracked_in_store", true); });
    auto clock = std::make_shared<::fulla::common::testing::FakeClock>(1000);
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(clock);
    ::fulla::identity::SessionRecord expected;
    expected.sessionId = session->sessionId();
    expected.userId = "42";
    expected.publicSub = "public-42";
    expected.amr = "pwd mfa";
    expected.authTime = 1000;
    expected.expiresAt = 2000;
    store->put(expected, 1000, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });

    int localCalls = 0;
    int recordCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      store,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &record) {
          ++recordCalls;
          EXPECT_EQ(record.sessionId, expected.sessionId);
          EXPECT_EQ(record.publicSub, expected.publicSub);
          EXPECT_EQ(record.amr, expected.amr);
      },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(recordCalls, 1);
    EXPECT_EQ(rejectedCalls, 0);
}

TEST(SessionAuthority, TrackedSessionIsRejectedWhenRecordWasRevoked)
{
    SessionFixture fixture;
    auto session = fixture.observe([](::drogon::Session &session) {
        session.insert("tracked_in_store", true);
        session.insert("sub", std::string("stale-public-sub"));
    });
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(
      std::make_shared<::fulla::common::testing::FakeClock>(1000)
    );
    int localCalls = 0;
    int recordCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      store,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &) { ++recordCalls; },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(recordCalls, 0);
    EXPECT_EQ(rejectedCalls, 1);
}

TEST(SessionAuthority, TrackedSessionFailsClosedWhenStoreIsMissing)
{
    SessionFixture fixture;
    auto session = fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, true);
    });
    int localCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      nullptr,
      session,
      [&] { ++localCalls; },
      [](const ::fulla::identity::SessionRecord &) { FAIL() << "missing store must reject"; },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(rejectedCalls, 1);
}

TEST(SessionAuthority, TrackedSessionFailsClosedWhenStoreIsUnavailable)
{
    SessionFixture fixture;
    auto session = fixture.observe([](::drogon::Session &session) {
        session.insert("tracked_in_store", true);
        session.insert("sub", std::string("stale-public-sub"));
    });
    auto store = std::make_shared<::fulla::drogon::adapters::RedisSessionStore>(
      nullptr, std::make_shared<::fulla::common::testing::FakeClock>(1000), 1.0
    );
    int localCalls = 0;
    int recordCalls = 0;
    int rejectedCalls = 0;
    ::fulla::drogon::controllers::detail::resolveSessionAuthority(
      store,
      session,
      [&] { ++localCalls; },
      [&](const ::fulla::identity::SessionRecord &) { ++recordCalls; },
      [&] { ++rejectedCalls; }
    );
    EXPECT_EQ(localCalls, 0);
    EXPECT_EQ(recordCalls, 0);
    EXPECT_EQ(rejectedCalls, 1);
}

TEST(SessionAuthority, ConsentContextRejectsRevokedTrackedSessionBeforeCsrfGate)
{
    auto clock = std::make_shared<::fulla::common::testing::FakeClock>(1000);
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(clock);
    ConsentContextFixture fixture(store);
    auto session = fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, true);
    });

    ::fulla::identity::SessionRecord record;
    record.sessionId = session->sessionId();
    record.userId = "42";
    record.publicSub = "public-42";
    record.expiresAt = 2000;
    store->put(record, 1000, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });
    store->revoke(record.sessionId, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k401Unauthorized);
}

TEST(SessionAuthority, ConsentContextRejectsTrackedSessionWhenStoreIsUnavailable)
{
    auto store = std::make_shared<::fulla::drogon::adapters::RedisSessionStore>(
      nullptr, std::make_shared<::fulla::common::testing::FakeClock>(1000), 1.0
    );
    ConsentContextFixture fixture(store);
    fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, true);
    });

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k401Unauthorized);
}

TEST(SessionAuthority, ConsentContextUsesAuthoritativeSubjectForUserBinding)
{
    auto clock = std::make_shared<::fulla::common::testing::FakeClock>(1000);
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(clock);
    ConsentContextFixture fixture(store);
    auto session = fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, true);
    });

    ::fulla::identity::SessionRecord record;
    record.sessionId = session->sessionId();
    record.userId = "42";
    record.publicSub = "public-99";
    record.expiresAt = 2000;
    store->put(record, 1000, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });

    auto response = fixture.context("public-42");
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k403Forbidden);
}

TEST(SessionAuthority, ConsentContextAllowsMatchingTrackedSessionToReachCsrfGate)
{
    auto clock = std::make_shared<::fulla::common::testing::FakeClock>(1000);
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(clock);
    ConsentContextFixture fixture(store);
    auto session = fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, true);
    });

    ::fulla::identity::SessionRecord record;
    record.sessionId = session->sessionId();
    record.userId = "42";
    record.publicSub = "public-42";
    record.expiresAt = 2000;
    store->put(record, 1000, [](::fulla::identity::SessionStoreStatus status) {
        EXPECT_EQ(status, ::fulla::identity::SessionStoreStatus::Ok);
    });

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k400BadRequest);
}

TEST(SessionAuthority, ConsentContextKeepsTransitionalSessionCompatibleWhenStoreIsUnavailable)
{
    auto store = std::make_shared<::fulla::drogon::adapters::RedisSessionStore>(
      nullptr, std::make_shared<::fulla::common::testing::FakeClock>(1000), 1.0
    );
    ConsentContextFixture fixture(store);
    fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, false);
        session.insert("mfa_pending", true);
    });

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k400BadRequest);
}

TEST(SessionAuthority, ConsentContextKeepsAnonymousSessionCompatibleWhenStoreIsUnavailable)
{
    auto store = std::make_shared<::fulla::drogon::adapters::RedisSessionStore>(
      nullptr, std::make_shared<::fulla::common::testing::FakeClock>(1000), 1.0
    );
    ConsentContextFixture fixture(store);
    fixture.observe();

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k401Unauthorized);
}

TEST(SessionAuthority, ConsentContextRejectsUntrackedAuthenticatedSnapshot)
{
    auto store = std::make_shared<::fulla::identity::MemorySessionStore>(
      std::make_shared<::fulla::common::testing::FakeClock>(1000)
    );
    ConsentContextFixture fixture(store);
    fixture.observe([](::drogon::Session &session) {
        seedAuthenticatedSession(session, false);
    });

    auto response = fixture.context();
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->getStatusCode(), ::drogon::k401Unauthorized);
}

TEST(SessionStateBridge, SilentRedisTimesOutAndLateCallbacksAreIgnored)
{
    auto redis = std::make_shared<SilentRedisClient>();
    fulla::drogon::adapters::RedisSessionStateBridge bridge(
      redis, 1800, "JSESSIONID", "fulla:test:sessstate:", 0.05
    );

    std::promise<bool> loadPromise;
    auto loadFuture = loadPromise.get_future();
    std::promise<bool> savePromise;
    auto saveFuture = savePromise.get_future();
    std::promise<bool> deletePromise;
    auto deleteFuture = deletePromise.get_future();
    std::atomic<int> loadCalls{0};
    std::atomic<int> saveCalls{0};
    std::atomic<int> deleteCalls{0};

    bridge.loadSnapshot(
      "sid-timeout",
      [&](
        bool ok, std::optional<fulla::drogon::adapters::SessionStateSnapshot> snapshot, std::string
      ) {
          if (++loadCalls == 1)
              loadPromise.set_value(!ok && !snapshot.has_value());
      }
    );
    fulla::drogon::adapters::SessionStateSnapshot snapshot;
    snapshot.userId = "42";
    bridge.saveSnapshot("sid-timeout", snapshot, [&](bool ok) {
        if (++saveCalls == 1)
            savePromise.set_value(!ok);
    });
    bridge.deleteSnapshot("sid-timeout", [&](bool ok) {
        if (++deleteCalls == 1)
            deletePromise.set_value(!ok);
    });

    ASSERT_EQ(loadFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(loadFuture.get());
    ASSERT_EQ(saveFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(saveFuture.get());
    ASSERT_EQ(deleteFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(deleteFuture.get());

    redis->failAll();
    EXPECT_EQ(loadCalls.load(), 1);
    EXPECT_EQ(saveCalls.load(), 1);
    EXPECT_EQ(deleteCalls.load(), 1);
}

TEST(SessionStateBridge, NonPositiveTimeoutFailsFast)
{
    auto redis = std::make_shared<SilentRedisClient>();
    fulla::drogon::adapters::RedisSessionStateBridge bridge(
      redis, 1800, "JSESSIONID", "fulla:test:sessstate:", 0.0
    );
    bool called = false;
    bool ok = true;
    bridge.loadSnapshot(
      "sid-no-timeout",
      [&](
        bool result,
        std::optional<fulla::drogon::adapters::SessionStateSnapshot> snapshot,
        std::string
      ) {
          called = true;
          ok = result;
          EXPECT_FALSE(snapshot.has_value());
      }
    );
    EXPECT_TRUE(called);
    EXPECT_FALSE(ok);
}

TEST(SessionStateSnapshot, TrackedMarkerSurvivesReplicaHydrationAndIsClearedWithAuth)
{
    SessionFixture fixture;
    auto observed = fixture.observe([](::drogon::Session &session) {
        session.insert("userId", std::string("42"));
        session.insert("tracked_in_store", true);
        session.insert("session_store_id", std::string("store-42"));
    });
    auto snapshot = fulla::drogon::adapters::SessionStateSnapshot::captureFromSession(*observed);
    EXPECT_EQ(snapshot.trackedInStore, true);
    EXPECT_EQ(snapshot.storeSessionId, "store-42");

    observed->erase("userId");
    observed->erase("tracked_in_store");
    observed->erase("session_store_id");
    fulla::drogon::adapters::SessionStateSnapshot::applyToSession(*observed, snapshot);
    EXPECT_EQ(observed->getOptional<std::string>("userId"), "42");
    EXPECT_EQ(observed->getOptional<bool>("tracked_in_store"), true);
    EXPECT_EQ(observed->getOptional<std::string>("session_store_id"), "store-42");

    fulla::drogon::adapters::SessionStateSnapshot::clearAuthKeys(*observed);
    EXPECT_FALSE(observed->find("userId"));
    EXPECT_FALSE(observed->find("tracked_in_store"));
    EXPECT_FALSE(observed->find("session_store_id"));
}

}  // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    auto ready = std::make_shared<std::promise<uint16_t>>();
    auto future = ready->get_future();
    auto serverFailed = std::make_shared<std::atomic<bool>>(false);
    std::thread server;
    int result = 1;
    try
    {
        Json::Value pluginConfig(Json::objectValue);
        pluginConfig["storage_type"] = "memory";
        pluginConfig["metadata"]["issuer"] = "http://127.0.0.1";
        pluginConfig["clients"][kTestClient]["client_type"] = "PUBLIC";
        pluginConfig["clients"][kTestClient]["redirect_uri"] = kTestRedirect;
        pluginConfig["clients"][kTestClient]["allowed_scopes"].append("openid");
        pluginConfig["clients"][kTestClient]["allowed_scopes"].append("profile");
        pluginConfig["clients"][kTestClient]["allowed_scopes"].append("email");
        ::drogon::app()
          .setLogLevel(trantor::Logger::kWarn)
          .setThreadNum(1)
          .enableSession()
          .addListener("127.0.0.1", 0)
          .registerController(std::make_shared<
            ::fulla::drogon::controllers::ConsentContextController>())
          .registerController(
            std::make_shared<::fulla::drogon::controllers::SessionController>())
          .registerController(std::make_shared<::fulla::drogon::controllers::MfaController>())
          .registerHandler("/session", &captureSession, {::drogon::Get})
          .registerBeginningAdvice([ready] {
              ::drogon::app().getLoop()->queueInLoop([ready] {
                  const auto listeners = ::drogon::app().getListeners();
                  ready->set_value(listeners.empty() ? 0 : listeners.front().toPort());
              });
          });
        ::drogon::app().addPlugin("OAuth2Plugin", {}, pluginConfig);
        server = std::thread([ready, serverFailed] {
            try
            {
                ::drogon::app().run();
            }
            catch (...)
            {
                serverFailed->store(true);
                try
                {
                    ready->set_exception(std::current_exception());
                }
                catch (const std::future_error &)
                {
                }
            }
        });
        if (future.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("Session fixture startup deadline exceeded");
        const auto port = future.get();
        if (port == 0)
            throw std::runtime_error("Session fixture did not bind an ephemeral port");
        baseUrl = "http://127.0.0.1:" + std::to_string(port);
        std::string listenerError;
        if (!::fulla::drogon::test::waitForInProcessListener(baseUrl, listenerError))
            throw std::runtime_error("listener not ready: " + listenerError);
        result = RUN_ALL_TESTS();
    }
    catch (const std::exception &error)
    {
        std::cerr << "Session fixture failed: " << error.what() << '\n';
    }
    ::drogon::app().quit();
    if (server.joinable())
        server.join();
    return serverFailed->load() ? 1 : result;
}
