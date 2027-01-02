#!/usr/bin/env python3
"""Verify release tag format, CMakeLists.txt version match, and remote tag commit SHA (TR-DIST-01).

Usage:
  python tools/sdk/check_release_tag.py --tag v1.0.0 --sha <commit-sha> [--remote origin] [--repo-root .]

Checks:
  1. Tag matches v<MAJOR>.<MINOR>.<PATCH> (matching project(Lunivect VERSION X.Y.Z)).
  2. Version after 'v' equals the version in CMakeLists.txt.
  3. Remote tag exists on <remote> and its peeled commit SHA (refs/tags/<tag>^{} for annotated tags,
     or refs/tags/<tag> for lightweight tags) equals --sha.
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import subprocess
import sys

TAG_RE = re.compile(r"^v([0-9]+\.[0-9]+\.[0-9]+)$")
PROJECT_VER_RE = re.compile(r"project\s*\(\s*Lunivect\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)")


def read_cmake_version(repo_root: pathlib.Path) -> str:
    text = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    m = PROJECT_VER_RE.search(text)
    if not m:
        raise ValueError("could not find 'project(Lunivect VERSION X.Y.Z)' in CMakeLists.txt")
    return m.group(1)


def parse_ls_remote_tag(ls_remote_stdout: str, tag: str) -> str | None:
    """Return the peeled commit SHA for refs/tags/<tag> (prefers ^{} over lightweight ref)."""
    peeled_ref = f"refs/tags/{tag}^{{}}"
    plain_ref = f"refs/tags/{tag}"
    peeled_sha = None
    plain_sha = None
    for line in ls_remote_stdout.splitlines():
        parts = line.strip().split()
        if len(parts) < 2:
            continue
        sha, ref = parts[0], parts[1]
        if ref == peeled_ref:
            peeled_sha = sha
        elif ref == plain_ref:
            plain_sha = sha
    return peeled_sha or plain_sha


def validate_release_tag(
    tag: str,
    expected_sha: str,
    cmake_version: str,
    ls_remote_stdout: str,
) -> list[str]:
    errors: list[str] = []
    m = TAG_RE.fullmatch(tag)
    if not m:
        errors.append(
            f"invalid tag '{tag}': expected 'v<MAJOR>.<MINOR>.<PATCH>' matching CMakeLists.txt"
        )
    else:
        tag_version = m.group(1)
        if tag_version != cmake_version:
            errors.append(
                f"tag version '{tag_version}' does not match CMakeLists.txt version '{cmake_version}'"
            )

    tag_sha = parse_ls_remote_tag(ls_remote_stdout, tag)
    if not tag_sha:
        errors.append(f"tag '{tag}' not found on remote")
    elif tag_sha.lower() != expected_sha.strip().lower():
        errors.append(
            f"tag '{tag}' points to commit {tag_sha}, expected {expected_sha.strip()}"
        )
    return errors


def query_remote_tag(remote: str, tag: str, repo_root: pathlib.Path) -> str:
    res = subprocess.run(
        ["git", "ls-remote", remote, f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}"],
        cwd=str(repo_root),
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise RuntimeError(f"git ls-remote failed ({res.returncode}): {res.stderr.strip()}")
    return res.stdout


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--tag", required=True, help="Release tag (e.g. v1.0.0)")
    ap.add_argument("--sha", required=True, help="Commit SHA being built (GITHUB_SHA)")
    ap.add_argument("--remote", default="origin", help="Git remote name or URL (default: origin)")
    ap.add_argument("--repo-root", default=".", type=pathlib.Path)
    args = ap.parse_args(argv)

    repo_root = args.repo_root.resolve()
    try:
        cmake_ver = read_cmake_version(repo_root)
        ls_out = query_remote_tag(args.remote, args.tag, repo_root)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"check_release_tag: ERROR: {exc}", file=sys.stderr)
        return 1

    errors = validate_release_tag(args.tag, args.sha, cmake_ver, ls_out)
    if errors:
        for err in errors:
            print(f"check_release_tag: ERROR: {err}", file=sys.stderr)
        return 1

    print(f"check_release_tag: PASS ({args.tag} == CMake {cmake_ver} == {args.sha[:12]})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
