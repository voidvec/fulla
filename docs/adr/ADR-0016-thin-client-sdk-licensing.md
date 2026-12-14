---
adr: 0016
title: Thin Client SDKs under MIT — The Client Side of a Dual-Licensed Server Carries No Copyleft
date: 2026-12-14
status: Accepted
---

## Context

Fulla is dual-licensed. The server, the libraries and the embeddable C++ SDK
ship under AGPL-3.0, and a commercial license is offered for closed-source
integration and OEM redistribution that AGPL does not permit. What triggers
the commercial license is the embedding and the redistribution, never the act
of calling a running fulla server.

The three thin client SDKs (`clients/python`, `clients/go`, `clients/ts`) are
HTTP clients for that running server. Until this decision their licensing did
not line up:

| Directory | License file | Declared metadata | Published package |
|---|---|---|---|
| `clients/python` | MIT (since 2026-08-18) | `AGPL-3.0-only` in `pyproject.toml`, from 1.0.1 on | PyPI releases 1.0.1 to 1.7.1: MIT text inside, AGPL metadata |
| `clients/ts` | AGPL-3.0 | `AGPL-3.0-only` in `package.json` | npm 1.6.0: AGPL throughout |
| `clients/go` | none | none | no license file in any tagged version |

Two problems follow. The Python package contradicted itself, so a user could
not tell which license they had. And an AGPL client SDK makes every consumer
of the server weigh a copyleft question that the client did not need to raise:
an application that links the SDK in order to talk to fulla should not be in
the same position as one that embeds the server.

Every commit under these directories and under `examples/nextjs-demo` was made
by the maintainer or by Dependabot. The one external pull request so far
(#465) touched neither, and its author signed CLA v1.0, whose §2 grants the
maintainer the right to distribute contributions "under any license".

## Decision

1. The three thin client directories are licensed under MIT. `clients/python`
   keeps its MIT text and its metadata is corrected; `clients/ts` replaces the
   AGPL text with MIT; `clients/go` gets a LICENSE file.
2. `examples/nextjs-demo` is licensed under MIT as well. It exists to be
   copied into the reader's own application, and an AGPL sample would carry
   AGPL obligations into every copy.
3. The server, the libraries and the embeddable C++ SDK stay under AGPL-3.0.
   The commercial license and the CLA are unchanged.
4. `LICENSING.md` at the repository root maps each part of the tree to its
   license and states how already-published client packages are treated. The
   exception list of ADR-0015 follows this decision.

## Non-goals

- No change to the license of the server, the libraries or the C++ SDK.
- No per-file SPDX headers; that rollout stays with
  [ADR-0015](ADR-0015-spdx-license-headers.md).
- No change to `CLA.md`.

## Consequences

- A closed-source application can use the client SDKs and the demo without a
  commercial license. The commercial trigger is embedding the C++ SDK and OEM
  redistribution of the server.
- Package metadata, `THIRD-PARTY-NOTICES.md`, the READMEs and the commercial
  page state the same split.
- MIT cannot be revoked for code already published under it. That has been
  true for the Python package, whose license file was MIT from the start, and
  from this decision on it is true for the TypeScript and Go clients too.
- Packages published before the decision keep the license they were published
  with: npm 1.6.0 under AGPL-3.0-only, the earlier Go tags under the
  repository license. Users who need MIT there move to the next release.
