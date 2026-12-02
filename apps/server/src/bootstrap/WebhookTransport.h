#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace bootstrap::webhook
{

struct Target
{
    std::string host;
    std::string port;
};

// Pure transport helpers are exposed here so the DNS-pinning boundary can be
// tested without a network, TLS server, or Drogon event loop.
bool parseTargetUrl(const std::string &url, Target &target);
bool isPublicAddress(std::string_view address);
bool buildResolveEntries(const Target &target, const std::vector<std::string> &addresses,
                         std::string &entries);

}  // namespace bootstrap::webhook
