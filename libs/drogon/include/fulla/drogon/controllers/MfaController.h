#pragma once

// M3 Task 20 (fulla-sdk-refactor): relocated from
// OAuth2Server/controllers/MfaController.h into fulla::drogon::controllers.

#include <drogon/HttpController.h>

#include <cstdint>
#include <memory>

// M3 Task 23 (fulla-sdk-refactor, evaluation H4): see
// HealthController.h's identical comment for the rationale.
class OAuth2Plugin;

// Task 24 slice 5 (fulla-sdk-refactor): see SessionController.h's
// identical forward-declaration comment.
namespace fulla::common::crypto
{
class IDataEncryptor;
}

namespace fulla::common::ports
{
class IFailureRateLimiter;
}

namespace fulla::identity
{
class ISessionStore;
class MfaService;
class IUserRepository;
}  // namespace fulla::identity

namespace fulla::drogon::controllers
{

class MfaController : public ::drogon::HttpController<MfaController, false>
{
  public:
    // M3 Task 23: see HealthController::setPlugin()'s comment.
    void setPlugin(OAuth2Plugin *plugin)
    {
        plugin_ = plugin;
    }

    // Task 24 slice 5: identity-layer service injection, same
    // non-owning-raw-pointer + setter pattern as setPlugin() above. Each
    // handler below falls back to the pre-Task-24 raw-SQL path when
    // unset (see resolvePlugin()'s identical fallback convention).
    void setMfaService(fulla::identity::MfaService *mfaService)
    {
        mfaService_ = mfaService;
    }

    // Task 24 slice 5: needed to resolve the "userId" request attribute
    // (actually the OAuth2 public_sub, see IUserRepository::
    // findByPublicSub's header comment) into the internal id MfaService
    // is keyed by. A raw non-owning pointer to the shared instance
    // OAuth2Server/bootstrap/IdentityAssembly.cc already constructs for
    // SessionController's AuthService -- not a new object.
    void setUserRepository(fulla::identity::IUserRepository *userRepo)
    {
        userRepo_ = userRepo;
    }

    void setSessionStore(std::shared_ptr<fulla::identity::ISessionStore> store,
                         int64_t ttlSeconds = 3600)
    {
        sessionStore_ = std::move(store);
        sessionTtlSeconds_ = ttlSeconds > 0 ? ttlSeconds : 3600;
    }

    // P2-4a: optional async failure rate limiter (RedisFailureRateLimiter in
    // multi-replica deployments; null falls back to process-local RateLimiter).
    void setFailureRateLimiter(
      std::shared_ptr<fulla::common::ports::IFailureRateLimiter> limiter
    )
    {
        failureRateLimiter_ = std::move(limiter);
    }

    // P3-8 C2: optional AEAD field encryptor for transparent mfa_secret
    // envelope protection (legacy plaintext rows remain readable).
    void setDataEncryptor(
      std::shared_ptr<fulla::common::crypto::IDataEncryptor> encryptor
    )
    {
        dataEncryptor_ = std::move(encryptor);
    }

    METHOD_LIST_BEGIN
    ADD_METHOD_TO(
      MfaController::setup,
      "/api/me/mfa/setup",
      ::drogon::Post,
      "fulla::drogon::filters::OAuth2AuthFilter"
    );
    ADD_METHOD_TO(
      MfaController::verifySetup,
      "/api/me/mfa/verify",
      ::drogon::Post,
      "fulla::drogon::filters::OAuth2AuthFilter"
    );
    ADD_METHOD_TO(
      MfaController::disable,
      "/api/me/mfa/disable",
      ::drogon::Post,
      "fulla::drogon::filters::OAuth2AuthFilter"
    );
    ADD_METHOD_TO(MfaController::verifyLogin, "/oauth2/mfa/verify", ::drogon::Post);
    METHOD_LIST_END

    void setup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );
    void verifySetup(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );
    void disable(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );
    void verifyLogin(
      const ::drogon::HttpRequestPtr &req,
      std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
    );

  private:
    OAuth2Plugin *plugin_ = nullptr;
    OAuth2Plugin *resolvePlugin() const;
    void verifyLoginAfterRateLimit(
      const ::drogon::HttpRequestPtr &req,
      std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> sharedCb,
      const std::string &mfaToken,
      const std::string &code,
      const std::string &clientId,
      const std::string &redirectUri,
      const std::string &scope,
      const std::string &nonce,
      const std::string &codeVerifier
    );

    // Task 24 slice 5: see setMfaService()/setUserRepository()'s comment
    // above.
    fulla::identity::MfaService *mfaService_ = nullptr;
    fulla::identity::IUserRepository *userRepo_ = nullptr;
    std::shared_ptr<fulla::identity::ISessionStore> sessionStore_;
    std::shared_ptr<fulla::common::ports::IFailureRateLimiter> failureRateLimiter_;
    std::shared_ptr<fulla::common::crypto::IDataEncryptor> dataEncryptor_;
    int64_t sessionTtlSeconds_ = 3600;
};

}  // namespace fulla::drogon::controllers
