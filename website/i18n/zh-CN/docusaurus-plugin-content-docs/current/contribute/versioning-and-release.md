# Versioning & Release Policy

Fulla 的版本号方案、bump 判定规则、发布节奏、预发布与补丁通道，以及
版本发布的标准操作流程（SOP）。

本文档是版本治理（governance）的单一出处。**版本工程的"怎么做"（CI 流水
线、签名、SBOM）由 [`.github/workflows/release.yml`](https://github.com/voidvec/fulla/blob/master/.github/workflows/release.yml)
实现；本文回答的是"何时发版、bump 什么、为什么"。** 二者冲突时，以本文为
准并修流水线。

> 相关文档：
> - [SDK Runtime Contract](../sdk/sdk-runtime-contract.md) §2 声明了 ABI / 源码级
>   SemVer 承诺与弃用流程，本文是其版本治理侧的展开。
> - [CI/CD Guide](ci-cd-guide.md) 描述 release 流水线在整体 CI 中的位置。

---

## 1. 版本号方案

### 1.1 SemVer 2.0.0

Fulla 遵循 [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html)：

```
MAJOR.MINOR.PATCH[-prerelease]
   1  .  0 .  0  -rc.1
```

| 段 | bump 依据（简述，详见 §2 决策表） | 兼容性承诺 |
|---|---|---|
| **MAJOR** | 破坏性变更（breaking change） | 无 —— 用户需改代码 |
| **MINOR** | 新增功能、向后兼容 | 源码兼容 |
| **PATCH** | 向后兼容的缺陷修复 | 源码兼容 |
| **prerelease** | `-alpha.N` / `-beta.N` / `-rc.N` | 无承诺 |

> v1.x 的"源码兼容"边界由 [SDK Runtime Contract](../sdk/sdk-runtime-contract.md) §2
> 明确：仅覆盖 `libs/*/include/fulla/**` 公共头的**源码级 API**，不承诺
> 二进制 ABI。

### 1.2 版本号单一来源（SSoT）

| 组件 | 版本来源 | 同步校验 |
|---|---|---|
| C++ 库 + server | [`cmake/Version.cmake`](https://github.com/voidvec/fulla/blob/master/cmake/Version.cmake) 的 `MAJOR/MINOR/PATCH` | ✅ `tools/api-diff/api_diff.py` 交叉校验 `Version.cmake` / `CMakeLists.txt project(VERSION)` / `conanfile.py version` |
| 前端 SPA | `frontends/admin/package.json` + `frontends/user/package.json` | 六点同步清单（见下） |
| OpenAPI 规格 | `apps/server/openapi.yaml` 的 `info.version` | ✅ OpenAPI 治理门校验 == `Version.cmake` |
| Python 客户端 | `clients/python/pyproject.toml` 的 `version` | ✅ `regen_clients` 漂移门校验 == `Version.cmake` |
| TypeScript 客户端 | `clients/ts/package.json` 的 `version` | v1.6.0 起并入 pyproject == cmake 版本联动 |
| Docker 镜像 | 由 `release.yml` 从 `Version.cmake` 读取 | GHCR tag = `<version>` |
| 中文文档镜像 | `website/i18n/zh-CN/**` 中内嵌具体版本号的页面（如 `sdk-integration-guide` 携带 tarball 名 / `CMAKE_PREFIX_PATH` / GHCR tag 示例） | 同 PR 双写义务；**明确列入版本载体清单**——v1.5.0 与 v1.6.0 两次升版都漏了这些页面 |
| DB schema | `apps/server/migrations/V0NN_*.sql` 编号 | **不耦合产品版本**（见 §6） |

**任何版本发布的第一步都是改 `cmake/Version.cmake`**；版本号漂移会被
`api-diff` 在 `release.yml` 的 `version-check` job 拦截。

> 权威的**六点版本同步清单**（tag 门会挂的最小集）与约 15 处额外版本载体，
> 见维护者 **release-engineering skill**：
> [`.claude/skills/release-engineering/SKILL.md`](https://github.com/voidvec/fulla/blob/master/.claude/skills/release-engineering/SKILL.md)
> ——本表只是摘要；发版时以该 skill 为走查清单。

---

## 2. 版本号 bump 决策表

一个改动到底触发 MAJOR / MINOR / PATCH bump？按下表判定。**当多行命中时，
取最高级别（MAJOR > MINOR > PATCH）。**

| 改动类型 | → MAJOR | → MINOR | → PATCH |
|---|:---:|:---:|:---:|
| SDK 公共头**删除 / 重命名 / 签名变更 / 默认实参变更**（api-diff 判为 BREAKING） | ✅ | | |
| 公共 API **行为语义变更**（返回值含义、错误码、副作用、协议字段语义） | ✅ | | |
| 最低 C++ 标准 / 编译器版本提升 | ✅ | | |
| Drogon / Postgres / Redis **大版本**依赖升级 | ✅ | | |
| 配置项**删除**或**改默认值且旧行为无法兼容** | ✅ | | |
| DB schema 的**破坏性 migration**（删列 / 改类型无回填 / 重命名） | ✅ | | |
| 新增 SDK API / 新 OAuth2 端点 / 新 OIDC claim | | ✅ | |
| 已有 API 的**新增可选参数 / 字段**（带默认值） | | ✅ | |
| 新增可选配置项（旧配置仍可工作） | | ✅ | |
| 新增可选依赖 | | ✅ | |
| 性能优化（不改公共 API） | | ✅ | |
| `feat:` conventional commit（无 `!`） | | ✅ | |
| `fix:` conventional commit —— API 行为回归到"正确" | | | ✅ |
| 安全漏洞修复（CVE 类，不改 API） | | | ✅ |
| 文档 / 测试 / CI 修复（若决定发版） | | | ✅ |
| 纯 `docs: / test: / chore: / build: / ci:` 提交 | | | 不发版 |

### Conventional Commits → bump 自动映射

提交前缀与 bump 的默认映射（`!` 后缀或 `BREAKING CHANGE:` footer 强制升
MAJOR）：

```
feat:     → MINOR      feat!:    → MAJOR
fix:      → PATCH      fix!:     → MAJOR
perf:     → PATCH      perf!:    → MAJOR
refactor: → 不发版（除非 !）
docs/test/chore/build/ci: → 不发版
```

scope 不改变默认映射，但 maintainer 可按 scope 上调（见 §3）。`cliff.toml`
的 commit parser 已与上表对齐。

---

## 3. 安全 hardening 的"灰色地带"——显式取舍声明

OAuth/OIDC 合规审计产生的一类改动特殊：它们**收紧了原本宽松的行为**（例：
强制 redirect_uri https、强制 PKCE、CONFIDENTIAL 客户端 refresh grant 强制
client_secret）。这类改动：

- **严格 SemVer 视角**：是 breaking（依赖旧宽松行为的下游会断）。
- **行业惯例**：多在 MINOR bump 内推进，Release Notes 显著标注。

**Fulla 的取舍：**

> 安全 hardening 在 **MINOR** 内推进，**不强制 MAJOR**。理由：本项目此前的
> "宽松行为"本身就是 spec 违规（bug），修复是回归正确，不是产品语义的有意
> 改变。但每次此类改动**必须**在 Release Notes 的 **⚠️ Breaking (security
> hardening)** 小节显式列出，并给出迁移指引。

这是**显式权衡**，不是含糊处理。若某次 hardening 的影响面经评估确实广泛
（例：移除整个 grant type），仍应走 MAJOR + pre-release 通道（见 §5）。

---

## 4. 发布节奏（cadence）

采用**混合模式**：周期性 MINOR + 按需 PATCH + 紧急安全 hotfix。

| 事件 | 触发条件 |
|---|---|
| **计划性 MINOR**（新功能） | 每 **4–6 周** 一次；或累计 ≥ 3 个 `feat:` commit 时 |
| **PATCH**（bug fix） | 累计 ≥ 5 个 `fix:` commit；或有用户报告的 bug 已修复 |
| **紧急安全 PATCH** | P0 / CVE 漏洞修复后**立即**（不等 cadence） |
| **MAJOR** | 有 breaking change 累积时；必须走 pre-release 通道（§5） |

节奏是**指引不是教条**：无值得发版的改动时跳过一个周期完全正常；反之 P0
安全修复永远立即发版。

---

## 5. Pre-release 通道

正式 MAJOR 发布前走阶梯式预发布：

```
v2.0.0-alpha.1 → alpha.2 → … → v2.0.0-beta.1 → … → v2.0.0-rc.1 → … → v2.0.0
```

| 阶段 | 语义 | 接受的改动 |
|---|---|---|
| `alpha.N` | 功能可能不全，CI 不保证通过 | 任何（含新功能、行为调整） |
| `beta.N` | 功能冻结，征集反馈 | bug fix + 反馈驱动的非破坏调整 |
| `rc.N` | 发布候选 | **仅** P0/P1 bug fix |
| （去后缀） | 正式版 | 不接受新改动 |

**镜像 tag 规则**：
- 正式版 → 打 `<version>` **和** `latest`
- pre-release → **只打** `<version>`（如 `v2.0.0-rc.1`），**不打** `latest`

> **当前流水线状态**：`release.yml` 已支持正式 SemVer tag（`vX.Y.Z`）
> 与 pre-release tag（`vX.Y.Z-(alpha|beta|rc).N`）。pre-release 仅发布
> `<version>` 镜像而不更新 `:latest`，给 GitHub Release 加上 `--prerelease`
> 标记，并跳过 PyPI 发布。

---

## 6. DB Schema 版本与产品版本解耦

Fulla 用编号式 migration（`V001_*` … `V0NN_*`），编号独立递增。

- **新增 migration（加表 / 加列 / 加索引）** = 向后兼容 → 触发 **MINOR** 评估。
- **破坏性 migration（删列 / 改类型无回填 / 重命名）** → 触发 **MAJOR** 评估。
- Schema 版本表只记录 migration 应用历史，**不**映射到 `MAJOR.MINOR.PATCH`。

---

## 7. Release Branch 与 Patch Release

当 v1.2.0 发布后，主线开发 v1.3.0。若 v1.2.0 发现 P0 漏洞：

```
master:  ──●──●──●──●──●──●──→  (开发 v1.3.0)
               \
release/1.2:    └──●(cherry-pick fix)──● tag v1.2.1
```

**约定**：
- 分支命名：`release/<MAJOR>.<MINOR>`（如 `release/1.10`）。
- **Master-first 回移**：修复优先合入 `master`，再 cherry-pick（跨 MAJOR 代码结构分化时则等价移植）至 `release/*`。
- 该分支**只接受 CVE / 安全修复与 P0 缺陷修复**——禁止新功能、禁止公共头破坏性变更、**严禁新增或修改 DB schema migration**（`release/*` PR 在 CI 中自动拦截 `apps/server/migrations/**` 变更）。
- 核心 CI（`ci.yml`）、安全扫描（`security.yml`）、SDK（`clients-sdk.yml`）、OpenAPI 治理（`openapi-governance.yml`）与互操作测试（`interop.yml`）均覆盖 `release/*` 分支。
- 每个 patch release 打一个 `v<MAJOR>.<MINOR>.<PATCH>` tag，触发 `release.yml`。
- **维护窗口**：默认仅维护**最新一个** release branch 的 patch；新 minor 发布后上一个分支即 EOL，但指定的过渡维护 / LTS 版本线除外（见 §8）。

---

## 8. LTS（长期支持）与维护窗口

### 当前过渡维护线（`release/1.10`）

- **`v1.10.x`（`release/1.10`）** 是最后一个 **C++17** minor 版本线。依据 Drogon 升级路线图（裁定 D8），`release/1.10` 在 `v2.0.0` 发布后保留 **3 个月关键安全回移维护期**，为 C++17 下游提供有界迁移窗口。
- 仅回移关键安全漏洞（CVE）与 P0 崩溃/数据完整性修复，不接受新特性与 DB schema 变更。

### LTS 政策（自 `v2.x` 起）

- **最多并行维护 2 条线**：当前最新 minor 线 + 最多 1 条指定 LTS 线。
- **锚定规则**：`v2.0.0`（C++20 转型与协程双态迁移开关版本）**不作为** LTS。首个正式 LTS 将在临时迁移开关日落、架构收敛后的稳定 `v2.x` minor 版本上挂牌。
- **生命周期**：**6 个月 Active**（P0/P1 bug + CVE）+ **6 个月 Security-only**（仅高危 CVE），挂牌当天同步公布明确 EOL 日期。
- **红线约束**：无新特性、无 DB schema 迁移、无 SDK 破坏性变更，锁定依赖锁文件（`conan.lock`）。

---

## 9. `latest` 与滚动 Minor Tag 语义

- **`:latest` 单调不倒退**：`release.yml` 通过 `tools/release/release_channel.py` 将本次 tag 与仓库内全部既有正式 SemVer tag 比对：
  - 仅当本次发版为非预发布版本**且**版本号不低于所有既有正式 SemVer tag 时，才推进 Docker `:latest`、GitHub Release `Latest` 与 npm `latest`。
  - 在旧维护/LTS 分支上发补丁（例如 `v2.0.0` 之后在 `release/1.10` 发 `v1.10.2`）**绝不会**导致 `:latest`、GitHub `Latest` 或 npm `latest` 倒退。
- **滚动 Minor 镜像标签（`:<MAJOR>.<MINOR>`）**：凡属该 minor 系列最高 patch 的正式版，都会同步更新 `:<MAJOR>.<MINOR>`（如 `ghcr.io/voidvec/fulla-backend:1.10`），便于维护分支用户跟踪同一 minor 线内的补丁。
- **npm dist-tag**：`npm-publish.yml` 对回移版本自动使用 `--tag lts-<MAJOR>.<MINOR>`（预发布版本使用 `--tag next`），也支持手动覆盖。
- [`deploy/docker/docker-compose.prod.yml`](https://github.com/voidvec/fulla/blob/master/deploy/docker/docker-compose.prod.yml)
  使用 `${FULLA_VERSION:-latest}`：部署便利的默认值。
- ⚠️ **生产部署应显式 pin 到具体版本号**（`FULLA_VERSION=1.10.1`），
  不要依赖 `latest` —— 它会在新版本发布时不可控地滚动。

---

## 10. 弃用流程（Deprecation）

与 [SDK Runtime Contract](../sdk/sdk-runtime-contract.md) §2 一致：

1. 在当次 MINOR 发布时，用 `[[deprecated("Use X instead; removed in vN.0")]]`
   标注被弃用的 API。
2. Release Notes 的 **Deprecated** 段记录该弃用 + 迁移指引。
3. **至少保留一个 MINOR 周期**（建议两个）。
4. 在下一个 MAJOR 删除。

非 SDK 的弃用（配置项、端点参数）遵循同样的"标注 → 过渡 → 删除"流程，
标注方式用 Release Notes + 配置加载时的 LOG_WARNING。

### 临时迁移开关（Transition / Migration Flags）

仅作为有界迁移期间临时安全网引入的运行期开关（例如
[ADR-0017](../adr/ADR-0017.md) 中的 `coroutines.migrated_routes_enabled`）
适用专门的**临时迁移开关**生命周期条款，无需等待下一个 MAJOR 即可合法下线：

1. **引入时明示日落计划**：在引入版本的 Release Notes 与配置指南中明确标注其为
   临时迁移开关，并写明退出条件（如迁移清单清零 + 稳定运行 ≥ 2 个 MINOR 版本且满 30 天）。
2. **弃用告警过渡期**：迁移完成后，至少保留 **1 个 MINOR 版本**将其作为无操作键继续
   接受，并在启动日志中打印 `LOG_WARN` 提示该键已失效并被忽略。
3. **MINOR 移除**：在后续 MINOR 版本中正式移除该键并在 CHANGELOG 登记。

最低工具链标准提升（如 C++17 → C++20）仍严格属于 **MAJOR** 变更，必须走预发布通道（§5）。

---

## 11. 版本发布标准操作流程（SOP）

### 11.0 发版前三件套门槛（阻断项，每次发版）

改进路线图 §7 DoD 的三件套：**三件齐备才能打 tag**。v1.5.0 发版漏跑了第 1 件、
对比只能事后补进 v1.6.0 战役（`deliverables/five-scenario-benchmark-2026-10-27.md`）——
本节把门槛写死，避免再次被无声跳过。

1. **五场景性能对比 ≥ 90%**：发版候选与上一 tag 的同机背靠背对比
   （benchmark-methodology 纪律：宿主零负载、独立栈、wrk 楼梯、复跑 + 同窗口对照臂）。
   报告落 `deliverables/`、原始数据落 `benchmarks/results/<date>-<sha>-*`，
   版本 bump PR 引用两者（v1.6.0 起的既定惯例）。判定采信**同窗口对照**，不是首臂数据。
2. **CHANGELOG 完备**：`[vX.Y.Z]` 节成稿、Breaking 置顶（release-notes splice 缺节即挂）。
3. **版本六点同步**：release-engineering 清单（cmake SSoT → 全部载体；双 SDK 清单；
   前端；helm/compose；docs），以 `regen_clients.py --version-only` + spec 治理门验证。

### 11.1 正式版 MINOR / PATCH（从 master）

```sh
# 0. 五场景门槛（见 11.0）：报告 + 原始数据先入库，bump PR 引用两者

# 1. 确认 master 绿（CI 全过）
git checkout master && git pull

# 2. 更新版本号 SSoT
#    编辑 cmake/Version.cmake 的 MINOR 或 PATCH

# 3. 校验 API 表面（关键步骤）
python3 tools/api-diff/api_diff.py
#   - additive drift（新增头/新增声明）→ MINOR 允许，ratify:
#       python3 tools/api-diff/api_diff.py --update-baseline
#   - breaking drift（删/改声明）→ 必须先确认 MAJOR 已 bump；
#     若属"私有成员/include 重排"等不影响消费表面的改动，需 review 后:
#       python3 tools/api-diff/api_diff.py --force --update-baseline

# 4. 生成 CHANGELOG 草稿，再手工策展
git cliff --unreleased --tag vX.Y.Z --prepend CHANGELOG.md
#   手工编辑要点：
#     - 归类到 Added / Fixed / Changed / Security / Deprecated / ⚠️ Breaking
#     - 安全 hardening 进 ⚠️ Breaking (security hardening) 小节 + 迁移指引
#     - 删除无信息量的条目

# 5. 提交版本号 + baseline + CHANGELOG
git add cmake/Version.cmake tools/api-diff/*.baseline CHANGELOG.md
git commit -m "chore(release): vX.Y.Z"

# 6. 打 tag 并推送 —— 触发 release.yml
git tag vX.Y.Z
git push origin master --tags
```

`release.yml` 自动完成：version-check → SDK tarball → 多架构镜像 → cosign
签名 → SBOM → GitHub Release（含 git-cliff 生成的 notes + 验证指引）。

### 11.2 紧急安全 PATCH（从 release branch）

```sh
# 1. 修复先合入 master，再基于 release/<MAJOR>.<MINOR> 分支 cherry-pick（或等价移植）
git checkout release/1.10
git cherry-pick <fix-commit-sha>

# 2. 在该分支上 bump PATCH（步骤同 11.1 的 2–6，但操作对象是 release branch）
```

> ℹ️ `release/*` 上不涉及热路径的紧急安全补丁可豁免五场景压测门槛（§11.0 第 1 项）以缩短
> CVE 响应时间；CI、契约测试、`api-diff`、签名与 SBOM 门禁仍为强制项。若仓库已存在更高
> 正式版本，`release.yml` 会自动保持 `:latest` 与 GitHub `Latest` 不倒退。

### 11.3 MAJOR（走 pre-release 通道）

```sh
# 1. 在 master（或专用候选分支）上累积 breaking 改动
# 2. bump MAJOR，依次打 prerelease tag：
git tag v2.0.0-alpha.1 && git push --tags   # → alpha 阶段
# ... 反馈迭代 ...
git tag v2.0.0-beta.1  && git push --tags   # → beta 阶段
git tag v2.0.0-rc.1    && git push --tags   # → rc 阶段（仅修 P0/P1）
# 3. rc 通过后去掉后缀即正式版：
git tag v2.0.0         && git push --tags
# 4. 正式版发布后创建 release/2.0 分支
git checkout -b release/2.0 v2.0.0 && git push origin release/2.0
```

> ℹ️ pre-release tag（`-alpha.N`、`-beta.N`、`-rc.N`）已会触发
> `release.yml`，跳过 `:latest` manifest 合并与 PyPI 发布，并将 GitHub
> Release 标记为 `--prerelease`。

---

## 12. 待办（本 policy 与现状的差距）

| # | 项 | 解决的问题 |
|---|---|---|
| **T4** | 在 prod 部署文档（`docker-deployment.md`）加 `latest` 警告交叉引用 | 默认 `latest` 对生产有滚动风险 |

T1（本文件）、T2（v1.0.0 后的首次发版，首个后续版本为 v1.0.1）、T3（`release.yml` pre-release tag 支持）与 T5（`README.md` / `README.zh-CN.md` 补丁分支命名指针）已完成；T4 可在下次更新部署文档时落地。
