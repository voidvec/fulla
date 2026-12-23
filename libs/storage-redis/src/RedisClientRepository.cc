#include <fulla/storage/redis/RedisClientRepository.h>
#include <fulla/common/utils/ConstantTimeCompare.h>
#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>
#include <json/json.h>
#include <sstream>
#include <algorithm>

// NOTE: the original RedisOAuth2Storage emitted an OperationTimer metric here
// via <fulla/drogon/observability/Metrics.h> (owned by OAuth2Plugin). That
// header is not yet relocated to libs/drogon (scheduled for Phase 3 of the
// fulla-sdk-refactor, see .kiro/specs/fulla-sdk-refactor/
// DIRECTORY_RESTRUCTURE_PLAN.md §3b). storage-postgres/storage-memory -- the
// sibling packages this mirrors -- shed the same coupling during their
// migrations and carry no OAuth2Plugin include. To keep this package
// self-contained against its declared deps (Drogon + jsoncpp +
// fulla::oauth2) and avoid a storage-redis -> OAuth2Plugin dependency
// cycle (this package is added BEFORE OAuth2Plugin in the root CMakeLists),
// the OperationTimer instrumentation is dropped here. It will return when
// observability relocates to libs/drogon/observability/ in Phase 3 and
// becomes a proper (cycle-free) dependency of this package.

namespace fulla::storage::redis
{

// Task 27.5: callback + DTO aliases for the new base interface; safe at namespace scope here (this
// .cc does not include IOAuth2Storage.h, so no oauth2::* clash).
using OAuth2Client = ::fulla::oauth2::model::OAuth2Client;
using ClientCallback = IClientRepositoryBase::ClientCallback;
using BoolCallback = IClientRepositoryBase::BoolCallback;

using namespace ::drogon;
using namespace ::drogon::nosql;

namespace
{
// Verbatim copy of the anonymous-namespace JSON helper from
// RedisOAuth2Storage.cc -- used by getClient below (validateClient in the
// original didn't need it).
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
}  // namespace

void RedisClientRepository::getClient(const std::string &clientId, ClientCallback &&cb)
{
    if (!redisClient_)
    {
        LOG_ERROR << "Redis client is not initialized!";
        cb(std::nullopt);
        return;
    }
    const std::string redisKey = "oauth2:client:" + clientId;
    redisClient_->execCommandAsync(
      [cb, clientId](const RedisResult &result) {
          if (result.type() == RedisResultType::kNil || result.type() != RedisResultType::kArray)
          {
              cb(std::nullopt);
              return;
          }
          auto arr = result.asArray();
          if (arr.empty())
          {
              cb(std::nullopt);
              return;
          }

          OAuth2Client client;
          client.clientId = clientId;
          // Fail-closed default: absent client_type is treated as CONFIDENTIAL.
          client.clientType = ::fulla::oauth2::model::ClientType::CONFIDENTIAL;
          for (size_t i = 0; i < arr.size(); i += 2)
          {
              if (i + 1 >= arr.size())
                  break;
              std::string key = arr[i].asString();
              std::string val = arr[i + 1].asString();
              if (key == "secret")
                  client.clientSecretHash = val;
              else if (key == "salt")
                  client.salt = val;
              else if (key == "client_type")
              {
                  client.clientType = (val == "PUBLIC")
                                        ? ::fulla::oauth2::model::ClientType::PUBLIC
                                        : ::fulla::oauth2::model::ClientType::CONFIDENTIAL;
              }
              else if (key == "redirect_uris")
              {
                  auto json = parseJson(val);
                  if (json.isArray())
                  {
                      for (const auto &uri : json)
                      {
                          if (uri.isString())
                              client.redirectUris.push_back(uri.asString());
                      }
                  }
              }
              else if (key == "post_logout_redirect_uris")
              {
                  auto json = parseJson(val);
                  if (json.isArray())
                  {
                      for (const auto &uri : json)
                      {
                          if (uri.isString())
                              client.postLogoutRedirectUris.push_back(uri.asString());
                      }
                  }
              }
              else if (key == "allowed_scopes")
              {
                  auto json = parseJson(val);
                  if (json.isArray())
                  {
                      for (const auto &s : json)
                      {
                          if (s.isString())
                              client.allowedScopes.push_back(s.asString());
                      }
                  }
              }
              else if (key == "allowed_grant_types")
              {
                  auto json = parseJson(val);
                  if (json.isArray())
                  {
                      for (const auto &g : json)
                      {
                          if (g.isString())
                              client.allowedGrantTypes.push_back(g.asString());
                      }
                  }
              }
              else if (key == "allowed_resources")
              {
                  auto json = parseJson(val);
                  if (json.isArray())
                  {
                      for (const auto &r : json)
                      {
                          if (r.isString())
                              client.allowedResources.push_back(r.asString());
                      }
                  }
              }
              else if (key == "offline_access_policy")
              {
                  if (val == "legacy" || val == "strict")
                      client.offlineAccessPolicy = val;
              }
              else if (key == "token_endpoint_auth_method")
              {
                  client.tokenEndpointAuthMethod = val;
              }
              else if (key == "jwks")
              {
                  client.jwksJson = val;
              }
              else if (key == "require_pushed_authorization_requests")
              {
                  client.requirePushedAuthorizationRequests = (val == "true" || val == "1");
              }
          }
          cb(client);
      },
      [cb](const RedisException &e) {
          LOG_ERROR << "Redis getClient error: " << e.what();
          cb(std::nullopt);
      },
      "HGETALL %s",
      redisKey.c_str()
    );
}

void RedisClientRepository::validateClient(
  const std::string &clientId,
  const std::string &clientSecret,
  BoolCallback &&cb
)
{
    if (!redisClient_)
    {
        LOG_ERROR << "Redis client is not initialized!";
        cb(false);
        return;
    }
    LOG_DEBUG << "validateClient called for: " << clientId;
    const std::string redisKey = "oauth2:client:" + clientId;
    if (clientSecret.empty())
    {
        // Only PUBLIC clients may authenticate with an empty client_secret;
        // CONFIDENTIAL clients (or hashes omitting client_type) fail closed.
        redisClient_->execCommandAsync(
          [cb](const RedisResult &result) {
              cb(result.type() == RedisResultType::kString && result.asString() == "PUBLIC");
          },
          [cb](const RedisException &e) {
              LOG_ERROR << "Redis HGET client_type error: " << e.what();
              cb(false);
          },
          "HGET %s client_type",
          redisKey.c_str()
        );
    }
    else
    {
        redisClient_->execCommandAsync(
          [cb, inputSecret = clientSecret](const RedisResult &result) {
              LOG_DEBUG << "validateClient HMGET result received";
              if (
                result.type() == RedisResultType::kNil || result.type() != RedisResultType::kArray
              )
              {
                  cb(false);
                  return;
              }
              auto arr = result.asArray();
              if (arr.size() < 3)
              {
                  cb(false);
                  return;
              }
              if (arr[2].type() == RedisResultType::kString && arr[2].asString() == "PUBLIC")
              {
                  cb(true);
                  return;
              }
              if (arr[0].type() == RedisResultType::kNil || arr[1].type() == RedisResultType::kNil)
              {
                  // HMGET returns an array of nil elements (not a top-level
                  // nil) when the hash key doesn't exist or the requested
                  // fields are missing. RedisResult::asString() throws for
                  // a kNil element, so this must be checked before calling
                  // it (bug fix: previously crashed the process here for a
                  // nonexistent client with a non-empty secret).
                  cb(false);
                  return;
              }

              std::string storedHash = arr[0].asString();
              std::string salt = arr[1].asString();
              std::string input = inputSecret + salt;
              std::string calculatedHash = ::drogon::utils::getSha256(input.data(), input.length());

              // Case-insensitive comparison
              std::transform(
                calculatedHash.begin(), calculatedHash.end(), calculatedHash.begin(), ::tolower
              );
              std::transform(storedHash.begin(), storedHash.end(), storedHash.begin(), ::tolower);

              // F-004 (OAuth 2.0 Security BCP §4.9): constant-time compare.
              // The previous std::string::operator== short-circuits on the
              // first differing byte (timing side channel). The debug log
              // that printed the match result was removed for the same
              // reason (comparison-outcome leakage).
              size_t cmpLen = (calculatedHash.length() < storedHash.length())
                                ? calculatedHash.length()
                                : storedHash.length();
              bool match =
                (::fulla::common::utils::constantTimeMemcmp(
                   calculatedHash.c_str(), storedHash.c_str(), cmpLen
                 ) == 0) &&
                calculatedHash.length() == storedHash.length();
              cb(match);
          },
          [cb](const RedisException &e) {
              LOG_ERROR << "Redis validateClient HMGET error: " << e.what();
              cb(false);
          },
          "HMGET %s secret salt client_type",
          redisKey.c_str()
        );
    }
}

}  // namespace fulla::storage::redis
