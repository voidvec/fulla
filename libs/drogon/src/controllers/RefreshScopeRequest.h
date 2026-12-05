#pragma once

#include <fulla/oauth2/protocol/RefreshScope.h>
#include <string_view>

namespace fulla::drogon::controllers::detail
{
struct ParsedRefreshScope
{
    fulla::oauth2::protocol::RefreshScopeRequest scope;
    bool invalidRequest = false;
};

ParsedRefreshScope parseRefreshScopeRequest(
  std::string_view query,
  std::string_view body,
  std::string_view contentType
);
}  // namespace fulla::drogon::controllers::detail
