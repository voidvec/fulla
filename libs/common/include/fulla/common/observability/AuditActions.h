// Audit event vocabulary shared by emitters and event-name consumers.
// Values preserve the stored audit trail, including the historical uppercase
// SOCIAL_LOGIN_TOKEN_ISSUED value. The sink interface stays string-based, so
// the compiler cannot reject drift: tools/arch-guard/audit_event_guard.py
// (CI static checks) enforces that every declared constant is registered in
// kAllEvents and that audit emitters pass registry constants, not literals.

#pragma once

#include <array>
#include <string_view>

namespace fulla::common::observability::audit_events
{

// ---- authentication / session -------------------------------------------
inline constexpr char kLoginSuccess[] = "login_success";
inline constexpr char kLoginFailure[] = "login_failure";
inline constexpr char kBackchannelLogout[] = "backchannel_logout";
inline constexpr char kSessionRevoked[] = "session_revoked";
inline constexpr char kParSubmitted[] = "par_submitted";
inline constexpr char kParRejected[] = "par_rejected";

// ---- token lifecycle ----------------------------------------------------
inline constexpr char kTokenIssued[] = "token_issued";
inline constexpr char kTokenExchanged[] = "token_exchanged";
inline constexpr char kTokenExchangeDenied[] = "token_exchange_denied";
inline constexpr char kTokenRefreshed[] = "token_refreshed";
inline constexpr char kTokenRevoked[] = "token_revoked";
inline constexpr char kRefreshTokenReuseDetected[] = "refresh_token_reuse_detected";
inline constexpr char kRefreshSubjectNormalizationFailed[] = "refresh_subject_normalization_failed";
// Historical stored casing is preserved.
inline constexpr char kSocialLoginTokenIssued[] = "SOCIAL_LOGIN_TOKEN_ISSUED";

// ---- MFA / WebAuthn -----------------------------------------------------
inline constexpr char kMfaEnabled[] = "mfa_enabled";
inline constexpr char kMfaDisabled[] = "mfa_disabled";
inline constexpr char kMfaVerified[] = "mfa_verified";
inline constexpr char kMfaBackupCodeUsed[] = "mfa_backup_code_used";
inline constexpr char kWebauthnRegistered[] = "webauthn_registered";
inline constexpr char kWebauthnAuthenticated[] = "webauthn_authenticated";
inline constexpr char kWebauthnCredentialDeleted[] = "webauthn_credential_deleted";
inline constexpr char kWebauthnCloneDetected[] = "webauthn_clone_detected";

// ---- account self-service / credentials ---------------------------------
inline constexpr char kPasswordChanged[] = "password_changed";
inline constexpr char kPasswordChangeFailed[] = "password_change_failed";
inline constexpr char kPasswordReset[] = "password_reset";
inline constexpr char kProfileUpdated[] = "profile_updated";
inline constexpr char kAccountDeleted[] = "account_deleted";
inline constexpr char kSocialAccountLinked[] = "social_account_linked";
inline constexpr char kSocialAccountLinkFailed[] = "social_account_link_failed";
inline constexpr char kSocialAccountUnlinked[] = "social_account_unlinked";
inline constexpr char kSocialAccountUnlinkBlocked[] = "social_account_unlink_blocked";
inline constexpr char kAppAuthorizationRevoked[] = "app_authorization_revoked";
inline constexpr char kUserDataExported[] = "user_data_exported";

// ---- admin surface -------------------------------------------------------
inline constexpr char kUserCreate[] = "user_create";
inline constexpr char kUserUpdate[] = "user_update";
inline constexpr char kUserDelete[] = "user_delete";
// P2-5b: one event per bulk import (details: mode, total, created, skipped,
// failed); every created user also gets its own kUserCreate row.
inline constexpr char kUserImportCompleted[] = "user_import_completed";
// P2-5c: system-level invite-only registration. One event per admin action
// (created / revoked) and one per redemption at /api/register.
inline constexpr char kRegistrationInvitationCreated[] = "registration_invitation_created";
inline constexpr char kRegistrationInvitationRevoked[] = "registration_invitation_revoked";
inline constexpr char kRegistrationInvitationUsed[] = "registration_invitation_used";
inline constexpr char kRolePermissionsUpdated[] = "role_permissions_updated";
inline constexpr char kScopeUpdated[] = "scope_updated";
inline constexpr char kClaimMappingCreated[] = "claim_mapping_created";
inline constexpr char kClaimMappingUpdated[] = "claim_mapping_updated";
inline constexpr char kClaimMappingDeleted[] = "claim_mapping_deleted";
inline constexpr char kEmailTemplateDeleted[] = "email_template_deleted";
inline constexpr char kEmailTemplateUpdated[] = "email_template_updated";
inline constexpr char kEmailTestSent[] = "email_test_sent";
inline constexpr char kAuditExported[] = "audit_exported";
inline constexpr char kClientRegistered[] = "client_registered";
inline constexpr char kClientSuspended[] = "client_suspended";
inline constexpr char kClientResumed[] = "client_resumed";
inline constexpr char kDelegationPolicyCreated[] = "delegation_policy_created";
inline constexpr char kDelegationPolicyUpdated[] = "delegation_policy_updated";
inline constexpr char kDelegationPolicyDeleted[] = "delegation_policy_deleted";
inline constexpr char kUserRolesAssigned[] = "user_roles_assigned";
inline constexpr char kJwkRotated[] = "jwk_rotated";
inline constexpr char kJwkRevoked[] = "jwk_revoked";
inline constexpr char kUpstreamProviderCreated[] = "upstream_provider_created";
inline constexpr char kUpstreamProviderUpdated[] = "upstream_provider_updated";
inline constexpr char kUpstreamProviderDeleted[] = "upstream_provider_deleted";
inline constexpr char kWebhookCreated[] = "webhook_created";
inline constexpr char kWebhookUpdated[] = "webhook_updated";
inline constexpr char kWebhookSecretRotated[] = "webhook_secret_rotated";
inline constexpr char kWebhookDeleted[] = "webhook_deleted";

// ---- open platform (self-registered applications) ------------------------
inline constexpr char kApplicationCreated[] = "application_created";
inline constexpr char kApplicationSecretRotated[] = "application_secret_rotated";
inline constexpr char kApplicationTransferred[] = "application_transferred";
inline constexpr char kApplicationDeleted[] = "application_deleted";

// ---- organizations --------------------------------------------------------
inline constexpr char kOrganizationCreated[] = "organization_created";
inline constexpr char kOrgUpdated[] = "org_updated";
inline constexpr char kOrgDeleted[] = "org_deleted";
inline constexpr char kOrgOwnershipTransferred[] = "org_ownership_transferred";
inline constexpr char kOrgMemberRemoved[] = "org_member_removed";
inline constexpr char kOrgMemberLeft[] = "org_member_left";
inline constexpr char kOrgInvitationCreated[] = "org_invitation_created";
inline constexpr char kOrgInvitationRevoked[] = "org_invitation_revoked";
inline constexpr char kOrgConsentRevoked[] = "org_consent_revoked";
inline constexpr char kOrgConsentRequestFiled[] = "org_consent_request_filed";
inline constexpr char kOrgConsentRequestRejected[] = "org_consent_request_rejected";
inline constexpr char kOrgConsentRequestApproved[] = "org_consent_request_approved";
inline constexpr char kOrgConsentRequestWithdrawn[] = "org_consent_request_withdrawn";
// P2-5a (I18): outcome of the consent-request e-mail notification (one event
// per dispatch, never per recipient).
inline constexpr char kOrgConsentRequestNotificationSent[] =
  "org_consent_request_notification_sent";
inline constexpr char kOrgConsentRequestNotificationFailed[] =
  "org_consent_request_notification_failed";
inline constexpr char kOrgSuccessorNominated[] = "org_successor_nominated";
inline constexpr char kOrgSuccessorAccepted[] = "org_successor_accepted";
inline constexpr char kOrgSuccessorNominationWithdrawn[] = "org_successor_nomination_withdrawn";
inline constexpr char kOrgSuccessorAutoEffected[] = "org_successor_auto_effected";

// ---- SCIM 2.0 provisioning (P2-6) ----------------------------------------
inline constexpr char kScimUserProvisioned[] = "scim_user_provisioned";
inline constexpr char kScimUserUpdated[] = "scim_user_updated";
inline constexpr char kScimUserDeprovisioned[] = "scim_user_deprovisioned";
inline constexpr char kScimUserDeleted[] = "scim_user_deleted";
inline constexpr char kScimGroupCreated[] = "scim_group_created";
inline constexpr char kScimGroupUpdated[] = "scim_group_updated";
inline constexpr char kScimGroupDeleted[] = "scim_group_deleted";

// The closed set: every declared constant, no more and no less. Byte-sorted
// by VALUE (uppercase SOCIAL_LOGIN_TOKEN_ISSUED sorts first); AuditActionsTest
// and the arch-guard both enforce membership and ordering, so binary-search
// validation stays available.
inline constexpr std::array<std::string_view, 95> kAllEvents{
  kSocialLoginTokenIssued,
  kAccountDeleted,
  kAppAuthorizationRevoked,
  kApplicationCreated,
  kApplicationDeleted,
  kApplicationSecretRotated,
  kApplicationTransferred,
  kAuditExported,
  kBackchannelLogout,
  kClaimMappingCreated,
  kClaimMappingDeleted,
  kClaimMappingUpdated,
  kClientRegistered,
  kClientResumed,
  kClientSuspended,
  kDelegationPolicyCreated,
  kDelegationPolicyDeleted,
  kDelegationPolicyUpdated,
  kEmailTemplateDeleted,
  kEmailTemplateUpdated,
  kEmailTestSent,
  kJwkRevoked,
  kJwkRotated,
  kLoginFailure,
  kLoginSuccess,
  kMfaBackupCodeUsed,
  kMfaDisabled,
  kMfaEnabled,
  kMfaVerified,
  kOrgConsentRequestApproved,
  kOrgConsentRequestFiled,
  kOrgConsentRequestNotificationFailed,
  kOrgConsentRequestNotificationSent,
  kOrgConsentRequestRejected,
  kOrgConsentRequestWithdrawn,
  kOrgConsentRevoked,
  kOrgDeleted,
  kOrgInvitationCreated,
  kOrgInvitationRevoked,
  kOrgMemberLeft,
  kOrgMemberRemoved,
  kOrgOwnershipTransferred,
  kOrgSuccessorAccepted,
  kOrgSuccessorAutoEffected,
  kOrgSuccessorNominated,
  kOrgSuccessorNominationWithdrawn,
  kOrgUpdated,
  kOrganizationCreated,
  kParRejected,
  kParSubmitted,
  kPasswordChangeFailed,
  kPasswordChanged,
  kPasswordReset,
  kProfileUpdated,
  kRefreshSubjectNormalizationFailed,
  kRefreshTokenReuseDetected,
  kRegistrationInvitationCreated,
  kRegistrationInvitationRevoked,
  kRegistrationInvitationUsed,
  kRolePermissionsUpdated,
  kScimGroupCreated,
  kScimGroupDeleted,
  kScimGroupUpdated,
  kScimUserDeleted,
  kScimUserDeprovisioned,
  kScimUserProvisioned,
  kScimUserUpdated,
  kScopeUpdated,
  kSessionRevoked,
  kSocialAccountLinkFailed,
  kSocialAccountLinked,
  kSocialAccountUnlinkBlocked,
  kSocialAccountUnlinked,
  kTokenExchangeDenied,
  kTokenExchanged,
  kTokenIssued,
  kTokenRefreshed,
  kTokenRevoked,
  kUpstreamProviderCreated,
  kUpstreamProviderDeleted,
  kUpstreamProviderUpdated,
  kUserCreate,
  kUserDataExported,
  kUserDelete,
  kUserImportCompleted,
  kUserRolesAssigned,
  kUserUpdate,
  kWebauthnAuthenticated,
  kWebauthnCloneDetected,
  kWebauthnCredentialDeleted,
  kWebauthnRegistered,
  kWebhookCreated,
  kWebhookDeleted,
  kWebhookSecretRotated,
  kWebhookUpdated,
};

static_assert(kAllEvents.size() == 95, "register new audit events in kAllEvents");

// True iff `name` is a registered event value. No production caller yet;
// emitters should use the constants directly instead of validating strings.
inline constexpr bool isKnownEvent(std::string_view name)
{
    for (auto event : kAllEvents)
    {
        if (event == name)
            return true;
    }
    return false;
}

}  // namespace fulla::common::observability::audit_events
