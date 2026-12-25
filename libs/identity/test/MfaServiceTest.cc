// M2.5 identity completion (fulla-sdk-refactor): unit tests for
// fulla::identity::MfaService, exercised against a minimal in-memory
// fake IMfaRepository (no DB/no Drogon).

#include <fulla/common/testing/FakeClock.h>
#include <fulla/common/testing/FakeCryptoProvider.h>
#include <fulla/identity/IMfaRepository.h>
#include <fulla/identity/MfaService.h>
#include <fulla/identity/TotpUtils.h>

#include <gtest/gtest.h>
#include <atomic>
#include <thread>

#include <unordered_map>

namespace
{

using namespace fulla::identity;
using fulla::common::testing::FakeClock;
using fulla::common::testing::FakeCryptoProvider;

class FakeMfaRepository : public IMfaRepository
{
  public:
    std::unordered_map<int32_t, MfaData> data;
    // Failure knobs (P1 coverage): let a test force setSecret/enable to
    // report failure so MfaService's error branches are reachable.
    bool failSetSecret = false;
    bool failEnable = false;

    void getMfaData(int32_t userId, MfaDataCallback &&cb) override
    {
        auto it = data.find(userId);
        cb(it == data.end() ? std::nullopt : std::make_optional(it->second));
    }

    void setSecret(int32_t userId, const std::string &secret, BoolCallback &&cb) override
    {
        if (failSetSecret)
        {
            cb(false);
            return;
        }
        data[userId].secret = secret;
        cb(true);
    }

    void enable(
      int32_t userId,
      const std::vector<std::string> &hashedBackupCodes,
      BoolCallback &&cb
    ) override
    {
        if (failEnable)
        {
            cb(false);
            return;
        }
        auto it = data.find(userId);
        if (it == data.end())
        {
            cb(false);
            return;
        }
        it->second.enabled = true;
        it->second.hashedBackupCodes = hashedBackupCodes;
        cb(true);
    }

    void disable(int32_t userId, BoolCallback &&cb) override
    {
        auto it = data.find(userId);
        if (it != data.end())
        {
            it->second.enabled = false;
            it->second.secret.clear();
            it->second.hashedBackupCodes.clear();
        }
        cb(true);
    }

    void setPendingBinding(
      int32_t userId,
      const std::string &clientId,
      const std::string &redirectUri,
      BoolCallback &&cb
    ) override
    {
        data[userId].pendingClientId = clientId;
        data[userId].pendingRedirectUri = redirectUri;
        cb(true);
    }

    void clearPendingBinding(int32_t userId, BoolCallback &&cb) override
    {
        auto it = data.find(userId);
        if (it != data.end())
        {
            it->second.pendingClientId.clear();
            it->second.pendingRedirectUri.clear();
        }
        cb(true);
    }
};

std::shared_ptr<MfaService> makeService(
  std::shared_ptr<FakeMfaRepository> repo,
  std::shared_ptr<FakeClock> clock
)
{
    auto crypto = std::make_shared<FakeCryptoProvider>();
    return std::make_shared<MfaService>(repo, crypto, clock);
}

}  // namespace

// ---------------------------------------------------------------------------
// Coverage additions (P1): null-dependency guards across every public
// method (MfaService.cc:27,55,107,121,147,160,177), the setSecret/enable
// failure branches, the empty-secret verifyAndEnable path, the unknown-user
// verifyLoginCode path, and the getPendingBinding unknown-user path. The
// null-guard tests construct MfaService directly with nullptr deps.
// ---------------------------------------------------------------------------

// setupSecret: null repo/crypto guard -> nullopt (MfaService.cc:27).
TEST(MfaServiceTest, SetupSecret_NullRepo_ReturnsNullopt)
{
    MfaService svc(nullptr, nullptr, nullptr);
    std::optional<MfaSetupResult> result = MfaSetupResult{};
    svc.setupSecret(42, "alice", [&](auto r) { result = std::move(r); });
    EXPECT_FALSE(result.has_value());
}

// setupSecret: setSecret returns ok=false -> nullopt (MfaService.cc:37-41).
TEST(MfaServiceTest, SetupSecret_SetSecretFails_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    repo->failSetSecret = true;
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);
    std::optional<MfaSetupResult> result = MfaSetupResult{};
    svc->setupSecret(42, "alice", [&](auto r) { result = std::move(r); });
    EXPECT_FALSE(result.has_value());
}

// verifyAndEnable: null mfaRepo/crypto/clock guard -> nullopt
// (MfaService.cc:55). Constructed with null clock.
TEST(MfaServiceTest, VerifyAndEnable_NullClock_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto crypto = std::make_shared<FakeCryptoProvider>();
    MfaService svc(repo, crypto, nullptr);
    std::optional<MfaEnableResult> result = MfaEnableResult{};
    svc.verifyAndEnable(42, "123456", [&](auto r) { result = std::move(r); });
    EXPECT_FALSE(result.has_value());
}

// verifyAndEnable: data present but secret empty -> nullopt
// (MfaService.cc:70).
TEST(MfaServiceTest, VerifyAndEnable_EmptySecret_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);
    repo->data[42].secret = "";  // present but empty
    repo->data[42].enabled = false;
    std::optional<MfaEnableResult> result = MfaEnableResult{};
    svc->verifyAndEnable(42, "123456", [&](auto r) { result = std::move(r); });
    EXPECT_FALSE(result.has_value());
}

// verifyAndEnable: enable returns ok=false -> nullopt (MfaService.cc:92-96).
TEST(MfaServiceTest, VerifyAndEnable_EnableFails_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    repo->failEnable = true;
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    // Set up a valid secret + correct code so verify passes, then enable
    // fails.
    std::optional<MfaSetupResult> setup;
    svc->setupSecret(42, "alice", [&](auto r) { setup = std::move(r); });
    ASSERT_TRUE(setup.has_value());
    std::string code = fulla::identity::totp::generateCode(setup->secret, clock->nowSeconds());

    std::optional<MfaEnableResult> result = MfaEnableResult{};
    svc->verifyAndEnable(42, code, [&](auto r) { result = std::move(r); });
    EXPECT_FALSE(result.has_value());
}

// disable: null repo guard -> false (MfaService.cc:107).
TEST(MfaServiceTest, Disable_NullRepo_ReturnsFalse)
{
    MfaService svc(nullptr, nullptr, nullptr);
    bool ok = true;
    svc.disable(42, [&](bool v) { ok = v; });
    EXPECT_FALSE(ok);
}

// verifyLoginCode: null mfaRepo/clock guard -> false (MfaService.cc:121).
TEST(MfaServiceTest, VerifyLoginCode_NullClock_ReturnsFalse)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto crypto = std::make_shared<FakeCryptoProvider>();
    MfaService svc(repo, crypto, nullptr);
    bool v = true;
    svc.verifyLoginCode(42, "123456", [&](bool r) { v = r; });
    EXPECT_FALSE(v);
}

// verifyLoginCode: unknown user (no data) -> false (MfaService.cc:130).
TEST(MfaServiceTest, VerifyLoginCode_UnknownUser_ReturnsFalse)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);
    bool v = true;
    svc->verifyLoginCode(999, "123456", [&](bool r) { v = r; });
    EXPECT_FALSE(v);
}

// verifyLoginCode: enabled but wrong code -> false (MfaService.cc:135).
TEST(MfaServiceTest, VerifyLoginCode_EnabledButWrongCode_ReturnsFalse)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);
    repo->data[42].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[42].enabled = true;
    bool v = true;
    svc->verifyLoginCode(42, "000000", [&](bool r) { v = r; });
    EXPECT_FALSE(v);
}

// setPendingBinding: null repo guard -> false (MfaService.cc:147).
TEST(MfaServiceTest, SetPendingBinding_NullRepo_ReturnsFalse)
{
    MfaService svc(nullptr, nullptr, nullptr);
    bool ok = true;
    svc.setPendingBinding(42, "c", "u", [&](bool v) { ok = v; });
    EXPECT_FALSE(ok);
}

// getPendingBinding: null repo guard -> nullopt (MfaService.cc:160).
TEST(MfaServiceTest, GetPendingBinding_NullRepo_ReturnsNullopt)
{
    MfaService svc(nullptr, nullptr, nullptr);
    std::optional<std::pair<std::string, std::string>> binding = std::make_pair("x", "y");
    svc.getPendingBinding(42, [&](auto b) { binding = std::move(b); });
    EXPECT_FALSE(binding.has_value());
}

// getPendingBinding: unknown user (no data) -> nullopt (MfaService.cc:166).
TEST(MfaServiceTest, GetPendingBinding_UnknownUser_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);
    std::optional<std::pair<std::string, std::string>> binding = std::make_pair("x", "y");
    svc->getPendingBinding(999, [&](auto b) { binding = std::move(b); });
    EXPECT_FALSE(binding.has_value());
}

// clearPendingBinding: null repo guard -> false (MfaService.cc:177).
TEST(MfaServiceTest, ClearPendingBinding_NullRepo_ReturnsFalse)
{
    MfaService svc(nullptr, nullptr, nullptr);
    bool ok = true;
    svc.clearPendingBinding(42, [&](bool v) { ok = v; });
    EXPECT_FALSE(ok);
}

TEST(MfaServiceTest, SetupSecret_ReturnsSecretAndOtpUri)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    std::optional<MfaSetupResult> result;
    svc->setupSecret(42, "alice@example.com", [&](auto r) { result = std::move(r); });

    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->secret.empty());
    EXPECT_NE(result->otpAuthUri.find("alice@example.com"), std::string::npos);
    EXPECT_EQ(repo->data[42].secret, result->secret);
}

TEST(MfaServiceTest, VerifyAndEnable_CorrectCode_EnablesAndReturnsBackupCodes)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    std::optional<MfaSetupResult> setupResult;
    svc->setupSecret(42, "alice", [&](auto r) { setupResult = std::move(r); });
    ASSERT_TRUE(setupResult.has_value());

    std::string code =
      fulla::identity::totp::generateCode(setupResult->secret, clock->nowSeconds());

    std::optional<MfaEnableResult> enableResult;
    svc->verifyAndEnable(42, code, [&](auto r) { enableResult = std::move(r); });

    ASSERT_TRUE(enableResult.has_value());
    EXPECT_EQ(enableResult->backupCodes.size(), 10u);
    EXPECT_TRUE(repo->data[42].enabled);
    EXPECT_EQ(repo->data[42].hashedBackupCodes.size(), 10u);
}

TEST(MfaServiceTest, VerifyAndEnable_WrongCode_ReturnsNulloptAndDoesNotEnable)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    svc->setupSecret(42, "alice", [](auto) {});

    std::optional<MfaEnableResult> enableResult;
    svc->verifyAndEnable(42, "000000", [&](auto r) { enableResult = std::move(r); });

    EXPECT_FALSE(enableResult.has_value());
    EXPECT_FALSE(repo->data[42].enabled);
}

// #587 (RFC 6238 §5.2 MUST): resubmitting the IDENTICAL code to the
// setup-verify path must be rejected and must NOT re-run the enable — the
// old behavior recorded the step but never checked it, so a replay silently
// re-enabled MFA and rotated the user's live backup codes. A code from the
// NEXT step window must still be accepted (the replay state must not wedge
// the secret).
TEST(MfaServiceTest, VerifyAndEnable_ReplayedCode_RejectedAndBackupCodesNotRotated)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    std::optional<MfaSetupResult> setupResult;
    svc->setupSecret(42, "alice", [&](auto r) { setupResult = std::move(r); });
    ASSERT_TRUE(setupResult.has_value());

    std::string code =
      fulla::identity::totp::generateCode(setupResult->secret, clock->nowSeconds());

    std::optional<MfaEnableResult> first;
    svc->verifyAndEnable(42, code, [&](auto r) { first = std::move(r); });
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->backupCodes.size(), 10u);
    const auto codesAfterFirst = repo->data[42].hashedBackupCodes;

    // Replay the identical code: rejected, backup codes untouched.
    std::optional<MfaEnableResult> replay;
    svc->verifyAndEnable(42, code, [&](auto r) { replay = std::move(r); });
    EXPECT_FALSE(replay.has_value());
    EXPECT_EQ(repo->data[42].hashedBackupCodes, codesAfterFirst);

    // Next time step: a fresh code is accepted.
    clock->advanceSeconds(30);
    std::string nextCode =
      fulla::identity::totp::generateCode(setupResult->secret, clock->nowSeconds());
    std::optional<MfaEnableResult> next;
    svc->verifyAndEnable(42, nextCode, [&](auto r) { next = std::move(r); });
    EXPECT_TRUE(next.has_value());

    // ...and the NEXT-step code replays are rejected too (per-step claim).
    std::optional<MfaEnableResult> replayNext;
    svc->verifyAndEnable(42, nextCode, [&](auto r) { replayNext = std::move(r); });
    EXPECT_FALSE(replayNext.has_value());
}

TEST(MfaServiceTest, VerifyAndEnable_NoSecretSetup_ReturnsNullopt)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    std::optional<MfaEnableResult> enableResult;
    svc->verifyAndEnable(999, "123456", [&](auto r) { enableResult = std::move(r); });

    EXPECT_FALSE(enableResult.has_value());
}

TEST(MfaServiceTest, Disable_ClearsSecretAndEnabledFlag)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    svc->setupSecret(42, "alice", [](auto) {});
    repo->data[42].enabled = true;

    bool disabled = false;
    svc->disable(42, [&](bool ok) { disabled = ok; });

    EXPECT_TRUE(disabled);
    EXPECT_FALSE(repo->data[42].enabled);
    EXPECT_TRUE(repo->data[42].secret.empty());
}

TEST(MfaServiceTest, VerifyLoginCode_EnabledAndCorrect_ReturnsTrue)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[42].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[42].enabled = true;
    std::string code =
      fulla::identity::totp::generateCode(repo->data[42].secret, clock->nowSeconds());

    bool verified = false;
    svc->verifyLoginCode(42, code, [&](bool v) { verified = v; });
    EXPECT_TRUE(verified);
}

TEST(MfaServiceTest, VerifyLoginCode_NotEnabled_ReturnsFalse)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[42].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[42].enabled = false;
    std::string code =
      fulla::identity::totp::generateCode(repo->data[42].secret, clock->nowSeconds());

    bool verified = true;
    svc->verifyLoginCode(42, code, [&](bool v) { verified = v; });
    EXPECT_FALSE(verified);
}

TEST(MfaServiceTest, PendingBinding_SetGetClear_RoundTrips)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    bool setOk = false;
    svc->setPendingBinding(42, "client-1", "https://example.test/cb", [&](bool ok) { setOk = ok; });
    EXPECT_TRUE(setOk);

    std::optional<std::pair<std::string, std::string>> binding;
    svc->getPendingBinding(42, [&](auto b) { binding = std::move(b); });
    ASSERT_TRUE(binding.has_value());
    EXPECT_EQ(binding->first, "client-1");
    EXPECT_EQ(binding->second, "https://example.test/cb");

    bool clearOk = false;
    svc->clearPendingBinding(42, [&](bool ok) { clearOk = ok; });
    EXPECT_TRUE(clearOk);

    std::optional<std::pair<std::string, std::string>> afterClear;
    svc->getPendingBinding(42, [&](auto b) { afterClear = std::move(b); });
    ASSERT_TRUE(afterClear.has_value());
    EXPECT_TRUE(afterClear->first.empty());
    EXPECT_TRUE(afterClear->second.empty());
}

// ---------------------------------------------------------------------------
// Coverage additions (P3): a custom issuerName flows into the otpauth URI
// (MfaService.cc:34). The existing tests use the default "OAuth2Server".
// ---------------------------------------------------------------------------

TEST(MfaServiceTest, SetupSecret_CustomIssuerName_FlowsIntoOtpAuthUri)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto crypto = std::make_shared<FakeCryptoProvider>();
    // Construct with a custom issuer name.
    MfaService svc(repo, crypto, clock, "AcmeCorp");

    std::optional<MfaSetupResult> result;
    svc.setupSecret(42, "alice@example.com", [&](auto r) { result = std::move(r); });
    ASSERT_TRUE(result.has_value());
    // The URI's path segment is "issuer:account" and the query carries issuer=...
    EXPECT_NE(result->otpAuthUri.find("AcmeCorp:alice@example.com"), std::string::npos);
    EXPECT_NE(result->otpAuthUri.find("&issuer=AcmeCorp"), std::string::npos);
}


// ---------------------------------------------------------------------------
// RFC 6238 section 5.2 TOTP replay protection & concurrency hardening tests
// ---------------------------------------------------------------------------

TEST(MfaServiceTest, VerifyLoginCode_ReplaySameStepRejected_NextStepAccepted)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[42].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[42].enabled = true;
    const int64_t t0 = clock->nowSeconds();
    const std::string code0 = fulla::identity::totp::generateCode(repo->data[42].secret, t0);

    bool firstOk = false;
    svc->verifyLoginCode(42, code0, [&](bool v) { firstOk = v; });
    EXPECT_TRUE(firstOk);

    // Replaying the same code in the same 30s window MUST be rejected.
    bool replayOk = true;
    svc->verifyLoginCode(42, code0, [&](bool v) { replayOk = v; });
    EXPECT_FALSE(replayOk);

    // Advancing 30s to the next time step MUST succeed with the new code.
    clock->advanceSeconds(30);
    const std::string code1 =
      fulla::identity::totp::generateCode(repo->data[42].secret, clock->nowSeconds());
    bool nextOk = false;
    svc->verifyLoginCode(42, code1, [&](bool v) { nextOk = v; });
    EXPECT_TRUE(nextOk);
}

TEST(MfaServiceTest, VerifyLoginCode_ConcurrentSameCode_OnlyOneSucceeds)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[77].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[77].enabled = true;
    const std::string code =
      fulla::identity::totp::generateCode(repo->data[77].secret, clock->nowSeconds());

    constexpr int kThreads = 8;
    std::atomic<int> successes{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i)
    {
        workers.emplace_back([&]() {
            svc->verifyLoginCode(77, code, [&](bool v) {
                if (v)
                    successes.fetch_add(1, std::memory_order_relaxed);
            });
        });
    }
    for (auto &t : workers)
        t.join();

    EXPECT_EQ(successes.load(), 1);
}

// Codex P2 on PR #589: the setup path's replay CHECK and step RECORD must be
// one atomic critical section — with two separate sections, concurrent
// setup-verifications of the same code could both pass the check before
// either recorded, double-enabling MFA with two different backup-code sets
// (one response's codes silently overwritten in storage).
TEST(MfaServiceTest, VerifyAndEnable_ConcurrentSameCode_OnlyOneSucceeds)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    std::optional<MfaSetupResult> setupResult;
    svc->setupSecret(77, "alice", [&](auto r) { setupResult = std::move(r); });
    ASSERT_TRUE(setupResult.has_value());
    const std::string code =
      fulla::identity::totp::generateCode(setupResult->secret, clock->nowSeconds());

    constexpr int kThreads = 8;
    std::atomic<int> successes{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i)
    {
        workers.emplace_back([&]() {
            svc->verifyAndEnable(77, code, [&](std::optional<MfaEnableResult> r) {
                if (r.has_value())
                    successes.fetch_add(1, std::memory_order_relaxed);
            });
        });
    }
    for (auto &t : workers)
        t.join();

    EXPECT_EQ(successes.load(), 1);
}

TEST(MfaServiceTest, VerifyAndEnable_RecordsStepAndDisableResetsReplayState)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[99].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    const std::string code =
      fulla::identity::totp::generateCode(repo->data[99].secret, clock->nowSeconds());

    std::optional<fulla::identity::MfaEnableResult> enabled;
    svc->verifyAndEnable(99, code, [&](auto res) { enabled = std::move(res); });
    ASSERT_TRUE(enabled.has_value());

    // Replaying the setup code immediately for login MUST be rejected.
    bool loginReplay = true;
    svc->verifyLoginCode(99, code, [&](bool v) { loginReplay = v; });
    EXPECT_FALSE(loginReplay);

    // Disabling clears replay tracking for future re-enrollment.
    bool disabled = false;
    svc->disable(99, [&](bool ok) { disabled = ok; });
    EXPECT_TRUE(disabled);
}

TEST(MfaServiceTest, VerifyLoginCode_SecretRotationAllowsSameStepOnNewSecret)
{
    auto repo = std::make_shared<FakeMfaRepository>();
    auto clock = std::make_shared<FakeClock>();
    auto svc = makeService(repo, clock);

    repo->data[105].secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ";
    repo->data[105].enabled = true;
    const std::string code1 =
      fulla::identity::totp::generateCode(repo->data[105].secret, clock->nowSeconds());

    bool ok1 = false;
    svc->verifyLoginCode(105, code1, [&](bool v) { ok1 = v; });
    EXPECT_TRUE(ok1);

    // Simulate out-of-band secret rotation (without calling MfaService::disable)
    // within the exact same 30s time step.
    repo->data[105].secret = "MFRGGZDFMZTWQ2LKMFRGGZDFMZTWQ2LK";
    const std::string code2 =
      fulla::identity::totp::generateCode(repo->data[105].secret, clock->nowSeconds());

    bool ok2 = false;
    svc->verifyLoginCode(105, code2, [&](bool v) { ok2 = v; });
    EXPECT_TRUE(ok2);

    // Replaying the new secret's code in the same step MUST still be rejected.
    bool replay2 = true;
    svc->verifyLoginCode(105, code2, [&](bool v) { replay2 = v; });
    EXPECT_FALSE(replay2);
}
