---
adr: 0015
title: SPDX 许可证头——第一方标识的机器可读化，先设计后批量落地
date: 2026-12-08
status: Proposed
---

## 背景

Fulla 按政策双许可：开源发行走 AGPL-3.0，闭源使用另谈商业许可（见 `CLA.md` 前言）。但这个主张目前只存在于文字里——`LICENSE`、`THIRD-PARTY-NOTICES.md`、README——**没有任何**入库源文件带 `SPDX-License-Identifier`。自动化消费方（FOSSA、ScanCode、clearlydefined、GitHub 的许可证识别、未来收购方的合规审计）按文件分类，现在读不到任何机器可读信息。

2026-12-08 盘点，入库文件约：

| 领域 | 文件数 | 说明 |
|---|---|---|
| C/C++（`*.cc/*.h/*.hh/*.hpp`） | 782 | 其中 **70 个是生成 ORM 模型**（`libs/storage-postgres/src/models/`）——按项目规则禁止手改（AGENTS.md 的 orm-models 规则） |
| 前端（`*.vue/*.ts/*.tsx/*.js`） | 233 | 两个应用 + website 配置 |
| 脚本/工具（`*.sh/*.py/*.mjs/*.ps1`） | ~540 | `scripts/`、`tools/`、`benchmarks/` 驱动 |
| 客户端 SDK 第一方源码 | ~5 | `clients/*/src` 非生成部分 |
| 客户端 SDK 生成树 | ~430 | OpenAPI 生成器产物，重生成 + 漂移门把守 |

两条硬约束框定设计：生成树不许手改（ORM 模型是项目规则；SDK 客户端是因为 `clients-sdk.yml` 对生成树任何漂移都会红）；Windows CI 腿带 `-DFULLA_WERROR=ON` 编译，非 ASCII 注释会触发代码页诊断（本机 C4819）——头行必须纯 ASCII。

## 决策

本 ADR 只定**设计**；批量落地明确是后续工作（见 Rollout）。实施时必须按本节规格执行。

1. **标识符取值**：第一方 AGPL 源码用 `SPDX-License-Identifier: AGPL-3.0-or-later`。依据：随仓库发布的 LICENSE 是 AGPL-3.0 正文，其 §14 允许接收方选择后续版本；CLA 也是按"AGPL v3 或后续版本"等授权给维护者的。**落地前留给维护者的开放决策**：`AGPL-3.0-or-later`（推荐——下游兼容性最大，符合 §14 默认）vs `AGPL-3.0-only`（限制接收方，未来迁许可的管控更紧）。本 ADR 不替维护者拍板；落地 PR 必须先定。
2. **例外**：薄客户端目录 `clients/python/**`、`clients/go/**`、`clients/ts/**` 自 [ADR-0016](ADR-0016-thin-client-sdk-licensing.md) 起为 MIT，其第一方源码带 `MIT` 标识。（2026-12-14 修订：本条原先只豁免 `clients/python`，并把 `clients/ts` 列为 AGPL。）
3. **头格式**——最小化且 REUSE 可解析：
   - 必需行：`SPDX-License-Identifier: <id>`，作为文件第一行注释；有 shebang 的（`*.sh`、`*.py`）放在 shebang 之后。
   - 可选第二行：`SPDX-FileCopyrightText: <year> Fulla contributors`——只做项目级署名，绝不逐贡献者罗列（避免每个 PR 都要改）。
   - 各类型注释语法：`//`（C/C++、TS、JS、mjs）、`#`（shell、Python、PowerShell）。`.vue` 文件：放第一个 `<script>` 块内（无 script 的 SFC 才用 `<template>` 顶部的 `<!-- ... -->`）。
4. **覆盖矩阵**：
   - **打头**：`**/models/**` 之外的全部 C/C++；全部前端源码；脚本/工具（`scripts/`、`tools/`、`benchmarks/`、`tests/` 驱动下的 `*.sh/*.py/*.mjs/*.ps1`）；客户端第一方源码（标识随所在目录，见第 2 条）。
   - **跳过（豁免）**：生成的 ORM 模型（`**/models/**`）直到生成器模板能带头——它们本就是 AGPL schema 的衍生物；生成的 SDK 树（`clients/*/src/**/generated/`）直到采用生成器的 license-header 选项；Markdown/文档/website；YAML/JSON/TOML/配置文件；`.github/workflows/`；CMake 文件（暂缓——价值低、churn 大）。
   - 豁免在 CI 脚本里是**显式白名单条目**：新的生成树会直接把检查打红，直到被归类（fail-closed，不静默放过）。
5. **CI 执行**：`scripts/check-spdx-headers.sh`，接进 `ci.yml` 的 `static-checks`（纯源码 job，零编译开销）：遍历 `git ls-files`，按覆盖矩阵过滤，按文件类型校验头行位置（感知 shebang），失败时输出缺失文件清单。ASCII-only 与 LF 天然满足（脚本读的是入库字节）。
6. **Rollout**（后续，按序）：(a) 维护者拍板 or-later 还是 only；(b) 幂等的批量加头脚本（保 shebang、保行尾），拆四个 PR 落地——server/libs/tests、frontends、scripts/tools/benchmarks、clients；(c) 先合生成树豁免清单，让批量脚本跳过它们；(d) CI 检查最后上，先 advisory 再翻成 gate。每个批量提交可选配一条 `.git-blame-ignore-revs`，保住 `git blame` 可用性。
7. **与 THIRD-PARTY-NOTICES.md 的关系**：SPDX 标识只断言第一方许可。第三方材料永远不许打 AGPL 标识；它属于 notices 文件并注明自身许可。

## 非目标

- 不改许可：AGPL 仍是项目许可；这里任何内容都不触碰商业授权报价或 CLA。
- 现在不引入 REUSE.toml / FSFE REUSE 工具链——选定的头格式保持 REUSE 可解析，以后引入工具链是纯增量。
- 不做逐贡献者版权行，v1 不给 CMake/构建文件打头，生成树不打头（豁免，随生成器再议）。

## 后果

- 许可扫描器能正确分类每个第一方文件；双许可主张从"README 层面"变成"逐文件可验证"。
- CI 多一个纯源码检查（秒级）；批量落地一次性 churn 约 1000 个文件，每领域一个提交。
- 生成树保持干净（不手改、不触发漂移门）；它们的头要么走生成器模板，要么永久豁免并记录理由。
