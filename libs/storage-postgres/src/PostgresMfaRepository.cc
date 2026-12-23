#include <fulla/storage/postgres/PostgresMfaRepository.h>

#include <drogon/drogon.h>
#include <json/json.h>

#include <fulla/storage/postgres/models/Users.h>

namespace fulla::storage::postgres
{

using namespace ::drogon::orm;
using fulla::identity::MfaData;
using drogon_model::fulla_db::Users;

void PostgresMfaRepository::getMfaData(int32_t userId, MfaDataCallback &&cb)
{
    if (!dbClient_)
    {
        cb(std::nullopt);
        return;
    }
    auto sharedCb = std::make_shared<MfaDataCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, dataEncryptor = dataEncryptor_](const Users &user) {
              MfaData data;
              data.secret = user.getValueOfMfaSecret();
              if (data.secret.rfind(fulla::common::crypto::kEnvelopePrefix, 0) == 0)
              {
                  if (!dataEncryptor)
                  {
                      LOG_ERROR << "PostgresMfaRepository::getMfaData: encrypted mfa_secret found "
                                   "but no IDataEncryptor is configured";
                      (*sharedCb)(std::nullopt);
                      return;
                  }
                  auto decrypted = dataEncryptor->decrypt(
                    data.secret, "users.mfa_secret:" + user.getValueOfPublicSub()
                  );
                  if (!decrypted.has_value())
                  {
                      LOG_ERROR << "PostgresMfaRepository::getMfaData: failed to decrypt "
                                   "mfa_secret for user="
                                << user.getValueOfPublicSub();
                      (*sharedCb)(std::nullopt);
                      return;
                  }
                  data.secret = std::move(*decrypted);
              }
              data.enabled = user.getValueOfMfaEnabled();
              auto backupCodes = user.getMfaBackupCodes();
              if (backupCodes && !backupCodes->empty())
              {
                  Json::CharReaderBuilder builder;
                  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
                  Json::Value arr;
                  std::string errs;
                  if (
                    reader->parse(
                      backupCodes->data(), backupCodes->data() + backupCodes->size(), &arr, &errs
                    ) &&
                    arr.isArray()
                  )
                  {
                      for (const auto &code : arr)
                          data.hashedBackupCodes.push_back(code.asString());
                  }
              }
              auto pendingCid = user.getMfaPendingClientId();
              data.pendingClientId = pendingCid ? *pendingCid : "";
              auto pendingUri = user.getMfaPendingRedirectUri();
              data.pendingRedirectUri = pendingUri ? *pendingUri : "";
              (*sharedCb)(data);
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(std::nullopt); }
        );
    }
    catch (...)
    {
        (*sharedCb)(std::nullopt);
    }
}

void PostgresMfaRepository::setSecret(int32_t userId, const std::string &secret, BoolCallback &&cb)
{
    if (!dbClient_)
    {
        cb(false);
        return;
    }
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, secret, self = shared_from_this()](const Users &user) {
              Users updated = user;
              std::string storedSecret = secret;
              if (self->dataEncryptor_)
              {
                  auto encrypted = self->dataEncryptor_->encrypt(
                    secret, "users.mfa_secret:" + user.getValueOfPublicSub()
                  );
                  if (!encrypted.has_value())
                  {
                      LOG_ERROR << "PostgresMfaRepository::setSecret: encryption failed for user="
                                << user.getValueOfPublicSub();
                      (*sharedCb)(false);
                      return;
                  }
                  storedSecret = std::move(*encrypted);
              }
              updated.setMfaSecret(storedSecret);
              try
              {
                  Mapper<Users>(self->dbClient_)
                    .update(
                      updated,
                      [sharedCb](const size_t) { (*sharedCb)(true); },
                      [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
                    );
              }
              catch (...)
              {
                  (*sharedCb)(false);
              }
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
        );
    }
    catch (...)
    {
        (*sharedCb)(false);
    }
}

void PostgresMfaRepository::enable(
  int32_t userId,
  const std::vector<std::string> &hashedBackupCodes,
  BoolCallback &&cb
)
{
    if (!dbClient_)
    {
        cb(false);
        return;
    }
    Json::Value arr(Json::arrayValue);
    for (const auto &code : hashedBackupCodes)
        arr.append(code);
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    std::string hashedCodesStr = Json::writeString(writer, arr);

    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, hashedCodesStr, self = shared_from_this()](const Users &user) {
              Users updated = user;
              updated.setMfaEnabled(true);
              updated.setMfaBackupCodes(hashedCodesStr);
              try
              {
                  Mapper<Users>(self->dbClient_)
                    .update(
                      updated,
                      [sharedCb](const size_t) { (*sharedCb)(true); },
                      [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
                    );
              }
              catch (...)
              {
                  (*sharedCb)(false);
              }
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
        );
    }
    catch (...)
    {
        (*sharedCb)(false);
    }
}

void PostgresMfaRepository::disable(int32_t userId, BoolCallback &&cb)
{
    if (!dbClient_)
    {
        cb(false);
        return;
    }
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, self = shared_from_this()](const Users &user) {
              Users updated = user;
              updated.setMfaEnabled(false);
              updated.setMfaSecretToNull();
              updated.setMfaBackupCodesToNull();
              try
              {
                  Mapper<Users>(self->dbClient_)
                    .update(
                      updated,
                      [sharedCb](const size_t) { (*sharedCb)(true); },
                      [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
                    );
              }
              catch (...)
              {
                  (*sharedCb)(false);
              }
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
        );
    }
    catch (...)
    {
        (*sharedCb)(false);
    }
}

void PostgresMfaRepository::setPendingBinding(
  int32_t userId,
  const std::string &clientId,
  const std::string &redirectUri,
  BoolCallback &&cb
)
{
    if (!dbClient_)
    {
        cb(false);
        return;
    }
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, clientId, redirectUri, self = shared_from_this()](const Users &user) {
              Users updated = user;
              updated.setMfaPendingClientId(clientId);
              updated.setMfaPendingRedirectUri(redirectUri);
              try
              {
                  Mapper<Users>(self->dbClient_)
                    .update(
                      updated,
                      [sharedCb](const size_t) { (*sharedCb)(true); },
                      [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
                    );
              }
              catch (...)
              {
                  (*sharedCb)(false);
              }
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
        );
    }
    catch (...)
    {
        (*sharedCb)(false);
    }
}

void PostgresMfaRepository::clearPendingBinding(int32_t userId, BoolCallback &&cb)
{
    if (!dbClient_)
    {
        cb(false);
        return;
    }
    auto sharedCb = std::make_shared<BoolCallback>(std::move(cb));

    try
    {
        Mapper<Users> mapper(dbClient_);
        mapper.findOne(
          Criteria(Users::Cols::_id, CompareOperator::EQ, userId) &&
            Criteria(Users::Cols::_deleted_at, CompareOperator::IsNull),
          [sharedCb, self = shared_from_this()](const Users &user) {
              Users updated = user;
              updated.setMfaPendingClientIdToNull();
              updated.setMfaPendingRedirectUriToNull();
              try
              {
                  Mapper<Users>(self->dbClient_)
                    .update(
                      updated,
                      [sharedCb](const size_t) { (*sharedCb)(true); },
                      [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
                    );
              }
              catch (...)
              {
                  (*sharedCb)(false);
              }
          },
          [sharedCb](const DrogonDbException &) { (*sharedCb)(false); }
        );
    }
    catch (...)
    {
        (*sharedCb)(false);
    }
}

}  // namespace fulla::storage::postgres
