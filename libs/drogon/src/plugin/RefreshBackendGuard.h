#pragma once

#include <json/json.h>
#include <functional>
#include <string_view>

namespace fulla::drogon::detail
{
inline bool rejectUnsupportedRefreshBackend(
  std::string_view storageType,
  const std::function<void(const Json::Value &)> &callback
)
{
    if (storageType != "redis")
        return false;
    Json::Value err;
    err["error"] = "unsupported_grant_type";
    err["error_description"] =
      "refresh_token grant is not supported with storage_type=\"redis\" "
      "(deprecated mode without refresh-token persistence); use "
      "storage_type=\"postgres\"";
    if (callback)
        callback(err);
    return true;
}
}  // namespace fulla::drogon::detail
