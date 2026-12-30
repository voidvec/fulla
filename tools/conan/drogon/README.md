# Local Patched Drogon Recipe (`drogon/1.9.14@fulla/patched`)

This directory contains Fulla's local Conan recipe for **Drogon v1.9.14**, derived
from Conan Center Index `drogon/1.9.14#0a12011ef04ae4f26d8d605cde3864a5`, with
five curated upstream master backports applied cleanly on top of the `v1.9.14`
release tag (per `drogon-upgrade-roadmap` DR-1.1 / H-2):

| Patch | Upstream Commit / PR | Purpose |
|---|---|---|
| `0000-2634-spdlog-without-submodule.patch` | `ac6ee40` / `#2634` | CCI native build patch (`USE_SPDLOG` without submodule) |
| `0001-2640-callback-awaiter-by-value.patch` | `50746249` / `#2640` | Return `CallbackAwaiter` result by value (prevents coroutine UAF) |
| `0002-2630-cve-2023-26137-26138.patch` | `3c068bd8` / `#2630` | Fix CVE-2023-26137 / CVE-2023-26138 header/cookie CRLF injection |
| `0003-2645-crlf-injection-hardening.patch` | `045e02e8` / `#2645` | Harden status line, content-type, redirect serialization against CR/LF |
| `0004-2646-content-length-decimal.patch` | `20f689e6` / `#2646` | Validate `Content-Length` as complete decimal |
| `0005-2665-http-framing-backport.patch` | `57116128` / `#2665` | Backport RFC 9112 HTTP request/response framing hardening (no `#2659` dependency) |
| `0006-win32-drogon-ctl-rpcrt4.patch` | Local portability fix | Link `_drogon_ctl` with `ws2_32`/`rpcrt4` on Windows static builds (`with_boost=False`) |
| `0007-session-manager-shutdown-null-deref.patch` | Local bugfix | Guard `sessionMapPtr_` in `SessionManager::changeSessionId()` timer callback against null deref during `~SessionManager()` (`sessionMapPtr_.reset()`) |
| `0008-transaction-keep-alive-during-exec-new-task.patch` | Local bugfix (upstream issue pending) | Keep `TransactionImpl` alive via `thisPtr_` in `execNewTask()` until `idleCb_()` runs after `PgConnection` prepared-statement `DEALLOCATE` eviction (prevents premature `COMMIT` racing with `DEALLOCATE` and poisoning pooled PG connections) |

## Usage

Export the recipe into your local Conan cache before running `conan install`:

```bash
conan export tools/conan/drogon
```

## Retirement Condition

Once upstream `drogonframework/drogon` tags a stable release (e.g. `v1.9.15`)
containing all five fixes and Conan Center publishes it, switch `conanfile.py`
back to the official Conan Center reference and remove this directory.
