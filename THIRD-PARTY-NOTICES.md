# Third-Party Notices

How third-party material relates to this repository and to distributed Fulla
artifacts. Read together with [LICENSING.md](LICENSING.md) (which part of the
tree carries which license), [LICENSE](LICENSE) (AGPL-3.0), the
[CLA](CLA.md), and the design record for machine-readable license
identification ([ADR-0015](docs/adr/ADR-0015-spdx-license-headers.md)).

## 1. Source repository

Everything tracked in this repository is **first-party**:

| Tree | License |
|---|---|
| server, libraries, tests, tools, scripts, frontends, website, benchmarks drivers, every example except `examples/nextjs-demo` | [AGPL-3.0](LICENSE) |
| `clients/python`, `clients/go`, `clients/ts` (the thin client SDKs) | MIT — [Python](clients/python/LICENSE), [Go](clients/go/LICENSE), [TypeScript](clients/ts/LICENSE) |
| `examples/nextjs-demo` | [MIT](examples/nextjs-demo/LICENSE) |

No third-party copyrighted material is vendored into the source tree. This
claim was audited on 2026-12-08 (tracked files only): there are no vendored
libraries, no third-party fonts or logos, no git submodules, and no copied
third-party source files. Two near-misses, for the record:

- `examples/third-party-host/` — an example **about** consuming the SDK from
  a third-party application; the example code itself is first-party.
- `benchmarks/competitors/` — first-party driver scripts and wrk scenarios
  only. The competitor products (Keycloak, Ory/Hydra, ...) run as **unmodified
  container images pulled at runtime**; this project never distributes them.

If you ever vendor a third-party file, list it in this section with its
license and provenance **and** include the required license notice before the
change is merged.

## 2. Distributed artifacts

Release artifacts bundle third-party open-source software under that
software's own licenses:

- **Container images** (backend, user frontend, admin) — OS base images and
  compiled C++ dependencies resolved from `conan.lock` (Drogon and its
  dependency tree, OpenSSL, libpq, ...).
- **npm package** (`fulla-oauth2`) and **web frontends** — dependencies
  resolved from `package-lock.json`.
- **SDK archives / PyPI package** — build- and runtime-resolved dependencies.

The authoritative, version-exact lists are the dependency manifests checked
into this repository (`conan.lock`, `package-lock.json`) **plus the per-image
SPDX SBOMs that `release.yml` generates with syft and attaches to every
GitHub Release** — use the SBOM of the release you received for attribution.

Product names and marks of dependencies or of the competitor products named
in `benchmarks/` belong to their respective owners; Fulla is not affiliated
with them.

## 3. Maintenance rules

1. Vendoring anything third-party into the tree requires a §1 entry (license,
   provenance, notice) in the same PR — reviewers should treat an unlisted
   vendored file as a defect.
2. `scripts/cla/export-signatures.sh`-style tooling must stay first-party;
   do not add third-party snippets to scripts without a §1 entry.
3. The release pipeline regenerates SBOMs on every release; if you add a
   dependency, verify it has a license compatible with redistribution under
   AGPL-3.0 **and** with the separate commercial licensing offered for the
   project (see the CLA's dual-licensing preamble) before it enters
   `conanfile.py` / `package.json`.
