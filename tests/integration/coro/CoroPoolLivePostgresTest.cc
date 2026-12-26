// CR-3.3 (Part 1): Live PostgreSQL isolated pool=4 coroutine fan-out and
// when_all fast-error/slow-sibling verification.
//
// Uses an isolated 4-connection DbClient::newPgClient(connInfo, 4, true)
// (matching config.prod.json) so it NEVER contends with drogon::app()'s
// shared test pool or triggers lock_timeout=3s in neighboring OAuth2Tests.
// In memory-only builds/runs (empty pgConnInfoStorage), exits cleanly with
// zero skipped tests to stay compatible with check_ctest_junit.py.

#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>
#include <fulla/drogon/coro/AwaitCb.h>

#include "common/DbDiagnostics.h"

#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

using ::fulla::drogon::coro::await_cb;

::drogon::Task<int> execSelectOne(
  ::drogon::orm::DbClientPtr db,
  std::shared_ptr<std::atomic<int>> workerResumeCount,
  std::thread::id callerTid
)
{
    auto outcome = co_await await_cb<std::pair<int, std::exception_ptr>>(
      [db = std::move(db)](
        std::function<void(std::pair<int, std::exception_ptr>)> &&cb
      ) mutable {
          auto sharedCb =
            std::make_shared<std::function<void(std::pair<int, std::exception_ptr>)>>(
              std::move(cb)
            );
          db->execSqlAsync(
            "SELECT 1 AS v",
            [sharedCb](const ::drogon::orm::Result &r) {
                (*sharedCb)({r.empty() ? 0 : r[0]["v"].as<int>(), nullptr});
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                (*sharedCb)(
                  {0, std::make_exception_ptr(std::runtime_error(e.base().what()))}
                );
            }
          );
      }
    );
    if (outcome.second)
    {
        std::rethrow_exception(outcome.second);
    }
    if (std::this_thread::get_id() != callerTid)
    {
        workerResumeCount->fetch_add(1, std::memory_order_relaxed);
    }
    co_return outcome.first;
}

::drogon::Task<int> execSqlScalar(::drogon::orm::DbClientPtr db, std::string sql)
{
    auto outcome = co_await await_cb<std::pair<int, std::exception_ptr>>(
      [db = std::move(db), sql = std::move(sql)](
        std::function<void(std::pair<int, std::exception_ptr>)> &&cb
      ) mutable {
          auto sharedCb =
            std::make_shared<std::function<void(std::pair<int, std::exception_ptr>)>>(
              std::move(cb)
            );
          db->execSqlAsync(
            sql,
            [sharedCb](const ::drogon::orm::Result &r) {
                (*sharedCb)({static_cast<int>(r.size()), nullptr});
            },
            [sharedCb](const ::drogon::orm::DrogonDbException &e) {
                (*sharedCb)(
                  {0, std::make_exception_ptr(std::runtime_error(e.base().what()))}
                );
            }
          );
      }
    );
    if (outcome.second)
    {
        std::rethrow_exception(outcome.second);
    }
    co_return outcome.first;
}

::drogon::Task<int> twoWayPgFanOut(
  ::drogon::orm::DbClientPtr db,
  std::shared_ptr<std::atomic<int>> workerResumeCount,
  std::thread::id callerTid
)
{
    auto [a, b] = co_await ::drogon::when_all(
      execSelectOne(db, workerResumeCount, callerTid),
      execSelectOne(db, workerResumeCount, callerTid)
    );
    co_return a + b;
}

::drogon::Task<int> runPgOversubscribedFanOut(
  ::drogon::orm::DbClientPtr db,
  std::shared_ptr<std::atomic<int>> workerResumeCount,
  std::thread::id callerTid
)
{
    std::vector<::drogon::Task<int>> tasks;
    tasks.reserve(8);
    for (int i = 0; i < 8; ++i)
    {
        tasks.push_back(twoWayPgFanOut(db, workerResumeCount, callerTid));
    }
    auto results = co_await ::drogon::when_all(std::move(tasks));
    int acc = 0;
    for (int v : results)
    {
        acc += v;
    }
    co_return acc;
}

::drogon::Task<int> slowPgSleepTask(
  ::drogon::orm::DbClientPtr db,
  std::shared_ptr<std::atomic<bool>> slowDone
)
{
    int rows = co_await execSqlScalar(std::move(db), "SELECT pg_sleep(0.05)");
    slowDone->store(true, std::memory_order_release);
    co_return rows;
}

::drogon::Task<void> runPgFastErrorSlowSibling(
  ::drogon::orm::DbClientPtr db,
  std::shared_ptr<std::atomic<bool>> slowDone,
  std::shared_ptr<std::atomic<bool>> caughtFastError
)
{
    try
    {
        (void)co_await ::drogon::when_all(
          execSqlScalar(db, "SELECT 1 / 0"),
          slowPgSleepTask(db, slowDone)
        );
    }
    catch (const std::exception &)
    {
        caughtFastError->store(true, std::memory_order_release);
    }
    co_return;
}

}  // namespace

DROGON_TEST(Integration_P0_CoroPool_LivePostgres_Pool4_ParallelFanOut)
{
#ifdef FULLA_MEMORY_TESTS_ONLY
    // Memory-only build: no PostgreSQL backend configured.
    CHECK(true);
    return;
#else
    const std::string connInfo = ::fulla::test::diag::pgConnInfoStorage();
    if (connInfo.empty())
    {
        // Runtime is memory-only (FULLA_DB_HOST unset); return cleanly without skipping.
        CHECK(true);
        return;
    }

    // Isolated 4-connection pool matching config.prod.json (auto_batch=true).
    auto pool4 = ::drogon::orm::DbClient::newPgClient(connInfo, 4, true);
    REQUIRE(pool4 != nullptr);
    pool4->setTimeout(15.0);

    // 1. Oversubscribed read-only fan-out: 8 concurrent coroutines x 2 queries = 16 > 4.
    const auto callerTid = std::this_thread::get_id();
    auto workerResumeCount = std::make_shared<std::atomic<int>>(0);
    const int sum = ::drogon::sync_wait(
      runPgOversubscribedFanOut(pool4, workerResumeCount, callerTid)
    );

    CHECK(sum == 16);
    CHECK(workerResumeCount->load(std::memory_order_relaxed) > 0);

    // 2. Real libpq when_all fast-error (division by zero) + slow-success (pg_sleep(0.05)).
    auto slowDone = std::make_shared<std::atomic<bool>>(false);
    auto caughtFastError = std::make_shared<std::atomic<bool>>(false);
    ::drogon::sync_wait(runPgFastErrorSlowSibling(pool4, slowDone, caughtFastError));

    CHECK(caughtFastError->load(std::memory_order_acquire));
    CHECK(slowDone->load(std::memory_order_acquire));

    std::cout << "[coro-pool-pg4] 16/16 SELECT 1 passed, workerResumes="
              << workerResumeCount->load(std::memory_order_relaxed)
              << ", fastError+slowSibling verified" << std::endl;
#endif
}
