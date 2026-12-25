#pragma once

// Internal-only shared value-returning step primitives for Pilot 1 (CR-3.1).
// Kept under libs/drogon/src/ (never exported in include/fulla/**) so low-level
// DbClientPtr helpers do not pollute the public SDK surface or create future
// api-diff BREAKING debt when AR-5 sinks ORM access into storage-postgres.

#include <drogon/orm/DbClient.h>
#include <fulla/common/error/ErrorTypes.h>
#include <fulla/common/result/Result.h>
#include <json/json.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace fulla::drogon::services::password_reset_internal
{

inline fulla::common::error::Error makeServiceError(std::string code, std::string detail)
{
    auto err = fulla::common::error::Error::fromCode(std::move(code), "");
    err.details = std::move(detail);
    return err;
}

/// Extract an optional JSON string field safely.
/// Returns false iff the key is present, non-null, and NOT a JSON string
/// (prevents jsoncpp LogicError on arrays/objects and silent coercion on
/// numbers/booleans).
inline bool extractOptionalJsonString(
  const Json::Value &obj,
  const char *key,
  std::string &out
)
{
    if (!obj.isMember(key) || obj[key].isNull())
    {
        return true;
    }
    if (!obj[key].isString())
    {
        return false;
    }
    out = obj[key].asString();
    return true;
}

void findActiveUserIdByEmail(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &normalizedEmail,
  std::function<void(fulla::common::result::Result<int32_t>)> &&cb
);

void insertResetToken(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  const std::string &tokenHash,
  int64_t expiresAt,
  std::function<void(fulla::common::result::Result<bool>)> &&cb
);

void consumeResetToken(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &tokenHash,
  int64_t nowEpochSec,
  std::function<void(fulla::common::result::Result<int32_t>)> &&cb
);

void updateUserPassword(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  const std::string &newHash,
  std::function<void(fulla::common::result::Result<std::string>)> &&cb
);

void revokeAccessTokens(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &publicSub,
  const std::string &userIdStr,
  std::function<void()> &&cb
);

void revokeRefreshTokens(
  const ::drogon::orm::DbClientPtr &db,
  const std::string &publicSub,
  const std::string &userIdStr,
  std::function<void()> &&cb
);

void invalidateOtherResetTokens(
  const ::drogon::orm::DbClientPtr &db,
  int32_t userId,
  std::function<void()> &&cb
);

void revokeBrowserSessions(
  const std::string &sessionKey,
  std::function<void()> &&cb
);

}  // namespace fulla::drogon::services::password_reset_internal
