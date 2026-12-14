#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fulla::oauth2::repository
{

struct DelegationPolicy
{
    int64_t id = 0;
    std::string actorClientId;
    std::vector<std::string> allowedSubjectAudiences;
    std::vector<std::string> allowedTargetResources;
    std::string allowedScopes;
    int32_t maxTtlSeconds = 300;
    std::optional<int32_t> orgId;
    std::string delegationMode = "delegation";
    bool enabled = true;
    std::string description;
};

/**
 * @brief Async repository port for RFC 8693 explicit delegation policies.
 *
 * Fail-closed contract: lookup errors return std::nullopt (distinct from an
 * empty policy vector) so callers can emit 500 server_error rather than
 * misclassifying a storage outage as a policy denial.
 */
class IDelegationPolicyRepository
{
  public:
    virtual ~IDelegationPolicyRepository() = default;

    using PolicyListCallback =
      std::function<void(std::optional<std::vector<DelegationPolicy>>)>;
    using PolicyCallback = std::function<void(std::optional<DelegationPolicy>)>;
    using BoolCallback = std::function<void(bool ok)>;

    /// Return all enabled policies for `actorClientId`, or std::nullopt on storage error.
    virtual void findEnabledByActor(
      const std::string &actorClientId,
      PolicyListCallback &&cb
    ) = 0;

    /// Admin CRUD operations (optional actor filter for list).
    virtual void listPolicies(
      const std::optional<std::string> &actorClientIdFilter,
      PolicyListCallback &&cb
    ) = 0;

    virtual void getPolicy(int64_t id, PolicyCallback &&cb) = 0;

    virtual void createPolicy(const DelegationPolicy &policy, PolicyCallback &&cb) = 0;

    virtual void updatePolicy(const DelegationPolicy &policy, PolicyCallback &&cb) = 0;

    virtual void deletePolicy(int64_t id, BoolCallback &&cb) = 0;
};

}  // namespace fulla::oauth2::repository
