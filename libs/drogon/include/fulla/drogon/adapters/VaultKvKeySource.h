#pragma once

#include <fulla/oauth2/jwk/IKeyRotationSource.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fulla::drogon::adapters
{

struct VaultHttpRequest
{
    std::string method;  // "GET" or "POST"
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    long timeoutSeconds = 5;
    bool verifyTls = true;
};

struct VaultHttpResponse
{
    long statusCode = 0;
    std::string body;
    std::string transportError;
};

using VaultHttpTransport = std::function<VaultHttpResponse(const VaultHttpRequest &)>;

struct VaultKvKeySourceConfig
{
    std::string addr;                      // e.g. "https://vault.internal:8200"
    std::string approleMount = "approle";  // auth/<mount>/login
    std::string kvMount = "secret";        // <kv_mount>/data/<secret_path>
    std::string secretPath;                // e.g. "fulla/oidc/signing-keys"
    std::string vaultNamespace;            // optional X-Vault-Namespace
    std::string roleId;                    // supplied via env/secret; never logged
    std::string secretId;                  // supplied via env/secret file; never logged
    long timeoutSeconds = 5;
    bool verifyTls = true;
    bool allowInsecureHttp = false;        // dev/test only; production requires https://
};

/**
 * @brief HashiCorp Vault AppRole + KV v2 keyset rotation source (P3-6 K2).
 *
 * Authenticates via AppRole (`POST /v1/auth/<mount>/login`), caches the
 * client token strictly in memory, renews before 70% of lease_duration
 * (`POST /v1/auth/token/renew-self`), and fetches versioned RSA PEM keysets
 * from KV v2 (`GET /v1/<kv_mount>/data/<secret_path>`).
 *
 * Scope boundary: reads exportable RSA PEMs from KV v2; does NOT implement
 * Vault Transit or cloud KMS remote signing.
 */
class VaultKvKeySource : public fulla::oauth2::IKeyRotationSource
{
  public:
    VaultKvKeySource(
      VaultKvKeySourceConfig config,
      VaultHttpTransport transport = nullptr,
      std::function<int64_t()> clockFn = nullptr
    );

    std::optional<fulla::oauth2::KeySetSnapshot> fetchSnapshot(std::string &errorOut) override;

  private:
    bool ensureAuthenticated(std::string &errorOut);
    bool loginAppRole(std::string &errorOut);
    bool renewToken(std::string &errorOut);

    static VaultHttpResponse defaultCurlTransport(const VaultHttpRequest &req);

    VaultKvKeySourceConfig config_;
    VaultHttpTransport transport_;
    std::function<int64_t()> clockFn_;

    mutable std::mutex authMutex_;
    std::string clientToken_;
    int64_t tokenAcquiredAt_ = 0;
    int64_t tokenLeaseDuration_ = 0;
    bool tokenRenewable_ = false;
};

}  // namespace fulla::drogon::adapters
