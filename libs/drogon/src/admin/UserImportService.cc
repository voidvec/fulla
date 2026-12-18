#include <fulla/drogon/admin/UserImportService.h>

#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/utils/EmailNormalizer.h>
#include <fulla/drogon/adapters/DrogonAuditSink.h>
#include <fulla/drogon/error/ErrorResponder.h>
#include <fulla/drogon/http/OnceResponse.h>
#include <fulla/drogon/plugin/OAuth2Plugin.h>
#include <fulla/drogon/utils/CryptoUtils.h>
#include <fulla/drogon/utils/PasswordHasher.h>
#include <fulla/drogon/validation/RuleSet.h>
#include <fulla/identity/UserImportCsv.h>
#include <fulla/storage/postgres/models/Roles.h>
#include <fulla/storage/postgres/models/UserRoles.h>
#include <fulla/storage/postgres/models/Users.h>

// A created user must not stay behind a cached "absent" answer (a login
// attempt that predates the import caches one for kNegativeTtlSeconds).
#include "../UserReadCache.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ae = ::fulla::common::observability::audit_events;
namespace ui = ::fulla::identity::user_import;

namespace fulla::drogon::admin
{

namespace
{

using namespace ::drogon::orm;
using namespace ::drogon_model::fulla_db;
using ResponseCallback = UserImportService::ResponseCallback;

// PBKDF2 (310k iterations) costs on the order of 100 ms of CPU per password:
// 1000 rows are ~100 core-seconds. Passwords are hashed on worker threads,
// never on the IO loop, and the completion deadline is sized for that.
constexpr std::size_t kHashWorkers = 8;
// Rows whose writes may be in flight at once (partial mode).
constexpr std::size_t kInFlightRows = 8;
constexpr std::size_t kMaxDefaultRoles = 32;
constexpr double kImportDeadlineSeconds = 180.0;

void syncEmailBlindIndex(Users &row, const std::string &email)
{
    const char *rawKey =
      ::fulla::common::config::ConfigManager::getProcessEnv("FULLA_EMAIL_BLIND_INDEX_KEY");
    if (rawKey && rawKey[0] != '\0' && !email.empty())
    {
        if (auto key = ::fulla::common::crypto::decodeHexKey32(rawKey); key.has_value())
        {
            if (auto idx = ::fulla::common::crypto::computeEmailBlindIndex(*key, email);
                idx.has_value())
            {
                row.setEmailBlindIndex(*idx);
                return;
            }
        }
    }
    row.setEmailBlindIndexToNull();
}

void respondError(
  const ::drogon::HttpRequestPtr &req,
  const ResponseCallback &cb,
  std::string code,
  std::string detailForLog = ""
)
{
    ::fulla::common::error::ErrorResponder::respond(
      req,
      [cb](const ::drogon::HttpResponsePtr &r) { (*cb)(r); },
      std::move(code),
      std::move(detailForLog)
    );
}

bool memoryMode()
{
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    return plugin != nullptr && plugin->getStorageType() == "memory";
}

std::string actorIdOf(const ::drogon::HttpRequestPtr &req)
{
    try
    {
        return req->getAttributes()->get<std::string>("userId");
    }
    catch (...)
    {
        return "";
    }
}

void auditFromRequest(
  const ::drogon::HttpRequestPtr &req,
  const char *action,
  const char *outcome,
  const std::string &targetType,
  const std::string &targetId,
  const Json::Value &details = Json::Value()
)
{
    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    if (!plugin)
        return;
    ::fulla::drogon::adapters::DrogonAuditSink::logFromRequest(
      plugin->getAuditSink(), action, outcome, req, actorIdOf(req), targetType, targetId, details
    );
}

// A temporary password for rows that supply none: mixed character classes so
// it passes a later complexity policy. It is returned once, in the report.
std::string generateTemporaryPassword()
{
    return "Tmp-" + ::fulla::drogon::utils::generateSecureToken(9);
}

std::string joinNames(const std::vector<std::string> &names)
{
    std::string out;
    for (const auto &name : names)
    {
        if (!out.empty())
            out += ", ";
        out += name;
    }
    return out;
}

struct RowOutcome
{
    std::size_t line = 0;
    std::string username;
    std::string status;  // created | skipped | failed
    std::string code;    // skipped / failed
    std::string message;
    int32_t userId = 0;
    std::string tempPassword;
    std::vector<std::string> rolesAssigned;
    std::vector<std::string> rolesFailed;
};

// What the write of one row produced.
struct RowWriteResult
{
    bool ok = false;
    int32_t userId = 0;
    std::string publicSub;
    std::vector<std::string> rolesFailed;
    std::string errorCode;
    std::string errorMessage;
};

struct Prepared
{
    std::string passwordHash;
    std::string tempPassword;
    std::vector<int32_t> roleIds;
    std::vector<std::string> roleNames;
    bool hashFailed = false;
};

struct ImportJob
{
    ::drogon::HttpRequestPtr req;
    ResponseCallback cb;
    ::drogon::orm::DbClientPtr db;
    bool strict = false;
    bool emailVerified = false;
    std::vector<std::string> defaultRoles;
    std::chrono::steady_clock::time_point startedAt;

    std::vector<ui::Row> rows;         // rows that carry no validation issue
    std::vector<Prepared> prepared;    // parallel to rows
    std::vector<RowOutcome> outcomes;  // parallel to rows; status set as a row settles
    std::vector<RowOutcome> rejected;  // refused before any write
    std::size_t parseRefused = 0;      // rows the parser refused (not in rows)
    std::vector<std::size_t> importable;  // indexes into rows that will be written
    // Strict mode: created accounts wait for the commit before their
    // user_create audit / cache invalidation fire (rollback would strand
    // them). Pair = (userId, publicSub).
    std::vector<std::pair<int32_t, std::string>> deferredNotifications;
    std::size_t created = 0;  // running counters (the report derives its own)
    std::size_t skipped = 0;
    std::size_t failed = 0;
    std::atomic<bool> abandoned{false};

    // Partial-mode driver (guarded by partialMutex across DB IO callbacks).
    std::mutex partialMutex;
    std::size_t next = 0;
    std::size_t inFlight = 0;
    bool finished = false;
};

void finishImport(const std::shared_ptr<ImportJob> &job);
void pumpPartial(const std::shared_ptr<ImportJob> &job);
void runStrict(const std::shared_ptr<ImportJob> &job);

// Strict refusal (precheck or hashing found a bad row): nothing may be
// written, and the still-clean rows are reported as skipped with the
// refusal reason.
void refuseImportable(const std::shared_ptr<ImportJob> &job)
{
    for (const std::size_t row : job->importable)
    {
        RowOutcome outcome;
        outcome.line = job->rows[row].line;
        outcome.username = job->rows[row].username;
        outcome.status = "skipped";
        outcome.code = "VALIDATION_INVALID_INPUT";
        outcome.message = "strict mode: the document was refused, this row was not imported";
        job->outcomes[row] = std::move(outcome);
    }
    job->importable.clear();
}

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

Json::Value stringArray(const std::vector<std::string> &items)
{
    Json::Value array(Json::arrayValue);
    for (const auto &item : items)
        array.append(item);
    return array;
}

Json::Value outcomeToJson(const RowOutcome &outcome)
{
    Json::Value json;
    json["line"] = static_cast<Json::UInt64>(outcome.line);
    json["username"] = outcome.username;
    json["status"] = outcome.status;
    if (!outcome.code.empty())
        json["code"] = outcome.code;
    if (!outcome.message.empty())
        json["message"] = outcome.message;
    if (outcome.userId > 0)
        json["user_id"] = outcome.userId;
    // One-time display: the only place a generated password ever leaves the
    // process. Never logged, never audited.
    if (!outcome.tempPassword.empty())
        json["temp_password"] = outcome.tempPassword;
    json["roles_assigned"] = stringArray(outcome.rolesAssigned);
    if (!outcome.rolesFailed.empty())
        json["roles_failed"] = stringArray(outcome.rolesFailed);
    return json;
}

void finishImport(const std::shared_ptr<ImportJob> &job)
{
    job->abandoned.store(true);  // nothing may write after the report
    std::vector<RowOutcome> all;
    for (const auto &outcome : job->outcomes)
    {
        if (!outcome.status.empty())
            all.push_back(outcome);
    }
    for (const auto &outcome : job->rejected)
        all.push_back(outcome);
    std::sort(all.begin(), all.end(), [](const RowOutcome &a, const RowOutcome &b) {
        return a.line < b.line;
    });

    // The report derives every count from the outcome list, so no late
    // refusal (precheck, hashing) can leave the counters stale. total =
    // every parsed row + every row the parser refused.
    std::size_t created = 0;
    std::size_t skipped = 0;
    std::size_t failed = 0;
    for (const auto &outcome : all)
    {
        if (outcome.status == "created")
            ++created;
        else if (outcome.status == "skipped")
            ++skipped;
        else
            ++failed;
    }
    const std::size_t total = job->rows.size() + job->parseRefused;

    Json::Value results(Json::arrayValue);
    for (const auto &outcome : all)
        results.append(outcomeToJson(outcome));

    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - job->startedAt)
                          .count();
    const std::string mode = job->strict ? "strict" : "partial";
    Json::Value report;
    report["status"] = "success";
    report["mode"] = mode;
    report["total"] = static_cast<Json::UInt64>(total);
    report["created"] = static_cast<Json::UInt64>(created);
    report["skipped"] = static_cast<Json::UInt64>(skipped);
    report["failed"] = static_cast<Json::UInt64>(failed);
    report["duration_ms"] = static_cast<Json::Int64>(millis);
    report["results"] = results;
    std::string message = std::to_string(created) + " created, " +
                          std::to_string(skipped) + " skipped, " +
                          std::to_string(failed) + " failed";
    if (job->strict && (skipped != 0 || failed != 0))
        message += " (strict mode: nothing was written)";
    report["message"] = message;

    Json::Value details;
    details["mode"] = mode;
    details["total"] = static_cast<Json::UInt64>(total);
    details["created"] = static_cast<Json::UInt64>(created);
    details["skipped"] = static_cast<Json::UInt64>(skipped);
    details["failed"] = static_cast<Json::UInt64>(failed);
    auditFromRequest(job->req, ae::kUserImportCompleted, "success", "user_import", "csv", details);
    LOG_INFO << "user import: mode=" << mode << " total=" << total
             << " created=" << created << " skipped=" << skipped
             << " failed=" << failed << " duration_ms=" << millis;

    (*job->cb)(::drogon::HttpResponse::newHttpJsonResponse(report));
}

// ---------------------------------------------------------------------------
// One row's write: user row, subject mapping, roles
// ---------------------------------------------------------------------------

// A UNIQUE violation names its constraint even in a localized PG message;
// the constraint name is the only locale-independent signal. The raw server
// text stays in the log: the report carries a stable code and a generic
// sentence (the error envelope hides `details` in production for the same
// reason).
void classifyWriteError(const std::string &what, std::string &code, std::string &message)
{
    if (what.find("users_username_key") != std::string::npos)
    {
        code = "VALIDATION_USERNAME_TAKEN";
        message = "username already exists";
        return;
    }
    if (what.find("idx_users_email_unique") != std::string::npos)
    {
        code = "VALIDATION_EMAIL_TAKEN";
        message = "email already exists";
        return;
    }
    LOG_ERROR << "user import: row write failed: " << what;
    code = "DB_QUERY_ERROR";
    message = "the row could not be written";
}

// `ClientPtr` is the DbClientPtr (autocommit) or the import's Transaction.
// `onDone` fires exactly once, after the user row AND every role row
// settled; a failed role row is reported, not raised (the user exists).
template <typename ClientPtr>
void writeImportedUser(
  const ClientPtr &client,
  const ui::Row &row,
  const Prepared &preparedIn,
  bool emailVerified,
  std::function<void(RowWriteResult)> onDone
)
{
    // By value: the callbacks below outlive this frame.
    const Prepared prepared = preparedIn;
    auto result = std::make_shared<RowWriteResult>();
    auto done = std::make_shared<std::function<void(RowWriteResult)>>(std::move(onDone));

    Users user;
    user.setUsername(row.username);
    user.setPasswordHash(prepared.passwordHash);
    // Salt is embedded in the PBKDF2 string (the AuthService convention).
    user.setSalt("");
    if (!row.email.empty())
    {
        user.setEmail(row.email);
        syncEmailBlindIndex(user, row.email);
    }
    user.setEmailVerified(emailVerified);
    user.setMfaEnabled(false);
    // An issued temporary password must be replaced at first sign-in.
    user.setMustChangePassword(row.password.empty() ? true : row.mustChangePassword);

    try
    {
        Mapper<Users> mapper(client);
        mapper.insert(
          user,
          [client, row, prepared, done, result](const Users &inserted) {
              const int32_t newId = inserted.getValueOfId();
              result->userId = newId;
              result->publicSub = inserted.getValueOfPublicSub();
              result->ok = true;

              // #143: every user needs a (local, <id>) subject mapping or
              // consent resolution 500s. INSERT ... ON CONFLICT (raw-SQL
              // exemption): the Mapper cannot express "do nothing on
              // conflict". A failure is logged and tolerated, exactly as in
              // UserAdminService::createUser.
              try
              {
                  client->execSqlAsync(
                    "INSERT INTO oauth2_subject_mappings "
                    "(subject, internal_user_id, provider) "
                    "VALUES ($1, $2, 'local') "
                    "ON CONFLICT (provider, subject) DO NOTHING",
                    [](const ::drogon::orm::Result &) {},
                    [newId](const DrogonDbException &e) {
                        LOG_ERROR << "user import: subject mapping insert failed for user "
                                  << newId << ": " << e.base().what();
                    },
                    std::to_string(newId),
                    newId
                  );
              }
              catch (...)
              {
                  LOG_ERROR << "user import: subject mapping exec setup failed for user "
                            << newId;
              }

              if (prepared.roleIds.empty())
              {
                  (*done)(std::move(*result));
                  return;
              }
              // Every role row must settle before the row is reported.
              auto remaining = std::make_shared<std::atomic<std::size_t>>(prepared.roleIds.size());
              auto rolesFailed = std::make_shared<std::vector<std::string>>();
              auto rolesFailedMutex = std::make_shared<std::mutex>();
              auto report = [remaining, rolesFailed, rolesFailedMutex, done, result]() {
                  if (remaining->fetch_sub(1) != 1)
                      return;
                  {
                      std::lock_guard<std::mutex> lock(*rolesFailedMutex);
                      result->rolesFailed = *rolesFailed;
                  }
                  (*done)(std::move(*result));
              };
              for (std::size_t i = 0; i < prepared.roleIds.size(); ++i)
              {
                  UserRoles userRole;
                  userRole.setUserId(newId);
                  userRole.setRoleId(prepared.roleIds[i]);
                  const std::string roleName = prepared.roleNames[i];
                  try
                  {
                      Mapper<UserRoles> roleMapper(client);
                      roleMapper.insert(
                        userRole,
                        [report](const UserRoles &) { report(); },
                        [report, rolesFailed, rolesFailedMutex, roleName, newId](
                          const DrogonDbException &e
                        ) {
                            LOG_ERROR << "user import: role '" << roleName
                                      << "' insert failed for user " << newId << ": "
                                      << e.base().what();
                            {
                                std::lock_guard<std::mutex> lock(*rolesFailedMutex);
                                rolesFailed->push_back(roleName);
                            }
                            report();
                        }
                      );
                  }
                  catch (...)
                  {
                      LOG_ERROR << "user import: role Mapper construction failed for user "
                                << newId;
                      {
                          std::lock_guard<std::mutex> lock(*rolesFailedMutex);
                          rolesFailed->push_back(roleName);
                      }
                      report();
                  }
              }
          },
          [done, result](const DrogonDbException &e) {
              result->ok = false;
              classifyWriteError(e.base().what(), result->errorCode, result->errorMessage);
              (*done)(std::move(*result));
          }
        );
    }
    catch (...)
    {
        result->ok = false;
        result->errorCode = "DB_QUERY_ERROR";
        result->errorMessage = "the row could not be written";
        (*done)(std::move(*result));
    }
}

void noteCreated(const std::shared_ptr<ImportJob> &job, std::size_t row, RowWriteResult result);

// The notification half of noteCreated, factored out for the strict-mode
// commit-callback flush.
void auditCreatedUser(const ::drogon::HttpRequestPtr &req, int32_t userId);

void noteCreated(const std::shared_ptr<ImportJob> &job, std::size_t row, RowWriteResult result)
{
    RowOutcome &outcome = job->outcomes[row];
    outcome.status = "created";
    outcome.line = job->rows[row].line;
    outcome.username = job->rows[row].username;
    outcome.userId = result.userId;
    if (job->rows[row].password.empty())
        outcome.tempPassword = job->prepared[row].tempPassword;
    outcome.rolesFailed = result.rolesFailed;
    std::sort(outcome.rolesFailed.begin(), outcome.rolesFailed.end());
    for (const auto &roleName : job->prepared[row].roleNames)
    {
        if (std::find(outcome.rolesFailed.begin(), outcome.rolesFailed.end(), roleName) ==
            outcome.rolesFailed.end())
            outcome.rolesAssigned.push_back(roleName);
    }
    ++job->created;
    // P2-5c review hardening: in strict mode the row only exists after the
    // transaction commits -- auditing (or invalidating a cache entry for)
    // an account the commit could still roll back would leave drift, so the
    // notifications buffer until the commit callback. Partial mode is
    // autocommit: notify immediately.
    if (job->strict)
    {
        job->deferredNotifications.emplace_back(result.userId, result.publicSub);
        return;
    }
    auditCreatedUser(job->req, result.userId);
    ::fulla::drogon::UserCacheInvalidator::instance().invalidateUser(
      std::to_string(result.userId), result.publicSub
    );
}

// The notification half of noteCreated, factored out for the strict-mode
// commit-callback flush.
void auditCreatedUser(const ::drogon::HttpRequestPtr &req, int32_t userId)
{
    auditFromRequest(req, ae::kUserCreate, "success", "user", std::to_string(userId));
}

void noteFailed(const std::shared_ptr<ImportJob> &job, std::size_t row, const std::string &code, const std::string &message)
{
    RowOutcome &outcome = job->outcomes[row];
    outcome.status = "failed";
    outcome.line = job->rows[row].line;
    outcome.username = job->rows[row].username;
    outcome.code = code;
    outcome.message = message;
    ++job->failed;
}

// ---------------------------------------------------------------------------
// Partial mode: bounded-concurrency autocommit writes
// ---------------------------------------------------------------------------

void pumpPartial(const std::shared_ptr<ImportJob> &job)
{
    if (job->abandoned.load())
        return;
    std::vector<std::size_t> toDispatch;
    bool shouldFinish = false;
    {
        std::lock_guard<std::mutex> lock(job->partialMutex);
        while (job->inFlight < kInFlightRows && job->next < job->importable.size())
        {
            toDispatch.push_back(job->importable[job->next++]);
            ++job->inFlight;
        }
        if (job->inFlight == 0 && job->next >= job->importable.size() && !job->finished)
        {
            job->finished = true;
            shouldFinish = true;
        }
    }
    for (const std::size_t row : toDispatch)
    {
        writeImportedUser(
          job->db,
          job->rows[row],
          job->prepared[row],
          job->emailVerified,
          [job, row](RowWriteResult result) {
              {
                  std::lock_guard<std::mutex> lock(job->partialMutex);
                  if (!result.ok)
                      noteFailed(job, row, result.errorCode, result.errorMessage);
                  else
                      noteCreated(job, row, std::move(result));
                  --job->inFlight;
              }
              pumpPartial(job);
          }
        );
    }
    if (shouldFinish)
        finishImport(job);
}

// ---------------------------------------------------------------------------
// Strict mode: every write in one transaction
// ---------------------------------------------------------------------------

struct StrictState
{
    std::size_t next = 0;
};

void strictRollback(
  const std::shared_ptr<::drogon::orm::Transaction> &txn,
  const std::shared_ptr<ImportJob> &job,
  const std::string &what
)
{
    try
    {
        txn->rollback();
    }
    catch (...)
    {
    }
    LOG_ERROR << "user import (strict): rolled back: " << what;
    job->abandoned.store(true);
    respondError(job->req, job->cb, "DB_QUERY_ERROR", "user import rolled back: " + what);
}

// A free function on purpose: a self-capturing std::function would keep the
// transaction (and itself) alive forever and the commit would never run.
void strictAdvance(
  const std::shared_ptr<ImportJob> &job,
  const std::shared_ptr<::drogon::orm::Transaction> &txn,
  const std::shared_ptr<StrictState> &state
)
{
    if (job->abandoned.load())
        return;
    if (state->next >= job->importable.size())
    {
        // Every row is written. The commit happens when the last reference
        // to `txn` goes away, i.e. when this call stack unwinds; the
        // callback must therefore not capture the transaction.
        txn->setCommitCallback([job](bool committed) {
            if (!committed)
            {
                job->abandoned.store(true);
                respondError(job->req, job->cb, "DB_QUERY_ERROR", "user import: commit failed");
                return;
            }
            // The accounts are durable now: flush the buffered per-row
            // notifications (rollback would have stranded them).
            for (const auto &created : job->deferredNotifications)
            {
                auditCreatedUser(job->req, created.first);
                ::fulla::drogon::UserCacheInvalidator::instance().invalidateUser(
                  std::to_string(created.first), created.second
                );
            }
            finishImport(job);
        });
        return;
    }
    const std::size_t row = job->importable[state->next++];
    writeImportedUser(
      txn,
      job->rows[row],
      job->prepared[row],
      job->emailVerified,
      [job, txn, state, row](RowWriteResult result) {
          if (job->abandoned.load())
              return;
          if (!result.ok)
          {
              strictRollback(
                txn, job, "line " + std::to_string(job->rows[row].line) + " (" +
                            job->rows[row].username + "): " + result.errorMessage
              );
              return;
          }
          if (!result.rolesFailed.empty())
          {
              // Inside one transaction a half-armed user is a broken import.
              strictRollback(
                txn, job, "line " + std::to_string(job->rows[row].line) + " (" +
                            job->rows[row].username + "): roles not assigned: " +
                            joinNames(result.rolesFailed)
              );
              return;
          }
          noteCreated(job, row, std::move(result));
          strictAdvance(job, txn, state);
      }
    );
}

void runStrict(const std::shared_ptr<ImportJob> &job)
{
    try
    {
        job->db->newTransactionAsync([job](const std::shared_ptr<::drogon::orm::Transaction> &txn) {
            if (!txn)
            {
                job->abandoned.store(true);
                respondError(job->req, job->cb, "DB_QUERY_ERROR", "user import: transaction acquisition failed");
                return;
            }
            strictAdvance(job, txn, std::make_shared<StrictState>());
        });
    }
    catch (...)
    {
        job->abandoned.store(true);
        respondError(job->req, job->cb, "DB_QUERY_ERROR", "user import: transaction setup failed");
    }
}

// ---------------------------------------------------------------------------
// Password hashing off the IO loop
// ---------------------------------------------------------------------------

void onHashed(const std::shared_ptr<ImportJob> &job)
{
    if (job->abandoned.load())
        return;
    std::vector<std::size_t> ready;
    std::size_t hashFailures = 0;
    for (const std::size_t row : job->importable)
    {
        if (!job->prepared[row].hashFailed)
        {
            ready.push_back(row);
            continue;
        }
        ++hashFailures;
        RowOutcome outcome;
        outcome.line = job->rows[row].line;
        outcome.username = job->rows[row].username;
        outcome.status = "failed";
        outcome.code = "INTERNAL_ERROR";
        outcome.message = "password hashing failed";
        job->rejected.push_back(std::move(outcome));
    }
    job->importable.swap(ready);
    if (job->strict && hashFailures != 0)
    {
        // All or nothing survives this late too: the hash failure is a
        // failed row, so the document is refused and the still-clean rows
        // are reported as not imported.
        refuseImportable(job);
        finishImport(job);
        return;
    }
    if (job->importable.empty())
    {
        finishImport(job);
        return;
    }
    if (job->strict)
        runStrict(job);
    else
        pumpPartial(job);
}

void hashChunk(const std::shared_ptr<ImportJob> &job, std::size_t worker, std::size_t workers)
{
    for (std::size_t k = worker; k < job->importable.size(); k += workers)
    {
        if (job->abandoned.load())
            return;
        const std::size_t row = job->importable[k];
        Prepared &prepared = job->prepared[row];
        const std::string &password = job->rows[row].password;
        try
        {
            if (!password.empty())
            {
                prepared.passwordHash = ::fulla::common::utils::PasswordHasher::hash(password);
            }
            else
            {
                prepared.tempPassword = generateTemporaryPassword();
                prepared.passwordHash =
                  ::fulla::common::utils::PasswordHasher::hash(prepared.tempPassword);
            }
        }
        catch (...)
        {
            prepared.hashFailed = true;
        }
    }
}

void startHashing(const std::shared_ptr<ImportJob> &job)
{
    const std::size_t workers = std::min<std::size_t>(kHashWorkers, job->importable.size());
    auto pendingWorkers = std::make_shared<std::atomic<std::size_t>>(workers);
    auto loop = ::drogon::app().getLoop();
    for (std::size_t worker = 0; worker < workers; ++worker)
    {
        try
        {
            // Each worker touches only its own Prepared slots; the queueInLoop
            // hand-off is what makes them visible to the IO thread.
            std::thread([job, worker, workers, pendingWorkers, loop]() {
                hashChunk(job, worker, workers);
                if (pendingWorkers->fetch_sub(1) == 1)
                    loop->queueInLoop([job]() { onHashed(job); });
            })
              .detach();
        }
        catch (...)
        {
            // A worker could not be started: refuse the import rather than
            // report a partial hash set. Workers already running find the
            // job abandoned when they report.
            job->abandoned.store(true);
            respondError(job->req, job->cb, "INTERNAL_ERROR", "user import: could not start password hashing");
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Database pre-checks
// ---------------------------------------------------------------------------

struct Precheck
{
    std::mutex mutex;
    std::atomic<int> pending{3};
    std::atomic<bool> failed{false};
    std::set<std::string> usernames;
    std::set<std::string> emails;
    std::map<std::string, int32_t> roleIdByName;
};

void onPrecheck(const std::shared_ptr<ImportJob> &job, const std::shared_ptr<Precheck> &precheck);

void precheckDone(const std::shared_ptr<ImportJob> &job, const std::shared_ptr<Precheck> &precheck)
{
    if (precheck->failed.load())
        return;
    if (precheck->pending.fetch_sub(1) == 1)
        onPrecheck(job, precheck);
}

void precheckFailed(
  const std::shared_ptr<ImportJob> &job,
  const std::shared_ptr<Precheck> &precheck,
  const std::string &what
)
{
    if (!precheck->failed.exchange(true))
    {
        job->abandoned.store(true);
        respondError(job->req, job->cb, "DB_QUERY_ERROR", "user import: " + what);
    }
}

void lookupUsernames(
  const std::shared_ptr<ImportJob> &job,
  const std::shared_ptr<Precheck> &precheck,
  const std::vector<std::string> &usernames
)
{
    if (usernames.empty())
    {
        precheckDone(job, precheck);
        return;
    }
    try
    {
        Mapper<Users> mapper(job->db);
        // Every state counts: the UNIQUE constraint also covers soft-deleted
        // rows, so such a username cannot be reused.
        mapper.findBy(
          Criteria(Users::Cols::_username, CompareOperator::In, usernames),
          [job, precheck](const std::vector<Users> &rows) {
              {
                  std::lock_guard<std::mutex> lock(precheck->mutex);
                  for (const auto &row : rows)
                      precheck->usernames.insert(row.getValueOfUsername());
              }
              precheckDone(job, precheck);
          },
          [job, precheck](const DrogonDbException &e) {
              precheckFailed(job, precheck, std::string("username lookup failed: ") + e.base().what());
          }
        );
    }
    catch (...)
    {
        precheckFailed(job, precheck, "username lookup: Mapper construction failed");
    }
}

void lookupEmails(
  const std::shared_ptr<ImportJob> &job,
  const std::shared_ptr<Precheck> &precheck,
  const std::vector<std::string> &emails
)
{
    if (emails.empty())
    {
        precheckDone(job, precheck);
        return;
    }
    try
    {
        Mapper<Users> mapper(job->db);
        mapper.findBy(
          Criteria(Users::Cols::_email, CompareOperator::In, emails),
          [job, precheck](const std::vector<Users> &rows) {
              {
                  std::lock_guard<std::mutex> lock(precheck->mutex);
                  for (const auto &row : rows)
                      precheck->emails.insert(::fulla::common::utils::normalizeEmail(row.getValueOfEmail()));
              }
              precheckDone(job, precheck);
          },
          [job, precheck](const DrogonDbException &e) {
              precheckFailed(job, precheck, std::string("email lookup failed: ") + e.base().what());
          }
        );
    }
    catch (...)
    {
        precheckFailed(job, precheck, "email lookup: Mapper construction failed");
    }
}

void lookupRoles(
  const std::shared_ptr<ImportJob> &job,
  const std::shared_ptr<Precheck> &precheck,
  const std::vector<std::string> &roleNames
)
{
    if (roleNames.empty())
    {
        precheckDone(job, precheck);
        return;
    }
    try
    {
        Mapper<Roles> mapper(job->db);
        mapper.findBy(
          Criteria(Roles::Cols::_name, CompareOperator::In, roleNames),
          [job, precheck](const std::vector<Roles> &rows) {
              {
                  std::lock_guard<std::mutex> lock(precheck->mutex);
                  for (const auto &row : rows)
                      precheck->roleIdByName[row.getValueOfName()] = row.getValueOfId();
              }
              precheckDone(job, precheck);
          },
          [job, precheck](const DrogonDbException &e) {
              precheckFailed(job, precheck, std::string("role lookup failed: ") + e.base().what());
          }
        );
    }
    catch (...)
    {
        precheckFailed(job, precheck, "role lookup: Mapper construction failed");
    }
}

void onPrecheck(const std::shared_ptr<ImportJob> &job, const std::shared_ptr<Precheck> &precheck)
{
    if (job->abandoned.load())
        return;

    // The request-level default must itself be resolvable.
    for (const auto &defaultRole : job->defaultRoles)
    {
        if (precheck->roleIdByName.count(defaultRole) == 0)
        {
            job->abandoned.store(true);
            respondError(
              job->req, job->cb, "VALIDATION_INVALID_INPUT",
              "default_roles names an unknown role '" + defaultRole + "'"
            );
            return;
        }
    }

    for (std::size_t i = 0; i < job->rows.size(); ++i)
    {
        const ui::Row &row = job->rows[i];
        Prepared &prepared = job->prepared[i];
        RowOutcome outcome;
        outcome.line = row.line;
        outcome.username = row.username;

        // A row without roles gets the request default, like createUser's.
        const std::vector<std::string> wanted = row.roles.empty() ? job->defaultRoles : row.roles;
        std::vector<std::string> unknown;
        for (const auto &roleName : wanted)
        {
            auto it = precheck->roleIdByName.find(roleName);
            if (it == precheck->roleIdByName.end())
                unknown.push_back(roleName);
            else
            {
                prepared.roleIds.push_back(it->second);
                prepared.roleNames.push_back(roleName);
            }
        }
        if (!unknown.empty())
        {
            outcome.status = "failed";
            outcome.code = "VALIDATION_INVALID_INPUT";
            outcome.message = "unknown role(s): " + joinNames(unknown);
            job->rejected.push_back(std::move(outcome));
            ++job->failed;
            continue;
        }
        if (precheck->usernames.count(row.username) != 0)
        {
            outcome.status = "skipped";
            outcome.code = "VALIDATION_USERNAME_TAKEN";
            outcome.message = "username already exists";
            job->rejected.push_back(std::move(outcome));
            ++job->skipped;
            continue;
        }
        if (!row.email.empty() && precheck->emails.count(row.email) != 0)
        {
            outcome.status = "skipped";
            outcome.code = "VALIDATION_EMAIL_TAKEN";
            outcome.message = "email already exists";
            job->rejected.push_back(std::move(outcome));
            ++job->skipped;
            continue;
        }
        job->importable.push_back(i);
    }

    if (job->strict && (job->failed != 0 || job->skipped != 0))
    {
        // All or nothing: one bad row costs the whole import, and nothing
        // has been written yet.
        refuseImportable(job);
        finishImport(job);
        return;
    }
    if (job->importable.empty())
    {
        finishImport(job);
        return;
    }

    // R1 (P0) defense-in-depth: verify caller privilege ceiling over every role
    // to be granted (default_roles + per-row roles) before hashing or DB writes.
    std::vector<std::string> callerRoles;
    std::unordered_set<std::string> callerPermissions;
    if (job->req && job->req->getAttributes())
    {
        auto attrs = job->req->getAttributes();
        if (attrs->find("callerRoles"))
            callerRoles = attrs->get<std::vector<std::string>>("callerRoles");
        if (attrs->find("callerPermissions"))
            callerPermissions = attrs->get<std::unordered_set<std::string>>("callerPermissions");
    }
    const bool callerIsAdmin =
      std::find(callerRoles.begin(), callerRoles.end(), "admin") != callerRoles.end();
    if (callerIsAdmin)
    {
        startHashing(job);
        return;
    }

    std::set<std::string> wantedRoleSet(job->defaultRoles.begin(), job->defaultRoles.end());
    for (std::size_t idx : job->importable)
    {
        for (const auto &rn : job->prepared[idx].roleNames)
            wantedRoleSet.insert(rn);
    }
    if (wantedRoleSet.count("admin") != 0)
    {
        job->abandoned.store(true);
        respondError(
          job->req, job->cb, "AUTHZ_INSUFFICIENT_PERMISSIONS",
          "Non-admin callers cannot import users with the admin role");
        return;
    }
    if (wantedRoleSet.empty())
    {
        startHashing(job);
        return;
    }

    auto *plugin = ::drogon::app().getPlugin<::OAuth2Plugin>();
    auto resolver = plugin ? plugin->getRolePermissionResolver() : nullptr;
    if (!resolver)
    {
        job->abandoned.store(true);
        respondError(
          job->req, job->cb, "AUTHZ_INSUFFICIENT_PERMISSIONS",
          "Role permission resolver unavailable for privilege-ceiling check");
        return;
    }

    std::vector<std::string> wantedRoles(wantedRoleSet.begin(), wantedRoleSet.end());
    resolver->resolveForRoles(
      wantedRoles,
      [job, callerPermissions = std::move(callerPermissions)](
        std::unordered_set<std::string> grantedPermissions) {
          if (job->abandoned.load())
              return;
          for (const auto &perm : grantedPermissions)
          {
              if (callerPermissions.find(perm) == callerPermissions.end())
              {
                  job->abandoned.store(true);
                  respondError(
                    job->req, job->cb, "AUTHZ_INSUFFICIENT_PERMISSIONS",
                    "Cannot import users with roles exceeding caller's permissions");
                  return;
              }
          }
          startHashing(job);
      });
}

}  // namespace

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

void UserImportService::importUsers(const ::drogon::HttpRequestPtr &req, ResponseCallback cb)
{
    // One response sink with a deadline sized for the hashing phase; a late
    // completion may still audit, it can no longer answer.
    cb = ::fulla::drogon::http::makeOnceResponse(req, std::move(cb), kImportDeadlineSeconds)
           .callback;

    // getDbClient() aborts in Debug builds under memory storage: clean 404
    // before any DB touch (the EmailTemplateAdminService pattern).
    if (memoryMode())
    {
        respondError(req, cb, "VALIDATION_RESOURCE_NOT_FOUND", "user import requires a database");
        return;
    }

    auto body = req->getJsonObject();
    if (!body)
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "user import: JSON body required");
        return;
    }
    // Wrong-typed members are a 400: jsoncpp coercions throw inside the
    // handler and would escape to the event loop (#53).
    if (!body->isMember("csv") || !(*body)["csv"].isString())
    {
        respondError(req, cb, "VALIDATION_MISSING_REQUIRED_FIELD", "user import: csv (string) is required");
        return;
    }
    if (body->isMember("mode") && !(*body)["mode"].isString())
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "mode must be a string");
        return;
    }
    if (body->isMember("email_verified") && !(*body)["email_verified"].isBool())
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "email_verified must be a boolean");
        return;
    }
    std::vector<std::string> defaultRoles{"user"};
    if (body->isMember("default_roles"))
    {
        const Json::Value &roles = (*body)["default_roles"];
        if (!roles.isArray())
        {
            respondError(req, cb, "VALIDATION_INVALID_INPUT", "default_roles must be an array of strings");
            return;
        }
        if (roles.size() > kMaxDefaultRoles)
        {
            respondError(req, cb, "VALIDATION_INVALID_INPUT", "default_roles names too many roles");
            return;
        }
        defaultRoles.clear();
        std::set<std::string> seenDefaultRoles;
        for (const auto &role : roles)
        {
            if (!role.isString() || role.asString().empty())
            {
                respondError(req, cb, "VALIDATION_INVALID_INPUT", "default_roles must be an array of non-empty strings");
                return;
            }
            const std::string roleName = role.asString();
            if (seenDefaultRoles.insert(roleName).second)
                defaultRoles.push_back(roleName);
        }
    }
    const std::string mode = body->get("mode", "partial").asString();
    if (mode != "partial" && mode != "strict")
    {
        respondError(req, cb, "VALIDATION_INVALID_INPUT", "mode must be \"partial\" or \"strict\"");
        return;
    }

    ::drogon::orm::DbClientPtr db;
    try
    {
        db = ::drogon::app().getDbClient();
    }
    catch (...)
    {
        respondError(req, cb, "DB_CONNECTION_ERROR", "Database unavailable");
        return;
    }

    // The CSV is parsed before anything touches the database: a fatal
    // document never costs a query.
    ui::Limits limits;
    limits.passwordMinLength = ::fulla::drogon::validation::RuleSet::passwordMinLength();
    const ui::Parsed parsed = ui::parse((*body)["csv"].asString(), limits);
    if (parsed.fatal != ui::Fatal::None)
    {
        const char *code = parsed.fatal == ui::Fatal::TooLarge || parsed.fatal == ui::Fatal::TooManyRows
                             ? ui::kCodeInvalidInput
                             : (parsed.fatal == ui::Fatal::Empty ? ui::kCodeMissingField : ui::kCodeFormatError);
        respondError(req, cb, code, "user import: " + parsed.fatalMessage);
        return;
    }

    auto job = std::make_shared<ImportJob>();
    job->req = req;
    job->cb = cb;
    job->db = db;
    job->strict = (mode == "strict");
    job->emailVerified = body->get("email_verified", false).asBool();
    job->defaultRoles = std::move(defaultRoles);
    job->startedAt = std::chrono::steady_clock::now();
    job->rows = parsed.rows;
    job->prepared.resize(job->rows.size());
    job->outcomes.resize(job->rows.size());

    // Rows the parser refused: one outcome per line, every issue of that
    // line in the message.
    std::map<std::size_t, RowOutcome> refusedByLine;
    for (const auto &issue : parsed.issues)
    {
        auto &outcome = refusedByLine[issue.line];
        outcome.line = issue.line;
        outcome.username = issue.username;
        outcome.status = "failed";
        if (outcome.code.empty())
            outcome.code = issue.code;
        if (!outcome.message.empty())
            outcome.message += "; ";
        outcome.message += issue.message;
    }
    for (auto &entry : refusedByLine)
        job->rejected.push_back(std::move(entry.second));
    job->failed = job->rejected.size();
    job->parseRefused = job->rejected.size();

    if (job->rows.empty())
    {
        finishImport(job);
        return;
    }

    std::vector<std::string> usernames;
    std::vector<std::string> emails;
    std::set<std::string> roleNames(job->defaultRoles.begin(), job->defaultRoles.end());
    for (const auto &row : job->rows)
    {
        usernames.push_back(row.username);
        if (!row.email.empty())
            emails.push_back(row.email);
        roleNames.insert(row.roles.begin(), row.roles.end());
    }

    auto precheck = std::make_shared<Precheck>();
    lookupUsernames(job, precheck, usernames);
    lookupEmails(job, precheck, emails);
    lookupRoles(job, precheck, std::vector<std::string>(roleNames.begin(), roleNames.end()));
}

}  // namespace fulla::drogon::admin
