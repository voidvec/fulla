#pragma once

// M8 Task 40 (fulla-sdk-refactor, design.md §5.2 decision b): the
// AuditEvent model now lives solely in fulla::common::observability
// (libs/common, the Domain-layer AuditEvent ported in Task 13). This header
// no longer re-declares a parallel AuditEvent struct -- DrogonAuditSink and
// every call site use fulla::common::observability::AuditEvent directly.
//
// The HttpRequestPtr-convenience overload of log() (which extracted ip /
// user-agent / request-id from a Drogon request) moved to DrogonAuditSink
// (logFromRequest) -- that Drogon-coupled helper is an Adapter concern, while
// this AuditLogger keeps only the Adapter-side async DB-write of a plain
// AuditEvent. Domain code reaches audit via the IAuditSink port, not here.

#include <fulla/common/observability/AuditEvent.h>

#include <functional>

namespace fulla::drogon::observability
{

/**
 * @brief Asynchronous audit logger (Adapter side). Writes a
 * fulla::common::observability::AuditEvent to the database without
 * blocking the main flow. Domain-layer code should NOT call this directly --
 * it goes through fulla::common::ports::IAuditSink (DrogonAuditSink), which
 * forwards here.
 */
class AuditLogger
{
  public:
    using AuditRecordedListener =
      std::function<void(const fulla::common::observability::AuditEvent &)>;

    /**
     * @brief Log an audit event asynchronously (fire-and-forget DB write).
     */
    static void log(const fulla::common::observability::AuditEvent &event);

    /**
     * @brief Register an optional listener invoked asynchronously after an
     * audit event is persisted to `audit_logs` in Postgres.
     *
     * Never fires in memory storage mode (`AuditLogger::log` returns early
     * when no DbClient / non-Postgres storage is active). Callers pass
     * `nullptr` on teardown to clear the hook.
     */
    static void setRecordedListener(AuditRecordedListener listener);

    /**
     * @brief #562: Sign and persist an RS256 audit hash-chain checkpoint for
     * this replica's current stream head into `audit_chain_checkpoints` when
     * `custom_config.audit.checkpoint_signing_key_file` is configured and new
     * entries have been written since the last checkpoint.
     */
    static void writeCheckpointIfConfigured();
};

}  // namespace fulla::drogon::observability
