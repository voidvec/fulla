# 代码风险审查（2026-11-29，复核 2026-12-03）：近两周变更

> **现状看下方「复核（2026-12-03）」**。首版正文（基准 `7c2c7e62` + 未提交 diff）自「首版快照」标题起保持原样、不再改写（见 [audits/README.md](README.md) 约定）；其中 R8 有一句事实性错误，已就地标注更正。
> **2026-12-30 复核**：P0（R1 提权链、N1 webhook curl 头 use-after-free）与 P1（N2–N5）已随 **v1.7.0** 闭环（CHANGELOG "Resolved P0/P1 findings from the 2026-12-03 code risk review"，含 `V051` JTI 持久化），并由 [release-audit-v1.8.1](release-audit-v1.8.1-2026-12-23.md) 独立复证。**P2/P3 尾部（R4 / R5 / R8 / R9 / R12 / R13、N6–N36）未逐项对 v1.7.0–v1.10.0 复核**——其中若干可能已被 v1.10.0 的有限 DB 超时（DR-1.5）与 arch-guard 棘轮（AR-1）顺带关闭；下一次发版审计按 `.claude/skills/release-audit/SKILL.md` "历史审计遗留复核"逐条重核，而不是把它们当作现役缺陷清单。

## 复核（2026-12-03）

### A. 复核基准与方法

- **基准**：`4242a979`，分支 `fix/ci-interop-and-oauth2-coverage`，与 `master`、`origin` 均为 0/0，工作区干净。
- **首版基准的去向**：`7c2c7e62` + 39 个未提交文件已压成 `cbf7dbd7 feat(webhooks) … (#384)`（11-29 22:01 合入），其中包含 "address PR #384 review findings" 与 llms 工件同步两个修正提交。
- **窗口**：作者日期 2026-11-17 ~ 2026-12-03，共 116 个提交；其中 38 个是首版之后新增（`7c2c7e62..HEAD`）。
- **方法**：六路子审查（新窗口四路：RFC 实现 / Redis 外置与会话桥 / p2-5 与会话治理 / 契约同步；补审两路：联邦登录 / 配置与存储重构），对全部 P0、P1 及绝大多数 P2 的证据逐条对照当前代码复核，并用本机 conan 缓存里的 drogon 1.9.13、trantor 源码核对线程模型与并发语义。全程只读；Mimosa 钩子两次把只读 grep 误判为写入并拦截，均未产生任何写入。
- **定级口径**：子审查给出的级别按复核证据重新定过，下文是复核后的级别。标注〔子审查证据〕的条目我未逐行复核。

### B. 首版更正

1. **覆盖面**。首版称"约 50 个提交"，实际当时窗口内有 79 个提交在基准祖先中。首版枚举命令以 `head -50` 截断，**29 个提交从未被列出或审查**：`9d081a74`、`5dcc7a9a`、`42eb5928`、`f720d5d9`（联邦登录 P2-1a/b/c/d）、`5a50c5fa`、`f90962d1`、`58e4a049`、`c5eb0a0b`、`f5f98be7`、`7326edbc`、`bded93ab`、`51f084aa`、`12c6fdbc`、`8aac1cc3`、`3edd94a7`、`8707ce2d`、`9c682c25`、`55b95338`、`c420950d`、`8dbce176`、`ba76f64b`、`a3e123bf`、`a74b239c`，以及 6 个依赖升级提交。本次已补审，结论并入下文。
2. **R8 的事实错误**。首版写"其余全部 templated 端点两侧同型，仅 webhook 偏离"，这是错的。全量比对 yaml 的 155 个操作与 json 的 154 个业务操作，operationId 漂移共 **30 处**（20 处带路径参数、10 处含连字符路径），是系统性、早已存在的模式；webhook 只占 4 处，本窗口 `af0ed147` 又新增 3 处（registration-invitations）。首版的抽样恰好取到一致的 roles、users 两组。
3. **webhook 传输层**。首版 §9 对工作区 diff 的正面结论只覆盖到首版代码。传输层在 `82da2453` 被重写为 libcurl 后引入了 N1（P0）。复核过程中我第一遍读 N1 所在的代码时同样判了"无问题"，是子审查指出后才对照标准语义确认的。
4. **RFC 结论**。首版"未发现违背 RFC 的改动"只对当时实际看过的提交成立，不含本次补审的联邦登录，也不含之后新增的 RFC 实现。更新后的结论见 §I。

### C. 结论总表

**旧 finding 现状**

| # | 首版级别 | 现状（`4242a979`） | 证据 |
|---|---|---|---|
| R1 | P0 | **仍开放，并新增第二条路径**（CSV 导入），见 D | `config.json:227-229`、`config.dev.json:230-232` 未变；`UserAdminService.cc:1644-1697` 未变；`AuthorizationFilter.cc:347-359`；三个相关文件自 `31214d4b` 起无提交，仍无负向测试 |
| R2 | P1 | **部分解决，降为 P2** | 传输层（DNS + HTTP）已移至 4 线程队列（`IdentityAssembly.cc:330-346,1564-1578`）；service 层 `hostResolver_` 仍同步调用：注册路径在 IO 线程（drogon 1.9.13 `HttpBinder.h:345-360` 内联调用 handler；`WebhookAdminController.cc:145`），投递路径在 DbLoop 线程（`WebhookDeliveryService.cc:948-965`） |
| R3 | P1 | **已解决** | 旧版 V046 从未进入 master；合入版 hash 即 `3a282511…` |
| R4 | P2 | 仍开放 | `main.cc:144` 仍是无超时的 `.get()`；`SchemaManager.cc:270` 同 |
| R5 | P2 | 仍开放，面扩大 | `OAuth2Plugin.cc:886-887,906-908`、`UserReadCache.h:140-144`；`f8a26733` 新增 `parService_`、`clientAssertionVerifier_` 两个无锁 reset |
| R6 | P2 | **已解决** | `CURLOPT_RESOLVE` 固定已校验 IP、禁重定向、禁代理、TLS 校验（`IdentityAssembly.cc:461-487`） |
| R7 | P3 | **已解决** | `llms.txt` 1 处、`llms-full.txt` 17 处 webhook |
| R8 | P3 | 仍开放，范围更正 | 30 处，见 B.2 |
| R9 | P3 | 仍开放 | `frontends/admin/src/stores/auth.ts:83-90` 仍是 13 项 |
| R10 | P3 | 大部分解决 | 传输层改用 fail-closed 的 `isPublicAddress`（`IdentityAssembly.cc:166-238`）；注册路径解析失败仍放行（`WebhookDeliveryService.cc:484-494`） |
| R11 | P3 | **已解决** | `AuditService.cc:390-403` 中和 `= + - @ \t \r` 前缀 |
| R12 | P3 | 仍开放 | `ApplicationService.cc:1600-1601` |
| R13 | P3 | 仍开放 | purge 仍无 LIMIT（`PostgresWebhookRepository.cc:699-701`）；`truncateError` 仍按字节（`WebhookDeliveryService.cc:41-48`）；CHANGELOG 仍无 `oauth2_requests_total` 备注 |

**新增 finding**

| # | 级别 | 类别 | 一句话 | 来源 |
|---|---|---|---|---|
| N1 | **P0** | 运行错误（堆破坏） | webhook 投递的 curl 头部链表自重置：每次投递释放后继续使用 | `82da2453` |
| N2 | **P1** | 跨端兼容 / 运行错误 | PAR、private_key_jwt 未接入 Postgres 持久层，发现元数据却对外通告 | `f8a26733` |
| N3 | **P1** | RFC 9126 / 权限控制失效 | PAR 参数经浏览器明文回传；强制 PAR 可绕过；`org_id` 取自查询串 | `f8a26733` |
| N4 | **P1** | 权限绕过（会话） | 密码重置后吊销浏览器会话传错键，实际吊销 0 个 | `4175672b` |
| N5 | **P1** | 运行错误（进程终止） | 上游 discovery / token 响应未判类型即 `.asString()`，异步回调内无 try/catch | `9d081a74` |
| N6 | P2 | 运行错误（时区） | `trantor::Date` 本地墙钟绑定重复三处：邀请码过期、通知预算、dashboard 指标 | `af0ed147` `25a80db7` `449412b4` |
| N7 | P2 | SSRF / 资源泄漏 | 上游 OIDC 出站无超时、无目标校验；discovery 返回的端点原样使用 | `9d081a74` |
| N8 | P2 | 权限绕过（定向 DoS） | MFA 限流键在反代后退化为按 `mfa_token`，可锁死他人 MFA | `4175672b` |
| N9 | P2 | RFC 6238 §4.2 | TOTP 防重放状态仅进程内，多副本、重启后可重放 | `4175672b` `31419b8b` |
| N10 | P2 | 数据竞争（丢更新） | 会话桥写回 fire-and-forget、整快照 `SET` 无版本 | `e00027fb` `82da2453` |
| N11 | P2 | RFC 6750 §2.2 / OIDC Core §5.3 | form bearer 未生效：`/oauth2/userinfo` 只注册了 GET | `a373cd57` |
| N12 | P2 | 滥用 / 注入 | 同意申请通知预算可绕过；固定 MIME boundary 配未过滤的驳回理由 | `25a80db7` |
| N13 | P2 | 限流失效 | Redis 限流器故障时静默 fail-open，无日志 | `36f93dd9` |
| N14 | P2 | 数据一致性 | CSV 导入：subject mapping fire-and-forget；超时后继续提交；并发无上限 | `a86f8d35` |
| N15 | P2 | RFC 6749 §2.3 | 多种客户端认证方式并存、Basic 与 body `client_id` 不一致，均不拒绝 | `6dd5b313` `f8a26733` |
| N16 | P2 | RFC 9126 / 滥用 | PAR 端点 PKCE 策略与 authorize 不一致、无限流门、非标准错误码 | `f8a26733` |
| N17 | P2 | OIDC Core §3.1.3.7 | 作为 RP 不校验 `id_token`、不发 nonce / PKCE（注释写明有意延期） | `9d081a74` |
| N18 | P2 | 运行错误 | 上游 registry：DB 瞬时失败清空快照；range-for 内 move；管理端等 refresh | `9d081a74` |
| N19 | P2 | 运行错误 | Redis 缓存路径时钟源混用，新签发的 token 可能被判未生效 | `f5f98be7`（`7c78f320` 只修了 Postgres 一处） |
| N20 | P2 | OIDC Core §3.1.2.1 | `prompt=consent` 经 `/login` 往返后丢失 | 后端既有，`f90962d1` 延续 |
| N21 | P2 | 数据错误 | 联邦自动建号硬编码 `email_verified=true`、邮箱不规范化、空邮箱以 `''` 入库 | `9d081a74` `42eb5928`（沿用既有写入逻辑） |
| N22–N36 | P3 | — | 见 G | — |

### D. P0

#### D1. R1 提权链：仍开放，CSV 导入是第二条路径

R1 原链路在当前代码上完整成立，逐跳复核：`assignUserRoles`（`UserAdminService.cc:1644-1697`）无权限上限；`/api/admin/users.*` 规则只要求 `users:read`（`config.json:227-229`、`config.dev.json:230-232`；ci、prod、bench 三份配置没有该规则，保持 fail-closed）；`checkAccess`（`AuthorizationFilter.cc:347-359`）按"调用者权限并集覆盖全部列出的权限名"判定，持有 `users:read` + `users:write` 的账号通过；`AdminRbacEnforcementHttpTest` 只覆盖"仅 `users:read`"的账号（`:234-258`）与"USER 角色获 `users:read`"（`:355-451`），没有 `users:write` 受托账号尝试赋权的负向用例。

**新增路径**：`POST /api/admin/users/import` 只要求 `users:write`（`UserAdminController.cc:64-78`），路径匹配同一条 `/api/admin/users.*` 规则；`UserImportService.cc:981-993` 把请求体 `default_roles` 或 CSV `roles` 列里的任意角色名解析成 id 并赋给新账号，全文件没有任何权限相关的检查。持 `users:write` 的受托账号用 `default_roles: ["admin"]` 导入一行即可得到一个自己知道密码的 admin 账号。

**修复**（在首版建议上追加）：在 `assignUserRoles`、`createUser`、`UserImportService` 三处统一执行"被授予角色的权限集 ⊆ 调用者权限集"，并禁止非 admin 修改自己的角色；rbac_rules 为 `PUT /api/admin/users/.*/roles`、`POST /api/admin/users`、`POST /api/admin/users/import` 增加要求 `admin` 的更具体规则；补两条负向测试（赋权、导入）。

#### D2. N1 webhook 投递的 curl 头部链表自重置（`82da2453`）

**位置**：`apps/server/src/bootstrap/IdentityAssembly.cc:440-455`。

```cpp
for (const auto &[name, value] : headers)
{
    headerList = curlHeaders.get();
    if (!appendCurlHeader(&headerList, name, value)) { ... }
    curlHeaders.reset(headerList);
}
```

**机制**：`curl_slist_append` 对非空链表追加节点并返回**同一个表头指针**，所以每次迭代里 `headerList == curlHeaders.get()`。`std::unique_ptr::reset(p)` 不检查自重置：先对旧指针调用 deleter（`curl_slist_free_all`），再把传入的指针存回去。结果是第一次迭代释放整条链表并留下悬空指针，后续迭代在已释放内存上追加，`CURLOPT_HTTPHEADER` 拿到的也是悬空指针。

**影响**：`attemptDelivery` 固定传 4 个自定义头（`WebhookDeliveryService.cc:888-893`），所以**每一次 webhook 投递**都会触发堆 use-after-free 与重复释放，发生在服务进程自己的 worker 线程里，典型表现是堆损坏或进程崩溃。实际表现取决于分配器，我没有运行验证。没有任何测试走到这段代码：五份配置都没开 `allow_private_targets`，测试里的 `127.0.0.1` 目标在 SSRF 拦截处就被拒绝。

**修复**：循环里不要 `reset`，循环结束后 `curlHeaders.reset(headerList)` 一次即可；或改用 `release()` 再追加。

### E. P1

#### E1. N2 PAR / private_key_jwt 未接入 Postgres 持久层（`f8a26733`）

- `V049` 新增了 `oauth2_clients.jwks`、`oauth2_clients.require_pushed_authorization_requests` 和 `oauth2_pushed_authorization_requests` 表，但 `libs/storage-postgres/` 全目录对这三者零引用。
- `jwksJson` 与 `requirePushedAuthorizationRequests` 只在 `MemoryClientRepository.cc:157-171` 被赋值，Postgres 路径下恒为空 / false。
- `OAuth2Plugin.cc:267-268` 用默认参数构造 `ClientAssertionVerifier` 与 `ParService`，PAR 记录与 JTI 防重放缓存都是进程内存。
- 动态注册接受 `token_endpoint_auth_method=private_key_jwt`（`ClientRegistrationService.cc:74-76`），但不读写 `jwks`，仍照常返回 `client_secret`（`:278`）。发现元数据通告了 `private_key_jwt` 与 PAR 端点（`DiscoveryController.cc:261,302,383,388`）。

**影响**：生产存储（Postgres）下 private_key_jwt 客户端没有密钥可用，功能不可用；按客户端强制 PAR 的开关无法生效；多副本部署中副本 A 签发的 `request_uri` 在副本 B 被拒，JTI 防重放只在单进程内有效。子审查把它定为 P0，我按"无既有部署可被利用、属于已发布功能的正确性缺陷"降为 P1。

**修复**：用 `/orm-gen` 更新模型，在 `PostgresClientRepository` 与动态注册里读写 `jwks` 与开关（private_key_jwt 客户端必须提供 JWKS 且不发放 secret）；为 PAR 记录与 JTI 实现共享存储（表已建好，或 Redis `SET NX EX`）。

#### E2. N3 PAR 的前通道完整性与强制策略缺口（`f8a26733`）

- `authorize()` 消费 `request_uri` 后（`AuthorizationEndpointController.cc:217-262`）把全部授权参数明文拼进 `/login?...` 重定向（`:683-715`），包括 `scope`、`state`、`nonce`、`code_challenge`。浏览器可以把这些参数改掉再提交，PAR "参数走后通道、前通道不可篡改"的保证在需要登录或同意的流程里不成立。
- `org_id` 取自请求查询串（`:709`、`:786`、`:1194`），PAR 请求里存的 `parReq.orgId`（`:1472`）从未被读取。调用方可以在 `/oauth2/authorize?client_id=…&request_uri=…&org_id=…` 附加未经 PAR 的 `org_id`。后续的 OrgContextGate 会重新校验成员资格，所以这不是直接的越权，但 PAR 的参数绑定被绕开了。
- 带 `request_uri` 的请求只校验了 `client_id` 非空（`:221-229`），不拒绝同时出现的 `request` 或其它授权参数。
- `requirePushedAuthorizationRequests` 只在 `:1308` 检查一次；直接发码的 `POST /oauth2/login` 与 `/oauth2/consent` 不检查，攻击者可以让浏览器直接走 `/login?...` 绕过。注意该开关在 Postgres 下恒为 false（见 E1），所以绕过只在内存存储模式可达。

**修复**：把已推送的参数绑定到服务端的一次性授权事务，贯穿 `/login` 与 `/consent`，不再回传浏览器；消费 PAR 时恢复 `pushed.orgId`，PAR 路径禁止从查询串读 `org_id`；`request_uri` 与 `request` 或其它授权参数并存时返回 `invalid_request`；在 `/oauth2/login`、`/oauth2/consent` 对强制 PAR 的客户端拒绝非事务来源的提交。

#### E3. N4 密码重置后吊销浏览器会话传错键（`4175672b`）

`PasswordResetService.cc:311-325` 的 `revokeBrowserSessions` 捕获 `userId` 并调用 `store->revokeAllForUser(std::to_string(userId), "", ...)`。接口签名要求的是 `publicSub`（`ISessionStore.h:73-75`），存储按 `publicSub` 建用户索引（`RedisSessionStore.cc:683-700`）。同一函数的 `:275` 已经取得了 `publicSub`，下面的 token 吊销也正确用了它，只有这一处传了内部整数 id。

**影响**：内存与 Redis 两种会话存储都匹配不到任何记录，其它设备上的浏览器会话在密码重置后继续有效，而响应体写着 "All existing sessions have been revoked"（`:301`）。只有当前请求的 `req->session()->clear()` 生效，而密码重置通常在未登录的设备上完成。

**修复**：改为捕获并传入 `publicSub`。

#### E4. N5 上游 OIDC 响应未判类型即 `.asString()`（`9d081a74`）

`OidcUpstreamAuthService.cc:92-94`（管理员提供的 endpoint 覆盖）、`:131-136`（discovery 文档的 `issuer` 与三个端点）、`:244`（token 响应的 `access_token`）都直接调用 `asString()`。jsoncpp 对 object / array 类型的值会抛 `Json::LogicError`，而这些调用发生在 drogon `HttpClient` 的异步回调里，没有 try/catch，异常会逃逸到事件循环并终止进程。

**影响**：一个上游 IdP（或 `http://` discovery 的中间人）只要在 discovery 文档里返回 `"issuer": {}` 就能让整个授权服务器进程退出；刷新任务每 60 秒重试一次，会形成崩溃循环。触发需要运维已配置该上游。

**修复**：所有远端 JSON 取值先判 `isString()`；回调体包 try/catch 并以失败回调返回；discovery 端点校验为合法的 `https://` URL（可与 issuer 同源）。

### F. P2

**N6 `trantor::Date` 本地墙钟绑定 ×3。** 仓库自己在 `AuditService.cc:269-270` 写明 "Drogon binds Date as local wall time"，并在 `82da2453` 为同一问题引入了显式 `+00:00` 的 `utcTimestampForDb`（`:25-39`）。之后新增的三处没有沿用：

- `RegistrationInvitationService.cc:401-402` 用 `trantor::Date` 写入 `expires_at`（`V048:36` 为 `TIMESTAMPTZ`），核销在 `:214` 用 PG 的 `now()` 比较。应用主机与 PG 会话时区不一致时，邀请码会"签发即过期"或超时存活。
- `OrgConsentRequestRepository.cc:1141-1145` 用 `trantor::Date` 比较 `requested_at`，是同意申请通知预算的计数依据；UTC+8 的应用主机配 UTC 的 PG 时窗口被推到未来，预算形同虚设。
- `AuditService.cc:280-285` 的 `failures_today` 用 `trantor::Date`，紧邻的 `logs_today`（`:272-275`）用的是 `utcTimestampForDb`。这条在我自己看过并判"无问题"的 `449412b4` 里，是漏掉的。

修复：统一用 `utcTimestampForDb`，或改用 `to_timestamp($1::double precision)` 绑定数值 epoch（webhook 仓储已有先例）。

**N7 上游 OIDC 出站请求无超时、无目标校验。** `IdentityAssembly.cc:1301-1358` 的 `httpGet` / `httpPostForm` 调 `sendRequest` 时不传超时（drogon 默认 0 即不超时），没有 try/catch，`url.find("://") + 3` 在缺少 `://` 时会下溢。`OidcUpstreamAuthService.cc:222-227` 把 `client_secret` POST 到 discovery 返回的 `token_endpoint`，`:263` 把 bearer token 发到 `userinfo_endpoint`，两者都未校验 scheme 与目标地址。`4175672b` 的 SSRF / 超时加固只覆盖了 `DrogonOAuthHttpClient`。修复：把这两个传输入口收口到 webhook 已有的 libcurl 路径（解析后校验私网、固定 IP、显式超时）。

**N8 MFA 限流键。** `MfaController.cc:793-794` 用 `req->peerAddr().toIp()` 与 `mfaToken` 组成限流键，没有沿用 `auth.rate_limit_trust_forwarded_for` 的可信代理解析。`mfa_token` 取自请求参数（`:725`、`:736`），其值就是用户的公开 `sub`（`SessionController.cc:941`）。反向代理之后所有请求的 peer 地址相同，限流键退化为按 `sub`，任何知道目标 `sub` 的未认证调用者都能把该用户的 MFA 验证打到 429。修复：按可信代理解析客户端 IP；限流键同时约束客户端 IP 与挑战标识；给 MFA 配独立阈值。

**N9 TOTP 防重放仅进程内。** `MfaService.h:161-171` 的 `TotpReplayState` 是 mutex 加 `unordered_map`，单副本内原子，但 P2-4a/b 面向的多副本部署下，副本 A 消费过的验证码在窗口内可重放到副本 B，重启后状态丢失。`MfaController.cc:1354` 的 legacy 回退路径完全没有重放检查。修复：把 `lastUsedStep` 抽成共享端口（Redis Lua 或 `UPDATE … WHERE last_totp_step < $step`）。

**N10 会话桥写回。** `RedisSessionStateBridge::persistResponse`（`:361-412`）是同步 advice，调用 `saveSnapshot` 后立即返回，响应随即发出；`saveSnapshot`（`:474-512`）是整快照 `SET … EX`，失败只打日志。非 sticky 负载均衡下，客户端的下一次请求可能读在写入落地之前（登录、MFA 中间态丢失），登出后的 `DEL` 也同样存在窗口；两个副本并发修改同一会话时后写覆盖先写。竞态窗口是结构性的，是否命中取决于 Redis 时延，多副本 E2E 通过说明常见时序下不触发。修复：关键状态变更点在发送响应前等待写回完成；快照改字段级更新或带版本的 Lua CAS。

**N11 form bearer 未生效。** `a373cd57` 标题声明支持 RFC 6750 §2.2 的表单 bearer，`OAuth2AuthFilter.cc:44-57` 也加了对应分支，但 `/oauth2/userinfo` 只注册了 GET（`TokenEndpointController.h:46-51`、`route_manifest.txt:81`），`POST` 直接 405，测试只直接调用了 filter。另外该分支用 `getParameter("access_token")`，drogon 的这个接口同时读查询串与表单体，与旁边 "never URL query params" 的注释不符。修复：注册 POST 路由并同步 OpenAPI 与 route manifest；只从 body 取值，查询串出现 `access_token` 时拒绝。

**N12 同意申请通知。** 预算按表内现存行数计（`OrgMemberService.cc:1918-1932`，每小时 5 次、最多 20 名收件人），而撤回是物理删除（`OrgConsentRequestRepository.cc:858-870`），提交后撤回即可让计数归零，任意普通成员可反复触发向管理员的群发。邮件的 MIME boundary 是固定常量（`EmailService.cc:167`），驳回理由原样取用（`OrgMemberService.cc:2449-2455`）后拼入正文（`:1903-1904`），没有过滤 CR/LF，组织管理员可以在通知邮件里闭合 multipart 并注入任意 HTML。修复：预算改用独立单调计数；boundary 每封随机生成；驳回理由过滤 `\r\n`。

**N13 Redis 限流器静默 fail-open。** `RedisFailureRateLimiter.cc` 的故障、异常、超时分支一律返回 `seconds(0)`（`:78,85,119-139`），整个文件没有一条日志。Redis 故障期间 `/oauth2/token`、`/oauth2/mfa/verify` 的失败限流完全失效且运维不可见。修复：记录告警，并在故障期间降级到本地 `RateLimiter`。

**N14 CSV 导入。** subject mapping 的插入是 fire-and-forget（`UserImportService.cc:388-414`，回调只打日志就继续），strict 模式下事务对象上的失败会把整个事务置为 aborted 而行结果仍报成功。`makeOnceResponse` 的 180 秒超时（`:1050`）只替换回调，导入在超时后继续执行并提交，客户端拿到 504 但账号已建；并发导入数量没有上限〔后两点中的并发上限为子审查证据〕。修复：mapping 插入串入回调链；超时时置位 `job->abandoned`；加并发槽位上限。

**N15 客户端认证冲突。** `/oauth2/token` 解析 Basic 后，请求体里不同的 `client_id` 被静默忽略（`TokenEndpointController.cc:1209-1210`）；`enforceClientAuthMethod`（`:594-645`）对 `none` 只检查 secret 非空，`Authorization: Basic <base64(cid:)>` 可通过；各端点都不检测同一请求同时携带 `client_assertion`。RFC 6749 §2.3 要求一个请求不得使用多于一种认证方式。修复：抽取统一的凭据提取函数，Basic 与 body 的 `client_id` 不一致、或出现两种以上凭据时返回 `invalid_request`。

**N16 PAR 端点。** `requirePkce` 写死为仅 PUBLIC 客户端（`AuthorizationEndpointController.cc:1481-1482`），authorize 默认对全部客户端强制（`:1105-1109`），CONFIDENTIAL 客户端能通过 PAR 却在 authorize 失败。整个控制器没有 `withRateLimitGate` 调用（`/oauth2/token`、introspect、revoke 都有），PUBLIC 客户端无需凭据即可创建记录，每次创建做一次全表清理扫描（`ParService.cc:134`）。未注册的 `redirect_uri` 返回 `invalid_redirect_uri`（`ParService.cc:86`），这是 RFC 7591 的注册错误码。错误文案会暴露客户端的认证方式（`:1510-1540`）。修复：PAR 读取 `auth.require_pkce`；接入失败限流门；错误码改 `invalid_request`；统一对外文案。

**N17 作为 RP 不校验 `id_token`。** `buildAuthorizeUrl`（`OidcUpstreamAuthService.cc:162-174`）只带 `response_type`、`client_id`、`redirect_uri`、`scope`、`state`，没有 `nonce` 与 `code_challenge`；`login`（`:206-254`）兑换后只取 `access_token` 去 userinfo，从不解析 `id_token`。头文件注释（`OidcUpstreamAuthService.h:14-17`）写明这是有意延期到 "P2-1 hardening batch"。现有防护是一次性 `state` 绑定，所以常见的授权码注入被挡住，但这不满足 OIDC Core §3.1.3.7。修复：按事务持久化 `nonce` 与 `code_verifier`，从 `jwks_uri` 拉取并缓存 JWKS，校验签名、`iss`、`aud`、`exp`、`nonce` 与 `id_token.sub == userinfo.sub`。

**N18 上游 registry 刷新。** `listAll` 在 DB 失败时回调空列表（`PostgresUpstreamProviderRepository.cc:77-80`），runtime 把空列表当作"没有 provider"直接 `commit({})`（`UpstreamProviderRuntime.h:155-161`），一次瞬时 DB 错误会让全部上游登录失败直到下一次刷新。`:173-196` 在遍历 `snap->records` 的 range-for 里对它 `std::move`；discovery 命中缓存或端点覆盖齐全时回调是同步的（`OidcUpstreamAuthService.cc:95-98,117-118`），所以缓存建立后每个刷新周期都会走到，形式上是未定义行为，实际后果取决于 STL 实现。管理端 create / update / remove 要等 `refresh` 完成才回包（`UpstreamProviderAdminController.cc:287-300`），配合 N7 的无超时可能永久挂起。修复：`listAll` 回调带 `ok`，失败时保留旧快照；循环外拷贝待解析列表；管理端接口加超时。

**N19 Redis 缓存路径时钟源混用。** `not_before` 用 `std::chrono::system_clock::now()` 写入，`RedisCachedTokenRepository.cc:328-329,343-344` 却用 `std::time(nullptr)` 比较，跨秒边界时刚签发的 token 会被判未生效并返回 `nullopt`。`7c78f320` 已在 `PostgresTokenRepository.cc` 为同一问题改用 `system_clock`，注释里写明了原因（Linux 上 `time()` 读 `CLOCK_REALTIME_COARSE`），但 Redis 缓存路径（生产目标架构）漏了。修复：两处统一改用 `system_clock`。

**N20 `prompt=consent` 丢失。** `:304` 读取了 `prompt`，重定向到 `/login` 时（`:683-715`）没有带过去；前端的透传白名单也不含 `prompt`〔子审查证据〕。`prompt=consent` 的请求在用户登录后恢复 `/oauth2/authorize` 时变成普通请求，已有同意记录的情况下静默签发授权码。修复：重定向时透传 `consent`，白名单加入 `prompt`。

**N21 联邦自动建号的邮箱处理。** `mapClaims` 原样提取 `email`（`OidcUpstreamAuthService.cc:190-203`），不看上游的 `email_verified`，不做小写规范化；建号语句硬编码 `email_verified = true`（`PostgresSocialAccountRepository.cc:202-206`），邮箱原样绑定（`:317-319`），空邮箱以 `''` 入库。`idx_users_email_unique` 是 `WHERE email IS NOT NULL` 的部分索引（`V019:10-12`），空串不算 NULL，所以第二个无邮箱的联邦用户会因唯一冲突建号失败。上游未验证的邮箱在本地被标成已验证，可能影响按邮箱匹配的组织邀请与找回流程，这部分链路我没有追。修复：仅当上游 `email_verified` 为真时置位；入库前规范化；空邮箱写 NULL。

### G. P3

- **N22** Redis refresh token 持久化（`a373cd57`）落在已弃用模式：`storage_type="redis"` 的刷新授权在入口就被拒绝（`OAuth2Plugin.cc:1092-1110`），写入失败仍回调成功（`RedisTokenRepository.cc:229-240`），`inspectRefreshToken` 等三个方法未重写。子审查定的 P0 我降为 P3。
- **N23** PKCE 消费端仍保留 `plain` 回退：`TokenService.cc:1051-1054`、`Pkce.cc:17-25`。所有授权入口已拒绝 `plain`，这里是纵深防御缺口。
- **N24** `ClientAssertionVerifier`：未检查 RSA 模数位长（`ClientAssertionVerifier.cc:130-180` 无 `BN_num_bits`）、整个文件不处理 JWS `crit` 头（RFC 7515 §4.1.11 要求拒绝未理解的扩展）；未校验 JWK 的 `alg` / `key_ops`、布尔型 `nbf` / `iat` 被当作数值放行〔后两点为子审查证据〕。
- **N25** SSRF 加固不完整：`RuleSet.cc:19-22` 的注释说 "delivery-time hardening lives in the HTTP adapter"，但 `DrogonOAuthHttpClient.cc:48-150` 只有 10 秒超时与 try/catch；`parseIpv4Octets`（`:44-75`）对 `127.1`、`0177.0.0.1`、`0x7f.0.0.1` 这类带点的非标准写法返回 false 即放行。backchannel logout URI 只能经管理员客户端管理写入，所以是纵深防御项。
- **N26** 上游 provider 的 `issuer` 可改（`PostgresUpstreamProviderRepository.cc:212-215`），删除时映射被有意保留（`:282-285`），而身份映射按 `(provider_key, subject)` 建键。改 issuer 或用同一 key 重建指向另一个 IdP 后，新 IdP 里同 `sub` 的用户会登录到原账号。需要管理员操作才会触发。
- **N27** 上游 IdP 写接口用 `roles:write` scope 且控制器内没有审计调用（`UpstreamProviderAdminController.cc:184-196`）。默认配置下由 catch-all 的 admin 角色兜底。
- **N28** `42eb5928` 的旧 social provider 热更新路径存在无锁读写（`AuthProvidersController.h:65-79`、`SocialAuthService.h` 的 `setCredentials`）；运行时启用旧 provider 不会把 service 重新绑定到 Controller。〔子审查证据〕
- **N29** `ClientManagementService.cc:596,661` 的 `Mapper` 构造无 try/catch，`:540-541,608-609` 未判类型即 `asString()`，`:880` 的 `newTransaction()` 在 try 外。〔子审查证据〕
- **N30** `extractSessionClientIp` 无条件信任 `X-Forwarded-For` 与 `X-Real-IP`，无长度上限（`SessionStoreHelper.h:24-54`），与限流器的可信代理开关不一致。
- **N31** 邀请码 `consume`（`RegistrationInvitationService.cc:211-227`）与异步回调内的 `revoke`（`:522`）没有 try/catch，同步抛出时回调永不触发；`POST /api/register` 无应用层限流（`SessionController.cc` 没有任何限流调用），属既有缺口。
- **N32** `oauth2.login_url` / `consent_url` 没有 URL 校验〔子审查证据〕；`.env` 会沿 `.`、`..`、`../..` 查找且优先于进程环境变量（`ConfigManager.cc:38-42,116-127`），生产主机上一份残留的 `.env` 可以覆盖重定向目标。
- **N33** `RedisCachedTokenRepository::introspectToken` 在 token 于回源期间过期时仍返回权威结果（`:464-472`，`active = true`），窗口只有毫秒级。
- **N34** 契约缺口（机器门覆盖不到）：`POST /oauth2/par` 缺失于提交态 `openapi.json`（yaml 有、json 无）；邀请码端点 `used_at` 可为 null 但未标 nullable、`requestBody.required: false` 而实现要求 body、DELETE 的 200 响应无 schema；PAR 的 `state` 在实现中必填（`ParService.cc:88-89`）但 yaml 未声明；CHANGELOG 对 PAR、private_key_jwt 零提及。
- **N35** 设备授权先校验授权范围再验密钥（`DeviceAuthController.cc:261,279` 在 `:291-308` 之前），未认证调用方可探测机密客户端的配置。
- **N36** R5 的同型：多个控制器可注入的 `shared_ptr` 成员与 `identityState().sessionStateBridge` 为无锁读写。〔子审查证据〕

### H. RFC 合规结论（更新）

首版结论作废。按当前代码，本窗口存在以下 RFC 相关偏差，均已在上文给出证据与修复：

| 规范 | 偏差 | 对应 |
|---|---|---|
| RFC 9126 | PAR 参数经前通道回传；按客户端强制 PAR 可绕过；`request_uri` 与其它授权参数并存不拒绝；PAR 与 authorize 的 PKCE 策略不一致；用 RFC 7591 的错误码回应授权请求 | N3、N16 |
| RFC 6750 §2.2 / §2.3、OIDC Core §5.3 | UserInfo 的 POST 表单 bearer 未注册路由；filter 分支会读取查询串中的 token | N11 |
| RFC 6749 §2.3 | 同一请求携带多种客户端认证方式不拒绝；Basic 与 body 的 `client_id` 不一致不拒绝 | N15 |
| OIDC Core §3.1.3.7 | 作为 RP 不校验 `id_token`、不发 nonce 与 PKCE | N17 |
| OIDC Core §3.1.2.1 | `prompt=consent` 在登录往返后丢失 | N20 |
| RFC 6238 §4.2 | TOTP 防重放仅在单副本内有效 | N9 |
| RFC 7515 §4.1.11、RFC 7518 §3.3 | 不处理 `crit`；无 RSA 密钥长度下限 | N24 |
| RFC 7636 | token 端点仍保留 `plain` 回退 | N23 |

**已核对且符合的要点**（子审查逐项核对，部分经我抽查）：PAR 的 `request_uri` 使用 256 位 CSPRNG 并带 `urn:ietf:params:oauth:request_uri:` 前缀、一次性消费与客户端绑定在单进程内正确、PAR 端点带 `Cache-Control: no-store`；private_key_jwt 只允许 RS256 / ES256、拒绝 `alg=none`、强制 `iss == sub == client_id`、`exp` 必填且寿命不超过 300 秒、`jti` 必填；RFC 9207 的 `iss` 出现在成功与错误重定向中并被发现元数据通告；HTTP Basic 的凭据按 RFC 6749 §2.3.1 做 URL 解码；所有授权入口强制 S256，发现元数据只通告 `["S256"]`；`/oauth2/revoke` 的审计已改为摘要。

### I. 确认无问题的区域

- **机器门**在 `4242a979` 全部通过：spec-governance（routes 159 / docs 157 / yaml 155）、SDK 漂移检查（Python 391 文件、Go、TS 零漂移）、migration-check（V001–V049 与基线一致）、api-diff（264 个公共头）、double-move 守卫（504 个源文件）、测试命名。三条新迁移 V047–V049 幂等、无破坏性语句；错误码 3028、3029 的八处同步点一致。
- **邀请码**：核销由单条条件 `UPDATE … WHERE … used_count < max_uses AND (email IS NULL OR email = $2) RETURNING id` 原子仲裁（`RegistrationInvitationService.cc:211-227`）；明文码只在创建响应出现一次；管理端点在默认配置下落入要求 admin 的 catch-all。
- **`/api/me/sessions`**：严格按过滤器注入的用户鉴权，跨用户统一 404，返回字段不含凭证〔子审查证据〕。该功能初版曾把原始 `JSESSIONID` 当作会话 id 返回，已在 `82da2453` 用独立的 `session_store_id` 修掉。
- **webhook 传输的 SSRF 防护**（N1 除外）：解析一次、校验全部应答、`CURLOPT_RESOLVE` 固定 IP，另拦了文档地址段与 NAT64 前缀（`IdentityAssembly.cc:166-285`）。
- **联邦登录**：一次性 `state` 由 Redis Lua 原子比较并删除，带 Origin 白名单与 `Sec-Fetch-Site` 校验；账号绑定只按 `(provider, subject)`，不按邮箱自动合并，用户名冲突时拒绝而不收养；上游 claim 不能影响本地角色与组织成员资格〔子审查证据〕。
- **补审的修复与重构**：`5a50c5fa` 的 "PKCE fallback" 是非安全上下文下的纯 JS SHA-256 实现，没有降级到 `plain`；consent 的 XHR 提交保留了全部四道门禁。`f90962d1` 不构成静默登录或 open redirect。`12c6fdbc` 逐键逐类型等价。`8aac1cc3` 只配旧键名时回退到安全默认 `true`。`8707ce2d`、`9c682c25` 的各 grant 响应字段与重构前等价。`3edd94a7` 的 61 个事件名逐一字节一致。`bded93ab`、`51f084aa` 的 scopes 替换在 commit 之后才回包。
- **其余小提交**：`4242a979`、`7c78f320`、`4c71ff37`、`8f8d1466`、`460a5409` 及三个 dependabot 升级（均为 minor / patch）未见问题。

### J. 证据不足 / 未验证

1. N1 的实际表现（崩溃还是静默堆损坏）没有运行验证，结论基于语言与库的标准语义。
2. N6 依赖应用主机与 PG 会话的时区不一致；Drogon 把 `trantor::Date` 绑定为本地墙钟这一点，我依据的是仓库自身的注释与同提交引入的修正，没能在本机 drogon 源码里定位到 binder 的具体行；`V038` 的列类型为子审查引用。
3. N7、N25、N32 的可利用性取决于部署拓扑：谁能配置上游 IdP、生产主机上是否存在可写的 `.env`。
4. N10、N19、N33 是竞态类问题，机制成立但触发频率无法从仓库事实推出。
5. 标〔子审查证据〕的条目我没有逐行复核。
6. RFC 条款号只对上表列出的部分有把握，其余未逐字核对。

---

# 首版快照（2026-11-29）

> 以下正文不再改写，现状以上方复核为准。

> **审查基准**：分支 `feat/p2-2b-webhook-subscriptions`，HEAD = `7c2c7e62`（本地 ahead 3 / behind 1，**未推送**），另含 39 文件工作区未提交改动。
> **时间窗**：2026-11-15 ~ 2026-11-29（约 50 个提交 + 工作区 diff）。
> **方法**：三路并行子审查（行为/并发/RFC 类提交、权限与多租户类提交、跨端契约同步点）+ 对全部高危证据的人工逐跳复核。全程只读（git log/show/diff + 只读门禁脚本 `migration_check.py`、`regen_clients.py --check`、两个镜像一致性检查），未修改任何代码。
> **范围声明**：只报告能用仓库事实（代码行、diff、commit）支撑的发现；证据不足处集中在 §6 明示。级别：P0 立即处理 / P1 推送或合入前处理 / P2 尽快排期 / P3 低危与加固。

---

## 0. 问题总表

| # | 级别 | 类别 | 一句话 | 来源 | 状态 |
|---|---|---|---|---|---|
| R1 | **P0** | 权限绕过 | `31214d4b` 与既有"角色指派无权限约束"缺陷组合，出厂配置下受托 `users:write` 账号可自助升级全权 admin | commit `31214d4b` | 已人工复核 |
| R2 | **P1** | 运行可用性 | webhook SSRF 校验把阻塞式 `getaddrinfo` 放上 HTTP IO 线程与 DB 回调线程 | 工作区未提交 diff | 已人工复核 |
| R3 | **P1** | 运行错误/迁移纪律 | 已提交的迁移 V046 被原地改；对已应用旧版的环境 claim 必败、scope 缺失 | 工作区未提交 diff（HEAD `7c2c7e62` 已含旧版） | 已人工复核 |
| R4 | P2 | 运行错误（关停挂起） | SIGTERM 落在启动期 DB 在飞窗口时优雅关停可永久挂起 | `ebb6a570` | 子审查证据链 |
| R5 | P2 | 数据竞争（关停 UB） | `shutdown()` 无锁 reset `shared_ptr` 与在飞请求处理器竞争 | `ebb6a570` | 子审查证据链 |
| R6 | P2 | SSRF TOCTOU | 校验解析与实际连接之间三次独立 DNS 解析，DNS rebinding 可绕过私网拦截 | 工作区未提交 diff | 已人工复核 |
| R7 | P3 | CI | llms.txt freshness 门在含 `docs/**` 的 PR 必挂 | 工作区未提交 diff | 子审查机检 |
| R8 | P3 | 跨端契约 | webhook 操作 operationId 在 openapi.yaml 与 openapi.json 间漂移 | `7c2c7e62` | 子审查 |
| R9 | P3 | 跨端 | admin 前端登录 scope 列表漏 `webhooks:read/write`（latent） | 工作区未提交 diff | 子审查 |
| R10 | P3 | 加固 | SSRF IP 判定对不可解析字符串 fail-open；注册时解析失败跳过检查 | 工作区未提交 diff | 已人工复核 |
| R11 | P3 | 注入面（既有） | 审计导出 CSV 公式注入未中和；`d58514e7` 扩大暴露面 | `d58514e7` + 既有代码 | 子审查（低置信） |
| R12 | P3 | 语义陷阱 | app 转回个人时所有权落在可能已离组织的原 creator | `aee7f9a7`/`5067ff4a` | 已人工复核 |
| R13 | P3 | 杂项加固 | purge 无批删上限；错误串按字节截断可能切坏 UTF-8；metrics 序列兼容备注 | 工作区 diff / `e594caa0` | 已人工复核 |

**RFC/OAuth2/OIDC 合规结论**：本窗口内**未发现违背 RFC 6749/6750/6819、OIDC Core 的改动**。`3b4abb87`（state 逐字节透明回传、删除 `?#&` 拒绝逻辑）反而更符合 RFC 6749 §4.1.2/§10.12 的 opaque state 语义（已核对 drogon csp `[[...]]` 不做 HTML 转义、转义恰好一层）；`3f541ad3` 钉住 redirect_uri 保序/重复/空数组行为（RFC 层面重复项无害）。webhook HMAC 签名不是 RFC 对象；签名方案改为 `"<timestamp>.<body>"` + 新头 `X-Fulla-Timestamp` 属自有协议演进，分支未推送故无既有消费者，文档 `docs/domains/webhooks.md` 与实现一致。

---

## 1. R1（P0）：受托 `users:write` → 全权 admin 的端到端提权链

**性质**：权限绕过/权限放大。`31214d4b` 本身只是修 sign-in（委托管理员登录被 client allowlist 拒绝），但它把一个**早已存在的服务端缺陷**（角色指派不校验调用者自身权限）从理论不可达变为**出厂默认配置下开箱即用**。

**证据链（每一跳均已人工复核当前代码）**：

1. `31214d4b` 把官发 `fulla-admin-console` 客户端 `allowed_scopes` 扩到 12 项（含 `users:read`、`users:write`）——`apps/server/config/config.json`（该 commit diff）；scope 签发按用户权限集裁剪（`libs/oauth2/src/protocol/AuthorizationService.cc:171-179`），所以被委派了 users 权限的账号能从官发客户端拿到 `users:write` token。
2. RBAC 规则 `/api/admin/users.*` → `["users:read"]` 对该路径**所有方法**生效（`apps/server/config/config.json:227-229`；`libs/drogon/src/filters/AuthorizationFilter.cc:103-114` 最长 pattern 先匹配）。
3. `PUT /api/admin/users/{userId}/roles` 走 `UserAdminController::assignUserRoles` → `UserService::assignUserRoles`（`libs/drogon/src/controllers/UserAdminController.cc:129-138`），controller 层无附加检查。
4. **角色指派完全不看调用者持有什么**：`libs/drogon/src/admin/UserAdminService.cc:1644+`，body 里 `roles` 数组逐名收集，`keepsAdmin` 只用于"最后一个 admin 不可移除"的 409 守卫，没有任何"不得授予高于自身权限的角色 / 非 admin 不得改角色"的约束。`createUser`（同文件 :794-810）同样原样指派 body 里的 roles。
5. 提权即生效：拿到字面 `admin` 角色后，下次登录 `hasAdminRole` 字面通道签发全部 12 个 scope（`AuthorizationService.cc:330-334`），catch-all `/api/admin/.*` → `["admin"]` 全放行。

**为何以前不可利用**：改动前官发客户端 allowlist 不含资源 scope，自注册客户端只能取 `self_service=true` 的 scope（`apps/server/src/openplatform/ApplicationService.cc:453-460`）——`users:write` token 无处可签。`config.ci/prod/bench.json` 因 rbac_rules 无 users 规则仍 fail-closed，但 **`config.json`（默认）与 `config.dev.json` 是开的**。

**覆盖缺口**：`31214d4b` 新增的 `AdminRbacEnforcementHttpTest` 只钉住 users:read-only 红线，无"users:write 受托账号尝试角色指派"的负向测试。

**建议修复（任一即可封死链路，建议两个都做）**：
- rbac_rules 增加更具体规则把角色授予留给字面 admin（filter 支持 pattern 长度优先匹配，`AuthorizationFilter.cc:103-114`）：如 `"/api/admin/users/.*/roles"`（PUT）与 `"/api/admin/users"`（POST create 带 roles）→ `["admin"]`；
- 服务端在 `assignUserRoles`/`createUser` 校验"被授予角色的权限集 ⊆ 调用者权限集"，并禁止非 admin 修改自己的角色；
- 补集成测试：users:write 受托账号 PUT roles 加 `admin` 必须 403。

---

## 2. R2（P1）：阻塞式 DNS 解析跑在 IO 线程与 DB 回调线程

**位置**：工作区未提交 diff，`apps/server/src/bootstrap/IdentityAssembly.cc:73-109`（`resolveHostIps`，直接 `::getaddrinfo`，阻塞）。

**调用路径与线程上下文**（已人工核对）：
- **HTTP IO 线程**：admin `POST/PUT /api/admin/webhooks` → `parseBody` → `WebhookDeliveryService::validateEndpointForRegistration` → `hostResolver_`（即 `resolveHostIps`）。Drogon handler 默认在 IO 线程执行，DNS 变慢（解析器超时典型 5s+）会拖住整个 IO loop 上的所有请求。
- **DB 回调线程 ×2/次投递**：`attemptDelivery` 内 `hostResolver_` 一次 + `webhookPostJson` 内 `resolveHostIps` 又一次（`IdentityAssembly.cc:776-806`），两者都在 `insertDelivery`/`claimDueDeliveries` 的回调线程上执行。批量 50 条并发尝试时，慢 DNS 可占满 DB 线程池，拖慢全进程 DB 相关请求。
- 加上 drogon `HttpClient` 自身连接前还要再解析一次，单次投递共 3 次独立解析。

**置信度**：阻塞机制高置信（代码结构确凿）；实际影响幅度取决于部署环境 DNS 时延，"DNS 劣化时全进程请求停顿"是机制必然，日常毫秒级解析下无感。

**建议**：把解析挪到 drogon 线程池（`app().getThreadPool()->runAsyncInLoop` 或独立 worker）；解析结果做短 TTL 缓存（注册与首次投递复用）；理想方案是与 R6 合并——校验时解析一次、直接连接该 IP 并校验 SNI/证书。

---

## 3. R3（P1）：已提交迁移 V046 被原地修改

**事实**：HEAD `7c2c7e62` 已含 V046（CHECK 为 `status IN ('pending','delivered','dead')`）；工作区把同一文件原地改为加 `'delivering'`、cascade 注释、retention 索引、`webhooks:read/write` scope/permission 种子，并同步改了 `tools/migration-check/baseline.json` 的 hash（`f017cec3…` → `3a282511…`）。

**为什么机器门是绿的但仍危险**（均已人工核实）：
- `SchemaManager` 只按版本号跳过已应用迁移、记录 checksum 但**从不比对**（`apps/server/src/SchemaManager.cc:430-453`；`tools/migration-check/migration_check.py` 文件头自述"edits to an already-applied migration go unnoticed"）。
- 对**任何已执行过 HEAD 版 V046 的数据库**：`CREATE TABLE IF NOT EXISTS` 不会更新 CHECK → 新代码写 `'delivering'`（`PostgresWebhookRepository.cc` claim SQL）直接被 `webhook_deliveries_status_valid` 拒绝 → **每次 claim 报错、webhook 投递永久失效**；且 `webhooks:read/write` 的 scope/permission 种子行永远不落库 → admin console 的 webhook 端点授权失败。
- `sync-points.md` 的字面规则是"基线内迁移不可原地改，写新的前向迁移"。

**缓解因素**：分支未推送（ahead 3），除本机/预览库外无环境应用过旧 V046。

**建议**：推送前二选一——
1. **amend**（推荐，分支未推送即未发布）：把 V046 改动保持原地为一次干净提交，并 `db-reset` 本地库重放全链；
2. 若该分支已被任何人部署过：保持 V046 原样，把 deltas 拆到新的 `V047`（含 `DROP CONSTRAINT IF EXISTS` + `ADD CONSTRAINT`、retention 索引、ON CONFLICT 种子）。

---

## 4. R4（P2）：SIGTERM 早期窗口优雅关停可永久挂起（`ebb6a570`）

**机制**（子审查证据链，drogon 1.9.13 上游源码已核对）：
- `apps/server/src/main.cc:143`：启动重试任务 `result->get_future().get()` 无超时阻塞，promise 只由 DB 回调兑现；`main.cc:566-567` 在 `run()` 返回后 `startupRunner.joinAll()`。
- drogon `quit()` 先 `dbClientManagerPtr_.reset()` 再停 loop；`PgConnection::handleClosed()` 对在飞查询**直接丢弃回调**（不会以错误结果调用）→ promise 永不 set → join 永久阻塞，直到编排器 SIGKILL。迁移线程 `MigrationRunner.cc:116-120` / `SchemaManager.cc:261-274` 的 `commitFuture.get()` 同构。
- 窗口：启动后约 2~30 秒内、恰有查询在飞时收到 SIGTERM。窄窗口，但一旦命中就是 30s+ 后被 SIGKILL（且该路径正是为修 #372 的确定性关停而加）。

**建议**：`wait_for` 加超时上限（30s 量级，超时告警并放行退出）；或调整关停顺序——先 join 启动线程再 `app().quit()`；`commitFuture` 同样兜底。

## 5. R5（P2）：关停期无锁 `shared_ptr` reset 与在飞请求竞争（`ebb6a570`）

- `libs/drogon/src/plugin/OAuth2Plugin.cc:902-904`：`jwkManager_/auditSink_/metrics_.reset()` 无锁；drogon `quit()` 先 reset 插件、后停 IO loop，在飞 userinfo/token 请求可并发 `getJwkManager()` 等无锁拷贝 → UB。`authorizationService_.reset()`（:880）有 `adminScopesMu_` 保护，其余新增 reset 没有。
- `libs/drogon/src/UserReadCache.h:142` 新增 `reset()`：`redisClient_.reset()` 与请求线程 `auto redis = redisClient_;`（:171/245/383）对同一非原子 `shared_ptr` 并发读写。
- 备注：旧成员（`tokenService_` 等）同型 reset 是既有模式，本提交扩大了面。

**建议**：`std::atomic<std::shared_ptr<T>>`（需 C++20）或统一一把 shutdown 读写锁；`UserReadCache::redisClient_` 至少共用 `memoMutex_`。

## 6. R6（P2）：SSRF 校验的 DNS rebinding TOCTOU（工作区 diff）

注册（`validateEndpointForRegistration`）、投递（`attemptDelivery`）、传输（`webhookPostJson`）、drogon `HttpClient` 连接——四个环节各自独立解析 DNS。校验时解析到公网 IP、实际连接时同名再解析到私网 IP（低 TTL DNS rebinding）即可绕过 `isPrivateOrReservedIp` 拦截。

**缓解面**：webhook 注册是 admin-only（`webhooks:write` + admin 角色），且配置本就提供 `allow_private_targets` 出口——此防护属纵深防御。**建议**：校验后固定已验证 IP 建连（SNI/Host 保持原域名，连接前校验目标 IP），才能闭合 TOCTOU；否则应在文档明示此为已知边界。

## 7. R7–R9（P3）：契约与同步点缺口（子审查机检 + 人工核对）

- **R7（CI 必挂）**：新增 `docs/domains/webhooks.md`（+zh 镜像）与 `website/sidebars.js` 改动，但 `website/static/llms.txt`/`llms-full.txt` 未再生成（grep "webhook" 为 0）；`.github/workflows/website.yml:54-57` freshness 门对任何含 `docs/**` 的 PR 执行生成+`git diff --exit-code`，必红。修：跑 `node scripts/gen-llms-txt.mjs` 再生成。
- **R8**：4 个带路径参数的 webhook 操作 operationId 两侧漂移——yaml 用 `get_api_admin_webhooks__webhookId_`（FastAPI 式转义），运行时 `openapi.json` 用 `get_api_admin_webhooks_{webhookId}`；其余全部 templated 端点两侧同型，仅 webhook 偏离。〔2026-12-03 更正：此句有误，全量比对为 30 处漂移，见复核 B.2〕无门禁覆盖此差异。修：统一为一侧风格（建议以 json 机器约定为准改 yaml）。
- **R9**：`frontends/admin/src/stores/auth.ts:84-91` `CONSOLE_LOGIN_SCOPE` 仍 13 项，后端五处配置 + 种子 + 三处服务端默认值都已加 `webhooks:read/write`；配套 e2e 断言同源所以测试不会红（"错得一致"）。当前 admin 前端无 webhook 页面，属 latent；委托管理员将来无法被签发该 scope。修：补两项 + 更新断言。

## 8. R10–R13（P3）：低危与加固项

- **R10（工作区 diff，已复核）**：`isPrivateOrReservedIp` 对无法解析的 IP 字符串返回 false（fail-open）。当前 `resolveHostIps` 只产出 `inet_ntop` 规范串，实际不可达，纯加固：未知格式应 fail-closed。另外注册路径 resolver 返回 false（如注册瞬间 DNS 抖动）会**跳过**检查直接放行——投递端会 fail-closed 拦下，安全上可接受，仅造成"注册成功但永远投不出去"的可用性怪象，建议注册时解析失败要么拒绝要么告警明示。
- **R11（既有，`d58514e7` 扩大暴露面，低置信）**：审计导出 `csvCell` 只转义 `," \n\r`（`libs/drogon/include/fulla/drogon/admin/AuditService.h:56-57`），未中和 `= + - @` 前缀；`user_agent`/`details` 用户可控，admin 在 Excel 打开导出文件有公式注入面。列内容无 secret/token hash（已核实）；RBAC 门禁要求字面 admin。修：`csvCell` 对危险前缀加 `'` 转义。
- **R12（已复核）**：`apps/server/src/openplatform/ApplicationService.cc:1600-1601` 转回个人只 `setOrgIdToNull()`、保留 `creator_user_id`——org 管理员转出后管理权落在可能已离组织的原 creator，调用者自身失去访问。前端已在 `5067ff4a` 加警告（语义是知情的），非 IDOR。建议：转个人要求 creator 仍是 org 活跃成员，或一并把 creator 改为调用者。
- **R13（杂项，已复核）**：
  - `purgeOldDeliveries` 单条 DELETE 无批删 LIMIT（长期运行后大 backlog 会造成长事务/锁）；保留期从部署首日生效，风险低，可加 `LIMIT` 循环批删。
  - `truncateError` 按 512 **字节**截断 vs 列 VARCHAR(512) 按**字符**计：多字节截断可能切坏 UTF-8 序列致 PG 拒绝更新（当前错误源均为 ASCII，理论边界）。可改按字符边界截断。
  - 即发（`dispatchEvent`→`attemptDelivery`）与重试 claim 的双发窗口：HEAD 已有行为，且 `docs/domains/webhooks.md:68` 已明示 at-least-once + 按 `X-Fulla-Delivery` 去重——**符合文档契约**，不需修，仅登记。
  - `e594caa0` 指标序列身份变化（`oauth2_requests_total` 旧代码每请求 +400 且无 `status` 标签 → +1 带标签）：修复正确，但旧 dashboard/告警会静默失效，建议 CHANGELOG 标注 breaking。

---

## 9. 确认无问题的区域（审计正面结论）

- **P2-2b 工作区 diff 的 DB/异步规则合规**：`PostgresWebhookRepository` 全部查询为 async callback + Mapper + Criteria；每处 `Mapper` 构造独立 try-catch 且 catch 必走 `(*sharedCb)(false,...)`（db-operations 规则全项达标）；claim 的 `UPDATE ... FROM (SELECT ... FOR UPDATE SKIP LOCKED) RETURNING` 与 purge 的批删属规则豁免类且注释援引了规则；`updateDelivery` 改造为条件原子 UPDATE 消除了旧 read-modify-write 丢更新问题；`double-move` 无违例（sharedCb 模式一致）。`id BIGSERIAL` ↔ `int64_t` 匹配；payload NOT NULL。
- **行为类提交（子审查逐条过 diff）**：`c712e028`（JWK 不可变快照，atomic_load/store 正确）、`322fff70`（memory 存储登录 fail-closed 正确）、`52db1b0c`（env 别名语义与测试一致）、`3b4abb87`（state opaque，RFC 更合规）、`cdf4e950`（无残留 `[this]`，org_ctx 门控收紧）、`00506feb`/`3f541ad3`/`ac193d67`（test-only）、`e328c1f4`（session_timeout=0 fail-closed 校验，修 Drogon 1.9.13 关停 UB，带测试）、`d16b0e13`/`82cd9578`（行为保持重构，erase+rotate 合规）。
- **权限类提交（子审查逐条）**：`2e7d9717`/`86e9212a`（前端半边，探测不落库）、`e309cb35`（PATCH 有 owner + self_service scope 校验）、`5fef6202`（仅申请人本人、统一 404）、`fc7514e3`（owner/admin 才能列/撤，deleteBy 按 org 过滤）、`8dcf7223`（防枚举统一响应 + 限流）、`38ad89e9`（删除谓词绑定 caller，无枚举 oracle；删最后 passkey 不锁死是 P0-7 明示决策）。
- **契约机器门当前全绿**：`migration_check.py` OK(46)、`api_diff.py` OK(243 headers, v1.6.0)、`regen_clients.py --check` PASS（go/py/ts 与 yaml 逐字段一致，snake_case 无漂移）、spec-governance PASS（routes 150/docs 148/yaml 146）、zh-mirror 54/54、ui-sync in sync、错误码 3027 八处同步点全绿、webhook 端点 5+2 同步点全绿（route manifest/openapi.json/yaml tags/fingerprint/golden/SDK）。

## 10. 证据不足 / 未复核事项（按用户要求明示）

1. **HEAD 快照的门禁**只能对工作区机检，未对 HEAD 复跑（只读约束，不能 stash/checkout）。判断 HEAD 亦绿是基于"客户端 diff 每个 hunk 都对应 yaml diff、无顺手修 drift"的旁证，非机器结论。
2. R2/R4/R5 的**实际触发概率**依赖环境（DNS 时延、关停时机、并发在飞请求），机制成立但频率无法从仓库事实推出。
3. R11 CSV 注入为**既有问题**（非本窗口引入），本审查未构造可运行 payload 验证 Excel 行为，置信度低。
4. `docs/domains/webhooks.md` 的站内链接可解析性未验证（Docusaurus build 未复跑）。
5. webhook 签名方案（timestamp.body）与 PUT partial-merge 语义变更因**分支未推送**判定无既有消费者——若已有外部接收方对接过本分支早期 commit，则属 wire-breaking，需逐方确认。
