#include <fulla/drogon/adapters/RedisSessionStateBridge.h>

#include <drogon/drogon.h>
#include <json/json.h>

#include <atomic>
#include <sstream>
#include <utility>

namespace fulla::drogon::adapters
{

namespace
{

constexpr const char *kBridgeStateAttrKey = "fulla.session_bridge.state";

template <typename CallbackFn, typename... TimeoutArgs>
CallbackFn makeBoundedCallback(double timeoutSeconds, CallbackFn &&cb, TimeoutArgs... timeoutArgs)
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
    else
    {
        finish(timeoutArgs...);
    }
    return finish;
}

struct RequestBridgeState
{
    std::string initialSid;
    std::string loadedJson;
    bool loadedFromRedis = false;
};

void insertOrEraseString(
  ::drogon::Session &session,
  const char *key,
  const std::optional<std::string> &value
)
{
    session.erase(key);
    if (value.has_value())
    {
        session.insert(key, *value);
    }
}

void insertOrEraseBool(
  ::drogon::Session &session,
  const char *key,
  const std::optional<bool> &value
)
{
    session.erase(key);
    if (value.has_value())
    {
        session.insert(key, *value);
    }
}

bool readOptionalStringField(
  const Json::Value &root,
  const char *key,
  std::optional<std::string> &out
)
{
    if (!root.isMember(key) || root[key].isNull())
    {
        out.reset();
        return true;
    }
    if (!root[key].isString())
    {
        return false;
    }
    out = root[key].asString();
    return true;
}

bool readOptionalBoolField(
  const Json::Value &root,
  const char *key,
  std::optional<bool> &out
)
{
    if (!root.isMember(key) || root[key].isNull())
    {
        out.reset();
        return true;
    }
    if (!root[key].isBool())
    {
        return false;
    }
    out = root[key].asBool();
    return true;
}

bool readOptionalInt64Field(
  const Json::Value &root,
  const char *key,
  std::optional<int64_t> &out
)
{
    if (!root.isMember(key) || root[key].isNull())
    {
        out.reset();
        return true;
    }
    if (!root[key].isInt64() && !root[key].isInt() && !root[key].isUInt64())
    {
        return false;
    }
    out = root[key].asInt64();
    return true;
}

}  // namespace

bool SessionStateSnapshot::isEmpty() const noexcept
{
    return !userId.has_value() && !sub.has_value() && !authTime.has_value() && !amr.has_value() &&
           !mfaPending.has_value() && !mustChangePassword.has_value() &&
           !mfaCodeChallenge.has_value() && !mfaCodeChallengeMethod.has_value() &&
           !trackedInStore.has_value() && !storeSessionId.has_value();
}

bool SessionStateSnapshot::operator==(const SessionStateSnapshot &other) const noexcept
{
    return userId == other.userId && sub == other.sub && authTime == other.authTime &&
           amr == other.amr && mfaPending == other.mfaPending &&
           mustChangePassword == other.mustChangePassword &&
           mfaCodeChallenge == other.mfaCodeChallenge &&
           mfaCodeChallengeMethod == other.mfaCodeChallengeMethod &&
           trackedInStore == other.trackedInStore &&
           storeSessionId == other.storeSessionId;
}

SessionStateSnapshot SessionStateSnapshot::captureFromSession(::drogon::Session &session)
{
    SessionStateSnapshot snap;
    if (session.find("userId"))
        snap.userId = session.get<std::string>("userId");
    if (session.find("sub"))
        snap.sub = session.get<std::string>("sub");
    if (session.find("auth_time"))
        snap.authTime = session.get<int64_t>("auth_time");
    if (session.find("amr"))
        snap.amr = session.get<std::string>("amr");
    if (session.find("mfa_pending"))
        snap.mfaPending = session.get<bool>("mfa_pending");
    if (session.find("must_change_password"))
        snap.mustChangePassword = session.get<bool>("must_change_password");
    if (session.find("mfa_code_challenge"))
        snap.mfaCodeChallenge = session.get<std::string>("mfa_code_challenge");
    if (session.find("mfa_code_challenge_method"))
        snap.mfaCodeChallengeMethod = session.get<std::string>("mfa_code_challenge_method");
    if (session.find("tracked_in_store"))
        snap.trackedInStore = session.get<bool>("tracked_in_store");
    if (session.find("session_store_id"))
        snap.storeSessionId = session.get<std::string>("session_store_id");
    return snap;
}

void SessionStateSnapshot::clearAuthKeys(::drogon::Session &session)
{
    session.erase("userId");
    session.erase("sub");
    session.erase("auth_time");
    session.erase("amr");
    session.erase("mfa_pending");
    session.erase("must_change_password");
    session.erase("mfa_code_challenge");
    session.erase("mfa_code_challenge_method");
    session.erase("tracked_in_store");
    session.erase("session_store_id");
}

void SessionStateSnapshot::applyToSession(
  ::drogon::Session &session,
  const SessionStateSnapshot &snapshot
)
{
    // Session::insert does not overwrite existing keys: always clear first.
    clearAuthKeys(session);
    insertOrEraseString(session, "userId", snapshot.userId);
    insertOrEraseString(session, "sub", snapshot.sub);
    if (snapshot.authTime.has_value())
    {
        session.erase("auth_time");
        session.insert("auth_time", *snapshot.authTime);
    }
    insertOrEraseString(session, "amr", snapshot.amr);
    insertOrEraseBool(session, "mfa_pending", snapshot.mfaPending);
    insertOrEraseBool(session, "must_change_password", snapshot.mustChangePassword);
    insertOrEraseString(session, "mfa_code_challenge", snapshot.mfaCodeChallenge);
    insertOrEraseString(session, "mfa_code_challenge_method", snapshot.mfaCodeChallengeMethod);
    insertOrEraseBool(session, "tracked_in_store", snapshot.trackedInStore);
    insertOrEraseString(session, "session_store_id", snapshot.storeSessionId);
}

std::string SessionStateSnapshot::serialize(const SessionStateSnapshot &snapshot)
{
    Json::Value root(Json::objectValue);
    if (snapshot.userId.has_value())
        root["userId"] = *snapshot.userId;
    if (snapshot.sub.has_value())
        root["sub"] = *snapshot.sub;
    if (snapshot.authTime.has_value())
        root["auth_time"] = static_cast<Json::Int64>(*snapshot.authTime);
    if (snapshot.amr.has_value())
        root["amr"] = *snapshot.amr;
    if (snapshot.mfaPending.has_value())
        root["mfa_pending"] = *snapshot.mfaPending;
    if (snapshot.mustChangePassword.has_value())
        root["must_change_password"] = *snapshot.mustChangePassword;
    if (snapshot.mfaCodeChallenge.has_value())
        root["mfa_code_challenge"] = *snapshot.mfaCodeChallenge;
    if (snapshot.mfaCodeChallengeMethod.has_value())
        root["mfa_code_challenge_method"] = *snapshot.mfaCodeChallengeMethod;
    if (snapshot.trackedInStore.has_value())
        root["tracked_in_store"] = *snapshot.trackedInStore;
    if (snapshot.storeSessionId.has_value())
        root["session_store_id"] = *snapshot.storeSessionId;

    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return Json::writeString(writer, root);
}

std::optional<SessionStateSnapshot> SessionStateSnapshot::deserialize(const std::string &json)
{
    if (json.empty())
    {
        return std::nullopt;
    }
    Json::CharReaderBuilder reader;
    Json::Value root;
    std::string errs;
    std::istringstream iss(json);
    if (!Json::parseFromStream(reader, iss, &root, &errs) || !root.isObject())
    {
        return std::nullopt;
    }

    SessionStateSnapshot snap;
    if (!readOptionalStringField(root, "userId", snap.userId) ||
        !readOptionalStringField(root, "sub", snap.sub) ||
        !readOptionalInt64Field(root, "auth_time", snap.authTime) ||
        !readOptionalStringField(root, "amr", snap.amr) ||
        !readOptionalBoolField(root, "mfa_pending", snap.mfaPending) ||
        !readOptionalBoolField(root, "must_change_password", snap.mustChangePassword) ||
        !readOptionalStringField(root, "mfa_code_challenge", snap.mfaCodeChallenge) ||
        !readOptionalStringField(root, "mfa_code_challenge_method", snap.mfaCodeChallengeMethod) ||
        !readOptionalBoolField(root, "tracked_in_store", snap.trackedInStore) ||
        !readOptionalStringField(root, "session_store_id", snap.storeSessionId)
    )
    {
        return std::nullopt;
    }
    return snap;
}

RedisSessionStateBridge::RedisSessionStateBridge(
  ::drogon::nosql::RedisClientPtr redisClient,
  int64_t ttlSeconds,
  std::string sessionCookieKey,
  std::string keyPrefix,
  double timeoutSeconds
)
    : redisClient_(std::move(redisClient)),
      ttlSeconds_(ttlSeconds > 0 ? ttlSeconds : 3600),
      sessionCookieKey_(sessionCookieKey.empty() ? std::string("JSESSIONID") : std::move(sessionCookieKey)),
      keyPrefix_(keyPrefix.empty() ? std::string("fulla:session:state:") : std::move(keyPrefix)),
      timeoutSeconds_(timeoutSeconds)
{
}

std::string RedisSessionStateBridge::keyFor(const std::string &sessionId) const
{
    return keyPrefix_ + sessionId;
}

void RedisSessionStateBridge::hydrateRequest(
  const ::drogon::HttpRequestPtr &req,
  ::drogon::AdviceCallback &&,
  ::drogon::AdviceChainCallback &&accb
)
{
    if (!redisClient_ || !req || !req->session())
    {
        accb();
        return;
    }

    const std::string initialSid = req->session()->sessionId();
    const std::string presentedCookie = req->getCookie(sessionCookieKey_);
    if (presentedCookie.empty() || initialSid.empty())
    {
        if (req->getAttributes())
        {
            RequestBridgeState state;
            state.initialSid = initialSid;
            state.loadedFromRedis = false;
            req->getAttributes()->insert(kBridgeStateAttrKey, std::move(state));
        }
        accb();
        return;
    }

    auto sharedAccb = std::make_shared<::drogon::AdviceChainCallback>(std::move(accb));
    loadSnapshot(
      initialSid,
      [req, initialSid, sharedAccb](
        bool ok, std::optional<SessionStateSnapshot> snapshot, std::string rawJson
      ) {
          if (req->session())
          {
              if (ok && snapshot.has_value())
              {
                  SessionStateSnapshot::applyToSession(*req->session(), *snapshot);
              }
              else
              {
                  // Either nil in Redis (logged out/rotated on another replica) or Redis error:
                  // fail closed by clearing auth keys on the local in-memory Session object.
                  SessionStateSnapshot::clearAuthKeys(*req->session());
              }
          }
          if (req->getAttributes())
          {
              RequestBridgeState state;
              state.initialSid = initialSid;
              state.loadedFromRedis = ok && snapshot.has_value();
              state.loadedJson = state.loadedFromRedis ? std::move(rawJson) : std::string();
              req->getAttributes()->insert(kBridgeStateAttrKey, std::move(state));
          }
          (*sharedAccb)();
      }
    );
}

void RedisSessionStateBridge::persistResponse(
  const ::drogon::HttpRequestPtr &req,
  const ::drogon::HttpResponsePtr &
)
{
    if (!redisClient_ || !req || !req->session())
    {
        return;
    }

    RequestBridgeState state;
    if (req->getAttributes() && req->getAttributes()->find(kBridgeStateAttrKey))
    {
        state = req->getAttributes()->get<RequestBridgeState>(kBridgeStateAttrKey);
        req->getAttributes()->erase(kBridgeStateAttrKey);
    }

    const std::string finalSid = req->session()->sessionId();
    const SessionStateSnapshot current = SessionStateSnapshot::captureFromSession(*req->session());

    // Invalidate pre-rotation session ID if changeSessionIdToClient() rotated the cookie.
    if (state.loadedFromRedis && !state.initialSid.empty() && state.initialSid != finalSid)
    {
        deleteSnapshot(state.initialSid);
    }

    if (current.isEmpty())
    {
        if (state.loadedFromRedis && !finalSid.empty())
        {
            deleteSnapshot(finalSid);
        }
        return;
    }

    if (finalSid.empty())
    {
        return;
    }

    const std::string currentJson = SessionStateSnapshot::serialize(current);
    if (!state.loadedFromRedis || currentJson != state.loadedJson || finalSid != state.initialSid)
    {
        saveSnapshot(finalSid, current);
    }
    else
    {
        // Read-only hit: slide the snapshot TTL so an actively browsing user
        // is not logged out when the snapshot expires after its last write.
        refreshTtl(finalSid);
    }
}

void RedisSessionStateBridge::loadSnapshot(const std::string &sessionId, LoadCallback &&cb)
{
    LoadCallback finish = makeBoundedCallback(
      timeoutSeconds_,
      LoadCallback(std::move(cb)),
      false,
      std::optional<SessionStateSnapshot>(),
      std::string());
    if (!redisClient_ || sessionId.empty())
    {
        finish(false, std::nullopt, "");
        return;
    }

    const std::string key = keyFor(sessionId);
    try
    {
        redisClient_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              if (result.type() == ::drogon::nosql::RedisResultType::kNil)
              {
                  finish(true, std::nullopt, "");
                  return;
              }
              if (result.type() != ::drogon::nosql::RedisResultType::kString)
              {
                  LOG_WARN << "RedisSessionStateBridge: unexpected Redis result type on GET";
                  finish(false, std::nullopt, "");
                  return;
              }
              std::string raw = result.asString();
              auto parsed = SessionStateSnapshot::deserialize(raw);
              if (!parsed.has_value())
              {
                  LOG_WARN << "RedisSessionStateBridge: failed to parse stored session snapshot";
                  finish(false, std::nullopt, "");
                  return;
              }
              finish(true, std::move(parsed), std::move(raw));
          },
          [finish](const ::drogon::nosql::RedisException &e) {
              LOG_WARN << "RedisSessionStateBridge: Redis GET failed: " << e.what();
              finish(false, std::nullopt, "");
          },
          "GET %s",
          key.c_str()
        );
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "RedisSessionStateBridge: execCommandAsync GET threw: " << e.what();
        finish(false, std::nullopt, "");
    }
}

void RedisSessionStateBridge::saveSnapshot(
  const std::string &sessionId,
  const SessionStateSnapshot &snapshot,
  MutationCallback &&cb
)
{
    MutationCallback finish = makeBoundedCallback(timeoutSeconds_, MutationCallback(std::move(cb)), false);
    if (!redisClient_ || sessionId.empty())
    {
        finish(false);
        return;
    }

    const std::string key = keyFor(sessionId);
    const std::string payload = SessionStateSnapshot::serialize(snapshot);
    try
    {
        redisClient_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              const bool ok =
                (result.type() == ::drogon::nosql::RedisResultType::kStatus &&
                 result.asString() == "OK");
              if (!ok)
              {
                  LOG_WARN << "RedisSessionStateBridge: Redis SET EX returned non-OK";
              }
              finish(ok);
          },
          [finish](const ::drogon::nosql::RedisException &e) {
              LOG_WARN << "RedisSessionStateBridge: Redis SET EX failed: " << e.what();
              finish(false);
          },
          "SET %s %s EX %lld",
          key.c_str(),
          payload.c_str(),
          static_cast<long long>(ttlSeconds_)
        );
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "RedisSessionStateBridge: execCommandAsync SET EX threw: " << e.what();
        finish(false);
    }
}

void RedisSessionStateBridge::deleteSnapshot(
  const std::string &sessionId,
  MutationCallback &&cb
)
{
    MutationCallback finish = makeBoundedCallback(timeoutSeconds_, MutationCallback(std::move(cb)), false);
    if (!redisClient_ || sessionId.empty())
    {
        finish(false);
        return;
    }

    const std::string key = keyFor(sessionId);
    try
    {
        redisClient_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              const bool ok = (result.type() == ::drogon::nosql::RedisResultType::kInteger);
              finish(ok);
          },
          [finish](const ::drogon::nosql::RedisException &e) {
              LOG_WARN << "RedisSessionStateBridge: Redis DEL failed: " << e.what();
              finish(false);
          },
          "DEL %s",
          key.c_str()
        );
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "RedisSessionStateBridge: execCommandAsync DEL threw: " << e.what();
        finish(false);
    }
}

void RedisSessionStateBridge::refreshTtl(const std::string &sessionId, MutationCallback &&cb)
{
    MutationCallback finish = makeBoundedCallback(timeoutSeconds_, MutationCallback(std::move(cb)), false);
    if (!redisClient_ || sessionId.empty())
    {
        finish(false);
        return;
    }

    const std::string key = keyFor(sessionId);
    try
    {
        redisClient_->execCommandAsync(
          [finish](const ::drogon::nosql::RedisResult &result) {
              const bool ok = (result.type() == ::drogon::nosql::RedisResultType::kInteger);
              finish(ok);
          },
          [finish](const ::drogon::nosql::RedisException &e) {
              LOG_WARN << "RedisSessionStateBridge: Redis EXPIRE failed: " << e.what();
              finish(false);
          },
          "EXPIRE %s %lld",
          key.c_str(),
          static_cast<long long>(ttlSeconds_)
        );
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "RedisSessionStateBridge: execCommandAsync EXPIRE threw: " << e.what();
        finish(false);
    }
}

}  // namespace fulla::drogon::adapters
