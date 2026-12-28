#include <fulla/drogon/admin/ClientManagementService.h>

#include <fulla/storage/postgres/models/Oauth2Clients.h>
#include <fulla/storage/postgres/models/Oauth2ClientScopes.h>
#include <fulla/storage/postgres/models/Oauth2ClientOwners.h>
#include <fulla/storage/postgres/models/Oauth2AccessTokens.h>
#include <fulla/storage/postgres/models/Oauth2RefreshTokens.h>
#include <fulla/storage/postgres/models/Oauth2Codes.h>
#include <fulla/storage/postgres/models/Oauth2DeviceCodes.h>
#include <fulla/storage/postgres/models/Organizations.h>
#include <fulla/storage/postgres/models/Users.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/utils/BrandValidator.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/oauth2/protocol/ClientPolicy.h>
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>

#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>

// Wave-2 P0: revoke the Redis-cached client row on every successful write
// (validateClient trusts the cached secret/scope data — see header for the
// TTL-bounded best-effort semantics).
#include <fulla/drogon/utils/ClientCacheInvalidator.h>

#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>

namespace fulla::drogon::admin
{

namespace
{
// Emit an Application error via the unified ErrorResponder entry point so the
// body is always an Error Envelope (Requirement 7.1 / 7.3 / 7.5). Verbatim
// from the pre-29b ClientAdminController's anonymous-namespace helper --
// behavior unchanged.
void respondError(
  const ::drogon::HttpRequestPtr &req,
  const ClientManagementService::ResponseCallback &cb,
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

// Lazily resolve the DbClient the way the controllers used to (global lookup).
// Kept identical so connection-error behavior is unchanged.
::drogon::orm::DbClientPtr getDbOrRespond(
  const ::drogon::HttpRequestPtr &req,
  const ClientManagementService::ResponseCallback &cb
)
{
    try
    {
        return ::drogon::app().getDbClient();
    }
    catch (...)
    {
        respondError(req, cb, "DB_CONNECTION_ERROR", "Database unavailable");
        return nullptr;
    }
}

// F-014: enforce the redirect_uri scheme policy (https required, loopback
// IP-literal exemption, auth.allow_http_redirect_uri override) on the
// comma-separated redirect_uris column value.
std::optional<std::string> validateRedirectUriList(const std::string &list)
{
    std::stringstream ss(list);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        if (item.empty())
            continue;
        auto err = ::fulla::drogon::validation::RuleSet::validateRedirectUri(item);
        if (err)
            return "invalid redirect_uri '" + item + "': " + *err;
    }
    return std::nullopt;
}

bool allowInsecureResourceUriFromConfig()
{
    const auto &cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("auth") &&
      cfg["auth"].isMember("allow_insecure_resource_uri") &&
      cfg["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return cfg["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

bool parseAndValidateAllowedResources(
  const Json::Value &node,
  std::vector<std::string> &out,
  std::string &errorOut
)
{
    if (!node.isArray())
    {
        errorOut = "allowed_resources must be an array of absolute URIs";
        return false;
    }
    std::vector<std::string> raw;
    raw.reserve(node.size());
    for (Json::ArrayIndex i = 0; i < node.size(); ++i)
    {
        if (!node[i].isString())
        {
            errorOut = "allowed_resources entries must be strings";
            return false;
        }
        raw.push_back(node[i].asString());
    }
    auto canon = fulla::oauth2::protocol::canonicalizeResourceIndicators(
      raw, allowInsecureResourceUriFromConfig()
    );
    if (!canon.ok)
    {
        errorOut = canon.error;
        return false;
    }
    out = std::move(canon.resources);
    return true;
}

Json::Value allowedResourcesJsonArray(const std::shared_ptr<std::string> &colPtr)
{
    Json::Value arr(Json::arrayValue);
    if (colPtr && !colPtr->empty())
    {
        if (auto parsed = fulla::oauth2::protocol::parseResourceListJson(*colPtr))
        {
            for (const auto &r : *parsed)
                arr.append(r);
        }
    }
    return arr;
}
}  // namespace

// Bring the ORM + model names into scope for the out-of-class method
// definitions below (mirrors PostgresClientRepository.cc's same pattern). These
// must live INSIDE the fulla::drogon::admin namespace so the method bodies
// (which are in this namespace) can see them. NOTE: `drogon::` and
// `drogon_model::` MUST be globally qualified (::) here -- inside
// fulla::drogon::admin, a bare `drogon::` resolves to fulla::drogon
// first (the namespace-visibility trap documented in design.md §5.5 / Task 20).
using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;

void ClientManagementService::listClients(const ::drogon::HttpRequestPtr &req, ResponseCallback cb)
{
    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    int page = 1;
    int perPage = 50;
    try
    {
        if (!req->getParameter("page").empty())
            page = std::stoi(req->getParameter("page"));
    }
    catch (...)
    {
    }
    try
    {
        if (!req->getParameter("per_page").empty())
            perPage = std::stoi(req->getParameter("per_page"));
    }
    catch (...)
    {
    }
    if (perPage > 100)
        perPage = 100;
    if (perPage < 1)
        perPage = 50;
    if (page < 1)
        page = 1;

    // Review M10: soft-deleted self-registered apps are gone from every
    // flow — the admin listing hides them too (delete is the terminal state).
    const Criteria activeFilter(
      ::drogon_model::fulla_db::Oauth2Clients::Cols::_deleted_at,
      ::drogon::orm::CompareOperator::IsNull
    );

    // #541 (B10): count-then-page two-step (same pattern as AuditService and
    // UserAdminService) so client listing scales cleanly and owners fan-out is
    // bounded to the current page's client_ids.
    try
    {
        Mapper<Oauth2Clients> countMapper(db);
        countMapper.count(
          activeFilter,
          [req, cb, db, page, perPage, activeFilter](const size_t total) {
              try
              {
                  Mapper<Oauth2Clients> dataMapper(db);
                  dataMapper.paginate(page, perPage)
                    .orderBy(Oauth2Clients::Cols::_client_id, SortOrder::ASC)
                    .findBy(
                      activeFilter,
                      [req, cb, db, page, perPage, total](const std::vector<Oauth2Clients> &rows) {
                          auto emitListing = [cb, rows, page, perPage, total](
                            const std::map<std::string, ::drogon_model::fulla_db::Oauth2ClientOwners>
                              &ownerByClient,
                            const std::map<int32_t, std::string> &creatorNames,
                            const std::map<int32_t, std::string> &orgNames) {
                              Json::Value json;
                              json["status"] = "success";
                              json["page"] = page;
                              json["per_page"] = perPage;
                              Json::Value clients(Json::arrayValue);
                              for (const auto &row : rows)
                              {
                                  Json::Value client;
                                  client["client_id"] = row.getValueOfClientId();
                                  client["client_type"] = row.getValueOfClientType();
                                  client["name"] = row.getValueOfName();
                                  client["redirect_uris"] = row.getValueOfRedirectUris();
                                  client["allowed_grant_types"] = row.getValueOfAllowedGrantTypes();
                                  // F-017: surface the declared token-endpoint auth method.
                                  client["token_endpoint_auth_method"] =
                                    row.getValueOfTokenEndpointAuthMethod();
                                  // B1: surface the backchannel-logout URI.
                                  client["backchannel_logout_uri"] =
                                    row.getValueOfBackchannelLogoutUri();
                                  // RFC 8707 (v1.8.0 R2c): allowed target resource indicators.
                                  client["allowed_resources"] =
                                    allowedResourcesJsonArray(row.getAllowedResources());
                                  // OIDC Core §11 (v1.8.0 R3): offline_access issuance policy.
                                  client["offline_access_policy"] =
                                    row.getValueOfOfflineAccessPolicy().empty()
                                      ? "legacy"
                                      : row.getValueOfOfflineAccessPolicy();
                                  auto it = ownerByClient.find(row.getValueOfClientId());
                                  client["self_registered"] = (it != ownerByClient.end());
                                  if (it != ownerByClient.end())
                                  {
                                      Json::Value owner;
                                      owner["creator_user_id"] =
                                        it->second.getValueOfCreatorUserId();
                                      auto nameIt =
                                        creatorNames.find(it->second.getValueOfCreatorUserId());
                                      owner["creator_name"] =
                                        nameIt != creatorNames.end() ? nameIt->second : "";
                                      if (it->second.getOrgId() != nullptr)
                                      {
                                          owner["org_id"] = *it->second.getOrgId();
                                          auto orgIt = orgNames.find(*it->second.getOrgId());
                                          owner["org_name"] =
                                            orgIt != orgNames.end() ? orgIt->second : "";
                                      }
                                      owner["status"] = it->second.getValueOfStatus();
                                      client["owner"] = owner;
                                  }
                                  else
                                  {
                                      client["owner"] = Json::Value();
                                  }
                                  clients.append(client);
                              }
                              json["clients"] = clients;
                              json["total"] = static_cast<Json::UInt64>(total);
                              (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
                          };

                          if (rows.empty())
                          {
                              emitListing({}, {}, {});
                              return;
                          }

                          std::vector<std::string> pageClientIds;
                          pageClientIds.reserve(rows.size());
                          for (const auto &row : rows)
                          {
                              pageClientIds.push_back(row.getValueOfClientId());
                          }

                          try
                          {
                              Mapper<::drogon_model::fulla_db::Oauth2ClientOwners> ownersMapper(db);
                              ownersMapper.findBy(
                                Criteria(
                                  ::drogon_model::fulla_db::Oauth2ClientOwners::Cols::_client_id,
                                  ::drogon::orm::CompareOperator::In,
                                  pageClientIds
                                ),
                                [db, emitListing](
                                  const std::vector<::drogon_model::fulla_db::Oauth2ClientOwners>
                                    &owners) {
                    std::map<std::string, ::drogon_model::fulla_db::Oauth2ClientOwners>
                      ownerByClient;
                    std::set<int32_t> creatorIds;
                    std::set<int32_t> orgIds;
                    for (const auto &o : owners)
                    {
                        ownerByClient[o.getValueOfClientId()] = o;
                        creatorIds.insert(o.getValueOfCreatorUserId());
                        if (o.getOrgId() != nullptr)
                            orgIds.insert(*o.getOrgId());
                    }
                    // Resolve creator display names (display_name preferred,
                    // username fallback) and org names; both fan-outs are
                    // optional for the listing (missing rows degrade to "").
                    auto finish = std::make_shared<std::function<void(
                      const std::map<int32_t, std::string> &,
                      const std::map<int32_t, std::string> &)>>();
                    *finish = [ownerByClient, emitListing](
                                 const std::map<int32_t, std::string> &creatorNames,
                                 const std::map<int32_t, std::string> &orgNames) {
                        emitListing(ownerByClient, creatorNames, orgNames);
                    };
                    auto orgDone = std::make_shared<std::function<void(
                      std::map<int32_t, std::string>)>>();
                    *orgDone = [creatorIds, finish, db](std::map<int32_t, std::string> orgNames) {
                        if (creatorIds.empty())
                        {
                            std::map<int32_t, std::string> empty;
                            (*finish)(empty, orgNames);
                            return;
                        }
                        std::vector<int32_t> ids(creatorIds.begin(), creatorIds.end());
                        try
                        {
                            Mapper<::drogon_model::fulla_db::Users> usersMapper(db);
                            usersMapper.findBy(
                              ::drogon::orm::Criteria(
                                ::drogon_model::fulla_db::Users::Cols::_id,
                                ::drogon::orm::CompareOperator::In,
                                ids),
                              [orgNames, finish](
                                const std::vector<::drogon_model::fulla_db::Users> &users) {
                                  std::map<int32_t, std::string> creatorNames;
                                  for (const auto &u : users)
                                  {
                                      std::string label = u.getValueOfDisplayName();
                                      if (label.empty())
                                          label = u.getValueOfUsername();
                                      creatorNames[u.getValueOfId()] = label;
                                  }
                                  (*finish)(creatorNames, orgNames);
                              },
                              [orgNames, finish](
                                const ::drogon::orm::DrogonDbException &) {
                                  std::map<int32_t, std::string> empty;
                                  (*finish)(empty, orgNames);
                              });
                        }
                        catch (...)
                        {
                            std::map<int32_t, std::string> empty;
                            (*finish)(empty, orgNames);
                        }
                    };
                    if (orgIds.empty())
                    {
                        std::map<int32_t, std::string> empty;
                        (*orgDone)(empty);
                        return;
                    }
                    std::vector<int32_t> oids(orgIds.begin(), orgIds.end());
                    try
                    {
                        Mapper<::drogon_model::fulla_db::Organizations> orgsMapper(db);
                        orgsMapper.findBy(
                          ::drogon::orm::Criteria(
                            ::drogon_model::fulla_db::Organizations::Cols::_id,
                            ::drogon::orm::CompareOperator::In,
                            oids),
                          [orgDone](
                            const std::vector<::drogon_model::fulla_db::Organizations>
                              &orgs) {
                              std::map<int32_t, std::string> orgNames;
                              for (const auto &org : orgs)
                                  orgNames[org.getValueOfId()] = org.getValueOfName();
                              (*orgDone)(orgNames);
                          },
                          [orgDone](const ::drogon::orm::DrogonDbException &) {
                              std::map<int32_t, std::string> empty;
                              (*orgDone)(empty);
                          });
                    }
                    catch (...)
                    {
                        std::map<int32_t, std::string> empty;
                        (*orgDone)(empty);
                    }
                },
                [emitListing](
                  const ::drogon::orm::DrogonDbException &) {
                    // Owners lookup failed (pre-V035 databases) — degrade to
                    // an admin-only listing, exactly the pre-v1.4.0 shape.
                    std::map<std::string, ::drogon_model::fulla_db::Oauth2ClientOwners>
                      empty;
                    std::map<int32_t, std::string> noNames;
                    emitListing(empty, noNames, noNames);
                });
          }
          catch (...)
          {
              std::map<std::string, ::drogon_model::fulla_db::Oauth2ClientOwners> empty;
              std::map<int32_t, std::string> noNames;
              emitListing(empty, noNames, noNames);
          }
                      },
                      [req, cb](const ::drogon::orm::DrogonDbException &e) {
                          respondError(
                            req,
                            cb,
                            "DB_QUERY_ERROR",
                            std::string("Failed to fetch clients: ") + e.base().what()
                          );
                      }
                    );
              }
              catch (const std::exception &e)
              {
                  respondError(
                    req, cb, "DB_QUERY_ERROR", std::string("Failed to fetch clients: ") + e.what()
                  );
              }
              catch (...)
              {
                  respondError(req, cb, "DB_QUERY_ERROR", "Failed to fetch clients");
              }
          },
          [req, cb](const ::drogon::orm::DrogonDbException &e) {
              respondError(
                req,
                cb,
                "DB_QUERY_ERROR",
                std::string("Failed to count clients: ") + e.base().what()
              );
          }
        );
    }
    catch (const std::exception &e)
    {
        respondError(
          req, cb, "DB_QUERY_ERROR", std::string("Failed to count clients: ") + e.what()
        );
    }
    catch (...)
    {
        respondError(req, cb, "DB_QUERY_ERROR", "Failed to count clients");
    }
}

// #573: name of the first listed field that is present but not a JSON
// string, or "" when the body is well-typed. Guards the .asString()
// conversions below against unhandled exceptions (a wrong-typed field used
// to escape as a 500 instead of a 400).
std::string firstNonStringField(
  const Json::Value &body,
  std::initializer_list<const char *> fields
)
{
    for (const auto *field : fields)
    {
        if (body.isMember(field) && !body[field].isNull() && !body[field].isString())
            return field;
    }
    return "";
}

// Validate comma-separated allowed_grant_types against known OAuth2 grants.
bool validateAllowedGrantTypesCsv(const std::string &csv, std::string &errOut)
{
    if (csv.empty())
        return true;
    std::size_t start = 0;
    while (start <= csv.size())
    {
        auto comma = csv.find(',', start);
        std::string tok =
          comma == std::string::npos ? csv.substr(start) : csv.substr(start, comma - start);
        // Trim surrounding spaces
        while (!tok.empty() && tok.front() == ' ')
            tok.erase(tok.begin());
        while (!tok.empty() && tok.back() == ' ')
            tok.pop_back();
        if (!tok.empty() && !fulla::oauth2::protocol::isKnownGrantType(tok))
        {
            errOut = "unsupported grant_type in allowed_grant_types: " + tok;
            return false;
        }
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return true;
}

void ClientManagementService::createClient(const ::drogon::HttpRequestPtr &req, ResponseCallback cb)
{
    std::string name;
    std::string redirectUris;
    std::string allowedGrantTypes = "authorization_code";
    std::string clientType = "CONFIDENTIAL";
    std::string tokenEndpointAuthMethod;
    std::string backchannelLogoutUri;
    std::string logoUri;
    std::vector<std::string> allowedResources;
    std::string offlineAccessPolicy = fulla::oauth2::protocol::kOfflineAccessPolicyLegacy;

    auto jsonBody = req->getJsonObject();
    if (jsonBody && !jsonBody->isObject())
    {
        // #573: get()/asString() on a non-object body throws inside jsoncpp.
        respondError(
          req, cb, "VALIDATION_INVALID_INPUT",
          "createClient: JSON object body required");
        return;
    }
    if (jsonBody)
    {
        if (const std::string bad = firstNonStringField(
              *jsonBody,
              {"name",
               "redirect_uris",
               "allowed_grant_types",
               "client_type",
               "token_endpoint_auth_method",
               "backchannel_logout_uri",
               "logo_uri"});
            !bad.empty())
        {
            respondError(
              req, cb, "VALIDATION_INVALID_INPUT",
              "createClient: field '" + bad + "' must be a string");
            return;
        }
        name = jsonBody->get("name", "").asString();
        redirectUris = jsonBody->get("redirect_uris", "").asString();
        allowedGrantTypes = jsonBody->get("allowed_grant_types", "authorization_code").asString();
        {
            std::string grantErr;
            if (!validateAllowedGrantTypesCsv(allowedGrantTypes, grantErr))
            {
                respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createClient: " + grantErr);
                return;
            }
        }
        clientType = jsonBody->get("client_type", "CONFIDENTIAL").asString();
        tokenEndpointAuthMethod = jsonBody->get("token_endpoint_auth_method", "").asString();
        backchannelLogoutUri = jsonBody->get("backchannel_logout_uri", "").asString();
        // P1-1 (#279): client branding (https-only; loopback exempt).
        logoUri = jsonBody->get("logo_uri", "").asString();
        if (jsonBody->isMember("allowed_resources") && !(*jsonBody)["allowed_resources"].isNull())
        {
            std::string resErr;
            if (!parseAndValidateAllowedResources(
                  (*jsonBody)["allowed_resources"], allowedResources, resErr))
            {
                respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createClient: " + resErr);
                return;
            }
        }
        if (
          jsonBody->isMember("offline_access_policy") &&
          !(*jsonBody)["offline_access_policy"].isNull()
        )
        {
            if (!(*jsonBody)["offline_access_policy"].isString())
            {
                respondError(
                  req,
                  cb,
                  "VALIDATION_FORMAT_ERROR",
                  "createClient: offline_access_policy must be a string ('legacy' or 'strict')"
                );
                return;
            }
            offlineAccessPolicy = (*jsonBody)["offline_access_policy"].asString();
            if (!fulla::oauth2::protocol::isValidOfflineAccessPolicy(offlineAccessPolicy))
            {
                respondError(
                  req,
                  cb,
                  "VALIDATION_FORMAT_ERROR",
                  "createClient: offline_access_policy must be 'legacy' or 'strict'"
                );
                return;
            }
        }
    }
    // F-017: apply per-type defaults (PUBLIC -> none, CONFIDENTIAL ->
    // client_secret_basic) when the admin omits the field.
    if (tokenEndpointAuthMethod.empty())
    {
        tokenEndpointAuthMethod =
          (clientType == "PUBLIC") ? "none" : "client_secret_basic";
    }

    // #577: PUBLIC clients authenticate without a secret — the invariant
    // lives in the domain layer (ClientPolicy.h, PR #596 review P1) and is
    // shared with DCR's registerClient. (updateClient cannot change
    // client_type, so creation is the only vector.)
    if (
      clientType == "PUBLIC" &&
      !fulla::oauth2::protocol::publicClientMayUseAuthMethod(tokenEndpointAuthMethod)
    )
    {
        respondError(
          req,
          cb,
          "VALIDATION_INVALID_INPUT",
          "createClient: PUBLIC clients must use token_endpoint_auth_method='none' "
          "(or omit it), or create a CONFIDENTIAL client"
        );
        return;
    }

    // RFC 7591 §2.2: client_name is a REQUIRED field of a registration
    // request. Reject empty/missing names with 400 rather than silently
    // creating a nameless client (which the test Test 6d correctly expects
    // and which the pre-fix code accepted with 201).
    if (name.empty())
    {
        respondError(
          req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "createClient: name is required"
        );
        return;
    }

    // F-014: reject non-compliant redirect URIs at creation time.
    if (!redirectUris.empty())
    {
        if (auto uriError = validateRedirectUriList(redirectUris))
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createClient: " + *uriError);
            return;
        }
    }

    // B1: backchannel_logout_uri must use https (OIDC Back-Channel Logout 1.0
    // §2.3). Empty is allowed == "not configured".
    if (auto bcError = ::fulla::drogon::validation::RuleSet::validateBackchannelLogoutUri(backchannelLogoutUri))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createClient: " + *bcError);
        return;
    }

    // P1-1 (#279): logo_uri is a brand image, not a redirect target —
    // https-only + loopback exemption, and deliberately NOT the
    // allow_http_redirect_uri escape hatch.
    const std::string logoError = ::fulla::drogon::utils::validateBrandUri(logoUri);
    if (!logoError.empty())
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createClient: " + logoError);
        return;
    }

    std::string clientId = ::drogon::utils::getUuid();
    // #577: mint a secret ONLY when the auth method consumes one (domain
    // invariant, ClientPolicy.h — same rule as DCR). The old unconditional
    // mint handed PUBLIC clients a credential with NO lifecycle: never sent
    // on the wire, never rotatable through any API, echoed once — pure dead
    // weight (and a stored-secret liability).
    const bool issueSecret =
      fulla::oauth2::protocol::clientAuthMethodConsumesSecret(tokenEndpointAuthMethod);
    std::string clientSecret;
    std::string salt;
    std::string secretHash;
    if (issueSecret)
    {
        clientSecret = ::fulla::drogon::utils::generateSecureToken();
        // F-002: salt FIRST, then salted hash -- validateClient computes
        // sha256(secret + salt); an unsalted stored hash never matches.
        salt = ::drogon::utils::getUuid().substr(0, 36);
        secretHash =
          ::fulla::drogon::utils::hashClientSecretWithSalt(clientSecret, salt);
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    Oauth2Clients row;
    row.setClientId(clientId);
    row.setClientType(clientType);
    row.setClientSecret(secretHash);
    row.setSalt(salt);
    row.setName(name);
    row.setRedirectUris(redirectUris);
    row.setAllowedGrantTypes(allowedGrantTypes);
    // F-017: persist the declared token-endpoint auth method.
    row.setTokenEndpointAuthMethod(tokenEndpointAuthMethod);
    // B1: persist the optional backchannel_logout_uri (NULL when unset).
    if (!backchannelLogoutUri.empty())
        row.setBackchannelLogoutUri(backchannelLogoutUri);
    // P1-1 (#279): persist the optional logo_uri (NULL when unset).
    if (!logoUri.empty())
        row.setLogoUri(logoUri);
    // RFC 8707 (v1.8.0 R2c): persist allowed_resources allowlist JSONB.
    row.setAllowedResources(
      fulla::oauth2::protocol::serializeResourceListJson(allowedResources)
    );
    row.setOfflineAccessPolicy(offlineAccessPolicy);

    Mapper<Oauth2Clients> mapper(db);
    mapper.insert(
      row,
      [cb, clientId, clientSecret, tokenEndpointAuthMethod, allowedResources, offlineAccessPolicy,
       issueSecret](const Oauth2Clients &) {
          Json::Value json;
          json["status"] = "success";
          json["message"] = "Client created successfully";
          json["client_id"] = clientId;
          if (issueSecret)
          {
              json["client_secret"] = clientSecret;  // Only returned once at creation time
          }
          json["token_endpoint_auth_method"] = tokenEndpointAuthMethod;
          Json::Value resArr(Json::arrayValue);
          for (const auto &r : allowedResources)
              resArr.append(r);
          json["allowed_resources"] = resArr;
          json["offline_access_policy"] = offlineAccessPolicy;
          if (issueSecret)
          {
              json["note"] = "Store the client_secret securely. It will not be shown again.";
          }
          auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
          resp->setStatusCode(::drogon::k201Created);
          (*cb)(resp);
      },
      [req, cb](const ::drogon::orm::DrogonDbException &e) {
          respondError(
            req, cb, "DB_QUERY_ERROR", std::string("Failed to create client: ") + e.base().what()
          );
      }
    );
}

void ClientManagementService::getClient(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    Mapper<Oauth2Clients> mapper(db);
    mapper.findOne(
      Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::EQ, clientId),
      [cb, req, clientId, db](const Oauth2Clients &row) {
          Json::Value json;
          json["status"] = "success";
          json["client_id"] = row.getValueOfClientId();
          json["client_type"] = row.getValueOfClientType();
          json["name"] = row.getValueOfName();
          json["redirect_uris"] = row.getValueOfRedirectUris();
          json["allowed_grant_types"] = row.getValueOfAllowedGrantTypes();
          // F-017: surface the declared token-endpoint auth method.
          json["token_endpoint_auth_method"] = row.getValueOfTokenEndpointAuthMethod();
          // B1: surface the backchannel-logout configuration.
          json["backchannel_logout_uri"] = row.getValueOfBackchannelLogoutUri();
          json["logo_uri"] = row.getValueOfLogoUri();
          json["backchannel_logout_session_required"] =
            row.getValueOfBackchannelLogoutSessionRequired();
          json["allowed_resources"] = allowedResourcesJsonArray(row.getAllowedResources());
          json["offline_access_policy"] = row.getValueOfOfflineAccessPolicy().empty()
                                            ? "legacy"
                                            : row.getValueOfOfflineAccessPolicy();

          // Fetch scopes for this client (separate query -- JOIN-in-a-single-
          // query is forbidden per db-operations.md; the original code already
          // did this as a second execSqlAsync).
          Mapper<Oauth2ClientScopes> scopeMapper(db);
          scopeMapper.findBy(
            Criteria(Oauth2ClientScopes::Cols::_client_id, CompareOperator::EQ, clientId),
            [json, cb](const std::vector<Oauth2ClientScopes> &scopeRows) mutable {
                Json::Value scopes(Json::arrayValue);
                for (const auto &scopeRow : scopeRows)
                {
                    scopes.append(scopeRow.getValueOfScopeName());
                }
                Json::Value resp = json;
                resp["scopes"] = scopes;
                (*cb)(::drogon::HttpResponse::newHttpJsonResponse(resp));
            },
            [json, cb](const ::drogon::orm::DrogonDbException &) mutable {
                // Return client info even if scope query fails (preserved behavior)
                Json::Value resp = json;
                resp["scopes"] = Json::Value(Json::arrayValue);
                (*cb)(::drogon::HttpResponse::newHttpJsonResponse(resp));
            }
          );
      },
      [req, cb](const ::drogon::orm::DrogonDbException &e) {
          // NoRowsException is a subclass of DrogonDbException -- matches the
          // original "empty result -> not found" branch.
          respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Client not found");
          (void)e;
      }
    );
}

void ClientManagementService::updateClient(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    auto jsonBody = req->getJsonObject();
    if (!jsonBody || !jsonBody->isObject())
    {
        // #573: isMember() below throws inside jsoncpp on a non-object body.
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "Invalid JSON body");
        return;
    }
    if (const std::string bad = firstNonStringField(
          *jsonBody,
          {"name",
           "redirect_uris",
           "allowed_grant_types",
           "token_endpoint_auth_method",
           "backchannel_logout_uri",
           "logo_uri"});
        !bad.empty())
    {
        respondError(
          req, cb, "VALIDATION_INVALID_INPUT",
          "updateClient: field '" + bad + "' must be a string");
        return;
    }

    // Track which fields the request wants to change (matches the original
    // dynamic SET-clause builder). Mapper::update persists the whole row, so
    // we only set the fields that are present to avoid clobbering others.
    bool hasName = jsonBody->isMember("name");
    bool hasRedirectUris = jsonBody->isMember("redirect_uris");
    bool hasGrantTypes = jsonBody->isMember("allowed_grant_types");
    bool hasBackchannelUri = jsonBody->isMember("backchannel_logout_uri");
    bool hasLogoUri = jsonBody->isMember("logo_uri");
    // token_endpoint_auth_method used to be create-only -- an
    // existing client seeded as client_secret_basic could never be switched to
    // client_secret_post through any API surface, forcing DB surgery. Same
    // value domain as DCR (ClientRegistrationService); the per-type combination
    // check runs once the row (client_type) is loaded below.
    bool hasAuthMethod = jsonBody->isMember("token_endpoint_auth_method");
    bool hasAllowedResources = jsonBody->isMember("allowed_resources");
    bool hasOfflinePolicy = jsonBody->isMember("offline_access_policy");
    if (
      !hasName && !hasRedirectUris && !hasGrantTypes && !hasBackchannelUri &&
      !hasLogoUri && !hasAuthMethod && !hasAllowedResources && !hasOfflinePolicy
    )
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "No fields to update");
        return;
    }

    if (hasGrantTypes)
    {
        std::string grantErr;
        if (!validateAllowedGrantTypesCsv((*jsonBody)["allowed_grant_types"].asString(), grantErr))
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateClient: " + grantErr);
            return;
        }
    }

    std::string offlineAccessPolicy;
    if (hasOfflinePolicy)
    {
        if (!(*jsonBody)["offline_access_policy"].isString())
        {
            respondError(
              req,
              cb,
              "VALIDATION_FORMAT_ERROR",
              "updateClient: offline_access_policy must be 'legacy' or 'strict'"
            );
            return;
        }
        offlineAccessPolicy = (*jsonBody)["offline_access_policy"].asString();
        if (!fulla::oauth2::protocol::isValidOfflineAccessPolicy(offlineAccessPolicy))
        {
            respondError(
              req,
              cb,
              "VALIDATION_FORMAT_ERROR",
              "updateClient: offline_access_policy must be 'legacy' or 'strict'"
            );
            return;
        }
    }

    std::vector<std::string> allowedResources;
    if (hasAllowedResources)
    {
        std::string resErr;
        if (!parseAndValidateAllowedResources(
              (*jsonBody)["allowed_resources"], allowedResources, resErr))
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateClient: " + resErr);
            return;
        }
    }

    if (hasAuthMethod)
    {
        const std::string authMethod =
          (*jsonBody)["token_endpoint_auth_method"].asString();
        if (
          authMethod != "none" && authMethod != "client_secret_basic" &&
          authMethod != "client_secret_post"
        )
        {
            respondError(
              req, cb, "VALIDATION_INVALID_INPUT",
              "updateClient: token_endpoint_auth_method must be one of "
              "none, client_secret_basic, client_secret_post"
            );
            return;
        }
    }

    // F-014: reject non-compliant redirect URIs at update time.
    if (hasRedirectUris)
    {
        if (auto uriError = validateRedirectUriList((*jsonBody)["redirect_uris"].asString()))
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateClient: " + *uriError);
            return;
        }
    }

    // B1: validate backchannel_logout_uri (https per OIDC §2.3); an empty
    // value clears it.
    if (hasBackchannelUri)
    {
        const std::string bcUri = (*jsonBody)["backchannel_logout_uri"].asString();
        if (auto bcError = ::fulla::drogon::validation::RuleSet::validateBackchannelLogoutUri(bcUri))
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateClient: " + *bcError);
            return;
        }
    }

    // P1-1 (#279): logo_uri brand validation (same rule as create).
    if (hasLogoUri)
    {
        const std::string logoError =
          ::fulla::drogon::utils::validateBrandUri((*jsonBody)["logo_uri"].asString());
        if (!logoError.empty())
        {
            respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateClient: " + logoError);
            return;
        }
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    Mapper<Oauth2Clients> mapper(db);
    mapper.findOne(
      Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::EQ, clientId),
      [cb, req, clientId, jsonBody, hasName, hasRedirectUris, hasGrantTypes,
       hasBackchannelUri, hasLogoUri, hasAuthMethod, hasAllowedResources, allowedResources,
       hasOfflinePolicy, offlineAccessPolicy, db](
        Oauth2Clients row
      ) {
          // Combination guard (same rule as the seeder/DCR): PUBLIC ->
          // "none" only; CONFIDENTIAL -> client_secret_basic/post. Checked
          // here because it needs the row's client_type.
          if (hasAuthMethod)
          {
              const std::string authMethod =
                (*jsonBody)["token_endpoint_auth_method"].asString();
              const bool isPublic =
                row.getValueOfClientType() == "PUBLIC";
              const bool legal =
                isPublic ? authMethod == "none"
                         : (authMethod == "client_secret_basic" ||
                            authMethod == "client_secret_post");
              if (!legal)
              {
                  respondError(
                    req, cb, "VALIDATION_INVALID_INPUT",
                    "updateClient: token_endpoint_auth_method '" + authMethod +
                      "' is not allowed for a " +
                      (isPublic ? "PUBLIC" : "CONFIDENTIAL") + " client"
                  );
                  return;
              }
          }
          if (hasName)
          {
              row.setName((*jsonBody)["name"].asString());
          }
          if (hasRedirectUris)
          {
              row.setRedirectUris((*jsonBody)["redirect_uris"].asString());
          }
          if (hasGrantTypes)
          {
              row.setAllowedGrantTypes((*jsonBody)["allowed_grant_types"].asString());
          }
          if (hasBackchannelUri)
          {
              const std::string bcUri = (*jsonBody)["backchannel_logout_uri"].asString();
              if (bcUri.empty())
                  row.setBackchannelLogoutUriToNull();
              else
                  row.setBackchannelLogoutUri(bcUri);
          }
          if (hasLogoUri)
          {
              const std::string logoUri = (*jsonBody)["logo_uri"].asString();
              if (logoUri.empty())
                  row.setLogoUriToNull();
              else
                  row.setLogoUri(logoUri);
          }
          if (hasAuthMethod)
          {
              row.setTokenEndpointAuthMethod(
                (*jsonBody)["token_endpoint_auth_method"].asString()
              );
          }
          if (hasAllowedResources)
          {
              row.setAllowedResources(
                fulla::oauth2::protocol::serializeResourceListJson(allowedResources)
              );
          }
          if (hasOfflinePolicy)
          {
              row.setOfflineAccessPolicy(offlineAccessPolicy);
          }
          Mapper<Oauth2Clients> updateMapper(db);
          updateMapper.update(
            row,
            [cb, req, clientId](const size_t) {
                fulla::drogon::ClientCacheInvalidator::instance().invalidate(clientId);
                Json::Value json;
                json["status"] = "success";
                json["message"] = "Client updated successfully";
                json["client_id"] = clientId;
                (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
            },
            [req, cb](const ::drogon::orm::DrogonDbException &e) {
                respondError(
                  req,
                  cb,
                  "DB_QUERY_ERROR",
                  std::string("Failed to update client: ") + e.base().what()
                );
            }
          );
      },
      [req, cb](const ::drogon::orm::DrogonDbException &e) {
          // Row not found -- equivalent to the original affectedRows==0 branch.
          respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Client not found");
          (void)e;
      }
    );
}

void ClientManagementService::deleteClient(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    // #327: oauth2_refresh_tokens, oauth2_access_tokens, oauth2_codes, and
    // oauth2_device_codes reference oauth2_clients(client_id) without
    // ON DELETE CASCADE (V002/V014). Run all lookups and deletes inside a
    // single async DB transaction so a mid-way failure or concurrent token
    // issuance can never leave a half-deleted client, and invalidate both
    // client and active access-token Redis L2 caches in the post-commit
    // callback.
    try
    {
        db->newTransactionAsync(
          [req, cb, clientId](const std::shared_ptr<::drogon::orm::Transaction> &transaction) {
              if (!transaction)
              {
                  respondError(req, cb, "DB_QUERY_ERROR", "Failed to start transaction");
                  return;
              }

    struct DeleteCommitState
    {
        std::atomic<bool> responded{false};
        std::mutex mu;
        std::vector<std::string> activeAccessTokenHashes;
    };
    auto state = std::make_shared<DeleteCommitState>();

    transaction->setCommitCallback([cb, req, clientId, state](bool committed) {
        if (state->responded.exchange(true))
        {
            return;
        }
        if (!committed)
        {
            respondError(req, cb, "DB_QUERY_ERROR", "Failed to commit client deletion");
            return;
        }
        fulla::drogon::ClientCacheInvalidator::instance().invalidate(clientId);

        // Invalidate Redis L2 token caches (negative-cache-before-DEL, matching
        // RedisCachedTokenRepository::revokeAccessToken) so deleted clients'
        // access tokens stop working immediately instead of surviving until TTL.
        std::vector<std::string> hashes;
        {
            std::lock_guard<std::mutex> lock(state->mu);
            hashes = std::move(state->activeAccessTokenHashes);
        }
        if (!hashes.empty())
        {
            ::drogon::nosql::RedisClientPtr redis;
            try
            {
                redis = ::drogon::app().getRedisClient();
            }
            catch (...)
            {
                redis = nullptr;
            }
            if (redis)
            {
                for (const auto &h : hashes)
                {
                    const std::string revokedKey = "fulla:cache:token:revoked:" + h;
                    const std::string accessKey = "fulla:cache:token:access:" + h;
                    const std::string introKey = "fulla:cache:token:introspect:" + h;
                    redis->execCommandAsync(
                      [](const ::drogon::nosql::RedisResult &) {},
                      [](const ::drogon::nosql::RedisException &e) {
                          LOG_WARN << "deleteClient: token revocation marker failed: " << e.what();
                      },
                      "SET %s 1 EX 60",
                      revokedKey.c_str()
                    );
                    redis->execCommandAsync(
                      [](const ::drogon::nosql::RedisResult &) {},
                      [](const ::drogon::nosql::RedisException &e) {
                          LOG_WARN << "deleteClient: token cache DEL failed: " << e.what();
                      },
                      "DEL %s %s",
                      accessKey.c_str(),
                      introKey.c_str()
                    );
                }
            }
        }

        Json::Value json;
        json["status"] = "success";
        json["message"] = "Client deleted successfully";
        json["client_id"] = clientId;
        (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
    });

    auto failTx = [req, cb, state, transaction](std::string code, std::string msg) {
        if (!state->responded.exchange(true))
        {
            transaction->rollback();
            respondError(req, cb, std::move(code), std::move(msg));
        }
    };

    try
    {
        Mapper<Oauth2Clients> findMapper(transaction);
        findMapper.findBy(
          Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::EQ, clientId),
          [transaction, state, clientId, failTx](const std::vector<Oauth2Clients> &rows) {
              if (rows.empty())
              {
                  failTx("VALIDATION_RESOURCE_NOT_FOUND", "Client not found");
                  return;
              }
              auto onDbErr = [failTx](const ::drogon::orm::DrogonDbException &e) {
                  failTx("DB_QUERY_ERROR", std::string("Failed to delete client: ") + e.base().what());
              };
              try
              {
                  const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                                        std::chrono::system_clock::now().time_since_epoch()
                  )
                                        .count();
                  Mapper<Oauth2AccessTokens> listAtMapper(transaction);
                  listAtMapper.findBy(
                    Criteria(Oauth2AccessTokens::Cols::_client_id, CompareOperator::EQ, clientId) &&
                      Criteria(Oauth2AccessTokens::Cols::_expires_at, CompareOperator::GT, nowSec),
                    [transaction, state, clientId, failTx, onDbErr](
                      const std::vector<Oauth2AccessTokens> &activeTokens
                    ) {
                        if (!activeTokens.empty())
                        {
                            std::lock_guard<std::mutex> lock(state->mu);
                            state->activeAccessTokenHashes.reserve(activeTokens.size());
                            for (const auto &t : activeTokens)
                            {
                                state->activeAccessTokenHashes.push_back(t.getValueOfToken());
                            }
                        }
                        try
                        {
                            Mapper<Oauth2RefreshTokens> rtMapper(transaction);
                            rtMapper.deleteBy(
                              Criteria(
                                Oauth2RefreshTokens::Cols::_client_id, CompareOperator::EQ, clientId
                              ),
                              [transaction, clientId, failTx, onDbErr](const size_t) {
                                  try
                                  {
                                      Mapper<Oauth2AccessTokens> atMapper(transaction);
                                      atMapper.deleteBy(
                                        Criteria(
                                          Oauth2AccessTokens::Cols::_client_id,
                                          CompareOperator::EQ,
                                          clientId
                                        ),
                                        [transaction, clientId, failTx, onDbErr](const size_t) {
                                            try
                                            {
                                                Mapper<Oauth2Codes> codeMapper(transaction);
                                                codeMapper.deleteBy(
                                                  Criteria(
                                                    Oauth2Codes::Cols::_client_id,
                                                    CompareOperator::EQ,
                                                    clientId
                                                  ),
                                                  [transaction, clientId, failTx, onDbErr](
                                                    const size_t
                                                  ) {
                                                      try
                                                      {
                                                          Mapper<Oauth2DeviceCodes> dcMapper(
                                                            transaction
                                                          );
                                                          dcMapper.deleteBy(
                                                            Criteria(
                                                              Oauth2DeviceCodes::Cols::_client_id,
                                                              CompareOperator::EQ,
                                                              clientId
                                                            ),
                                                            [transaction, clientId, failTx, onDbErr](
                                                              const size_t
                                                            ) {
                                                                try
                                                                {
                                                                    Mapper<Oauth2Clients>
                                                                      clientMapper(transaction);
                                                                    clientMapper.deleteBy(
                                                                      Criteria(
                                                                        Oauth2Clients::Cols::_client_id,
                                                                        CompareOperator::EQ,
                                                                        clientId
                                                                      ),
                                                                      [failTx](const size_t affected) {
                                                                          if (affected == 0)
                                                                          {
                                                                              failTx(
                                                                                "VALIDATION_RESOURCE_NOT_FOUND",
                                                                                "Client not found"
                                                                              );
                                                                          }
                                                                          // Success response fires in
                                                                          // setCommitCallback once
                                                                          // transaction drops.
                                                                      },
                                                                      onDbErr
                                                                    );
                                                                }
                                                                catch (const std::exception &e)
                                                                {
                                                                    failTx("DB_QUERY_ERROR", e.what());
                                                                }
                                                                catch (...)
                                                                {
                                                                    failTx(
                                                                      "DB_QUERY_ERROR",
                                                                      "Failed to delete client"
                                                                    );
                                                                }
                                                            },
                                                            onDbErr
                                                          );
                                                      }
                                                      catch (const std::exception &e)
                                                      {
                                                          failTx("DB_QUERY_ERROR", e.what());
                                                      }
                                                      catch (...)
                                                      {
                                                          failTx(
                                                            "DB_QUERY_ERROR",
                                                            "Failed to delete device codes"
                                                          );
                                                      }
                                                  },
                                                  onDbErr
                                                );
                                            }
                                            catch (const std::exception &e)
                                            {
                                                failTx("DB_QUERY_ERROR", e.what());
                                            }
                                            catch (...)
                                            {
                                                failTx("DB_QUERY_ERROR", "Failed to delete auth codes");
                                            }
                                        },
                                        onDbErr
                                      );
                                  }
                                  catch (const std::exception &e)
                                  {
                                      failTx("DB_QUERY_ERROR", e.what());
                                  }
                                  catch (...)
                                  {
                                      failTx("DB_QUERY_ERROR", "Failed to delete access tokens");
                                  }
                              },
                              onDbErr
                            );
                        }
                        catch (const std::exception &e)
                        {
                            failTx("DB_QUERY_ERROR", e.what());
                        }
                        catch (...)
                        {
                            failTx("DB_QUERY_ERROR", "Failed to delete refresh tokens");
                        }
                    },
                    onDbErr
                  );
              }
              catch (const std::exception &e)
              {
                  failTx("DB_QUERY_ERROR", e.what());
              }
              catch (...)
              {
                  failTx("DB_QUERY_ERROR", "Failed to list active access tokens");
              }
          },
          [failTx](const ::drogon::orm::DrogonDbException &e) {
              failTx("DB_QUERY_ERROR", std::string("Failed to lookup client: ") + e.base().what());
          }
        );
    }
    catch (const std::exception &e)
    {
        failTx("DB_QUERY_ERROR", e.what());
    }
    catch (...)
    {
        failTx("DB_QUERY_ERROR", "Failed to delete client");
    }
          }
        );
    }
    catch (const std::exception &e)
    {
        respondError(
          req, cb, "DB_QUERY_ERROR", std::string("Failed to start transaction: ") + e.what()
        );
    }
    catch (...)
    {
        respondError(req, cb, "DB_QUERY_ERROR", "Failed to start transaction");
    }
}

void ClientManagementService::resetClientSecret(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    std::string newSecret = ::fulla::drogon::utils::generateSecureToken();
    // F-002: reset MUST also rotate the salt and hash with it; the old
    // implementation kept the stale salt and stored an unsalted hash.
    std::string newSalt = ::drogon::utils::getUuid().substr(0, 36);
    std::string newSecretHash =
      ::fulla::drogon::utils::hashClientSecretWithSalt(newSecret, newSalt);

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    Mapper<Oauth2Clients> mapper(db);
    mapper.findOne(
      Criteria(Oauth2Clients::Cols::_client_id, CompareOperator::EQ, clientId),
      [cb, req, clientId, newSecret, newSecretHash, newSalt, db](Oauth2Clients row) {
          row.setClientSecret(newSecretHash);
          row.setSalt(newSalt);
          Mapper<Oauth2Clients> updateMapper(db);
          updateMapper.update(
            row,
            [cb, clientId, newSecret](const size_t) {
                // Secret AND salt rotated: drop the cached client row or the
                // OLD secret stays trusted (and the new one 401s) for up to
                // the cache TTL (300s). Same contract as update/delete below.
                fulla::drogon::ClientCacheInvalidator::instance().invalidate(clientId);
                Json::Value json;
                json["status"] = "success";
                json["message"] = "Client secret reset successfully";
                json["client_id"] = clientId;
                json["client_secret"] = newSecret;
                json["note"] = "Store the new client_secret securely. It will not be shown again.";
                (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
            },
            [req, cb](const ::drogon::orm::DrogonDbException &e) {
                respondError(
                  req,
                  cb,
                  "DB_QUERY_ERROR",
                  std::string("Failed to reset client secret: ") + e.base().what()
                );
            }
          );
      },
      [req, cb](const ::drogon::orm::DrogonDbException &e) {
          respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Client not found");
          (void)e;
      }
    );
}

void ClientManagementService::getClientScopes(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    Mapper<Oauth2ClientScopes> mapper(db);
    mapper.findBy(
      Criteria(Oauth2ClientScopes::Cols::_client_id, CompareOperator::EQ, clientId),
      [cb](const std::vector<Oauth2ClientScopes> &rows) {
          Json::Value json;
          json["status"] = "success";
          Json::Value scopes(Json::arrayValue);
          for (const auto &row : rows)
          {
              scopes.append(row.getValueOfScopeName());
          }
          json["scopes"] = scopes;
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
      },
      [req, cb](const ::drogon::orm::DrogonDbException &e) {
          respondError(
            req,
            cb,
            "DB_QUERY_ERROR",
            std::string("Failed to fetch client scopes: ") + e.base().what()
          );
      }
    );
}

void ClientManagementService::updateClientScopes(
  const ::drogon::HttpRequestPtr &req,
  ResponseCallback cb,
  const std::string &clientId
)
{
    if (clientId.empty())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "clientId is required");
        return;
    }

    auto jsonBody = req->getJsonObject();
    if (!jsonBody || !jsonBody->isMember("scopes") || !(*jsonBody)["scopes"].isArray())
    {
        respondError(
          req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "Request body must contain a 'scopes' array"
        );
        return;
    }

    std::vector<std::string> scopes;
    for (const auto &scope : (*jsonBody)["scopes"])
    {
        if (scope.isString())
        {
            scopes.push_back(scope.asString());
        }
    }

    auto db = getDbOrRespond(req, cb);
    if (!db)
    {
        return;
    }

    // Preserve the original transactional semantics: delete existing scopes for
    // the client, then insert the new set atomically. db->newTransaction() is
    // used (Mapper operates on the transaction's DbClient connection via the
    // same Mapper<T> API -- the only raw-SQL exemption here would be none; we
    // use Mapper deleteBy + insert on the transaction connection).
    auto transaction = db->newTransaction();

    // #360: the success response AND the cache invalidation must both fire
    // AFTER the commit, not after the last statement. Drogon commits when the
    // last transaction reference drops (destructor-time COMMIT); responding
    // at last-INSERT let a caller that immediately issues a grant or a scopes
    // GET observe the OLD set, and a validateClient cache miss in that window
    // refilled the cache with the stale set for a full TTL. A rolled-back
    // transaction never fires this callback (statement-error paths respond
    // themselves); a failed COMMIT fires it with committed=false. `responded`
    // guarantees exactly one response across the error and commit paths.
    struct CommitState
    {
        std::atomic<bool> responded{false};
        std::mutex mu;
        std::vector<std::string> insertedScopes;
    };
    auto state = std::make_shared<CommitState>();
    transaction->setCommitCallback(
      [clientId, req, cb, state](bool committed) {
          if (state->responded.exchange(true))
              return;
          if (!committed)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to commit scope update");
              return;
          }
          // Invalidate BEFORE responding: a caller that re-reads on 200 must
          // not hit the stale cached row.
          fulla::drogon::ClientCacheInvalidator::instance().invalidate(clientId);
          Json::Value json;
          json["status"] = "success";
          json["message"] = "Scopes updated";
          Json::Value scopesJson(Json::arrayValue);
          {
              std::lock_guard<std::mutex> lock(state->mu);
              for (const auto &s : state->insertedScopes)
              {
                  scopesJson.append(s);
              }
          }
          json["scopes"] = scopesJson;
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(json));
      });

    auto remaining = std::make_shared<std::atomic<int>>(0);
    try
    {
        Mapper<Oauth2ClientScopes> mapper(transaction);
        mapper.deleteBy(
          Criteria(Oauth2ClientScopes::Cols::_client_id, CompareOperator::EQ, clientId),
          [cb, req, clientId, scopes, transaction, state, remaining](const size_t) {
              if (scopes.empty())
              {
                  // Nothing to insert; releasing the last transaction
                  // reference commits the DELETE, and the commit callback
                  // responds with the empty set.
                  return;
              }

              remaining->store(static_cast<int>(scopes.size()));
              // DELETE has completed. Every caught preparation failure must
              // roll it back before releasing the transaction references.
              std::vector<Mapper<Oauth2ClientScopes>> insertMappers;
              try
              {
                  insertMappers.reserve(scopes.size());
                  for (size_t i = 0; i < scopes.size(); ++i)
                  {
                      insertMappers.emplace_back(transaction);
                  }
                  for (size_t i = 0; i < scopes.size(); ++i)
                  {
                      const auto &scopeName = scopes[i];
                      Oauth2ClientScopes scopeRow;
                      scopeRow.setClientId(clientId);
                      scopeRow.setScopeName(scopeName);
                      insertMappers[i].insert(
                        scopeRow,
                        [scopeName, remaining, state](const Oauth2ClientScopes &) {
                            {
                                std::lock_guard<std::mutex> lock(state->mu);
                                state->insertedScopes.push_back(scopeName);
                            }
                            // The success response waits for the commit callback;
                            // the transaction commits once every insert callback
                            // (the last transaction references) has returned.
                            remaining->fetch_sub(1);
                        },
                        [cb, req, remaining, state](const ::drogon::orm::DrogonDbException &e) {
                            if (remaining->fetch_sub(1) == 1 && !state->responded.exchange(true))
                            {
                                respondError(
                                  req,
                                  cb,
                                  "DB_QUERY_ERROR",
                                  std::string("Failed to assign some scopes: ") + e.base().what()
                                );
                            }
                        }
                      );
                  }
              }
              catch (const std::exception &e)
              {
                  const bool respond = !state->responded.exchange(true);
                  transaction->rollback();
                  if (respond)
                  {
                      respondError(
                        req, cb, "DB_QUERY_ERROR",
                        std::string("Failed to assign some scopes: ") + e.what()
                      );
                  }
              }
              catch (...)
              {
                  const bool respond = !state->responded.exchange(true);
                  transaction->rollback();
                  if (respond)
                  {
                      respondError(req, cb, "DB_QUERY_ERROR", "Failed to assign some scopes");
                  }
              }
          },
          [req, cb, state](const ::drogon::orm::DrogonDbException &e) {
              if (!state->responded.exchange(true))
              {
                  respondError(
                    req,
                    cb,
                    "DB_QUERY_ERROR",
                    std::string("Failed to clear existing scopes: ") + e.base().what()
                  );
              }
          }
        );
    }
    catch (const std::exception &e)
    {
        const bool respond = !state->responded.exchange(true);
        transaction->rollback();
        if (respond)
        {
            respondError(
              req,
              cb,
              "DB_QUERY_ERROR",
              std::string("Failed to clear existing scopes: ") + e.what()
            );
        }
    }
    catch (...)
    {
        const bool respond = !state->responded.exchange(true);
        transaction->rollback();
        if (respond)
        {
            respondError(req, cb, "DB_QUERY_ERROR", "Failed to clear existing scopes");
        }
    }
}

}  // namespace fulla::drogon::admin
