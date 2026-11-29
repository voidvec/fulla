// WebhookDeliveryService.h
//
// P2-2b: framework-agnostic webhook subscription validator, HMAC-SHA256
// signer, exponential-backoff scheduler, and asynchronous event dispatcher.
//
// Layering: Domain (libs/identity) -- zero Drogon/Trantor dependencies.
// Outbound HTTP POST transport is injected via HttpPostJson from the
// adapter/assembly layer (IdentityAssembly).
//
// Lifetime: inherits std::enable_shared_from_this; async continuations always
// capture `auto self = shared_from_this()`, never `[this]`.

#pragma once

#include <fulla/common/observability/AuditEvent.h>
#include <fulla/common/ports/IClock.h>
#include <fulla/common/ports/ICryptoProvider.h>
#include <fulla/identity/IWebhookRepository.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fulla::identity
{

class WebhookDeliveryService : public std::enable_shared_from_this<WebhookDeliveryService>
{
  public:
    // Retry backoff delays after failed attempts 1, 2, 3: 1m, 5m, 30m.
    // After 3 retries (4th failure overall), the delivery is marked "dead".
    static constexpr std::array<int64_t, 3> kRetryBackoffSeconds = {60, 300, 1800};
    // Claimed 'delivering' rows older than 5 minutes are eligible for reclaim.
    static constexpr int64_t kStaleDeliveringSeconds = 300;

    using PostCallback =
      std::function<void(bool transportOk, int statusCode, std::string error)>;
    using HttpPostJson = std::function<void(
      const std::string &url,
      const std::string &body,
      const std::vector<std::pair<std::string, std::string>> &headers,
      PostCallback &&cb)>;
    using HostResolver =
      std::function<bool(const std::string &host, std::vector<std::string> &resolvedIps)>;
    using IdGenerator = std::function<std::string()>;
    using LogCallback = std::function<void(const std::string &message)>;

    struct RetryDecision
    {
        bool shouldRetry = false;
        std::string nextStatus;
        int64_t delaySeconds = 0;
    };

    WebhookDeliveryService(
      std::shared_ptr<IWebhookRepository> repo,
      std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
      std::shared_ptr<fulla::common::ports::IClock> clock,
      HttpPostJson httpPostJson,
      IdGenerator idGenerator = nullptr,
      LogCallback warnLogger = nullptr,
      bool allowPrivateTargets = false,
      HostResolver hostResolver = nullptr);

    // Pure domain validation & protocol helpers (unit-tested without DB/HTTP).
    static bool extractHostFromHttpsUrl(const std::string &url, std::string &hostOut);
    static bool isPrivateOrReservedIp(std::string_view ipText);
    static bool validateEndpointUrl(const std::string &url,
                                    std::string &detail,
                                    bool allowPrivateTargets = false);
    bool validateEndpointForRegistration(const std::string &url, std::string &detail) const;
    static bool validateEvents(const std::vector<std::string> &events, std::string &invalidEvent);
    static std::vector<std::string> normalizeEvents(const std::vector<std::string> &events);
    static bool matchesSubscription(const WebhookSubscriptionRecord &sub,
                                    std::string_view eventAction);

    // Computes "sha256=<lowercase hex>" HMAC-SHA256 over "<timestampEpoch>.<rawBody>".
    static std::string computeSignatureHeader(fulla::common::ports::ICryptoProvider &crypto,
                                              const std::string &secret,
                                              int64_t timestampEpoch,
                                              const std::string &rawBody);

    // Generates a new "whsec_<64 hex chars>" signing secret.
    static std::string generateSecret(fulla::common::ports::ICryptoProvider &crypto);

    // Maps failed attempt count (1-based) to retry schedule or terminal "dead".
    static RetryDecision decideRetry(int32_t failedAttempts);

    // Serializes an AuditEvent into canonical compact JSON for webhook delivery.
    static std::string serializeEventPayload(const fulla::common::observability::AuditEvent &event,
                                             const std::string &eventId,
                                             int64_t timestampEpoch);

    std::shared_ptr<IWebhookRepository> repository() const
    {
        return repo_;
    }

    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto() const
    {
        return crypto_;
    }

    bool allowPrivateTargets() const
    {
        return allowPrivateTargets_;
    }

    // Refreshes the in-memory enabled subscription snapshot from repository.
    void refreshSubscriptions(std::function<void()> &&done = nullptr);

    // Asynchronously dispatches an audit event to all matching enabled subscriptions.
    void dispatchEvent(const fulla::common::observability::AuditEvent &event);

    // Atomically claims due pending/stale deliveries and executes one attempt each.
    void processDueRetries(int32_t batchLimit = 50,
                           std::function<void(size_t processed)> &&done = nullptr);

    // Purges terminal ('delivered' / 'dead') rows older than retentionDays.
    void purgeExpiredDeliveries(
      int32_t retentionDays,
      std::function<void(bool ok, int64_t deleted)> &&done = nullptr);

  private:
    void attemptDelivery(const WebhookSubscriptionRecord &sub,
                         WebhookDeliveryRecord delivery,
                         std::function<void()> &&done = nullptr);
    std::string nextEventId() const;
    void logWarn(const std::string &msg) const;

    std::shared_ptr<IWebhookRepository> repo_;
    std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto_;
    std::shared_ptr<fulla::common::ports::IClock> clock_;
    HttpPostJson httpPostJson_;
    IdGenerator idGenerator_;
    LogCallback warnLogger_;
    bool allowPrivateTargets_ = false;
    HostResolver hostResolver_;

    std::atomic<bool> retryInFlight_{false};
    mutable std::mutex subscriptionsMutex_;
    bool subscriptionsLoaded_ = false;
    bool subscriptionsHealthy_ = false;
    std::vector<WebhookSubscriptionRecord> enabledSubscriptions_;
};

}  // namespace fulla::identity
