#include <fulla/common/config/ConfigManager.h>
#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/common/utils/SocialAuthConfig.h>
#include <set>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <algorithm>
#include <unordered_map>
#include <map>
#include <filesystem>
#include <mutex>

namespace fulla::common::config
{

// .env file contents (loaded once) — wrapped in function to guarantee
// construction-on-first-use (avoids static init order fiasco, see P5 bugfix).
static std::unordered_map<std::string, std::string> &getDotEnvVars()
{
    static std::unordered_map<std::string, std::string> instance;
    return instance;
}

// Loaded exactly once. Request threads reach loadDotEnv() as well (the error
// handler reads its switch through this module), so the one-time load is
// guarded instead of relying on an unsynchronized flag.
static std::once_flag dotEnvLoadOnce_;

/**
 * @brief Load .env file into memory
 * Searches for .env in current directory and parent directories.
 * Format: KEY=VALUE (one per line, # comments, empty lines ignored)
 */
static void loadDotEnvOnce()
{
    // Search paths for .env file
    std::vector<std::string> searchPaths = {
      ".env",
      "../.env",
      "../../.env",
    };

    std::string envPath;
    for (const auto &path : searchPaths)
    {
        if (std::filesystem::exists(path))
        {
            envPath = path;
            break;
        }
    }

    if (envPath.empty())
        return;

    std::ifstream file(envPath);
    if (!file.is_open())
        return;

    std::cout << "Loading .env file: " << std::filesystem::absolute(envPath).string() << std::endl;

    std::string line;
    while (std::getline(file, line))
    {
        // Trim whitespace
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.erase(line.begin());
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            line.pop_back();

        // Skip empty lines and comments
        if (line.empty() || line[0] == '#')
            continue;

        // Parse KEY=VALUE
        auto eqPos = line.find('=');
        if (eqPos == std::string::npos)
            continue;

        std::string key = line.substr(0, eqPos);
        std::string value = line.substr(eqPos + 1);

        // Trim key
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();

        // Trim value (remove surrounding quotes if present)
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
            value.erase(value.begin());
        if (
          value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                (value.front() == '\'' && value.back() == '\''))
        )
        {
            value = value.substr(1, value.size() - 2);
        }

        if (!key.empty())
        {
            getDotEnvVars()[key] = value;
        }
    }

    if (!getDotEnvVars().empty())
    {
        std::cout << "Loaded " << getDotEnvVars().size() << " variables from .env file"
                  << std::endl;
    }
}

/**
 * @brief Get environment variable value
 * Priority: .env file > system environment variable
 */
static const char *getEnvValue(const char *name)
{
    // Priority 1: .env file
    auto it = getDotEnvVars().find(name);
    if (it != getDotEnvVars().end() && !it->second.empty())
    {
        return it->second.c_str();
    }

    // Priority 2: system environment variable
    return std::getenv(name);
}

static void loadDotEnv()
{
    std::call_once(dotEnvLoadOnce_, loadDotEnvOnce);
}

// Warnings already emitted for .env keys (one report per key). Request
// threads can reach the accessors below concurrently (ErrorContext reads its
// switch through getProcessEnv), hence the mutex.
static std::mutex &dotEnvReportMutex()
{
    static std::mutex instance;
    return instance;
}

static std::set<std::string> &dotEnvWarningsEmitted()
{
    static std::set<std::string> instance;
    return instance;
}

// Emit `what` for `key` at most once per process.
static void warnDotEnvOnce(const std::string &key, const std::string &what)
{
    std::lock_guard<std::mutex> lock(dotEnvReportMutex());
    if (dotEnvWarningsEmitted().insert(key).second)
    {
        std::cerr << "[ConfigManager] WARNING: " << what << std::endl;
    }
}

bool ConfigManager::load(const std::string &configPath, Json::Value &config)
{
    std::ifstream configFile(configPath);
    if (!configFile.is_open())
    {
        std::cerr << "Config file not found: " << configPath << std::endl;
        return false;
    }

    Json::CharReaderBuilder builder;
    std::string errs;
    if (!Json::parseFromStream(builder, configFile, &config, &errs))
    {
        std::cerr << "Failed to parse config file: " << errs << std::endl;
        return false;
    }

    // Load .env file first (before applying overrides)
    loadDotEnv();

    // Apply environment variable overrides (.env takes priority over system env)
    applyEnvOverrides(config, FULLA_ENV_OVERRIDES);

    return true;
}

void ConfigManager::applyEnvOverrides(Json::Value &config, const std::vector<EnvOverride> &rules)
{
    std::unordered_map<std::string, size_t> ruleCounts;
    for (const auto &rule : rules)
    {
        ++ruleCounts[rule.configPath];
    }
    std::unordered_map<std::string, bool> appliedAlias;

    for (const auto &rule : rules)
    {
        const char *envValue = getEnvValue(rule.envVar);
        if (envValue)
        {
            // Duplicate paths are canonical-name/deprecated-alias pairs. The
            // first non-empty value wins; an empty alias must not erase either
            // the canonical value or the configured baseline.
            if (ruleCounts[rule.configPath] > 1)
            {
                if (envValue[0] == '\0' || appliedAlias[rule.configPath])
                    continue;
                appliedAlias[rule.configPath] = true;
            }

            Json::Value *ptr = getJsonPointer(config, rule.configPath);
            if (ptr)
            {
                if (rule.isNumeric)
                {
                    *ptr = parseInt(envValue);
                }
                else if (rule.isStringList)
                {
                    // Split comma-separated string into a JSON array of trimmed strings.
                    Json::Value arrayValue(Json::arrayValue);
                    std::stringstream ss(envValue);
                    std::string token;
                    while (std::getline(ss, token, ','))
                    {
                        auto start = token.find_first_not_of(" \t");
                        auto end = token.find_last_not_of(" \t");
                        if (start != std::string::npos)
                        {
                            arrayValue.append(token.substr(start, end - start + 1));
                        }
                    }
                    *ptr = arrayValue;
                }
                else
                {
                    *ptr = envValue;
                }
            }
            else
            {
                // getJsonPointer never creates the path, so a rule whose key
                // this config file does not carry is a no-op. It used to be
                // a SILENT one: the operator had set the variable for a
                // reason and nothing said that it had not landed. Report it
                // (the name and path only, never the value).
                std::cerr << "[ConfigManager] WARNING: " << rule.envVar
                          << " is set but the config has no '"
                          << rule.configPath
                          << "' key; the override was not applied"
                          << std::endl;
            }
        }
    }
}

Json::Value *ConfigManager::getJsonPointer(Json::Value &root, const std::string &path)
{
    std::vector<std::string> parts;
    std::stringstream ss(path);
    std::string part;

    while (std::getline(ss, part, '.'))
    {
        parts.push_back(part);
    }

    Json::Value *current = &root;
    for (const auto &p : parts)
    {
        if (current->isNull())
        {
            return nullptr;
        }

        // Check if it's an array index
        if (!p.empty() && std::all_of(p.begin(), p.end(), ::isdigit))
        {
            if (!current->isArray())
            {
                return nullptr;
            }
            size_t index = std::stoul(p);
            if (index >= current->size())
            {
                return nullptr;
            }
            current = &((*current)[static_cast<int>(index)]);
        }
        // Named-element lookup in an object array. Supports two spellings:
        //   "[name=OAuth2Plugin]"            — filter the current array
        //   "plugins[name=OAuth2Plugin]"     — first access member "plugins",
        //                                       then filter the resulting array.
        // Decouples override paths from plugin ordering, which differs per config
        // file (Hodor/AccessLogger are inserted in some configs but not others).
        //
        // LIMITATION: the path is split on '.' before this branch runs, so the
        // filter value must not contain '.'. Current plugin names (OAuth2Plugin,
        // Hodor, PromExporter) are safe; a future namespaced name like
        // "drogon.plugin.Foo" would need the tokenizer to ignore '.' inside [].
        else if (p.size() > 2 && p.back() == ']')
        {
            std::string member;
            std::string body = p;
            auto lb = body.find('[');
            if (lb == std::string::npos)
            {
                return nullptr;
            }
            member = body.substr(0, lb);
            body = body.substr(lb + 1, body.size() - lb - 2);  // strip [ and ]

            auto eq = body.find('=');
            if (eq == std::string::npos)
            {
                return nullptr;
            }
            std::string key = body.substr(0, eq);
            std::string val = body.substr(eq + 1);

            Json::Value *arr = current;
            if (!member.empty())
            {
                if (!current->isObject() || !current->isMember(member))
                {
                    return nullptr;
                }
                arr = &((*current)[member]);
            }
            if (!arr->isArray())
            {
                return nullptr;
            }
            bool found = false;
            for (auto &elem : *arr)
            {
                if (
                  elem.isObject() && elem.isMember(key) && elem[key].isString() &&
                  elem[key].asString() == val
                )
                {
                    current = &elem;
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                return nullptr;
            }
        }
        else
        {
            if (!current->isObject() || !current->isMember(p))
            {
                return nullptr;
            }
            current = &((*current)[p]);
        }
    }

    return current;
}

int ConfigManager::parseInt(const std::string &str)
{
    try
    {
        return std::stoi(str);
    }
    catch (...)
    {
        return 0;
    }
}

bool ConfigManager::validate(const Json::Value &config, std::string &errorMessage)
{
    // Check db_clients section exists and is an array
    if (!config.isMember("db_clients") || !config["db_clients"].isArray())
    {
        errorMessage = "Missing or invalid 'db_clients' configuration";
        return false;
    }

    // Check redis_clients section exists and is an array
    if (!config.isMember("redis_clients") || !config["redis_clients"].isArray())
    {
        errorMessage = "Missing or invalid 'redis_clients' configuration";
        return false;
    }

    // Validate port ranges if db_clients is not empty
    if (config["db_clients"].size() > 0 && config["db_clients"][0].isMember("port"))
    {
        int port = config["db_clients"][0]["port"].asInt();
        if (port < 1 || port > 65535)
        {
            errorMessage = "Database port out of range (1-65535)";
            return false;
        }
    }

    // Validate port ranges if redis_clients is not empty
    if (config["redis_clients"].size() > 0 && config["redis_clients"][0].isMember("port"))
    {
        int port = config["redis_clients"][0]["port"].asInt();
        if (port < 1 || port > 65535)
        {
            errorMessage = "Redis port out of range (1-65535)";
            return false;
        }
    }

    // P3-5 H1: validate DB / Redis connection pool lower bound globally (>= 1);
    // the strict upper cap (<= 64 per replica) is enforced in HA mode below so
    // single-node benchmark pools above 64 remain valid.
    if (
      config["db_clients"].size() > 0 &&
      config["db_clients"][0].isMember("number_of_connections")
    )
    {
        const int poolSize = config["db_clients"][0]["number_of_connections"].asInt();
        if (poolSize < 1)
        {
            errorMessage = "DB connection pool size must be >= 1; check FULLA_DB_POOL_SIZE";
            return false;
        }
    }
    if (
      config["redis_clients"].size() > 0 &&
      config["redis_clients"][0].isMember("number_of_connections")
    )
    {
        const int poolSize = config["redis_clients"][0]["number_of_connections"].asInt();
        if (poolSize < 1)
        {
            errorMessage = "Redis connection pool size must be >= 1; check FULLA_REDIS_POOL_SIZE";
            return false;
        }
    }

    // #382: Drogon <= 1.9.14 registers no loop-quit guard for its session
    // CacheMap when session_timeout == 0 (the noWheels_ branch), so
    // ~CacheMap() calls loop_->invalidateTimer() on an already-destroyed
    // trantor::EventLoop during static teardown (UB on shutdown). A zero
    // timeout also means sessions never expire. Reject the combination.
    if (config.isMember("app") && config["app"].isObject())
    {
        // NOTE: read the member explicitly (not Value::get) -- the get()
        // overloads return Json::Value here and its truthiness is "non-null",
        // which would treat an explicit `false` as enabled.
        const Json::Value &appConfig = config["app"];
        const bool sessionsEnabled =
          appConfig.isMember("enable_session") && appConfig["enable_session"].asBool();
        const Json::Int64 sessionTimeout =
          appConfig.isMember("session_timeout") ? appConfig["session_timeout"].asInt64() : 0;
        if (sessionsEnabled && sessionTimeout <= 0)
        {
            errorMessage =
              "app.session_timeout must be > 0 when app.enable_session is true "
              "(0 triggers a Drogon <= 1.9.14 shutdown crash and never expires sessions)";
            return false;
        }
    }

    // Production-mode validation
    const char *env = getEnvValue("FULLA_ENV");
    bool isProd = (env && std::string(env) == "production");

    // Validate configured browser callbacks before any event loop starts.
    const auto &custom = config["custom_config"];
    const auto &external = custom["external_auth"];
    std::set<std::pair<std::string, std::string>> socialCallbacks;
    for (const std::string provider : {"github", "google", "wechat"})
    {
        const auto &providerConfig = external[provider];
        const bool domestic = provider == "wechat";
        const bool tierEnabled = external["tiers"].get(domestic ? "domestic" : "international", true).asBool();
        const auto client = providerConfig.get(domestic ? "appid" : "client_id", "").asString();
        const auto secret = providerConfig.get(domestic ? "secret" : "client_secret", "").asString();
        if (!tierEnabled || !utils::socialCredentialConfigured(client) || !utils::socialCredentialConfigured(secret))
            continue;
        try
        {
            const auto callback = utils::socialOriginAndPath(utils::socialRedirectUri(custom, provider));
            if (!socialCallbacks.insert(callback).second || (isProd && callback.first.rfind("https://", 0) != 0))
            {
                errorMessage = "Enabled social providers require distinct callback paths and production HTTPS";
                return false;
            }
        }
        catch (const std::exception &)
        {
            errorMessage = "Invalid social provider redirect URI";
            return false;
        }
    }

    if (isProd)
    {
        // Issuer must be HTTPS in production
        std::string issuer;
        if (
          config.isMember("custom_config") && config["custom_config"].isMember("metadata") &&
          config["custom_config"]["metadata"].isMember("issuer")
        )
        {
            issuer = config["custom_config"]["metadata"]["issuer"].asString();
        }
        if (issuer.empty() || issuer.find("https://") != 0)
        {
            errorMessage =
              "Production requires HTTPS issuer (set custom_config.metadata.issuer "
              "or FULLA_ISSUER env var to https://...)";
            return false;
        }

        // DB password must not be default
        if (config["db_clients"].size() > 0)
        {
            std::string dbPass = config["db_clients"][0].get("passwd", "").asString();
            if (dbPass.empty() || dbPass == "123456" || dbPass == "password")
            {
                errorMessage =
                  "Production requires non-default database password "
                  "(set FULLA_DB_PASSWORD env var)";
                return false;
            }
        }

        // Redis password must not be default
        if (config["redis_clients"].size() > 0)
        {
            std::string redisPass = config["redis_clients"][0].get("passwd", "").asString();
            if (redisPass == "123456" || redisPass == "password")
            {
                errorMessage =
                  "Production requires non-default Redis password "
                  "(set FULLA_REDIS_PASSWORD env var)";
                return false;
            }
        }

        // #102: a real signing-key source MUST exist in production. Without
        // one, JwkManager falls back to a per-boot ephemeral key: every
        // restart invalidates all tokens and the JWKS kid resolves to nothing,
        // with no operator-visible failure. NOTE: these two env reads go
        // through getProcessEnv() (NOT the .env-aware getEnv) to match
        // exactly what JwkManager::init() sees -- a key supplied only via
        // .env must not pass here and fail (or silently degrade) later.
        {
            const char *keyEnv = getProcessEnv("FULLA_SIGNING_KEY");
            const char *keyPathEnv = getProcessEnv("FULLA_JWT_KEY_PATH");
            std::string configKeyPath;
            std::string configKeystoreDir;
            if (config.isMember("plugins") && config["plugins"].isArray())
            {
                for (const auto &plugin : config["plugins"])
                {
                    if (plugin.get("name", "").asString() != "OAuth2Plugin" ||
                        !plugin.isMember("config"))
                        continue;
                    const Json::Value &pluginConfig = plugin["config"];
                    // The plugin hands config["oidc"] to JwkManager::init, so
                    // signing_key_path lives under "oidc".
                    if (pluginConfig.isMember("oidc"))
                    {
                        configKeyPath =
                          pluginConfig["oidc"].get("signing_key_path", "").asString();
                        // #110-B: the keystore directory is a complete key
                        // source on its own (rotation deployments use nothing
                        // else) -- count it for the production key check.
                        configKeystoreDir =
                          pluginConfig["oidc"].get("signing_keystore_dir", "").asString();
                    }

                    // #102 (memory-storage scope): config-declared clients
                    // with default/empty secrets. In postgres mode the client
                    // registry lives in the DB and OAuth2Plugin scans it at
                    // startup instead -- both paths fail closed.
                    if (pluginConfig.isMember("clients") && pluginConfig["clients"].isObject())
                    {
                        for (const std::string &clientName :
                             pluginConfig["clients"].getMemberNames())
                        {
                            const Json::Value &client = pluginConfig["clients"][clientName];
                            if (client.get("client_type", "").asString() == "PUBLIC")
                                continue;  // PKCE public clients do not use the secret
                            const std::string secret = client.get("secret", "").asString();
                            if (secret.empty() || secret == "123456" || secret == "password")
                            {
                                errorMessage =
                                  "Production requires a non-default secret for config client "
                                  "'" +
                                  clientName +
                                  "' (plugins.OAuth2Plugin.config.clients)";
                                return false;
                            }
                        }
                    }
                }
            }
            const bool hasEnvKey = keyEnv && std::strlen(keyEnv) > 0;
            const bool hasEnvPath = keyPathEnv && std::strlen(keyPathEnv) > 0;
            if (!hasEnvKey && !hasEnvPath && configKeyPath.empty() && configKeystoreDir.empty())
            {
                errorMessage =
                  "Production requires a real signing key: set FULLA_SIGNING_KEY, "
                  "FULLA_JWT_KEY_PATH, plugins.OAuth2Plugin.config.oidc."
                  "signing_key_path, or plugins.OAuth2Plugin.config.oidc."
                  "signing_keystore_dir (the ephemeral dev key is rejected in production; "
                  "FULLA_SIGNING_KEY and FULLA_JWT_KEY_PATH must be real environment "
                  "variables, a .env file is not read for them)";
                return false;
            }
        }
    }

    // P3-5 H1: explicit HA mode fail-closed configuration gate.
    // Checks pure configuration invariants (no live socket/file probes so the
    // Helm pre-install/pre-upgrade `--migrate-only` Job sharing the same
    // ConfigMap still passes cleanly).
    {
        auto isTruthy = [](const char *v) -> bool {
            if (!v || *v == '\0')
                return false;
            std::string s(v);
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return s == "true" || s == "1" || s == "yes";
        };
        const bool haFromEnv = isTruthy(getEnvValue("FULLA_HA_MODE"));
        const bool haFromCfg = config.isMember("custom_config") &&
                               config["custom_config"].isObject() &&
                               config["custom_config"].isMember("ha") &&
                               config["custom_config"]["ha"].isObject() &&
                               config["custom_config"]["ha"].isMember("enabled") &&
                               config["custom_config"]["ha"]["enabled"].isBool() &&
                               config["custom_config"]["ha"]["enabled"].asBool();
        if (haFromEnv || haFromCfg)
        {
            // 0. Enforce per-replica pool cap (<= 64) in HA mode to prevent
            // HPA scale-out from exhausting PostgreSQL / Redis connections.
            if (
              config["db_clients"].size() > 0 &&
              config["db_clients"][0].isMember("number_of_connections") &&
              config["db_clients"][0]["number_of_connections"].asInt() > 64
            )
            {
                errorMessage =
                  "HA mode caps DB connection pool size at 64 per replica; check FULLA_DB_POOL_SIZE";
                return false;
            }
            if (
              config["redis_clients"].size() > 0 &&
              config["redis_clients"][0].isMember("number_of_connections") &&
              config["redis_clients"][0]["number_of_connections"].asInt() > 64
            )
            {
                errorMessage =
                  "HA mode caps Redis connection pool size at 64 per replica; check FULLA_REDIS_POOL_SIZE";
                return false;
            }

            // 1. Storage must be PostgreSQL (never in-memory; OAuth2Plugin defaults
            // omitted storage_type to "memory", so match that fail-closed default here).
            std::string storageType = "memory";
            std::string cfgKeyPath;
            std::string cfgKeystoreDir;
            if (config.isMember("plugins") && config["plugins"].isArray())
            {
                for (const auto &plugin : config["plugins"])
                {
                    if (plugin.get("name", "").asString() != "OAuth2Plugin" ||
                        !plugin.isMember("config"))
                        continue;
                    const auto &pcfg = plugin["config"];
                    if (pcfg.isMember("storage_type") && pcfg["storage_type"].isString())
                        storageType = pcfg["storage_type"].asString();
                    if (pcfg.isMember("oidc") && pcfg["oidc"].isObject())
                    {
                        cfgKeyPath = pcfg["oidc"].get("signing_key_path", "").asString();
                        cfgKeystoreDir = pcfg["oidc"].get("signing_keystore_dir", "").asString();
                    }
                }
            }
            if (storageType != "postgres")
            {
                errorMessage =
                  "HA mode (FULLA_HA_MODE=true) requires PostgreSQL storage_type, got '" +
                  storageType + "'";
                return false;
            }
            if (!config.isMember("db_clients") || config["db_clients"].empty() ||
                config["db_clients"][0].get("host", "").asString().empty())
            {
                errorMessage = "HA mode requires a configured PostgreSQL db_client host";
                return false;
            }

            // 2. Redis client must be configured for shared cache/sessions/state.
            bool hasDefaultRedis = false;
            if (config.isMember("redis_clients") && config["redis_clients"].isArray())
            {
                for (const auto &rc : config["redis_clients"])
                {
                    if (
                      rc.get("name", "default").asString() == "default" &&
                      !rc.get("host", "").asString().empty()
                    )
                    {
                        hasDefaultRedis = true;
                        break;
                    }
                }
            }
            if (!hasDefaultRedis)
            {
                errorMessage = "HA mode requires a configured default Redis client host";
                return false;
            }

            // 3. Both ISessionStore and shared auth state backend must explicitly use Redis.
            std::string sessionStore;
            if (
              config.isMember("custom_config") && config["custom_config"].isMember("session") &&
              config["custom_config"]["session"].isObject() &&
              config["custom_config"]["session"].isMember("store") &&
              config["custom_config"]["session"]["store"].isString()
            )
            {
                sessionStore = config["custom_config"]["session"]["store"].asString();
            }
            if (const char *envSession = getEnvValue("FULLA_SESSION_STORE");
                envSession && *envSession != '\0')
            {
                sessionStore = envSession;
            }
            if (sessionStore != "redis")
            {
                errorMessage =
                  "HA mode requires FULLA_SESSION_STORE=redis (or custom_config.session.store=redis)";
                return false;
            }

            std::string sharedBackend;
            if (
              config.isMember("custom_config") &&
              config["custom_config"].isMember("shared_state") &&
              config["custom_config"]["shared_state"].isObject() &&
              config["custom_config"]["shared_state"].isMember("backend") &&
              config["custom_config"]["shared_state"]["backend"].isString()
            )
            {
                sharedBackend = config["custom_config"]["shared_state"]["backend"].asString();
            }
            if (const char *envShared = getEnvValue("FULLA_SHARED_STATE_BACKEND");
                envShared && *envShared != '\0')
            {
                sharedBackend = envShared;
            }
            if (sharedBackend != "redis")
            {
                errorMessage =
                  "HA mode requires FULLA_SHARED_STATE_BACKEND=redis "
                  "(or custom_config.shared_state.backend=redis)";
                return false;
            }

            // Per-feature shared-state overrides take precedence over the global
            // selector in IdentityAssembly::resolveSharedStateBackend; verify
            // none of the four stores is pinned back to memory in HA mode.
            struct FeatureOverride
            {
                const char *envKey;
                const char *cfgKey;
            };
            constexpr FeatureOverride kFeatureOverrides[] = {
              {"FULLA_RATE_LIMIT_BACKEND", "rate_limit"},
              {"FULLA_CONSENT_CHALLENGE_BACKEND", "consent"},
              {"FULLA_SESSION_STATE_BACKEND", "session"},
              {"FULLA_WEBAUTHN_CHALLENGE_BACKEND", "webauthn"},
            };
            for (const auto &ov : kFeatureOverrides)
            {
                std::string resolved = sharedBackend;
                if (
                  config.isMember("custom_config") &&
                  config["custom_config"].isMember("shared_state") &&
                  config["custom_config"]["shared_state"].isObject() &&
                  config["custom_config"]["shared_state"].isMember(ov.cfgKey) &&
                  config["custom_config"]["shared_state"][ov.cfgKey].isString() &&
                  !config["custom_config"]["shared_state"][ov.cfgKey].asString().empty()
                )
                {
                    resolved = config["custom_config"]["shared_state"][ov.cfgKey].asString();
                }
                if (const char *envVal = getEnvValue(ov.envKey); envVal && *envVal != '\0')
                {
                    resolved = envVal;
                }
                if (resolved != "redis")
                {
                    errorMessage = std::string("HA mode requires ") + ov.envKey +
                                   " (custom_config.shared_state." + ov.cfgKey +
                                   ") to resolve to 'redis', got '" + resolved + "'";
                    return false;
                }
            }

            // 4. Shared persistent signing key must be declared (no per-pod ephemeral keys).
            const char *keyEnv = getProcessEnv("FULLA_SIGNING_KEY");
            const char *keyPathEnv = getProcessEnv("FULLA_JWT_KEY_PATH");
            const bool hasKey = (keyEnv && std::strlen(keyEnv) > 0) ||
                                (keyPathEnv && std::strlen(keyPathEnv) > 0) ||
                                !cfgKeyPath.empty() || !cfgKeystoreDir.empty();
            if (!hasKey)
            {
                errorMessage =
                  "HA mode requires a shared persistent signing key "
                  "(FULLA_JWT_KEY_PATH, FULLA_SIGNING_KEY, or oidc.signing_key_path)";
                return false;
            }

            // 5. Concurrent pod auto-migration is forbidden in multi-replica HA.
            // Use getProcessEnv to match MigrationRunner.cc:105 (ignores .env).
            if (isTruthy(getProcessEnv("FULLA_AUTO_MIGRATE")))
            {
                errorMessage =
                  "HA mode forbids FULLA_AUTO_MIGRATE=true; run migrations via the dedicated "
                  "migration Job (fulla-server --migrate-only)";
                return false;
            }
        }
    }

    // Compliance key fail-closed validation (P3-8 / F-06): if an operator
    // explicitly sets FULLA_DATA_ENCRYPTION_KEYS or FULLA_EMAIL_BLIND_INDEX_KEY,
    // reject malformed keys or mismatched active kid at startup instead of
    // silently degrading to plaintext storage / disabled blind indexing.
    if (const char *rawKeys = getProcessEnv("FULLA_DATA_ENCRYPTION_KEYS");
        rawKeys && *rawKeys != '\0')
    {
        std::map<std::string, std::string> hexKeys;
        std::string firstKid;
        std::string remaining(rawKeys);
        size_t pos = 0;
        while (pos <= remaining.size())
        {
            const size_t comma = remaining.find(',', pos);
            std::string entry = comma == std::string::npos ? remaining.substr(pos)
                                                           : remaining.substr(pos, comma - pos);
            while (!entry.empty() && (entry.front() == ' ' || entry.front() == '\t'))
                entry.erase(entry.begin());
            while (!entry.empty() && (entry.back() == ' ' || entry.back() == '\t'))
                entry.pop_back();
            if (!entry.empty())
            {
                const size_t colon = entry.find(':');
                if (colon == std::string::npos || colon == 0 || colon + 1 >= entry.size())
                {
                    errorMessage =
                      "Invalid FULLA_DATA_ENCRYPTION_KEYS entry (expected '<kid>:<64-hex>')";
                    return false;
                }
                std::string kid = entry.substr(0, colon);
                std::string hex = entry.substr(colon + 1);
                if (firstKid.empty())
                    firstKid = kid;
                hexKeys[std::move(kid)] = std::move(hex);
            }
            if (comma == std::string::npos)
                break;
            pos = comma + 1;
        }
        std::string activeKid = firstKid;
        if (const char *envActive = getProcessEnv("FULLA_DATA_ENCRYPTION_ACTIVE_KID");
            envActive && *envActive != '\0')
        {
            activeKid = envActive;
        }
        if (hexKeys.empty() ||
            !fulla::common::crypto::AesGcmDataEncryptor::fromHexKeys(activeKid, hexKeys))
        {
            errorMessage =
              "Invalid FULLA_DATA_ENCRYPTION_KEYS or FULLA_DATA_ENCRYPTION_ACTIVE_KID "
              "(each key must be 64 hex chars and active kid must exist in the ring)";
            return false;
        }
    }
    if (const char *rawBlindKey = getProcessEnv("FULLA_EMAIL_BLIND_INDEX_KEY");
        rawBlindKey && *rawBlindKey != '\0')
    {
        if (!fulla::common::crypto::decodeHexKey32(rawBlindKey).has_value())
        {
            errorMessage =
              "Invalid FULLA_EMAIL_BLIND_INDEX_KEY (expected exactly 64 hex characters)";
            return false;
        }
    }

    return true;
}

const char *ConfigManager::getEnv(const char *name)
{
    loadDotEnv();
    const char *value = getEnvValue(name);

    // FULLA_ENV is the security switch (production turns the strict
    // validations on). .env wins over the process environment, and every
    // reader settles on the same value now -- so a disagreement between the
    // two is worth a report: the winning value must not come as a surprise.
    if (std::strcmp(name, "FULLA_ENV") == 0)
    {
        const char *fromProcess = std::getenv(name);
        if (value && fromProcess && std::strcmp(value, fromProcess) != 0)
        {
            std::string message = name;
            message += " differs between .env ('";
            message += value;
            message += "') and the process environment ('";
            message += fromProcess;
            message += "'); the .env value applies to every reader";
            warnDotEnvOnce(std::string("mismatch:") + name, message);
        }
    }
    return value;
}

const char *ConfigManager::getProcessEnv(const char *name)
{
    loadDotEnv();
    // A value that only sits in .env is invisible to the getenv() below. It
    // used to be ignored without a trace; say so, once per key.
    const auto &dotEnvVars = getDotEnvVars();
    auto it = dotEnvVars.find(name);
    if (it != dotEnvVars.end() && !it->second.empty())
    {
        warnDotEnvOnce(
          std::string("ignored:") + name,
          std::string(name) +
            " is set in .env but is read from the process environment only; "
            "export it as a real environment variable (the .env value is "
            "ignored)");
    }
    return std::getenv(name);
}

std::vector<std::pair<std::string, std::string>> ConfigManager::getDotEnvForTesting()
{
    loadDotEnv();
    const auto &dotEnvVars = getDotEnvVars();
    return {dotEnvVars.begin(), dotEnvVars.end()};
}

void ConfigManager::setDotEnvForTesting(
  const std::vector<std::pair<std::string, std::string>> &entries)
{
    loadDotEnv();
    auto &dotEnvVars = getDotEnvVars();
    dotEnvVars.clear();
    for (const auto &entry : entries)
    {
        dotEnvVars[entry.first] = entry.second;
    }
}

}  // namespace fulla::common::config
