// WebhookDeliveryService.cc
//
// P2-2b: domain-layer webhook validation, HMAC-SHA256 signing, retry
// decision, and asynchronous event dispatch. Zero Drogon/Trantor deps.

#include <fulla/identity/WebhookDeliveryService.h>

#include <fulla/common/observability/AuditActions.h>

#include <json/json.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <map>
#include <set>
#include <utility>

namespace fulla::identity
{

namespace
{
constexpr size_t kMaxEndpointUrlLen = 1024;
constexpr size_t kMaxErrorLen = 512;

std::string toLowerHex(const std::vector<unsigned char> &bytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char b : bytes)
    {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::string truncateError(std::string err)
{
    if (err.size() > kMaxErrorLen)
    {
        err.resize(kMaxErrorLen);
    }
    return err;
}
}  // namespace

WebhookDeliveryService::WebhookDeliveryService(
  std::shared_ptr<IWebhookRepository> repo,
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<fulla::common::ports::IClock> clock,
  HttpPostJson httpPostJson,
  IdGenerator idGenerator,
  LogCallback warnLogger)
    : repo_(std::move(repo)),
      crypto_(std::move(crypto)),
      clock_(std::move(clock)),
      httpPostJson_(std::move(httpPostJson)),
      idGenerator_(std::move(idGenerator)),
      warnLogger_(std::move(warnLogger))
{
}

bool WebhookDeliveryService::validateEndpointUrl(const std::string &url, std::string &detail)
{
    if (url.empty())
    {
        detail = "endpoint_url is required";
        return false;
    }
    if (url.size() > kMaxEndpointUrlLen)
    {
        detail = "endpoint_url exceeds maximum length of 1024 characters";
        return false;
    }
    constexpr std::string_view kHttpsPrefix = "https://";
    if (url.size() <= kHttpsPrefix.size() ||
        url.compare(0, kHttpsPrefix.size(), kHttpsPrefix) != 0)
    {
        detail = "endpoint_url must use https://";
        return false;
    }
    for (unsigned char c : url)
    {
        if (std::isspace(c) || c < 0x20 || c == 0x7F)
        {
            detail = "endpoint_url must not contain whitespace or control characters";
            return false;
        }
    }
    const auto slashPos = url.find('/', kHttpsPrefix.size());
    const std::string authority =
      slashPos == std::string::npos
        ? url.substr(kHttpsPrefix.size())
        : url.substr(kHttpsPrefix.size(), slashPos - kHttpsPrefix.size());
    if (authority.empty() || authority.front() == ':' || authority.front() == '.')
    {
        detail = "endpoint_url must contain a valid host";
        return false;
    }
    return true;
}

bool WebhookDeliveryService::validateEvents(const std::vector<std::string> &events,
                                            std::string &invalidEvent)
{
    invalidEvent.clear();
    for (const auto &ev : events)
    {
        if (!fulla::common::observability::audit_events::isKnownEvent(ev))
        {
            invalidEvent = ev;
            return false;
        }
    }
    return true;
}

std::vector<std::string> WebhookDeliveryService::normalizeEvents(
  const std::vector<std::string> &events)
{
    std::set<std::string> unique(events.begin(), events.end());
    return std::vector<std::string>(unique.begin(), unique.end());
}

bool WebhookDeliveryService::matchesSubscription(const WebhookSubscriptionRecord &sub,
                                                 std::string_view eventAction)
{
    if (!sub.enabled)
    {
        return false;
    }
    if (sub.events.empty())
    {
        return true;
    }
    return std::any_of(sub.events.begin(), sub.events.end(), [eventAction](const std::string &e) {
        return e == eventAction;
    });
}

std::string WebhookDeliveryService::computeSignatureHeader(
  fulla::common::ports::ICryptoProvider &crypto,
  const std::string &secret,
  const std::string &rawBody)
{
    const auto mac = crypto.hmacSha256(secret, rawBody);
    return "sha256=" + toLowerHex(mac);
}

std::string WebhookDeliveryService::generateSecret(fulla::common::ports::ICryptoProvider &crypto)
{
    std::vector<unsigned char> randomBytes(32, 0);
    if (!crypto.secureRandomBytes(randomBytes.data(), randomBytes.size()))
    {
        return {};
    }
    return "whsec_" + toLowerHex(randomBytes);
}

WebhookDeliveryService::RetryDecision WebhookDeliveryService::decideRetry(int32_t failedAttempts)
{
    if (failedAttempts <= 0)
    {
        return {false, "dead", 0};
    }
    const size_t idx = static_cast<size_t>(failedAttempts - 1);
    if (idx < kRetryBackoffSeconds.size())
    {
        return {true, "pending", kRetryBackoffSeconds[idx]};
    }
    return {false, "dead", 0};
}

std::string WebhookDeliveryService::serializeEventPayload(
  const fulla::common::observability::AuditEvent &event,
  const std::string &eventId,
  int64_t timestampEpoch)
{
    Json::Value root(Json::objectValue);
    root["id"] = eventId;
    root["event"] = event.action;
    root["timestamp"] = static_cast<Json::Int64>(timestampEpoch);
    root["outcome"] = event.outcome;

    Json::Value actor(Json::objectValue);
    actor["type"] = event.actorType;
    actor["id"] = event.actorId;
    root["actor"] = actor;

    Json::Value target(Json::objectValue);
    target["type"] = event.targetType;
    target["id"] = event.targetId;
    root["target"] = target;

    if (!event.orgId.empty())
    {
        root["org_id"] = event.orgId;
    }
    if (!event.requestId.empty())
    {
        root["request_id"] = event.requestId;
    }
    if (!event.details.isNull())
    {
        root["details"] = event.details;
    }
    else
    {
        root["details"] = Json::Value(Json::objectValue);
    }

    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, root);
}

void WebhookDeliveryService::refreshSubscriptions(std::function<void()> &&done)
{
    auto sharedDone = std::make_shared<std::function<void()>>(std::move(done));
    if (!repo_)
    {
        if (*sharedDone)
            (*sharedDone)();
        return;
    }
    auto self = shared_from_this();
    repo_->listEnabled([self, sharedDone](std::vector<WebhookSubscriptionRecord> records) {
        {
            std::lock_guard<std::mutex> lock(self->subscriptionsMutex_);
            self->enabledSubscriptions_ = std::move(records);
        }
        if (*sharedDone)
        {
            (*sharedDone)();
        }
    });
}

void WebhookDeliveryService::dispatchEvent(const fulla::common::observability::AuditEvent &event)
{
    if (!repo_ || !crypto_ || !clock_)
    {
        return;
    }

    std::vector<WebhookSubscriptionRecord> matched;
    {
        std::lock_guard<std::mutex> lock(subscriptionsMutex_);
        for (const auto &sub : enabledSubscriptions_)
        {
            if (matchesSubscription(sub, event.action))
            {
                matched.push_back(sub);
            }
        }
    }
    if (matched.empty())
    {
        return;
    }

    const int64_t nowEpoch = clock_->nowSeconds();
    const std::string eventId = nextEventId();
    const std::string payloadJson = serializeEventPayload(event, eventId, nowEpoch);

    auto self = shared_from_this();
    for (const auto &sub : matched)
    {
        WebhookDeliveryRecord delivery;
        delivery.subscriptionId = sub.id;
        delivery.eventAction = event.action;
        delivery.eventId = eventId;
        delivery.payloadJson = payloadJson;
        delivery.status = "pending";
        delivery.attemptCount = 0;
        delivery.nextAttemptAtEpoch = nowEpoch;

        repo_->insertDelivery(
          delivery,
          [self, sub](bool ok, const std::string &error, std::optional<WebhookDeliveryRecord> inserted) {
              if (!ok || !inserted)
              {
                  self->logWarn("WebhookDeliveryService insertDelivery failed: " + error);
                  return;
              }
              self->attemptDelivery(sub, *inserted);
          });
    }
}

void WebhookDeliveryService::processDueRetries(int32_t batchLimit,
                                               std::function<void(size_t processed)> &&done)
{
    auto sharedDone = std::make_shared<std::function<void(size_t)>>(std::move(done));
    if (!repo_ || !clock_)
    {
        if (*sharedDone)
            (*sharedDone)(0);
        return;
    }

    const int64_t nowEpoch = clock_->nowSeconds();
    auto self = shared_from_this();
    repo_->listDueDeliveries(
      nowEpoch,
      batchLimit,
      [self, sharedDone](std::vector<WebhookDeliveryRecord> deliveries) {
          if (deliveries.empty())
          {
              if (*sharedDone)
                  (*sharedDone)(0);
              return;
          }

          std::map<int32_t, WebhookSubscriptionRecord> activeById;
          {
              std::lock_guard<std::mutex> lock(self->subscriptionsMutex_);
              for (const auto &sub : self->enabledSubscriptions_)
              {
                  activeById[sub.id] = sub;
              }
          }

          const size_t total = deliveries.size();
          auto remaining = std::make_shared<std::atomic<size_t>>(total);
          auto finishOne = [sharedDone, remaining, total]() {
              if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
              {
                  if (*sharedDone)
                      (*sharedDone)(total);
              }
          };

          for (auto &delivery : deliveries)
          {
              auto it = activeById.find(delivery.subscriptionId);
              if (it == activeById.end() || !matchesSubscription(it->second, delivery.eventAction))
              {
                  delivery.status = "dead";
                  delivery.lastError = "subscription disabled or deleted";
                  delivery.nextAttemptAtEpoch = 0;
                  self->repo_->updateDelivery(
                    delivery,
                    [self, finishOne](bool ok, const std::string &error, std::optional<WebhookDeliveryRecord>) {
                        if (!ok)
                            self->logWarn("WebhookDeliveryService mark dead failed: " + error);
                        finishOne();
                    });
                  continue;
              }

              self->attemptDelivery(it->second, std::move(delivery), [finishOne]() { finishOne(); });
          }
      });
}

void WebhookDeliveryService::attemptDelivery(const WebhookSubscriptionRecord &sub,
                                             WebhookDeliveryRecord delivery,
                                             std::function<void()> &&done)
{
    auto sharedDone = std::make_shared<std::function<void()>>(std::move(done));
    if (!repo_ || !crypto_ || !clock_)
    {
        if (*sharedDone)
            (*sharedDone)();
        return;
    }

    const std::string body = delivery.payloadJson;
    const std::string signature = computeSignatureHeader(*crypto_, sub.secret, body);
    const std::vector<std::pair<std::string, std::string>> headers = {
      {"X-Fulla-Signature", signature},
      {"X-Fulla-Event", delivery.eventAction},
      {"X-Fulla-Delivery", delivery.eventId},
    };
    const std::string endpointUrl = sub.endpointUrl;

    auto self = shared_from_this();
    auto handleResult = [self, delivery = std::move(delivery), sharedDone](
                          bool transportOk, int statusCode, std::string error) mutable {
        delivery.attemptCount += 1;
        if (statusCode > 0)
        {
            delivery.lastHttpStatus = statusCode;
        }
        else
        {
            delivery.lastHttpStatus.reset();
        }

        if (transportOk && statusCode >= 200 && statusCode < 300)
        {
            delivery.status = "delivered";
            delivery.lastError.clear();
            delivery.nextAttemptAtEpoch = 0;
        }
        else
        {
            if (error.empty())
            {
                error = transportOk ? ("HTTP " + std::to_string(statusCode)) : "transport error";
            }
            delivery.lastError = truncateError(std::move(error));
            const auto decision = decideRetry(delivery.attemptCount);
            delivery.status = decision.nextStatus;
            delivery.nextAttemptAtEpoch =
              decision.shouldRetry ? (self->clock_->nowSeconds() + decision.delaySeconds) : 0;
        }

        self->repo_->updateDelivery(
          delivery,
          [self, sharedDone](bool ok, const std::string &dbError, std::optional<WebhookDeliveryRecord>) {
              if (!ok)
              {
                  self->logWarn("WebhookDeliveryService updateDelivery failed: " + dbError);
              }
              if (*sharedDone)
              {
                  (*sharedDone)();
              }
          });
    };

    if (!httpPostJson_)
    {
        handleResult(false, 0, "http transport not configured");
        return;
    }

    httpPostJson_(endpointUrl, body, headers, std::move(handleResult));
}

std::string WebhookDeliveryService::nextEventId() const
{
    if (idGenerator_)
    {
        std::string id = idGenerator_();
        if (!id.empty())
        {
            return id;
        }
    }
    if (crypto_)
    {
        std::array<unsigned char, 16> bytes{};
        if (crypto_->secureRandomBytes(bytes.data(), bytes.size()))
        {
            return "evt_" + toLowerHex(std::vector<unsigned char>(bytes.begin(), bytes.end()));
        }
    }
    return "evt_" + std::to_string(clock_ ? clock_->nowMilliseconds() : 0);
}

void WebhookDeliveryService::logWarn(const std::string &msg) const
{
    if (warnLogger_)
    {
        warnLogger_(msg);
    }
}

}  // namespace fulla::identity
