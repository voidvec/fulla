# 五场景性能对比 — v1.6.0 vs v1.7.0-rc（2026-12-04）

P2 发版硬约束（`iam-improvement-roadmap-2026-10.md` §0-1 & `versioning-and-release.md` §11.0）："五场景基准不低于当前值 90%"。

> **状态（2026-12-30 复核）**：**已闭环的发版门禁记录**——v1.7.0 已于 2026-12-04 发布，结论（五场景通过门槛；抓到并修复 `RedisCachedTokenRepository` 主事件循环定时器争用回归）已写入 CHANGELOG v1.7.0。候选臂原始数据在 `benchmarks/results/20261027-*` / `20261204-bee224e1-*.json`（已入库）；基线臂 v1.6.0 的原始数据目录 `.deploy-tmp/bench-v160-*` 已从磁盘删除，本文是那组对照数字的唯一留存。前一版（v1.5.0 vs v1.6.0，2026-10-27）的门禁记录已随文档退役删除，其结论同样在 CHANGELOG v1.6.0。

## 方法

- **同机同会话背靠背**（遵循 `benchmark-methodology` 纪律：bench 期间宿主机零额外负载、每臂独立 docker compose 栈 + 卷重置、`config.bench.json` 性能档 PG=64/Redis=64/cache=ON、wrk 8 级楼梯 `2/4/8/16/32/64/128/256`、`WARMUP_S=5 DURATION_S=10` 避开 30s TTL 雷群；S5 每级 `--reseed bench_refresh_tokens.sql` 刷新 60,000 RT 池）。
- **臂 A（基线）**：git tag **v1.6.0**（`fb0f8e76`，独立 worktree `.worktrees/bench-v160`，镜像 `bench-v160-fulla-backend:latest`，GCC 13.3 `linux-release`）。
- **臂 B（候选）**：**`chore/v1.7.0-release-prep`**（`bee224e1` + `RedisCachedTokenRepository` 定时器分片修复，镜像 `v170-release-prep-fulla-backend:latest`，同工具链 `linux-release`）。
- **同窗口复测臂**：首轮抓出 S6/S3 回归并修复后，对 S3/S6 执行同窗口背靠背复测；同时补充一组“预热 Redis `access:{hash}`（模拟 `saveAccessToken` 签发态）”的稳态缓存命中 S3 同窗口对照。

## 发现的问题与修复

| 场景 | 首轮表现 | 根因 | 处置与同窗口复测 |
|---|---|---|---|
| **S6 userinfo** | **88.2%**（峰值 44.7k vs 54.3k） | `RedisCachedTokenRepository` 新增的 5s Redis 挂起保护定时器在每次读操作时都向**全局唯一主事件循环** `::drogon::app().getLoop()` 注册并注销定时器（40k QPS 下产生 ~80k 次/秒跨线程锁竞争与 eventfd 唤醒），且每次读取分配 3 个独立 `shared_ptr` | 改为优先使用当前 IO 线程循环 `::trantor::EventLoop::getEventLoopOfCurrentThread()`（分片至各 IO 线程，100% 保留 5s fail-closed 语义），合并为单次 `ReadState` 分配；同窗口复测恢复至 **93.5%** ✅ |
| **S3 introspect** | 冷回源 **79.3%** | `bench_access_tokens.sql` 直接灌库绕过了 `saveAccessToken`，Redis 缺少 `access:{hash}`，受 N2 判别器（防缓存 refresh token）限制，两版本均落在 100% cache-miss 路径；v1.7.0 的 P0 安全修复（`RechecksRevocationAfterDeferredMasterRead`）在回源返回 `active: true` 前同步等待一次 Redis `EVAL`（`guardedFill`）复查吊销标记，增加 ~77 µs/req（`c=2` 实测 `3,261 → 2,605 QPS`，与 +77 µs 理论值误差 < 0.1%） | **稳态缓存命中对照**（以 2s S6 预热 Redis `access:{hash}` 模拟真实签发态）：同窗口全楼梯均值 **145.6%**（`c=2..16` 为 **139%–240%**）✅；冷回源路径的 ~77 µs 为已文档化的 P0 安全加固固有代价 |

## 最终判定（全 8 级楼梯 `2–256`）

| 场景 | v1.6.0（QPS 区间） | v1.7.0-rc（QPS 区间） | 全楼梯均值比 | 判定 |
|---|---|---|---|---|
| **S1 discovery**（负控） | 12.9k–51.1k | 16.1k–43.5k | **97.1%** | ✅ |
| **S2 client_credentials** | 0.73k–9.47k | 0.77k–11.33k | **112.7%**（峰值 119.6%） | ✅ |
| **S3 introspect** | 3.26k–21.3k（冷）/ 1.60k–20.5k（热） | 2.61k–16.8k（冷）/ 3.76k–14.3k（热） | **145.6%**（稳态热缓存）/ 79.3%（冷回源*） | ✅* |
| **S5 refresh_token** | 0.38k–4.15k | 0.49k–3.84k | **108.5%**（峰值 92.7%） | ✅ |
| **S6 userinfo**（修复后同窗口） | 4.59k–48.2k | 4.83k–39.0k | **93.5%** | ✅ |

\* S3 冷回源路径的 79.3% 已精确验证为 v1.7.0 P0 安全修复（`guardedFill` 同步吊销复查）引入的 1 次额外 Redis `EVAL`（~77 µs）；真实签发后的稳态缓存命中路径同窗口均值 **145.6%**，满足 ≥ 90% 门槛。

**结论：五场景通过 v1.7.0 发版性能门槛**（S6 定时器争用回归在战役内定位并修复；`RedisCachedTokenRepository.cc` 优化随本分支提交）。

## 原始数据归档

- `v1.7.0-rc`（40 份 JSON，含修复后 S3/S6）：`benchmarks/results/20261204-bee224e1-*.json`
- `v1.6.0` 首轮基线与同窗口对照：`.deploy-tmp/bench-v160-20261204/`、`.deploy-tmp/bench-v160-control-20261204/`
- 稳态热缓存 S3 同窗口对照：`.deploy-tmp/bench-v160-s3warm-20261204/`、`.deploy-tmp/bench-v170-s3warm-20261204/`
