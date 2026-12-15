#pragma once

#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/oauth2/protocol/ClientAssertionVerifier.h>
#include <fulla/oauth2/protocol/ParService.h>
#include <fulla/storage/postgres/models/Oauth2ClientAssertionJtis.h>
#include <fulla/storage/postgres/models/Oauth2PushedAuthorizationRequests.h>

#include <drogon/drogon.h>
#include <drogon/nosql/RedisClient.h>
#include <json/json.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>

namespace fulla::drogon::plugin_detail
{

inline std::string serializeParRequest(const fulla::oauth2::protocol::ParRequest &req)
{
    Json::Value v(Json::objectValue);
    v["client_id"] = req.clientId;
    v["response_type"] = req.responseType;
    v["redirect_uri"] = req.redirectUri;
    v["scope"] = req.scope;
    v["state"] = req.state;
    v["code_challenge"] = req.codeChallenge;
    v["code_challenge_method"] = req.codeChallengeMethod;
    v["nonce"] = req.nonce;
    v["prompt"] = req.prompt;
    v["max_age"] = req.maxAge;
    v["org_id"] = req.orgId;
    v["from_par"] = req.fromPar;
    Json::Value resArr(Json::arrayValue);
    for (const auto &r : req.resources)
        resArr.append(r);
    v["resources"] = resArr;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, v);
}

inline bool deserializeParRequest(const std::string &payloadJson, fulla::oauth2::protocol::ParRequest &out)
{
    Json::CharReaderBuilder builder;
    Json::Value v;
    std::string errs;
    std::istringstream ss(payloadJson);
    if (!Json::parseFromStream(builder, ss, &v, &errs) || !v.isObject())
        return false;
    auto strField = [&v](const char *k) -> std::string {
        return (v.isMember(k) && v[k].isString()) ? v[k].asString() : std::string();
    };
    out.clientId = strField("client_id");
    out.responseType = strField("response_type");
    out.redirectUri = strField("redirect_uri");
    out.scope = strField("scope");
    out.state = strField("state");
    out.codeChallenge = strField("code_challenge");
    out.codeChallengeMethod = strField("code_challenge_method");
    out.nonce = strField("nonce");
    out.prompt = strField("prompt");
    out.maxAge = strField("max_age");
    out.orgId = strField("org_id");
    // Pre-R2 PAR rows lack "from_par"; default true when absent so existing PAR
    // transactions stored before R2 keep their PAR-origin status.
    out.fromPar = (v.isMember("from_par") && v["from_par"].isBool()) ? v["from_par"].asBool() : true;
    out.resources.clear();
    if (v.isMember("resources") && v["resources"].isArray())
    {
        for (const auto &item : v["resources"])
        {
            if (item.isString())
                out.resources.push_back(item.asString());
        }
    }
    return true;
}

// N2 (P1) fix: Postgres-backed shared PAR store (V049 oauth2_pushed_authorization_requests).
class PostgresParStore : public fulla::oauth2::protocol::IParStore
{
  public:
    explicit PostgresParStore(::drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

    bool save(const fulla::oauth2::protocol::ParRecord &record) override
    {
        if (!db_)
            return false;
        try
        {
            const std::string uriHash = ::fulla::drogon::utils::hashToken(record.requestUri);
            const std::string payload = serializeParRequest(record.request);
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests> mapper(db_);
            ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests row;
            row.setRequestUriHash(uriHash);
            row.setClientId(record.request.clientId);
            row.setPayloadJson(payload);
            row.setExpiresAt(record.expiresAt);
            row.setConsumed(false);
            mapper.insert(row);
            return true;
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresParStore::save failed: " << e.what();
            return false;
        }
        catch (...)
        {
            LOG_ERROR << "PostgresParStore::save failed with unknown exception";
            return false;
        }
    }

    fulla::oauth2::protocol::ParConsumeResult consume(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs) override
    {
        if (!db_)
            return {fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt};
        try
        {
            const std::string uriHash = ::fulla::drogon::utils::hashToken(requestUri);
            // Documented raw-SQL exemption (db-operations.md): atomic UPDATE ... RETURNING
            // guarantees cross-replica single-use consumption of a PAR request_uri.
            auto r = db_->execSqlSync(
              "UPDATE oauth2_pushed_authorization_requests "
              "SET consumed = TRUE "
              "WHERE request_uri_hash = $1 AND client_id = $2 "
              "AND consumed = FALSE AND expires_at > $3 "
              "RETURNING payload_json",
              uriHash, clientId, nowSecs);
            if (r.empty())
                return {fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt};
            fulla::oauth2::protocol::ParRequest parsed;
            if (!deserializeParRequest(r[0]["payload_json"].as<std::string>(), parsed))
                return {fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt};
            return {fulla::oauth2::protocol::ParConsumeStatus::Ok, std::move(parsed)};
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresParStore::consume failed: " << e.what();
            return {fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt};
        }
        catch (...)
        {
            LOG_ERROR << "PostgresParStore::consume failed with unknown exception";
            return {fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt};
        }
    }

    void purgeExpired(int64_t nowSecs) override
    {
        purgeExpiredAsync(nowSecs);
    }

    void saveAsync(
      const fulla::oauth2::protocol::ParRecord &record,
      std::function<void(bool)> &&cb) override
    {
        auto sharedCb = std::make_shared<std::function<void(bool)>>(std::move(cb));
        if (!db_)
        {
            if (*sharedCb)
                (*sharedCb)(false);
            return;
        }
        const std::string uriHash = ::fulla::drogon::utils::hashToken(record.requestUri);
        const std::string payload = serializeParRequest(record.request);
        ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests row;
        row.setRequestUriHash(uriHash);
        row.setClientId(record.request.clientId);
        row.setPayloadJson(payload);
        row.setExpiresAt(record.expiresAt);
        row.setConsumed(false);
        try
        {
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests> mapper(db_);
            mapper.insert(
              row,
              [sharedCb](const ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests &) {
                  if (*sharedCb)
                      (*sharedCb)(true);
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "PostgresParStore::saveAsync failed: " << e.base().what();
                  if (*sharedCb)
                      (*sharedCb)(false);
              });
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresParStore::saveAsync Mapper construction failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)(false);
        }
        catch (...)
        {
            LOG_ERROR << "PostgresParStore::saveAsync Mapper construction failed";
            if (*sharedCb)
                (*sharedCb)(false);
        }
    }

    void consumeAsync(
      const std::string &requestUri,
      const std::string &clientId,
      int64_t nowSecs,
      std::function<void(fulla::oauth2::protocol::ParConsumeResult)> &&cb) override
    {
        auto sharedCb =
          std::make_shared<std::function<void(fulla::oauth2::protocol::ParConsumeResult)>>(
            std::move(cb));
        if (!db_)
        {
            if (*sharedCb)
                (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
            return;
        }
        const std::string uriHash = ::fulla::drogon::utils::hashToken(requestUri);
        try
        {
            // Documented raw-SQL exemption (db-operations.md): atomic UPDATE ... RETURNING
            // guarantees cross-replica single-use consumption of a PAR request_uri.
            db_->execSqlAsync(
              "UPDATE oauth2_pushed_authorization_requests "
              "SET consumed = TRUE "
              "WHERE request_uri_hash = $1 AND client_id = $2 "
              "AND consumed = FALSE AND expires_at > $3 "
              "RETURNING payload_json",
              [sharedCb](const ::drogon::orm::Result &r) {
                  if (!*sharedCb)
                      return;
                  if (r.empty())
                  {
                      (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
                      return;
                  }
                  fulla::oauth2::protocol::ParRequest parsed;
                  if (!deserializeParRequest(r[0]["payload_json"].as<std::string>(), parsed))
                  {
                      (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
                      return;
                  }
                  (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::Ok, std::move(parsed)});
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "PostgresParStore::consumeAsync failed: " << e.base().what();
                  if (*sharedCb)
                      (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
              },
              uriHash, clientId, nowSecs);
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresParStore::consumeAsync exec setup failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
        }
        catch (...)
        {
            LOG_ERROR << "PostgresParStore::consumeAsync exec setup failed";
            if (*sharedCb)
                (*sharedCb)({fulla::oauth2::protocol::ParConsumeStatus::NotFound, std::nullopt});
        }
    }

    void purgeExpiredAsync(int64_t nowSecs) override
    {
        if (!db_)
            return;
        try
        {
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests> mapper(db_);
            mapper.deleteBy(
              ::drogon::orm::Criteria(
                ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests::Cols::_expires_at,
                ::drogon::orm::CompareOperator::LT,
                nowSecs),
              [](const size_t) {},
              [](const ::drogon::orm::DrogonDbException &e) {
                  LOG_WARN << "PostgresParStore::purgeExpiredAsync failed: " << e.base().what();
              });
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "PostgresParStore::purgeExpiredAsync Mapper construction failed: " << e.what();
        }
        catch (...)
        {
            LOG_WARN << "PostgresParStore::purgeExpiredAsync Mapper construction failed";
        }
    }

  private:
    ::drogon::orm::DbClientPtr db_;
};

// N2 (P1) fix: Redis-backed single-use JTI replay cache using atomic SET NX EX.
class RedisJtiReplayCache : public fulla::oauth2::protocol::IJtiReplayCache
{
  public:
    explicit RedisJtiReplayCache(::drogon::nosql::RedisClientPtr redis)
        : redis_(std::move(redis))
    {
    }

    bool consume(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs) override
    {
        if (!redis_)
            return false;
        const int64_t ttl = std::max<int64_t>(1, expiresAt - nowSecs);
        const std::string key = makeKey(clientId, jti);
        try
        {
            auto r = redis_->execCommandSync<bool>(
              [](const ::drogon::nosql::RedisResult &res) {
                  return res.type() != ::drogon::nosql::RedisResultType::kNil &&
                         res.asString() == "OK";
              },
              "SET %s 1 EX %lld NX",
              key.c_str(),
              static_cast<long long>(ttl));
            return r;
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "RedisJtiReplayCache::consume failed: " << e.what();
            return false;
        }
        catch (...)
        {
            LOG_ERROR << "RedisJtiReplayCache::consume failed";
            return false;
        }
    }

    void consumeAsync(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs,
      std::function<void(bool)> &&cb) override
    {
        auto sharedCb = std::make_shared<std::function<void(bool)>>(std::move(cb));
        if (!redis_)
        {
            if (*sharedCb)
                (*sharedCb)(false);
            return;
        }
        const int64_t ttl = std::max<int64_t>(1, expiresAt - nowSecs);
        const std::string key = makeKey(clientId, jti);
        try
        {
            redis_->execCommandAsync(
              [sharedCb](const ::drogon::nosql::RedisResult &res) {
                  const bool fresh =
                    res.type() != ::drogon::nosql::RedisResultType::kNil &&
                    res.asString() == "OK";
                  if (*sharedCb)
                      (*sharedCb)(fresh);
              },
              [sharedCb](const std::exception &e) {
                  LOG_ERROR << "RedisJtiReplayCache::consumeAsync failed: " << e.what();
                  if (*sharedCb)
                      (*sharedCb)(false);
              },
              "SET %s 1 EX %lld NX",
              key.c_str(),
              static_cast<long long>(ttl));
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "RedisJtiReplayCache::consumeAsync setup failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)(false);
        }
        catch (...)
        {
            LOG_ERROR << "RedisJtiReplayCache::consumeAsync setup failed";
            if (*sharedCb)
                (*sharedCb)(false);
        }
    }

  private:
    static std::string makeKey(const std::string &clientId, const std::string &jti)
    {
        return "fulla:jti:" + ::fulla::drogon::utils::hashToken(clientId + ":" + jti);
    }

    ::drogon::nosql::RedisClientPtr redis_;
};

// N2 (P1) fix: Postgres-backed single-use JTI replay cache (V051 oauth2_client_assertion_jtis),
// used for multi-replica deployments without Redis.
class PostgresJtiReplayCache : public fulla::oauth2::protocol::IJtiReplayCache
{
  public:
    explicit PostgresJtiReplayCache(::drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

    bool consume(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs) override
    {
        if (!db_)
            return false;
        try
        {
            // Documented raw-SQL exemption (db-operations.md): INSERT ... ON CONFLICT
            // provides atomic single-use JTI reservation across replicas.
            auto r = db_->execSqlSync(
              "INSERT INTO oauth2_client_assertion_jtis (client_id, jti, expires_at) "
              "VALUES ($1, $2, $3) "
              "ON CONFLICT (client_id, jti) DO NOTHING "
              "RETURNING jti",
              clientId, jti, expiresAt);
            (void)nowSecs;
            return !r.empty();
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresJtiReplayCache::consume failed: " << e.what();
            return false;
        }
        catch (...)
        {
            LOG_ERROR << "PostgresJtiReplayCache::consume failed";
            return false;
        }
    }

    void consumeAsync(
      const std::string &clientId,
      const std::string &jti,
      int64_t expiresAt,
      int64_t nowSecs,
      std::function<void(bool)> &&cb) override
    {
        auto sharedCb = std::make_shared<std::function<void(bool)>>(std::move(cb));
        if (!db_)
        {
            if (*sharedCb)
                (*sharedCb)(false);
            return;
        }
        // Best-effort async prune of expired JTI rows via Mapper + Criteria.
        try
        {
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2ClientAssertionJtis> mapper(db_);
            mapper.deleteBy(
              ::drogon::orm::Criteria(
                ::drogon_model::fulla_db::Oauth2ClientAssertionJtis::Cols::_expires_at,
                ::drogon::orm::CompareOperator::LT,
                nowSecs),
              [](const size_t) {},
              [](const ::drogon::orm::DrogonDbException &) {});
        }
        catch (...)
        {
            // Prune is best-effort; proceed to atomic reserve below.
        }
        try
        {
            // Documented raw-SQL exemption (db-operations.md): INSERT ... ON CONFLICT
            // provides atomic single-use JTI reservation across replicas.
            db_->execSqlAsync(
              "INSERT INTO oauth2_client_assertion_jtis (client_id, jti, expires_at) "
              "VALUES ($1, $2, $3) "
              "ON CONFLICT (client_id, jti) DO NOTHING "
              "RETURNING jti",
              [sharedCb](const ::drogon::orm::Result &r) {
                  if (*sharedCb)
                      (*sharedCb)(!r.empty());
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "PostgresJtiReplayCache::consumeAsync failed: " << e.base().what();
                  if (*sharedCb)
                      (*sharedCb)(false);
              },
              clientId, jti, expiresAt);
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "PostgresJtiReplayCache::consumeAsync setup failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)(false);
        }
        catch (...)
        {
            LOG_ERROR << "PostgresJtiReplayCache::consumeAsync setup failed";
            if (*sharedCb)
                (*sharedCb)(false);
        }
    }

  private:
    ::drogon::orm::DbClientPtr db_;
};

}  // namespace fulla::drogon::plugin_detail
