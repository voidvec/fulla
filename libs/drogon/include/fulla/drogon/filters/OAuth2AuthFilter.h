#pragma once

#include <drogon/HttpFilter.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>

#include <string>

using namespace drogon;

namespace fulla::drogon::filters
{

class OAuth2AuthFilter : public ::drogon::HttpFilter<OAuth2AuthFilter>
{
  public:
    OAuth2AuthFilter()
    {
    }

    // M3 Task 23 (fulla-sdk-refactor, evaluation H4): see
    // AuthorizationFilter::setPlugin()'s identical comment.
    void setPlugin(::OAuth2Plugin *plugin)
    {
        plugin_ = plugin;
    }

    /// RFC 8707 (v1.8.0 R2c): bind this filter instance to a specific resource
    /// server identifier. When non-empty, only access tokens whose `audience`
    /// matches this URI are accepted (401 invalid_token otherwise).
    void setExpectedAudience(std::string expectedAudience)
    {
        expectedAudience_ = std::move(expectedAudience);
    }

    void doFilter(
      const HttpRequestPtr &req,
      FilterCallback &&fcb,
      FilterChainCallback &&fccb
    ) override;

  private:
    ::OAuth2Plugin *plugin_ = nullptr;
    std::string expectedAudience_;
    ::OAuth2Plugin *resolvePlugin() const;
};

}  // namespace fulla::drogon::filters
