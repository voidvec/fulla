#pragma once

#include <cstdint>
#include <functional>
#include <memory>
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

    enum class RepoStatus
    {
        Ok,
        NotFound,
        StorageError,
    };
    struct PolicyResult
    {
        RepoStatus status = RepoStatus::StorageError;
        std::optional<DelegationPolicy> policy;
    };
    using PolicyResultCallback = std::function<void(PolicyResult)>;
    using DeleteResultCallback = std::function<void(RepoStatus)>;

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

    /// Fail-visible variants distinguishing NotFound (404) from StorageError (500).
    virtual void getPolicyChecked(int64_t id, PolicyResultCallback &&cb)
    {
        auto sharedCb = std::make_shared<PolicyResultCallback>(std::move(cb));
        getPolicy(id, [sharedCb](std::optional<DelegationPolicy> found) {
            if (!*sharedCb)
                return;
            if (found.has_value())
                (*sharedCb)({RepoStatus::Ok, std::move(found)});
            else
                (*sharedCb)({RepoStatus::NotFound, std::nullopt});
        });
    }

    virtual void updatePolicyChecked(const DelegationPolicy &policy, PolicyResultCallback &&cb)
    {
        auto sharedCb = std::make_shared<PolicyResultCallback>(std::move(cb));
        updatePolicy(policy, [sharedCb](std::optional<DelegationPolicy> updated) {
            if (!*sharedCb)
                return;
            if (updated.has_value())
                (*sharedCb)({RepoStatus::Ok, std::move(updated)});
            else
                (*sharedCb)({RepoStatus::NotFound, std::nullopt});
        });
    }

    virtual void deletePolicyChecked(int64_t id, DeleteResultCallback &&cb)
    {
        auto sharedCb = std::make_shared<DeleteResultCallback>(std::move(cb));
        deletePolicy(id, [sharedCb](bool ok) {
            if (!*sharedCb)
                return;
            (*sharedCb)(ok ? RepoStatus::Ok : RepoStatus::NotFound);
        });
    }
};

}  // namespace fulla::oauth2::repository
