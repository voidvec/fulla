#pragma once

// P2-3a: adapter helpers bridging Drogon HttpRequest/Session to
// fulla::identity::ISessionStore. Header-only so controllers share the same
// IP/User-Agent extraction and tracked_in_store marker without new link deps.

#include <fulla/identity/ISessionStore.h>

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/Session.h>
#include <drogon/utils/Utilities.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace fulla::drogon::utils
{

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

inline std::string sessionStoreId(const ::drogon::SessionPtr &session)
{
    if (!session)
    {
        return "";
    }
    const auto stored = session->getOptional<std::string>("session_store_id");
    return stored && !stored->empty() ? *stored : session->sessionId();
}

inline std::string rotateSessionStoreId(::drogon::Session &session)
{
    const std::string id = ::drogon::utils::getUuid();
    session.erase("session_store_id");
    session.insert("session_store_id", id);
    return id;
}

// Commit the authoritative record before authentication success is sent.
inline void commitAuthenticatedSession(
  const std::shared_ptr<fulla::identity::ISessionStore> &store,
  int64_t ttlSeconds,
  const ::drogon::HttpRequestPtr &req,
  int32_t internalUserId,
  const std::string &publicSub,
  const std::string &amr,
  int64_t authTime,
  std::function<void(fulla::identity::SessionStoreStatus)> &&callback,
  bool mfaPending = false,
  bool mustChangePassword = false)
{
    using fulla::identity::SessionStoreStatus;
    if (!callback)
    {
        return;
    }
    if (!store || !req || !req->session())
    {
        callback(SessionStoreStatus::Unavailable);
        return;
    }
    if (publicSub.empty())
    {
        callback(SessionStoreStatus::Unavailable);
        return;
    }
    const std::string storeId = rotateSessionStoreId(*req->session());

    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    const int64_t effectiveTtl = ttlSeconds > 0 ? ttlSeconds : 3600;

    fulla::identity::SessionRecord record;
    record.sessionId = storeId;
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

    auto completed = std::make_shared<std::atomic<bool>>(false);
    auto sharedCb =
      std::make_shared<std::function<void(SessionStoreStatus)>>(std::move(callback));
    try
    {
        store->put(
          record,
          effectiveTtl,
          [sharedCb, completed, req, storeId](SessionStoreStatus status) {
              if (completed->exchange(true))
              {
                  return;
              }
              if (status == SessionStoreStatus::Ok && req->session() &&
                  req->session()->getOptional<std::string>("session_store_id") == storeId)
              {
                  // Session::insert does not overwrite existing keys.
                  req->session()->erase("tracked_in_store");
                  req->session()->insert("tracked_in_store", true);
              }
              (*sharedCb)(status);
          }
        );
    }
    catch (...)
    {
        if (completed->load())
        {
            throw;
        }
        if (!completed->exchange(true))
        {
            (*sharedCb)(SessionStoreStatus::Unavailable);
        }
    }
}

inline void revokeRequestSession(
  const std::shared_ptr<fulla::identity::ISessionStore> &store,
  const ::drogon::HttpRequestPtr &req)
{
    if (!store || !req || !req->session())
    {
        return;
    }
    const std::string storeId = sessionStoreId(req->session());
    if (storeId.empty())
    {
        return;
    }
    store->revoke(storeId, [](fulla::identity::SessionStoreStatus) {});
}

}  // namespace fulla::drogon::utils
