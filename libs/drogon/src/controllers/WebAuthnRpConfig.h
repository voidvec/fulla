// libs/drogon/src/controllers/WebAuthnRpConfig.h
//
// #586: the pure config predicate behind the WebAuthn BEGIN fail-closed
// guard. The finish stage already rejects every ceremony while the origin
// allowlist is empty (WebAuthnService rpOrigins_), so serving options with
// an empty rp.id only hands the client an unusable challenge that fails
// later in the browser. Both begin endpoints (register/authenticate) call
// this before minting a challenge and answer WEBAUTHN_NOT_CONFIGURED while
// the RP is unconfigured.
//
// Header-only (inline, std+jsoncpp only) so the unit suite can pin the
// truth table without a running Drogon app. Reads the SAME custom-config
// keys IdentityAssembly feeds into WebAuthnService (env overrides included
// — the config is resolved before request handling).
//
// NOT a public header (lives under src/): internal to the drogon adapter
// layer + its unit test.

#pragma once

#include <json/json.h>
#include <string>

namespace fulla::drogon
{

/**
 * @brief True iff the WebAuthn RP is configured well enough for a begin
 *        ceremony to be usable (#586).
 *
 * Rules:
 *  - no `webauthn` section at all -> false (#142: passkeys stay disabled);
 *  - `rp_id` present but EMPTY -> false (the audited v1.9.0 prod shape:
 *    W3C WebAuthn L2 §5.4 — an empty rp.id is an invalid effective domain,
 *    not an omitted one);
 *  - `rp_id` MISSING -> the documented "localhost" default applies (same
 *    default as the option builders and IdentityAssembly), so only the
 *    origins gate decides;
 *  - `rp_origins` must be an array carrying at least one NON-EMPTY STRING
 *    entry: IdentityAssembly filters non-string entries out, so an array of
 *    only empties/non-strings would construct an empty origin allowlist and
 *    every finish would be rejected (Codex P2 on PR #589 — an unusable
 *    allowlist must fail begin just like a missing one).
 */
inline bool webAuthnRpConfigured(const Json::Value &customConfig)
{
    if (!customConfig.isMember("webauthn"))
        return false;
    const auto &wa = customConfig["webauthn"];
    const std::string rpId =
      wa.isMember("rp_id") ? wa["rp_id"].asString() : std::string("localhost");
    if (rpId.empty())
        return false;
    if (!wa.isMember("rp_origins") || !wa["rp_origins"].isArray())
        return false;
    for (const auto &origin : wa["rp_origins"])
    {
        if (origin.isString() && !origin.asString().empty())
            return true;
    }
    return false;
}

}  // namespace fulla::drogon
