#pragma once

// v1.7.2: the authorize -> consent redirect (consent URL assembly, the
// one-shot consent_csrf mint against the browser session, the org-context
// slot, and the PAR variant that mints a fresh par_tx) used to live inline
// in AuthorizationEndpointController::authorize. The fresh-login consent
// re-prompt for third-party clients (SessionController::login's embedded
// form path) needs the exact same emission, so it is extracted here —
// same URL shapes, same slot bookkeeping; the authorize endpoint's
// integration tests pin them.
//
// Shared-path notes (mirroring the original inline comments):
//   * oauth2.consent_url is configurable and may already carry a query
//     string — append via authorizeUrlQuerySeparator, not a bare '?'.
//   * In PAR mode only the opaque par_tx plus display identifiers travel
//     to the consent UI; the authoritative OAuth2 parameters stay
//     server-side in the re-minted transaction (the login POST already
//     consumed the original one).
//   * The consent_csrf mint needs an authenticated session; without one
//     the redirect still goes out, but no csrf parameter is appended (the
//     consent POST then refuses it — a login path always has a session).
//   * The emission is always a browser 302: both callers (authorize's
//     consent branch, the hosted login form) drive full-page navigation.
//     The json=true login API keeps its legacy direct-issuance contract.

#include <drogon/drogon.h>

#include <fulla/common/ports/IConsentChallengeStore.h>
#include <fulla/drogon/error/ErrorResponder.h>  // fulla::common::error::ErrorResponder
#include <fulla/drogon/utils/ConsentCsrfSlots.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/OrgContextSlots.h>
#include <fulla/drogon/utils/PortalUrl.h>
#include <fulla/oauth2/protocol/ParService.h>

#include "ParAuthTxStore.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

class OAuth2Plugin;

namespace fulla::drogon::controllers::detail
{

inline std::string makeConsentScopeBindingKey(
  const std::string &consentCsrf,
  const std::string &clientId,
  const std::string &scope
)
{
    return "scope:" +
           ::fulla::drogon::utils::hashToken(consentCsrf + "\n" + clientId + "\n" + scope);
}

inline std::mutex &consentScopeSlotsMutex()
{
    static std::mutex m;
    return m;
}

inline void mintSessionConsentScopeSlot(
  const ::drogon::SessionPtr &session,
  const std::string &boundKey,
  int64_t nowSeconds
)
{
    if (!session || boundKey.empty())
        return;
    static constexpr const char *kKey = "pending_consent_scope_slots";
    std::lock_guard<std::mutex> lock(consentScopeSlotsMutex());
    Json::Value arr(Json::arrayValue);
    if (session->find(kKey))
    {
        Json::CharReaderBuilder rb;
        std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
        std::string raw = session->get<std::string>(kKey);
        Json::Value parsed;
        std::string errs;
        if (reader->parse(raw.data(), raw.data() + raw.size(), &parsed, &errs) && parsed.isArray())
        {
            for (const auto &entry : parsed)
            {
                if (
                  entry.isObject() && entry["n"].isString() && entry["t"].isInt64() &&
                  (nowSeconds - entry["t"].asInt64()) <=
                    ::fulla::drogon::utils::ConsentCsrfSlots::kTtlSeconds
                )
                {
                    arr.append(entry);
                }
            }
        }
    }
    Json::Value next(Json::arrayValue);
    const Json::ArrayIndex maxKeep =
      static_cast<Json::ArrayIndex>(::fulla::drogon::utils::ConsentCsrfSlots::kMaxSlots - 1);
    const Json::ArrayIndex start = arr.size() > maxKeep ? (arr.size() - maxKeep) : 0;
    for (Json::ArrayIndex i = start; i < arr.size(); ++i)
        next.append(arr[i]);
    Json::Value item(Json::objectValue);
    item["n"] = boundKey;
    item["t"] = static_cast<Json::Int64>(nowSeconds);
    next.append(item);
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    session->erase(kKey);
    session->insert(kKey, Json::writeString(wb, next));
}

inline bool consumeSessionConsentScopeSlot(
  const ::drogon::SessionPtr &session,
  const std::string &boundKey,
  int64_t nowSeconds
)
{
    if (!session || boundKey.empty())
        return false;
    static constexpr const char *kKey = "pending_consent_scope_slots";
    std::lock_guard<std::mutex> lock(consentScopeSlotsMutex());
    if (!session->find(kKey))
        return false;
    Json::CharReaderBuilder rb;
    std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
    std::string raw = session->get<std::string>(kKey);
    Json::Value parsed;
    std::string errs;
    if (!reader->parse(raw.data(), raw.data() + raw.size(), &parsed, &errs) || !parsed.isArray())
        return false;
    bool matched = false;
    Json::Value remaining(Json::arrayValue);
    for (const auto &entry : parsed)
    {
        if (
          !entry.isObject() || !entry["n"].isString() || !entry["t"].isInt64() ||
          (nowSeconds - entry["t"].asInt64()) >
            ::fulla::drogon::utils::ConsentCsrfSlots::kTtlSeconds
        )
        {
            continue;
        }
        if (!matched && entry["n"].asString() == boundKey)
        {
            matched = true;
            continue;
        }
        remaining.append(entry);
    }
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    session->erase(kKey);
    session->insert(kKey, Json::writeString(wb, remaining));
    return matched;
}

// Everything the consent screen (or, in PAR mode, the transaction behind
// it) needs. `parReq` engaged selects the PAR variant; it is held BY VALUE
// because the re-mint's DB callback fires after the caller's frame is gone
// (a raw pointer into an enclosing lambda capture would dangle).
struct ConsentRedirectContext
{
    std::string clientId;
    std::string publicSub;  // consent user_id (UUID public subject, P0-1 #255)
    std::string scope;
    std::string redirectUri;
    std::string state;
    std::string codeChallenge;
    std::string codeChallengeMethod;
    std::string nonce;
    std::optional<int32_t> orgId;
    std::optional<fulla::oauth2::protocol::ParRequest> parReq;
};

inline void emitConsentRedirect(
  const ::OAuth2Plugin *plugin,
  const std::shared_ptr<fulla::common::ports::IConsentChallengeStore> &consentStore,
  const ::drogon::HttpRequestPtr &req,
  ConsentRedirectContext ctx,
  std::function<void(const ::drogon::HttpResponsePtr &)> callback
)
{
    const std::string consentUrl = ::fulla::drogon::utils::authorizeConsentUrl();
    // Two terminal emissions share one callback: the normal redirect takes
    // a location string, the store-unavailable error path passes a prebuilt
    // Error Envelope response through. Both live on shared_ptrs so the
    // async store callbacks below stay lifetime-safe; each holds its own
    // copy of the caller's callback (std::function copies cheaply).
    auto callbackForRaw = callback;
    auto respondRedirect =
      std::make_shared<std::function<void(const std::string &)>>(
        [callback = std::move(callback)](const std::string &location) mutable {
            callback(::drogon::HttpResponse::newRedirectionResponse(location));
        }
      );
    auto respondRaw =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(
        [callback = std::move(callbackForRaw)](const ::drogon::HttpResponsePtr &r) mutable {
            callback(r);
        }
      );

    auto emitRedirect =
      [consentUrl, consentStore, req, ctx = std::move(ctx), respondRedirect, respondRaw](
        const std::string &parTxId
      ) {
          std::string location =
            consentUrl + ::fulla::drogon::utils::authorizeUrlQuerySeparator(consentUrl);
          if (ctx.parReq)
          {
              // N3 (P1) fix: only pass opaque par_tx + display identifiers to
              // the consent UI; authoritative OAuth2 params stay server-side.
              location +=
                "par_tx=" + ::drogon::utils::urlEncodeComponent(parTxId) +
                "&client_id=" + ::drogon::utils::urlEncodeComponent(ctx.clientId) +
                "&user_id=" + ::drogon::utils::urlEncodeComponent(ctx.publicSub);
          }
          else
          {
              location +=
                "client_id=" + ::drogon::utils::urlEncodeComponent(ctx.clientId) +
                "&user_id=" + ::drogon::utils::urlEncodeComponent(ctx.publicSub) +
                "&scope=" + ::drogon::utils::urlEncodeComponent(ctx.scope) +
                "&redirect_uri=" + ::drogon::utils::urlEncodeComponent(ctx.redirectUri) +
                "&state=" + ::drogon::utils::urlEncodeComponent(ctx.state);
              if (!ctx.codeChallenge.empty())
              {
                  location +=
                    "&code_challenge=" + ::drogon::utils::urlEncodeComponent(ctx.codeChallenge) +
                    "&code_challenge_method=" +
                    ::drogon::utils::urlEncodeComponent(ctx.codeChallengeMethod);
              }
              if (!ctx.nonce.empty())
                  location += "&nonce=" + ::drogon::utils::urlEncodeComponent(ctx.nonce);
          }
          if (req->session())
          {
              std::string consentCsrf = ::fulla::drogon::utils::generateSecureToken();
              location += "&consent_csrf=" + ::drogon::utils::urlEncodeComponent(consentCsrf);
              if (consentStore)
              {
                  const std::string sid = req->session()->sessionId();
                  auto emitFinalRedirect = [respondRedirect, location]() {
                      (*respondRedirect)(location);
                  };
                  auto respondStoreUnavailable = [req, respondRaw]() {
                      ::fulla::common::error::ErrorResponder::respond(
                        req,
                        [respondRaw](const ::drogon::HttpResponsePtr &r) { (*respondRaw)(r); },
                        "INTERNAL_ERROR",
                        "consent redirect: consent challenge storage unavailable"
                      );
                  };
                  consentStore->mintCsrf(
                    sid,
                    consentCsrf,
                    ::fulla::drogon::utils::ConsentCsrfSlots::kTtlSeconds,
                    ::fulla::drogon::utils::ConsentCsrfSlots::kMaxSlots,
                    [consentStore, sid, consentCsrf, ctx, emitFinalRedirect, respondStoreUnavailable](
                      fulla::common::ports::ConsentChallengeStatus status
                    ) mutable {
                        if (status != fulla::common::ports::ConsentChallengeStatus::Ok)
                        {
                            respondStoreUnavailable();
                            return;
                        }
                        auto proceedToOrgOrRedirect =
                          [consentStore, sid, ctx, emitFinalRedirect, respondStoreUnavailable]() {
                              if (ctx.orgId.has_value() && !ctx.state.empty())
                              {
                                  consentStore->mintOrgContext(
                                    sid,
                                    ctx.state,
                                    *ctx.orgId,
                                    ::fulla::drogon::utils::OrgContextSlots::kTtlSeconds,
                                    ::fulla::drogon::utils::OrgContextSlots::kMaxSlots,
                                    [emitFinalRedirect, respondStoreUnavailable](
                                      fulla::common::ports::ConsentChallengeStatus orgStatus
                                    ) {
                                        if (orgStatus !=
                                            fulla::common::ports::ConsentChallengeStatus::Ok)
                                        {
                                            respondStoreUnavailable();
                                            return;
                                        }
                                        emitFinalRedirect();
                                    }
                                  );
                                  return;
                              }
                              emitFinalRedirect();
                          };
                        if (!ctx.parReq)
                        {
                            // R3 P2: bind non-PAR consent challenge to authoritative (clientId, scope)
                            // under a separate ':scope' namespace so tampering POST scope fails closed.
                            const std::string boundKey =
                              makeConsentScopeBindingKey(consentCsrf, ctx.clientId, ctx.scope);
                            consentStore->mintCsrf(
                              sid + ":scope",
                              boundKey,
                              ::fulla::drogon::utils::ConsentCsrfSlots::kTtlSeconds,
                              ::fulla::drogon::utils::ConsentCsrfSlots::kMaxSlots,
                              [proceedToOrgOrRedirect, respondStoreUnavailable](
                                fulla::common::ports::ConsentChallengeStatus scopeStatus
                              ) {
                                  if (scopeStatus !=
                                      fulla::common::ports::ConsentChallengeStatus::Ok)
                                  {
                                      respondStoreUnavailable();
                                      return;
                                  }
                                  proceedToOrgOrRedirect();
                              }
                            );
                            return;
                        }
                        proceedToOrgOrRedirect();
                    }
                  );
                  return;
              }
              const int64_t nowSecs =
                static_cast<int64_t>(::trantor::Date::now().secondsSinceEpoch());
              ::fulla::drogon::utils::ConsentCsrfSlots::mint(
                req->session(), consentCsrf, nowSecs
              );
              if (!ctx.parReq)
              {
                  mintSessionConsentScopeSlot(
                    req->session(),
                    makeConsentScopeBindingKey(consentCsrf, ctx.clientId, ctx.scope),
                    nowSecs
                  );
              }
          }
          if (req->session() && ctx.orgId.has_value() && !ctx.state.empty())
          {
              ::fulla::drogon::utils::OrgContextSlots::mint(
                req->session(),
                ctx.state,
                *ctx.orgId,
                static_cast<int64_t>(::trantor::Date::now().secondsSinceEpoch())
              );
          }
          (*respondRedirect)(location);
      };

    if (ctx.parReq)
    {
        // Re-mint a PAR transaction for the consent screen; an empty id
        // degrades to the same empty-par_tx fallback the authorize
        // endpoint's mint wrapper uses.
        auto sharedEmit =
          std::make_shared<std::function<void(const std::string &)>>(std::move(emitRedirect));
        ::fulla::drogon::controllers::par_tx::ParAuthTxStore::instance().mint(
          plugin,
          *ctx.parReq,
          [sharedEmit](std::string txId) { (*sharedEmit)(txId); }
        );
        return;
    }
    emitRedirect("");
}

}  // namespace fulla::drogon::controllers::detail
