#include <fulla/drogon/controllers/WebhookAdminController.h>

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

std::string parseBody(const ::drogon::HttpRequestPtr &req, Record &out, std::string &detail)
{
    auto json = req->getJsonObject();
    if (!json || !json->isObject())
    {
        detail = "body must be a JSON object";
        return "VALIDATION_MISSING_REQUIRED_FIELD";
    }

    out.endpointUrl = json->get("endpoint_url", "").asString();
    if (!Service::validateEndpointUrl(out.endpointUrl, detail))
    {
        return out.endpointUrl.empty() ? "VALIDATION_MISSING_REQUIRED_FIELD"
                                       : "VALIDATION_FORMAT_ERROR";
    }

    std::vector<std::string> rawEvents;
    if (json->isMember("events") && !(*json)["events"].isNull())
    {
        const Json::Value &evNode = (*json)["events"];
        if (!evNode.isArray())
        {
            detail = "events must be an array of audit event names";
            return "VALIDATION_FORMAT_ERROR";
        }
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
    }
    out.events = Service::normalizeEvents(rawEvents);

    if (json->isMember("description") && !(*json)["description"].isNull())
    {
        if (!(*json)["description"].isString())
        {
            detail = "description must be a string";
            return "VALIDATION_FORMAT_ERROR";
        }
        out.description = (*json)["description"].asString();
        if (out.description.size() > kMaxDescriptionLen)
        {
            detail = "description exceeds maximum length of 256 characters";
            return "VALIDATION_FORMAT_ERROR";
        }
    }

    out.enabled = json->get("enabled", true).asBool();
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
      "https://; event filters validate against audit_events::kAllEvents "
      "(empty array subscribes to all events). HMAC-SHA256 secrets are "
      "server-generated and returned in plaintext only on create and "
      "rotate-secret.";
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks", "GET", "List Webhook Subscriptions",
                desc, {"roles:read"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "GET", "Get Webhook Subscription",
                desc, {"roles:read"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks", "POST", "Create Webhook Subscription",
                desc, {"roles:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "PUT", "Update Webhook Subscription",
                desc, {"roles:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}/rotate-secret", "POST",
                "Rotate Webhook Secret", desc, {"roles:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      webhookEp("/api/admin/webhooks/{webhookId}", "DELETE", "Delete Webhook Subscription",
                desc, {"roles:write"}));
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
    service_->repository()->listAll([sharedCb](std::vector<Record> records) {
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
      [req, sharedCb](std::optional<Record> record) {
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
    Record record;
    std::string detail;
    if (const auto code = parseBody(req, record, detail); !code.empty())
    {
        respondError(req, sharedCb, code, detail);
        return;
    }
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
          service->refreshSubscriptions([sharedCb, inserted = *inserted]() {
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
    Record record;
    std::string detail;
    if (const auto code = parseBody(req, record, detail); !code.empty())
    {
        respondError(req, sharedCb, code, detail);
        return;
    }

    auto service = service_;
    service->repository()->updateSubscription(
      id,
      record,
      [req, sharedCb, service](bool ok, const std::string &error, std::optional<Record> updated) {
          if (!ok || !updated)
          {
              respondError(req, sharedCb, mutationCode(error),
                           "update webhook subscription: " + error);
              return;
          }
          service->refreshSubscriptions([sharedCb, updated = *updated]() {
              respondJson(sharedCb, toPublicJson(updated), ::drogon::k200OK);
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
          service->refreshSubscriptions([sharedCb, id, newSecret]() {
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
          service->refreshSubscriptions([sharedCb, id]() {
              Json::Value json(Json::objectValue);
              json["status"] = "success";
              json["id"] = id;
              respondJson(sharedCb, json, ::drogon::k200OK);
          });
      });
}

}  // namespace fulla::drogon::controllers
