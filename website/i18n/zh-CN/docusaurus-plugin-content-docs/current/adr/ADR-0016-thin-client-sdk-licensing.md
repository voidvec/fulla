---
adr: 0016
title: 薄客户端 SDK 采用 MIT——双许可服务端的客户端一侧不带 Copyleft
date: 2026-12-14
status: Accepted
---

## 背景

Fulla 采用双许可：服务端、各库与可嵌入的 C++ SDK 以 AGPL-3.0 交付，并为 AGPL 不允许的闭源集成与 OEM 再分发提供商业许可。触发商业许可的是"嵌入"与"再分发"，从来不是"调用一个运行中的 fulla 服务端"。

三个薄客户端 SDK（`clients/python`、`clients/go`、`clients/ts`）都是访问这个运行中服务端的 HTTP 客户端。在本决策之前，它们的许可互相对不上：

| 目录 | 许可文件 | 声明的元数据 | 已发布的包 |
|---|---|---|---|
| `clients/python` | MIT（自 2026-08-18 起） | `pyproject.toml` 写 `AGPL-3.0-only`，自 1.0.1 起 | PyPI 1.0.1 至 1.7.1：包内是 MIT 文本，元数据是 AGPL |
| `clients/ts` | AGPL-3.0 | `package.json` 写 `AGPL-3.0-only` | npm 1.6.0：全部为 AGPL |
| `clients/go` | 无 | 无 | 所有已打 tag 的版本都没有许可文件 |

由此带来两个问题。Python 包自相矛盾，使用者说不清自己拿到的是哪一种许可。而 AGPL 的客户端 SDK 会迫使每一个服务端的使用者去权衡一个本不必出现的 copyleft 问题：为了调用 fulla 而链接 SDK 的应用，不该和嵌入服务端的应用处在同一位置。

这些目录以及 `examples/nextjs-demo` 下的每一次提交都来自维护者本人或 Dependabot。迄今唯一的外部 PR（#465）没有触碰它们，其作者也已签署 CLA v1.0——其 §2 授予维护者"以任意许可（under any license）"分发贡献的权利。

## 决策

1. 三个薄客户端目录采用 MIT。`clients/python` 保留既有的 MIT 文本并更正元数据；`clients/ts` 把 AGPL 文本换成 MIT；`clients/go` 新增 LICENSE 文件。
2. `examples/nextjs-demo` 同样采用 MIT。它存在的意义是被复制进读者自己的应用；AGPL 的示例会把 AGPL 义务带进每一份副本。
3. 服务端、各库与可嵌入的 C++ SDK 保持 AGPL-3.0。商业许可与 CLA 不变。
4. 仓库根目录的 `LICENSING.md` 给出树内各部分对应的许可，并说明已发布的客户端包如何处理。ADR-0015 的例外表随本决策更新。

## 非目标

- 不改服务端、各库或 C++ SDK 的许可。
- 不铺逐文件的 SPDX 头；那项落地仍归 [ADR-0015](ADR-0015-spdx-license-headers.md)。
- 不改 `CLA.md`。

## 后果

- 闭源应用可以无需商业许可地使用客户端 SDK 与示例。商业许可的触发点是嵌入 C++ SDK 与服务端的 OEM 再分发。
- 包元数据、`THIRD-PARTY-NOTICES.md`、各 README 与商业授权页陈述同一套划分。
- 已经以 MIT 发布的代码无法收回。Python 包的许可文件从一开始就是 MIT，这一点早已成立；自本决策起，TypeScript 与 Go 客户端同样如此。
- 决策之前发布的包保持其发布时的许可：npm 的 1.6.0 是 AGPL-3.0-only，更早的 Go tag 由仓库许可覆盖。需要 MIT 的使用者升级到下一个版本即可。
