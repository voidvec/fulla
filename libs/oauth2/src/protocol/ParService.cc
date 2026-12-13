#include <fulla/oauth2/protocol/ParService.h>
#include <fulla/oauth2/pkce/Pkce.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/oauth2/protocol/TokenCrypto.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace fulla::oauth2::protocol
{

bool MemoryParStore::save(const ParRecord &record)
{
    std::lock_guard<std::mutex> lock(mutex_);
    records_[record.requestUri] = record;
    return true;
}

ParConsumeResult MemoryParStore::consume(
  const std::string &requestUri,
  const std::string &clientId,
  int64_t nowSecs
)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(requestUri);
    if (it == records_.end())
        return {ParConsumeStatus::NotFound, std::nullopt};

    ParRecord &rec = it->second;
    if (rec.request.clientId != clientId)
        return {ParConsumeStatus::ClientMismatch, std::nullopt};
    if (rec.consumed)
        return {ParConsumeStatus::AlreadyConsumed, std::nullopt};
    if (nowSecs >= rec.expiresAt)
    {
        records_.erase(it);
        return {ParConsumeStatus::Expired, std::nullopt};
    }

    rec.consumed = true;
    return {ParConsumeStatus::Ok, rec.request};
}

void MemoryParStore::purgeExpired(int64_t nowSecs)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = records_.begin(); it != records_.end();)
    {
        if (it->second.expiresAt <= nowSecs || it->second.consumed)
            it = records_.erase(it);
        else
            ++it;
    }
}

ParService::ParService(
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<IParStore> store,
  int64_t ttlSeconds
)
    : crypto_(std::move(crypto)),
      store_(store ? std::move(store) : std::make_shared<MemoryParStore>()),
      ttlSeconds_(ttlSeconds > 0 ? ttlSeconds : 60)
{
}

ParCreateResult ParService::validateAndBuildRecord(
  const ParRequest &request,
  const fulla::oauth2::model::OAuth2Client &client,
  bool requirePkce,
  int64_t nowSecs,
  ParRecord &outRecord
) const
{
    if (!crypto_ || !store_)
        return {false, "", 0, "server_error", "PAR service not initialized"};

    if (request.clientId.empty() || request.clientId != client.clientId)
        return {false, "", 0, "invalid_client", "client_id mismatch"};

    if (request.responseType != "code")
        return {false, "", 0, "unsupported_response_type", "response_type must be 'code'"};

    fulla::oauth2::model::Client aggregate(client);
    if (request.redirectUri.empty() || !aggregate.isRegisteredRedirectUri(request.redirectUri))
        return {false, "", 0, "invalid_redirect_uri", "redirect_uri is not registered for client"};

    if (request.state.size() < 8 || request.state.size() > 512)
        return {false, "", 0, "invalid_request", "state must be between 8 and 512 characters"};

    if (request.nonce.size() > 512)
        return {false, "", 0, "invalid_request", "nonce exceeds 512 characters"};

    if (!request.prompt.empty())
    {
        std::vector<std::string> promptValues;
        std::stringstream pss(request.prompt);
        std::string item;
        while (std::getline(pss, item, ' '))
        {
            if (!item.empty())
                promptValues.push_back(item);
        }
        const bool hasNone =
          std::find(promptValues.begin(), promptValues.end(), "none") != promptValues.end();
        if (hasNone && promptValues.size() > 1)
            return {false, "", 0, "invalid_request", "prompt=none cannot be combined with other prompt values"};
    }

    if (requirePkce && request.codeChallenge.empty())
        return {false, "", 0, "invalid_request", "PKCE (code_challenge) is required"};

    if (!request.codeChallenge.empty())
    {
        if (request.codeChallengeMethod != "S256")
            return {false, "", 0, "invalid_request", "code_challenge_method must be 'S256'"};
        if (!fulla::oauth2::pkce::isValidCodeChallengeFormat(request.codeChallenge))
            return {false, "", 0, "invalid_request", "invalid code_challenge format"};
    }

    if (!request.scope.empty() && !aggregate.allowsAllScopes(request.scope))
        return {false, "", 0, "invalid_scope", "requested scope exceeds client allowed scopes"};

    // RFC 8707 (v1.8.0 R2): validate, canonicalize, and authorize pushed resource indicators.
    std::vector<std::string> canonicalResources;
    if (!request.resources.empty())
    {
        auto canon = canonicalizeResourceIndicators(request.resources, allowInsecureResourceUri_);
        if (!canon.ok)
            return {false, "", 0, "invalid_target", canon.error};
        for (const auto &r : canon.resources)
        {
            if (!isResourceAllowedForClient(r, client.allowedResources, allowInsecureResourceUri_))
            {
                return {
                  false,
                  "",
                  0,
                  "invalid_target",
                  "requested resource is not allowed for this client"
                };
            }
        }
        canonicalResources = std::move(canon.resources);
    }

    const std::string handle = generateSecureToken(*crypto_, 32);
    if (handle.empty())
        return {false, "", 0, "server_error", "CSPRNG failure"};

    outRecord.requestUri = std::string(kParRequestUriPrefix) + handle;
    outRecord.request = request;
    outRecord.request.resources = std::move(canonicalResources);
    outRecord.request.fromPar = true;
    outRecord.expiresAt = nowSecs + ttlSeconds_;
    outRecord.consumed = false;
    return {true, outRecord.requestUri, ttlSeconds_, "", ""};
}

ParCreateResult ParService::createRequest(
  const ParRequest &request,
  const fulla::oauth2::model::OAuth2Client &client,
  bool requirePkce,
  int64_t nowSecs
)
{
    ParRecord record;
    auto check = validateAndBuildRecord(request, client, requirePkce, nowSecs, record);
    if (!check.ok)
        return check;

    store_->purgeExpired(nowSecs);
    if (!store_->save(record))
        return {false, "", 0, "server_error", "failed to persist PAR request"};

    return check;
}

void ParService::createRequestAsync(
  const ParRequest &request,
  const fulla::oauth2::model::OAuth2Client &client,
  bool requirePkce,
  int64_t nowSecs,
  std::function<void(ParCreateResult)> &&cb
)
{
    auto sharedCb = std::make_shared<std::function<void(ParCreateResult)>>(std::move(cb));
    ParRecord record;
    auto check = validateAndBuildRecord(request, client, requirePkce, nowSecs, record);
    if (!check.ok)
    {
        if (*sharedCb)
            (*sharedCb)(std::move(check));
        return;
    }

    store_->purgeExpiredAsync(nowSecs);
    const std::string requestUri = record.requestUri;
    const int64_t ttl = ttlSeconds_;
    store_->saveAsync(record, [sharedCb, requestUri, ttl](bool saved) {
        if (!*sharedCb)
            return;
        if (!saved)
        {
            (*sharedCb)({false, "", 0, "server_error", "failed to persist PAR request"});
            return;
        }
        (*sharedCb)({true, requestUri, ttl, "", ""});
    });
}

ParConsumeResult ParService::consumeRequest(
  const std::string &requestUri,
  const std::string &clientId,
  int64_t nowSecs
)
{
    if (!store_)
        return {ParConsumeStatus::NotFound, std::nullopt};
    if (requestUri.rfind(kParRequestUriPrefix, 0) != 0)
        return {ParConsumeStatus::InvalidRequestUri, std::nullopt};
    return store_->consume(requestUri, clientId, nowSecs);
}

void ParService::consumeRequestAsync(
  const std::string &requestUri,
  const std::string &clientId,
  int64_t nowSecs,
  std::function<void(ParConsumeResult)> &&cb
)
{
    if (!store_)
    {
        if (cb)
            cb({ParConsumeStatus::NotFound, std::nullopt});
        return;
    }
    if (requestUri.rfind(kParRequestUriPrefix, 0) != 0)
    {
        if (cb)
            cb({ParConsumeStatus::InvalidRequestUri, std::nullopt});
        return;
    }
    store_->consumeAsync(requestUri, clientId, nowSecs, std::move(cb));
}

}  // namespace fulla::oauth2::protocol
