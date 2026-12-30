# audits · 审计、调研与度量记录

**约定**

1. 本目录的文档是**快照**：正文冻结不改写，只在文件头或"复核"节补记现状（`<主题>-<YYYY-MM>.md`；发版审计用 `release-audit-<目标版本>-<YYYY-MM-DD>.md`，由 `.claude/skills/release-audit/SKILL.md` 落盘）。
2. "现状"只回填本表与 [status/project-status.md](../status/project-status.md)；被审计对象的行为以代码与 CHANGELOG 为准。
3. 发版审计的"历史审计遗留复核"一步点名 `security-audit-2026-09.md` 与 `code-risk-review-2026-11.md`，"双前端能力闭环"一步点名 `frontend-gap-analysis-2026-11.md`——删改这三份前先改 SOP。
4. 入库即可公开：报告里不得含凭据、令牌或机器本地路径。

**台账（2026-12-30）**

| 文档 | 审计时点 | 性质 | 现状 |
|---|---|---|---|
| [security-audit-2026-09.md](security-audit-2026-09.md) | 2026-09-11（复核 2026-11-29 / 12-30） | 后端安全与正确性审计，46 条 finding + 修复方案 | P0 批与 P1 多数闭环；P1-5 TOTP 加密 ✅ v1.8.0，P3-6 consent 事务化 ✅ v1.7.0；**仍开放** P1-6、P1-13、P2-4 / P2-6②③ / P2-12 |
| [code-risk-review-2026-11.md](code-risk-review-2026-11.md) | 2026-11-29（复核 2026-12-03） | 近两周变更的代码风险审查 | P0（R1 / N1）与 P1（N2–N5）✅ v1.7.0；P2 / P3 尾部待下次发版审计逐条重核 |
| [release-audit-v1.8.1-2026-12-23.md](release-audit-v1.8.1-2026-12-23.md) | 2026-12-23 | 9 维发版审计（v1.8.0 → v1.9.0 窗口；SOP 的参考实例） | 已闭环（v1.9.0 已发，#560–#564 已关）；遗留 `libcurl/8.6.0` 未升级 |
| [frontend-gap-analysis-2026-11.md](frontend-gap-analysis-2026-11.md) | 2026-11-16 | 双前端能力差距台账（UF / AF / BE / XC / Q 编号权威） | **活台账**：UF-06 / AF-04 ✅ v1.9.0；仍开放 UF-09、AF-06 尾项、XC-01、UF-10、Q-1、Q-5 |
| [five-scenario-benchmark-2026-12-04.md](five-scenario-benchmark-2026-12-04.md) | 2026-12-04 | 发版性能门禁记录（v1.6.0 vs v1.7.0-rc） | 已闭环；基线臂原始数据已不存在，本文是其唯一留存 |
| [upstream-drogon-session-issue.md](upstream-drogon-session-issue.md) | 2026-08-22 | 上游 issue 草稿（无 cookie 请求也建 Session 的吞吐税） | **仍未提交**；由 H-3（[#534](https://github.com/voidvec/fulla/issues/534)）跟踪 |
| [agent-integration-research-2026-11.md](agent-integration-research-2026-11.md) | 2026-11-08 | 事实底稿（F1–F12 / S1–S7） | 冻结；供 [plans/ai-productization-roadmap/](../plans/ai-productization-roadmap/README.md) 两份计划引用，行号需重核 |
| [ai-research-2026-09.md](ai-research-2026-09.md) | 2026-09-12（勘误 09-18） | MCP / agent identity / infra 产品 AI 化调研 | 冻结；AI 路线图 Wave 1 / 2b 定位的仅有出处，竞品状态已漂移 |

2026-12-30 退役的审计（browser E2E 2026-09、IAM 架构审计 2026-08、内存留存调查 2026-08、性能战役 2026-08、
OAuth/OIDC 合规审计本地副本、产品化调研 2026-08）的处置依据见
[docs-local-retirement-2026-12.md](../docs-local-retirement-2026-12.md)。
