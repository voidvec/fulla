# docs/internal · 维护者与 agent 文档

> **这是什么**：fulla 文档三层的 **Layer 3**——只给维护者与 agent 看的文档：唯一的状态页、进行中的路线图与计划、
> 现行的设计定义、审计快照。判据与边界见 [`docs/documentation-governance.md`](../documentation-governance.md) §4A。
> **入库、不上站**：本树被 Docusaurus、`llms.txt` 生成器和 zh-CN 镜像门禁一并排除——**不承担翻译义务**，
> 中文正文、英文路径。**入库即可公开**：这里的每个文件都会出现在公开仓库里，不得含凭据、机器本地状态、
> 未公开定价或个人策略；不适合公开的内容不要放在这里。
> **沿革**：2026-12-30 取代原先被 gitignore 的 `docs-local/`。迁移时逐文件的保留依据、被删文档的决策摘录与
> 恢复方法见 [docs-local-retirement-2026-12.md](docs-local-retirement-2026-12.md)。

---

## 1. 目录地图

```
docs/internal/
├── README.md                        ← 本文件（索引 + 约定）
├── docs-local-retirement-2026-12.md ← 2026-12-30 迁移记录：逐文件保留依据、决策摘录、恢复方法
├── status/
│   └── project-status.md            ← 唯一活状态页（先读这里）
├── plans/                           ← 路线图与计划：做什么、什么顺序（状态以 GitHub issue 为准）
│   ├── iam-roadmap/                 ← IAM 能力建设 P0–P4（P0–P3 已交付；P4 战略储备）
│   ├── ai-productization-roadmap/   ← AI 产品化 Wave 1–4
│   ├── drogon-upgrade-roadmap/      ← Drogon 1.9.14 + C++20 协程 + 架构重构 AR-1…AR-6
│   └── frontend-gap-remediation-2026-11.md
├── designs/                         ← 设计：为什么这样做（定义源，不含状态）
│   ├── ai/                          ← AI 产品化设计（v2 为权威）
│   ├── tenancy/                     ← 租户 / 组织 / 开放平台
│   ├── platform/                    ← 协议与平台（缓存 / 授权 / 登出 / 社交 / SDK / 基准）
│   └── frontend/                    ← 前端视觉系统 "Machined Trust"
└── audits/                          ← 审计、调研、度量记录（快照 + 复核头；见其 README 台账）
```

## 2. 当前状态速查（2026-12-30）

| 事项 | 事实 | 权威位置 |
|---|---|---|
| 最新版本 | v1.10.0（2026-12-29） | [CHANGELOG](../../CHANGELOG.md) |
| 路线图 | IAM P0–P3 交付完毕；AI Wave 1 / 2b 未开工；Drogon Stage 2 / 3 进行中 | GitHub epic [#420](https://github.com/voidvec/fulla/issues/420) / [#443](https://github.com/voidvec/fulla/issues/443) / [#494](https://github.com/voidvec/fulla/issues/494) / [#546](https://github.com/voidvec/fulla/issues/546) |
| 详见 | [status/project-status.md](status/project-status.md) | |

## 3. 时效性标尺（判断一份文档该放哪）

1. **会随每次工作更新** → `status/`（活文档，只有一份）。
2. **描述"要做什么"** → `plans/`；工作项状态回填 GitHub issue 与 `status/`，计划文档只管范围与顺序。
3. **描述"为什么这样做"、长期被查阅** → `designs/`（含未来将实施的设计）。
4. **一次性的调查、度量、审计结论** → `audits/`（正文冻结，只加"复核"头）。
5. **勾选式任务清单、会话提示词、运行证据、工具状态** → **不保留**：结果沉淀在 CHANGELOG、git 历史与 GitHub issue。

## 4. 命名与写作约定

- **文件名**：`<主题>[-<YYYY-MM>].md`。带日期 = 该时点的快照（不就地更新正文，只补复核头）；不带日期 = 活文档或长期设计。
- **状态头**：每份文档开头说明 ①它是什么 ②日期 / 版本锚 ③现在的状态（有效 / 已交付 / 已冻结 / 待裁定）与最近一次复核日期。
- **状态不散记**：任务状态只回填 `status/project-status.md` 与 GitHub；设计文档管定义不管状态。
- **失效编号**：设计里引用的迁移号 / 行号在实施前必须重核（迁移号多次漂移：V033 → V037 → V039 → V047 → V058）。
- **路径稳定**：GitHub issue 以 `docs/internal/…` 路径引用设计文档；移动或改名时同步更新引用。

## 5. 与仓库文档的分工

| 层 | 位置 | 入库 | 上站 | 面向 |
|---|---|---|---|---|
| L1 对外文档 | `docs/`（英文正本）+ `website/i18n/zh-CN/` | ✅ | ✅ | 陌生人：部署 / 集成 / 排障 / 贡献 |
| L2 仓库内资产 | `README*.md`、`docs/adr/`、`benchmarks/`、`apps/server/openapi.yaml`、`.claude/rules/`、各模块 `AGENTS.md` | ✅ | ❌ | 维护者契约与被引用资料 |
| L3 本目录 | `docs/internal/` | ✅ | ❌ | 维护者与 agent |

新增文档的边界测试：**陌生人需要吗？** 需要 → `docs/` 对应分区（并同步中文镜像）；
只有维护者 / agent 需要 → 本目录，且必须可公开；是结果数据而非文档 → `benchmarks/` 一类数据目录。
