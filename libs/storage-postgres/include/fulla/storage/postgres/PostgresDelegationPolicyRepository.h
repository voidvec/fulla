#pragma once

#include <fulla/oauth2/repository/IDelegationPolicyRepository.h>
#include <fulla/storage/postgres/PostgresRepositoryBase.h>

#include <memory>

namespace fulla::storage::postgres
{

class PostgresDelegationPolicyRepository
    : public fulla::oauth2::repository::IDelegationPolicyRepository,
      public PostgresRepositoryBase,
      public std::enable_shared_from_this<PostgresDelegationPolicyRepository>
{
  public:
    PostgresDelegationPolicyRepository() = default;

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

    void getPolicyChecked(int64_t id, PolicyResultCallback &&cb) override;
    void updatePolicyChecked(
      const fulla::oauth2::repository::DelegationPolicy &policy,
      PolicyResultCallback &&cb
    ) override;
    void deletePolicyChecked(int64_t id, DeleteResultCallback &&cb) override;
};

}  // namespace fulla::storage::postgres
