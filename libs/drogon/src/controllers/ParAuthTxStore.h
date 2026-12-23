#pragma once

#include "../plugin/ParSharedStores.h"

#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/oauth2/protocol/ParService.h>
#include <fulla/storage/postgres/models/Oauth2PushedAuthorizationRequests.h>

#include <drogon/drogon.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace fulla::drogon::controllers::par_tx
{

inline constexpr const char *kParTxHashPrefix = "urn:fulla:par_tx:";
inline constexpr int64_t kDefaultParTxTtlSeconds = 600;

class ParAuthTxStore
{
  public:
    static ParAuthTxStore &instance()
    {
        static ParAuthTxStore store;
        return store;
    }

    void mint(
      const ::OAuth2Plugin *plugin,
      const fulla::oauth2::protocol::ParRequest &req,
      std::function<void(std::string txId)> &&cb,
      int64_t ttlSeconds = kDefaultParTxTtlSeconds)
    {
        auto sharedCb = std::make_shared<std::function<void(std::string)>>(std::move(cb));
        const std::string txId = ::fulla::drogon::utils::generateSecureToken(32);
        const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        const int64_t expiresAt = nowSecs + (ttlSeconds > 0 ? ttlSeconds : kDefaultParTxTtlSeconds);

        auto db = resolveDbClient(plugin);
        if (!db)
        {
            {
                std::lock_guard<std::mutex> lock(memMutex_);
                pruneMemoryLocked(nowSecs);
                memTxs_[txId] = MemEntry{req, expiresAt};
            }
            if (*sharedCb)
                (*sharedCb)(txId);
            return;
        }

        const std::string keyHash = ::fulla::drogon::utils::hashToken(
          std::string(kParTxHashPrefix) + txId);
        const std::string payload = ::fulla::drogon::plugin_detail::serializeParRequest(req);
        ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests row;
        row.setRequestUriHash(keyHash);
        row.setClientId(req.clientId);
        row.setPayloadJson(payload);
        row.setExpiresAt(expiresAt);
        row.setConsumed(false);
        try
        {
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests> mapper(db);
            mapper.insert(
              row,
              [sharedCb, txId](const ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests &) {
                  if (*sharedCb)
                      (*sharedCb)(txId);
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "ParAuthTxStore::mint DB insert failed: " << e.base().what();
                  if (*sharedCb)
                      (*sharedCb)("");
              });
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "ParAuthTxStore::mint Mapper construction failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)("");
        }
        catch (...)
        {
            LOG_ERROR << "ParAuthTxStore::mint Mapper construction failed";
            if (*sharedCb)
                (*sharedCb)("");
        }
    }

    void consume(
      const ::OAuth2Plugin *plugin,
      const std::string &txId,
      std::function<void(std::optional<fulla::oauth2::protocol::ParRequest>)> &&cb)
    {
        auto sharedCb =
          std::make_shared<std::function<void(std::optional<fulla::oauth2::protocol::ParRequest>)>>(
            std::move(cb));
        if (txId.empty())
        {
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
            return;
        }
        const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();

        auto db = resolveDbClient(plugin);
        if (!db)
        {
            std::optional<fulla::oauth2::protocol::ParRequest> out;
            {
                std::lock_guard<std::mutex> lock(memMutex_);
                auto it = memTxs_.find(txId);
                if (it != memTxs_.end())
                {
                    if (nowSecs < it->second.expiresAt)
                        out = it->second.request;
                    memTxs_.erase(it);
                }
            }
            if (*sharedCb)
                (*sharedCb)(std::move(out));
            return;
        }

        const std::string keyHash = ::fulla::drogon::utils::hashToken(
          std::string(kParTxHashPrefix) + txId);
        try
        {
            // Documented raw-SQL exemption (db-operations.md): atomic UPDATE ... RETURNING
            // guarantees single-use consumption of a server-side PAR auth transaction.
            db->execSqlAsync(
              "UPDATE oauth2_pushed_authorization_requests "
              "SET consumed = TRUE "
              "WHERE request_uri_hash = $1 AND consumed = FALSE AND expires_at > $2 "
              "RETURNING payload_json",
              [sharedCb](const ::drogon::orm::Result &r) {
                  if (!*sharedCb)
                      return;
                  if (r.empty())
                  {
                      (*sharedCb)(std::nullopt);
                      return;
                  }
                  fulla::oauth2::protocol::ParRequest parsed;
                  if (!::fulla::drogon::plugin_detail::deserializeParRequest(
                        r[0]["payload_json"].as<std::string>(), parsed))
                  {
                      (*sharedCb)(std::nullopt);
                      return;
                  }
                  (*sharedCb)(std::move(parsed));
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                  LOG_ERROR << "ParAuthTxStore::consume DB error: " << e.base().what();
                  if (*sharedCb)
                      (*sharedCb)(std::nullopt);
              },
              keyHash, nowSecs);
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "ParAuthTxStore::consume exec setup failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
        }
        catch (...)
        {
            LOG_ERROR << "ParAuthTxStore::consume exec setup failed";
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
        }
    }

    /// Read-only peek of an unconsumed, unexpired server-side authorization
    /// transaction (used by GET /oauth2/consent/context to render authoritative
    /// scope/resources without consuming the one-shot par_tx).
    void peek(
      const ::OAuth2Plugin *plugin,
      const std::string &txId,
      std::function<void(std::optional<fulla::oauth2::protocol::ParRequest>)> &&cb)
    {
        auto sharedCb =
          std::make_shared<std::function<void(std::optional<fulla::oauth2::protocol::ParRequest>)>>(
            std::move(cb));
        if (txId.empty())
        {
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
            return;
        }
        const int64_t nowSecs = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();

        auto db = resolveDbClient(plugin);
        if (!db)
        {
            std::optional<fulla::oauth2::protocol::ParRequest> out;
            {
                std::lock_guard<std::mutex> lock(memMutex_);
                auto it = memTxs_.find(txId);
                if (it != memTxs_.end() && nowSecs < it->second.expiresAt)
                    out = it->second.request;
            }
            if (*sharedCb)
                (*sharedCb)(std::move(out));
            return;
        }

        const std::string keyHash = ::fulla::drogon::utils::hashToken(
          std::string(kParTxHashPrefix) + txId);
        try
        {
            ::drogon::orm::Mapper<::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests> mapper(db);
            mapper.findOne(
              ::drogon::orm::Criteria(
                ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests::Cols::_request_uri_hash,
                ::drogon::orm::CompareOperator::EQ,
                keyHash) &&
                ::drogon::orm::Criteria(
                  ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests::Cols::_consumed,
                  ::drogon::orm::CompareOperator::EQ,
                  false) &&
                ::drogon::orm::Criteria(
                  ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests::Cols::_expires_at,
                  ::drogon::orm::CompareOperator::GT,
                  nowSecs),
              [sharedCb](const ::drogon_model::fulla_db::Oauth2PushedAuthorizationRequests &row) {
                  if (!*sharedCb)
                      return;
                  fulla::oauth2::protocol::ParRequest parsed;
                  if (!::fulla::drogon::plugin_detail::deserializeParRequest(
                        row.getValueOfPayloadJson(), parsed))
                  {
                      (*sharedCb)(std::nullopt);
                      return;
                  }
                  (*sharedCb)(std::move(parsed));
              },
              [sharedCb](const ::drogon::orm::DrogonDbException &) {
                  if (*sharedCb)
                      (*sharedCb)(std::nullopt);
              });
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "ParAuthTxStore::peek Mapper construction failed: " << e.what();
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
        }
        catch (...)
        {
            LOG_ERROR << "ParAuthTxStore::peek Mapper construction failed";
            if (*sharedCb)
                (*sharedCb)(std::nullopt);
        }
    }

  private:
    struct MemEntry
    {
        fulla::oauth2::protocol::ParRequest request;
        int64_t expiresAt = 0;
    };

    static ::drogon::orm::DbClientPtr resolveDbClient(const ::OAuth2Plugin *plugin)
    {
        const auto *effectivePlugin = plugin ? plugin : ::drogon::app().getPlugin<::OAuth2Plugin>();
        if (!effectivePlugin || effectivePlugin->getStorageType() == "memory")
            return nullptr;
        try
        {
            return ::drogon::app().getDbClient();
        }
        catch (...)
        {
            return nullptr;
        }
    }

    void pruneMemoryLocked(int64_t nowSecs)
    {
        for (auto it = memTxs_.begin(); it != memTxs_.end();)
        {
            if (it->second.expiresAt <= nowSecs)
                it = memTxs_.erase(it);
            else
                ++it;
        }
    }

    std::mutex memMutex_;
    std::unordered_map<std::string, MemEntry> memTxs_;
};

}  // namespace fulla::drogon::controllers::par_tx
