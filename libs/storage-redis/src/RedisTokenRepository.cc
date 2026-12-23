#include <fulla/storage/redis/RedisTokenRepository.h>
#include <json/json.h>
#include <sstream>
#include <ctime>
#include <atomic>
#include <chrono>

namespace fulla::storage::redis
{

// Task 27.5: callback + DTO aliases for the new base interface; safe at namespace scope here (this
// .cc does not include IOAuth2Storage.h, so no oauth2::* clash).
using OAuth2AccessToken = ::fulla::oauth2::model::OAuth2AccessToken;
using OAuth2RefreshToken = ::fulla::oauth2::model::OAuth2RefreshToken;
using TokenIntrospection = ::fulla::oauth2::model::TokenIntrospection;
using VoidCallback = ITokenRepositoryBase::VoidCallback;
using AccessTokenCallback = ITokenRepositoryBase::AccessTokenCallback;
using RefreshTokenCallback = ITokenRepositoryBase::RefreshTokenCallback;
using TokenIntrospectionCallback = ITokenRepositoryBase::TokenIntrospectionCallback;

using namespace ::drogon;
using namespace ::drogon::nosql;

namespace
{
// Verbatim copies of the anonymous-namespace JSON helpers from
// RedisOAuth2Storage.cc.
Json::Value parseJson(const std::string &jsonStr)
{
    Json::Value root;
    Json::CharReaderBuilder builder;
    std::string errs;
    std::istringstream s(jsonStr);
    if (!Json::parseFromStream(builder, s, &root, &errs))
    {
        LOG_ERROR << "Redis JSON parse error: " << errs;
        return Json::nullValue;
    }
    return root;
}

std::string jsonToString(const Json::Value &json)
{
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";  // Compact output
    return Json::writeString(builder, json);
}
}  // namespace

void RedisTokenRepository::saveAccessToken(const OAuth2AccessToken &token, VoidCallback &&cb)
{
    if (!redisClient_)
    {
        if (cb)
            cb();
        return;
    }
    Json::Value val;
    val["client_id"] = token.clientId;
    val["user_id"] = token.userId;
    val["scope"] = token.scope;
    val["expires_at"] = (Json::Int64)token.expiresAt;
    val["revoked"] = token.revoked;

    // P1: RFC 7662 fields
    val["issued_at"] = (Json::Int64)token.issuedAt;
    val["issuer"] = token.issuer;
    val["audience"] = token.audience;
    val["not_before"] = (Json::Int64)token.notBefore;
    val["introspect_count"] = token.introspectCount;
    val["revoked_at"] = (Json::Int64)token.revokedAt;
    val["revoked_by"] = token.revokedBy;
    // v1.4.0 M1: org binding (omitted when absent so pre-M1 cached
    // entries stay readable without the field).
    if (token.orgId.has_value())
    {
        val["org_id"] = (Json::Int64)*token.orgId;
    }
    // P3-4 D2: RFC 8693 single-hop actor claim & provenance hash.
    if (token.actorClaim.has_value() && !token.actorClaim->empty())
    {
        val["actor_claim"] = *token.actorClaim;
    }
    if (token.exchangedFromTokenHash.has_value() && !token.exchangedFromTokenHash->empty())
    {
        val["exchanged_from_token_hash"] = *token.exchangedFromTokenHash;
    }

    std::string jsonStr = jsonToString(val);

    auto now = std::chrono::system_clock::now();
    size_t nowSec =
      std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    size_t ttl = (token.expiresAt > (int64_t)nowSec) ? (token.expiresAt - nowSec) : 1;

    std::string key = "oauth2:token:" + token.token;
    std::string ttlStr = std::to_string(ttl);

    redisClient_->execCommandAsync(
      [cb](const RedisResult &) {
          if (cb)
              cb();
      },
      [cb](const RedisException &) {
          if (cb)
              cb();
      },
      "SETEX %s %s %s",
      key.c_str(),
      ttlStr.c_str(),
      jsonStr.c_str()
    );
}

void RedisTokenRepository::getAccessToken(const std::string &token, AccessTokenCallback &&cb)
{
    if (!redisClient_)
    {
        cb(std::nullopt);
        return;
    }
    std::string key = "oauth2:token:" + token;
    redisClient_->execCommandAsync(
      [cb, tokenStr = token](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil)
          {
              cb(std::nullopt);
              return;
          }
          std::string jsonStr = result.asString();
          auto json = parseJson(jsonStr);
          if (json.isNull())
          {
              cb(std::nullopt);
              return;
          }
          OAuth2AccessToken accessToken;
          accessToken.token = tokenStr;
          accessToken.clientId = json["client_id"].asString();
          accessToken.userId = json["user_id"].asString();
          accessToken.scope = json["scope"].asString();
          accessToken.expiresAt = json["expires_at"].asInt64();
          accessToken.revoked = json["revoked"].asBool();

          // P1: RFC 7662 fields (with backward compatibility)
          if (json.isMember("issued_at"))
              accessToken.issuedAt = json["issued_at"].asInt64();
          if (json.isMember("issuer"))
              accessToken.issuer = json["issuer"].asString();
          if (json.isMember("audience"))
              accessToken.audience = json["audience"].asString();
          if (json.isMember("not_before"))
              accessToken.notBefore = json["not_before"].asInt64();
          if (json.isMember("introspect_count"))
              accessToken.introspectCount = json["introspect_count"].asInt();
          if (json.isMember("revoked_at"))
              accessToken.revokedAt = json["revoked_at"].asInt64();
          // v1.4.0 M1: org binding (absent in pre-M1 cached entries).
          // Same depth as the sibling ifs above: the pre-existing
          // revoked_by block sat two spaces deeper, which made GCC's
          // -Wmisleading-indentation read the chain as nested
          // (CI linux leg, -Werror).
          if (json.isMember("revoked_by"))
              accessToken.revokedBy = json["revoked_by"].asString();
          if (json.isMember("org_id"))
              accessToken.orgId = json["org_id"].asInt();
          if (json.isMember("actor_claim") && json["actor_claim"].isString())
              accessToken.actorClaim = json["actor_claim"].asString();
          if (
            json.isMember("exchanged_from_token_hash") &&
            json["exchanged_from_token_hash"].isString()
          )
              accessToken.exchangedFromTokenHash = json["exchanged_from_token_hash"].asString();

          cb(accessToken);
      },
      [cb](const RedisException &) { cb(std::nullopt); },
      "GET %s",
      key.c_str()
    );
}

void RedisTokenRepository::saveRefreshToken(const OAuth2RefreshToken &token, VoidCallback &&cb)
{
    if (!redisClient_)
    {
        if (cb)
            cb();
        return;
    }
    Json::Value val;
    val["access_token"] = token.accessToken;
    val["client_id"] = token.clientId;
    val["user_id"] = token.userId;
    val["scope"] = token.scope;
    val["expires_at"] = (Json::Int64)token.expiresAt;
    val["revoked"] = token.revoked;
    val["family_id"] = token.familyId;
    if (token.orgId.has_value())
    {
        val["org_id"] = (Json::Int64)*token.orgId;
    }
    if (token.approvedResources.has_value())
    {
        Json::Value resArr(Json::arrayValue);
        for (const auto &r : *token.approvedResources)
            resArr.append(r);
        val["approved_resources"] = resArr;
    }

    const std::string jsonStr = jsonToString(val);
    const auto nowSec = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      )
        .count()
    );
    const int64_t ttl = (token.expiresAt > nowSec) ? (token.expiresAt - nowSec) : 1;
    const std::string key = "oauth2:refresh:" + token.token;
    const std::string ttlStr = std::to_string(ttl);
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));

    redisClient_->execCommandAsync(
      [self = shared_from_this(), familyId = token.familyId, tokHash = token.token, ttlStr,
       sharedCb](const RedisResult &) {
          if (familyId.empty() || !self->redisClient_)
          {
              if (*sharedCb)
                  (*sharedCb)();
              return;
          }
          const std::string famKey = "oauth2:family:" + familyId;
          self->redisClient_->execCommandAsync(
            [self, famKey, ttlStr, sharedCb](const RedisResult &) {
                self->redisClient_->execCommandAsync(
                  [sharedCb](const RedisResult &) {
                      if (*sharedCb)
                          (*sharedCb)();
                  },
                  [sharedCb](const RedisException &) {
                      if (*sharedCb)
                          (*sharedCb)();
                  },
                  "EXPIRE %s %s",
                  famKey.c_str(),
                  ttlStr.c_str()
                );
            },
            [sharedCb](const RedisException &e) {
                LOG_WARN << "RedisTokenRepository: failed to index refresh family: " << e.what();
                if (*sharedCb)
                    (*sharedCb)();
            },
            "SADD %s %s",
            famKey.c_str(),
            tokHash.c_str()
          );
      },
      [sharedCb](const RedisException &e) {
          LOG_ERROR << "RedisTokenRepository: saveRefreshToken failed: " << e.what();
          if (*sharedCb)
              (*sharedCb)();
      },
      "SETEX %s %s %s",
      key.c_str(),
      ttlStr.c_str(),
      jsonStr.c_str()
    );
}

void RedisTokenRepository::getRefreshToken(const std::string &token, RefreshTokenCallback &&cb)
{
    if (!redisClient_)
    {
        if (cb)
            cb(std::nullopt);
        return;
    }
    const std::string key = "oauth2:refresh:" + token;
    auto sharedCb = std::make_shared<RefreshTokenCallback>(std::move(cb));
    redisClient_->execCommandAsync(
      [sharedCb, tokenStr = token](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil)
          {
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
              return;
          }
          auto json = parseJson(result.asString());
          if (json.isNull() || !json.isObject())
          {
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
              return;
          }
          OAuth2RefreshToken rt;
          rt.token = tokenStr;
          rt.accessToken = json["access_token"].asString();
          rt.clientId = json["client_id"].asString();
          rt.userId = json["user_id"].asString();
          rt.scope = json["scope"].asString();
          rt.expiresAt = json["expires_at"].asInt64();
          rt.revoked = json["revoked"].asBool();
          rt.familyId = json["family_id"].asString();
          if (json.isMember("org_id"))
              rt.orgId = json["org_id"].asInt();
          if (json.isMember("approved_resources") && json["approved_resources"].isArray())
          {
              std::vector<std::string> resources;
              for (const auto &item : json["approved_resources"])
              {
                  if (item.isString())
                      resources.push_back(item.asString());
              }
              rt.approvedResources = std::move(resources);
          }

          const auto nowSec = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch()
            )
              .count()
          );
          if (rt.revoked || rt.expiresAt <= nowSec)
          {
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
              return;
          }
          if (*sharedCb)
              (*sharedCb)(rt);
      },
      [sharedCb](const RedisException &) {
          if (*sharedCb)
              (*sharedCb)(std::nullopt);
      },
      "GET %s",
      key.c_str()
    );
}

void RedisTokenRepository::revokeRefreshToken(const std::string &token, VoidCallback &&cb)
{
    if (!redisClient_)
    {
        if (cb)
            cb();
        return;
    }

    const std::string key = "oauth2:refresh:" + token;
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    redisClient_->execCommandAsync(
      [self = shared_from_this(), key, sharedCb](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil || !self->redisClient_)
          {
              if (*sharedCb)
                  (*sharedCb)();
              return;
          }
          auto json = parseJson(result.asString());
          if (json.isNull() || !json.isObject())
          {
              if (*sharedCb)
                  (*sharedCb)();
              return;
          }
          json["revoked"] = true;
          const std::string updated = jsonToString(json);
          const auto nowSec = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch()
            )
              .count()
          );
          const int64_t exp = json["expires_at"].asInt64();
          const int64_t ttl = (exp > nowSec) ? (exp - nowSec) : 3600;
          const std::string ttlStr = std::to_string(ttl);
          self->redisClient_->execCommandAsync(
            [sharedCb](const RedisResult &) {
                if (*sharedCb)
                    (*sharedCb)();
            },
            [sharedCb](const RedisException &e) {
                LOG_ERROR << "Failed to persist revoked refresh token in Redis: " << e.what();
                if (*sharedCb)
                    (*sharedCb)();
            },
            "SETEX %s %s %s",
            key.c_str(),
            ttlStr.c_str(),
            updated.c_str()
          );
      },
      [sharedCb](const RedisException &e) {
          LOG_ERROR << "Failed to revoke refresh token in Redis: " << e.what();
          if (*sharedCb)
              (*sharedCb)();
      },
      "GET %s",
      key.c_str()
    );
}

void RedisTokenRepository::atomicRevokeRefreshToken(
  const std::string &token,
  RefreshTokenCallback &&cb
)
{
    // Non-atomic GET-then-SETEX; supportsCas() remains false per header contract.
    getRefreshToken(
      token, [self = shared_from_this(), token, cb = std::move(cb)](auto rt) mutable {
          if (!rt || rt->revoked)
          {
              cb(std::nullopt);
              return;
          }
          auto captured = *rt;
          self->revokeRefreshToken(token, [cb = std::move(cb), captured]() { cb(captured); });
      }
    );
}

void RedisTokenRepository::revokeTokenFamily(const std::string &familyId, VoidCallback &&cb)
{
    if (!redisClient_ || familyId.empty())
    {
        if (cb)
            cb();
        return;
    }
    const std::string famKey = "oauth2:family:" + familyId;
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    redisClient_->execCommandAsync(
      [self = shared_from_this(), familyId, sharedCb](const RedisResult &result) {
          if (result.type() != RedisResultType::kArray)
          {
              if (*sharedCb)
                  (*sharedCb)();
              return;
          }
          auto members = result.asArray();
          if (members.empty())
          {
              if (*sharedCb)
                  (*sharedCb)();
              return;
          }
          auto remaining = std::make_shared<std::atomic<size_t>>(members.size());
          for (const auto &member : members)
          {
              const std::string rtHash = member.asString();
              const std::string rtKey = "oauth2:refresh:" + rtHash;
              // Load RT first so we can also revoke its associated access_token
              // (parity with PostgresTokenRepository and MemoryTokenRepository).
              self->redisClient_->execCommandAsync(
                [self, rtHash, remaining, sharedCb](const RedisResult &rtRes) {
                    std::string linkedAccessToken;
                    if (rtRes.type() != RedisResultType::kNil)
                    {
                        auto rtJson = parseJson(rtRes.asString());
                        if (!rtJson.isNull() && rtJson.isObject() &&
                            rtJson.isMember("access_token") && rtJson["access_token"].isString())
                        {
                            linkedAccessToken = rtJson["access_token"].asString();
                        }
                    }
                    auto finishMember = [remaining, sharedCb]() {
                        if (remaining->fetch_sub(1) == 1 && *sharedCb)
                            (*sharedCb)();
                    };
                    self->revokeRefreshToken(rtHash, [self, linkedAccessToken, finishMember]() {
                        if (!linkedAccessToken.empty())
                        {
                            self->revokeAccessToken(
                              linkedAccessToken, "family_revocation", finishMember
                            );
                        }
                        else
                        {
                            finishMember();
                        }
                    });
                },
                [self, rtHash, remaining, sharedCb](const RedisException &) {
                    self->revokeRefreshToken(rtHash, [remaining, sharedCb]() {
                        if (remaining->fetch_sub(1) == 1 && *sharedCb)
                            (*sharedCb)();
                    });
                },
                "GET %s",
                rtKey.c_str()
              );
          }
      },
      [sharedCb, familyId](const RedisException &e) {
          LOG_WARN << "RedisTokenRepository: revokeTokenFamily failed for " << familyId << ": "
                   << e.what();
          if (*sharedCb)
              (*sharedCb)();
      },
      "SMEMBERS %s",
      famKey.c_str()
    );
}

// ========== P1: Token Introspection (RFC 7662) ==========

void RedisTokenRepository::introspectToken(
  const std::string &token,
  TokenIntrospectionCallback &&cb
)
{
    if (!redisClient_)
    {
        TokenIntrospection introspection;
        introspection.active = false;
        cb(introspection);
        return;
    }

    std::string key = "oauth2:token:" + token;
    redisClient_->execCommandAsync(
      [self = shared_from_this(), rawToken = token, cb](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil)
          {
              // Fallback to refresh token key (RFC 7662 2.1).
              self->getRefreshToken(
                rawToken,
                [cb](std::optional<OAuth2RefreshToken> rt) {
                    TokenIntrospection introspection;
                    if (!rt)
                    {
                        introspection.active = false;
                        cb(introspection);
                        return;
                    }
                    introspection.active = true;
                    introspection.clientId = rt->clientId;
                    introspection.tokenType = "Bearer";
                    introspection.exp = rt->expiresAt;
                    introspection.sub = rt->userId;
                    introspection.scope = rt->scope;
                    introspection.orgId = rt->orgId;
                    cb(introspection);
                }
              );
              return;
          }

          std::string jsonStr = result.asString();
          auto json = parseJson(jsonStr);

          if (json.isNull())
          {
              TokenIntrospection introspection;
              introspection.active = false;
              cb(introspection);
              return;
          }

          // Check if token is revoked, expired, or not yet valid
          bool revoked = json["revoked"].asBool();
          int64_t expiresAt = json["expires_at"].asInt64();
          int64_t now = std::time(nullptr);

          const auto notBefore = json.get("not_before", Json::Int64{0}).asInt64();
          if (revoked || expiresAt < now || notBefore > now)
          {
              TokenIntrospection introspection;
              introspection.active = false;
              cb(introspection);
              return;
          }

          // Token is active, populate introspection data
          TokenIntrospection introspection;
          introspection.active = true;
          introspection.clientId = json["client_id"].asString();
          introspection.tokenType = "Bearer";
          introspection.exp = expiresAt;

          // P1 fields (with backward compatibility)
          if (json.isMember("issued_at"))
              introspection.iat = json["issued_at"].asInt64();
          else
              introspection.iat = now;

          // F-016: no hardcoded fallback issuer; an empty iss lets the
          // introspect controller backfill from the configured issuer.
          if (json.isMember("issuer"))
              introspection.iss = json["issuer"].asString();

          if (json.isMember("audience"))
              introspection.aud = json["audience"].asString();

          if (json.isMember("not_before"))
              introspection.nbf = json["not_before"].asInt64();
          else
              introspection.nbf = now;

          introspection.sub = json["user_id"].asString();
          introspection.scope = json["scope"].asString();
          // v1.4.0 M1: org binding (absent in pre-M1 cached entries).
          if (json.isMember("org_id"))
              introspection.orgId = json["org_id"].asInt();
          // P3-4 D2: RFC 8693 single-hop actor claim.
          if (json.isMember("actor_claim") && json["actor_claim"].isString())
              introspection.actorClaim = json["actor_claim"].asString();

          cb(introspection);
      },
      [cb](const RedisException &) {
          TokenIntrospection introspection;
          introspection.active = false;
          cb(introspection);
      },
      "GET %s",
      key.c_str()
    );
}

void RedisTokenRepository::incrementIntrospectCount(const std::string &token, VoidCallback &&cb)
{
    if (!redisClient_)
    {
        if (cb)
            cb();
        return;
    }

    std::string key = "oauth2:token:" + token;
    redisClient_->execCommandAsync(
      [cb](const RedisResult & /*result*/) {
          // Note: Redis doesn't have atomic increment for JSON fields
          // We need to get the JSON, update the field, and set it back
          // For now, this is a no-op in Redis storage to avoid race conditions
          // The introspect_count is mainly for monitoring in PostgreSQL
          if (cb)
              cb();
      },
      [cb](const RedisException &) {
          if (cb)
              cb();
      },
      "GET %s",
      key.c_str()
    );
}

// ========== P1: Token Revocation (RFC 7009) ==========

void RedisTokenRepository::revokeAccessToken(
  const std::string &token,
  const std::string &revokedBy,
  VoidCallback &&cb
)
{
    if (!redisClient_)
    {
        if (cb)
            cb();
        return;
    }

    std::string key = "oauth2:token:" + token;
    auto sharedCb = std::make_shared<VoidCallback>(std::move(cb));
    redisClient_->execCommandAsync(
      [self = shared_from_this(), sharedCb, key, token, revokedBy](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil)
          {
              // Fallback to refresh token revocation (RFC 7009 parity with Memory/Postgres).
              self->revokeRefreshToken(token, [sharedCb]() {
                  if (*sharedCb)
                      (*sharedCb)();
              });
              return;
          }

          // Token exists, revoke it by updating JSON
          std::string jsonStr = result.asString();
          auto json = parseJson(jsonStr);
          if (!json.isNull())
          {
              json["revoked"] = true;
              json["revoked_at"] = (Json::Int64)std::time(nullptr);
              json["revoked_by"] = revokedBy;

              std::string updatedJsonStr = jsonToString(json);

              // Update the token with revoked status
              // Note: This is not atomic, but acceptable for Redis cache
              self->redisClient_->execCommandAsync(
                [sharedCb](const RedisResult &) {
                    LOG_INFO << "Token revoked successfully in Redis";
                    if (*sharedCb)
                        (*sharedCb)();
                },
                [sharedCb](const RedisException &) {
                    LOG_ERROR << "Failed to update revoked token in Redis";
                    if (*sharedCb)
                        (*sharedCb)();
                },
                "SETEX %s %s %s",
                key.c_str(),
                "3600",  // Keep for 1 hour (cleanup will handle it)
                updatedJsonStr.c_str()
              );
          }
          else
          {
              if (*sharedCb)
                  (*sharedCb)();
          }
      },
      [sharedCb](const RedisException &) {
          // Token doesn't exist or Redis error
          // Return success per RFC 7009 (prevent token probing)
          if (*sharedCb)
              (*sharedCb)();
      },
      "GET %s",
      key.c_str()
    );
}

// ========== Cleanup ==========

void RedisTokenRepository::purgeExpired()
{
    // Verbatim preservation of RedisOAuth2Storage::deleteExpiredData()'s
    // documented no-op: access/refresh tokens are stored with SETEX, so
    // Redis's own key TTL mechanism purges them.
    LOG_DEBUG << "RedisTokenRepository::purgeExpired called (No-op, relying on Redis TTL)";
}

}  // namespace fulla::storage::redis
