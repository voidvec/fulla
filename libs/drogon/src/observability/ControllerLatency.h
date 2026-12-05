#pragma once

#include "RequestLatency.h"

#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <drogon/HttpAppFramework.h>
#include <drogon/HttpResponse.h>

#include <functional>
#include <string_view>
#include <utility>

namespace fulla::drogon::observability::detail
{

using HttpResponseCallback = std::function<void(const ::drogon::HttpResponsePtr &)>;

inline HttpResponseCallback observeControllerRequest(
  ::OAuth2Plugin *injectedPlugin,
  std::string_view operation,
  HttpResponseCallback &&callback
) noexcept
{
    try
    {
        auto *plugin = injectedPlugin;
        if (!plugin)
        {
            auto &app = ::drogon::app();
            if (!app.isRunning())
                return std::move(callback);
            // Avoid the templated lookup's startup assertion/static pointer.
            plugin = dynamic_cast<::OAuth2Plugin *>(app.getPlugin("OAuth2Plugin"));
        }
        if (!plugin)
            return std::move(callback);
        std::string_view storage = plugin->getStorageType();
        if (!::fulla::drogon::adapters::detail::containsLatencyLabel(
              ::fulla::drogon::adapters::detail::kLatencyStorages, storage
            ))
            storage = "unknown";
        // Only owned metrics/labels enter the asynchronous response wrapper.
        return withRequestLatency(plugin->getMetrics(), operation, storage, std::move(callback));
    }
    catch (...)
    {
        return std::move(callback);
    }
}

}  // namespace fulla::drogon::observability::detail
