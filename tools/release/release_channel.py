#!/usr/bin/env python3
"""Classify a Fulla release version against existing git SemVer tags.

Determines whether a release should move floating channels (`:latest` Docker
manifest, GitHub Release `Latest`, npm `latest`) or stay scoped to its minor
maintenance line (`<MAJOR>.<MINOR>` Docker tag, npm `lts-<MAJOR>.<MINOR>`).

Usage:
  python3 tools/release/release_channel.py --version 1.10.2 --tags-from-git
  python3 tools/release/release_channel.py --from-cmake --tags-from-git
  python3 tools/release/release_channel.py --selftest
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path
from typing import Iterable, List, Optional, Tuple

SEMVER_RE = re.compile(
    r"^v?(?P<major>0|[1-9]\d*)\.(?P<minor>0|[1-9]\d*)\.(?P<patch>0|[1-9]\d*)"
    r"(?:-(?P<pre>(?:alpha|beta|rc)\.(?:0|[1-9]\d*)))?$"
)
FINAL_TAG_RE = re.compile(
    r"^v(?P<major>0|[1-9]\d*)\.(?P<minor>0|[1-9]\d*)\.(?P<patch>0|[1-9]\d*)$"
)


def parse_version(raw: str) -> Tuple[Tuple[int, int, int], bool]:
    m = SEMVER_RE.match(raw.strip())
    if not m:
        raise ValueError(
            f"version {raw!r} does not match X.Y.Z or X.Y.Z-(alpha|beta|rc).N"
        )
    triple = (int(m.group("major")), int(m.group("minor")), int(m.group("patch")))
    is_prerelease = m.group("pre") is not None
    return triple, is_prerelease


def parse_final_tags(tags: Iterable[str]) -> List[Tuple[int, int, int]]:
    result: List[Tuple[int, int, int]] = []
    for tag in tags:
        m = FINAL_TAG_RE.match(tag.strip())
        if m:
            result.append(
                (int(m.group("major")), int(m.group("minor")), int(m.group("patch")))
            )
    return result


def read_cmake_version(cmake_path: Path) -> str:
    text = cmake_path.read_text(encoding="utf-8")
    major = re.search(r"FULLA_PROJECT_VERSION_MAJOR\s+(\d+)", text)
    minor = re.search(r"FULLA_PROJECT_VERSION_MINOR\s+(\d+)", text)
    patch = re.search(r"FULLA_PROJECT_VERSION_PATCH\s+(\d+)", text)
    if not (major and minor and patch):
        raise ValueError(f"failed to parse version from {cmake_path}")
    return f"{major.group(1)}.{minor.group(1)}.{patch.group(1)}"


def list_git_tags(cwd: Optional[Path] = None) -> List[str]:
    proc = subprocess.run(
        ["git", "tag", "--list"],
        cwd=str(cwd) if cwd else None,
        check=True,
        capture_output=True,
        text=True,
    )
    return [line.strip() for line in proc.stdout.splitlines() if line.strip()]


def classify(version: str, existing_tags: Iterable[str]) -> dict:
    triple, is_prerelease = parse_version(version)
    major, minor, _patch = triple
    major_minor = f"{major}.{minor}"
    final_tags = parse_final_tags(existing_tags)

    if is_prerelease:
        is_latest = False
        is_latest_in_minor = False
        npm_dist_tag = "next"
    else:
        max_overall = max(final_tags) if final_tags else None
        same_minor = [t for t in final_tags if t[0] == major and t[1] == minor]
        max_in_minor = max(same_minor) if same_minor else None

        is_latest = max_overall is None or triple >= max_overall
        is_latest_in_minor = max_in_minor is None or triple >= max_in_minor
        npm_dist_tag = "latest" if is_latest else f"lts-{major_minor}"

    return {
        "prerelease": is_prerelease,
        "major_minor": major_minor,
        "is_latest": is_latest,
        "is_latest_in_minor": is_latest_in_minor,
        "npm_dist_tag": npm_dist_tag,
    }


def run_selftest() -> int:
    cases = [
        (
            "newest final release advances :latest and minor tag",
            "1.10.2",
            ["v1.10.0", "v1.10.1", "clients/go/v1.10.1", "v1.0.0-skills-modernization"],
            {
                "prerelease": False,
                "major_minor": "1.10",
                "is_latest": True,
                "is_latest_in_minor": True,
                "npm_dist_tag": "latest",
            },
        ),
        (
            "re-running on current highest tag keeps :latest true",
            "v1.10.1",
            ["v1.10.0", "v1.10.1"],
            {
                "prerelease": False,
                "major_minor": "1.10",
                "is_latest": True,
                "is_latest_in_minor": True,
                "npm_dist_tag": "latest",
            },
        ),
        (
            "backport patch after v2.0.0 does NOT regress :latest",
            "1.10.2",
            ["v1.10.0", "v1.10.1", "v2.0.0-rc.1", "v2.0.0"],
            {
                "prerelease": False,
                "major_minor": "1.10",
                "is_latest": False,
                "is_latest_in_minor": True,
                "npm_dist_tag": "lts-1.10",
            },
        ),
        (
            "backport patch while only v2.0.0-rc.1 exists still advances :latest",
            "1.10.2",
            ["v1.10.0", "v1.10.1", "v2.0.0-rc.1"],
            {
                "prerelease": False,
                "major_minor": "1.10",
                "is_latest": True,
                "is_latest_in_minor": True,
                "npm_dist_tag": "latest",
            },
        ),
        (
            "out-of-order older patch does NOT regress minor rolling tag",
            "1.10.1",
            ["v1.10.0", "v1.10.2", "v2.0.0"],
            {
                "prerelease": False,
                "major_minor": "1.10",
                "is_latest": False,
                "is_latest_in_minor": False,
                "npm_dist_tag": "lts-1.10",
            },
        ),
        (
            "prerelease never moves :latest or minor rolling tag",
            "2.0.0-rc.1",
            ["v1.10.0", "v1.10.1"],
            {
                "prerelease": True,
                "major_minor": "2.0",
                "is_latest": False,
                "is_latest_in_minor": False,
                "npm_dist_tag": "next",
            },
        ),
        (
            "first release in empty repo",
            "1.0.0",
            [],
            {
                "prerelease": False,
                "major_minor": "1.0",
                "is_latest": True,
                "is_latest_in_minor": True,
                "npm_dist_tag": "latest",
            },
        ),
    ]

    for name, ver, tags, expected in cases:
        actual = classify(ver, tags)
        if actual != expected:
            print(f"FAIL [{name}]: expected {expected}, got {actual}", file=sys.stderr)
            return 1

    # Invalid version formats must raise ValueError.
    for bad in ("1.10", "v1.10.1-custom", "abc", "1.10.1-rc"):
        try:
            parse_version(bad)
        except ValueError:
            continue
        print(f"FAIL [invalid version {bad!r}]: expected ValueError", file=sys.stderr)
        return 1

    print(f"release_channel selftest: {len(cases)} cases + 4 negative checks PASSED")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", help="Release version (e.g. 1.10.2 or v2.0.0-rc.1)")
    parser.add_argument(
        "--from-cmake",
        action="store_true",
        help="Read version from cmake/Version.cmake",
    )
    parser.add_argument(
        "--cmake-path",
        default="cmake/Version.cmake",
        help="Path to Version.cmake when using --from-cmake",
    )
    parser.add_argument(
        "--tags-from-git",
        action="store_true",
        help="Read existing tags via `git tag --list`",
    )
    parser.add_argument(
        "--tags",
        default="",
        help="Comma-separated tag list (overrides --tags-from-git)",
    )
    parser.add_argument("--json", action="store_true", help="Output JSON instead of key=value")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit tests")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()

    if args.version:
        version = args.version
    elif args.from_cmake:
        version = read_cmake_version(Path(args.cmake_path))
    else:
        parser.error("either --version, --from-cmake, or --selftest is required")

    if args.tags:
        tags = [t.strip() for t in args.tags.split(",") if t.strip()]
    elif args.tags_from_git:
        tags = list_git_tags()
    else:
        tags = []

    res = classify(version, tags)
    if args.json:
        print(json.dumps(res))
    else:
        for k, v in res.items():
            val = str(v).lower() if isinstance(v, bool) else str(v)
            print(f"{k}={val}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
