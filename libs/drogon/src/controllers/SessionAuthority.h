#pragma once

#include <fulla/common/ports/IConsentChallengeStore.h>
#include <fulla/drogon/utils/SessionStoreHelper.h>
#include <fulla/identity/ISessionStore.h>

#include <drogon/Session.h>

#include <functional>
#include <memory>

namespace fulla::drogon::controllers::detail
{

inline void resolveConsentOrgContext(
  ::fulla::common::ports::ConsentChallengeStatus status,
  std::optional<int32_t> orgId,
  std::function<void(std::optional<int32_t>)> &&proceed,
  std::function<void()> &&reject
)
{
    if (status == ::fulla::common::ports::ConsentChallengeStatus::Unavailable)
    {
        reject();
        return;
    }
    proceed(status == ::fulla::common::ports::ConsentChallengeStatus::Ok ? orgId : std::nullopt);
}

inline bool isSessionTrackedInStore(const ::drogon::SessionPtr &session)
{
    return session && session->getOptional<bool>("tracked_in_store").value_or(false);
}

inline void resolveSessionAuthority(
  const std::shared_ptr<::fulla::identity::ISessionStore> &store,
  const ::drogon::SessionPtr &session,
  std::function<void()> &&useLocal,
  std::function<void(const ::fulla::identity::SessionRecord &)> &&useRecord,
  std::function<void()> &&reject
)
{
    if (!session)
    {
        useLocal();
        return;
    }

    const bool tracked = isSessionTrackedInStore(session);
    if (tracked && !store)
    {
        reject();
        return;
    }
    if (!tracked)
    {
        const bool transitional =
          session->getOptional<bool>("mfa_pending").value_or(false) ||
          session->getOptional<bool>("must_change_password").value_or(false);
        if (transitional)
        {
            // MFA-pending / forced-change state lives on the local session and
            // is not yet an authoritative store record. Honor it locally without
            // requiring the store (the MFA/forced flows must still work when the
            // store is unavailable). These states are never fully authenticated,
            // so authorize/consent gate them independently.
            useLocal();
            return;
        }
        const bool hasIdentity = session->find("userId") || session->find("sub");
        if (hasIdentity)
        {
            reject();
            return;
        }
        // Anonymous local sessions may still have an authoritative record
        // after the framework hydrates them on another replica.
    }

    if (!store)
    {
        useLocal();
        return;
    }

    const std::string sid = ::fulla::drogon::utils::sessionStoreId(session);
    if (sid.empty())
    {
        if (tracked)
        {
            reject();
        }
        else
        {
            useLocal();
        }
        return;
    }

    auto local = std::make_shared<std::function<void()>>(std::move(useLocal));
    auto record = std::make_shared<std::function<void(const ::fulla::identity::SessionRecord &)>>(
      std::move(useRecord)
    );
    auto rejected = std::make_shared<std::function<void()>>(std::move(reject));
    store->get(
      sid,
      [local, record, rejected, tracked](
        ::fulla::identity::SessionStoreStatus status,
        std::optional<::fulla::identity::SessionRecord> found
      ) {
          if (status == ::fulla::identity::SessionStoreStatus::Ok && found)
          {
              (*record)(*found);
              return;
          }
          if (!tracked && status == ::fulla::identity::SessionStoreStatus::NotFound)
          {
              (*local)();
              return;
          }
          (*rejected)();
      }
    );
}

}  // namespace fulla::drogon::controllers::detail
