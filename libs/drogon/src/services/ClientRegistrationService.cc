#include <fulla/drogon/services/ClientRegistrationService.h>
#include <fulla/common/observability/AuditActions.h>

#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/storage/postgres/models/Oauth2Clients.h>
#include <fulla/storage/postgres/models/Oauth2ClientScopes.h>
#include <fulla/storage/postgres/models/Oauth2Scopes.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/oauth2/protocol/ClientPolicy.h>
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>

#include <drogon/drogon.h>

#include <atomic>
#include <chrono>
#include <set>
#include <sstream>
#include <vector>

namespace fulla::drogon::services
{

namespace
{
void respondError(
  const ::drogon::HttpRequestPtr &req,
  const ClientRegistrationService::ResponseCallback &cb,
  std::string code,
  std::string detailForLog = ""
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb](const ::drogon::HttpResponsePtr &r) { (*cb)(r); },
      std::move(code),
      std::move(detailForLog)
    );
}
}  // namespace

using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;

void ClientRegistrationService::registerClient(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback sharedCb
)
{
    // Parse request body
    auto jsonBody = req->getJsonObject();
    if (!jsonBody)
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_INVALID_INPUT",
          "registerClient: request body must be valid JSON"
        );
        return;
    }

    std::string clientName = (*jsonBody).get("client_name", "").asString();
    std::string clientType = (*jsonBody).get("client_type", "CONFIDENTIAL").asString();
    std::string tokenEndpointAuthMethod =
      (*jsonBody).get("token_endpoint_auth_method", "").asString();
    // F-017 (RFC 7591 §2 / RFC 6749 §3.2.1): apply per-type defaults when the
    // client omits the field. PUBLIC clients can only use "none" (they have no
    // secret); CONFIDENTIAL default to "client_secret_basic". An explicit
    // value from the client is validated against the allowlist below.
    if (tokenEndpointAuthMethod.empty())
    {
        tokenEndpointAuthMethod =
          (clientType == "PUBLIC") ? "none" : "client_secret_basic";
    }
    // Validate the (possibly client-supplied) method against the OIDC set we
    // enforce at the token endpoint.
    if (
      tokenEndpointAuthMethod != "none" &&
      tokenEndpointAuthMethod != "client_secret_basic" &&
      tokenEndpointAuthMethod != "client_secret_post" &&
      tokenEndpointAuthMethod != "private_key_jwt"
    )
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_FORMAT_ERROR",
          "registerClient: token_endpoint_auth_method must be one of: none, "
          "client_secret_basic, client_secret_post, private_key_jwt"
        );
        return;
    }
    // PUBLIC clients cannot declare a secret-bearing method (they have none).
    // #577 review P1: the invariant lives in the domain layer
    // (ClientPolicy.h) shared with the admin create path.
    if (
      clientType == "PUBLIC" &&
      !fulla::oauth2::protocol::publicClientMayUseAuthMethod(tokenEndpointAuthMethod)
    )
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_FORMAT_ERROR",
          "registerClient: PUBLIC clients must use token_endpoint_auth_method='none'"
        );
        return;
    }

    // N2 (P1) fix: validate optional jwks (mandatory for private_key_jwt) and
    // require_pushed_authorization_requests (RFC 9126).
    std::string jwksJson;
    Json::Value jwksValue;
    bool hasJwks = false;
    if ((*jsonBody).isMember("jwks") && !(*jsonBody)["jwks"].isNull())
    {
        const Json::Value &jwksNode = (*jsonBody)["jwks"];
        if (!jwksNode.isObject() || !jwksNode.isMember("keys") || !jwksNode["keys"].isArray() ||
            jwksNode["keys"].empty())
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: jwks must be an object containing a non-empty 'keys' array"
            );
            return;
        }
        for (const auto &k : jwksNode["keys"])
        {
            if (!k.isObject() || !k.isMember("kty") || !k["kty"].isString())
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_FORMAT_ERROR",
                  "registerClient: each JWK in jwks.keys must be an object with a string 'kty'"
                );
                return;
            }
        }
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        jwksJson = Json::writeString(writer, jwksNode);
        jwksValue = jwksNode;
        hasJwks = true;
    }
    if (tokenEndpointAuthMethod == "private_key_jwt" && !hasJwks)
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "registerClient: jwks is required when token_endpoint_auth_method='private_key_jwt'"
        );
        return;
    }

    bool requirePar = false;
    if ((*jsonBody).isMember("require_pushed_authorization_requests") &&
        !(*jsonBody)["require_pushed_authorization_requests"].isNull())
    {
        if (!(*jsonBody)["require_pushed_authorization_requests"].isBool())
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: require_pushed_authorization_requests must be a boolean"
            );
            return;
        }
        requirePar = (*jsonBody)["require_pushed_authorization_requests"].asBool();
    }

    // RFC 8707 (v1.8.0 R2c): validate optional allowed_resources array.
    std::vector<std::string> allowedResources;
    Json::Value allowedResourcesArray(Json::arrayValue);
    if ((*jsonBody).isMember("allowed_resources") && !(*jsonBody)["allowed_resources"].isNull())
    {
        const Json::Value &resNode = (*jsonBody)["allowed_resources"];
        if (!resNode.isArray())
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: allowed_resources must be an array of absolute URIs"
            );
            return;
        }
        std::vector<std::string> rawRes;
        rawRes.reserve(resNode.size());
        for (Json::ArrayIndex i = 0; i < resNode.size(); ++i)
        {
            if (!resNode[i].isString())
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_FORMAT_ERROR",
                  "registerClient: allowed_resources entries must be strings"
                );
                return;
            }
            rawRes.push_back(resNode[i].asString());
        }
        bool allowInsecure = false;
        const auto &cfg = ::drogon::app().getCustomConfig();
        if (
          cfg.isMember("auth") &&
          cfg["auth"].isMember("allow_insecure_resource_uri") &&
          cfg["auth"]["allow_insecure_resource_uri"].isBool()
        )
            allowInsecure = cfg["auth"]["allow_insecure_resource_uri"].asBool();
        auto canon =
          fulla::oauth2::protocol::canonicalizeResourceIndicators(rawRes, allowInsecure);
        if (!canon.ok)
        {
            respondError(
              req, sharedCb, "VALIDATION_FORMAT_ERROR", "registerClient: " + canon.error
            );
            return;
        }
        allowedResources = std::move(canon.resources);
        for (const auto &r : allowedResources)
            allowedResourcesArray.append(r);
    }

    // OIDC Core §11 (v1.8.0 R3): validate optional offline_access_policy.
    std::string offlineAccessPolicy = fulla::oauth2::protocol::kOfflineAccessPolicyLegacy;
    if (
      (*jsonBody).isMember("offline_access_policy") &&
      !(*jsonBody)["offline_access_policy"].isNull()
    )
    {
        if (!(*jsonBody)["offline_access_policy"].isString())
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: offline_access_policy must be 'legacy' or 'strict'"
            );
            return;
        }
        offlineAccessPolicy = (*jsonBody)["offline_access_policy"].asString();
        if (!fulla::oauth2::protocol::isValidOfflineAccessPolicy(offlineAccessPolicy))
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: offline_access_policy must be 'legacy' or 'strict'"
            );
            return;
        }
    }

    if (clientName.empty())
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "registerClient: client_name is required"
        );
        return;
    }

    if (clientType != "CONFIDENTIAL" && clientType != "PUBLIC")
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_FORMAT_ERROR",
          "registerClient: client_type must be CONFIDENTIAL or PUBLIC"
        );
        return;
    }

    std::string redirectUris;
    Json::Value redirectUrisArray(Json::arrayValue);
    if (jsonBody->isMember("redirect_uris") && (*jsonBody)["redirect_uris"].isArray())
    {
        const auto &uris = (*jsonBody)["redirect_uris"];
        for (Json::ArrayIndex i = 0; i < uris.size(); ++i)
        {
            if (i > 0)
                redirectUris += ",";
            redirectUris += uris[i].asString();
            redirectUrisArray.append(uris[i].asString());
        }
    }

    if (redirectUris.empty() && clientType == "CONFIDENTIAL")
    {
        respondError(
          req,
          sharedCb,
          "VALIDATION_MISSING_REQUIRED_FIELD",
          "registerClient: redirect_uris is required for confidential clients"
        );
        return;
    }

    // F-014: enforce the redirect_uri scheme policy (https required,
    // loopback IP-literal exemption, auth.allow_http_redirect_uri override)
    // at registration time, per RFC 8252 §7.3 / RFC 9700 §2.1.
    for (Json::ArrayIndex i = 0; i < redirectUrisArray.size(); ++i)
    {
        std::string uri = redirectUrisArray[i].asString();
        auto uriError = ::fulla::drogon::validation::RuleSet::validateRedirectUri(uri);
        if (uriError)
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_FORMAT_ERROR",
              "registerClient: invalid redirect_uri '" + uri + "': " + *uriError
            );
            return;
        }
    }

    std::string allowedGrantTypes;
    Json::Value grantTypesArray(Json::arrayValue);
    if (jsonBody->isMember("grant_types") && (*jsonBody)["grant_types"].isArray())
    {
        const auto &grants = (*jsonBody)["grant_types"];
        for (Json::ArrayIndex i = 0; i < grants.size(); ++i)
        {
            std::string grantType = grants[i].asString();
            if (!fulla::oauth2::protocol::isDcrAllowedGrantType(grantType))
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_FORMAT_ERROR",
                  "registerClient: unsupported or disallowed DCR grant_type: " + grantType +
                    ". Allowed: authorization_code, refresh_token, client_credentials, "
                    "urn:ietf:params:oauth:grant-type:device_code"
                );
                return;
            }
            if (i > 0)
                allowedGrantTypes += ",";
            allowedGrantTypes += grantType;
            grantTypesArray.append(grantType);
        }
    }
    else
    {
        allowedGrantTypes = "authorization_code";
        grantTypesArray.append("authorization_code");
    }

    // P0-7b (#261): optional dedicated post-logout registrations (same
    // scheme policy as redirect_uris; comma-joined column).
    std::string postLogoutUris;
    Json::Value postLogoutUrisArray(Json::arrayValue);
    if (jsonBody->isMember("post_logout_redirect_uris") &&
        (*jsonBody)["post_logout_redirect_uris"].isArray())
    {
        const auto &uris = (*jsonBody)["post_logout_redirect_uris"];
        for (Json::ArrayIndex i = 0; i < uris.size(); ++i)
        {
            std::string uri = uris[i].asString();
            auto uriError = ::fulla::drogon::validation::RuleSet::validateRedirectUri(uri);
            if (uriError)
            {
                respondError(
                  req,
                  sharedCb,
                  "VALIDATION_FORMAT_ERROR",
                  "registerClient: invalid post_logout_redirect_uri '" + uri + "': " + *uriError
                );
                return;
            }
            if (i > 0)
                postLogoutUris += ",";
            postLogoutUris += uri;
            postLogoutUrisArray.append(uri);
        }
    }

    // #327 (RFC 7591 §2): parse optional space-delimited `scope` metadata.
    // - Omitted or null -> seed the minimal OIDC default ("openid").
    // - Explicit empty/whitespace-only string -> reject (400), never silently
    //   upgrade an explicit empty string to "openid".
    // - Explicit non-empty string -> validate against oauth2_scopes
    //   (self_service = true AND requires_admin_role = false).
    std::vector<std::string> requestedScopes;
    bool explicitScopesRequested = false;
    if (jsonBody->isMember("scope") && !(*jsonBody)["scope"].isNull())
    {
        if (!(*jsonBody)["scope"].isString())
        {
            respondError(
              req, sharedCb, "VALIDATION_FORMAT_ERROR", "registerClient: scope must be a string"
            );
            return;
        }
        std::istringstream iss((*jsonBody)["scope"].asString());
        std::string tok;
        std::set<std::string> seen;
        while (iss >> tok)
        {
            if (seen.insert(tok).second)
            {
                requestedScopes.push_back(tok);
            }
        }
        if (requestedScopes.empty())
        {
            respondError(
              req,
              sharedCb,
              "VALIDATION_INVALID_INPUT",
              "registerClient: scope must not be empty when provided"
            );
            return;
        }
        explicitScopesRequested = true;
    }
    if (!explicitScopesRequested)
    {
        requestedScopes.push_back("openid");
    }

    std::string clientId = ::drogon::utils::getUuid();
    // #577 review P1: the secret-minting rule is the domain invariant
    // (ClientPolicy.h) shared with the admin create path — "private_key_jwt"
    // authenticates with a client_assertion, so it consumes no secret.
    const bool issueSecret =
      fulla::oauth2::protocol::clientAuthMethodConsumesSecret(tokenEndpointAuthMethod);
    std::string clientSecret;
    std::string salt;
    std::string secretHash;
    if (issueSecret)
    {
        clientSecret = ::fulla::drogon::utils::generateSecureToken();
        // F-002: salt FIRST, then salted hash. The validation paths
        // (Postgres/RedisClientRepository::validateClient) compute
        // sha256(secret + salt), so storing an unsalted hash made every
        // registered client permanently unable to authenticate.
        salt = ::drogon::utils::getUuid().substr(0, 36);
        secretHash = ::fulla::drogon::utils::hashClientSecretWithSalt(clientSecret, salt);
    }

    auto now = std::chrono::system_clock::now();
    auto issuedAt =
      std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();

    try
    {
        auto db = ::drogon::app().getDbClient();

        Oauth2Clients client;
        client.setClientId(clientId);
        client.setClientType(clientType);
        client.setClientSecret(secretHash);
        client.setSalt(salt);
        client.setName(clientName);
        client.setRedirectUris(redirectUris);
        client.setAllowedGrantTypes(allowedGrantTypes);
        // F-017: persist the declared token-endpoint auth method so the
        // token/introspect/revoke endpoints can enforce it.
        client.setTokenEndpointAuthMethod(tokenEndpointAuthMethod);
        // P0-7b (#261)
        client.setPostLogoutRedirectUris(postLogoutUris);
        // N2 (P1) fix: persist jwks and require_pushed_authorization_requests.
        if (hasJwks)
        {
            client.setJwks(jwksJson);
        }
        client.setRequirePushedAuthorizationRequests(requirePar);
        client.setAllowedResources(
          fulla::oauth2::protocol::serializeResourceListJson(allowedResources)
        );
        client.setOfflineAccessPolicy(offlineAccessPolicy);

        auto persistClientAndScopes =
          [db,
           client,
           sharedCb,
           clientId,
           clientSecret,
           issueSecret,
           clientName,
           redirectUrisArray,
           grantTypesArray,
           postLogoutUrisArray,
           allowedResourcesArray,
           offlineAccessPolicy,
           issuedAt,
           tokenEndpointAuthMethod,
           hasJwks,
           jwksValue,
           requirePar,
           req](std::vector<std::string> grantedScopes) {
              std::string grantedScopeStr;
              for (size_t i = 0; i < grantedScopes.size(); ++i)
              {
                  if (i > 0)
                      grantedScopeStr += " ";
                  grantedScopeStr += grantedScopes[i];
              }

              auto emitCreated =
                [sharedCb,
                 clientId,
                 clientSecret,
                 issueSecret,
                 clientName,
                 redirectUrisArray,
                 grantTypesArray,
                 postLogoutUrisArray,
                 allowedResourcesArray,
                 offlineAccessPolicy,
                 issuedAt,
                 tokenEndpointAuthMethod,
                 hasJwks,
                 jwksValue,
                 requirePar,
                 grantedScopeStr,
                 req]() {
                    Json::Value json;
                    json["client_id"] = clientId;
                    if (issueSecret)
                    {
                        json["client_secret"] = clientSecret;
                        json["client_secret_expires_at"] = 0;
                    }
                    json["client_name"] = clientName;
                    json["redirect_uris"] = redirectUrisArray;
                    json["grant_types"] = grantTypesArray;
                    json["token_endpoint_auth_method"] = tokenEndpointAuthMethod;
                    json["post_logout_redirect_uris"] = postLogoutUrisArray;
                    json["require_pushed_authorization_requests"] = requirePar;
                    json["allowed_resources"] = allowedResourcesArray;
                    json["offline_access_policy"] = offlineAccessPolicy;
                    if (!grantedScopeStr.empty())
                    {
                        json["scope"] = grantedScopeStr;
                    }
                    if (hasJwks)
                    {
                        json["jwks"] = jwksValue;
                    }
                    json["client_id_issued_at"] = static_cast<Json::Int64>(issuedAt);

                    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(::drogon::k201Created);

                    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                      ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                      ::fulla::common::observability::audit_events::kClientRegistered,
                      "success",
                      req,
                      "",
                      "client",
                      clientId
                    );

                    (*sharedCb)(resp);
                };

              try
              {
                  db->newTransactionAsync(
                    [req,
                     sharedCb,
                     client,
                     clientId,
                     grantedScopes = std::move(grantedScopes),
                     emitCreated = std::move(emitCreated)](
                      const std::shared_ptr<Transaction> &transaction
                    ) mutable {
                        if (!transaction)
                        {
                            respondError(
                              req,
                              sharedCb,
                              "DB_QUERY_ERROR",
                              "registerClient: failed to start transaction"
                            );
                            return;
                        }

                        auto responded = std::make_shared<std::atomic<bool>>(false);
                        auto failTx = [req, sharedCb, responded, transaction](
                                        const std::string &errMsg
                                      ) {
                            if (!responded->exchange(true))
                            {
                                transaction->rollback();
                                ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                  ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                  ::fulla::common::observability::audit_events::kClientRegistered,
                                  "failure",
                                  req,
                                  "",
                                  "client",
                                  "",
                                  Json::Value(errMsg)
                                );
                                respondError(
                                  req,
                                  sharedCb,
                                  "DB_QUERY_ERROR",
                                  "registerClient: " + errMsg
                                );
                            }
                        };

                        transaction->setCommitCallback(
                          [responded, emitCreated = std::move(emitCreated), req, sharedCb](
                            bool committed
                          ) {
                              if (responded->exchange(true))
                              {
                                  return;
                              }
                              if (!committed)
                              {
                                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                                    ::drogon::app().getPlugin<::OAuth2Plugin>()->getAuditSink(),
                                    ::fulla::common::observability::audit_events::kClientRegistered,
                                    "failure",
                                    req,
                                    "",
                                    "client",
                                    "",
                                    Json::Value("transaction commit failed")
                                  );
                                  respondError(
                                    req,
                                    sharedCb,
                                    "DB_QUERY_ERROR",
                                    "registerClient: transaction commit failed"
                                  );
                                  return;
                              }
                              emitCreated();
                          }
                        );

                        try
                        {
                            Mapper<Oauth2Clients> mapper(transaction);
                            mapper.insert(
                              client,
                              [transaction,
                               clientId,
                               grantedScopes = std::move(grantedScopes),
                               failTx](const Oauth2Clients &) {
                                  for (const auto &scopeName : grantedScopes)
                                  {
                                      try
                                      {
                                          Oauth2ClientScopes cs;
                                          cs.setClientId(clientId);
                                          cs.setScopeName(scopeName);
                                          Mapper<Oauth2ClientScopes> csMapper(transaction);
                                          csMapper.insert(
                                            cs,
                                            [](const Oauth2ClientScopes &) {},
                                            [failTx](const DrogonDbException &e) {
                                                failTx(
                                                  std::string("failed to grant scope: ") +
                                                  e.base().what()
                                                );
                                            }
                                          );
                                      }
                                      catch (const std::exception &e)
                                      {
                                          failTx(e.what());
                                          return;
                                      }
                                      catch (...)
                                      {
                                          failTx("failed to grant scope");
                                          return;
                                      }
                                  }
                              },
                              [failTx](const DrogonDbException &e) {
                                  failTx(
                                    std::string("failed to register client: ") + e.base().what()
                                  );
                              }
                            );
                        }
                        catch (const std::exception &e)
                        {
                            failTx(e.what());
                        }
                        catch (...)
                        {
                            failTx("database error");
                        }
                    }
                  );
              }
              catch (const std::exception &e)
              {
                  respondError(req, sharedCb, "DB_QUERY_ERROR", e.what());
              }
              catch (...)
              {
                  respondError(
                    req, sharedCb, "DB_QUERY_ERROR", "registerClient: failed to start transaction"
                  );
              }
          };

        // Validate requested scopes against oauth2_scopes catalog before inserting.
        try
        {
            Mapper<Oauth2Scopes> scopeMapper(db);
            scopeMapper.findBy(
              Criteria(Oauth2Scopes::Cols::_name, CompareOperator::In, requestedScopes),
              [requestedScopes,
               explicitScopesRequested,
               persistClientAndScopes = std::move(persistClientAndScopes),
               sharedCb,
               req](const std::vector<Oauth2Scopes> &foundScopes) {
                  std::set<std::string> allowed;
                  for (const auto &s : foundScopes)
                  {
                      if (s.getValueOfSelfService() && !s.getValueOfRequiresAdminRole())
                      {
                          allowed.insert(s.getValueOfName());
                      }
                  }
                  if (explicitScopesRequested)
                  {
                      for (const auto &rs : requestedScopes)
                      {
                          if (allowed.find(rs) == allowed.end())
                          {
                              respondError(
                                req,
                                sharedCb,
                                "VALIDATION_INVALID_INPUT",
                                "registerClient: scope '" + rs +
                                  "' is unknown or not allowed for dynamic client registration"
                              );
                              return;
                          }
                      }
                      persistClientAndScopes(requestedScopes);
                  }
                  else
                  {
                      std::vector<std::string> defaults;
                      for (const auto &rs : requestedScopes)
                      {
                          if (allowed.find(rs) != allowed.end())
                          {
                              defaults.push_back(rs);
                          }
                      }
                      persistClientAndScopes(std::move(defaults));
                  }
              },
              [sharedCb, req](const DrogonDbException &e) {
                  respondError(
                    req,
                    sharedCb,
                    "DB_QUERY_ERROR",
                    std::string("registerClient: failed to validate scopes: ") + e.base().what()
                  );
              }
            );
        }
        catch (const std::exception &e)
        {
            respondError(req, sharedCb, "DB_QUERY_ERROR", e.what());
        }
        catch (...)
        {
            respondError(req, sharedCb, "DB_QUERY_ERROR", "registerClient: scope validation error");
        }
    }
    catch (...)
    {
        respondError(
          req, sharedCb, "DB_CONNECTION_ERROR", "registerClient: database connection error"
        );
    }
}

}  // namespace fulla::drogon::services
