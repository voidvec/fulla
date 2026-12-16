#include <fulla/oauth2/jwk/FileKeystoreRotationSource.h>
#include <fulla/oauth2/jwk/JwkManager.h>
#include <fulla/oauth2/jwk/KeyRotationCoordinator.h>
#include <fulla/oauth2/jwk/KeyRotationPolicy.h>

#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fulla::oauth2
{
namespace
{

std::string generateTestRsaPem()
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    EXPECT_NE(ctx, nullptr);
    EVP_PKEY *pkey = nullptr;
    EXPECT_GT(EVP_PKEY_keygen_init(ctx), 0);
    EXPECT_GT(EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048), 0);
    EXPECT_GT(EVP_PKEY_keygen(ctx, &pkey), 0);
    EVP_PKEY_CTX_free(ctx);

    BIO *bio = BIO_new(BIO_s_mem());
    EXPECT_NE(bio, nullptr);
    EXPECT_GT(PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr), 0);
    char *data = nullptr;
    long len = BIO_get_mem_data(bio, &data);
    std::string pem(data, static_cast<size_t>(len));
    BIO_free(bio);
    EVP_PKEY_free(pkey);
    return pem;
}

Json::Value makeTestClaims(int64_t now)
{
    Json::Value c;
    c["iss"] = "https://auth.example.test";
    c["sub"] = "user-123";
    c["aud"] = "client-abc";
    c["iat"] = static_cast<Json::Int64>(now);
    c["exp"] = static_cast<Json::Int64>(now + 600);
    return c;
}

class FakeRotationSource : public IKeyRotationSource
{
  public:
    std::optional<KeySetSnapshot> nextSnapshot;
    std::string nextError = "simulated backend outage";

    std::optional<KeySetSnapshot> fetchSnapshot(std::string &errorOut) override
    {
        if (!nextSnapshot)
        {
            errorOut = nextError;
            return std::nullopt;
        }
        return nextSnapshot;
    }
};

TEST(KeyRotationPolicyTest, WindowInvariantsAndEmergencyRevokeFiltering)
{
    KeyRotationWindowConfig good;
    good.jwksCacheMaxAgeSeconds = 300;
    good.clockSkewSeconds = 60;
    good.publishToActivateDelaySeconds = 360;
    good.maxJwtLifetimeSeconds = 3600;
    good.retireDelaySeconds = 3660;
    EXPECT_TRUE(validateRotationWindows(good).ok);

    auto tooShortPublish = good;
    tooShortPublish.publishToActivateDelaySeconds = 300;
    EXPECT_FALSE(validateRotationWindows(tooShortPublish).ok);

    auto tooShortRetire = good;
    tooShortRetire.retireDelaySeconds = 3600;
    EXPECT_FALSE(validateRotationWindows(tooShortRetire).ok);

    KeySetSnapshot snap;
    snap.generation = 2;
    snap.activeKid = "k2";
    snap.keys = {
      {"k1", "pem1", KeyLifecycleState::EmergencyRevoked, 0, 0},
      {"k2", "pem2", KeyLifecycleState::Active, 0, 0},
      {"k3", "pem3", KeyLifecycleState::Published, 0, 0},
    };
    std::vector<std::pair<std::string, std::string>> pairs;
    std::string err;
    ASSERT_TRUE(filterPublishableKeys(snap, pairs, err));
    ASSERT_EQ(pairs.size(), 2u);
    EXPECT_EQ(pairs[0].first, "k2");
    EXPECT_EQ(pairs[1].first, "k3");

    // Active key marked emergency_revoked -> fail closed.
    snap.keys[1].state = KeyLifecycleState::EmergencyRevoked;
    EXPECT_FALSE(filterPublishableKeys(snap, pairs, err));
}

TEST(KeyRotationCoordinatorTest, LifecycleStaleSuspensionRecoveryAndAtomicRejection)
{
    const std::string pem1 = generateTestRsaPem();
    const std::string pem2 = generateTestRsaPem();
    const int64_t now = 1700000000;

    auto jwk = std::make_shared<JwkManager>();
    auto source = std::make_shared<FakeRotationSource>();
    KeyRotationCoordinatorConfig cfg;
    cfg.pollIntervalSeconds = 30;
    cfg.maxStaleSeconds = 120;
    KeyRotationCoordinator coord(jwk, source, cfg);

    // 1. Initial load failure -> fail-closed (not initialized).
    EXPECT_FALSE(coord.refreshOnce(now));
    EXPECT_FALSE(jwk->isInitialized());

    // 2. Generation 1: publish k1 active.
    KeySetSnapshot g1;
    g1.generation = 1;
    g1.activeKid = "k1";
    g1.keys = {{"k1", pem1, KeyLifecycleState::Active, now, now}};
    source->nextSnapshot = g1;
    ASSERT_TRUE(coord.refreshOnce(now));
    EXPECT_TRUE(jwk->isInitialized());
    EXPECT_EQ(jwk->getActiveKeyId(), "k1");

    auto tok1 = jwk->signJwtWithKid(makeTestClaims(now));
    ASSERT_TRUE(tok1.has_value());
    EXPECT_EQ(tok1->kid, "k1");
    EXPECT_EQ(
      jwk->verifyJwt(tok1->token, "https://auth.example.test", now, "client-abc"),
      JwkManager::JwtVerificationResult::Ok
    );

    // 3. Bad candidate keyset (malformed PEM) -> rejected atomically; k1 stays intact.
    KeySetSnapshot badSnap;
    badSnap.generation = 2;
    badSnap.activeKid = "k2";
    badSnap.keys = {
      {"k1", pem1, KeyLifecycleState::Retiring, now, now},
      {"k2", "NOT-A-VALID-PEM", KeyLifecycleState::Active, now, now},
    };
    source->nextSnapshot = badSnap;
    EXPECT_FALSE(coord.refreshOnce(now + 10));
    EXPECT_EQ(jwk->getActiveKeyId(), "k1");
    EXPECT_EQ(coord.status().currentGeneration, 1u);

    // 4. Generation 2: hot-rotate to k2 while keeping k1 retiring in JWKS.
    KeySetSnapshot g2;
    g2.generation = 2;
    g2.activeKid = "k2";
    g2.keys = {
      {"k1", pem1, KeyLifecycleState::Retiring, now, now},
      {"k2", pem2, KeyLifecycleState::Active, now, now},
    };
    source->nextSnapshot = g2;
    ASSERT_TRUE(coord.refreshOnce(now + 20));
    EXPECT_EQ(jwk->getActiveKeyId(), "k2");
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 2u);

    auto tok2 = jwk->signJwtWithKid(makeTestClaims(now + 20));
    ASSERT_TRUE(tok2.has_value());
    EXPECT_EQ(tok2->kid, "k2");
    // Both old tok1 and new tok2 verify cleanly.
    EXPECT_EQ(
      jwk->verifyJwt(tok1->token, "https://auth.example.test", now + 20, "client-abc"),
      JwkManager::JwtVerificationResult::Ok
    );
    EXPECT_EQ(
      jwk->verifyJwt(tok2->token, "https://auth.example.test", now + 20, "client-abc"),
      JwkManager::JwtVerificationResult::Ok
    );

    // 5. Generation rollback (gen 1 < gen 2) rejected.
    source->nextSnapshot = g1;
    EXPECT_FALSE(coord.refreshOnce(now + 30));
    EXPECT_EQ(jwk->getActiveKeyId(), "k2");

    // 6. Outage exceeding maxStaleSeconds (120s) suspends signing but keeps verify/JWKS working.
    source->nextSnapshot.reset();
    EXPECT_FALSE(coord.refreshOnce(now + 20 + 121));
    EXPECT_TRUE(jwk->isSigningSuspended());
    EXPECT_FALSE(jwk->signJwtWithKid(makeTestClaims(now + 150)).has_value());
    EXPECT_TRUE(jwk->signJwt(makeTestClaims(now + 150)).empty());
    EXPECT_EQ(
      jwk->verifyJwt(tok2->token, "https://auth.example.test", now + 150, "client-abc"),
      JwkManager::JwtVerificationResult::Ok
    );

    // 7. Source recovery resumes signing automatically.
    source->nextSnapshot = g2;
    ASSERT_TRUE(coord.refreshOnce(now + 160));
    EXPECT_FALSE(jwk->isSigningSuspended());
    EXPECT_TRUE(jwk->signJwtWithKid(makeTestClaims(now + 160)).has_value());

    // 8. Generation 3: retire k1 -> old tok1 fails verification, tok2 still verifies.
    KeySetSnapshot g3;
    g3.generation = 3;
    g3.activeKid = "k2";
    g3.keys = {{"k2", pem2, KeyLifecycleState::Active, now, now}};
    source->nextSnapshot = g3;
    ASSERT_TRUE(coord.refreshOnce(now + 170));
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 1u);
    EXPECT_EQ(
      jwk->verifyJwt(tok1->token, "https://auth.example.test", now + 170, "client-abc"),
      JwkManager::JwtVerificationResult::KidMismatch
    );
    EXPECT_EQ(
      jwk->verifyJwt(tok2->token, "https://auth.example.test", now + 170, "client-abc"),
      JwkManager::JwtVerificationResult::Ok
    );

    // P0: Emergency revocation of active key with NO successor must suspend
    // signing IMMEDIATELY (without waiting maxStaleSeconds), and resume on next valid snapshot.
    KeySetSnapshot g4;
    g4.generation = 4;
    g4.activeKid = "k2";
    g4.keys = {{"k2", pem2, KeyLifecycleState::EmergencyRevoked, now, now}};
    source->nextSnapshot = g4;
    EXPECT_FALSE(coord.refreshOnce(now + 175));  // only +5s << maxStaleSeconds
    EXPECT_TRUE(coord.status().signingSuspended);
    EXPECT_TRUE(jwk->isSigningSuspended());
    EXPECT_FALSE(jwk->signJwtWithKid(makeTestClaims(now + 175)).has_value());

    // Strict lifecycle state parsing fails closed on unknown/misspelled states.
    EXPECT_FALSE(fulla::oauth2::parseKeyLifecycleStateStrict("revked").has_value());
    EXPECT_EQ(
      fulla::oauth2::parseKeyLifecycleStateStrict("Emergency_Revoked"),
      KeyLifecycleState::EmergencyRevoked
    );

    // Recovery with new active key k1 resumes signing immediately.
    KeySetSnapshot g5;
    g5.generation = 5;
    g5.activeKid = "k1";
    g5.keys = {{"k1", pem1, KeyLifecycleState::Active, now, now}};
    source->nextSnapshot = g5;
    ASSERT_TRUE(coord.refreshOnce(now + 180));
    EXPECT_FALSE(coord.status().signingSuspended);
    EXPECT_FALSE(jwk->isSigningSuspended());
    EXPECT_TRUE(jwk->signJwtWithKid(makeTestClaims(now + 180)).has_value());
}

TEST(FileKeystoreRotationSourceTest, HotRotatesWithoutRestart)
{
    namespace fs = std::filesystem;
    const auto tmpDir =
      fs::temp_directory_path() /
      ("fulla_rot_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(tmpDir);

    const std::string pem1 = generateTestRsaPem();
    const std::string pem2 = generateTestRsaPem();
    auto writeFile = [&](const std::string &name, const std::string &content) {
        std::ofstream ofs(tmpDir / name, std::ios::binary | std::ios::trunc);
        ofs << content;
    };

    writeFile("key-a.pem", pem1);
    writeFile("active_kid", "key-a\n");

    auto jwk = std::make_shared<JwkManager>();
    auto src = std::make_shared<FileKeystoreRotationSource>(tmpDir.string());
    KeyRotationCoordinator coord(jwk, src);

    ASSERT_TRUE(coord.refreshOnce(1000));
    EXPECT_EQ(jwk->getActiveKeyId(), "key-a");
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 1u);

    // Step 1: publish key-b (key-a still active).
    writeFile("key-b.pem", pem2);
    ASSERT_TRUE(coord.refreshOnce(1010));
    EXPECT_EQ(jwk->getActiveKeyId(), "key-a");
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 2u);

    // Step 2: flip active_kid -> key-b signs, key-a still verifies.
    writeFile("active_kid", "key-b\n");
    ASSERT_TRUE(coord.refreshOnce(1020));
    EXPECT_EQ(jwk->getActiveKeyId(), "key-b");
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 2u);

    // Step 3: retire key-a.
    fs::remove(tmpDir / "key-a.pem");
    ASSERT_TRUE(coord.refreshOnce(1030));
    EXPECT_EQ(jwk->getActiveKeyId(), "key-b");
    EXPECT_EQ(jwk->getJwks()["keys"].size(), 1u);

    std::error_code ec;
    fs::remove_all(tmpDir, ec);
}

TEST(JwkManagerConcurrencyTest, ConcurrentSignVerifyJwksDuringHotRotation)
{
    const std::string pem1 = generateTestRsaPem();
    const std::string pem2 = generateTestRsaPem();
    const int64_t now = 1700000000;

    auto jwk = std::make_shared<JwkManager>();
    ASSERT_TRUE(jwk->replaceKeySet({{"k1", pem1}, {"k2", pem2}}, "k1"));

    std::atomic<bool> stop{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i)
    {
        readers.emplace_back([&]() {
            while (!stop.load(std::memory_order_acquire))
            {
                const std::string kid = jwk->getActiveKeyId();
                if (kid != "k1" && kid != "k2")
                    failures++;
                auto signedTok = jwk->signJwtWithKid(makeTestClaims(now));
                if (!signedTok)
                {
                    failures++;
                    continue;
                }
                if (jwk->verifyJwt(signedTok->token, "https://auth.example.test", now, "client-abc") !=
                    JwkManager::JwtVerificationResult::Ok)
                {
                    failures++;
                }
                auto jwks = jwk->getJwks();
                if (jwks["keys"].size() != 2u)
                    failures++;
            }
        });
    }

    for (int round = 0; round < 30; ++round)
    {
        const std::string nextActive = (round % 2 == 0) ? "k2" : "k1";
        ASSERT_TRUE(jwk->replaceKeySet({{"k1", pem1}, {"k2", pem2}}, nextActive));
    }

    stop.store(true, std::memory_order_release);
    for (auto &t : readers)
        t.join();

    EXPECT_EQ(failures.load(), 0);
}

}  // namespace
}  // namespace fulla::oauth2
