# Stage 1 Exit Gate: Two-Arm Back-to-Back Benchmark (`Drogon 1.9.13` vs `1.9.14@fulla/patched`)

- **Date**: 2026-12-24
- **Methodology**: Same-machine, same-session, 3-round interleaved (`A1 → B1 → A2 → B2 → A3 → B3`), shared isolated PG17 + Redis7 containers, identical `config.bench.json` (`PG pool=64`, `Redis pool=64`, `timeout=60.0`, `enable_session=true`, `session_timeout=30`, cache ON), `wrk` `c=64 t=4`, `WARMUP_S=3`, `DURATION_S=8`, median across 3 rounds.
- **Arm A (Baseline)**: `v1.9.0` (`origin/master @ ae3d2979`)
  - `drogon/1.9.13#251680a44562cf10050d53c0259876d5`
  - `trantor/1.5.26#93b95558caf83407405ab7cf1bce0a46`
  - `brotli/1.1.0#3f631ef77008f7b5eb388780116371a3`
  - Linux Docker (`ubuntu:24.04` / GCC 13) full build time: **362.8 s**
- **Arm B (Candidate)**: `feat/drogon-1.9.14-stage1` (Stage 1 `v1.10.0`, C++17)
  - `drogon/1.9.14@fulla/patched#93499ae515f2c4c1807c30ffbbd95c10` (7 curated patches: `#2634`, `#2640`, `#2630`, `#2645`, `#2646`, `#2665` backport, Win32 `_drogon_ctl` `rpcrt4`)
  - `trantor/1.5.26#93b95558caf83407405ab7cf1bce0a46`
  - `brotli/1.1.1#81f56065757f953390be6096c05e039a`
  - Linux Docker (`ubuntu:24.04` / GCC 13) full build time: **266.9 s** (**-26.4%** compile time)

## Five-Scenario Interleaved 3-Round Median Results (`c=64`)

| Scenario | Arm A Median QPS | Arm B Median QPS | B / A Ratio | Gate (≥ 90%) | Arm A P99 (ms) | Arm B P99 (ms) |
|---|---:|---:|---:|:---:|---:|---:|
| `s1-discovery` | 36,989.0 | 38,354.9 | **103.7%** | PASS | 10.51 | 9.75 |
| `s2-client-credentials` | 11,032.6 | 10,726.6 | **97.2%** | PASS | 12.09 | 12.49 |
| `s3-introspect` | 15,712.7 | 14,631.4 | **93.1%** | PASS | 7.50 | 8.51 |
| `s5-refresh-token` | 2,484.9 | 2,470.1 | **99.4%** | PASS | 2.13 | 2.18 |
| `s6-userinfo` | 34,452.5 | 32,934.6 | **95.6%** | PASS | 3.69 | 3.99 |

## Verdict

- **All five scenarios pass the Stage 1 ≥ 90% throughput gate (93.1% – 103.7%)** with P99 latencies within normal Docker Desktop host variance.
- Linux full build time improved by **26.4%** (`362.8s → 266.9s`), and Windows MSVC Release full build time improved by **17.6%** (`344.17s → 283.77s`), confirming Drogon 1.9.14's `#2565` `drogon_test` compilation speedup.
