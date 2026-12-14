---
adr: 0015
title: SPDX License Headers — Machine-Readable First-Party Identification, Design Before Bulk Application
date: 2026-12-08
status: Proposed
---

## Context

Fulla is dual-licensed by policy: AGPL-3.0 for the open-source distribution and
a separate commercial license offered for closed-source use (see `CLA.md` at
the repo root). Today this claim exists only in prose — `LICENSE`,
`THIRD-PARTY-NOTICES.md`, README — while **zero** of the tracked source files
carry a `SPDX-License-Identifier`. Automated consumers of the tree (FOSSA,
ScanCode, clearlydefined, GitHub's license detection, future acquirers'
compliance review) classify per file and currently have nothing
machine-readable to read.

Audited 2026-12-08, the tracked tree holds approximately:

| Area | Files | Notes |
|---|---|---|
| C/C++ (`*.cc/*.h/*.hh/*.hpp`) | 782 | of which **70 are generated ORM models** under `libs/storage-postgres/src/models/` — hand-editing is forbidden (AGENTS.md `orm-models` rule) |
| Frontend (`*.vue/*.ts/*.tsx/*.js`) | 233 | both apps + website config |
| Scripts/tools (`*.sh/*.py/*.mjs/*.ps1`) | ~540 | `scripts/`, `tools/`, `benchmarks/` drivers |
| Client SDKs, first-party sources | ~5 | `clients/*/src` non-generated |
| Client SDKs, generated | ~430 | OpenAPI-generator output, regenerated, drift-gated |

Two hard constraints shape the design: generated trees must not be hand-edited
(ORM models by project rule; SDK clients because `clients-sdk.yml` fails on any
generated-tree drift), and the Windows CI leg compiles with `-DFULLA_WERROR=ON`
where non-ASCII comments trigger codepage diagnostics (C4819 locally) — header
lines must be ASCII only.

## Decision

This ADR fixes the **design**; bulk application is explicitly future work
(§ Rollout). When implemented, it will be applied as specified here.

1. **Identifier value**: `SPDX-License-Identifier: AGPL-3.0-or-later` for
   first-party AGPL sources. Rationale: the shipped LICENSE is the AGPL-3.0
   text whose §14 lets recipients choose later versions, and the CLA grants
   the Maintainer rights under AGPL "v3 or later" among others.
   **Open decision for the maintainer before rollout**: `AGPL-3.0-or-later`
   (recommended — maximum downstream compatibility, matches §14 default) vs
   `AGPL-3.0-only` (restricts recipients, tighter control of future license
   migrations). This ADR does not settle it; the rollout PR must.
2. **Exceptions**: the thin client directories `clients/python/**`,
   `clients/go/**` and `clients/ts/**` are MIT since
   [ADR-0016](ADR-0016-thin-client-sdk-licensing.md), so their first-party
   sources carry the `MIT` identifier. (Amended 2026-12-14: this item
   previously excepted `clients/python` alone and listed `clients/ts` as
   AGPL.)
3. **Header format** — minimal and REUSE-parseable:
   - required line: `SPDX-License-Identifier: <id>` as the first comment
     line of the file; after the shebang where one exists (`*.sh`, `*.py`).
   - optional second line: `SPDX-FileCopyrightText: <year> Fulla
     contributors` — project-level attribution only, never per-contributor
     lists (avoids per-PR churn).
   - comment syntax per file type: `//` (C/C++, TS, JS, mjs), `#` (shell,
     Python, PowerShell). `.vue` files: inside the first `<script>` block
     (`<!-- ... -->` at the top of `<template>` only for script-less SFCs).
4. **Coverage matrix**:
   - **Apply**: all C/C++ outside `**/models/**`; all frontend sources;
     scripts/tools (`*.sh/*.py/*.mjs/*.ps1` under `scripts/`, `tools/`,
     `benchmarks/`, `tests/` drivers); first-party client sources (identifier
     per directory, see 2).
   - **Skip (exempt)**: generated ORM models (`**/models/**`) until the
     generator template emits headers — they are derivative of the AGPL
     schema anyway; generated SDK trees (`clients/*/src/**/generated/`) until
     the generator's license-header option is adopted; Markdown/docs/website;
     YAML/JSON/TOML/config files; `.github/workflows/`; CMake files (deferred
     — low value, large churn).
   - Exemptions are **explicit allowlist entries** in the CI script, so a new
     generated tree fails the check until it is classified (fail-closed, not
     silently ignored).
5. **CI enforcement**: `scripts/check-spdx-headers.sh`, wired into
   `ci.yml` `static-checks` (the source-only job, no compilation cost):
   walk `git ls-files`, apply the coverage matrix, verify the identifier
   line position per file type (shebang-aware), fail with the missing-file
   list. ASCII-only + LF are inherent (the script reads tracked bytes).
6. **Rollout** (future, in order): (a) maintainer picks or-later vs only;
   (b) idempotent bulk-adder script preserving shebangs and line endings,
   applied as four separate PRs — server/libs/tests, frontends,
   scripts/tools/benchmarks, clients; (c) generated-tree exemption list
   merged first so the adder skips them; (d) the CI check lands last, then
   is flipped from advisory to gate. One optional
   `.git-blame-ignore-revs` entry per bulk commit keeps `git blame` usable.
7. **Relationship to THIRD-PARTY-NOTICES.md**: identifiers assert first-party
   licensing only. Third-party material must never receive an AGPL
   identifier; it belongs in the notices file with its own license stated.

## Non-goals

- No license change: AGPL remains the project license; nothing here touches
  the commercial licensing offer or the CLA.
- No REUSE.toml / FSFE REUSE tooling adoption now — the chosen header format
  stays REUSE-parseable so adopting the tooling later is additive.
- No per-contributor copyright lines, no CMake/build-file headers in v1, no
  headers in generated trees (exempted, revisited with the generators).

## Consequences

- License scanners classify every first-party file correctly; the
  dual-licensing story becomes verifiable per file instead of per README.
- CI gains one source-only check (seconds); the bulk application churns
  ~1000 files exactly once, one commit per area.
- Generated trees stay clean (no hand edits, no drift-gate violations); their
  headers arrive only through the generator templates or remain permanently
  exempted with a recorded rationale.
