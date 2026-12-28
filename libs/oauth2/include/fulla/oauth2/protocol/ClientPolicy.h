// libs/oauth2/include/fulla/oauth2/protocol/ClientPolicy.h
//
// #577 (PR #596 review P1): the client_type / token_endpoint_auth_method
// invariant shared by EVERY client-registration surface — the admin API
// (ClientManagementService) and Dynamic Client Registration
// (ClientRegistrationService) — expressed ONCE in the domain layer.
// libs/drogon is the adapter layer and must not own business rules
// (libs/drogon/AGENTS.md boundary); duplicated adapter-side copies drifted
// once already (DCR enforced the pairing, admin create minted lifecycle-less
// secrets for PUBLIC clients).
//
// Header-only inline predicates (std only) so both adapters and the unit
// suite can pin the truth table.

#pragma once

#include <string>

namespace fulla::oauth2::protocol
{

/**
 * @brief True iff the auth method consumes a client_secret.
 *
 * client_secret_basic / client_secret_post authenticate with the shared
 * secret; "none" sends nothing; "private_key_jwt" authenticates with a
 * client_assertion (a secret is NOT consumed and must not be minted).
 */
inline bool clientAuthMethodConsumesSecret(const std::string &method)
{
    return method == "client_secret_basic" || method == "client_secret_post";
}

/**
 * @brief True iff a PUBLIC client may declare this auth method.
 *
 * A PUBLIC client cannot keep a secret (RFC 6749 §2.1: no credentials —
 * PKCE is the proof), so its only valid token-endpoint auth method is
 * "none".
 */
inline bool publicClientMayUseAuthMethod(const std::string &method)
{
    return method == "none";
}

}  // namespace fulla::oauth2::protocol
