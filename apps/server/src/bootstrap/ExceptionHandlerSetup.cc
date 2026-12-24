#include "ExceptionHandlerSetup.h"
#include <drogon/drogon.h>
#include <fulla/common/error/ErrorCatalog.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/common/error/ErrorTypes.h>
#include <fulla/drogon/error/OAuth2ErrorHandler.h>
#include <fulla/drogon/error/RequestId.h>
#include <string>

namespace bootstrap
{

// Two distinct Drogon error-handling pipelines (documented per DR-1.4 / D9):
//   1. app().getExceptionHandler() (registered here): catches uncaught
//      std::exception escaping a matched route handler, returning RFC 6749
//      server_error on OAuth2 protocol paths and a unified Error Envelope on
//      Application_Endpoint paths (with allowlist-checked CORS headers).
//   2. app().getCustomErrorHandler() (NOT overridden in v1.10.x / Stage 1):
//      generates framework-level HTTP errors (400 bad path parameter, 404 not
//      found, 405 method not allowed, 413 payload too large) before any
//      controller runs. Fulla keeps Drogon's default handler in Stage 1 (D9a)
//      and guards that contract in FrameworkErrorContractTest.cc; unification
//      onto Error Envelope + CORS is deferred to the v2.0.0 MAJOR go/no-go.
void setupExceptionHandler()
{
    drogon::app().setExceptionHandler(
      [](
        const std::exception &e,
        const drogon::HttpRequestPtr &req,
        std::function<void(const drogon::HttpResponsePtr &)> &&callback
      ) {
          LOG_ERROR << "Unhandled exception: " << e.what() << " on path: " << req->path();

          // Branch by request path: OAuth2 protocol endpoints must keep emitting
          // an RFC 6749 §5.2 `server_error` body; every other Application_Endpoint
          // gets a unified Error Envelope (INTERNAL_ERROR). The existing CORS
          // header injection is preserved on both branches (Requirement 7.7).
          const std::string &path = req->path();
          const bool isOAuth2Protocol =
            path.rfind("/oauth2/", 0) == 0 || path == "/.well-known/oauth-authorization-server" ||
            path == "/.well-known/openid-configuration" || path == "/.well-known/jwks.json";

          // Wrap the callback so CORS headers are injected on whichever response
          // the chosen branch produces (mirrors the prior behavior).
          // P1-1 audit fix: the origin must pass the SAME strict allowlist
          // CorsSetup enforces — this path previously echoed any non-empty
          // Origin with Allow-Credentials, silently bypassing the whitelist
          // on every unhandled-exception response.
          auto withCors = [req,
                           callback = std::move(callback)](const drogon::HttpResponsePtr &resp) {
              const auto &origin = req->getHeader("Origin");
              if (!origin.empty())
              {
                  bool allowed = false;
                  const auto &allowOrigins =
                    drogon::app().getCustomConfig()["cors"]["allow_origins"];
                  if (allowOrigins.isArray())
                  {
                      for (const auto &allowedOrigin : allowOrigins)
                      {
                          if (allowedOrigin.asString() == origin)
                          {
                              allowed = true;
                              break;
                          }
                      }
                  }
                  if (allowed)
                  {
                      resp->addHeader("Access-Control-Allow-Origin", origin);
                      resp->addHeader("Access-Control-Allow-Credentials", "true");
                      resp->addHeader("Vary", "Origin");
                  }
              }
              callback(resp);
          };

          if (isOAuth2Protocol)
          {
              // RFC 6749 §5.2 protocol error: { "error": "server_error", ... }
              // driven by the Catalog (default error_description, status 500).
              fulla::common::error::OAuth2ErrorHandler::sendErrorResponse(
                std::move(withCors), fulla::common::error::OAuth2ErrorHandler::SERVER_ERROR
              );
              return;
          }

          // Application path: unified Error Envelope with INTERNAL_ERROR.
          fulla::common::error::Error error = fulla::common::error::Error::fromCode(
            std::string(fulla::common::error::ErrorCatalog::internalError().code),
            fulla::common::error::RequestId::resolve(req)
          );
          auto resp = fulla::common::error::ErrorResponder::buildResponse(req, error);
          withCors(resp);
      }
    );
}

}  // namespace bootstrap
