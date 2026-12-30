# Fulla 前端视觉优化方案 — "Machined Trust"

> 适用范围：`frontends/admin`（管理控制台）+ `frontends/user`（用户门户）
> 日期：2026-08-29 · 状态：✅ **已实施**（2026-08-31，P0–P4；提交 `b39be0aa` / `0b1bd8e5` / `eb6eda78` / `6f9cc6f4` / `269a8738`）
> **现状（2026-12-30 复核）**：本文是 "Machined Trust" 视觉系统**唯一的理由记录**——色相 252 的取舍、DM Sans / Archivo / JetBrains Mono 三字体、DData 机器声部签名元素、codemod 等级映射表；仓库里只有消费侧（`frontends/*/src/styles/design-tokens.css` 头注释、两套前端本身），没有任何设计原理文档。实施记录（原 `machined-trust-implementation-2026-08.md`）已并入本文并删除，其 §6 勘误保留如下：① Consent 页真实后端下的 302 校验当时延后；② Dashboard delta 徽标受后端 API 契约限制。`mockups/` 视觉稿的处置见 `docs/internal/docs-local-retirement-2026-12.md`。

---

## 1. 设计定位

**Fulla 是什么：** C++17 构建的高性能开源 IAM 核心，生产级 OAuth2/OIDC 授权服务器。
关键词：RFC 合规、基准测试领先（5/5 场景）、PKCE/MFA/WebAuthn 全覆盖、审计可溯。

**两个界面的角色与单一任务：**

| 界面 | 用户 | 界面的唯一任务 |
|---|---|---|
| `fulla-admin` | 运维/IT 管理员 | 让操作者**快速、有把握地**运营身份基础设施（密集数据：用户/角色/scope/token/审计日志） |
| `fulla-user` | 终端用户（含第三方应用跳转来的用户） | 让信任**可判读** —— 最敏感的表面是 OAuth 授权同意页："这个第三方应用要我的什么数据，我给不给？" |

**视觉主张：Machined Trust（精密机械式的信任）。**

安全产品的惯例是用柔和渐变和蓝色光泽"买"信任。Fulla 的世界不是这样 —— 它的世界是
RFC 编号、PKCE、token 前缀、审计流水、基准对比表。它的信任是**靠精确挣来的**。所以
视觉语言应该像一台精密仪器：OKLCH 纪律化的颜色、双排版声部（人文 sans / 机器 mono）、
刻线式结构、零装饰性废话。

现有 token 文件已经命名为 **"Precision Engineering"** —— 本方案的任务就是让这个名字
名副其实。

---

## 2. 现状诊断（审计证据）

### 2.1 好消息：地基已经打了一半

两个前端各有一份完全相同、质量很高的 `src/styles/design-tokens.css`
（OKLCH 全 ramp、252 色相 slate-blue 主色、DM Sans + JetBrains Mono 字体声明、
8px 间距节奏、暗色模式覆盖、reduced-motion 处理），并在 `style.css` 中先于
Tailwind 导入。**这是本方案的成本最低点：方向已定，只差接线。**

### 2.2 核心问题：token 是"死"的

| 审计项 | 结果 | 含义 |
|---|---|---|
| `.vue` 中 `var(--color-…)` 使用 | **0 处**（admin+user） | token 文件从未被组件消费 |
| 裸 Tailwind 调色板类 | admin 624 处 / user 292 处（2026-08-31 实测，11 色族口径） | 所有颜色硬编码在类名里 |
| `gray-*` 与 `neutral-*` 混用 | admin：gray-* 共 334（其中 gray-500×103）与 neutral-* 并存 | 同一"灰"有三种来源，视觉上冷暖不一 |
| 强调色 | `indigo-*`（admin 94 / user 65）与 `sky-*`（admin 58 / user 37）并存 | 至少两种主色互相打架；token 定义的第三种（252 slate-blue）反而不存在 |
| 字体 | token 声明 DM Sans/JetBrains Mono，但**无任何 @font-face / CDN 引入** | 实际渲染回退到 system-ui |
| 暗色模式 | `[data-theme="dark"]` 覆盖已写好，但**没有任何代码设置 data-theme** | 死功能 |
| 品牌 | Logo 是文本块 **"AF"**（AuthForge 旧缩写） | 更名 fulla 后的品牌残留 |
| 界面局部 | ConsentPage 自绘（`gray-*` + `indigo` + 蓝渐变背景），与 AuthLayout 的 sky 渐变分屏、AdminLayout 的 sky 导航是三套语言 | 产品最敏感的页面恰恰最不统一 |
| user 端组件库 | 仅有 AppAlert/AppButton/AppInput；admin 有完整 10 件套 | user 端大量手写样式，漂移源头 |

**结论：不需要发明新方向，需要（1）把既有 token 变成活的，（2）消灭颜色方言，
（3）在正确的表面（登录/同意页）做出签名性的东西。**

---

## 3. 设计方向

### 3.1 色彩 — 4+2 个命名色（OKLCH 为准，hex 为近似讨论值）

沿用现有 token ramp，**确立 252 色相 slate-blue 为唯一品牌色相**：

| 名称 | Token | 近似 hex | 用途 |
|---|---|---|---|
| **Vault Ink** | `oklch(12% 0.004 252)` | ≈#14161B | 主文本、侧栏墨色、页脚 |
| **Steel Blue**（品牌） | `oklch(46% 0.150 252)` 为默认（即现有 600） | ≈#315CA0 | 唯一强调色：按钮/链接/激活态 |
| **Paper** | `oklch(98% 0.004 252)` | ≈#F8F9FB | 页面底 |
| **Porcelain** | `#FFFFFF` | #FFFFFF | 表面 |
| **Verified Green** | `oklch(50% 0.155 160)` | ≈#178257 | 已授权/已验证/活跃 |
| **Alarm Rose** | `oklch(47% 0.180 18)` | ≈#BF3A44 | 危险操作/错误 |

（warning amber、info sky ramp 保留为辅助语义色。）

**为什么是 252 而不是 indigo/sky：** `indigo-600`(#4F46E5) 是当下 AI 产品的默认色；
`sky` 偏亮偏"云"。252 slate-blue 灰度更高、更"钢"，与 C++/基准/审计的机械气质一致
—— 且它是仓库里前人已经调好的 ramp，**背书既有决策而不是发明第四种色相**。

**对比度注意：** `--color-brand` 应从 500 档改绑 **600 档**（oklch 46%）—— 在白底上
对普通文本对比度 ≈ 4.9:1，过 WCAG AA；500 档（55%）只有 ≈3.3:1，仅可用于大字号/图形。

### 3.2 字体 — 三个声部（当前最大的失分项，也是最大的机会）

| 声部 | 字体 | 用途 |
|---|---|---|
| **正文/UI** | **DM Sans**（token 已选，背书并真正加载） | 表单、表格、导航、按钮 —— 几何人文风格，"机加工"的圆点 |
| **展示** | **Archivo Variable（width 轴）** | 页面大标题、auth 页 headline、eyebrow —— 用 expanded 宽度做出"工程图纸标题栏"的气质 |
| **机器声部** | **JetBrains Mono**（token 已选） | **所有机器生成的数据**：client_id、scope 名、token 前缀、时间戳、device code、TOTP 输入、issuer URL、备份码 |

**加载方式：** `@fontsource` 系列自托管（npm 依赖、随应用打包）—— 零第三方请求，
对安全产品是唯一正确选择（CSP 友好、无 GDPR 外泄面、离线可用）。

**签名元素（本方案唯一敢"挥霍"的地方）：机器声部数据芯片。**
一个全局复用组件 `DData`（mono、tabular-nums、12-13px、纸上瓷底的 hairline 边框芯片），
出现在一切机器数据所在处。它让界面** visibly 地**区分"机器铸造的"与"人说的" ——
这是一个 IAM 产品的本质区别，没有任何通用后台会这么做。这就是本方案的记忆点，
也是那个"有理由的美学冒险"。

> 自审（反模板检查）：IAM 后台的模板答案是 Inter + indigo-600 + 柔影 + 渐变分屏登录页
> （正是现状）。本方案在四个轴上全部偏离：单品牌钢蓝（非 indigo）、DM Sans+Archivo
> （非 Inter）、mono 机器声部系统、去装饰的"金库门"登录。唯一保留的既有元素
> （OKLCH 252 钢蓝）是被批准的前人决策，不是默认值。

### 3.3 结构与版式

- **保留两个外壳架构**（admin 侧栏 / user 顶栏）—— 架构是对的，只换皮。
- **Auth 页：废除"渐变分屏 + 同心圆装饰"**（最被用滥的 auth 模板），改为单栏
  **"金库门"构图**：居中卡片、刻线 hairline、品牌标记、卡片上一条 **mono issuer 条**
  （`issuer · https://auth.example.com`）—— 让用户在输入密码前"核对发行方"，
  这是身份产品才有的诚实微文案（可配置开关）。
- **Consent 页：授权回执（grant receipt）**。见 §4.3。
- **圆角纪律：** 按现有 token —— 控件 6px、卡片 10px、auth 卡 14px、状态 pill 全圆。
  消灭 rounded-lg/xl/2xl 混用。
- **阴影纪律：** 数据表面一律 `shadow-xs`（hairline 为主，浮层才用 md/lg）。

### 3.4 动效

- **一个编排时刻：** Consent 页"批准"按钮的 **盖章按压**（scale .98 + 一次 400ms ring
  脉冲，`prefers-reduced-motion` 安全）—— 这是用户做出信任决定的瞬间，值得一个仪式。
- 其余保持 150ms 颜色过渡（token 已有）。控制台里不做 scroll-reveal。

---

## 4. 关键界面处方

### 4.1 登录页（两端口径统一："金库门"）

```
        ┌──────────────────────────────┐
        │  ◆ (Fulla 标记)              │
        │                              │
        │  Sign in to Fulla Admin      │   ← Archivo expanded, 252 墨色
        │  ────────────────────────    │   ← hairline 刻线
        │                              │
        │  Username                    │
        │  [____________________ ]     │   ← 6px 圆角, focus = --focus-ring
        │  Password            Forgot? │
        │  [____________________ ]     │
        │                              │
        │  [        Sign in         ]  │   ← Steel Blue 600 实心
        └──────────────────────────────┘
        issuer · https://auth.example.com   ← JetBrains Mono 11px, 纸灰
```

MFA 步骤沿用同一卡片（6 位码输入即天然是"机器声部"场景：mono、字距、居中）。

### 4.2 Admin 控制台

- **侧栏：** 结构不动。激活态改为 **"仪表刻度"指示**：左缘 2px Steel Blue 刻线 +
  `brand-subtle` 底。分区标题保持大写 eyebrow（这是真实的信息分组，不加装饰性编号）。
- **Dashboard：** 一级层级 = 一张主指标卡（大号 mono/tabular 数字），其余指标安静排列；
  变化量用 Verified/Rose pill。数字必须 mono + tabular（否则对不齐，运算感崩塌）。
- **Logs：** 时间戳 mono 化、severity 徽章用语义 token 精确化、行 hover = Paper。
- **表格通则：** 不用斑马纹 —— hairline 行分隔 + hover 即可；表头 eyebrow 小写间距体。
- **空状态：** 一句"这里还没有 X"+ 主行动按钮（EmptyState 组件已有，文案口径统一）。

### 4.3 Consent 授权页（产品最重要的界面 → "授权回执"）

```
   ┌────────────────────────────────────┐
   │  ◆ Fulla · issuer(acme.example)    │  ← 品牌行, mono issuer
   │                                    │
   │  Allow access?                     │  ← 大问题, Archivo
   │                                    │
   │  Acme Dashboard                    │  ← 客户端名（人声, 大）
   │  client_id: 7f3a…c21  [chip]       │  ← 机器声部
   │  ─────────────────────────────     │
   │  It will be able to:               │
   │   ✓ Verify your identity  openid   │  ← 人话在左, mono scope 在右
   │   ✓ Read your email       email    │
   │   …                                │
   │                                    │
   │  [ Deny ]        [ Allow access ]  │  ← 次要/实心, 批准=盖章按压
   │  ─────────────────────────────     │
   │  Signed in as you@x · session …    │  ← mono 微文案
   └────────────────────────────────────┘
```

同时修掉它现在 gray/indigo/渐变漂移的三处方言。

### 4.4 品牌标记（替换 "AF"）

**主方向：钥匙孔-宝匣记号。** Fulla 在北欧神话中是 Frigg 的侍女、宝匣（eski）与秘密
的看守者 —— "秘密的看守者"就是 IAM 的品牌故事。标记：几何钥匙孔置于圆角方形（squircle）
内，单色（Vault Ink 或 Steel Blue），16px 下可辨（favicon.svg 同源）。同时替换两个
`AppLogo.vue` 与 admin 登录页的 "AF" 文本块。
（备选方向："F/金库门弧"记号 —— 两段同心弧 + 竖缝。）

---

## 5. 实施路线图

> **工时口径**：本节的"天"级估算已被 `deliverables/frontend-visual-implementation-plan.md` 的逐阶段细估（合计 20-25h）取代，排期以实施方案为准。

**技术基石（P0 第一步，一切迁移的杠杆）：Tailwind 4 `@theme`。**
两个前端都已是 `@tailwindcss/vite` v4。把 token 写进 `@theme` 块后，Tailwind 自动
**同时生成工具类（`bg-brand-600`）与原生 CSS 变量** —— 死 token 复活，且不需要
tailwind.config 文件，颜色迁移变成可脚本化的类名替换。

```css
/* frontends/*/src/styles/design-tokens.css (改造示意) */
@theme {
  --color-brand-50..900: /* 252 色相 OKLCH ramp，数值沿用现有 token */;
  --color-neutral-50..900: /* 沿用 */;
  --font-sans: "DM Sans", ui-sans-serif, system-ui, sans-serif;
  --font-display: "Archivo Variable", var(--font-sans);
  --font-mono: "JetBrains Mono Variable", ui-monospace, monospace;
  --radius-*: 6px 10px 14px 20px; /* 控件/卡/大卡/容器 */
}
:root { --focus-ring: 0 0 0 3px oklch(46% .15 252 / .25); }
```

| 阶段 | 内容 | 交付判据 | 预估 |
|---|---|---|---|
| **P0 地基** | ① `@theme` 接线（两端口径一致）② @fontsource 三字体 ③ 颜色 codemod：`gray/zinc→neutral`、`indigo/sky/blue→brand`、`emerald→success`、`rose/red→error`、`amber→warning`（附档位映射表，~40 文件人审）④ Fulla 标记替换 "AF" ⑤ 三个 Layout 换皮（刻线激活态、hairline、ink 页脚） | `grep -rE "\b(gray\|zinc\|slate\|stone\|indigo\|sky\|blue\|emerald\|rose\|red\|amber)-[0-9]{2,3}" src` = 0；`.vue` 内 hex=0；两端口径 = 同一 @theme | 1.5-2 天 |
| **P1 组件** | ① `DData`/`DDataChip` 机器声部组件（两端口）② admin UI 套件按 token 重校（focus ring / error 边 / 表格行密度 / 徽章语义色）③ user 端补齐缺失套件（AppCard/Modal/Table/Badge/Select）—— 建议抽 `frontends/packages/ui` npm workspace，暂缓则用同步校验脚本兜底 | user 端不再有手写卡片/表格样式；focus 全部走 `--focus-ring` | 2-3 天 |
| **P2 门面** | ① user 登录/注册（金库门重构）② **Consent 回执重构** ③ admin 登录重构 ④ 空状态文案口径 | 三个信任表面全部新构图；Issuer 条可配置 | 2-3 天 |
| **P3 数据面** | ① Dashboard 主指标层级 ② Logs mono 化 ③ Users/Tokens/Applications 表格密度与 hover ④ DeviceApprove 巨型 mono 验证码 | 数字全 mono+tabular；表格通则落地 | 2-3 天 |
| **P4 暗色+动效** | ① `data-theme` 接线（token 覆盖已备好）：theme store + 切换入口（admin 头部 / user 菜单）+ 系统偏好默认 + localStorage ② 盖章按压微交互 ③ 全组件暗色回归 | 暗色下无"漏白"组件；reduced-motion 全过 | 1-2 天 |

**每阶段收尾跑一次全量前端测试**（实测口径：admin：tsc+build+17 e2e；user：build+10 e2e+vitest 5 文件）。

---

## 6. 风险与对策

| 风险 | 对策 |
|---|---|
| Tailwind 4 `@theme` + OKLCH 兼容性 | v4 原生 OKLCH-first，支持无虞；P0 先在一个页面验证 |
| codemod 档位映射错色 | 生成"旧类→新类"映射表逐项人审；diff 按页面走查 |
| E2E 选择器 | 96 处 `locator('input')`、164 处 `button:has-text` 等语义选择器不受影响；110 处类/结构选择器（如 `.fixed button`）在 P0-P1 避免重构对应容器结构，改动前先核对 |
| 共享 UI 包引入 workspace 复杂度 | 允许降级为"双副本 + 同步校验脚本"，但登记为技术债 |
| brand-500 在白底对比度不足 | `--color-brand` 绑 600 档（AA 通过），500 仅用于图形/大字 |
| 暗色回归面大 | P4 集中处理 + 按页面清单逐一走查，不随 P0-P3 零散开启 |

---

## 7. 验收清单

- [ ] 颜色：全库仅 neutral / brand / success / warning / error / info 六个来源，grep 归零灰/靛/天蓝杂色
- [ ] 字体：DM Sans + Archivo + JetBrains Mono 自托管加载，机器数据 100% mono+tabular
- [ ] 品牌："AF" 全部消失，Fulla 标记 + favicon 上线
- [ ] 信任表面：登录（×2）、Consent 回执、MFA 按新构图交付
- [ ] 暗色：`data-theme` 全链路可用
- [ ] 无障碍：AA 对比度、44px 目标、可见键盘焦点、reduced-motion（token 已内置）
- [ ] 测试：两端口全量构建 + E2E 绿
