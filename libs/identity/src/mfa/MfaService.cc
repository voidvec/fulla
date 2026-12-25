#include <fulla/identity/MfaService.h>
#include <fulla/identity/IMfaRepository.h>
#include <fulla/identity/TotpUtils.h>

namespace fulla::identity
{

MfaService::MfaService(
  std::shared_ptr<IMfaRepository> mfaRepo,
  std::shared_ptr<fulla::common::ports::ICryptoProvider> crypto,
  std::shared_ptr<fulla::common::ports::IClock> clock,
  std::string issuerName
)
    : mfaRepo_(std::move(mfaRepo)),
      crypto_(std::move(crypto)),
      clock_(std::move(clock)),
      issuerName_(std::move(issuerName))
{
}

void MfaService::setSharedReplayClaim(SharedReplayClaimFn fn)
{
    if (replayState_)
    {
        std::lock_guard<std::mutex> lock(replayState_->mutex);
        replayState_->sharedClaim = std::move(fn);
    }
}

void MfaService::setSharedReplayClaimForSecret(SharedReplayClaimForSecretFn fn)
{
    if (replayState_)
    {
        std::lock_guard<std::mutex> lock(replayState_->mutex);
        replayState_->sharedClaimForSecret = std::move(fn);
    }
}

void MfaService::setupSecret(
  int32_t userId,
  const std::string &accountLabel,
  std::function<void(std::optional<MfaSetupResult>)> &&callback
)
{
    if (!mfaRepo_ || !crypto_)
    {
        callback(std::nullopt);
        return;
    }

    std::string secret = totp::generateSecret(*crypto_);
    // totp::generateSecret returns "" when the RNG fails (PR #157 review
    // MAJOR 5) -- never persist or hand out an empty secret.
    if (secret.empty())
    {
        callback(std::nullopt);
        return;
    }
    std::string otpUri = totp::generateOtpAuthUri(secret, accountLabel, issuerName_);

    mfaRepo_->setSecret(userId, secret, [secret, otpUri, callback = std::move(callback)](bool ok) {
        if (!ok)
        {
            callback(std::nullopt);
            return;
        }
        MfaSetupResult result;
        result.secret = secret;
        result.otpAuthUri = otpUri;
        callback(result);
    });
}

void MfaService::verifyAndEnable(
  int32_t userId,
  const std::string &code,
  std::function<void(std::optional<MfaEnableResult>)> &&callback
)
{
    if (!mfaRepo_ || !crypto_ || !clock_)
    {
        callback(std::nullopt);
        return;
    }

    auto mfaRepo = mfaRepo_;
    auto crypto = crypto_;
    auto clock = clock_;
    auto replayState = replayState_;

    mfaRepo_->getMfaData(
      userId,
      [mfaRepo, crypto, clock, replayState, userId, code, callback = std::move(callback)](
        std::optional<MfaData> data
      ) {
          if (!data || data->secret.empty())
          {
              callback(std::nullopt);
              return;
          }

          auto matchedStep = totp::verifyCodeWithStep(data->secret, code, clock->nowSeconds());
          if (!matchedStep)
          {
              callback(std::nullopt);
              return;
          }
          // RFC 6238 section 5.2 MUST (#587): reject a replayed or older
          // time step BEFORE re-enabling. The setup-verify path previously
          // only RECORDED the consumed step, so resubmitting the identical
          // code re-ran the enable and silently rotated the user's live
          // backup codes. Mirrors verifyLoginCode's in-process check;
          // scoped to the active secret so re-enrollment with a fresh
          // secret is not falsely rejected.
          if (replayState)
          {
              std::lock_guard<std::mutex> lock(replayState->mutex);
              auto it = replayState->lastUsedStep.find(userId);
              if (it != replayState->lastUsedStep.end() && it->second.first == data->secret &&
                  *matchedStep <= it->second.second)
              {
                  callback(std::nullopt);
                  return;
              }
          }

          // The enable tail, gated on the shared HA claim verdict (#561):
          // claimed=false means the step was already consumed on another
          // replica — a replay we must refuse, not ignore (#587).
          auto finishWithVerdict =
            [mfaRepo, crypto, userId, callback = std::move(callback)](bool claimed) mutable {
                if (!claimed)
                {
                    callback(std::nullopt);
                    return;
                }
                auto backupCodes = totp::generateBackupCodes(*crypto, 10);
                // generateBackupCodes returns a short vector when the RNG
                // fails (PR #157 review MAJOR 5) -- enabling MFA with fewer
                // codes than promised would silently weaken the recovery
                // surface.
                if (backupCodes.size() != 10)
                {
                    callback(std::nullopt);
                    return;
                }
                std::vector<std::string> hashedCodes;
                hashedCodes.reserve(backupCodes.size());
                for (const auto &bc : backupCodes)
                {
                    hashedCodes.push_back(crypto->sha256Hex(bc));
                }

                mfaRepo->enable(
                  userId,
                  hashedCodes,
                  [backupCodes, callback = std::move(callback)](bool ok) mutable {
                      if (!ok)
                      {
                          callback(std::nullopt);
                          return;
                      }
                      MfaEnableResult result;
                      result.backupCodes = backupCodes;
                      callback(result);
                  }
                );
            };

          // RFC 6238 section 5.2: record the consumed step so the setup
          // code cannot be replayed at login within the skew window, and
          // let the shared HA claim rule on cross-replica replay.
          if (replayState)
          {
              SharedReplayClaimFn sharedClaim;
              SharedReplayClaimForSecretFn sharedClaimForSecret;
              {
                  std::lock_guard<std::mutex> lock(replayState->mutex);
                  replayState->lastUsedStep[userId] = {data->secret, *matchedStep};
                  sharedClaim = replayState->sharedClaim;
                  sharedClaimForSecret = replayState->sharedClaimForSecret;
              }
              if (sharedClaimForSecret)
              {
                  const std::string fp = crypto->sha256Hex(data->secret).substr(0, 16);
                  sharedClaimForSecret(userId, fp, *matchedStep, std::move(finishWithVerdict));
              }
              else if (sharedClaim)
              {
                  sharedClaim(userId, *matchedStep, std::move(finishWithVerdict));
              }
              else
              {
                  finishWithVerdict(true);
              }
              return;
          }

          finishWithVerdict(true);
      }
    );
}

void MfaService::disable(int32_t userId, std::function<void(bool)> &&callback)
{
    if (!mfaRepo_)
    {
        callback(false);
        return;
    }
    if (replayState_)
    {
        std::lock_guard<std::mutex> lock(replayState_->mutex);
        replayState_->lastUsedStep.erase(userId);
    }
    mfaRepo_->disable(userId, std::move(callback));
}

void MfaService::verifyLoginCode(
  int32_t userId,
  const std::string &code,
  std::function<void(bool)> &&callback
)
{
    if (!mfaRepo_ || !clock_)
    {
        callback(false);
        return;
    }

    auto clock = clock_;
    auto crypto = crypto_;
    auto replayState = replayState_;
    mfaRepo_->getMfaData(
      userId,
      [clock, crypto, replayState, userId, code, callback = std::move(callback)](
        std::optional<MfaData> data
      ) {
          if (!data || !data->enabled || data->secret.empty())
          {
              callback(false);
              return;
          }
          auto matchedStep = totp::verifyCodeWithStep(data->secret, code, clock->nowSeconds());
          if (!matchedStep)
          {
              callback(false);
              return;
          }
          // RFC 6238 section 5.2 MUST: reject replayed or older time steps
          // atomically under mutex to prevent concurrent replay races.
          // Scoped to the active secret so out-of-band MFA secret rotation does
          // not falsely reject the first login code of a brand-new secret.
          SharedReplayClaimFn sharedClaim;
          SharedReplayClaimForSecretFn sharedClaimForSecret;
          if (replayState)
          {
              std::lock_guard<std::mutex> lock(replayState->mutex);
              auto it = replayState->lastUsedStep.find(userId);
              if (it != replayState->lastUsedStep.end() && it->second.first == data->secret &&
                  *matchedStep <= it->second.second)
              {
                  callback(false);
                  return;
              }
              replayState->lastUsedStep[userId] = {data->secret, *matchedStep};
              sharedClaim = replayState->sharedClaim;
              sharedClaimForSecret = replayState->sharedClaimForSecret;
          }
          if (sharedClaimForSecret)
          {
              const std::string fp =
                crypto ? crypto->sha256Hex(data->secret).substr(0, 16) : std::string();
              sharedClaimForSecret(userId, fp, *matchedStep, std::function<void(bool)>(callback));
              return;
          }
          if (sharedClaim)
          {
              sharedClaim(userId, *matchedStep, std::function<void(bool)>(callback));
              return;
          }
          callback(true);
      }
    );
}

void MfaService::setPendingBinding(
  int32_t userId,
  const std::string &clientId,
  const std::string &redirectUri,
  std::function<void(bool)> &&callback
)
{
    if (!mfaRepo_)
    {
        callback(false);
        return;
    }
    mfaRepo_->setPendingBinding(userId, clientId, redirectUri, std::move(callback));
}

void MfaService::getPendingBinding(
  int32_t userId,
  std::function<void(std::optional<std::pair<std::string, std::string>>)> &&callback
)
{
    if (!mfaRepo_)
    {
        callback(std::nullopt);
        return;
    }
    mfaRepo_->getMfaData(userId, [callback = std::move(callback)](std::optional<MfaData> data) {
        if (!data)
        {
            callback(std::nullopt);
            return;
        }
        callback(std::make_pair(data->pendingClientId, data->pendingRedirectUri));
    });
}

void MfaService::clearPendingBinding(int32_t userId, std::function<void(bool)> &&callback)
{
    if (!mfaRepo_)
    {
        callback(false);
        return;
    }
    mfaRepo_->clearPendingBinding(userId, std::move(callback));
}

}  // namespace fulla::identity
