#pragma once

#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <drogon/drogon.h>

#include <string>

namespace fulla::drogon::filters::detail
{

inline bool isAudienceEnforcedByConfig()
{
    const auto &cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("oauth2") &&
      cfg["oauth2"].isMember("enforce_audience") &&
      cfg["oauth2"]["enforce_audience"].isBool()
    )
    {
        return cfg["oauth2"]["enforce_audience"].asBool();
    }
    return true;
}

inline std::string configuredResourceIndicator()
{
    const auto &cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("oauth2") &&
      cfg["oauth2"].isMember("resource_indicator") &&
      cfg["oauth2"]["resource_indicator"].isString()
    )
    {
        return cfg["oauth2"]["resource_indicator"].asString();
    }
    return "";
}

inline bool allowInsecureResourceUriByConfig()
{
    const auto &cfg = ::drogon::app().getCustomConfig();
    if (
      cfg.isMember("auth") &&
      cfg["auth"].isMember("allow_insecure_resource_uri") &&
      cfg["auth"]["allow_insecure_resource_uri"].isBool()
    )
    {
        return cfg["auth"]["allow_insecure_resource_uri"].asBool();
    }
    return false;
}

/// Shared RFC 8707 fail-closed audience acceptance check used by both
/// OAuth2AuthFilter and AuthorizationFilter so RS/admin gates never drift.
inline bool isTokenAudienceAccepted(
  const std::string &tokenAudience,
  const std::string &tokenClientId,
  const std::string &expectedAudience,
  const std::string &issuer,
  bool allowInsecure
)
{
    if (!expectedAudience.empty())
    {
        auto normExp = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
          expectedAudience, allowInsecure
        );
        const std::string target = normExp.ok ? normExp.normalized : expectedAudience;
        auto normTok = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
          tokenAudience, allowInsecure
        );
        const std::string actual = normTok.ok ? normTok.normalized : tokenAudience;
        return !actual.empty() && actual == target;
    }

    // Fail-closed cross-RS protection on default AS endpoints: reject any token
    // bound to an external resource URI (audience != clientId && audience != issuer).
    if (tokenAudience.empty() || tokenAudience == tokenClientId)
        return true;

    if (!issuer.empty() && tokenAudience == issuer)
        return true;

    auto normTok = fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(
      tokenAudience, true /* accept http/https URIs so external http:// RS URIs are caught too */
    );
    if (!normTok.ok)
        return false;

    if (!issuer.empty())
    {
        auto normIss =
          fulla::oauth2::protocol::validateAndNormalizeResourceIndicator(issuer, true);
        if (normIss.ok && normTok.normalized == normIss.normalized)
            return true;
    }
    return false;
}

}  // namespace fulla::drogon::filters::detail
