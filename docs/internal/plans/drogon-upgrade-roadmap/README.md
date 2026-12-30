# plans / Drogon 升级 + C++20 协程 + 架构重构

> 状态以 GitHub 为准：[#494 Drogon 1.9.14 + C++20 协程（Stage 0–4）](https://github.com/voidvec/fulla/issues/494)、
> [#546 架构重构 AR-1…AR-6](https://github.com/voidvec/fulla/issues/546)、工作包 #501–#536 与 #547–#556。
> 这些 issue 的正文以本目录三份文档为 "Source plan"（共 52 个开放 issue 引用）。

| 文档 | 角色 | 现状（2026-12-30） |
|---|---|---|
| [drogon-upgrade-roadmap-2026-12.md](drogon-upgrade-roadmap-2026-12.md) | 路线图：实测、D1–D10 裁定、波次计划、横切 H 系列 | Stage 0 / 1 已随 v1.10.0 交付；Stage 2 / 3 在分支上进行中 |
| [fulla-architecture-refactoring-design-2026-12.md](fulla-architecture-refactoring-design-2026-12.md) | 配套架构重构详细设计（AR-1…AR-6） | AR-1 已交付；AR-2a 在 PR #611；AR-2b…AR-6 未开工 |
| [stage0-patch-and-migration-inventory.md](stage0-patch-and-migration-inventory.md) | Stage 0 工作记录：补丁依赖核验、热点清单草案 | 两节结论均已落地；保留供 v1.9.15+ 重基补丁时复用 |

状态回填只写各文档文末的执行记录与 [project-status.md](../../status/project-status.md)。
