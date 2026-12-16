#include <fulla/drogon/adapters/VaultKvKeySource.h>
#include <fulla/oauth2/jwk/KeyRotationPolicy.h>

#include <curl/curl.h>
#include <json/json.h>

#include <chrono>
#include <sstream>

namespace fulla::drogon::adapters
{

namespace
{

int64_t defaultNowEpoch()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch()
    )
      .count();
}

std::string trimTrailingSlash(std::string s)
{
    while (!s.empty() && s.back() == '/')
        s.pop_back();
    return s;
}

std::string trimSlashes(std::string s)
{
    while (!s.empty() && s.front() == '/')
        s.erase(s.begin());
    while (!s.empty() && s.back() == '/')
        s.pop_back();
    return s;
}

bool parseJson(const std::string &raw, Json::Value &out)
{
    Json::CharReaderBuilder builder;
    std::string errs;
    std::istringstream iss(raw);
    return Json::parseFromStream(builder, iss, &out, &errs) && out.isObject();
}

size_t curlWriteCallback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *buf = static_cast<std::string *>(userdata);
    const size_t total = size * nmemb;
    // Bound response size to 2 MiB to prevent memory exhaustion on bad endpoints.
    if (buf->size() + total > 2 * 1024 * 1024)
        return 0;
    buf->append(ptr, total);
    return total;
}

}  // namespace

VaultKvKeySource::VaultKvKeySource(
  VaultKvKeySourceConfig config,
  VaultHttpTransport transport,
  std::function<int64_t()> clockFn
)
    : config_(std::move(config)),
      transport_(transport ? std::move(transport) : defaultCurlTransport),
      clockFn_(clockFn ? std::move(clockFn) : defaultNowEpoch)
{
    config_.addr = trimTrailingSlash(config_.addr);
    config_.approleMount = trimSlashes(config_.approleMount);
    config_.kvMount = trimSlashes(config_.kvMount);
    config_.secretPath = trimSlashes(config_.secretPath);
    if (config_.timeoutSeconds <= 0)
        config_.timeoutSeconds = 5;
}

VaultHttpResponse VaultKvKeySource::defaultCurlTransport(const VaultHttpRequest &req)
{
    VaultHttpResponse resp;
    CURL *curl = curl_easy_init();
    if (!curl)
    {
        resp.transportError = "curl_easy_init failed";
        return resp;
    }

    struct curl_slist *headerList = nullptr;
    for (const auto &[k, v] : req.headers)
    {
        headerList = curl_slist_append(headerList, (k + ": " + v).c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, req.timeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, req.timeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, req.verifyTls ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, req.verifyTls ? 2L : 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);

    if (req.method == "POST")
    {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.body.size()));
    }

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK)
    {
        resp.transportError = curl_easy_strerror(rc);
    }
    else
    {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.statusCode);
    }

    if (headerList)
        curl_slist_free_all(headerList);
    curl_easy_cleanup(curl);
    return resp;
}

bool VaultKvKeySource::loginAppRole(std::string &errorOut)
{
    if (config_.roleId.empty() || config_.secretId.empty())
    {
        errorOut = "Vault AppRole role_id and secret_id are required";
        return false;
    }

    Json::Value payload(Json::objectValue);
    payload["role_id"] = config_.roleId;
    payload["secret_id"] = config_.secretId;
    Json::StreamWriterBuilder sw;
    sw["indentation"] = "";

    VaultHttpRequest req;
    req.method = "POST";
    req.url = config_.addr + "/v1/auth/" + config_.approleMount + "/login";
    req.headers.emplace_back("Content-Type", "application/json");
    if (!config_.vaultNamespace.empty())
        req.headers.emplace_back("X-Vault-Namespace", config_.vaultNamespace);
    req.body = Json::writeString(sw, payload);
    req.timeoutSeconds = config_.timeoutSeconds;
    req.verifyTls = config_.verifyTls;

    const auto resp = transport_(req);
    if (!resp.transportError.empty())
    {
        errorOut = "Vault AppRole login transport error: " + resp.transportError;
        return false;
    }
    if (resp.statusCode != 200)
    {
        errorOut = "Vault AppRole login rejected with HTTP " + std::to_string(resp.statusCode);
        return false;
    }

    Json::Value root;
    if (!parseJson(resp.body, root) || !root.isMember("auth") || !root["auth"].isObject())
    {
        errorOut = "Vault AppRole login returned malformed JSON";
        return false;
    }
    const auto &auth = root["auth"];
    if (!auth.isMember("client_token") || !auth["client_token"].isString() ||
        auth["client_token"].asString().empty())
    {
        errorOut = "Vault AppRole login response missing string client_token";
        return false;
    }
    if (auth.isMember("lease_duration") && !auth["lease_duration"].isInt64())
    {
        errorOut = "Vault AppRole login response has non-integer lease_duration";
        return false;
    }
    if (auth.isMember("renewable") && !auth["renewable"].isBool())
    {
        errorOut = "Vault AppRole login response has non-boolean renewable flag";
        return false;
    }

    clientToken_ = auth["client_token"].asString();
    tokenAcquiredAt_ = clockFn_();
    tokenLeaseDuration_ = auth.isMember("lease_duration") ? auth["lease_duration"].asInt64() : 0;
    tokenRenewable_ = auth.isMember("renewable") ? auth["renewable"].asBool() : false;
    return true;
}

bool VaultKvKeySource::renewToken(std::string &errorOut)
{
    VaultHttpRequest req;
    req.method = "POST";
    req.url = config_.addr + "/v1/auth/token/renew-self";
    req.headers.emplace_back("X-Vault-Token", clientToken_);
    req.headers.emplace_back("Content-Type", "application/json");
    if (!config_.vaultNamespace.empty())
        req.headers.emplace_back("X-Vault-Namespace", config_.vaultNamespace);
    req.body = "{}";
    req.timeoutSeconds = config_.timeoutSeconds;
    req.verifyTls = config_.verifyTls;

    const auto resp = transport_(req);
    if (!resp.transportError.empty() || resp.statusCode != 200)
    {
        errorOut = "Vault token renew-self failed";
        return false;
    }
    Json::Value root;
    if (!parseJson(resp.body, root) || !root.isMember("auth") || !root["auth"].isObject())
    {
        errorOut = "Vault token renew-self returned malformed JSON";
        return false;
    }
    const auto &authObj = root["auth"];
    if (authObj.isMember("lease_duration") && !authObj["lease_duration"].isInt64())
    {
        errorOut = "Vault token renew-self returned non-integer lease_duration";
        return false;
    }
    if (authObj.isMember("renewable") && !authObj["renewable"].isBool())
    {
        errorOut = "Vault token renew-self returned non-boolean renewable flag";
        return false;
    }
    tokenAcquiredAt_ = clockFn_();
    tokenLeaseDuration_ =
      authObj.isMember("lease_duration") ? authObj["lease_duration"].asInt64() : 0;
    tokenRenewable_ = authObj.isMember("renewable") ? authObj["renewable"].asBool() : false;
    return true;
}

bool VaultKvKeySource::ensureAuthenticated(std::string &errorOut)
{
    if (clientToken_.empty())
        return loginAppRole(errorOut);

    if (tokenLeaseDuration_ > 0)
    {
        const int64_t elapsed = clockFn_() - tokenAcquiredAt_;
        const int64_t renewThreshold = (tokenLeaseDuration_ * 7) / 10;
        if (elapsed >= renewThreshold)
        {
            std::string renewErr;
            if (tokenRenewable_ && renewToken(renewErr))
                return true;
            // Fallback to fresh AppRole login if lease expired or non-renewable.
            clientToken_.clear();
            return loginAppRole(errorOut);
        }
    }
    return true;
}

std::optional<fulla::oauth2::KeySetSnapshot> VaultKvKeySource::fetchSnapshot(std::string &errorOut)
{
    std::lock_guard<std::mutex> lock(authMutex_);

    if (config_.addr.empty() || config_.secretPath.empty())
    {
        errorOut = "Vault addr and secret_path are required";
        return std::nullopt;
    }
    const bool isHttps = config_.addr.rfind("https://", 0) == 0;
    const bool isHttp = config_.addr.rfind("http://", 0) == 0;
    if (!isHttps && !(config_.allowInsecureHttp && isHttp))
    {
        errorOut = "Vault addr must use https:// (set allow_insecure_http=true for dev/test only)";
        return std::nullopt;
    }

    if (!ensureAuthenticated(errorOut))
        return std::nullopt;

    auto doFetch = [&]() {
        VaultHttpRequest req;
        req.method = "GET";
        req.url = config_.addr + "/v1/" + config_.kvMount + "/data/" + config_.secretPath;
        req.headers.emplace_back("X-Vault-Token", clientToken_);
        if (!config_.vaultNamespace.empty())
            req.headers.emplace_back("X-Vault-Namespace", config_.vaultNamespace);
        req.timeoutSeconds = config_.timeoutSeconds;
        req.verifyTls = config_.verifyTls;
        return transport_(req);
    };

    auto resp = doFetch();
    // If Vault revoked or expired our token out-of-band (403), re-login once.
    if (resp.transportError.empty() && resp.statusCode == 403)
    {
        clientToken_.clear();
        if (!loginAppRole(errorOut))
            return std::nullopt;
        resp = doFetch();
    }

    if (!resp.transportError.empty())
    {
        errorOut = "Vault KV v2 fetch transport error: " + resp.transportError;
        return std::nullopt;
    }
    if (resp.statusCode != 200)
    {
        errorOut = "Vault KV v2 fetch rejected with HTTP " + std::to_string(resp.statusCode);
        return std::nullopt;
    }

    Json::Value root;
    if (!parseJson(resp.body, root) || !root.isMember("data") || !root["data"].isObject())
    {
        errorOut = "Vault KV v2 response missing outer data object";
        return std::nullopt;
    }
    const auto &outer = root["data"];
    if (!outer.isMember("data") || !outer["data"].isObject())
    {
        errorOut = "Vault KV v2 response missing inner data object";
        return std::nullopt;
    }
    const auto &secret = outer["data"];
    uint64_t version = 0;
    if (outer.isMember("metadata") && outer["metadata"].isObject() &&
        outer["metadata"].isMember("version") && outer["metadata"]["version"].isUInt64())
    {
        version = outer["metadata"]["version"].asUInt64();
    }

    if (!secret.isMember("active_kid") || !secret["active_kid"].isString() ||
        secret["active_kid"].asString().empty() || !secret.isMember("keys") ||
        !secret["keys"].isObject())
    {
        errorOut = "Vault KV v2 secret must contain non-empty string active_kid and keys object";
        return std::nullopt;
    }
    const std::string activeKid = secret["active_kid"].asString();

    fulla::oauth2::KeySetSnapshot snap;
    snap.generation = version;
    snap.activeKid = activeKid;
    snap.fetchedAtEpoch = clockFn_();

    for (const auto &kid : secret["keys"].getMemberNames())
    {
        const auto &entry = secret["keys"][kid];
        fulla::oauth2::RotationKeyMaterial mat;
        mat.kid = kid;
        if (entry.isString())
        {
            mat.pem = entry.asString();
            mat.state = (kid == activeKid) ? fulla::oauth2::KeyLifecycleState::Active
                                           : fulla::oauth2::KeyLifecycleState::Published;
        }
        else if (entry.isObject())
        {
            if (!entry.isMember("pem") || !entry["pem"].isString())
            {
                errorOut = "Vault KV v2 key entry '" + kid + "' missing string 'pem'";
                return std::nullopt;
            }
            mat.pem = entry["pem"].asString();
            if (entry.isMember("state"))
            {
                if (!entry["state"].isString())
                {
                    errorOut = "Vault KV v2 key entry '" + kid + "' has non-string 'state'";
                    return std::nullopt;
                }
                const std::string stateStr = entry["state"].asString();
                if (stateStr.empty())
                {
                    mat.state = (kid == activeKid) ? fulla::oauth2::KeyLifecycleState::Active
                                                   : fulla::oauth2::KeyLifecycleState::Published;
                }
                else
                {
                    auto parsed = fulla::oauth2::parseKeyLifecycleStateStrict(stateStr);
                    if (!parsed.has_value())
                    {
                        errorOut = "Vault KV v2 key entry '" + kid +
                                   "' has unknown lifecycle state '" + stateStr + "'";
                        return std::nullopt;
                    }
                    mat.state = *parsed;
                }
            }
            else
            {
                mat.state = (kid == activeKid) ? fulla::oauth2::KeyLifecycleState::Active
                                               : fulla::oauth2::KeyLifecycleState::Published;
            }
        }
        else
        {
            errorOut = "Vault KV v2 key entry for '" + kid + "' has invalid JSON type";
            return std::nullopt;
        }
        snap.keys.push_back(std::move(mat));
    }

    return snap;
}

}  // namespace fulla::drogon::adapters
