#pragma once

// P2-2b: adapter-layer Postgres implementation of
// fulla::identity::IWebhookRepository against the generated
// WebhookSubscriptions and WebhookDeliveries ORM models.
//
// Follows .claude/rules/db-operations.md: async-callback Mapper + Criteria,
// every Mapper construction individually guarded with try/catch, and every
// failure delivered via the callback.

#include <fulla/identity/IWebhookRepository.h>

#include <drogon/orm/DbClient.h>

#include <memory>

namespace fulla::storage::postgres
{

class PostgresWebhookRepository
    : public fulla::identity::IWebhookRepository,
      public std::enable_shared_from_this<PostgresWebhookRepository>
{
  public:
    explicit PostgresWebhookRepository(::drogon::orm::DbClientPtr dbClient)
        : dbClient_(std::move(dbClient))
    {
    }

    void listAll(ListCallback &&cb) override;
    void listEnabled(ListCallback &&cb) override;
    void findById(int32_t id, FindCallback &&cb) override;

    void insertSubscription(const fulla::identity::WebhookSubscriptionRecord &record,
                            MutationCallback &&cb) override;
    void updateSubscription(int32_t id,
                            const fulla::identity::WebhookSubscriptionRecord &record,
                            MutationCallback &&cb) override;
    void updateSecret(int32_t id,
                      const std::string &newSecret,
                      MutationCallback &&cb) override;
    void deleteById(int32_t id, MutationCallback &&cb) override;

    void insertDelivery(const fulla::identity::WebhookDeliveryRecord &delivery,
                        DeliveryMutationCallback &&cb) override;
    void updateDelivery(const fulla::identity::WebhookDeliveryRecord &delivery,
                        DeliveryMutationCallback &&cb) override;
    void listDueDeliveries(int64_t nowEpoch,
                           int32_t limit,
                           DeliveryListCallback &&cb) override;
    void claimDueDeliveries(int64_t nowEpoch,
                            int32_t limit,
                            int64_t staleDeliveringSeconds,
                            DeliveryListCallback &&cb) override;
    void purgeOldDeliveries(int64_t cutoffEpoch, PurgeCallback &&cb) override;

  private:
    ::drogon::orm::DbClientPtr dbClient_;
};

}  // namespace fulla::storage::postgres
