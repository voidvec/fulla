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

std::vector<std::string> parseEventsJson(const std::string &raw)
{
    std::vector<std::string> out;
    if (raw.empty())
    {
        return out;
    }
    Json::CharReaderBuilder builder;
    Json::Value parsed;
    std::string errs;
    std::istringstream stream(raw);
    if (!Json::parseFromStream(builder, stream, &parsed, &errs) || !parsed.isArray())
    {
        return out;
    }
    out.reserve(parsed.size());
    for (const auto &item : parsed)
    {
        if (item.isString())
        {
            out.push_back(item.asString());
        }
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
    r.events = parseEventsJson(row.getValueOfEvents());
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
                (*sharedCb)(std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listAll failed: " << e.base().what();
                (*sharedCb)({});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listAll mapper failed: " << e.what();
        (*sharedCb)({});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listAll mapper failed: unknown error";
        (*sharedCb)({});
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
                    out.push_back(toSubRecord(row));
                }
                (*sharedCb)(std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listEnabled failed: " << e.base().what();
                (*sharedCb)({});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listEnabled mapper failed: " << e.what();
        (*sharedCb)({});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listEnabled mapper failed: unknown error";
        (*sharedCb)({});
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
                  (*sharedCb)(std::nullopt);
                  return;
              }
              (*sharedCb)(toSubRecord(rows.front()));
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository findById failed: " << e.base().what();
              (*sharedCb)(std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository findById mapper failed: " << e.what();
        (*sharedCb)(std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository findById mapper failed: unknown error";
        (*sharedCb)(std::nullopt);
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
    try
    {
        ::drogon::orm::Mapper<WebhookDeliveries> mapper(dbClient_);
        auto self = shared_from_this();
        mapper.findBy(
          ::drogon::orm::Criteria(
            WebhookDeliveries::Cols::_id, ::drogon::orm::CompareOperator::EQ, delivery.id),
          [self, delivery, sharedCb](const std::vector<WebhookDeliveries> &rows) mutable {
              if (rows.empty())
              {
                  (*sharedCb)(false, "not_found", std::nullopt);
                  return;
              }
              WebhookDeliveries row = rows.front();
              row.setStatus(delivery.status);
              row.setAttemptCount(delivery.attemptCount);
              if (delivery.lastHttpStatus.has_value())
              {
                  row.setLastHttpStatus(*delivery.lastHttpStatus);
              }
              else
              {
                  row.setLastHttpStatusToNull();
              }
              if (!delivery.lastError.empty())
              {
                  row.setLastError(delivery.lastError);
              }
              else
              {
                  row.setLastErrorToNull();
              }
              if (delivery.nextAttemptAtEpoch > 0)
              {
                  row.setNextAttemptAt(::trantor::Date(delivery.nextAttemptAtEpoch * 1000000LL));
              }
              else
              {
                  row.setNextAttemptAtToNull();
              }
              row.setUpdatedAt(::trantor::Date::now());
              const DeliveryRecord updatedSnapshot = toDeliveryRecord(row);
              try
              {
                  ::drogon::orm::Mapper<WebhookDeliveries> updateMapper(self->dbClient_);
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
                        LOG_ERROR << "WebhookRepository updateDelivery failed: "
                                  << e.base().what();
                        (*sharedCb)(false, "db_error", std::nullopt);
                    });
              }
              catch (const std::exception &e)
              {
                  LOG_ERROR << "WebhookRepository updateDelivery mapper failed: " << e.what();
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
              catch (...)
              {
                  LOG_ERROR << "WebhookRepository updateDelivery mapper failed: unknown error";
                  (*sharedCb)(false, "db_error", std::nullopt);
              }
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) {
              LOG_ERROR << "WebhookRepository updateDelivery lookup failed: " << e.base().what();
              (*sharedCb)(false, "db_error", std::nullopt);
          });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository updateDelivery outer mapper failed: " << e.what();
        (*sharedCb)(false, "db_error", std::nullopt);
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository updateDelivery outer mapper failed: unknown error";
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
        const ::trantor::Date cutoff(nowEpoch * 1000000LL);
        const auto filter =
          ::drogon::orm::Criteria(
            WebhookDeliveries::Cols::_status, ::drogon::orm::CompareOperator::EQ,
            std::string("pending")) &&
          ::drogon::orm::Criteria(
            WebhookDeliveries::Cols::_next_attempt_at, ::drogon::orm::CompareOperator::LE, cutoff);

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
                (*sharedCb)(std::move(out));
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "WebhookRepository listDueDeliveries failed: " << e.base().what();
                (*sharedCb)({});
            });
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "WebhookRepository listDueDeliveries mapper failed: " << e.what();
        (*sharedCb)({});
    }
    catch (...)
    {
        LOG_ERROR << "WebhookRepository listDueDeliveries mapper failed: unknown error";
        (*sharedCb)({});
    }
}

}  // namespace fulla::storage::postgres
