# fulla 渐进式架构优化与重构详细设计方案（2026-12）

> **版本**：**v1.3（2026-12-24，基于最新主干 `master @ ae3d2979` 与路线图 v1.10 复审同步）**。对照 `voidvec/fulla` 源码（`master @ ae3d2979`）与 `drogon-upgrade-roadmap-2026-12.md`（v1.10）完成同步修订。
> **文档定位**：`drogon-upgrade-roadmap-2026-12.md`（v1.10）的配套架构重构详细设计。解决 Adapter 层（`libs/drogon`）与装配层（`apps/server`）累积的结构性腐化，在**不拖延 `v1.10.0` 安全升级、不阻塞 `v2.0.0` C++20 升版、不产生 C++17 回调双倍返工、不击穿 `api-diff` 契约**的前提下，借 C++20 协程迁移窗口完成分层归位。
> **代码基线**：`voidvec/fulla` `master @ ae3d2979`（`libs/drogon/src` `Mapper<T>` 维持 `201`，裸 `execSqlAsync` 已由 `34` 增至 **`35`**，`ClientManagementService.cc` `Mapper<T>` 由 `15` 增至 **`22`**，进一步实证 `AR-1` 止血紧迫性）。
> **版本对齐**：因 `v1.9.0` 已发布，`AR-1` 随 **`v1.10.0`**（Stage 1，零行为变更）；`AR-2` 第一阶段（清 4 处 `Mapper` + 新增 4 个 Context，ADDITIVE）与 `AR-3` 公共头（若赶不上则走旧头转发壳不阻塞发版）随 `v2.0.0`（MAJOR，经预发布通道）；`AR-2` 内部调用迁移 / `[[deprecated]]` / `IdentityAssembly` 拆分、`AR-4`（薄门面 + 内部子处理器，零 `api-diff` 破坏）与 `AR-5` 随 Stage 3（W1–W4）逐波交付；`AR-6` 在 `v2.x` 滚动收尾。
> **状态（2026-12-30 复核，`master @ 4d6561bb` / v1.10.0）**：**AR-1 已随 v1.10.0 交付**——`tools/arch-guard/arch_guard.py` 的 R4b（`libs/drogon/src` `Mapper<T>` 上限冻结为 **203**）、R4c（上层 `execSqlAsync` 上限 36 / 12）与 R8（禁止新增 HTTP 耦合的伪 `*Service.h`，15 项存量豁免）连同 `--selftest` 均已在 master；上文"代码基线"里的 201 / 35 / 22 是 2026-12-24 的计数快照。**AR-2a 已在 PR #611（Stage 2）中完成待合并**；AR-2b…AR-6 未开工，随协程波次推进（§4 矩阵）。工作项以 GitHub [#546](https://github.com/voidvec/fulla/issues/546)（子任务 #547–#556）为准；#547 在 2026-12-30 仍为开放状态（发版后未关）。

---

## 0. 目标、原则与硬约束

**核心目标**：保持现有 `7 个 libs/ + 1 个 apps/server` 的宏观拓扑不变，将膨胀的 `libs/drogon`（6.5 万行）与 `apps/server`（1.2 万行）收口回清晰的分层边界——**Controller 只做薄门面与 HTTP 编解码、Service 复用既有 `fulla::common::result::Result<T>` 做纯值/错误编排、Repository 独占 ORM/SQL 访问、Plugin 只做轻量装配与上下文注入**。

**五条硬约束**：

1. **禁止大爆炸重写**：不推倒 7 个 `libs/` 目录拓扑，不单独开辟数月不发版的“纯重构分支”。
2. **Stage 1（`v1.10.0`）零结构性改动**：升级 Drogon 1.9.14 + 4 项高危安全加固期间不混入业务重构，确保性能与行为归因干净。
3. **一次改动双重收益**：Service 去 HTTP 化（值化重构）与路线图 §6 的“协程双态共享前置 PR”严格合一，杜绝在 C++17 回调下白写一遍新异步胶水。
4. **严格遵守 SemVer 与 `api-diff`**：`tools/api-diff/api-baseline.txt` 覆盖四大控制器（`SessionController` 11 行、`UserSelfServiceController` 18 行、`TokenEndpointController` 7 行、`MfaController` 6 行）、三个 Admin Service（各 2 行）与 `OAuth2Plugin`（72 行）。**所有破坏性公共头修改限定在 `v2.0.0`（MAJOR）窗口**；`v2.x` 内的胖控制器拆解必须采用“保留公有薄门面 + 内部子处理器下沉”模式，保证 `api-diff` 零 BREAKING。
5. **单 PR 粒度上限**：每个重构 PR 的非生成代码 diff **≤ 500 行**，且“结构拆解/值化重构 PR”与“协程迁移 PR”严格分离，保证任意一步可秒级回滚。

---

## 1. 现状量化诊断（`master @ ae3d2979`，统一采用 `arch_guard.py` 去注释口径）

Domain 层（`libs/common`、`libs/oauth2`、`libs/identity`）整体健康，例如 `TokenService.cc`（1,348 行）保持 0 次 `Mapper`、0 次 `drogon::app()`、0 次 HTTP 响应构造。腐化高度集中在以下 4 个病灶：

### 1.1 数据访问大面积向上泄露（精确去注释口径）

| 模块 | 非模型行数 | `Mapper<T>`（去注释） | `execSqlAsync`（去注释） | `drogon::app()` | `sharedCb` | `arch-guard` 现状 |
|---|---:|---:|---:|---:|---:|---|
| `libs/drogon/src` | 65,465+ | **201**（跨 30 文件，原 `297e65b` 为 192） | **35**（原 `36544379` 为 34） | **318** | **1,314** | **无上限约束（盲区）** |
| `apps/server/src` | 12,391+ | **69**（跨 4 文件） | **12** | **125** | 75 | 已有 R4 上限（基线 `69`，已贴顶） |
| `libs/storage-postgres` | 11,707+ | 175 | 27 | 7 | 1,202 | 合法归属层 |
| `libs/oauth2` + `libs/identity` | 40,587+ | 0 | 0 | 0 | 298 | R1–R3 强约束（健康） |

上层（`libs/drogon/src` + `apps/server/src`）去注释后的 `Mapper<T>` 构造点达 **270 处**（远超 `storage-postgres` 层的 177 处）。其中 `apps/server/src` 的 69 处精确分布在 4 个文件：`ApplicationService.cc`（24）、`OrgMemberService.cc`（19）、`OrganizationService.cc`（19）、`AdminBootstrapper.cc`（7）。

### 1.2 伪 Service（HTTP 耦合 + 直连 ORM）

以下 6 个位于 `libs/drogon/src/admin` 与 `apps/server/src` 的业务类实质上是**伪装成 Service 的 HTTP 子控制器**，头文件签名直接接收 `HttpRequestPtr` 与 `HttpResponsePtr` 回调：

| 文件 | 行数 | `HttpRequestPtr` 参数数 | 直接构造 `HttpResponse` | `Mapper<T>`（去注释） | 所在层（错位） |
|---|---:|---:|---:|---:|---|
| `apps/server/src/organization/OrgMemberService.cc` | 2,529 | 18 | 20 | 19 | `apps/server`（应回迁 `libs/`） |
| `apps/server/src/organization/OrganizationService.cc` | — | — | — | 19 | `apps/server`（应回迁 `libs/`） |
| `libs/drogon/src/admin/UserAdminService.cc` | 2,157 | 9 | 12 | 29 | `libs/drogon/src/admin` |
| `apps/server/src/openplatform/ApplicationService.cc` | 1,892 | 7 | 9 | 24 | `apps/server`（应回迁 `libs/`） |
| `libs/drogon/src/admin/ClientManagementService.cc` | 1,649 | 8 | 9 | 22 | `libs/drogon/src/admin` |
| `libs/drogon/src/admin/RoleScopeAdminService.cc` | 1,256 | 14 | 15 | 23 | `libs/drogon/src/admin` |

### 1.3 四大胖控制器职责混杂（均受 `api-baseline.txt` 保护）

| 控制器 | 行数 | 路由数 | `Mapper<T>`（去注释） | `api-baseline` 行数 | 混杂的子域 |
|---|---:|---:|---:|---:|---|
| `SessionController.cc` | 3,801 | 9 | 7 | 11 | 登录、强制改密、授权同意、登出/OIDC End-Session、用户注册 |
| `TokenEndpointController.cc` | 3,583 | 4 | 1（+3 裸 SQL） | 7 | 多种 Grant Type 编排、UserInfo、Introspect、Revoke |
| `UserSelfServiceController.cc` | 2,480 | 16 | **21**（+6 裸 SQL） | 18 | 个人资料与自定义属性、改密、授权应用、会话管理、销户/GDPR 导出、社交绑定 |
| `MfaController.cc` | 1,676 | 4 | **10** | 6 | TOTP 设置/校验/关闭、登录二步验证 |

注：上述 4 个控制器均已继承 `::drogon::HttpController<T, false>`（`AutoCreation=false`），由 `apps/server/src/bootstrap/ControllerRegistration.cc::registerAllControllers()` 在 `app().run()` 前显式构造并注册，随后在 `registerBeginningAdvice` 阶段由 `wireControllerPluginDependencies()` 完成插件依赖注入（停机时由 `clearControllerPluginDependencies()` 置空）。因此上下文注入须遵循该**二阶段生命周期**，而非在 `registerAllControllers()` 构造期强读尚未初始化的插件。

### 1.4 巨型 Service Locator（`OAuth2Plugin` & `IdentityAssembly`）

- `OAuth2Plugin.h` 805 行，含 **62 个成员变量**、**27+ 个 `getXxx()` 访问器**（`api-baseline.txt` 占 72 行）；`OAuth2Plugin.cc` 2,259 行，且内部存在 4 处直连 `Mapper<T>`（`:724` `Users`、`:815` `Oauth2Clients`、`:1041` `Oauth2Scopes`、`:1607` `Users`）和 15 处 `getDbClient`。
- `IdentityAssembly.cc` 2,283 行，承担了过多跨模块装配与胶水回调。

---

## 2. 目标分层架构与接口契约

保持 7 个 `libs/` 宏边界不变，明确各层**允许与禁止**的依赖红线：

```text
┌───────────────────────────────────────────────────────────────────────┐
│  apps/server（极薄启动装配层，终态 < 4,000 行）                           │
│   main.cc / bootstrap/*（CORS、安全头、异常、OpenAPI、迁移、模块装配）      │
└───────────────────────────────┬───────────────────────────────────────┘
                                │ 装配 & 经 registerAllControllers() 注入 Context
┌───────────────────────────────▼───────────────────────────────────────┐
│  libs/drogon（薄 HTTP 适配层）                                          │
│   - include/**/controllers/*（公有薄门面，保 api-diff 零破坏）            │
│   - src/controllers/<domain>/*（私有内部子处理器，单文件 ≤ 500 行）       │
│   - plugin/OAuth2Plugin（薄门面：仅持有 4 个 Context + 启动装配）         │
│   ❌ 禁新增 Mapper<T> / execSqlAsync   ❌ Service 不收 HttpRequestPtr   │
└───────────────┬───────────────────────────────────────┬───────────────┘
                │ 调用应用/领域服务（纯 DTO / Result）     │ 注入具体实现
┌───────────────▼───────────────────────┐ ┌─────────────▼───────────────┐
│  Domain & Application Services        │ │  Storage & Infra Adapters   │
│   libs/common（复用既有 Result<T>）    │ │   libs/storage-postgres     │
│   libs/oauth2（协议编排 + 端口）        │ │   libs/storage-redis        │
│   libs/identity（身份/管理/租户编排）   │ │   libs/storage-memory       │
│   ✅ 纯 C++20，零 Drogon/HTTP 依赖      │ │   ✅ 独占 Mapper<T> 与 SQL   │
└───────────────────────────────────────┘ └─────────────────────────────┘
```

### 复用既有 `Result<T>` 的 Service 值化契约（禁止重复造轮子）

`libs/common/include/fulla/common/result/Result.h` 已提供无依赖的 `fulla::common::result::Result<T, E = fulla::common::error::Error>`（且 `Error` 已与 HTTP Error Envelope 对齐）。所有应用层 / 领域层 Service **直接复用该既有类型**，严禁再定义第二套 `ServiceResult` / `ServiceError`，并彻底清除 `HttpRequestPtr` / `HttpResponsePtr`：

```cpp
// 直接复用 libs/common/include/fulla/common/result/Result.h
using fulla::common::result::Result;

// 迁移期双态共享形态（与路线图 §6 值化重构契约完全对齐）：
// 1. 回调期：void updateUser(const UpdateUserCmd& cmd, std::function<void(Result<UserDto>)> cb);
// 2. 协程期：Task<Result<UserDto>> updateUserCoro(UpdateUserCmd cmd);
// 3. 薄控制器（配合路线图 CR-2.3 dispatchCoro）：
//    parse(req) -> UpdateUserCmd ==> co_await svc.updateUserCoro(cmd) ==> toHttpResponse(res)
```

---

## 3. 详细重构工作包（`AR-1` – `AR-6`）

### `AR-1`：架构门禁棘轮化（止血优先）

- **目标时机**：**Stage 1 末尾（`v1.10.0` 窗口）**，零业务代码改动，不干扰 1.9.14 性能归因。
- **修改对象**：`tools/arch-guard/arch_guard.py` 及 `ci.yml` 的 `static-checks`。
- **具体规则新增（统一复用 `arch_guard.py` 现有去注释口径）**：
  1. **R4b（`libs/drogon/src` `Mapper<T>` 棘轮上限）**：按 `AR-1` 落地提交时的精确去注释计数冻结基线（`master @ ae3d2979` 实测为 **`201`**，跨 30 个非测试文件），每完成一个下沉 PR 同步下调常量，只降不升。
  2. **R4c（上层裸 `execSqlAsync` 棘轮上限）**：冻结 `libs/drogon/src` 基线 **`35`** 与 `apps/server/src` 基线 **`12`**，同步纳入棘轮。
  3. **R4 维持现行精确基线 `69`**（`ApplicationService.cc` 24 + `OrgMemberService.cc` 19 + `OrganizationService.cc` 19 + `AdminBootstrapper.cc` 7），随 `AR-5`/`AR-6` 逐步下调至 0。
  4. **R8（禁止新增伪 Service）**：扫描 `libs/drogon/include/**/admin/*Service.h`、`libs/drogon/include/**/services/*Service.h`、`apps/server/src/**/*Service.h`，登记现有豁免清单，**禁止任何新增 `*Service.h` 出现 `HttpRequestPtr` / `HttpResponsePtr`**。
- **验收标准**：`arch_guard.py --selftest` 覆盖 R4b / R4c / R8 正反用例；CI 绿灯。

---

### `AR-2`：`OAuth2Plugin` 瘦身与上下文拆包

- **目标时机（分两步，不阻塞 `v2.0.0`）**：
  - **`AR-2a`（`v2.0.0` 窗口）**：清除 `OAuth2Plugin.cc` 4 处直连 `Mapper<T>` + 新增 4 个只读 Context 结构体与访问器（纯 ADDITIVE，不加 `[[deprecated]]`）。
  - **`AR-2b`（`v2.x` 滚动）**：完成内部 318 处调用迁移、拆分 `IdentityAssembly.cc`，待全仓库与 `examples/full-stack-host` 零旧调用后再为 27+ `getXxx()` 加 `[[deprecated]]`（防止提前触发 `-Werror=deprecated-declarations` 击穿 CI）。
- **核心动作**：
  1. **清除 `OAuth2Plugin.cc` 的 4 处直连 `Mapper<T>`**：
     - `:724` / `:1607`（`Users` 规范化/查询）→ 下沉至既有 `IUserRepository` / `PostgresUserRepository`。
     - `:815`（`Oauth2Clients` 启动加载/种子）→ 下沉至既有 `IClientRepository`。
     - `:1041`（`Oauth2Scopes` 启动加载）→ 下沉至新增 `IScopeRepository` 或 `BootstrapSeeder`。
  2. **将 62 个成员按领域收拢为 4 个只读上下文结构体**（`libs/drogon/include/fulla/drogon/plugin/PluginContexts.h`）：
     - `ProtocolContext`：`TokenService`、`AuthorizationService`、`ParService`、`TokenExchangeService`、`ClientAssertionVerifier`、`DelegationPolicyRepository`、`JwkManager`、`KeyRotationCoordinator`、`Issuer` / TTL 配置。
     - `IdentityContext`：`IdentityService`、`ClientService`、`RolePermissionResolver`、`ClaimMappingsProvider`、用户信息/角色解析器。
     - `StorageContext`：`Storage` 组合包与各 Repository 指针（含缓存装饰器）。
     - `ObservabilityContext`：`AuditSink`、`Metrics`、`ClientCacheInvalidator`（后台失效逻辑独立成类，不再内联在 `OAuth2Plugin.cc`）。
  3. **沿用 `wireControllerPluginDependencies()` 的二阶段 Context 注入（修正 v1.1 构造注入时序）**：
     - 因 `registerAllControllers()` 运行在 `app().run()` 之前、而 `OAuth2Plugin::initAndStart()` 运行在 `registerBeginningAdvice` 阶段，控制器构造时 Context 尚未就绪。改为在 `wireControllerPluginDependencies()` 中通过 `setProtocolContext(const ProtocolContext*)` / `setIdentityContext(...)` 注入，并在 `clearControllerPluginDependencies()` 同步置空；同时将尚未纳入 `assignControllerPluginDependencies()` 的控制器（`UserSelfServiceController`、Admin 控制器等）补齐接入，逐步消灭 `libs/drogon` 中 318 处 `drogon::app().getPlugin<OAuth2Plugin>()` 全局寻址。
  4. **拆分 `apps/server/src/bootstrap/IdentityAssembly.cc`（2,283 行）**：
     - 按职责拆为 4 个独立装配单元：`StorageAssembler.cc`、`ProtocolAssembler.cc`、`IdentityAssembler.cc`、`AdminAssembler.cc`，每文件 ≤ 600 行。
  5. **SDK 兼容策略**：`OAuth2Plugin.h` 现有 27+ 个 `getXxx()` 保留为 1 行内联转发；待仓库内部与 `examples/full-stack-host` 迁移完成后再统一标注 `[[deprecated("Use protocolContext() / identityContext()")]]`，确保 `-Werror` 全绿且外部嵌入方平滑升级；下个 MAJOR 再移除。
- **验收标准**：`OAuth2Plugin.cc` 降至 **≤ 800 行**且 **0 处 `Mapper<T>`**；`IdentityAssembly.cc` 拆为 4 个装配器；`SdkSmoke.FullStack`、`-Werror` 腿与 `api-diff` 全绿。

---

### `AR-3`：伪 Service 去 HTTP 化（值化重构）

- **目标时机**：
  - `libs/drogon/include/fulla/drogon/admin/` 下的 `UserAdminService`、`ClientManagementService`、`RoleScopeAdminService` 在 `api-baseline.txt` 暴露（各 2 行），其公共头去 HTTP 化**优先安排在 `v2.0.0`（MAJOR）冻结前完成**（若未赶上 `v2.0.0` 窗口，则在 `v2.x` 新增内部值化实现类、旧头保留为转发壳直至 `v3.0.0`）。
  - `apps/server/src` 下的 `OrgMemberService`、`OrganizationService`、`ApplicationService` 不在 SDK 公共头内，可随时在 `v2.x` W1/W3 前置 PR 独立推进。
- **拆分模式（所有 6 个伪 Service 同构）**：
  1. **剥离 HTTP 层**：由薄 Controller 负责鉴权上下文读取、Query/Body JSON 解析、调用 Service、通过统一 `HttpErrorMapper::toResponse(err)` 构造 Error Envelope。
  2. **Service 签名值化**：统一返回 `fulla::common::result::Result<RespDto>`（回调期 `std::function<void(Result<RespDto>)>`，协程期 `Task<Result<RespDto>>`），彻底清除 Service 内全部 `HttpRequestPtr` 与 `newHttpJsonResponse`。
  3. **独立提交纪律**：先交“纯值化重构 PR”（行为 100% 不变，原 E2E 零修改全绿），再交对应 `*.coro.cc` 迁移 PR，同步将已完成的 Service 移出 `arch-guard` R8 豁免名单。
- **验收标准**：6 个伪 Service 的 HTTP 依赖归零；R8 豁免名单清空；原 E2E 与契约测试全绿。

---

### `AR-4`：四大胖控制器按子域拆解（“公有薄门面 + 内部子处理器”，零 `api-diff` 破坏）

**关键约束（评审修订）**：由于 `SessionController`、`UserSelfServiceController`、`TokenEndpointController`、`MfaController` 均已登记在 `tools/api-diff/api-baseline.txt` 中，**在 `v2.x` MINOR 期间不得删除或重命名这些公有控制器类**。统一采用**薄门面模式**：保留原公有控制器类与 `METHOD_LIST` 路由注册（瘦身至 ≤ 350 行），将各子域处理逻辑拆至 `libs/drogon/src/controllers/<domain>/` 下的私有内部子处理器/协调器（不暴露在 `include/` 中），同步下沉 ORM 到既有仓储端口。

**与路线图 `DR-0.3` / `CR-2.4` 名单守卫的先后顺序（v1.2 明确）**：对上述 4 个胖控制器，**必须先合并 `AR-4` 内部拆解 PR（仍为回调，零行为变更），拆完后再把私有 Handler 登记进 `DR-0.3` 迁移清单并交 `*.coro.cc` 协程迁移 PR**，避免清单冻结行数与 `trampoline` 挂载点反复冲突。

#### 4.1 `UserSelfServiceController.cc`（2,454 行 / 16 路由 / 21 `Mapper`）— W1 拆解

| 私有内部子处理器（`libs/drogon/src/controllers/selfservice/`） | 承接原路由 | 复用/扩展的既有 Service 与 Repository |
|---|---|---|
| `ProfileHandler.cc` | `GET/DELETE /api/me`, `PATCH /api/me/profile`, `PUT /api/me/password`, `GET/PUT /api/me/profile/custom-attributes`, `GET /api/me/export` | 扩展既有 `IUserRepository` + 新增 `UserSelfService` |
| `UserSessionsHandler.cc` | `GET /api/me/sessions`, `DELETE /api/me/sessions/{sessionId}`, `DELETE /api/me/sessions` | 复用既有 `ISessionStore` |
| `AuthorizedAppsHandler.cc` | `GET /api/me/authorized-apps`, `DELETE /api/me/authorized-apps/{clientId}` | 复用既有 `IConsentRepository` + `ITokenRepository` |
| `SocialLinksHandler.cc` | `/api/me/social/links*`（4 条路由） | 直接委托既有 `SocialLinkService`（Domain 层） |

#### 4.2 `SessionController.cc`（3,778 行 / 9 路由 / 7 `Mapper`）— W3 分片拆解

| 私有内部子处理器（`libs/drogon/src/controllers/session/`） | 承接原路由 | 复用/扩展的既有 Service 与 Repository |
|---|---|---|
| `PasswordLoginHandler.cc` | `GET /login`, `POST /oauth2/login`, `POST /oauth2/password/change` | 复用既有 `AuthService` + `IUserRepository` + `ISessionStore` |
| `ConsentHandler.cc` | `POST /oauth2/consent` | 直接委托既有 `AuthorizationService`（Domain 层） |
| `EndSessionHandler.cc` | `POST /oauth2/logout`, `GET/POST /oauth2/end_session` | 抽离 `LogoutOrchestrationService`（会话撤销 + Backchannel Logout） |
| `RegistrationHandler.cc` | `POST /api/register`, `GET /api/register/info` | 复用既有 `IUserRepository` + 抽离 `RegistrationService` |

#### 4.3 `TokenEndpointController.cc`（3,583 行 / 4 路由）— W2 热路径拆解

- 公有 `TokenEndpointController` 瘦身至 ≤ 450 行，仅做入参解析、客户端认证上下文提取与按 `grant_type` 分派。
- 在 `libs/drogon/src/controllers/token/` 拆为 4 个私有 Grant Adapter：`AuthCodeGrantAdapter.cc`、`RefreshTokenGrantAdapter.cc`、`ClientCredentialsGrantAdapter.cc`、`TokenExchangeGrantAdapter.cc`，均委托既有 `TokenService` / `TokenExchangeService`；4 处裸 SQL 与 1 处 `Mapper<T>` 下沉至既有 `ITokenRepository` / `IClientRepository`，并严格过 W2 两臂背靠背 ≥ 95% 门禁。

#### 4.4 `MfaController.cc`（1,624 行 / 4 路由 / 10 `Mapper`）— W3 拆解

- `MfaController` 瘦身至 ≤ 350 行；10 处 `Mapper<T>` 全部下沉至**既有 `IMfaRepository`**（`libs/identity/include/fulla/identity/IMfaRepository.h`）及其 Postgres 实现，业务逻辑收口至既有 `MfaService`。

---

### `AR-5`：数据访问下沉与 `storage-postgres` 边界回归

- **目标**：随 W1–W4 将 `libs/drogon/src`（实测 201 处 `Mapper<T>` / 35 处裸 SQL）与 `apps/server/src`（69 处 `Mapper<T>` / 12 处裸 SQL）逐步清零。
- **四项工程纪律**：
  1. **优先扩展既有仓储端口，不重复造接口**：
     - 优先扩展 `libs/identity` 已有的 `IUserRepository`、`IMfaRepository`、`IRoleRepository`、`ISessionStore` 与 `libs/oauth2` 已有的 `IClientRepository`、`IConsentRepository`、`ITokenRepository`。
     - 仅为当前确实缺失的聚合新增接口：`IScopeRepository`、`IOrganizationRepository`、`IApplicationRepository`、`IAdminAuditQueryRepository`。
     - `apps/server/src/bootstrap/AdminBootstrapper.cc` 的 7 处 `Mapper<T>` 复用 `IUserRepository` + `IRoleRepository` 即可归零。
  2. **对齐路线图 D3 / `CR-3.9` 的非虚 inline `*Coro()` 纪律（v1.2 新增）**：所有新增或扩展的仓储端口方法**只定义回调虚函数 + 头文件非虚 inline `*Coro()` 薄壳（经 `CR-3.2` 的 `await_cb`）**，严禁将 `*Coro()` 声明为 `virtual`，继续禁用 `CoroMapper<T>`。
  3. **事务边界收敛进 Repository**：禁止在请求路径的 Controller / Application Service 中直接调用 `db->newTransaction()` / `newTransactionAsync()`（顺带根治 `ClientManagementService.cc:1485` 的同步 `newTransaction()` 阻塞问题；`apps/server/src/SchemaManager.cc:206` 属于启动期 DDL，明确豁免）；多表原子写入封装为 Repository 聚合方法。
  4. **棘轮同步收紧**：每个下沉 PR 必须在同一提交中同步下调 `arch_guard.py` 里的 `R4` / `R4b` / `R4c` 常量，确保进度不可逆。

---

### `AR-6`：`apps/server` 业务域回迁 `libs/`（终态瘦身）

- **目标时机**：**`v2.x` 滚动收尾**（在 `AR-3` 完成去 HTTP 化、`AR-5` 完成 `Mapper<T>` 下沉之后）。
- **迁移清单**：
  - `apps/server/src/organization/`（含 `OrgMemberService.cc`、`OrganizationService.cc`，共 4,153 行）→ 迁入 `libs/identity`（`organization/` 子域）或独立 `libs/tenancy`。
  - `apps/server/src/openplatform/`（含 `ApplicationService.cc`，共 2,070 行）→ 迁入 `libs/oauth2` 或 `libs/identity`。
- **终态**：`apps/server` 仅保留 `main.cc` 与 `bootstrap/*`（总计 < 4,000 行、0 处 `Mapper<T>`、0 处裸 SQL），彻底实现“可执行产品仅做装配、可复用业务全沉淀在 `libs/`”。

---

## 4. 与升级路线图（v1.10）的排期对齐矩阵

| 路线图阶段 | 版本锚点 | 同步落地的架构重构包 | 协同价值 |
|---|---|---|---|
| **Stage 1（DR-1x）** | `v1.10.0`（MINOR，C++17） | **`AR-1`**（`arch-guard` R4b=201 / R4c=35+12 / R8 棘轮） | 零业务风险止血，不干扰 1.9.14 性能归因与安全快发 |
| **Stage 2（CR-2x）** | `v2.0.0-alpha.N / rc.N → v2.0.0`（MAJOR，C++20） | **`AR-2a`**（清 `OAuth2Plugin` 4 处 `Mapper` + 新增 4 个 Context，ADDITIVE）+ **`AR-3` 公共头切换**（可选；若未赶上则走旧头转发壳不阻塞发版） | 不阻塞 `v2.0.0` C++20 升版，保持归因干净 |
| **Stage 3 — W1** | `v2.0.0` → `v2.x` | **`AR-2b`**（二阶段 Context 注入迁移 + `IdentityAssembly` 拆 4 + 清零后加 `[[deprecated]]`）+ **`AR-3`**（Admin 实现）+ **`AR-4.1`**（`UserSelfServiceController` 先拆再迁）+ **`AR-5`** | 值化重构与协程双态共享合一，零 `api-diff` 破坏 |
| **Stage 3 — W2** | `v2.x` | **`AR-4.3`**（`TokenEndpointController` 先按 Grant Type 拆解再迁）+ **`AR-5`** | 拆细后逐 Grant Type 做 ≥ 95% 热路径两臂 A/B，定位瓶颈更精准 |
| **Stage 3 — W3** | `v2.x` | **`AR-4.2`**（`SessionController` 先拆 4 再迁）+ **`AR-4.4`**（`MfaController`）+ **`AR-3`**（Org/OpenPlatform 值化） | 把 3,778 行巨无霸切成 ≤ 500 行/PR 的可控单元，零 `api-diff` 破坏 |
| **Stage 3 — W4 / 收尾** | `v2.x` | **`AR-5` 清零** + **`AR-6`**（`apps/server` 业务域回迁 `libs/`） | 全站分层归位，`R4` / `R4b` / `R4c` 全部归零 |

---

## 5. SDK 契约与 `api-diff` 兼容性策略

1. **四大控制器零 BREAKING（薄门面原则）**：`AR-4` 不删除/重命名 `api-baseline.txt` 中的公有控制器类，仅把实现委托给 `libs/drogon/src/controllers/<domain>/` 私有文件；URL、HTTP Method、Filter 链与错误码 100% 不变，每 PR 过 `oasdiff`、`api-diff` 与端点脚本。
2. **`OAuth2Plugin.h` 平滑演进**：`AR-2` 新增 4 个 `Context` 访问器属于 ADDITIVE；原 27+ 个 `getXxx()` 保留为 1 行内联转发加 `[[deprecated]]`，确保 `examples/full-stack-host` 及第三方嵌入方无缝升级 `v2.0.0`。
3. **Admin 伪 Service 头文件处理**：`UserAdminService.h`、`ClientManagementService.h`、`RoleScopeAdminService.h` 的去 HTTP 化签名变更集中在 `v2.0.0`（MAJOR）冻结前随 `api-baseline.txt` 一次性切换；若某项未赶上 `v2.0.0`，则采用新增内部值化类 + 旧头保留薄转发壳的零破坏策略。

---

## 6. 验收指标与风险控制

### 量化终态指标（统一采用 `arch_guard.py` 去注释口径）

| 指标 | 当前实测（`ae3d2979`） | 阶段目标（`v2.0.0`） | 终态目标（`v2.x` 收尾） |
|---|---:|---:|---:|
| `libs/drogon/src` 直连 `Mapper<T>`（R4b） | 201 | ≤ 195（清 `OAuth2Plugin` 4 处） | **0** |
| `apps/server/src` 直连 `Mapper<T>`（R4） | 69 | ≤ 62（清 `AdminBootstrapper`） | **0** |
| 上层裸 `execSqlAsync`（R4c） | 47（35 + 12） | ≤ 35 | **0** |
| 伪 Service 数量（R8） | 6 | ≤ 3 | **0** |
| 单手写 `.cc` 最大行数 | 3,801 | ≤ 2,500 | **≤ 800** |
| `OAuth2Plugin.cc` 行数 / `Mapper<T>` | 2,259 / 4 | **≤ 800 / 0** | ≤ 600 / 0 |
| `apps/server` 总代码行数 | 12,391+ | ≤ 10,000 | **< 4,000** |

### 关键风险与兜底

- **风险 1（`CMakeLists.txt` 特性开关遗漏，如 `WITH_SOCIAL=OFF`）**：`AR-4` 新增 `src/controllers/<domain>/*.cc` 子文件时，同步核对 `libs/drogon/CMakeLists.txt` 的精确文件排除列表，并通过 `feature-matrix` CI 腿兜底。
- **风险 2（`AR-3` 值化重构引入行为微差）**：每个值化重构 PR 严格做到“只搬运、不改业务分支”，复用既有 `fulla::common::result::Result<T>` 与统一 `HttpErrorMapper`，并跑通全量 E2E 与错误码×8 单测。
- **风险 3（单人带宽膨胀）**：严格执行“按波顺手拆、不提前大爆炸”——即使在任意 `v2.x` 版本暂停推进，已完成的拆解与 `arch-guard` 棘轮均已独立交付且处于稳定态。

---

*修订 1（2026-12-19，v1.1 代码实证评审定稿）：对照 `voidvec/fulla` 源码完成全面评审并修正 6 项关键事实与设计：① 改用既有 `libs/common/include/fulla/common/result/Result.h`（`fulla::common::result::Result<T>`），撤回重复造轮子的 `ServiceResult`；② 对照 `tools/api-diff/api-baseline.txt` 发现四大控制器均在 SDK 公共基线内，将 `AR-4` 改为“公有薄门面 + `src/controllers/<domain>/` 私有子处理器”模式，确保 `v2.x` 零 `api-diff` 破坏；③ 按 `arch_guard.py` 去注释口径校准精确基线（R4=`69`、R4b=`192`、R4c=`34+12=46`）并补入遗漏的 `OrganizationService.cc`（19）与 `AdminBootstrapper.cc`（7）；④ 对齐既有仓储端口（`IMfaRepository`、`IUserRepository`、`IRoleRepository`、`ISessionStore`、`IConsentRepository`、`ITokenRepository`、`IClientRepository`），避免重复建接口；⑤ 明确利用既有 `HttpController<T, false>` + `ControllerRegistration.cc::registerAllControllers()` 落地 `AR-2` 构造注入；⑥ 补齐 `WITH_SOCIAL=OFF` 等特性矩阵排除风险。*
*修订 2（2026-12-22，v1.2 跨路线图联合评审定稿）：对照 `master @ 36544379` 与路线图 v1.9 修正 7 项问题：① `AR-2` 改由 `wireControllerPluginDependencies()` 做二阶段 Context 注入（与 `clearControllerPluginDependencies()` 配套），修正构造期插件未初始化的时序冲突；② `AR-2` 拆为 `AR-2a`（`v2.0.0` 清 4 处 `Mapper` + 新增 4 个 Context）与 `AR-2b`（`v2.x` 清零 318 处调用后再加 `[[deprecated]]` 并拆分 `IdentityAssembly.cc`），避免打爆 `-Werror` 与过载 `v2.0.0`；③ `AR-3` 明确不阻塞 `v2.0.0`（未赶上则走旧头转发壳）；④ 写死 `AR-4` 先于 `DR-0.3` 登记与 `*.coro.cc` 迁移的先后顺序；⑤ `AR-5` 补齐“只定义回调虚函数 + 头文件非虚 inline `*Coro()` 包装”纪律（对齐路线图 D3 / `CR-3.9`）；⑥ 刷新 `libs/drogon/src` `Mapper<T>` 实测基线（192 → 201），`AR-1` 落地时以当期实测为准；⑦ 修正 `ClientManagementService.cc:1485` 同步事务行号并明示豁免 `SchemaManager.cc:206` 启动期 DDL。*
*修订 3（2026-12-24，v1.3 最新主干实证同步）：对照 `master @ ae3d2979` 与路线图 v1.10 同步：① 因 `v1.9.0` 已发布，Stage 1 / `AR-1` 版本锚点统一顺延至 `v1.10.0`，`v2.0.0` 纳入预发布通道；② 校准 `arch_guard.py` 实测基线：`libs/drogon/src` 裸 `execSqlAsync`（R4c）由 `34` 升至 `35`（上层总计 `47`）；③ 同步热点文件最新规模（`IdentityAssembly.cc` 2,283 行、`ClientManagementService.cc` 1,649 行 / 22 `Mapper`、`OAuth2Plugin.cc` 2,259 行、`TokenEndpointController.cc` 3,583 行 / 7 行 `api-baseline`）。*
