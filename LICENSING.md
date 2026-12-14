# Licensing

Which license applies to which part of this repository. This file states facts
and points to the license texts; it is not legal advice.

## License overview

| Part of the repository | License | License text |
|---|---|---|
| Server, libraries, tests, tools, scripts, frontends, website, benchmarks, every example except `examples/nextjs-demo`, and the embeddable C++ SDK | AGPL-3.0 | [LICENSE](LICENSE) |
| Thin client SDKs: [`clients/python`](clients/python), [`clients/go`](clients/go), [`clients/ts`](clients/ts) | MIT | [Python](clients/python/LICENSE) · [Go](clients/go/LICENSE) · [TypeScript](clients/ts/LICENSE) |
| [`examples/nextjs-demo`](examples/nextjs-demo) | MIT | [LICENSE](examples/nextjs-demo/LICENSE) |

Release v1.0.0 was published under MIT in its entirety.

Third-party software that ships in release artifacts keeps its own licenses;
see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The decision to license
the thin clients under MIT is recorded in
[ADR-0016](docs/adr/ADR-0016-thin-client-sdk-licensing.md).

## Published client packages

- **Python** (`fulla-oauth2` on PyPI): release 1.0.0 declares MIT and ships
  the MIT text. Releases 1.0.1 to 1.7.1 (twelve releases) declare
  `AGPL-3.0-only` in their metadata, while the `LICENSE` file inside each
  package is the MIT text. Those releases are provided under MIT; the metadata
  was wrong.
- **TypeScript** (`fulla-oauth2` on npm): version 1.6.0 was published under
  AGPL-3.0-only, and its metadata and license text agree. MIT applies from the
  next published version.
- **Go** (`github.com/voidvec/fulla/clients/go`): the tags up to
  `clients/go/v1.7.1` carry no license file and are covered by the
  repository's AGPL-3.0 license. MIT applies from the next tag.

## When a commercial license applies

A commercial license is for embedding the C++ SDK in a closed-source product,
and for redistributing fulla or parts of it on terms AGPL-3.0 does not permit.
Using the thin client SDKs or the Next.js demo to talk to a running fulla
server never requires one.

## How to inquire

Commercial inquiries are private: use the email address on
[fulla.dev/commercial](https://fulla.dev/commercial).

## Contributions

Contributions are accepted under [CLA.md](CLA.md) (v1.0). Contributors keep the
copyright of their work.

## Disclaimer

This document is for informational purposes only and is not legal advice.
