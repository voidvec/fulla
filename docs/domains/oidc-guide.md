# OpenID Connect (OIDC) Integration Guide

This guide describes how to integrate this OAuth2 service into your application as an OIDC Provider.

## 1. Discovery Endpoint

The OIDC discovery endpoint provides all configuration information about the Provider:

```
GET /.well-known/openid-configuration
```

Example response:

```json
{
  "issuer": "https://your-domain.com",
  "authorization_endpoint": "https://your-domain.com/oauth2/authorize",
  "pushed_authorization_request_endpoint": "https://your-domain.com/oauth2/par",
  "token_endpoint": "https://your-domain.com/oauth2/token",
  "userinfo_endpoint": "https://your-domain.com/oauth2/userinfo",
  "jwks_uri": "https://your-domain.com/.well-known/jwks.json",
  "response_types_supported": ["code"],
  "grant_types_supported": ["authorization_code", "client_credentials", "refresh_token", "urn:ietf:params:oauth:grant-type:device_code", "urn:ietf:params:oauth:grant-type:token-exchange"],
  "token_endpoint_auth_methods_supported": ["client_secret_basic", "client_secret_post", "private_key_jwt", "none"],
  "subject_types_supported": ["public"],
  "id_token_signing_alg_values_supported": ["RS256"],
  "scopes_supported": ["openid", "profile", "email", "offline_access"]
}
```

## 2. JWKS Endpoint

The JSON Web Key Set endpoint provides the public keys used to verify `id_token` signatures:

```
GET /.well-known/jwks.json
```

Example response:

```json
{
  "keys": [
    {
      "kty": "RSA",
      "use": "sig",
      "alg": "RS256",
      "kid": "default-key-id",
      "n": "<base64url-encoded modulus>",
      "e": "AQAB"
    }
  ]
}
```

## 3. id_token Format

The `id_token` is an RS256-signed JWT containing the following standard claims:

| Claim | Description | Example |
|-------|------|------|
| `iss` | Issuer | `https://your-domain.com` |
| `sub` | Unique user identifier (UUID public_sub) | `550e8400-e29b-41d4-a716-446655440000` |
| `aud` | Audience (Client ID) | `your-client-id` |
| `exp` | Expiration time (Unix timestamp) | `1700000000` |
| `iat` | Issued-at time (Unix timestamp) | `1699996400` |
| `nonce` | The nonce value sent in the request | `abc123` |

Depending on the request it may also contain:

- **authentication context**: `auth_time` (emitted whenever available),
  `amr` (e.g. `["pwd", "mfa"]`), `acr` (`"1"` password-only / `"2"` MFA)
- **org scope with an organization context** (v1.4.0): `org_ctx` — an object
  `{ org_id, org_name, roles[] }` describing the active organization bound to
  this authorization and the caller's current membership roles in it. Present
  only when the authorize request carried a valid `org_id` and the client
  requested the `org` scope; membership is re-checked at issuance, so the
  claim disappears once membership ends. The same `org_ctx` object appears in
  the userinfo response.

Profile and email claims (`name`, `preferred_username`, `email`,
`email_verified`) are **not** placed in the id_token — request them from the
userinfo endpoint with the corresponding `profile` / `email` scopes (see §5).

## 4. Verifying the id_token

### 4.1 Verification Steps

1. **Decode the JWT header**: extract `kid` (Key ID) and `alg` (should be RS256)
2. **Fetch the public key**: retrieve the public key matching the `kid` from the JWKS endpoint
3. **Verify the signature**: verify the JWT signature with the RSA public key
4. **Verify the claims**:
   - `iss` must match your configured Issuer URL
   - `aud` must include your Client ID
   - `exp` must be in the future
   - `nonce` must match the value you sent in the authorization request

### 4.2 Security Considerations

- **Always verify the signature**; never trust an unverified JWT
- **Cache the JWKS**, but with a sensible refresh interval (24 hours is recommended, or follow the Cache-Control header)
- **Check the `alg` header** and reject the `none` algorithm (prevents algorithm downgrade attacks)

## 5. Supported Scopes and Claims

| Scope | Returned Claims |
|-------|---------------|
| `openid` | `sub` (required scope; enables OIDC) |
| `profile` | `name`, `preferred_username` — via the userinfo endpoint (the legacy non-standard `username` key was removed in v1.6.0) |
| `email` | `email`, `email_verified` — via the userinfo endpoint |
| `org` | `org_ctx` (`{org_id, org_name, roles[]}`) — in the id_token and userinfo; only when the authorization carried a valid organization context (v1.4.0) |

Resource scopes (`users:read`, `clients:write`, `audit:read`, …) are
admin-gated API scopes; see the [RBAC guide](rbac-guide.md).

Per-user **custom claims** (v1.6.0): an admin can map a user's
`custom_attributes.<key>` (or `display_name`) to a published claim gated on
any trigger scope — advertised in `claims_supported`. See
[Custom Claims (Claims Mapping)](claims-mapping.md).

## 6. Integration Examples

### 6.1 Using a Standard OIDC Client Library (Node.js)

```javascript
const { Issuer } = require('openid-client');

// Discover the Provider configuration automatically
const issuer = await Issuer.discover('https://your-domain.com');

const client = new issuer.Client({
  client_id: 'your-client-id',
  client_secret: 'your-client-secret',
  redirect_uris: ['http://localhost:3000/callback'],
  response_types: ['code'],
});

// Generate the authorization URL
const authUrl = client.authorizationUrl({
  scope: 'openid profile email',
  state: 'random-state-value',
  nonce: 'random-nonce-value',
});

// Handle the callback
const params = client.callbackParams(req);
const tokenSet = await client.callback('http://localhost:3000/callback', params, {
  state: 'random-state-value',
  nonce: 'random-nonce-value',
});

console.log('ID Token claims:', tokenSet.claims());
console.log('Access Token:', tokenSet.access_token);
```

### 6.2 Using Python (authlib)

```python
from authlib.integrations.requests_client import OAuth2Session

client = OAuth2Session(
    client_id='your-client-id',
    client_secret='your-client-secret',
    redirect_uri='http://localhost:8000/callback',
    scope='openid profile email'
)

# Build the authorization URL
uri, state = client.create_authorization_url(
    'https://your-domain.com/oauth2/authorize'
)

# Handle the callback and exchange for tokens
token = client.fetch_token(
    'https://your-domain.com/oauth2/token',
    authorization_response=callback_url
)

# Fetch user information
userinfo = client.get('https://your-domain.com/oauth2/userinfo').json()
```

### 6.3 Using Go (coreos/go-oidc)

```go
provider, err := oidc.NewProvider(ctx, "https://your-domain.com")

oauth2Config := oauth2.Config{
    ClientID:     "your-client-id",
    ClientSecret: "your-client-secret",
    RedirectURL:  "http://localhost:8080/callback",
    Endpoint:     provider.Endpoint(),
    Scopes:       []string{oidc.ScopeOpenID, "profile", "email"},
}

// Verify the id_token
verifier := provider.Verifier(&oidc.Config{ClientID: "your-client-id"})
idToken, err := verifier.Verify(ctx, rawIDToken)
```

## 7. FAQ

**Q: How long is the id_token valid?**
A: The same as the access token — 1 hour by default.

**Q: How should key rotation be handled?**
A: Refresh the public keys from the JWKS endpoint periodically. When verification fails, refresh the JWKS first, then retry the verification.

**Q: Is PKCE supported?**
A: Yes. PKCE (RFC 7636) is implemented and enforced by default for all authorization_code clients (S256 only — `plain` is rejected). SPA and mobile clients must use `S256`.

## Refresh scope narrowing

Send `scope` in the UTF-8 form body of `POST /oauth2/token` with `grant_type=refresh_token`. A nonempty value may contain the original scope set or a subset. Scope tokens are case sensitive, separated by one space, and limited to 256 decoded ASCII bytes. Malformed or excessive scope returns `invalid_scope` without consuming an unused refresh token. Duplicate scope parameters return `invalid_request`, including duplicates across query and form body. A single query scope remains supported as a compatibility extension; use the form body for standard OAuth clients.

An explicit valid scope is sorted, deduplicated and echoed in the response. The access token and scope-dependent ID-token claims use that effective scope; persisted organization tenant binding (`token.orgId`) stays intact while the downstream `org_ctx` JWT claim remains gated by the narrowed effective scope. Removing `openid` omits the ID token for this refresh. The rotated refresh token retains the original grant, so the next refresh may request another subset of that original scope. Narrowing one access token does not permanently revoke the grant. Omitted or empty scope preserves the original scope bytes and the existing response without a scope echo. Client authentication, replay detection and family revocation remain in effect.

## Advanced OAuth2/OIDC Extensions (v1.8.0+)

- **Pushed Authorization Requests (RFC 9126)**: `POST /oauth2/par` issues short-lived `urn:ietf:params:oauth:request_uri:*` handles; clients can enforce PAR-only authorization with `require_par: true`.
- **JWT Client Authentication (RFC 7523)**: `token_endpoint_auth_method: "private_key_jwt"` verifies RS256 (>= 2048-bit) / ES256 client assertions against registered `jwks` with single-use `jti` replay protection and strict `alg`/`key_ops`/`crit` validation.
- **Resource Indicators (RFC 8707)**: pass `resource` on `/oauth2/authorize`, `/oauth2/par`, and `/oauth2/token` to bind narrow `aud` claims; default audience enforcement prevents cross-RS token replay.
- **Token Exchange (RFC 8693)**: `grant_type=urn:ietf:params:oauth:grant-type:token-exchange` issues single-hop delegated tokens carrying the `act` claim governed by `/api/admin/delegation-policies`.
- **`offline_access` Policy**: per-client `offline_access_policy` (`"legacy"` default vs `"strict"` requiring explicit `offline_access` scope to issue refresh tokens).
- **UserInfo GET & POST (OIDC Core §5.3.1)**: `/oauth2/userinfo` accepts `GET` (Bearer header) and `POST` (Bearer header or `application/x-www-form-urlencoded` body `access_token`; URL query tokens are rejected per RFC 6750 §2.3).
