#include <fulla/drogon/controllers/DeviceAuthController.h>
#include "ResourceIndicatorRequest.h"
#include <fulla/oauth2/protocol/OfflineAccessPolicy.h>
#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/storage/postgres/models/Oauth2DeviceCodes.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/error/OAuth2ErrorHandler.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/observability/openapi/OpenApiGenerator.h>
#include <fulla/drogon/services/DeviceCodeService.h>
#include <fulla/oauth2/model/Client.h>
#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>
#include <chrono>
#include <optional>

namespace fulla::drogon::controllers
{

namespace
{
// Emit an Application error via the unified ErrorResponder entry point so the
// body is always an Error Envelope (Requirement 7.1 / 7.3 / 7.5). This is used
// only by the user-facing /oauth2/device/approve action; the RFC 8628 device
// authorization protocol endpoint keeps emitting RFC 6749 §5.2 error bodies via
// OAuth2ErrorHandler.
void respondError(
  const ::drogon::HttpRequestPtr &req,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &cb,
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

struct DeviceAuthControllerDocs
{
    DeviceAuthControllerDocs()
    {
        ::fulla::drogon::observability::openapi::EndpointInfo authDocs;
        authDocs.path = "/oauth2/device_authorization";
        authDocs.method = "POST";
        authDocs.summary = "Device Authorization";
        authDocs.description = "Request device authorization.";
        authDocs.tags = {"OAuth2", "Device Flow"};
        authDocs.requiresAuth = true;
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(authDocs);

        // The former /oauth2/device/verify GET+POST doc entries were ghosts:
        // no ADD_METHOD_TO route ever backed them (the verification page is
        // rendered by the frontend). Removed; docs must equal routes
        // (OpenAPI governance gate).
        ::fulla::drogon::observability::openapi::EndpointInfo approveDocs;
        approveDocs.path = "/oauth2/device/approve";
        approveDocs.method = "POST";
        approveDocs.summary = "Approve Device Authorization";
        approveDocs.description =
          "Admin-only approval of a pending device authorization (the user_code "
          "approval step of RFC 8628). Requires an admin Bearer token.";
        approveDocs.tags = {"OAuth2", "Device Flow"};
        approveDocs.requiresAuth = true;
        ::fulla::drogon::observability::openapi::OpenApiGenerator::addEndpoint(approveDocs);
    }
};

DeviceAuthControllerDocs docs_;

constexpr int DEVICE_CODE_LIFETIME_SECONDS = 600;  // 10 minutes
constexpr int POLLING_INTERVAL_SECONDS = 5;
constexpr const char *ALLOWED_USER_CODE_CHARS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
constexpr int USER_CODE_LENGTH = 8;

// #146: the verification_uri default must point at a page that actually
// exists. /oauth2/device has never had a backing route or page; the approval
// UI shipped with PR #141 lives in the admin console SPA at /admin/devices
// (router base '/admin/' + route 'devices'). Priority:
//   1. custom_config.device_authorization.verification_uri (explicit override)
//   2. {custom_config.admin_console.url}/admin/devices (admin console origin;
//      dev default http://localhost:5174 matches frontends/admin vite server)
std::string getVerificationUri()
{
    const auto &customConfig = ::drogon::app().getCustomConfig();
    if (
      customConfig.isMember("device_authorization") &&
      customConfig["device_authorization"].isMember("verification_uri")
    )
    {
        return customConfig["device_authorization"]["verification_uri"].asString();
    }
    std::string adminConsoleUrl = "http://localhost:5174";
    if (
      customConfig.isMember("admin_console") &&
      customConfig["admin_console"].isMember("url") &&
      customConfig["admin_console"]["url"].isString()
    )
    {
        adminConsoleUrl = customConfig["admin_console"]["url"].asString();
    }
    // Normalize a trailing slash so the join never yields "...//admin/devices".
    if (!adminConsoleUrl.empty() && adminConsoleUrl.back() == '/')
    {
        adminConsoleUrl.pop_back();
    }
    return adminConsoleUrl + "/admin/devices";
}

// RFC 8628 §3.3.1: verification_uri_complete is the verification_uri with the
// user_code appended as a query parameter so the user agent can skip manual
// code entry (DeviceApprovePage prefills from ?user_code=).
std::string getVerificationUriComplete(const std::string &verificationUri, const std::string &userCode)
{
    const char separator = (verificationUri.find('?') == std::string::npos) ? '?' : '&';
    return verificationUri + separator + "user_code=" + ::drogon::utils::urlEncode(userCode);
}

// F-015 (RFC 8628 §3.2.1 defers to RFC 6749 §3.2.1): the device
// authorization endpoint MUST authenticate CONFIDENTIAL clients. Extract
// credentials the same way TokenEndpointController::extractClientCredentials
// does (HTTP Basic preferred, POST body fallback).
struct DeviceClientCredentials
{
    std::string clientId;
    std::string clientSecret;
    std::string authScheme;
};

DeviceClientCredentials extractDeviceClientCredentials(const ::drogon::HttpRequestPtr &req)
{
    DeviceClientCredentials creds;
    auto authHeader = req->getHeader("Authorization");
    if (!authHeader.empty() && authHeader.find("Basic ") == 0)
    {
        creds.authScheme = "Basic";
        try
        {
            auto decoded = ::drogon::utils::base64Decode(authHeader.substr(6));
            auto colonPos = decoded.find(':');
            if (colonPos != std::string::npos)
            {
                creds.clientId = ::drogon::utils::urlDecode(decoded.substr(0, colonPos));
                creds.clientSecret = ::drogon::utils::urlDecode(decoded.substr(colonPos + 1));
            }
        }
        catch (...)
        {
            LOG_ERROR << "Failed to decode Basic Auth header";
        }
    }
    else
    {
        creds.clientId = req->getParameter("client_id");
        creds.clientSecret = req->getParameter("client_secret");
    }
    return creds;
}
bool allowInsecureResourceUriFromConfig()
{
    const auto &customConfig = ::drogon::app().getCustomConfig();
    if (
      customConfig.isMember("auth") &&
      customConfig["auth"].isMember("allow_insecure_resource_uri") &&
      customConfig["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return customConfig["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

void createAndRespondDeviceCode(
  const std::string &clientId,
  const std::string &scope,
  const std::string &userCode,
  const std::vector<std::string> &approvedResources,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &sharedCb
)
{
    std::string deviceCode = ::fulla::drogon::utils::generateSecureToken();
    std::string deviceCodeHash = ::fulla::drogon::utils::hashToken(deviceCode);

    auto now = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch()
    )
                 .count();
    int64_t expiresAt = now + DEVICE_CODE_LIFETIME_SECONDS;

    ::drogon::orm::DbClientPtr dbClient;
    if (auto *p = ::drogon::app().getPlugin<OAuth2Plugin>();
        p == nullptr || p->getStorageType() != "memory")
    {
        try
        {
            dbClient = ::drogon::app().getDbClient();
        }
        catch (...)
        {
            dbClient = nullptr;
        }
    }
    if (!dbClient)
    {
        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
          std::move(*sharedCb), "server_error", "Database not available"
        );
        return;
    }

    ::fulla::drogon::services::DeviceCodeService::createDeviceCodeWithResources(
      deviceCodeHash,
      userCode,
      clientId,
      scope,
      expiresAt,
      POLLING_INTERVAL_SECONDS,
      approvedResources,
      dbClient,
      [deviceCode, userCode, sharedCb](bool success) {
          if (!success)
          {
              ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                std::move(*sharedCb), "server_error", "Failed to store device authorization"
              );
              return;
          }
          const std::string verificationUri = getVerificationUri();
          Json::Value response;
          response["device_code"] = deviceCode;
          response["user_code"] = userCode;
          response["verification_uri"] = verificationUri;
          response["verification_uri_complete"] =
            getVerificationUriComplete(verificationUri, userCode);
          response["expires_in"] = DEVICE_CODE_LIFETIME_SECONDS;
          response["interval"] = POLLING_INTERVAL_SECONDS;

          auto resp = ::drogon::HttpResponse::newHttpJsonResponse(response);
          resp->setStatusCode(::drogon::k200OK);
          (*sharedCb)(resp);
      }
    );
}

}  // namespace

OAuth2Plugin *DeviceAuthController::resolvePlugin() const
{
    return plugin_ ? plugin_ : ::drogon::app().getPlugin<OAuth2Plugin>();
}

std::string DeviceAuthController::generateUserCode()
{
    const std::string chars = ALLOWED_USER_CODE_CHARS;
    const size_t charsLen = chars.length();

    std::vector<unsigned char> randomBytes(USER_CODE_LENGTH);
    if (!::drogon::utils::secureRandomBytes(randomBytes.data(), USER_CODE_LENGTH))
    {
        // Fallback: use UUID-based randomness
        auto uuid = ::drogon::utils::getUuid();
        std::string code;
        for (int i = 0; i < USER_CODE_LENGTH && i < static_cast<int>(uuid.size()); ++i)
        {
            code += chars[static_cast<unsigned char>(uuid[i]) % charsLen];
        }
        return code;
    }

    std::string code;
    code.reserve(USER_CODE_LENGTH);
    for (int i = 0; i < USER_CODE_LENGTH; ++i)
    {
        code += chars[randomBytes[i] % charsLen];
    }
    return code;
}

void DeviceAuthController::deviceAuthorization(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    LOG_DEBUG << "Device authorization request received";

    // Extract parameters. F-015: credentials come from Basic header or body
    // (client_id may be supplied either way).
    auto credentials = extractDeviceClientCredentials(req);
    std::string clientId = credentials.clientId;
    std::string clientSecret = credentials.clientSecret;
    std::string scope = req->getParameter("scope");

    if (clientId.empty())
    {
        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
          std::move(callback), "invalid_request", "client_id is required"
        );
        return;
    }

    // RFC 8707 / RFC 8628 §3.1 (Decision 1A): POST /oauth2/device_authorization
    // accepts `resource` ONLY in the application/x-www-form-urlencoded body;
    // any `resource` key in the query string is rejected with invalid_request.
    const bool allowInsecureResourceUri = allowInsecureResourceUriFromConfig();
    const std::string contentType =
      !req->getHeader("Content-Type").empty()
        ? req->getHeader("Content-Type")
        : (req->getContentType() == ::drogon::CT_APPLICATION_X_FORM
             ? "application/x-www-form-urlencoded"
             : "");
    auto parsedResources = detail::parseFormResourceIndicators(
      req->query(), req->body(), contentType, allowInsecureResourceUri
    );
    if (parsedResources.invalidRequest)
    {
        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
          std::move(callback), "invalid_request", parsedResources.errorDescription
        );
        return;
    }
    if (parsedResources.invalidTarget)
    {
        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
          std::move(callback), "invalid_target", parsedResources.errorDescription
        );
        return;
    }
    auto requestedResources = std::move(parsedResources.resources);

    // Validate client exists
    auto plugin = resolvePlugin();
    if (!plugin)
    {
        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
          std::move(callback), "server_error", "OAuth2 plugin not available"
        );
        return;
    }

    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    // F-015 (RFC 8628 §3.2.1 / RFC 6749 §3.2.1): authenticate the client.
    // Previously this called validateClient(clientId, ""), which accepted any
    // existing client without a secret. Branch on client_type instead:
    //   CONFIDENTIAL -> require + validate client_secret
    //   PUBLIC       -> client_id existence check only
    plugin->getClient(
      clientId,
      [plugin,
       clientId,
       clientSecret,
       scope,
       requestedResources = std::move(requestedResources),
       allowInsecureResourceUri,
       sharedCb](
        std::optional<fulla::oauth2::model::OAuth2Client> client
      ) {
          if (!client)
          {
              ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                std::move(*sharedCb), "invalid_client", "Unknown client_id"
              );
              return;
          }
          if (!client->allowedGrantTypes.empty())
          {
              bool deviceAllowed = false;
              for (const auto &g : client->allowedGrantTypes)
              {
                  if (g == "urn:ietf:params:oauth:grant-type:device_code")
                  {
                      deviceAllowed = true;
                      break;
                  }
              }
              if (!deviceAllowed)
              {
                  ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                    std::move(*sharedCb),
                    "unauthorized_client",
                    "Client is not registered for device_code grant"
                  );
                  return;
              }
          }

          // P0-4 audit fix: enforce the client's registered scope allowlist.
          // The device_code row previously stored whatever scope string the
          // request carried; the admin approval step gates who may approve,
          // not what scope the device ends up with (RFC 6749 3.3).
          if (!scope.empty())
          {
              fulla::oauth2::model::Client aggregate(*client);
              if (!aggregate.allowsAllScopes(scope))
              {
                  ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                    std::move(*sharedCb),
                    "invalid_scope",
                    "Requested scope exceeds the scopes registered for this client"
                  );
                  return;
              }
          }

          // RFC 8707 (v1.8.0 R2): validate every requested resource against
          // the client's registered allowed_resources allowlist.
          for (const auto &r : requestedResources)
          {
              if (!fulla::oauth2::protocol::isResourceAllowedForClient(
                    r, client->allowedResources, allowInsecureResourceUri))
              {
                  ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                    std::move(*sharedCb),
                    "invalid_target",
                    "Requested resource is not allowed for this client"
                  );
                  return;
              }
          }

          // OIDC Core 1.0 §11 (v1.8.0 R3 P1): device_code flow has no end-user
          // consent persistence; strip offline_access for strict clients upfront.
          const std::string effectiveScope =
            (client->offlineAccessPolicy == fulla::oauth2::protocol::kOfflineAccessPolicyStrict)
              ? fulla::oauth2::protocol::stripScopeToken(
                  scope, fulla::oauth2::protocol::kOfflineAccessScope
                )
              : scope;

          auto proceedDeviceAuth = [clientId, effectiveScope, requestedResources, sharedCb]() {
              createAndRespondDeviceCode(
                clientId, effectiveScope, generateUserCode(), requestedResources, sharedCb
              );
          };

          if (
            client->clientType == fulla::oauth2::model::ClientType::CONFIDENTIAL
          )
          {
              if (clientSecret.empty())
              {
                  ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                    std::move(*sharedCb),
                    "invalid_client",
                    "Client authentication required for device authorization"
                  );
                  return;
              }
              plugin->validateClient(
                clientId, clientSecret, [proceedDeviceAuth, sharedCb](bool valid) {
                    if (!valid)
                    {
                        ::fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                          std::move(*sharedCb), "invalid_client", "Client authentication failed"
                        );
                        return;
                    }
                    proceedDeviceAuth();
                }
              );
              return;
          }

          // PUBLIC client: existence verified via getClient above.
          proceedDeviceAuth();
      }
    );
}

void DeviceAuthController::deviceAuthorizationInner(
  const std::string &clientId,
  const std::string &scope,
  const std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>> &sharedCb
)
{
    createAndRespondDeviceCode(clientId, scope, generateUserCode(), {}, sharedCb);
}

void DeviceAuthController::approveDevice(
  const ::drogon::HttpRequestPtr &req,
  std::function<void(const ::drogon::HttpResponsePtr &)> &&callback
)
{
    LOG_DEBUG << "Device approval request received";

    // Extract parameters
    std::string userCode = req->getParameter("user_code");
    std::string userId = req->getParameter("user_id");

    // /oauth2/device/approve is a user-facing approval action (admin-only), not a
    // standardized RFC 8628 protocol endpoint, so its errors are emitted as JSON
    // Error Envelopes via the unified entry point (Requirement 7.1 / 7.3 / 7.5).
    auto sharedCb =
      std::make_shared<std::function<void(const ::drogon::HttpResponsePtr &)>>(std::move(callback));

    if (userCode.empty())
    {
        respondError(
          req, sharedCb, "VALIDATION_MISSING_REQUIRED_FIELD", "approveDevice: user_code is required"
        );
        return;
    }

    if (userId.empty())
    {
        respondError(
          req, sharedCb, "VALIDATION_MISSING_REQUIRED_FIELD", "approveDevice: user_id is required"
        );
        return;
    }

    ::drogon::orm::DbClientPtr dbClient;
    if (auto *p = resolvePlugin(); p == nullptr || p->getStorageType() != "memory")
    {
        try
        {
            dbClient = ::drogon::app().getDbClient();
        }
        catch (...)
        {
            dbClient = nullptr;
        }
    }
    if (!dbClient)
    {
        respondError(req, sharedCb, "DB_CONNECTION_ERROR", "approveDevice: database not available");
        return;
    }

    // Task B5: replaced raw UPDATE SQL with DeviceCodeService
    ::fulla::drogon::services::DeviceCodeService::findByUserCode(
      userCode,
      dbClient,
      [sharedCb, userCode, req, userId, dbClient](
        bool dbOk,
        std::shared_ptr<::drogon_model::fulla_db::Oauth2DeviceCodes> code
      ) {
          if (!dbOk)
          {
              respondError(
                req, sharedCb, "DB_CONNECTION_ERROR", "approveDevice: device code lookup failed"
              );
              return;
          }
          if (!code)
          {
              respondError(
                req, sharedCb, "VALIDATION_DEVICE_CODE_INVALID", "approveDevice: invalid user_code"
              );
              return;
          }
          // Check that the code is still pending
          auto status = code->getValueOfStatus();
          if (status != "pending" && !status.empty())
          {
              respondError(
                req,
                sharedCb,
                "VALIDATION_DEVICE_CODE_INVALID",
                "approveDevice: user_code already processed"
              );
              return;
          }
          // Check expiration
          auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
          )
                       .count();
          if (now >= code->getValueOfExpiresAt())
          {
              respondError(
                req, sharedCb, "VALIDATION_DEVICE_CODE_INVALID", "approveDevice: user_code expired"
              );
              return;
          }

          ::fulla::drogon::services::DeviceCodeService::markApproved(
            code->getValueOfDeviceCodeHash(),
            userId,
            dbClient,
            [sharedCb, userCode, req](bool dbOk, bool found) {
                if (!dbOk)
                {
                    respondError(
                      req,
                      sharedCb,
                      "DB_CONNECTION_ERROR",
                      "approveDevice: failed to approve device code"
                    );
                    return;
                }
                if (!found)
                {
                    // The row vanished between our lookup and the update
                    // (reclaimed by cleanup) — a protocol-level miss, not an
                    // infrastructure fault. (PR #180 review M4.)
                    respondError(
                      req,
                      sharedCb,
                      "VALIDATION_DEVICE_CODE_INVALID",
                      "approveDevice: user_code no longer pending"
                    );
                    return;
                }

                Json::Value response;
                response["status"] = "approved";
                response["user_code"] = userCode;

                auto resp = ::drogon::HttpResponse::newHttpJsonResponse(response);
                resp->setStatusCode(::drogon::k200OK);
                (*sharedCb)(resp);
            }
          );
      }
    );
}

}  // namespace fulla::drogon::controllers
