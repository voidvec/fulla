#pragma once

// P2-3a: adapter helpers bridging Drogon HttpRequest/Session to
// fulla::identity::ISessionStore. Header-only so controllers share the same
// IP/User-Agent extraction and tracked_in_store marker without new link deps.

#include <fulla/identity/ISessionStore.h>

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/Session.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace fulla::drogon::utils
{

struct PendingSessionStoreWrite
{
    std::shared_ptr<fulla::identity::ISessionStore> store;
    fulla::identity::SessionRecord record;
    int64_t ttlSeconds = 3600;
    std::string previousSessionId;
};

inline std::string extractSessionClientIp(const ::drogon::HttpRequestPtr &req)
{
    if (!req)
    {
        return "";
    }
    std::string xff = req->getHeader("X-Forwarded-For");
    if (!xff.empty())
    {
        const auto comma = xff.find(',');
        std::string first = comma == std::string::npos ? xff : xff.substr(0, comma);
        while (!first.empty() && first.back() == ' ')
        {
            first.pop_back();
        }
        while (!first.empty() && first.front() == ' ')
        {
            first.erase(first.begin());
        }
        if (!first.empty())
        {
            return first;
        }
    }
    std::string realIp = req->getHeader("X-Real-IP");
    if (!realIp.empty())
    {
        return realIp;
    }
    return req->getPeerAddr().toIp();
}

inline std::string extractSessionUserAgent(const ::drogon::HttpRequestPtr &req)
{
    if (!req)
    {
        return "";
    }
    std::string ua = req->getHeader("User-Agent");
    if (ua.size() > 512)
    {
        ua.resize(512);
    }
    return ua;
}

inline void recordAuthenticatedSession(
  const std::shared_ptr<fulla::identity::ISessionStore> &store,
  int64_t ttlSeconds,
  const ::drogon::HttpRequestPtr &req,
  int32_t internalUserId,
  const std::string &publicSub,
  const std::string &amr,
  int64_t authTime,
  bool mfaPending = false,
  bool mustChangePassword = false)
{
    if (!store || !req || !req->session())
    {
        return;
    }
    const std::string sid = req->session()->sessionId();
    if (sid.empty() || publicSub.empty())
    {
        return;
    }
    // Session::insert does not overwrite existing keys: always erase first.
    req->session()->erase("tracked_in_store");
    req->session()->insert("tracked_in_store", true);

    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    const int64_t effectiveTtl = ttlSeconds > 0 ? ttlSeconds : 3600;

    fulla::identity::SessionRecord record;
    record.sessionId = sid;
    record.userId = std::to_string(internalUserId);
    record.publicSub = publicSub;
    record.amr = amr;
    record.authTime = authTime > 0 ? authTime : now;
    record.createdAt = now;
    record.lastSeenAt = now;
    record.expiresAt = now + effectiveTtl;
    record.ipAddress = extractSessionClientIp(req);
    record.userAgent = extractSessionUserAgent(req);
    record.mfaPending = mfaPending;
    record.mustChangePassword = mustChangePassword;

    if (req->getAttributes())
    {
        PendingSessionStoreWrite pending;
        pending.store = store;
        pending.record = std::move(record);
        pending.ttlSeconds = effectiveTtl;
        pending.previousSessionId = sid;
        req->getAttributes()->insert("fulla.pending_session_store_write", std::move(pending));
    }
    else
    {
        store->put(record, effectiveTtl, [](fulla::identity::SessionStoreStatus) {});
    }
}

inline void flushPendingSessionStoreWrite(
  const ::drogon::HttpRequestPtr &req,
  const ::drogon::HttpResponsePtr &resp)
{
    if (!req || !req->getAttributes() ||
        !req->getAttributes()->find("fulla.pending_session_store_write"))
    {
        return;
    }

    PendingSessionStoreWrite pending =
      req->getAttributes()->get<PendingSessionStoreWrite>("fulla.pending_session_store_write");
    req->getAttributes()->erase("fulla.pending_session_store_write");

    if (resp && static_cast<int>(resp->statusCode()) >= 400)
    {
        return;
    }

    const std::string finalSid = req->session() ? req->session()->sessionId() : std::string();
    if (!pending.store || finalSid.empty())
    {
        return;
    }

    if (!pending.previousSessionId.empty() && pending.previousSessionId != finalSid)
    {
        pending.store->revoke(
          pending.previousSessionId, [](fulla::identity::SessionStoreStatus) {});
    }
    pending.record.sessionId = finalSid;
    pending.store->put(pending.record, pending.ttlSeconds, [](fulla::identity::SessionStoreStatus) {});
}

inline void revokeRequestSession(
  const std::shared_ptr<fulla::identity::ISessionStore> &store,
  const ::drogon::HttpRequestPtr &req)
{
    if (!store || !req || !req->session())
    {
        return;
    }
    const std::string sid = req->session()->sessionId();
    if (sid.empty())
    {
        return;
    }
    store->revoke(sid, [](fulla::identity::SessionStoreStatus) {});
}

}  // namespace fulla::drogon::utils
