#!/usr/bin/env python3
"""P2-4b: Two-replica + non-sticky nginx round-robin E2E smoke driver.

Drives OIDC login, explicit consent + replay rejection, token + PKCE + userinfo,
refresh rotation, MFA enrollment + pending gate + TOTP verify + silent SSO,
cross-replica failure rate limiting (429), and cross-replica logout invalidation
through a non-sticky round-robin nginx proxy in front of two fulla-server replicas.
"""

from __future__ import annotations

import base64
from collections import Counter
import hashlib
import hmac
import http.cookiejar
import ipaddress
import json
import os
import secrets
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BASE = os.environ.get("FULLA_BASE_URL", "http://127.0.0.1:5555").rstrip("/")
CLIENT_ID = os.environ.get("FULLA_CLIENT_ID", "fulla-portal")
REDIRECT_URI = os.environ.get("FULLA_REDIRECT_URI", "http://127.0.0.1:5173/callback")
ADMIN_USER = os.environ.get("FULLA_ADMIN_USER", "admin")
ADMIN_PASSWORD = os.environ.get("FULLA_ADMIN_PASSWORD", "admin")
RL_CLIENT_ID = os.environ.get("FULLA_RL_CLIENT_ID", "fulla-backend")
RL_MAX_FAILURES = int(os.environ.get("FULLA_RATE_LIMIT_MAX_FAILURES", "4"))
ALLOW_HOST = os.environ.get("FULLA_INTEROP_ALLOW_HOST", "")

UPSTREAM_HITS: Counter[str] = Counter()


def ok(stage: str) -> None:
    print(f"[multi-replica] ok   {stage}")


def fail(stage: str, detail: object) -> None:
    print(f"[multi-replica] FAIL {stage}: {detail}", file=sys.stderr)
    sys.exit(1)


def validate_base(base: str) -> str:
    """Only loopback (or opted-in CI host) may be targeted."""
    parsed = urllib.parse.urlparse(base)
    if parsed.scheme not in ("http", "https"):
        fail("base-url-guard", f"scheme {parsed.scheme!r} not allowed")
    host = parsed.hostname or ""
    if host in {"127.0.0.1", "localhost", "::1"} or (ALLOW_HOST and host == ALLOW_HOST):
        return base
    try:
        infos = socket.getaddrinfo(host, None)
    except OSError:
        fail("base-url-guard", f"host {host!r} not loopback or opted-in")
    for info in infos:
        addr = ipaddress.ip_address(info[4][0])
        if not addr.is_loopback:
            fail("base-url-guard", f"host {host!r} resolves to non-loopback {addr}")
    return base


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D401
        return None


def make_opener() -> urllib.request.OpenerDirector:
    cj = http.cookiejar.CookieJar()
    return urllib.request.build_opener(
        urllib.request.HTTPCookieProcessor(cj),
        NoRedirect(),
    )


def request(
    opener: urllib.request.OpenerDirector,
    method: str,
    path_or_url: str,
    *,
    form: dict[str, str] | None = None,
    json_body: dict[str, object] | None = None,
    headers: dict[str, str] | None = None,
) -> tuple[int, dict[str, str], str]:
    url = path_or_url if path_or_url.startswith("http") else f"{BASE}{path_or_url}"
    hdrs = dict(headers or {})
    data: bytes | None = None
    if form is not None:
        data = urllib.parse.urlencode(form).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/x-www-form-urlencoded")
    elif json_body is not None:
        data = json.dumps(json_body).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")

    req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
    try:
        with opener.open(req, timeout=15) as resp:
            status = resp.status
            resp_headers = {k.lower(): v for k, v in resp.headers.items()}
            body = resp.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as exc:
        status = exc.code
        resp_headers = {k.lower(): v for k, v in exc.headers.items()}
        body = exc.read().decode("utf-8", errors="replace")

    upstream = resp_headers.get("x-upstream-addr", "").strip()
    if upstream:
        # nginx may list comma-separated addresses if retrying; take final responder.
        UPSTREAM_HITS[upstream.split(",")[-1].strip()] += 1
    return status, resp_headers, body


def pkce_pair() -> tuple[str, str]:
    verifier = base64.urlsafe_b64encode(secrets.token_bytes(32)).rstrip(b"=").decode()
    challenge = base64.urlsafe_b64encode(
        hashlib.sha256(verifier.encode()).digest()
    ).rstrip(b"=").decode()
    return verifier, challenge


def decode_jwt_payload(jwt_str: str) -> dict[str, object]:
    parts = jwt_str.split(".")
    if len(parts) != 3:
        fail("jwt-decode", f"unexpected JWT segment count: {len(parts)}")
    padded = parts[1] + "=" * ((4 - len(parts[1]) % 4) % 4)
    return json.loads(base64.urlsafe_b64decode(padded).decode("utf-8"))


def totp_now(secret_b32: str, step: int = 30) -> str:
    norm = secret_b32.strip().replace(" ", "").upper()
    norm += "=" * ((8 - len(norm) % 8) % 8)
    key = base64.b32decode(norm)
    counter = int(time.time()) // step
    digest = hmac.new(key, struct.pack(">Q", counter), hashlib.sha1).digest()
    offset = digest[-1] & 0x0F
    code_int = (struct.unpack(">I", digest[offset : offset + 4])[0] & 0x7FFFFFFF) % 1_000_000
    return f"{code_int:06d}"


def extract_query_param(url_str: str, param: str) -> str:
    parsed = urllib.parse.urlparse(url_str)
    qs = urllib.parse.parse_qs(parsed.query)
    vals = qs.get(param) or []
    return vals[0] if vals else ""


def main() -> None:
    validate_base(BASE)
    anon = make_opener()

    # 1. Discovery + JWKS across both replicas.
    kids: set[str] = set()
    jwks_path = ""
    for idx in range(4):
        st, _, body = request(anon, "GET", "/.well-known/openid-configuration")
        if st != 200:
            fail("discovery", f"attempt {idx} HTTP {st}: {body}")
        if not jwks_path:
            disc = json.loads(body)
            jwks_uri = disc.get("jwks_uri", "")
            parsed_jwks = urllib.parse.urlparse(jwks_uri)
            jwks_path = parsed_jwks.path or "/.well-known/jwks.json"
        st, _, jwks_body = request(anon, "GET", jwks_path)
        if st != 200:
            fail("jwks", f"attempt {idx} HTTP {st}: {jwks_body}")
        jwks = json.loads(jwks_body)
        keys = jwks.get("keys") or []
        if not keys:
            fail("jwks", "empty key set")
        kids.add(keys[0]["kid"])
    if len(kids) != 1:
        fail("jwks-consistency", f"replicas exposed different active kids: {kids}")
    if len(UPSTREAM_HITS) < 2:
        fail("round-robin-discovery", f"expected >=2 replicas, saw {dict(UPSTREAM_HITS)}")
    ok(f"discovery + JWKS shared kid={next(iter(kids))}")

    # 2. Admin login + cross-replica consent + atomic CSRF replay rejection + PKCE token + refresh.
    admin_client = make_opener()
    v1, c1 = pkce_pair()
    st, _, login_body = request(
        admin_client,
        "POST",
        "/oauth2/login?json=true",
        form={
            "username": ADMIN_USER,
            "password": ADMIN_PASSWORD,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": "mr-login-1",
            "code_challenge": c1,
            "code_challenge_method": "S256",
        },
    )
    if st != 200:
        fail("admin-login", f"HTTP {st}: {login_body}")

    # Authorize with prompt=consent hits the OTHER replica via nginx round-robin.
    v_consent, c_consent = pkce_pair()
    consent_state = f"mr-consent-{secrets.token_hex(6)}"
    authz_qs = urllib.parse.urlencode(
        {
            "response_type": "code",
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": consent_state,
            "prompt": "consent",
            "code_challenge": c_consent,
            "code_challenge_method": "S256",
        }
    )
    st, hdrs, body = request(admin_client, "GET", f"/oauth2/authorize?{authz_qs}")
    if st != 302:
        fail("authorize-consent-redirect", f"expected 302, got {st}: {body}")
    location = hdrs.get("location", "")
    consent_csrf = extract_query_param(location, "consent_csrf")
    user_id = extract_query_param(location, "user_id")
    if not consent_csrf or not user_id:
        fail("authorize-consent-redirect", f"missing consent_csrf/user_id in {location!r}")
    ok("cross-replica authorize prompt=consent minted consent_csrf")

    # /oauth2/consent/context reads the Redis session + consent CSRF store across replicas.
    ctx_qs = urllib.parse.urlencode(
        {
            "consent_csrf": consent_csrf,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "state": consent_state,
            "user_id": user_id,
            "scope": "openid profile email",
        }
    )
    st, _, ctx_body = request(admin_client, "GET", f"/oauth2/consent/context?{ctx_qs}")
    if st != 200:
        fail("consent-context", f"HTTP {st}: {ctx_body}")
    ok("cross-replica /oauth2/consent/context succeeded")

    # Approve consent on another replica -> 302 with code=.
    consent_form = {
        "client_id": CLIENT_ID,
        "user_id": user_id,
        "scope": "openid profile email",
        "redirect_uri": REDIRECT_URI,
        "state": consent_state,
        "code_challenge": c_consent,
        "code_challenge_method": "S256",
        "consent_csrf": consent_csrf,
        "action": "approve",
    }
    st, hdrs, body = request(admin_client, "POST", "/oauth2/consent", form=consent_form)
    if st != 302:
        fail("consent-approve", f"expected 302, got {st}: {body}")
    auth_code = extract_query_param(hdrs.get("location", ""), "code")
    if not auth_code:
        fail("consent-approve", f"missing code in Location {hdrs.get('location', '')!r}")

    # Replay same consent_csrf across round-robin -> must fail 400 (atomic consume in Redis).
    st_replay, _, replay_body = request(admin_client, "POST", "/oauth2/consent", form=consent_form)
    if st_replay != 400:
        fail("consent-replay-guard", f"expected 400 on CSRF replay, got {st_replay}: {replay_body}")
    ok("cross-replica consent approve + replay rejection")

    # Exchange auth_code -> tokens, call /oauth2/userinfo across replicas, refresh rotation.
    st, _, tok_body = request(
        anon,
        "POST",
        "/oauth2/token",
        form={
            "grant_type": "authorization_code",
            "code": auth_code,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "code_verifier": v_consent,
        },
    )
    if st != 200:
        fail("token-exchange", f"HTTP {st}: {tok_body}")
    tok_json = json.loads(tok_body)
    access_token = tok_json["access_token"]
    refresh_token = tok_json["refresh_token"]

    for _ in range(2):
        st, _, ui_body = request(
            anon,
            "GET",
            "/oauth2/userinfo",
            headers={"Authorization": f"Bearer {access_token}"},
        )
        if st != 200 or "sub" not in json.loads(ui_body):
            fail("userinfo", f"HTTP {st}: {ui_body}")

    st, _, ref_body = request(
        anon,
        "POST",
        "/oauth2/token",
        form={
            "grant_type": "refresh_token",
            "refresh_token": refresh_token,
            "client_id": CLIENT_ID,
        },
    )
    if st != 200:
        fail("refresh-token", f"HTTP {st}: {ref_body}")
    ref_json = json.loads(ref_body)
    st, _, ui2_body = request(
        anon,
        "GET",
        "/oauth2/userinfo",
        headers={"Authorization": f"Bearer {ref_json['access_token']}"},
    )
    if st != 200:
        fail("userinfo-after-refresh", f"HTTP {st}: {ui2_body}")
    ok("PKCE token exchange + cross-replica userinfo + refresh rotation")

    # Cross-replica logout invalidation: end_session on one replica clears both replicas.
    st, _, end_body = request(admin_client, "GET", "/oauth2/end_session")
    if st != 200:
        fail("end-session", f"HTTP {st}: {end_body}")
    for probe in range(2):
        probe_qs = urllib.parse.urlencode(
            {
                "response_type": "code",
                "client_id": CLIENT_ID,
                "redirect_uri": REDIRECT_URI,
                "scope": "openid",
                "state": f"after-logout-{probe}",
                "code_challenge": pkce_pair()[1],
                "code_challenge_method": "S256",
            }
        )
        st, hdrs, body = request(admin_client, "GET", f"/oauth2/authorize?{probe_qs}")
        loc = hdrs.get("location", "")
        if st != 302 or "/login" not in loc or "code=" in loc:
            fail("logout-invalidation", f"probe {probe} HTTP {st} Location={loc!r} body={body}")
    ok("cross-replica logout invalidated both replicas")

    # 3. Cross-replica MFA full lifecycle: register user -> setup & verify TOTP ->
    #    MFA login (mfa_pending blocks silent authorize across replicas) ->
    #    /oauth2/mfa/verify elevates session -> follow-up authorize succeeds silently.
    mfa_user = f"mr_mfa_{secrets.token_hex(6)}"
    mfa_pass = f"Pass!{secrets.token_urlsafe(12)}"
    mfa_email = f"{mfa_user}@example.com"
    st, _, reg_body = request(
        anon,
        "POST",
        "/api/register",
        json_body={"username": mfa_user, "password": mfa_pass, "email": mfa_email},
    )
    if st not in (200, 201):
        fail("register-mfa-user", f"HTTP {st}: {reg_body}")

    # First login before MFA enabled to get a bearer token for /api/me/mfa/setup & verify.
    user_setup_jar = make_opener()
    v_setup, c_setup = pkce_pair()
    st, _, pre_login = request(
        user_setup_jar,
        "POST",
        "/oauth2/login?json=true",
        form={
            "username": mfa_user,
            "password": mfa_pass,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": "mr-setup-1",
            "code_challenge": c_setup,
            "code_challenge_method": "S256",
        },
    )
    if st != 200:
        fail("mfa-user-initial-login", f"HTTP {st}: {pre_login}")
    setup_code = json.loads(pre_login).get("code", "")
    if not setup_code:
        fail("mfa-user-initial-login", f"missing code in {pre_login}")
    # Record persistent consent for mfa_user on fulla-portal so the post-MFA
    # follow-up /oauth2/authorize below verifies silent SSO directly.
    v_consent_u, c_consent_u = pkce_pair()
    st_u, hdrs_u, body_u = request(
        user_setup_jar,
        "GET",
        "/oauth2/authorize?"
        + urllib.parse.urlencode(
            {
                "response_type": "code",
                "client_id": CLIENT_ID,
                "redirect_uri": REDIRECT_URI,
                "scope": "openid profile email",
                "state": "mr-setup-consent",
                "prompt": "consent",
                "code_challenge": c_consent_u,
                "code_challenge_method": "S256",
            }
        ),
    )
    loc_u = hdrs_u.get("location", "")
    if st_u != 302 or "consent_csrf=" not in loc_u:
        fail("mfa-user-seed-consent-authz", f"HTTP {st_u} Location={loc_u!r} body={body_u}")
    st_uc, hdrs_uc, body_uc = request(
        user_setup_jar,
        "POST",
        "/oauth2/consent",
        form={
            "client_id": CLIENT_ID,
            "user_id": extract_query_param(loc_u, "user_id"),
            "scope": "openid profile email",
            "redirect_uri": REDIRECT_URI,
            "state": "mr-setup-consent",
            "code_challenge": c_consent_u,
            "code_challenge_method": "S256",
            "consent_csrf": extract_query_param(loc_u, "consent_csrf"),
            "action": "approve",
        },
    )
    if st_uc != 302 or "code=" not in hdrs_uc.get("location", ""):
        fail("mfa-user-seed-consent-approve", f"HTTP {st_uc} body={body_uc}")

    st, _, setup_tok_body = request(
        anon,
        "POST",
        "/oauth2/token",
        form={
            "grant_type": "authorization_code",
            "code": setup_code,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "code_verifier": v_setup,
        },
    )
    if st != 200:
        fail("mfa-setup-token", f"HTTP {st}: {setup_tok_body}")
    mfa_user_bearer = json.loads(setup_tok_body)["access_token"]

    st, _, setup_resp = request(
        anon,
        "POST",
        "/api/me/mfa/setup",
        json_body={},
        headers={"Authorization": f"Bearer {mfa_user_bearer}"},
    )
    if st != 200:
        fail("mfa-setup", f"HTTP {st}: {setup_resp}")
    totp_secret = json.loads(setup_resp)["secret"]

    st, _, enable_resp = request(
        anon,
        "POST",
        "/api/me/mfa/verify",
        json_body={"code": totp_now(totp_secret)},
        headers={"Authorization": f"Bearer {mfa_user_bearer}"},
    )
    if st != 200:
        fail("mfa-enable", f"HTTP {st}: {enable_resp}")
    ok("enrolled MFA TOTP on disposable user")

    # Fresh session logs in -> MFA pending on Replica A.
    mfa_session = make_opener()
    _, c_mfa = pkce_pair()
    st, _, mfa_login_body = request(
        mfa_session,
        "POST",
        "/oauth2/login?json=true",
        form={
            "username": mfa_user,
            "password": mfa_pass,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": "mr-mfa-1",
            "code_challenge": c_mfa,
            "code_challenge_method": "S256",
        },
    )
    if st != 200:
        fail("mfa-login", f"HTTP {st}: {mfa_login_body}")
    mfa_login_json = json.loads(mfa_login_body)
    if not mfa_login_json.get("mfa_required") or not mfa_login_json.get("mfa_token"):
        fail("mfa-login-shape", mfa_login_body)
    mfa_token = mfa_login_json["mfa_token"]

    # While mfa_pending is active in Redis, /oauth2/authorize on the OTHER replica must refuse.
    blocked_qs = urllib.parse.urlencode(
        {
            "response_type": "code",
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid",
            "state": "mr-mfa-blocked",
            "code_challenge": pkce_pair()[1],
            "code_challenge_method": "S256",
        }
    )
    st, hdrs, body = request(mfa_session, "GET", f"/oauth2/authorize?{blocked_qs}")
    loc = hdrs.get("location", "")
    if st != 302 or "/login" not in loc or "code=" in loc:
        fail("mfa-pending-cross-replica-gate", f"HTTP {st} Location={loc!r} body={body}")
    ok("cross-replica mfa_pending gate blocked authorize")

    # Complete MFA on the next round-robin replica -> elevates Redis session + returns tokens.
    st, _, verify_body = request(
        mfa_session,
        "POST",
        "/oauth2/mfa/verify",
        form={
            "mfa_token": mfa_token,
            "code": totp_now(totp_secret),
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
        },
    )
    if st != 200:
        fail("mfa-verify", f"HTTP {st}: {verify_body}")
    verify_json = json.loads(verify_body)
    if not verify_json.get("mfa_verified") or "id_token" not in verify_json:
        fail("mfa-verify-payload", verify_body)
    claims = decode_jwt_payload(verify_json["id_token"])
    amr = claims.get("amr") or []
    if "mfa" not in amr:
        fail("mfa-amr-claim", f"expected 'mfa' in id_token amr claim, got {amr!r}")

    # Follow-up silent authorize hits another replica and sees elevated session!
    v_silent, c_silent = pkce_pair()
    silent_qs = urllib.parse.urlencode(
        {
            "response_type": "code",
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": "mr-mfa-silent",
            "code_challenge": c_silent,
            "code_challenge_method": "S256",
        }
    )
    st, hdrs, body = request(mfa_session, "GET", f"/oauth2/authorize?{silent_qs}")
    loc = hdrs.get("location", "")
    if st != 302 or "code=" not in loc:
        fail("mfa-elevated-silent-sso", f"HTTP {st} Location={loc!r} body={body}")
    ok("cross-replica MFA verify elevated session for silent SSO")

    # 4. Cross-replica shared failure rate limiter (RedisFailureRateLimiter -> 429 across both replicas).
    bad_secret = f"wrong-{secrets.token_hex(8)}"
    rl_statuses: list[int] = []
    for _ in range(RL_MAX_FAILURES + 2):
        st, _, _ = request(
            anon,
            "POST",
            "/oauth2/token",
            form={
                "grant_type": "client_credentials",
                "client_id": RL_CLIENT_ID,
                "client_secret": bad_secret,
                "scope": "openid",
            },
        )
        rl_statuses.append(st)
        if st == 429:
            break
    if 429 not in rl_statuses:
        fail(
            "shared-rate-limiter",
            f"expected HTTP 429 within {RL_MAX_FAILURES + 2} attempts across replicas, got {rl_statuses}",
        )
    ok(f"cross-replica failure rate limiter returned 429 (statuses={rl_statuses})")

    # 5. Final check: round-robin actually balanced traffic across >= 2 replicas.
    if len(UPSTREAM_HITS) < 2 or min(UPSTREAM_HITS.values()) < 3:
        fail("non-sticky-balance", f"traffic not distributed across 2 replicas: {dict(UPSTREAM_HITS)}")
    print(f"[multi-replica] PASS: upstream hits = {dict(UPSTREAM_HITS)}")


if __name__ == "__main__":
    main()
