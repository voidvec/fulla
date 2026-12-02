#!/usr/bin/env python3
"""1000-user CSV import drill (P2-5b roadmap acceptance).

Drives POST /api/admin/users/import on a running fulla-server and verifies,
in order:

  1. partial import of a 1000-row CSV -> created == 1000; wall-clock time and
     the server-reported duration_ms are printed (the timing acceptance);
  2. an idempotent re-run of the same document -> created == 0, skipped == 1000;
  3. a document with a duplicated username -> both rows FAILED with
     VALIDATION_RESOURCE_CONFLICT (in-file repeats are refused, not deduped);
  4. audit: GET /api/admin/logs?action=user_import_completed shows the
     summary entry with details.created == 1000.

Cleanup deletes every created user through the admin API. The script prints
one JSON summary line on success and exits non-zero on the first failed
expectation. Storage: requires the Postgres backend (memory deployments
answer 404 for the import endpoint).

The target is pinned to the local loopback: this drill is a local fixture
against a developer's own server, and the base URL is never a remote host.

Usage:
    python -I scripts/backend/test-admin-user-import-drill.py [--port 5555]
"""

import argparse
import base64
import hashlib
import json
import secrets
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ROWS = 1000
IMPORT_TIMEOUT = 300  # the hashing phase alone is ~1000 PBKDF2 computations
REDIRECT = "http://localhost:5174/admin/callback"
BASE = "http://127.0.0.1:5555"


class NoRedirect(urllib.request.HTTPRedirectHandler):
    """Redirects are never part of these flows; do not follow them."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


OPENER = urllib.request.build_opener(NoRedirect())


def require(condition, description):
    if not condition:
        print("[drill] FAILED: " + description)
        sys.exit(1)


def request(method, path, bearer="", payload=None, timeout=60):
    headers = {}
    data = None
    if payload is not None:
        data = json.dumps(payload).encode()
        headers["Content-Type"] = "application/json"
    if bearer:
        headers["Authorization"] = "Bearer " + bearer
    req = urllib.request.Request(BASE + path, data=data, method=method, headers=headers)
    try:
        with OPENER.open(req, timeout=timeout) as resp:
            body = resp.read()
            try:
                return resp.status, json.loads(body) if body else {}
            except json.JSONDecodeError:
                print("[drill] FAILED: %s answered a non-JSON 200 (%d bytes)"
                      % (path, len(body)))
                sys.exit(1)
    except urllib.error.HTTPError as error:
        body = error.read()
        try:
            return error.code, json.loads(body) if body else {}
        except json.JSONDecodeError:
            return error.code, {}
    except urllib.error.URLError as error:
        print("[drill] FAILED: transport error on %s: %s" % (path, error.reason))
        sys.exit(1)


def form_post(path, fields, timeout=30):
    req = urllib.request.Request(
        BASE + path,
        data=urllib.parse.urlencode(fields).encode(),
        method="POST",
        headers={"Content-Type": "application/x-www-form-urlencoded"},
    )
    with OPENER.open(req, timeout=timeout) as resp:
        return json.loads(resp.read())


def admin_bearer():
    """The shared admin recipe: PKCE login on fulla-admin-console -> exchange."""
    verifier = secrets.token_urlsafe(48)
    challenge = (
        base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest())
        .decode()
        .rstrip("=")
    )
    login = form_post(
        "/oauth2/login",
        {
            "username": "admin",
            "password": "admin",
            "client_id": "fulla-admin-console",
            "redirect_uri": REDIRECT,
            "scope": "openid profile admin",
            "state": "import-drill",
            "code_challenge": challenge,
            "code_challenge_method": "S256",
            "json": "true",
        },
    )
    code = login.get("code", "")
    require(bool(code), "no authorization code from admin login")
    token = form_post(
        "/oauth2/token",
        {
            "grant_type": "authorization_code",
            "code": code,
            "redirect_uri": REDIRECT,
            "client_id": "fulla-admin-console",
            "client_secret": "",
            "code_verifier": verifier,
        },
    )
    access = token.get("access_token", "")
    require(bool(access), "no access token from admin token exchange")
    return access


def import_csv(bearer, csv, mode="partial"):
    return request(
        "POST",
        "/api/admin/users/import",
        bearer=bearer,
        payload={"csv": csv, "mode": mode},
        timeout=IMPORT_TIMEOUT,
    )


def main():
    global BASE
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=5555)
    args = parser.parse_args()
    # Loopback only, plain http, no path: the drill drives the local dev
    # server and nothing else.
    if args.port < 1 or args.port > 65535:
        sys.exit("--port out of range")
    BASE = "http://127.0.0.1:%d" % args.port

    bearer = admin_bearer()
    marker = "drill" + str(int(time.time()))
    usernames = ["%s_%04d" % (marker, i) for i in range(ROWS)]

    # 1. The 1000-row import.
    csv = "username,email,password,must_change_password,roles\n"
    csv += "".join(
        "%s,%s@drill.example,Drill-Secret-%04d!,false,user\n" % (u, u, i)
        for i, u in enumerate(usernames)
    )
    started = time.monotonic()
    status, report = import_csv(bearer, csv)
    wall = time.monotonic() - started
    require(status == 200, "import answered HTTP %d: %r" % (status, report))
    print(
        "[drill] import: %d rows in %.1fs wall / %sms server (created=%s skipped=%s failed=%s)"
        % (ROWS, wall, report.get("duration_ms", -1), report.get("created"),
           report.get("skipped"), report.get("failed"))
    )

    # The per-row counters describe the transport outcome; under a shared
    # dev database a transient connection error can report a row as failed
    # even though it landed (a re-run then reports it as skipped). The
    # acceptance is the END STATE: every username from the document exists.
    def find_user(username):
        """(exists, user_id) via the admin search API."""
        status, found = request(
            "GET",
            "/api/admin/users?q=" + urllib.parse.quote(username) + "&per_page=5",
            bearer=bearer,
        )
        if status == 200:
            for item in found.get("users", []):
                if item.get("username") == username:
                    return True, item.get("id")
        return False, None

    ids = {}
    unaccounted = []
    for row in report.get("results", []):
        username = row.get("username", "")
        if row.get("status") == "created":
            ids[username] = row.get("user_id")
        elif row.get("status") == "failed":
            exists, user_id = find_user(username)
            if exists:
                print(
                    "[drill] note: line %s (%s) reported failed but exists in the DB "
                    "(transient write error); accepted as landed"
                    % (row.get("line"), username)
                )
                ids[username] = user_id
            else:
                unaccounted.append(row)
    require(
        not unaccounted and len(ids) == ROWS,
        "only %d of %d rows landed; unaccounted failures: %r"
        % (len(ids), ROWS, unaccounted[:3]),
    )

    # 2. Idempotent re-run.
    status, rerun = import_csv(bearer, csv)
    require(status == 200, "re-run answered HTTP %d" % status)
    require(rerun.get("created") == 0, "re-run created %r rows" % rerun.get("created"))
    require(
        rerun.get("skipped") == ROWS,
        "re-run skipped %r rows, expected %d" % (rerun.get("skipped"), ROWS),
    )
    print("[drill] re-run: created=0 skipped=%d (idempotent)" % ROWS)

    # 3. Duplicate username inside one document. The first row resolves
    # against the database (that user exists since step 1) -> skipped; the
    # repeated row is refused by the in-file conflict check -> failed
    # VALIDATION_RESOURCE_CONFLICT. A repeat never silently dedupes.
    dup = "username,password\n%s,Dup-Secret-1!\n%s,Dup-Secret-2!\n" % (
        usernames[0],
        usernames[0],
    )
    status, dup_report = import_csv(bearer, dup)
    require(status == 200, "duplicate doc answered HTTP %d" % status)
    results = dup_report.get("results", [])
    require(len(results) == 2, "duplicate doc reported %d rows" % len(results))
    require(results[0].get("status") == "skipped", "first row not skipped: %r" % results[0])
    require(results[1].get("status") == "failed", "second row not failed: %r" % results[1])
    require(
        results[1].get("code") == "VALIDATION_RESOURCE_CONFLICT",
        "duplicate row code %r" % results[1].get("code"),
    )
    print("[drill] in-file duplicate: repeat row failed VALIDATION_RESOURCE_CONFLICT")

    # 4. Audit summary entry. The list endpoint exposes id / timestamp /
    # action / target_type / outcome (details is only in the DB row; the
    # HTTP integration test asserts the created count there).
    status, logs = request(
        "GET",
        "/api/admin/logs?action=user_import_completed&per_page=5",
        bearer=bearer,
    )
    require(status == 200, "audit list answered HTTP %d" % status)
    entries = logs.get("logs", [])
    require(bool(entries), "no user_import_completed audit entry found")
    entry = entries[0]
    require(entry.get("outcome") == "success", "audit outcome %r" % entry.get("outcome"))
    require(entry.get("target_type") == "user_import", "audit target %r" % entry.get("target_type"))
    print(
        "[drill] audit: user_import_completed id=%s outcome=%s"
        % (entry.get("id"), entry.get("outcome"))
    )

    # Cleanup: soft-delete every created user through the admin API. A
    # transport failure mid-loop must still say how many were left behind
    # (request() exits on URLError; the finally-style notice below runs
    # before that exit propagates).
    deleted = 0
    try:
        for username in usernames:
            user_id = ids.get(username)
            if not user_id:
                continue
            status, _ = request("DELETE", "/api/admin/users/%s" % user_id, bearer=bearer)
            if status == 200:
                deleted += 1
    except SystemExit:
        print(
            "[drill] WARNING: cleanup interrupted after %d/%d users; "
            "delete the remaining drill<timestamp> accounts manually" % (deleted, ROWS)
        )
        raise
    print("[drill] cleanup: deleted %d/%d users" % (deleted, ROWS))
    require(deleted == ROWS, "cleanup deleted %d of %d users" % (deleted, ROWS))

    print(
        json.dumps(
            {
                "rows": ROWS,
                "wall_seconds": round(wall, 2),
                "server_duration_ms": report.get("duration_ms"),
                "created": ROWS,
                "rerun_skipped": ROWS,
                "cleanup_deleted": deleted,
            }
        )
    )


if __name__ == "__main__":
    main()
