// RedisSessionStore.cc
//
// P2-3a: Redis adapter implementing fulla::identity::ISessionStore.

#include <fulla/drogon/adapters/RedisSessionStore.h>

#include <drogon/drogon.h>
#include <json/json.h>

#include <algorithm>
#include <atomic>
#include <sstream>
#include <utility>
#include <vector>

namespace fulla::drogon::adapters
{

namespace
{
using fulla::identity::SessionRecord;
using fulla::identity::SessionStoreStatus;

constexpr int64_t kDefaultTtlSeconds = 3600;
constexpr int64_t kMinUserIndexTtlSeconds = 60;

std::string sessionKey(const std::string &sessionId)
{
    return "fulla:session:" + sessionId;
}

std::string userIndexKey(const std::string &publicSub)
{
    return "fulla:user-sessions:" + publicSub;
}

bool isExpired(const SessionRecord &record, int64_t nowSeconds)
{
    return record.expiresAt > 0 && nowSeconds > 0 && nowSeconds >= record.expiresAt;
}

template <typename CallbackFn, typename... TimeoutArgs>
CallbackFn makeBoundedCallback(double timeoutSeconds,
                               CallbackFn &&cb,
                               TimeoutArgs... timeoutArgs)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto sharedCb = std::make_shared<CallbackFn>(std::move(cb));
    CallbackFn finish = [done, sharedCb](auto &&...args) {
        if (!done->exchange(true, std::memory_order_acq_rel))
        {
            auto completion = std::move(*sharedCb);
            if (completion)
            {
                completion(std::forward<decltype(args)>(args)...);
            }
        }
    };
    if (auto *loop = ::drogon::app().getLoop(); loop && loop->isRunning() && timeoutSeconds > 0.0)
    {
        loop->runAfter(timeoutSeconds, [finish, timeoutArgs...]() mutable {
            finish(timeoutArgs...);
        });
    }
    return finish;
}

}  // namespace

RedisSessionStore::RedisSessionStore(::drogon::nosql::RedisClientPtr redis,
                                     std::shared_ptr<fulla::common::ports::IClock> clock,
                                     double timeoutSeconds)
    : redis_(std::move(redis)), clock_(std::move(clock)), timeoutSeconds_(timeoutSeconds)
{
}

std::string RedisSessionStore::encodeRecord(const SessionRecord &record)
{
    Json::Value json(Json::objectValue);
    json["session_id"] = record.sessionId;
    json["user_id"] = record.userId;
    json["public_sub"] = record.publicSub;
    json["amr"] = record.amr;
    json["auth_time"] = static_cast<Json::Int64>(record.authTime);
    json["created_at"] = static_cast<Json::Int64>(record.createdAt);
    json["last_seen_at"] = static_cast<Json::Int64>(record.lastSeenAt);
    json["expires_at"] = static_cast<Json::Int64>(record.expiresAt);
    json["ip_address"] = record.ipAddress;
    json["user_agent"] = record.userAgent;
    json["mfa_pending"] = record.mfaPending;
    json["must_change_password"] = record.mustChangePassword;

    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, json);
}

std::optional<SessionRecord> RedisSessionStore::decodeRecord(const std::string &raw)
{
    if (raw.empty())
    {
        return std::nullopt;
    }
    Json::CharReaderBuilder builder;
    Json::Value json;
    std::string errs;
    std::istringstream stream(raw);
    if (!Json::parseFromStream(builder, stream, &json, &errs) || !json.isObject())
    {
        return std::nullopt;
    }
    SessionRecord record;
    record.sessionId = json.get("session_id", "").asString();
    record.userId = json.get("user_id", "").asString();
    record.publicSub = json.get("public_sub", "").asString();
    if (record.sessionId.empty() || record.publicSub.empty())
    {
        return std::nullopt;
    }
    record.amr = json.get("amr", "").asString();
    record.authTime = json.get("auth_time", 0).asInt64();
    record.createdAt = json.get("created_at", 0).asInt64();
    record.lastSeenAt = json.get("last_seen_at", 0).asInt64();
    record.expiresAt = json.get("expires_at", 0).asInt64();
    record.ipAddress = json.get("ip_address", "").asString();
    record.userAgent = json.get("user_agent", "").asString();
    record.mfaPending = json.get("mfa_pending", false).asBool();
    record.mustChangePassword = json.get("must_change_password", false).asBool();
    return record;
}

void RedisSessionStore::put(const SessionRecord &record, int64_t ttlSeconds, StatusCallback &&cb)
{
    if (record.sessionId.empty() || record.publicSub.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable);
        return;
    }

    const int64_t now = clock_ ? clock_->nowSeconds() : 0;
    const int64_t effectiveTtl = ttlSeconds > 0 ? ttlSeconds : kDefaultTtlSeconds;

    SessionRecord normalized = record;
    if (normalized.createdAt <= 0)
    {
        normalized.createdAt = now;
    }
    if (normalized.lastSeenAt <= 0)
    {
        normalized.lastSeenAt = now;
    }
    if (normalized.expiresAt <= 0 && now > 0)
    {
        normalized.expiresAt = now + effectiveTtl;
    }

    auto finish = makeBoundedCallback(timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable);
    const std::string sKey = sessionKey(normalized.sessionId);
    const std::string uKey = userIndexKey(normalized.publicSub);
    const std::string sid = normalized.sessionId;
    const std::string payload = encodeRecord(normalized);
    const std::string ttlStr = std::to_string(effectiveTtl);
    const std::string indexTtlStr = std::to_string((std::max)(effectiveTtl, kMinUserIndexTtlSeconds));
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish, uKey, sid, indexTtlStr](const ::drogon::nosql::RedisResult &result) {
              if (result.type() != ::drogon::nosql::RedisResultType::kStatus ||
                  result.asString() != "OK")
              {
                  finish(SessionStoreStatus::Unavailable);
                  return;
              }
              try
              {
                  self->redis_->execCommandAsync(
                    [self, finish, uKey, indexTtlStr](const ::drogon::nosql::RedisResult &) {
                        try
                        {
                            self->redis_->execCommandAsync(
                              [](const ::drogon::nosql::RedisResult &) {},
                              [](const ::drogon::nosql::RedisException &) {},
                              "EXPIRE %s %s", uKey.c_str(), indexTtlStr.c_str());
                        }
                        catch (...)
                        {
                        }
                        finish(SessionStoreStatus::Ok);
                    },
                    [finish](const ::drogon::nosql::RedisException &) {
                        finish(SessionStoreStatus::Unavailable);
                    },
                    "SADD %s %s", uKey.c_str(), sid.c_str());
              }
              catch (...)
              {
                  finish(SessionStoreStatus::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable);
          },
          "SET %s %s EX %s", sKey.c_str(), payload.c_str(), ttlStr.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable);
    }
}

void RedisSessionStore::get(const std::string &sessionId, FindCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound, std::nullopt);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable, std::nullopt);
        return;
    }

    auto finish = makeBoundedCallback(
      timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable,
      std::optional<SessionRecord>(std::nullopt));
    const std::string sKey = sessionKey(sessionId);
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish](const ::drogon::nosql::RedisResult &result) {
              if (result.isNil())
              {
                  finish(SessionStoreStatus::NotFound, std::nullopt);
                  return;
              }
              if (result.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(SessionStoreStatus::Unavailable, std::nullopt);
                  return;
              }
              auto decoded = decodeRecord(result.asString());
              if (!decoded)
              {
                  finish(SessionStoreStatus::NotFound, std::nullopt);
                  return;
              }
              const int64_t now = self->clock_ ? self->clock_->nowSeconds() : 0;
              if (isExpired(*decoded, now))
              {
                  finish(SessionStoreStatus::NotFound, std::nullopt);
                  return;
              }
              finish(SessionStoreStatus::Ok, std::move(decoded));
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable, std::nullopt);
          },
          "GET %s", sKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable, std::nullopt);
    }
}

void RedisSessionStore::touch(const std::string &sessionId,
                              int64_t lastSeenAt,
                              int64_t newExpiresAt,
                              StatusCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable);
        return;
    }

    auto finish = makeBoundedCallback(timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable);
    const std::string sKey = sessionKey(sessionId);
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish, sKey, lastSeenAt, newExpiresAt](
            const ::drogon::nosql::RedisResult &result) {
              if (result.isNil())
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              if (result.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(SessionStoreStatus::Unavailable);
                  return;
              }
              auto decoded = decodeRecord(result.asString());
              if (!decoded)
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              const int64_t now = self->clock_ ? self->clock_->nowSeconds() : 0;
              if (isExpired(*decoded, now))
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              decoded->lastSeenAt = lastSeenAt > 0 ? lastSeenAt : now;
              if (newExpiresAt > 0)
              {
                  decoded->expiresAt = newExpiresAt;
              }
              int64_t ttl = kDefaultTtlSeconds;
              if (decoded->expiresAt > 0 && now > 0)
              {
                  ttl = decoded->expiresAt - now;
                  if (ttl <= 0)
                  {
                      finish(SessionStoreStatus::NotFound);
                      return;
                  }
              }
              const std::string payload = encodeRecord(*decoded);
              const std::string ttlStr = std::to_string(ttl);
              try
              {
                  self->redis_->execCommandAsync(
                    [finish](const ::drogon::nosql::RedisResult &setResult) {
                        if (setResult.type() == ::drogon::nosql::RedisResultType::kStatus &&
                            setResult.asString() == "OK")
                        {
                            finish(SessionStoreStatus::Ok);
                        }
                        else
                        {
                            finish(SessionStoreStatus::Unavailable);
                        }
                    },
                    [finish](const ::drogon::nosql::RedisException &) {
                        finish(SessionStoreStatus::Unavailable);
                    },
                    "SET %s %s EX %s", sKey.c_str(), payload.c_str(), ttlStr.c_str());
              }
              catch (...)
              {
                  finish(SessionStoreStatus::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable);
          },
          "GET %s", sKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable);
    }
}

void RedisSessionStore::listByUser(const std::string &publicSub, ListCallback &&cb)
{
    if (publicSub.empty())
    {
        cb(SessionStoreStatus::Ok, {});
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable, {});
        return;
    }

    auto finish = makeBoundedCallback(
      timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable,
      std::vector<SessionRecord>{});
    const std::string uKey = userIndexKey(publicSub);
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish, uKey, publicSub](const ::drogon::nosql::RedisResult &result) {
              if (result.isNil())
              {
                  finish(SessionStoreStatus::Ok, {});
                  return;
              }
              if (result.type() != ::drogon::nosql::RedisResultType::kArray)
              {
                  finish(SessionStoreStatus::Unavailable, {});
                  return;
              }
              const auto members = result.asArray();
              if (members.empty())
              {
                  finish(SessionStoreStatus::Ok, {});
                  return;
              }

              struct GatherState
              {
                  std::mutex mutex;
                  std::vector<SessionRecord> records;
                  std::atomic<size_t> remaining{0};
                  std::atomic<bool> anyUnavailable{false};
              };
              auto state = std::make_shared<GatherState>();
              state->remaining.store(members.size(), std::memory_order_release);

              auto finalizeOne = [finish, state]() {
                  if (state->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
                  {
                      std::vector<SessionRecord> out;
                      {
                          std::lock_guard<std::mutex> lock(state->mutex);
                          out = std::move(state->records);
                      }
                      if (out.empty() && state->anyUnavailable.load(std::memory_order_acquire))
                      {
                          finish(SessionStoreStatus::Unavailable, {});
                          return;
                      }
                      std::sort(out.begin(), out.end(),
                                [](const SessionRecord &a, const SessionRecord &b) {
                                    if (a.createdAt != b.createdAt)
                                    {
                                        return a.createdAt > b.createdAt;
                                    }
                                    return a.sessionId < b.sessionId;
                                });
                      finish(SessionStoreStatus::Ok, std::move(out));
                  }
              };

              for (const auto &member : members)
              {
                  const std::string sid = member.asString();
                  const std::string sKey = sessionKey(sid);
                  try
                  {
                      self->redis_->execCommandAsync(
                        [self, uKey, sid, publicSub, state, finalizeOne](
                          const ::drogon::nosql::RedisResult &item) {
                            bool prune = false;
                            if (item.isNil())
                            {
                                prune = true;
                            }
                            else if (item.type() == ::drogon::nosql::RedisResultType::kString)
                            {
                                auto decoded = decodeRecord(item.asString());
                                const int64_t now = self->clock_ ? self->clock_->nowSeconds() : 0;
                                if (!decoded || isExpired(*decoded, now) ||
                                    decoded->publicSub != publicSub)
                                {
                                    prune = true;
                                }
                                else
                                {
                                    std::lock_guard<std::mutex> lock(state->mutex);
                                    state->records.push_back(std::move(*decoded));
                                }
                            }
                            else
                            {
                                state->anyUnavailable.store(true, std::memory_order_release);
                            }
                            if (prune)
                            {
                                try
                                {
                                    self->redis_->execCommandAsync(
                                      [](const ::drogon::nosql::RedisResult &) {},
                                      [](const ::drogon::nosql::RedisException &) {},
                                      "SREM %s %s", uKey.c_str(), sid.c_str());
                                }
                                catch (...)
                                {
                                }
                            }
                            finalizeOne();
                        },
                        [state, finalizeOne](const ::drogon::nosql::RedisException &) {
                            state->anyUnavailable.store(true, std::memory_order_release);
                            finalizeOne();
                        },
                        "GET %s", sKey.c_str());
                  }
                  catch (...)
                  {
                      state->anyUnavailable.store(true, std::memory_order_release);
                      finalizeOne();
                  }
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable, {});
          },
          "SMEMBERS %s", uKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable, {});
    }
}

void RedisSessionStore::revoke(const std::string &sessionId, StatusCallback &&cb)
{
    if (sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable);
        return;
    }

    auto finish = makeBoundedCallback(timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable);
    const std::string sKey = sessionKey(sessionId);
    auto self = shared_from_this();

    try
    {
        self->redis_->execCommandAsync(
          [self, finish, sKey, sessionId](const ::drogon::nosql::RedisResult &getRes) {
              if (getRes.isNil())
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              if (getRes.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(SessionStoreStatus::Unavailable);
                  return;
              }
              const auto decoded = decodeRecord(getRes.asString());
              if (decoded && !decoded->publicSub.empty())
              {
                  try
                  {
                      self->redis_->execCommandAsync(
                        [](const ::drogon::nosql::RedisResult &) {},
                        [](const ::drogon::nosql::RedisException &) {},
                        "SREM %s %s", userIndexKey(decoded->publicSub).c_str(), sessionId.c_str());
                  }
                  catch (...)
                  {
                  }
              }
              try
              {
                  self->redis_->execCommandAsync(
                    [finish](const ::drogon::nosql::RedisResult &delRes) {
                        if (delRes.type() != ::drogon::nosql::RedisResultType::kInteger)
                        {
                            finish(SessionStoreStatus::Unavailable);
                            return;
                        }
                        finish(delRes.asInteger() > 0 ? SessionStoreStatus::Ok
                                                      : SessionStoreStatus::NotFound);
                    },
                    [finish](const ::drogon::nosql::RedisException &) {
                        finish(SessionStoreStatus::Unavailable);
                    },
                    "DEL %s", sKey.c_str());
              }
              catch (...)
              {
                  finish(SessionStoreStatus::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable);
          },
          "GET %s", sKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable);
    }
}

void RedisSessionStore::revokeForUser(const std::string &publicSub,
                                      const std::string &sessionId,
                                      StatusCallback &&cb)
{
    if (publicSub.empty() || sessionId.empty())
    {
        cb(SessionStoreStatus::NotFound);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable);
        return;
    }

    auto finish = makeBoundedCallback(timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable);
    const std::string sKey = sessionKey(sessionId);
    const std::string uKey = userIndexKey(publicSub);
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish, sKey, uKey, publicSub, sessionId](
            const ::drogon::nosql::RedisResult &getRes) {
              if (getRes.isNil())
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              if (getRes.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  finish(SessionStoreStatus::Unavailable);
                  return;
              }
              const auto decoded = decodeRecord(getRes.asString());
              const int64_t now = self->clock_ ? self->clock_->nowSeconds() : 0;
              if (!decoded || isExpired(*decoded, now) || decoded->publicSub != publicSub)
              {
                  finish(SessionStoreStatus::NotFound);
                  return;
              }
              try
              {
                  self->redis_->execCommandAsync(
                    [](const ::drogon::nosql::RedisResult &) {},
                    [](const ::drogon::nosql::RedisException &) {},
                    "SREM %s %s", uKey.c_str(), sessionId.c_str());
              }
              catch (...)
              {
              }
              try
              {
                  self->redis_->execCommandAsync(
                    [finish](const ::drogon::nosql::RedisResult &delRes) {
                        if (delRes.type() != ::drogon::nosql::RedisResultType::kInteger)
                        {
                            finish(SessionStoreStatus::Unavailable);
                            return;
                        }
                        finish(delRes.asInteger() > 0 ? SessionStoreStatus::Ok
                                                      : SessionStoreStatus::NotFound);
                    },
                    [finish](const ::drogon::nosql::RedisException &) {
                        finish(SessionStoreStatus::Unavailable);
                    },
                    "DEL %s", sKey.c_str());
              }
              catch (...)
              {
                  finish(SessionStoreStatus::Unavailable);
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable);
          },
          "GET %s", sKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable);
    }
}

void RedisSessionStore::revokeAllForUser(const std::string &publicSub,
                                         const std::string &exceptSessionId,
                                         RevokeCountCallback &&cb)
{
    if (publicSub.empty())
    {
        cb(SessionStoreStatus::Ok, 0);
        return;
    }
    if (!redis_)
    {
        cb(SessionStoreStatus::Unavailable, 0);
        return;
    }

    auto finish = makeBoundedCallback(
      timeoutSeconds_, std::move(cb), SessionStoreStatus::Unavailable, static_cast<size_t>(0));
    const std::string uKey = userIndexKey(publicSub);
    auto self = shared_from_this();

    try
    {
        redis_->execCommandAsync(
          [self, finish, uKey, exceptSessionId](const ::drogon::nosql::RedisResult &result) {
              if (result.isNil())
              {
                  finish(SessionStoreStatus::Ok, 0);
                  return;
              }
              if (result.type() != ::drogon::nosql::RedisResultType::kArray)
              {
                  finish(SessionStoreStatus::Unavailable, 0);
                  return;
              }
              std::vector<std::string> targets;
              for (const auto &item : result.asArray())
              {
                  const std::string sid = item.asString();
                  if (!sid.empty() && sid != exceptSessionId)
                  {
                      targets.push_back(sid);
                  }
              }
              if (targets.empty())
              {
                  finish(SessionStoreStatus::Ok, 0);
                  return;
              }

              struct RevokeState
              {
                  std::atomic<size_t> remaining{0};
                  std::atomic<size_t> deletedCount{0};
                  std::atomic<bool> anyUnavailable{false};
              };
              auto state = std::make_shared<RevokeState>();
              state->remaining.store(targets.size(), std::memory_order_release);

              auto finalizeOne = [finish, state]() {
                  if (state->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
                  {
                      const size_t count = state->deletedCount.load(std::memory_order_acquire);
                      if (count == 0 && state->anyUnavailable.load(std::memory_order_acquire))
                      {
                          finish(SessionStoreStatus::Unavailable, 0);
                          return;
                      }
                      finish(SessionStoreStatus::Ok, count);
                  }
              };

              for (const auto &sid : targets)
              {
                  const std::string sKey = sessionKey(sid);
                  try
                  {
                      self->redis_->execCommandAsync(
                        [self, uKey, sid, state, finalizeOne](
                          const ::drogon::nosql::RedisResult &delRes) {
                            if (delRes.type() == ::drogon::nosql::RedisResultType::kInteger)
                            {
                                if (delRes.asInteger() > 0)
                                {
                                    state->deletedCount.fetch_add(1, std::memory_order_relaxed);
                                }
                                try
                                {
                                    self->redis_->execCommandAsync(
                                      [](const ::drogon::nosql::RedisResult &) {},
                                      [](const ::drogon::nosql::RedisException &) {},
                                      "SREM %s %s", uKey.c_str(), sid.c_str());
                                }
                                catch (...)
                                {
                                }
                            }
                            else
                            {
                                state->anyUnavailable.store(true, std::memory_order_release);
                            }
                            finalizeOne();
                        },
                        [state, finalizeOne](const ::drogon::nosql::RedisException &) {
                            state->anyUnavailable.store(true, std::memory_order_release);
                            finalizeOne();
                        },
                        "DEL %s", sKey.c_str());
                  }
                  catch (...)
                  {
                      state->anyUnavailable.store(true, std::memory_order_release);
                      finalizeOne();
                  }
              }
          },
          [finish](const ::drogon::nosql::RedisException &) {
              finish(SessionStoreStatus::Unavailable, 0);
          },
          "SMEMBERS %s", uKey.c_str());
    }
    catch (...)
    {
        finish(SessionStoreStatus::Unavailable, 0);
    }
}

}  // namespace fulla::drogon::adapters
