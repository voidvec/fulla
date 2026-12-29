#include "CorsSetup.h"
#include <drogon/drogon.h>
#include <string>

namespace bootstrap
{

void setupCors()
{
    // Define the whitelist check logic - STRICT MODE: no wildcards
    auto isAllowed = [](const std::string &origin) -> bool {
        if (origin.empty())
            return false;

        const auto &customConfig = drogon::app().getCustomConfig();
        const auto &allowOrigins = customConfig["cors"]["allow_origins"];

        if (allowOrigins.isArray())
        {
            for (const auto &allowed : allowOrigins)
            {
                auto allowedStr = allowed.asString();
                // SECURITY: Only exact match allowed, no wildcards
                // This prevents CSRF attacks from arbitrary origins
                if (allowedStr == origin)
                    return true;
            }
        }
        return false;
    };

    // Register sync advice to handle CORS preflight (OPTIONS) requests
    drogon::app().registerSyncAdvice(
      [isAllowed](const drogon::HttpRequestPtr &req) -> drogon::HttpResponsePtr {
          if (req->method() == drogon::HttpMethod::Options)
          {
              const auto &origin = req->getHeader("Origin");
              if (isAllowed(origin))
              {
                  auto resp = drogon::HttpResponse::newHttpResponse();
                  resp->addHeader("Access-Control-Allow-Origin", origin);
                  // P2-10: dynamic Origin reflection must carry Vary so a
                  // shared cache cannot serve one origin's CORS response to
                  // another.
                  resp->addHeader("Vary", "Origin");

                  const auto &requestMethod = req->getHeader("Access-Control-Request-Method");
                  if (!requestMethod.empty())
                  {
                      resp->addHeader("Access-Control-Allow-Methods", requestMethod);
                  }

                  resp->addHeader("Access-Control-Allow-Credentials", "true");

                  const auto &requestHeaders = req->getHeader("Access-Control-Request-Headers");
                  if (!requestHeaders.empty())
                  {
                      resp->addHeader("Access-Control-Allow-Headers", requestHeaders);
                  }
                  return resp;
              }
              // SECURITY: Reject unauthorized preflight requests with 403
              auto resp = drogon::HttpResponse::newHttpResponse();
              resp->setStatusCode(drogon::k403Forbidden);
              return resp;
          }
          return {};
      }
    );

    // Register pre-sending advice so CORS headers are attached to ALL responses,
    // including short-circuit rejections from HttpFilters (401/403/429), where
    // Drogon skips registerPostHandlingAdvice.
    drogon::app().registerPreSendingAdvice(
      [isAllowed](const drogon::HttpRequestPtr &req, const drogon::HttpResponsePtr &resp) {
          if (!req || !resp)
              return;
          // Preserve exact preflight headers already set by registerSyncAdvice.
          if (!resp->getHeader("Access-Control-Allow-Origin").empty())
              return;
          const auto &origin = req->getHeader("Origin");
          if (isAllowed(origin))
          {
              resp->addHeader("Access-Control-Allow-Origin", origin);
              resp->addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
              resp->addHeader("Access-Control-Allow-Headers", "Content-Type, Authorization");
              resp->addHeader("Access-Control-Allow-Credentials", "true");
              // P2-10: see the preflight branch above.
              resp->addHeader("Vary", "Origin");
          }
      }
    );
}

}  // namespace bootstrap
