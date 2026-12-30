# 调研：前端 Agent 接入方式（两方向）

- **日期**：2026-11-08
- **性质**：维护者过程文档（2026-12-30 起随 `docs/internal/` 入库，不进站点）
- **现状（2026-12-30 复核）**：**冻结的事实底稿**——F1–F12 / S1–S7 的 `file:line` 锚点是 2026-11-08（Drogon 1.9.13）的快照，此后经过 v1.7.0–v1.10.0 五个版本，使用前须重核；§2.1 矩阵中 RFC 8707 / RFC 8693 "均未实现"的行已失效（两者于 v1.8.0 交付，v1.9.0 又免除设备流轮询限流），设备审批仍限管理员（S5–S7）与 DCR admin-gated 的结论在 Wave 1 开工前复核。两份衍生计划仍在，本文是它们共同的事实来源。
- **衍生计划**：
  - [`plan-frontend-ai-assistant.md`](../plans/ai-productization-roadmap/ai-frontend-assistant.md)（方向一实施计划）
  - [`plan-agent-oauth-onboarding.md`](../plans/ai-productization-roadmap/ai-agent-oauth-onboarding.md)（方向二实施计划，授权侧 "2a"）
  - 方向二补充（工具侧 "2b"，fulla 自任 MCP server，2026-11-11 增补）的 `plan-mcp-server-layer` 已被官方 Wave 1 取代并随文档退役删除；仲裁记录见 [evaluation-existing-designs-2026-11.md](../designs/ai/evaluation-existing-designs-2026-11.md)
- **后续评估**：[evaluation-existing-designs-and-gaps.md](../designs/ai/evaluation-existing-designs-2026-11.md)（2026-11-12：发掘官方 v1.5.0 AI 产品化设计后的冲突仲裁与改进项——**阅读三份计划前必读**）
- **调研方法**：两路仓库事实深挖（服务端接入面 117 次工具调用 / 前端架构 89 次）+ 关键结论抽样复核 + 业界规范检索（MCP 授权规范、OAuth for agents、SSE 流式模式）。所有 file:line 以当前工作树为准。

## 0. 范围界定

"前端 agent 接入"经确认覆盖两个方向：

1. **方向一**：在 user/admin 前端门户内嵌 AI 助手（聊天 copilot）——前端侧如何接。
2. **方向二**：外部 agent（CLI / MCP 客户端 / 程序化客户端）作为 OAuth 客户端接入 fulla 授权服务器——服务端侧如何接。

两方向共用的底座事实：fulla 的 OAuth2 能力面（grant、token 形态、过滤器模型）。

---

## 1. 方向一：AI 助手嵌入前端门户

### 1.1 业界标准模式（2026）

- **后端代理是事实标准**：浏览器绝不直连 LLM 提供商（API key 不下发、CSP 收紧、审计/限流可在自控层做）；前端 POST 自家后端，后端持 key 转发。
- **流式通道选型**：`fetch + ReadableStream` 已是主流——支持 POST + JSON body + 自定义 `Authorization` 头；`EventSource` 三者皆不支持（GET-only、无 header、text-only），仅适合简单场景。Vercel AI SDK `useChat` 是 React 生态封装，Vue 生态一般直接用 fetch stream 自管理状态。

### 1.2 fulla 前端现状（决定性约束）

| # | 事实 | 证据 | 对方案的影响 |
|---|---|---|---|
| F1 | CSP `connect-src 'self'` | `frontends/user/nginx.conf:13`、`frontends/admin/nginx.conf:15` | **浏览器直连外部 LLM API 被策略禁止**——后端代理不是偏好而是唯一合规路径 |
| F2 | user 侧 HTTP 层：axios 实例，内存 access token + localStorage refresh + 单飞刷新 + 401 重放 | `frontends/user/src/services/http.ts:12-15,60-81,93-98,139-168` | AI 服务可白嫖 Bearer 注入与刷新；但 axios **不支持浏览器流式读取** |
| F3 | admin 侧拦截器挂在 auth store 的全局 axios（与 user **不同构**：sessionStorage refresh、无独立 http 模块） | `frontends/admin/src/stores/auth.ts:13-34,263-289,363-405` | 共享 AI service 只能是纯逻辑双副本；axios 封装须每 app 各写 |
| F4 | 全前端零 SSE/WebSocket/fetch-stream 用例（唯一 fetch 是 logout keepalive） | grep 证实 | 流式通道是第一例，无先例可抄 |
| F5 | 三份 nginx（user 镜像、admin 镜像、`deploy/nginx/nginx.conf` 顶层网关）均无 `proxy_buffering off`；顶层 `/api` 限流 30r/s | `frontends/user/nginx.conf:23-29`、`deploy/nginx/nginx.conf:25-26,67-75` | 默认 `proxy_buffering on` + 60s read timeout 会缓冲/掐断长流，必须补 SSE 指令；30r/s 对流式无碍 |
| F6 | vite dev proxy 覆盖 `/api`、`/oauth2`、`/health`、`/.well-known` → 127.0.0.1:5555 | `frontends/user/vite.config.ts:26-46`、admin 同 | 新端点挂 `/api` 前缀 → dev/生产/ingress 全链路零路由配置改动 |
| F7 | `components/ui/` 双副本字节一致 CI 门；语义 token 强制（禁 `red-*`/`sky-*`/`bg-white`）；暗色唯一载体 = App.vue 非 scoped style + `html[data-theme="dark"]` | `scripts/check-ui-sync.mjs:13-16`、`.claude/rules/frontend-contract.md:51-52` | 通用聊天组件进 ui kit = 双 app 同 PR 双写 + 仅用 `ui.*` i18n 子树 |
| F8 | i18n key 双 app 各自 `i18n/en.ts`+`zh-CN.ts` 双写（key parity 测试）；services/ 层禁 vue-i18n、禁 DOM（node-env vitest） | `frontends/user/src/i18n/i18nKeys.test.ts:45-52`、`frontends/user/src/services/locale.ts:4-9` | 新组件文案同 PR 四文件；SSE 解析器等纯逻辑可进 services/ 并在 node 环境测 |
| F9 | 体积预算：user main 147KB / total 385KB，admin 146KB / 410KB，+10% headroom | `scripts/check-frontend-size.mjs:29-33` | markdown/highlight 类重依赖必须懒加载或重定基线（书面理由） |
| F10 | 登录态契约：access token 只存内存；整页往返后先 `tryRestoreSession()`（user）/`ensureSessionRestored()`（admin）再判登录态 | `frontends/user/src/services/http.ts:87-90`、`frontends/user/src/pages/oauth/SocialCallbackPage.vue:55`、`.claude/rules/frontend-contract.md:19-21` | AI 助手会话复用现有 token 生命周期，禁止持久化 access token |
| F11 | 测试文件永远不跨 app 静态 import（Docker 镜像上下文只含本 app，TS2307 不可构建） | `.claude/rules/frontend-contract.md:56-57` | 共享测试代码不可行；动态 import 仅测试内可用 |
| F12 | axios 实例 `timeout: 15000` | `frontends/user/src/services/http.ts:5-9` | 长推理请求不走该实例，流式通道独立 |

### 1.3 服务端能力（流式前提）

| # | 事实 | 证据 |
|---|---|---|
| S1 | Drogon 锁定 **1.9.13** | `conan.lock:18` |
| S2 | **下游流式可用**：`HttpResponse::newAsyncStreamResponse(callback, disableKickoffTimeout)`，`stream->send()/close()`，chunked 传输 | Drogon 头文件 `HttpResponse.h:533-549`（conan 本地缓存实测） |
| S3 | **上游流式不可用**：`drogon::HttpClient` 无逐块接收回调（`sendRequest` 全量缓冲后才回调） | `HttpClient.h` grep "stream/chunk" 零命中 |
| S4 | 出站 HTTPS 已有干净接缝先例：`IOAuthHttpClient`（identity 接口）+ `DrogonOAuthHttpClient`（drogon 适配） | `libs/identity/include/fulla/identity/IOAuthHttpClient.h`、`libs/drogon/src/adapters/DrogonOAuthHttpClient.cc` |
| S5 | `/api/me/*` 路由挂 **OAuth2AuthFilter**：Bearer 认证 + **`profile` scope 闸门**（catch-all prefix 注册，非"仅 Bearer"——评审补正），**不经过** AuthorizationFilter 的 RBAC 角色闸门 | `UserSelfServiceController.h:27-44`（亲自复核）+ `apps/server/src/main.cc:321`（`registerPrefix("/api/me", profileReq)`）+ `OAuth2AuthFilter.cc:104`（scope lookup） |
| S6 | `/api/admin/*` 挂 AuthorizationFilter（scope 闸门 + 角色闸门，DEFAULT DENY） | `libs/drogon/src/filters/AuthorizationFilter.cc:226-261,330-376` |
| S7 | ResourceScopeRegistry 的 scope 闸门仅对**已注册**路径/前缀生效（lookup 无结果即跳过）；`/api/me` 已被 catch-all prefix 注册，exact 条目优先于 prefix | `AuthorizationFilter.cc:238-261`、`main.cc:321` |

**推论**（v1 架构决策的依据）：
- 上游（LLM 提供商）拿不到增量数据 → **v1 只能"伪流式"**：上游非流式调用（HttpClient 全量缓冲），下游用 `newAsyncStreamResponse` 推阶段事件（status/ping/message/error/done）。真·token 级透传需要 trantor TcpClient+TLS 自实现或 curl worker 线程，属 v2 spike。
- 新端点挂 `/api/me/ai/*` + OAuth2AuthFilter → 用户门户 token（带 `profile` scope，与全部现有 `/api/me` 端点同口径，S5 评审补正版）即可，**零 rbac_rules/config 改动**；集成测试 token 构造必须含 `profile` scope；将来要收紧再注册 exact 条目（exact 优先于 prefix，S7）。

### 1.4 方向一结论

唯一合规架构 = **fulla-backend 新增 `/api/me/ai/chat` 代理端点（持 key、Bearer 认证、异步出站）+ 前端 fetch+ReadableStream 消费 SSE + 三份 nginx 补流式指令**。会话、错误处理、i18n、组件全部复用现有契约。详见实施计划一。

---

## 2. 方向二：Agent 作为 OAuth 客户端接入 fulla

### 2.1 接入面矩阵（实测）

| Agent 场景 | 推荐方式 | 支持度 | 关键事实 |
|---|---|---|---|
| 有浏览器面（可弹授权页） | `authorization_code` + PKCE | ✅ 完整 | S256-only（`plain` 无条件拒，`AuthorizationEndpointController.cc:405-447`）；PUBLIC 客户端 PKCE 强制（默认 `require_pkce_for_public=true`）；redirect_uri 精确匹配；Python/Go/TS SDK 均有 `AuthorizationCodeFlow`（含 PKCE）；MFA/consent 自动走完；参考实现 `examples/nextjs-demo`（PKCE + httpOnly cookie，token 不落浏览器） |
| 无头 CLI / agent | `device_code`（RFC 8628） | ✅ 可用，⚠️ UX 特殊 | 端点齐全：`POST /oauth2/device_authorization`（user_code 8 位去歧义字符集、device_code 600s、间隔 5s、`slow_down` 递增 +5s）；轮询在 `/oauth2/token`。**但 `/oauth2/device/approve` 挂 AuthorizationFilter 且 rbac 规则 `/oauth2/device/approve: ["admin"]`（`config.json:221-223`）——批准者是 admin，不是 RFC 期望的"用户本人"**；三个 SDK 均无 device flow 辅助 |
| 后台服务（M2M，无用户） | `client_credentials` | ✅ 可用，注意边界 | 仅 CONFIDENTIAL；`sub = client:<client_id>`；**无 refresh token**；**不能调 `/api/admin/*`**（角色闸门查 `client:` subject 得空角色 → DENY，`AuthorizationFilter.cc:226-230` + `PostgresIdentityRepository.cc:740-753`） |
| 代表用户调 API（委托链） | RFC 8693 / CIBA | ❌ 均未实现 | grant 分发仅 4 种（`TokenEndpointController.cc:1108-1987`），else 分支报错文案穷尽全部支持类型 |

通用事实：access token 是 **opaque**（仅 id_token 是 JWT/RS256，JWKS 发布于 `/.well-known/jwks.json`）；refresh 每次轮换 + reuse 检测 + 家族吊销；token 端点限流 30 次失败/60s（`(ip, client_id)` 分桶）；RFC 8414 + OIDC discovery 完整；introspect/revoke 用客户端凭证认证（非 Bearer）。

### 2.2 动态注册（RFC 7591）现状

- `POST /oauth2/register` 存在且 discovery 广播，**但 admin-gated**（挂 AuthorizationFilter，头文件注释 "Requires Bearer token with admin role"，`ClientRegistrationController.h:19,26-31`）。
- **无 initial_access_token 机制**（实现 grep 为空）——即只有"管理员注册"形态，无"开放/受保护注册"。

### 2.3 与 MCP 授权规范（2026）的对齐度

MCP 已把远程 agent 接入标准化为 OAuth 2.1 资源服务器模型（MCP server = RS，fulla 可充任 AS）：

| MCP 客户端期望 | fulla 现状 | 结论 |
|---|---|---|
| OAuth 2.1 + 全客户端强制 PKCE (S256) | S256-only、PUBLIC 强制 | ✅ 满足（比规范更严） |
| RFC 8414 AS 元数据发现 | `/.well-known/oauth-authorization-server` | ✅ |
| RFC 7591 动态注册（开放或 initial token） | 仅 admin-gated | ⚠️ first-party agent 可 admin 预注册绕过；开放生态需补 initial-token 注册 |
| RFC 9728 受保护资源元数据 | AS 视角不适用；**但 2b（fulla 自任 MCP server/RS）下转为 MUST 义务**（MCP 授权规范要求 RS 实现它做 AS 发现）——见 plan-mcp-server-layer.md（已随 2026-12-30 文档退役删除） AD-4 | ⚠️ 2b 时需实现 |
| RFC 8707 resource indicators（token 绑定资源） | `resource` 参数 grep 零命中 | ❌ 靠 scope 体系（ResourceScopeRegistry）近似 |
| DPoP / mTLS bound token | grep 零命中 | ❌（Bearer only） |

**结论**：fulla **今天就能胜任 first-party agent 的 AS**（admin 预注册 + 三条 grant 路）；面向第三方 MCP 客户端开放的差距按优先级：① RFC 7591 initial-token 注册 → ② device flow 用户自助批准（对齐 RFC 8628 §3.3）→ ③ SDK device 辅助 → ④ 可选 8707/8693。

### 2.4 交叉发现（调研副产品，疑似文档 bug）

`clients/ts/README.md` 有 `m2m.authedFetch('.../api/admin/tokens')` 示例，与服务端行为**矛盾**（client_credentials token 调 `/api/admin/*` 会被角色闸门 403）。接入文档/用户会被误导，计划二 Phase 0 修复。

---

## 3. 推荐路线（两方向合并）

1. **P0 立即可用（零协议改动）**：first-party agent 接入——浏览器类走 SDK `AuthorizationCodeFlow`，CLI 类走 device flow（批准页暂借 admin console `/admin/devices`），M2M 走 client_credentials（避免 admin API）。运营侧只需 admin 预注册 client + 接入指南。
2. **P1 方向一**：后端 `/api/me/ai/chat` 代理 + fetch 流式 + nginx SSE——前端门户 AI 助手 v1（伪流式）。
3. **P2 方向二**：device 用户自助批准（`/api/me/device/approve` + user 门户 `/device` 页）→ RFC 7591 initial-token 开放注册 → SDK device 辅助；**工具侧（2b，fulla 自任 MCP server）独立成第三份计划**——v1 只读工具、进程内 JSON-RPC、RFC 9728，可先行（见 plan-mcp-server-layer.md（已随 2026-12-30 文档退役删除））。
4. **远期可选**：真·token 级透传流（trantor TcpClient TLS spike）；RFC 8707 / 8693 / CIBA 按真实委托需求评估。

## 4. 参考来源（业界部分）

- [MCP Authorization Specification](https://spec.modelcontextprotocol.io/specification/authorization)
- [Aembit: MCP OAuth 2.1, PKCE and Agent Identity](https://aembit.io/blog/mcp-oauth-2-1-pkce-and-the-future-of-ai-authorization)
- [Authzed: MCP and OAuth 2.1 Authentication](https://authzed.com/learn/mcp-oauth-2-1-authentication)
- [Solo.io: MCP Authorization The Hard Way](https://www.solo.io/blog/part-two-mcp-authorization-the-hard-way)
- [RFC 8693 OAuth 2.0 Token Exchange](https://datatracker.ietf.org/doc/html/rfc8693)
- [SSE vs ReadableStream vs Vercel AI SDK](https://medium.com/@arifdewi/streaming-ai-responses-sse-vs-readablestream-vs-vercel-ai-sdk-8bde9db53c03)
- [Streaming LLM Responses in TypeScript](https://dev.to/thegdsks/streaming-llm-responses-in-typescript-sse-readablestream-and-the-react-19-usechat-hook-36la)
