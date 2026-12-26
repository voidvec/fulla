{{/* Chart name */}}
{{- define "fulla.name" -}}
{{- .Chart.Name | trunc 63 | trimSuffix "-" -}}
{{- end }}

{{/* Fully qualified release name */}}
{{- define "fulla.fullname" -}}
{{- if contains .Chart.Name .Release.Name -}}
{{- .Release.Name | trunc 63 | trimSuffix "-" -}}
{{- else -}}
{{- printf "%s-%s" .Release.Name .Chart.Name | trunc 63 | trimSuffix "-" -}}
{{- end -}}
{{- end }}

{{/* Common labels */}}
{{- define "fulla.labels" -}}
helm.sh/chart: {{ printf "%s-%s" .Chart.Name .Chart.Version | replace "+" "_" | trunc 63 | trimSuffix "-" }}
app.kubernetes.io/name: {{ include "fulla.name" . }}
app.kubernetes.io/instance: {{ .Release.Name }}
app.kubernetes.io/version: {{ .Chart.AppVersion | quote }}
app.kubernetes.io/managed-by: {{ .Release.Service }}
{{- end }}

{{/* Image tag (defaults to appVersion) */}}
{{- define "fulla.imageTag" -}}
{{- default .Chart.AppVersion .Values.image.tag -}}
{{- end }}

{{- define "fulla.backendImage" -}}
{{- printf "%s/%s-backend:%s" .Values.image.registry .Values.image.prefix (include "fulla.imageTag" .) -}}
{{- end }}

{{- define "fulla.frontendImage" -}}
{{- printf "%s/%s-frontend:%s" .Values.image.registry .Values.image.prefix (include "fulla.imageTag" .) -}}
{{- end }}

{{- define "fulla.adminImage" -}}
{{- printf "%s/%s-admin:%s" .Values.image.registry .Values.image.prefix (include "fulla.imageTag" .) -}}
{{- end }}

{{/* Effective DB / Redis endpoints (in-chart service or external host) */}}
{{- define "fulla.dbHost" -}}
{{- if .Values.postgresql.enabled -}}
{{- printf "%s-postgresql" (include "fulla.fullname" .) -}}
{{- else -}}
{{- required "externalDatabase.host is required when postgresql.enabled=false" .Values.externalDatabase.host -}}
{{- end -}}
{{- end }}

{{- define "fulla.redisHost" -}}
{{- if .Values.redis.enabled -}}
{{- printf "%s-redis" (include "fulla.fullname" .) -}}
{{- else -}}
{{- required "externalRedis.host is required when redis.enabled=false" .Values.externalRedis.host -}}
{{- end -}}
{{- end }}

{{/* Name of the Secret consumed via envFrom */}}
{{- define "fulla.secretName" -}}
{{- default (printf "%s-secrets" (include "fulla.fullname" .)) .Values.secrets.existingSecret -}}
{{- end }}

{{/* Shared envFrom block for backend + migration Job */}}
{{- define "fulla.backendEnvFrom" -}}
envFrom:
  - configMapRef:
      name: {{ include "fulla.fullname" . }}-config
  - secretRef:
      name: {{ include "fulla.secretName" . }}
{{- end }}

{{/*
Hook events for the migration Job and its config/secret copies. With the
in-chart postgres the database does not exist yet during pre-install hooks
(regular resources are only created afterwards), so the first-install
migration runs post-install instead; upgrades always migrate pre-upgrade.
With an external database the Job is a true pre-install gate.
*/}}
{{- define "fulla.migrationHookEvents" -}}
{{- if .Values.postgresql.enabled -}}post-install,pre-upgrade{{- else -}}pre-install,pre-upgrade{{- end -}}
{{- end }}

{{/*
P3-5 H1: Fail-closed HA template guard. Validates multi-replica prerequisites
and total PostgreSQL connection budget at `helm template` / `helm install` time.
*/}}
{{- define "fulla.validateHaConfig" -}}
{{- if .Values.ha.enabled -}}
  {{- if .Values.postgresql.enabled -}}
    {{- fail "ha.enabled=true requires an external PostgreSQL database (set postgresql.enabled=false and externalDatabase.host)" -}}
  {{- end -}}
  {{- if .Values.redis.enabled -}}
    {{- fail "ha.enabled=true requires an external Redis deployment (set redis.enabled=false and externalRedis.host)" -}}
  {{- end -}}
  {{- if not .Values.backend.jwtKey.existingSecret -}}
    {{- fail "ha.enabled=true requires a shared persistent signing key Secret (set backend.jwtKey.existingSecret)" -}}
  {{- end -}}
  {{- if .Values.backend.autoMigrate -}}
    {{- fail "ha.enabled=true forbids backend.autoMigrate=true; migrations must run via the Helm migration Job" -}}
  {{- end -}}
  {{- $minReplicas := int (.Values.backend.autoscaling.enabled | ternary .Values.backend.autoscaling.minReplicas .Values.backend.replicaCount) -}}
  {{- if lt $minReplicas 2 -}}
    {{- fail "ha.enabled=true requires at least 2 backend replicas (backend.replicaCount >= 2 or backend.autoscaling.minReplicas >= 2)" -}}
  {{- end -}}
{{- end -}}
{{- if and .Values.backend.podDisruptionBudget.enabled (not (kindIs "invalid" .Values.backend.podDisruptionBudget.minAvailable)) (not (kindIs "invalid" .Values.backend.podDisruptionBudget.maxUnavailable)) -}}
  {{- fail "backend.podDisruptionBudget.minAvailable and maxUnavailable are mutually exclusive" -}}
{{- end -}}
{{- $maxReplicas := int (.Values.backend.autoscaling.enabled | ternary .Values.backend.autoscaling.maxReplicas .Values.backend.replicaCount) -}}
{{- $surge := 1 -}}
{{- if and .Values.backend.rollingUpdate (not (kindIs "invalid" .Values.backend.rollingUpdate.maxSurge)) (not (kindIs "string" .Values.backend.rollingUpdate.maxSurge)) -}}
  {{- $surge = int .Values.backend.rollingUpdate.maxSurge -}}
{{- end -}}
{{- $peakReplicas := add $maxReplicas $surge -}}
{{- $dbPool := int .Values.backend.dbPoolSize -}}
{{- $budget := int .Values.ha.dbMaxConnectionsBudget -}}
{{- if gt (mul $peakReplicas $dbPool) $budget -}}
  {{- fail (printf "DB connection budget exceeded: (maxReplicas(%d) + maxSurge(%d)) * backend.dbPoolSize(%d) = %d > ha.dbMaxConnectionsBudget(%d)" $maxReplicas $surge $dbPool (mul $peakReplicas $dbPool) $budget) -}}
{{- end -}}
{{- end }}

{{/*
Compliance keys: fail closed at render time. The server treats a malformed
FULLA_DATA_ENCRYPTION_KEYS / FULLA_EMAIL_BLIND_INDEX_KEY as "feature off"
and only logs an error (IdentityAssembly.cc), so a typo would run the
deployment unencrypted without anyone noticing. The checks mirror the
server's parser -- kid: 1-64 characters from A-Za-z0-9._-, key: 64 hex
chars, the active kid must be in the ring -- but reject ring entries the
server would silently skip. Only checked when this chart renders the
Secret: keys supplied through secrets.existingSecret are not visible here.
*/}}
{{- define "fulla.validateComplianceConfig" -}}
{{- if not .Values.secrets.existingSecret -}}
{{- $ring := .Values.secrets.dataEncryptionKeys | default "" -}}
{{- $active := .Values.backend.dataEncryptionActiveKid | default "" -}}
{{- $blind := .Values.secrets.emailBlindIndexKey | default "" -}}
{{- if and $active (not $ring) -}}
{{- fail "backend.dataEncryptionActiveKid is set but secrets.dataEncryptionKeys is empty: set both or neither (an active kid without a key ring leaves field encryption off)" -}}
{{- end -}}
{{- if $ring -}}
{{- $kids := list -}}
{{- range $item := splitList "," $ring -}}
{{- $parts := splitList ":" $item -}}
{{- if and (eq (len $parts) 2) (regexMatch "^[A-Za-z0-9._-]{1,64}$" (index $parts 0)) (regexMatch "^[0-9a-fA-F]{64}$" (index $parts 1)) -}}
{{- $kids = append $kids (index $parts 0) -}}
{{- else -}}
{{- fail (printf "secrets.dataEncryptionKeys: entry %q is not <kid>:<64 hex chars> (kid: 1-64 characters from A-Za-z0-9._-); the server would skip it" $item) -}}
{{- end -}}
{{- end -}}
{{- if eq (len $kids) 0 -}}
{{- fail "secrets.dataEncryptionKeys has no <kid>:<64 hex chars> entry" -}}
{{- end -}}
{{- if and $active (not (has $active $kids)) -}}
{{- fail (printf "backend.dataEncryptionActiveKid %q is not a kid of secrets.dataEncryptionKeys (%s); field encryption would stay off" $active (join ", " $kids)) -}}
{{- end -}}
{{- end -}}
{{- if and $blind (not (regexMatch "^[0-9a-fA-F]{64}$" $blind)) -}}
{{- fail "secrets.emailBlindIndexKey must be 64 hex characters (32 bytes); the server would leave the email blind index off" -}}
{{- end -}}
{{- end -}}
{{- end }}

{{/*
Backend environment (non-secret), shared verbatim between the regular
ConfigMap and the migration hook's copy. Mirrors the fulla-backend env
block of deploy/docker/docker-compose.prod.yml.
*/}}
{{- define "fulla.backendConfigData" -}}
{{- include "fulla.validateHaConfig" . -}}
{{- include "fulla.validateComplianceConfig" . -}}
FULLA_ENV: {{ .Values.backend.env | quote }}
FULLA_HA_MODE: {{ .Values.ha.enabled | toString | quote }}
{{- if .Values.ha.enabled }}
FULLA_SESSION_STORE: "redis"
FULLA_SHARED_STATE_BACKEND: "redis"
{{- end }}
FULLA_DB_POOL_SIZE: {{ .Values.backend.dbPoolSize | toString | quote }}
FULLA_REDIS_POOL_SIZE: {{ .Values.backend.redisPoolSize | toString | quote }}
FULLA_ISSUER: {{ .Values.backend.issuer | quote }}
{{- if .Values.backend.jwtKey.existingSecret }}
FULLA_JWT_KEY_PATH: {{ printf "/app/keys/%s" .Values.backend.jwtKey.keyName | quote }}
{{- else }}
FULLA_JWT_KEY_PATH: ""
{{- end }}
FULLA_DB_HOST: {{ include "fulla.dbHost" . | quote }}
FULLA_DB_PORT: {{ (.Values.postgresql.enabled | ternary 5432 .Values.externalDatabase.port) | toString | quote }}
FULLA_DB_NAME: {{ .Values.externalDatabase.name | quote }}
FULLA_DB_USER: {{ .Values.externalDatabase.user | quote }}
FULLA_REDIS_HOST: {{ include "fulla.redisHost" . | quote }}
FULLA_REDIS_PORT: {{ (.Values.redis.enabled | ternary 6379 .Values.externalRedis.port) | toString | quote }}
FULLA_LISTEN_PORT: {{ .Values.backend.listenPort | toString | quote }}
FULLA_FRONTEND_URL: {{ .Values.backend.frontendUrl | quote }}
FULLA_CORS_ALLOW_ORIGINS: {{ .Values.backend.corsAllowOrigins | quote }}
{{/* `default ""`: coalesce returns nil when both keys are empty, and quote
     drops nil -- without it this line renders as a YAML null, which
     Kubernetes rejects in ConfigMap.data. */}}
FULLA_PORTAL_REDIRECT_URI: {{ coalesce .Values.backend.portalRedirectUri .Values.backend.vueRedirectUri | default "" | quote }}
FULLA_GOOGLE_REDIRECT_URI: {{ .Values.backend.googleRedirectUri | quote }}
FULLA_DATA_ENCRYPTION_ACTIVE_KID: {{ .Values.backend.dataEncryptionActiveKid | quote }}
FULLA_AUDIT_CHAIN_STREAM_ID: {{ .Values.backend.auditChainStreamId | quote }}
FULLA_AUTO_MIGRATE: {{ .Values.backend.autoMigrate | toString | quote }}
DETAILED_VALIDATION_ERRORS: {{ .Values.backend.detailedValidationErrors | quote }}
FULLA_GITHUB_CLIENT_ID: {{ .Values.backend.githubClientId | quote }}
FULLA_GOOGLE_CLIENT_ID: {{ .Values.backend.googleClientId | quote }}
FULLA_WECHAT_APPID: {{ .Values.backend.wechatAppid | quote }}
FULLA_SMTP_HOST: {{ .Values.backend.smtp.host | quote }}
FULLA_SMTP_PORT: {{ .Values.backend.smtp.port | toString | quote }}
FULLA_SMTP_USER: {{ .Values.backend.smtp.user | quote }}
FULLA_SMTP_FROM_NAME: {{ .Values.backend.smtp.fromName | quote }}
FULLA_SMTP_SSL: {{ .Values.backend.smtp.ssl | quote }}
FULLA_ADMIN_CONSOLE_REDIRECT_URI: {{ .Values.backend.adminConsoleRedirectUri | default (printf "%s/admin/callback" (trimSuffix "/" .Values.backend.frontendUrl)) | quote }}
FULLA_OAUTH2_LOGIN_URL: {{ .Values.backend.oauth2LoginUrl | quote }}
FULLA_OAUTH2_CONSENT_URL: {{ .Values.backend.oauth2ConsentUrl | quote }}
FULLA_WEBAUTHN_RP_ID: {{ .Values.backend.webauthn.rpId | quote }}
FULLA_WEBAUTHN_RP_NAME: {{ .Values.backend.webauthn.rpName | quote }}
FULLA_WEBAUTHN_RP_ORIGINS: {{ .Values.backend.webauthn.rpOrigins | quote }}
FULLA_EXTERNAL_TIER_DOMESTIC: {{ .Values.backend.providerTiers.domestic | toString | quote }}
FULLA_EXTERNAL_TIER_INTERNATIONAL: {{ .Values.backend.providerTiers.international | toString | quote }}
FULLA_MFA_TOTP_ISSUER: {{ .Values.backend.mfaTotpIssuer | quote }}
FULLA_BOOTSTRAP_ADMIN_EMAIL: {{ .Values.backend.bootstrapAdminEmail | quote }}
FULLA_RATE_LIMIT_BACKEND: {{ .Values.backend.sharedStateBackends.rateLimit | quote }}
FULLA_CONSENT_CHALLENGE_BACKEND: {{ .Values.backend.sharedStateBackends.consentChallenge | quote }}
FULLA_SESSION_STATE_BACKEND: {{ .Values.backend.sharedStateBackends.sessionState | quote }}
FULLA_WEBAUTHN_CHALLENGE_BACKEND: {{ .Values.backend.sharedStateBackends.webauthnChallenge | quote }}
FULLA_OPEN_PLATFORM_ENABLED: {{ ternary 1 0 .Values.backend.openPlatform.enabled | toString | quote }}
FULLA_OPEN_PLATFORM_REQUIRE_ORG: {{ ternary 1 0 .Values.backend.openPlatform.requireOrg | toString | quote }}
FULLA_OPEN_PLATFORM_MAX_APPS_PER_USER: {{ .Values.backend.openPlatform.maxAppsPerUser | toString | quote }}
FULLA_OPEN_PLATFORM_MAX_ORG_APPS: {{ .Values.backend.openPlatform.maxOrgApps | toString | quote }}
FULLA_OPEN_PLATFORM_MAX_ORGS_PER_USER: {{ .Values.backend.openPlatform.maxOrgsPerUser | toString | quote }}
FULLA_OPEN_PLATFORM_MAX_REDIRECT_URIS: {{ .Values.backend.openPlatform.maxRedirectUris | toString | quote }}
FULLA_OPEN_PLATFORM_CREATION_RATE_PER_DAY: {{ .Values.backend.openPlatform.creationRatePerDay | toString | quote }}
FULLA_VAULT_ADDR: {{ .Values.backend.vault.addr | quote }}
FULLA_VAULT_SECRET_ID_FILE: {{ .Values.backend.vault.secretIdFile | quote }}
FULLA_LOG_FORMAT: {{ .Values.backend.observability.logFormat | quote }}
FULLA_OTEL_ENABLED: {{ .Values.backend.observability.otelEnabled | quote }}
FULLA_OTEL_ENDPOINT: {{ .Values.backend.observability.otelEndpoint | quote }}
FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED: {{ ternary 1 0 .Values.backend.coroutines.migratedRoutesEnabled | toString | quote }}
{{- end }}

{{/*
Secret env (stringData) for the migration hook only: what --migrate-only
needs to load and validate its configuration and reach the database -- the
same three entries the compose `migrate` service gets. The hook Secret is
retained in etcd until the next install/upgrade (hook-delete-policy
before-hook-creation), so the backend's other credentials stay out of it.
Only rendered when secrets.existingSecret is unset.
*/}}
{{- define "fulla.migrationSecretData" -}}
FULLA_DB_PASSWORD: {{ required "secrets.dbPassword is required (or set secrets.existingSecret)" .Values.secrets.dbPassword | quote }}
FULLA_REDIS_PASSWORD: {{ required "secrets.redisPassword is required (or set secrets.existingSecret)" .Values.secrets.redisPassword | quote }}
FULLA_PORTAL_CLIENT_SECRET: {{ required "secrets.portalClientSecret is required (or set secrets.existingSecret; secrets.vueClientSecret is the deprecated spelling)" (coalesce .Values.secrets.portalClientSecret .Values.secrets.vueClientSecret) | quote }}
{{- end }}

{{/*
Backend secret env (stringData) of the backend's own Secret: the migration
minimum plus what only the running server uses. Only rendered when
secrets.existingSecret is unset.
*/}}
{{- define "fulla.backendSecretData" -}}
{{- include "fulla.migrationSecretData" . }}
FULLA_GITHUB_CLIENT_SECRET: {{ .Values.secrets.githubClientSecret | quote }}
FULLA_GOOGLE_CLIENT_SECRET: {{ .Values.secrets.googleClientSecret | quote }}
FULLA_WECHAT_SECRET: {{ .Values.secrets.wechatSecret | quote }}
FULLA_SMTP_PASSWORD: {{ .Values.secrets.smtpPassword | quote }}
FULLA_BOOTSTRAP_ADMIN_PASSWORD: {{ .Values.secrets.bootstrapAdminPassword | quote }}
FULLA_DATA_ENCRYPTION_KEYS: {{ .Values.secrets.dataEncryptionKeys | quote }}
FULLA_EMAIL_BLIND_INDEX_KEY: {{ .Values.secrets.emailBlindIndexKey | quote }}
FULLA_VAULT_ROLE_ID: {{ .Values.secrets.vaultRoleId | quote }}
FULLA_VAULT_SECRET_ID: {{ .Values.secrets.vaultSecretId | quote }}
{{- end }}
