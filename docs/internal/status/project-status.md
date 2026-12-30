# 项目状态（活文档）

> **更新日期**: 2026-12-30（基线 `master @ 4d6561bb`，最新发布 **v1.10.0**）
> **维护约定**: 每完成一个工作项或里程碑后更新本文件；开始新工作前先读本文件确认当前状态。
> **权威分层**: **GitHub issue / PR = 工作项状态**，**CHANGELOG = 已交付事实**，**本文件 = 内部事实账本**
> （版本号陷阱、裁定记录、开放集快照、路线图对照）。三者冲突时以 GitHub 与 CHANGELOG 为准，并回头修正本文件。
> **索引**: [docs/internal/README.md](../README.md)（层级边界与目录约定）。

---

## 〇、当前状态速查（2026-12-30 实测）

| 事项 | 事实 | 权威位置 |
|---|---|---|
| 最新版本 | **v1.10.0**（2026-12-29）；此前 v1.9.0（12-23）、v1.8.0（12-19）、v1.7.1（12-09）、v1.7.0（12-04） | [CHANGELOG](../../../CHANGELOG.md) |
| 迁移链 | 最新 **V057**，下一个空号 **V058** | `apps/server/migrations/` |
| 开放工作集 | 开放 issue **62** 个（2026-12-30 同步 13 个 Drogon/AR 跟踪 issue 后：`roadmap` 标签 57 + 存量跟踪 5）；开放 PR **7** 个 | `gh issue list` / `gh pr list` |
| IAM 路线 | P0–P3 全部交付；P4 = 客户触发的战略储备 | [#420](https://github.com/voidvec/fulla/issues/420) |
| AI 产品化 | Wave 0 / 2a / 3 已交付；Wave 1（`fulla-mcp`）与 Wave 2b（CIMD）未开工；Wave 4 已裁定为 Admin Console 优先 | [#443](https://github.com/voidvec/fulla/issues/443) |
| Drogon + C++20 | Stage 0/1 已随 v1.10.0 交付；Stage 2/3 在 `feat/cpp20-coroutines-*` 分支与开放 PR 上 | [#494](https://github.com/voidvec/fulla/issues/494) |
| 架构重构 | AR-1 已随 v1.10.0 交付；AR-2a 在分支；AR-2b…AR-6 未开工 | [#546](https://github.com/voidvec/fulla/issues/546) |
| 最近一次发版审计 | v1.8.0 → v1.9.0 窗口，全部放行项已闭环 | [release-audit-v1.8.1-2026-12-23.md](../audits/release-audit-v1.8.1-2026-12-23.md) |

---

## 一、已发布版本账本

| 版本 | 日期 | 主题 | 迁移 |
|---|---|---|---|
| v1.4.0 | 2026-10-10 | 租户语义 M0–M4 / 组织 / 开放平台 / 商业页（**注意版本号陷阱，见 §四**） | V033–V038 |
| v1.5.0 | 2026-10-16 | IAM 路线 **P0 正确性与可信度**（subject 统一、scope 门控、恢复码、三库互操作冒烟设施） | V039 |
| v1.6.0 | 2026-10-30 | IAM 路线 **P1 接入体验闭环**（品牌化、邮件模板、claims 映射、TS SDK、DCR、RBAC enforcement） | V040–V044 |
| v1.7.0 | 2026-12-04 | IAM 路线 **P2 企业联邦与事件** 全量 6 包 + P3-1/2/3 提前交付 + 前端差距 Phase 1+2 | V045–V051 |
| v1.7.1 | 2026-12-09 | 补丁：#391 stdout 日志冻结、libcurl SMTP 初始化、`/scim/*` 路由；ADR-0015 | — |
| v1.8.0 | 2026-12-19 | IAM 路线 **P3 协议完备与生产纵深** 全量 8 包；薄客户端 SDK 改 MIT（ADR-0016）；CLA v1.0 | V052–V055 |
| v1.9.0 | 2026-12-23 | 9 维发版审计 SOP；P2/P3 管理界面（#563）；审计完整性（#562）；安全加固；compose 旧名收尾 | V056 |
| v1.10.0 | 2026-12-29 | Drogon 1.9.14（DR-1.1–1.8）；arch-guard 棘轮 AR-1；协程迁移清单 DR-0.3；协议合规加固 | V057 |

逐条事实以 CHANGELOG 为准；本表只做导航。

---

## 二、路线图状态对照（以 GitHub epic 为准）

### 2.1 IAM 能力建设（[#420](https://github.com/voidvec/fulla/issues/420)，P0–P4）

| 阶段 | 状态 | 发布 |
|---|---|---|
| P0 正确性与可信度 | ✅ 交付 | v1.5.0（#418 已关） |
| P1 接入体验闭环 | ✅ 交付 | v1.6.0（#419 已关） |
| P2 企业联邦与事件 | ✅ 交付 | v1.7.0（#416 已关） |
| P3 协议完备与生产纵深 | ✅ 交付 | v1.8.0（#417 已关） |
| P3 后置 enabler #539–#542 | ✅ 交付 | v1.9.0（四个 issue 已关） |
| P4 战略储备 | 🗓 客户触发 | SAML / LDAP / per-org issuer / 组织策略包；已建 tracking issue：#580 pairwise subject、#582 DPoP、#593 SCIM Enterprise User 扩展 |

内部计划与决策记录（D1–D8、遗留项处置）见 [iam-improvement-roadmap-2026-10.md](../plans/iam-roadmap/iam-improvement-roadmap-2026-10.md)；
差距调研的 M#/I# 编号表见 [iam-research-report-2026-10.md](../plans/iam-roadmap/iam-research-report-2026-10.md)。

### 2.2 AI 产品化（[#443](https://github.com/voidvec/fulla/issues/443)，Wave 0–4）

| Wave | 状态 | 说明 |
|---|---|---|
| Wave 0 AI-native DX | ✅ 2026-09-20 | `llms.txt` / `llms-full.txt`（#224） |
| Wave 2a 协议半 | ✅ v1.7.0 / v1.8.0 | RFC 9207 `iss`、RFC 8707 端到端绑定、`offline_access` 策略、refresh 收窄 |
| Wave 3 委托链 | ✅ 核心已交付 v1.8.0 | RFC 8693 token exchange + 单跳 `act`；B8 后续（ID-JAG、DPoP）为战略储备 |
| Wave 1 `fulla-mcp` | ⬜ 优先级 1 | 9 个只读 MCP 工具；tracker [#440](https://github.com/voidvec/fulla/issues/440)，子任务 #432–#435 |
| Wave 2b CIMD | ⬜ 优先级 1 | draft-03 客户端元数据文档；tracker [#441](https://github.com/voidvec/fulla/issues/441)，子任务 #436/#437 |
| Wave 4 Admin AI 助手 | 🗓 优先级 2 | 2026-12-21 裁定（#438）：Admin Console 优先、只读诊断工具；尚无工作包 issue |

设计权威：[ai-productization-design-v2.md](../designs/ai/ai-productization-design-v2.md)；本地计划与调研见
[plans/ai-productization-roadmap/](../plans/ai-productization-roadmap/README.md) 与 [audits/](../audits/README.md)。

### 2.3 Drogon 升级 + C++20 协程（[#494](https://github.com/voidvec/fulla/issues/494)）与架构重构（[#546](https://github.com/voidvec/fulla/issues/546)）

| 工作项 | 状态 | 说明 |
|---|---|---|
| Stage 0 决策 / 基线 / 清单 | ✅ v1.10.0 | DR-0.2 基线、DR-0.3 机器可读清单（`tools/migration-inventory/`） |
| Stage 1 Drogon 1.9.14 | ✅ v1.10.0 | DR-1.1–1.8：本地 Conan 补丁配方 `tools/conan/drogon/`、ORM 重生成、有限 DB 超时、错误契约测试 |
| AR-1 arch-guard 棘轮 | ✅ v1.10.0 | R4b（Mapper 上限 203）/ R4c（raw SQL）/ R8（伪服务）+ `--selftest` |
| Stage 2 C++20 + 协程开关 | 🚧 分支完成待合并 | PR #611（含 AR-2a） |
| Stage 3 Pilot / W1 | 🚧 进行中 | PR #591、#595、#599、#600（H-5）、#601 |
| AR-2b … AR-6 | ⬜ 未开工 | #549–#556 |

> **跟踪 issue 已同步（2026-12-30）**：DR-0.1/0.3、DR-1.1–1.5/1.7/1.8 与 AR-1 的工作包 issue（#501、#503–#508、#510、#511、#547）
> 经证据核验后已关闭。**仍开放**：#502（DR-0.2，缺峰值 RSS 工件）、#509（DR-1.6，缺 1.9.14 churn 复测与 #303/#300 结论回填），
> Stage 0/1 汇总 tracker #495 / #496 随其保持开放。

设计权威：[drogon-upgrade-roadmap/](../plans/drogon-upgrade-roadmap/README.md)（路线图 D1–D10、架构重构 AR 设计、Stage 0 清单）。

### 2.4 前端能力差距补齐（无 epic）

Phase 1+2 随 v1.7.0 交付；Phase 3 的 T3.1 / T3.2 随 v1.9.0（#563）交付。**仍未完成**：T3.3 用户端服务层收敛、
T3.4 邮件模板 e2e、T3.5（可选）XC-01，以及待裁定的 Q-1 / Q-5 / Q-6。
见 [frontend-gap-remediation-2026-11.md](../plans/frontend-gap-remediation-2026-11.md) 与
[frontend-gap-analysis-2026-11.md](../audits/frontend-gap-analysis-2026-11.md)。

### 2.5 社区与资金建设（无 epic）

已发生的事实：PR A #478（口径与政策、发版流水线）与 PR C #479（薄客户端改 MIT）均于 2026-12-15 合并；
v1.8.0 落地 CLA v1.0、`funding.json`（Ko-fi）、Announcements 讨论区与 Release 贡献者名单。**PR B 未开**
（仓库尚无 `.github/FUNDING.yml`）。

---

## 三、开放工作集快照（2026-12-30 实测；GitHub 为准）

**开放 PR（7）**：#613 只读 Admin 演示模式；#611 Stage 2（C++20 + 协程基础设施 + AR-2a）；
#601 / #599 W1 协程迁移批次；#600 H-5 协程运行时可观测；#595 Stage 3 Phase B；#591 Stage 3 Phase A。

**存量跟踪 issue（无 `roadmap` 标签，5）**：

| # | 主题 |
|---|---|
| 581 | 跑 OpenID Foundation conformance suite（OP Basic） |
| 425 | SCIM filter / PATCH / 分页 / schema 语义复核 |
| 359 | PR #346 评审遗留（token grant 响应呈现） |
| 340 | 审计延后项：邮件品牌占位符（D8 半）、品牌 e2e 断言、webauthn-delete 审计断言 |
| 303 | drogon 1.9.13 接受 TCP 连接后偶发不响应（CLOSE-WAIT 泄漏） |

**其余待办**：
- `conan.lock` 的 `libcurl/8.6.0` 仍未升级（发版审计遗留项；需跨平台统一刷新 lock）。
- H-3（#534）：lazy Session 上游 issue 草稿仍未提交，见 [upstream-drogon-session-issue.md](../audits/upstream-drogon-session-issue.md)。

---

## 四、长期有效的注意事项与裁定记录

**版本号陷阱（永久记录）**：租户语义那批工作在设计期一直叫 "v1.5.0"，发版时被重编号为 **v1.4.0**；
真正的 v1.5.0 / v1.6.0 是之后的 IAM P0 / P1。任何按标题检索 "v1.5.0 进展" 的旧文档都会读错，以 §一 为准。

**AI-H1 裁定（2026-12-21，#438 已关）**："无嵌入式 AI" 的裁决被放宽——Wave 4 采用 **Admin Console 优先**的
AI 助手（带 Fulla 文档上下文 + 只读诊断工具），排在 Wave 1 与 Wave 2b 之后。门户侧助手草案
[ai-frontend-assistant.md](../plans/ai-productization-roadmap/ai-frontend-assistant.md) 保留为设计输入。

**审计延后项裁定（2026-11-13）**：C-1 维持 `email.allow_org_logo` 占位现状（不实现也不删除；D8 的安全半
已硬编码达成，品牌半无限期搁置，P4 组织策略包若启动再议）；C-2 不补品牌 e2e 断言。跟踪 issue：#340。

**许可裁定（2026-12-14）**：Python 1.0.1–1.7.1 的元数据误写 AGPL 而包内为 MIT，追溯声明保留原文；
npm `fulla-oauth2@1.6.0` 不追加 MIT。现行许可以仓库内 `LICENSING.md` 与 ADR-0016 为准。

**历史 issue 清算**：#21–#46（OAuth/OIDC 审计与早期架构改进）、#54–#91（安全批与评审遗留）、
#103–#122（清理批）、#181–#236（v1.4.x 批）均已在 2026-08 至 2026-09 关闭，明细见 CHANGELOG 对应版本。

---

## 五、历史里程碑（压缩版）

| 日期 | 里程碑 |
|---|---|
| 2026-08-09 | OAuth/OIDC 合规审计 31 项偏差全部修复（PR #44；档案见 `docs/adr/oauth-oidc-compliance-audit.md`） |
| 2026-08-12 | #42 缓存层 Phase 1/2、#43 资源-作用域授权模型、benchmark M2–M4、v1.1.0（旧编号序列） |
| 2026-08-13 ~ 08-18 | 用户管理补全（V024）、Backchannel Logout、OpenAPI 治理、Python/Go 客户端 SDK |
| 2026-08-21 ~ 08-24 | 社交 link/unlink、竞品对比四产品同环境、README 性能徽章 |
| 2026-08-25 | 项目重命名 AuthForge → Fulla，版本序列重置为 v1.0.0（见 `docs/adr/rename-impact-fulla.md`） |
| 2026-08-26 ~ 08-27 | 文档治理 Phase A/B/C：ADR-0001–0014、Docusaurus 站、中英双语 |
| 2026-09-14 ~ 09-17 | v1.2.0 / v1.3.x（审计 P0 批、客户端改名、TOTP 品牌） |
| 2026-09-19 ~ 09-27 | v1.4.0 全量合入、首发博客上线、AI Wave 0、租户语义 M0–M3 |
| 2026-10-10 ~ 10-30 | v1.4.0 / v1.5.0 / v1.6.0 发布 |
| 2026-11-19 | P2-1 OIDC-in 上游联邦交付（V045 + Keycloak 真实上游 E2E） |
| 2026-11-27 | 前端差距 Phase 1+2 合入 |
| 2026-11-29 ~ 12-03 | P2-2b…P2-5、P3-2/P3-3 提前交付；GitHub 路线图基础设施上线；P3 锚点改 v1.8.0 |
| 2026-12-04 ~ 12-29 | v1.7.0 → v1.10.0（见 §一） |

---

*本文件是活文档。任务状态只回填本文件与 GitHub；设计文档管定义不管状态。*
