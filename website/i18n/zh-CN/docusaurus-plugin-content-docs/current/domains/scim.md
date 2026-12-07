---
title: SCIM 2.0 目录供给
description: SCIM 2.0 服务端（RFC 7643 / RFC 7644），支持从 Microsoft Entra ID、Okta 等身份提供商自动同步用户与组。
---

# SCIM 2.0 目录供给

Fulla 在 `/scim/v2/*` 下实现了 SCIM 2.0 服务端（[RFC 7643](https://datatracker.ietf.org/doc/html/rfc7643) / [RFC 7644](https://datatracker.ietf.org/doc/html/rfc7644)），支持外部身份提供商（Microsoft Entra ID、Okta、OneLogin 等）自动化执行员工入职、异动、离职（Joiner-Mover-Leaver）全生命周期的用户与组供给。

SCIM 2.0 属于 AGPL-3.0 开源核心能力，无需付费授权。

> **反向代理路由要求**：仓库自带的 Compose 网关（`deploy/nginx/nginx.conf`）、SPA 容器镜像（`frontends/user/nginx.conf.template`、`frontends/admin/nginx.conf.template`）以及 Helm Ingress（`deploy/helm/fulla/templates/ingress.yaml`）均已将 `/scim/*` 直接转发至后端。若在 Fulla 前部署了自定义外部反向代理，请确保 `/scim/*` 转发到后端服务（保留 `Authorization`、`Host` 和 `X-Forwarded-*` 请求头），避免落入前端 SPA 的 `index.html` 回退路由。

---

## 1. 端点与授权

| 方法 | 路径 | 鉴权 / 所需 Scope | 说明 |
| --- | --- | --- | --- |
| `GET` | `/scim/v2/ServiceProviderConfig` | 公开 | SCIM 2.0 服务端能力声明 |
| `GET` | `/scim/v2/ResourceTypes` | 公开 | 支持的资源类型（`User`、`Group`） |
| `GET` | `/scim/v2/Schemas` | 公开 | 核心 `User` 与 `Group` Schema 定义 |
| `GET` | `/scim/v2/Users` | Bearer（`scim:read`） | 列表与过滤查询用户（`filter`、`startIndex`、`count`） |
| `POST` | `/scim/v2/Users` | Bearer（`scim:write`） | 供给新用户（`201 Created` + `Location`） |
| `GET` | `/scim/v2/Users/{id}` | Bearer（`scim:read`） | 按公开 subject ID 获取用户 |
| `PUT` | `/scim/v2/Users/{id}` | Bearer（`scim:write`） | 全量替换用户资源 |
| `PATCH` | `/scim/v2/Users/{id}` | Bearer（`scim:write`） | 局部更新（含 `active: false` 停用） |
| `DELETE` | `/scim/v2/Users/{id}` | Bearer（`scim:write`） | 软删除用户并吊销活跃令牌（`204 No Content`） |
| `GET` | `/scim/v2/Groups` | Bearer（`scim:read`） | 列表与过滤查询组（`filter`、`startIndex`、`count`） |
| `POST` | `/scim/v2/Groups` | Bearer（`scim:write`） | 创建组（`201 Created` + `Location`） |
| `GET` | `/scim/v2/Groups/{id}` | Bearer（`scim:read`） | 获取组及其 `members` |
| `PUT` | `/scim/v2/Groups/{id}` | Bearer（`scim:write`） | 全量替换组及成员列表 |
| `PATCH` | `/scim/v2/Groups/{id}` | Bearer（`scim:write`） | 增删改组成员或 `displayName` |
| `DELETE` | `/scim/v2/Groups/{id}` | Bearer（`scim:write`） | 删除组（`204 No Content`） |

### OAuth 2.0 Scope

- `scim:read`：只读访问 `/scim/v2/Users` 和 `/scim/v2/Groups`。
- `scim:write`：创建、更新、停用与删除用户及组。
- 两个 scope 均受管理员权限门控（`requires_admin_role = TRUE`），默认授予 `admin` 角色。对接上游 IdP 时，可创建启用 `client_credentials` 授权的 `CONFIDENTIAL` 客户端，并分配 `scim:read` / `scim:write` scope。

---

## 2. 协议格式、过滤与 Patch 语义

- **媒体类型**：请求兼容 `application/scim+json` 与 `application/json`；响应返回 `application/scim+json; charset=utf-8`。
- **分页**：`startIndex` 从 1 开始（默认 `1`），`count` 默认 `100`、上限 `200`。
- **过滤（`?filter=...`）**：支持 RFC 7644 §3.4.2.2 表达式（`eq`、`ne`、`co`、`sw`、`ew`、`pr`、`and`、`or`、`not` 与括号），覆盖 `userName`、`externalId`、`emails.value`、`emails[type eq "work"].value`、`active`、`displayName`、`id` 等核心属性，并对递归深度做上限保护。
- **PATCH 兼容性**：
  - 操作名大小写不敏感（`add`/`Add`、`replace`/`Replace`、`remove`/`Remove`），兼容 Microsoft Entra ID。
  - 支持带值过滤条件的路径选择器（如 `emails[type eq "work"].value`、`members[value eq "<userId>"]`），兼容 Entra ID 与 Okta。
- **离职停用（Leaver）**：
  - 通过 `PATCH`/`PUT` 设置 `active: false` 或调用 `DELETE /scim/v2/Users/{id}` 时，会同步吊销该用户的活跃令牌并阻止后续登录。
  - 将已停用用户重新置为 `active: true` 可恢复登录能力，并保留原有组成员关系。
- **唯一性与错误**：重复的 `userName`、`email` 或 `externalId` 返回 `409 Conflict` 且 `scimType: "uniqueness"`；不存在的资源返回 `404`；非法过滤器或 Patch 路径返回符合 RFC 7644 的 `400` 错误载荷。

---

## 3. 审计事件

所有 SCIM 写操作均会记录结构化审计事件（写入 `audit_logs`，可被 Webhook 订阅）：

- `scim_user_created`、`scim_user_updated`、`scim_user_deprovisioned`、`scim_user_deleted`
- `scim_group_created`、`scim_group_updated`、`scim_group_deleted`

---

## 4. 演练脚本

仓库自带模拟 Microsoft Entra ID 与 Okta 客户端的 Joiner-Mover-Leaver 端到端演练脚本：

```powershell
.\tests\e2e\scim-provisioning\run-scim-drill.ps1 -BaseUrl http://127.0.0.1:5555 -AdminPassword <password>
```
