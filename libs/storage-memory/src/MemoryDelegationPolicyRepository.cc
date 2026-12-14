#include <fulla/storage/memory/MemoryDelegationPolicyRepository.h>

namespace fulla::storage::memory
{

using fulla::oauth2::repository::DelegationPolicy;

void MemoryDelegationPolicyRepository::findEnabledByActor(
  const std::string &actorClientId,
  PolicyListCallback &&cb
)
{
    std::vector<DelegationPolicy> result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &kv : policies_)
        {
            if (kv.second.enabled && kv.second.actorClientId == actorClientId)
                result.push_back(kv.second);
        }
    }
    if (cb)
        cb(std::move(result));
}

void MemoryDelegationPolicyRepository::listPolicies(
  const std::optional<std::string> &actorClientIdFilter,
  PolicyListCallback &&cb
)
{
    std::vector<DelegationPolicy> result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &kv : policies_)
        {
            if (
              actorClientIdFilter.has_value() && !actorClientIdFilter->empty() &&
              kv.second.actorClientId != *actorClientIdFilter
            )
            {
                continue;
            }
            result.push_back(kv.second);
        }
    }
    if (cb)
        cb(std::move(result));
}

void MemoryDelegationPolicyRepository::getPolicy(int64_t id, PolicyCallback &&cb)
{
    std::optional<DelegationPolicy> out;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = policies_.find(id);
        if (it != policies_.end())
            out = it->second;
    }
    if (cb)
        cb(std::move(out));
}

void MemoryDelegationPolicyRepository::createPolicy(
  const DelegationPolicy &policy,
  PolicyCallback &&cb
)
{
    DelegationPolicy created = policy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        created.id = nextId_++;
        policies_[created.id] = created;
    }
    if (cb)
        cb(std::move(created));
}

void MemoryDelegationPolicyRepository::updatePolicy(
  const DelegationPolicy &policy,
  PolicyCallback &&cb
)
{
    std::optional<DelegationPolicy> updated;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = policies_.find(policy.id);
        if (it != policies_.end())
        {
            it->second = policy;
            updated = it->second;
        }
    }
    if (cb)
        cb(std::move(updated));
}

void MemoryDelegationPolicyRepository::deletePolicy(int64_t id, BoolCallback &&cb)
{
    bool deleted = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        deleted = policies_.erase(id) > 0;
    }
    if (cb)
        cb(deleted);
}

}  // namespace fulla::storage::memory
