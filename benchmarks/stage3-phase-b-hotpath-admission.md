# Stage 3 Phase B — `FT-4.1` Evaluation, `CR-3.3` Pool-Pressure Admission & `#9` CPU-Offload Design

- **Date**: 2026-12-26
- **Branch**: `feat/cpp20-coroutines-stage3-phase-b` (based on Stage 3 Phase A `f7976195` / `origin/master @ 1418db0c`)
- **Drogon / libpq**: `drogon/1.9.14@fulla/patched` (`#109f6a167db661407d4ea20ca6d1aa66`, C++20, `with_postgres_batch=False`) + PostgreSQL 17 (`postgres:17-alpine`)

---

## 1. `FT-4.1` — `is_fast` × `auto_batch` 4-Combination Evaluation & Go/No-Go Ruling

### 1.1 Empirical 4-Combination Benchmark (`is_fast ∈ {false, true}` × `auto_batch ∈ {false, true}`)

> **Methodology & Environment Caveats**:
> 1. **Topology**: Ran on **Windows 11 host (MSVC 19.44 C++20 Release)** against a fresh **Docker Desktop PostgreSQL 17 (`postgres:17-alpine`)** container over loopback (`127.0.0.1:15432`), NOT Linux server -> Linux PostgreSQL.
> 2. **Single-Pass Runs (Not ABBA)**: Each cell below is a single-pass measurement (`4s` READ/WRITE, `3s` FANOUT/ERR5% after `1s` warmup), NOT interleaved ABBA (`A1/B1/A2/B2`). Given typical single-pass host variance (up to ±5–9%), small deltas (e.g. `<= 5%`) are directional only and do NOT substitute for W2's ABBA release gate.
> 3. **Compile-Time `with_postgres_batch=False`**: Fulla's Drogon recipe (`tools/conan/drogon/conanfile.py:53, 130`) defaults `with_postgres_batch` to `False` (`LIBPQ_BATCH_MODE=False`), and the root `conanfile.py` does not override it. Consequently, in this run (including `[ERR5%]`), Drogon executed **`PgConnection.cc:362`** rather than `PgBatchConnection.cc`, so `pipeline_aborts` observed `0` across all 4 combinations.

Measured with a dedicated Drogon 1.9.14 C++20 coroutine HTTP server (`threads=4`, `timeout=30s`, `statement_timeout=5s`, 1,000 seeded rows in `ft41_tokens`) using an HTTP/1.1 keep-alive load generator (`c=32` for single-query read, write, and mixed 2ms-sleep + 5% error injection; `c=16` for 3-way `drogon::when_all` fan-out).

#### Part A: Equal Total DB Connections = 16 (`threads=4`)
(`is_fast=false`: 16 shared connections; `is_fast=true`: 4 connections per IO loop = 16 total)

| Combo | `is_fast` | `auto_batch` | READ c=32 (QPS / P50 / P99) | WRITE c=32 (QPS / P50 / P99) | 3-way `when_all` FANOUT c=16 (QPS / P99) | Mixed 2ms-sleep + 5% Err c=32 (QPS / P99 / Aborts) | Same-Thread Resume |
|---|---|---|---|---|---|---|---|
| **A1** | `false` | `false` | 31,022 / 1.0ms / 2.1ms | 11,830 / 2.7ms / 4.1ms | 10,524 / 2.7ms | 5,920 / 9.2ms / 0 | 0% (0 / 151,152) |
| **B1** *(current bench shape)* | `false` | `true` | 32,395 (+4.4% vs A1) / 0.9ms / 2.0ms | 12,432 (+5.1% vs A1) / 2.6ms / 3.7ms | 11,399 (+8.3% vs A1) / 2.7ms | 6,968 / 5.8ms / 0 | 0% (0 / 157,229) |
| **C1** | `true` | `false` | **36,337 (+12.2% vs B1)** / 0.8ms / **1.6ms** | **14,343 (+15.4% vs B1)** / 2.2ms / **3.3ms** | **12,486 (+9.5% vs B1)** / **2.5ms** | 6,397 / 7.1ms / 0 | **100% (176,049 / 176,049)** |
| **D1** | `true` | `true` | 34,716 (+7.2% vs B1) / 0.9ms / 1.7ms | 13,918 (+12.0% vs B1) / 2.3ms / 3.5ms | 12,285 (+7.8% vs B1) / 2.5ms | 6,211 / 7.1ms / 0 | **100% (168,304 / 168,304)** |

#### Part B: Production-Sized Total DB Connections = 4 (`threads=4`)
(`is_fast=false`: 4 shared connections matching `config.prod.json`; `is_fast=true`: 1 connection per IO loop = 4 total)

| Combo | `is_fast` | `auto_batch` | READ c=32 (QPS / P50 / P99) | 3-way `when_all` FANOUT c=16 (QPS / P99) | Mixed 2ms-sleep + 5% Err c=32 (QPS / P99 / Aborts) | Same-Thread Resume |
|---|---|---|---|---|---|---|
| **A2** | `false` | `false` | 9,232 / 3.3ms / 5.7ms | 3,225 / 6.6ms | 1,586 / 22.9ms / 0 | 0% |
| **B2** *(current prod default)* | `false` | `true` | 8,949 (-3.1% vs A2) / 3.4ms / 6.0ms | 3,057 (-5.2% vs A2) / 7.5ms | 1,712 / **21.4ms** / 0 | 0% |
| **C2** | `true` | `false` | 9,253 (+3.4% vs B2, +0.2% vs A2) / 3.4ms / 5.7ms | 3,209 (+5.0% vs B2, -0.5% vs A2) / 7.1ms | 1,505 (-12.1% vs B2) / **42.5ms (+99% P99 vs B2)** / 0 | **100%** |
| **D2** | `true` | `true` | **10,308 (+15.2% vs B2)** / 3.0ms / 4.8ms | 3,061 (+0.1% vs B2) / 8.4ms | 1,516 (-11.4% vs B2) / **31.0ms (+45% P99 vs B2)** / 0 | **100%** |

*(Note: During Part B WRITE c=32, B2/C2/D2 overlapped a PostgreSQL WAL checkpoint flush with 115–260ms P95/P99 spikes; WRITE comparison is therefore anchored on Part A where WAL flush did not confound the 4s window.)*

#### Key Empirical Observations
1. **Throughput & thread-affinity upside is real when connection budget is abundant (`total=16`)**: `is_fast=true, auto_batch=false` (**C1**) delivered **+9.5–15.4% QPS** over `B1` (`is_fast=false, auto_batch=true`) across FANOUT/READ/WRITE with **100% same-IO-thread coroutine resumption** (zero cross-thread hops).
2. **Head-of-Line (HOL) blocking hurts tail latency and mixed QPS on small pools (`total=4`)**: Splitting 4 shared connections into `1 conn/thread` (`C2`/`D2`) degraded mixed-latency P99 by **+45% to +99%** (`21.4ms` -> `31.0ms–42.5ms`) and reduced mixed QPS by **-11.4% to -12.1%** because a busy IO loop cannot borrow an idle connection from another loop.
3. **`auto_batch=false` beat `auto_batch=true` under `is_fast=true` at `total=16`**: `C1` outperformed `D1` across all 3 core workloads (`+4.7%` read, `+3.1%` write, `+1.6%` fanout).

### 1.2 Capacity Formula & Drogon 1.9.14 Source-Level Hard Constraints

| Dimension | Fact / Source Evidence | Production Impact |
|---|---|---|
| **Connection capacity formula** | `is_fast=true` opens `R × N × C_fast` connections (`R` replicas, `N = number_of_threads` logical cores). With `config.prod.json` (`number_of_threads: 0`, `C=4`) on 8-core × 3 HA replicas: `3 × 8 × 4 = 96` PG connections (vs PG default `max_connections=100`). Lowering `C_fast=1` triggers the +45–99% HOL P99 penalty measured in Part B. | Unacceptable connection-budget multiplier without mandatory PgBouncer |
| **Singleton repository caching** | `PostgresRepositoryBase` & `RedisRepositoryBase` cache `DbClientPtr` / `RedisClientPtr` in process-singleton members during main-thread startup; **106** non-comment `getDbClient()` / `getRedisClient()` call sites across `libs/` and `apps/` span startup bootstrappers, cleanup timers, and repositories. | High refactor blast radius; `getFastDbClient()` cannot be called from non-IO threads |
| **Missing `hasFastRedisClient()`** | `HttpAppFramework.h:1407-1438` (`hasDbClient` `:1407`, `hasFastDbClient` `:1414`, `getRedisClient` `:1429-1430`, `getFastRedisClient` `:1437-1438`), `RedisClientManager.h:39-44`: Drogon 1.9.14 has `hasFastDbClient()` (verified in `Unit_P0_CoroThreadAffinity_HasFastDbClientFalseWhenNonFast`), but **no `hasFastRedisClient()`** (`getFastRedisClient()` asserts then dereferences `end()` in Release). | Unsafe dynamic Redis fast-mode probing |
| **`DbClientLockFree` + `with_postgres_batch=True` pipeline abort** | `DbClientLockFree.cc:176-195, 625-648`, `PgBatchConnection.cc:530-538`: when Drogon is built with `with_postgres_batch=True` (`LIBPQ_SUPPORTS_BATCH_MODE=1`) **and** `auto_batch=true` is enabled (currently `with_postgres_batch=False` in Fulla's recipe), `DbClientLockFree` pipelines multiple unrelated HTTP requests onto one `PgConnection`; any single SQL error aborts all subsequent unrelated requests in that pipeline (`PGRES_PIPELINE_ABORTED`). | Cross-request cascading failure latent hazard if `with_postgres_batch=True` is ever enabled alongside `is_fast=true` |
| **Sync transaction assertion** | `DbClientLockFree::newTransaction()` (`DbClientLockFree.cc:231-242`, `assert(0)` at `:240`, `return nullptr` at `:241`). | Any remaining sync transaction site (`libs/drogon/src/admin/ClientManagementService.cc:1542`, `apps/server/src/SchemaManager.cc:206`) crashes |

### 1.3 Formal Ruling: `FT-4.1 = NO-GO` (Maintain `is_fast: false` for v2.0.0)

Despite the +9.5–15.4% directional DB throughput gain of `C1` (`is_fast=true, auto_batch=false`) at `total=16`, the combination of `R × N × C_fast` connection scaling, +45–99% HOL tail-latency degradation and -11–12% mixed QPS drop at `total=4`, 106 singleton-cached call sites, missing `hasFastRedisClient()`, and `DbClientLockFree::newTransaction()` assertion makes `is_fast: true` a **NO-GO** for v2.0.0.

**Locked W1–W4 Coroutine Thread-Affinity Discipline**:
1. After the first `co_await` on DB/Redis, execution resumes on a DB/Redis worker thread (`cross_thread_resumes = 100%`). Never call synchronous `Mapper`, `execSqlSync`, or `sync_wait` afterwards (`drogon#2331`).
2. Before mutating `HttpRequestPtr` session/attributes after a suspend point, hop back to the request IO loop only after checking `ioLoop->isRunning()` (prevents leaking coroutine frames onto a stopped `EventLoop` whose `funcs_` queue is no longer drained after `quit()`, verified in `Unit_P0_CoroThreadAffinity_StoppedEventLoopGuard`).
3. **Future Re-evaluation Trigger**: Revisit `is_fast: true` (strictly paired with `auto_batch: false`) only after (a) PgBouncer transaction pooling is standard in HA deployments, (b) AR-5/W4 eliminates singleton-cached `DbClientPtr` outside request threads, and (c) upstream Drogon adds `hasFastRedisClient()`.

---

## 2. `CR-3.3` (Part 1) — Bounded Connection-Pool Stress & `when_all` Admission Policy

### 2.1 Verified Test Evidence (`CoroPhaseB.ThreadAffinityAndPoolPressure`)

All 6 Phase B tests (`26 assertions / 6 test cases`, `ctest -L CoroPhaseB --no-tests=error`) pass cleanly:
1. **Oversubscribed Fan-Out (`Unit_P0_CoroPool_OversubscribedFanOut_NoDeadlockAndBoundedQueue`)**: `pool_size=4`, `concurrency=16`, `fan_out=3` (`48 > 4`). Completed 48/48 queries with zero deadlock, `peakActive <= 4`, real FIFO queuing exercised (`peakQueueDepth > 0`), and `activeCount == 0` on exit.
2. **`when_all` Fast-Error + Slow-Sibling (`Unit_P0_CoroPool_WhenAllFastErrorSlowSibling_ZeroUafAndOccupancy`)**:
   - Proved `drogon::when_all` does **not** cancel the slow sibling when a fast sibling throws; it waits until the slow sibling finishes before unwinding/destroying the frame (zero UAF), meaning the slow sibling continues occupying a pool slot for its full duration.
   - Proved that `drogon::when_all` drops all exceptions after the first (`exceptionFlag_.test_and_set()`) and requires default-constructible `T`. Wrapping `fulla::common::result::Result<T>` in `std::optional<Result<T>>` preserves **all** branch errors cleanly.
3. **Live PostgreSQL 17 Isolated `pool=4` (`Integration_P0_CoroPool_LivePostgres_Pool4_ParallelFanOut`)**:
   - Uses a process-static isolated `::drogon::orm::DbClient::newPgClient(connInfo, 4, true)` (`timeout=15s`, mirroring `tests/common/DbDiagnostics.h` so it never touches `app().getDbClient()` and never self-joins on `DbLoop` teardown).
   - Verified `16/16 SELECT 1` (`8 × 2 > 4`), `workerResumes=16` (100% worker-thread resumption measured against each coroutine's own pre-`co_await` thread), and real libpq `when_all(SELECT 1 / 0, SELECT pg_sleep(0.05))` completing cleanly with zero hang and zero UAF.

### 2.2 Important Semantic Correction on `await_cb_with_timeout`
- `fulla::drogon::coro::await_cb_with_timeout` **only bounds caller wait time** (atomically drops late callbacks). It does **not** send `PQcancel` to PostgreSQL; once `DbClientImpl` has dispatched SQL to a `PgConnection`, that connection remains in `busyConnections_` until PostgreSQL's `connect_options.statement_timeout` (`5s` in `config.prod.json`) fires.
- Therefore, **never** rely on `await_cb_with_timeout` to free PostgreSQL pool slots under overload; rely on `statement_timeout` + bounded fan-out below.

### 2.3 Pool-Size Tiered `when_all` Fan-Out & Fallback Policy

| `db_clients[0].number_of_connections` | Allowed `when_all` Read-Only Fan-Out | Failure-Branch Slot-Occupancy Guidance |
|---|---|---|
| **`<= 4`** (`config.prod.json` default) | **Sequential (fan-out = 1)** by default; max fan-out = 2 only on low-QPS admin endpoints | A single 5s slow sibling holds 25% of the entire pool; do not fan out on user-facing paths |
| **`16 – 32`** | Up to **2-way** read-only fan-out | Prefer `std::optional<Result<T>>` return channel to avoid silent secondary error loss |
| **`>= 64`** (`config.bench.json` / high-capacity prod) | Up to **3-way** read-only fan-out (e.g., `UserAdminService::listUsers` count + page + roles) | Keep `statement_timeout <= 5s` so non-cancelled slow siblings release promptly |
| **Inside any DB Transaction (`transPtr`)** | **FORBIDDEN (fan-out = 1 strictly)** across all pool sizes | Only issue sequential queries on the same `transPtr`; never touch the main pool inside an open transaction |

### 2.4 W2 (`CR-3.7`) Gating Status
- **W1 (`CR-3.4`) is UNLOCKED**: `FT-4.1` is formally decided (`NO-GO`) and `CR-3.3` Part 1 (pool-pressure safety + tiered `when_all` rules) is closed.
- **W2 (`CR-3.7`, hot-path protocol endpoints) remains GATED (`CR-3.3` stays `in-progress`)** until per-path same-machine ABBA (`A1/B1/A2/B2`, `driver.limited == false`) numbers for S2 / S3 / S5 / S6 (and `UserAdminService::listUsers`) are recorded during the first W2 hot-path prototype. Note also that `drogon::Task<T>::promise_type` is third-party and does not overload `operator new`; any future frame-allocation optimization would evaluate `fulla::common::coro::Task<T>` only if W2 ABBA measurements show frame allocation is a material bottleneck.

---

## 3. Deferred `#9` — Hardened PBKDF2 310K CPU-Offload Design Specification (For W1)

Deferred from Phase B (Option B) so Phase B remains strictly an evaluation & admission PR. When landed in W1 as a dedicated PR, the implementation must satisfy all 5 adversarial-review invariants:

1. **Internal-Only Placement (Zero Public SDK Leakage)**: Place the helper at `libs/drogon/src/coro/CpuOffload.h` (NOT `libs/drogon/include/fulla/**`) so `tools/api-diff/api-baseline.txt` stays untouched.
2. **Bounded Queue with Pre-Consume Admission (No OOM DoS & No Token Burn)**:
   - `trantor::ConcurrentTaskQueue` uses an **unbounded** `std::queue`. Wrap it with an atomic `pendingTasks_` counter and hard `maxQueueDepth` cap (e.g., `64`).
   - Enforce overload rejection (`503 Service Unavailable` + `Retry-After`) **before** any irreversible DB write (specifically before `steps::consumeResetToken` in `PasswordResetController::confirmCoro`, or fall back inline if a token has already been consumed so a valid reset token is never burned).
   - Add `/api/password-reset/confirm` to Hodor `sub_limits` in `apps/server/config/config.prod.json` (currently only `/api/password-reset/request` is rate-limited in `sub_limits`).
3. **Explicit Shutdown Lifecycle (Zero UAF / Zero Coroutine Frame Leak)**:
   - Never use a bare function-local `static trantor::ConcurrentTaskQueue` (which drops queued tasks on `~ConcurrentTaskQueue()` -> `await_cb` never fires -> `AsyncTask` frame leaks under LSan, or resumes after `OAuth2Plugin`/`DbClient` teardown -> UAF).
   - Bind pool shutdown explicitly to `OAuth2Plugin::shutdown()` / `app().getLoop()->runOnQuit(...)`: reject new submissions, drain or fail queued callbacks with a cancellation exception so every suspended coroutine unwinds cleanly before Drogon tears down IO loops and DB clients.
   - Unit test local pool instances in `libs/drogon/test/` (GTest normal `main()` exit, bypassing `test_main.cc`'s `std::_Exit`) using lightweight deterministic tasks (never concurrent 310K PBKDF2 loops under ASan/TSan/gcov).
4. **Optional `resumeLoop` Hop-Back**: Capture `trantor::EventLoop::getEventLoopOfCurrentThread()` before offloading and, if non-null and `isRunning()`, hop back via `queueInLoop` so downstream code is never left running on a CPU worker thread with `getEventLoopOfCurrentThread() == nullptr`.
5. **Domain Layer (`AuthService`) Disposition**: The 2 PBKDF2 helper functions (`hashPassword` / `verifyPassword`, 6 call sites) in `libs/identity/src/AuthService.cc` remain untouched in W1 (Domain must stay Drogon-free per `arch_guard` R1/R6) and will be addressed in W4 via a framework-neutral executor port in `libs/common`.
