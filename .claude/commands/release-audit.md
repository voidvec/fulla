---
name: release-audit
description: 发版前/里程碑收官 9 维全面审计标准 SOP——一键跑全量本地自动化门禁 + 9 维并行代码深度审查 + CI 动态证据核验，产出分级报告落盘 docs/internal/audits/ 并输出放行与修复裁定清单
---

# /release-audit — 发版前 9 维全面审计 SOP

完整方法论、9 维逐项清单、严重度分级（P0–P3）、Go/No-Go 门槛与报告模板见 `.claude/skills/release-audit/SKILL.md`（执行前必读）。

## 快捷参数约定

- `/release-audit <vX.Y.Z>`：面向指定目标版本执行完整分层审计（默认模式：本地自动化全门禁 + 9 维并行深审 + CI 动态证据核验）。
- `/release-audit <vX.Y.Z> --gates-only`：仅跑 Phase 1 自动化聚合门禁与 CI 证据快照，快速复检修复后的门禁状态。

## 标准执行步骤

1. **定界（Phase 0）**：确认目标版本号、基准 tag（`git describe --tags --abbrev=0 --match "v[0-9]*"`）、当前分支与 `[Unreleased]` 变更范围。
2. **自动化全门禁 + CI 证据（Phase 1）**：
   ```bash
   python tools/release-audit/run_audit_checks.py --target-version <vX.Y.Z> --include-ci --format markdown
   ```
   必要时补充本地前端单测/构建或静态检查复现失败项。
3. **9 维并行深度审查（Phase 2）**：按 `release-audit` skill 将 D1–D9 拆分为 4 路只读子代理并行审查（每条发现必须给 `file:line` 证据）：
   - Track A：D1 业务及功能范围完整性 + D9 契约、生态与文档一致性
   - Track B：D2 架构设计及实现范围完整性 + D3 数据架构分析
   - Track C：D5 安全扫描 + D6 可观测性与审计
   - Track D：D4 质量与工程分析 + D7 性能与容量基线 + D8 部署、运维与升级路径
4. **复核与分级（Phase 3）**：主代理逐条复核所有 P0/P1 原始代码行以剔除误报，输出 Go / Conditional Go / No-Go 判定及版本号级别评估（PATCH vs MINOR）。
5. **落盘与裁定（Phase 4–5）**：
   - 将完整报告写入 `docs/internal/audits/release-audit-<vX.Y.Z>-<YYYY-MM-DD>.md` 并更新 `docs/internal/audits/README.md`；
   - 向用户呈现 9 维评分卡、关键发现表、建议本版修复项 vs 建议转 tracking issue 项、以及发版前待补跑的动态项；
   - **暂停等待用户裁定**；裁定后再执行修复，修复闭环后交接 `.claude/skills/release-engineering/SKILL.md` 发版。

## 纪律边界

- 审计阶段只读，不擅自修改业务代码或基线文件；
- 不替用户执行 `git push` 或打/推 release tag；
- 延后处理的 P2 发现统一用英文套用 `.github/ISSUE_TEMPLATE/tracking.md` 建单。
