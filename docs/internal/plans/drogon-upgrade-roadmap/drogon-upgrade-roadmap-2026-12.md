# fulla Drogon 升级与 C++20 协程路线图（2026-12 → 滚动）

> **这是什么**：把 Drogon 升到最新稳定版、把语言标准默认升到 C++20、并以"运行期开关 + 分批迁移"的方式把异步编排全部迁到协程的执行计划，外加一份"Drogon 现有能力里还值得采纳什么"的处置清单。
> **版本**：v1.10（2026-12-24，基于最新主干 `master @ ae3d2979` 与 `v1.9.0` 已发版事实复审同步）。§1.1 / §1.2 / §1.4 / §1.5 是 2026-12-16 的实测、2026-12-18 复核，§1.3 是 2026-12-17 逐行核对 v1.9.14 源码的结果；2026-12-21 经 `/grill-me` 全部拍板 **D1 / D3 / D4 / D5 / D6 / D8 / D9 / D10**，并基于本地 Drogon v1.9.14 源码（`CoroMapper.h` / `coroutine.h`）实证改写 **D3**：**继续禁用 `CoroMapper<T>`**，改由 `Mapper<T>` 回调为核 + 统一 `await_cb` 薄壳 + 仓储接口非虚 inline `*Coro()` 暴露协程，与配套架构重构方案（`fulla-architecture-refactoring-design-2026-12.md` v1.3）100% 同向。
> **状态**：**全部决策已裁定（v1.10，2026-12-24，Stage 0 进行中）**。因 `v1.9.0` 已作为安全/可观测/Admin UI 版本正式发布（`82cd9bde`），Stage 1（Drogon 1.9.14 + 4 项高危安全回移 + `#2640` + 零行为变更 `AR-1`，保持 C++17）改锚 **v1.10.0（MINOR）**；Stage 2（C++20 无条件升级 + 迁移开关）与 Stage 3 首批迁移经预发布通道（`v2.0.0-alpha.N` / `rc.N`）锚 **v2.0.0（MAJOR）**；`docs/contribute/versioning-and-release.md`（及中文镜像）同步增补"临时迁移开关"生命周期条款。
> **依据**：`async-refactor-assessment.md`（协程方案当时被排除，并列出了三个解禁条件——正是本路线图 Stage 2 要做的事；原件已于 2026-12-30 退役删除，可从 git 历史 `326db28e^:docs/productization-evolution/done/async-refactor-assessment.md` 恢复）、[upstream-drogon-session-issue.md](../../audits/upstream-drogon-session-issue.md)、`docs/adr/ADR-0012.md`（C++17 锁定与协程排除）、`docs/adr/ADR-0009.md`（ORM 模型生成纪律）。
> **与 IAM / AI 路线图的关系**：独立赛道，不占 IAM 的包号。`v1.8.0` / `v1.9.0` 均已发版，随时可由 Stage 0 转入 Stage 1：Stage 1 挂 **v1.10.0**（MINOR，零 SDK 破坏），Stage 2 与 Stage 3 首批经预发布通道挂 **v2.0.0**（MAJOR，C++20 升版），后续波次在 **v2.x** 滚动（§10 D5 / D8）；与 P3-5（#412 多实例 HA）、P3-7（#414 可观测）的交叉见 §9 H-4。
> **状态（2026-12-30 复核，`master @ 4d6561bb` / v1.10.0）**：**Stage 0 与 Stage 1 已随 v1.10.0（2026-12-29）交付**——DR-0.2 基线、DR-0.3 机器可读清单（`tools/migration-inventory/`）、DR-1.1–1.8（本地 Conan 补丁配方 `tools/conan/drogon/`、ORM 重生成、有限 DB 超时、`#2640` 回移与 D6 双防线）与 AR-1 棘轮（R4b = 203 / R4c / R8）均已在 master；上文 §2 表里 Stage 1 "待推送"的表述作废。**Stage 2 / Stage 3 在分支上进行中**：PR #611（Stage 2 + AR-2a）、#591 / #595（Stage 3 Pilot 与 Phase B）、#599 / #601（W1 批次）、#600（H-5）开放待合并；"过渡开关生命周期"条款已随 `4d6561bb` 进入 `docs/contribute/versioning-and-release.md`，ADR-0017（CR-2.5，#515）尚未落地。工作项状态以 GitHub [#494](https://github.com/voidvec/fulla/issues/494)（Drogon / C++20）与 [#546](https://github.com/voidvec/fulla/issues/546)（AR-1…AR-6）为准；#495 / #496、#502–#511、#547 在 2026-12-30 仍为开放状态（发版后未关）。本文其余内容（§1 实测、§10 D1–D10 裁定、§6 波次计划）仍是现行权威，只回填文末的执行记录。

## 0. 目标与硬约束

**总目标**：Drogon 1.9.13 → v1.9.14；语言标准默认升到 C++20；另设一个独立的运行期协程开关（默认开），以此为过渡把多步异步编排全部迁到协程；迁移完成后开关移除。同时把 Drogon 现有能力里对本项目有用的部分清点一遍，给出采纳 / 搁置 / 不采纳的处置。

**终态**：多步异步编排全部是协程。回调写法只留在单步原语的签名上——Domain 端口、仓储方法、Drogon 自己的回调 API——外面都有一层 awaitable 薄壳，业务代码里不再出现嵌套回调。这与 Drogon 自己的架构一致（§1.3）：回调为核、协程为壳。终态仍保留回调的只有三类：① Drogon 不提供协程形态的入口（`DROGON_TEST` 用例体、插件 `initAndStart`、advice 注册）；② 单步原语的签名；③ 处理器的注册签名（路由表只认回调签名，协程实现挂在入口函数后面）。

**硬约束**（继承 IAM 路线图三条，另加本赛道两条）：

1. **无性能回归**——五场景基准 ≥ 90%。热路径同样要迁移，但受准入约束：协程版 A/B ≥ 95% 且 P99 不劣化才切换（D4）。

2. **无契约破坏**——公共头 SemVer、oasdiff、错误码×8 / 端点×5 同步零遗漏。**本赛道新增一类契约**：SDK 构建契约（编译器最低版本、`compiler.cppstd`，以及 `linux-x86_64` 预编译静态库所要求的匹配工具链）。遵循 `docs/contribute/versioning-and-release.md` 的 SemVer 纪律（D8 推荐项）：**v1.10.0（MINOR）只做 Drogon 1.9.14 升级与安全加固、维持 C++17**；**C++20 升版严格挂 v2.0.0（MAJOR，须经 `v2.0.0-alpha.N` / `beta.N` / `rc.N` 预发布通道）**；同时在 `ADR-0017` 与中英文双语 `docs/contribute/versioning-and-release.md` 中修订版本政策，正式引入"临时迁移开关（Transition / Migration Flag）"生命周期条款（引入时明示日落计划、至少保留 1 个 MINOR 版本的弃用告警后允许在 MINOR 移除），使 `coroutines.migrated_routes_enabled` 可在 `v2.x` 合法下线。所有工具链与配置变更同步写入 `docs/sdk/sdk-integration-guide.md` 与 `docs/sdk/sdk-runtime-contract.md`。

3. **开源核心承诺不破**。

4. **发布构建只跟上游 tag**——不钉 master。master 上的修复进"上游差距台账"（§1.4），逐条裁定是否回移（D1）。

5. **Domain 层不依赖 Drogon**（现有 arch-guard）。Domain 层的多步编排协程化时，用放在 `libs/common` 的框架中立 Task，不用 `drogon::Task`（D7 已裁定）。

已裁定的前提：语言标准不是开关，C++20 直接升；v1.8.0 发版前不动 master 上的依赖图；协程开关关闭时，服务器走原来的异步回调方式。

对最后一条的范围说明（由"新代码协程单源"推出，不是新裁定）：开关落地后新写的处理器只有协程版，没有回调孪生，不受开关控制。因此开关配置键诚实命名为 `coroutines.migrated_routes_enabled`（环境变量 `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED`），语义明确为"关 = 迁移名单内的存量条目走回调版，名单外的新处理器照常跑协程"；新处理器若遇协程特有故障，通过镜像回滚或 `git revert` 处置。CI 与回滚演练按此精确语义准备。

## 1. 调研结论

### 1.1 版本现状

| 问题 | 结论 | 证据 | 
| ----- | ----- | ----- | 
| v1.9.14 是最新版吗 | **是最新稳定版**（2026-10-12 发布），此后没有新 tag | GitHub releases：v1.9.13 = 2026-05-07，v1.9.14 = 2026-10-12；tags 列表里它上面只有 v1.10.0-beta.0…3 | 
| 1.10.0 是什么 | 只是 **HTTP/2 客户端**的 beta（beta.3 = 2025-12-21，预发布），没有服务端 HTTP/2；近一年没有新 beta | v1.10.0-beta.3 release notes | 
| 稳定版落后 master 多少 | **44 个未发版提交**（2026-10-18 → 2026-12-16），含一批安全加固和一个协程修复 | `compare/v1.9.14...master`，相关项见 §1.4 | 
| Conan Center | 维护清单（`recipes/drogon/config.yml`）里只剩 1.9.14，**但远端仍提供 1.9.13 及本项目锁定的配方修订**；带 `conan.lock` 的解析不受影响 | 2026-12-18 `conan list "drogon/1.9.13#251680a4…" -r conancenter` | 
| 2.0 | 上游 "Drogon 2.0" 讨论 issue #682 仍开放（2026-04 更新），预告有 breaking changes | drogonframework/drogon#682 | 

所以升级**没有被动紧迫性**：1.9.13 今天仍可复现构建（修订 5 之前的"被动紧迫性"说法有误，已撤回）。紧迫性来自安全面——1.9.14 自带请求走私 / 挂死类加固（§1.2"库内修复"），master 上还有一批没发版的（§1.4），本项目现在都没有。

### 1.2 1.9.13 → 1.9.14 对本项目的实际影响

两版源码已逐一 diff（59 commits / 140 files），并对照了本机 Conan 缓存里 1.9.13 的配方。

**必须联动改的依赖**

* `brotli`：1.9.13 配方固定 `brotli/1.1.0`，1.9.14 配方改成 `brotli/[>=1.1.1 <2]`。本项目 `conanfile.py` 与 `conan.lock` 都锁 1.1.0，必须升到 1.1.1 或 1.2.1（CCI 现存 1.1.0 / 1.1.1 / 1.2.1）。

* `trantor`：配方要求 `[>=1.5.25 <2]`，锁文件目前解析到 1.5.26；CCI 现存 1.5.26 / 1.5.28 / 1.5.29。刷新锁文件时是否跟着升要显式决定——建议同车升到最新 1.5.x，但基准测试把它单列为一个变量。

* 配方选项名没变（`with_boost` / `with_ctl` / `with_orm` / `with_postgres` / `with_redis` / `with_sqlite` / `with_brotli` 仍有效）。新增 `with_postgres_batch`、`with_spdlog`，默认 False，不动。`with_postgres_batch` 对应 libpq 批处理 API 这条**另一条实现**；本项目在用的自动批处理走的是配置键 `db_clients[].auto_batch`（默认 / 生产 / 基准配置都开着，`ConfigLoader.cc:572` 读取），保持选项默认即行为不变。

**公共头变更 → 本项目暴露面**

| 变更 | 1.9.14 行为 | 对本项目 | 
| ----- | ----- | ----- | 
| 路径参数解析失败（#2551 / #2558） | `std::invalid_argument` / `out_of_range` 不再进异常处理器，改走 `handleBadPathParameter`：记 `LOG_ERROR`，经 `app().getCustomErrorHandler()` 返回 **400** | **本项目没有端点受影响**：路由参数全是 `const std::string&`（控制器头里 89 处），而 `getHandlerArgumentValue<std::string>` 只做 move、不抛异常，新分支只在数值等类型的转换抛 `std::invalid_argument` / `out_of_range` 时才走。本项目没有注册自定义错误处理器（无 `setErrorHandler` 调用），所以将来若有人加数值型路径参数，拿到的是 Drogon 默认 400 页面而不是 Error Envelope。处置见 DR-1.4 与 D9 | 
| `DbClient::setReconnectInterval` + 配置键 `reconnect_interval`（#2611，默认 1.0s） | 断线重连间隔可配 | 现成的生产韧性旋钮（DR-1.5） | 
| `HttpAppFramework::hasDbClient()` / `hasFastDbClient()`（#2547） | 运行期查询 DB client 是否已配置 | `storage_type=memory` 分支现在靠配置判断，可改用（DR-1.5） | 
| `HttpClient::addHeader()` 默认头、`outstandingRequests()`（#2594） | 客户端级默认头；在途请求数 | `DrogonOAuthHttpClient` 两处重复的 `User-Agent` / `Accept` 可收敛；在途数可入指标 | 
| `drogon_test`：断言上报外提 + `-r <tests...>`（#2565） | 断言展开字符串只在失败时构造；一次可指定多个用例 | 957 个 `DROGON_TEST` 所在的单一测试二进制直接受益（DR-1.7） | 
| `Task::promise_type` 加 `= default`（#2580，Clang 21 SIGSEGV） | 修复 | 协程化的前提，随升级自带 | 
| `RealIpResolver` 支持 IPv6（#2598） | — | 本项目未用该插件（自行处理 `X-Forwarded-For`，7 处） | 
| 协程 WebSocket 控制器（#2523） | `WebSocketCoroController<T>` | 本项目 WebSocket 用量为 0，无关 | 
| `PubSubService` 写时复制（#2607 / #2620） | — | 未使用 | 
| `SqlType` / `ColumnMeta` 元数据（#2589） | 主要面向 MySQL | 不涉及 | 
| 四个新纯虚函数（`hasDbClient`、`setReconnectInterval`、`outstandingRequests`、`addHeader`） | 派生类必须实现 | 本项目只派生了 `OAuth2Plugin : drogon::Plugin<…>`，没有 `HttpClient` / `DbClient` / `HttpAppFramework` 派生类，不受影响 | 

**库内修复（自动受益，需回归验证）**

* Redis 事件循环遇到未处理 `POLLERR` 空转（#2608）——本项目 80 处 Redis 命令。

* `HttpClient` 超时后的回调所有权（#2609）、重连时重新解析域名（#2548）——本项目 18 处 `sendRequest`（webhook 投递、backchannel logout、上游 IdP、社交登录）。

* PostgreSQL：预编译语句缓存加上界（#2618）、类型化查询错误（#2616）、`string_view` 绑定（#2571）、初始化连接时的 `bad_weak_ptr`（#2614）。

* 同时带 `Content-Length` 与 `Transfer-Encoding` 的请求判为歧义（#2550）、`Expect: 100-continue` 零长体（#2560）、连接缓冲区 sizing（#2532）——请求走私 / 挂死类加固。

**`drogon_ctl` 模板变化 → ORM 模型需重生成**

* `model_cc.csp` 在每处 `strptime` 前加了 `stm.tm_isdst = -1;`（DST 修复 #2536）。现有 37 个生成的模型 `.cc` 里 30 个含 `strptime`、0 个含 `tm_isdst`（2026-12-18 当前分支计数；v1.8.0 分支还在动模型，Stage 1 要重数），重生成后的预期 diff 是这些文件各加一行。

* 自定义 `namespaceName` 与文件扩展名变量（#2539 / #2604）改变了 `using namespace` 的生成形状；默认参数下语义不变，需目视确认。

* 生成的模型头在 api-diff 面内（`api-baseline.txt` 里指向 `models/*.h` 的条目已从 34 行增至 48 行，2026-12-24 实测）。头文件骨架只要动一行就是 BREAKING，minor 版本下不能直接认可，要同一个 PR 更新基线并写明理由（DR-1.2）。

**1.9.13 专属 workaround（升级后逐条复核）**

| 位置 | 内容 | 1.9.14 修了吗 | 
| ----- | ----- | ----- | 
| `libs/common/src/config/ConfigManager.cc:413-432`、`tests/unit/config/ConfigManagerTest.cc:68` | #382：`session_timeout == 0` 时 `~CacheMap` 解引用已析构的 `EventLoop` | **没有**（`CacheMap.h` 两版无差异）。workaround 与启动校验保留，注释改成"Drogon ≤ 1.9.14" | 
| `tests/common/RequestLatencyAssertions.h:311` | 指标导出用 `std::to_string`，六位小数 | 复核断言是否仍与版本耦合 | 
| `tests/fixtures/ClientMetricExportModeHost.cc:542` | #300：绕开静态初始化顺序的 teardown UAF | 没有对应修复；`app().quit()` 死锁修复（#2691）和 quit advice（#2694）只在 master | 
| `benchmarks/diagnostics/connection-churn/*` | #303：accept 之后连接不被任何事件循环处理 | 没有对应修复；需重跑诊断矩阵取证 | 
| `docs/internal/audits/upstream-drogon-session-issue.md` | 无 cookie 的请求也建 Session，吞吐税约 -54% | **上游未落地**：`findSessionForRequest` 两版无差异，master 的提交标题里也没有 | 

### 1.3 Drogon 的协程机制（2026-12-17 逐行核对 v1.9.14 源码）

**没有开关。** CMake 的 `USE_COROUTINE` 选项声明之后，全源码只有声明处两行引用，不控制任何代码。唯一的门是编译器宏 `__cpp_impl_coroutine`，即"这个 TU 以 C++20 编译"：73 处 `#ifdef` + 4 处 `#if defined` 全在头文件里，`lib/src`、`orm_lib/src` 没有编进库的协程代码。本机实测当前 Drogon 1.9.13 的构建缓存是 `USE_COROUTINE:BOOL=OFF`；Conan 工具链把 `compiler.cppstd=17` 写成 `CMAKE_CXX_STANDARD 17`。

**逐处理器启用，按函数签名识别。** `FunctionTraits::isCoroutine` 只认三种返回类型：`Task<HttpResponsePtr>`（处理器直接返回响应）、`Task<>`（处理器自带 callback 参数、自己调用）、`AsyncTask`。注册宏不变，就是普通的 `ADD_METHOD_TO`——1.9.14 没有专门的协程注册宏。

**`HttpBinder` 是"协程 → 回调"的适配器。** 对协程处理器，binder 起一个 `AsyncTask`，`co_await` 处理器，把结果喂给和回调处理器同一个 callback；`std::exception` 走 `app().getExceptionHandler()`（本项目只有 server 的 main 注册了 `ExceptionHandlerSetup`，测试二进制与 embedder 都没注册）；非 `std::exception` 只记日志、不回响应——回调路径同样如此。参数存活是有保证的：binder 按值持有 `req`、把路径参数 move 进调用，处理器签名里的 `const T &` 所引用的对象在整个 `co_await` 期间都活着。第一方的入口函数要自己保证同样的事（CR-2.3）。过滤器与 middleware 同构：`HttpCoroFilter<T>` / `HttpCoroMiddleware<T>` 的回调接口是 `final`，内部 `async_run` 之后 `co_await`。

**所有协程 API 都是回调 API 外面的薄壳。** 这是 Drogon 自己的架构：回调为核、协程为壳，从不写第二份实现。

| 协程 API | 包装的回调 API | 
| ----- | ----- | 
| `DbClient::execSqlCoro` | `SqlBinder` + 成功 / 异常回调 | 
| `CoroMapper<T>` | 回调形式的 Mapper 函数（`MapperAwaiter`） | 
| `DbClient::newTransactionCoro` | `newTransactionAsync` | 
| `RedisClient::execCommandCoro` / `newTransactionCoro` | 回调形式的 Redis 命令 | 
| `HttpClient::sendRequestCoro` | `sendRequest` | 

**恢复线程 = 触发回调的线程。** 每个 awaiter 都是在回调里直接 `handle.resume()`：

* 非 fast 模式的 DB / Redis client，回调在各自的循环线程上触发，`co_await` 之后的代码就在那里继续。上游 issue drogon#2331（未关闭，2025-06）：`co_await CoroMapper` 之后再调同步版 `Mapper` 会死锁，维护者的答复是改用 fast db client。**本项目所有配置都是 `is_fast: false`。**

* `HttpClient` 在 client 自己的循环上恢复。

* 回调写法下今天就是这样，协程没有改变线程语义，只是把线程跳转变得不显眼。

**基础件的行为**

| 基础件 | 行为 | 
| ----- | ----- | 
| `Task<T>` | 惰性（`initial_suspend` 挂起），完成后对称转移回调用方；异常存在 promise 里，`co_await` 时重抛。promise 不限制 `await_transform`，所以 `drogon::Task` 协程里可以直接 `co_await` 任何 awaitable，框架中立 Task 也在内 | 
| `AsyncTask` | 立即执行；异常逃逸 → `LOG_FATAL` + `std::terminate()`。`async_run` 用的就是它 | 
| `sync_wait` | 另起一个线程跑协程，阻塞调用方 | 
| `when_all` | 并发等待一组 awaitable。可变参数版接受任何可 `co_await` 的类型，`std::vector` 重载只收 `drogon::Task`。等**全部**子任务结束后才恢复，不取消兄弟任务；有子任务抛异常时只保留最先到达的那个，恢复时重抛，其余结果丢弃。每条子任务各占一个连接 / 客户端，扇出宽度受连接池约束 | 
| `sleepCoro` / `queueInLoopCoro` / `switchThreadCoro` / `untilQuit` | 定时、切到指定循环执行任务、切线程、等循环退出 | 

**缺陷与成熟度**

* 1.9.14 的 `CallbackAwaiter::await_resume()` 返回指向 awaiter 内部的 `const T &`，而 awaiter 是 `co_await` 全表达式结束即销毁的临时量。`const auto &r = co_await db->execSqlCoro(...)` 和 `for (auto &v : co_await when_all(...))` 都读已释放的内存。修复只在 master `50746249`（#2640，2026-10-28），**没进任何 tag**——协程落地前必须处理（D6）。

* 未关闭的上游 issue：#2331（线程归属）、#2173（协程控制器 + middleware 改响应头不生效，2024-09 起）、#2303（协程处理器不支持 `fromRequest<T>` 参数映射）、#2526（生成的模型关系访问器没有协程版，与本项目无关）。

* 不支持协程的：`DROGON_TEST` 用例体（测试里要用 `sync_wait` / `async_run` 包裹）、插件 `initAndStart`、各 advice 注册接口（仍是同步或回调签名）。

* 抽检 2 个生成的模型头，都已带 `#ifdef __cpp_impl_coroutine` 的 `CoroMapper` 访问器——一旦以 C++20 编译就自动可用，不需要为此重生成。

* Drogon 核心没有内置 tracing（头文件里没有 Tracer 相关接口）；IAM P3-7 的 OTel 接入得靠 advice 钩子自建。

**对开关设计的两个推论**（C++20 无条件启用之后）：

1. `__cpp_impl_coroutine` 恒有定义，Drogon 的协程模板在"开"与"关"下都可用。协程开关只能落在第一方代码上，控制的是"走哪一份实现"。

2. Drogon 让回调签名和协程签名在同一控制器、同一路由表里共存，所以同一个二进制可以同时装着两种实现，启动时选哪条不需要重新构建。开关可以是运行期的。

### 1.4 上游差距台账：master 领先 v1.9.14 的相关提交（未发版）

| 日期 | 提交 | 内容 | 与本项目 | 初步处置（H-2） | 
| ----- | ----- | ----- | ----- | ----- | 
| 2026-10-27 | 3c068bd8 #2630 | 修 CVE-2023-26137 / 26138（请求 / 响应头、HttpUtils） | 高——面向公网的认证服务器 | **Stage 1 即刻回移**（触发 H-2 安全例外） | 
| 2026-10-28 | 045e02e8 #2645 | 状态行、content-type、重定向的入口处拦截 CR/LF | 高 | **Stage 1 即刻回移**（触发 H-2 安全例外） | 
| 2026-10-28 | 50746249 #2640 | `CallbackAwaiter` 按值返回 | 高——协程落地的前置 | **Stage 1 同配方回移**（提前消除协程悬垂根因，D6） | 
| 2026-10-29 | 20f689e6 #2646 | Content-Length 必须是完整十进制 | 高——请求走私类 | **Stage 1 即刻回移**（触发 H-2 安全例外） | 
| 2026-11-12 | 57116128 #2665 | 请求与响应路径的 HTTP framing 加固 | 高 | **Stage 1 即刻回移**（触发 H-2 安全例外） | 
| 2026-11-02 | 33f7b0eb #2659 | 整体安全审计加固（解析器、静态文件、WebSocket 等） | 中 | 等下个 tag；**Stage 0 回移演练核验 `#2665` 是否依赖本提交的解析器 hunk，若依赖则将对应子 hunk 升格为 Stage 1 前置** | 
| 2026-10-30 | 4ceee689 #2651、a2f8aa51 #2625 | 畸形 multipart、disposition 参数独立解析 | 中——multipart 解析器可达（10 处引用） | 等下个 tag（若公网暴露面大可并入 Stage 1） | 
| 2026-10-30 | c4322274 #2650 | 响应解析器 chunk size 溢出 | 中——出站客户端 | 等下个 tag | 
| 2026-11-27 | 6a6e1cde #2676 | 连接关闭过程中 HttpClient 丢请求 | 中——webhook / backchannel 投递正确性 | 等下个 tag | 
| 2026-11-27 | 5744ed70 #2677 | HttpClient 超时按单次提交计 | 中 | 等下个 tag | 
| 2026-12-10 | 342338fb #2686、56c48c42 #2689 | PG socket 输入未消费即停轮询；断连后用 Trantor channel 移除 | 中——DB 可用性 | 等下个 tag | 
| 2026-12-11 | 91618631 #2691 | 有挂起的同步请求时 `app().quit()` 死锁 | 中——#300 的线索 | 等下个 tag | 
| 2026-12-16 | 62db8f26 #2694 | 事件循环退出前执行的 quit advice | 中——#300 / #382 的根治方向 | 等下个 tag（FT-4.4 跟踪） | 
| 2026-12-01 | 9c38fee3 #2680 | 路径里的字面 `+` 不再解码成空格 | 低——核对是否有路径参数含 `+` | 等下个 tag | 
| 2026-11-27 | 1aa49592 #2678 | HttpClient 可选 HTTP 代理 | 低——企业出网场景，跟踪 | 等下个 tag（FT-4.4） | 
| 2026-12-09 | 9ad062bb #2687 | zstd 压缩 | 低 | 等下个 tag（FT-4.4） | 
| 2026-10-24 | befc2938 #2637 | 非 Linux listener 上也应用连接回调 | 低——#303 复测时留意 | 等下个 tag | 

### 1.5 本项目异步面基线（`libs` + `apps`，grep 计数）

| 指标 | 数量 | 
| ----- | ----- | 
| `Mapper<X>` 构造 | 约 430（具名声明约 304 + 匿名临时量约 129；口径同 arch-guard R4 的 `\bMapper\s*<`，已剔除注释行） | 
| `findBy` / `findOne` 调用 | 260 | 
| `execSqlAsync` / `execSqlSync` | 74 / 9（同步版：`SchemaManager` 启动路径 6、`ParSharedStores.h` 接口默认实现 2、注释 1；请求路径上为 0） | 
| `execSqlAsyncFuture` | 0 | 
| `execCommandAsync` / `execCommandSync` | 80 / 1 | 
| `HttpClient::newHttpClient` / `sendRequest` | 17 / 18 | 
| advice 注册 | 19，全部在 `apps/server/src` | 
| `HttpFilter` 派生类 | 3 个定义，2 个已注册（`RequestValidationFilter` 未注册） | 
| 路由注册相关行（`METHOD_LIST` / `ADD_METHOD_TO` 等，含起止行） | 245 | 
| `co_await` / `drogon::Task` 使用 | 0（生成的模型头除外） | 
| `getFastDbClient` 使用 | 0；配置里 DB / Redis client 均为 `is_fast: false` | 
| `DROGON_TEST` 用例 | 957，挂在同一个测试二进制的 ctest 条目 `OAuth2Tests` 上；`Contract.*` 用例按用例单独注册 ctest 条目（CI 用 `-r` 逐个起进程跑） | 
| 最大文件 | `SessionController.cc` 3778 行、`TokenEndpointController.cc` 3488 行、`UserAdminService.cc` 2157 行 | 
| 深嵌套代理指标（≥ 24 个前导空格的行） | `TokenEndpointController.cc` 828、`SessionController.cc` 753、`UserAdminService.cc` 538、`GitHubController.cc` 52 | 
| 连接池与超时（`db_clients[0]`） | 默认 / dev / bench / prod：池 10 / 5 / 64 / 4，`timeout` -1.0 / -1.0 / -1.0 / 60.0；测试二进制强制 30s（#299） | 
| Redis 超时兜底 | 6 个 Redis 适配器 + `OAuth2Plugin` + `RedisCachedTokenRepository` 用 `runAfter` + 一次性包装兜底断连 | 

数字取自 2026-12-18 的工作树（v1.8.0 分支仍在变），grep 口径、未剥离注释。修订 5 及之前有两处口径错误：`Mapper` 只数了匿名临时量（122），少算约 3.5 倍；advice 把注释与声明里的提及也算了进去（27）。

**分层规模**（迁移范围的基本盘）：

| 层 | 目录 | `.cc` 数 | 行数 | 深嵌套集中的文件 | 
| ----- | ----- | ----- | ----- | ----- | 
| Adapter / Controller | `libs/drogon/src` | 101 | 约 4.7 万 | 三个最大的控制器 | 
| Adapter | `libs/storage-postgres/src`、`libs/storage-redis/src` | 56 + 10 | 约 7.75 万（含生成代码） | — | 
| 装配 | `apps/server/src` | 19 | 约 1.1 万 | `OrgMemberService.cc` 2529 行、`ApplicationService.cc` 1892 行 | 
| Domain | `libs/common`、`libs/oauth2`、`libs/identity` 的 `src`（arch-guard 的 Domain 定义） | 43 | 约 1.67 万 | `TokenService.cc` 415、`AuthorizationService.cc` 127、`SocialLinkService.cc` 126、`ScimService.cc` 101、`OidcUpstreamAuthService.cc` 81 | 
| Adapter | `libs/storage-memory/src`——内存实现是适配器，不属于 Domain（不在 arch-guard 的 `DOMAIN_LIBS` 里，其中 5 个文件 include 了 `<drogon/drogon.h>`） | 8 | 约 1750 | — | 

Domain 层没有 `Mapper` / `execSqlAsync`（走端口），但多步编排的嵌套回调是真实存在的，集中在协议核心服务里。

**C++17 锚点**：根 `CMAKE_CXX_STANDARD 17`；16 处 per-target `CXX_STANDARD 17`（分布在 14 个 CMakeLists）；示例是 2 个 C++ 工程——`examples/third-party-host` 由 `add_subdirectory` 进来、跟根设置，`examples/full-stack-host` 是**独立工程**（`ctest --build-and-test`，模拟外部消费者），自带 `set(CMAKE_CXX_STANDARD 17)`，不读根设置（`examples/` 下另有 nextjs-demo，非 C++）；`cppstd=17` 出现在约 18 个跟踪文件（`CMakePresets.json` 17 处但都只是 description 文案、CI workflow、脚本、文档、`llms-full.txt`、build-and-test skill），评审补出的一处是 `tools/feature-matrix/run.py:74`；缓存键里带 `cpp17` 字面量的 workflow 有 6 个（`_build-test` / `_coverage-run` / `_sdk-smoke` / `feature-matrix` / `release` / `sanitizer`）。两处独立构建不读主标准：`tools/feature-matrix/test_routes.py`（`g++ -std=c++17`）和 connection-churn 探针（`cxx_std_17`）。

**治理锚点**：`docs/adr/ADR-0012.md`、`.claude/rules/db-operations.md`（CoroMapper 禁令）、`TECH_SPECS.md`（接口优先级表 + "语言标准 C++17"）、根 `AGENTS.md` 索引行、`libs/drogon/AGENTS.md`、`libs/storage-postgres/AGENTS.md`、`cmake/orm_compat.h`（全局强制包含的 `std::codecvt_utf8_utf16` 垫片。**它的 C++20 分支从未被编译过，而且必然编不过**：先 include `<codecvt>`，再在 `namespace std` 里重定义 STL 仍然保留的 `codecvt_utf8_utf16`。2026-12-18 实测：clang 22 + MSVC STL 14.44，`-std=c++20` 强制包含该头 → `error: redefinition of 'codecvt_utf8_utf16'`；不包含它时只剩 STL4017 弃用警告。处理见 CR-2.2）；`docs/adr/` 当前最大编号是 0016，后继 ADR 是 **ADR-0017**；`docs/adr/ADR-0006.md` 第 15 行明文把协程列为排除项，要加"已被 ADR-0017 修订"的说明。

## 2. 阶段总览

| 阶段 | 内容 | 版本锚点 | 状态 | 包 | 
| ----- | ----- | ----- | ----- | ----- | 
| **Stage 0 — 决策与基线** | 定版升级目标与 master 跟进策略；在 v1.9.0 发布构建上录基线；建全量迁移清单并分波 | 无（不改业务代码） | ✅ | DR-0x | 
| **Stage 1 — 升到 1.9.14（仍 C++17）** | 换依赖图 + 4 项高危安全与 `#2640` 本地补丁回移 + `AR-1` 止血棘轮，不动语言标准，零 SDK 破坏 | **v1.10.0（MINOR）** | ✅（本地分支 `feat/drogon-1.9.14-stage1` 已完成全套 9 个 commit，待推送触发三平台 CI 与两臂压测出口门） | DR-1x | 
| **Stage 2 — C++20 升级与协程开关** | C++20 无条件落地；迁移开关与统一入口；ADR 与双语发版政策改写；ABI 一致性校验；文档契约同步 | **v2.0.0-alpha.N / rc.N → v2.0.0（MAJOR）** | ✅（独立分支 `feat/cpp20-coroutines-stage2` 已完成全套 `CR-2.1`~`CR-2.6` + `AR-2a` 本地提交与 Win+Linux 双平台 C++20 验证） | CR-2x | 
| **Stage 3 — 协程试点与全量迁移** | 试点、适配层、热路径准入实验，然后分四波（W1–W4）把多步异步编排全部迁到协程，最后按临时开关条款日落 | 试点、适配层与 W1 首批进 **v2.0.0**；其余在 **v2.x** 按波次滚动并日落 | ⬜ | CR-3x | 
| **Stage 4 — 特性采纳** | FastDbClient、跨副本失效广播、协程 middleware 等评估项 | 滚动 | ⬜ | FT-4x | 
| **H — 横切** | 上游差距台账、安全回移策略、上游贡献、与 IAM 的联动 | — | 🔄 | H-x | 

排期原则：

1. **以已发布的 `v1.9.0` 为起跑线。** `v1.8.0` 与 `v1.9.0` 均已打 tag，Stage 0 补齐 `v1.9.0` 基线、补丁 `git apply` 实测与机器可读清单后，即可从最新 `master` 起分支进入 Stage 1（`v1.10.0`）。

2. **先升级、再换标准、最后才动代码。** 三步各做一次独立 A/B（1.9.13 → 1.9.14 @ C++17；C++17 → C++20 且零协程；每次迁移单独测），出现回归时能直接归因。

3. **迁移按波次推进，每一波都能独立交付。** 不做一次性大改；名单里的条目逐个日落，随时可以停在任何一个稳定点。

4. 周期估算按"单人 + AI 辅助流程"（与 IAM 路线图同一假设）：Stage 0 约 2–3 天，Stage 1 约 1 周，Stage 2 约 1.5–2 周，Stage 3 试点约 1 周、适配层 1–2 周；各波次的工时在 CR-3.6 试点复盘后按实测校准。

5. **FT-4.1（fast client）的 go/no-go 排在 CR-3.3 之前。** 它决定热路径上的协程在哪个线程恢复，是 W2 代码怎么写的前提；原排在 Stage 4 太晚。

## 3. Stage 0 — 决策与基线

| ID | 工作包 | 内容 | 验收 | 
| ----- | ----- | ----- | ----- | 
| DR-0.1 | 定版剩余决策 | 逐条确认 §10 的待定项（D1 / D3 / D4 / D5 / D6，以及评审新增的 D8 / D9 / D10）；"上游差距台账"随本文件维护（§1.4），不另建副本，给每条标"回移 / 等下个 tag / 不涉及" | 八个决策有结论；台账每行有处置 | 
| DR-0.2 | 升级前基线 | 在 **v1.9.0 发布构建**上记录**趋势锚点**（对照关系是 v1.9.0 → v1.10.0 → v2.0.0）：五场景 QPS / P99、峰值 RSS、`fulla-tests` 编译耗时、`OAuth2Tests` 墙钟、connection-churn 诊断矩阵结果。**门槛判定不用这份数字**：每个阶段的性能门都是同机、同 session、背靠背的两臂对比——A 臂是同一个基线提交按旧锁文件 / 旧标准重新构建，B 臂是待测提交；同机、同 session 背靠背、压测机不饱和、各臂 `session_timeout` / `enable_session` 一致，这是 `benchmark-methodology` skill 现有的纪律；轮数与统计口径（建议 ≥ 5 轮交错、取中位数、错误率 < 0.01%）是评审给的建议值，Stage 0 定版后补进 skill。不用冻结数字的依据是 skill 记下的跨日方差（可达 ±9%），它分辨不了 5% 的准入线。RSS 与会话保留档位绑定记录 | 冻结锚点与每次两臂数据都落 `benchmarks/`，注明 Drogon / trantor / brotli 版本与 Conan 包修订 | 
| DR-0.3 | 全量迁移清单 | 盘点全部多步异步编排单元（处理器、服务方法、后台任务），按 §6 的四波（W1–W4）归类；同步处理器和单步原语不在清单内（jwks / discovery 是同步处理器，不入名单）。名单落成**机器可读文件**：条目 → `Class::method`、波次、验收用的 `DROGON_TEST` 用例名、原回调实现的冻结行数，供 CR-2.4 的名单守卫对账。准入条件：有端点 E2E 或契约测试覆盖；共享的业务步骤是"返回值或错误"的形态——不是的话**必须先交独立的行为不变值化重构 PR**，再冻结回调版（这部分工时计入 CR-3.6）；单次迁移 PR 的非生成代码 diff 上限约定为 **≤ 500 行**（大文件按子端点拆分）；迁移提交之前先有覆盖成功与错误分支的双态快照对比测试 | 清单覆盖 §1.5 分层规模表里的每一层，每条有波次与验收用的测试；名单文件能被守卫读取；试点 1 的条目在此定下 | 

## 4. Stage 1 — 升到 Drogon 1.9.14（仍 C++17）

| ID | 工作包 | 内容与切入点 | 验收 | 
| ----- | ----- | ----- | ----- | 
| DR-1.1 | 依赖图升级 | `conanfile.py`：`drogon/1.9.14`、brotli → 1.1.1+；决定 trantor 是否跟到最新 1.5.x；以 v1.9.0 发版后的 master 为基；确认 `with_boost=False` 等 drogon 选项仍全部有效，新选项保持默认。**刷新锁文件走"从现有锁出发的部分更新"**：`conan lock create conanfile.py --lockfile=conan.lock --lockfile-partial --lockfile-clean`。不要走无锁解析：Conan 2.22.1 下 `conan lock create … --lockfile=""` / `conan graph info --lockfile=""` 遇上本项目的配方形状会 `AssertionError`（`graph.py:139 propagate_downstream`；2026-12-18 复现，去掉 `override=True` 仍崩，最小 drogon 配方不崩）。部分更新路径已用仓库外的配方副本演练通过，预期 diff 只有两行：`drogon/1.9.14#0a12011e…`、`brotli/1.1.1#81f56065…`，trantor 维持 1.5.26。`conanfile.py` 与 `conan.lock` 必须同一个 PR 提交——CI 各腿的 `conan install` 不带 `--lockfile-partial`（严格锁，冲突即失败），只有本地 `build.sh` 带。同时将 CI 的 Conan CLI 版本显式锁死并归档 `AssertionError` 最小复现，避免后续 Conan 小版本升级意外击穿构建。若发版前上游尚未发布含安全修复的 `v1.9.15`，按 H-2 通过本地补丁配方（统一约定引用名如 `drogon/1.9.14@fulla/patched` 或 `tools/conan/drogon` 显式本地修订）将 §1.4 的 4 项高危安全加固（`#2630` / `#2645` / `#2646` / `#2665`，按 Stage 0 演练结论视需包含 `#2659` 解析器前置 hunk）与 `#2640` 一并打入（若上游已发 `v1.9.15` 则直接升级 tag 并清空对应 patch）。**全构建入口 `conan export` 传播**：为防止未先导出配方导致 Conan Center 解析失败，所有 6 个 CI workflow、`deploy/docker/Dockerfile`、`build.sh`、`env_setup.bat`、独立工程 `examples/full-stack-host` 及 `CONTRIBUTING.md` 必须在 `conan install` 前统一前置 `conan export tools/conan/drogon`。包 ID 变化会让所有 CI 腿和 release 镜像从源码重编整个依赖图（ccache 不覆盖 Conan 依赖；`release.yml` 镜像 job 上限 150 分钟） | 三平台与 `examples/full-stack-host` 干净环境下（前置 `conan export`）`conan install --build=missing` 全通过；锁文件 diff 受控；`conanfile.py` 与 `conan.lock` 同 PR；Conan 版本已锁；首跑耗时有记录、镜像 job 不超时 | 
| DR-1.2 | ORM 模型重生成 | 用 `drogon_ctl` 1.9.14 跑 `/orm-gen`，不手改（ADR-0009）；diff 预期 = 含 `strptime` 的模型 `.cc` 各加一行 `stm.tm_isdst = -1;`（当前 30 个，Stage 1 重数）+ `using namespace` 形状调整。生成的模型头在 api-diff 面内，头文件骨架有变化就是 BREAKING：同一个 PR 更新 api-diff 基线并写明理由 | 重生成 diff 逐文件目视确认；契约测试全绿；api-diff 基线同步且差异逐条有解释 | 
| DR-1.3 | 1.9.13 专属 workaround 复核 | 按 §1.2 的表逐条复核；`ConfigManager.cc` / `ConfigManagerTest.cc` 的 #382 注释改为"Drogon ≤ 1.9.14"并保留校验 | 每条有"保留 / 可移除"结论，代码注释标明适用版本范围 | 
| DR-1.4 | 行为变更核对 | 类型化路径参数 500 → 400：**本项目没有端点受影响**（§1.2），补一条回归测试钉住"路由参数全是字符串"这个前提，防止以后有人加数值型路径参数时无声落入默认 400 页面。真正遗留的缺口与升级无关、今天就在：Drogon 默认错误处理器产生的 404 / 405 / 413 一族响应不走 Error Envelope，而整个测试树只有 1 条 CORS 断言（`SecurityTest.cc`）。处置按 D9 推荐项 (a)：Stage 1 维持 Drogon 默认页并补一组"框架级错误响应（400/404/405/413）形态 + CORS 头"契约测试守护现状，保证升级 PR 零外部契约变更；并在文档中显式区分 `getCustomErrorHandler()`（框架级 HTTP 错误）与 `getExceptionHandler()`（处理器异常兜底）两条独立链路。`Content-Length` + `Transfer-Encoding` 歧义请求被拒（#2550）：核对前置代理行为 | 回归测试在位；D9 有结论；按结论补契约测试或同步文档 | 
| DR-1.5 | 低成本新能力接线 | `db_clients[].reconnect_interval` 写进生产配置与 `configuration-guide.md`（PG 不可达时降低重连频率和日志量）；`hasDbClient()` 替换靠配置判断"无 DB"的分支；`DrogonOAuthHttpClient` 用 `addHeader()` 收敛默认头；`outstandingRequests()` 可选入指标。顺带定一件事：`db_clients[].timeout` 在默认 / dev / bench 配置里是 `-1.0`——拿不到连接的查询永不报错（`tests/test_main.cc` 的 #299 注释把它叫作 null-resp 特征），`config.prod.json` 是 60s。非 prod 配置要不要也改成有限值，在这里定；协程化之后它会从"难查"变成"池自锁时的全站挂死"（R12） | 每项有对应测试或文档；`timeout` 有书面结论 | 
| DR-1.6 | #303 / #300 复测 | 在 1.9.14（+ 新 trantor）上重跑 connection-churn 诊断矩阵；在 ASan 下重跑 `FULLA_TEST_GRACEFUL_TEARDOWN=1` 诊断，并顺带核查优雅停机窗口内 `EventLoop` 退出顺序对后续协程 `switchThreadCoro` 的影响 | 两个 issue 各得到"可关 / 仍开"的证据并回填；停机序有记录 | 
| DR-1.7 | 测试分片评估 | 利用 `-r <tests...>`，评估把 957 用例的 `OAuth2Tests` 条目拆成 N 片并行；前提是审计用例间无顺序依赖。1.9.14 的多用例形式要在 CI 上实测——现有 `Contract.*` 条目都是单用例形式。CR-3.5 的"关"状态条目会复用同一机制 | 墙钟收益 > 20% 且无隔离性缺陷才采纳 | 
| DR-1.8 | 版本锚点同步 | 12 个活文件里的 1.9.13（`conanfile.py`、`conan.lock`、`deploy/docker/Dockerfile` 注释、`scripts/backend/env_setup.bat`、`rebuild-debug-image.sh` / `cleanup-docker.sh` 的镜像 tag、connection-churn 的 README 与 `run_matrix.py`、`ConfigManager.cc` 与三处测试注释）；CHANGELOG 与基准结果文件是历史记录，不动。顺带把 `fulla-backend-debug:v1.9.13` 这种用 Drogon 版本当镜像 tag 的写法改掉 | `git grep 1.9.13` 只剩历史记录 | 

**出口**：三平台 CI 全绿；五场景两臂背靠背 ≥ 90%；全量 E2E 通过；与 DR-0.2 冻结锚点并排记录。

## 5. Stage 2 — C++20 升级与协程开关

两件事分开做：先把语言标准无条件升上去（CR-2.2），再落独立的协程开关（CR-2.3）。开关是运行期配置项，不是编译选项（§10 D2 已裁定）。

| ID | 工作包 | 内容与切入点 | 验收 | 
| ----- | ----- | ----- | ----- | 
| CR-2.1 | 工具链实测定版 | 一次性 workflow（复用 `_build-test` 的安装步骤），在 CI 三平台（ubuntu-24.04 GCC、windows-2022 MSVC、macos-15 Apple Clang）以 `cppstd=20` 编三样东西，定出最低编译器版本：① 最小样例（`Task` + `CoroMapper` + `when_all` + 协程控制器）；② **一个生成的模型 `.cc`**，把 `orm_compat.h` 的问题在样例阶段暴露；③ **框架中立 `Task<T>` 最小契约与互操作测试**：明确禁用引用特化 `Task<T&>`（仅支持值与 `void`）、明确 `!done()` 已启动未完成即析构时的行为（断言失败或安全 `destroy()` 二选一写死）、不在 `libs/common` 自研并发组合器（`when_all` 留在 Adapter 层），并验证双向 `co_await`、异常双向传播、未 `co_await` 析构无副作用；④ **边界压力测试**：在 Debug + ASan 下验证**连续 10,000 次同步命中循环 `co_await`**（确认对称转移无爆栈），以及 `when_all` 中"一快抛异常 + 一慢正常返回"不提前恢复、无 UAF；⑤ **停机切线程测试**：验证 `app().quit()` 窗口内 `switchThreadCoro` 切向已停止 EventLoop 不会永久挂起；⑥ GCC 的 ASan / TSan 对协程帧切换的实测。经验上 GCC ≥ 10、MSVC ≥ 19.28 起协程 ABI 稳定——以实测为准 | 三平台全部验证项通过；中立 Task 契约与 10,000 次同步命中栈深度有测试背书；最低工具链写进 CONTRIBUTING / README | 
| CR-2.2 | C++20 落地（无条件） | 根 `CMAKE_CXX_STANDARD` 17 → 20；16 处 per-target `CXX_STANDARD 17` 改成读根设置；`examples/third-party-host` 跟根设置；`examples/full-stack-host` 是独立工程，直接写死 `CXX_STANDARD 20`（不改的话 SDK 消费冒烟会停在 C++17，到 W4 公共头带上 `<coroutine>` 时才爆）；presets 文案、6 个 CI workflow（含缓存键里的 `cpp17` 字面量）、脚本、`tools/feature-matrix/run.py:74`、`feature-matrix.yml` 的缓存键改 `cppstd=20`；两处独立构建（`test_routes.py`、connection-churn 探针）是否跟随一并定。**改写 `cmake/orm_compat.h`**：删掉 C++20 分支（它重定义了 STL 仍保留的 `codecvt_utf8_utf16`，是必然的编译错误，§1.5），只保留强制包含 `<codecvt>`；弃用告警沿用已有的抑制（MSVC 的 `_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING`，GCC / Clang 在 `libs/storage-postgres/CMakeLists.txt` 里的 `-Wno-deprecated-declarations`），libc++（macos-15）是否告警以实测为准；CI 缓存键随之更新。**新增依赖图 ABI 一致性硬检查**：在 `conan install` 后自动校验完整依赖图，确认不存在任何残留 `compiler.cppstd=17` 的预编译 C++ 依赖包（防 `#ifdef __cpp_impl_coroutine` 导致的 ODR 违背） | 标准只剩一处真值来源（full-stack-host 除外，注释写明原因）；依赖图零 `cppstd=17` 残留；SDK 消费冒烟（`SdkSmoke.FullStack`、sdk-package）在 C++20 下通过；三平台在 C++20 下编译耗时增量有记录 | 
| CR-2.3 | 协程开关落地 | 运行期开关：配置项诚实命名为 `coroutines.migrated_routes_enabled`（默认 true，明示仅控制迁移名单内的存量路由；新处理器仅支持镜像回滚或 `git revert`）+ 环境变量 `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED` 覆盖，启动时读一次。**落地细节顺着项目现有机制**：(a) 键锚定进 5 份发布配置、部署模板与测试配置；(b) `ConfigTypes.h` 用 `isNumeric=true` 的 1/0，读取侧禁止对字符串用 `asBool()`；(c) 规则名进 `EnvConfigTest` 断言；(d) 启动日志打印生效值。读取放在 bootstrap（server 的 main 注册控制器之前），`libs/drogon` 只暴露 setter。**统一入口契约（消除三套异常语义）**：迁移名单内与新写协程处理器**统一经极薄的通用入口函数（`trampoline`）挂载到回调路由签名**，不再混用原生 `HttpBinder` 协程签名，日落后只去掉开关分支、永久保留该薄入口。`trampoline` 的接口与职责：① **强制采用成员函数指针 + 可变参数按值转发签名**（如 `dispatchCoro(req, std::move(cb), &Ctrl::handleCoro, this, pathParam1, ...)`），禁止传入捕获外部局部变量的 lambda，从编译期杜绝 `[&]` 引用捕获悬空，并显式按值拷贝路径参数进协程帧（因回调签名不再由 `HttpBinder` 兜底参数存活）；② 用 `OnceResponse` 保证**恰好回一次**；③ `try` 只包 `co_await`，`std::exception` 委托 `app().getExceptionHandler()`，非 `std::exception` 及未注册异常处理器（测试二进制 / embedder）走统一 500 兜底（同时在文档中明确框架级 400/404/405/413 走 `getCustomErrorHandler()`，与本链路正交）。处理器一律返回 `Task<HttpResponsePtr>`，不用 `Task<>` + callback。`libs/drogon` 的 GLOB 排除按精确文件名，同步认 `*.coro.cc`。不设 CMake 开关，CI 不加编译腿 | 开关开、关两种状态都能启动，且有测试证明 `=0` 真的关了；trampoline 有单测（恰好一次响应；三类异常兜底；**ASan 下路径参数跨挂起存活单测**）；5 份配置都带键 | 
| CR-2.4 | ADR 与规则改写 | 新 **ADR-0017**（当前最大编号 0016）取代 ADR-0012：一部分写语言标准升到 C++20，一部分写协程在开关下启用、终态全量迁移；给 `docs/adr/ADR-0006.md`（第 15 行明文排除协程）加"已被 ADR-0017 修订"的说明；按 D8 推荐项，同步修订 `docs/contribute/versioning-and-release.md` 及其简体中文镜像（`website/i18n/zh-CN/docusaurus-plugin-content-docs/current/contribute/versioning-and-release.md`），正式新增"临时迁移开关（Transition / Migration Flag）"生命周期条款（引入时登记日落计划、经 1 个 MINOR 弃用告警后允许在 MINOR 移除），并保持 C++ 最低标准提升为 MAJOR（经预发布通道发 v2.0.0）。改 `db-operations.md`、`async-cpp-gotchas.md`、`TECH_SPECS.md`、三份 `AGENTS.md`。**arch-guard 今天没有任何协程规则**（现有 R1 只匹配 `#include <drogon/` 字面量、R2 跨域、R3 `drogon::orm`、R4 Mapper 上限、R5 `getenv`），所以这里是新增：R6 Domain 层不出现 Drogon 协程类型与 `namespace drogon` 声明（R1 的 include 字面量挡不住前置声明）；R7 出现 `co_await` 的 Domain 文件必须 include 中立协程头。另加三个守卫，各自带 `--selftest`、接进 `ci.yml` 的 static-checks：① `#2640` 与延后等待形状守卫（拦 `const auto &r = co_await …`、`for (auto &v : co_await …)`、对 `co_await` 结果直接取成员，以及在 `co_await` 前把含局部引用参数的 `Task` 存进变量导致悬空——规则要求**调用即 `co_await`**）；② "持锁作用域内有 `co_await`"守卫：**明确实现边界**——优先用 `clang-tidy`/libclang AST 规则识别 RAII 锁作用域内的 `co_await`，若暂用正则扫描则仅覆盖 `lock_guard`/`unique_lock`/`shared_lock` 块并明示手动 `lock()`/跨函数持锁由 TSan 腿兜底；③ 迁移名单守卫（对账 trampoline 调用点与名单、每条名单至少点名一个真实存在的 `DROGON_TEST` 用例、回调孪生行数只降不升、名单清空后不得再有开关引用）。`double_move_guard` 只认 `[cb = std::move(cb)]` 的捕获形状，协程形态不在它的射程内，不要指望它。对 ADR-0012 三条理由的逐条回应见下表 | ADR 合入 `docs/adr/`；规则、索引、守卫三者一致；新守卫自测绿 | 
| CR-2.5 | #2640 验证与防悬垂守卫 | 按 D6：验证 Stage 1（`DR-1.1` / `H-2`）已通过本地补丁配方回移的 `50746249`（`CallbackAwaiter` 按值返回）在 C++20 协程下生效；同时上线双保险编码规则与静态守卫，拦截三种悬垂形状（`const auto &r = co_await …`、`for (auto &v : co_await …)`、对 `co_await` 结果直接取成员）、`[[nodiscard]]` + `bugprone-unused-return-value` 静默丢弃惰性 Task，以及 `auto t = f(localStr);` 延后等待导致的局部引用悬空（规则要求**调用即 `co_await`**） | `#2640` 补丁在 C++20 + ASan 下验证通过；守卫有自测用例且四类悬垂/丢弃形状全被拦 | 
| CR-2.6 | 文档与契约同步 | README 双语（标题、徽章、表格里的 "C++17"）、CONTRIBUTING、`docs/intro.md`、`TECH_SPECS.md`、`sdk-integration-guide.md` 双语（v2.0.0 MAJOR 工具链要求、`cppstd=20`、协程开关语义，并写明"自 v2.0.0 起工具链升至 C++20，W4 起 SDK 公共头引入 `<coroutine>`"）、`docs/sdk/sdk-runtime-contract.md`（工具链）、`docs/operate/configuration-guide.md`（`coroutines.migrated_routes_enabled` 的临时迁移开关属性、"关 = 仅名单内走回调"的范围与新路由镜像回滚说明）。改了 `docs/` 就再生 llms 产物；CHANGELOG 按 v2.0.0 MAJOR 记"最低工具链提升" | llms 新鲜度门绿；api-diff 无非预期变化 | 

**ADR-0012 三条理由的现状**

| ADR-0012 的理由 | 2026-12 现状 | 处置 | 
| ----- | ----- | ----- | 
| MSVC / gcc 协程 ABI 不稳定 | CI 现役工具链都已在协程 ABI 稳定期之后；具体下限由 CR-2.1 实测 | 理由不再成立，以实测背书 | 
| 协程帧导致栈回溯 / 崩溃报告失效 | **仍然成立**，没有解决 | 靠纪律缓解：处理器入口统一做异常翻译、请求 ID 贯穿日志、禁止不带错误处理的 fire-and-forget、sanitizer 腿全开；CR-3.6 用实测数据评估实际影响。迁移期内开关关掉后，名单内的流程回到原回调实现，排查协程特有问题时可用（名单外的新代码不受开关控制） | 
| `CoroMapper` 与 Mapper + Criteria 纪律（含 JOIN 禁令）不兼容 | `CoroMapper<T>` 继承 `Mapper<T>`，用的是同一套 `Criteria` | 理由不成立；JOIN 构建器与 `Mapper` 的一样靠规则禁止（D3） | 

**出口**：三平台 + sanitizer 腿在 C++20 下全绿（此时全仓库仍无第一方协程代码，测的是"纯换标准"的影响）；开关开、关两种状态 E2E 都绿（按 CR-3.5 的双态机制跑）；五场景两臂背靠背 ≥ 90%；ADR 与规则生效。

## 6. Stage 3 — 协程试点与全量迁移

D2 已裁定：运行期开关，默认开；存量编排按清单分批迁移，迁移期内每个条目保留两份编排（原回调 + 协程），开关选择走哪份，业务步骤两边共享；新写的处理器直接写协程；终态是全部迁到协程，名单清空后开关移除。

两份编排能共享的只有"值或错误"形态的步骤：共享步骤的回调交出结果（Domain 层是中立 Task），不收 `req`、不自己构造响应；HTTP 响应只在入口处生成一次。现状里不少已经"抽出来"的步骤其实是"发响应即终止"——`GitHubController::exchangeCodeForToken` 返回 void、失败时自己回响应——协程版没法复用。所以每个条目在冻结回调版之前，先交一个行为不变的值化重构 PR。

| ID | 工作包 | 内容与切入点 | 验收 | 
| ----- | ----- | ----- | ----- | 
| CR-3.1 | 试点 | **试点 0（只验证机制）**：`GitHubController::login`。它是异步评估文档的示范文件，但只适合验证 trampoline、`await_cb` 和双态测试的打法：正常装配下走 `GitHubAuthService::login` → `issueTokensForUser`，两三跳；7 层深嵌套全在 `gitHubAuthService_ == nullptr` 时的兜底路径里（主机写死 github.com，没有测试覆盖；内存模式下回调同步完成，根本不挂起）——不满足 DR-0.3 的准入条件。兜底路径的去留见 D10。**试点 1（验证收益）**：从 W1 名单里另选一个第一方代码有 ≥ 3 个 DB / HTTP 跳、有测试覆盖、在 Postgres 模式下真实挂起的条目，在 DR-0.3 里定。原回调实现不动，只把入口换成开关分派；协程版放 `*.coro.cc`，行为不变，只换编排 | 现有社交登录单测与 E2E 在开关开、关两种状态下不改即过（按 CR-3.5 的双态机制）；试点 0 与试点 1 的路径延迟两臂背靠背无回退；试点 1 的深嵌套行数只统计 `*.coro.cc` | 
| `CR-3.2` | 协程适配层 | 在 `libs/drogon` 适配器里提供把现有回调端口包成 awaitable 的薄封装（`co_await await_cb(…)` 形式的通用 helper + 仓储接口头非虚 inline `*Coro()`）——回调为核、协程为壳。三条约束：(a) awaiter 必须采用**三态原子状态机 + `bool await_suspend` 返回值**实现"只恢复一次且防同步重入"：底层回调（如缓存命中或 `storage-memory`）若在 `await_suspend` 返回前同步完成，则直接返回 `false` 跳过挂起，绝不在 `await_suspend` 内重入 `handle.resume()`；定时器与业务回调竞速时迟到者被原子吞掉；(b) **Redis 一律包现有的 bounded 回调端口，不裸 `co_await execCommandCoro`**：断连期间 `RedisClient` 只缓冲命令、错误回调不触发（`async-cpp-gotchas.md`），裸 awaiter 永不恢复；`RedisSessionStateBridge` 挂在请求 AOP 上，Redis 重启窗口就等于全站请求挂死；(c) **继续禁用 `CoroMapper<T>`（2026-12-21 D3 源码实证裁定）**：保持 `storage-postgres` 内 `Mapper<T>` 回调为核，通过统一 `await_cb` 薄壳暴露协程（规避 `CoroMapper.h:41` 无重入保护、`CoroMapper.h:85` 裸 `this` 悬垂、`coroutine.h:440` `const T &` 悬垂与 `UnexpectedRows` 异常语义错配，且与架构重构方案"Repository 独占 ORM"100% 同向）。Domain 端口签名不动 | 桥接器有"回调版与协程版结果等价"的契约测试（只对桥接器写，不逐方法写）；超时后迟到的回调被吞且有测试 | 
| CR-3.3 | 热路径准入实验 | 前置：FT-4.1 的 go/no-go（恢复线程归属）。在 S2 / S3 / S5 / S6 的 DB 密集路径上做协程 A/B：量协程帧分配的开销与 `when_all` 并行收益（如 `UserAdminService::listUsers` 的三段串行查询）。**连接池是 `when_all` 收益的上界**：扇出的每条查询各占一个连接，prod 配置池只有 4（bench 64），高并发下并行查询只是在排队。加两组池压力压测：① "并发 × 扇出 > `number_of_connections`"（尤其在 prod 池=4 下）确认无池自锁与排队放大；② **`when_all` 中一快抛异常 + 一慢正常返回**的连接池占用压测（因 `when_all` 不取消兄弟任务，须量化失败分支下最慢兄弟对 prod 池的占压并定出高并发回退阈值）。不达标的路径先优化协程版，直到过线 | 得出逐路径的结论与优化项；两组池压力用例无挂死；`when_all` 的收益与回退阈值按池大小分档给出；W2 的准入依据 | 
| CR-3.4 | **W1 — 非热路径业务流** | Adapter / Controller 层不在五场景基准上的多步编排：社交登录 → webhook 投递链 → 上游 OIDC 联邦 → backchannel logout → admin 列表 / CRUD → 用户自助服务 → 组织、成员、应用、邀请、导入 → MFA / WebAuthn 注册类。顺带把 `ClientManagementService.cc:1485` 在请求路径上阻塞等池连接的 `db->newTransaction()` 换成异步版本；**并结合 `CR-3.3` 统一评估将 `PasswordResetController.coro.cc` / `PasswordResetService` 及登录/改密路径上的 PBKDF2（310K 迭代）CPU 密集计算从 DB/HTTP IO 线程卸载到统一工作线程池（Stage 3 Phase A 对抗性评审遗留 #9）** | 每次迁移一个 PR，带前后深嵌套行数、胶水重复行数；关的状态下功能与 v1.9.0 一致 | 
| CR-3.5 | 测试体系适配 | **双态测试要有执行机制**：开关是进程级、启动时读一次，而测试二进制单进程、单次 `app()` 生命周期，同一进程里的 `DROGON_TEST` 用例覆盖不了两种状态。落地为：(a) 进程外——新增 ctest 条目，设 `ENVIRONMENT FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=0`，用 `-r` 只跑名单内的用例（名单在 DR-0.3 里已要求每条带用例名；端点脚本包装器继承环境变量，零改动），且**测试进程启动时强制硬断言运行期开关读取结果必须为 `false`**（杜绝夹具精简配置或内存 `ConfigManager` 缺键导致 `FULLA_*` 覆盖静默跳过而假绿）；(b) 进程内可选——测试专用的原子覆盖，让名单内用例各跑两遍，生产语义不变。CI：PR 级只跑本次迁移涉及的端点与用例；全量双态只在 linux-release 腿、阶段出口与发版前跑；sanitizer / gcov 腿不跑双态。`DROGON_TEST` 里的协程用法约定：`sync_wait` / `async_run` 不得在 IO 循环线程上等待；用例必须等协程完成再返回（`test_main.cc` 收尾用 `std::_Exit`，没跑完的协程会被直接杀掉，挂死被掩盖）。覆盖率：gcov 对协程外提代码的行归因会失真，而覆盖率 ratchet 是硬门——试点 TU 上先验证；**若 gcov 失真显著，优先评估在协程 TU 或覆盖率腿上切用 `llvm-cov`（Clang 协程行映射更稳定）**，而非直接放宽 ratchet 门槛。contract 测试覆盖双形态；asan / tsan 腿对协程代码保持有效 | 双态 ctest 条目在 CI 里可见；testing-guide 补一节；gcov 归因结论有记录；sanitizer 腿绿 | 
| CR-3.6 | 试点后成本复盘（校准闸门） | 试点与适配层完成后、W1 大面积铺开之前复盘一次。指标**在复盘之前登记**：双份编排的实际负担（胶水重复占比、漏改次数、值化重构的实际工时）、编译耗时增量、协程相关缺陷数（按悬垂引用 / 生命周期 / 线程归属 / 重复响应分类）、ASan 下协程栈的可用性、两臂性能过线率。终态（全量迁移）已裁定，这个闸门不改它；它决定的是后续波次的节奏与顺序及日落微调（处理器入口已在 CR-2.3 统一固化为极薄 `trampoline`，不再反复切换签名）。**默认日落条件先锚定为**：协程版在生产稳定运行 **≥ 2 个 MINOR 版本且满 30 天**（取较晚者）、期间无协程特有缺陷 → 删除原回调版 → 条目出名单（复盘时可收紧但不得悬空） | 指标与判读阈值在复盘前写进本节；有书面结论；据此校准 W1–W4 的波次与工时 | 
| CR-3.7 | **W2 — 热路径协议端点** | token / refresh / introspect / userinfo / PAR / token exchange / authorize 上仍在用回调的多步编排。jwks 与 discovery 是同步处理器（S1 测的是纯框架上限，不碰 DB / Redis），不入名单。只在 CR-3.3 给出达标结论后迁移；切换后五场景基准入 `benchmarks/` | 每条路径两臂背靠背 ≥ 95% 且 P99 不劣化；发版门槛仍是硬约束 1 的 90% | 
| CR-3.8 | **W3 — 大文件与长尾** | `SessionController`、`TokenEndpointController` 剩余部分、`AuthorizationEndpointController`、`MfaController`、`OAuth2Plugin` 内的回调编排，以及清单里其余条目；按子端点分片进行，**单 PR 非生成代码 diff ≤ 500 行**，值化重构强制独立为前置 PR | 清单里 Adapter / Controller / 装配层全部条目清零 | 
| CR-3.9 | **W4 — Domain 层多步编排** | `TokenService`、`AuthorizationService`、`TokenExchangeService`、`SocialLinkService`、`ScimService`、`OidcUpstreamAuthService`、`WebhookDeliveryService` 等的嵌套回调。前提：`libs/common` 里的框架中立 Task（只依赖 `<coroutine>`，CR-2.1 已交付并测过互操作）。**`*Coro()` 薄壳一律做成接口头里的非虚 inline 函数**（或自由函数适配器），只调对应的回调方法，禁止 Adapter 覆盖——按字面加成虚函数的话，是上百个端口方法、几十个实现类（含 SDK 里的 fake）都要跟着改，而且 api-diff 会把 `virtual … *Coro() = 0;` 判为 ADDITIVE 放行，拦不住。Domain 层只产出惰性 Task，启动权在 Adapter / 装配层。`libs/storage-memory` 不属于 Domain（§1.5），随存储层走 | 清单全部清零；api-diff 只有新增，且新增声明里没有虚函数；`examples/third-party-host` 仍不依赖 Drogon；**迁移涉及热路径的 Domain 服务（`TokenService`、`AuthorizationService` 等）必须重跑五场景两臂背靠背基准，维持 ≥ 95% 且 P99 不劣化**（防跨 TU 双层协程帧叠加击穿 W2 性能门） | 
| CR-3.10 | 日落与收尾 | 名单清空后：删除回调孪生实现与开关分支，`*.coro.cc` 去掉后缀；入口函数去掉开关后**永久保留为唯一的极薄协程入口**（零二次签名变更、全站统一异常契约）；`db-operations.md` 改为协程单源（接口优先级表、Mapper 构造 try-catch 那一节、双路径纪律一并收口）；`coroutines.migrated_routes_enabled` 按 D8 临时迁移开关条款下线——先留 1 个 `v2.x` MINOR 版本的"键已失效"启动告警，下一 MINOR 版本移除并写进 CHANGELOG。删回调孪生会动公共头的骨架行，api-diff 按 BREAKING 拦，集中在这里一次 `--force` 并写明理由（**含 Stage 3 Phase A D10 对抗性评审遗留 #12：清理 `GitHubController.h` 中 5 个已无实现的 `private:` 兜底声明 `exchangeCodeForToken` / `fetchGitHubUser` / `findOrCreateUser` / `createNewUser` / `sendErrorResponse`**） | `co_await` 成为唯一的异步编排写法；名单守卫确认没有残留的开关引用；规则与代码一致；CHANGELOG 有对应条目 | 

**协程规范要点**（CR-2.4 落进规则，这里先列结论）：

* 禁止在 IO 循环线程上 `sync_wait`。

* `co_await` 两侧不持有跨挂起的引用：Drogon awaiter 的结果按值接收（#2640），不在协程参数里传 `const T &` 后再挂起。

* **`co_await` DB / Redis 之后，代码在 DB / Redis 循环线程上继续**（本项目全部是非 fast 模式）。同一协程里之后不得调用同步版 `Mapper`、`execSqlSync`、`sync_wait`（死锁，drogon#2331）；需要回到请求的 IO 循环时 `co_await switchThreadCoro(loop)`。fast 模式会让回调回到 IO 循环，另见 FT-4.1。

* **恢复线程还随命中情况变**：`UserReadCache` 这类端口命中时在调用线程上同步回调，未命中时在 Redis / DB 循环线程回调。所以规则是"协程里第一次 `co_await` 之后，任何分支都不再调同步版 API"，而不是"某条路径上别调"——测试要同时覆盖命中与未命中。

* `async_run` 启动的协程必须自带 try/catch：`AsyncTask` 的 `unhandled_exception` 是 `std::terminate()`。

* 对象跨挂起的存活：优先把依赖的 `shared_ptr` 拷进协程体；只有 `enable_shared_from_this` 且进程级持有的对象才用 `self = shared_from_this()`。CR-3.9 名单里的 `AuthorizationService`、`SocialLinkService` 不是 ESFT，现有纪律是"异步链不捕获 `this`、依赖显式拷贝"，硬套 `shared_from_this()` 会在 `.get()` 导出的点上出 `bad_weak_ptr`。控制器是进程级单例，`[this]` 约定不变。

* **不持锁跨挂起**：`std::mutex` 只保护同步段。现有"共享 mutex 串行化回调"的写法（`UserAdminService`、`MfaService`、`OidcUpstreamAuthService`、`OAuth2Plugin`）迁移时改成 `when_all` + 无锁合并。

* **事务存活期间只向同一个事务发查询**，不在事务内向连接池 `co_await` / `when_all` 扇出——池会被正在互相等待的请求占满。拿不到连接的查询在 `timeout=-1` 时永不报错（默认 / dev / bench 配置），`statement_timeout` 看不到排队。

* 处理器只用 `Task<HttpResponsePtr>` 返回响应；`Task<>` + callback 只允许出现在入口函数和框架桥接处。

* 惰性 Task 与调用即等待：返回 Task 的函数调用必须**立即 `co_await`**（不仅防 `[[nodiscard]]` 静默丢弃，也防 `auto t = f(localStr);` 延后等待导致局部参数悬空）。

* 优雅停机切线程保护：`app().quit()` 触发后，DB / Redis 回调内若 `co_await switchThreadCoro(loop)` 切向已停止的 IO 循环可能导致永久挂起；入口/桥接层须按 `CR-2.1` 实测结论做好停机守卫。

* 挂起之后读写 Session / 请求属性：先按值快照，写回前切回请求的 IO 循环。现有代码里"回 IO 线程再碰请求"的显式跳转，协程版要补上同样的跳转。

* `CoroMapper` 构造与 `Mapper` 一样可能抛异常。协程处理器的入口函数把异常统一接住，所以处理器内的 `Mapper` 构造不再需要逐个 try-catch；**但那条规则不是整体作废**——后台任务、fire-and-forget（`AuditLogger`、`BackchannelLogoutNotifier`、`OAuth2CleanupService`）、插件回调和 `async_run` 启动的协程，仍然要求每个 `Mapper` 构造独立 try-catch，catch 必须经回调上报失败。

* 迁移期纪律：名单内的原回调实现只接受缺陷修复，协程版与它调用同一批服务方法；开关只启动时读取，不存在运行中切换的竞态。改业务步骤必须同时改两份编排，漏改靠名单守卫的"回调孪生行数只降不升"和迁移前的双态快照对比测试兜底。

* 非目标：Drogon 的协程没有取消，本项目也没有断连取消逻辑，迁移不是"顺手加取消"的时机。

## 7. Stage 4 — 特性采纳

| ID | 工作包 | 内容 | 验收 / 触发条件 | 
| ----- | ----- | ----- | ----- | 
| FT-4.1 | FastDbClient 评估 | **时点提前：go/no-go 在 CR-3.3 之前**（§2 排期原则 5）。Drogon 的 fast 模式 DB / Redis client（每个 IO 循环各持连接，回调回到 IO 循环）。本项目未启用。先核算连接数（IO 循环数 × 每循环连接数），再在 S2 / S3 上 A/B。它同时是 drogon#2331 的上游建议：协程在 IO 循环上恢复，线程归属的坑随之消失，对 W2 的热路径迁移也可能是前置 | 收益 ≥ 5% 或线程归属收益明确，且连接数在容量公式内才采纳；联动 `hasFastDbClient()` | 
| FT-4.2 | 跨副本 L1 失效广播 | 多副本下**进程内 L1 缓存**（Client / ClaimMappings 等装饰器）的跨副本失效。两个现成通道：PostgreSQL `LISTEN` / `NOTIFY`（`PgListener`）或 Redis pub/sub。注：`v1.9.0` 的 `36a37cbb` 已通过 `TokenCacheInvalidation.h` 落地批量撤销令牌的 Redis 共享缓存失效，`64a1f61d` 已加固插件缓存；本项范围收缩至进程内 L1 缓存，同时后续需将 `TokenCacheInvalidation.h` 的裸 `execCommandAsync` 对齐 `CR-3.2` 的有界超时纪律 | 评估进程内 L1 缓存在双副本无粘性环境下的失效延迟需求，必要时在 v1.10.0 / v2.0.0 窗口落地 | 
| FT-4.3 | `HttpCoroMiddleware` 评估 | 租户上下文、耗时统计这类横切逻辑是否适合从 advice / filter 收敛到协程 middleware。前置：drogon#2173（协程控制器 + middleware 改响应头）在 1.9.14 上的复现结论 | 有两个以上受益的横切关注点、且 #2173 不影响本项目才动 | 
| FT-4.4 | master 特性跟踪 | HttpClient HTTP 代理（#2678）、quit advice（#2694）、zstd（#2687） | 进下一个 tag 后按台账处置 | 

## 8. 特性处置清单

"其它优秀特性"的完整处置。来源分三类：1.9.14 新增、Drogon 既有、仅 master。

| 特性 | 来源 | 本项目现状 | 处置 | 归属 | 
| ----- | ----- | ----- | ----- | ----- | 
| C++20 语言标准 | — | C++17，18 个跟踪文件写死 | **采纳**（无条件升级，不是开关） | CR-2.2 | 
| C++20 协程面（控制器 / 过滤器 / middleware / ORM / Redis / HttpClient） | 既有 + 1.9.14 修复 | 零使用；被 ADR-0012 与规则禁用 | **采纳，终态全量迁移**（迁移期有运行期开关） | CR-2.3 / Stage 3 | 
| `reconnect_interval`、`hasDbClient()`、`HttpClient::addHeader()` / `outstandingRequests()` | 1.9.14 新增 | 未用 | **采纳**（低成本） | DR-1.5 | 
| 测试运行器批量选测、`drogon_test` 编译提速 | 1.9.14 新增 | 957 用例挂在一个 ctest 条目上 | **采纳** / 自动受益 | DR-1.7 | 
| Pg 预编译语句缓存上界、DST 转换修复、Redis `POLLERR` 空转、HttpClient 超时回调与域名重解析 | 1.9.14 修复 | 直接相关 | **自动受益**，回归验证 | DR-1.2 / 1.6 | 
| FastDbClient / fast Redis | 既有 | 未启用 | **评估**（优先级因 drogon#2331 上调） | FT-4.1 | 
| `PgListener` / Redis pub/sub 做跨副本失效 | 既有 | 有 2 处 Redis 订阅相关引用，未用于失效 | **评估**，先复核 P3-5 | FT-4.2 | 
| `HttpCoroMiddleware` | 既有 | 3 个 filter 定义（2 个已注册）+ 19 处 advice | **搁置**，Stage 3 后评估 | FT-4.3 | 
| `RealIpResolver`（1.9.14 支持 IPv6） | 既有 | 未用，自处理 XFF | **搁置**：出现 IPv6 + 可信代理部署需求时再评估 | — | 
| `PromExporter` | 既有 | 已通过 `DrogonMetrics` 在用 | **已在用**；与 P3-7 对齐剩余的 `[METRIC]` 文本行 | IAM P3-7 | 
| 自动批处理（`with_postgres_batch` / `auto_batch`） | 既有 | **已在用**：`db_clients[].auto_batch: true`（默认 / 生产 / 基准配置；`ConfigLoader.cc:572` 读取。修订 5 之前写成"未用"，有误） | **不扩大采纳面**：上游文档明说对通用场景不安全（无关查询的副作用可能被静默回滚）；程序化入口 `enableAutoBatch()` 在头文件里是注释掉的；1.9.14 的 `with_postgres_batch` 是另一条实现，保持默认 | DR-1.4 | 
| 协程 WebSocket 控制器 / 客户端 | 1.9.14 新增 | WebSocket 用量为 0 | **不采纳** | — | 
| `SqlType` / `ColumnMeta` 列元数据 | 1.9.14 新增 | 主要面向 MySQL | **不采纳** | — | 
| `drogon_ctl` 自定义命名空间 / 扩展名、`DROGON_USE_BOOST_UUID`、静态 jsoncpp | 1.9.14 新增 | 无需求 | **不采纳** | — | 
| HTTP/2 | v1.10.0-beta | 仅客户端 beta；本项目是服务端 | **不采纳**，跟踪 | H-1 | 
| `Hodor` 限流、`AccessLogger` | 既有 | 已有自研实现（P2-4 Redis 限流、审计 / 请求日志） | **不替换** | — | 
| 懒建 Session | 未发版 | 吞吐税约 -54%，现靠 `session_timeout` 缓解 | **跟踪 + 推动上游** | H-3 | 
| §1.4 的安全加固与 HttpClient / PG / quit 修复 | 仅 master | 相关度高 | **进台账，按 D1 裁定回移** | H-2 | 

## 9. 横切工作（H）

| ID | 事项 | 性质 | 说明 | 
| ----- | ----- | ----- | ----- | 
| H-1 | 上游跟进节奏 | 例行 | 上游每发一个 tag，两周内做完 triage：读 release notes → 更新差距台账 → 相关修复多就直接升级。#682（2.0）有实质进展时评估对本路线图的影响 | 
| H-2 | 安全回移策略 | 决策 + 机制 | 原则是发布构建只跟 tag（硬约束 4），master 修复经台账裁定后通过本地补丁配方（`tools/conan/` 下放 drogon 配方副本 + patch，`conan export` 后在 `conanfile.py` 引用）选择性回移。**当前即刻生效的安全例外**：§1.4 中 4 项高危安全加固（`#2630` CVE-2023-26137/26138、`#2645` CR/LF、`#2646` Content-Length、`#2665` HTTP framing）已满足例外条件，**不等下个 tag，随 Stage 1（v1.10.0）与 `#2640` 一并回移**（若 Stage 1 启动前上游发了 `v1.9.15` 则直接升级 tag 并移除对应 patch）；Stage 0 先在 `v1.9.14` 上对这 5 个 patch 逐一执行 `git apply`、核验 `#2665` 与 `#2659` 解析器 hunk 的依赖关系，并跑通 Drogon 自带单测与全入口 `conan export` 演练 | 
| H-3 | 上游贡献 | 待办 | `upstream-drogon-session-issue.md` 的 issue 草稿因 PAT 权限没发出去；#303 还缺独立复现器；协程落地后若发现缺陷一并反馈。顺带的发现：`scripts/backend/test-social-login-state.py:80` 设置的是不存在的 `FULLA_CORS_ORIGINS`（规则名是 `FULLA_CORS_ALLOW_ORIGINS`），与本赛道无关，另开 issue | 
| H-4 | 与 IAM 路线图联动 | 协调 | `v1.8.0` 与 `v1.9.0` 均已发版：Token 撤销的 Redis 失效（`36a37cbb`）与可观测性/有界生产指标（`2a4b1e33`）已随 `v1.9.0` 交付，`FT-4.2` 仅保留进程内 L1 缓存评估项，其余未覆盖项进入 `v1.10.0` / `v2.0.0` 窗口 | 
| H-5 | 可观测与回滚 | 配套 | 请求能看出走的是回调版还是协程版（请求级标签），启动日志列出名单内仍走回调版的条目；多副本部署的回滚步骤（改配置、滚动重启、确认）写进 runbook。没有这些，开关"关"在生产里是否真的生效无从确认 | 

## 10. 决策点

**已裁定（2026-12-17，用户）**

* 语言标准默认升到 C++20，不是开关，与协程开关无关。

* 本路线图在 IAM v1.8.0 / v1.9.0 发版后启动（版本火车按 D8 推荐项拆分为 Stage 1 锚 v1.10.0、Stage 2/3 经预发布通道锚 v2.0.0）。

* 协程开关"关"的时候，服务器就是原来的异步回调方式。

* D2 的机制：运行期开关 + 迁移名单 + 新代码协程单源 + 日落；终态是全部迁到协程。

* D7：Domain 层的多步编排纳入迁移，排在最后一波。

**D2 的落地含义**（已定）

* 开关是运行期配置项，启动时读一次；同一个二进制装着两种实现，回退 = 改配置重启。

* 存量编排按清单分批迁移；迁移期内每个条目保留两份编排，业务步骤共享，只重复编排胶水。

* 新写的处理器直接写协程，不写回调版。

* "关"的范围：名单内的存量条目回到原回调实现；开关落地后新写的处理器只有协程版，不受开关控制。新处理器协程单源一落地，"关 = 全回调"就不再严格成立。

* 开关是迁移期的安全网，不是永久能力：名单清空后开关与分派逻辑一起被移除（CR-3.10）。

**全部已裁定（2026-12-21，用户 `/grill-me` 拍板定案）**

| \# | 决策 | 最终裁定 | 落地要点 | 
| ----- | ----- | ----- | ----- | 
| D1 | 升级目标与 master 跟进策略 | **(a) 已批准** | 只跟 tag，master 修复进台账按需回移；§1.4 的 4 项高危安全加固（`#2630` / `#2645` / `#2646` / `#2665`）与 `#2640` 随 Stage 1（`v1.10.0`）通过本地补丁配方回移 | 
| D3 | `CoroMapper` 解禁范围 | **方案 A 已批准（2026-12-21 源码实证改写）** | **继续禁用 `CoroMapper<T>`**；`storage-postgres` 保持 `Mapper<T>` 回调为核，通过统一 `await_cb` 薄壳 + 仓储接口非虚 inline `*Coro()` 暴露协程（产出 `Result<T>` / 中立 `Task<T>`）。实证依据：`CoroMapper.h:41`（`void await_suspend` 无重入保护）、`CoroMapper.h:85`（裸 `this` 悬垂）、`coroutine.h:440`（`const T &` 悬垂）及 `UnexpectedRows` 异常语义与项目 `Result<T>` 契约不符；同时与 `fulla-architecture-refactoring-design-2026-12.md` "Repository 独占 ORM" 100% 同向 | 
| D4 | 热路径迁移的准入 | **已批准** | 终态全量迁移，热路径不例外；协程版两臂背靠背 A/B ≥ 95% 且 P99 不劣化才切换，不达标先优化协程版；发版硬门槛仍 ≥ 90% | 
| D5 | 版本出口范围（联动 D8） | **已批准（v1.10 顺延校准）** | **v1.10.0（MINOR）**：DR-1x 全套（1.9.14 + 安全回移 + 零行为变更 `AR-1`，仍 C++17）；**v2.0.0（MAJOR，须经 `v2.0.0-alpha.N` / `rc.N` 预发布通道）**：CR-2x + CR-3.1 / 3.2 / 3.3 + W1 首批；其余波次在 **v2.x** 滚动并按日落条款收尾 | 
| D6 | `#2640` 缓解方式 | **(c) 双保险已批准** | 本地补丁配方回移 `50746249` + 编码规则与静态守卫双做 | 
| D8 | 版本口径 | **(b) 已批准（v1.10 顺延校准）** | Stage 1 锚 **v1.10.0**（C++17，无 SDK 破坏），Stage 2/3 经预发布通道锚 **v2.0.0**（C++20 MAJOR）；中英文双语 `docs/contribute/versioning-and-release.md` 增补"临时迁移开关"生命周期条款；`release/1.10`（`v1.10.x`）在 `v2.0.0` 发布后保留 3 个月关键安全回移维护期 | 
| D9 | 框架级错误响应 | **Stage 1 采纳 (a) 已批准** | Stage 1（`v1.10.0`）维持 Drogon 默认页并补契约测试守护现状；`v2.0.0`（MAJOR）冻结前（`rc` 切分支前）再做统一错误信封 + CORS 的显式 go/no-go | 
| D10 | GitHub 登录兜底路径去留 | **(a) 已批准** | 删除 `GitHubController` 在 `gitHubAuthService_ == nullptr` 时的不可达 raw `HttpClient` 兜底路径（单独小 PR），试点 1 另选有真实 PG 挂起且已覆盖测试的条目 | 

**D7 的落地含义**（已定）

* `libs/common` 提供框架中立的 Task（只依赖 `<coroutine>`）：惰性、对称转移、异常重抛，与 `drogon::Task` 同构，两者可以互相 `co_await`（`drogon::Task` 的 promise 不限制 `await_transform`，`when_all` 的可变参数版接受任意 awaitable），不统一成一个类型。互操作契约测试在 CR-2.1 就做。

* Domain 端口与仓储方法保留回调签名，新增 `*Coro()` 薄壳。薄壳必须是接口头里的**非虚 inline**（或自由函数适配器），只调对应的回调方法——这样对 SDK 的实现者和消费者才是纯新增；加成虚函数的话，上百个方法、几十个实现类都要改，而 api-diff 拦不住。

* arch-guard 新增规则（今天没有协程规则）：Domain 层仍不得依赖 Drogon，且不出现 `drogon::Task` 与 Drogon 的协程类型、不声明 `namespace drogon`（CR-2.4 的 R6 / R7）。

* 排在最后一波（CR-3.9），在 Adapter 层的迁移验证过协程规范、线程归属和测试打法之后进行。

* 量级：Domain 层 43 个 `.cc`、约 1.67 万行（`libs/storage-memory` 的 8 个文件是适配器，不计入）；深嵌套集中在 `TokenService`（415）、`AuthorizationService`（127）、`SocialLinkService`（126）、`ScimService`（101）、`OidcUpstreamAuthService`（81）。

## 11. 风险登记

| \# | 风险 | 缓解 | 
| ----- | ----- | ----- | 
| R1 | 1.9.14 的 `CallbackAwaiter` 悬垂引用（#2640 未发版）在协程化后触发 | D6：规则 + 守卫为底线，补丁回移为上策 | 
| R2 | 协程让问题更难查：栈回溯断在协程帧上，trantor 的异常栈不完整 | ADR-0012 第二条理由仍成立，按 CR-2.4 的纪律缓解；CR-3.6 量化；迁移期内开关关掉后名单内的流程回到原回调实现 | 
| R3 | 生命周期错误换了一种形态：跨挂起的悬垂引用、临时量 awaiter、`this` 失效 | 规则 + clang-tidy；sanitizer 腿全开；迁移从小文件起步 | 
| R4 | 性能：协程帧分配落到 S2–S6 这些带 DB / Redis 的热路径；`when_all` 扇出挤占连接池（prod 池只有 4） | 硬约束 1 + D4；热路径在 W2、达标才切；逐路径两臂 A/B + 池压力用例（CR-3.3）。S1 discovery 是同步处理器，不入名单 | 
| R5 | 稳定版落后 master 44 个提交，其中含安全加固 | 台账 + H-2；不等 tag 的回移机制在 Stage 0 就定下来 | 
| R6 | 1.9.14 一次带来 59 个提交，行为变更漏核对；已知的一处是路径参数 400 绕过 Error Envelope 与 CORS（§1.2） | DR-1.4 逐端点结论；端点脚本与 oasdiff 门 | 
| R7 | 三平台 + sanitizer 对协程的支持差异成为盲区（同现有 WERROR 互为盲区的问题） | Stage 2 出口要求所有腿在 C++20 下全绿 | 
| R8 | SDK 构建契约变更（C++17 → C++20）影响下游及 Conan 依赖图 ABI 混用 | 严格挂 v2.0.0（MAJOR）发布；`sdk-integration-guide` 写清；CR-2.2 增加依赖图零 `cppstd=17` 残留硬检查 | 
| R9 | 开关关闭那条路径没人跑，真要回退时才发现不可用；或者"关"根本没落地（环境覆盖缺键、`asBool` 语义） | 双态 ctest 条目 + "=0 即关"的单测 + 启动日志打印生效值（CR-2.3 / CR-3.5）；PR 级跑本次迁移涉及的用例，阶段出口与发版前跑全量 | 
| R10 | Drogon 2.0 的 breaking changes | 协程用法收敛在 Adapter 层的少数封装点，入口函数只用 Drogon 公开 API、不依赖 binder 内部；H-1 跟踪 #682 | 
| R11 | 迁移期两份编排漂移：改了一边的业务步骤，漏了另一边；共享步骤不是"值或错误"形态，实际各写一份 | 步骤契约（§6）；迁移前先做值化重构再冻结回调版；名单守卫（调用点对账、回调孪生行数只降不升）；双态快照对比测试覆盖错误分支；CR-3.6 统计漏改次数 | 
| R12 | 线程归属与连接池：`co_await` DB / Redis 之后代码在 DB / Redis 循环线程上继续，恢复线程还随缓存命中与否变化；之后再调同步版 `Mapper` / `execSqlSync` 会死锁（drogon#2331，本项目全部非 fast 模式）。事务存活期向池扇出会池自锁，`timeout=-1` 时永不报错 | 规则明文禁止 + 守卫；需要回 IO 循环时 `switchThreadCoro`；池压力用例；DR-1.5 定非 prod 的 `timeout`；FT-4.1 评估 fast client；试点在 ASan / TSan 下跑，命中与未命中都覆盖 | 
| R13 | 全量迁移的工作量：Adapter / Controller / 装配 / 存储层 194 个 `.cc`（约 13.8 万行，含生成代码）加 Domain 层 43 个 `.cc`，Mapper 构造约 430 处，单人带宽下周期很长，中途被安全修复或 IAM 主线打断 | 按波交付，每一波都能独立收口；条目逐个日落，随时可停在稳定点；CR-3.6 用试点实测校准后续波次的工时 | 
| R14 | Domain 层协程化牵动 SDK 公共头（D7） | 只做 additive 的 `*Coro()` 薄壳；排在最后一波；api-diff 门 + `examples/third-party-host` 证明不依赖 Drogon | 
| R15 | 日落不彻底：开关、分派逻辑、回调孪生长期留着，成为新的技术债 | 日落条件在 CR-3.6 定死并写进规则；迁移名单长度进 §12 度量；名单守卫在名单清空后拒绝任何残留的开关引用；CR-3.10 是 Stage 3 的出口条件 | 
| R16 | 重复响应与挂死换了形态：`Task<>` + callback 早退漏调、定时器与业务回调竞速导致二次恢复、超时后迟到回调 | 入口函数保证恰好回一次（`OnceResponse` 同款包装）；awaiter 自带一次性恢复；处理器只用 `Task<HttpResponsePtr>`；CR-2.3 / CR-3.2 的单测 | 
| R17 | 换标准时会漏的角落让 Stage 2 首跑失败：`orm_compat.h`（已实测必败）、feature-matrix 腿的 `cppstd=17`、full-stack-host 的独立工程设置 | CR-2.1 样例带上模型 `.cc`；CR-2.2 的清单已逐项列出；SDK 消费冒烟进验收 | 
| R18 | CI 成本：包 ID 变化后的全量重编、双态全量 E2E、名单内用例的第二遍 | PR 级只跑涉及子集；全量双态只在 linux-release 腿；CI 分钟数进 §12 度量 | 
| R19 | gcov 对协程帧的行归因失真，污染覆盖率 ratchet | 试点 TU 先验证归因；失真显著时优先评估切用 `llvm-cov`，避免直接削弱 ratchet 门槛（CR-3.5） | 
| R20 | 同步命中循环导致对称转移失效爆栈，或 `await_cb` 同步回调重入挂起 | CR-2.1 跑 10,000 次同步命中循环栈深度压测（Debug+ASan）；CR-3.2 强制三态原子 + `bool await_suspend` | 
| R21 | `app().quit()` 停机窗口内 `switchThreadCoro` 切向已停止 EventLoop 导致挂起 | CR-2.1 实测停机切线程行为并固化桥接层停机守卫；DR-1.6 同步核查停机序 | 
| R22 | 本地补丁配方传播遗漏（CI / Docker / 外部构建未先 `conan export` 导致解析失败）或 `#2665` 依赖 `#2659` 导致补丁冲突 | Stage 0 演练 `git apply` + Drogon 单测并核验 `#2659` 依赖；`DR-1.1` 强制全部构建入口与 `full-stack-host` 前置 `conan export` | 

## 12. 里程碑度量

| 度量 | 来源 | 频率 | 
| ----- | ----- | ----- | 
| 五场景 QPS：两臂背靠背的比值（门槛判定）+ 相对 DR-0.2 冻结锚点的趋势 | `benchmarks/` | 每阶段出口、每次热路径切换 | 
| `fulla-tests` 编译耗时、`OAuth2Tests` 墙钟 | CI 记录 | 每阶段 | 
| 迁移进度：已迁移的多步编排单元 / 清单总数，按波次 | 迁移清单 | 每次迁移 | 
| 各层深嵌套行数（≥ 24 个前导空格的行；迁移条目只统计 `*.coro.cc`，冻结的回调孪生不计） | grep | 每次迁移 | 
| 迁移名单长度（未日落的条目数）与名单内条目的胶水重复行数占比 | 本文件 + 评审记录 | 每次迁移、每次日落 | 
| `sharedCb` 构造点、Mapper 构造 try-catch 数 | grep | 每次迁移 | 
| 名单内用例的"关"状态运行 | CI（双态 ctest 条目） | 每 PR（涉及子集）、阶段出口（全量） | 
| CI 分钟数：双态新增部分、包 ID 变化后的首跑 | CI 记录 | 每阶段 | 
| 协程相关缺陷数（悬垂引用 / 生命周期 / 线程归属） | issue 标签 | 月 | 
| 与上游最新 tag 的差距（落后提交数、台账未处置项） | `gh api compare` | 每次上游发 tag，至少每月 | 

## 13. DoD（每阶段）

1. CI 全绿：三平台、sanitizer 腿；Stage 2 起名单内用例在开关开、关两种状态下各跑一遍（PR 级只跑本次迁移涉及的部分，机制见 CR-3.5）。

2. 五场景两臂背靠背 ≥ 90%（热路径协程化 ≥ 95%），结果入 `benchmarks/`，注明 Drogon / trantor / brotli 版本。

3. 协议面零漂移：oasdiff、错误码×8 / 端点×5 同步点、initorder 快照。

4. ORM 模型只经 `/orm-gen` 重生成；1.9.x 专属 workaround 逐条复核，代码注释写明适用的版本范围。

5. CHANGELOG 条目带包 ID（DR- / CR- / FT- / H-）与 PR 号。

6. 改了 `docs/` 就再生 llms 产物。

7. 阶段发版出口（`v1.10.0`、`v2.0.0-rc.1` → `v2.0.0`）复用 `73f1acc8` 落地的 9 维度发版前审计 SOP 与检查聚合器，与主干发版门禁保持单一口径。

## 14. GitHub 侧镜像（待建，需确认后执行）

| 层 | 载体 | 
| ----- | ----- | 
| 标签 | 复用 `roadmap` 之前先把它的描述改成中性口径（现在写的是 IAM 专属），或另建一个；新增 `Eng-Drogon`、`Eng-Coroutine` | 
| 伞型 | Roadmap: Drogon 1.9.14 (v1.10.0) + C++20 coroutines (v2.0.0+, Stage 0–4) | 
| 阶段 tracker | 四个阶段 issue + 一个横切 issue | 
| 工作包 | DR-0x…FT-4x 逐包 issue，套 tracking 模板（英文）；迁移清单的每个波次各一个 tracker | 
| 关联 | #303、#300、#382（已关）在复测结论出来后回链 | 

## 15. 修订约定

* 本文件为活文档：工作包完成回填 §2 状态列与 §12 数据；方案级变更升版本号。

* §1 的版本事实有时效：上游发新 tag 后重跑 `compare`，更新 §1.4 台账与 §8 处置。

* 决策定案后在 §10 标注日期与裁定人；CR-3.6 的复盘结论若调整波次范围或日落条件，Stage 3 的工作包随之重排。

* 迁移编号与本路线图无关（不改 schema）。

*计划基线：2026-12-16 的上游与仓库实测（§1）。工作包粒度到"可开 issue"级别。*
*修订 1（2026-12-17）：按用户裁定把 C++20 与协程开关解耦（C++20 无条件升级）；版本锚点从"Stage 1 搭 v1.8.0"改为整体锚 v1.9.0；基线改在 v1.8.0 发布构建上录；FT-4.2 / H-4 加了"先复核 v1.8.0 的 P3-5 / P3-7 交付"的前置。*
*修订 2（2026-12-17）：用户确认 D2 的语义——协程开关"关"时服务器就是原来的异步回调方式。*
*修订 3（2026-12-17）：逐行核对 Drogon v1.9.14 的协程机制并重写 §1.3（更正：1.9.14 没有 `CORO_METHOD_LIST_*` 宏，协程处理器用普通 `ADD_METHOD_TO` 注册；补线程归属、`AsyncTask` 终止行为、未关闭 issue）。把 D2 的机制改为推荐"运行期开关 + 迁移名单 + 新代码协程单源 + 日落"，CR-2.3 / CR-3.x / R9–R12 相应改写。*
*修订 4（2026-12-17）：用户确认 D2 的机制，并裁定终态是全部迁到协程。Stage 3 改为试点 + 四波全量迁移（W1–W4）+ 日落（CR-3.1–3.10）；DR-0.3 改为全量迁移清单；D4 从"热路径默认保持回调"改为"热路径达标才切、不达标先优化"；三个最大的控制器从"默认不入名单"改为 W3；新增 D7（Domain 层多步编排是否纳入）与 R13–R15；硬约束 5 相应改写；§1.5 补分层规模表。*
*修订 5（2026-12-17）：用户裁定 D7——Domain 层多步编排纳入迁移，排最后一波。D7 从待定案移入已裁定并写明落地含义；硬约束 5、CR-2.4 的 arch-guard 判据、CR-3.9、DR-0.1 相应改为确定表述；更正波次计数（四波，W1–W4）。*
*修订 6（2026-12-18）：多路评审后逐条对照代码库核实并修正，没有改动已裁定的五项前提。事实更正：CCI 仍提供 1.9.13（撤回"被动紧迫性"）；路径参数 400 变更对本项目零端点受影响（DR-1.4 改写，新增 D9）；`Mapper` 构造约 430 处（原写 122）；advice 19、`DROGON_TEST` 957；Domain 层不含 `storage-memory`；自动批处理实际在用；`orm_compat.h` 的 C++20 分支是必然编译错误（已实测）。机制补强：锁文件刷新改走部分更新（已演练），写明 CI 的严格锁语义；开关落地的四条细节与"关"的范围；入口函数的职责与异常路径；CR-2.1 增加模型 `.cc` 与中立 Task 互操作测试；试点拆成试点 0 / 试点 1，引入"值或错误"的步骤契约；CR-3.2 禁止裸 `co_await execCommandCoro`；CR-3.3 加连接池维度且前置 FT-4.1；CR-3.5 补双态执行机制与 gcov 归因；CR-3.6 改为指标先登记的校准闸门；jwks 移出 W2；`*Coro()` 薄壳定为非虚 inline；协程规范要点新增七条（线程随命中变化、非 ESFT 对象、不持锁跨挂起、事务内不扇出、处理器返回形态、惰性 Task、Session）；性能门改为同日两臂背靠背；新增 D8（版本口径与版本政策的冲突）、D10、H-5、R16–R19。*
*修订 7（2026-12-18）：按评审建议定稿 D8 推荐方案并整体贯通：拆分为 v1.9.0（Stage 1，Drogon 1.9.14 + 4 项高危安全加固及 `#2640` 本地补丁回移，维持 C++17）与 v2.0.0（Stage 2/3，C++20 无条件升级 + 首批迁移），并在 `versioning-and-release.md` 正式增补"临时迁移开关"生命周期条款；配置键诚实改名为 `coroutines.migrated_routes_enabled`；统一所有协程处理器经极薄 `trampoline` 挂载以消除三套异常语义并显式按值拷贝路径参数（补 ASan 单测）；补齐中立 `Task<T>` 最小契约、10,000 次同步命中栈深度压测、`await_cb` 三态原子 + `bool await_suspend`、`when_all` 快错慢成池占压、Conan 依赖图零 `cppstd=17` ABI 校验与 CLI 锁版本、静态守卫 AST/TSan 边界、`llvm-cov` 评估、默认日落条件（≥ 2 个 MINOR 且满 30 天）、单 PR ≤ 500 行上限与停机 `switchThreadCoro` 风险（R20–R21）。*
*修订 8（2026-12-18，v1.8 定稿）：合入二次深入评审全部 7 项结论：① `DR-1.1` / `H-2` 补齐本地补丁配方引用约定及全部 6 个 CI workflow、Dockerfile、本地脚本与 `examples/full-stack-host` 前置 `conan export` 验收项（新增 R22）；② §1.4 / `H-2` 增加 Stage 0 在 `v1.9.14` 上逐 patch `git apply` + Drogon 单测及 `#2665` 对 `#2659` 解析器 hunk 依赖核验；③ `CR-2.3` 写死 `trampoline` 采用成员函数指针 + 可变参数按值转发签名、禁止捕获 lambda；④ `CR-3.9` 增加 W4 迁移热路径 Domain 服务时重跑五场景 ≥ 95% 基准门禁；⑤ `D8` 明确 `v1.9.x` 在 `v2.0.0` 发布后保留 3 个月关键安全回移维护期，`D9` 明确在 `v2.0.0` MAJOR 冻结前做一次统一错误信封的 go/no-go；⑥ `CR-3.5` 增加双态 ctest 启动期开关必须为 `false` 的硬断言防假绿；⑦ 对齐 `CR-2.5` 与 Stage 1 已回移 `#2640` 的措辞。*
*修订 9（2026-12-21，v1.9 全部决策正式定案）：经 `/grill-me` 逐项确认 D1 / D3 / D4 / D5 / D6 / D8 / D9 / D10；其中 D3 基于本地 Drogon v1.9.14 源码（`CoroMapper.h:41,85,222-260` 与 `coroutine.h:440`）实证改写为**继续禁用 `CoroMapper<T>`**，保持 `Mapper<T>` 回调为核 + 统一 `await_cb` 薄壳 + 仓储接口非虚 inline `*Coro()` 暴露协程，与配套架构重构方案（v1.1）完全对齐。*
*修订 10（2026-12-24，v1.10 最新主干实证同步）：对照 `master @ ae3d2979` 完成复审并同步 6 项最新事实：① `v1.9.0` 已正式发布（`82cd9bde`），Stage 1（`DR-1x` + `AR-1`）改锚 `v1.10.0`，`DR-0.2` 基准锚点改在 `v1.9.0` 发布构建上录制，3 个月维护期顺延为 `release/1.10`（`v1.10.x`）；② 修正发版政策路径为 `docs/contribute/versioning-and-release.md`（及中文镜像），并将 `v2.0.0` 纳入 `5f05f825` 刚启用的预发布通道（`v2.0.0-alpha.N → rc.N → v2.0.0`）；③ 更新 `api-baseline.txt` 中 `models/*.h` 计数（34 → 48）及 `ClientManagementService.cc` 同步 `newTransaction()` 行号（`:1103` → `:1485`）；④ 按 `v1.9.0` 的 `36a37cbb`（`TokenCacheInvalidation.h`）与 `64a1f61d` 收缩 `FT-4.2` 评估范围至进程内 L1 缓存并记录 `execCommandAsync` 超时对齐待办；⑤ §13 DoD 接入 `73f1acc8` 的 9 维度发版前审计 SOP；⑥ 与配套架构重构方案 v1.3 同步对齐。*
*执行记录（2026-12-24，Stage 2 分支 `feat/cpp20-coroutines-stage2` @ `.worktrees/drogon-cpp20-stage2`，基于 `feat/drogon-1.9.14-stage1`）：① `CR-2.2` C++20 无条件落地（全库 CMake/Conan/CI 统一 C++20 + 清理 `orm_compat.h` 冲突分支 + `tools/conan/check_cppstd_abi.py` 强制 `drogon`/`trantor` >= C++20，并在 `tools/conan/drogon/conanfile.py` 升级 `check_min_cppstd(self, 20)`）；② `CR-2.1` & `CR-2.5` 落地框架中立 `fulla::common::coro::Task<T>`（零 Drogon 依赖、惰性、对称转移、禁 `Task<T&>`）并验证 10,000 次连续同步命中循环、与 `drogon::Task` 双向互操作、`when_all` 快错慢成无 UAF、`#2640` `CallbackAwaiter::await_resume()` 按值返回；③ `CR-2.3` 落地 `coroutines.migrated_routes_enabled`（`FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=1|0` 锚定 5 份配置与 `main.cc`）及成员函数指针强制的 `dispatchCoro` trampoline（`OnceResponse` + 路径参数按值拷贝 + 统一异常兜底）；④ `CR-2.4` 落地双语 `ADR-0017`（取代 `ADR-0012`、修订 `ADR-0006`）、双语发版政策临时迁移开关条款、`arch-guard` R6/R7、`tools/coro-guard/coro_guard.py` 并接入 CI；⑤ `AR-2a` 新增 `PluginContexts.h` 4 个只读 Context 与 `OAuth2Plugin` ADDITIVE 访问器；⑥ `CR-2.6` 同步双语文档、SDK 指南、`llms-full.txt` 与 `CHANGELOG.md`；⑦ Windows MSVC 194 C++20 全量构建 + `SdkSmoke.FullStack` + 全部新增单测全绿，Linux Ubuntu 24.04 / GCC 13 C++20 Docker 全量编译（`303.1s`）+ `CoroTaskTest` 4/4 全绿，全部静态与双语门禁 PASS。*
*执行记录（2026-12-25，Stage 3 Phase A 试点分支 `feat/cpp20-coroutines-stage3-pilot` @ `.worktrees/drogon-coro-stage3-pilot`，基于 `feat/cpp20-coroutines-stage2`）：① `CR-3.2` 落地 `libs/drogon/include/fulla/drogon/coro/AwaitCb.h`（无锁三态原子状态机 + `bool await_suspend` 防同步重入 + `await_cb_with_timeout` 迟到回调原子丢弃/同步抛异常取消定时器/`timeoutFactory` 异常转发与 move-only 支持）及 `AwaitCbTest.cc`（含 RAII `JoinGuard` 与 `shared_ptr<atomic<bool>>` 防逆序析构竞态）；② `D10` 独立提交删除 `GitHubController` 547 行不可达 raw `HttpClient` 兜底路径，同步下调 `arch-guard` 棘轮 `R4b` 201→196、`R4c` 36→35（`GitHubController.h` 5 个无实现 `private:` 声明登记为遗留 #12 随 `CR-3.10`/`v2.0.0` 统一清理）；③ `CR-3.1` 试点 0（`GitHubController.coro.cc`，135 行 / 0 行深嵌套）与试点 1（内部私有头 `PasswordResetSteps.h` 承接 8 个 `Result<T>` 共享值化步骤、保持公共 `PasswordResetService.h` 零 `DbClientPtr` 泄露、修复 `Error::fromCode` details 与 JSON 非字符串校验等价性 + `PasswordResetController.coro.cc`，274 行 / 0 行深嵌套、零新增 `Mapper`/`execSqlAsync`）双态落地，并校准登记进 `coroutine-migration-inventory.json`；④ `CR-3.5` 落地 `test_main.cc` `CoroSwitch` 接线、`Unit_P0_CoroSwitch_AssertDisabledInDualMode` 反假绿硬断言、`CoroDualMode.MigratedRoutesDisabled`（`FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED=0` + `RUN_SERIAL TRUE` + 11 用例含 GitHub 全错误分支）、`sanitizer.yml`/`_coverage-run.yml` `-LE CoroDualMode` 隔离、`coro-guard` C3 双向核对与 `frozen_callback_lines` 冻结校验、双语 `testing-guide.md`；⑤ `CR-3.6` 四路对抗性评审闭环与实测验证：Windows MSVC 194 C++20 全量构建通过，开态（协程路径）227 assertions / 25 用例 100% PASS，关态（回调路径 `CoroDualMode`）126 assertions / 11 用例 100% PASS（1.17s），`CoroTaskTest` 4/4 PASS，全部 10 项静态与文档门禁 PASS；默认日落条件锚定为生产稳定运行 ≥ 2 个 MINOR 且满 30 天；PBKDF2 310K 卸载登记为遗留 #9 随 `CR-3.3`/`CR-3.4` 统一工作线程池处理。*
*执行记录（2026-12-26，Stage 3 Phase B 分支 `feat/cpp20-coroutines-stage3-phase-b` @ `.worktrees/drogon-coro-stage3-phase-b`，基于 `feat/cpp20-coroutines-stage3-pilot @ f7976195`）：① `FT-4.1` 正式裁定 **NO-GO（维持 `is_fast: false`）**：在 Windows 宿主机（MSVC 19.44）→ Docker PostgreSQL 17 拓扑下完成 `is_fast ∈ {false, true} × auto_batch ∈ {false, true}` 4 组合 × 2 档连接池（`total=16` 与 `total=4`）单轮 4s 方向性实测（`total=16` 下 `is_fast=true, auto_batch=false` 读/写/3路扇出较 `B1` 分别 +9.5%～+15.4% 且 100% 同线程恢复，但 `total=4` 生产池拆为 1 conn/loop 触发队头阻塞致混合负载 P99 劣化 +45%～+99%、QPS -11%～-12%），叠加 Drogon 1.9.14 源码硬约束（缺 `hasFastRedisClient()`、开启编译选项 `with_postgres_batch=True` 且 `auto_batch=true` 时 `DbClientLockFree` 存在跨请求 `PGRES_PIPELINE_ABORTED` 隐患〔当前 Fulla 配方为 `with_postgres_batch=False`〕、`DbClientLockFree::newTransaction()` `assert(0)`、`R × N × C_fast` 连接膨胀与 106 处非注释单例调用点），锁定 W1–W4 非 IO 线程恢复与 `ioLoop->isRunning()` 停机守卫纪律；② `CR-3.3` Part 1 闭环：落地 `CoroThreadAffinityTest.cc`、`CoroPoolPressureTest.cc`（`pool=4` 48>4 过载扇出零死锁、`when_all` 快错慢成零 UAF 与 `std::optional<Result<T>>` 值通道多错保留）及 `tests/integration/coro/CoroPoolLivePostgresTest.cc`（进程静态隔离 `DbClient::newPgClient(connInfo, 4, true)` 实测 `16/16 SELECT 1` + `workerResumes=16` + 真实 libpq `when_all` 快错慢成），新增 `CoroPhaseB` CTest 标签与 `sanitizer.yml`/`_coverage-run.yml` `-LE "^(CoroDualMode|CoroPhaseB)$"` 隔离，输出分档 `when_all` 扇出政策并记录 `benchmarks/stage3-phase-b-hotpath-admission.md`（W1 解锁；W2 保持待 S2/S3/S5/S6 逐路径 ABBA 实测解锁）；③ 遗留 `#9` 按选项 B 落盘 5 条加固设计规范（内部头 `libs/drogon/src/coro/CpuOffload.h`、原子有界队列 + token 消费前过载准入、`OAuth2Plugin::shutdown()` 排空取消、可选 `resumeLoop` 切回、Hodor `/api/password-reset/confirm` 限流），留 W1 独立 PR 落地。*
*执行记录（2026-12-27，Stage 3 W1 首批社交登录收尾分支 `feat/cpp20-coroutines-w1-social` @ `.worktrees/drogon-coro-w1-social`，基于 `feat/cpp20-coroutines-stage3-phase-b @ 0b54e88c`）：`CR-3.4` 完成 `GoogleController.coro.cc`（150 行 / 深嵌套 58→0）与 `WeChatController.coro.cc`（154 行 / 深嵌套 68→0）双态协程迁移（保留 `SocialLoginGuard::noStore`、`publicSub` 换票及降级 profile-only JSON 响应完全等价，回调孪生保持冻结），同步更新 `coroutine-migration-inventory.json`、`api-baseline.txt`（纯 ADDITIVE 4 行增量）与 `CoroDualMode` 11 条 Google/WeChat 用例（全套双态 22 用例 / 184 assertions PASS、开态 12 条社交登录用例 PASS、`CoroPhaseB` 6 用例 PASS、全套静态守卫 0 违规）；三大社交登录控制器（GitHub / Google / WeChat）全部完成双态闭环（W1 进度 4/50）。*
*执行记录（2026-12-28，H-5 协程可观测性与多副本回滚底座分支 `feat/cpp20-coroutines-h5-obs` @ `.worktrees/drogon-coro-h5-obs`，commit `37268d03`，基于 `feat/cpp20-coroutines-w1-social @ 6753f5ac`）：① 将逐请求异步模式标注归口永久头 `RequestContextHelper.h`（`kAttrAsyncModeCoro = "fulla.coro"` 10 字节 SSO、`setAsyncModeTaggingEnabled` 门控零热路径分配、`coroDispatchedCount` 原子计数、`getRequestAsyncMode` `noexcept` + `try/catch`），保持临时头 `CoroSwitch.h` 零耦合（不阻塞 `CR-3.10` 日落），并在 `CoroTrampoline.h` 调用 `async_run` 前的 IO 线程打标确保 happens-before；② `ObservabilitySetup.cc` 在 JSON 访问日志与 OTLP HTTP Span 上发射低基数 `async.mode`（`coro`/`callback`）；③ `apps/server/CMakeLists.txt` 用 CMake `string(JSON)` + `CMAKE_CONFIGURE_DEPENDS` 从权威清单自动生成 `CoroInventorySummary.h`，`main.cc` 将启动汇总 `LOG_INFO` 移至 `setupObservability(config)` 之后（兼容 JSON 日志），并在 `registerBeginningAdvice` 中通过 `OAuth2Plugin::getMetrics()->setGauge` 导出默认常开 Prometheus Gauge `fulla_coro_migrated_routes_enabled`（1/0）；④ `deploy/docker/docker-compose.ha.yml` 补齐 `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED` 并同步 `docker.env.example`/`server.env.example`（明确数字 `1`/`0` 与 Helm YAML 布尔 `true`/`false` 差异）；⑤ 双语 `observability.md` 新增第 4 节（默认常开核验、逐请求 `async.mode`、Helm & Docker Compose `up -d --no-deps` 多副本回滚 Runbook），顺手修正既有 `FULLA_OTEL_EXPORTER_ENDPOINT` → `FULLA_OTEL_ENDPOINT` 笔误并刷新 `api-baseline.txt`（纯 ADDITIVE +21 行）与 `llms-full.txt`；⑥ Windows MSVC 194 全量编译（`fulla-drogon`/`fulla-tests`/`fulla-server`）零错误，`Unit_P0_CoroObservability_DispatchMarksRequestOnlyWhenTaggingEnabled` 等 5 用例（37 assertions）PASS、`CoroDualMode` PASS、`CoroPhaseB` PASS，全部 13 项静态与文档门禁 PASS。*

