#include <fulla/oauth2/protocol/TokenExchangeService.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/observability/AuditEvent.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/oauth2/protocol/TokenCrypto.h>

#include <chrono>
#include <memory>
#include <vector>

namespace ae = ::fulla::common::observability::audit_events;

namespace fulla::oauth2::protocol
{

namespace
{

Json::Value makeErrorJson(const std::string &error, const std::string &description)
{
    Json::Value json;
    json["error"] = error;
    json["error_description"] = description;
    return json;
}

int64_t nowEpochSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch()
    )
      .count();
}

void emitStructuredAudit(
  const std::shared_ptr<fulla::common::ports::IAuditSink> &auditSink,
  const std::string &eventType,
  const std::string &status,
  const std::string &actorClientId,
  const std::string &subjectUserId,
  const Json::Value &details
)
{
    if (!auditSink)
        return;
    fulla::common::observability::AuditEvent ev;
    ev.actorType = "client";
    ev.actorId = actorClientId;
    ev.action = eventType;
    ev.targetType = "token_exchange";
    ev.targetId = subjectUserId;
    ev.outcome = status;
    ev.details = details;
    auditSink->record(ev);
}

}  // namespace

TokenExchangeService::TokenExchangeService(
  std::shared_ptr<fulla::oauth2::repository::ITokenRepository> tokens,
  std::shared_ptr<fulla::oauth2::repository::IDelegationPolicyRepository> policies,
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<fulla::common::ports::IAuditSink> auditSink,
  int64_t accessTokenTtlSeconds,
  int64_t exchangeMaxTtlSeconds,
  std::string issuer,
  bool allowInsecureResourceUri,
  bool emitActorClaim
)
    : tokens_(std::move(tokens)),
      policies_(std::move(policies)),
      crypto_(std::move(crypto)),
      auditSink_(std::move(auditSink)),
      accessTokenTtlSeconds_(accessTokenTtlSeconds > 0 ? accessTokenTtlSeconds : 3600),
      exchangeMaxTtlSeconds_(
        exchangeMaxTtlSeconds > 0 ? exchangeMaxTtlSeconds : kDefaultExchangeMaxTtlSeconds
      ),
      issuer_(std::move(issuer)),
      allowInsecureResourceUri_(allowInsecureResourceUri),
      emitActorClaim_(emitActorClaim)
{
}

void TokenExchangeService::emitAudit(
  const std::string &eventType,
  const std::string &status,
  const std::string &actorClientId,
  const std::string &subjectUserId,
  const std::string &details
) const
{
    if (!auditSink_)
        return;
    fulla::common::observability::AuditEvent ev;
    ev.actorType = "client";
    ev.actorId = actorClientId;
    ev.action = eventType;
    ev.targetType = "token_exchange";
    ev.targetId = subjectUserId;
    ev.outcome = status;
    ev.details = Json::Value(Json::objectValue);
    ev.details["message"] = details;
    auditSink_->record(ev);
}

void TokenExchangeService::exchange(const TokenExchangeRequest &request, TokenExchangeCallback &&cb)
{
    auto sharedCb = std::make_shared<TokenExchangeCallback>(std::move(cb));

    if (!tokens_ || !policies_ || !crypto_)
    {
        (*sharedCb)(makeErrorJson("server_error", "Token exchange dependencies unavailable"), 500);
        return;
    }

    // Fail-closed in delegation mode: never mint a lineage-bearing token
    // without an explicit `act` claim (impersonation semantics are forbidden).
    if (!emitActorClaim_)
    {
        emitAudit(
          ae::kTokenExchangeDenied,
          "failure",
          request.actorClient.clientId,
          "",
          "emit_actor_claim disabled in delegation mode"
        );
        (*sharedCb)(
          makeErrorJson("invalid_request", "Delegation mode requires emit_actor_claim=true"), 400
        );
        return;
    }

    // Defense-in-depth client eligibility checks (caller must also authenticate
    // the client and verify grant allowlist before invoking this service).
    if (request.actorClient.clientType != fulla::oauth2::model::ClientType::CONFIDENTIAL)
    {
        emitAudit(
          ae::kTokenExchangeDenied,
          "failure",
          request.actorClient.clientId,
          "",
          "non-confidential client"
        );
        (*sharedCb)(
          makeErrorJson("unauthorized_client", "Token exchange requires a confidential client"), 400
        );
        return;
    }

    if (!clientExplicitlyAllowsTokenExchange(request.actorClient.allowedGrantTypes))
    {
        emitAudit(
          ae::kTokenExchangeDenied,
          "failure",
          request.actorClient.clientId,
          "",
          "client missing explicit token-exchange grant"
        );
        (*sharedCb)(
          makeErrorJson(
            "unauthorized_client",
            "Client is not explicitly authorized for token-exchange grant"
          ),
          400
        );
        return;
    }

    // D1/D2: actor_token / actor_token_type are explicitly rejected.
    if (
      (request.actorToken.has_value() && !request.actorToken->empty()) ||
      (request.actorTokenType.has_value() && !request.actorTokenType->empty())
    )
    {
        (*sharedCb)(
          makeErrorJson("invalid_request", "actor_token is not supported by this server"), 400
        );
        return;
    }

    if (request.subjectToken.empty())
    {
        (*sharedCb)(makeErrorJson("invalid_request", "subject_token is required"), 400);
        return;
    }

    if (request.subjectTokenType != kTokenTypeAccessToken)
    {
        (*sharedCb)(
          makeErrorJson(
            "invalid_request",
            "subject_token_type must be urn:ietf:params:oauth:token-type:access_token"
          ),
          400
        );
        return;
    }

    if (
      request.requestedTokenType.has_value() && !request.requestedTokenType->empty() &&
      *request.requestedTokenType != kTokenTypeAccessToken
    )
    {
        (*sharedCb)(
          makeErrorJson(
            "invalid_request",
            "requested_token_type must be urn:ietf:params:oauth:token-type:access_token"
          ),
          400
        );
        return;
    }

    auto targetRes =
      resolveTargetExchangeResource(request.resource, request.audience, allowInsecureResourceUri_);
    if (!targetRes.ok)
    {
        (*sharedCb)(makeErrorJson(targetRes.errorCode, targetRes.errorDescription), 400);
        return;
    }
    const std::string targetResource = std::move(targetRes.target);

    // Target resource must also be permitted by the actor client's own allowlist (if set).
    if (!isResourceAllowedForClient(
          targetResource, request.actorClient.allowedResources, allowInsecureResourceUri_
        ))
    {
        emitAudit(
          ae::kTokenExchangeDenied,
          "failure",
          request.actorClient.clientId,
          "",
          "target resource not in client allowed_resources"
        );
        (*sharedCb)(
          makeErrorJson(
            "invalid_target", "Requested target resource is not allowed for this client"
          ),
          400
        );
        return;
    }

    const std::string subjectTokenHash = hashToken(*crypto_, request.subjectToken);
    auto self = shared_from_this();

    tokens_->getAccessTokenChecked(
      subjectTokenHash,
      [self, sharedCb, request, targetResource, subjectTokenHash](
        fulla::oauth2::repository::ITokenRepository::AccessTokenLookupResult lookup
      ) {
          using LookupStatus =
            fulla::oauth2::repository::ITokenRepository::AccessTokenLookupStatus;
          if (lookup.status == LookupStatus::StorageError)
          {
              self->emitAudit(
                ae::kTokenExchangeDenied,
                "error",
                request.actorClient.clientId,
                "",
                "subject_token storage lookup failed"
              );
              (*sharedCb)(
                makeErrorJson("server_error", "Failed to validate subject_token"), 500
              );
              return;
          }

          const int64_t now = nowEpochSeconds();
          const auto &subjectAtOpt = lookup.token;
          if (
            lookup.status != LookupStatus::Found || !subjectAtOpt || subjectAtOpt->revoked ||
            subjectAtOpt->expiresAt <= now ||
            (subjectAtOpt->notBefore > 0 && subjectAtOpt->notBefore > now)
          )
          {
              self->emitAudit(
                ae::kTokenExchangeDenied,
                "failure",
                request.actorClient.clientId,
                "",
                "invalid, revoked, or expired subject_token"
              );
              // RFC 8693 §2.2.2: invalid/expired/revoked subject_token MUST return invalid_request.
              (*sharedCb)(
                makeErrorJson("invalid_request", "subject_token is invalid, expired, or revoked"),
                400
              );
              return;
          }

          const auto &subjectAt = *subjectAtOpt;
          // Subject must represent a real user (never allow empty sub or M2M
          // client_credentials tokens to be exchanged in D1/D2).
          if (subjectAt.userId.empty() || subjectAt.userId == subjectAt.clientId)
          {
              self->emitAudit(
                ae::kTokenExchangeDenied,
                "failure",
                request.actorClient.clientId,
                subjectAt.userId,
                "subject_token does not represent an end-user principal"
              );
              (*sharedCb)(
                makeErrorJson("invalid_request", "subject_token must represent an end-user subject"),
                400
              );
              return;
          }

          // Single-hop guard (D2): reject exchanging a token that is already an
          // exchanged delegation token (keyed on unconditional lineage marker
          // exchangedFromTokenHash as well as actorClaim).
          if (
            (subjectAt.exchangedFromTokenHash.has_value() &&
             !subjectAt.exchangedFromTokenHash->empty()) ||
            (subjectAt.actorClaim.has_value() && !subjectAt.actorClaim->empty())
          )
          {
              Json::Value d(Json::objectValue);
              d["actor_client_id"] = request.actorClient.clientId;
              d["subject_user_id"] = subjectAt.userId;
              d["subject_aud"] = subjectAt.audience;
              d["target_aud"] = targetResource;
              if (subjectAt.orgId.has_value())
                  d["org_id"] = static_cast<Json::Int64>(*subjectAt.orgId);
              d["exchanged_from_hash"] = subjectTokenHash;
              d["reason"] = "chained_exchange_rejected";
              emitStructuredAudit(
                self->auditSink_,
                ae::kTokenExchangeDenied,
                "failure",
                request.actorClient.clientId,
                subjectAt.userId,
                d
              );
              (*sharedCb)(
                makeErrorJson(
                  "invalid_request", "Chained token exchange is not supported (single-hop only)"
                ),
                400
              );
              return;
          }

          self->policies_->findEnabledByActor(
            request.actorClient.clientId,
            [self, sharedCb, request, targetResource, subjectTokenHash, subjectAt, now](
              std::optional<std::vector<fulla::oauth2::repository::DelegationPolicy>> policiesOpt
            ) {
                if (!policiesOpt)
                {
                    self->emitAudit(
                      ae::kTokenExchangeDenied,
                      "error",
                      request.actorClient.clientId,
                      subjectAt.userId,
                      "delegation policy lookup failed"
                    );
                    (*sharedCb)(
                      makeErrorJson("server_error", "Failed to load delegation policies"), 500
                    );
                    return;
                }

                // Evaluate explicit enabled policies (fail-closed: no match -> reject).
                std::optional<fulla::oauth2::repository::DelegationPolicy> matchedPolicy;
                std::string matchedScope;
                std::string bestFailureCode = "invalid_request";
                std::string bestFailureDesc =
                  "No enabled delegation policy permits this token exchange";

                for (const auto &pol : *policiesOpt)
                {
                    if (!pol.enabled)
                        continue;

                    // Tenant isolation: if policy is org-bound, subject token must
                    // belong to the exact same organization (never cross-tenant).
                    if (pol.orgId.has_value())
                    {
                        if (!subjectAt.orgId.has_value() || *subjectAt.orgId != *pol.orgId)
                        {
                            bestFailureCode = "invalid_request";
                            bestFailureDesc = "subject_token organization does not match policy";
                            continue;
                        }
                    }

                    // Input subject_token audience check.
                    if (!isSubjectAudienceAllowed(
                          subjectAt.audience,
                          subjectAt.clientId,
                          pol.allowedSubjectAudiences,
                          self->allowInsecureResourceUri_
                        ))
                    {
                        bestFailureCode = "invalid_request";
                        bestFailureDesc = "subject_token audience is not permitted by policy";
                        continue;
                    }

                    // Output target resource check (must be explicitly listed in policy).
                    if (
                      pol.allowedTargetResources.empty() ||
                      !isResourceAllowedForClient(
                        targetResource, pol.allowedTargetResources, self->allowInsecureResourceUri_
                      )
                    )
                    {
                        bestFailureCode = "invalid_target";
                        bestFailureDesc = "Target resource is not permitted by delegation policy";
                        continue;
                    }

                    // 4-way scope intersection (requested ∩ subject ∩ client ∩ policy, no offline_access).
                    auto scopeRes = computeDelegatedScopes(
                      request.scope,
                      subjectAt.scope,
                      request.actorClient.allowedScopes,
                      pol.allowedScopes
                    );
                    if (!scopeRes.ok)
                    {
                        bestFailureCode = "invalid_scope";
                        bestFailureDesc = scopeRes.errorDescription;
                        continue;
                    }

                    matchedPolicy = pol;
                    matchedScope = std::move(scopeRes.scope);
                    break;
                }

                if (!matchedPolicy)
                {
                    self->emitAudit(
                      ae::kTokenExchangeDenied,
                      "failure",
                      request.actorClient.clientId,
                      subjectAt.userId,
                      bestFailureCode + ": " + bestFailureDesc
                    );
                    (*sharedCb)(makeErrorJson(bestFailureCode, bestFailureDesc), 400);
                    return;
                }

                const int64_t ttl = computeExchangedTtl(
                  subjectAt.expiresAt,
                  now,
                  matchedPolicy->maxTtlSeconds,
                  self->exchangeMaxTtlSeconds_,
                  self->accessTokenTtlSeconds_
                );
                if (ttl <= 0)
                {
                    (*sharedCb)(makeErrorJson("invalid_request", "subject_token has expired"), 400);
                    return;
                }

                const std::string rawAccessToken = generateSecureToken(*self->crypto_);
                if (rawAccessToken.empty())
                {
                    (*sharedCb)(
                      makeErrorJson("server_error", "Failed to generate exchanged access token"),
                      500
                    );
                    return;
                }

                fulla::oauth2::model::OAuth2AccessToken newAt;
                newAt.token = hashToken(*self->crypto_, rawAccessToken);
                newAt.clientId = request.actorClient.clientId;
                // Subject is strictly preserved (never replaced by actorClientId).
                newAt.userId = subjectAt.userId;
                newAt.scope = matchedScope;
                newAt.issuedAt = now;
                newAt.notBefore = now;
                newAt.expiresAt = now + ttl;
                newAt.revoked = false;
                newAt.issuer = self->issuer_;
                newAt.audience = targetResource;
                // Tenant boundary strictly preserved.
                newAt.orgId = subjectAt.orgId;
                newAt.exchangedFromTokenHash = subjectTokenHash;
                if (self->emitActorClaim_)
                {
                    newAt.actorClaim = buildSingleHopActorClaimJson(request.actorClient.clientId);
                }

                self->tokens_->saveAccessTokenChecked(
                  newAt,
                  [self,
                   sharedCb,
                   rawAccessToken,
                   ttl,
                   matchedScope,
                   actorClientId = request.actorClient.clientId,
                   subjectUserId = subjectAt.userId,
                   subjectAud = subjectAt.audience,
                   subjectOrgId = subjectAt.orgId,
                   actorClaimEmitted = newAt.actorClaim.has_value(),
                   targetResource,
                   subjectTokenHash](bool ok) {
                      if (!ok)
                      {
                          Json::Value d(Json::objectValue);
                          d["actor_client_id"] = actorClientId;
                          d["subject_user_id"] = subjectUserId;
                          d["subject_aud"] = subjectAud;
                          d["target_aud"] = targetResource;
                          d["effective_scope"] = matchedScope;
                          if (subjectOrgId.has_value())
                              d["org_id"] = static_cast<Json::Int64>(*subjectOrgId);
                          d["exchanged_from_hash"] = subjectTokenHash;
                          d["reason"] = "persist_failed";
                          emitStructuredAudit(
                            self->auditSink_,
                            ae::kTokenExchangeDenied,
                            "error",
                            actorClientId,
                            subjectUserId,
                            d
                          );
                          (*sharedCb)(
                            makeErrorJson(
                              "server_error", "Failed to persist exchanged access token"
                            ),
                            500
                          );
                          return;
                      }

                      Json::Value d(Json::objectValue);
                      d["actor_client_id"] = actorClientId;
                      d["subject_user_id"] = subjectUserId;
                      d["subject_aud"] = subjectAud;
                      d["target_aud"] = targetResource;
                      d["effective_scope"] = matchedScope;
                      if (subjectOrgId.has_value())
                          d["org_id"] = static_cast<Json::Int64>(*subjectOrgId);
                      d["exchanged_from_hash"] = subjectTokenHash;
                      d["actor_claim_emitted"] = actorClaimEmitted;
                      emitStructuredAudit(
                        self->auditSink_,
                        ae::kTokenExchanged,
                        "success",
                        actorClientId,
                        subjectUserId,
                        d
                      );

                      Json::Value resp;
                      resp["access_token"] = rawAccessToken;
                      resp["issued_token_type"] = kTokenTypeAccessToken;
                      resp["token_type"] = "Bearer";
                      resp["expires_in"] = static_cast<Json::Int64>(ttl);
                      resp["scope"] = matchedScope;
                      (*sharedCb)(resp, 200);
                  }
                );
            }
          );
      }
    );
}

}  // namespace fulla::oauth2::protocol
