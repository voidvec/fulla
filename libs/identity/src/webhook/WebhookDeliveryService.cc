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

std::string toLowerAscii(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input)
    {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool parseValidPort(std::string_view portText)
{
    if (portText.empty() || portText.size() > 5)
    {
        return false;
    }
    uint32_t value = 0;
    for (unsigned char c : portText)
    {
        if (!std::isdigit(c))
        {
            return false;
        }
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    return value >= 1 && value <= 65535;
}

bool parseIpv4Bytes(std::string_view text, std::array<uint8_t, 4> &out)
{
    size_t pos = 0;
    for (size_t octet = 0; octet < 4; ++octet)
    {
        if (pos >= text.size())
        {
            return false;
        }
        const size_t dot = (octet < 3) ? text.find('.', pos) : text.size();
        if (octet < 3 && dot == std::string_view::npos)
        {
            return false;
        }
        const std::string_view part = text.substr(pos, dot - pos);
        if (part.empty() || part.size() > 3)
        {
            return false;
        }
        if (part.size() > 1 && part.front() == '0')
        {
            return false;
        }
        uint32_t val = 0;
        for (unsigned char c : part)
        {
            if (!std::isdigit(c))
            {
                return false;
            }
            val = val * 10 + static_cast<uint32_t>(c - '0');
        }
        if (val > 255)
        {
            return false;
        }
        out[octet] = static_cast<uint8_t>(val);
        pos = dot + 1;
    }
    return pos == text.size() + 1;
}

bool isPrivateIpv4Bytes(const std::array<uint8_t, 4> &b)
{
    if (b[0] == 0)
        return true;  // 0.0.0.0/8 (unspecified / "this host")
    if (b[0] == 10)
        return true;  // 10.0.0.0/8 (RFC 1918)
    if (b[0] == 100 && b[1] >= 64 && b[1] <= 127)
        return true;  // 100.64.0.0/10 (CGNAT)
    if (b[0] == 127)
        return true;  // 127.0.0.0/8 (loopback)
    if (b[0] == 169 && b[1] == 254)
        return true;  // 169.254.0.0/16 (link-local / cloud metadata)
    if (b[0] == 172 && b[1] >= 16 && b[1] <= 31)
        return true;  // 172.16.0.0/12 (RFC 1918)
    if (b[0] == 192 && b[1] == 0 && b[2] == 0)
        return true;  // 192.0.0.0/24 (IETF protocol assignments)
    if (b[0] == 192 && b[1] == 168)
        return true;  // 192.168.0.0/16 (RFC 1918)
    if (b[0] == 198 && (b[1] == 18 || b[1] == 19))
        return true;  // 198.18.0.0/15 (benchmarking)
    if (b[0] >= 224)
        return true;  // 224.0.0.0/4 multicast + 240.0.0.0/4 reserved
    return false;
}

bool parseIpv6Words(std::string_view text, std::array<uint16_t, 8> &out)
{
    out.fill(0);
    if (text.empty())
    {
        return false;
    }
    const size_t doubleColon = text.find("::");
    if (doubleColon != std::string_view::npos &&
        text.find("::", doubleColon + 2) != std::string_view::npos)
    {
        return false;  // Multiple '::' compressions invalid.
    }

    auto parseSide = [](std::string_view side, std::vector<uint16_t> &words) -> bool {
        if (side.empty())
        {
            return true;
        }
        size_t pos = 0;
        while (pos <= side.size())
        {
            const size_t colon = side.find(':', pos);
            const std::string_view token =
              (colon == std::string_view::npos) ? side.substr(pos) : side.substr(pos, colon - pos);
            if (token.empty())
            {
                return false;
            }
            if (token.find('.') != std::string_view::npos)
            {
                if (colon != std::string_view::npos)
                {
                    return false;  // Embedded IPv4 may only appear as the last group.
                }
                std::array<uint8_t, 4> v4{};
                if (!parseIpv4Bytes(token, v4))
                {
                    return false;
                }
                words.push_back(static_cast<uint16_t>((v4[0] << 8) | v4[1]));
                words.push_back(static_cast<uint16_t>((v4[2] << 8) | v4[3]));
                return true;
            }
            if (token.size() > 4)
            {
                return false;
            }
            uint32_t word = 0;
            for (unsigned char c : token)
            {
                if (!std::isxdigit(c))
                {
                    return false;
                }
                word <<= 4;
                if (c >= '0' && c <= '9')
                    word |= static_cast<uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f')
                    word |= static_cast<uint32_t>(c - 'a' + 10);
                else
                    word |= static_cast<uint32_t>(c - 'A' + 10);
            }
            words.push_back(static_cast<uint16_t>(word));
            if (colon == std::string_view::npos)
            {
                return true;
            }
            pos = colon + 1;
            if (pos == side.size())
            {
                return false;  // Trailing ':'
            }
        }
        return true;
    };

    if (doubleColon == std::string_view::npos)
    {
        std::vector<uint16_t> words;
        if (!parseSide(text, words) || words.size() != 8)
        {
            return false;
        }
        for (size_t i = 0; i < 8; ++i)
        {
            out[i] = words[i];
        }
        return true;
    }

    std::vector<uint16_t> left;
    std::vector<uint16_t> right;
    if (!parseSide(text.substr(0, doubleColon), left) ||
        !parseSide(text.substr(doubleColon + 2), right))
    {
        return false;
    }
    if (left.size() + right.size() >= 8)
    {
        return false;
    }
    for (size_t i = 0; i < left.size(); ++i)
    {
        out[i] = left[i];
    }
    const size_t rightStart = 8 - right.size();
    for (size_t i = 0; i < right.size(); ++i)
    {
        out[rightStart + i] = right[i];
    }
    return true;
}

bool isNumericSingleLabelHost(std::string_view host)
{
    if (host.empty() || host.find('.') != std::string_view::npos)
    {
        return false;
    }
    if (host.size() > 2 && host[0] == '0' && (host[1] == 'x' || host[1] == 'X'))
    {
        return std::all_of(host.begin() + 2, host.end(), [](unsigned char c) {
            return std::isxdigit(c) != 0;
        });
    }
    return std::all_of(host.begin(), host.end(), [](unsigned char c) {
        return std::isdigit(c) != 0;
    });
}
}  // namespace

WebhookDeliveryService::WebhookDeliveryService(
  std::shared_ptr<IWebhookRepository> repo,
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<fulla::common::ports::IClock> clock,
  HttpPostJson httpPostJson,
  IdGenerator idGenerator,
  LogCallback warnLogger,
  bool allowPrivateTargets,
  HostResolver hostResolver)
    : repo_(std::move(repo)),
      crypto_(std::move(crypto)),
      clock_(std::move(clock)),
      httpPostJson_(std::move(httpPostJson)),
      idGenerator_(std::move(idGenerator)),
      warnLogger_(std::move(warnLogger)),
      allowPrivateTargets_(allowPrivateTargets),
      hostResolver_(std::move(hostResolver))
{
}

bool WebhookDeliveryService::extractHostFromHttpsUrl(const std::string &url, std::string &hostOut)
{
    hostOut.clear();
    constexpr std::string_view kHttpsPrefix = "https://";
    if (url.size() <= kHttpsPrefix.size() ||
        url.compare(0, kHttpsPrefix.size(), kHttpsPrefix) != 0)
    {
        return false;
    }
    const size_t authStart = kHttpsPrefix.size();
    size_t authEnd = url.find_first_of("/?#", authStart);
    if (authEnd == std::string::npos)
    {
        authEnd = url.size();
    }
    const std::string_view authority(url.data() + authStart, authEnd - authStart);
    if (authority.empty() || authority.find('@') != std::string_view::npos)
    {
        return false;
    }

    if (authority.front() == '[')
    {
        const size_t closeBracket = authority.find(']');
        if (closeBracket == std::string_view::npos || closeBracket <= 1)
        {
            return false;
        }
        const std::string_view hostPart = authority.substr(1, closeBracket - 1);
        const std::string_view rest = authority.substr(closeBracket + 1);
        if (!rest.empty())
        {
            if (rest.front() != ':' || !parseValidPort(rest.substr(1)))
            {
                return false;
            }
        }
        std::array<uint16_t, 8> v6{};
        if (!parseIpv6Words(hostPart, v6))
        {
            return false;
        }
        hostOut = toLowerAscii(hostPart);
        return true;
    }

    const size_t colon = authority.find(':');
    std::string_view hostPart = authority;
    if (colon != std::string_view::npos)
    {
        hostPart = authority.substr(0, colon);
        const std::string_view portPart = authority.substr(colon + 1);
        if (portPart.find(':') != std::string_view::npos || !parseValidPort(portPart))
        {
            return false;
        }
    }
    if (hostPart.empty() || hostPart.front() == '.' || hostPart.back() == '.')
    {
        return false;
    }
    hostOut = toLowerAscii(hostPart);
    return true;
}

bool WebhookDeliveryService::isPrivateOrReservedIp(std::string_view ipText)
{
    if (ipText.size() >= 2 && ipText.front() == '[' && ipText.back() == ']')
    {
        ipText = ipText.substr(1, ipText.size() - 2);
    }
    const size_t zonePos = ipText.find('%');
    if (zonePos != std::string_view::npos)
    {
        ipText = ipText.substr(0, zonePos);
    }
    if (ipText.empty())
    {
        return false;
    }

    std::array<uint8_t, 4> v4{};
    if (parseIpv4Bytes(ipText, v4))
    {
        return isPrivateIpv4Bytes(v4);
    }

    std::array<uint16_t, 8> v6{};
    if (!parseIpv6Words(ipText, v6))
    {
        return false;
    }
    const bool allZeroPrefix =
      (v6[0] == 0 && v6[1] == 0 && v6[2] == 0 && v6[3] == 0 && v6[4] == 0);
    // Unspecified (::) and loopback (::1).
    if (allZeroPrefix && v6[5] == 0 && v6[6] == 0 && (v6[7] == 0 || v6[7] == 1))
    {
        return true;
    }
    // IPv4-mapped (::ffff:0:0/96) or IPv4-compatible (::/96).
    if (allZeroPrefix && (v6[5] == 0xffff || v6[5] == 0))
    {
        const std::array<uint8_t, 4> mapped = {
          static_cast<uint8_t>((v6[6] >> 8) & 0xff),
          static_cast<uint8_t>(v6[6] & 0xff),
          static_cast<uint8_t>((v6[7] >> 8) & 0xff),
          static_cast<uint8_t>(v6[7] & 0xff),
        };
        return isPrivateIpv4Bytes(mapped);
    }
    // Link-local fe80::/10, ULA fc00::/7, multicast ff00::/8.
    if ((v6[0] & 0xffc0) == 0xfe80 || (v6[0] & 0xfe00) == 0xfc00 ||
        (v6[0] & 0xff00) == 0xff00)
    {
        return true;
    }
    return false;
}

bool WebhookDeliveryService::validateEndpointUrl(const std::string &url,
                                                 std::string &detail,
                                                 bool allowPrivateTargets)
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
    std::string host;
    if (!extractHostFromHttpsUrl(url, host))
    {
        detail = "endpoint_url must contain a valid host";
        return false;
    }
    if (!allowPrivateTargets)
    {
        auto endsWith = [](const std::string &value, std::string_view suffix) {
            return value.size() >= suffix.size() &&
                   value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        if (host == "localhost" || endsWith(host, ".localhost") || endsWith(host, ".local") ||
            isNumericSingleLabelHost(host) || isPrivateOrReservedIp(host))
        {
            detail = "endpoint_url target host is loopback, private, or link-local";
            return false;
        }
    }
    return true;
}

bool WebhookDeliveryService::validateEndpointForRegistration(const std::string &url,
                                                             std::string &detail) const
{
    if (!validateEndpointUrl(url, detail, allowPrivateTargets_))
    {
        return false;
    }
    if (!allowPrivateTargets_ && hostResolver_)
    {
        std::string host;
        if (!extractHostFromHttpsUrl(url, host))
        {
            detail = "endpoint_url must contain a valid host";
            return false;
        }
        std::vector<std::string> resolvedIps;
        if (hostResolver_(host, resolvedIps))
        {
            for (const auto &ip : resolvedIps)
            {
                if (isPrivateOrReservedIp(ip))
                {
                    detail = "endpoint_url resolves to a loopback, private, or link-local address";
                    return false;
                }
            }
        }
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
    if (!sub.enabled || sub.eventsCorrupted)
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
  int64_t timestampEpoch,
  const std::string &rawBody)
{
    const std::string signedPayload = std::to_string(timestampEpoch) + "." + rawBody;
    const auto mac = crypto.hmacSha256(secret, signedPayload);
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
    repo_->listEnabled(
      [self, sharedDone](bool ok, std::vector<WebhookSubscriptionRecord> records) {
          if (!ok)
          {
              {
                  std::lock_guard<std::mutex> lock(self->subscriptionsMutex_);
                  self->subscriptionsHealthy_ = false;
              }
              self->logWarn(
                "WebhookDeliveryService refreshSubscriptions failed; preserving previous "
                "snapshot");
          }
          else
          {
              records.erase(
                std::remove_if(
                  records.begin(),
                  records.end(),
                  [](const WebhookSubscriptionRecord &sub) { return sub.eventsCorrupted; }),
                records.end());
              {
                  std::lock_guard<std::mutex> lock(self->subscriptionsMutex_);
                  self->enabledSubscriptions_ = std::move(records);
                  self->subscriptionsLoaded_ = true;
                  self->subscriptionsHealthy_ = true;
              }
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

    bool expected = false;
    if (!retryInFlight_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        if (*sharedDone)
            (*sharedDone)(0);
        return;
    }

    const int64_t nowEpoch = clock_->nowSeconds();
    auto self = shared_from_this();
    auto releaseAndFinish = [self, sharedDone](size_t count) {
        self->retryInFlight_.store(false, std::memory_order_release);
        if (*sharedDone)
        {
            (*sharedDone)(count);
        }
    };

    repo_->claimDueDeliveries(
      nowEpoch,
      batchLimit,
      kStaleDeliveringSeconds,
      [self, releaseAndFinish](bool ok, std::vector<WebhookDeliveryRecord> deliveries) {
          if (!ok)
          {
              self->logWarn("WebhookDeliveryService claimDueDeliveries failed");
              releaseAndFinish(0);
              return;
          }
          if (deliveries.empty())
          {
              releaseAndFinish(0);
              return;
          }

          bool snapshotHealthy = false;
          std::map<int32_t, WebhookSubscriptionRecord> activeById;
          {
              std::lock_guard<std::mutex> lock(self->subscriptionsMutex_);
              snapshotHealthy = self->subscriptionsLoaded_ && self->subscriptionsHealthy_;
              if (snapshotHealthy)
              {
                  for (const auto &sub : self->enabledSubscriptions_)
                  {
                      activeById[sub.id] = sub;
                  }
              }
          }

          const size_t total = deliveries.size();
          auto remaining = std::make_shared<std::atomic<size_t>>(total);
          auto finishOne = [releaseAndFinish, remaining, total]() {
              if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
              {
                  releaseAndFinish(total);
              }
          };

          for (auto &delivery : deliveries)
          {
              auto it = activeById.find(delivery.subscriptionId);
              if (snapshotHealthy && it != activeById.end() &&
                  matchesSubscription(it->second, delivery.eventAction))
              {
                  self->attemptDelivery(
                    it->second, std::move(delivery), [finishOne]() { finishOne(); });
                  continue;
              }

              // Either snapshot is unhealthy/unloaded or subscription is absent from snapshot:
              // resolve authoritatively from storage so a transient snapshot failure never kills
              // pending deliveries.
              self->repo_->findById(
                delivery.subscriptionId,
                [self, delivery = std::move(delivery), finishOne](
                  bool findOk, std::optional<WebhookSubscriptionRecord> sub) mutable {
                    if (!findOk)
                    {
                        // Transient DB error: release claim back to pending without burning attempts.
                        delivery.status = "pending";
                        delivery.lastError = "temporary subscription lookup failure";
                        self->repo_->updateDelivery(
                          delivery,
                          [self, finishOne](bool updateOk,
                                            const std::string &err,
                                            std::optional<WebhookDeliveryRecord>) {
                              if (!updateOk)
                              {
                                  self->logWarn("WebhookDeliveryService release claim failed: " +
                                                err);
                              }
                              finishOne();
                          });
                        return;
                    }
                    if (!sub || !matchesSubscription(*sub, delivery.eventAction))
                    {
                        delivery.status = "dead";
                        delivery.lastError = (sub && sub->eventsCorrupted)
                                               ? "subscription events filter corrupted"
                                               : "subscription disabled or deleted";
                        delivery.nextAttemptAtEpoch = 0;
                        self->repo_->updateDelivery(
                          delivery,
                          [self, finishOne](bool updateOk,
                                            const std::string &err,
                                            std::optional<WebhookDeliveryRecord>) {
                              if (!updateOk)
                              {
                                  self->logWarn("WebhookDeliveryService mark dead failed: " + err);
                              }
                              finishOne();
                          });
                        return;
                    }
                    self->attemptDelivery(*sub, std::move(delivery), [finishOne]() { finishOne(); });
                });
          }
      });
}

void WebhookDeliveryService::purgeExpiredDeliveries(
  int32_t retentionDays,
  std::function<void(bool ok, int64_t deleted)> &&done)
{
    auto sharedDone = std::make_shared<std::function<void(bool, int64_t)>>(std::move(done));
    if (!repo_ || !clock_ || retentionDays <= 0)
    {
        if (*sharedDone)
        {
            (*sharedDone)(true, 0);
        }
        return;
    }
    const int64_t cutoffEpoch =
      clock_->nowSeconds() - static_cast<int64_t>(retentionDays) * 86400LL;
    auto self = shared_from_this();
    repo_->purgeOldDeliveries(
      cutoffEpoch, [self, sharedDone](bool ok, const std::string &err, int64_t deleted) {
          if (!ok)
          {
              self->logWarn("WebhookDeliveryService purgeExpiredDeliveries failed: " + err);
          }
          if (*sharedDone)
          {
              (*sharedDone)(ok, deleted);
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
    const int64_t timestampEpoch = clock_->nowSeconds();
    const std::string signature =
      computeSignatureHeader(*crypto_, sub.secret, timestampEpoch, body);
    const std::vector<std::pair<std::string, std::string>> headers = {
      {"X-Fulla-Timestamp", std::to_string(timestampEpoch)},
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

    std::string ssrfDetail;
    if (!validateEndpointUrl(endpointUrl, ssrfDetail, allowPrivateTargets_))
    {
        handleResult(false, 0, "blocked target URL: " + ssrfDetail);
        return;
    }
    if (!allowPrivateTargets_ && hostResolver_)
    {
        std::string host;
        std::vector<std::string> resolvedIps;
        if (!extractHostFromHttpsUrl(endpointUrl, host) || !hostResolver_(host, resolvedIps) ||
            resolvedIps.empty())
        {
            handleResult(false, 0, "blocked target URL: DNS resolution failed");
            return;
        }
        for (const auto &ip : resolvedIps)
        {
            if (isPrivateOrReservedIp(ip))
            {
                handleResult(false, 0, "blocked target URL: private or reserved target address");
                return;
            }
        }
    }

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
