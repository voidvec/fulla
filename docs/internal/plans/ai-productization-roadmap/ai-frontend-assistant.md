# 实施计划一：前端门户 AI 助手（v1）

- **日期**：2026-11-08　**状态**：草案（**已按 2026-11-12 安全评估修订**：AD-2 升级为 exact scope 闸门、风险表补 PII 出境——见 [evaluation-existing-designs-and-gaps.md](../../designs/ai/evaluation-existing-designs-2026-11.md) §3A-3）
- **现状（2026-12-30 复核）**：原先阻塞本计划的 **AI-H1 已于 2026-12-21 裁定**（[#438](https://github.com/voidvec/fulla/issues/438) 已关）："无嵌入式 AI"放宽，Wave 4 定为 **Admin Console 优先**的 AI 助手（Fulla 文档上下文 + 只读诊断工具，复用 `fulla-mcp` 的只读契约），登记在 [#443](https://github.com/voidvec/fulla/issues/443)，排在 Wave 1 与 Wave 2b 之后，尚无工作包 issue。本文是**门户侧**助手草案，因此降级为 Wave 4 的**设计输入**（AD-1…AD-8 / T1–T12 与安全评估仍可复用），不再是待裁定的竞争方案；实施以 Admin Console 优先的口径重写。迁移号"下一空号 V047"已漂移，下一个空号是 **`V058`**。
- **上游调研**：[`research-agent-integration.md`](../../audits/agent-integration-research-2026-11.md) §1（事实编号 F1-F12 / S1-S7 引用自该文档）
- **适用规则**：`.claude/rules/frontend-contract.md`、`.claude/rules/sync-points.md`、`.claude/rules/dev-workflow.md`、`.claude/rules/async-cpp-gotchas.md`（涉及异步代码时先读 `.claude/rules/db-operations.md`；本计划 v1 无 DB 代码）

## 1. 目标 / 非目标

**目标（v1）**
- user 门户获得浮动 AI 助手（问答聊天），流式体验（阶段事件 + 全量文本 + 前端打字机渲染）。
- LLM API key 只存在于服务端（env 注入），浏览器零接触。
- 复用现有 OAuth 登录态与 token 生命周期，不新增会话机制。

**非目标（v1，明确排除）**
- token 级真·透传流（上游 HttpClient 无增量接收，S3 —— 留 v2 spike，§6）。
- 会话历史持久化（DB）、RAG/工具调用、admin 门户接入（组件设计须可迁移，但 v1 只上 user 门户）。
- 多模态（图片/文件上传）。

## 2. 架构决策

| # | 决策 | 依据 | 备选与否决理由 |
|---|---|---|---|
| AD-1 | **后端代理**：fulla-backend 新增 `POST /api/me/ai/chat`，持 key 转发 LLM | CSP `connect-src 'self'`（F1）+ key 安全；业界标准 | 浏览器直连 LLM：违反 CSP，需放开 CSP 且 key 下发，否决 |
| AD-2 | 端点挂 **`/api/me/ai/chat`** + `OAuth2AuthFilter` + **专属 exact scope `ai:chat`**（2026-11-12 修订：不用 catch-all `profile`） | S5/S7：catch-all 会让**所有登录用户**可触发 LLM 成本（安全评估 R11）——initApiDocs 声明 `requiredScopes={"ai:chat"}` 生成 exact 条目（exact 优先于 prefix），rbac_rules/5 份 config 仍零改动；scope 种子走幂等迁移（V047 起）（`INSERT ... ON CONFLICT DO NOTHING`，含 description_zh——对齐官方 Wave 2a 的编号纪律（**下一空号 V047**，2026-11-29 复核）与 `migration_check --update-baseline` 义务）；集成测试 token 必须含 `ai:chat`；F6：`/api` 前缀全链路路由零配置 | 沿用 catch-all `profile`：零迁移但成本闸门缺失，否决；`/api/admin/ai/*`：admin 限定无必要；独立 `/api/ai` 前缀：需动 registry + rbac，收益为零 |
| AD-3 | **v1 伪流式**：上游非流式调用（`drogon::HttpClient`，全量缓冲），下游 `newAsyncStreamResponse` 推 SSE 事件 | S3：上游无逐块接收；S2：下游流式可用 | 真·透传：需 trantor TcpClient+TLS 自实现 HTTP 客户端或 curl worker 线程，v2 spike（§6） |
| AD-4 | SSE 事件协议：`status`（accepted/calling）→ `ping`（心跳，5s）→ `message`（全量文本）→ `done` / `error` | 心跳防 nginx/trantor 空闲超时掐连接（F5）；POST+Authorization 头 → 必须 fetch 而非 EventSource（F2/F4） | WebSocket：双向能力浪费，nginx/后端改动更大，否决 |
| AD-5 | LLM 客户端做成 **OpenAI-compatible** 配置（`base_url` + `model` + `api_key_env`），接口 `IAiChatClient` 镜像 `IOAuthHttpClient` 接缝模式 | S4 先例；OpenAI-compatible 一套覆盖 DeepSeek/GLM/Qwen/OpenAI 等主流提供商 | 绑死单一 provider SDK：C++ 无官方 SDK，且耦合过深 |
| AD-6 | **v1 无状态**：不落库，历史仅存组件内存（页面刷新即清） | 避开 DB 三件套/迁移/PII 存储；门户助手场景可接受 | 历史持久化：v2 需 schema + 迁移 + PII 评估，明确排除 |
| AD-7 | 前端组件 **先单 app（user）**，放 `src/components/ai/`（不进 `components/ui/`） | F7：ui/ 是双副本字节同步 CI 门；v1 单 app 放 shared/ui 会立刻触发双写义务；后续 admin 接入时再提升进 ui/ 双副本 | 直接进 ui/：强制同 PR 双写两 app，v1 范围膨胀 |
| AD-8 | 配置默认 **disabled**（`custom_config.ai.enabled=false`），key 从 env `FULLA_AI_API_KEY` 注入，**绝不写入 config 文件**（入库） | 部署安全默认；config*.json 全部入库 | key 进 config：泄漏面，否决 |

## 3. 后端工作分解（libs/drogon + apps/server）

### T1 配置（`apps/server/config/*.json` ×5 + OAuth2Plugin 读取）

- `custom_config.ai`：`{ enabled, base_url, model, api_key_env("FULLA_AI_API_KEY"), timeout_ms(120000), max_prompt_chars(8000), max_history_turns(10), system_prompt, request_timeout_ms… }`。
- 5 份 config（config.json / dev / prod / ci / bench）全部补齐该节（默认 disabled；dev 可给示例值）——沿用现有 custom_config 结构演进先例（如 `device_authorization`）。
- 配置读取点：对照 `device_authorization.verification_uri` 的 `app().getCustomConfig()` 读取方式（先例在 `DeviceAuthController.cc:84-109`，**不在 OAuth2Plugin**——评审修正）；无 `ai` 节即视为 disabled（full-stack-host 等宿主零配置安全兜底，disabled 时不构造出站 client）。
- **注意**：`ai.enabled=false` 时返回 **503 + `AI_DISABLED`**（不选 404——路由已注册，404 与 golden `route_manifest.txt` 的路由清单语义矛盾，评审修正），路由仍注册（避免条件路由引入装配复杂度）。

### T2 LLM 客户端接缝（新文件，libs/drogon/src/ai/ 或 adapters/ 旁）

- `IAiChatClient`（纯虚接口：`virtual void complete(ChatRequest, std::function<void(Result<ChatResponse>)>) = 0`，async callback 风格）。
- `DrogonAiChatClient`：`drogon::HttpClient::newHttpClient(base_url)` → POST `/chat/completions`（`stream:false`），Bearer = env key；`sendRequest` 带显式 timeout（默认 120s，覆盖慢推理）。
- **异步规范**：callback 按值捕获、`std::make_shared` 包裹回调句柄、不捕 `[&]`；参照 `.claude/rules/db-operations.md` 的 Callback 生命周期条款与 `TokenEndpointController.cc` 现行写法（controller 层 `[this]` 允许——Drogon 单例，见根 AGENTS.md 说明）。

### T3 Controller（`libs/drogon/src/controllers/AiChatController.cc` + 头文件）

- `POST /api/me/ai/chat`，METHOD_LIST 挂 `OAuth2AuthFilter`（对照 `UserSelfServiceController.h:27-32` 写法）。
- 请求体（JSON）：`{ messages: [{role, content}] }`；校验长度/轮数上限（T1 配置），超限 400。
- 流程：
  1. 校验 enabled → 否则按 T4 错误码拒绝；
  2. `HttpResponse::newAsyncStreamResponse(..., /*disableKickoffTimeout=*/true)`（S2）；
  3. 立即 `stream->send("event: status\ndata: calling\n\n")`，`EventLoop::runEvery(5s)` 发 `event: ping`（连接关闭时取消定时器）；
  4. 并发出站 `IAiChatClient::complete`（T2）；成功 → `event: message`（JSON 包 `content`）+ `event: done` + `stream->close()`；失败 → `event: error`（错误码）+ close。
- **限流**：复用 `libs/common/.../RateLimiter.h` 滑动窗口（按 `(ip, sub)` 分桶，默认 10 次/60s——LLM 成本远高于 token 端点，独立更紧的额度；仅失败计数语义不适用，这里成功也计数，直接实例化独立限流器而非复用 token 端点实例）。
- **abort 语义**：客户端断开时 stream send 返回 false → 取消 ping 定时器；出站请求无法取消（HttpClient 无取消），接受（成本可控：max_tokens 上限）。
- **路由注册（AutoCreation=false 硬性步骤，两份 AGENTS.md 要求，评审补）**：`ControllerRegistration.cc` 的 `registerAllControllers()` 手动注册 AiChatController + `apps/server/src/main.cc` 显式调用 `initApiDocs()`——漏掉 = 路由不存在，集成测试才暴露。
- 实施注意：`newAsyncStreamResponse` 的回调在连接层触发，status 首发、ping 定时器注册（`EventLoop::runEvery`，连接关闭时 `invalidateTimer`）、出站调用均应从 stream 回调内启动。

### T4 错误码（如新增，8 处同步）

v1 尽量**复用**现有码（`VALIDATION_MISSING_REQUIRED_FIELD`、`VALIDATION_INVALID_INPUT`、限流用 **`VALIDATION_RATE_LIMITED`**（ErrorCatalog.cc:238）——无 `RATE_LIMIT_EXCEEDED`，评审修正）。确需新增仅两个：`AI_DISABLED`、`AI_UPSTREAM_ERROR`。

**新增即触发 sync-points.md 错误码 8 处同步**：①ErrorCatalog.cc 条目 + `std::array` 尺寸字面量 ②ErrorCatalogRegressionTest 总数断言 ③PropertyTest `httpStatusOverrideFor()` 清单 ④openapi.yaml 描述 ⑤**前端 messages/zh-CN.ts 双端——user+admin 共四文件（admin 是 user 的强制镜像，`crossAppConsistency.property.test.ts:148-171` 逐 code 断言一致，只写 user 端必挂 CI，评审修正）** ⑥crossAppConsistency 的 code 域 ⑦api-reference.md §5（ErrorCatalogDocTest）⑧website zh-CN 镜像表（受影响时）。

### T5 端点注册同步（5 处 + 2 条件，按规则原文重列——评审修正）

①controller METHOD_LIST；②`OpenApiGenerator::addEndpoint`（initApiDocs）；③openapi.yaml tags 块（+ schema）；④`Property4_OpenApiValidationBaselineTest` 的 `kFingerprint` 冻结串更新；⑤golden `route_manifest.txt` 再生成；条件：⑥test-{oauth2,admin}-endpoints 脚本（受影响时）；⑦**openapi.yaml 有改动 → `regen_clients.py` + openapi.json 同步**（本地 `--check` 预检门）。

rbac_rules **不动**（AD-2）；ResourceScopeRegistry 经 initApiDocs 的 `requiredScopes={"ai:chat"}` 声明自动生成 **exact 条目**（2026-11-12 修订：exact 优先于 `/api/me` catch-all，LLM 成本闸门从合入即有；scope 种子迁移见 AD-2）。

### T6 后端测试

- 单测：请求校验（长度/轮数/角色枚举）、SSE 事件序列化（纯函数抽出）、限流桶行为。
- 集成测试（tests/，参照现有 controller 集成测试模式；本地跑 `./manage.ps1 test-backend` / `./manage.sh test-backend`，dev-workflow 规则）：mock `IAiChatClient`（接缝注入，参照 `setGitHubAuthService`/`setSocialLinkService` 的 raw-pointer setter 先例——SocialTokenIssuer 本身无 setter，评审修正）——enabled=false → 503、正常流、上游超时/错误、客户端断开。**测试 token 构造必须含 `ai:chat` scope**（exact 闸门，AD-2 修订版）。
- **不真实外呼**任何 LLM API（CI 无 secret）。

## 4. 前端工作分解（frontends/user）

### T7 服务层 `src/services/aiService.ts`（零 vue-i18n、零 DOM，F8）

- `streamChat(messages, handlers)`：原生 `fetch('/api/me/ai/chat', {method:'POST', headers:{Authorization: Bearer <getAccessToken()>}})` + `response.body.getReader()` 手写 SSE 解析（`event:`/`data:` 帧行解析器抽成纯函数 `parseSseChunk`，可 node-env 单测）。
- **401 处理**：镜像 `http.ts:139-168` 的单飞刷新重放模式（调 `tryRestoreSession()`，成功重放一次，失败 reject）。
- AbortController 支持（用户关闭面板/切换会话时中断）。

### T8 组件 `src/components/ai/AiChatWidget.vue`（先单 app，AD-7）

- 挂载点：`src/layouts/AppLayout.vue` 模板尾部（footer 后）；`defineAsyncComponent` 懒加载（F9 体积预算）。
- 结构：浮动按钮（`--z-modal` 阶梯）+ Teleport 面板（对照 `components/ui/AppModal.vue:59` 的 Teleport + 焦点陷阱模式）。
- 样式：只用语义 token（`brand-*/error-*/bg-surface/neutral-*`，F7）；暗色样式块只能进 App.vue 非 scoped style 的 `html[data-theme="dark"]`（F7）——**若组件自带暗色选择器，需在 App.vue 追加对应覆盖**。
- 交互：打字机渲染（拿到全量文本后前端逐字/分块呈现）、错误态（i18n 文案 + 重试）、未登录态（隐藏或引导登录）。
- 会话：组件内存数组（AD-6）；面板打开时 `getAccessToken()` 为空先 `await tryRestoreSession()`（F10 范式）。

### T9 i18n（F8）

- `src/i18n/en.ts` + `zh-CN.ts` 新增 `ai` 命名空间（两文件同 PR 双写；key parity 测试自动覆盖）。
- 新错误码文案 → `services/messages/{en,zh-CN}.ts` **双 app 四文件**（user + admin 各 en/zh-CN；admin 是强制镜像，与 T4 第⑤处联动——评审修正）。

### T10 nginx SSE 指令（F5）

- `frontends/user/nginx.conf` 的 `/api/` location 追加：`proxy_buffering off; proxy_cache off; proxy_read_timeout 300s;`
- 后端响应同时带 `X-Accel-Buffering: no` 头（双保险，对顶层网关同样生效）。
- `deploy/nginx/nginx.conf` 顶层网关 `/api/` location 同样补（限流 30r/s 不变，对流无碍）。
- **v1 不动 admin nginx**（AD-7）。helm ingress 若走 K8s 部署路径：`deploy/helm/fulla/values.yaml` 的 ingress.annotations 补 buffering 配置（默认空注解，加了不伤非 K8s 路径）。

### T11 e2e 与 mock（F11）

- `frontends/user/tests/e2e/helpers/mock-api.ts`（user app 自己的一份，admin 另有独立副本，互不跨 app——评审补全路径）补 `page.route('**/api/me/ai/chat')`：fulfill 一段静态 SSE 文本（含 status/message/done 序列）+ 一个错误变体。
- 新 spec：未登录隐藏、正常问答流、错误展示、i18n（zh 变体按 i18n.spec 模式）。

### T12 体积与门禁自查

- `npm run build`（tsc 类型门）+ lint + `scripts/check-frontend-size.mjs`（repo 根跑，F9）；widget 懒加载应保 main chunk 不变。

## 5. 顺序与工作量（粗估）

后端 T1→T2→T3→（T4/T5 穿插）→T6（约 3-4 人日）→ 前端 T7→T8→T9→T11（约 2-3 人日）→ T10 部署配置（0.5 人日）。串行可单 PR 后端 + 单 PR 前端；合后 e2e 联调。

## 6. v2 spike（真·token 级透传，明确 v1 之外）

- 目标：上游 SSE 逐块读取并转发到下游 stream。
- 候选路径：a) `trantor::TcpClient` + `enableSSL` 自实现最小 HTTP/1.1 客户端（复用事件循环，无阻塞）；b) libcurl multi 在专用线程 + Drogon EventLoop 唤醒桥接。
- 验收：上游断流 10s 内下游有感知；不可用则文档化否决结论，维持 v1 协议不变（前端无需改）。

## 7. 风险表

| 风险 | 缓解 |
|---|---|
| LLM 慢响应触发 trantor kickoff 超时/网关超时 | `disableKickoffTimeout=true`（S2）+ 5s 心跳 + nginx 300s read timeout + 出站 120s timeout 兜底 |
| prompt 注入 / 滥用刷成本 | v1 纯问答无工具无数据访问；长度/轮数上限；独立限流桶（成功也计数）；`enabled` 开关一键止血 |
| PII 进 prompt / **数据出境合规**（2026-11-12 补） | system_prompt 注明不传个人数据；消息不落库（AD-6）；`base_url` 支持**自托管 LLM**（OpenAI-compatible，AD-5）作为不出境选项；`enabled=true` 的部署检查单把 PII 出境（DPA/区域合规）列为前置项（安全评估 R12） |
| 体积门爆 | 懒加载 + 无 markdown 渲染依赖（纯文本 + 极简代码块样式） |
| 出站网络不通（容器/K8s egress 策略） | 部署文档检查项；`AI_UPSTREAM_ERROR` 错误码把网络失败归一化上报 |

## 8. 验收标准

1. user 门户登录后可见助手，完整问答流（含打字机效果）在 ≤120s 响应内呈现；未登录不可见。
2. 浏览器 DevTools 无任何对 LLM 域名的请求；`localStorage.access_token` 恒为 null（既有 e2e 断言不回归）。
3. `ai.enabled=false` 时端点返回既定错误码且 UI 优雅降级。
4. CI 全绿：后端单测/集成 + 前端 unit/lint/build/size/check-ui-sync（不受影响）+ e2e（mock）。
5. sync-points 5+2 / 8 两张清单逐项核对通过（若 T4 新增了错误码）。

## 9. 评审记录（2026-11-08）

两路评审（事实核查 60 项 + 规则合规/可行性 10 维度）完成，本文档已按结论修订：
- **S5/AD-2/T5 补正**：`/api/me/*` 实为 Bearer + catch-all `profile` scope 闸门（`main.cc:321`），非"仅 Bearer"；集成测试 token 须含 `profile` scope。
- **T4/T9 补正**：错误码 messages 是 user+admin **双端四文件**强制镜像义务（crossAppConsistency CI 门）；限流码名为 `VALIDATION_RATE_LIMITED`。
- **T3 补**：ControllerRegistration.cc 手动注册 + main.cc initApiDocs（AutoCreation=false 铁律）；disabled → 503 而非 404。
- **T5 重列**：端点同步按规则原文 5+2 清单（含 kFingerprint 冻结串、route_manifest golden、SDK regen 条件项）。
- 路径/先例修正：mock-api 全路径、配置读取先例在 DeviceAuthController 非 OAuth2Plugin、setter 先例对象、frontend-contract 行号 19-21。
