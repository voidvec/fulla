// IWebhookRepository.h
//
// P2-2b: storage port for webhook subscriptions (`webhook_subscriptions`) and
// delivery/retry records (`webhook_deliveries`).
//
// Convention: async-callback port matching IUpstreamProviderRepository.h
// (callback-style, no futures, no coroutines); implementations must deliver
// exactly one callback per call, including on failure
// (see .claude/rules/db-operations.md).

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fulla::identity
{

struct WebhookSubscriptionRecord
{
    int32_t id = 0;
    std::string endpointUrl;
    std::string secret;
    // Empty vector = subscribe to all events in audit_events::kAllEvents.
    std::vector<std::string> events;
    // Fail-closed marker when stored DB events JSON failed lossless parsing.
    bool eventsCorrupted = false;
    std::string description;
    bool enabled = true;
    std::string createdAt;
    std::string updatedAt;
};

struct WebhookDeliveryRecord
{
    int64_t id = 0;
    int32_t subscriptionId = 0;
    std::string eventAction;
    std::string eventId;
    std::string payloadJson;
    std::string status = "pending";  // "pending" | "delivered" | "dead"
    int32_t attemptCount = 0;
    std::optional<int32_t> lastHttpStatus;
    std::string lastError;
    // Unix epoch seconds for next retry; 0 means no retry scheduled (NULL).
    int64_t nextAttemptAtEpoch = 0;
};

class IWebhookRepository
{
  public:
    virtual ~IWebhookRepository() = default;

    using ListCallback = std::function<void(bool ok, std::vector<WebhookSubscriptionRecord> records)>;
    using FindCallback = std::function<void(bool ok, std::optional<WebhookSubscriptionRecord> record)>;
    // ok=false + error carries a stable token ("not_found", "db_error", etc.).
    using MutationCallback = std::function<
      void(bool ok, const std::string &error, std::optional<WebhookSubscriptionRecord> record)>;

    using DeliveryListCallback = std::function<void(bool ok, std::vector<WebhookDeliveryRecord> records)>;
    using DeliveryMutationCallback = std::function<
      void(bool ok, const std::string &error, std::optional<WebhookDeliveryRecord> record)>;
    using PurgeCallback = std::function<void(bool ok, const std::string &error, int64_t deletedCount)>;

    virtual void listAll(ListCallback &&cb) = 0;
    virtual void listEnabled(ListCallback &&cb) = 0;
    virtual void findById(int32_t id, FindCallback &&cb) = 0;

    virtual void insertSubscription(const WebhookSubscriptionRecord &record, MutationCallback &&cb) = 0;
    virtual void updateSubscription(int32_t id,
                                    const WebhookSubscriptionRecord &record,
                                    MutationCallback &&cb) = 0;
    virtual void updateSecret(int32_t id, const std::string &newSecret, MutationCallback &&cb) = 0;
    virtual void deleteById(int32_t id, MutationCallback &&cb) = 0;

    virtual void insertDelivery(const WebhookDeliveryRecord &delivery,
                                DeliveryMutationCallback &&cb) = 0;
    virtual void updateDelivery(const WebhookDeliveryRecord &delivery,
                                DeliveryMutationCallback &&cb) = 0;
    virtual void listDueDeliveries(int64_t nowEpoch, int32_t limit, DeliveryListCallback &&cb) = 0;
    // Atomically claims due ('pending') and stale ('delivering') deliveries for this worker.
    virtual void claimDueDeliveries(int64_t nowEpoch,
                                    int32_t limit,
                                    int64_t staleDeliveringSeconds,
                                    DeliveryListCallback &&cb) = 0;
    // Documented batch retention cleanup for terminal deliveries older than cutoffEpoch.
    virtual void purgeOldDeliveries(int64_t cutoffEpoch, PurgeCallback &&cb) = 0;
};

}  // namespace fulla::identity
