---
name: deployment-runbook
description: fulla 部署 runbook——正式服务器版本升级流程与回滚（预检/备份/迁移/切换四段脚本）、.env.docker.dev/.prod 消费矩阵、生产启动校验、WSL prod 预演五步（域名/自签 CA/全链路端点测试）；部署、升级或 staging 前必读
---

# 部署 Runbook（正式服务器升级 / Docker prod / WSL 预演）

来源：2026-09-02 WSL prod 预演方案定稿 + .env.docker 双文件交付复盘 + 本地 docker 栈排障实录 +
2026-12-19 腾讯云正式服务器 v1.7.1→v1.8.0 升级实录。

## 正式服务器：部署形态（2026-12 实测）

主机连接信息、域名、线上数据现状属于部署机密，只记在各工具的**本地镜像**里（`.zcode/` 等，
不入库）——本仓库公开，别把它们写回本文件。

- **部署目录不是 git 检出**：只有 `deploy/`（`docker-compose.prod.yml`、`docker-compose.coexist.yml`、
  `nginx.conf`、`keys/signing.pem`）、`.env.docker.prod`（600）、证书 hook、`backup/`，以及逐版本的
  升级脚本 `upgrade-<ver>`。升级 = 换镜像 + 必要时迁移，**不 `git pull`**；compose.prod.yml /
  nginx.conf 应与对应 tag 的文件保持 md5 一致。
- **compose 永远叠一层共存 override**：
  `DC="docker compose -f deploy/docker/docker-compose.prod.yml -f deploy/docker/docker-compose.coexist.yml --env-file .env.docker.prod"`。
  同机还跑着别的应用、边缘 nginx 占着 80/443，fulla 自己的 nginx 只发布在 `172.17.0.1:8443`、
  Prometheus 挪到 loopback 的另一个端口。**漏掉 override 直接 `up` 会去抢 80/443**。服务器专属配置
  （额外 env 等）也加在 override 里，不改 compose.prod.yml。
- **镜像来源**：ghcr.io 在机房不可达 → 从代理源 pull 后 `docker tag` 回官方名
  （`docker pull <proxy>/voidvec/fulla-<svc>:<ver> && docker tag ... ghcr.io/voidvec/fulla-<svc>:<ver>`）。
  真实性用官方 manifest digest 核对：匿名 token + `HEAD https://ghcr.io/v2/voidvec/fulla-<svc>/manifests/<tag>`
  的 `docker-content-digest` 应等于本机 `RepoDigests`。
- **env 接线规则**：`--env-file` 里的变量只有 compose 的 `environment:` 引用了才进容器。新版本引入的
  环境变量若 compose.prod.yml 没接线（v1.8.0 的合规变量就是四个：`FULLA_DATA_ENCRYPTION_KEYS`、
  `FULLA_DATA_ENCRYPTION_ACTIVE_KID`、`FULLA_EMAIL_BLIND_INDEX_KEY`、`FULLA_AUDIT_CHAIN_STREAM_ID`），
  要在 override 里给 backend 补 `environment:`。**成组的变量要传全**：漏掉
  `FULLA_DATA_ENCRYPTION_ACTIVE_KID` 时 `IdentityAssembly` 会静默退回密钥环里的第一个 kid，轮换后
  新密钥仍用你以为已经换掉的旧钥匙加密。
- **服务器专属配置不要 `docker cp` 进容器**——重建即丢，且下次升级前无人知晓。能用 env 表达的写 env。

## 正式服务器版本升级流程（照 `upgrade-171` / `upgrade-180` 写新版脚本）

0. **升级前比对**（开发机仓库）：
   `git diff --stat <old>..<new> -- deploy/ apps/server/config apps/server/migrations`；
   文件是否变化用 `git show <tag>:<path> | md5sum` 对比服务器上的 md5（Windows 检出是 CRLF，
   字节数不可直接比）。读 CHANGELOG 的 Breaking 段，并对照线上客户端与数据判断是否真的受影响。
1. **预置（不影响线上）**：拉新镜像并 retag；给运行中的镜像打 `<old>-pre<new>` 回滚 tag，
   核对它与运行容器同 image ID。
2. **脚本四段**，`MODE=preflight` 只跑 A 段（只读预演，直到 `RESULT=PREFLIGHT-OK` 再动真的）：
   - A 预检：md5 钉 compose/nginx；新镜像在位，且内置迁移文件数、`/app/config.json` 的 md5 与 tag
     一致（防错标镜像）；回滚 tag == 运行镜像；`FULLA_VERSION=<new> $DC up -d --dry-run` **只**重建
     backend/frontend/admin 三个容器；采集基线（页面标题、前端 bundle 名、外部登录 providers、SCIM）。
   - B 备份：env 备份 + `pg_dump -Fc` 到 `backup/pre-<new>-<ts>.dump`，用 `pg_restore --list` 验可读。
   - C 迁移（仅当有新迁移）：**旧版本仍在服务时**先跑
     `FULLA_VERSION=<new> $DC --profile migrate run --rm migrate`（shell 变量优先于 `--env-file`，
     不必先改 env）。迁移单事务、全有或全无；增量迁移下旧版本照常运行。
   - D 切换：改 `FULLA_VERSION` → `$DC up -d` → 健康检查 → 逐项校验（镜像、配置原件、env、issuer、
     页面、bundle、SCIM、providers、token 端点、启动日志里的 schema self-check）；任一失败**自动回滚**
     到 `<old>-pre<new>`（只换镜像，不还原库）。实测切换到全绿约 8 秒。
3. **执行**：`nohup bash upgrade-<ver> > upgrade-<ver>.log 2>&1 &`，再用**多个短 SSH 连接**轮询日志里
   的 `RESULT=`。SSH 长连接实测会被重置——断了先重连读日志，**绝不重跑**（脚本可重入：预检会识别
   "上次已回滚"的状态并跳过已完成的迁移）。
4. **升级后复核**：从外部打端点、查 `schema_migrations`、比对数据行数、看启动日志；稳定后再清旧镜像
   （见排障速查）。

## 特例：改动 Docker 名称的 release 需要停机窗口（v1.8.1 首次）

网络键改名（v1.8.1：`oauth2-net` → `fulla-net`，网关容器 `oauth2-nginx` → `fulla-nginx`）后，
上面的 **C 段（旧版本仍在服务时跑 migrate）不再成立**——2026-12-21 本机复现：用新 compose 文件对
运行中的旧栈执行 `run --rm migrate`，compose **先**在新区网上重建 `fulla-postgres`，旧后端随即解析
不到数据库；其 `/health` 仍报 healthy（探针不走 DB），但所有走库的请求失败——比崩溃更隐蔽。无在线
变体：`--no-deps` 让 migrate 容器落在新网络解析不到 postgres（无限重试挂死）；override 把网络名钉回
旧值也只救迁移一步，`up -d` 依旧重建全部容器（含 postgres/redis）。

这类 release 的四段变形（A/B 不变，C+D 合并成停机切换）：

- **A 预检**照旧，只改一处：`up -d --dry-run` 的预期从"只重建 3 个容器"变为**全部容器**——这是
  特例的判定信号，看到全重建就不要按滚动流程走。
- **停机切换**（顺序即全部）：`$DC down`（**旧** compose 文件 + override，不加 `-v`）→ 换上新
  compose 文件与 override（md5 对齐 tag）→ `up -d fulla-postgres fulla-redis` →
  `--profile migrate run --rm migrate` → `up -d` → 健康检查 + 逐项校验。数据卷不受影响。
- **回滚** = 换回旧 compose 文件（含 override）+ 旧 tag → `up -d`；schema 不回退（同既有约定）。
  回滚同样要过一遍 down → up，不是只换镜像。
- **收尾**：`docker network rm <project>_oauth2-net`（down 会移除它，但中途失败时可能残留）；
  检查证书续期 hook 与自定义脚本里写死的 `oauth2-nginx`，改成 `fulla-nginx`（重载用
  `docker exec fulla-nginx nginx -s reload`）。

只改镜像 tag 的 release 仍走四段滚动流程；每个 release 的 CHANGELOG 升级说明写明属于哪种。

## env 文件体系与消费真相

- **`.env.docker.dev`**（dev compose 用）：只有 `FULLA_SMTP_*`（全空=Console 模式）和
  `FULLA_CMAKE_PRESET` 真被消费——dev compose **硬编码一切**（DB/Redis 密码、fulla-portal
  secret、`FULLA_FRONTEND_URL=http://localhost:8080`、不传 `FULLA_ENV`=development 模式+
  临时 JWT key）。
- **`.env.docker.prod`**（prod compose 用）：真实域名（issuer=裸域名如 `https://auth.fulla.dev`，
  nginx 把 `/.well-known/`、`/oauth2/`、`/api/` 代理到后端、`/admin/`→fulla-admin、`/`→SPA）、
  `FULLA_AUTO_MIGRATE=false`（走 `--profile migrate` 一次性迁移）、
  `DETAILED_VALIDATION_ERRORS=false`、openssl rand 强密钥。证书放
  `deploy/nginx/ssl/{fullchain,privkey}.pem`。
- compose `--env-file` **只做 `${VAR}` 插值，不注入容器 env**——容器 env 只来自 service
  `environment:`。
- **死变量**（写了也无消费方）：`DOMAIN`。`FULLA_BOOTSTRAP_ADMIN_PASSWORD` 旧版 compose 不传
  （→ admin 密码首启随机生成、日志打印一次，AdminBootstrapper）；现行 prod compose 已透传。
- 切换 env 文件只触发 backend 重建（dev compose 里只有 backend 的 environment 引用
  `${FULLA_SMTP_*}`）。
- SMTP 模式判定：HOST+USER+PASSWORD **三者非空**才真发信，任一空=Console（只打日志）。

## 生产启动校验（#102）

https issuer + 非默认 DB/Redis 密码 + 签名钥必配 + confidential client 默认 secret 拒启。
**dev seed SQL 不能打进 prod 库**（含默认 secret 的种子会被生产校验拒启）。

## WSL prod 预演（比 dev compose 多覆盖的部分）

正式服务器已上线后，WSL 预演用于**首次部署前或大版本前的演练**；日常版本升级走上面的流程。
WSL2 真内核使 nginx TLS 链路、`FULLA_ENV=production` 严格校验、migrate profile、健康检查门
全部真实。流程：

1. **ext4 全新 clone**（勿 /mnt；勿复用 benchmark 克隆）。WSL 工具链现状：gcc 13.3 / cmake
   3.28 / Python3 / PG16（systemd）就绪；**conan 需现装**（pipx 或
   `pip3 --user --break-system-packages`）。
2. **引擎冲突**：Docker Desktop WSL 集成与 Windows dev 栈**共用引擎**——`fulla-postgres` 等
   容器名 + 网络直接冲突，先 down 掉 dev 栈；或用 WSL 内独立 docker 引擎最干净。
3. **镜像**：Dockerfile FROM 全在 docker.io → 首次 `up -d --build` 本地构建**完全绕开被墙的
   ghcr**；⚠ 之后**不带 `--build` 的 `up` 会尝试 pull `ghcr.io/voidvec/fulla-*` → 失败**——
   要么总带 `--build`，要么从 `ghcr.nju.edu.cn` pull 后 retag 本地 tag。
4. **起栈五步**（`.env.docker.prod` 头部注释）：infra → `--profile migrate run --rm migrate`
   → 全栈。staging 阶段 SMTP 填真实授权码（比 Console 多验一条真实发信链路）。
5. **域名+证书（预演核心技巧）**：
   - WSL `/etc/hosts` + Windows hosts **都**加 `127.0.0.1 auth.fulla.dev`（WSL2 localhost
     转发让 Windows 浏览器直达 WSL 的 80/443）；**正式部署后必须删两处假解析**，否则真实
     DNS 生效后本地仍被劫持。
   - 自签证书 SAN=auth.fulla.dev 放 `deploy/nginx/ssl/`。
   - **全链路端点测试**：59/52 脚本是裸 `curl -s`（无 -k）但 BASE_URL 参数化，且用到的全部
     路径经 nginx 代理 → 把自签 **CA 装进 WSL 信任库**
     （`/usr/local/share/ca-certificates/` + `update-ca-certificates`）后可直跑
     `test-oauth2-endpoints.sh https://auth.fulla.dev` 走完整生产链路；CA 再导入 Windows
     信任存储则浏览器无告警（WebAuthn 等安全上下文 API 不受影响）。

## 迁正式服务器（首次部署，历史参考）

正式服务器已上线，日常走上面的升级流程；这一节只留首次从 WSL 预演迁到新机器时的经验。
目标机=腾讯云轻量（SSH 直连；Cloudbase 插件管不了 Lighthouse，CloudBase≠Lighthouse）。实际落地
**不是**全新 clone，而是"手工维护的部署目录"（见上）；**不迁移任何数据/卷**（WSL 侧
`docker compose down -v` 清场）。证书走 DNS-01（不必停 nginx 让 80 端口）。边界：WSL2 的 80/443
从局域网访问需 netsh portproxy 或 mirrored 网络模式（本机自测用不到）。

## 排障速查

- postgres 有 healthcheck / redis 没有 = **刻意设计勿补齐**（PG 硬依赖慢启动 vs Redis 软依赖
  cache 默认关 + 软失败到 uncached path）。
- 容器全 Up 但站点打不开：先 curl 看 **Location 头**（实案：nginx `absolute_redirect` 丢
  映射端口 8081，修法=server 块 `absolute_redirect off;`），别急着查容器/构建。
- **重建 SPA/backend 容器后路由串台**（`/` 302 到 `/admin/`、admin 空白）：旧 conf 的
  `proxy_pass http://fulla-*` 只在启动时解析一次 IP，Docker 复用释放 IP 给别的容器。
  现版 conf 已用 `resolver 127.0.0.11 valid=10s ipv6=off` + 变量 upstream（#212 修复），
  重建后 ≤10s 自动恢复；升级旧栈后第一次仍建议 `docker compose -f
  deploy/docker/docker-compose.prod.yml restart nginx`。注意 dev compose 无边端 nginx，
  SPA 镜像内 nginx 直连 fulla-backend 的旧行为在 dev 拓扑仍在。
- **容器重建后 10 秒内经网关的探测不可信**：同一份 `valid=10s` 缓存，重建后 ≤10s 内请求可能落到
  已销毁的旧容器，返回的 502 页**也有 `<title>`**。切换后的页面探测必须带重试（≥25s），且比对与
  基线精确相等的标题、以及**新镜像 `index.html` 里的 bundle 文件名**——别用"标题非空"。v1.8.0 首次
  切换 7 秒后因此被误回滚。
- 启动日志固定两条 `UpstreamProviderRepository insert failed (duplicate_key)` ERROR = 外部登录
  提供方种子遇到已存在的行（`IdentityAssembly` 把 `duplicate_key` 视为"已存在"），1.7.1/1.8.0
  都有，不是回归。
- compose 在非终端下把 "Container ... Recreate" 等进度行写到 **stderr**：解析 `up -d --dry-run`
  输出要 `2>&1`。
- 清旧镜像：按 tag `docker image rm`，先 `docker ps -a --filter ancestor=<id>` 确认无容器引用再删；
  不用 `--force`、不用 `system prune`（同机有别的项目的 exited 容器）。名义大小之和会高估可释放
  空间（层共享：v1.8.0 后清 1.2.0–1.7.0 名义 1.4GB，实际约 0.7GB）。
- 本地构建镜像名带 `docker-` 前缀 = compose 项目名陷阱（详见 local-env-runbook）。
- 改运行时连接池等配置：改 `apps/server/config/config.json`（bind-mount 覆盖镜像内
  config.prod.json，见 local-env-runbook Docker 节）。
