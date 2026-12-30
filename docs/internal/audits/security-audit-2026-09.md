# fulla 后端安全与正确性审计（2026-09-10 起，含修复方案）

> **合并来源**：原 `security-audit-2026-09/` 下的 `bug-list.md`（终版 v2，2026-09-11，46 条 finding，5 个子代理逐条复核源码）+ `fix-plan.md`（同批修复方案 F1–F5 + D 登记）。v1 初稿与工作笔记已随 2026-12-30 的文档退役删除（留存于本地备份，见 `docs/internal/docs-local-retirement-2026-12.md`）。
>
> **本文状态**：finding 正文与修复方案均为 2026-09-11 快照（**冻结，不再改写**）；"复核"一节按仓库现状补记（2026-11-29、2026-12-30）。本文是 `.claude/skills/release-audit/SKILL.md` "历史审计遗留复核"一步点名的两份审计之一。
>
> **审计基准**：master `dcf485b5`。

---

## 复核（2026-11-29）

**已闭环（有代码/迁移证据）**

| Finding | 证据 |
|---|---|
| P0-1 nonce 全链路 | `V032__oauth2_codes_nonce.sql`；PG/Redis 两仓库回填 |
| P0-2 RT 级联吊销用错列 | F1 批次；`PostgresTokenRepository::revokeAccessToken` 已用 `access_token` 列 |
| P0-3 密码重置吊销落空 | F1 批次；双键谓词 |
| P0-4 发码路径跳过授权检查 | 硬边界 F3 已落地；consent 路径亦已接 `checkCodeIssuanceGuards`（`SessionController.cc:1548`），且未注册 redirect_uri 改用专码 `VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED`(3027)，见 CHANGELOG `[Unreleased]` |
| P0-5 Redis 授权码字段缺失 | F2 批次 |
| P1-1/2(限流)/3/4/8/9/12/14/15、P2 系列 `[F]` 项 | F4/F5 批次 |

**仍开放（2026-11-29 复核；2026-12-30 列为 v1.7.0–v1.10.0 之后的再复核）**

| Finding | 现状（2026-11-29） | 2026-12-30 复核 |
|---|---|---|
| P1-5 TOTP 共享密钥明文落库 | `PostgresMfaRepository.cc:29/73` 仍直读直写 `users.mfa_secret`，无加密层 | ✅ **已闭环**：v1.8.0 以 `AesGcmDataEncryptor`（AES-256-GCM 信封加密，V055）接入 `PostgresMfaRepository`；v1.9.0 起密钥畸形时启动 fail-closed |
| P3-6 `AuthorizationTransaction` 非事务化 | 仍是 DTO，consent 参数绑定依赖 `ConsentCsrfSlots`（进程内/会话槽），未走数据库事务 | ✅ **基本闭环**：v1.7.0 把 advisory-lock 事务护到每个异步续体（`withConsentTransaction` 成为共享助手的薄壳），consent 扇出按请求串行化，consent-request 审批原子提交 |
| P1-6 `saveAuthCode` 持久化失败当成功 | 接口签名未变 | ⬜ **仍开放**：[release-audit-v1.8.1](release-audit-v1.8.1-2026-12-23.md) D5-P3 再次列出 |
| P1-13 MFA disable / 删号仅需 Bearer | 需 API 契约变更，未动 | ⬜ **仍开放**（v1.7.0–v1.10.0 的 CHANGELOG 未见对应条目） |
| P2-4 end_session GET 无确认页 / P2-6②③ / P2-12 | `[D]` 登记项，未见对应 PR | ⬜ **仍开放**（同上） |

**已由后续批次顺带解决**

- P1-7 社交登录无 state/nonce：CHANGELOG `[Unreleased]` 记"one-time, browser-bound Redis state"，`config` 键同批改名 `auth.require_pkce`。

---

## 一、Bug 清单（终版 v2，2026-09-11）

> **修复状态（2026-09-11）**：`[F]` 批次已实施于分支 `fix/security-audit-p0-p1`（commit d50fe908），验证 = 全量测试 578 用例 / 59127 断言绿 + 真服务器 E2E 7 项验收全 PASS（nonce 回填、守卫拒绝未注册 redirect/scope、密码重置吊销旧 RT、AT 吊销配对+家族级联 RT、GET /config.json 拒绝）。实施中额外发现并修复：① vue-client 种子 scope 集与声明漂移（email 缺失，守卫严格执行后暴露，seed 已改显式三 scope）；② mfa/verify 守卫失败须映射回冻结的 401 AUTH_INVALID_CREDENTIALS 防枚举契约；③ mfa/verify 进程内限流与会冻结的测试契约冲突，改为 prod Hodor sub_limits 覆盖。`[D]` 项待独立 PR（见文末登记）。

> **版本说明**：v1 初稿（2026-09-10；草稿原件已随 2026-12-30 的文档退役删除，留存于本地备份）经 5 个独立子代理逐条复核源码后修订为本文。每条标注评审 verdict 与处置。
>
> **评审统计**：46 条 —— 40 CONFIRMED / 2 PARTIAL（事实修正后维持）/ 1 事实确认但降级（P0-5→P1）/ 3 降级 P1→P2 / 1 升级 P2-9→P1 / **0 证伪**。
>
> **处置标记**：`[F]`=本次修复（fix/security-audit-p0-p1 分支）；`[D]`=拆出登记（需前端配合/产品决策/独立 PR，理由见条目）；`[K]`=已知接受或后续迭代。

---

## P0 — 高危

### P0-1 OIDC nonce 全链路丢失：id_token 永远不含 nonce `verdict: CONFIRMED` `[F]`
- 证据链：`AuthorizationEndpointController.cc:153` 提取 nonce 并传入 → `TokenService.cc:177` 写 DTO → `PostgresGrantRepository.cc:23-83` saveAuthCode **无任何 nonce 写入**（ORM `Oauth2Codes.h` Cols 仅 11 列，无 setNonce）→ 全部迁移 grep "nonce" 零命中 → `consumeAuthCode` RETURNING 无 nonce → `TokenService.cc:349` 条件恒假。
- 评审补充：自家测试注释承认缺口（`AuthorizePkcePassthroughIntegrationTest.cc:23-24`）；`DiscoveryController.cc:286` 仍对外宣称 claims_supported 含 nonce（虚假宣告）；memory 模式（test-only）nonce 可存活，Postgres 与 standalone Redis 均丢失。
- 依据：OIDC Core §3.1.3.7 / §11.4。影响：防注入/重放缓解全链路失效。

### P0-2 revokeAccessToken 的 refresh-token 级联用错列：logout / AT 吊销后 RT 存活 `[F]`
- 证据：`PostgresTokenRepository.cc:661-662` 级联用 `Oauth2RefreshTokens::Cols::_token` 匹配传入的 **AT 哈希**（该列存 RT 哈希），永不命中；`:697-699` fallback 同错。表语义 `V002` + 写入侧 `TokenService.cc:292-293` 证实。对照组 `revokeTokenFamily`（:469-475）用 `access_token` 子查询正确。
- 影响面：`/oauth2/logout`（`SessionController.cc:1853` 只吊销 AT）后 RT 可续期至 30 天；`/oauth2/revoke` 对 AT 的第二跳 `revokeRefreshToken(同一字符串)` 同为零命中 no-op；Redis cache 装饰器委托同一实现同样生效。
- 依据：RFC 7009 §2.1；RP-Initiated Logout 语义。

### P0-3 密码重置后的 token 吊销对主流登录路径全部落空 `verdict: PARTIAL（修正后维持 P0）` `[F]`
- 证据：`PasswordResetService.cc:257` `userIdStr = std::to_string(userId)`（internal id）→ :262-267 `WHERE user_id = $1`。
- **评审修正**（v1 表述"没有任何路径写 internal id"是错的）：authorize 静默重授权（`AuthorizationEndpointController.cc:423`+`SessionController.cc:696`）与 consent 流（`SessionController.cc:1153-1163`）签发的 token 用 **internal id** 键——这部分能被吊销；login 直发/MFA/social（public_sub 键）全部落空。即"密码重置只吊销了少数派路径的 token，主流路径（POST /oauth2/login、MFA、社交）的 AT/RT 继续有效（RT 至 30 天）"，响应仍宣称"All existing sessions have been revoked"。
- 评审另揭示深层不一致：不同流程的 token `user_id`/id_token `sub` 键形不同（UUID vs internal id）——支持双键修复并建议后续统一 sub 规范。
- 对照正确实现：`UserSelfServiceController.cc:859-866`（deleteAccount 双键）、`SessionController.cc:1703-1708`（changePasswordForced 双键）。

### P0-4 发码路径跳过授权检查（redirect_uri 注册 / scope 白名单 / consent） `[F=硬边界部分；D=consent 部分]`
- **评审 CONFIRMED，威胁模型确认**：利用前提仅为攻击者自持有效账号（`/api/register` 开放自注册）——无需受害者凭据。POST /oauth2/login 携自己凭据 + 真实 PUBLIC client_id + 任意 redirect_uri + 任意 scope + 自造 code_challenge → 拿码 → 兑换 → 获得越过 client 白名单与 consent 的 AT/RT。
- 各路径证据：
  - **login**（`SessionController.cc:896-1023`）：成功路径无 validateClient / validateRedirectUri / scope 白名单 / consent（PKCE 错误分支 L920 反而验了 redirect_uri）。`RuleSet::login`（:566-633）只验字段格式。路由无过滤器（`SessionController.h:60-61`）。plugin 层无兜底（`TokenService.cc:149-187` 只铸码；exchange 只 validateClient，AT/RT 直接继承 authCode.scope）。
  - **consent approve**（`SessionController.cc:1278-1453`）：无 redirect_uri 校验（L1236-1241 注释自认 follow-up）、无 scope 白名单、无 PKCE 检查；`ConsentCsrfSlots::consume` 只验 nonce+TTL，不绑定 client/scope/redirect 参数（根因：`AuthorizationTransaction` 假实现，见 P3-6）。
  - **mfa/verify**（`MfaController.cc:716,744,772`）：validateClient+validateRedirectUri+pendingBinding 三道门都有（评审确认），但 scope 取请求体（空则默认 `openid profile email`），无 Tier1-3。
  - **device**（`DeviceAuthController.cc:206,312-316`）：scope 无 client 白名单即落库（评审细化：兑现需经 `/oauth2/device/approve`，该路由 admin-only，是同族中被缓解最多的一条，但落库无校验属实）。
- 本部署缓解（评审确认）：`/api/admin/*` 全路由 AuthorizationFilter（scope+RBAC 角色双门），伪造 admin scope 打不进；`/api/me/*`、userinfo、introspection 按 token 声明的 scope 放行——**第三方信任方收到被欺骗的超授权 scope 声明**；另附认证后 302 任意 URI 的开放重定向。
- **修复拆分**：硬边界（client 存在 + redirect_uri 注册匹配 + scope ⊆ client 白名单，四路径统一）本次修；consent 强制需前端配合 portal 流转（needsConsent 时转 consent 页）+ 产品对"第一方 portal 登录是否免 consent"的决策，登记拆出。

### P0-5 storage_type=redis：auth code 丢弃 PKCE/nonce/auth_time/amr，redirect_uri 空串可跳过校验 `verdict: CONFIRMED（事实）/ 降级 P1` `[F]`
- 证据：`RedisGrantRepository.cc:56-62` 序列化仅 6 字段；consume Lua（:197-218）`redirect_uri ~= ""` 才匹配（Postgres 版 `PostgresGrantRepository.cc:202-214` 是 stored 非空即强制匹配——语义相反）；DTO 不回填 challenge → `TokenService.cc:237` 恒假 → PKCE 验证完全不执行。
- 降级理由（评审）：deprecated 模式（启动即 LOG_ERROR、refresh grant 已拒、identity 回退内存），默认/prod 配置均 postgres，暴露条件是运维显式误配。
- 修复：补齐序列化字段 + 对齐 redirect_uri 匹配语义（与 P0-1 同文件群，一并修）。

---

## P1 — 中危

### P1-1 异常处理路径 CORS 白名单被绕过 `CONFIRMED` `[F]`
`ExceptionHandlerSetup.cc:36-41` 对任意非空 Origin 回显 Allow-Origin+Credentials；`CorsSetup.cc:11-30` 白名单精确匹配被绕过。评审通过 Drogon 框架源（HttpBinder.cc:22-27）确认异常路径真实可达。修复：复用 CorsSetup 的 isAllowed。

### P1-2 TOTP 无重放保护、无失败限制；/oauth2/mfa/verify 无限流 `CONFIRMED` `[F=限流部分；D=重放保护]`
`TotpUtils.cc:151` ±1 步窗口纯函数；坏码不计入 lockout（`AuthService.cc:316` 仅密码失败计数）；进程内 RateLimiter 仅覆盖 token/introspect/revoke 三端点（**评审修正 v1 的"四个"**）；prod Hodor sub_limits 无 mfa/verify。评审补充：prod 全局 30 req/min 下 6 位码约 13%/天命中概率——比 v1 评估更严重。本次修：RateLimiter 覆盖 mfa/verify + 坏码计入失败限流；time-step 重放记录拆出（需存储语义设计）。

### P1-3 MFA 备份码：有加载、无验证（用户被锁死） `CONFIRMED` `[F]`
生成 `MfaService.cc:98-106`；`PostgresMfaRepository.cc:31-46` 加载进 `MfaData.hashedBackupCodes` 但**无任何消费者**；login 只走 TOTP。修复：verifyLogin TOTP 失败后比对备份码哈希，命中即消费。

### P1-4 client_secret 单轮 SHA-256(secret+salt) 快哈希 `CONFIRMED` `[F]`
`CryptoUtils.h:256` 写入侧；`PostgresClientRepository.cc:216` / `RedisClientRepository.cc:166` 验证侧。评审补充：`MemoryClientRepository.cc:149-153` 更弱——明文直接比较（dev/test）。修复：PBKDF2（复用 PasswordHasher 格式）+ 双格式验证过渡（存量 SHA-256 兼容）。

### P1-5 TOTP 共享密钥明文落库 `CONFIRMED` `[D]`
`MfaController.cc:213` 原样 base32；全库无 AES。修复需密钥管理设计（派生密钥/轮换），拆出登记。

### P1-6 saveAuthCode 持久化失败被当成功 `CONFIRMED（可降 P2）` `[D]`
`IGrantRepository.h:41` VoidCallback 无错误通道；三条失败路径照样回调；`TokenService.cc:184` 恒 success。评审同意可降 P2（无安全边界跨越）。修复需接口签名变更+3 实现，拆独立 PR。

### P1-7 社交登录无 state/nonce 校验 `CONFIRMED` `[D]`
三控制器只收 code；绑定流（`SocialLinkService.cc:71-96`）有 state store 对照。修复需前端登录发起流配合，拆出。

### P1-8 AuthorizationFilter 接受 query 传 Bearer token `CONFIRMED` `[F]`
`AuthorizationFilter.cc:104-112`；`OAuth2AuthFilter` 无此回退（对照）。RFC 9700 禁止。修复：删回退。

### P1-9 限流键信任 X-Forwarded-For `CONFIRMED` `[F]`
`TokenEndpointController.cc:308-312` 整段 XFF 作 key（不拆逗号列表），无 trusted_proxies 配置。评审补充：prod Hodor 按 TCP 对端计数可兜底，绕过的是进程内失败限流；dev/ci/直连完全绕过。修复：默认取 TCP peer，显式配置 `auth.trust_forwarded_headers=true` 才读 XFF。

### P1-10 注册接口账号枚举 `CONFIRMED → 降 P2`（prod 3/min 限速 + 业界普遍的产品取舍） `[D]`

### P1-11 validateClient PUBLIC 免密 + 未知 auth method fail-open `CONFIRMED → 降 P2`（需 DB 存在异常值才触发，属 fail-closed 加固项） `[D]`

### P1-12 allowed_grant_types 只存不查 `CONFIRMED` `[F]`
写入 `ClientRegistrationService.cc:172-185,223`；读取侧全库零命中（token 端点四分支只按请求串分派）。评审补充矛盾：discovery `grant_types_supported` 宣告 device_code，注册枚举却拒绝它。修复：token/device 分派前按注册列校验（NULL=全允许，向后兼容）。

### P1-13 MFA disable / 删号仅需 Bearer token `CONFIRMED` `[D]`
`MfaController.cc:469-484`（disable 全程不解析请求体）；同控制器 changePassword 反而要求 old_password（自相矛盾佐证）。修复需 API 契约变更（前端传复核因子），拆出。

### P1-14 登录 timing 枚举 `CONFIRMED → 降 P2` `[F=哑哈希部分]`
`AuthService.cc:281-285` 不存在/锁定/legacy 拒绝均提前返回，存在时 310k 轮 PBKDF2。修复便宜（哑 PBKDF2 一轮），本次顺手做。

### P1-15（原 P2-9 升级）静态文件服务暴露 config.json（prod 同样可达） `verdict: UPGRADE` `[F]`
- **评审实测**：dev `GET /config.json` 直接回显 DB/Redis 口令（build.bat:72-76 拷贝 config.json 到 exe 目录，run_server.bat:49 以该目录为 CWD）。
- **v1 误判被证伪**："prod 不受影响"错误——Drogon `StaticFileRouter.cc:184` 在 location `allow_all=true` 时**完全跳过 file_types 检查**；config.prod.json:78-86 同款全匹配 location；Dockerfile:84 将 config.prod.json 放 /app/config.json，恰在 document_root("./")+WORKDIR 内。prod `GET /config.json` 同样可达，且 allow_all 顺带暴露 .log/.exe/sql 等。
- 修复：全部 config 的 locations 收紧（allow_all=false + file_types 白名单，排除 json/yaml/yml/sql/log/exe/dll 等）。

---

## P2 — 低危 / 合规缺口

- **P2-1 CSPRNG 失败 fail-open** `CONFIRMED` `[F]` — `TokenCrypto.cc:12-22` 返回全零编码 token；`CryptoUtils.h:178-187` UUID 拼接回退。对照 TotpUtils 已 fail-closed。修复：失败即 throw（冒泡到 ExceptionHandler 的 500 好过确定性 token）。
- **P2-2 mfa_token 泄露内部 id** `CONFIRMED` `[F]` — `SessionController.cc:864`。修复：改用 public_sub，verifyLogin 以 public_sub 解析用户。
- **P2-3 JwkManager 不强制 RSA≥2048** `CONFIRMED` `[F]` — `JwkManager.cc:234` 只查类型（ephemeral 路径 :396 硬编码 2048 但 PEM 加载不限）。修复：loadPemInto 加位数下限。
- **P2-4 end_session GET 无确认页** `CONFIRMED` `[D]` — 需前端确认页，拆出。
- **P2-5 userinfo 用户不存在仍 200** `CONFIRMED` `[F]` — `TokenEndpointController.cc:2028-2033`。修复：401 invalid_token。
- **P2-6 RFC 杂项** `CONFIRMED` `[F=①④；D=②③]` — ①跨 client code 应 invalid_grant（`TokenService.cc:233`，本次修）；②refresh scope 收窄、③refresh/device id_token 无 auth_time（协议增强，拆出）；④code_challenge 格式校验（`isValidCodeChallengeFormat` 零调用，`V002:26` VARCHAR(128)，本次在 authorize/login/consent 接线）。
- **P2-7 introspection RT 分支伪造 iat/nbf** `CONFIRMED` `[F]` — `PostgresTokenRepository.cc:570/576` iat/nbf=now。修复：省略伪造字段（合法）。
- **P2-8 社交新建用户 email_verified 硬编码 true** `CONFIRMED` `[F]` — `GitHubController.cc:546` 直连 INSERT + `PostgresSocialAccountRepository.cc:203-204` 共享 INSERT。修复：参数化——GitHub/WeChat 置 false（email 未经提供方证实），Google 采纳 userinfo 的 email_verified claim。
- **P2-10 CORS 缺 Vary: Origin** `CONFIRMED` `[F]` — `CorsSetup.cc:41/73`。修复：回显 Origin 时加 Vary。
- **P2-11 密码重置不失效同 user 其它 reset token** `CONFIRMED` `[F]` — `PasswordResetService.cc:215` 唯一单 token UPDATE。修复：消费成功后按 user_id 批量置 used。
- **P2-12 HSTS 依赖客户端可控 X-Forwarded-Proto** `CONFIRMED` `[D]` — 影响小，拆出。
- **P2-13（原 P1-10）注册枚举** `[D]`
- **P2-14（原 P1-11）PUBLIC 免密/未知值 fail-open** `[D]` — 未知 auth method 改 fail-closed 可顺手（`TokenEndpointController.cc:434-436`）→ 并入本次 `[F]`。

## P3 — 信息 / 债务登记（全部 `[K]`，不在本次范围）

- P3-1 token 响应非标 roles 字段（`TokenService.cc:334`）。
- P3-2 oauth2_active_tokens setGauge(1) 当计数器。
- P3-3 V016 archive 非原子 `PARTIAL（竞态描述证伪）`：评审证明"并发 revoke 被删未归档"不成立（revoked_at=now 永不 < 30 天前 cutoff）；真实风险=并发执行 PK 冲突 + 归档快照滞后（外观性）。
- P3-4 dev session_same_site 实为 Lax（`config.json:45`，main.cc:159 只加载 ./config.json；"Null" 仅存在于未被任何启动路径消费的 config.dev.json——PR #157 注释错了）。
- P3-5 rbac regex 热路径 + 路由→过滤器映射无一致性校验。
- P3-6 AuthorizationTransaction 假实现（P0-4 consent 不绑参数的根因）。
- P3-7 otpauth URI 未 URL 编码。
- P3-8 MemoryClientRepository PUBLIC 免密（与 P2-14 同源）。

---

## 验证过的高质量实现（评审再次确认，无需处理）

token 哈希落库、JwkManager 严格 RS256+kid 路由、WebAuthn 全仪式验签+signCount CAS、会话固定防御、state 强制（authorize）、账号锁定渐进退避、PBKDF2 310k（用户密码）、常量时间比较、backchannel URI SSRF 硬化、end_session 验签、refresh 家族重用检测级联、授权码消费原子 CAS。

## 最终修复批次（fix/security-audit-p0-p1）

| 批次 | 内容 |
|---|---|
| F1 | P0-2 + P0-3（吊销语义，最小改动） |
| F2 | P0-1 + P0-5（nonce 迁移 V032 + PG/Redis repo + orm-gen + Redis 字段补齐/redirect_uri 语义） |
| F3 | P0-4 硬边界（login/consent/mfa/device 四路径：client 存在 + redirect_uri 注册 + scope 白名单 + code_challenge 格式） |
| F4 | P1-1/8/9/15 + P1-2(限流) + P1-14 + P2-1/2/3/5/6①④/7/10/11/14(未知值 fail-closed) 小改动批 |
| F5（视进度） | P1-3（备份码）、P1-4（PBKDF2 secret）、P1-12（grant_types）、P2-8（email_verified） |
| D（登记拆出） | P0-4 consent 强制、P1-5/6/7/10/13、P2-4/6②③/12、P3 全部 |

---

## 二、修复方案明细（原 fix-plan.md，2026-09-11）

依据：bug-list v2（5 代理复核后）。同步点提醒（ci-gate-sync）：新迁移需基线批准流程；避免新增错误码（8 处同步）；不改公共头/端点集合。

### F1 吊销语义（P0-2, P0-3）
1. **P0-2** `PostgresTokenRepository::revokeAccessToken`：内部级联与 fallback 两处 `Criteria(Oauth2RefreshTokens::Cols::_token, EQ, token)` → `_access_token`（AT 哈希的正确列）。
2. **P0-3** `PasswordResetService::confirmReset`：吊销谓词改双键 `WHERE user_id=$1 OR user_id=$2`（publicSub + internal id），publicSub 从已查的 user 行取；四处吊销副本同步。顺手 P2-11：消费成功后 `UPDATE password_reset_tokens SET used=true WHERE user_id=$1 AND used=false`。
- 测试：现有 OAuth2Tests/introspection 相关回归；新增断言留给后续 PR（本批以现有套件回归为主）。

### F2 nonce 持久化 + Redis 授权码补齐（P0-1, P0-5）
1. 迁移 `V032__oauth2_codes_nonce.sql`：`ALTER TABLE oauth2_codes ADD COLUMN IF NOT EXISTS nonce VARCHAR(512);`（幂等）。
2. 本地 DB 应用 + `drogon_ctl create model` 再生成（orm-gen 流程，先备份）。
3. `PostgresGrantRepository`：saveAuthCode 非空 setNonce；getAuthCode/consumeAuthCode 回填 nonce（RETURNING 加列）。
4. `RedisGrantRepository`：saveAuthCode 序列化补 nonce/code_challenge/code_challenge_method/auth_time/amr；consume/get 回填；Lua redirect_uri 匹配语义对齐 PG（stored 非空且不等 → nil；旧数据缺字段按空处理）。
- 同步点：迁移文件新增 → CI migration_check 需要新基线（提交说明注明）。

### F3 发码硬边界（P0-4 硬边界部分）
新增 `OAuth2Plugin::checkCodeIssuanceGuards(clientId, redirectUri, scope, cb(GuardResult))`：
- clientId/redirectUri 非空；getClient 存在性；registered redirect_uri 精确匹配；scope（非空时）⊆ client.allowedScopes。
- 接线四路径（错误用现有 Error 码：VALIDATION_REDIRECT_URI_NOT_REGISTERED / VALIDATION_INVALID_INPUT，不新增目录码）：
- SessionController::login（PKCE 检查前）、consent approve（getInternalUserId 前）、MfaController::verifyLogin（onTotpVerified 内 validateClient 处替换为守卫）、DeviceAuthController（scope 校验加进 proceedDeviceAuth 前的 getClient 链）。
- P2-6④：authorize/login/consent 对非空 code_challenge 接线 `isValidCodeChallengeFormat`（+ method 默认 plain 已有）。
- consent 强制 / mfa scope 白名单后的 consent 缺口：登记拆出（bug-list D 项）。

### F4 小改批
- P1-1 ExceptionHandlerSetup 复用 CORS 白名单（同文件内 isAllowed 副本 + 非 403 直通）。
- P2-10 CorsSetup 两处 advice 加 `Vary: Origin`。
- P1-8 删 AuthorizationFilter query 回退。
- P1-9 rateLimitKey 默认 TCP peer；`auth.rate_limit_trust_forwarded_for=true`（config.prod.json 显式开启，nginx 前置）才读 XFF/X-Real-IP。
- P1-2 MfaController::verifyLogin 接 RateLimiter（key=ip|mfa_token，429 同 token 端点形态）。
- P1-14 identity AuthService 三条提前返回分支跑哑 PBKDF2。
- P1-15 四个 config 的静态 locations：allow_all=false + file_types 收窄（去 json/yaml/yml/sql/log/exe 等，保 html/ico/svg/png/css/js）。
- P2-1 TokenCrypto/CryptoUtils generateSecureToken 失败→空串， issuance 调用点判空失败（TokenService 三处、client_credentials、device、SocialTokenIssuer）。
- P2-2 mfa_token 改 public_sub（SessionController 响应 + MfaController 两路径 findByPublicSub）。
- P2-3 loadPemInto 加 EVP_PKEY_bits≥2048。
- P2-5 userinfo 查无用户 → 401 invalid_token。
- P2-6① code 跨 client → invalid_grant。
- P2-7 RT introspection 去掉伪造 iat/nbf（置 0 即省略）。
- P2-14 enforceClientAuthMethod 未知值 fail-closed。

### F5（视进度）
- P1-3 备份码验证（MfaService::verifyLoginCode TOTP 失败→比对+消费）。
- P1-4 client_secret PBKDF2（写 ClientRegistrationService/ClientManagementService + 三仓库验证双格式）。
- P1-12 grant_types 分派校验（DTO 加字段 + repo 读列 + token/device 检查，NULL=全允许）。
- P2-8 email_verified 参数化（GitHub/WeChat=false，Google=claim）。

### D 登记拆出（不在本分支）
P0-4 consent 强制（前端 portal 流转 + 产品决策）、P1-5（密钥管理设计）、P1-6（接口签名独立 PR）、P1-7（前端 state）、P1-10/13（API 契约）、P2-4（确认页）、P2-6②③（协议增强）、P2-12、P3 全部。

### 验证
- 增量编译（windows-msvc preset）→ 相关测试套件（OAuth2Tests/AuthService/Mfa/Pkce/Token*）→ 全量 full_test 视时间。
- 迁移链验证：db 上电后 schema_migrations 含 V032；nonce 列存在。
