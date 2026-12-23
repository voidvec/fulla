#pragma once

#include <drogon/drogon.h>
#include <drogon/orm/Result.h>
#include <string>

namespace fulla::drogon::utils
{

/// Propagate bulk-revoked access token hashes into the Redis read-through
/// token cache (matching RedisCachedTokenRepository key schema).
/// Safe no-op in deployments without a default Redis client.
inline void invalidateRevokedAccessTokensInRedis(const ::drogon::orm::Result &rows)
{
    if (rows.empty())
    {
        return;
    }
    try
    {
        auto redis = ::drogon::app().getRedisClient("default");
        if (!redis)
        {
            return;
        }
        for (const auto &row : rows)
        {
            const std::string tokHash = row["token"].as<std::string>();
            if (tokHash.empty())
            {
                continue;
            }
            const std::string revokedKey = "fulla:cache:token:revoked:" + tokHash;
            const std::string accessKey = "fulla:cache:token:access:" + tokHash;
            const std::string introspectKey = "fulla:cache:token:introspect:" + tokHash;
            redis->execCommandAsync(
              [](const ::drogon::nosql::RedisResult &) {},
              [](const ::drogon::nosql::RedisException &) {},
              "SET %s 1 EX 120",
              revokedKey.c_str()
            );
            redis->execCommandAsync(
              [](const ::drogon::nosql::RedisResult &) {},
              [](const ::drogon::nosql::RedisException &) {},
              "DEL %s %s",
              accessKey.c_str(),
              introspectKey.c_str()
            );
        }
    }
    catch (...)
    {
        // Redis not configured in DB-only deployments; DB revocation already committed.
    }
}

}  // namespace fulla::drogon::utils
