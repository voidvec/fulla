#include <fulla/drogon/controllers/MfaController.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/ports/IFailureRateLimiter.h>
#include <fulla/common/utils/RateLimiter.h>
#include <fulla/identity/TotpUtils.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/MfaBackupCodes.h>
#include <fulla/drogon/utils/SessionStoreHelper.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <drogon/drogon.h>
#include <chrono>
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>

// Task 24 slice 5 (fulla-sdk-refactor): identity-layer services this
// controller now optionally consumes.
#include <fulla/identity/IUserRepository.h>
#include <fulla/identity/MfaService.h>

#include <fulla/storage/postgres/models/Users.h>

namespace ae = ::fulla::common::observability::audit_events;

using namespace ::drogon::orm;

namespace fulla::drogon::controllers
{

OAuth2Plugin *MfaController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<OAuth2Plugin>();
}

namespace
{

// #122: the legacy fallback paths below use the identity-domain TOTP free
// functions (fulla::identity::totp) instead of the retired drogon-static
// copy. The crypto provider is the shared CryptoUtils.h
// detail::cryptoProvider() process-lifetime instance (no per-file duplicate).

int64_t mfaNowSeconds()
{
    return static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      ).count()
    );
}

void respondError(
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &cb,
  std::string code,
  std::string detailForLog = ""
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb](const ::drogon::HttpResponsePtr &r) { (*cb)(r); },
      std::move(code),
      std::move(detailForLog)
    );
}

// P0-3 (#257): consume one backup code for the given internal user id.
// Case-insensitive hash match (the two production write paths hash backup
// codes with different hex case) + one-shot string-equality CAS over
// users.mfa_backup_codes — the column is a text JSON array, not JSONB, so a
// JSONB containment operator cannot express "remove exactly this entry
// once"; UPDATE ... RETURNING is the documented raw-SQL exemption (same CAS
// pattern as PostgresGrantRepository::consumeAuthCode). `next` runs exactly
// once with (ok, remainingAfterConsume); ok=false always maps to the
// caller's generic invalid-credentials answer so a prober gets no
// consumption oracle.
void attemptBackupCode(
  int32_t userId,
  const std::string &publicSub,
  const std::string &code,
  const ::drogon::HttpRequestPtr &req,
  std::function<void(bool ok, int remaining)> &&next
)
{
    auto nextShared = std::make_shared<std::function<void(bool, int)>>(std::move(next));
    // Memory-mode guard (the M1 Debug-assert pitfall): getDbClient() ABORTS
    // in Debug builds when no db_clients are configured. Memory deployments
    // hold no backup-code rows by construction — no match, generic failure.
    if (
      auto *p = ::drogon::app().getPlugin<::OAuth2Plugin>();
      p != nullptr && p->getStorageType() == "memory"
    )
    {
        (*nextShared)(false, -1);
        return;
    }
    ::drogon::orm::DbClientPtr db;
    try
    {
        db = ::drogon::app().getDbClient();
    }
    catch (...)
    {
        (*nextShared)(false, -1);
        return;
    }
    if (!db)
    {
        (*nextShared)(false, -1);
        return;
    }
    try
    {
        Mapper<drogon_model::fulla_db::Users>(db).findBy(
          Criteria(drogon_model::fulla_db::Users::Cols::_id, CompareOperator::EQ, userId),
          [db, userId, code, req, publicSub, nextShared](
            const std::vector<drogon_model::fulla_db::Users> &users
          ) {
              if (users.empty())
              {
                  (*nextShared)(false, -1);
                  return;
              }
              const std::string stored = users[0].getValueOfMfaBackupCodes();
              const int idx = ::fulla::drogon::utils::mfa_backup::matchBackupCode(stored, code);
              if (idx < 0)
              {
                  (*nextShared)(false, -1);
                  return;
              }
              const std::string updated =
                ::fulla::drogon::utils::mfa_backup::removeEntry(stored, idx);
              if (updated.empty())
              {
                  // Unparsable mid-flight write: fail closed, never wipe.
                  (*nextShared)(false, -1);
                  return;
              }
              const int remaining = ::fulla::drogon::utils::mfa_backup::countEntries(updated);
              db->execSqlAsync(
                "UPDATE users SET mfa_backup_codes = $1 "
                "WHERE id = $2 AND mfa_backup_codes = $3 "
                "RETURNING id",
                [remaining, req, publicSub, nextShared](const ::drogon::orm::Result &r) {
                    if (r.empty())
                    {
                        // Lost the CAS race: a concurrent request consumed a
                        // code first and rewrote the array. Generic failure.
                        (*nextShared)(false, -1);
                        return;
                    }
                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                      ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                      ae::kMfaBackupCodeUsed,
                      "success",
                      req,
                      publicSub,
                      "user",
                      publicSub
                    );
                    (*nextShared)(true, remaining);
                },
                [nextShared](const ::drogon::orm::DrogonDbException &e) {
                    LOG_WARN << "verifyLogin: backup-code consumption failed: " << e.base().what();
                    (*nextShared)(false, -1);
                },
                updated,
                userId,
                stored);
          },
          [nextShared](const ::drogon::orm::DrogonDbException &e) {
              LOG_WARN << "verifyLogin: backup-code lookup failed: " << e.base().what();
              (*nextShared)(false, -1);
          });
    }
    catch (...)
    {
        LOG_ERROR << "verifyLogin: backup-code Mapper construction failed";
        (*nextShared)(false, -1);
    }
}

struct MfaControllerDocs
{
    MfaControllerDocs()
    {
        ::fulla::drogon::observability::openapi::EndpointInfo setupDocs;
        // Path must equal the ADD_METHOD_TO route (MfaController.h): the MFA
        // self-service routes live under /api/me/mfa/*, NOT /oauth2/mfa/*
        // (those old paths have no backing routes — OpenAPI governance gate
        // checks docs == routes).
        setupDocs.path = "/api/me/mfa/setup";
        setupDocs.method = "POST";
        setupDocs.summary = "Setup MFA";
        setupDocs.description = "Initiate MFA setup by generating a TOTP secret.";
        setupDocs.tags = {"MFA"};
        setupDocs.requiresAuth = true;
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(setupDocs);

        ::fulla::drogon::observability::openapi::EndpointInfo verifySetupDocs;
        verifySetupDocs.path = "/api/me/mfa/verify";
        verifySetupDocs.method = "POST";
        verifySetupDocs.summary = "Verify MFA Setup";
        verifySetupDocs.description = "Verify a TOTP code to finalize MFA setup.";
        verifySetupDocs.tags = {"MFA"};
        verifySetupDocs.requiresAuth = true;
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(verifySetupDocs);

        ::fulla::drogon::observability::openapi::EndpointInfo disableDocs;
        disableDocs.path = "/api/me/mfa/disable";
        disableDocs.method = "POST";
        disableDocs.summary = "Disable MFA";
        disableDocs.description = "Disable MFA for the authenticated user.";
        disableDocs.tags = {"MFA"};
        disableDocs.requiresAuth = true;
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(disableDocs);

        ::fulla::drogon::observability::openapi::EndpointInfo verifyDocs;
        verifyDocs.path = "/oauth2/mfa/verify";
        verifyDocs.method = "POST";
        verifyDocs.summary = "Verify MFA Code (Login)";
        verifyDocs.description =
          "Verify MFA (TOTP) code during login. Completes the authorization-code "
          "issuance started by /oauth2/login when MFA was required. The PKCE "
          "code_verifier (C4, RFC 7636) must be supplied so the internally-"
          "generated code passes PKCE verification against the code_challenge "
          "persisted on the session during the first-factor login step. "
          "Brute-force defenses (#587): failures per (client_ip, mfa_token) are "
          "throttled (429 + Retry-After), and after 5 failed code verifications "
          "for one mfa_token within 15 minutes the pending MFA binding is "
          "invalidated and further attempts for that token answer the generic "
          "401 invalid session until the window rolls off — a fresh login "
          "re-establishes the binding but does NOT reset the attempt counter; "
          "a successful verification or waiting restores access (RFC 6238 "
          "§5.1.4).";
        verifyDocs.tags = {"MFA"};
        verifyDocs.requiresAuth = false;

        // Parameters (were missing entirely — the endpoint had no documented
        // parameters, so client generators emitted clients that didn't send
        // mfa_token/code/client_id/redirect_uri/code_verifier).
        auto mkStrParam = [](const char *name, const char *desc, bool required) {
            ::fulla::drogon::observability::openapi::ParameterInfo p;
            p.name = name;
            p.description = desc;
            p.type = ::fulla::drogon::observability::openapi::ParameterType::STRING;
            p.location = ::fulla::drogon::observability::openapi::ParameterLocation::QUERY;
            p.required = required;
            return p;
        };
        verifyDocs.parameters = {
          mkStrParam("mfa_token", "The MFA pending token returned by /oauth2/login when mfa_required was true.", true),
          mkStrParam("code", "The 6-digit TOTP code from the user's authenticator.", true),
          mkStrParam("client_id", "The client_id from the original login (must match).", true),
          mkStrParam("redirect_uri", "The redirect_uri from the original login (must match).", true),
          mkStrParam("code_verifier",
                     "PKCE code_verifier (RFC 7636) matching the code_challenge sent on "
                     "the first-factor /oauth2/login step. Required for PUBLIC clients.",
                     false),
        };
        verifyDocs.responses = {{200, "MFA verification successful — returns the token pair"},
                                {400, "Invalid request (missing mfa_token/code, malformed TOTP)"},
                                {401, "Invalid MFA code or client/redirect mismatch"},
                                {429, "Too many MFA verification attempts (throttled; Retry-After)"}};
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(verifyDocs);
    }
};

MfaControllerDocs docs_;

// #587: per-mfa_token wrong-code attempt cap (RFC 6238 §5.1.4). A 6-digit
// TOTP code has 10^6 candidates and the login-grade failure limiter below
// (30 failures / 60s per client_ip+mfa_token) alone leaves a wide guessing
// surface per pending token. After kMaxWrongMfaCodes failed verifications
// for the SAME mfa_token within the sliding window, the pending MFA binding
// is invalidated AND further verification attempts for this token are
// refused outright (see the reservation in verifyLogin): the mfa_token is
// the user's stable public_sub and a fresh first-factor login re-establishes
// the binding, so a gate that only invalidated the binding would let a
// password holder keep guessing one code per re-login forever (Codex P1 on
// PR #589). The count only resets on a successful verification or when the
// window rolls off, restoring access. Attempts are RESERVED atomically
// before verification is dispatched, and in-flight requests count toward
// the cap, so a concurrent burst cannot exceed it either (Codex P2 on
// PR #589). Process-local by design (same scope as MfaService's
// TotpReplayState); multi-replica deployments keep the Redis-backed
// (client_ip, mfa_token) limiter as the cross-replica defense.
constexpr std::size_t kMaxWrongMfaCodes = 5;
constexpr int64_t kMfaAttemptWindowSeconds = 15 * 60;
// kTryReserve returns one of these sentinels when the cap is already reached
// (nothing reserved):
//   - kMfaAttemptBlockedByFailures: completed failures >= kMaxWrongMfaCodes
//     (safe to self-heal / re-fire pending-binding invalidation).
//   - kMfaAttemptBlocked: failures + inFlight >= kMaxWrongMfaCodes while
//     completed failures < kMaxWrongMfaCodes (refuse new work, but do NOT
//     invalidate the pending binding because an in-flight attempt may succeed).
constexpr std::size_t kMfaAttemptBlocked = (std::numeric_limits<std::size_t>::max)();
constexpr std::size_t kMfaAttemptBlockedByFailures =
  (std::numeric_limits<std::size_t>::max)() - 1;

enum class MfaAttemptAction
{
    kTryReserve,  // atomically: if failures+inFlight >= cap -> blocked sentinel,
                  // else ++inFlight and return failures+inFlight
    kFailure,     // a reserved attempt answered 401/403: --inFlight, record a
                  // failure timestamp, return the in-window failure count
    kAbandon,     // a reserved attempt finished WITHOUT counting (throttled,
                  // validation rejection, 5xx): --inFlight
    kReset        // a reserved attempt succeeded: drop the token's bucket
};

struct MfaAttemptBucket
{
    uint64_t generation = 0;           // monotonic id assigned on bucket creation
    std::deque<int64_t> failures;      // timestamps of recorded failures (window)
    int inFlight = 0;                  // dispatched, not yet answered
    bool invalidationRetried = false;  // one-shot self-heal retry per cap window
};

std::size_t mfaVerifyAttempt(
  MfaAttemptAction action,
  const std::string &mfaToken,
  uint64_t expectedGeneration = 0,
  uint64_t *outGeneration = nullptr
)
{
    static std::mutex mutex;
    static uint64_t nextGeneration = 1;
    static std::unordered_map<std::string, MfaAttemptBucket> buckets;
    // Bound memory (mirrors RateLimiter maxBuckets): keys are public_sub
    // values, but an attack spraying unknown tokens must not grow the map
    // without bound. A full sweep drops buckets that aged out of the window.
    static constexpr std::size_t kMaxBuckets = 10000;
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch()
    )
                          .count();
    std::lock_guard<std::mutex> lock(mutex);
    if (action == MfaAttemptAction::kReset)
    {
        auto it = buckets.find(mfaToken);
        if (
          it != buckets.end()
          && (expectedGeneration == 0 || it->second.generation == expectedGeneration)
        )
        {
            buckets.erase(it);
        }
        return 0;
    }
    if (action == MfaAttemptAction::kAbandon)
    {
        auto it = buckets.find(mfaToken);
        if (
          it != buckets.end()
          && (expectedGeneration == 0 || it->second.generation == expectedGeneration)
          && it->second.inFlight > 0
        )
        {
            --it->second.inFlight;
        }
        return 0;
    }
    auto purge = [now](MfaAttemptBucket &b) {
        while (!b.failures.empty() && b.failures.front() <= now - kMfaAttemptWindowSeconds)
        {
            b.failures.pop_front();
        }
        if (b.failures.size() < kMaxWrongMfaCodes)
        {
            b.invalidationRetried = false;
        }
    };
    auto it = buckets.find(mfaToken);
    if (it == buckets.end())
    {
        if (action == MfaAttemptAction::kFailure)
        {
            // Nothing reserved for this token: nothing to record.
            return 0;
        }
        if (buckets.size() >= kMaxBuckets)
        {
            for (auto sweep = buckets.begin(); sweep != buckets.end();)
            {
                purge(sweep->second);
                if (sweep->second.failures.empty() && sweep->second.inFlight == 0)
                {
                    sweep = buckets.erase(sweep);
                }
                else
                {
                    ++sweep;
                }
            }
        }
        MfaAttemptBucket fresh;
        fresh.generation = nextGeneration++;
        it = buckets.emplace(mfaToken, std::move(fresh)).first;
    }
    MfaAttemptBucket &b = it->second;
    purge(b);
    if (action == MfaAttemptAction::kTryReserve)
    {
        if (b.failures.size() >= kMaxWrongMfaCodes)
        {
            if (!b.invalidationRetried)
            {
                b.invalidationRetried = true;
                return kMfaAttemptBlockedByFailures;
            }
            return kMfaAttemptBlocked;
        }
        const std::size_t counted =
          b.failures.size() + static_cast<std::size_t>(b.inFlight);
        if (counted >= kMaxWrongMfaCodes)
        {
            return kMfaAttemptBlocked;
        }
        ++b.inFlight;
        if (outGeneration != nullptr)
        {
            *outGeneration = b.generation;
        }
        return counted + 1;
    }
    // kFailure: ignore stale callbacks whose bucket was reset/replaced.
    if (expectedGeneration != 0 && b.generation != expectedGeneration)
    {
        return 0;
    }
    if (b.inFlight > 0)
    {
        --b.inFlight;
    }
    b.failures.push_back(now);
    return b.failures.size();
}

// Cap reached: drop the session's MFA-pending state (if any) and clear the
// user's pending client/redirect binding so the NEXT verify attempt with
// this token fails as an unknown binding. Fire-and-forget: the current
// 401 response is already on its way.
void invalidateMfaPendingBinding(
  fulla::identity::MfaService *mfaService,
  fulla::identity::IUserRepository *userRepo,
  const ::drogon::HttpRequestPtr &req,
  const std::string &mfaToken
)
{
    if (req->session())
    {
        // Same keys verifyLoginAfterRateLimit clears on success — leaving
        // them set would let the browser session retry the pending flow.
        req->session()->erase("mfa_pending");
        req->session()->erase("mfa_code_challenge");
        req->session()->erase("mfa_code_challenge_method");
        req->session()->erase("mfa_resources");
    }
    if (mfaService != nullptr && userRepo != nullptr)
    {
        userRepo->findByPublicSub(
          mfaToken,
          [mfaService](std::optional<fulla::identity::UserData> user) {
              if (!user)
              {
                  return;
              }
              mfaService->clearPendingBinding(user->id, [](bool) {});
          }
        );
    }
}

}  // namespace

void MfaController::setup(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // Task 24 slice 5: prefer the injected fulla::identity::MfaService
    // (constructed once at startup by
    // bootstrap::wireIdentityServices()/OAuth2Server/bootstrap/
    // IdentityAssembly.cc), falling back to the pre-Task-24 raw SQL below
    // when unwired -- same injected-with-fallback pattern established by
    // SessionController's Task 24 slice 4.
    if (mfaService_ && userRepo_)
    {
        userRepo_->findByPublicSub(
          userId, [this, sharedCb, req, userId](std::optional<fulla::identity::UserData> user) {
              if (!user)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "MFA setup: unknown user"
                  );
                  return;
              }
              // Account label = username (readable in the authenticator),
            // not the opaque public_sub.
            mfaService_->setupSecret(
                user->id,
                user->username,
                [sharedCb, req](std::optional<fulla::identity::MfaSetupResult> result) {
                    if (!result)
                    {
                        respondError(
                          req, sharedCb, "DB_QUERY_ERROR", "MFA setup: failed to store secret"
                        );
                        return;
                    }
                    Json::Value json;
                    json["secret"] = result->secret;
                    json["otpauth_uri"] = result->otpAuthUri;
                    json["message"] =
                      "Scan the QR code with your authenticator app, then verify with a code";
                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                    (*sharedCb)(resp);
                }
              );
          }
        );
        return;
    }

    std::string secret = ::fulla::identity::totp::generateSecret(::fulla::drogon::utils::detail::cryptoProvider());

    // Fallback leg: same TOTP issuer contract as the injected service
    // (custom_config.mfa.totp_issuer, default "Fulla").
    std::string totpIssuer = "Fulla";
    {
        const auto &customConfig = ::drogon::app().getCustomConfig();
        if (customConfig.isMember("mfa") && customConfig["mfa"].isMember("totp_issuer"))
        {
            const std::string configured = customConfig["mfa"]["totp_issuer"].asString();
            if (!configured.empty())
                totpIssuer = configured;
        }
    }

    auto db = ::drogon::app().getDbClient();
    // #54: deleted_at filter — a soft-deleted user must not mutate MFA state
    // (V024: deleted users are excluded from all queries).
    try
    {
        Mapper<drogon_model::fulla_db::Users>(db).findBy(
          Criteria(drogon_model::fulla_db::Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
            Criteria(drogon_model::fulla_db::Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, secret, userId, db, req, totpIssuer](
            const std::vector<drogon_model::fulla_db::Users> &users
          ) {
              if (users.empty())
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "MFA setup failed: user not found"
                  );
                  return;
              }
              drogon_model::fulla_db::Users updated = users[0];
              const std::string accountLabel = updated.getValueOfUsername();
              updated.setMfaSecret(secret);
              try
              {
                  Mapper<drogon_model::fulla_db::Users>(db).update(
                    updated,
                    [sharedCb, secret, accountLabel, totpIssuer](const size_t) {
                        std::string otpUri = ::fulla::identity::totp::generateOtpAuthUri(
                          secret, accountLabel, totpIssuer
                        );
                        Json::Value json;
                        json["secret"] = secret;
                        json["otpauth_uri"] = otpUri;
                        json["message"] =
                          "Scan the QR code with your authenticator app, then verify with a code";
                        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                        (*sharedCb)(resp);
                    },
                    [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                        respondError(
                          req,
                          sharedCb,
                          "DB_QUERY_ERROR",
                          std::string("MFA setup failed: ") + e.base().what()
                        );
                    }
                  );
              }
              catch (...)
              {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR", "MFA setup: update Mapper construction failed"
                  );
              }
          },
          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req, sharedCb, "DB_QUERY_ERROR", std::string("MFA setup failed: ") + e.base().what()
              );
          }
        );
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_QUERY_ERROR", "MFA setup: find Mapper construction failed"
        );
    }
}

void MfaController::verifySetup(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");
    std::string code;
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json)
            code = json->get("code", "").asString();
    }
    else
    {
        code = req->getParameter("code");
    }

    if (code.empty() || code.length() != 6)
    {
        ::fulla::common::error::ErrorResponder::respond(
          req,
          std::move(callback),
          "VALIDATION_FORMAT_ERROR",
          "verifySetup: 6-digit TOTP code is required"
        );
        return;
    }

    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // Task 24 slice 5: prefer the injected MfaService, same pattern as
    // setup() above.
    if (mfaService_ && userRepo_)
    {
        userRepo_->findByPublicSub(
          userId,
          [this, sharedCb, req, userId, code](std::optional<fulla::identity::UserData> user) {
              if (!user)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifySetup: unknown user"
                  );
                  return;
              }
              mfaService_->verifyAndEnable(
                user->id,
                code,
                [sharedCb,
                 req,
                 userId](std::optional<fulla::identity::MfaEnableResult> result) {
                    if (!result)
                    {
                        // MfaService::verifyAndEnable collapses "no
                        // secret set up" and "code mismatch" into one
                        // nullopt signal -- mirror the legacy path's
                        // more specific AUTH_MFA_NOT_CONFIGURED (the
                        // more actionable of the two for a client that
                        // never called /setup) since we cannot
                        // distinguish here.
                        respondError(
                          req,
                          sharedCb,
                          "AUTH_MFA_NOT_CONFIGURED",
                          "verifySetup: MFA not set up or TOTP code is incorrect"
                        );
                        return;
                    }
                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                      ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                      ae::kMfaEnabled,
                      "success",
                      req,
                      userId,
                      "user",
                      userId
                    );
                    Json::Value codesJson(Json::arrayValue);
                    for (const auto &bc : result->backupCodes)
                        codesJson.append(bc);
                    Json::Value json;
                    json["message"] = "MFA enabled successfully";
                    json["backup_codes"] = codesJson;
                    json["warning"] =
                      "Save these backup codes securely. They cannot be shown again.";
                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                    (*sharedCb)(resp);
                }
              );
          }
        );
        return;
    }

    auto db = ::drogon::app().getDbClient();
    // #54: deleted_at filter — a soft-deleted user must not enable MFA.
    try
    {
        Mapper<drogon_model::fulla_db::Users>(db).findBy(
          Criteria(drogon_model::fulla_db::Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
            Criteria(drogon_model::fulla_db::Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, code, userId, db, req](const std::vector<drogon_model::fulla_db::Users> &users) {
              if (users.empty())
              {
                  respondError(
                    req,
                    sharedCb,
                    "AUTH_MFA_NOT_CONFIGURED",
                    "verifySetup: MFA not set up. Call /api/me/mfa/setup first"
                  );
                  return;
              }

              std::string secret = users[0].getValueOfMfaSecret();
              if (secret.empty())
              {
                  respondError(
                    req,
                    sharedCb,
                    "AUTH_MFA_NOT_CONFIGURED",
                    "verifySetup: MFA not set up. Call /api/me/mfa/setup first"
                  );
                  return;
              }
              if (secret.rfind("enc:v1:", 0) == 0)
              {
                  LOG_ERROR << "MfaController::verifySetup: encrypted MFA secret encountered "
                               "without wired MfaService; refusing raw verification";
                  respondError(
                    req,
                    sharedCb,
                    "INTERNAL_ERROR",
                    "verifySetup: MFA decryption service unavailable"
                  );
                  return;
              }

              if (!::fulla::identity::totp::verifyCode(secret, code, mfaNowSeconds()))
              {
                  respondError(
                    req, sharedCb, "AUTH_MFA_CODE_INVALID", "verifySetup: TOTP code is incorrect"
                  );
                  return;
              }

              auto backupCodes = ::fulla::identity::totp::generateBackupCodes(::fulla::drogon::utils::detail::cryptoProvider(), 10);
              Json::Value codesJson(Json::arrayValue);
              Json::Value hashedCodesJson(Json::arrayValue);
              for (const auto &bc : backupCodes)
              {
                  codesJson.append(bc);
                  hashedCodesJson.append(::fulla::drogon::utils::hashToken(bc));
              }

              Json::StreamWriterBuilder writer;
              writer["indentation"] = "";
              std::string hashedCodesStr = Json::writeString(writer, hashedCodesJson);

              drogon_model::fulla_db::Users updated = users[0];
              updated.setMfaEnabled(true);
              updated.setMfaBackupCodes(hashedCodesStr);
              try
              {
                  Mapper<drogon_model::fulla_db::Users>(db).update(
                    updated,
                    [sharedCb, codesJson, userId, req](const size_t) {
                        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                          ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                          ae::kMfaEnabled,
                          "success",
                          req,
                          userId,
                          "user",
                          userId
                        );
                        Json::Value json;
                        json["message"] = "MFA enabled successfully";
                        json["backup_codes"] = codesJson;
                        json["warning"] = "Save these backup codes securely. They cannot be shown again.";
                        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                        (*sharedCb)(resp);
                    },
                    [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                        respondError(
                          req,
                          sharedCb,
                          "DB_QUERY_ERROR",
                          std::string("MFA enable failed: ") + e.base().what()
                        );
                    }
                  );
              }
              catch (...)
              {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR",
                    "verifySetup: update Mapper construction failed"
                  );
              }
          },
          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req,
                sharedCb,
                "DB_QUERY_ERROR",
                std::string("MFA verify setup failed: ") + e.base().what()
              );
          }
        );
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_QUERY_ERROR", "verifySetup: find Mapper construction failed"
        );
    }
}

void MfaController::disable(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string userId = req->getAttributes()->get<std::string>("userId");

    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // Task 24 slice 5: prefer the injected MfaService, same pattern as
    // setup()/verifySetup() above.
    if (mfaService_ && userRepo_)
    {
        userRepo_->findByPublicSub(
          userId, [this, sharedCb, req](std::optional<fulla::identity::UserData> user) {
              if (!user)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "MFA disable: unknown user"
                  );
                  return;
              }
              mfaService_->disable(user->id, [sharedCb, req, userId = user->publicSub](bool ok) {
                  if (!ok)
                  {
                      respondError(
                        req, sharedCb, "DB_QUERY_ERROR", "MFA disable: repository write failed"
                      );
                      return;
                  }
                  if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
                  {
                      ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                        plugin->getAuditSink(),
                        ::fulla::common::observability::audit_events::kMfaDisabled,
                        "success", req, userId, "user", userId);
                  }
                  Json::Value json;
                  json["message"] = "MFA disabled successfully";
                  auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                  (*sharedCb)(resp);
              });
          }
        );
        return;
    }

    auto db = ::drogon::app().getDbClient();
    // #54: deleted_at filter — a soft-deleted user must not disable MFA
    // (mutating a deleted account's state).
    try
    {
        Mapper<drogon_model::fulla_db::Users>(db).findBy(
          Criteria(drogon_model::fulla_db::Users::Cols::_public_sub, CompareOperator::EQ, userId) &&
            Criteria(drogon_model::fulla_db::Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, db, req, userId](const std::vector<drogon_model::fulla_db::Users> &users) {
              if (users.empty())
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "MFA disable failed: user not found"
                  );
                  return;
              }
              drogon_model::fulla_db::Users updated = users[0];
              updated.setMfaEnabled(false);
              updated.setMfaSecretToNull();
              updated.setMfaBackupCodesToNull();
              try
              {
                  Mapper<drogon_model::fulla_db::Users>(db).update(
                    updated,
                    [sharedCb, req, userId](const size_t) {
                        if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
                            plugin != nullptr)
                        {
                            ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                              plugin->getAuditSink(),
                              ::fulla::common::observability::audit_events::kMfaDisabled,
                              "success", req, userId, "user", userId);
                        }
                        Json::Value json;
                        json["message"] = "MFA disabled successfully";
                        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                        (*sharedCb)(resp);
                    },
                    [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
                        respondError(
                          req,
                          sharedCb,
                          "DB_QUERY_ERROR",
                          std::string("MFA disable failed: ") + e.base().what()
                        );
                    }
                  );
              }
              catch (...)
              {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR",
                    "MFA disable: update Mapper construction failed"
                  );
              }
          },
          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req, sharedCb, "DB_QUERY_ERROR", std::string("MFA disable failed: ") + e.base().what()
              );
          }
        );
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_QUERY_ERROR", "MFA disable: find Mapper construction failed"
        );
    }
}

void MfaController::verifyLogin(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    std::string mfaToken, code;
    std::string clientId, redirectUri, scope, nonce;
    std::string codeVerifier;  // C4 (RFC 7636): PKCE verifier for the MFA-completed code exchange
    if (req->contentType() == ::drogon::CT_APPLICATION_JSON)
    {
        auto json = req->getJsonObject();
        if (json)
        {
            mfaToken = json->get("mfa_token", "").asString();
            code = json->get("code", "").asString();
            clientId = json->get("client_id", "").asString();
            redirectUri = json->get("redirect_uri", "").asString();
            scope = json->get("scope", "").asString();
            nonce = json->get("nonce", "").asString();
            codeVerifier = json->get("code_verifier", "").asString();
        }
    }
    else
    {
        mfaToken = req->getParameter("mfa_token");
        code = req->getParameter("code");
        clientId = req->getParameter("client_id");
        redirectUri = req->getParameter("redirect_uri");
        scope = req->getParameter("scope");
        nonce = req->getParameter("nonce");
        codeVerifier = req->getParameter("code_verifier");
    }

    if (mfaToken.empty() || code.empty())
    {
        ::fulla::common::error::ErrorResponder::respond(
          req,
          std::move(callback),
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "verifyLogin: mfa_token and code are required"
        );
        return;
    }


    if (clientId.empty() || redirectUri.empty())
    {
        ::fulla::common::error::ErrorResponder::respond(
          req,
          std::move(callback),
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "verifyLogin: client_id and redirect_uri are required to issue tokens after MFA"
        );
        return;
    }
    if (scope.empty())
    {
        scope = "openid profile email";
    }

    // #145: accounts flagged must_change_password must not obtain
    // authorization codes even through the MFA completion path -- the flag
    // is checked at login BEFORE the MFA branch, so a flagged session here
    // means the marker was set by that earlier login.
    if (
      req->session() && req->session()->find("must_change_password") &&
      req->session()->get<bool>("must_change_password")
    )
    {
        ::fulla::common::error::ErrorResponder::respond(
          req,
          std::move(callback),
          "AUTH_PASSWORD_CHANGE_REQUIRED",
          "verifyLogin: change the account password before tokens are issued"
        );
        return;
    }

    // Brute-force defense on 6-digit TOTP / backup code verification:
    // throttle per (client_ip, mfa_token) via P2-4a IFailureRateLimiter (Redis
    // in multi-replica deployments) or fallback process-local RateLimiter.
    // Respect auth.rate_limit_trust_forwarded_for behind reverse proxies.
    const auto &customCfg = ::drogon::app().getCustomConfig();
    const bool trustForwarded =
      customCfg.isMember("auth") &&
      customCfg["auth"].isMember("rate_limit_trust_forwarded_for") &&
      customCfg["auth"]["rate_limit_trust_forwarded_for"].asBool();
    std::string peerIp;
    if (trustForwarded)
    {
        peerIp = req->getHeader("X-Forwarded-For");
        if (!peerIp.empty())
        {
            const auto comma = peerIp.find(',');
            if (comma != std::string::npos)
                peerIp = peerIp.substr(0, comma);
            while (!peerIp.empty() && (peerIp.back() == ' ' || peerIp.back() == '\t'))
                peerIp.pop_back();
            while (!peerIp.empty() && (peerIp.front() == ' ' || peerIp.front() == '\t'))
                peerIp.erase(peerIp.begin());
        }
        if (peerIp.empty())
            peerIp = req->getHeader("X-Real-IP");
    }
    if (peerIp.empty())
        peerIp = req->peerAddr().toIp();
    const std::string mfaRateKey = "mfa_verify:" + peerIp + ":" + mfaToken;
    auto makeThrottledResp = [](int64_t retrySecs) {
        Json::Value err;
        err["error"] = "rate_limited";
        err["error_description"] = "Too many MFA verification attempts. Please retry later.";
        auto resp = ::drogon::HttpResponse::newHttpJsonResponse(err);
        resp->setStatusCode(::drogon::k429TooManyRequests);
        resp->addHeader("Retry-After", std::to_string(retrySecs));
        return resp;
    };

    auto limiter = failureRateLimiter_;
    if (limiter)
    {
        auto sharedOriginal =
          std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
            std::move(callback)
          );
        limiter->checkThrottled(
          mfaRateKey,
          [this,
           limiter,
           mfaRateKey,
           makeThrottledResp,
           sharedOriginal,
           req,
           mfaToken,
           code,
           clientId,
           redirectUri,
           scope,
           nonce,
           codeVerifier](std::chrono::seconds retry) {
              if (retry.count() > 0)
              {
                  (*sharedOriginal)(makeThrottledResp(retry.count()));
                  return;
              }
              // #587 / Codex P1+P2 (PR #589): reserve the attempt atomically
              // BEFORE dispatching verification. The mfa_token is the user's
              // stable public_sub and a fresh first-factor login re-
              // establishes the pending binding, so invalidating the binding
              // alone would let a password holder keep guessing one code per
              // re-login; reserving BEFORE the work also makes concurrent
              // in-flight guesses count toward kMaxWrongMfaCodes. Blocked
              // means failures+in-flight have reached the cap: answer the
              // generic invalid-session 401 without processing. Success or
              // window roll-off (kMfaAttemptWindowSeconds) restores access.
              uint64_t reservationGen = 0;
              const std::size_t reserve =
                mfaVerifyAttempt(MfaAttemptAction::kTryReserve, mfaToken, 0, &reservationGen);
              if (
                reserve == kMfaAttemptBlocked
                || reserve == kMfaAttemptBlockedByFailures
              )
              {
                  if (reserve == kMfaAttemptBlockedByFailures)
                  {
                      // Self-healing: completed failures already hit the cap,
                      // so re-fire the idempotent binding invalidation in case
                      // the original fire-and-forget cleanup is still in flight
                      // or a transient DB error ate it. Skip while attempts are
                      // only reserved/in-flight so a valid concurrent verify
                      // can still finish.
                      invalidateMfaPendingBinding(mfaService_, userRepo_, req, mfaToken);
                  }
                  ::fulla::common::error::ErrorResponder::respond(
                    req,
                    [sharedOriginal](const ::drogon::HttpResponsePtr &r) { (*sharedOriginal)(r); },
                    "AUTH_INVALID_CREDENTIALS",
                    "verifyLogin: per-token MFA attempt cap reached; retry after the window "
                    "rolls off"
                  );
                  return;
              }
              auto rateAwareCb =
                std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
                  [this, req, mfaToken, reservationGen, mfaRateKey, limiter, sharedOriginal](
                    const ::drogon::HttpResponsePtr &resp
                  ) {
                      if (!resp)
                      {
                          mfaVerifyAttempt(MfaAttemptAction::kAbandon, mfaToken, reservationGen);
                          (*sharedOriginal)(resp);
                          return;
                      }
                      const auto sc = resp->getStatusCode();
                      if (sc >= ::drogon::k200OK && sc < ::drogon::k300MultipleChoices)
                      {
                          // #587: a completed verification resets the
                          // per-token attempt counter.
                          mfaVerifyAttempt(MfaAttemptAction::kReset, mfaToken, reservationGen);
                          limiter->recordSuccess(
                            mfaRateKey, [sharedOriginal, resp]() { (*sharedOriginal)(resp); }
                          );
                      }
                      else if (sc == ::drogon::k401Unauthorized || sc == ::drogon::k403Forbidden)
                      {
                          // #587: per-token attempt cap — when the failure
                          // count reaches kMaxWrongMfaCodes, invalidate the
                          // pending MFA binding (fire-and-forget) so the
                          // binding cannot outlive the gate (the reservation
                          // above already refuses new attempts this window;
                          // RFC 6238 §5.1.4).
                          if (
                            mfaVerifyAttempt(MfaAttemptAction::kFailure, mfaToken, reservationGen)
                            >= kMaxWrongMfaCodes
                          )
                          {
                              invalidateMfaPendingBinding(mfaService_, userRepo_, req, mfaToken);
                          }
                          limiter->recordFailure(
                            mfaRateKey, [sharedOriginal, resp]() { (*sharedOriginal)(resp); }
                          );
                      }
                      else
                      {
                          // Throttled / rejected / 5xx: the reserved attempt
                          // did not count, release it.
                          mfaVerifyAttempt(MfaAttemptAction::kAbandon, mfaToken, reservationGen);
                          (*sharedOriginal)(resp);
                      }
                  }
                );
              verifyLoginAfterRateLimit(
                req, rateAwareCb, mfaToken, code, clientId, redirectUri, scope, nonce, codeVerifier
              );
          }
        );
        return;
    }

    auto retryAfter = fulla::common::utils::RateLimiter::instance().checkThrottled(mfaRateKey);
    if (retryAfter.count() > 0)
    {
        callback(makeThrottledResp(retryAfter.count()));
        return;
    }

    // #587: reserve before dispatching (same contract as the limiter branch).
    uint64_t reservationGen = 0;
    const std::size_t reserve =
      mfaVerifyAttempt(MfaAttemptAction::kTryReserve, mfaToken, 0, &reservationGen);
    if (reserve == kMfaAttemptBlocked || reserve == kMfaAttemptBlockedByFailures)
    {
        if (reserve == kMfaAttemptBlockedByFailures)
        {
            // Self-healing re-fire (see the limiter branch).
            invalidateMfaPendingBinding(mfaService_, userRepo_, req, mfaToken);
        }
        ::fulla::common::error::ErrorResponder::respond(
          req,
          std::move(callback),
          "AUTH_INVALID_CREDENTIALS",
          "verifyLogin: per-token MFA attempt cap reached; retry after the window rolls off"
        );
        return;
    }

    auto rawCallback = std::move(callback);
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
        [this, req, mfaToken, reservationGen, mfaRateKey, rawCallback = std::move(rawCallback)](
          const ::drogon::HttpResponsePtr &resp
        ) mutable {
            if (!resp)
            {
                mfaVerifyAttempt(MfaAttemptAction::kAbandon, mfaToken, reservationGen);
                rawCallback(resp);
                return;
            }
            const auto sc = resp->getStatusCode();
            if (sc >= ::drogon::k200OK && sc < ::drogon::k300MultipleChoices)
            {
                // #587: a completed verification resets the per-token
                // attempt counter.
                mfaVerifyAttempt(MfaAttemptAction::kReset, mfaToken, reservationGen);
                fulla::common::utils::RateLimiter::instance().recordSuccess(mfaRateKey);
            }
            else if (sc == ::drogon::k401Unauthorized || sc == ::drogon::k403Forbidden)
            {
                // #587: per-token attempt cap (see the limiter branch).
                if (
                  mfaVerifyAttempt(MfaAttemptAction::kFailure, mfaToken, reservationGen)
                  >= kMaxWrongMfaCodes
                )
                {
                    invalidateMfaPendingBinding(mfaService_, userRepo_, req, mfaToken);
                }
                fulla::common::utils::RateLimiter::instance().recordFailure(mfaRateKey);
            }
            else
            {
                // Throttled / rejected / 5xx: release the reservation.
                mfaVerifyAttempt(MfaAttemptAction::kAbandon, mfaToken, reservationGen);
            }
            rawCallback(resp);
        }
      );
    verifyLoginAfterRateLimit(
      req, sharedCb, mfaToken, code, clientId, redirectUri, scope, nonce, codeVerifier
    );
}

void MfaController::verifyLoginAfterRateLimit(
  const ::drogon::HttpRequestPtr &req,
  std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> sharedCb,
  const std::string &mfaToken,
  const std::string &code,
  const std::string &clientId,
  const std::string &redirectUri,
  const std::string &scope,
  const std::string &nonce,
  const std::string &codeVerifier
)
{

    auto plugin = resolvePlugin();
    if (!plugin)
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "verifyLogin: OAuth2 Plugin not loaded");
        return;
    }

    // Task 24 slice 5: continuation shared by both the injected-MfaService
    // path and the legacy raw-SQL fallback below -- both resolve to the
    // same (publicSub, pendingClientId, pendingRedirectUri, onSuccess)
    // shape once TOTP verification has already succeeded, so the
    // plugin->validateClient/validateRedirectUri/generateAuthorizationCode/
    // exchangeCodeForToken orchestration (an oauth2-domain concern, see
    // MfaService.h's own scope-boundary comment on why this stays outside
    // that class) is written once, not duplicated per path.
    // F-021/F-022 (OIDC Core §3.1.3.7): MFA verify completes the second
    // factor, so the issued code/refresh tokens reflect both password and
    // MFA. auth_time = now (the moment authentication fully completed) and
    // amr = "pwd mfa" (acr will be "2" = MFA in the id_token). Also refresh
    // the session's auth_time/amr so a subsequent authorize silent re-auth
    // in the same browser session picks up the MFA-elevated values.
    // #144: the session writes happen ONLY after the TOTP code actually
    // verified (inside onTotpVerified, and mirrored in the legacy success
    // block below). Writing them here, before verification, let a FAILED
    // verify leave the session elevated to amr="pwd mfa" -- a following
    // authorize silent re-auth would then mint an MFA-claimed code although
    // the second factor never completed (amr must reflect methods actually
    // performed).
    auto mfaNowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()
    )
                        .count();
    int64_t mfaAuthTime = static_cast<int64_t>(mfaNowSecs);
    std::string mfaAmr = "pwd mfa";
    // P0-3 (#257): backup-code consumption outcome threaded into the token
    // response (-1 = the second factor was TOTP; >=0 = a backup code was
    // consumed and this many remain — 0 forces a TOTP re-bind in the UI).
    auto backupRemaining = std::make_shared<int>(-1);
    auto sessionStore = sessionStore_;
    const int64_t sessionTtl = sessionTtlSeconds_;
    auto elevateSessionAfterMfa = [req, mfaAuthTime, mfaAmr, sessionStore, sessionTtl, sharedCb](
                                   std::function<void()> &&done) {
        if (!req->session())
        {
            done();
            return;
        }
        {
            // Session::insert does NOT overwrite an existing key (std::map
            // semantics), so re-writing auth_time/amr requires erase-first —
            // otherwise a password login's amr="pwd" would stick forever and
            // silent re-auth would never pick up the MFA-elevated values.
            // Elevate only after the token exchange and authoritative store
            // commit succeed; a failed commit leaves the password-only MFA
            // transition (including its PKCE challenge) available for retry.
            std::string sessUserId;
            std::string sessSub;
            if (req->session()->find("userId"))
                sessUserId = req->session()->get<std::string>("userId");
            if (req->session()->find("sub"))
                sessSub = req->session()->get<std::string>("sub");
            int32_t internalId = 0;
            try
            {
                if (!sessUserId.empty())
                    internalId = std::stoi(sessUserId);
            }
            catch (...)
            {
            }
            if (internalId <= 0 || sessSub.empty())
            {
                // Bearer-style MFA completion (no first-factor cookie
                // session): nothing to elevate, so issue the tokens without
                // an authoritative session write instead of failing.
                done();
                return;
            }
            ::fulla::drogon::utils::commitAuthenticatedSession(
              sessionStore, sessionTtl, req, internalId, sessSub, mfaAmr, mfaAuthTime,
              [req, sharedCb, sessionStore, done = std::move(done), mfaAuthTime, mfaAmr](
                ::fulla::identity::SessionStoreStatus status) mutable {
                  if (status != ::fulla::identity::SessionStoreStatus::Ok || !req->session())
                  {
                      ::fulla::drogon::utils::revokeRequestSession(sessionStore, req);
                      if (req->session())
                      {
                          req->session()->erase("tracked_in_store");
                          req->session()->erase("session_store_id");
                      }
                      respondError(req, sharedCb, "INTERNAL_ERROR",
                                   "verifyLogin: failed to persist authenticated session");
                      return;
                  }
                  // Session::insert does not overwrite existing keys.
                  req->session()->erase("auth_time");
                  req->session()->insert("auth_time", mfaAuthTime);
                  req->session()->erase("amr");
                  req->session()->insert("amr", mfaAmr);
                  req->session()->erase("mfa_pending");
                  req->session()->erase("mfa_code_challenge");
                  req->session()->erase("mfa_code_challenge_method");
                  req->session()->erase("mfa_resources");
                  done();
              });
        }
    };
    auto onTotpVerified = [sharedCb, req, plugin, clientId, redirectUri, scope, nonce, mfaToken, mfaAuthTime, mfaAmr, backupRemaining, codeVerifier, elevateSessionAfterMfa](
                            std::string publicSub,
                            std::string pendingClientId,
                            std::string pendingRedirectUri,
                            std::function<void(std::function<void()> &&)> clearPendingBinding
                          ) {
        // P0-4 audit fix: the shared issuance guard replaces the former
        // validateClient + validateRedirectUri pair and adds the scope
        // allowlist check neither of them performed.
        plugin->checkCodeIssuanceGuards(
          clientId,
          redirectUri,
          scope,
          [sharedCb,
           req,
           plugin,
           clientId,
           redirectUri,
           publicSub,
           pendingClientId,
           pendingRedirectUri,
           scope,
           nonce,
           mfaAuthTime,
           mfaAmr,
           clearPendingBinding,
           backupRemaining,
           codeVerifier,
           elevateSessionAfterMfa](::OAuth2Plugin::CodeIssuanceGuardResult guard) {
              if (!guard.ok)
              {
                  // #144 contract: verifyLogin answers every client/redirect/
                  // scope rejection with the SAME generic AUTH_INVALID_CREDENTIALS
                  // (401) — distinguishing unknown-client / unregistered-redirect
                  // / over-scope would give a prober an oracle. The guard's
                  // specific reason stays in the server-side log detail.
                  respondError(
                    req,
                    sharedCb,
                    "AUTH_INVALID_CREDENTIALS",
                    "verifyLogin: code issuance guard rejected the request: " + guard.detail
                  );
                  return;
              }

                    if (clientId != pendingClientId || redirectUri != pendingRedirectUri)
                    {
                        respondError(
                          req,
                          sharedCb,
                          "AUTH_INVALID_CREDENTIALS",
                          "verifyLogin: client/redirect_uri does not match login session"
                        );
                        return;
                    }

                    // C4 (RFC 7636): read the first-factor PKCE challenge back
                    // from the session (SessionController::login stored it when
                    // MFA was triggered) and thread it onto the code generation.
                    // The client supplies the matching code_verifier (extracted
                    // above), passed to exchangeCodeForToken below. Without this
                    // the MFA path generated+exchanged with empty PKCE params.
                    std::string sessCodeChallenge;
                    std::string sessCodeChallengeMethod;
                    std::vector<std::string> sessApprovedResources;
                    if (req->session())
                    {
                        if (req->session()->find("mfa_code_challenge"))
                            sessCodeChallenge = req->session()->get<std::string>("mfa_code_challenge");
                        if (req->session()->find("mfa_code_challenge_method"))
                            sessCodeChallengeMethod =
                              req->session()->get<std::string>("mfa_code_challenge_method");
                        if (req->session()->find("mfa_resources"))
                        {
                            if (auto parsed = fulla::oauth2::protocol::parseResourceListJson(
                                  req->session()->get<std::string>("mfa_resources")))
                            {
                                sessApprovedResources = std::move(*parsed);
                            }
                        }
                    }

                    if (!sessCodeChallenge.empty() && sessCodeChallengeMethod != "S256")
                    {
                        respondError(
                          req,
                          sharedCb,
                          "VALIDATION_FORMAT_ERROR",
                          "verifyLogin: code_challenge_method must be 'S256'"
                        );
                        return;
                    }

                    plugin->generateAuthorizationCodeWithResources(
                      clientId,
                      publicSub,
                      scope,
                      redirectUri,
                      sessCodeChallenge,
                      sessCodeChallengeMethod,
                      nonce,
                      [sharedCb,
                       req,
                       plugin,
                       clientId,
                       redirectUri,
                       publicSub,
                       clearPendingBinding,
                       backupRemaining,
                       codeVerifier,
                       elevateSessionAfterMfa](
                        bool success, std::string authCode, std::string genError
                      ) {
                          if (!success)
                          {
                              respondError(
                                req,
                                sharedCb,
                                "INTERNAL_ERROR",
                                "verifyLogin: failed to generate authorization code: " + genError
                              );
                              return;
                          }

                          plugin->exchangeCodeForToken(
                            authCode,
                            clientId,
                            "",
                            redirectUri,
                            codeVerifier,
                            [sharedCb, req, publicSub, clearPendingBinding, backupRemaining,
                             elevateSessionAfterMfa](
                              const Json::Value &tokenResult
                            ) {
                                if (tokenResult.isMember("error"))
                                {
                                    std::string detail =
                                      tokenResult.isMember("error_description")
                                        ? tokenResult["error_description"].asString()
                                        : tokenResult["error"].asString();
                                    respondError(
                                      req,
                                      sharedCb,
                                      "INTERNAL_ERROR",
                                      "verifyLogin: failed to exchange authorization code: " +
                                        detail
                                    );
                                    return;
                                }

                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ae::kMfaVerified,
                                  "success",
                                  req,
                                  publicSub,
                                  "user",
                                  publicSub
                                );

                                Json::Value json = tokenResult;
                                json["message"] = "MFA verification successful";
                                json["mfa_verified"] = true;
                                // P0-3 (#257): surface the backup-code state
                                // when the second factor was a backup code.
                                if (*backupRemaining >= 0)
                                {
                                    json["backup_codes_remaining"] = *backupRemaining;
                                    json["mfa_rebind_required"] = (*backupRemaining == 0);
                                }

                                auto sendSuccess = [sharedCb, json, elevateSessionAfterMfa]() {
                                    elevateSessionAfterMfa([sharedCb, json]() {
                                        (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                                    });
                                };
                                clearPendingBinding(std::move(sendSuccess));
                            }
                          );
                      },
                      mfaAuthTime,
                      mfaAmr,
                      std::nullopt,
                      sessApprovedResources
                    );
              }
          );
    };

    // Task 24 slice 5: prefer the injected MfaService/IUserRepository,
    // falling back to the pre-Task-24 raw SQL when unwired -- same
    // injected-with-fallback pattern established by SessionController's
    // Task 24 slice 4. P2-2: mfaToken is now the PUBLIC subject (login
    // stopped handing out the internal auto-increment id); resolve it via
    // findByPublicSub.
    if (mfaService_ && userRepo_)
    {
        if (mfaToken.empty())
        {
            respondError(
              req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: invalid MFA session"
            );
            return;
        }

        userRepo_->findByPublicSub(
          mfaToken,
          [this, sharedCb, req, code, mfaToken, onTotpVerified, backupRemaining](std::optional<fulla::identity::UserData> user) {
              if (!user)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: invalid MFA session"
                  );
                  return;
              }
              // #54: verifyLogin COMPLETES a login (mints an authorization
              // code + tokens), so the same liveness rules as the login
              // entry apply: a user soft-deleted or locked between the first
              // factor and this second factor must not receive fresh tokens.
              // findByPublicSub already filters deleted_at; locked is checked
              // here.
              int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch()
              )
                                  .count();
              if (user->lockedUntil > nowSecs)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: account is locked"
                  );
                  return;
              }
              std::string publicSub = user->publicSub;
              int32_t userId = user->id;
                    // P0-3 (#257): a failed TOTP attempt falls through to the
                    // backup codes before rejecting; both success routes share
                    // the pending-binding continuation below.
                    auto proceedAfterFactor = std::make_shared<std::function<void()>>(
                      [this, sharedCb, req, userId, publicSub, onTotpVerified]() {
                          mfaService_->getPendingBinding(
                            userId,
                            [this, sharedCb, publicSub, userId, onTotpVerified](
                              std::optional<std::pair<std::string, std::string>> pending
                            ) {
                              std::string pendingClientId = pending ? pending->first : "";
                              std::string pendingRedirectUri = pending ? pending->second : "";
                              auto clearPendingBinding = [this, userId](std::function<void()> &&done) {
                                  mfaService_->clearPendingBinding(
                                    userId, [done = std::move(done)](bool) { done(); }
                                  );
                              };
                              onTotpVerified(
                                publicSub, pendingClientId, pendingRedirectUri, clearPendingBinding
                              );
                          }
                        );
                      });
                    mfaService_->verifyLoginCode(
                      userId,
                      code,
                      [this,
                       sharedCb,
                       req,
                       userId,
                       publicSub,
                       code,
                       onTotpVerified,
                       proceedAfterFactor,
                       backupRemaining](bool codeValid) {
                          if (codeValid)
                          {
                              (*proceedAfterFactor)();
                              return;
                          }
                          attemptBackupCode(
                            userId,
                            publicSub,
                            code,
                            req,
                            [proceedAfterFactor, sharedCb, req, backupRemaining](
                              bool backupOk, int remaining) {
                                if (!backupOk)
                                {
                                    respondError(
                                      req,
                                      sharedCb,
                                      "AUTH_INVALID_CREDENTIALS",
                                      "verifyLogin: TOTP or backup code is incorrect"
                                    );
                                    return;
                                }
                                *backupRemaining = remaining;
                                (*proceedAfterFactor)();
                            });
                      }
                    );
          }
        );
        return;
    }

    // P2-2: legacy fallback — mfaToken is the public subject here too.
    if (mfaToken.empty())
    {
        respondError(req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: invalid MFA session");
        return;
    }

    auto db = ::drogon::app().getDbClient();
    // #54: fallback lookup must match the wired path's liveness rules —
    // deleted_at IS NULL plus a locked check. Previously a soft-deleted user
    // holding an outstanding mfa_token could complete MFA and receive fresh
    // tokens (V024 contract bypass, TOCTOU window between password login and
    // MFA verify).
    try
    {
        Mapper<drogon_model::fulla_db::Users>(db).findBy(
          Criteria(drogon_model::fulla_db::Users::Cols::_public_sub, CompareOperator::EQ, mfaToken) &&
            Criteria(drogon_model::fulla_db::Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, code, mfaToken, req, clientId, redirectUri, scope, nonce, plugin, mfaAuthTime, mfaAmr, elevateSessionAfterMfa](
            const std::vector<drogon_model::fulla_db::Users> &users
          ) {
              if (users.empty())
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: invalid MFA session"
                  );
                  return;
              }

              int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch()
              )
                                  .count();
              if (users[0].getValueOfLockedUntil() > nowSecs)
              {
                  respondError(
                    req, sharedCb, "AUTH_INVALID_CREDENTIALS", "verifyLogin: account is locked"
                  );
                  return;
              }

              const auto &u = users[0];
          std::string secret = u.getValueOfMfaSecret();
          std::string publicSub = u.getValueOfPublicSub();
          auto pcid = u.getMfaPendingClientId();
          std::string pendingClientId = pcid ? *pcid : "";
          auto puri = u.getMfaPendingRedirectUri();
          std::string pendingRedirectUri = puri ? *puri : "";

          const bool totpOk = ::fulla::identity::totp::verifyCode(secret, code, mfaNowSeconds());
          // P0-3 (#257): shared continuation for either second factor (TOTP
          // or a consumed backup code) — the body below is the former
          // TOTP-success branch, unchanged.
          auto finishLegacyVerify = std::make_shared<std::function<void()>>(
            [sharedCb,
             req,
             plugin,
             clientId,
             redirectUri,
             scope,
             nonce,
             mfaToken,
             mfaAuthTime,
             mfaAmr,
             publicSub,
             pendingClientId,
             pendingRedirectUri,
             elevateSessionAfterMfa]() {
              // #144: legacy path mirror of the wired path's issuance guards.
              // Session elevation is deferred until token exchange succeeds.
              // P0-4 audit fix: shared issuance guard (client existence +
              // registered redirect_uri + scope allowlist) replaces the
              // former validateClient + validateRedirectUri pair.
              plugin->checkCodeIssuanceGuards(
                clientId,
                redirectUri,
                scope,
                [sharedCb,
                 req,
                 plugin,
                 clientId,
                 redirectUri,
                 publicSub,
                 pendingClientId,
                 pendingRedirectUri,
                 scope,
                 nonce,
                 mfaToken,
                 mfaAuthTime,
                 mfaAmr,
                 elevateSessionAfterMfa](::OAuth2Plugin::CodeIssuanceGuardResult guard) {
                    if (!guard.ok)
                    {
                        // #144 contract: same generic 401 as the wired path.
                        respondError(
                          req,
                          sharedCb,
                          "AUTH_INVALID_CREDENTIALS",
                          "verifyLogin: code issuance guard rejected the request: " + guard.detail
                        );
                        return;
                    }

                          if (clientId != pendingClientId || redirectUri != pendingRedirectUri)
                          {
                              respondError(
                                req,
                                sharedCb,
                                "AUTH_INVALID_CREDENTIALS",
                                "verifyLogin: client/redirect_uri does not match login session"
                              );
                              return;
                          }

                          std::vector<std::string> legacyApprovedResources;
                          if (req->session() && req->session()->find("mfa_resources"))
                          {
                              if (auto parsed = fulla::oauth2::protocol::parseResourceListJson(
                                    req->session()->get<std::string>("mfa_resources")))
                              {
                                  legacyApprovedResources = std::move(*parsed);
                              }
                          }

                          plugin->generateAuthorizationCodeWithResources(
                            clientId,
                            publicSub,
                            scope,
                            redirectUri,
                            "",
                            "",
                            nonce,
                            [sharedCb, req, plugin, clientId, redirectUri, publicSub, mfaToken,
                             elevateSessionAfterMfa](
                              bool success, std::string authCode, std::string genError
                            ) {
                                if (!success)
                                {
                                    respondError(
                                      req,
                                      sharedCb,
                                      "INTERNAL_ERROR",
                                      "verifyLogin: failed to generate authorization code: " +
                                        genError
                                    );
                                    return;
                                }

                                plugin->exchangeCodeForToken(
                                  authCode,
                                  clientId,
                                  "",
                                  redirectUri,
                                  "",
                                  [sharedCb, req, publicSub, mfaToken, elevateSessionAfterMfa](
                                    const Json::Value &tokenResult
                                  ) {
                                      if (tokenResult.isMember("error"))
                                      {
                                          std::string detail =
                                            tokenResult.isMember("error_description")
                                              ? tokenResult["error_description"].asString()
                                              : tokenResult["error"].asString();
                                          respondError(
                                            req,
                                            sharedCb,
                                            "INTERNAL_ERROR",
                                            "verifyLogin: failed to exchange authorization code: " +
                                              detail
                                          );
                                          return;
                                      }

                                      ::fulla::drogon::adapters::DrogonAuditSink::
                                        logFromRequest(
                                          ::drogon::app()
                                            .getPlugin<::OAuth2Plugin>()
                                            ->getAuditSink(),
                                          ae::kMfaVerified,
                                          "success",
                                          req,
                                          publicSub,
                                          "user",
                                          publicSub
                                        );

                                      Json::Value json = tokenResult;
                                      json["message"] = "MFA verification successful";
                                      json["mfa_verified"] = true;

                                      auto clearDb = ::drogon::app().getDbClient();
                                      auto sendSuccess = [sharedCb, req, json, elevateSessionAfterMfa]() {
                                          elevateSessionAfterMfa([sharedCb, json]() {
                                              (*sharedCb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                                          });
                                      };
                                      if (clearDb)
                                      {
                                          // P2-2: mfaToken is the public subject —
                                          // clear the pending binding by public_sub.
                                          Mapper<drogon_model::fulla_db::Users>(clearDb).findBy(
                                            Criteria(
                                              drogon_model::fulla_db::Users::Cols::_public_sub,
                                              CompareOperator::EQ,
                                              mfaToken
                                            ),
                                            [sendSuccess, clearDb](
                                              const std::vector<drogon_model::fulla_db::Users> &u
                                            ) {
                                                if (u.empty())
                                                {
                                                    sendSuccess();
                                                    return;
                                                }
                                                drogon_model::fulla_db::Users clr = u[0];
                                                clr.setMfaPendingClientIdToNull();
                                                clr.setMfaPendingRedirectUriToNull();
                                                Mapper<drogon_model::fulla_db::Users>(clearDb)
                                                  .update(
                                                    clr,
                                                    [sendSuccess](const size_t) { sendSuccess(); },
                                                    [sendSuccess](
                                                      const ::drogon::orm::DrogonDbException &e
                                                    ) {
                                                        // Recoverable: the
                                                        // request still succeeds.
                                                        LOG_WARN
                                                          << "verifyLogin: failed to clear MFA "
                                                             "pending binding: "
                                                          << e.base().what();
                                                        sendSuccess();
                                                    }
                                                  );
                                            },
                                            [sendSuccess](
                                              const ::drogon::orm::DrogonDbException &e
                                            ) {
                                                // Recoverable: the request
                                                // still succeeds.
                                                LOG_WARN << "verifyLogin: failed to find user for "
                                                            "MFA pending clear: "
                                                         << e.base().what();
                                                sendSuccess();
                                            }
                                          );
                                      }
                                      else
                                      {
                                          sendSuccess();
                                      }
                                  }
                                );
                            },
                            mfaAuthTime,
                            mfaAmr,
                            std::nullopt,
                            legacyApprovedResources
                          );
                    }
                );
              return;
            });
          if (totpOk)
          {
              (*finishLegacyVerify)();
          }
          else
          {
              attemptBackupCode(
                users[0].getValueOfId(),
                publicSub,
                code,
                req,
                [finishLegacyVerify, sharedCb, req](bool backupOk, int /*remaining*/) {
                    if (backupOk)
                    {
                        (*finishLegacyVerify)();
                        return;
                    }
                    respondError(
                      req,
                      sharedCb,
                      "AUTH_INVALID_CREDENTIALS",
                      "verifyLogin: TOTP or backup code is incorrect"
                    );
                });
          }
          },
          [sharedCb, req](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req,
                sharedCb,
                "DB_QUERY_ERROR",
                std::string("MFA login verify failed: ") + e.base().what()
              );
          }
        );
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_QUERY_ERROR", "verifyLogin: find Mapper construction failed"
        );
    }
}

}  // namespace fulla::drogon::controllers
