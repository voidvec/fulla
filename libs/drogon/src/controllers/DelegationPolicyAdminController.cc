#include <fulla/drogon/controllers/DelegationPolicyAdminController.h>

#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/oauth2/protocol/TokenExchangePolicy.h>
#include <drogon/drogon.h>

#include <cstdlib>
#include <memory>
#include <mutex>

namespace fulla::drogon::controllers
{

namespace
{

namespace ae = ::fulla::common::observability::audit_events;
using fulla::oauth2::repository::DelegationPolicy;
using fulla::oauth2::repository::IDelegationPolicyRepository;

std::string resolveAdminActorId(const ::drogon::HttpRequestPtr &req)
{
    if (req && req->getAttributes() && req->getAttributes()->find("userId"))
        return req->getAttributes()->get<std::string>("userId");
    return "admin";
}

Json::Value policyAuditDetails(const DelegationPolicy &p)
{
    Json::Value details(Json::objectValue);
    details["policy_id"] = static_cast<Json::Int64>(p.id);
    details["actor_client_id"] = p.actorClientId;
    Json::Value targets(Json::arrayValue);
    for (const auto &r : p.allowedTargetResources)
        targets.append(r);
    details["allowed_target_resources"] = std::move(targets);
    return details;
}

void respondError(
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &cb,
  std::string code,
  std::string message
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb](const ::drogon::HttpResponsePtr &r) { (*cb)(r); },
      std::move(code),
      std::move(message)
    );
}

bool parsePositiveId(const std::string &idStr, int64_t &out)
{
    if (idStr.empty())
        return false;
    char *end = nullptr;
    const long long val = std::strtoll(idStr.c_str(), &end, 10);
    if (!end || *end != '\0' || val <= 0)
        return false;
    out = static_cast<int64_t>(val);
    return true;
}

Json::Value policyToJson(const DelegationPolicy &p)
{
    Json::Value obj(Json::objectValue);
    obj["id"] = static_cast<Json::Int64>(p.id);
    obj["actor_client_id"] = p.actorClientId;
    Json::Value subjArr(Json::arrayValue);
    for (const auto &s : p.allowedSubjectAudiences)
        subjArr.append(s);
    obj["allowed_subject_audiences"] = subjArr;
    Json::Value tgtArr(Json::arrayValue);
    for (const auto &r : p.allowedTargetResources)
        tgtArr.append(r);
    obj["allowed_target_resources"] = tgtArr;
    obj["allowed_scopes"] = p.allowedScopes;
    obj["max_ttl_seconds"] = p.maxTtlSeconds;
    if (p.orgId.has_value())
        obj["org_id"] = *p.orgId;
    else
        obj["org_id"] = Json::Value(Json::nullValue);
    obj["delegation_mode"] = p.delegationMode;
    obj["enabled"] = p.enabled;
    obj["description"] = p.description;
    return obj;
}

bool allowInsecureResourceUriFromConfig()
{
    const auto &cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("auth") && cfg["auth"].isMember("allow_insecure_resource_uri") &&
      cfg["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return cfg["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

bool parsePolicyBody(const Json::Value &body, DelegationPolicy &out, std::string &err)
{
    if (!body.isObject())
    {
        err = "JSON object body required";
        return false;
    }
    if (!body.isMember("actor_client_id") || !body["actor_client_id"].isString() ||
        body["actor_client_id"].asString().empty())
    {
        err = "actor_client_id is required";
        return false;
    }
    out.actorClientId = body["actor_client_id"].asString();

    if (!body.isMember("allowed_subject_audiences") ||
        !body["allowed_subject_audiences"].isArray() ||
        body["allowed_subject_audiences"].empty())
    {
        err = "allowed_subject_audiences must be a non-empty array of strings";
        return false;
    }
    out.allowedSubjectAudiences.clear();
    for (const auto &item : body["allowed_subject_audiences"])
    {
        if (!item.isString() || item.asString().empty())
        {
            err = "allowed_subject_audiences entries must be non-empty strings";
            return false;
        }
        out.allowedSubjectAudiences.push_back(item.asString());
    }

    if (!body.isMember("allowed_target_resources") ||
        !body["allowed_target_resources"].isArray() ||
        body["allowed_target_resources"].empty())
    {
        err = "allowed_target_resources must be a non-empty array of absolute URIs";
        return false;
    }
    std::vector<std::string> rawTargets;
    for (const auto &item : body["allowed_target_resources"])
    {
        if (!item.isString() || item.asString().empty())
        {
            err = "allowed_target_resources entries must be non-empty URI strings";
            return false;
        }
        rawTargets.push_back(item.asString());
    }
    auto canon = fulla::oauth2::protocol::canonicalizeResourceIndicators(
      rawTargets, allowInsecureResourceUriFromConfig()
    );
    if (!canon.ok)
    {
        err = "invalid allowed_target_resources: " + canon.error;
        return false;
    }
    out.allowedTargetResources = std::move(canon.resources);

    if (!body.isMember("allowed_scopes") || !body["allowed_scopes"].isString() ||
        body["allowed_scopes"].asString().empty())
    {
        err = "allowed_scopes is required";
        return false;
    }
    out.allowedScopes = body["allowed_scopes"].asString();
    if (fulla::oauth2::protocol::hasOfflineAccessScope(out.allowedScopes))
    {
        err = "allowed_scopes must not include offline_access";
        return false;
    }

    out.maxTtlSeconds = static_cast<int32_t>(fulla::oauth2::protocol::kDefaultExchangeMaxTtlSeconds);
    if (body.isMember("max_ttl_seconds") && !body["max_ttl_seconds"].isNull())
    {
        if (!body["max_ttl_seconds"].isInt())
        {
            err = "max_ttl_seconds must be an integer";
            return false;
        }
        const int32_t ttl = body["max_ttl_seconds"].asInt();
        if (ttl <= 0 || ttl > fulla::oauth2::protocol::kMaxAllowedExchangeTtlSeconds)
        {
            err = "max_ttl_seconds must be between 1 and 3600";
            return false;
        }
        out.maxTtlSeconds = ttl;
    }

    out.orgId.reset();
    if (body.isMember("org_id") && !body["org_id"].isNull())
    {
        if (!body["org_id"].isInt() || body["org_id"].asInt() <= 0)
        {
            err = "org_id must be a positive integer or null";
            return false;
        }
        out.orgId = body["org_id"].asInt();
    }

    out.delegationMode = "delegation";
    if (body.isMember("delegation_mode") && !body["delegation_mode"].isNull())
    {
        if (!body["delegation_mode"].isString() || body["delegation_mode"].asString() != "delegation")
        {
            err = "delegation_mode must be 'delegation'";
            return false;
        }
    }

    out.enabled = true;
    if (body.isMember("enabled") && !body["enabled"].isNull())
    {
        if (!body["enabled"].isBool())
        {
            err = "enabled must be a boolean";
            return false;
        }
        out.enabled = body["enabled"].asBool();
    }

    out.description.clear();
    if (body.isMember("description") && !body["description"].isNull())
    {
        if (!body["description"].isString())
        {
            err = "description must be a string";
            return false;
        }
        out.description = body["description"].asString();
    }

    return true;
}

}  // namespace

::OAuth2Plugin *DelegationPolicyAdminController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<::OAuth2Plugin>();
}

void DelegationPolicyAdminController::initApiDocs()
{
    static std::once_flag flag;
    std::call_once(flag, &DelegationPolicyAdminController::initApiDocsImpl);
}

void DelegationPolicyAdminController::initApiDocsImpl()
{
    namespace openapi = ::fulla::drogon::observability::openapi;
    auto adminEp = [](
                     const char *path,
                     const char *method,
                     const char *summary,
                     const char *description,
                     std::vector<std::string> requiredScopes
                   ) {
        openapi::EndpointInfo ep;
        ep.path = path;
        ep.method = method;
        ep.summary = summary;
        ep.description = description;
        ep.tags = {"Admin"};
        ep.requiresAuth = true;
        ep.requiredScopes = std::move(requiredScopes);
        ep.impliedBy = {"admin"};
        return ep;
    };

    openapi::OpenApiGenerator::addEndpoint(adminEp(
      "/api/admin/delegation-policies",
      "GET",
      "List Token Exchange delegation policies",
      "List configured RFC 8693 explicit delegation policies.",
      {"clients:read"}
    ));
    openapi::OpenApiGenerator::addEndpoint(adminEp(
      "/api/admin/delegation-policies",
      "POST",
      "Create Token Exchange delegation policy",
      "Create an explicit RFC 8693 delegation policy for a confidential client.",
      {"clients:write"}
    ));
    openapi::OpenApiGenerator::addEndpoint(adminEp(
      "/api/admin/delegation-policies/{id}",
      "GET",
      "Get Token Exchange delegation policy",
      "Fetch a single RFC 8693 delegation policy by id.",
      {"clients:read"}
    ));
    openapi::OpenApiGenerator::addEndpoint(adminEp(
      "/api/admin/delegation-policies/{id}",
      "PUT",
      "Update Token Exchange delegation policy",
      "Update an existing RFC 8693 delegation policy.",
      {"clients:write"}
    ));
    openapi::OpenApiGenerator::addEndpoint(adminEp(
      "/api/admin/delegation-policies/{id}",
      "DELETE",
      "Delete Token Exchange delegation policy",
      "Delete an RFC 8693 delegation policy by id.",
      {"clients:write"}
    ));
}

void DelegationPolicyAdminController::listPolicies(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto cb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    auto *plugin = resolvePlugin();
    auto repo = plugin ? plugin->getDelegationPolicyRepository() : nullptr;
    if (!repo)
    {
        respondError(req, cb, "INTERNAL_ERROR", "Delegation policy repository unavailable");
        return;
    }
    std::optional<std::string> actorFilter;
    const std::string actorParam = req->getParameter("actor_client_id");
    if (!actorParam.empty())
        actorFilter = actorParam;

    repo->listPolicies(
      actorFilter,
      [req, cb](std::optional<std::vector<DelegationPolicy>> listOpt) {
          if (!listOpt)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to list delegation policies");
              return;
          }
          Json::Value resp(Json::objectValue);
          Json::Value items(Json::arrayValue);
          for (const auto &p : *listOpt)
              items.append(policyToJson(p));
          resp["policies"] = items;
          resp["total"] = static_cast<Json::UInt64>(listOpt->size());
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(resp));
      }
    );
}

void DelegationPolicyAdminController::createPolicy(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    auto cb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    auto jsonBody = req->getJsonObject();
    if (!jsonBody)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "Invalid JSON body");
        return;
    }
    DelegationPolicy policy;
    std::string err;
    if (!parsePolicyBody(*jsonBody, policy, err))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "createDelegationPolicy: " + err);
        return;
    }
    auto *plugin = resolvePlugin();
    auto repo = plugin ? plugin->getDelegationPolicyRepository() : nullptr;
    if (!repo)
    {
        respondError(req, cb, "INTERNAL_ERROR", "Delegation policy repository unavailable");
        return;
    }
    auto auditSink = plugin ? plugin->getAuditSink() : nullptr;
    const std::string actorId = resolveAdminActorId(req);
    repo->createPolicy(
      policy,
      [req, cb, auditSink, actorId](std::optional<DelegationPolicy> created) {
          if (!created)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to create delegation policy");
              return;
          }
          ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
            auditSink,
            ae::kDelegationPolicyCreated,
            "success",
            req,
            actorId,
            "delegation_policy",
            std::to_string(created->id),
            policyAuditDetails(*created)
          );
          auto resp = ::drogon::HttpResponse::newHttpJsonResponse(policyToJson(*created));
          resp->setStatusCode(::drogon::k201Created);
          (*cb)(resp);
      }
    );
}

void DelegationPolicyAdminController::getPolicy(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &id
)
{
    auto cb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    int64_t policyId = 0;
    if (!parsePositiveId(id, policyId))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "Invalid delegation policy id");
        return;
    }
    auto *plugin = resolvePlugin();
    auto repo = plugin ? plugin->getDelegationPolicyRepository() : nullptr;
    if (!repo)
    {
        respondError(req, cb, "INTERNAL_ERROR", "Delegation policy repository unavailable");
        return;
    }
    repo->getPolicyChecked(
      policyId,
      [req, cb](IDelegationPolicyRepository::PolicyResult res) {
          if (res.status == IDelegationPolicyRepository::RepoStatus::StorageError)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to load delegation policy");
              return;
          }
          if (res.status != IDelegationPolicyRepository::RepoStatus::Ok || !res.policy)
          {
              respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Delegation policy not found");
              return;
          }
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(policyToJson(*res.policy)));
      }
    );
}

void DelegationPolicyAdminController::updatePolicy(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &id
)
{
    auto cb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    int64_t policyId = 0;
    if (!parsePositiveId(id, policyId))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "Invalid delegation policy id");
        return;
    }
    auto jsonBody = req->getJsonObject();
    if (!jsonBody)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "Invalid JSON body");
        return;
    }
    DelegationPolicy policy;
    std::string err;
    if (!parsePolicyBody(*jsonBody, policy, err))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "updateDelegationPolicy: " + err);
        return;
    }
    policy.id = policyId;

    auto *plugin = resolvePlugin();
    auto repo = plugin ? plugin->getDelegationPolicyRepository() : nullptr;
    if (!repo)
    {
        respondError(req, cb, "INTERNAL_ERROR", "Delegation policy repository unavailable");
        return;
    }
    auto auditSink = plugin ? plugin->getAuditSink() : nullptr;
    const std::string actorId = resolveAdminActorId(req);
    repo->updatePolicyChecked(
      policy,
      [req, cb, auditSink, actorId](IDelegationPolicyRepository::PolicyResult res) {
          if (res.status == IDelegationPolicyRepository::RepoStatus::StorageError)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to update delegation policy");
              return;
          }
          if (res.status != IDelegationPolicyRepository::RepoStatus::Ok || !res.policy)
          {
              respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Delegation policy not found");
              return;
          }
          ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
            auditSink,
            ae::kDelegationPolicyUpdated,
            "success",
            req,
            actorId,
            "delegation_policy",
            std::to_string(res.policy->id),
            policyAuditDetails(*res.policy)
          );
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(policyToJson(*res.policy)));
      }
    );
}

void DelegationPolicyAdminController::deletePolicy(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &id
)
{
    auto cb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));
    int64_t policyId = 0;
    if (!parsePositiveId(id, policyId))
    {
        respondError(req, cb, "VALIDATION_FORMAT_ERROR", "Invalid delegation policy id");
        return;
    }
    auto *plugin = resolvePlugin();
    auto repo = plugin ? plugin->getDelegationPolicyRepository() : nullptr;
    if (!repo)
    {
        respondError(req, cb, "INTERNAL_ERROR", "Delegation policy repository unavailable");
        return;
    }
    auto auditSink = plugin ? plugin->getAuditSink() : nullptr;
    const std::string actorId = resolveAdminActorId(req);
    repo->deletePolicyChecked(
      policyId,
      [req, cb, auditSink, actorId, policyId](IDelegationPolicyRepository::RepoStatus status) {
          if (status == IDelegationPolicyRepository::RepoStatus::StorageError)
          {
              respondError(req, cb, "DB_QUERY_ERROR", "Failed to delete delegation policy");
              return;
          }
          if (status != IDelegationPolicyRepository::RepoStatus::Ok)
          {
              respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "Delegation policy not found");
              return;
          }
          Json::Value details(Json::objectValue);
          details["policy_id"] = static_cast<Json::Int64>(policyId);
          ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
            auditSink,
            ae::kDelegationPolicyDeleted,
            "success",
            req,
            actorId,
            "delegation_policy",
            std::to_string(policyId),
            details
          );
          Json::Value resp(Json::objectValue);
          resp["status"] = "deleted";
          (*cb)(::drogon::HttpResponse::newHttpJsonResponse(resp));
      }
    );
}

}  // namespace fulla::drogon::controllers
