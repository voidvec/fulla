#pragma once

#include <fulla/oauth2/repository/IDelegationPolicyRepository.h>

#include <cstdint>
#include <map>
#include <mutex>

namespace fulla::storage::memory
{

class MemoryDelegationPolicyRepository
    : public fulla::oauth2::repository::IDelegationPolicyRepository
{
  public:
    void findEnabledByActor(
      const std::string &actorClientId,
      PolicyListCallback &&cb
    ) override;

    void listPolicies(
      const std::optional<std::string> &actorClientIdFilter,
      PolicyListCallback &&cb
    ) override;

    void getPolicy(int64_t id, PolicyCallback &&cb) override;

    void createPolicy(
      const fulla::oauth2::repository::DelegationPolicy &policy,
      PolicyCallback &&cb
    ) override;

    void updatePolicy(
      const fulla::oauth2::repository::DelegationPolicy &policy,
      PolicyCallback &&cb
    ) override;

    void deletePolicy(int64_t id, BoolCallback &&cb) override;

  private:
    std::mutex mutex_;
    int64_t nextId_ = 1;
    std::map<int64_t, fulla::oauth2::repository::DelegationPolicy> policies_;
};

}  // namespace fulla::storage::memory
