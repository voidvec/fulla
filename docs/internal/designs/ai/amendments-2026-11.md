# 提案：v1.5.0 AI 产品化设计的 12 项修订（B1-B12）

- **日期**：2026-11-12　**状态**：✅ 全部接纳（2026-12-21，待并入权威设计正文并归档）
- **现状（2026-12-30 复核）**：规范性文本以 [ai-productization-design-v2.md](ai-productization-design-v2.md) 为准（AI-H2，#439 已关）；本文冻结为 **B1–B12 的证据底稿**——各条所附 `file:line` 事实（如 B3 SSRF TOCTOU、B4 introspect 成功清桶、B5 设备流 429 误报）是 v2 硬约束的出处，v2 只引用编号不重复证据。行号是 2026-11-12 的快照，使用前须对现行代码重核。
- **对象**：[v1.5.0-ai-productization-design.md](v1.5.0-ai-productization-design.md)（当时的权威设计，现已被 v2 取代）
- **依据**：[evaluation-existing-designs-and-gaps.md](evaluation-existing-designs-2026-11.md) §3B（2026-11-12 三路代理评估：产品能力 109 次工具调用 / 业界对齐 31 次 / 安全评估 71 次，全部基于代码与规范事实）
- **并入方式**：接受后把各项落入设计书对应章节并在其 §13 决策日志记一笔；本文件随后移入 `archive/`。各项相互独立，可分批接受。

## 阻断级（对应 Wave 实施，缺一不可上线）

### B3 · Wave 2b（CIMD）SSRF 防护方案技术不可行，需换实现路径
- **改**：§5.1/§5.2 的"先 DNS 解析校验公网单播、再拉取"两步方案。
- **事实**：drogon `HttpClient` 公开 API 无"解析后钉住 IP 连接"能力（`HttpClient.h` 仅 newHttpClient/sendRequest）→ 先校验再 fetch 必然**二次解析 = DNS rebinding TOCTOU**；IPv6 边界（ULA/链路本地/IPv4-mapped/NAT64）设计未枚举；"不跟随重定向"自标验证项；**lite 版无 fetch 限流**（限流被排在 hardened）→ 未认证攻击者可借 authorize 驱动 fulla 对任意 https URL 出站扫描。
- **修订为**：①c-ares 解析 → 钉 IP 建连（TLS SNI/Host 分离处理）；②IPv6 黑名单逐段枚举进验证项；③30x 不跟随写负向测试；④**lite 即带 per-IP fetch 限流**；⑤`FULLA_CIMD_ENABLED` 默认 false 保持。安全评估 R7。

### B5 · Wave 2a 窗口内修复 device 轮询限流误伤（stdio 模式可用性前提）
- **改**：§4（Wave 2a）任务清单追加一项。
- **事实**：RateLimiter 仅计失败（30/(ip,client_id)/60s）且成功清桶（`RateLimiter.h:43-61`）；device 轮询的 `authorization_pending`/`slow_down` 是 HTTP 400，经 token 端点统一 chokepoint（`TokenEndpointController.cc:1051-1075`）计入失败桶——**约 3 个并发 device 流（>30 次 pending/60s）即 429 误伤**；Wave 1 stdio 模式（device flow）直接受害。
- **修订为**：pending/slow_down 响应从失败计数豁免（或 device_code grant 单独分桶）。可与计划二 Phase 1 联动（[plan-agent-oauth-onboarding.md](../../plans/ai-productization-roadmap/ai-agent-oauth-onboarding.md) 风险表已挂依赖）。

### B4 · introspect 成功路径补限流（sidecar 每请求内省模型的前提）
- **改**：§6.3（远程模式）追加前置任务。
- **事实**：无效 token 内省返回 **200 active:false**（RFC 7662，`TokenEndpointController.cc:609-616`）→ 记"成功"并**清空失败桶**（`:497-509` 按 HTTP 状态计成败）——垃圾 token 洪泛滥不出限流；Wave 1 sidecar 每请求 introspect 会把该面放大为无界内省/存储负载。
- **修订为**：introspect 独立"成功也计数"桶（sidecar 上线前合入）；sidecar 侧对 active:false 结果做本地短 TTL 负缓存。

### B7 · "Wave 2a 先于任何 MCP RS"从排期文字升为发布机械门
- **改**：§2 组合排期表加注 + 收官验收项。
- **事实**：REQUIRE_AUDIENCE=true 的安全性依赖 8707 先落地，但这只是排期约定，无机械门；排期被打破即重现跨 RS 重放窗口（安全评估 R5/R6）。
- **修订为**：发布 checklist 机械项："任何 MCP RS（官方 sidecar 或其它）首个对外发布前，核对 8707 已在 master"。教程措辞精确化："两把钥匙"防 MCP token 横向打 admin API，不防全权 admin token 直连。

## 验收补漏（低成本，随对应 Wave 顺手合入）

### B1 · Wave 2a 验收补 RFC 9728 与 iss 声明
- **改**：§4.1 验收 + §6.3。
- **事实**：MCP 授权规范把 **RFC 9728 Protected Resource Metadata 列为 MCP server（RS）侧 MUST**（未认证请求 401 + `WWW-Authenticate` 指向 `/.well-known/oauth-protected-resource`）——设计书 §6.3 提了"自发布 PRM"但未列验收项；RFC 9207 的 `authorization_response_iss_parameter_supported: true` 元数据声明未列（规范已预告 SHOULD→MUST）。
- **修订为**：Wave 2a 验收清单加两项：①sidecar 9728 端点 + 401 头形态；②discovery 双 metadata 布尔声明（§4.1 只写了携带行为）。

### B2 · Wave 2b 锚 CIMD draft-03（2026-11-02）而非 draft-02
- **改**：§5.1 触发流程的规范锚定 + §5.2 校验清单。
- **事实**：规范锚 -00、社区最新 **-03**；-02→-03 的变更恰是 AS 实现侧要落地的：client Identifier URL 规范化、loopback redirect 例外（RFC 9700）、瞬时/终态拉取失败区分、允许 AS 限流、`token_endpoint_auth_method` 改数组、禁 `/` 路径、logo 预取校验。
- **修订为**：实现锚 -03（或做成跟踪最新版的解析器宽容设计）；七条校验之外补 -03 新增项。

### B12 · mcp scope 种子（V047）的 consent 强化（self_service=true 的第二道防线）
- **改**：§4.3。
- **事实**：`mcp:admin:read` 置 self_service=true 后任意用户可注册"索取 admin 数据"的应用，防线只剩 Tier-2 requires_admin_role 的 admin consent——admin 被钓鱼同意即失守（安全评估 R15）。
- **修订为**：consent 页对 requires_admin_role scope 加显著警告/二次确认；部署文档保留 `open_platform` prod 默认 false 的提示（config.prod.json 现为 false，config.json/dev/ci 为 true）。

### B11 · sidecar secret 纪律与 issuer 单源
- **改**：§6.3/§6.4 验收项。
- **事实**：introspection secret 的存储纪律未显式写（对比 config*.json 全入库的现实，镜像/npm 示例零 secret 必须成文）；PRM 由 sidecar 自发布 = 双份 issuer 真相源，代理 scheme/尾斜杠漂移时要么全线 403 要么运营关校验降级（安全评估 R3/R4）。
- **修订为**：①secret 只经 env 注入、镜像/示例配置零 secret（quickstart 脚本从 env 读）写进 Wave 1 验收；②sidecar 启动时拉取 fulla discovery issuer 自校验、不匹配 fail-fast；`REQUIRE_AUDIENCE=true` 默认不得被镜像默认值覆盖。

## 定位与排期修正

### B6 · Wave 1 quickstart 的前端依赖需补齐（§6.1 承诺与门户现实不符）
- **改**：§6.1 + Wave 1 任务清单。
- **事实**：§6.1 说"门户三步（建应用→勾 scope→复制 client_id）"，但 `ApplicationsPage.vue` 创建表单**无 grant_types 选择**（CONFIDENTIAL 默认只有 client_credentials，`ApplicationService.cc:1029-1030`），scope 是自由文本输入且**无 self_service scope 发现端点**——agent 要 device_code+refresh_token+mcp:admin:read 只能绕过 UI 直接 PATCH。
- **修订为**：Wave 1 任务加两项前端工作：①表单 grant_types 多选；②`GET /api/me/applications/scopes`（返回 self_service=TRUE 行）。否则 quickstart 文档三步走不通。

### B9 · registry 上架降级为锦上添花
- **改**：§6.4 发布策略。
- **事实**：官方 MCP Registry 仍 preview（API v0.1 冻结，GA 推进中，mcp-publisher CLI 发布，命名空间需验证）；GitHub MCP Registry 人工审核且要求先上官方 registry。两者都不承载 OAuth 配置。
- **修订为**：双上架保留但标注"非分发主渠道"；quickstart 以 npx + 门户为主；官方 registry 用 mcp-publisher 拿 `io.github.<org>/...` 命名空间后排队 GitHub 侧。

### B8 · Wave 3 扩容：加 ID-JAG/EMA 接受 + DPoP watch
- **改**：§7（Wave 3 占位节）。
- **事实**：identity-chaining **-17 已在 RFC Editor 队列**（Final Approval Pending，2026-07-19）——"出 RFC"触发条件数周~数月内可能达成，启动判断需现在预备；MCP 自己的委托主战场是 **ID-JAG/EMA**（MCP stable 扩展；Okta XAA 已 GA、Auth0/Ping/Janssen/Keycloak 矩阵快速填充）与 **DPoP**（MCP roadmap 定稿首项）——只做 8693+identity-chaining 不足以对齐 MCP 生态。
- **修订为**：Wave 3 重构三层：(a) RFC 8693 基础；(b) identity-chaining（RFC 一出即跟进）；(c) **新增 ID-JAG 接受**（JWT bearer grant 路径，draft-ietf-oauth-identity-assertion-authz-grant）——MCP 可见、竞品扎堆的正面战场；DPoP 列 watch。

## 支撑工具面的产品能力补齐（B10，随 Wave 1 前后）

### B10 · 审计过滤与 clients 分页（9 工具的质量前提）
- **改**：Wave 1 任务清单（或独立前置 PR）。
- **事实**：`/api/admin/logs` 过滤参数仅 action/outcome/actor_id + 分页（`AuditService.cc:73-123`）——**无 target_id/client_id/org_id/时间窗过滤**，list JSON 还丢 user_agent/request_id/org_id（全字段仅 CSV）；`GET /api/admin/clients` **无分页全表返回** + owners→users→orgs 三重 fan-out（`ClientManagementService.cc:99-276`）——工具 #1（list_clients，MCP 层切片补救）与 #5（get_audit_logs 的 actor_id 维度）受限，开放平台放量后线性劣化。
- **修订为**：①logs 加 target_type/target_id/org_id/from/to 过滤 + JSON 补 org_id/request_id；②listClients 加与 users 同款的 parsePagination。另见评估 §3C 的 SDK device helper / Prometheus 业务计数 / revoke-by-org 三项产品缺口（可挂 v1.6.x 独立排期）。

---

**接受状态跟踪**（2026-12-21 已全部接纳，后续并入设计书 §13 决策日志后移入 `archive/`）：

| 项 | 等级 | 影响 Wave | 状态 |
|---|---|---|---|
| B3 SSRF | 阻断 | 2b (#436) | ✅ 已接纳 |
| B5 device 轮询限流 | 阻断 | 1 (#434) | ✅ 已接纳 |
| B4 内省限流 | 阻断 | 1 (#434) | ✅ 已接纳 |
| B7 排序机械门 | 阻断 | 跨 Wave (#434) | ✅ 已接纳（RFC 8707 已在 v1.7.0/v1.8.0 合入） |
| B1 9728/iss 验收 | 补漏 | 1 (#434) | ✅ 已接纳 |
| B2 锚 -03 | 补漏 | 2b (#436) | ✅ 已接纳 |
| B12 consent 强化 | 补漏 | 2b (#437, `V056+`) | ✅ 已接纳 |
| B11 secret/issuer | 补漏 | 1 (#434) | ✅ 已接纳 |
| B6 quickstart 前端 | 修正 | 1 (#440) | ✅ 已接纳 |
| B9 registry 定位 | 修正 | 1 (#440) | ✅ 已接纳 |
| B8 Wave 3 扩容 | 修正 | 3 (#443) | ✅ 已接纳（8693 core 已交付） |
| B10 审计/分页 | 支撑 | 1 (#440) | ✅ 已接纳 |
