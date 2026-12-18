#include <drogon/drogon.h>
#include <drogon/drogon_test.h>
#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/common/observability/AuditActions.h>
#include <fulla/common/observability/AuditChain.h>
#include <fulla/drogon/observability/AuditLogger.h>
#include <fulla/storage/postgres/PostgresIdentityRepository.h>
#include <fulla/storage/postgres/PostgresMfaRepository.h>
#include <fulla/storage/postgres/models/AuditLogs.h>
#include <fulla/storage/postgres/models/Users.h>

#include "HttpTestClient.h"

#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace drogon::orm;
using drogon_model::fulla_db::AuditLogs;
using drogon_model::fulla_db::Users;
using fulla::common::crypto::AesGcmDataEncryptor;
using fulla::common::crypto::decodeHexKey32;
using fulla::common::observability::AuditChainEntry;
using fulla::common::observability::AuditEvent;
using fulla::common::observability::verifyAuditChainLinkage;
using fulla::storage::postgres::PostgresIdentityRepository;
using fulla::storage::postgres::PostgresMfaRepository;

constexpr const char *kHexKeyA =
  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr const char *kHexKeyB =
  "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

}  // namespace

DROGON_TEST(Integration_P0_Compliance_V055_MfaEncryptionBlindIndexAndAuditChain)
{
    if (!fulla::test::http::postgresAvailable())
    {
        CHECK(true);
        return;
    }

    auto db = drogon::app().getDbClient();
    REQUIRE(db != nullptr);

    const auto suffix = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()
    );
    const std::string username = "v055_user_" + suffix;
    const std::string publicSub = "sub-v055-" + suffix;
    const std::string rawEmail = "V055.User+" + suffix + "@GMail.com";
    const std::string canonicalEmail = "v055user@gmail.com";

    // 1. Create user with email_blind_index enabled via PostgresIdentityRepository.
    auto idRepo = std::make_shared<PostgresIdentityRepository>(db);
    auto blindKey = decodeHexKey32(kHexKeyA);
    REQUIRE(blindKey.has_value());
    idRepo->setEmailBlindIndexKey(blindKey);

    fulla::identity::UserData newUser;
    newUser.username = username;
    newUser.publicSub = publicSub;
    newUser.passwordHash = "dummy_hash";
    newUser.salt = "dummy_salt";
    newUser.email = rawEmail;

    int32_t userId = 0;
    {
        std::promise<std::optional<int32_t>> p;
        auto f = p.get_future();
        idRepo->create(newUser, [&p](std::optional<int32_t> id, std::string) { p.set_value(id); });
        auto res = f.get();
        REQUIRE(res.has_value());
        userId = *res;
    }

    // Verify email_blind_index was persisted and lookup by canonical Gmail finds the user.
    {
        std::promise<std::optional<fulla::identity::UserData>> p;
        auto f = p.get_future();
        idRepo->findByEmail(
          canonicalEmail,
          [&p](std::optional<fulla::identity::UserData> found) { p.set_value(std::move(found)); }
        );
        auto found = f.get();
        REQUIRE(found.has_value());
        CHECK(found->id == userId);
    }

    // Defense-in-depth: even if email is mutated externally leaving a stale email_blind_index,
    // findByEmail(oldEmail) must NOT resolve to the renamed account.
    {
        const std::string updatedEmail = "renamed_" + suffix + "@example.com";
        Mapper<Users> mapper(db);
        auto rows = mapper.findBy(Criteria(Users::Cols::_id, CompareOperator::EQ, userId));
        REQUIRE(rows.size() == 1u);
        Users staleRow = rows.front();
        staleRow.setEmail(updatedEmail);
        // Deliberately leave staleRow.email_blind_index pointing to the old email.
        mapper.update(staleRow);

        {
            std::promise<std::optional<fulla::identity::UserData>> p;
            auto f = p.get_future();
            idRepo->findByEmail(
              canonicalEmail,
              [&p](std::optional<fulla::identity::UserData> found) { p.set_value(std::move(found)); }
            );
            CHECK(!f.get().has_value());
        }
        {
            std::promise<std::optional<fulla::identity::UserData>> p;
            auto f = p.get_future();
            idRepo->findByEmail(
              updatedEmail,
              [&p](std::optional<fulla::identity::UserData> found) { p.set_value(std::move(found)); }
            );
            auto found = f.get();
            REQUIRE(found.has_value());
            CHECK(found->id == userId);
        }
    }

    // 2. Verify PostgresMfaRepository encrypts mfa_secret into widened TEXT column (> 89 chars)
    //    and decrypts transparently, while failing closed on wrong key.
    auto encA = AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", kHexKeyA}});
    auto encWrong = AesGcmDataEncryptor::fromHexKeys("k1", {{"k1", kHexKeyB}});
    REQUIRE(encA != nullptr);
    REQUIRE(encWrong != nullptr);

    auto mfaRepo = std::make_shared<PostgresMfaRepository>(db);
    mfaRepo->setDataEncryptor(encA);

    const std::string totpSecret = "JBSWY3DPEHPK3PXP1234567890ABCDEF";
    {
        std::promise<bool> p;
        auto f = p.get_future();
        mfaRepo->setSecret(userId, totpSecret, [&p](bool ok) { p.set_value(ok); });
        REQUIRE(f.get());
    }

    // Inspect raw DB row: must be enc:v1:k1:... and longer than old VARCHAR(64) limit.
    {
        Mapper<Users> mapper(db);
        auto rows = mapper.findBy(Criteria(Users::Cols::_id, CompareOperator::EQ, userId));
        REQUIRE(rows.size() == 1u);
        const std::string rawStored = rows.front().getValueOfMfaSecret();
        CHECK(rawStored.rfind("enc:v1:k1:", 0) == 0);
        CHECK(rawStored.size() > 64u);
        CHECK(rows.front().getValueOfEmailBlindIndex().size() == 64u);
    }

    // Decrypt with matching encryptor -> exact round-trip.
    {
        std::promise<std::optional<fulla::identity::MfaData>> p;
        auto f = p.get_future();
        mfaRepo->getMfaData(userId, [&p](std::optional<fulla::identity::MfaData> d) {
            p.set_value(std::move(d));
        });
        auto mfa = f.get();
        REQUIRE(mfa.has_value());
        CHECK(mfa->secret == totpSecret);
    }

    // Wrong key -> fail-closed (nullopt).
    mfaRepo->setDataEncryptor(encWrong);
    {
        std::promise<std::optional<fulla::identity::MfaData>> p;
        auto f = p.get_future();
        mfaRepo->getMfaData(userId, [&p](std::optional<fulla::identity::MfaData> d) {
            p.set_value(std::move(d));
        });
        CHECK(!f.get().has_value());
    }

    // 3. Verify AuditLogger persists tamper-evident per-stream hash chain rows in audit_logs.
    const std::string markerTarget = "v055-chain-" + suffix;
    for (int i = 0; i < 3; ++i)
    {
        AuditEvent ev;
        ev.actorType = "user";
        ev.actorId = publicSub;
        ev.action = fulla::common::observability::audit_events::kProfileUpdated;
        ev.targetType = "user";
        ev.targetId = markerTarget;
        ev.outcome = "success";
        ev.requestId = "req-v055-" + suffix + "-" + std::to_string(i);
        ev.details = Json::Value(Json::objectValue);
        ev.details["step"] = i;
        fulla::drogon::observability::AuditLogger::log(ev);
    }

    // Wait briefly for async fire-and-forget audit inserts to land.
    std::vector<AuditLogs> persisted;
    for (int attempt = 0; attempt < 20; ++attempt)
    {
        Mapper<AuditLogs> mapper(db);
        persisted = mapper.orderBy(AuditLogs::Cols::_chain_sequence, SortOrder::ASC)
                      .findBy(Criteria(AuditLogs::Cols::_target_id, CompareOperator::EQ, markerTarget));
        if (persisted.size() >= 3u)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(persisted.size() == 3u);
    CHECK(!persisted[0].getValueOfChainStreamId().empty());
    CHECK(persisted[0].getValueOfChainSequence() > 0);
    CHECK(persisted[1].getValueOfChainSequence() == persisted[0].getValueOfChainSequence() + 1);
    CHECK(persisted[1].getValueOfChainPrevHash() == persisted[0].getValueOfChainEventHash());
    CHECK(persisted[2].getValueOfChainSequence() == persisted[1].getValueOfChainSequence() + 1);
    CHECK(persisted[2].getValueOfChainPrevHash() == persisted[1].getValueOfChainEventHash());

    // Cleanup test user row.
    Mapper<Users>(db).deleteBy(Criteria(Users::Cols::_id, CompareOperator::EQ, userId));
}
