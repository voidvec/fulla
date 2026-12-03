#include <fulla/drogon/controllers/ScimController.h>
#include "../UserReadCache.h"

#include <fulla/drogon/error/RequestId.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/identity/ScimSchema.h>
#include <fulla/identity/ScimService.h>

#include <drogon/drogon.h>
#include <json/json.h>

#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fulla::drogon::controllers
{

namespace
{

namespace openapi = ::fulla::drogon::observability::openapi;
using Callback = std::function<void(const ::drogon::HttpResponsePtr &)>;
using SharedCb = std::shared_ptr<Callback>;

constexpr char kScimContentType[] = "application/scim+json; charset=utf-8";

openapi::EndpointInfo scimEp(const char *path,
                             const char *method,
                             const char *summary,
                             const char *description,
                             bool requiresAuth,
                             std::vector<std::string> requiredScopes,
                             std::vector<std::string> impliedBy)
{
    openapi::EndpointInfo ep;
    ep.path = path;
    ep.method = method;
    ep.summary = summary;
    ep.description = description;
    ep.tags = {"SCIM"};
    ep.requiresAuth = requiresAuth;
    ep.requiredScopes = std::move(requiredScopes);
    ep.impliedBy = std::move(impliedBy);
    return ep;
}

SharedCb makeShared(Callback &&cb)
{
    return std::make_shared<Callback>(std::move(cb));
}

::drogon::HttpResponsePtr buildScimResponse(int statusCode,
                                            const Json::Value &body,
                                            const std::string &location = "",
                                            bool noContent = false)
{
    auto resp = ::drogon::HttpResponse::newHttpResponse();
    resp->setStatusCode(static_cast<::drogon::HttpStatusCode>(statusCode));
    if (!location.empty())
    {
        resp->addHeader("Location", location);
    }
    if (!noContent)
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        resp->setBody(Json::writeString(writer, body));
        resp->setContentTypeString(kScimContentType);
    }
    return resp;
}

void sendResult(const SharedCb &cb, const fulla::identity::ScimHttpResult &res)
{
    (*cb)(buildScimResponse(res.statusCode, res.body, res.location, res.noContent));
}

void sendScimError(const SharedCb &cb,
                   int status,
                   const std::string &detail,
                   const std::string &scimType = "")
{
    (*cb)(buildScimResponse(status, fulla::identity::ScimSchema::serializeError(status, detail,
                                                                                scimType)));
}

std::string resolveBaseUrl(const ::drogon::HttpRequestPtr &req)
{
    if (auto *plugin = ::drogon::app().getPlugin<OAuth2Plugin>())
    {
        const std::string issuer = plugin->getIssuer();
        if (!issuer.empty())
        {
            return issuer;
        }
    }
    const std::string host = req->getHeader("Host");
    if (!host.empty())
    {
        const std::string proto = req->getHeader("X-Forwarded-Proto");
        return (proto.empty() ? "http" : proto) + "://" + host;
    }
    return "http://localhost:5555";
}

// Parse request body JSON regardless of whether Content-Type is
// `application/scim+json` or `application/json`.
bool parseScimBody(const ::drogon::HttpRequestPtr &req, Json::Value &out, std::string &errOut)
{
    if (auto obj = req->getJsonObject())
    {
        out = *obj;
        return true;
    }
    const std::string_view raw = req->getBody();
    if (raw.empty())
    {
        errOut = "Request body is empty";
        return false;
    }
    Json::CharReaderBuilder builder;
    std::string errs;
    std::istringstream iss{std::string(raw)};
    if (!Json::parseFromStream(builder, iss, &out, &errs))
    {
        errOut = "Invalid JSON body: " + errs;
        return false;
    }
    return true;
}

int parseIntQueryParam(const ::drogon::HttpRequestPtr &req, const char *name, int defaultVal)
{
    const std::string raw = req->getParameter(name);
    if (raw.empty())
    {
        return defaultVal;
    }
    try
    {
        return std::stoi(raw);
    }
    catch (...)
    {
        return defaultVal;
    }
}

fulla::identity::ScimActorContext extractActor(const ::drogon::HttpRequestPtr &req)
{
    fulla::identity::ScimActorContext actor;
    actor.ip = req->peerAddr().toIp();
    actor.userAgent = req->getHeader("User-Agent");
    actor.requestId = fulla::common::error::RequestId::resolve(req);
    auto attrs = req->getAttributes();
    if (attrs)
    {
        if (attrs->find("userId"))
        {
            const std::string uid = attrs->get<std::string>("userId");
            if (uid.rfind("client:", 0) == 0)
            {
                actor.actorType = "client";
                actor.actorId = uid.substr(7);
            }
            else
            {
                actor.actorType = "user";
                actor.actorId = uid;
            }
        }
        else if (attrs->find("clientId"))
        {
            actor.actorType = "client";
            actor.actorId = attrs->get<std::string>("clientId");
        }
    }
    return actor;
}

}  // namespace

void ScimController::initApiDocs()
{
    static std::once_flag once;
    std::call_once(once, &ScimController::initApiDocsImpl);
}

void ScimController::invalidateUserCache(int32_t internalUserId, const std::string &publicSub)
{
    fulla::drogon::UserCacheInvalidator::instance().invalidateUser(
      std::to_string(internalUserId), publicSub);
}

void ScimController::initApiDocsImpl()
{
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/ServiceProviderConfig", "GET", "SCIM Service Provider Config",
             "RFC 7644 Section 4 service provider configuration metadata", false, {}, {}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/ResourceTypes", "GET", "SCIM Resource Types",
             "RFC 7644 Section 4 supported SCIM resource types (User, Group)", false, {}, {}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Schemas", "GET", "SCIM Schemas",
             "RFC 7644 Section 4 supported SCIM 2.0 core schemas", false, {}, {}));

    // Users
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users", "GET", "List SCIM Users",
             "List and filter SCIM 2.0 User resources", true, {"scim:read"},
             {"admin", "scim:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users", "POST", "Create SCIM User",
             "Provision a new user via SCIM 2.0 (Joiner)", true, {"scim:write"}, {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users/{id}", "GET", "Get SCIM User",
             "Retrieve a SCIM 2.0 User resource by public subject UUID", true, {"scim:read"},
             {"admin", "scim:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users/{id}", "PUT", "Replace SCIM User",
             "Replace a SCIM 2.0 User resource (Mover/Leaver)", true, {"scim:write"}, {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users/{id}", "PATCH", "Patch SCIM User",
             "Apply RFC 7644 PatchOp operations to a SCIM 2.0 User (Mover/Leaver)", true,
             {"scim:write"}, {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Users/{id}", "DELETE", "Delete SCIM User",
             "Soft-delete a SCIM 2.0 User and revoke active tokens/sessions (Leaver)", true,
             {"scim:write"}, {"admin"}));

    // Groups
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups", "GET", "List SCIM Groups",
             "List and filter SCIM 2.0 Group resources", true, {"scim:read"},
             {"admin", "scim:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups", "POST", "Create SCIM Group",
             "Create a new SCIM 2.0 Group resource", true, {"scim:write"}, {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups/{id}", "GET", "Get SCIM Group",
             "Retrieve a SCIM 2.0 Group resource by public UUID", true, {"scim:read"},
             {"admin", "scim:write"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups/{id}", "PUT", "Replace SCIM Group",
             "Replace a SCIM 2.0 Group resource and its members", true, {"scim:write"},
             {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups/{id}", "PATCH", "Patch SCIM Group",
             "Apply RFC 7644 PatchOp operations to a SCIM 2.0 Group", true, {"scim:write"},
             {"admin"}));
    openapi::OpenApiGenerator::addEndpoint(
      scimEp("/scim/v2/Groups/{id}", "DELETE", "Delete SCIM Group",
             "Delete a SCIM 2.0 Group resource", true, {"scim:write"}, {"admin"}));
}

void ScimController::serviceProviderConfig(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    callback(buildScimResponse(
      200, fulla::identity::ScimSchema::buildServiceProviderConfig(resolveBaseUrl(req))));
}

void ScimController::resourceTypes(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    callback(buildScimResponse(
      200, fulla::identity::ScimSchema::buildResourceTypes(resolveBaseUrl(req))));
}

void ScimController::schemas(const ::drogon::HttpRequestPtr & /*req*/, Callback &&callback)
{
    callback(buildScimResponse(200, fulla::identity::ScimSchema::buildSchemas()));
}

void ScimController::listUsers(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    const std::string filter = req->getParameter("filter");
    const int startIndex = parseIntQueryParam(req, "startIndex", 1);
    const int count = parseIntQueryParam(req, "count", 100);
    service_->listUsers(filter, startIndex, count, resolveBaseUrl(req),
                        [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::createUser(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->createUser(body, resolveBaseUrl(req), extractActor(req),
                         [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::getUser(const ::drogon::HttpRequestPtr &req,
                             Callback &&callback,
                             const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    service_->getUser(id, resolveBaseUrl(req),
                      [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::replaceUser(const ::drogon::HttpRequestPtr &req,
                                 Callback &&callback,
                                 const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->replaceUser(id, body, resolveBaseUrl(req), extractActor(req),
                          [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::patchUser(const ::drogon::HttpRequestPtr &req,
                               Callback &&callback,
                               const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->patchUser(id, body, resolveBaseUrl(req), extractActor(req),
                        [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::deleteUser(const ::drogon::HttpRequestPtr &req,
                                Callback &&callback,
                                const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    service_->deleteUser(id, extractActor(req),
                         [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::listGroups(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    const std::string filter = req->getParameter("filter");
    const int startIndex = parseIntQueryParam(req, "startIndex", 1);
    const int count = parseIntQueryParam(req, "count", 100);
    service_->listGroups(filter, startIndex, count, resolveBaseUrl(req),
                         [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::createGroup(const ::drogon::HttpRequestPtr &req, Callback &&callback)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->createGroup(body, resolveBaseUrl(req), extractActor(req),
                          [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::getGroup(const ::drogon::HttpRequestPtr &req,
                              Callback &&callback,
                              const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    service_->getGroup(id, resolveBaseUrl(req),
                       [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::replaceGroup(const ::drogon::HttpRequestPtr &req,
                                  Callback &&callback,
                                  const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->replaceGroup(id, body, resolveBaseUrl(req), extractActor(req),
                           [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::patchGroup(const ::drogon::HttpRequestPtr &req,
                                Callback &&callback,
                                const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    Json::Value body;
    std::string parseErr;
    if (!parseScimBody(req, body, parseErr))
    {
        sendScimError(cb, 400, parseErr, "invalidSyntax");
        return;
    }
    service_->patchGroup(id, body, resolveBaseUrl(req), extractActor(req),
                         [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

void ScimController::deleteGroup(const ::drogon::HttpRequestPtr &req,
                                 Callback &&callback,
                                 const std::string &id)
{
    auto cb = makeShared(std::move(callback));
    if (!service_)
    {
        sendScimError(cb, 503, "SCIM service is not available");
        return;
    }
    service_->deleteGroup(id, extractActor(req),
                          [cb](fulla::identity::ScimHttpResult res) { sendResult(cb, res); });
}

}  // namespace fulla::drogon::controllers
