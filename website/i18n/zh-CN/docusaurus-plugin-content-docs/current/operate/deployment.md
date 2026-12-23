# 生产化部署指南

本指南说明如何将 OAuth2 全栈系统（用户前端 + 管理后台 + 后端 API）部署到生产环境。

---

## 架构概览

```
                    Internet
                       │
                ┌──────┴──────┐
                │   Nginx     │  :80 → :443 (TLS)
                │  (反向代理)  │
                └──────┬──────┘
          ┌────────────┼────────────┐
          │            │            │
    ┌─────┴─────┐ ┌────┴────┐ ┌────┴────┐
    │ Frontend  │ │  Admin  │ │ Backend │
    │ (Vue SPA) │ │ (Vue)   │ │ (C++)   │
    │  :80      │ │  :80    │ │  :5555  │
    └───────────┘ └─────────┘ └────┬────┘
                                   │
                         ┌─────────┼─────────┐
                         │                   │
                   ┌─────┴─────┐     ┌───────┴───────┐
                   │ PostgreSQL│     │     Redis     │
                   │   :5432   │     │    :6379      │
                   └───────────┘     └───────────────┘
```

**路由规则（Nginx）**：
- `/api/*`, `/oauth2/*`, `/scim/*`, `/.well-known/*`, `/health` → Backend
- `/admin/*` → Admin Console
- `/*` (其他) → User Frontend

---

## 前置条件

### 硬件要求
- **CPU**: 2 核心以上
- **内存**: 4GB 以上（推荐 8GB）
- **磁盘**: 20GB 以上可用空间
- **网络**: 公网 IP，域名已解析到服务器

### 操作系统支持

- Ubuntu 20.04 / 22.04 / 24.04 LTS
- Debian 11 / 12
- CentOS Stream 8 / 9
- Rocky Linux 8 / 9

### 软件依赖安装

#### 1. 安装 Docker

**Ubuntu/Debian**:
```bash
# 更新包索引
sudo apt update

# 安装必要依赖
sudo apt install -y ca-certificates curl gnupg lsb-release

# 添加 Docker 官方 GPG 密钥
sudo mkdir -p /etc/apt/keyrings
curl -fsSL https://download.docker.com/linux/ubuntu/gpg | sudo gpg --dearmor -o /etc/apt/keyrings/docker.gpg

# 设置 Docker 仓库
echo \
  "deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/docker.gpg] https://download.docker.com/linux/ubuntu \
  $(lsb_release -cs) stable" | sudo tee /etc/apt/sources.list.d/docker.list > /dev/null

# 安装 Docker Engine
sudo apt update
sudo apt install -y docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin

# 启动 Docker 服务
sudo systemctl start docker
sudo systemctl enable docker

# 验证安装
docker --version
docker compose version
```

**CentOS/Rocky Linux**:
```bash
# 安装必要依赖
sudo yum install -y yum-utils device-mapper-persistent-data lvm2

# 添加 Docker 仓库
sudo yum-config-manager --add-repo https://download.docker.com/linux/centos/docker-ce.repo

# 安装 Docker
sudo yum install -y docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin

# 启动 Docker 服务
sudo systemctl start docker
sudo systemctl enable docker

# 验证安装
docker --version
docker compose version
```

#### 2. 配置 Docker 用户组（可选但推荐）

```bash
# 创建 docker 组（如果不存在）
sudo groupadd docker

# 将当前用户添加到 docker 组
sudo usermod -aG docker $USER

# 重新登录或运行以下命令使组权限生效
newgrp docker

# 验证：无需 sudo 运行 docker
docker ps
```

#### 2.5. 配置 Docker 镜像加速器（中国大陆必需）

由于 Docker Hub 在中国大陆访问不稳定，拉取镜像会超时（典型错误：`dial tcp registry-1.docker.io:443: i/o timeout`），必须配置镜像加速器。

以下加速器地址经实测（2026-06）在阿里云服务器上验证可用：

**创建或修改 Docker 配置文件**:

```bash
sudo mkdir -p /etc/docker
sudo tee /etc/docker/daemon.json > /dev/null << 'EOF'
{
  "registry-mirrors": [
    "https://docker.1panel.live",
    "https://docker.awsl9527.cn",
    "https://docker.xuanyuan.me"
  ],
  "log-driver": "json-file",
  "log-opts": {
    "max-size": "100m",
    "max-file": "3"
  }
}
EOF
```

> 说明：配置多个加速器，Docker 会按顺序尝试，任一可用即拉取成功。

**重启 Docker 服务使配置生效**:

```bash
sudo systemctl daemon-reload
sudo systemctl restart docker
sudo systemctl status docker
```

**验证镜像加速器配置**:

```bash
# 检查配置是否被加载（应显示上述 registry-mirrors 列表）
docker info | grep -A 5 "Registry Mirrors"

# 测试拉取镜像（本项目需要的全部镜像）
docker pull postgres:17-alpine
docker pull redis:7-alpine
docker pull nginx:stable-alpine
docker pull prom/prometheus:latest
docker pull ubuntu:24.04
```

如果某个加速器报错（如 `502` 或 `i/o timeout`），Docker 会自动尝试下一个；若全部失败，参考下方故障排除。

**故障排除**:

1. **所有加速器均失败**：访问 [dongyubin/DockerHub](https://github.com/dongyubin/DockerHub) 获取最新可用列表，替换 `daemon.json` 中的地址后重启 Docker。

2. **使用阿里云专属加速器**（需要阿里云账号，最稳定）:
   - 登录 [阿里云容器镜像服务](https://cr.console.aliyun.com/) → 镜像工具 → 镜像加速器
   - 获取专属加速地址（形如 `https://<your_code>.mirror.aliyuncs.com`）
   - 将该地址置于 `daemon.json` 的 `registry-mirrors` 数组首位

3. **使用代理拉取**（如果有可用的代理服务器）:

   ```bash
   # 为 Docker 守护进程配置代理
   sudo mkdir -p /etc/systemd/system/docker.service.d
   sudo tee /etc/systemd/system/docker.service.d/http-proxy.conf > /dev/null << EOF
   [Service]
   Environment="HTTP_PROXY=http://your-proxy:port"
   Environment="HTTPS_PROXY=http://your-proxy:port"
   Environment="NO_PROXY=localhost,127.0.0.1"
   EOF

   sudo systemctl daemon-reload
   sudo systemctl restart docker
   ```

#### 3. 安装 Git

**Ubuntu/Debian**:
```bash
sudo apt install -y git
```

**CentOS/Rocky Linux**:
```bash
sudo yum install -y git
```

#### 4. 安装 OpenSSL（用于生成密钥）

**Ubuntu/Debian**:
```bash
sudo apt install -y openssl
```

**CentOS/Rocky Linux**:
```bash
sudo yum install -y openssl
```

#### 5. 安装 Certbot（用于获取 Let's Encrypt 证书）

**Ubuntu/Debian**:
```bash
sudo apt install -y certbot
```

**CentOS/Rocky Linux**:
```bash
sudo yum install -y certbot
```

### 验证依赖安装

```bash
# 检查 Docker 版本（要求 24+）
docker --version

# 检查 Docker Compose 版本（要求 v2）
docker compose version

# 检查 Git
git --version

# 检查 OpenSSL
openssl version

# 检查 Certbot
certbot --version
```

### 域名和 DNS 配置

1. **域名解析**：确保您的域名（如 `your-domain.example.com`）的 A 记录指向服务器公网 IP
2. **DNS 传播验证**：
   ```bash
   # 检查域名是否正确解析
   dig +short your-domain.example.com
   nslookup your-domain.example.com
   ```
3. **防火墙配置**：确保以下端口可访问：
   - `80/tcp` (HTTP)
   - `443/tcp` (HTTPS)

### 防火墙配置

**Ubuntu (UFW)**:
```bash
sudo ufw allow 80/tcp
sudo ufw allow 443/tcp
sudo ufw enable
```

**CentOS/Rocky Linux (firewalld)**:
```bash
sudo firewall-cmd --permanent --add-service=http
sudo firewall-cmd --permanent --add-service=https
sudo firewall-cmd --reload
```

---

## 快速部署

以下步骤从已发布镜像拉起单机生产栈：nginx（TLS）、两个 SPA、后端、PostgreSQL、Redis 和 Prometheus。以上文的前置条件为前提，并在仓库根目录下执行。所有命令都通过同一个 shell 函数执行，请在运行这些步骤的 shell 中先定义它：

```bash
git clone <repo-url>
cd fulla
dcp() { docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker "$@"; }
```

> 这里写成函数而不是 `DC="docker compose …"` 这样的变量，是有意的：bash 会把未加引号的 `$DC` 按空白切分成多个词，zsh（macOS 的默认 shell）不会，因此 `$DC pull` 在 zsh 下会报 “command not found”。函数在两者下都能用。它只存在于当前 shell——新开的终端需要重新定义。

顺序很重要：先密钥和环境，然后是 schema（`migrate`），最后才是后端。栈保持 `FULLA_AUTO_MIGRATE=false`，后端从不自行建表——面对空数据库时它会正常启动、打出日志 `Schema self-check: N migration(s) on disk are not applied to the database`，并在 `migrate` 服务跑过之前不提供任何有用的服务。

### 1. 生成密钥

```bash
# 生成 JWT 签名密钥
chmod +x scripts/generate-jwt-keys.sh
./scripts/generate-jwt-keys.sh

# 生成临时自签名 TLS 证书（nginx 启动需要证书文件存在）
chmod +x scripts/generate-certs.sh
./scripts/generate-certs.sh
```

> 自签名证书是启动引导用的临时占位——nginx 要求证书文件存在才能启动。后续第 7 步会替换为 Let's Encrypt 正式证书。

### 2. 配置环境变量

```bash
cp deploy/env/docker.env.example .env.docker
chmod 600 .env.docker   # 栈的所有密码都在这个文件里
```

编辑 `.env.docker`，设置强密码与 HTTPS 域名相关配置：

```env
# 栈拉取镜像所用的 release（ghcr.io/voidvec/fulla-*）。请固定版本：
# `latest` 会随每次发布而移动。
FULLA_VERSION=1.8.0

# 运行模式（生产强制校验 HTTPS issuer / 强密码；须配合 FULLA_ISSUER=https://）
FULLA_ENV=production
FULLA_ISSUER=https://your-domain.com

# JWT 签名密钥（生产必填；不设则每次重启 token 失效）
FULLA_JWT_KEY_PATH=/app/keys/signing.pem

# ⚠ POSTGRES_PASSWORD 与 FULLA_DB_PASSWORD 必须保持一致
POSTGRES_USER=fulla_user
POSTGRES_PASSWORD=<生成强密码>
POSTGRES_DB=fulla_db
FULLA_DB_HOST=fulla-postgres
FULLA_DB_PORT=5432
FULLA_DB_NAME=fulla_db
FULLA_DB_USER=fulla_user
FULLA_DB_PASSWORD=<与 POSTGRES_PASSWORD 相同>

# ⚠ REDIS_PASSWORD 与 FULLA_REDIS_PASSWORD 必须保持一致
REDIS_PASSWORD=<生成强密码>
FULLA_REDIS_HOST=fulla-redis
FULLA_REDIS_PORT=6379
FULLA_REDIS_PASSWORD=<与 REDIS_PASSWORD 相同>

# CORS / OAuth 回调（HTTPS 域名必填，否则浏览器请求被拦截）
FULLA_FRONTEND_URL=https://your-domain.com
# 可选：/oauth2/authorize 把需要登录或授权确认的用户送到哪里。
# 留空 = API 自身源上的 /login 与 /consent，本栈的网关会把它们路由到 SPA；
# 仅当 SPA 部署在另一个源上时才需要同时设置这两个变量。
# FULLA_OAUTH2_LOGIN_URL=https://your-domain.com/login
# FULLA_OAUTH2_CONSENT_URL=https://your-domain.com/consent
FULLA_CORS_ALLOW_ORIGINS=https://your-domain.com
# ⚠ FULLA_PORTAL_REDIRECT_URI 与 VITE_REDIRECT_URI 必须保持一致
FULLA_PORTAL_REDIRECT_URI=https://your-domain.com/callback
FULLA_PORTAL_CLIENT_SECRET=<生成强密钥>
# Admin 控制台回调（为 fulla-admin-console 客户端注册）
FULLA_ADMIN_CONSOLE_REDIRECT_URI=https://your-domain.com/admin/callback
# Google OAuth 回调：必须与 Google Cloud Console 的配置一致
FULLA_GOOGLE_REDIRECT_URI=https://your-domain.com/callback/google

# 错误详细度（生产建议 false，不暴露字段级校验错误）
DETAILED_VALIDATION_ERRORS=false

# 第三方登录（可选）
FULLA_GITHUB_CLIENT_ID=
FULLA_GITHUB_CLIENT_SECRET=
FULLA_GOOGLE_CLIENT_ID=
FULLA_GOOGLE_CLIENT_SECRET=
FULLA_WECHAT_APPID=
FULLA_WECHAT_SECRET=

# 邮件服务（SMTP）— 生产环境必须配置
FULLA_SMTP_HOST=smtp.example.com
FULLA_SMTP_PORT=465
FULLA_SMTP_USER=noreply@example.com
FULLA_SMTP_PASSWORD=<SMTP 授权码，非邮箱登录密码>
FULLA_SMTP_FROM_NAME=Fulla

# 可选：为 admin 配置真实邮箱（需与可用的 SMTP 发信同时配置）。
# 两者都配置时，引导创建的 admin 为「未验证」状态——首登强制改密完成后
# 会发送验证邮件，点击链接前无法登录。未配置时 admin 使用占位邮箱并
# 直接置为已验证（避免死锁）。
FULLA_SMTP_SSL=true

# 前端构建变量（Vite 构建期注入；仅 `up -d --build` 读取）
# VITE_API_BASE_URL 生产必须留空 → SPA 走相对路径（nginx 同源反代）
VITE_API_BASE_URL=
VITE_CLIENT_ID=fulla-portal
VITE_REDIRECT_URI=https://your-domain.com/callback
```

> `--env-file` 只负责填充 compose 文件中的 `${VAR}` 引用。变量能到达后端，是因为 compose 文件在 `environment:` 下列出了它——模板列出的恰好就是这些变量，两者出现漂移时 `tools/deploy/check_env_wiring.py` 会让 CI 失败。

接下来的可选块（GitHub 登录、通行密钥、SMTP 配置说明、合规特性）各自以一次重启和一条日志检查收尾。这两条命令假定栈已经在运行，因此首次部署时现在只需设置好变量，等第 6 步之后再回来执行；这些块里的其它内容不依赖栈正在运行。

#### 启用 GitHub 登录（可选）

1. 创建 GitHub OAuth App：GitHub → Settings → Developer settings →
   **OAuth Apps** → *New OAuth App*。Homepage URL：`https://your-domain.com`；
   Authorization callback URL：`https://your-domain.com/callback/github`。
2. 在 `.env.docker` 填入 client ID 与 client secret：
   `FULLA_GITHUB_CLIENT_ID` 与 `FULLA_GITHUB_CLIENT_SECRET`。无需任何前端
   变量——自 v1.4.0 起，登录页在运行时发现外部登录提供方
   （`GET /api/auth/providers`），后端报告 GitHub 已启用时即渲染按钮。
3. 重启后端：`dcp up -d fulla-backend`（按钮随后端配置出现/消失，无需重建前端）。
4. 提供方分级：`custom_config.external_auth.tiers.domestic` 控制微信，
   `external_auth.tiers.international` 控制 GitHub/Google（可写在配置中，也可用
   `FULLA_EXTERNAL_TIER_DOMESTIC` / `FULLA_EXTERNAL_TIER_INTERNATIONAL` 环境变量
   别名；默认 `true` = 提供所有已配置的提供方）。
5. 账号绑定与按钮无关：已登录用户随时可在门户 → 安全设置里关联 GitHub。

#### 启用通行密钥（WebAuthn，可选）

`FULLA_WEBAUTHN_RP_ORIGINS` 为空时通行密钥保持关闭（#142 fail-closed）。启用步骤：

1. 在 `.env.docker` 设置 `FULLA_WEBAUTHN_RP_ID=your-domain.com`（凭据绑定的
   可注册域名，父域名也可以）、`FULLA_WEBAUTHN_RP_ORIGINS=https://your-domain.com`
   （门户的完整 origin，多个用逗号分隔），可选 `FULLA_WEBAUTHN_RP_NAME`
   （通行密钥对话框显示名，默认 `Fulla`）。
2. 重启后端：`dcp up -d fulla-backend`。
3. 用户在门户 → 安全设置里把通行密钥添加为第二因子。

> **重要耦合**：`FULLA_ENV=production` 与 `FULLA_ISSUER=https://...` 必须同时设置。仅设 production 而不配 HTTPS issuer 会导致后端启动校验失败（`ConfigManager` 的 prod-mode 校验拒绝非 https issuer）。同理 DB/Redis 密码不能是默认的 `123456` / `password`，否则 prod 校验也会拒绝启动。

生成强密码：
```bash
openssl rand -base64 32
```

#### 邮件服务（SMTP）配置说明

后端邮件服务有两种模式（由 `getEmailService()` 根据环境变量自动选择）：

| 模式 | 触发条件 | 行为 |
|------|---------|------|
| **Console 模式** | 未设置 `FULLA_SMTP_HOST` / `USER` / `PASSWORD` | 邮件内容只输出到后端日志，**不真正发送** |
| **SMTP 模式** | 上述三个变量均已设置且非空 | 通过 SMTP 真正发送邮件 |

> **生产环境必须配置 SMTP**，否则邮箱验证、密码重置等功能的邮件不会真正发送给用户（只在服务器日志里）。

**常见邮箱服务商配置参考**：

| 服务商 | SMTP 主机 | 端口 | SSL | 凭据说明 |
|--------|----------|------|-----|---------|
| 163 邮箱 | `smtp.163.com` | 465 | true | 授权码（非登录密码） |
| QQ 邮箱 | `smtp.qq.com` | 465 | true | 授权码 |
| Gmail | `smtp.gmail.com` | 465 | true | 应用专用密码（需开两步验证） |
| 腾讯企业邮 | `smtp.exmail.qq.com` | 465 | true | 邮箱密码 |
| 阿里云企业邮 | `smtp.qiye.aliyun.com` | 465 | true | 邮箱密码 |
| SendGrid | `smtp.sendgrid.net` | 587 | false | 用户名 `apikey`，密码为 API Key |

**获取授权码（以 163 为例）**：
1. 登录 163 邮箱网页版
2. 设置 → POP3/SMTP/IMAP
3. 开启 SMTP 服务
4. 按提示生成授权码（16 位字符串）

配置完成后重启后端生效：

```bash
dcp up -d fulla-backend

# 验证已切换到 SMTP 模式（应输出 "Email service: SMTP (...)"）
dcp logs fulla-backend | grep "Email service"
```

#### 合规特性（可选）

三个可选特性由进程环境中的密钥开启。各自在其密钥被设置之前保持关闭；无效的密钥会在启动时以 ERROR 级别记录且特性保持关闭，因此启用某个特性后请检查日志。

| 变量 | 启用的功能 | 取值 |
|------|-----|-------|
| `FULLA_DATA_ENCRYPTION_KEYS` | 对存储在 `users.mfa_secret` 中的 TOTP 密钥做 AES-256-GCM 加密 | 密钥环 `kid:<64 hex chars>[,kid:<64 hex chars>...]` |
| `FULLA_DATA_ENCRYPTION_ACTIVE_KID` | 密钥环中加密新值的条目 | 密钥环中的某个 `kid`；空 = 第一个条目 |
| `FULLA_EMAIL_BLIND_INDEX_KEY` | 按邮箱查找用户所用的盲索引（`users.email_blind_index`） | 64 位十六进制字符 |
| `FULLA_AUDIT_CHAIN_STREAM_ID` | 审计链 stream id 的固定前缀 | 任意字符串；空 = `node` |

```bash
openssl rand -hex 32   # 每次调用生成一个密钥；每个变量使用不同的密钥
```

```env
FULLA_DATA_ENCRYPTION_KEYS=k1:<64 hex chars>,k2:<64 hex chars>
FULLA_DATA_ENCRYPTION_ACTIVE_KID=k2
FULLA_EMAIL_BLIND_INDEX_KEY=<64 hex chars>
FULLA_AUDIT_CHAIN_STREAM_ID=prod
```

- **显式设置 `FULLA_DATA_ENCRYPTION_ACTIVE_KID`。** 为空时后端按密钥环的第一个条目加密，因此追加新密钥并不会使它成为活动条目。
- **保留密钥环中的每一个旧密钥。** 解密需要值当初加密时所用的密钥；密钥已不在环中的值不可读，用户的 MFA 会 fail-closed。
- **开启特性只影响此后写入的值。** 已有的明文 TOTP 密钥会在用户重新注册 MFA 时被加密，已有用户会在下一次写入其邮箱时获得盲索引。没有回填。
- **审计链本身始终开启；该变量只是给它的流命名。** 每次启动都会新开一条审计链流，其 id 为 `<前缀>-<8 个随机十六进制字符>`，默认前缀是 `node`。前缀让离线校验器能分辨一条流属于哪个部署；它不会让重启后的流接着上一条延续，因此不要指望重启之间是同一条不断开的流。

重启后端并确认：

```bash
dcp up -d fulla-backend
dcp logs fulla-backend | grep -E "C2 field encryption enabled|C2 email blind index enabled"
```

预期输出为 `C2 field encryption enabled for users.mfa_secret (active_kid=k2, ring_size=2)`。在 Helm 上，同样的变量来自 `backend.dataEncryptionActiveKid`、`backend.auditChainStreamId`、`secrets.dataEncryptionKeys` 和 `secrets.emailBlindIndexKey`；格式错误的密钥环或盲索引密钥会让 `helm template` / `helm install` 直接失败，而不是被记录后忽略。

### 3. 拉取镜像

```bash
dcp pull
```

若要改用从本地检出构建的镜像，则跳过拉取，并在第 4、5 步的命令中加上 `--build`。

### 4. 启动数据服务并创建 schema

```bash
dcp up -d fulla-postgres fulla-redis
dcp --profile migrate run --rm migrate
```

一次性 `migrate` 服务在单个事务中应用所有待执行的迁移然后退出（退出码 0 = schema 已是最新，1 = 失败）。在后端首次启动前运行它，并在每次版本升级后、新后端启动前再次运行。当 release 的迁移是增量式时（见其升级说明），迁移运行期间旧后端可继续提供服务。

### 5. 启动栈

```bash
dcp up -d
```

### 6. 验证部署

```bash
# 检查所有容器状态
dcp ps

# 检查后端健康
curl -k https://localhost/health

# 检查前端
curl -k https://localhost/

# 检查管理后台
curl -k https://localhost/admin/
```

### 7. 安装正式证书

```bash
# 1. 停止 nginx 容器以释放 80 端口
dcp stop nginx

# 2. 获取证书（standalone 模式需要 80 端口空闲）
sudo certbot certonly --standalone -d your-domain.com

# 3. 复制证书（需要 sudo：/etc/letsencrypt/live 仅 root 可读）
sudo cp /etc/letsencrypt/live/your-domain.com/fullchain.pem deploy/nginx/ssl/
sudo cp /etc/letsencrypt/live/your-domain.com/privkey.pem deploy/nginx/ssl/

# 4. 用正式证书启动 nginx
dcp start nginx
```

---

## 服务详情

### 用户前端 (fulla-frontend)

| 项目 | 值 |
|------|-----|
| 容器名 | fulla-frontend |
| 构建 | Dockerfile (target: frontend-runtime) |
| 基础镜像 | nginx:stable-alpine |
| 内部端口 | 80 |
| 访问路径 | `https://your-domain.com/` |
| 功能 | 登录、注册、个人资料、安全设置、OAuth2 授权 |

### 管理后台 (fulla-admin)

| 项目 | 值 |
|------|-----|
| 容器名 | fulla-admin |
| 构建 | frontends/admin/Dockerfile |
| 基础镜像 | nginx:alpine |
| 内部端口 | 80 |
| 访问路径 | `https://your-domain.com/admin/` |
| 功能 | 应用管理、用户管理、角色/Scope/Token 管理 |

### 后端 API (fulla-server)

| 项目 | 值 |
|------|-----|
| 容器名 | fulla-backend |
| 构建 | Dockerfile (target: backend-runtime) |
| 基础镜像 | ubuntu:24.04 (minimal) |
| 内部端口 | 5555 |
| 访问路径 | `https://your-domain.com/api/*`, `/oauth2/*` |
| 数据库迁移 | 一次性 `migrate` 服务（compose profile `migrate`；`FULLA_AUTO_MIGRATE=false`） |

### 基础设施

| 服务 | 镜像 | 用途 |
|------|------|------|
| fulla-postgres | postgres:17-alpine | 主数据库 |
| fulla-redis | redis:7-alpine | Token 缓存 |
| fulla-nginx | nginx:stable-alpine | TLS 终止 + 反向代理 |
| fulla-prometheus | prom/prometheus | 监控指标采集 |

---

## 配置说明

### 后端配置 (config.prod.json)

后端通过环境变量覆盖配置文件中的值（优先级：`.env` 文件 > 系统环境变量 > `config.prod.json` 默认值）：

| 环境变量 | 用途 | 默认值 |
|----------|------|--------|
| `FULLA_ENV` | 运行模式（`production` 启用 HTTPS issuer + 强密码严格校验） | development |
| `FULLA_ISSUER` | JWT issuer（生产必须 `https://`） | http://localhost:5555 |
| `FULLA_JWT_KEY_PATH` | JWT 签名密钥文件路径 | /app/keys/signing.pem |
| `FULLA_SIGNING_KEY` | JWT 密钥 PEM 内容（与 `JWT_KEY_PATH` 二选一） | (可选) |
| `FULLA_DB_HOST` | PostgreSQL 主机 | postgres |
| `FULLA_DB_PORT` | PostgreSQL 端口 | 5432 |
| `FULLA_DB_NAME` | 数据库名 | fulla_db_prod |
| `FULLA_DB_USER` | 数据库用户 | fulla_user |
| `FULLA_DB_PASSWORD` | 数据库密码 | (必须设置) |
| `FULLA_REDIS_HOST` | Redis 主机 | redis |
| `FULLA_REDIS_PORT` | Redis 端口 | 6379 |
| `FULLA_REDIS_PASSWORD` | Redis 密码 | (必须设置) |
| `FULLA_LISTEN_PORT` | 后端监听端口 | 5555 |
| `FULLA_FRONTEND_URL` | 前端 URL（用于重定向等） | http://localhost:5173 |
| `FULLA_OAUTH2_LOGIN_URL` / `FULLA_OAUTH2_CONSENT_URL` | 授权端点重定向到的登录页 / 授权确认页的绝对 URL（可选） | （空 = 后端相对路径 `/login` 与 `/consent`） |
| `FULLA_CORS_ALLOW_ORIGINS` | CORS 允许的源（逗号分隔，覆盖 JSON 数组） | config 中的 localhost 列表 |
| `FULLA_PORTAL_REDIRECT_URI` | fulla-portal OAuth 回调 URI（旧名别名：`FULLA_VUE_REDIRECT_URI`） | config 中的 localhost 值 |
| `FULLA_GOOGLE_REDIRECT_URI` | Google OAuth 回调 URI | config 中的 localhost 值 |
| `FULLA_PORTAL_CLIENT_SECRET` | fulla-portal 密钥（旧名别名：`FULLA_VUE_CLIENT_SECRET`） | 123456 |
| `FULLA_ADMIN_CONSOLE_REDIRECT_URI` | fulla-admin-console OAuth 回调 URI | config 中的 localhost 值 |
| `FULLA_MFA_TOTP_ISSUER` | 认证器应用中 TOTP 条目显示的发行方名称 | `Fulla` |
| `FULLA_WEBAUTHN_RP_ID` | WebAuthn RP ID（可注册域名） | （空 = 通行密钥关闭） |
| `FULLA_WEBAUTHN_RP_NAME` | 通行密钥对话框显示名 | `Fulla` |
| `FULLA_WEBAUTHN_RP_ORIGINS` | WebAuthn origin 允许列表（逗号分隔） | （空 = 通行密钥关闭） |
| `FULLA_AUTO_MIGRATE` | 自动执行数据库迁移 | false（改用一次性 `migrate` 服务） |
| `DETAILED_VALIDATION_ERRORS` | 是否返回字段级校验错误（生产建议 false） | false |
| `FULLA_GITHUB_CLIENT_ID` / `FULLA_GITHUB_CLIENT_SECRET` | GitHub OAuth（可选） | (空) |
| `FULLA_GOOGLE_CLIENT_ID` / `FULLA_GOOGLE_CLIENT_SECRET` | Google OAuth（可选） | (空) |
| `FULLA_WECHAT_APPID` / `FULLA_WECHAT_SECRET` | 微信 OAuth（可选） | (空) |
| `FULLA_SMTP_HOST` | SMTP 服务器主机（未设置则邮件走 Console 模式） | (可选) |
| `FULLA_SMTP_PORT` | SMTP 端口 | 465 |
| `FULLA_SMTP_USER` | SMTP 用户名（完整邮箱地址） | (可选) |
| `FULLA_SMTP_PASSWORD` | SMTP 授权码（非邮箱登录密码） | (可选) |
| `FULLA_SMTP_FROM_NAME` | 发件人显示名称 | Fulla |
| `FULLA_SMTP_SSL` | 是否启用 SSL | true |
| `FULLA_EXTERNAL_TIER_DOMESTIC` / `FULLA_EXTERNAL_TIER_INTERNATIONAL` | 外部登录提供方分级，`1`/`0`（domestic 控制微信，international 控制 GitHub/Google） | 1 |
| `FULLA_DATA_ENCRYPTION_KEYS` / `FULLA_DATA_ENCRYPTION_ACTIVE_KID` | TOTP 密文的字段级加密（密钥环 `kid:<hex64>,...` 与加密新值的条目） | （空 = 关闭） |
| `FULLA_EMAIL_BLIND_INDEX_KEY` | 按邮箱查找用户所用的盲索引 | （空 = 关闭） |
| `FULLA_AUDIT_CHAIN_STREAM_ID` | 审计链 stream id 的前缀 | （空 = `node-<id>`） |

> **邮件模式说明**：仅当 `FULLA_SMTP_HOST` + `FULLA_SMTP_USER` + `FULLA_SMTP_PASSWORD` 三项均非空时启用真实 SMTP 发送；否则邮件只输出到后端日志。详见上文"邮件服务（SMTP）配置说明"。
>
> **CORS 数组覆盖**：`FULLA_CORS_ALLOW_ORIGINS` 是逗号分隔的字符串（如 `https://a.com,https://b.com`），后端启动时自动分割成 JSON 数组覆盖 `config.prod.json` 的 `custom_config.cors.allow_origins`。CORS 校验代码要求该字段是数组，因此**必须**用逗号分隔形式，不要写成 JSON 数组字面量。

> **覆盖只作用于配置文件里已有的键**：环境变量替换的是已有键的值，不会创建新键。变量已设置、但所加载的配置文件里没有对应键时，启动会报告（`[ConfigManager] WARNING: <VAR> is set but the config has no '<path>' key; the override was not applied`）——此前这是静默无效的。`FULLA_ISSUER` 是最常见的例子：`config.prod.json` 有 `custom_config.metadata.issuer`，而开发用的 `config.json` 没有，因此该变量只在带这个键的配置下生效。
>
> **只从进程环境读取**：`FULLA_SIGNING_KEY`、`FULLA_JWT_KEY_PATH`、`FULLA_AUTO_MIGRATE`、`FULLA_BOOTSTRAP_ADMIN_PASSWORD`、`FULLA_BOOTSTRAP_ADMIN_EMAIL`、`FULLA_SMTP_*` 一族以及 `DETAILED_VALIDATION_ERRORS` 不会从 `.env` 文件读取。请通过容器 / 编排器环境（`env_file:` / `environment:`）传入。只写在挂载的 `.env` 文件里的值会被忽略，启动时会报告——此前是被静默忽略的。见配置指南的"`.env` 文件与进程环境"。
>
> **已文档化的后端变量均已全量接线**：`docker-compose.prod.yml` 与 Helm chart 已传递 `deploy/env/docker.env.example` 列出的全部后端 `FULLA_*` 变量（仅已弃用的旧别名与单机拓扑变量在 `tools/deploy/check_env_wiring.py` 中豁免）。

### Nginx 配置

`deploy/nginx/nginx.conf` 包含：
- HTTP → HTTPS 自动重定向
- TLS 1.2/1.3 配置
- 限流规则（登录 5次/分钟/IP，API 30次/秒/IP）
- `/metrics` 端点限制内网访问
- HSTS 头
- 运行时 DNS 解析（`resolver 127.0.0.11 valid=10s ipv6=off` + 变量形式的
  `proxy_pass` 目标）：上游主机名（`fulla-backend`、`fulla-frontend`、
  `fulla-admin`）最多滞后 10s 即会重新解析，因此重建任一上游容器后不再需要重启
  `fulla-nginx`。若没有这项配置，nginx 在加载配置时对每个主机名只解析一次，
  背后的容器重建后仍持续代理到旧 IP——而 Docker 可能把这个释放出的 IP 分配给
  另一个容器（实际观察到的现象：SPA 镜像升级后 `/` 被 302 重定向到 `/admin/`，
  管理后台白屏）。

### 前端配置

前端（用户端 fulla-frontend）通过 Vite 环境变量配置，**在镜像构建时注入**到 SPA bundle（不是运行时读取）。`docker-compose.prod.yml` 的 `fulla-frontend.build.args` 从 `.env.docker` 透传这些变量，`Dockerfile` 的 `frontend-builder` 阶段用 `ARG`/`ENV` 暴露给 Vite。

| 变量 | 用途 | 生产值 |
|------|------|--------|
| `VITE_API_BASE_URL` | API 基础 URL | **(空)** — SPA 同域走相对路径，填值会破坏 nginx 反代路由 |
| `VITE_CLIENT_ID` | OAuth2 Client ID | fulla-portal |
| `VITE_REDIRECT_URI` | OAuth2 回调 URI | https://your-domain.com/callback |

> 自 v1.4.0 起，外部登录提供方（GitHub / Google / 微信）**不再**是前端
> 变量——它们在服务端配置（`custom_config.external_auth.*` + 分级开关），
> 登录页在运行时通过 `GET /api/auth/providers` 发现它们。

> **管理后台（fulla-admin）无需配置**：源码不读取任何 `import.meta.env`，所有 API 调用走相对路径 `/api/admin/*`，由 nginx 反代到后端。改域名时只需保证 nginx `/admin/` 路由正确，无需重建 admin 镜像。
>
> **改域名需重建前端镜像**：由于 VITE 变量在构建期固化，更换域名后必须 `dcp up -d --build fulla-frontend`（管理后台不受影响）。
>
> **SPA 镜像的后端地址（运行时变量）**：`fulla-frontend` 与 `fulla-admin` 镜像把 `/api`、`/oauth2`、`/scim`、`/.well-known` 和 `/health` 反代到后端。它们的 nginx 站点配置是模板（`frontends/user/nginx.conf.template`、`frontends/admin/nginx.conf.template`），由 nginx 镜像的入口脚本在容器启动时渲染，因此这个地址与上面的 VITE 变量不同，是在**运行时**读取的：`FULLA_BACKEND_UPSTREAM`，默认 `http://fulla-backend:5555`（compose 服务名）。仅当后端不在 compose 栈内时，才在 `.env.docker` 中设置它；两份 compose 文件都会把它传给这两个服务。模板中只替换 `FULLA_*` 变量；使用默认值时，渲染出的配置与此前完全一致。栈自带的网关（`deploy/nginx/nginx.conf`）是挂载进去的，并不打包在镜像里：要改它的上游地址，直接改这个文件。

---

## 数据库初始化

schema 由一次性 `migrate` 服务创建（快速部署的第 4 步）：compose 栈保持 `FULLA_AUTO_MIGRATE=false`，后端只在启动时报告待执行的迁移。每次版本升级后、新后端启动前，重新运行 `dcp --profile migrate run --rm migrate`。只有当你从修改过的检出部署时才给该命令加 `--build`——那样它会基于本地源码而非已发布镜像执行迁移。**管理员账号在首次启动时自动 bootstrap**（见下一步）；OAuth2 客户端则不会——需手动创建。

> `apps/server/seed/` 下的 `dev_*.sql` 文件使用硬编码密码和 localhost 回调地址，**不要在生产环境使用**。请按以下步骤操作。

### 1. 创建管理员账号

生成安全密码并创建 admin 用户：

```bash
# 生成 admin 随机密码
ADMIN_PASSWORD=$(openssl rand -base64 24)
echo "Admin 密码: $ADMIN_PASSWORD"
echo "请保存此密码——登录管理后台时需要。"
# 账号带 must_change_password 标记（#145）：首次登录会先经管理台的修改密码表单
# 强制改密，之后才会授予任何授权——因此打印出的初始密码不会长期留存。

# 首选：让服务器在首次启动时 bootstrap 管理员（随机 PBKDF2 密码仅
# 打印一次到容器日志）：
#   docker compose logs fulla-backend | grep Bootstrap
# 或在首次启动前显式设置：FULLA_BOOTSTRAP_ADMIN_PASSWORD=...
# 还可为管理员设置真实邮箱：
#   FULLA_BOOTSTRAP_ADMIN_EMAIL=admin@your-domain.com
# 当真实邮箱与可用 SMTP 投递都配置时，bootstrap 管理员以未验证状态创建——
# 完成首次登录的强制改密会发出验证邮件，点开链接前无法登录。二者缺一时，
# 账号使用占位邮箱并 email_verified=true（没有可验证的邮箱）。
# 手动兜底（PBKDF2-SHA256、310k 轮、与服务器同格式）。注意 users.salt 列
# 留空——它只服务于已退役的旧版 SHA-256 验证路径；PBKDF2 的盐内嵌在哈希串里：
ADMIN_HASH=$(python3 -c "import hashlib,os;pw=os.environ['ADMIN_PASSWORD'];salt=os.urandom(16);print('\$pbkdf2-sha256\$310000\$'+salt.hex()+'\$'+hashlib.pbkdf2_hmac('sha256',pw.encode(),salt,310000,32).hex())")

# 创建 admin 用户（must_change_password=true 与 bootstrap 行为一致：首登强制改密，#145）
docker exec -i fulla-postgres psql -U fulla_user -d fulla_db <<EOF
INSERT INTO users (username, password_hash, salt, email, must_change_password)
VALUES ('admin', '${ADMIN_HASH}', '', 'admin@your-domain.com', true)
ON CONFLICT (username) DO NOTHING;

INSERT INTO user_roles (user_id, role_id)
SELECT u.id, r.id FROM users u, roles r
WHERE u.username = 'admin' AND r.name = 'admin'
ON CONFLICT DO NOTHING;

INSERT INTO oauth2_subject_mappings (subject, internal_user_id, provider)
SELECT u.id::text, u.id, 'local'
FROM users u WHERE u.username = 'admin'
ON CONFLICT (provider, subject) DO NOTHING;
EOF
```

### 2. OAuth2 客户端（自动播种）

两个一方客户端 —— `fulla-portal`（用户前端）和 `fulla-admin-console`（管理后台）—— **在服务器启动时自动播种**（#204）：启动播种器读取 OAuth2Plugin 配置的 `clients` 块，对缺失的行做幂等插入（`ON CONFLICT DO NOTHING`，因此管理台对 client 的修改不会被重启覆盖）。

你只需要在 `.env.docker` 提供回调地址，服务器会在播种前应用到配置：

```bash
FULLA_PORTAL_REDIRECT_URI=https://your-domain.com/callback
FULLA_ADMIN_CONSOLE_REDIRECT_URI=https://your-domain.com/admin/callback
```

`fulla-portal` 的 client_id 必须与 `.env.docker` 中的 `VITE_CLIENT_ID` 一致（默认值：`fulla-portal`），且 `VITE_REDIRECT_URI` 必须等于 `FULLA_PORTAL_REDIRECT_URI`（SPA 在构建期烧录回调地址）。

无需手工执行任何 SQL —— 继续下面的启动栈步骤。首次启动预期日志：

```
ClientSeeder: seeded client 'fulla-portal'
ClientSeeder: seeded client 'fulla-admin-console'
ClientSeeder: config clients seeded/verified
```

> **从 1.3.0 之前的部署升级**（client 旧名 `vue-client` / `admin-console`，或旧版手工 SQL 建的行）：先重命名存量行，让已有的授权记录和令牌继续指向存活的 client，播种器会补齐其余：
>
> ```sql
> UPDATE oauth2_clients SET client_id = 'fulla-portal' WHERE client_id = 'vue-client';
> UPDATE oauth2_client_scopes SET client_id = 'fulla-portal' WHERE client_id = 'vue-client';
> UPDATE oauth2_clients SET client_id = 'fulla-admin-console' WHERE client_id = 'admin-console';
> UPDATE oauth2_client_scopes SET client_id = 'fulla-admin-console' WHERE client_id = 'admin-console';
> ```

### 客户端生命周期：config.json 只负责播种，数据库才是权威

一个常见的接入误区：在 `config.json` 里改了客户端，却发现毫无变化。规则如下：

- **运行时 `oauth2_clients` 表是唯一的事实来源。** 每一次 redirect_uri / 认证方式 / scope 校验读取的都是数据库（可能经过 Redis 客户端缓存，该缓存在管理 API 写入时失效）。
- **`config.json` 的 `clients` 条目只用于播种，且仅在记录不存在时插入**（`ON CONFLICT DO NOTHING`）。记录已存在时，播种器不会碰它——重启永远不会回退通过管理 API 做的修改，但也永远不会把 config 的修改*应用*到已有记录上。
- 结论：要修改第一方客户端，请通过**管理 API**（`PUT /api/admin/clients/{id}`——名称、redirect_uris、授权类型、`token_endpoint_auth_method`、logo、backchannel URI）或管理控制台的应用页面修改。编辑 `config.json` 只影响尚不存在的客户端（或已被清空的表）。删除数据库记录后重启，会按 config 重新播种。
- 播种器会读取 config 条目中的 `token_endpoint_auth_method`（遵循 PUBLIC→`none` / CONFIDENTIAL→basic|post 的组合规则；非法组合会使该客户端播种失败并输出一条启动 ERROR），因此用 body 密钥认证的 RP 也能通过 config 正确播种。已有记录仍然要通过管理 API（或 SQL）修改——播种从不更新。

**第一方前端的构建参数。** `VITE_CLIENT_ID` / `VITE_REDIRECT_URI` / `VITE_API_BASE_URL` 是 Vite 构建期变量，会被内联进 SPA 包——它们在镜像构建时写入，运行时**不**读取（没有运行时配置注入）。修改它们必须重新构建前端镜像。保持 `VITE_REDIRECT_URI` 与客户端已注册的重定向 URI（`FULLA_PORTAL_REDIRECT_URI`）一致；不一致时，登录会报 3027 `VALIDATION_CLIENT_REDIRECT_URI_NOT_REGISTERED`（"回调地址未注册"），SPA 会在错误横幅下方显示它实际发送的 URI。另请注意：在非 localhost 主机上通过明文 HTTP 访问 SPA 属于非安全浏览器上下文——登录可用（SPA 对 PKCE 回退到纯 JS 的 SHA-256），但生产部署应当使用 HTTPS（否则会话 cookie 在线路上可见）。

---

## 性能调优（推荐配置）

> 本节是官方推荐的生产性能基线（分析依据为维护者基准档案，关键结论与实测
> 数据已直接收录本节）。
> 基准测试以本节配置为准——写进本节的配置即"官方配置"。

### 1. 开启 Redis L2 缓存（吞吐档推荐，须配套扩容 Redis 连接池）

读路径（introspect / userinfo 的 token 查询、client 查询）命中 Redis，不再落到
PostgreSQL。`config.prod.json` 出厂保持关闭（`cache.enabled: false`）——开启前
**必须**同步扩容 `redis_clients[0].number_of_connections`（见下方实测数据）：

```json
"cache": {
    "enabled": true,
    "redis_client_name": "default",
    "ttl_seconds": {
        "client": 300,
        "access_token_max": 60
    }
}
```

语义说明：token 缓存 TTL 不超过 60s 且吊销即时失效（含负缓存）；client
缓存 TTL 300s。要求部署内 Redis 可用（生产 compose 已含 fulla-redis）。
多实例部署注意：写路径失效的 Redis DEL 对全实例即时生效，但 userinfo 的
进程内 piggyback memo（2s 一次性）只在处理写请求的那台实例被同步清除，
其它实例最长滞后 2s（TTL 自兜底，可接受）。

**实测（2026-08-18 基准环境，10s 快测）**：cache on + Redis 池 20 时 S6 反而
-18%（池排队）；Redis 池扩到 64 后 S2 +39%、S3 +59%、S6 +6%。结论：**cache
收益以 Redis 池 ≥ 预期并发为前提**，出厂默认关闭 + 本节指引是安全姿势。
另注意：introspect 的正向缓存受 N2 判别器约束（仅在 token 走过发放/校验
路径后才回填），S3 的收益主要来自 client 缓存与 PG 调优。

### 2. PostgreSQL 实例调优

出厂默认（`shared_buffers=128MB`、`checkpoint_timeout=5min`、
`max_wal_size=1GB`）面向小内存机器，在高频写入下产生周期性 checkpoint
刷盘尖峰。为 16GB / 8 vCPU 主机推荐的调优（按内存等比缩放
`shared_buffers` ≈ 25% RAM）：

```yaml
  fulla-postgres:
    command:
      - postgres
      - -c
      - shared_buffers=4GB
      - -c
      - effective_cache_size=12GB
      - -c
      - work_mem=16MB
      - -c
      - checkpoint_timeout=15min
      - -c
      - max_wal_size=4GB
      - -c
      - min_wal_size=1GB
      - -c
      - wal_compression=on
      - -c
      - checkpoint_completion_target=0.9
      - -c
      - autovacuum_vacuum_insert_scale_factor=0.02
      - -c
      - autovacuum_vacuum_scale_factor=0.02
```

该配置为基准环境实测采用的形态，完整可运行示例见
`benchmarks/fulla/docker-compose.bench.yml`（bench overlay，叠加在
`deploy/docker/docker-compose.yml` 之上）。纯 conf 调优对现有数据卷无
兼容性影响，可随时启用/回退。**注**：bench overlay 已将 `shared_buffers`
调至 1GB（2026-08-22 三臂 A/B 验证与 4GB 等效）；上表 4GB 仍为 16GB 主机的
PG 官方推荐起点。

**版本与升级注记**：deploy compose 自 2026-08-18 起使用 `postgres:17-alpine`
（与客户端 libpq 17.x 对齐，基准在 17 上实测）。**存量 15 版数据卷不能直接
在 17 上启动**（大版本数据目录不兼容）——升级前先 `pg_dump`/`pg_restore`
或用 `pg_upgrade`；全新部署无此步骤。

### 3. 会话留存（session_timeout）——按 API 流量调尺寸

**要点**：`enable_session: true` 时，Drogon 框架层为每个不带会话 cookie 的
请求创建 Session 并持有到 `session_timeout` 到期（上游
[drogon#278](https://github.com/an-tao/drogon/issues/278) 行为，本仓 2026-08-22
实测验证）。API 流量（从不带 cookie）按请求付费：**每请求约留存 750 B**
（`API_QPS × session_timeout × 750 B`），且对所有端点存在约 -54% 的吞吐税。

**留存公式、尺寸速查表与分档指引**（交互型低于 100 QPS 保持默认 3600s；API
型按表调低；基准档 30s）的完整版见
[会话管理 · 尺寸速查](../domains/session-management.md)——该文档是此主题的
单一出处，本节只保留运维要点。

### 4. Docker 网络拓扑（原生引擎可选；Docker Desktop 下不可用）

若使用**原生 Docker Engine**（Linux 服务器直装），可将 backend + PG + redis
置于 `network_mode: host`：backend↔PG/Redis 走 loopback，省去每包 veth 穿越。

**Docker Desktop（WSL2 集成）下不要使用**（2026-08-18 实测）：`host` 是引擎
VM 的 netns 而非发行版的 netns，host 模式监听端口对发行版完全不可达
（127.0.0.1、共享 eth0 IP、host.docker.internal 均超时；仅发布端口被转发）。
基准环境因此保持 bridge + 发布端口拓扑，四产品一致（公平性不受影响）。

跨机部署（nginx 前置、独立 DB）不受此项影响。

---

## 运维操作

以下命令使用快速部署中的 `dcp` 函数：

```bash
dcp() { docker compose -f deploy/docker/docker-compose.prod.yml --env-file .env.docker "$@"; }
```

### 查看日志

```bash
# 所有服务
dcp logs -f

# 单个服务
dcp logs -f fulla-backend
dcp logs -f nginx
```

### 重启服务

```bash
# 重启单个服务
dcp restart fulla-backend

# 重建并重启（源码部署，代码更新后）
dcp up -d --build fulla-backend
dcp up -d --build fulla-frontend
dcp up -d --build fulla-admin
```

### 更新部署

先迁移 schema，再上新镜像。当 release 的迁移是增量式时（见其升级说明），迁移运行期间旧后端可继续提供服务。

```bash
# 已发布镜像：更新版本固定值，拉取，迁移，切换
# （编辑 .env.docker：FULLA_VERSION=<新 release>）
dcp pull
dcp --profile migrate run --rm migrate
dcp up -d

# 源码部署
git pull
dcp --profile migrate run --rm --build migrate
dcp up -d --build
```

> **改动 Docker 名称的升级需要停机窗口**（v1.9.0 是第一次：网络键 `oauth2-net` → `fulla-net`）。用新版本的 compose 文件执行 `run --rm migrate` 会**先**在新网络上重建 `fulla-postgres`，把仍在运行的旧后端直接切断与数据库的连接——它的 `/health` 仍报 healthy，但所有走数据库的请求都失败。这类升级没有在线变体：`--no-deps` 会让 migrate 容器落在新网络上解析不到 `fulla-postgres`，把旧网络名钉住也只救得了迁移这一步、救不了切换。改用先停后起的顺序（从 `down` 到栈恢复之间中断，数据卷不受影响）：
>
> ```bash
> dcp down            # 用【旧】compose 文件执行，不加 -v
> # 换入新 compose 文件，然后：
> dcp up -d fulla-postgres fulla-redis
> dcp --profile migrate run --rm migrate
> dcp up -d
> # 之后手动清掉遗留网络：
> docker network rm <project>_oauth2-net
> ```
>
> 只改镜像 tag 的 release 仍走上面的滚动顺序。每个 release 的升级说明会写明属于哪种情况。

### 回滚部署

`v1.x` 的增量 schema 迁移对上一个小版本保持向后兼容，因此仅涉及镜像版本变更的升级只需在 `.env.docker` 中改回旧的 `FULLA_VERSION` 并重启：

```bash
# 编辑 .env.docker：FULLA_VERSION=<上一版本号>
dcp pull
dcp up -d
```

若跨 compose 网络/容器改名版本回滚（例如 `v1.9.0` → `v1.8.0`），按相同先停后起顺序反向执行（先用新 compose 文件 `dcp down`（不加 `-v`），恢复旧 compose 文件与 `FULLA_VERSION`，再 `dcp up -d`）。如需恢复数据库备份，见下文[数据库备份](#数据库备份)与 [HA 备份与恢复](ha-backup-restore.md)。

### 数据库备份

```bash
# 备份
docker exec fulla-postgres pg_dump -U fulla_user fulla_db > backup_$(date +%Y%m%d).sql

# 恢复
docker exec -i fulla-postgres psql -U fulla_user -d fulla_db < backup_20260526.sql
```

### TLS 证书续期

Let's Encrypt 证书 90 天过期。设置自动续期：

```bash
# 测试续期流程（dry run）
sudo certbot renew --dry-run

# 启用 systemd 定时器（多数发行版安装 certbot 时已自动创建）
sudo systemctl enable certbot.timer
sudo systemctl start certbot.timer

# 或使用 cron 定时任务
(crontab -l 2>/dev/null; echo "0 3 1 * * sudo certbot renew --quiet && sudo cp /etc/letsencrypt/live/your-domain.com/fullchain.pem /path/to/repo/deploy/nginx/ssl/ && sudo cp /etc/letsencrypt/live/your-domain.com/privkey.pem /path/to/repo/deploy/nginx/ssl/ && docker exec fulla-nginx nginx -s reload") | sudo crontab -
```

> cron 任务将续期后的证书复制到 nginx SSL 目录并重载网关（v1.9.0 起容器名为 `fulla-nginx`，此前是 `oauth2-nginx`）。请根据实际部署路径与容器名调整上方命令。`/etc/letsencrypt/live` 仅 root 可读，因此 `cp` 需要 `sudo`。

### 监控

- Prometheus: `http://your-server:9090`
- 后端指标: `https://your-domain.com/metrics`（仅内网可访问）
- 健康检查: `https://your-domain.com/health`

### audit_logs 分区维护（#83）

`audit_logs` 自 V025 起按月分区（`[当前月-12, 当前月+25]` 的窗口 + 一个 DEFAULT 兜底分区）。
**分区窗口不再需要手工 cron**：postgres 存储部署下，后端的清理服务
（`cleanup_interval_seconds`，默认 3600s）每个周期会在分布式锁内调用
`ensure_audit_partitions()`，自动创建缺失的月分区并把落入 DEFAULT 分区的行迁出。

排查命令：

```sql
-- 窗口内各分区的行量与 DEFAULT 分区是否在堆积（堆积 = 维护没在跑）
SELECT tableoid::regclass AS partition, count(*) FROM audit_logs GROUP BY 1 ORDER BY 1;

-- 手工触发一次维护（与自动路径相同的幂等函数；ahead/behind 可调）
SELECT ensure_audit_partitions();          -- 默认 ahead 24 / behind 12
SELECT ensure_audit_partitions(36, 12);    -- 扩大预建窗口
```

注意：

- 该函数幂等但非并发安全——自动路径已在清理锁内串行化；手工调用请避开定时清理的执行时刻。
- memory/redis 存储模式没有 audit 分区（该功能仅 postgres）。
- 维护失败只会打 `LOG_ERROR` 并在下个清理周期重试，不影响清理主流程。

### 社交账号绑定（#71）：Redis 依赖

社交账号绑定功能的 link state（绑定流程的临时状态）存储在 Redis 中（`SET NX EX 600` / `GETDEL`，TTL 10 分钟）。

- **有 Redis 时**：绑定发起端点正常工作，link state 存入 Redis 并在回调时校验。
- **无 Redis 时**：绑定发起端点 fail-closed，返回 `NotConfigured` 类错误（HTTP 503）。
- **登录不受影响**：社交登录（已绑定账号的直接登录）不依赖 Redis link state，无需 Redis 也可正常工作。

生产部署确保 `fulla-redis` 容器运行即可（默认 compose 已包含）。

---

## 故障排除

### 容器启动失败

```bash
# 查看容器状态
dcp ps

# 查看失败容器日志
dcp logs fulla-backend
```

### 数据库连接失败

```bash
# 检查 postgres 是否就绪
docker exec fulla-postgres pg_isready -U fulla_user

# 检查网络连通性
docker exec fulla-backend curl -s http://fulla-postgres:5432 || echo "Cannot reach postgres"
```

### 证书问题

```bash
# 检查证书是否存在
ls -la deploy/nginx/ssl/

# 检查证书有效期
openssl x509 -in deploy/nginx/ssl/fullchain.pem -noout -dates
```

### 重建容器后路由陈旧

**现象**：重建 `fulla-frontend`/`fulla-admin`/`fulla-backend`（镜像升级）后，
根 URL 被 302 重定向到 `/admin/`、管理后台白屏，或 API 路由打到了错误的服务。

**机制**：nginx 在加载配置时对 `proxy_pass` 主机名只解析一次，并在 worker
整个生命周期内缓存该 IP；Docker 可能把释放出的 IP 复用给另一个容器，于是缓存
的地址此时指向的是另一个服务。

**当前状态**：已修复——nginx.conf 让所有上游都经过运行时解析器
（`resolver 127.0.0.11 valid=10s ipv6=off`），容器重建后 10s 内即会重新解析，
无需重启 nginx。

```bash
# 升级一个仍在运行旧版（尚无 resolver）nginx.conf 的栈后，
# 重启一次 nginx 以丢弃缓存的 IP：
dcp restart nginx
```

> 注意：开发 compose 文件（`docker-compose.yml`）没有边缘 nginx——SPA 镜像
> 内置的 nginx 直接代理到 `fulla-backend:5555`，在那里仍会表现出加载时解析的
> 行为。

### 前端 404

如果前端页面刷新后 404，检查 nginx.conf 中的 SPA fallback 配置：
- fulla-frontend: `try_files $uri $uri/ /index.html`
- fulla-admin: `try_files $uri $uri/ /admin/index.html`

---

## 安全清单

- [ ] 所有密码使用强随机值（`openssl rand -base64 32`）
- [ ] TLS 证书有效且自动续期（certbot timer 或 cron 任务已配置）
- [ ] `.env.docker` 文件权限设为 600
- [ ] `deploy/keys/signing.pem` 权限设为 600
- [ ] 首次部署后修改 admin 默认密码
- [ ] Prometheus 端口 9090 不对外暴露（或加认证）
- [ ] 定期备份数据库
- [ ] 监控磁盘空间（日志、数据库）
