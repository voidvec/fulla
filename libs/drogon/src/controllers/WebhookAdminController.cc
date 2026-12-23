#include <fulla/drogon/controllers/WebhookAdminController.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/identity/IWebhookRepository.h>
#include <fulla/identity/WebhookDeliveryService.h>

#include <json/json.h>

#include <cctype>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace fulla::drogon::controllers
{

namespace
{
namespace openapi = ::fulla::drogon::observability::openapi;
using Record = fulla::identity::WebhookSubscriptionRecord;
using Service = fulla::identity::WebhookDeliveryService;
using Callback = std::function<void(const ::drogon::HttpResponsePtr &)>;
using SharedCb = std::shared_ptr<Callback>;

constexpr size_t kMaxDescriptionLen = 256;

openapi::EndpointInfo webhookEp(
  const char *path,
  const char *method,
  const char *summary,
  const char *description,
  std::vector<std::string> requiredScopes)
{
    openapi::EndpointInfo ep;
    ep.path = path;
    ep.method = method;
    ep.summary = summary;
    ep.description = description;
    ep.tags = {"Admin", "Webhooks"};
    ep.requiresAuth = true;
    ep.requiredScopes = std::move(requiredScopes);
    ep.impliedBy = {"admin"};
    return ep;
}

SharedCb makeShared(Callback &&cb)
{
    return std::make_shared<Callback>(std::move(cb));
}

void respondError(const ::drogon::HttpRequestPtr &req,
                  const SharedCb &cb,
                  const std::string &code,
                  const std::string &detail)
{
    fulla::common::error::ErrorResponder::respond(
      req, [cb](const ::drogon::HttpResponsePtr &resp) { (*cb)(resp); }, code, detail);
}

void respondJson(const SharedCb &cb, const Json::Value &json, ::drogon::HttpStatusCode status)
{
    auto resp = ::drogon::HttpResponse::newHttpJsonResponse(json);
    resp->setStatusCode(status);
    (*cb)(resp);
}

// Public view of a subscription: signing secret is never echoed here.
Json::Value toPublicJson(const Record &record)
{
    Json::Value json(Json::objectValue);
    json["id"] = record.id;
    json["endpoint_url"] = record.endpointUrl;
    json["secret_set"] = !record.secret.empty();
    Json::Value eventsArr(Json::arrayValue);
    for (const auto &ev : record.events)
    {
        eventsArr.append(ev);
    }
    json["events"] = eventsArr;
    json["description"] = record.description;
    json["enabled"] = record.enabled;
    if (!record.createdAt.empty())
    {
        json["created_at"] = record.createdAt;
    }
    if (!record.updatedAt.empty())
    {
        json["updated_at"] = record.updatedAt;
    }
    return json;
}

bool parseWebhookId(const std::string &raw, int32_t &outId)
{
    if (raw.empty())
    {
        return false;
    }
    for (unsigned char c : raw)
    {
        if (!std::isdigit(c))
        {
            return false;
        }
    }
    try
    {
        const long long parsed = std::stoll(raw);
        if (parsed <= 0 || parsed > (std::numeric_limits<int32_t>::max)())
        {
            return false;
        }
        outId = static_cast<int32_t>(parsed);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

struct ParsedWebhookPatch
{
    std::string endpointUrl;
    std::optional<std::vector<std::string>> events;
    std::optional<std::string> description;
    std::optional<bool> enabled;
};

std::string parseBody(const ::drogon::HttpRequestPtr &req,
                      const Service &service,
                      ParsedWebhookPatch &out,
                      std::string &detail)
{
    auto json = req->getJsonObject();
    if (!json || !json->isObject())
    {
        detail = "body must be a JSON object";
        return "VALIDATION_MISSING_REQUIRED_FIELD";
    }

    out.endpointUrl = json->get("endpoint_url", "").asString();
    if (!service.validateEndpointForRegistration(out.endpointUrl, detail))
    {
        return out.endpointUrl.empty() ? "VALIDATION_MISSING_REQUIRED_FIELD"
                                       : "VALIDATION_FORMAT_ERROR";
    }

    if (json->isMember("events") && !(*json)["events"].isNull())
    {
        const Json::Value &evNode = (*json)["events"];
        if (!evNode.isArray())
        {
            detail = "events must be an array of audit event names";
            return "VALIDATION_FORMAT_ERROR";
        }
        std::vector<std::string> rawEvents;
        rawEvents.reserve(evNode.size());
        for (const auto &item : evNode)
        {
            if (!item.isString())
            {
                detail = "events entries must be strings";
                return "VALIDATION_FORMAT_ERROR";
            }
            rawEvents.push_back(item.asString());
        }
        std::string invalidEvent;
        if (!Service::validateEvents(rawEvents, invalidEvent))
        {
            detail = "unknown audit event in events filter: " + invalidEvent;
            return "VALIDATION_FORMAT_ERROR";
        }
        out.events = Service::normalizeEvents(rawEvents);
    }

    if (json->isMember("description") && !(*json)["description"].isNull())
    {
        if (!(*json)["description"].isString())
        {
            detail = "description must be a string";
            return "VALIDATION_FORMAT_ERROR";
        }
        std::string desc = (*json)["description"].asString();
        if (desc.size() > kMaxDescriptionLen)
        {
            detail = "description exceeds maximum length of 256 characters";
            return "VALIDATION_FORMAT_ERROR";
        }
        out.description = std::move(desc);
    }

    if (json->isMember("enabled") && !(*json)["enabled"].isNull())
    {
        if (!(*json)["enabled"].isBool())
        {
            detail = "enabled must be a boolean";
            return "VALIDATION_FORMAT_ERROR";
        }
        out.enabled = (*json)["enabled"].asBool();
    }

    return "";
}

std::string mutationCode(const std::string &token)
{
    if (token == "not_found")
    {
        return "VALIDATION_RESOURCE_NOT_FOUND";
    }
    return "DB_QUERY_ERROR";
}
}  // namespace

void WebhookAdminController::initApiDocs()
{
    static std::once_flag docsOnce;
    std::call_once(docsOnce, [] { initApiDocsImpl(); });
}

void WebhookAdminController::initApiDocsImpl()
{
    const char *desc =
      "P2-2b webhook subscriptions for audit events. Endpoint URLs require "
      "https:// (non-private targets unless explicitly enabled); event filters "
      "validate against audit_events::kAllEvents (empty array subscribes to "
      "all events). HMAC-SHA256 secrets are server-generated and returned in "
      "plaintext only on create and rotate-secret.";
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks", "GET", "List Webhook Subscriptions",
                desc, {"webhooks:read"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "GET", "Get Webhook Subscription",
                desc, {"webhooks:read"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks", "POST", "Create Webhook Subscription",
                desc, {"webhooks:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "PUT", "Update Webhook Subscription",
                desc, {"webhooks:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}/rotate-secret", "POST",
                "Rotate Webhook Secret", desc, {"webhooks:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "DELETE", "Delete Webhook Subscription",
                desc, {"webhooks:write"}));
}

void WebhookAdminController::list(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    service_->repository()->listAll([req, sharedCb](bool ok, std::vector<Record> records) {
        if (!ok)
        {
            respondError(req, sharedCb, "DB_QUERY_ERROR", "list webhook subscriptions failed");
            return;
        }
        Json::Value json(Json::objectValue);
        json["status"] = "success";
        Json::Value arr(Json::arrayValue);
        for (const auto &record : records)
        {
            arr.append(toPublicJson(record));
        }
        json["webhooks"] = arr;
        json["total"] = static_cast<Json::Int64>(records.size());
        respondJson(sharedCb, json, ::drogon::k200OK);
    });
}

void WebhookAdminController::getOne(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &webhookId)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    int32_t id = 0;
    if (!parseWebhookId(webhookId, id))
    {
        respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR",
                     "webhookId must be a positive integer");
        return;
    }
    service_->repository()->findById(
      id,
      [req, sharedCb](bool ok, std::optional<Record> record) {
          if (!ok)
          {
              respondError(req, sharedCb, "DB_QUERY_ERROR", "fetch webhook subscription failed");
              return;
          }
          if (!record)
          {
              respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
                           "webhook subscription not found");
              return;
          }
          respondJson(sharedCb, toPublicJson(*record), ::drogon::k200OK);
      });
}

void WebhookAdminController::create(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository() || !service_->crypto())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    ParsedWebhookPatch patch;
    std::string detail;
    if (const auto code = parseBody(req, *service_, patch, detail); !code.empty())
    {
        respondError(req, sharedCb, code, detail);
        return;
    }
    Record record;
    record.endpointUrl = std::move(patch.endpointUrl);
    record.events = patch.events.value_or(std::vector<std::string>{});
    record.description = patch.description.value_or("");
    record.enabled = patch.enabled.value_or(true);
    record.secret = Service::generateSecret(*service_->crypto());
    if (record.secret.empty())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "failed to generate webhook secret");
        return;
    }

    auto service = service_;
    service->repository()->insertSubscription(
      record,
      [req, sharedCb, service](bool ok, const std::string &error, std::optional<Record> inserted) {
          if (!ok || !inserted)
          {
              respondError(req, sharedCb, mutationCode(error),
                           "create webhook subscription: " + error);
              return;
          }
          service->refreshSubscriptions([req, sharedCb, inserted = *inserted]() {
              if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
              {
                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                    plugin->getAuditSink(),
                    ::fulla::common::observability::audit_events::kWebhookCreated,
                    "success", req, "", "webhook", std::to_string(inserted.id));
              }
              Json::Value json = toPublicJson(inserted);
              // Plaintext secret is returned once at creation time.
              json["secret"] = inserted.secret;
              respondJson(sharedCb, json, ::drogon::k201Created);
          });
      });
}

void WebhookAdminController::update(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &webhookId)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    int32_t id = 0;
    if (!parseWebhookId(webhookId, id))
    {
        respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR",
                     "webhookId must be a positive integer");
        return;
    }
    ParsedWebhookPatch patch;
    std::string detail;
    if (const auto code = parseBody(req, *service_, patch, detail); !code.empty())
    {
        respondError(req, sharedCb, code, detail);
        return;
    }

    auto service = service_;
    // Safe partial PUT: resolve existing row so omitted events/enabled/description
    // never silently reset to wildcard [] or re-enable a disabled subscription.
    service->repository()->findById(
      id,
      [req, sharedCb, service, id, patch = std::move(patch)](
        bool findOk, std::optional<Record> existing) mutable {
          if (!findOk)
          {
              respondError(req, sharedCb, "DB_QUERY_ERROR", "update webhook subscription failed");
              return;
          }
          if (!existing)
          {
              respondError(req, sharedCb, "VALIDATION_RESOURCE_NOT_FOUND",
                           "webhook subscription not found");
              return;
          }
          Record merged = *existing;
          merged.endpointUrl = std::move(patch.endpointUrl);
          if (patch.events.has_value())
          {
              merged.events = std::move(*patch.events);
          }
          if (patch.description.has_value())
          {
              merged.description = std::move(*patch.description);
          }
          if (patch.enabled.has_value())
          {
              merged.enabled = *patch.enabled;
          }
          service->repository()->updateSubscription(
            id,
            merged,
            [req, sharedCb, service](bool ok, const std::string &error, std::optional<Record> updated) {
                if (!ok || !updated)
                {
                    respondError(req, sharedCb, mutationCode(error),
                                 "update webhook subscription: " + error);
                    return;
                }
                service->refreshSubscriptions([req, sharedCb, updated = *updated]() {
                    if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
                    {
                        ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                          plugin->getAuditSink(),
                          ::fulla::common::observability::audit_events::kWebhookUpdated,
                          "success", req, "", "webhook", std::to_string(updated.id));
                    }
                    respondJson(sharedCb, toPublicJson(updated), ::drogon::k200OK);
                });
            });
      });
}

void WebhookAdminController::rotateSecret(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &webhookId)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository() || !service_->crypto())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    int32_t id = 0;
    if (!parseWebhookId(webhookId, id))
    {
        respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR",
                     "webhookId must be a positive integer");
        return;
    }
    const std::string newSecret = Service::generateSecret(*service_->crypto());
    if (newSecret.empty())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR", "failed to generate webhook secret");
        return;
    }

    auto service = service_;
    service->repository()->updateSecret(
      id,
      newSecret,
      [req, sharedCb, service, id, newSecret](
        bool ok, const std::string &error, std::optional<Record>) {
          if (!ok)
          {
              respondError(req, sharedCb, mutationCode(error),
                           "rotate webhook secret: " + error);
              return;
          }
          service->refreshSubscriptions([req, sharedCb, id, newSecret]() {
              if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
              {
                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                    plugin->getAuditSink(),
                    ::fulla::common::observability::audit_events::kWebhookSecretRotated,
                    "success", req, "", "webhook", std::to_string(id));
              }
              Json::Value json(Json::objectValue);
              json["status"] = "success";
              json["id"] = id;
              // Plaintext secret is returned once on rotation.
              json["secret"] = newSecret;
              respondJson(sharedCb, json, ::drogon::k200OK);
          });
      });
}

void WebhookAdminController::remove(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback,
  const std::string &webhookId)
{
    auto sharedCb = makeShared(std::move(callback));
    if (!service_ || !service_->repository())
    {
        respondError(req, sharedCb, "INTERNAL_ERROR",
                     "webhook service unavailable (postgres storage required)");
        return;
    }
    int32_t id = 0;
    if (!parseWebhookId(webhookId, id))
    {
        respondError(req, sharedCb, "VALIDATION_FORMAT_ERROR",
                     "webhookId must be a positive integer");
        return;
    }

    auto service = service_;
    service->repository()->deleteById(
      id,
      [req, sharedCb, service, id](bool ok, const std::string &error, std::optional<Record>) {
          if (!ok)
          {
              respondError(req, sharedCb, mutationCode(error),
                           "delete webhook subscription: " + error);
              return;
          }
          service->refreshSubscriptions([req, sharedCb, id]() {
              if (auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>(); plugin != nullptr)
              {
                  ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
                    plugin->getAuditSink(),
                    ::fulla::common::observability::audit_events::kWebhookDeleted,
                    "success", req, "", "webhook", std::to_string(id));
              }
              Json::Value json(Json::objectValue);
              json["status"] = "success";
              json["id"] = id;
              respondJson(sharedCb, json, ::drogon::k200OK);
          });
      });
}

}  // namespace fulla::drogon::controllers
