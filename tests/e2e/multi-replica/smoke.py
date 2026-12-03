#!/usr/bin/env python3
"""P2-4b: Two-replica + non-sticky nginx round-robin E2E smoke driver.

Drives OIDC login, explicit consent + replay rejection, token + PKCE + userinfo,
refresh rotation, MFA enrollment + pending gate + TOTP verify + silent SSO,
cross-replica failure rate limiting (429), governance revocation (including a
stale consent CSRF), and cross-replica logout invalidation through a non-sticky
round-robin nginx proxy in front of two fulla-server replicas.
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
        UPSTREAM_HITS[upstream_addr(resp_headers, "response-routing")] += 1
    return status, resp_headers, body


def upstream_addr(headers: dict[str, str], stage: str) -> str:
    """Return nginx's final responder from its host:port retry-chain header."""
    raw = headers.get("x-upstream-addr", "").strip()
    responder = raw.split(",")[-1].strip()
    if not responder:
        fail(stage, f"missing X-Upstream-Addr (raw={raw!r})")
    return responder


def password_login(opener: urllib.request.OpenerDirector, state: str) -> None:
    _, challenge = pkce_pair()
    st, _, body = request(
        opener,
        "POST",
        "/oauth2/login?json=true",
        form={
            "username": ADMIN_USER,
            "password": ADMIN_PASSWORD,
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "state": state,
            "code_challenge": challenge,
            "code_challenge_method": "S256",
        },
    )
    if st != 200:
        fail("admin-login", f"HTTP {st}: {body}")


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


def totp_at(secret_b32: str, ts: int, step: int = 30) -> str:
    norm = secret_b32.strip().replace(" ", "").upper()
    norm += "=" * ((8 - len(norm) % 8) % 8)
    key = base64.b32decode(norm)
    counter = int(ts) // step
    digest = hmac.new(key, struct.pack(">Q", counter), hashlib.sha1).digest()
    offset = digest[-1] & 0x0F
    code_int = (struct.unpack(">I", digest[offset : offset + 4])[0] & 0x7FFFFFFF) % 1_000_000
    return f"{code_int:06d}"


def totp_now(secret_b32: str, step: int = 30) -> str:
    return totp_at(secret_b32, int(time.time()), step=step)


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
    replica_addrs = set(UPSTREAM_HITS)
    ok(f"discovery + JWKS shared kid={next(iter(kids))}")

    # 2. Admin login + cross-replica consent + atomic CSRF replay rejection + PKCE token + refresh.
    admin_client = make_opener()
    password_login(admin_client, "mr-login-1")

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
    access_token = ref_json["access_token"]
    st, _, ui2_body = request(
        anon,
        "GET",
        "/oauth2/userinfo",
        headers={"Authorization": f"Bearer {ref_json['access_token']}"},
    )
    if st != 200:
        fail("userinfo-after-refresh", f"HTTP {st}: {ui2_body}")
    ok("PKCE token exchange + cross-replica userinfo + refresh rotation")

    # A revoked second browser session must not be resurrected from its Redis snapshot.
    other_client = make_opener()
    password_login(other_client, "mr-session-revoke")

    # The governance API keys sessions by the opaque store id, which is committed
    # server-side and decoupled from the JSESSIONID cookie the browser holds
    # (Drogon rotates the cookie id independently). Discover the second browser's
    # own session id via the list endpoint instead of the raw cookie value, which
    # no longer matches the store key. The admin bearer list call returns both
    # admin sessions; the second browser is the newest non-current entry.
    st, _, list_body = request(
        admin_client,
        "GET",
        "/api/me/sessions",
        headers={"Authorization": f"Bearer {access_token}"},
    )
    if st != 200:
        fail("session-revoke-setup", f"list sessions HTTP {st}: {list_body}")
    listed = json.loads(list_body).get("sessions") or []
    other_sid = ""
    other_created = -1
    for item in listed:
        if item.get("is_current"):
            continue
        created = int(item.get("created_at", 0) or 0)
        if created >= other_created:
            other_created = created
            other_sid = item.get("session_id", "")
    if not other_sid:
        fail("session-revoke-setup", f"no second-browser session found in {list_body}")

    stale_state = "stale-consent-before-session-revoke"
    _, stale_challenge = pkce_pair()
    stale_qs = urllib.parse.urlencode(
        {
            "response_type": "code",
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid",
            "state": stale_state,
            "prompt": "consent",
            "code_challenge": stale_challenge,
            "code_challenge_method": "S256",
        }
    )
    st, hdrs, body = request(other_client, "GET", f"/oauth2/authorize?{stale_qs}")
    stale_location = hdrs.get("location", "")
    stale_csrf = extract_query_param(stale_location, "consent_csrf")
    stale_user = extract_query_param(stale_location, "user_id")
    if st != 302 or not stale_csrf or not stale_user:
        fail("session-revoke-consent-setup", f"HTTP {st} Location={stale_location!r} body={body}")

    revoke_qs = urllib.parse.urlencode(
        {
            "response_type": "code",
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid",
            "state": "before-session-revoke",
            "prompt": "none",
            "code_challenge": pkce_pair()[1],
            "code_challenge_method": "S256",
        }
    )
    st, hdrs, body = request(other_client, "GET", f"/oauth2/authorize?{revoke_qs}")
    if st != 302 or "error=login_required" in hdrs.get("location", ""):
        fail("session-revoke-setup", f"second session not authenticated: {st} {body}")

    st, _, revoke_body = request(
        admin_client,
        "DELETE",
        f"/api/me/sessions/{urllib.parse.quote(other_sid, safe='')}",
        headers={"Authorization": f"Bearer {access_token}"},
    )
    if st != 200:
        fail("session-revoke", f"HTTP {st}: {revoke_body}")

    st, hdrs, body = request(
        other_client,
        "POST",
        "/oauth2/consent",
        form={
            "client_id": CLIENT_ID,
            "user_id": stale_user,
            "scope": "openid",
            "redirect_uri": REDIRECT_URI,
            "state": stale_state,
            "code_challenge": stale_challenge,
            "code_challenge_method": "S256",
            "consent_csrf": stale_csrf,
            "action": "approve",
        },
    )
    # A 401 error envelope itself carries a "code" field (the error code, e.g.
    # AUTH_SESSION_REQUIRED); only a top-level authorization code without an
    # "error" envelope counts as a successful consent exchange.
    issued_code = '"code"' in body and '"error"' not in body
    if st != 401 or "code=" in hdrs.get("location", "") or issued_code:
        fail("session-revoke-consent", f"revoked session exchanged consent: HTTP {st} body={body}")

    revoke_upstreams: set[str] = set()
    for probe in range(2):
        revoke_qs = urllib.parse.urlencode(
            {
                "response_type": "code",
                "client_id": CLIENT_ID,
                "redirect_uri": REDIRECT_URI,
                "scope": "openid",
                "state": f"after-session-revoke-{probe}",
                "prompt": "none",
                "code_challenge": pkce_pair()[1],
                "code_challenge_method": "S256",
            }
        )
        st, hdrs, body = request(other_client, "GET", f"/oauth2/authorize?{revoke_qs}")
        loc = hdrs.get("location", "")
        if st != 302 or "error=login_required" not in loc or "code=" in loc:
            fail("session-revoke-invalidation", f"probe {probe} HTTP {st} Location={loc!r} body={body}")
        responder = upstream_addr(hdrs, f"session-revoke-invalidation-probe-{probe}")
        revoke_upstreams.add(responder)
    if revoke_upstreams != replica_addrs:
        fail("session-revoke-invalidation", f"probes hit {revoke_upstreams}, expected {replica_addrs}")
    ok("governance revocation invalidated the Redis-backed session across replicas")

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

    mfa_base_time = int(time.time())
    st, _, enable_resp = request(
        anon,
        "POST",
        "/api/me/mfa/verify",
        json_body={"code": totp_at(totp_secret, mfa_base_time)},
        headers={"Authorization": f"Bearer {mfa_user_bearer}"},
    )
    if st != 200:
        fail("mfa-enable", f"HTTP {st}: {enable_resp}")
    ok("enrolled MFA TOTP on disposable user")

    # Fresh session logs in -> MFA pending on Replica A.
    mfa_session = make_opener()
    v_mfa, c_mfa = pkce_pair()
    st, mfa_login_hdrs, mfa_login_body = request(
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
    login_upstream = upstream_addr(mfa_login_hdrs, "mfa-login-routing")

    # While mfa_pending is active in Redis, authorize must refuse on a replica
    # other than the one that handled login. Bounded probes avoid assuming that
    # any particular request number maps to a particular round-robin slot.
    blocked_upstreams: set[str] = set()
    for probe in range(4):
        blocked_qs = urllib.parse.urlencode(
            {
                "response_type": "code",
                "client_id": CLIENT_ID,
                "redirect_uri": REDIRECT_URI,
                "scope": "openid",
                "state": f"mr-mfa-blocked-{probe}",
                "code_challenge": pkce_pair()[1],
                "code_challenge_method": "S256",
            }
        )
        st, hdrs, body = request(mfa_session, "GET", f"/oauth2/authorize?{blocked_qs}")
        loc = hdrs.get("location", "")
        if st != 302 or "/login" not in loc or "code=" in loc:
            fail("mfa-pending-cross-replica-gate", f"probe {probe} HTTP {st} Location={loc!r} body={body}")
        responder = upstream_addr(hdrs, f"mfa-pending-routing-probe-{probe}")
        blocked_upstreams.add(responder)
        if responder != login_upstream:
            break
    else:
        fail(
            "mfa-pending-cross-replica-gate",
            f"all probes stayed on login replica {login_upstream}; saw {blocked_upstreams}",
        )
    ok(f"cross-replica mfa_pending gate blocked authorize ({login_upstream} -> {sorted(blocked_upstreams)})")

    # Complete MFA and capture its actual responder.
    # Use the next TOTP step (+30s, within ±1 step tolerance) so RFC 6238
    # single-use replay tracking never rejects when enable and login land on
    # the same replica, and pass code_verifier to satisfy PKCE enforcement.
    st, verify_hdrs, verify_body = request(
        mfa_session,
        "POST",
        "/oauth2/mfa/verify",
        form={
            "mfa_token": mfa_token,
            "code": totp_at(totp_secret, mfa_base_time + 30),
            "client_id": CLIENT_ID,
            "redirect_uri": REDIRECT_URI,
            "scope": "openid profile email",
            "code_verifier": v_mfa,
        },
    )
    if st != 200:
        fail("mfa-verify", f"HTTP {st}: {verify_body}")
    verify_json = json.loads(verify_body)
    if not verify_json.get("mfa_verified") or "id_token" not in verify_json:
        fail("mfa-verify-payload", verify_body)
    verify_upstream = upstream_addr(verify_hdrs, "mfa-verify-routing")
    claims = decode_jwt_payload(verify_json["id_token"])
    amr = claims.get("amr") or []
    if "mfa" not in amr:
        fail("mfa-amr-claim", f"expected 'mfa' in id_token amr claim, got {amr!r}")

    # Follow-up silent authorize must succeed on a replica other than the MFA
    # verifier. Every probe is independently valid; only the observed responder
    # relationship matters, not round-robin parity.
    _, c_silent = pkce_pair()
    silent_upstreams: set[str] = set()
    for probe in range(4):
        silent_qs = urllib.parse.urlencode(
            {
                "response_type": "code",
                "client_id": CLIENT_ID,
                "redirect_uri": REDIRECT_URI,
                "scope": "openid profile email",
                "state": f"mr-mfa-silent-{probe}",
                "code_challenge": c_silent,
                "code_challenge_method": "S256",
            }
        )
        st, hdrs, body = request(mfa_session, "GET", f"/oauth2/authorize?{silent_qs}")
        loc = hdrs.get("location", "")
        if st != 302 or "code=" not in loc:
            fail("mfa-elevated-silent-sso", f"probe {probe} HTTP {st} Location={loc!r} body={body}")
        responder = upstream_addr(hdrs, f"mfa-elevated-routing-probe-{probe}")
        silent_upstreams.add(responder)
        if responder != verify_upstream:
            break
    else:
        fail(
            "mfa-elevated-silent-sso",
            f"all probes stayed on MFA verifier {verify_upstream}; saw {silent_upstreams}",
        )
    ok(f"cross-replica MFA verify elevated session for silent SSO ({verify_upstream} -> {sorted(silent_upstreams)})")

    # 4. Cross-replica shared failure rate limiter (RedisFailureRateLimiter -> 429 across both replicas).
    bad_secret = f"wrong-{secrets.token_hex(8)}"
    rl_statuses: list[int] = []
    rl_failure_upstreams: set[str] = set()
    rl_throttled_upstreams: set[str] = set()
    for attempt in range(RL_MAX_FAILURES + 2):
        st, hdrs, _ = request(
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
        responder = upstream_addr(hdrs, f"shared-rate-limiter-routing-{attempt}")
        rl_statuses.append(st)
        if st == 429:
            rl_throttled_upstreams.add(responder)
            break
        rl_failure_upstreams.add(responder)
    if 429 not in rl_statuses:
        fail(
            "shared-rate-limiter",
            f"expected HTTP 429 within {RL_MAX_FAILURES + 2} attempts across replicas, got {rl_statuses}",
        )
    if not rl_failure_upstreams or not any(
        throttled != failed
        for throttled in rl_throttled_upstreams
        for failed in rl_failure_upstreams
    ):
        fail(
            "shared-rate-limiter-routing",
            "expected a 429 responder different from a failed-request responder; "
            f"failures={sorted(rl_failure_upstreams)}, throttled={sorted(rl_throttled_upstreams)}",
        )
    ok(
        "cross-replica failure rate limiter returned 429 "
        f"(statuses={rl_statuses}, failures={sorted(rl_failure_upstreams)}, "
        f"throttled={sorted(rl_throttled_upstreams)})"
    )

    # 5. Final check: real responses were observed from at least two upstreams.
    if len(UPSTREAM_HITS) < 2:
        fail("non-sticky-balance", f"traffic not distributed across 2 replicas: {dict(UPSTREAM_HITS)}")
    print(f"[multi-replica] PASS: upstream hits = {dict(UPSTREAM_HITS)}")


if __name__ == "__main__":
    main()
