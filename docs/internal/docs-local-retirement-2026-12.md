# `docs-local/` 退役与迁移记录（2026-12-30）

> **这是什么**：2026-12-30 把被 gitignore 的本地目录 `docs-local/` 迁入入库的 `docs/internal/` 时的**逐文件裁定记录**——
> 每份文档为什么保留、为什么删除；被删文档里别处没有的设计原理以摘录形式留存；以及如何恢复原件。
> **为什么要有这份记录**：`docs-local/` 不在 git 里，删除不可逆；迁入 `docs/internal/` 的内容则随公开仓库可见。
> 所以裁定同时回答两个问题——"维护者 / agent 还需要它吗"与"它可以公开吗"。
> **基线**：`master @ 4d6561bb`（v1.10.0），迁移前 `docs-local/` 共 485 个文件（161 份 Markdown + 324 个资产）。

---

## 1. 结果概览

| 处置 | Markdown | 说明 |
|---|---|---|
| **迁入 `docs/internal/`** | 32 | plans 9、designs 14（其中 `v1.5.0-real-tenant-design.md` 删节后迁入）、audits 8、status 1（重写）；均补"2026-12-30 复核"状态头并按最新进展修正过时事实 |
| **删除 · 可从 git 历史恢复** | 71 | 与删除前最后一次跟踪的 blob 逐字节一致（2026-08-26 文档治理时出库的原件） |
| **删除 · 仅存于本地备份** | 58 | 从未入库；原件在 `.workbuddy/tmp/docs-local-backup-20261230.tgz`（含 `community-funding-plan-v3.md`，见 §6） |

非 Markdown 资产（180 png、59 json、27 html、25 `.source`、22 js、4 svg、3 cjs、css / ico / pdf / txt 各 1）
全部从 `docs-local/` 删除；品牌资产与 mockups 另有一份不入库的本地副本，见 §6。每个保留文档的新路径沿用原相对布局
（`docs-local/plans/drogon-upgrade-roadmap/…` → `docs/internal/plans/drogon-upgrade-roadmap/…`），因此 GitHub issue 里的
引用只需把前缀 `docs-local/` 换成 `docs/internal/`。

## 2. 裁定标准

**保留**（满足任一）：
(a) 活文档——记录未完成的工作、仍然有效的裁定，或被跟踪文件 / 路线图 issue 指定为来源或权威；
(b) 设计定义源——其"为什么"在公开文档（ADR、`docs/`、CHANGELOG、规则）里没有；
(c) 证据链——另一份保留文档的编号或结论依赖它。

**删除**（满足任一）：
(1) 过程产物——勾选式任务清单、会话提示词、一次性运行 / 验证证据、草稿、工具状态；
(2) 已被取代——内容已沉淀到 ADR / 公开文档 / CHANGELOG / 规则，或与 git 历史中的 blob 一致；
(3) 不适合公开仓库——凭据 / 令牌、机器本地状态、未公开定价、个人策略；
(4) 已交付——其决定有别的归宿，正文只是执行细节。

保留与删除冲突时（例如"被删文档里有一条别处没有的不变量"），处理方式是**摘录进本记录 §7**，而不是把过时布局的原文整体搬入。

## 3. 保留清单（32 份）

| 新路径（`docs/internal/`） | 原路径（`docs-local/`） | 保留依据 |
|---|---|---|
| `status/project-status.md` | `status/project-status.md` | 唯一活状态页；重写到 v1.10.0（原停在 2026-12-23 的 v1.9.0 准备期） |
| `plans/iam-roadmap/iam-improvement-roadmap-2026-10.md` | `plans/IAM-Roadmap/…` | P4 定义、D1–D8 决策、遗留项处置的仅有记录；仓库外 `deliverables/` 副本已不存在 |
| `plans/iam-roadmap/iam-research-report-2026-10.md` | `plans/IAM-Roadmap/…` | M#/I# 编号的定义与证据，被 IAM 路线图、GitHub #420 "Known dispositions"、AI 路线图引用 |
| `plans/ai-productization-roadmap/ai-productization-roadmap-2026-12.md` | 同名 | Wave 1 / 2b 仍是未开工的现行计划；竞争窗口与指标仅此一份 |
| `plans/ai-productization-roadmap/ai-agent-oauth-onboarding.md` | 同名 | Phase 0 / 1 / 3 未开工且无 tracking issue——该范围的唯一记录 |
| `plans/ai-productization-roadmap/ai-frontend-assistant.md` | 同名 | AI-H1 裁定（2026-12-21）后降级为 Wave 4 的设计输入；AD-1…AD-8 / T1–T12 可复用 |
| `plans/drogon-upgrade-roadmap/drogon-upgrade-roadmap-2026-12.md` | 同名 | **被 52 个开放 issue 引用为 Source plan**；D1–D10 裁定与波次计划的现行权威 |
| `plans/drogon-upgrade-roadmap/fulla-architecture-refactoring-design-2026-12.md` | 同名 | #546–#556 引用；AR-2b…AR-6 未开工的配套设计 |
| `plans/drogon-upgrade-roadmap/stage0-patch-and-migration-inventory.md` | 同名 | #494 / #501–#503 等引用；§一 的补丁依赖推理在 v1.9.15+ 重基补丁时可复用（§二 已被机器可读清单取代） |
| `plans/frontend-gap-remediation-2026-11.md` | 同名 | Phase 3 的 T3.3 / T3.4 / T3.5 与 Q-1 / Q-5 / Q-6 未完成且无 tracking issue |
| `designs/ai/ai-productization-design-v2.md` | 同名 | **现行权威设计**；#443 / #434 / #436 / #437 以其为 "Authoritative Design" |
| `designs/ai/v1.5.0-ai-productization-design.md` | `designs/ai/archive/…` | §6.2 九工具表是未开工的 Wave 1 最完整的工具面参考；其余已被 v2 取代 |
| `designs/ai/amendments-2026-11.md` | `designs/ai/archive/…` | B1–B12 的 `file:line` 证据——v2 的硬约束只引编号不重复证据 |
| `designs/ai/evaluation-existing-designs-2026-11.md` | 同名 | 2026-11-12 三路评估的仲裁记录；被其否决 / 收编的旧方案均已删除，此为仅存记录 |
| `designs/tenancy/v1.4.0-open-platform-design.md` | 同名 | `V035` 迁移头注释按路径引用（迁移不可变）；三关系归属模型理由不在 `multi-tenancy.md` |
| `designs/tenancy/v1.4.0-profile-orgs-automation-design.md` | 同名 | `V033` / `V034` 迁移头注释与 `docs/guides/automation.md` "no personal API tokens" 一节引用 |
| `designs/tenancy/v1.5.0-real-tenant-design.md` | 同名 | 租户裁定 D1–D4 / V1–V10 与 active-org-only、SAML 否决理由的定义源，被 `V036` 迁移头注释引用；**删节迁入**（§3.2 第 6–7 条、§4 整节、§7 O3 与 §9 的定价锚点替换为"不入库"说明） |
| `designs/platform/backchannel-logout-design.md` | 同名 | `logout_token` claim 集与不加 nonce 的理由——公开文档只有一句结论 |
| `designs/platform/benchmark-facility-design.md` | 同名 | `docs/benchmark/competitor-benchmark-design.md` 指向本文详述方法论；方法学陷阱仅此一份 |
| `designs/platform/client-sdk-facility-design.md` | 同名 | 手写授权层、PyPI 命名冲突、Go 嵌套 tag 的"为什么"；`docs/sdk/*` 只讲用法 |
| `designs/platform/postgres-redis-cache-design.md` | 同名 | 缓存正确性边界（G1 / N3 / S5：刻意不保证什么）的决策记录 |
| `designs/platform/resource-scope-authorization-design.md` | 同名 | §10.1 的 scope 词汇表决策；ADR-0014 明确不改其映射 |
| `designs/platform/social-link-unlink-design.md` | 同名 | 最后凭证守卫与 CSRF 姿态的安全取舍记录 |
| `designs/frontend/machined-trust-design-2026-08.md` | 同名 | 视觉系统唯一的设计理由记录（仓库只有消费侧 `design-tokens.css`） |
| `audits/README.md` | `audits/README.md` | 审计台账，按保留集重写 |
| `audits/security-audit-2026-09.md` | 同名 | **发版审计 SOP 点名**（"历史审计遗留复核"）；仍有开放项 |
| `audits/code-risk-review-2026-11.md` | 同名 | **发版审计 SOP 点名**；P2 / P3 尾部是下次审计的核对清单 |
| `audits/frontend-gap-analysis-2026-11.md` | 同名 | **发版审计 SOP 点名**（"双前端能力闭环"）；UF / AF 编号权威 |
| `audits/release-audit-v1.8.1-2026-12-23.md` | 同名 | 9 维发版审计 SOP 的唯一已执行实例；遗留 libcurl 升级项 |
| `audits/five-scenario-benchmark-2026-12-04.md` | 同名 | v1.6.0 基线臂原始数据已不存在，本文是其对照数字的唯一留存 |
| `audits/upstream-drogon-session-issue.md` | 同名 | 仍未提交的上游 issue 草稿；H-3（#534）以本文为 Source |
| `audits/agent-integration-research-2026-11.md` | 同名 | 两份 AI 计划共同的事实底稿（F1–F12 / S1–S7） |
| `audits/ai-research-2026-09.md` | 同名 | MCP 规范演进与竞品窗口分析——AI 路线图定位的仅有出处 |

新增（非迁移）：`README.md`、`plans/drogon-upgrade-roadmap/README.md`、`plans/ai-productization-roadmap/README.md`、本记录。

## 4. 删除清单（129 份）

### 4.1 根与归档索引（2）

| 文件 | 依据 |
|---|---|
| `README.md`、`archive/README.md` | 被退役目录的导航壳；状态速查停在 v1.6.0；约定已并入 `docs/internal/README.md` |

### 4.2 `archive/2026-q2/`（59 份，全部可从 git 历史恢复）

原件在 2026-08-26 前跟踪于 `docs/history/**`，删除提交 `326db28e` / `ecfaee89` / `a8e80efe`。恢复：
`git ls-tree -r --name-only 326db28e^ -- docs/history | grep <basename>`，再 `git show 326db28e^:<路径>`。

| 文件 | 依据 |
|---|---|
| `00-original-archive-readme.md` | 导航壳（唯一从未入库的一份） |
| `kiro-specs/auth-flow-error-code-gaps/{design,requirements,tasks}.md` | 9 个错误码已在 `ErrorCatalog.cc`；G7 反枚举与"不折叠"原则已进 ADR-0003；tasks 0/39 勾选但工作已完成 |
| `kiro-specs/authforge-sdk-refactor/design.md` | ADR-0001 / ADR-0002 的来源，决策已提炼；两阶段装配与按类别自注册分析见 §7.5；§15.1 为机器本地验证记录 |
| `kiro-specs/authforge-sdk-refactor/tasks.md` | 52/53 勾选的执行日志；三处实现坑见 §7.5，其余已在 `.claude/rules/async-cpp-gotchas.md` |
| `kiro-specs/concurrency-lifetime-safety-audit/design.md` | ADR-0006 的来源；三条未进规则的不变量见 §7.1 |
| `kiro-specs/concurrency-lifetime-safety-audit/{bugfix,tasks}.md` | design 的子集（11 个缺陷同样内容、22/22 勾选） |
| `kiro-specs/error-code-message-standardization/{design,requirements,tasks,follow-up-findings}.md` | ADR-0003 的来源；14 条属性已是测试；F1–F9 全部修复 |
| `kiro-specs/mfa-cross-client-auth-fix/design.md` | ADR-0007 的来源；两项不变量见 §7.2；`V022` 已落地 |
| `kiro-specs/mfa-cross-client-auth-fix/{bugfix,tasks}.md` | design 的子集（tasks 0/12 勾选但修复已落地） |
| `kiro-specs/repo-structure-refactor/{design,requirements,tasks}.md` | 目标树（`OAuth2Plugin/` / `OAuth2Server/`）是被 `libs/` + `apps/server` 取代的中间布局，与现状矛盾；仍有效的 ORM 豁免已进 ADR-0009 与 `orm-models` 规则 |
| `prd/production_hardening_spec.md` | ADR-0004 的来源；三行未提炼决策见 §7.3 |
| `prd/production_hardening_p0_tasks.md`、`prd/production_hardening_p1_tasks.md`、`prd/production_hardening_p2_tasks.md`、`prd/non_functional_tasks.md`、`prd/production_hardening_batch1_2.md` | 规范的代码级草稿与已完成清单；NF-1…NF-15、batch 1/2 全部完成，决策进入 ADR-0008 与运维 / 安全文档 |
| `prd/mfa_auth_code_pkce_design.md` | §7 最小修复已交付，§3 托管页方案搁置（ADR-0008）；§6.2 会话字段绑定表见 §7.4 |
| `prd/admin_console_design.md`、`admin_console_phase5_design.md` | 已实现页面的规格；端点形状以 `openapi.yaml` 为准 |
| `prd/{PROGRESS,implementation_plan,fix_macos_ci_failure}.md` | 状态快照 / 未执行的早期重构计划 / 已修 bug 记录 |
| `design/email-first-auth-design.md` | ADR-0005 的来源；三项残余见 §7.6 |
| `design/email-first-auth-implementation-plan.md`、`pr6-review-fixes-plan.md` | 勾选计划，旧布局路径；PR #6 的修复已落地 |
| `design/{endpoint-test-coverage-analysis,endpoint-test-implementation-plan,test-coverage-execution-plan,test-coverage-gap-analysis}.md` | 2026-06 的覆盖率快照与测试编写计划，被 `testing-guide` 与 test-cases 文档取代 |
| `design/http-integration-test-coverage-plan.md` | ADR-0011 与 `testing-guide` §7 的来源；测量数字被棘轮基线取代 |
| `frontend/oauth2_frontend_design.md` | 被 `frontends/user` 实现与 Machined Trust 取代；其 localStorage 存 token 方案已被 ADR-0008 否决，原文会误导 |
| `frontend/oauth2_frontend_implementation-plan.md` | 阶段勾选表与过时文件清单 |
| `superpowers/specs/2026-04-13-hodor-rate-limiter-migration-design.md` | ADR-0010 完整复述决策；其余是针对已删布局的迁移 / 回滚步骤，配置数字已漂移 |
| `superpowers/specs/2026-04-14-multiplatform-ci-design.md` | 核心前提（三平台都跑 Docker PG）被 ADR-0011 的平台分层否决；现状见 `ci-cd-guide` |
| `superpowers/specs/2026-04-27-common-utilities-refactoring-design.md` | 其错误分类法被 ADR-0003 的 ErrorCatalog 取代；OpenAPI 走了治理门而非运行时 Swagger |
| `superpowers/specs/2026-05-02-client-secret-validation-design.md` | PUBLIC / CONFIDENTIAL 决策已在 ≥5 处公开文档与 `openapi.yaml`；PKCE 章节被更严格的现状取代 |
| `superpowers/specs/2026-05-06-oauth2-security-compliance-design-v5.1.md` | 控制项已进 `security-architecture` / `openapi.yaml`；`local:` subject 设计被 `public_sub` 取代 |
| `superpowers/specs/2026-05-11-p1-P1_TECHNICAL_DESIGN.md`、`superpowers/specs/2026-05-11-p1-phase2-controllers-design.md` | introspect / revoke / metadata 已上线，契约以 `openapi.yaml` 为准；架构章被 `libs/drogon` 分层取代；含不存在的 Hodor 配置键 |
| `superpowers/specs/2026-05-18-project-skills-modernization-design.md` | 目标布局已被两次替换；"优先 `manage.*`"已编码在 `dev-workflow` 规则 |
| `superpowers/plans/2026-04-13-hodor-rate-limiter-migration.md`、`superpowers/validation/2026-04-14-hodor-rate-limiter-migration-summary.md` | Hodor 迁移的执行计划与一次性验证报告；决策在 ADR-0010，含旧机器本地路径 |
| `superpowers/plans/2026-04-14-multiplatform-ci-plan.md`、`superpowers/validation/2026-04-14-multiplatform-ci-validation-report.md` | 针对已不存在的工作流文件的执行计划与验证会话；现状在 ADR-0011 与 `ci.yml` |
| `superpowers/plans/2026-04-27-common-utilities-implementation.md` | 11/96 勾选的执行计划；产出已在 `libs/common/` |
| `superpowers/plans/2026-05-02-client-secret-validation-implementation.md`、`superpowers/analysis/2026-05-02-client-secret-validation-impact-analysis.md` | 同级 spec 的逐字任务拆分与输入分析，发现已 100% 并入 spec |
| `superpowers/plans/2026-05-06-oauth2-security-compliance-implementation-v5.1.md` | 13/20 勾选的执行计划；尾部的 P2 建议已落地（过期事务清理、Subject 解析白名单、批量 INSERT 豁免） |
| `superpowers/plans/2026-05-18-project-skills-modernization.md` | 已完成的技能迁移脚本，无遗留决策 |
| `superpowers/plans/2026-05-25-openapi-coverage.md` | 15 步文档补全清单，被 OpenAPI 治理门取代 |

### 4.3 `archive/2026-q3/`（31 份；其中 9 份可从 git 历史恢复，路径 `a8e80efe^:docs/{productization-evolution,performance-optimization}/…`）

| 文件 | 依据 |
|---|---|
| `2026-09-launch-post-skeleton.md` | 已发布博客 `blog/2026-09-19-why-cpp-oauth2-server/` 的骨架 |
| `branding/rename-impact-fulla.md`、`branding/repo-professionalization-audit.md` | `docs/adr/` 同名文件的较旧副本（本地版未脱敏） |
| `delivered-plans/iam-hardening-tranche1.md` | 已交付（PR #141，v1.0.1）；consent 四道门的评审修订见 §7.7 |
| `delivered-plans/issues-batch2-design.md`、`issues-batch2-decisions.md` | 已交付（PR #157 / #176）；有界 nonce 列表与强制改密死锁分析见 §7.7；"不做 Codecov"的理由在 `coverage.yml` 注释 |
| `delivered-plans/{client-sdk-implementation-plan,frontend-backend-gap-analysis,frontend-gap-fix-implementation-plan,frontend-gap-fix-plan,iam-core-hardening-plan,p0-issues-fix-plan-143-142-103-70,social-link-unlink-implementation-plan,v150-stage-one-implementation-plan,oauth-oidc-compliance-audit-plan}.md` | 已交付任务的执行记录；结论在 CHANGELOG（v1.0.1–v1.4.0）、`clients/`、`multi-tenancy.md` 与合规审计报告 |
| `delivered-plans/_sources/iam-hardening-tranche1-implementation-plan.md`、`delivered-plans/_sources/iam-hardening-tranche1-plan.md` | 被评审推翻的修订前版本，已含在合并件中 |
| `security-audit-drafts/bug-list-v1-draft.md`、`security-audit-drafts/bug-list.md`、`security-audit-drafts/fix-plan.md`、`security-audit-drafts/working-notes.md` | 已合并进保留的 `audits/security-audit-2026-09.md`（终版 finding + 修复方案 + 复核头）；v1 初稿与工作笔记是过程稿 |
| `delivered-plans/` 之外的 q3：`documentation-standards.md` | 自我作废，被治理规范 v4 取代 |
| `frontend-index-2026-11.md` | 导航壳，两个目标文档均已保留 |
| `performance-plans/{noncode-performance-optimization,optimization-wave-2-plan}.md` | 已交付；用户侧结论已抽进 `docs/operate/deployment.md` 与 `data-persistence.md` |
| `performance-plans/performance-optimization-prompt.md` | AI 会话提示词 |
| `performance-reports-src/performance-optimization-report.md`、`performance-reports-src/performance-hotspot-instrumented-report.md` | 合并审计的两份原件（原件在 git 历史） |
| `productization-evolution/{README,next-phase-implementation-plan,productization-evolution-plan}.md` | 已被 v1.5.0 租户设计与 AI 设计取代；"已发生事实"进 CHANGELOG 与状态页；含定价锚点与商业策略，不宜公开 |

### 4.4 `archive/2026-q4/`（3 份，仅存于备份）

| 文件 | 依据 |
|---|---|
| `v150-stage-two-implementation-plan.md` | M0–M4 已随 v1.4.0 交付，语义已进 `multi-tenancy.md`；六条实现坑见 §7.8；含一行定价档示意 |
| `roadmap-status-v150-era.md` | 停更于 2026-09-27 的状态追踪，内容已移交状态页 |
| `five-scenario-benchmark-2026-10-27.md` | 结论在 CHANGELOG v1.6.0，原始 JSON 已入库；后继记录（2026-12-04）已保留 |

### 4.5 `archive/evidence/browser-e2e-2026-09/`（3 份 Markdown + 全部资产，仅存于备份）

| 文件 | 依据 |
|---|---|
| `2026-09-08-test-plan.md`、`2026-09-08-test-report.md`、`2026-09-09-fix-acceptance.md` | 已逐字合并进当时的 `browser-e2e-2026-09.md`；缺陷全部修复并逐条记入 CHANGELOG v1.1.1；探针脚本被 `frontends/*/tests/e2e` 与 `tests/e2e/*` 取代 |

同目录的 `data/*.json` 与 `session-dump.txt` 含真实的 TOTP secret、reset token 与设备码——**不得入库**。

### 4.6 `audits/`（7 份）

| 文件 | 依据 |
|---|---|
| `browser-e2e-2026-09.md` | 全部 P0 / P1 已修复；并指向含密钥的证据目录 |
| `iam-architecture-audit-2026-08.md` | 被保留的 2026-10 调研报告取代；"未实现"行多已交付（SCIM、合规基线、多租户） |
| `memory-retention-investigation-2026-08.md` | 结论已进 `deployment.md` 与 `session-management.md`；根因线在保留的上游 issue 草稿 |
| `oauth-oidc-compliance-audit-2026-08.md` | 与 `docs/adr/oauth-oidc-compliance-audit.md` 正文逐行相同（仓库版更权威） |
| `performance-campaign-2026-08.md` | 治理规范明定为内部证据链（三代互不可比的 QPS 口径）；可复用的结论见 §7.9 |
| `productization-research-2026-08.md` | 自我声明作废；正文是 MIT 时点的未公开定价与商业定位 |
| `README.md`（旧） | 按保留集重写 |

### 4.7 `content/`（5 份，全部不适合公开）

| 文件 | 依据 |
|---|---|
| `strategy/launch-playbook-hn-reddit.md` | 含个人账号信息与不宜公开的对外沟通记录（仅备份留存） |
| `blog/launch-faq.md` | 内部草稿：对外话术与竞品对比的未定稿口径；实质回答已在已发布博客 |
| `strategy/content-strategy-handbook.md`、`weekly-editorial-checklist.md` | 内容运营流程手册与 KPI 模板；无设计决策，后者是前者的空白模板 |
| `branding/rename-candidates.md` | 9 个备选域名的可用性清单；决定已执行，出处已改为 git 历史（`a8e80efe^:docs/branding/rename-candidates.md`） |

### 4.8 `designs/`（12 份）

| 文件 | 依据 |
|---|---|
| `README.md`、`ai/README.md` | 导航壳；波次表与替代说明已在 v2 |
| `ai/archive/{00-master-plan,01-wave1-mcp-server,02-wave2-mcp-compliant-as,review-2026-09-14}.md` | 2026-09 的三份旧方案与其评审，被 v1.5.0 设计收编、再被 v2 取代；01 的 §5 / §6.1 自知有误 |
| `ai/archive/plan-mcp-server-layer-superseded.md` | 被评估否决（"勿按此实施"） |
| `frontend/machined-trust-implementation-2026-08.md` | 已交付任务清单；§6 两条勘误已并入设计文档状态头 |
| `platform/async-refactor-assessment.md` | ADR-0012 的来源，原件在 git 历史（`326db28e^:docs/productization-evolution/done/…`）；"协程排除"结论正被 Drogon 路线图重新审视 |
| `platform/ddd-domain-model.md` | 自述"未经评审的提案"；唯一洞察（无统一事件契约与发件箱）记录于此 |
| `platform/introspect-covering-index-plan.md` | C 案已落地（`V026`）；B / D 案 backlog 见 §7.9 |
| `platform/openapi-spec-governance-plan.md` | 已执行；门禁自我说明，理由在保留的 SDK 设施设计 |

### 4.9 `maintainer/`（2 份）与 `plans/`（5 份）

| 文件 | 依据 |
|---|---|
| `maintainer/database-encoding-guide.md` | 单机 SQL_ASCII 排障；危险段已在 2026-11-29 删除；`PGCLIENTENCODING=UTF8` 在脚本里 |
| `maintainer/repo-building-tranche-2026-09.md` | 已执行；W1 产出全部入库，issue 裁定理由在已关 issue 里 |
| `plans/IAM-Roadmap/p0-fix-design-2026-10.md`、`p1-fix-design-2026-10.md` | 已交付阶段的设计（v1.5.0 / v1.6.0）；决策在路线图 §8 与 ADR-0014 |
| `plans/IAM-Roadmap/p0-p1-retro-audit-2026-11.md` | 14 项发现全部关闭；附录是一次性取证输出 |
| `plans/IAM-Roadmap/p0-p1-audit-fix-plan-2026-11.md` | Wave A / B 执行完毕；C-1 / C-2 搁置裁定已记入状态页并由 #340 跟踪 |
| `plans/community-funding-plan-v3.md` | 未入库（见 §6）：Q1–Q9 裁定与阶段触发器仍是现行依据，但个人收款渠道、地理推断与定价贯穿全文；已发生的事实（PR A / C 合并、PR B 未开、许可裁定）已记入状态页 |

## 5. 同步修改的受跟踪文件

| 文件 | 修改 |
|---|---|
| `docs/documentation-governance.md`（+ zh 镜像） | Layer 3 由 `docs-local/` 改为 `docs/internal/`：入库、不上站、无翻译义务、三条入层判据；版本注记 v4.1 |
| `docs/README.md` | 维护者文档位置说明 |
| `scripts/check-zh-mirror-consistency.mjs` | 跳过 `docs/internal/`（上一提交只排除了站点与 llms，未排除镜像门禁） |
| `website/docusaurus.config.js`、`.gitignore`、`.dockerignore` ×2 | 注释与过期条目 |
| `.claude/skills/release-audit/SKILL.md`、`.claude/commands/release-audit.md`、`.claude/skills/pr-workflow/SKILL.md` | 审计报告落盘路径与 SOP 输入改为 `docs/internal/` |
| `docs/guides/automation.md`（+ zh）、`docs/benchmark/competitor-benchmark-design.md`（+ zh）、`docs/sdk/sdk-runtime-contract.md`（+ zh）、`blog/README.md` | 指向 `docs-local/` 的引用改为新路径、git 历史或删除 |
| `docs/adr/rename-impact-fulla.md`（+ zh）、`docs/adr/oauth-oidc-compliance-audit.md`（+ zh） | "本地维护副本"与已删审查计划的指针改为 git 历史路径 |

**未改**：`apps/server/migrations/V033`–`V036` 头注释里的 `docs-local/productization-evolution/…`——迁移文件不可变
（CI migration-hygiene 门禁 + `SchemaManager` 校验和），注释中的旧路径对应现 `docs/internal/designs/tenancy/` 下的两份 v1.4.0 设计。

## 6. 四项处置（迁入时未获答复，按保守默认执行）

原则：涉及个人信息与未公开定价的内容不代为公开；唯一副本的资产不代为入库，也不让它们只存在于可能被清理的 tmp 目录。
每一项都可以在之后按你的意愿改判——原件都还在。

| 对象 | 情况 | 执行的处置 | 如何改判 |
|---|---|---|---|
| `plans/community-funding-plan-v3.md` | PR B（`FUNDING.yml`）未开、阶段触发器未激活，Q1–Q9 裁定仍有效；但含尚未公开的收款渠道、地理位置推断与捐赠定价 | **未入库**；原件只在备份归档 | 从备份取出，脱敏（删去 §1.1 / A.8 / A.10 的个人细节）后放入 `docs/internal/plans/`，并在 `README.md` 登记 |
| `designs/tenancy/v1.5.0-real-tenant-design.md` | 技术裁定的定义源；§3.2 第 6–7 条、§4、§7 O3、§9 含未公开定价锚点、license 策略、试用转化与开票安排 | **删节迁入**（见 §3） | 原样迁入：从备份取回原文覆盖；不入库：删除该文件并把 `ai-research-2026-09.md`、`v1.4.0-open-platform-design.md` 的两处链接改为文字 |
| `content/branding/brand-assets/`（17 个文件：logo SVG ×3、favicon PNG / ICO 全套、品牌设计 PDF / PNG） | **工作区唯一副本**（`fulla_favicon.svg` 与 `website/static/img/favicon.svg` 相同，未另存） | **已入库 `assets/brand/`**（2026-12-30 用户裁定；`.workbuddy/local-assets/brand-assets/` 保留为备份） | 回退：`git rm -r assets/brand`（备份仍在 `.workbuddy/local-assets/`） |
| `designs/frontend/mockups/`（74 个文件，不含 `.mimosa/`） | "Machined Trust" 的 HTML + CSS 设计源、渲染图与实施后截图；仓库无任何引用 | **未入库**；另存于 `.workbuddy/local-assets/mockups/`（gitignored，非 tmp） | 入库：把 HTML + CSS（约 0.2 MB）复制到 `docs/internal/designs/frontend/mockups/` |

## 7. 决策留存摘录（来自被删文档）

> 以下是从被删文档里摘出的、在 ADR / 公开文档 / 规则中没有归宿的**设计意图**。除注明外**未对 v1.10.0 现行代码逐条核实**，
> 作为设计意图与复核线索保留；核实后可并入 ADR-0006 / ADR-0007 或 `.claude/rules/async-cpp-gotchas.md`。

1. **ESFT 控制块陷阱**（`concurrency-lifetime-safety-audit/design.md`）：`enable_shared_from_this` 只在对象经 `std::make_shared<Derived>` 创建时武装；把已有 `unique_ptr<Base>` 移入 `shared_ptr<Base>` 会把控制块绑到基类，`shared_from_this()` 运行期抛 `bad_weak_ptr`；栈分配的 ESFT 对象同理直接终止。（语言级事实）
2. **MFA 待定绑定的不对称与顺序**（`mfa-cross-client-auth-fix/design.md`）：绑定**持久化写入必须 fail-closed**（失败返回 `DB_QUERY_ERROR`，绝不发出 `mfa_required`），**清除写入是尽力而为**——"不得修复为对称"；TOTP 校验先于 client / redirect_uri 绑定校验，错误的 TOTP 永不泄露客户端是否注册。v1.10.0（#587）重写了尝试次数上限与绑定失效逻辑，此两条需重新核实。
3. **生产加固的三行决策**（`production_hardening_spec.md` §五，ADR-0004 只提炼了前三行）：id_token 签名选 RS256（公钥可分发、支持轮换）；审计日志存 PostgreSQL 独立表 + 异步写入；缓存失效用"写后 evict + Redis Pub/Sub"。
4. **MFA 与授权码流程的会话字段绑定**（`mfa_auth_code_pkce_design.md` §6.2）：`/oauth2/mfa/verify` 只接受 6 位 TOTP 作为请求体参数，`client_id / redirect_uri / scope / state / code_challenge / nonce` 全部读 session、忽略请求体同名字段（否则开放重定向 / CSRF / PKCE 绕过）；半认证状态需短 TTL（建议 5 分钟）的独立超时。
5. **SDK 重构的两个框架事实**（`authforge-sdk-refactor/design.md`）：控制器构造函数注入不可行的原因是配置反射构造的插件在控制器注册之后才成形，故实际落地两阶段装配；自注册符号对 whole-archive 的需求按类别不同——过滤器经 `ADD_METHOD_TO` 字符串引用是真实引用，`Plugin<T>` 无 AutoCreation 参数且作为静态库分发时仍需 whole-archive，视图是运行时模板查找而非链接符号。实现坑：`int64_t` 绑定到 Postgres `int4` 的宽度不匹配在 MFA 分支表现为 `DB_QUERY_ERROR`；MSVC 嵌套 lambda 捕获链需全限定。
6. **邮箱优先认证的三项残余**（`email-first-auth-design.md`）：`@` 分流依赖 username 字符集不含 `@`，放开字符集时必须重新设计识别策略；`RequestValidationFilter` **刻意不挂载**到登录 / 注册路由，登录链路以 `RuleSet` 为准且密码校验故意只用长度（"最宽容验证"，避免升级密码策略时锁死存量用户）；"先查用户再校验密码"的时序侧信道记录为已知风险，由账号锁定兜底。
7. **Consent 四道门与强制改密**（`iam-hardening-tranche1.md`、`issues-batch2-design.md`）：门 2 比较的是 session 内的内部 `userId` 而非 public sub；deny 分支只调 `validateRedirectUri`、禁止 `validateClient(clientId, "")`（否则机密客户端的 deny 全部误判 400，违反 RFC 6749 §4.1.2.1）；CSRF 用服务端随机 nonce 而非客户端 `state`（Safari 无 Lax 默认，攻击者可自带 state 过 `/oauth2/authorize` 种槽）。强制改密：若一刀切"flag 期间不签 code"用户无途径改密（死锁），故新增 session 认证的改密端点，且改密判定**先于** MFA 与 code 签发（改密只需第一因子）；bootstrap 的随机密码与环境变量密码都置 `must_change_password`。
8. **v1.4.0 阶段二的实现坑**（`v150-stage-two-implementation-plan.md`）：PG 驱动对 UPDATE 的 `Result::size()` 恒为 0，须用 `affectedRows()`；junction 共享的 `node_modules` 会损坏 webpack 缓存；堆叠 PR 在 push 删除分支后只能经 REST 重定向基分支；`drogon_ctl` 的 `model.json` 需显式表白名单，新表会被静默跳过。
9. **Backlog 与方法论线索**：introspect 覆盖索引的 B / D 案仍在 backlog，依赖对"死代码 `incrementIntrospectCount`"的复核（`introspect-covering-index-plan.md`）；DDD 草案指出的"无统一事件契约与发件箱"缺口至今成立（`ddd-domain-model.md`）；性能战役的两条被证伪的假设——TTL 雷群效应与 S5 的 RT 计数（测量伪影）——以及"仪表化往返代价 PG ≈670 µs / Redis ≈450 µs"是内部口径，对外数字只认 `COMPARISON.md`（`performance-campaign-2026-08.md`）；3 秒 introspect TTL 曾造成 512 客户端未命中风暴（−40%），判定必须同窗口对照（`five-scenario-benchmark-2026-10-27.md`）。

## 8. 残留与后续

- **GitHub issue 引用**：✅ 已处理（2026-12-30）。52 个开放 issue 正文里的 66 处 `docs-local/…` 已全部替换为 `docs/internal/…`（`docs-local/` → `docs/internal/` 直接前缀替换，6 种被引路径在 `docs/internal/` 下全部存在；复核抓取 0 残留）。注意：在本次改动推送前，issue 里的这些路径在 GitHub 上暂时 404。
- **本地技能镜像**：✅ 已处理（2026-12-30）。`.agents/skills/{pr-workflow,release-audit,source-command-release-audit}` 与 `.zcode/skills/pr-workflow` 共 4 个文件 14 处已按权威源同口径替换（镜像有本地增量，故逐处替换而非整文件覆盖）。
- **迁移头注释**：`V033`–`V036` 的旧路径见 §5（有意保留，迁移文件不可变）。
- **跟踪 issue 滞后**：✅ 已同步（2026-12-30）。Drogon/AR 系列裁定：#501、#503、#504–#508、#510、#511、#547 共 10 个已随 v1.10.0 交付，勾选验收项并附证据评论后关闭；**#502 保持开放**（峰值 RSS 工件未落盘）、**#509 保持开放**（1.9.14 上 churn 矩阵复测与 #303/#300 结论回填未做）；Stage 0/1 汇总 tracker **#495 / #496 相应保持开放**（各留对应子项未勾）。
- **`docs/internal/` 推送前不入站也可解析**：`docs/internal/**` 在 Docusaurus 构建与 llms 生成中均已排除（`onBrokenLinks: 'throw'` 验证过），issue 正文引用路径不影响站点构建。

## 9. 备份与恢复

| 来源 | 方法 |
|---|---|
| 本地完整备份 | `.workbuddy/tmp/docs-local-backup-20261230.tgz`（gitignored，12.6 MB，485 个文件 + 88 个目录，迁移前打包并校验一致）：`tar -xzf <归档> docs-local/<路径>` |
| 不入库资产的本地副本 | `.workbuddy/local-assets/mockups/`（gitignored，非 tmp）；品牌资产已于 2026-12-30 入库 `assets/brand/`，`.workbuddy/local-assets/brand-assets/` 降级为其备份 |
| git 历史（71 份） | `git ls-tree -r --name-only 326db28e^ \| grep <basename>` → `git show 326db28e^:<路径>`；q3 的 9 份在 `a8e80efe^:docs/{productization-evolution,performance-optimization,branding}/…` |

备份确认不再需要后可随时删除；含密钥的 `archive/evidence/browser-e2e-2026-09/data/` 只存在于该备份中。
上一轮整理（2026-11-29）留在 `.workbuddy/tmp/` 的备份已被清理，因此唯一副本的资产这次另存到了非 tmp 目录。
