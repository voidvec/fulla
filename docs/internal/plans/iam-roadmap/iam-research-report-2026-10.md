# fulla 作为 IAM 的真实接入场景调研报告

> 版本基线：v1.4.0（branch `release/v1.4.0`，2026-10-09）
> 调研方式：四路并行代码级盘点（OAuth2/OIDC 协议面、身份目录面、前端与接入 DX、企业运维面）+ 竞品公开资料对标。所有仓库内结论均附 `file:line` 证据；"文档声称"与"代码证实"严格区分。
> **状态（2026-12-30 复核）**：**冻结的调研基线**（v1.4.0，2026-10-09）。报告识别的 M1–M15 / I1–I20 缺口已由 v1.5.0–v1.8.0 的 IAM 路线 P0–P3 基本补齐（仅 I8 per-org issuer、I11 org `require_mfa` 范围转入 P4，I12 角色层级 / org-scoped 角色留在 backlog）；本文的留存价值是 M#/I# 编号的定义与证据，供 [iam-improvement-roadmap-2026-10.md](iam-improvement-roadmap-2026-10.md)、GitHub [#420](https://github.com/voidvec/fulla/issues/420) 的 "Known dispositions" 表与 AI 路线图（I14）引用。正文中的能力评估与竞品对标是 2026-10 时点快照，不作现状引用。

---

## 一、执行摘要

fulla 是一个 **协议内核质量很高、但企业 IAM 外围能力薄弱** 的产品。

**结论一句话**：按真实企业/应用接入场景衡量，fulla 当前是一个优秀的**开发者侧 OIDC 授权服务器 / 轻量 CIAM 内核**（OAuth2 核心流程实现深度和代码卫生显著优于同体积竞品），但**还不是能承接企业 IAM 全链路的产品**——企业身份联邦（SAML/LDAP/SCIM/OIDC 上游）为零、目录互操作为零、品牌化消费链断裂、多实例水平扩展未闭环，且存在数个第三方 RP 接入即踩坑的协议级缺陷（sub 漂移、userinfo 不按 scope 门控等）。

**能力域总评**（✅ 可用于生产 / 🟡 部分实现 / ❌ 缺失）：

| 能力域 | 评级 | 一句话判断 |
|---|---|---|
| OAuth2/OIDC 核心（4 种 grant、内省、撤销、consent） | ✅ | 实现深度好，安全细节到位（一次性 code、family 撤销、PKCE 默认强制） |
| OIDC 互操作细节（claims 语义、会话管理） | 🟡 | sub 双形态漂移、scope→claims 门控缺失、无 at_hash、无 Session Management |
| 高安全协议扩展（PAR/JAR、mTLS、DPoP、token exchange） | ❌ | 全部缺失，金融/政务级接入不可行 |
| MFA | 🟡 | TOTP + 真 FIDO2 WebAuthn（亮点）；恢复码生成齐全但登录时无法消费；无 SMS/Email OTP、无受信设备 |
| 目录与多租户 | 🟡 | org 模型深（邀请/继任/consent 工作流）；无 group/team 层、org 无隔离边界、无 org 角色 |
| RBAC | 🟡 | permissions 表零 enforcement（摆设），实际授权全靠 OAuth2 scope 模型 |
| 品牌化/白标 | ❌ | org 的 logo/主色/issuer_override 均入库入 API，但**运行时零消费** |
| 邮件 | ❌ | 纯文本、C++ 硬编码英文拼接，无模板/HTML/多语言 |
| 应用接入 DX | 🟡 | Python/Go SDK 完整、文档质量高；无 JS/Java SDK、无框架中间件、无可拷贝 demo 应用 |
| 企业联邦（SAML/LDAP/SCIM/OIDC-in） | ❌ | 全库零命中，路线图中的 OIDC-in 尚未实现 |
| 事件外发（webhook） | ❌ | 唯一出站调用是 back-channel logout |
| 部署与 HA | 🟡 | Compose/Helm/迁移机制成熟；但 SSO 会话、限流器、challenge 全在进程内存，replica>1 不可直接运维 |
| 可观测性 | 🟡 | Prometheus 8 指标 + 审计事件 30+ 种；无 OTel、无 JSON 结构化日志、无 SIEM 导出 |
| 合规与隐私 | 🟡 | 注销=软删+匿名化、审计分区留存；无数据导出、无防篡改、PII 无字段加密 |
| SCIM/LDAP 目录互操作 | ❌ | 孤岛身份源，无法嵌入既有企业目录生态 |

**最重要的 6 个发现**（详见第五、六节）：

1. **sub 随签发路径漂移**：同一用户在 login 路径拿到 UUID 形态 `public_sub`，在 authorize 静默路径**和 consent 路径**拿到数字 id 形态——第三方 RP 按 sub 建用户映射会直接踩坑（`SessionController.cc:1035` vs `AuthorizationEndpointController.cc:454`、`SessionController.cc:1217,1501-1503`）。
2. **README.md:37 声称的 front-channel logout 代码中不存在**（仅 back-channel 已实现，且无 `sid` claim）。
3. **恢复码是"装饰品"**：生成、哈希存储、展示下载全链路齐全，但登录验证路径 `/oauth2/mfa/verify` 只比对 TOTP，无任何消费恢复码的代码——用户丢了 TOTP 设备即被锁死。
4. **品牌化"数据就绪、消费为零"**：org 的 `logo_uri`/`primary_color`/`issuer_override` 三字段入库入 API，但登录页/consent 页不显示 client 名称与 logo、issuer 全局唯一（官方建议是"每租户跑一套 fulla"）。
5. **access token 无受众（audience）模型**：RFC 8707 resource indicators 未实现，`audience` 列从不写入——一个 access token 可访问该用户所有受保护资源，微服务/phantom-token 架构的按 RS 收窄令牌做不到。
6. **多实例水平扩展未闭环**：SSO 会话（Drogon 进程内存）、失败限流器（进程内单例）、WebAuthn challenge/consent nonce（进程内存）——官方文档自认"multi-instance requires shared storage, future work"。

---

## 二、调研范围与方法

- **代码盘点**：四路并行只读探索，覆盖 `libs/oauth2`、`libs/identity`、`libs/drogon`、`libs/storage-*`、`apps/server`（openapi.yaml 92 个 path、38 个迁移）、`frontends/admin`（12 个管理页面）、`frontends/user`、`clients/python`、`clients/go`、`deploy/`、`docs/`、`website/`。
- **未完成标记扫描**：全库 grep TODO/FIXME/NotImplemented/未实现——C++/前端源码近零命中，债务主要以"整块能力缺失"和文档显式 roadmap（`docs/domains/multi-tenancy.md:118-137`、`website/src/pages/commercial.js`）形式存在，代码卫生优秀。
- **竞品对标**：Keycloak 26.x（2026-10 已到 26.8）、ZITADEL v4、Authentik、Logto、Auth0（商业基准），依据官方发布说明与文档（见第九节参考资料）。
- **口径约定**：✅=原生可用且完整；🟡=部分实现（注明缺口）；❌=缺失。
- **复核**：2026-10-10 对全部高权重论断完成第二轮源码行级复核（sub 双形态注释、恢复码无消费路径、front-channel 零实现、userinfo 无 scope 门控、audience 不写入、discovery 元数据、锁定阶梯、PBKDF2 参数、openapi 92 路径等均逐一确认无误），并据二次检索修正竞品矩阵三处定级（Authentik 设备流应为 ✅、Keycloak CIBA 实为 preview、ZITADEL 不支持 CIBA）。

---

## 三、项目定位与架构概况

fulla 自我定位是"C++17 高性能开源 IAM 内核"：Drogon + PostgreSQL 14+ + Redis 7，8 个 CMake 包分层（common / oauth2 / identity / drogon / storage×3），`arch-guard` 在 CI 中强制 Domain 层不依赖 Drogon。三种消费形态：Docker/Helm 成品、`find_package` 嵌入式 C++ SDK（v1.x 承诺公共头文件源码级 SemVer）、Python/Go HTTP 客户端 SDK。AGPL-3.0 + open-core（商业页明确五项企业能力——SCIM 目录同步、组织策略包、审计合规报告等——**全部尚未实现**，`website/src/pages/commercial.js:85-105` 自述 "none of these are available today"）。

仓库自带与 Keycloak 26.7.1 / Ory Hydra v26.2.0 / ZITADEL v4.17.1 的同机基准（`benchmarks/competitors/results/COMPARISON.md`）：五场景全部领先（discovery 87.5k QPS、client_credentials 14.4k QPS 等）。性能是其真实且可复验的差异化卖点。

**接入形态判断**：当前实际可承接的场景是——① 中小团队的自建 OIDC Provider（社交登录 + 密码 + TOTP/Passkey + 授权码接入自研/第三方应用）；② C++ 服务嵌入授权引擎；③ 高吞吐 m2m 签发/内省。尚不能承接：企业 SSO 对接（AD/Entra/Okta）、B2B SaaS 多租户白标、合规审计输出、多副本生产部署。

---

## 四、真实接入场景功能覆盖矩阵

### 4.1 OAuth2/OIDC 协议面

**已实现且质量良好**（证据为代码级）：

| 能力 | 证据与质量要点 |
|---|---|
| 授权码 + PKCE | code 哈希存储、600s TTL、Postgres 原子 CAS 一次性消费（`PostgresGrantRepository.cc:199`）、redirect_uri 逐字节精确匹配（`Client.h:94`）、PKCE 默认强制（`require_pkce=true`，RFC 9700 方向）、state 强制、错误回跳符合 RFC 6749 §4.1.2.1 |
| refresh 轮换 | 原子作废旧 RT + 复用检测触发 **family 整族撤销**（`TokenService.cc:507-671`），审计事件 `refresh_token_reuse_detected` |
| client_credentials | 仅 CONFIDENTIAL、scope 按 client 注册 allowlist 校验、org-owned 客户端带 org_id anchor（`TokenEndpointController.cc:1199-1417`） |
| device flow（RFC 8628） | 完整：`authorization_pending`/`slow_down`+interval 自增/`expired_token`、approved→consumed 原子 CAS（`TokenEndpointController.cc:1418-1912`）；审批在 admin 端 `/oauth2/device/approve` |
| introspect / revoke | RFC 7662 / RFC 7009，access+refresh 双类型，客户端认证而非 Bearer |
| discovery / JWKS | OIDC + RFC 8414 双元数据；JWKS Cache-Control 3600s |
| userinfo | Bearer + openid scope 强制，M2M token 拒绝 |
| consent 引擎 | 三层判定（client allowlist → DB 驱动 admin-scope → 按 scope 粒度用户同意）、服务端一次性 CSRF nonce、防钓鱼 owner 归属标签由服务端 context 派生 |
| end_session + back-channel logout | id_token_hint RS256 端到端验签 + sub 匹配；logout_token JWT 推送全部登记 `backchannel_logout_uri` 的 RP |
| DCR（RFC 7591） | 存在但 **admin-gated**（开放注册未开放），缺 RFC 7592 管理面 |
| acr/amr/auth_time、prompt/max_age/nonce | 全链路实现（`TokenService.cc:419-463`），prompt=select_account 明确不实现且不广告 |

**缺失**（逐项，全库零命中）：

| 特性 | 竞品常态 | 影响 |
|---|---|---|
| PAR（RFC 9126）/ JAR（RFC 9101）/ `claims` 参数 | Keycloak/Zitadel/Auth0 支持 | 企业级 RP 的请求完整性、签名请求、精细 claims 控制不可用 |
| resource indicators（RFC 8707） | Keycloak/Zitadel 支持 | `audience` DTO 字段存在但签发路径从不写入——令牌不按 RS 收窄 |
| DPoP（RFC 9449） | Keycloak（preview） | 无发送方约束令牌 |
| mTLS 客户端认证（RFC 8705）/ private_key_jwt | 竞品普遍支持 | discovery 仅 basic/post；金融/政务接入不可行 |
| token exchange（RFC 8693）/ CIBA | Keycloak 支持 | 无委托/无推送式认证 |
| response_type=token/hybrid、JARM | 部分竞品支持 | 隐式流不支持（OAuth 2.1 方向正确，但影响个别旧集成） |
| OIDC Session Management（check_session_iframe）/ front-channel logout | Keycloak/Zitadel/Authentik 支持 | RP 无法在浏览器侧实时感知 OP 会话状态 |
| at_hash / c_hash | OIDC Core 标准 | 严格 RP 库会告警 |
| pairwise subject | 竞品普遍支持 | 跨 client 可关联用户（privacy 弱化） |
| offline_access scope 语义 | OIDC 标准 | RT 无条件签发，与 offline_access 无关 |
| Webfinger、userinfo POST | 标准件 | 小 |
| PKCE 仍允许 `plain` 且被广告；method 省略时还默认 plain（`AuthorizationEndpointController.cc:412`） | RFC 9700 建议 S256-only | 轻度 |

**互操作缺陷（接入即踩坑级）**：

- **sub 双形态**：login 路径发 `public_sub`（UUID），authorize 静默路径与 consent 路径发内部数字 id（`AuthorizationEndpointController.cc:454,882`、`SessionController.cc:1217,1501-1503` vs `SessionController.cc:1035`）；靠 `oauth2_subject_mappings` 双键兜底（`V006__oauth2_scopes.sql:26-33`）。RP 侧 subject 不稳定是协议正确性问题。
- **userinfo 不按 scope 门控**：name/username/picture/email 只要有 openid 就全量发出（`TokenEndpointController.cc:2128-2164` 无 scope 分支），违反 OIDC Core §5.4。
- `username` 非标准 claim 名（应为 `preferred_username`）；discovery `scopes_supported` 漏报 `org` 与资源 scope 族。
- access/refresh token 为不透明随机串（DB 存哈希）——资源服务器必须内省，不能本地验 JWT（设计取舍，但需在接入文档显著声明；配合无 audience 模型放大了"令牌过宽"问题）。

### 4.2 认证与凭证面

- **密码**：PBKDF2-SHA256 310k 迭代（`PasswordHasher.h:8-19`，OWASP 2023）；legacy SHA-256 哈希默认直接拒绝，可经 `auth.allow_legacy_hash` 显式窗口开启验证并在窗口内登录时自动 rehash 升级（`AuthService.cc:340-352`），防枚举 timing equalizer。**注意**：`TECH_SPECS.md:94-95` 仍写"SHA-256+salt"——已过时失真。
- **密码策略**：仅"最小长度（默认 8）+ 字符白名单正则"；无复杂度组合、无密码历史、无有效期、无常见密码黑名单。
- **锁定**：渐进锁定 5/10/15/20 次 → 1min/5min/30min/1h + IP 级限流 + 四层整体限流（nginx limit_req → Drogon Hodor token bucket → 应用内失败滑窗 → 账户锁定），这块纵深在开源 IAM 里属于第一梯队。
- **MFA**：TOTP（RFC 6238）；WebAuthn 真 FIDO2 验证（libcbor+OpenSSL ES256，W3C L2，signCount 克隆检测）；org 级 `require_mfa` 门控（但只拦"借用 org 上下文"，不是成员登录全局强制）。**缺口**：恢复码不可用于登录（`MfaController.cc:926-930` 仅 TOTP）；无 SMS/Email OTP；无受信设备；WebAuthn 凭据无删除端点。
- **社交登录**：Google/WeChat/GitHub 三家硬编码 controller/service，账号绑定/解绑完整；**无通用 upstream provider 抽象**，新增一家 = 手写一个 controller+service。
- **注册**：开放注册 + 邮箱验证 + 强制首登改密；**无系统级邀请制注册**（邀请模型只存在于 org 域）。

### 4.3 目录与多租户面

- **org 模型是亮点**：成员 M:N（owner/admin/member）、邀请闭环（72h、hash-at-rest）、owner 继任提名/自动生效、org 一致同意 + consent-request 审批工作流、org-scoped token（`org_ctx` claims + 实时成员复查）。
- **缺口**：无 group/team 层（user↔org 直连，无嵌套）；`users.org_id` 为废弃只读列；**org 不是隔离边界**（管理员跨 org 可见，无 org-scoped 过滤）；org 无 update/delete API；角色全局无 org 域（`multi-tenancy.md:118-133` 自认五项 not-yet，官方建议硬隔离"每租户一套 fulla"——这等于宣布当前多租户不适合 B2B SaaS 白标场景）。
- **用户模型**：21 列固定 schema（V033 自述"profile minimal set"，仅 display_name/avatar_url 两个 profile 字段）；**无自定义属性/profile jsonb/app_metadata**——RP 想拿业务 claim 无处安放，也无 claims 映射机制（唯一派生 claim 是 org_ctx）。

### 4.4 授权面

- 实际授权主力是 **OAuth2 scope 体系**：DB scope 目录 + `ResourceScopeRegistry` 声明式 (path,method)→scopes + All/Any/impliedBy 蕴含 + 三重检查（client 限制 + 角色 + consent）——这套设计是可用的。
- **RBAC 名存实虚**：roles/permissions/user_roles/role_permissions 四表齐建，但 `role_permissions` 全代码仅迁移 seed 命中，零 enforcement（`docs/domains/rbac-guide.md:11` 自述"simplified to role-based URL interception"）；无角色层级、无 role-client 绑定、无 org-scoped 角色、无 ABAC/policy engine。另：admin-scope 判定存在**两条并行链路**——`oauth2_scopes.requires_admin_role` 列经 `OAuth2Plugin.cc:566-585` 注入谓词由 `ScopeDecisionEngine.cc:31-36` 消费，以及 `IdentityService.cc:227-240` 的第二套硬编码集合（admin/admin:read/admin:write/user:manage/settings:manage，被 `validateUserRolesForScopes` 消费）。

### 4.5 管理控制台与用户门户

- **admin（12 个管理页面，10 个功能模块）**：Dashboard/Applications/Users/Logs/Tokens 有基本 CRUD（其中 Users/Logs/Tokens 有搜索分页，Applications/Roles/Scopes 没有）；**组织管理只有列表+创建**——后端 `GET /api/admin/organizations/{slug}`、`transfer-ownership` API 已就绪但无 UI；系统设置页只读（OIDC 密钥无轮换操作、scopes 不可编辑）；无邮件模板、无品牌定制、无邀请管理页面。
- **user 门户**：覆盖较全（登录/注册/找回/MFA/WebAuthn/社交绑定/已授权应用/我的应用自助注册+secret 轮换/组织全家桶 791 行页面）。**缺口**：登录页不显示 client 名称/logo（`client_id` 仅用于授权流恢复，`LoginPage.vue:88-105`）；consent 页只显示服务端派生的 owner 归属标签与 org 横幅（`ConsentPage.vue:39-57`），不消费 client 的名称/logo/品牌字段；无组织切换器；scope 描述依赖前端固定字典（`ConsentPage.vue:75-89`，已 i18n 化，但新增资源 scope 需改前端代码）。
- admin 登录走 JSON-mode `/oauth2/login` + PKCE 工具函数，不是标准浏览器 OIDC redirect 流（router 注释自述删除了 CallbackPage）——功能可用但与"自家产品吃自家狗粮"的最佳实践有差距。

### 4.6 品牌化、邮件与 i18n

- **品牌化断裂**（本报告 Top 发现之一）：org `logo_uri`/`primary_color`/`issuer_override` 入库入 API（`openapi.yaml:635-637`）但前端 grep 零消费；issuer 全局唯一；邮件链接域名取全局 `config.frontend.url`（`EmailVerificationService.cc:112-116`）。
- **邮件**：端口抽象（IEmailSender）+ Console/SMTP(libcurl) 两实现；三类业务邮件（验证 `EmailVerificationService.cc:120` / 重置 `PasswordResetService.cc:137` / org 邀请 `OrgMemberService.cc:990`；admin bootstrap 仅标记邮箱验证状态、不发邮件）正文全部是 C++ 字符串拼接的**英文纯文本**，无模板引擎、无 HTML、无变量系统、无测试发送、无管理 UI。
- **i18n**：前端 vue-i18n 仅 en/zh-CN；后端错误协议层英文、应用层 ErrorCatalog 中文硬编码混杂（`ErrorCatalog.cc:287,295`），无 Accept-Language 协商，authorize 不读 `ui_locales`；服务端兜底登录页 `login.csp` 硬编码英文。

### 4.7 应用接入 DX

- **已有**：`build-an-app.md` 指南、oidc-guide 含 Node/Python/Go 三段标准库示例；Python SDK（手写 auth-code+PKCE+refresh 轮换 & m2m 预刷新/401 重试）+ Go SDK（78 operations 生成 + 手写 authcode/m2m）；C++ 嵌入双示例（CI 验证）；Swagger UI 运行时可用；openapi 单源 + oasdiff breaking 门禁。
- **缺口**：**无 JS/Node/Java SDK、无 React/Vue 组件、无 express/django/spring/next-auth/passport 中间件**；`examples/` 没有一个"用 fulla 登录的第三方 Web 应用 demo"；DCR 端点存在但无文档无 UI。真实第三方团队接入 = 自己拿 openid-client 照文档拼。

### 4.8 部署、HA 与可观测性

- **成熟面**：`--migrate-only` 一次性迁移 + Helm pre-hook Job（含 rollback 策略说明）、nginx TLS/HSTS/限流、liveness/readiness、cosign 签名 + SBOM、审计月分区自动维护（分布式锁内）、Redis 延迟双删失效、优雅停机顺序。
- **未闭环（生产单点根因）**：SSO 会话是 Drogon **进程内存** session（多副本需粘性会话）；应用内失败限流器进程内单例（`docs/operate/configuration-guide.md:212-215` 自认 future work）；WebAuthn challenge 与 consent_csrf nonce 进程内存（同 :343）；Helm 无 HPA/PDB，in-chart PostgreSQL 默认无持久化、Redis 单副本无持久化；无读写分离、无自动备份（仅手动 pg_dump runbook）、无 DR 文档。
- **可观测**：Prometheus 8 指标（其中业务指标靠 `[METRIC]` 日志文本行实现，非原生 counter）、Request-ID 贯穿、审计事件 30+ 种；**无 OpenTelemetry/tracing、无 JSON 结构化日志、无慢查询日志、无 SIEM 导出格式**。

### 4.9 企业联邦与生态集成（最大空白）

- SAML 2.0（SP 或 IdP）、LDAP/AD 连接器、SCIM 2.0、通用 OIDC 上游 brokering：**全库 grep 零命中**。上游集成仅三家硬编码社交。
- 无 webhook/event hook（唯一出站是 back-channel logout）。
- 无 KMS/HSM/Vault 集成（仅文档一句"建议用 Vault"）；JWK 轮换 = 手动三步三重启，无自动轮换；client secret 无 TTL。
- 审计无导出通道（CSV/SIEM/webhook 均无）、分区只建不删（无保留期删除策略）。

### 4.10 合规与隐私

- 已有：自助注销=匿名化+软删+审计、token/grant 过期清理、审计 12 个月回看窗口、TIMESTAMP WITH TIME ZONE 全线。
- 缺失：GDPR 自助数据导出（无 `/api/me/export` 类端点）、无硬清除流程、PII 无字段级静态加密、审计无防篡改（hash chain/签名）、无数据驻留选项。SOC2/ISO 类合规报告在商业页仅是规划。

---

## 五、缺失功能模块清单（整块缺失，按真实接入影响排序）

| # | 模块 | 影响场景 | 证据 |
|---|---|---|---|
| M1 | **企业身份联邦**：OIDC 上游 brokering、SAML 2.0 SP、LDAP/AD 连接器 | 对接 Entra ID/Okta/AD 的企业客户 SSO——企业 IAM 第一刚需 | 全库 grep `saml\|ldap\|scim` 零命中；`website/src/pages/commercial.js:33` 自认 OIDC-in 在 roadmap |
| M2 | **SCIM 2.0 目录同步 server**（/scim/v2/Users、Groups） | Okta/Entra ID 作为 IdM 供给 fulla 用户（joiner-mover-leaver） | 零命中；商业页列为付费模块（未实现） |
| M3 | **Webhook / 事件外发** | 下游应用同步用户状态、SIEM 消费、审计外推 | 全库 grep `webhook` 零命中 |
| M4 | **品牌化/白标消费链**（登录页/consent 页 client 显示名+logo、per-org issuer/域名、邮件模板） | B2B SaaS 多租户场景的底线能力 | 数据入库零消费；`multi-tenancy.md:122-136` |
| M5 | **JS/Node/Java SDK + 框架中间件 + 第三方应用 demo** | 第三方开发团队接入效率 | `clients/` 仅 go/python；examples/ 无 web demo |
| M6 | **用户自定义属性 + claims 映射机制** | RP 按需取业务 claim（租户 ID、部门等） | V033 minimal set；无 jsonb、无映射表 |
| M7 | **会话治理**（会话清单、按设备/全设备撤销） | 用户"退出所有设备"、管理员应急踢会话 | `session-management.md:106` 自认不暴露 live session inventory |
| M8 | **审计导出与保留策略**（CSV/SIEM/外发 + 自动删除） | 合规审计（SOC2/等保） | AuditService 仅分页查询 |
| M9 | **多实例水平扩展支撑**（session 外置 Redis、共享限流、共享 challenge 存储） | 生产可用性与容量伸缩 | configuration-guide.md:215,343 自认 future work |
| M10 | **用户批量导入/生命周期自动化**（CSV/LDAP import、批量操作） | 存量用户迁移 | UserAdminService 仅单用户 CRUD |
| M11 | **邮件模板系统**（HTML、多语言、变量、per-org 品牌、管理 UI） | 生产级通知邮件 | 四处 C++ 硬编码拼接 |
| M12 | **高安全协议扩展**（PAR、resource indicators、private_key_jwt、mTLS、token exchange、DPoP、CIBA） | 金融/政务/大型企业合规接入 | 逐一零命中（见 4.1 表） |
| M13 | **GDPR 数据导出 / PII 加密 / 审计防篡改** | 隐私合规 | grep 零命中 |
| M14 | **组织管理 admin UI/API 补全**（org 编辑/删除/成员管理界面） | 日常运维 | org 无 update/delete 端点；admin 仅列表+创建 |
| M15 | **KMS/HSM 集成与密钥自动轮换** | 密钥安全纵深 | JwkManager 手动三重启；无 KMS 适配 |

---

## 六、实现不完整功能点清单（代码存在但残缺/失真）

> 这一节是调研的高价值增量：不是"没有"，而是"有但会坑人"。每项都应在下个 minor 版本修掉。

| # | 功能点 | 残缺/失真详情 | 证据 |
|---|---|---|---|
| I1 | **sub 主体标识漂移** | login/consent 发 UUID public_sub，authorize 静默路径发数字 id；RP 账户映射不稳定 | `SessionController.cc:1035` vs `AuthorizationEndpointController.cc:454,882`；`TokenEndpointController.cc:2273` 自认 dual-key |
| I2 | **恢复码无法用于登录** | 生成/存储/展示齐全，`/oauth2/mfa/verify` 仅 TOTP 比对，无恢复码消费路径——锁死丢设备用户 | `MfaService.cc:89-103`（生成）vs `MfaController.cc:926-930`（验证仅 TOTP） |
| I3 | **userinfo 不按 scope 门控** | name/username/picture/email 只查 openid 即全量发布，违反 OIDC §5.4 | `TokenEndpointController.cc:2128-2164` |
| I4 | **README 声称 front-channel logout** | 代码仅 back-channel（且 logout_token 无 `sid`，多会话 RP 无法定位） | `README.md:37` vs `LogoutToken.h:9-13`（设计注释自认 gap） |
| I5 | **oidc-guide 的 id_token claims 文档失真** | 文档称 id_token 含 name/email 等 profile claims，代码从不含；userinfo 发非标准 `username` 而非 `preferred_username` | `docs/domains/oidc-guide.md:64-104` vs `TokenService.cc:402-490` |
| I6 | **TECH_SPECS 密码哈希描述过时** | 写"SHA-256+salt"，实际 PBKDF2-SHA256 310k（#103 已迁移） | `TECH_SPECS.md:94-95` vs `PasswordHasher.h:8-19` |
| I7 | **audience 列空转** | DTO/DB 有字段，签发路径从不写入，introspection 的 aud 恒空 | `Dto.h:117`、`TokenService.cc:336-353` |
| I8 | **issuer_override 存而不用** | org 表有列，discovery/token issuer 全局唯一 | `multi-tenancy.md:122` 自认 |
| I9 | **discovery 元数据漂移** | `scopes_supported` 漏 `org` 与资源 scope 族；C++ 内嵌 API docs grant enum 漏 device_code | `DiscoveryController.cc:144-148`；`TokenEndpointController.cc:77` |
| I10 | **permissions 表零 enforcement** | 四表齐建、种子齐全，无任何代码读取 role_permissions 做鉴权 | `rbac-guide.md:11`；全库 grep |
| I11 | **org require_mfa 语义过窄** | 只拦"借用 org 上下文"，非组织成员全局登录强制 | `OrgContextGate.cc:169-178` |
| I12 | **RBAC 角色无层级/无绑定维度** | 无 role hierarchy、无 role→client、无 org-scoped role | `Roles.h` 无相关列；`multi-tenancy.md:126` |
| I13 | **Redis 独立存储模式 refresh_token 拒绝** | deprecated 组合模式下显式 unsupported | `OAuth2Plugin.cc:877-893` |
| I14 | **refresh grant 不支持 scope 收窄** | OAuth2 标准语义（请求窄 scope）未实现 | `TokenService.cc:507-671` |
| I15 | **WebAuthn 凭据无删除端点** | 用户无法移除遗失的 passkey | WebAuthnController 无 delete 路由 |
| I16 | **post_logout_redirect_uri 复用 redirect_uris** | 无专用注册面，校验存在但语义混用 | `SessionController.cc:2413-2460`；迁移无专列 |
| I17 | **org 品牌/logo 字段前端零消费** | admin 建组表单可填 logo_uri，但无处渲染 | `OrganizationsPage.vue:21`；grep 全前端零命中 |
| I18 | **org consent-request 不发邮件通知** | 审批只在门户内队列，利益相关方无感知 | OrgMemberService 无邮件调用 |
| I19 | **PKCE 仍允许 plain 且被广告** | RFC 9700 建议 S256-only；method 省略时还默认 plain（`AuthorizationEndpointController.cc:412`） | `DiscoveryController.cc:168-170` |
| I20 | **TokenService.h 过时注释** | "NOT YET WIRED INTO PRODUCTION"——实际已接线 | `TokenService.h:39-44` |

---

## 七、竞品对标分析

### 7.1 对标对象

- **Keycloak 26.x**：开源 IAM 事实标准（仓库基准中即含 26.7.1）。
- **ZITADEL v4**：主打 B2B 多租户 + Audit Trail 的开源 IAM（基准中含 v4.17.1）。
- **Authentik**：开源、flows/policies 极灵活的 IdP。
- **Logto**：开发者体验优先的新一代 CIAM。
- **Auth0**：商业 SaaS 基准线（用于标定"商业产品水位"）。

### 7.2 能力矩阵（fulla v1.4.0 vs 竞品，✅ 原生 / 🟡 部分·扩展·付费 / ❌ 缺失）

| 能力 | fulla | Keycloak 26 | ZITADEL v4 | Authentik | Logto | Auth0 |
|---|---|---|---|---|---|---|
| 授权码+PKCE / CC / refresh 轮换 | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| 设备流 | ✅ | ✅ | ✅ | ✅ | ❌ | ✅ |
| Token 内省/撤销、JWKS、discovery | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| PAR / JAR | ❌ | ✅ | ✅ | ✅ | ❌ | ✅ |
| Resource indicators (aud) | ❌ | ✅ | ✅ | 🟡 | 🟡 | ✅（audience） |
| Token exchange | ❌ | ✅ | 🟡 | ❌ | 🟡 | ✅ |
| mTLS / private_key_jwt | ❌ | ✅ | ✅ | 🟡 | ❌ | ✅ |
| CIBA | ❌ | 🟡（preview） | ❌ | ❌ | ❌ | ✅ |
| TOTP MFA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| WebAuthn/Passkey | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| SMS/Email OTP | ❌ | 🟡（扩展） | ✅ | 🟡（flow 自建） | ✅ | ✅ |
| 恢复码 | 🟡（不可用） | ✅ | ✅ | ✅ | ✅ | ✅ |
| 社交登录 | ✅（3 家硬编码） | ✅（可扩展） | ✅ | ✅ | ✅（connector 生态） | ✅ |
| SAML（SP 联邦） | ❌ | ✅ | ✅ | ✅ | 🟡（企业版 connector） | ✅ |
| SAML（作为 IdP，RP 接入） | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ |
| LDAP/AD 用户联邦 | ❌ | ✅ | ✅ | ✅ | ❌ | 🟡（AD connector） |
| SCIM 2.0 | ❌ | ✅（26.2 实验、26.8 起正式） | ✅ | 🟡（企业版） | 🟡（企业版） | ✅ |
| OIDC 上游 brokering（通用） | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ |
| 组织/多租户 | 🟡（org 无隔离/白标） | ✅（realm + orgs） | ✅（组织为一级公民） | ✅（tenants） | ✅（organizations） | ✅ |
| 组/团队层 | ❌ | ✅（group + IDP mappers） | ✅ | ✅ | 🟡 | ✅ |
| RBAC 细粒度权限 | 🟡（permissions 摆设） | ✅ | ✅ | ✅（policy 引擎） | ✅ | ✅ |
| 自定义用户属性/claims 映射 | ❌ | ✅（protocol mappers） | ✅ | ✅（property mappings） | 🟡（custom JWT claims） | ✅（actions） |
| Webhook/事件外发 | ❌ | 🟡（事件 SPI） | ✅（actions/callout） | 🟡（事件+通知） | 🟡 | ✅（Actions/日志流） |
| 登录页品牌定制 | ❌（数据就绪未消费） | ✅（theme） | ✅（per-org 品牌+域） | ✅（branding） | ✅（sign-in 编辑器） | ✅（Universal Login） |
| 邮件模板定制 | ❌（硬编码） | ✅（freemarker） | ✅ | ✅ | ✅ | ✅ |
| 管理控制台成熟度 | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ |
| 会话管理（枚举/踢设备） | ❌ | ✅ | ✅ | ✅ | 🟡 | ✅ |
| 审计合规（导出/防篡改/保留） | 🟡（仅查询+分区） | 🟡（事件库+扩展） | ✅（audit trail 为卖点） | 🟡 | 🟡 | ✅（日志流/合规包） |
| SDK 生态 | 🟡（Python/Go） | 🟡（社区各语言） | ✅（多语言官方） | 🟡 | ✅（JS 生态最佳） | ✅（全语言） |
| 多实例水平扩展 | ❌（进程内存态） | ✅（Infinispan 集群） | ✅（原生分布式，默认 CockroachDB） | ✅ | ✅ | ✅（SaaS） |
| KMS/HSM | ❌ | 🟡（PKCS11） | 🟡 | ❌ | ❌ | ✅ |
| 性能（同机 wrk 对比） | **✅ 五场景全部第一** | 基准内 | 基准内 | 未测（通常低于 fulla） | 未测 | 未测（SaaS） |
| 嵌入式引擎 SDK（C++ find_package） | **✅（独有）** | ❌ | ❌ | ❌ | ❌ | ❌ |

（竞品列依据各自官方文档/发布说明，见第九节；fulla 列全部为本次代码级盘点结论。）

### 7.3 定位差异分析

- **vs Keycloak**：fulla 功能广度约为 Keycloak 的 40–50%——协议子集 + 社交 + 轻 org；Keycloak 26 的原生 SCIM（26.2 实验引入、26.8 起正式支持）、LDAP/SAML 联邦、realm 级多租户、PAR/token exchange 均为 fulla 空白。fulla 的反超点：性能（同机基准 1.5–2.6x）、冷启动 1.26s、内存占用、**C++ 可嵌入 SDK**（Keycloak 只能进程外部署）、代码卫生（几乎零 TODO vs Keycloak 的历史包袱）。
- **vs ZITADEL v4**：ZITADEL 把"组织 + 审计 + B2B"做成了一等公民（SCIM/LDAP/SAML 联邦、per-org 品牌与域名、audit trail）——恰好是 fulla 全部空白的领域；而 fulla 的 org 模型（邀请/继任/consent 工作流）在细节上反而不差，缺的是隔离边界与消费链。
- **vs Authentik**：Authentik 的 flows/policies 引擎（可视化编排认证流）与 forward-auth outpost 代理集成是独门；fulla 无任何等价物，但 fulla 的四层限流纵深与授权码安全细节更扎实。
- **vs Logto**：Logto 证明"开发者体验优先的窄协议 IAM"是可行定位——它同样不做 SAML IdP（企业版才给 SAML connector），但它的 JS SDK/中间件/品牌化编辑器是 fulla 在 DX 赛道应对标的样板。
- **vs Auth0**：差距是全维度的（连接器生态、Actions、Universal Login、合规包），但 Auth0 也标定了商业水位：fulla 的 open-core 商业规划（SCIM/策略包/审计合规）与 Auth0 的付费层高度重合，方向合理，问题是**免费层与付费层之间目前没有任何一档能承接企业场景**。

**综合判断**：fulla 在"高性能 OIDC 内核"这条赛道上没有直接开源竞品（Ory Hydra 最接近但无用户面/管理面），差异化真实；但在"IAM"这个完整语义上，与 Keycloak/ZITADEL 的差距主要在**外围生态**而非协议内核——这决定了改进路线应优先补外围，而不是继续堆协议细节。

---

## 八、改进建议（分阶段、可落地）

### 阶段一：正确性与可信度修复（建议 v1.4.x，都是小改动大收益）

1. **统一 sub 签发**：authorize 静默路径改用 `public_sub`（或全部改内部 id 并在 discovery 声明），一次性消除 RP 映射漂移。切入点：`AuthorizationEndpointController.cc:454,882-889`。
2. **userinfo scope 门控**：name/username/picture 归 profile、email/email_verified 归 email。切入点：`TokenEndpointController.cc:2128-2164`；顺带把 `username` 换成标准 `preferred_username`（保留旧 key 一个版本）。
3. **恢复码登录路径**：`/oauth2/mfa/verify` 增加备份码哈希比对+消费（存储/展示已就绪，纯增量）。切入点：`MfaController.cc:926-930`。
4. **文档对齐**：README 删除 front-channel 声称（或标注 roadmap）、oidc-guide id_token claims 章节改写、TECH_SPECS 哈希描述更新、discovery `scopes_supported` 补全、PKCE 限 S256-only。
5. **登录/consent 页显示 client 显示名**：consent context 已有 owner 归属标签机制，把 client_name/logo 一并下发渲染——品牌化消费链的最小切片。
6. **audience 最小实现**：token 签发写入 `aud=[client_id]`，introspection 返回真实 aud——不引入 RFC 8707 参数也能先修"空转"。
7. **WebAuthn 凭据删除端点 + post_logout_redirect_uris 专列**。

### 阶段二：真实企业接入刚需（建议 v1.5–v1.6 主线）

1. **通用 OIDC 上游联邦（OIDC-in）**：把现有 `IOAuthHttpClient` 端口 + 三家硬编码社交重构为"可配置 upstream provider registry"（DB 表：issuer/client_id/secret/scopes/claims 映射），登录页列出 upstream、code 换 token、userinfo 建链 `oauth2_subject_mappings`（provider 列）——勘误：仓库无 social_accounts 表，社交账号链接实际存于 `oauth2_subject_mappings`（`PostgresSocialAccountRepository.cc:81,230,346`）。这是 M1 中性价比最高的一步（企业 IdP 普遍支持 OIDC），SAML 可再后置（工作量大，可评估外置代理过渡）。
2. **Webhook 事件外发**：复用审计事件流（30+ 种事件已齐）加出站订阅表（endpoint/事件过滤/HMAC 签名/重试），解决 M3 + 审计导出的 SIEM 需求一半。
3. **邮件模板化**：内建变量替换 + HTML 模板表（DB 存、admin UI 编辑、en/zh 双语、测试发送），per-org 品牌注入点同表设计。
4. **用户自定义属性 + claims 映射**：users 加 `custom_attributes JSONB` + scope→claims 映射配置（对标 Keycloak protocol mappers 的最小版），id_token/userinfo 按映射发布。
5. **组织管理补全**：org update/delete API + admin 组织详情/成员/transfer-ownership UI（后端已就绪，纯前端+两个端点）。
6. **会话治理**：SSO session 外置（Redis）+ 会话清单/按设备撤销——同时解决 M9 多实例的前置件。
7. **JS/Node SDK + 一个官方 demo 应用**（Next.js/Express 二选一）：接入 DX 从"照文档拼"变"抄示例"。
8. **审计导出（CSV）+ 分区保留期自动 DROP**：运维函数已有分区机制，补删除策略与导出端点。

### 阶段三：协议完备与生产纵深（v2.x）

1. **PAR + resource indicators + private_key_jwt + token exchange**（顺序按企业 RP 诉求排）；DPoP/mTLS/CIBA 视客户诉求。
2. **SCIM 2.0 server**（/scim/v2/Users、Groups，Bearer+OAuth 保护）——注意这同时是商业页承诺的付费模块，需先明确 open-core 边界。
3. **多实例闭环**：共享限流（Redis）、共享 challenge 存储、HPA/PDB、备份自动化、读写分离评估。
4. **LDAP 连接器**（在企业联邦刚需成立后）与 SAML SP 评估。
5. **合规面**：GDPR 导出端点、PII 字段加密、审计 hash chain；KMS 适配（先 env/file 之外加一个 Vault/AppRole 读取器即可起步）。
6. **可观测**：Prometheus 原生 counter 替换 `[METRIC]` 文本行、JSON 结构化日志、OTel trace 最小接入。

### 不建议优先做的

- 继续扩大性能领先（已 5/5 场景第一，边际收益低）；
- implicit/hybrid flow（OAuth 2.1 反方向）；
- ABAC/policy 引擎（先把 permissions 表的 enforcement 补上或删掉该表，避免架构性误导）；
- 无脑对齐 Auth0 全功能面（open-core 应守住"内核免费、外围付费"的清晰边界）。

---

## 九、参考资料（竞品侧）

- [ZITADEL V4 GA 公告](https://zitadel.com/blog/announcing-the-general-availability-of-zitadel-v4) · [ZITADEL SCIM provisioning 指南（Okta）](https://zitadel.com/docs/guides/integrate/scim-okta-guide) · [LDAP IdP 指南](https://zitadel.com/docs/guides/integrate/identity-providers/ldap) · [SAML 指南](https://zitadel.com/docs/guides/integrate/login/saml)
- [Keycloak 26.8 发布说明（SCIM API 默认支持）](https://www.keycloak.org/2026/10/keycloak-2680-released) · [Keycloak SCIM experimental 公告](https://www.keycloak.org/2026/04/scim-as-experimental-feature) · [Keycloak 26.7 特性综述](https://blog.idptrust.com/posts/keycloak-26-7-0-feature-release/) · [SCIM vs LDAP federation 对比](https://www.golinuxcloud.com/keycloak-scim-vs-ldap/)
- 仓库内：`benchmarks/competitors/results/COMPARISON.md`（四产品同机基准）、`docs/domains/multi-tenancy.md`（多租户 not-yet 清单）、`website/src/pages/commercial.js`（open-core 路线图自述）。
- 二次复核新增：[authentik OAuth2 provider 文档（设备授权端点 /application/o/device/）](https://docs.goauthentik.io/providers/oauth2/) · [ZITADEL CIBA 支持讨论（维护者确认未支持）](https://github.com/zitadel/zitadel/discussions/4258) · [Keycloak Token Exchange V2 自 26.2 起正式支持](https://github.com/keycloak/keycloak/issues/26502)。

---

## 附录：能力域×缺口速查

| 域 | 缺失（整块） | 残缺（半成品/失真） |
|---|---|---|
| 协议 | PAR/JAR/resource indicators/DPoP/mTLS/private_key_jwt/token exchange/CIBA/at_hash/pairwise/offline_access/Session Management/front-channel | sub 漂移、scope 门控、audience 空转、discovery 漏报、PKCE plain、userinfo 仅 GET |
| 身份 | 自定义属性、SMS/Email OTP、受信设备、批量导入、邀请制注册、GDPR 导出 | 恢复码锁死、require_mfa 语义窄、密码策略单薄、WebAuthn 无删除 |
| 目录/租户 | group/team 层、org 隔离、org 角色、org CRUD、SCIM/LDAP/SAML | issuer_override 存而不用、org 品牌零消费 |
| 授权 | claims 映射、ABAC | permissions 表摆设、角色无层级 |
| 前端/DX | 邮件模板、品牌定制、JS/Java SDK、中间件、demo 应用、DCR 文档/UI | admin 组织页半成品、设置只读、无组织切换器 |
| 运维 | webhook、OTel/JSON 日志、SIEM 导出、KMS、自动轮换、HPA/PDB、备份自动化、多实例存储外置 | 业务指标靠日志行、审计分区只建不删 |

*报告完。生成：ZCode 四路并行代码调研，2026-10-09；2026-10-10 二轮逐项复核后修订（仓库内论断全部确认，修正竞品矩阵三处定级与 admin 页面数）。*
