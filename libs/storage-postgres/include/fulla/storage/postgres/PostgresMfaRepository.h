#pragma once

// Task 24 slice 5 (fulla-sdk-refactor, design.md §5.1/§5.4/§6):
// Adapter-layer Postgres implementation of IMfaRepository
// (libs/identity), backing fulla::identity::MfaService. Mirrors
// PostgresIdentityRepository's placement rationale (libs/storage-postgres,
// not libs/identity, because it depends on drogon::orm -- design.md §4.1
// rule 1: Domain forbids drogon::orm).
//
// Ports the raw SQL libs/drogon/src/controllers/MfaController.cc issues
// directly against the `users` table's mfa_* columns
// (mfa_secret/mfa_enabled/mfa_backup_codes/mfa_pending_client_id/
// mfa_pending_redirect_uri) into this repository.

#include <fulla/common/crypto/DataEncryptor.h>
#include <fulla/identity/IMfaRepository.h>

#include <drogon/orm/DbClient.h>

#include <memory>

namespace fulla::storage::postgres
{

class PostgresMfaRepository : public fulla::identity::IMfaRepository,
                              public std::enable_shared_from_this<PostgresMfaRepository>
{
  public:
    explicit PostgresMfaRepository(::drogon::orm::DbClientPtr dbClient)
        : dbClient_(std::move(dbClient))
    {
    }

    /// P3-8 C2: inject optional AEAD encryptor for transparent users.mfa_secret
    /// envelope encryption/decryption (legacy plaintext rows remain readable).
    void setDataEncryptor(std::shared_ptr<fulla::common::crypto::IDataEncryptor> encryptor)
    {
        dataEncryptor_ = std::move(encryptor);
    }

    void getMfaData(int32_t userId, MfaDataCallback &&cb) override;
    void setSecret(int32_t userId, const std::string &secret, BoolCallback &&cb) override;
    void enable(
      int32_t userId,
      const std::vector<std::string> &hashedBackupCodes,
      BoolCallback &&cb
    ) override;
    void disable(int32_t userId, BoolCallback &&cb) override;
    void setPendingBinding(
      int32_t userId,
      const std::string &clientId,
      const std::string &redirectUri,
      BoolCallback &&cb
    ) override;
    void clearPendingBinding(int32_t userId, BoolCallback &&cb) override;

  private:
    ::drogon::orm::DbClientPtr dbClient_;
    std::shared_ptr<fulla::common::crypto::IDataEncryptor> dataEncryptor_;
};

}  // namespace fulla::storage::postgres
