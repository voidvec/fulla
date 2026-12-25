#include <fulla/oauth2/protocol/TokenService.h>
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/common/observability/AuditActions.h>

#include <fulla/common/model/Subject.h>
#include <fulla/oauth2/pkce/Pkce.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/oauth2/protocol/TokenCrypto.h>

#include <chrono>

namespace ae = ::fulla::common::observability::audit_events;

namespace fulla::oauth2::protocol
{

namespace
{
int64_t nowSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch()
    )
      .count();
}

Json::Value makeError(const std::string &error, const std::string &desc = "")
{
    Json::Value json;
    json["error"] = error;
    if (!desc.empty())
        json["error_description"] = desc;
    return json;
}

// Review MINOR #2: token-exact scope membership. OAuth scopes are
// space-separated tokens (RFC 6749 §3.3); a substring match would let
// `myopenid` falsely satisfy an `openid` check. libs/oauth2 cannot depend
// on libs/drogon's ScopeChecker (wrong dependency direction), so this is a
// framework-free equivalent. Mirrors fulla::drogon::utils::hasScope.
bool scopeContains(std::string_view scopes, std::string_view required)
{
    if (required.empty())
        return true;
    std::string_view s = scopes;
    while (!s.empty())
    {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
            s.remove_prefix(1);
        if (s.empty())
            break;
        auto pos = s.find(' ');
        std::string_view tok = (pos == std::string_view::npos) ? s : s.substr(0, pos);
        if (tok == required)
            return true;
        s = (pos == std::string_view::npos) ? std::string_view{} : s.substr(pos);
    }
    return false;
}
}  // namespace

TokenService::TokenService(
  std::shared_ptr<fulla::oauth2::repository::IClientRepository> clients,
  std::shared_ptr<fulla::oauth2::repository::IGrantRepository> grants,
  std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokens,
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<fulla::common::ports::IAuditSink> auditSink,
  std::shared_ptr<fulla::common::ports::ISubjectResolver> subjectResolver,
  std::shared_ptr<fulla::common::ports::IRoleProvider> roleProvider,
  int64_t authCodeTtl,
  int64_t accessTokenTtl,
  int64_t refreshTokenTtl,
  std::string issuer
)
    : clients_(std::move(clients)),
      grants_(std::move(grants)),
      tokens_(std::move(tokens)),
      crypto_(std::move(crypto)),
      auditSink_(std::move(auditSink)),
      subjectResolver_(std::move(subjectResolver)),
      roleProvider_(std::move(roleProvider)),
      authCodeTtl_(authCodeTtl),
      accessTokenTtl_(accessTokenTtl),
      refreshTokenTtl_(refreshTokenTtl),
      issuer_(std::move(issuer))
{
}

void TokenService::resolveRoles(
  const std::string &subject,
  std::function<void(std::vector<std::string>)> &&cb
)
{
    if (!roleProvider_)
    {
        cb({});
        return;
    }

    // Phase 4.5: prefer the subject-string role lookup when the provider
    // supports it -- preserves the legacy "roles keyed by subject string"
    // semantics (MemoryRoleRepository's userRoles_ map, populated from
    // admin_users config) byte-for-byte, without needing a subject_mapping
    // row for config-only subjects like "admin". Falls back to the pure
    // two-port chain (ISubjectResolver -> getRoles(int32)) otherwise.
    if (roleProvider_->supportsSubjectLookup())
    {
        roleProvider_->getRoles(subject, std::move(cb));
        return;
    }

    if (!subjectResolver_)
    {
        cb({});
        return;
    }

    fulla::common::model::Subject subjectValue(subject);
    auto roleProvider = roleProvider_;
    subjectResolver_->resolve(
      subjectValue,
      [roleProvider, cb = std::move(cb)](std::optional<int32_t> internalUserId) mutable {
          if (!internalUserId)
          {
              cb({});
              return;
          }
          roleProvider->getRoles(*internalUserId, std::move(cb));
      }
    );
}

void TokenService::resolveOrgContextForClaims(
  const std::string &subject,
  const std::optional<int32_t> &orgId,
  const std::string &scope,
  std::function<void(std::optional<fulla::common::ports::OrgContextInfo>)> &&cb
)
{
    // Claim release is gated on both `org` and `openid` (plus an initialized
    // JwkManager): org_ctx is only emitted inside id_token claims, so API-only
    // tokens skip the 3-hop resolver while still persisting orgId on the
    // issued access/refresh tokens. No binding, missing scope, or no resolver
    // -> nullopt (org_ctx is claim data; its failure mode is absence).
    if (
      !orgContextResolver_ || !orgId.has_value() || !scopeContains(scope, "org") ||
      !scopeContains(scope, "openid") || !jwkManager_ || !jwkManager_->isInitialized()
    )
    {
        cb(std::nullopt);
        return;
    }
    orgContextResolver_->resolveOrgContext(subject, *orgId, std::move(cb));
}


namespace
{
// P1-3 (#280): scalar source-path resolution, mirroring
// fulla::drogon::utils::resolveClaimSourceValue (Domain cannot depend on
// the drogon layer; the two implementations share unit-test coverage).
bool resolveClaimSourceValueImpl(
  const std::string &sourcePath,
  const std::string &userJson,
  std::string &outValue
)
{
    outValue.clear();
    Json::CharReaderBuilder rb;
    Json::Value root;
    std::istringstream in(userJson);
    std::string errs;
    if (!Json::parseFromStream(rb, in, &root, &errs) || !root.isObject())
        return false;
    Json::Value node;
    if (sourcePath == "user.display_name")
    {
        node = root["display_name"];
    }
    else
    {
        static const std::string kPrefix = "custom_attributes.";
        if (sourcePath.rfind(kPrefix, 0) != 0)
            return false;
        std::string key = sourcePath.substr(kPrefix.size());
        const Json::Value &attrs = root["custom_attributes"];
        if (!attrs.isObject() || !attrs.isMember(key))
            return false;
        node = attrs[key];
    }
    if (node.isString())
    {
        outValue = node.asString();
        return !outValue.empty();
    }
    if (node.isIntegral())
    {
        outValue = std::to_string(node.asInt64());
        return true;
    }
    if (node.isNumeric())
    {
        outValue = std::to_string(node.asDouble());
        return true;
    }
    if (node.isBool())
    {
        outValue = node.asBool() ? "true" : "false";
        return true;
    }
    return false;
}
}  // namespace

void TokenService::resolveMappedClaims(
  const std::string &subject,
  const std::string &scope,
  const char *target,
  std::function<void(Json::Value)> &&cb
)
{
    Json::Value empty(Json::objectValue);
    if (!claimMappingsProvider_ || !userProfileResolver_)
    {
        cb(std::move(empty));
        return;
    }
    auto sharedCb = std::make_shared<std::function<void(Json::Value)>>(std::move(cb));
    claimMappingsProvider_->getEnabledMappings(
      [self = shared_from_this(), subject, scope, target, sharedCb](
        std::vector<fulla::common::ports::ClaimMappingEntry> mappings) mutable {
          // Keep only the mappings whose trigger scope the token carries
          // and whose include_in covers the target surface.
          std::vector<fulla::common::ports::ClaimMappingEntry> active;
          for (auto &m : mappings)
          {
            if (m.includeIn != "both" && m.includeIn != target)
                continue;
            if (!scopeContains(scope, m.scopeName))
                continue;
            active.push_back(std::move(m));
          }
          if (active.empty())
          {
              (*sharedCb)(Json::Value(Json::objectValue));
              return;
          }
          self->userProfileResolver_(
            subject,
            [self, active = std::move(active), sharedCb](std::optional<std::string> profileJson) {
                Json::Value claims(Json::objectValue);
                if (profileJson.has_value())
                {
                    for (const auto &m : active)
                    {
                        std::string value;
                        // Scalar resolution only (objects/arrays never
                        // publish); absent source = claim omitted.
                        if (resolveClaimSourceValueImpl(m.sourcePath, *profileJson, value))
                            claims[m.claimName] = value;
                    }
                }
                (*sharedCb)(std::move(claims));
            });
      });
}

void TokenService::audit(
  const std::string &action,
  const std::string &outcome,
  const std::string &actorId,
  const std::string &targetType,
  const std::string &targetId
)
{
    if (!auditSink_)
        return;

    fulla::common::observability::AuditEvent event;
    event.actorType = "user";
    event.actorId = actorId;
    event.action = action;
    event.targetType = targetType;
    event.targetId = targetId;
    event.outcome = outcome;
    auditSink_->record(event);
}

void TokenService::generateAuthorizationCode(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId
)
{
    generateAuthorizationCodeWithResources(
      clientId,
      subject,
      scope,
      redirectUri,
      codeChallenge,
      codeChallengeMethod,
      nonce,
      std::move(callback),
      authTime,
      amr,
      orgId,
      std::nullopt
    );
}

void TokenService::generateAuthorizationCodeWithResources(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId,
  const std::optional<std::vector<std::string>> &approvedResources
)
{
    generateAuthorizationCodeWithPolicy(
      clientId,
      subject,
      scope,
      redirectUri,
      codeChallenge,
      codeChallengeMethod,
      nonce,
      std::move(callback),
      authTime,
      amr,
      orgId,
      approvedResources,
      std::nullopt
    );
}

void TokenService::generateAuthorizationCodeWithPolicy(
  const std::string &clientId,
  const std::string &subject,
  const std::string &scope,
  const std::string &redirectUri,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod,
  const std::string &nonce,
  std::function<void(bool, std::string, std::string)> &&callback,
  int64_t authTime,
  const std::string &amr,
  const std::optional<int32_t> &orgId,
  const std::optional<std::vector<std::string>> &approvedResources,
  const std::optional<bool> &offlineGranted
)
{
    if (!grants_ || !crypto_)
    {
        callback(false, "", "Storage not initialized");
        return;
    }

    auto code = generateSecureToken(*crypto_);
    // P2-1: "" means the CSPRNG failed — refuse issuance instead of
    // persisting/handing out a deterministic value.
    if (code.empty())
    {
        callback(false, "", "CSPRNG failure");
        return;
    }
    // Codex review (PR #197): the oauth2_codes.nonce column is VARCHAR(512);
    // an over-long nonce makes the insert fail, and saveAuthCode's void
    // callback surfaces that as a dead code at exchange time. Reject here at
    // the single issuance chokepoint instead.
    if (nonce.size() > 512)
    {
        callback(false, "", "nonce exceeds 512 characters");
        return;
    }
    fulla::oauth2::model::OAuth2AuthCode authCode;
    authCode.code = hashToken(*crypto_, code);
    authCode.clientId = clientId;
    authCode.userId = subject;
    authCode.scope = scope;
    authCode.redirectUri = redirectUri;
    authCode.codeChallenge = codeChallenge;
    authCode.codeChallengeMethod = codeChallengeMethod;
    authCode.nonce = nonce;
    authCode.expiresAt = nowSeconds() + authCodeTtl_;
    // F-022 (OIDC Core §3.1.3.7): thread the session's auth_time + amr onto
    // the code so the token endpoint can stamp them into the id_token.
    authCode.authTime = authTime;
    authCode.amr = amr;
    // v1.4.0 M1 (design §2.1 item 4): the org binding picked at authorize
    // time rides the code row; token exchange inherits it down the chain.
    authCode.orgId = orgId;
    // RFC 8707 (v1.8.0 R2): three-state approved resource indicators.
    if (approvedResources.has_value())
    {
        auto canon =
          canonicalizeResourceIndicators(*approvedResources, allowInsecureResourceUri_);
        if (!canon.ok)
        {
            callback(false, "", canon.error);
            return;
        }
        authCode.approvedResources = std::move(canon.resources);
    }
    // OIDC Core 1.0 §11 (v1.8.0 R3): offline_access consent/grant marker.
    authCode.offlineGranted = offlineGranted;

    grants_->saveAuthCode(authCode, [callback = std::move(callback), code]() {
        callback(true, code, "");
    });
}

void TokenService::exchangeCodeForToken(
  const std::string &code,
  const std::string &clientId,
  const std::string &clientSecret,
  const std::string &redirectUri,
  const std::string &codeVerifier,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    if (!clients_ || !grants_ || !tokens_ || !crypto_)
    {
        callback(makeError("server_error"));
        return;
    }

    // Same lifetime-safety pattern as the original (defect 1.9 fix): capture
    // `self` at the outermost async call and thread it through every nested
    // continuation.
    auto self = shared_from_this();
    clients_->validateClient(
      clientId,
      clientSecret,
      [self, code, clientId, redirectUri, codeVerifier, resource, callback = std::move(callback)](
        bool isValid
      ) mutable {
          if (!isValid)
          {
              callback(makeError("invalid_client", "Client authentication failed"));
              return;
          }

          self->exchangeCodeForAuthenticatedClient(
            code, clientId, redirectUri, codeVerifier, std::move(callback), resource
          );
      }
    );
}

void TokenService::exchangeCodeForAuthenticatedClient(
  const std::string &code,
  const std::string &clientId,
  const std::string &redirectUri,
  const std::string &codeVerifier,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    if (!clients_ || !grants_ || !tokens_ || !crypto_)
    {
        callback(makeError("server_error"));
        return;
    }

    auto self = shared_from_this();
    {
          self->grants_->consumeAuthCode(
            hashToken(*self->crypto_, code),
            redirectUri,
            [self, callback = std::move(callback), clientId, codeVerifier, resource](
              std::optional<fulla::oauth2::model::OAuth2AuthCode> authCodeOpt
            ) {
                if (!authCodeOpt)
                {
                    callback(makeError("invalid_grant", "Invalid authorization code"));
                    return;
                }
                if (authCodeOpt->clientId != clientId)
                {
                    // P2-6(1): RFC 6749 5.2 — a code issued to another
                    // client is invalid_grant, not invalid_client.
                    callback(makeError("invalid_grant", "Authorization code was issued to another client"));
                    return;
                }

                if (!authCodeOpt->codeChallenge.empty())
                {
                    // PKCE was used - validate code_verifier.
                    if (
                      codeVerifier.empty() ||
                      !self->validatePkceCodeVerifier(
                        codeVerifier, authCodeOpt->codeChallenge, authCodeOpt->codeChallengeMethod
                      )
                    )
                    {
                        callback(makeError("invalid_grant", "PKCE validation failed"));
                        return;
                    }
                }
                // No advisory PUBLIC-client-without-PKCE warning here (the
                // original logs it via ILogger, which this Domain-layer port
                // does not depend on to avoid growing the constructor
                // parameter list for a warning-only side channel; full
                // enforcement happens at /oauth2/authorize time regardless).

                auto now = nowSeconds();
                if (now > authCodeOpt->expiresAt)
                {
                    callback(makeError("invalid_grant", "Code expired"));
                    return;
                }

                auto authCode = *authCodeOpt;
                auto requestedResourceOpt =
                  resource.empty() ? std::nullopt : std::optional<std::string>(resource);

                auto proceedWithResolvedAudience =
                  [self, callback, authCode, now](
                    std::string resolvedAudience, bool issueRefreshToken
                  ) {
                      // v1.4.0 M1 (design §2.1): resolve the org_ctx claim data
                      // first -- a nullopt hop when the code carries no org
                      // binding, the granted scopes lack `org`, or no resolver
                      // is wired -- then roles, then issuance.
                      self->resolveOrgContextForClaims(
                        authCode.userId,
                        authCode.orgId,
                        authCode.scope,
                        [self, callback, authCode, now, resolvedAudience, issueRefreshToken](
                          std::optional<fulla::common::ports::OrgContextInfo> orgCtx
                        ) {
                            self->resolveRoles(
                              authCode.userId,
                              [self,
                               callback,
                               authCode,
                               now,
                               orgCtx,
                               resolvedAudience,
                               issueRefreshToken](
                                std::vector<std::string> roles
                              ) {
                                  Json::Value rolesJson(Json::arrayValue);
                                  for (const auto &r : roles)
                                      rolesJson.append(r);

                                  auto tokenStr = generateSecureToken(*self->crypto_);
                                  std::string refreshTokenStr;
                                  std::string familyId;
                                  if (issueRefreshToken)
                                  {
                                      refreshTokenStr = generateSecureToken(*self->crypto_);
                                      familyId = generateSecureToken(*self->crypto_, 16);
                                  }
                                  // P2-1: refuse issuance on CSPRNG failure ("" results).
                                  if (
                                    tokenStr.empty() ||
                                    (issueRefreshToken &&
                                     (refreshTokenStr.empty() || familyId.empty()))
                                  )
                                  {
                                      self->audit(
                                        ae::kTokenIssued, "failure", authCode.userId, "token", ""
                                      );
                                      callback(makeError("server_error", "Token generation failed"));
                                      return;
                                  }
                                  fulla::oauth2::model::OAuth2AccessToken token;
                                  token.token = hashToken(*self->crypto_, tokenStr);
                                  token.clientId = authCode.clientId;
                                  token.userId = authCode.userId;
                                  token.scope = authCode.scope;
                                  // P2 #10: record the real issue time so introspection's
                                  // iat (RFC 7662 §2.2) is populated, not left at the 0
                                  // default (which the introspect endpoint silently omits).
                                  token.issuedAt = now;
                                  token.expiresAt = now + self->accessTokenTtl_;
                                  // F-016: stamp the configured issuer at issuance so
                                  // introspection's iss matches the discovery document
                                  // (previously the column was never written and the DB
                                  // default leaked a hardcoded example.com URL).
                                  token.issuer = self->issuer_;
                                  // v1.4.0 M1 (design §2.1 item 4): the org binding
                                  // inherited from the code rides the token pair.
                                  token.orgId = authCode.orgId;
                                  // RFC 8707 (v1.8.0 R2): single-target audience resolved
                                  // from approvedResources + client allowlist + request.
                                  token.audience = resolvedAudience;

                                  auto finishIssuance =
                                    [self,
                                     callback,
                                     tokenStr,
                                     refreshTokenStr,
                                     rolesJson,
                                     authCode,
                                     now,
                                     orgCtx](bool ok) {
                                        if (!ok)
                                        {
                                            // Persistence failed: the tokens we would
                                            // hand out were never stored, so issuing
                                            // them anyway would be a silent failure
                                            // (introspection/refresh lookups all miss).
                                            self->audit(
                                              ae::kTokenIssued,
                                              "failure",
                                              authCode.userId,
                                              "token",
                                              ""
                                            );
                                            callback(
                                              makeError("server_error", "Failed to persist token pair")
                                            );
                                            return;
                                        }
                                        Json::Value json;
                                        json["access_token"] = tokenStr;
                                        json["token_type"] = "Bearer";
                                        // P1 #6: advertise the real configured lifetime, not a
                                        // hardcoded 3600 (RFC 6749 §5.1 requires expires_in to
                                        // be the token's actual remaining lifetime).
                                        json["expires_in"] = (Json::Int64)(self->accessTokenTtl_);
                                        if (!refreshTokenStr.empty())
                                            json["refresh_token"] = refreshTokenStr;
                                        json["roles"] = rolesJson;

                                  if (
                                    self->jwkManager_ && self->jwkManager_->isInitialized() &&
                                    scopeContains(authCode.scope, "openid")
                                  )
                                  {
                                      Json::Value idTokenClaims;
                                      idTokenClaims["iss"] = self->issuer_;
                                      idTokenClaims["sub"] = authCode.userId;
                                      idTokenClaims["aud"] = authCode.clientId;
                                      idTokenClaims["iat"] = (Json::Int64)now;
                                      // P1 #6: id_token exp follows the access token TTL
                                      // (OIDC Core §2 requires exp to be the real expiry).
                                      idTokenClaims["exp"] =
                                        (Json::Int64)(now + self->accessTokenTtl_);
                                      // #575 (OIDC Core §3.1.3.6): at_hash is REQUIRED
                                      // on the code-flow id_token. Signing is RS256-only
                                      // (RFC 9700), so the hash is SHA-256 and the
                                      // value is the base64url of the LEFT-MOST half
                                      // (16 bytes) of the digest over the exact
                                      // access_token string in this response. The
                                      // device-flow id_token (TokenEndpointController)
                                      // has no at_hash requirement and is assembled
                                      // elsewhere -- deliberately untouched.
                                      {
                                          const auto digest =
                                            self->crypto_->sha256(tokenStr);
                                          const std::string leftHalf(
                                            reinterpret_cast<const char *>(digest.data()),
                                            digest.size() >= 32 ? 16 : digest.size()
                                          );
                                          idTokenClaims["at_hash"] =
                                            self->crypto_->base64UrlEncode(leftHalf);
                                      }
                                      if (!authCode.nonce.empty())
                                      {
                                          idTokenClaims["nonce"] = authCode.nonce;
                                      }
                                      // F-022 (OIDC Core §2/§3.1.3.7): auth_time is
                                      // REQUIRED when max_age is requested; we always
                                      // emit it so RPs can enforce max_age client-side.
                                      if (authCode.authTime > 0)
                                      {
                                          idTokenClaims["auth_time"] =
                                            (Json::Int64)authCode.authTime;
                                      }
                                      // F-022: acr/amr reflect the authentication
                                      // strength. acr "1" = password only, "2" = MFA
                                      // (amr contains "mfa"); emit only when amr is set.
                                      if (!authCode.amr.empty())
                                      {
                                          Json::Value amrArray(Json::arrayValue);
                                          // amr is space-separated on the code; split
                                          // into the JSON array per OIDC Core §2.
                                          size_t s = 0;
                                          while (s < authCode.amr.size())
                                          {
                                              size_t e = authCode.amr.find(' ', s);
                                              if (e == std::string::npos)
                                                  e = authCode.amr.size();
                                              if (e > s)
                                                  amrArray.append(authCode.amr.substr(s, e - s));
                                              s = e + 1;
                                          }
                                          if (!amrArray.empty())
                                          {
                                              idTokenClaims["amr"] = amrArray;
                                              // MFA if any amr entry is "mfa",
                                              // otherwise password-level only.
                                              bool mfa = false;
                                              for (const auto &v : amrArray)
                                              {
                                                  if (v.asString() == "mfa")
                                                  {
                                                      mfa = true;
                                                      break;
                                                  }
                                              }
                                              // R-1 (OIDC Core §2): acr is a STRING
                                              // claim, and discovery advertises string
                                              // values "1"/"2" -- emit as string, not
                                              // integer.
                                              idTokenClaims["acr"] = mfa ? "2" : "1";
                                          }
                                      }
                                      // v1.4.0 M1 (design §2.1 item 3): org_ctx =
                                      // the active org + the user's CURRENT roles
                                      // in it (O7: the resolver re-checks
                                      // membership, so a removed member's refresh
                                      // stops carrying org_ctx). orgCtx present
                                      // implies authCode.orgId present.
                                      if (orgCtx.has_value() && authCode.orgId.has_value())
                                      {
                                          Json::Value orgCtxClaim;
                                          orgCtxClaim["org_id"] = (Json::Int64)*authCode.orgId;
                                          orgCtxClaim["org_name"] = orgCtx->orgName;
                                          Json::Value orgRoles(Json::arrayValue);
                                          for (const auto &r : orgCtx->roles)
                                          {
                                              orgRoles.append(r);
                                          }
                                          orgCtxClaim["roles"] = orgRoles;
                                          idTokenClaims["org_ctx"] = orgCtxClaim;
                                      }

                                      // P1-3 (#280): mapped claims merge after
                                      // the standard set; the write-time
                                      // reserved-word blacklist guarantees no
                                      // collision. Refresh re-evaluates (disable
                                      // drops the claim on the next rotation —
                                      // the org_ctx O7 semantics).
                                      self->resolveMappedClaims(
                                        authCode.userId,
                                        authCode.scope,
                                        "id_token",
                                        [self, json, callback, idTokenClaims,
                                         actorId = authCode.userId](
                                          Json::Value mappedClaims) mutable {
                                            for (const auto &k : mappedClaims.getMemberNames())
                                                idTokenClaims[k] = mappedClaims[k];
                                            std::string idToken =
                                              self->jwkManager_->signJwt(idTokenClaims);
                                            if (idToken.empty() &&
                                                self->jwkManager_->isSigningSuspended())
                                            {
                                                Json::Value err;
                                                err["error"] = "server_error";
                                                err["error_description"] =
                                                  "OIDC ID token signing is currently suspended";
                                                callback(err);
                                                return;
                                            }
                                            if (!idToken.empty())
                                            {
                                                json["id_token"] = idToken;
                                            }
                                            self->audit(
                                              ae::kTokenIssued, "success", actorId, "token", ""
                                            );
                                            callback(json);
                                        }
                                      );
                                      return;
                                  }

                                        self->audit(
                                          ae::kTokenIssued, "success", authCode.userId, "token", ""
                                        );
                                        callback(json);
                                    };

                                  if (issueRefreshToken)
                                  {
                                      fulla::oauth2::model::OAuth2RefreshToken refreshToken;
                                      refreshToken.token = hashToken(*self->crypto_, refreshTokenStr);
                                      refreshToken.accessToken = token.token;
                                      refreshToken.clientId = authCode.clientId;
                                      refreshToken.userId = authCode.userId;
                                      refreshToken.scope = authCode.scope;
                                      refreshToken.expiresAt = now + self->refreshTokenTtl_;
                                      refreshToken.familyId = familyId;
                                      refreshToken.orgId = authCode.orgId;
                                      // RFC 8707 (v1.8.0 R2): preserve approved resource set
                                      // unchanged onto the refresh token family.
                                      refreshToken.approvedResources = authCode.approvedResources;

                                      self->tokens_->saveTokenPair(
                                        token, refreshToken, std::move(finishIssuance)
                                      );
                                  }
                                  else
                                  {
                                      self->tokens_->saveAccessTokenChecked(
                                        token, std::move(finishIssuance)
                                      );
                                  }
                        }
                      );
                    }
                  );
                };

                self->clients_->getClient(
                  authCode.clientId,
                  [self,
                   callback,
                   authCode,
                   requestedResourceOpt,
                   proceedWithResolvedAudience = std::move(proceedWithResolvedAudience)](
                    std::optional<fulla::oauth2::model::OAuth2Client> clientOpt
                  ) mutable {
                      std::vector<std::string> clientAllowedResources;
                      std::string offlinePolicy = kOfflineAccessPolicyLegacy;
                      std::vector<std::string> allowedGrantTypes;
                      if (clientOpt)
                      {
                          clientAllowedResources = clientOpt->allowedResources;
                          offlinePolicy = clientOpt->offlineAccessPolicy;
                          allowedGrantTypes = clientOpt->allowedGrantTypes;
                      }
                      auto audRes = resolveIssuedAccessTokenAudience(
                        authCode.clientId,
                        authCode.approvedResources,
                        clientAllowedResources,
                        requestedResourceOpt,
                        self->allowLegacyUnboundResourceRebind_,
                        self->allowInsecureResourceUri_
                      );
                      if (!audRes.ok)
                      {
                          callback(makeError("invalid_target", audRes.error));
                          return;
                      }
                      const bool issueRefresh = shouldIssueRefreshToken(
                        offlinePolicy, authCode.scope, authCode.offlineGranted, allowedGrantTypes
                      );
                      proceedWithResolvedAudience(std::move(audRes.audience), issueRefresh);
                  }
                );
            }
          );
    }
}

void TokenService::refreshAccessToken(
  const std::string &refreshTokenStr,
  const std::string &clientId,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource
)
{
    refreshAccessTokenWithScope(refreshTokenStr, clientId, std::move(callback), resource, {});
}

void TokenService::refreshAccessTokenWithScope(
  const std::string &refreshTokenStr,
  const std::string &clientId,
  std::function<void(const Json::Value &)> &&callback,
  const std::string &resource,
  const RefreshScopeRequest &requestedScope
)
{
    if (!tokens_ || !crypto_)
    {
        callback(makeError("server_error"));
        return;
    }

    using repository::RefreshTokenResult;
    using repository::RefreshTokenStatus;
    auto hashedRt = hashToken(*crypto_, refreshTokenStr);
    if (hashedRt.empty())
    {
        callback(makeError("server_error", "Token hashing failed"));
        return;
    }
    // Bound the captured SDK input before entering the asynchronous chain.
    RefreshScopeRequest boundedScope;
    boundedScope.exceedsSizeLimit =
      requestedScope.exceedsSizeLimit || requestedScope.value.size() > 256;
    if (!boundedScope.exceedsSizeLimit)
        boundedScope.value = requestedScope.value;
    auto self = shared_from_this();
    auto reject = [self, callback](RefreshTokenResult result) {
        if (result.status == RefreshTokenStatus::ClientMismatch)
        {
            callback(makeError("invalid_grant", "Client mismatch"));
            return;
        }
        if (result.status == RefreshTokenStatus::Expired)
        {
            callback(makeError("invalid_grant", "Token expired"));
            return;
        }
        if (result.status == RefreshTokenStatus::StorageError)
        {
            callback(makeError("server_error", "Refresh storage operation failed"));
            return;
        }
        if (
          result.status == RefreshTokenStatus::AlreadyUsed && result.token &&
          !result.token->familyId.empty()
        )
        {
            self->audit(
              ae::kRefreshTokenReuseDetected,
              "failure",
              result.token->userId,
              "token_family",
              result.token->familyId
            );
            self->tokens_->revokeTokenFamilyChecked(result.token->familyId, [callback](bool ok) {
                callback(
                  ok ? makeError("invalid_grant", "Token reuse detected")
                     : makeError("server_error", "Family revocation failed")
                );
            });
            return;
        }
        callback(makeError("invalid_grant", "Invalid or revoked refresh token"));
    };
    tokens_->inspectRefreshToken(
      hashedRt,
      clientId,
      [self, callback, clientId, reject, resource, boundedScope](
        RefreshTokenResult result
      ) mutable {
          if (result.status != RefreshTokenStatus::Ready || !result.token)
          {
              reject(std::move(result));
              return;
          }
          auto storedRt = result.token;
          if (storedRt->clientId != clientId)
          {
              callback(makeError("invalid_grant", "Client mismatch"));
              return;
          }
          auto now = nowSeconds();
          if (now >= storedRt->expiresAt)
          {
              callback(makeError("invalid_grant", "Token expired"));
              return;
          }
          const bool explicitScope = !boundedScope.value.empty();
          std::string effectiveScope = storedRt->scope;
          if (boundedScope.exceedsSizeLimit)
          {
              callback(makeError("invalid_scope", "Requested refresh scope exceeds the limit"));
              return;
          }
          if (explicitScope)
          {
              auto canonical = canonicalizeRefreshScope(boundedScope.value);
              if (!canonical || !isRefreshAccessScopeAllowed(*canonical, storedRt->scope))
              {
                  callback(makeError(
                    "invalid_scope", "Requested scope is not a valid subset of the original grant"
                  ));
                  return;
              }
              effectiveScope = std::move(*canonical);
          }
          const auto expected = *storedRt;
          auto requestedResourceOpt =
            resource.empty() ? std::nullopt : std::optional<std::string>(resource);

          auto continueAfterAudienceCheck =
            [self,
             callback,
             storedRt,
             now,
             expected,
             reject,
             effectiveScope,
             explicitScope](std::string resolvedAudience) mutable {
                // P0-1 (#255): the rotation body below runs with a (possibly
                // normalized) subject. Legacy pre-hard-cut refresh families minted
                // the NUMERIC internal id as the subject; every issuance path now
                // unifies on the UUID public_sub, so a numeric subject is
                // translated once through the injected normalizer
                // (oauth2_subject_mappings -> users.public_sub) and the rotated
                // pair carries the UUID from then on. An unresolvable numeric
                // subject is rejected fail-closed (audited), never guessed.
                const bool numericSubject =
                  !storedRt->userId.empty() &&
                  storedRt->userId.find_first_not_of("0123456789") == std::string::npos;
                auto withSubject = std::make_shared<std::function<void(std::string)>>(
                  [self,
                   callback,
                   storedRt,
                   now,
                   expected,
                   reject,
                   resolvedAudience,
                   effectiveScope,
                   explicitScope](std::string subject) mutable {
                      storedRt->userId = std::move(subject);
                      // v1.4.0 M1 (design §2.1 item 4): refresh preserves the org
                      // binding along the family and re-resolves org_ctx (O7: a
                      // member removed from the org stops getting org_ctx on
                      // refresh-issued id_tokens immediately). Nullopt hop when not
                      // applicable.
                      self->resolveOrgContextForClaims(
                        storedRt->userId,
                        storedRt->orgId,
                        effectiveScope,
                        [self,
                         callback,
                         storedRt,
                         now,
                         expected,
                         reject,
                         resolvedAudience,
                         effectiveScope,
                         explicitScope](std::optional<fulla::common::ports::OrgContextInfo> orgCtx) {
                            auto newTokenStr = generateSecureToken(*self->crypto_);
                            auto newRefreshTokenStr = generateSecureToken(*self->crypto_);
                            // P2-1: refuse issuance on CSPRNG failure ("" results).
                            if (newTokenStr.empty() || newRefreshTokenStr.empty())
                            {
                                callback(makeError("server_error", "Token generation failed"));
                                return;
                            }
                            fulla::oauth2::model::OAuth2AccessToken token;
                            token.token = hashToken(*self->crypto_, newTokenStr);
                            token.clientId = storedRt->clientId;
                            token.userId = storedRt->userId;
                            token.scope = effectiveScope;
                            // P2 #10: record real issue time for introspection iat.
                            token.issuedAt = now;
                            token.expiresAt = now + self->accessTokenTtl_;
                            // F-016: same issuer stamping as the authorization_code path above.
                            token.issuer = self->issuer_;
                            // v1.4.0 M1: the org binding survives rotation.
                            token.orgId = storedRt->orgId;
                            // RFC 8707 (v1.8.0 R2): single-target audience resolved
                            // against approvedResources + live client.allowedResources.
                            token.audience = resolvedAudience;

                            fulla::oauth2::model::OAuth2RefreshToken newRt;
                            newRt.token = hashToken(*self->crypto_, newRefreshTokenStr);
                            newRt.accessToken = token.token;
                            newRt.clientId = storedRt->clientId;
                            newRt.userId = storedRt->userId;
                            newRt.scope = storedRt->scope;
                            newRt.expiresAt = now + self->refreshTokenTtl_;
                            newRt.familyId = storedRt->familyId;
                            newRt.orgId = storedRt->orgId;
                            // RFC 8707 (v1.8.0 R2): preserve approved resource set
                            // unchanged across every refresh rotation.
                            newRt.approvedResources = storedRt->approvedResources;

                      self->tokens_->rotateRefreshToken(
                        expected,
                        token,
                        newRt,
                        [self,
                         callback,
                         reject,
                         newTokenStr,
                         newRefreshTokenStr,
                         storedRt,
                         now,
                         orgCtx,
                         effectiveScope,
                         explicitScope](RefreshTokenResult rotation) {
                            if (rotation.status != RefreshTokenStatus::Rotated)
                            {
                                reject(std::move(rotation));
                                return;
                            }
                            self
                              ->audit(
                                ae::kTokenRefreshed, "success", storedRt->userId, "token", ""
                              );
                            Json::Value json;
                            json["access_token"] = newTokenStr;
                            json["token_type"] = "Bearer";
                            // P1 #6: real configured lifetime, not hardcoded 3600.
                            json["expires_in"] = (Json::Int64)self->accessTokenTtl_;
                            json["refresh_token"] = newRefreshTokenStr;
                            if (explicitScope)
                                json["scope"] = effectiveScope;
                            // F-025 (OIDC Core §12): refresh_token grant with an openid
                            // scope MUST re-issue an id_token when the server supports
                            // OIDC. There is no nonce on refresh (the original request's
                            // nonce is not carried forward per §12), and auth_time/amr
                            // are omitted (the OAuth2RefreshToken DTO does not persist
                            // them; acceptable per §12 -- only sub/aud/iss/iat/exp are
                            // required on refresh-issued id_tokens).
                            if (self->jwkManager_ && self->jwkManager_->isInitialized() &&
                                scopeContains(effectiveScope, "openid"))
                            {
                                Json::Value idTokenClaims;
                                idTokenClaims["iss"] = self->issuer_;
                                idTokenClaims["sub"] = storedRt->userId;
                                idTokenClaims["aud"] = storedRt->clientId;
                                idTokenClaims["iat"] = (Json::Int64)now;
                                idTokenClaims["exp"] = (Json::Int64)(now + self->accessTokenTtl_);
                                // v1.4.0 M1: org_ctx mirrors the code-exchange id_token
                                // (O7 re-resolution; orgCtx present implies the binding).
                                if (orgCtx.has_value() && storedRt->orgId.has_value())
                                {
                                    Json::Value orgCtxClaim;
                                    orgCtxClaim["org_id"] = (Json::Int64)*storedRt->orgId;
                                    orgCtxClaim["org_name"] = orgCtx->orgName;
                                    Json::Value orgRoles(Json::arrayValue);
                                    for (const auto &r : orgCtx->roles)
                                    {
                                        orgRoles.append(r);
                                    }
                                    orgCtxClaim["roles"] = orgRoles;
                                    idTokenClaims["org_ctx"] = orgCtxClaim;
                                }
                                // P1-3 (#280): refresh RE-EVALUATES the mappings —
                                // a mapping disabled since the original grant drops
                                // its claim from this rotation-issued id_token (the
                                // org_ctx O7 semantics), and a newly enabled one
                                // appears.
                                self->resolveMappedClaims(
                                  storedRt->userId,
                                  effectiveScope,
                                  "id_token",
                                  [self, json, callback, idTokenClaims, actorId = storedRt->userId](
                                    Json::Value mappedClaims
                                  ) mutable {
                                      for (const auto &k : mappedClaims.getMemberNames())
                                          idTokenClaims[k] = mappedClaims[k];
                                      std::string idToken =
                                        self->jwkManager_->signJwt(idTokenClaims);
                                      if (idToken.empty() &&
                                          self->jwkManager_->isSigningSuspended())
                                      {
                                          Json::Value err;
                                          err["error"] = "server_error";
                                          err["error_description"] =
                                            "OIDC ID token signing is currently suspended";
                                          callback(err);
                                          return;
                                      }
                                      if (!idToken.empty())
                                          json["id_token"] = idToken;
                                      callback(json);
                                  }
                                );
                                return;
                            }
                            callback(json);
                        }
                      );
                  }
                );  // resolveOrgContextForClaims (v1.4.0 M1 org_ctx hop)
            }
          );
          if (!numericSubject)
          {
              (*withSubject)(storedRt->userId);
              return;
          }
          if (!self->subjectNormalizer_)
          {
              self->audit(
                ae::kRefreshSubjectNormalizationFailed,
                "failure",
                storedRt->userId,
                "token",
                ""
              );
              callback(makeError("invalid_grant", "Legacy subject cannot be normalized"));
              return;
          }
          self->subjectNormalizer_(
            storedRt->userId,
            [self, withSubject, storedRt, callback](
              std::optional<std::string> normalized) mutable {
                if (!normalized || normalized->empty())
                {
                    self->audit(
                      ae::kRefreshSubjectNormalizationFailed,
                      "failure",
                      storedRt->userId,
                      "token",
                      ""
                    );
                    callback(makeError("invalid_grant", "Legacy subject cannot be normalized"));
                    return;
                }
                (*withSubject)(*normalized);
            });
          };  // close continueAfterAudienceCheck

          auto runAudienceCheck =
            [self,
             callback,
             storedRt,
             requestedResourceOpt,
             continueAfterAudienceCheck = std::move(continueAfterAudienceCheck)](
              const std::vector<std::string> &clientAllowedResources
            ) mutable {
                auto audRes = resolveIssuedAccessTokenAudience(
                  storedRt->clientId,
                  storedRt->approvedResources,
                  clientAllowedResources,
                  requestedResourceOpt,
                  self->allowLegacyUnboundResourceRebind_,
                  self->allowInsecureResourceUri_
                );
                if (!audRes.ok)
                {
                    callback(makeError("invalid_target", audRes.error));
                    return;
                }
                continueAfterAudienceCheck(std::move(audRes.audience));
            };

          if (!self->clients_)
          {
              runAudienceCheck({});
              return;
          }
          self->clients_->getClient(
            storedRt->clientId,
            [runAudienceCheck = std::move(runAudienceCheck)](
              std::optional<fulla::oauth2::model::OAuth2Client> clientOpt
            ) mutable {
                if (clientOpt)
                    runAudienceCheck(clientOpt->allowedResources);
                else
                    runAudienceCheck({});
            }
          );
      }
    );
}

void TokenService::validateAccessToken(
  const std::string &token,
  std::function<void(std::shared_ptr<fulla::oauth2::model::OAuth2AccessToken>)> &&callback
)
{
    if (!tokens_ || !crypto_)
    {
        callback(nullptr);
        return;
    }

    auto hashedToken = hashToken(*crypto_, token);
    // P1 #8 (评审问题点 8, intentional): this async callback captures only
    // [callback] and references neither `this` nor any member -- the body uses
    // only the parameter `t` and the free function nowSeconds(). shared_from_this
    // is therefore deliberately NOT captured (it would be dead weight). If a
    // future change adds member access inside this callback, switch to capturing
    // `auto self = shared_from_this()` to keep lifetime safety -- that is the
    // real latent risk here, not a current one.
    tokens_->getAccessToken(
      hashedToken, [callback](std::optional<fulla::oauth2::model::OAuth2AccessToken> t) {
          if (!t || t->revoked)
          {
              callback(nullptr);
              return;
          }

          if (nowSeconds() >= t->expiresAt)
          {
              callback(nullptr);
              return;
          }

          callback(std::make_shared<fulla::oauth2::model::OAuth2AccessToken>(*t));
      }
    );
}

void TokenService::introspectToken(
  const std::string &token,
  std::function<void(std::optional<fulla::oauth2::model::TokenIntrospection>)> &&callback
)
{
    if (!tokens_ || !crypto_)
    {
        callback(std::nullopt);
        return;
    }
    auto hashedToken = hashToken(*crypto_, token);
    tokens_->introspectToken(hashedToken, std::move(callback));
}

void TokenService::revokeAccessToken(
  const std::string &token,
  const std::string &revokedBy,
  std::function<void()> &&callback
)
{
    if (!tokens_ || !crypto_)
    {
        if (callback)
            callback();
        return;
    }
    auto hashedToken = hashToken(*crypto_, token);
    tokens_->revokeAccessToken(hashedToken, revokedBy, [callback = std::move(callback)]() {
        if (callback)
            callback();
    });
}

void TokenService::revokeRefreshToken(
  const std::string &token,
  std::function<void()> &&callback
)
{
    if (!tokens_ || !crypto_)
    {
        if (callback)
            callback();
        return;
    }
    // C3 (RFC 7009 §2.1): hash the raw token before delegating — refresh
    // tokens are stored hashed (same as access tokens), so a revoke that
    // forwards the raw value to the repository is a silent no-op (the store
    // never holds the raw token). This mirrors revokeAccessToken above.
    auto hashedToken = hashToken(*crypto_, token);
    tokens_->revokeRefreshToken(hashedToken, [callback = std::move(callback)]() {
        if (callback)
            callback();
    });
}

bool TokenService::validatePkceCodeVerifier(
  const std::string &codeVerifier,
  const std::string &codeChallenge,
  const std::string &codeChallengeMethod
)
{
    if (!crypto_)
        return false;

    fulla::common::model::PkceChallenge challenge(
      codeChallenge, codeChallengeMethod.empty() ? "plain" : codeChallengeMethod
    );
    return fulla::oauth2::pkce::verifyCodeVerifier(codeVerifier, challenge, *crypto_);
}

}  // namespace fulla::oauth2::protocol
