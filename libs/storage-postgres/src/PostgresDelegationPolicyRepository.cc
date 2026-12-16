#include <fulla/storage/postgres/PostgresDelegationPolicyRepository.h>

#include <fulla/oauth2/protocol/ResourceIndicator.h>
#include <fulla/storage/postgres/models/Oauth2DelegationPolicies.h>
#include <drogon/orm/Criteria.h>
#include <drogon/orm/Mapper.h>
#include <trantor/utils/Logger.h>

#include <memory>

namespace fulla::storage::postgres
{

using ::drogon::orm::CompareOperator;
using ::drogon::orm::Criteria;
using ::drogon::orm::DrogonDbException;
using ::drogon::orm::Mapper;
using ::drogon_model::fulla_db::Oauth2DelegationPolicies;
using fulla::oauth2::repository::DelegationPolicy;

namespace
{

DelegationPolicy rowToPolicy(const Oauth2DelegationPolicies &row)
{
    DelegationPolicy out;
    out.id = row.getValueOfId();
    out.actorClientId = row.getValueOfActorClientId();
    if (auto parsed = fulla::oauth2::protocol::parseResourceListJson(
          row.getValueOfAllowedSubjectAudiences()
        ))
    {
        out.allowedSubjectAudiences = std::move(*parsed);
    }
    if (auto parsed = fulla::oauth2::protocol::parseResourceListJson(
          row.getValueOfAllowedTargetResources()
        ))
    {
        out.allowedTargetResources = std::move(*parsed);
    }
    out.allowedScopes = row.getValueOfAllowedScopes();
    out.maxTtlSeconds = row.getValueOfMaxTtlSeconds();
    if (row.getOrgId() != nullptr)
        out.orgId = *row.getOrgId();
    out.delegationMode = row.getValueOfDelegationMode();
    out.enabled = row.getValueOfEnabled();
    out.description = row.getValueOfDescription();
    return out;
}

void fillRowFromPolicy(Oauth2DelegationPolicies &row, const DelegationPolicy &policy)
{
    row.setActorClientId(policy.actorClientId);
    row.setAllowedSubjectAudiences(
      fulla::oauth2::protocol::serializeResourceListJson(policy.allowedSubjectAudiences)
    );
    row.setAllowedTargetResources(
      fulla::oauth2::protocol::serializeResourceListJson(policy.allowedTargetResources)
    );
    row.setAllowedScopes(policy.allowedScopes);
    row.setMaxTtlSeconds(policy.maxTtlSeconds);
    if (policy.orgId.has_value())
        row.setOrgId(*policy.orgId);
    else
        row.setOrgIdToNull();
    row.setDelegationMode(policy.delegationMode.empty() ? "delegation" : policy.delegationMode);
    row.setEnabled(policy.enabled);
    row.setDescription(policy.description);
}

}  // namespace

void PostgresDelegationPolicyRepository::findEnabledByActor(
  const std::string &actorClientId,
  PolicyListCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyListCallback>(std::move(cb));
    // Read authorization policies from the primary so disabling/deleting a
    // policy takes effect immediately without replication lag.
    auto db = dbClientMaster_;
    if (!db)
    {
        LOG_ERROR << "findEnabledByActor: DB client not available";
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(db);
        auto criteria =
          Criteria(Oauth2DelegationPolicies::Cols::_actor_client_id, CompareOperator::EQ, actorClientId) &&
          Criteria(Oauth2DelegationPolicies::Cols::_enabled, CompareOperator::EQ, true);
        mapper.orderBy(Oauth2DelegationPolicies::Cols::_id).findBy(
          criteria,
          [sharedCb](const std::vector<Oauth2DelegationPolicies> &rows) {
              std::vector<DelegationPolicy> result;
              result.reserve(rows.size());
              for (const auto &r : rows)
                  result.push_back(rowToPolicy(r));
              if (*sharedCb)
                  (*sharedCb)(std::move(result));
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "findEnabledByActor DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "findEnabledByActor exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "findEnabledByActor unknown exception";
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
}

void PostgresDelegationPolicyRepository::listPolicies(
  const std::optional<std::string> &actorClientIdFilter,
  PolicyListCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyListCallback>(std::move(cb));
    auto db = dbClientReader_ ? dbClientReader_ : dbClientMaster_;
    if (!db)
    {
        LOG_ERROR << "listPolicies: DB client not available";
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(db);
        auto onRows = [sharedCb](const std::vector<Oauth2DelegationPolicies> &rows) {
            std::vector<DelegationPolicy> result;
            result.reserve(rows.size());
            for (const auto &r : rows)
                result.push_back(rowToPolicy(r));
            if (*sharedCb)
                (*sharedCb)(std::move(result));
        };
        auto onErr = [sharedCb](const DrogonDbException &e) {
            LOG_ERROR << "listPolicies DB error: " << e.base().what();
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
        };
        if (actorClientIdFilter.has_value() && !actorClientIdFilter->empty())
        {
            mapper.orderBy(Oauth2DelegationPolicies::Cols::_id).findBy(
              Criteria(
                Oauth2DelegationPolicies::Cols::_actor_client_id,
                CompareOperator::EQ,
                *actorClientIdFilter
              ),
              std::move(onRows),
              std::move(onErr)
            );
        }
        else
        {
            mapper.orderBy(Oauth2DelegationPolicies::Cols::_id).findAll(
              std::move(onRows), std::move(onErr)
            );
        }
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "listPolicies exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "listPolicies unknown exception";
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
}

void PostgresDelegationPolicyRepository::getPolicy(int64_t id, PolicyCallback &&cb)
{
    auto sharedCb = std::make_shared<PolicyCallback>(std::move(cb));
    auto db = dbClientReader_ ? dbClientReader_ : dbClientMaster_;
    if (!db)
    {
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(db);
        mapper.findByPrimaryKey(
          id,
          [sharedCb](const Oauth2DelegationPolicies &row) {
              if (*sharedCb)
                  (*sharedCb)(rowToPolicy(row));
          },
          [sharedCb](const DrogonDbException &) {
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "getPolicy exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
}

void PostgresDelegationPolicyRepository::createPolicy(
  const DelegationPolicy &policy,
  PolicyCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyCallback>(std::move(cb));
    if (!dbClientMaster_)
    {
        LOG_ERROR << "createPolicy: DB master client not available";
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(dbClientMaster_);
        Oauth2DelegationPolicies row;
        fillRowFromPolicy(row, policy);
        mapper.insert(
          row,
          [sharedCb](const Oauth2DelegationPolicies &inserted) {
              if (*sharedCb)
                  (*sharedCb)(rowToPolicy(inserted));
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "createPolicy DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "createPolicy exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
}

void PostgresDelegationPolicyRepository::updatePolicy(
  const DelegationPolicy &policy,
  PolicyCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyCallback>(std::move(cb));
    if (!dbClientMaster_)
    {
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(dbClientMaster_);
        Oauth2DelegationPolicies row;
        row.setId(policy.id);
        fillRowFromPolicy(row, policy);
        row.setUpdatedAt(::trantor::Date::now());
        mapper.update(
          row,
          [sharedCb, policy](const size_t count) {
              if (!*sharedCb)
                  return;
              if (count == 0)
                  (*sharedCb)(std::nullopt);
              else
                  (*sharedCb)(policy);
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "updatePolicy DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)(std::nullopt);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "updatePolicy exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)(std::nullopt);
    }
}

void PostgresDelegationPolicyRepository::deletePolicy(int64_t id, BoolCallback &&cb)
{
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));
    if (!dbClientMaster_)
    {
        if (*sharedCb)
            (*sharedCb)(false);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(dbClientMaster_);
        mapper.deleteByPrimaryKey(
          id,
          [sharedCb](const size_t count) {
              if (*sharedCb)
                  (*sharedCb)(count > 0);
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "deletePolicy DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)(false);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "deletePolicy exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(false);
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)(false);
    }
}

void PostgresDelegationPolicyRepository::getPolicyChecked(
  int64_t id,
  PolicyResultCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyResultCallback>(std::move(cb));
    auto db = dbClientMaster_;
    if (!db)
    {
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(db);
        mapper.findBy(
          Criteria(Oauth2DelegationPolicies::Cols::_id, CompareOperator::EQ, id),
          [sharedCb](const std::vector<Oauth2DelegationPolicies> &rows) {
              if (!*sharedCb)
                  return;
              if (rows.empty())
                  (*sharedCb)({RepoStatus::NotFound, std::nullopt});
              else
                  (*sharedCb)({RepoStatus::Ok, rowToPolicy(rows.front())});
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "getPolicyChecked DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)({RepoStatus::StorageError, std::nullopt});
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "getPolicyChecked exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
    }
}

void PostgresDelegationPolicyRepository::updatePolicyChecked(
  const DelegationPolicy &policy,
  PolicyResultCallback &&cb
)
{
    auto sharedCb = std::make_shared<PolicyResultCallback>(std::move(cb));
    if (!dbClientMaster_)
    {
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(dbClientMaster_);
        Oauth2DelegationPolicies row;
        row.setId(policy.id);
        fillRowFromPolicy(row, policy);
        row.setUpdatedAt(::trantor::Date::now());
        mapper.update(
          row,
          [sharedCb, policy](const size_t count) {
              if (!*sharedCb)
                  return;
              if (count == 0)
                  (*sharedCb)({RepoStatus::NotFound, std::nullopt});
              else
                  (*sharedCb)({RepoStatus::Ok, policy});
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "updatePolicyChecked DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)({RepoStatus::StorageError, std::nullopt});
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "updatePolicyChecked exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)({RepoStatus::StorageError, std::nullopt});
    }
}

void PostgresDelegationPolicyRepository::deletePolicyChecked(
  int64_t id,
  DeleteResultCallback &&cb
)
{
    auto sharedCb = std::make_shared<DeleteResultCallback>(std::move(cb));
    if (!dbClientMaster_)
    {
        if (*sharedCb)
            (*sharedCb)(RepoStatus::StorageError);
        return;
    }
    try
    {
        Mapper<Oauth2DelegationPolicies> mapper(dbClientMaster_);
        mapper.deleteByPrimaryKey(
          id,
          [sharedCb](const size_t count) {
              if (*sharedCb)
                  (*sharedCb)(count > 0 ? RepoStatus::Ok : RepoStatus::NotFound);
          },
          [sharedCb](const DrogonDbException &e) {
              LOG_ERROR << "deletePolicyChecked DB error: " << e.base().what();
              if (*sharedCb)
                  (*sharedCb)(RepoStatus::StorageError);
          }
        );
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "deletePolicyChecked exception: " << e.what();
        if (*sharedCb)
            (*sharedCb)(RepoStatus::StorageError);
    }
    catch (...)
    {
        if (*sharedCb)
            (*sharedCb)(RepoStatus::StorageError);
    }
}

}  // namespace fulla::storage::postgres
