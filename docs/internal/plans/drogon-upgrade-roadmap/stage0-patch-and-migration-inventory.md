# Stage 0 — 上游补丁依赖核验 & DR-0.3 全量迁移清单草案

> **基线**：`voidvec/fulla` `master @ d8b82965`（2026-12-21）
> **上游状态**：`drogonframework/drogon` 最新稳定 release 仍为 **`v1.9.14`**（2026-10-12），尚未发布 `v1.9.15`。
> **状态（2026-12-30 复核）**：**两节结论均已落地，本文冻结为 Stage 0 的工作记录。** §一（补丁依赖核验）的结论已进入 v1.10.0：`tools/conan/drogon/patches/` 交付 `0001-2640` → `0005-2665-http-framing-backport` 五个补丁（其后又追加 `0000-2634`、`0006`–`0008`），"无需升格 `#2659`"的判定记于 `tools/conan/drogon/README.md` 的补丁表；§二（Top 25 热点草案）已被 DR-0.3 交付的机器可读清单 `tools/migration-inventory/coroutine-migration-inventory.json`（80 个多步编排单元）取代，不再维护。保留理由：上游发布 v1.9.15+ 时重基补丁需复用 §一 的依赖推理；GitHub [#494](https://github.com/voidvec/fulla/issues/494) 及 DR 系列工作包 issue 以本文为 Source plan。

---

## 一、Stage 1 本地补丁配方核验（`#2630` / `#2645` / `#2640` / `#2646` / `#2665` vs `#2659`）

| Commit | PR | 触碰核心源码文件 | 重叠 / 依赖判定 |
|---|---|---|---|
| `50746249` | `#2640` | `lib/inc/drogon/utils/coroutine.h` | **完全独立**，可最先干净 apply |
| `3c068bd8` | `#2630` | `HttpRequest.h`, `HttpResponse.h`, `HttpRequestImpl.h`, `HttpResponseImpl.h`, `HttpUtils.{h,cc}` | 与 `#2645` 重叠，按时间顺序 `#2630` → `#2645` |
| `045e02e8` | `#2645` | `HttpRequestImpl.{h,cc}`, `HttpResponseImpl.{h,cc}`, `HttpUtils.{h,cc}` | 依赖 `#2630` 上下文 |
| `20f689e6` | `#2646` | `HttpRequestParser.cc` | 与 `#2659`/`#2665` 同改 `HttpRequestParser.cc`，须在它们之前按时间顺序核验 |
| `33f7b0eb` | `#2659` | 42 文件（含 `HttpRequestImpl.cc`, `HttpRequestParser.cc`, `HttpResponseImpl.cc`, `HttpResponseParser.cc`, `HttpUtils.{h,cc}`, `lib/src/utils/ParsingUtils.h`） | **高度重叠前置项**：与 `#2665` 共同触碰 7 个核心文件 |
| `57116128` | `#2665` | `HttpClientImpl.cc`, `HttpRequestImpl.cc`, `HttpRequestParser.cc`, `HttpResponseImpl.cc`, `HttpResponseParser.cc`, `HttpUtils.{h,cc}` | **必须核验对 `#2659` 的 hunk 依赖**：若引用 `ParsingUtils.h` 或变更后的签名，需将 `#2659` 的 HTTP parser 子集一并升格为 Stage 1 前置补丁 |

**2026-12-24 实测结论（已闭环）**：
- 上游 `drogonframework/drogon` 仍停留在 `v1.9.14`（无 `v1.9.15` tag）。
- 在全新 `v1.9.14`（`3aae769`）上按序实测：`#2640`（`50746249`）、`#2630`（`3c068bd8`）、`#2645`（`045e02e8`）、`#2646`（`20f689e6`）四个补丁 **100% 干净 apply**。
- `#2665`（`57116128`）直接 apply 冲突于 6 个文件，但经逐行源码核验确认其**不依赖 `#2659` 的 `ParsingUtils.h` 或新增安全框架代码**，冲突仅因 `#2659` 重构了内部 `addHeader` 签名（`void` → `bool(string_view)`）及周边上下文。无需升格 `#2659`（42 文件）；已基于 `v1.9.14 + 4 patches` 生成干净的 `0005-2665-http-framing-backport.patch`（完整保留 RFC 9112 §5.1/§6.3/§7.1 framing 加固、`parseContentLength`、1xx 跳过、重复 CL 拒绝与 trailer 跳过逻辑），全套 5 补丁在全新 `v1.9.14` 上重放 100% 零冲突通过（12 files changed, +347/-81）。

**最终 apply 顺序（Stage 1 `tools/conan/drogon/patches/`）**：`0001-2640` → `0002-2630` → `0003-2645` → `0004-2646` → `0005-2665-backport`。

---

## 二、DR-0.3 全量多步异步编排迁移清单草案（Top 热点，`master @ d8b82965` 去注释扫描）

共扫描出 **87 个候选 `.cc` 文件**（排除 `models/`）。前 25 大热点按波次初归如下（单 PR 非生成代码 diff ≤ 500 行，值化重构前置独立 PR）：

### W1 — 非热路径业务流（Controller / Adapter / 装配层）
- `libs/drogon/src/services/RegistrationInvitationService.cc`（568 LOC, 6 Mapper, 3 SQL, 5 sCb）— **推荐试点 1 候选之一**
- `libs/drogon/src/services/PasswordResetService.cc`（404 LOC, 4 Mapper, 4 SQL, 28 sCb）— **推荐试点 1 候选之一**
- `libs/drogon/src/services/EmailVerificationService.cc`（492 LOC, 6 Mapper, 1 SQL, 33 sCb）
- `libs/drogon/src/adapters/BackchannelLogoutNotifier.cc`（283 LOC, 3 Mapper, 15 sCb）
- `libs/drogon/src/controllers/GitHubController.cc`（669 LOC, 5 Mapper, 2 HTTP — 先按 D10 删除不可达兜底路径）
- `libs/drogon/src/controllers/GoogleController.cc`（373 LOC, 2 HTTP）
- `libs/drogon/src/controllers/WeChatController.cc`（400 LOC, 2 HTTP）
- `libs/drogon/src/admin/AuditService.cc`（647 LOC, 9 Mapper）
- `libs/drogon/src/admin/TokenManagementService.cc`（360 LOC, 7 Mapper）
- `libs/drogon/src/admin/EmailTemplateAdminService.cc`（571 LOC, 6 Mapper）
- `libs/drogon/src/admin/ClientManagementService.cc`（1,266 LOC, 15 Mapper — 顺带消除同步 `newTransaction()`）
- `libs/drogon/src/admin/RoleScopeAdminService.cc`（1,256 LOC, 23 Mapper, 2 SQL）
- `libs/drogon/src/admin/UserImportService.cc`（1,295 LOC, 5 Mapper, 1 SQL）
- `libs/drogon/src/admin/UserAdminService.cc`（2,157 LOC, 538 Deep, 29 Mapper, 3 SQL）
- `apps/server/src/openplatform/ApplicationService.cc`（1,892 LOC, 633 Deep, 24 Mapper, 2 SQL）
- `apps/server/src/organization/OrganizationService.cc`（1,111 LOC, 330 Deep, 19 Mapper, 7 SQL）
- `apps/server/src/organization/OrgMemberService.cc`（2,529 LOC, 912 Deep, 19 Mapper）
- `libs/drogon/src/controllers/UserSelfServiceController.cc`（2,454 LOC, 645 Deep, 21 Mapper, 6 SQL, 233 sCb）

### W2 — 热路径协议端点（CR-3.3 达标 ≥ 95% 且 P99 不劣化才切）
- `libs/drogon/src/controllers/TokenEndpointController.cc`（3,488 LOC, 828 Deep, 80 sCb）
- `libs/drogon/src/adapters/RedisSessionStore.cc`（807 LOC, 18 Redis）
- `libs/drogon/src/adapters/RedisSessionStateBridge.cc`（582 LOC, 8 Redis）
- `libs/drogon/src/adapters/RedisConsentChallengeStore.cc`（544 LOC, 6 Redis）
- `libs/drogon/src/adapters/RedisFailureRateLimiter.cc`（228 LOC, 3 Redis）
- `libs/drogon/src/controllers/ConsentContextController.cc`（687 LOC, 174 Deep, 39 sCb）
- `libs/drogon/src/AuthService.cc`（488 LOC, 9 Mapper, 44 sCb）

### W3 — 大文件与长尾
- `libs/drogon/src/controllers/SessionController.cc`（3,778 LOC, 753 Deep, 5 Mapper, 2 SQL, 78 sCb）
- `libs/drogon/src/controllers/MfaController.cc`（1,624 LOC, 388 Deep, 1 Mapper, 1 SQL）
- `libs/drogon/src/plugin/OAuth2Plugin.cc`（2,177 LOC, 111 Deep, 4 Mapper）
- `libs/drogon/src/services/DeviceCodeService.cc`（215 LOC, 4 Mapper, 32 sCb）
- `libs/drogon/src/authz/RolePermissionResolver.cc`（231 LOC, 3 Mapper）
- `libs/drogon/src/plugin/OAuth2CleanupService.cc`（386 LOC, 3 SQL, 1 Redis）

### W4 — Domain 层多步编排（中立 `Task<T>`，非虚 inline `*Coro()` 薄壳）
- `libs/oauth2/src/protocol/TokenService.cc`（须重跑五场景 ≥ 95% 基准门禁）
- `libs/oauth2/src/protocol/AuthorizationService.cc`
- `libs/oauth2/src/protocol/TokenExchangeService.cc`
- `libs/identity/src/SocialLinkService.cc`
- `libs/identity/src/ScimService.cc`
- `libs/identity/src/OidcUpstreamAuthService.cc`
- `libs/identity/src/WebhookDeliveryService.cc`

---

## 三、推荐试点 1 候选
- **`PasswordResetService.cc`**（404 LOC，4 Mapper + 4 SQL，在 Postgres 下真实多跳挂起，结构紧凑）或 **`RegistrationInvitationService.cc`**（568 LOC，6 Mapper + 3 SQL）。
- 试点 0 仍为 `GitHubController::login`（先按 D10 单独 PR 删掉 `gitHubAuthService_ == nullptr` 兜底路径）。
