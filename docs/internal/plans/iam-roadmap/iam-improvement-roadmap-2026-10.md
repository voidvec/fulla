# fulla IAM 能力建设总体计划（2026-10 → 2027）

> 依据：[iam-research-report-2026-10.md](iam-research-report-2026-10.md)（差距调研报告，含 M1–M15 缺失模块、I1–I20 残缺点）。
> 本计划把报告结论转成可执行的阶段路线：每阶段有唯一目标、工作包（溯源到 M#/I#）、可测验收标准。
> 排期假设：1–2 名核心工程师全职 + 现有 AI 辅助流程；人力变化按比例伸缩，阶段顺序不变。
> **状态（2026-12-30 复核）**：P0–P3 四个阶段已全部交付（v1.5.0 / v1.6.0 / v1.7.0 / v1.8.0），工作项状态以 GitHub [#420](https://github.com/voidvec/fulla/issues/420) 为准；本文冻结为**决策与定义记录**（§0 硬约束、§6 P4 触发信号、§8 D1–D8 决策、§11 遗留项处置），不再回填状态。相对 2026-10 基线已发生的变化：§1 的"建议周期"是原排期假设，实际 P1–P3 于 2026-10-30 → 12-19 连续交付；§11 的 `offline_access`（v1.8.0 R3 / V053）与 I14 refresh scope 收窄（v1.8.0）已交付；`at_hash` 已于 v1.10.0（#575）按 OIDC Core §3.1.3.6 补齐，原"N/A 声明"作废；P3-9 中的 pairwise subject / DPoP 已建 tracking issue（#580 / #582），SCIM Enterprise User 扩展见 #593。仓库内原 `deliverables/` 目录已不存在，本文即该计划的留存副本。

---

## 0. 总目标与硬约束

**北极星**：12 个月内把 fulla 从"高性能 OIDC 内核"升级为**中小型企业可真实接入的一体化 IAM**——
任何标准 OIDC RP 库可零妥协接入（P0/P1）、企业客户可经 OIDC 联邦对接（P2）、多副本生产部署与协议完备（P3），全程守住性能与轻量这两个既有差异化。

**三条硬约束（每阶段都适用）**：
1. **性能不回退**：五场景基准（discovery/client_credentials/introspect/refresh/userinfo——以 `benchmarks/baseline/` 现有覆盖的五个场景为准，s4-auth-code 无基线数据）不低于当前值 90%，每阶段发版前跑一次对比。
2. **契约不破坏**：公共头源码级 SemVer、openapi oasdiff 门禁、CI 同步点（错误码 8 处 / 端点 5 处）零遗漏。
3. **open-core 承诺不破**：登录协议与核心 IAM 能力永不进付费墙；商业模块边界变更必须先过第八节决策点。

---

## 1. 阶段总览

| 阶段 | 版本锚点 | 建议周期 | 阶段目标（一句话） | 覆盖报告条目 |
|---|---|---|---|---|
| **P0 正确性与可信度** | v1.5.0 | 2026-10 → 11（约 3 周） | 标准 RP 库 strict 模式零告警接入（P0-9 新建互操作设施使其可验收），消除"接入即踩坑"缺陷 | I1–I7、I9、I10（ADR）、I15/I16、I19/I20、M4 切片 |
| **P1 接入体验闭环** | v1.6.0 | 2026-11 → 2027-02（约 10 周） | 第三方团队 1 小时内完成接入并看到品牌化完整体验，支持委派管理员角色 | M4、M5、M6、M11、M14、M8 半、I10、I17 |
| **P2 企业联邦与事件** | v1.7.0 | 2027-02 → 04（约 10 周） | 对接一个企业 IdP 联邦登录，下游可订阅事件，多副本前置件就绪 | M1、M2、M3、M7、M9 前置、M10、I18 |
| **P3 协议完备与生产纵深** | v1.8.0 | 2027-05 → 08（约 14 周） | 高安全协议选项可用，replica≥2 生产部署，合规基线成立 | M12、M9 收口、M13、M15、I14 |
| **P4 战略储备** | v2.x 滚动 | 2027-Q3 起 | SAML/LDAP/per-tenant issuer/商业模块按市场信号启动 | M1 剩余、商业页五项 |

排序逻辑：P0 修信任（不修完，后续所有接入者都在踩坑）→ P1 留住接入者（体验决定口碑）→ P2 打开企业市场门（联邦是第一刚需）→ P3 做深（协议与 HA 是合规/规模门槛）。

---

## 2. P0 正确性与可信度修复（v1.5.0，约 3 周）

> **✅ 阶段完成（2026-10-16，v1.5.0 已发布，PR #265-#275）**。

> 评审修订 1（2026-10-10）：P0 含三项行为级 breaking change（P0-1 subject、P0-2 claims 收窄、P0-5 plain-PKCE 拒绝），按 1.x 版本政策 breaking 须搭 minor 版本，锚点由 v1.4.1 提升为 **v1.5.0**；后续阶段级联（P1→v1.6.0、P2→v1.7.0、P3 维持 v2.0.0）。选择单一 minor 发版而非"v1.4.1 非破坏+v1.5.0 破坏"双发版：3 周窗口内两条发版流水线的版本六点同步成本大于收益。
> 版本锚点修订（2026-12-03）：P3 锚点由 v2.0.0 调整为 **v1.8.0**——P3 的公共面变化（RFC 8707 resource indicators、RFC 8693 token exchange 等新增端点/参数）均为 additive，无行为级 breaking；1.x 政策下 breaking 亦可搭 minor（见 D3），无需 major 跳档。GitHub 侧里程碑与 issue 已同步。

**阶段目标**：三个标准 RP 库（Node `openid-client` / Python `authlib` / Go `go-oidc`）以 strict/严格模式跑通完整授权码流，零告警、零 workaround；发现项文档与实现零漂移。

| # | 工作包 | 内容与切入点 | 验收 | 溯源 |
|---|---|---|---|---|
| P0-1 | **统一 subject（D3 已定：硬切）** | authorize 静默路径与 **consent 路径**一并改发 `public_sub`：session 存的 `userId` 是内部数字 id（`SessionController.cc:717`）；改点包括 authorize 静默调用（`AuthorizationEndpointController.cc:453-455,882-889`）、authorize→consent 重定向 URL 嵌入的 user_id（上游）、consent POST 调用（`SessionController.cc:1217,1501-1503`）——实现时核实 #55 已写入的 public subject session 键（`SessionController.cc:719-720`，endSession 在用），静默路径可直接改读该键；存量数字形态经 `oauth2_subject_mappings` 一次性内部归一（刷新链续发即为新 sub）后废弃；release notes 置顶 breaking change，RP 侧账号合并指引见 D3 | 回归测试：login / consent / authorize 静默三路径对同一用户断言相同 sub；数字形态不再被任何解析路径接受 | I1 |
| P0-2 | **userinfo scope 门控** | name/username/picture 归 `profile`，email/email_verified 归 `email`（`TokenEndpointController.cc:2128-2164`）；`username` 改标准名 `preferred_username`（旧 key 保留一个版本） | 单测：仅 openid scope 时只返回 sub；profile/email 各自门控生效 | I3 |
| P0-3 | **恢复码登录** | `/oauth2/mfa/verify` 增加备份码哈希比对+一次性消费（存储格式已核实为 JSON 数组；**比对须大小写不敏感**——两条写入路径哈希大小写分叉：`MfaService.cc:102` 小写 / `MfaController.cc:418` 大写，评审 2 阻塞项；恢复码耗尽时强制引导重绑 TOTP；`MfaController.cc:926-938`） | E2E：TOTP 丢失场景用恢复码完成登录且该码不可重用；两种存量哈希形态均可匹配；耗尽后出现重绑引导 | I2 |
| P0-4 | **audience 最小实现** | 签发时写 `aud=[client_id]`，introspection 返回真实 aud（不引入 RFC 8707 参数，先消"空转"；`TokenService.cc:336-353`） | introspection 响应含 aud 且等于 client_id | I7 |
| P0-5 | **元数据与文档对齐** | discovery `scopes_supported` 补 `org`+资源 scope 族（**metadata 两处构造都改**：`DiscoveryController.cc:144-148` 与 `:223-227`）；PKCE 收紧 S256-only（`code_challenge_methods` 两处：`:168-170`/`:248-250`）；README 删 front-channel 声称；oidc-guide id_token claims 章节改写；TECH_SPECS 哈希描述更新；`libs/drogon/AGENTS.md` 的 Argon2id 错述一并修；`TokenService.h` 过时注释清理 | 新增 CI 对账测试：discovery 广播的每个 scope/grant/method/**claim** 都有实现对应物，反之亦然（含 claims_supported 维度——现状广播 name/email 而 id_token 不发；两处 metadata 都校验） | I4/I5/I6/I9/I19/I20 |
| P0-6 | **client 显示名最小切片** | 新公开端点 `GET /oauth2/authorize-context` **只返回 client_name**（复用 oauth2_clients.name 既有列；不返回 logo_uri——无该列，logo 属 P1-1，评审 2）；consent context 下发 client 显示名并渲染；登录页携带 client_id 时显示"登录以继续使用 {app}" | Playwright 截图验收两个页面 | M4 切片 |
| P0-7 | **小项打包** | WebAuthn 凭据删除端点；`post_logout_redirect_uris` 专用注册列（迁移）+ 校验改读专列 | 端点脚本测试扩展覆盖 | I15/I16 |
| P0-8 | **RBAC enforcement 设计 ADR（D2 已定方向）** | permissions 语义 = 角色可持有的资源 scope 集；**admin-scope 判定的两条并行链路都要纳入**（`OAuth2Plugin.cc:566-585`→`ScopeDecisionEngine` 谓词链 + `IdentityService.cc:227-240` 硬编码链，评审 2 阻塞项）；ADR 编号 **ADR-0014**；P0 只出 ADR（数据模型、种子迁移与兼容性分析），零运行时代码，实现见 P1-8 | ADR-0014 合入 docs/adr/，覆盖双链路 | I10 |
| P0-9 | **三库互操作冒烟设施**（评审修订 1 新增） | `tests/interop/` 新增 Node `openid-client` / Python `authlib` / Go `go-oidc` 三个 RP 驱动，跑 auth-code+PKCE(S256)→token→userinfo→refresh→end_session 全链、严格配置零告警；CI 挂 main/release 分支；P0 出口标准"三库零告警"的前提设施（当前三库仅存在于 oidc-guide 文档示例，tests/scripts/examples 零命中） | 三库全流程零告警跑通；CI 门禁绿；记入 testing-guide | 报告 §4.1/§7 |

**风险**：P0-1 是行为变更（硬切，D3）→ 发布说明置顶 + RP 侧账号合并指引（见 D3 与风险登记）；P0-3 涉及登录安全路径 → 必须带审计事件 `mfa_backup_code_used`，且比对大小写不敏感（两条写入路径哈希大小写分叉，评审 2）。

---

## 3. P1 接入体验闭环（v1.6.0，约 10 周，含 D2 RBAC enforcement）

> **✅ 阶段完成（2026-10-30，v1.6.0 已发布）**。八个包全部交付并合入 master（堆叠 PR #286/#287/#288/#289/#292/#293/#294/#295，CI 解锁修复 #296，版本 bump #298）；全渠道发布完成（GitHub Release / PyPI `fulla-oauth2` 1.6.0 / npm `fulla-oauth2` 1.6.0 / 双架构镜像）。发版五场景性能门槛通过（`deliverables/five-scenario-benchmark-2026-10-27.md`：同机背靠背 v1.5.0 vs v1.6.0，抓到并修复两处每请求多一次 DB 往返的回退，S3=103%、S6=97-112%）。意外收获：浏览器 e2e 驱动发现登录页 CSP `form-action 'self'` 拦截所有浏览器 RP 登录的 P0 级 bug（已修+回归测试）。遗留：#299（全套件轮换登录断言 → lock_timeout fail-fast 钉根因）、#300（teardown UAF 一次性诊断）、Coverage 腿插桩吞吐（ratchet 暂 non-gating）。

**阶段目标**：新第三方团队从注册 client 到带品牌体验的登录成功，参照官方 demo 可在 1 小时内完成；管理员可在控制台完成组织与邮件的日常运维，并通过自定义角色实现委派管理（只读管理员等）。

| # | 工作包 | 内容 | 验收 | 溯源 |
|---|---|---|---|---|
| P1-1 | **品牌化消费链** | org 的 `logo_uri`/`primary_color` 渲染进登录/consent 页与用户门户组织页（数据已就绪，纯消费侧）；consent 页 scope 文案改服务端下发 | 多租户品牌截图验收；前端零硬编码 scope 字典 | M4 |
| P1-2 | **邮件模板系统** | DB 模板表 + 变量替换 + HTML + en/zh 双语 + admin 编辑 UI + 测试发送；三类既有邮件（验证 EmailVerificationService.cc:120 / 重置 PasswordResetService.cc:137 / org 邀请 OrgMemberService.cc:990）迁移到模板；per-org 品牌变量注入点（logo/主色/域名） | 管理台改模板后重发验证邮件即为新样式 | M11 |
| P1-3 | **自定义属性 + claims 映射** | `users.custom_attributes JSONB` 迁移 + scope→claims 映射配置，按映射发布进 id_token/userinfo（对标 Keycloak protocol mappers 最小版） | 配置映射后 id_token/userinfo 出现业务 claim；未授权 scope 不泄露 | M6 |
| P1-4 | **组织管理补全** | org PATCH/DELETE API + admin 组织详情/成员/邀请/transfer-ownership UI（后端大半就绪） | 管理台完成一次完整的组织编辑+所有权转移 | M14 |
| P1-5 | **JS/Node SDK + 官方 demo** | openapi 生成的 TS 客户端 + 手写 auth-code/PKCE 层；一个 Next.js（或 Express）demo 应用进 examples/，Playwright 冒烟 | demo 从零 clone 到登录成功 ≤ 30 分钟（文档计时） | M5 |
| P1-6 | **审计导出** | `GET /api/admin/logs/export`（CSV，过滤条件复用）；audit 分区保留期自动 DROP 策略配置 | 导出文件字段与查询面一致；过期分区被清理的运维验证 | M8 半 |
| P1-7 | **DCR 补文档+UI** | `/oauth2/register` 写进 build-an-app 指南；admin 控制台暴露（admin-gated 语义不变） | 文档示例 curl 可复跑 | M5 关联 |
| P1-8 | **RBAC enforcement 落地（D2）** | 按 P0-8 的 ADR-0014 实现：permissions = 角色可持有的资源 scope 集，**同时替换两条 admin-scope 判定链**（ScopeDecisionEngine 谓词链 + IdentityService 硬编码链，评审 2）；种子迁移保 admin 全量权限，行为兼容；admin RolesPage 支持给角色分配 scope 集；rbac-guide.md 改写为三层口径（角色粗粒度 + scope 细粒度 + 角色→scope 集） | 新建 "helpdesk" 角色仅授 `users:read`：可列用户、不可改删；admin 角色行为与现状一致 | I10 |

**依赖**：P1-3 的 claims 映射建在 P0-2 的 scope 门控之上；P1-1 依赖 P0-6 的 context 扩展。

---

## 4. P2 企业联邦与事件（v1.7.0，约 10 周）

**阶段目标**：用一个真实企业 IdP（Entra ID 或 Keycloak，经 OIDC）完成联邦登录 E2E；下游应用可订阅登录/用户事件；多实例的全部进程内存态清零（为 P3 铺路）。

| # | 工作包 | 内容 | 验收 | 溯源 |
|---|---|---|---|---|
| P2-1 | **OIDC-in 通用上游联邦** | upstream provider registry（DB：issuer/client_id/secret/scopes/claims 映射）+ 登录页动态列出 upstream + code→token→userinfo 建链 `oauth2_subject_mappings`（provider 列）通用化（勘误：social_accounts 表不存在，社交账号链接实际存于 `oauth2_subject_mappings`，见 `PostgresSocialAccountRepository.cc:81,230,346`；现 provider 列表为接线期配置快照，非常量 registry）；Google/WeChat/GitHub 三家硬编码实现迁移到 registry | Entra ID（或 Keycloak）作为上游：联合登录→发码→userinfo 全链 E2E；新增一家 provider 仅需配置 | M1 |

> **✅ P2-1 完成（2026-11-19，PR #347/#349/#352/#354）**。四批交付：(a) registry 表 V045 + `OidcUpstreamAuthService`（discovery 缓存/授权 URL/码交换/claims 映射，AccountLinkFlow 复用）+ admin CRUD + `/api/auth/oidc/{provider}/login` + 登录页合并列出；(b) **Keycloak 26 真实上游全链 E2E**（`tests/e2e/upstream-oidc/`，interop.yml 常驻 job——首跑即抓到双 content-type 头产品 bug 并修复）；(c) 三家社交迁移到 registry（config 仅作首启种子，凭证热替换/启停免重启，URL 形状逐字节保持）；(d) admin 控制台（类型徽章/启停开关/write-only secret/保留键 400 浮出，213 前端 e2e 全绿）。
| P2-2 | **Webhook 事件外发** | 先收敛审计事件常量枚举（现状为 ~35–40 个散落字符串字面量、无集中定义，收敛为单一头文件常量），再建订阅表（endpoint/事件过滤/HMAC 签名/重试退避）挂到既有事件流 | 事件枚举头文件合入；测试接收端验证签名与 at-least-once 语义 | M3 |
| P2-3 | **会话治理与外置** | `ISessionStore` 端口抽象（内存实现默认不变）+ Redis 实现；会话清单/按设备/全部撤销 API + 用户安全页 UI | 用户页可见活跃会话列表并踢出指定设备 | M7 |
| P2-4 | **进程内存态清零** | 失败限流器、WebAuthn/consent challenge 存储全部加共享存储实现（Redis），feature flag 渐进启用 | 双副本 + nginx 轮询（无粘性）下登录/refresh/consent/MFA 全流程冒烟通过 | M9 前置 |
| P2-5 | **身份运维小项** | org consent-request 邮件通知；用户 CSV 批量导入；系统级邀请制注册（可选开关） | 导入 1000 用户脚本演练；邀请注册 E2E | I18/M10 |
| P2-6 | **SCIM 2.0 server** | `/scim/v2/Users`、`/scim/v2/Groups`（Bearer + OAuth scope 保护，复用资源 scope 模型）——D1 已定开源；P2 期间同步更新 commercial.js 付费模块口径 | Entra ID/Okta 作为 IdM 供给 fulla 用户的 joiner-mover-leaver 演练 | M2 |

**风险**：P2-3 是架构级改动 → 端口先行、内存默认、灰度切换；P2-1 涉及登录信任链 → upstream 账号绑定必须走既有 anti-phishing 通道，新增联邦审计事件。

---

## 5. P3 协议完备与生产纵深（v1.8.0，约 14 周）

**阶段目标**：高安全接入场景（金融/政务级 RP）的协议选项可用；Helm 一条命令起 2+ 副本无粘性部署；合规基线（导出/加密/防篡改）成立。

| # | 工作包 | 内容 | 验收 | 溯源 |
|---|---|---|---|---|
| P3-1 | **resource indicators（RFC 8707）** | authorize/token 接受 `resource` 参数，token 按受众收窄，introspection 返回 aud（建立在 P0-4 之上）；refresh grant 的 scope 收窄（I14）一并处理 | 一个 token 只能内省通过其受众 RS 的校验 | M12、I14 |
| P3-2 | **PAR（RFC 9126）** | `/oauth2/par` + `request_uri` 授权路径 | 标准 RP 库以 PAR 模式跑通 | M12 |
| P3-3 | **private_key_jwt** | `client_assertion` JWT 客户端认证（JWT 用既有 JwkManager 验签设施） | 机密客户端以 RS256 断言通过 token 端点 | M12 |
| P3-4 | **token exchange（RFC 8693）** | 委托/impersonation 最小面 | 标准库互操作测试 | M12 |
| P3-5 | **多实例 HA 收口** | HPA/PDB 进 Helm；备份自动化（pg_dump 定时 + 对象存储）+ 恢复演练 runbook；DR 文档 | 双副本压测无粘性会话；恢复演练一次通过 | M9 收口 |
| P3-6 | **密钥纵深** | JWK 自动轮换任务（消"三步三重启"）；Vault/AppRole 或 KMS 读取器起步 | 自动轮换后旧 token 在过渡期可验、新 token 用新 kid | M15 |
| P3-7 | **可观测升级** | OTel trace 最小接入、JSON 结构化日志、`[METRIC]` 文本行换 Prometheus 原生 counter | Jaeger 看到 login 链路 trace；Grafana 面板用原生指标 | 报告 §4.8 |
| P3-8 | **合规基线** | `GET /api/me/export`（GDPR 导出）；PII 字段级加密（email/phone at-rest）；审计 hash chain | 导出包字段完整；审计链校验工具通过 | M13 |
| P3-9 | **可选后置项** | mTLS、DPoP、CIBA——按真实客户诉求触发，不默认排期 | — | M12 |

---

## 6. P4 战略储备（v2.x 滚动，按市场信号启动）

| 事项 | 触发信号 | 备注 |
|---|---|---|
| SAML 2.0 SP 联邦 | 客户明确无 OIDC 能力 | 工作量大，可先以外置协议网关过渡，原生实现单独立项 |
| LDAP/AD 连接器 | 存量目录客户进入 pipeline | 依赖 P2-1 的 provider 抽象成熟度 |
| per-org issuer / 自定义域名激活（`issuer_override`） | B2B SaaS 白标客户 | 涉及 discovery/JWKS 每租户化，架构冲击大，独立设计评审 |
| 组织策略包 / 审计合规报告 / Agent 治理 | 商业化节奏（commercial.js 承诺项） | 与商业定价策略联动，见 D1 |

---

## 7. 横切纪律（每阶段 Definition of Done）

1. CI 全绿：含 openapi oasdiff、arch-guard、api-diff、错误码/端点同步点检查。
2. 新端点五处同步：openapi.yaml、C++ 内嵌 docs、端点测试脚本、前端、README/docs。
3. 端点脚本测试（test-admin-endpoints / test-oauth2-endpoints 两套体系，用例数以当前脚本版本为准，不写死数字）同步扩展新端点；安全相关路径必须有审计事件。
4. 发版前三件套：五场景性能对比（不劣于 90%）、CHANGELOG、版本六点同步（release-engineering 流程）。
5. 标准 RP 库互操作冒烟（openid-client / authlib / go-oidc）随 CI 每阶段至少跑一次——设施由 P0-9 建设（评审核实：当前仓库内不存在任何互操作测试）。

---

## 8. 决策点（已于 2026-10-10 全部定案）

| # | 决策 | 选项与推荐 |
|---|---|---|
| D1 | **SCIM 归属开源还是付费** | **已定案（2026-10-10）：开源实现，排 P2-6**；P2 期间同步更新 commercial.js 付费模块口径（SCIM 从付费清单移入开源承诺）。定案理由：Keycloak 26.8 已默认免费，收费墙会削弱开源竞争力，商业价值转向审计合规报告/SLA/企业支持。 |
| D2 | **permissions 表命运** | **已定案（2026-10-10）：补全 enforcement**，附加"整合不并行"设计约束——permissions 表达"角色可持有的资源 scope 集"，接入现有 ScopeDecisionEngine 并替代 `requires_admin_role` 硬编码（admin 角色经种子保有全部权限，行为兼容），同时解锁委派管理员（自定义管理角色，如只读管理员）。P0 出设计 ADR，实现排 P1-8。 |
| D3 | **sub 统一的兼容窗口** | **已定案（2026-10-10）：直接硬切**。v1.5.0 起所有签发路径（含 consent 路径）只发/只认 UUID `public_sub`；存量数字形态经 `oauth2_subject_mappings` 一次性内部归一后废弃；release notes 置顶 breaking change。**版本政策（评审修订 1）**：1.x 行为级 breaking change 须搭至少 minor 版本发布，P0 锚点因此由 v1.4.1 提升为 v1.5.0（api-diff 门禁只覆盖公共头，行为级 breaking 无 CI 门禁，此政策补上该缺口）。**RP 侧迁移指引（评审修订 1 加强）**：硬切后同一用户 sub 由数字变 UUID，按旧数字 sub 建账号映射的外部 RP 会出现账号孤儿/分裂——RP 需以次要身份（如 email）合并或重建映射；"让用户重新登录"只解决 fulla 侧，不解决 RP 侧映射分裂。 |
| D4 | **per-tenant issuer 时机** | **已定案（2026-10-10）：维持 P4**（"每租户一套部署"作为过渡方案已写入多租户文档）。 |
| D5 | **username claim 移除时点** | **已定案（2026-10-19）：v1.6.0 移除**（v1.5.0 三处公开承诺到期；进 v1.6.0 Breaking section；随 P1-3 交付）。 |
| D6 | **门③ rbac_rules permissions 扩展** | **已定案（2026-10-19）：接受**——rbac_rules 条目可选 `permissions` 字段，细化规则优先于 `/api/admin/.*→["admin"]` 兜底（DEFAULT DENY 基线不动，additive）；P1-8 三链替换的前提。 |
| D7 | **npm 发布节奏** | **已定案（2026-10-19）：NPM_TOKEN 于 v1.6.0 tag 前提供**；发布前锁定 `fulla-oauth2` 包名；未就绪期间 npm job 手动 dispatch，不阻塞发版。 |
| D8 | **org 品牌进邮件策略** | **已定案（2026-10-19）：默认关 + 分型硬约束**——验证/重置类安全邮件永不携带 org 品牌（硬编码）；邀请邮件允许（`email.allow_org_logo` 仅控邀请）。 |

---

## 9. 风险登记（Top 5）

| 风险 | 影响 | 缓解 |
|---|---|---|
| sub 统一破坏存量 RP 映射 | 高 | 已定硬切（D3）：映射表一次性内部归一 + breaking-change 置顶发布说明；后果与指引：RP 侧按旧数字 sub 的账号成孤儿，需以 email 等次要身份合并/重建映射（发布说明附操作指引），非仅"重新登录" |
| 会话外置（P2-3）引入回归 | 高 | 端口抽象先行、内存实现为默认值、灰度 flag、session-management.md 已有容量公式可预演 |
| 联邦信任链（P2-1）引入新攻击面 | 高 | 复用 anti-phishing owner 归属通道；联邦事件全量审计；上游账号绑定走验证邮件 |
| 排期被安全修复打断 | 中 | 每阶段预留 20% 缓冲；P0 结束即可裁剪范围保版本锚点 |
| SCIM 决策悬置阻塞 P2 排期 | 中 | 已定案（D1：开源），风险关闭；剩余动作是 P2 期间更新 commercial.js 口径 |

---

## 10. 里程碑度量看板

| 指标 | P0 出口 | P1 出口 | P2 出口 | P3 出口 |
|---|---|---|---|---|
| 标准 RP 库 strict 模式零告警 | ✅ | ✅ | ✅ | ✅ |
| 新团队接入耗时（参照 demo） | — | ≤1h | ≤1h | ≤1h |
| 企业 IdP 联邦 E2E | — | — | ✅ 1 家 | ✅ |
| 事件外发（webhook） | — | — | ✅ | ✅ |
| 无粘性副本数 | — | — | 2（冒烟） | 2+（压测） |
| 性能五场景 vs 当前 | ≥90% | ≥90% | ≥90% | ≥90% |
| discovery↔实现 CI 对账零漂移 | ✅ | ✅ | ✅ | ✅ |
| GDPR 导出 / PII 加密 / 审计防篡改 | — | — | — | ✅ |

---

## 11. 遗留项处置（报告条目 → 计划归属，评审修订 1 补齐可追溯性）

| 条目 | 内容 | 处置 |
|---|---|---|
| I8 | issuer_override 存而不用 | P4（D4 已定） |
| I11 | org require_mfa 只拦 org 上下文借用，非成员登录全局强制 | P4 组织策略包（与按组织密码策略/强制 WebAuthn 捆绑） |
| I12 | 角色无层级、无 role-client 绑定、无 org-scoped 角色 | P1-8 显式非目标；backlog，P1-8 落地后重评估 |
| I13 | redis 独立存储模式 refresh_token 被拒 | Won't-fix：该模式 by-design deprecated（postgres 为唯一生产后端，configuration-guide.md:73-74），保留显式拒绝语义 |
| I14 | refresh grant 不支持 scope 收窄 | P3-1（与 resource indicators 一并处理） |
| I17 | org 品牌字段前端零消费 | P0-6 最小切片 + P1-1 完整实现 |
| I18 | org consent-request 不发邮件通知 | P2-5 |
| at_hash / c_hash | 未实现 | N/A 声明：仓库无 implicit/hybrid flow（OIDC 仅要求这两种 flow 下携带），P0-5 对账测试显式标注 N/A |
| offline_access | 未实现，RT 无条件签发 | P3-1 附近：与 refresh 签发策略一并定义 |
| pairwise subject | 仅 public | P3-9 可选后置项 |

---

*计划基线：v1.4.0 调研报告（2026-10-10）。四项决策 D1–D4 已于 2026-10-10 全部定案并落入对应工作包（D3=P0-1 硬切，D2=P0-8 ADR + P1-8 实现，D1=P2-6 开源，D4=P4）。工作包粒度到"可开 issue"级别，P0 各项可直接按仓库 tracking issue 模板（英文，Problem/Evidence/Suggested fix/Acceptance criteria）登记。*
*评审修订 1（2026-10-10）已应用：P0 锚点 v1.4.1→v1.5.0（1.x 行为级 breaking 须搭 minor，政策记入 D3，P1→v1.6.0、P2→v1.7.0 级联）；新增 P0-9 互操作设施工作包；P0-1 补 consent 路径与 #55 既有 session 键；新增 §11 遗留项处置；事实修正：邮件三类（非四类）、端点脚本计数不写死、social_accounts→oauth2_subject_mappings、五场景以 baseline 覆盖为准、审计事件先收敛枚举。GitHub 已同步：milestone 更名 v1.5.0、#255/#262 更新、新增 P0-9 issue。*
