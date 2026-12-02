// PostgresWebhookRepository.cc -- P2-2b webhook storage.
//
// All DB access uses async-callback Mapper + Criteria (.claude/rules/db-operations.md).
// Every Mapper construction (including nested ones inside callbacks) has its
// own try/catch and delivers failure through the shared callback.

#include <fulla/storage/postgres/PostgresWebhookRepository.h>
#include <fulla/storage/postgres/models/WebhookDeliveries.h>
#include <fulla/storage/postgres/models/WebhookSubscriptions.h>

#include <drogon/drogon.h>
#include <drogon/orm/Criteria.h>
#include <drogon/orm/Mapper.h>
#include <json/json.h>
#include <trantor/utils/Date.h>
#include <trantor/utils/Logger.h>

#include <sstream>
#include <utility>

namespace fulla::storage::postgres
{

namespace
{
using SubRecord = fulla::identity::WebhookSubscriptionRecord;
using DeliveryRecord = fulla::identity::WebhookDeliveryRecord;
using drogon_model::fulla_db::WebhookDeliveries;
using drogon_model::fulla_db::WebhookSubscriptions;

std::optional<std::vector<std::string>> parseEventsJson(const std::string &raw)
{
    if (raw.empty())
    {
        return std::nullopt;
    }
    Json::CharReaderBuilder builder;
    Json::Value parsed;
    std::string errs;
    std::istringstream stream(raw);
    if (!Json::parseFromStream(builder, stream, &parsed, &errs) || !parsed.isArray())
    {
        return std::nullopt;
    }
    std::vector<std::string> out;
    out.reserve(parsed.size());
    for (const auto &item : parsed)
    {
        if (!item.isString())
        {
            return std::nullopt;
        }
        out.push_back(item.asString());
    }
    return out;
}

std::string serializeEventsJson(const std::vector<std::string> &events)
{
    Json::Value arr(Json::arrayValue);
    for (const auto &ev : events)
    {
        arr.append(ev);
    }
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, arr);
}

SubRecord toSubRecord(const WebhookSubscriptions &row)
{
    SubRecord r;
    r.id = row.getValueOfId();
    r.endpointUrl = row.getValueOfEndpointUrl();
    r.secret = row.getValueOfSecret();
    if (auto parsedEvents = parseEventsJson(row.getValueOfEvents()))
    {
        r.events = std::move(*parsedEvents);
        r.eventsCorrupted = false;
    }
    else
    {
        LOG_ERROR << "WebhookRepository: corrupted events JSON on subscription id=" << r.id
                  << "; treating subscription as disabled (fail-closed)";
        r.events.clear();
        r.eventsCorrupted = true;
    }
    r.description = row.getValueOfDescription();
    r.enabled = row.getValueOfEnabled();
    if (row.getCreatedAt())
    {
        r.createdAt = row.getValueOfCreatedAt().toDbString();
    }
    if (row.getUpdatedAt())
    {
        r.updatedAt = row.getValueOfUpdatedAt().toDbString();
    }
    return r;
}

DeliveryRecord toDeliveryRecord(const WebhookDeliveries &row)
{
    DeliveryRecord r;
    r.id = row.getValueOfId();
    r.subscriptionId = row.getValueOfSubscriptionId();
    r.eventAction = row.getValueOfEventAction();
    r.eventId = row.getValueOfEventId();
    r.payloadJson = row.getValueOfPayload();
    r.status = row.getValueOfStatus();
    r.attemptCount = row.getValueOfAttemptCount();
    if (row.getLastHttpStatus())
    {
        r.lastHttpStatus = row.getValueOfLastHttpStatus();
    }
    if (row.getLastError())
    {
        r.lastError = row.getValueOfLastError();
    }
    if (row.getNextAttemptAt())
    {
        r.nextAttemptAtEpoch =
          static_cast<int64_t>(row.getValueOfNextAttemptAt().microSecondsSinceEpoch() / 1000000);
    }
    return r;
}
}  // namespace

void PostgresWebhookRepository::listAll(ListCallback &&cb)
{
    auto sharedCb = std::make_shared<ListCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        mapper.orderBy(WebhookSubscriptions::Cols::_id, ::drogon::orm::SortOrder::ASC)
          .findBy(
            ::drogon::orm::Criteria(
              WebhookSubscriptions::Cols::_id, ::drogon::orm::CompareOperator::GT, 0),
            [sharedCb](const std::vector<WebhookSubscriptions> &rows) {
                std::vector<SubRecord> out;
                out.reserve(rows.size());
                for (const auto &row : rows)
                {
                    out.push_back(toSubRecord(row));
                }
                (*sharedCb)(true, std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listAll failed: " << e.base().what();
                (*sharedCb)(false, {});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listAll mapper failed: " << e.what();
        (*sharedCb)(false, {});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listAll mapper failed: unknown error";
        (*sharedCb)(false, {});
    }
}

void PostgresWebhookRepository::listEnabled(ListCallback &&cb)
{
    auto sharedCb = std::make_shared<ListCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        mapper.orderBy(WebhookSubscriptions::Cols::_id, ::drogon::orm::SortOrder::ASC)
          .findBy(
            ::drogon::orm::Criteria(
              WebhookSubscriptions::Cols::_enabled, ::drogon::orm::CompareOperator::EQ, true),
            [sharedCb](const std::vector<WebhookSubscriptions> &rows) {
                std::vector<SubRecord> out;
                out.reserve(rows.size());
                for (const auto &row : rows)
                {
                    auto rec = toSubRecord(row);
                    if (rec.eventsCorrupted)
                    {
                        continue;
                    }
                    out.push_back(std::move(rec));
                }
                (*sharedCb)(true, std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listEnabled failed: " << e.base().what();
                (*sharedCb)(false, {});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listEnabled mapper failed: " << e.what();
        (*sharedCb)(false, {});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listEnabled mapper failed: unknown error";
        (*sharedCb)(false, {});
    }
}

void PostgresWebhookRepository::findById(int32_t id, FindCallback &&cb)
{
    auto sharedCb = std::make_shared<FindCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        mapper.findBy(
          ::drogon::orm::Criteria(
            WebhookSubscriptions::Cols::_id, ::drogon::orm::CompareOperator::EQ, id),
          [sharedCb](const std::vector<WebhookSubscriptions> &rows) {
              if (rows.empty())
              {
                  (*sharedCb)(true, std::nullopt);
                  return;
              }
              (*sharedCb)(true, toSubRecord(rows.front()));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository findById failed: " << e.base().what();
              (*sharedCb)(false, std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository findById mapper failed: " << e.what();
        (*sharedCb)(false, std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository findById mapper failed: unknown error";
        (*sharedCb)(false, std::nullopt);
    }
}

void PostgresWebhookRepository::insertSubscription(const SubRecord &record, MutationCallback &&cb)
{
    auto sharedCb = std::make_shared<MutationCallback>(std::move(cb));
    try
    {
        WebhookSubscriptions row;
        row.setEndpointUrl(record.endpointUrl);
        row.setSecret(record.secret);
        row.setEvents(serializeEventsJson(record.events));
        row.setDescription(record.description);
        row.setEnabled(record.enabled);

        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        auto self = shared_from_this();
        mapper.insert(
          std::move(row),
          [self, sharedCb](const WebhookSubscriptions &inserted) {
              (*sharedCb)(true, "", toSubRecord(inserted));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository insertSubscription failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository insertSubscription mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository insertSubscription mapper failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::updateSubscription(int32_t id,
                                                   const SubRecord &record,
                                                   MutationCallback &&cb)
{
    auto sharedCb = std::make_shared<MutationCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        auto self = shared_from_this();
        mapper.findBy(
          ::drogon::orm::Criteria(
            WebhookSubscriptions::Cols::_id, ::drogon::orm::CompareOperator::EQ, id),
          [self, record, sharedCb](const std::vector<WebhookSubscriptions> &rows) mutable {
              if (rows.empty())
              {
                  (*sharedCb)(false, "not_found", std::nullopt);
                  return;
              }
              WebhookSubscriptions row = rows.front();
              row.setEndpointUrl(record.endpointUrl);
              row.setEvents(serializeEventsJson(record.events));
              row.setDescription(record.description);
              row.setEnabled(record.enabled);
              row.setUpdatedAt(::trantor::Date::now());
              const SubRecord updatedSnapshot = toSubRecord(row);
              try
              {
                  ::drogon::orm::Mapper<WebhookSubscriptions> updateMapper(self->dbClient_);
                  updateMapper.update(
                    std::move(row),
                    [sharedCb, updatedSnapshot](const size_t count) {
                        if (count == 0)
                        {
                            (*sharedCb)(false, "not_found", std::nullopt);
                            return;
                        }
                        (*sharedCb)(true, "", updatedSnapshot);
                    },
                    [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                        LOG_ERROR << "WebhookRepository updateSubscription failed: "
                                  << e.base().what();
                        (*sharedCb)(false, "db_error", std::nullopt);
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "WebhookRepository updateSubscription mapper failed: " << e.what();
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
              catch (...)
              {
                  LOG_ERROR << "WebhookRepository updateSubscription mapper failed: unknown error";
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository updateSubscription lookup failed: "
                        << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository updateSubscription outer mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository updateSubscription outer mapper failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::updateSecret(int32_t id,
                                             const std::string &newSecret,
                                             MutationCallback &&cb)
{
    auto sharedCb = std::make_shared<MutationCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        auto self = shared_from_this();
        mapper.findBy(
          ::drogon::orm::Criteria(
            WebhookSubscriptions::Cols::_id, ::drogon::orm::CompareOperator::EQ, id),
          [self, newSecret, sharedCb](const std::vector<WebhookSubscriptions> &rows) mutable {
              if (rows.empty())
              {
                  (*sharedCb)(false, "not_found", std::nullopt);
                  return;
              }
              WebhookSubscriptions row = rows.front();
              row.setSecret(newSecret);
              row.setUpdatedAt(::trantor::Date::now());
              const SubRecord updatedSnapshot = toSubRecord(row);
              try
              {
                  ::drogon::orm::Mapper<WebhookSubscriptions> updateMapper(self->dbClient_);
                  updateMapper.update(
                    std::move(row),
                    [sharedCb, updatedSnapshot](const size_t count) {
                        if (count == 0)
                        {
                            (*sharedCb)(false, "not_found", std::nullopt);
                            return;
                        }
                        (*sharedCb)(true, "", updatedSnapshot);
                    },
                    [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                        LOG_ERROR << "WebhookRepository updateSecret failed: " << e.base().what();
                        (*sharedCb)(false, "db_error", std::nullopt);
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "WebhookRepository updateSecret mapper failed: " << e.what();
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
              catch (...)
              {
                  LOG_ERROR << "WebhookRepository updateSecret mapper failed: unknown error";
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository updateSecret lookup failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository updateSecret outer mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository updateSecret outer mapper failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::deleteById(int32_t id, MutationCallback &&cb)
{
    auto sharedCb = std::make_shared<MutationCallback>(std::move(cb));
    try
    {
        ::drogon::orm::Mapper<WebhookSubscriptions> mapper(dbClient_);
        mapper.deleteBy(
          ::drogon::orm::Criteria(
            WebhookSubscriptions::Cols::_id, ::drogon::orm::CompareOperator::EQ, id),
          [sharedCb](const size_t count) {
              if (count == 0)
              {
                  (*sharedCb)(false, "not_found", std::nullopt);
                  return;
              }
              (*sharedCb)(true, "", std::nullopt);
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository deleteById failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository deleteById mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository deleteById mapper failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::insertDelivery(const DeliveryRecord &delivery,
                                               DeliveryMutationCallback &&cb)
{
    auto sharedCb = std::make_shared<DeliveryMutationCallback>(std::move(cb));
    try
    {
        WebhookDeliveries row;
        row.setSubscriptionId(delivery.subscriptionId);
        row.setEventAction(delivery.eventAction);
        row.setEventId(delivery.eventId);
        row.setPayload(delivery.payloadJson);
        row.setStatus(delivery.status.empty() ? std::string("pending") : delivery.status);
        row.setAttemptCount(delivery.attemptCount);
        if (delivery.lastHttpStatus.has_value())
        {
            row.setLastHttpStatus(*delivery.lastHttpStatus);
        }
        if (!delivery.lastError.empty())
        {
            row.setLastError(delivery.lastError);
        }
        if (delivery.nextAttemptAtEpoch > 0)
        {
            row.setNextAttemptAt(::trantor::Date(delivery.nextAttemptAtEpoch * 1000000LL));
        }

        ::drogon::orm::Mapper<WebhookDeliveries> mapper(dbClient_);
        auto self = shared_from_this();
        mapper.insert(
          std::move(row),
          [self, sharedCb](const WebhookDeliveries &inserted) {
              (*sharedCb)(true, "", toDeliveryRecord(inserted));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository insertDelivery failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository insertDelivery mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository insertDelivery mapper failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::updateDelivery(const DeliveryRecord &delivery,
                                               DeliveryMutationCallback &&cb)
{
    auto sharedCb = std::make_shared<DeliveryMutationCallback>(std::move(cb));
    // Raw SQL exemption (.claude/rules/db-operations.md): conditional atomic
    // UPDATE ... RETURNING replaces the former read-modify-write so concurrent
    // ticks or already-terminal rows cannot be overwritten by a stale writer.
    try
    {
        const int32_t httpStatusParam = delivery.lastHttpStatus.value_or(0);
        const DeliveryRecord snapshot = delivery;
        dbClient_->execSqlAsync(
          "UPDATE webhook_deliveries "
          "SET status = $1, "
          "    attempt_count = $2, "
          "    last_http_status = NULLIF($3::integer, 0), "
          "    last_error = NULLIF($4::text, ''), "
          "    next_attempt_at = to_timestamp(NULLIF($5::bigint, 0)::double precision), "
          "    updated_at = NOW() "
          "WHERE id = $6::bigint AND status IN ('pending', 'delivering') "
          "RETURNING id",
          [sharedCb, snapshot](const ::drogon::orm::Result &r) {
              if (r.empty())
              {
                  (*sharedCb)(false, "not_found", std::nullopt);
                  return;
              }
              (*sharedCb)(true, "", snapshot);
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository updateDelivery failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          },
          delivery.status,
          delivery.attemptCount,
          httpStatusParam,
          delivery.lastError,
          delivery.nextAttemptAtEpoch,
          delivery.id);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository updateDelivery setup failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository updateDelivery setup failed: unknown error";
        (*sharedCb)(false, "db_error", std::nullopt);
    }
}

void PostgresWebhookRepository::listDueDeliveries(int64_t nowEpoch,
                                                  int32_t limit,
                                                  DeliveryListCallback &&cb)
{
    auto sharedCb = std::make_shared<DeliveryListCallback>(std::move(cb));
    try
    {
        const size_t pageSize = limit > 0 ? static_cast<size_t>(limit) : 50;
        // Compare by epoch rather than binding a trantor::Date: the ORM
        // serializes Date via toDbStringLocal(), which shifts the cutoff by
        // the server's local offset on non-UTC hosts. The epoch is inlined
        // (it is an internally validated int64) because a bound placeholder
        // inside CustomSql collides with the ORM's own parameter numbering.
        const auto filter =
          ::drogon::orm::Criteria(
            WebhookDeliveries::Cols::_status, ::drogon::orm::CompareOperator::EQ,
            std::string("pending")) &&
          ::drogon::orm::Criteria(::drogon::orm::CustomSql(
            "next_attempt_at <= to_timestamp(" + std::to_string(nowEpoch) +
            "::bigint::double precision)"));

        ::drogon::orm::Mapper<WebhookDeliveries> mapper(dbClient_);
        mapper.paginate(1, pageSize)
          .orderBy(WebhookDeliveries::Cols::_next_attempt_at, ::drogon::orm::SortOrder::ASC)
          .findBy(
            filter,
            [sharedCb](const std::vector<WebhookDeliveries> &rows) {
                std::vector<DeliveryRecord> out;
                out.reserve(rows.size());
                for (const auto &row : rows)
                {
                    out.push_back(toDeliveryRecord(row));
                }
                (*sharedCb)(true, std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listDueDeliveries failed: " << e.base().what();
                (*sharedCb)(false, {});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listDueDeliveries mapper failed: " << e.what();
        (*sharedCb)(false, {});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listDueDeliveries mapper failed: unknown error";
        (*sharedCb)(false, {});
    }
}

void PostgresWebhookRepository::claimDueDeliveries(int64_t nowEpoch,
                                                   int32_t limit,
                                                   int64_t staleDeliveringSeconds,
                                                   DeliveryListCallback &&cb)
{
    auto sharedCb = std::make_shared<DeliveryListCallback>(std::move(cb));
    // Raw SQL exemption (.claude/rules/db-operations.md): atomic UPDATE ...
    // RETURNING with FOR UPDATE SKIP LOCKED prevents duplicate delivery across
    // concurrent retry ticks or multiple server instances.
    try
    {
        const int64_t safeLimit = limit > 0 ? static_cast<int64_t>(limit) : 50;
        const int64_t staleWindow = staleDeliveringSeconds > 0 ? staleDeliveringSeconds : 300;
        const int64_t staleCutoffEpoch = nowEpoch > staleWindow ? (nowEpoch - staleWindow) : 0;

        dbClient_->execSqlAsync(
          "UPDATE webhook_deliveries wd "
          "SET status = 'delivering', "
          "    updated_at = NOW() "
          "FROM ( "
          "    SELECT id "
          "    FROM webhook_deliveries "
          "    WHERE (status = 'pending' AND next_attempt_at IS NOT NULL "
          "           AND next_attempt_at <= to_timestamp($1::bigint::double precision)) "
          "       OR (status = 'delivering' AND updated_at <= to_timestamp($2::bigint::double precision)) "
          "    ORDER BY next_attempt_at ASC NULLS LAST, id ASC "
          "    LIMIT $3::bigint "
          "    FOR UPDATE SKIP LOCKED "
          ") claimed "
          "WHERE wd.id = claimed.id "
          "RETURNING wd.id, "
          "          wd.subscription_id, "
          "          wd.event_action, "
          "          wd.event_id, "
          "          wd.payload::text AS payload, "
          "          wd.status, "
          "          wd.attempt_count, "
          "          wd.last_http_status, "
          "          wd.last_error, "
          "          COALESCE(EXTRACT(EPOCH FROM wd.next_attempt_at)::bigint, 0) AS next_attempt_epoch",
          [sharedCb](const ::drogon::orm::Result &r) {
              std::vector<DeliveryRecord> out;
              out.reserve(r.size());
              for (const auto &row : r)
              {
                  DeliveryRecord rec;
                  rec.id = row["id"].as<int64_t>();
                  rec.subscriptionId = row["subscription_id"].as<int32_t>();
                  rec.eventAction = row["event_action"].as<std::string>();
                  rec.eventId = row["event_id"].as<std::string>();
                  rec.payloadJson = row["payload"].as<std::string>();
                  rec.status = row["status"].as<std::string>();
                  rec.attemptCount = row["attempt_count"].as<int32_t>();
                  if (!row["last_http_status"].isNull())
                  {
                      rec.lastHttpStatus = row["last_http_status"].as<int32_t>();
                  }
                  if (!row["last_error"].isNull())
                  {
                      rec.lastError = row["last_error"].as<std::string>();
                  }
                  rec.nextAttemptAtEpoch = row["next_attempt_epoch"].as<int64_t>();
                  out.push_back(std::move(rec));
              }
              (*sharedCb)(true, std::move(out));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository claimDueDeliveries failed: " << e.base().what();
              (*sharedCb)(false, {});
          },
          nowEpoch,
          staleCutoffEpoch,
          safeLimit);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository claimDueDeliveries setup failed: " << e.what();
        (*sharedCb)(false, {});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository claimDueDeliveries setup failed: unknown error";
        (*sharedCb)(false, {});
    }
}

void PostgresWebhookRepository::purgeOldDeliveries(int64_t cutoffEpoch, PurgeCallback &&cb)
{
    auto sharedCb = std::make_shared<PurgeCallback>(std::move(cb));
    // Raw SQL exemption (.claude/rules/db-operations.md): documented batch
    // retention purge deleting terminal webhook_deliveries rows older than
    // the configured retention cutoff.
    try
    {
        dbClient_->execSqlAsync(
          "DELETE FROM webhook_deliveries "
          "WHERE status IN ('delivered', 'dead') "
          "  AND updated_at < to_timestamp($1::bigint::double precision)",
          [sharedCb](const ::drogon::orm::Result &r) {
              (*sharedCb)(true, "", static_cast<int64_t>(r.affectedRows()));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository purgeOldDeliveries failed: " << e.base().what();
              (*sharedCb)(false, "db_error", 0);
          },
          cutoffEpoch);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository purgeOldDeliveries setup failed: " << e.what();
        (*sharedCb)(false, "db_error", 0);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository purgeOldDeliveries setup failed: unknown error";
        (*sharedCb)(false, "db_error", 0);
    }
}

}  // namespace fulla::storage::postgres
