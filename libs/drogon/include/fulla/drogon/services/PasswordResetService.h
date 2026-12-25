#pragma once

// Task B5 (fulla-sdk-refactor): application-service extraction for the
// password-reset non-admin domain. Replaces raw SQL in PasswordResetController
// with Mapper<T> + Criteria on ORM Users/PasswordResetTokens models (per
// db-operations.md). The UPDATE...RETURNING and bulk token-revocation UPDATEs
// are documented raw-SQL exemptions.
//
// Pilot 1 (CR-3.1): value-returning shared step primitives (Result<T>) are
// exposed alongside the legacy callback entry points so the frozen callback
// flow and the coroutine twin share a single implementation of every DB and
// session step with zero business-logic duplication.

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/orm/DbClient.h>
#include <fulla/common/result/Result.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace fulla::identity
{
class ISessionStore;
}

namespace fulla::drogon::services
{

class PasswordResetService
{
  public:
    using ResponseCallback =
      std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>>;

    // ---- POST /api/password-reset/request ----
    static void requestReset(const ::drogon::HttpRequestPtr &req, ResponseCallback cb);

    // ---- POST /api/password-reset/confirm ----
    static void confirmReset(const ::drogon::HttpRequestPtr &req, ResponseCallback cb);

    // Wire the process session store so confirmReset revokes active browser
    // sessions alongside OAuth2 access/refresh tokens.
    static void setSessionStore(std::shared_ptr<fulla::identity::ISessionStore> store);

    // ---- Value-returning shared step primitives (Pilot 1 / CR-3.1) ----
    static void findActiveUserIdByEmail(
      const ::drogon::orm::DbClientPtr &db,
      const std::string &normalizedEmail,
      std::function<void(fulla::common::result::Result<int32_t>)> &&cb
    );

    static void insertResetToken(
      const ::drogon::orm::DbClientPtr &db,
      int32_t userId,
      const std::string &tokenHash,
      int64_t expiresAt,
      std::function<void(fulla::common::result::Result<bool>)> &&cb
    );

    static void consumeResetToken(
      const ::drogon::orm::DbClientPtr &db,
      const std::string &tokenHash,
      int64_t nowEpochSec,
      std::function<void(fulla::common::result::Result<int32_t>)> &&cb
    );

    static void updateUserPassword(
      const ::drogon::orm::DbClientPtr &db,
      int32_t userId,
      const std::string &newHash,
      std::function<void(fulla::common::result::Result<std::string>)> &&cb
    );

    static void revokeAccessTokens(
      const ::drogon::orm::DbClientPtr &db,
      const std::string &publicSub,
      const std::string &userIdStr,
      std::function<void()> &&cb
    );

    static void revokeRefreshTokens(
      const ::drogon::orm::DbClientPtr &db,
      const std::string &publicSub,
      const std::string &userIdStr,
      std::function<void()> &&cb
    );

    static void invalidateOtherResetTokens(
      const ::drogon::orm::DbClientPtr &db,
      int32_t userId,
      std::function<void()> &&cb
    );

    static void revokeBrowserSessions(
      const std::string &sessionKey,
      std::function<void()> &&cb
    );
};

}  // namespace fulla::drogon::services
