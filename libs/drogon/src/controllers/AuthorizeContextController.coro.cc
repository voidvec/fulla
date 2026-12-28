// CR-3.4 (W1): Coroutine implementation of AuthorizeContextController::context.
// Dispatched via fulla::drogon::coro::dispatchCoro when
// CoroSwitch::isMigratedRoutesEnabled() is true; shares findActiveClient and
// ClientOwnersRepository with the frozen callback twin so arch-guard R4b
// stays unchanged.

#include <fulla/drogon/controllers/AuthorizeContextController.h>
#include <fulla/drogon/coro/AwaitCb.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/storage/postgres/ClientOwnersRepository.h>

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpResponse.h>
#include <json/json.h>

#include <functional>
#include <string>
#include <utility>

namespace fulla::drogon::controllers
{

namespace
{

::drogon::HttpResponsePtr buildEnvelopeError(
  const ::drogon::HttpRequestPtr &req,
  std::string code,
  std::string detailForLog = ""
)
{
    ::drogon::HttpResponsePtr out;
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [&out](const ::drogon::HttpResponsePtr &r) { out = r; },
      std::move(code),
      std::move(detailForLog)
    );
    return out;
}

::drogon::HttpResponsePtr makeDegradedResponse(const std::string &clientId)
{
    Json::Value json;
    json["client_name"] = clientId;
    return ::drogon::HttpResponse::newHttpJsonResponse(json);
}

}  // namespace

::drogon::Task<::drogon::HttpResponsePtr> AuthorizeContextController::contextCoro(
  const ::drogon::HttpRequestPtr &req
)
{
    using fulla::drogon::coro::await_cb;

    const std::string clientId = req->getParameter("client_id");
    if (clientId.empty())
    {
        co_return buildEnvelopeError(
          req, "VALIDATION_MISSING_REQUIRED_FIELD", "authorize-context: client_id is required"
        );
    }

    auto *plugin = resolvePlugin();
    if (!plugin)
    {
        co_return buildEnvelopeError(
          req, "INTERNAL_ERROR", "authorize-context: OAuth2 Plugin not loaded"
        );
    }

    // Memory-mode guard: db_clients is empty in memory deployments and
    // getDbClient() aborts there in Debug builds.
    if (plugin->getStorageType() == "memory")
    {
        co_return makeDegradedResponse(clientId);
    }

    ::drogon::orm::DbClientPtr db;
    try
    {
        db = ::drogon::app().getDbClient();
    }
    catch (...)
    {
        db = nullptr;
    }
    if (!db)
    {
        co_return makeDegradedResponse(clientId);
    }

    // Hop 1: look up active client via shared helper (single Mapper site).
    ActiveClientLookup client;
    try
    {
        client = co_await await_cb<ActiveClientLookup>(
          [db, clientId](std::function<void(ActiveClientLookup)> &&cb) {
              findActiveClient(db, clientId, std::move(cb));
          }
        );
    }
    catch (...)
    {
        co_return makeDegradedResponse(clientId);
    }

    if (client.dbError)
    {
        co_return makeDegradedResponse(clientId);
    }
    if (!client.found)
    {
        co_return buildEnvelopeError(
          req, "VALIDATION_RESOURCE_NOT_FOUND", "authorize-context: unknown client"
        );
    }

    Json::Value json;
    json["client_name"] = !client.name.empty() ? client.name : clientId;
    if (!client.logoUri.empty())
    {
        json["logo_uri"] = client.logoUri;
    }
    json["org"] = Json::Value(Json::nullValue);

    // Hop 2: resolve owning organization row (branding failures degrade to
    // the base client payload without failing the request).
    ::fulla::storage::postgres::OwnerRowLookup ownerLookup;
    try
    {
        ownerLookup = co_await await_cb<::fulla::storage::postgres::OwnerRowLookup>(
          [db, clientId](
            std::function<void(::fulla::storage::postgres::OwnerRowLookup)> &&cb
          ) {
              ::fulla::storage::postgres::ClientOwnersRepository ownersRepo(db);
              ownersRepo.findOwnerRow(
                clientId,
                [cb = std::move(cb)](
                  const ::fulla::storage::postgres::OwnerRowLookup &lookup
                ) { cb(lookup); }
              );
          }
        );
    }
    catch (...)
    {
        co_return ::drogon::HttpResponse::newHttpJsonResponse(json);
    }

    if (
      ownerLookup.status != ::fulla::storage::postgres::LookupStatus::Found ||
      ownerLookup.row.getOrgId() == nullptr)
    {
        co_return ::drogon::HttpResponse::newHttpJsonResponse(json);
    }

    // Hop 3: resolve organization brand block.
    const std::string orgIdStr = std::to_string(*ownerLookup.row.getOrgId());
    ::fulla::storage::postgres::OrganizationLookup orgLookup;
    try
    {
        orgLookup = co_await await_cb<::fulla::storage::postgres::OrganizationLookup>(
          [db, orgIdStr](
            std::function<void(::fulla::storage::postgres::OrganizationLookup)> &&cb
          ) {
              ::fulla::storage::postgres::ClientOwnersRepository orgRepo(db);
              orgRepo.findOrganization(
                orgIdStr,
                [cb = std::move(cb)](
                  const ::fulla::storage::postgres::OrganizationLookup &lookup
                ) { cb(lookup); }
              );
          }
        );
    }
    catch (...)
    {
        co_return ::drogon::HttpResponse::newHttpJsonResponse(json);
    }

    if (orgLookup.status == ::fulla::storage::postgres::LookupStatus::Found)
    {
        Json::Value org;
        org["org_name"] = orgLookup.row.getValueOfName();
        const std::string orgLogo = orgLookup.row.getValueOfLogoUri();
        if (!orgLogo.empty())
        {
            org["logo_uri"] = orgLogo;
        }
        const std::string orgColor = orgLookup.row.getValueOfPrimaryColor();
        if (!orgColor.empty())
        {
            org["primary_color"] = orgColor;
        }
        json["org"] = org;
    }

    co_return ::drogon::HttpResponse::newHttpJsonResponse(json);
}

}  // namespace fulla::drogon::controllers
