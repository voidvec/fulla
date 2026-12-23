#include <fulla/drogon/observability/AuditLogger.h>
#include <drogon/drogon.h>
#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/observability/AuditChain.h>
#include <fulla/drogon/adapters/DrogonLogger.h>
#include <fulla/drogon/adapters/OpenSslUuidGenerator.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/storage/postgres/models/AuditChainCheckpoints.h>
#include <fulla/storage/postgres/models/AuditLogs.h>

#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>

namespace fulla::drogon::observability
{

namespace
{
fulla::common::ports::ILogger &logger()
{
    static fulla::drogon::adapters::DrogonLogger instance;
    return instance;
}

struct ListenerState
{
    std::mutex mutex;
    AuditLogger::AuditRecordedListener listener;
};

ListenerState &listenerState()
{
    static ListenerState state;
    return state;
}

struct AuditChainState
{
    std::mutex mutex;
    std::string streamPrefix;
    std::string streamId;
    uint64_t sequence = 0;
    std::string prevHash = fulla::common::observability::kAuditChainGenesisHash;
    std::optional<fulla::common::observability::AuditChainEntry> lastEntry;
    uint64_t lastCheckpointedSeq = 0;

    static std::string makeStreamId(const std::string &prefix)
    {
        fulla::drogon::adapters::OpenSslUuidGenerator uuidGen;
        const std::string bootSuffix = uuidGen.generate().substr(0, 8);
        return prefix + "-" + bootSuffix;
    }

    AuditChainState()
    {
        const char *envPrefix =
          fulla::common::config::ConfigManager::getProcessEnv("FULLA_AUDIT_CHAIN_STREAM_ID");
        streamPrefix = (envPrefix && *envPrefix != '\0') ? std::string(envPrefix) : "node";
        streamId = makeStreamId(streamPrefix);
    }

    // #562: On DB insert failure, rotate streamId suffix and reset sequence/prevHash
    // so a transient DB error never leaves a broken sequence gap in subsequent rows.
    void rotateStreamOnFailureLocked(const std::string &failedStreamId)
    {
        if (streamId != failedStreamId)
            return;
        streamId = makeStreamId(streamPrefix);
        sequence = 0;
        prevHash = fulla::common::observability::kAuditChainGenesisHash;
        lastEntry.reset();
        lastCheckpointedSeq = 0;
    }
};

AuditChainState &auditChainState()
{
    static AuditChainState state;
    return state;
}

void notifyRecorded(const fulla::common::observability::AuditEvent &event)
{
    AuditLogger::AuditRecordedListener listenerCopy;
    {
        std::lock_guard<std::mutex> lock(listenerState().mutex);
        listenerCopy = listenerState().listener;
    }
    if (!listenerCopy)
    {
        return;
    }
    try
    {
        listenerCopy(event);
    }
    catch (const std::exception &e)
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: recorded listener exception: " + std::string(e.what()));
    }
    catch (...)
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: recorded listener unknown exception");
    }
}
}  // namespace

void AuditLogger::setRecordedListener(AuditRecordedListener listener)
{
    std::lock_guard<std::mutex> lock(listenerState().mutex);
    listenerState().listener = std::move(listener);
}

void AuditLogger::log(const fulla::common::observability::AuditEvent &event)
{
    // Skip if storage type is memory
    auto plugin = ::drogon::app().getPlugin<OAuth2Plugin>();
    if (plugin && plugin->getStorageType() == "memory")
    {
        return;
    }
    // Async write to database via ORM Mapper - fire and forget (don't block main flow)
    try
    {
        auto db = ::drogon::app().getDbClient();
        if (!db)
        {
            logger().log(
              fulla::common::ports::LogLevel::Warn,
              "AuditLogger: No DB client, logging to console only"
            );
            logger().log(
              fulla::common::ports::LogLevel::Info,
              "[AUDIT] " + event.action + " " + event.outcome + " actor=" + event.actorType + ":" +
                event.actorId + " target=" + event.targetType + ":" + event.targetId
            );
            return;
        }

        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        writer["emitUTF8"] = true;
        std::string detailsStr =
          event.details.isNull() ? "{}" : Json::writeString(writer, event.details);

        // P3-8 C3 (V055): stamp tamper-evident per-stream hash chain metadata
        // under an in-process mutex (zero DB row-lock contention across HA replicas).
        // Truncate to whole seconds so the persisted TIMESTAMPTZ matches the
        // second-precision UTC ISO-8601 string hashed into chain_event_hash.
        const auto nowRaw = ::trantor::Date::now();
        const auto nowDate =
          ::trantor::Date((nowRaw.microSecondsSinceEpoch() / 1000000LL) * 1000000LL);
        const std::string timestampIso = nowDate.toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ");
        fulla::common::observability::AuditChainEntry stamped;
        {
            auto &cs = auditChainState();
            std::lock_guard<std::mutex> lock(cs.mutex);
            fulla::common::observability::AuditChainEntry draft;
            draft.eventId = event.requestId;
            draft.timestampIso = timestampIso;
            draft.actorId = event.actorId;
            draft.action = event.action;
            draft.targetType = event.targetType;
            draft.targetId = event.targetId;
            draft.outcome = event.outcome;
            draft.detailsCanonicalJson = detailsStr;
            stamped = fulla::common::observability::appendToAuditChain(
              cs.streamId, cs.sequence, cs.prevHash, std::move(draft)
            );
            cs.sequence = stamped.sequence;
            cs.prevHash = stamped.eventHash;
            cs.lastEntry = stamped;
        }

        drogon_model::fulla_db::AuditLogs auditLog;
        auditLog.setTimestamp(nowDate);
        auditLog.setActorType(event.actorType);
        auditLog.setActorId(event.actorId);
        auditLog.setAction(event.action);
        auditLog.setTargetType(event.targetType);
        auditLog.setTargetId(event.targetId);
        auditLog.setOutcome(event.outcome);
        auditLog.setIp(event.ip);
        auditLog.setUserAgent(event.userAgent);
        auditLog.setRequestId(event.requestId);
        auditLog.setDetails(detailsStr);
        auditLog.setChainStreamId(stamped.streamId);
        auditLog.setChainSequence(static_cast<int64_t>(stamped.sequence));
        auditLog.setChainPrevHash(stamped.prevHash);
        auditLog.setChainEventHash(stamped.eventHash);
        // V036 org dimension: org-scoped actions carry the numeric org id
        // (string in AuditEvent; stoi is safe — writers pass std::to_string
        // of an int32). Empty/non-numeric leaves the column NULL.
        if (!event.orgId.empty())
        {
            try
            {
                auditLog.setOrgId(std::stoi(event.orgId));
            }
            catch (...)
            {
            }
        }

        auto sharedCb =
          std::make_shared<std::function<void(const ::drogon::orm::DrogonDbException &)>>(
            [action = event.action, failedStreamId = stamped.streamId](
              const ::drogon::orm::DrogonDbException &e
            ) {
                {
                    auto &cs = auditChainState();
                    std::lock_guard<std::mutex> lock(cs.mutex);
                    cs.rotateStreamOnFailureLocked(failedStreamId);
                }
                logger().log(
                  fulla::common::ports::LogLevel::Warn,
                  "AuditLogger: Mapper insert FAILED (rotated audit chain stream): " +
                    std::string(e.base().what()) + " (action=" + action + ")"
                );
            }
          );

        LOG_DEBUG << "[AuditLogger] Starting Mapper::insert for action=" << event.action;

        ::drogon::orm::Mapper<drogon_model::fulla_db::AuditLogs> mapper(db);
        mapper.insert(
          auditLog,
          [event](const drogon_model::fulla_db::AuditLogs &) {
              LOG_DEBUG << "[AuditLogger] Mapper::insert OK for action=" << event.action;
              notifyRecorded(event);
          },
          [sharedCb](const ::drogon::orm::DrogonDbException &e) { (*sharedCb)(e); }
        );
    }
    catch (const std::exception &e)
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: Exception: " + std::string(e.what())
        );
    }
}

void AuditLogger::writeCheckpointIfConfigured()
{
    auto plugin = ::drogon::app().getPlugin<OAuth2Plugin>();
    if (plugin && plugin->getStorageType() == "memory")
        return;

    const auto &cfg = ::drogon::app().getCustomConfig();
    if (!cfg.isMember("audit") || !cfg["audit"].isObject())
        return;
    const auto &auditCfg = cfg["audit"];
    if (!auditCfg.isMember("checkpoint_signing_key_file") ||
        !auditCfg["checkpoint_signing_key_file"].isString())
        return;
    const std::string keyFile = auditCfg["checkpoint_signing_key_file"].asString();
    if (keyFile.empty())
        return;
    const std::string keyId =
      (auditCfg.isMember("checkpoint_key_id") && auditCfg["checkpoint_key_id"].isString() &&
       !auditCfg["checkpoint_key_id"].asString().empty())
        ? auditCfg["checkpoint_key_id"].asString()
        : "audit-checkpoint-key";

    std::optional<fulla::common::observability::AuditChainEntry> head;
    {
        auto &cs = auditChainState();
        std::lock_guard<std::mutex> lock(cs.mutex);
        if (!cs.lastEntry || cs.lastEntry->sequence <= cs.lastCheckpointedSeq)
            return;
        head = cs.lastEntry;
    }

    std::ifstream ifs(keyFile);
    if (!ifs.is_open())
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: cannot open checkpoint_signing_key_file: " + keyFile
        );
        return;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string pem = ss.str();

    const auto nowRaw = ::trantor::Date::now();
    const auto nowDate =
      ::trantor::Date((nowRaw.microSecondsSinceEpoch() / 1000000LL) * 1000000LL);
    const std::string createdAtIso = nowDate.toCustomFormattedString("%Y-%m-%dT%H:%M:%SZ");

    auto signedCp =
      fulla::common::observability::signAuditCheckpoint(*head, createdAtIso, keyId, pem);
    if (!signedCp)
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: failed to sign audit checkpoint with key_id=" + keyId
        );
        return;
    }

    try
    {
        auto db = ::drogon::app().getDbClient();
        if (!db)
            return;

        drogon_model::fulla_db::AuditChainCheckpoints cpRow;
        cpRow.setStreamId(signedCp->streamId);
        cpRow.setUpToSequence(static_cast<int64_t>(signedCp->upToSequence));
        cpRow.setHeadHash(signedCp->headHash);
        cpRow.setKeyId(signedCp->keyId);
        cpRow.setSignatureB64url(signedCp->signatureB64Url);
        cpRow.setCreatedAt(nowDate);

        ::drogon::orm::Mapper<drogon_model::fulla_db::AuditChainCheckpoints> mapper(db);
        mapper.insert(
          cpRow,
          [streamId = signedCp->streamId, seq = signedCp->upToSequence](
            const drogon_model::fulla_db::AuditChainCheckpoints &
          ) {
              auto &cs = auditChainState();
              std::lock_guard<std::mutex> lock(cs.mutex);
              if (cs.streamId == streamId && seq > cs.lastCheckpointedSeq)
                  cs.lastCheckpointedSeq = seq;
          },
          [](const ::drogon::orm::DrogonDbException &e) {
              logger().log(
                fulla::common::ports::LogLevel::Warn,
                "AuditLogger: checkpoint insert failed: " + std::string(e.base().what())
              );
          }
        );
    }
    catch (const std::exception &e)
    {
        logger().log(
          fulla::common::ports::LogLevel::Warn,
          "AuditLogger: checkpoint write exception: " + std::string(e.what())
        );
    }
}

}  // namespace fulla::drogon::observability
