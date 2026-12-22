#!/usr/bin/env python3
"""Merge pull requests labeled `merge-on-green` once every check on their head commit has passed.

GitHub's own auto-merge waits only for *required* status checks, and a private repository on the
free plan cannot require any (branch protection and rulesets are unavailable). So
.github/workflows/merge-on-green.yml runs this script whenever a CI workflow finishes or the label
is added. The label is the owner's approval to merge (DECISIONS.md 2026-12-03), given by the owner or by
a reviewer the owner authorized after approving the PR (DECISIONS.md 2026-12-04, AGENTS.md §3).

A pull request is merged when all of these hold:
  - it is open, not a draft, labeled `merge-on-green`, and its head is still the commit checked;
  - its branch is in this repository, not in a fork (the repository is public; see skip_reason);
  - the `merge-on-green` label event in the PR timeline occurred after the latest commit and after
    any force-push (no unreviewed commits pushed after labeling);
  - `.github/workflows/ci.yml` has a `pull_request` run on this commit that completed with `success`,
    and the latest run of every other workflow completed cleanly;
  - every check run on the commit completed with success, neutral or skipped.
Ignored are only the merge workflow's own runs (`.github/workflows/merge-on-green.yml`) with its own
`github-actions` check runs, and the runs of `.github/workflows/macos.yml` with theirs. Anything still queued or running means "not yet": the
next workflow to finish runs the script again.

The list of workflow runs for a commit (`actions/runs?head_sha=`) can lag a few seconds behind: when
CI had just finished, it once did not contain that run yet, the script waited, and no later workflow
came to run it again (KI-037). So the workflow passes the run that triggered it (`--run-id`), and the
script reads that run directly and uses it in place of whatever the list says about it.

After a merge the script moves the open pull requests based on the merged branch to its base, deletes
the branch, and starts, on the base branch, every workflow that ran on the pull request: a merge made
with the workflow token does not trigger push workflows.

The script only reads the GitHub API and calls `gh`; it never checks out or runs pull request code.

Usage:
  python tools/ci/merge_on_green.py --repo OWNER/NAME --sha SHA [--run-id ID] [--dry-run]
  python tools/ci/merge_on_green.py --repo OWNER/NAME --pr NUMBER [--dry-run]
Needs `gh` signed in (in CI: GH_TOKEN). Self-test: tools/ci/test_merge_on_green.py.
SPDX-License-Identifier: MIT
"""
import argparse
from datetime import datetime, timezone
import json
import os
import subprocess
import sys
from urllib.parse import quote

LABEL = "merge-on-green"
SELF_NAME = "Merge on green"   # job/check name of merge-on-green.yml
SELF_WORKFLOW_PATH = ".github/workflows/merge-on-green.yml"
SELF_CHECK_APP = "github-actions"
CI_WORKFLOW_PATH = ".github/workflows/ci.yml"
REQUIRED_WORKFLOW_PATHS = (CI_WORKFLOW_PATH,)
# Started by hand on branches that change macOS code; its result does not hold up a merge
# (docs/decisions/2026-12-23-macos-not-on-pull-requests.md).
NOT_BLOCKING_WORKFLOW_PATH = ".github/workflows/macos.yml"
PASSED = {"success", "neutral", "skipped"}
WORKFLOW_PERM_MARKER = "<!-- merge-on-green:workflow-permission -->"

RUN_FIELDS = "{id, workflow_id, name, path, event, status, conclusion, check_suite_id}"
TRIGGER_FIELDS = "{id, workflow_id, name, path, event, status, conclusion, check_suite_id, head_sha}"
CHECK_FIELDS = "{name, status, conclusion, app: .app.slug, suite: .check_suite.id}"
TIMELINE_FIELDS = ("{event, created_at, label: (.label.name // null), sha: (.sha // null), "
                   "committer_date: (.committer.date // null)}")
PR_FIELDS = ("{number, state, draft, title, merged_at, head: .head.sha, head_ref: .head.ref, "
             "head_repo: .head.repo.full_name, base: .base.ref, labels: [.labels[].name]}")


def parse_iso8601(value):
    """Parse an ISO-8601 UTC/offset timestamp into a timezone-aware datetime, or None."""
    if not value or not isinstance(value, str):
        return None
    try:
        dt = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        return None
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return dt.astimezone(timezone.utc)


def label_freshness_error(timeline, sha):
    """Defense-in-depth timeline check: verify `merge-on-green` was applied after the latest commit
    and after any force-push. Returns an error string if merging must be blocked, or None.

    Limitation (16-ci.md 6.1): GitHub's `issues/{number}/timeline` orders `committed` events by
    commit timestamp (`committer.date`), NOT by push time, and does not emit a separate event for
    ordinary pushes. A commit authored locally at 10:00, labeled on an older head at 10:05, and
    pushed at 10:10 appears before the label in the timeline. Primary protection against that race
    is the `unlabel-on-push` job on `pull_request: [synchronize]` in
    `.github/workflows/merge-on-green.yml`, which strips the label immediately on every push."""
    last_label_idx = None
    last_label_ts = None
    for idx, ev in enumerate(timeline):
        kind = ev.get("event")
        if kind == "labeled" and ev.get("label") == LABEL:
            ts = parse_iso8601(ev.get("created_at"))
            if ts is not None:
                last_label_idx = idx
                last_label_ts = ts
        elif kind == "unlabeled" and ev.get("label") == LABEL:
            last_label_idx = None
            last_label_ts = None

    if last_label_idx is None or last_label_ts is None:
        return f"no {LABEL} label event found in timeline"

    saw_head_commit = False
    for idx, ev in enumerate(timeline):
        kind = ev.get("event")
        if kind == "committed":
            if idx > last_label_idx:
                return f"new commit pushed after {LABEL} label; re-apply label after reviewing"
            c_ts = parse_iso8601(ev.get("committer_date"))
            if c_ts is not None and c_ts > last_label_ts:
                return f"commit timestamp is after {LABEL} label; re-apply label after reviewing"
            if ev.get("sha") == sha:
                saw_head_commit = True
        elif kind == "head_ref_force_pushed":
            fp_ts = parse_iso8601(ev.get("created_at"))
            if idx > last_label_idx or (fp_ts is not None and fp_ts > last_label_ts):
                return f"branch force-pushed after {LABEL} label; re-apply label after reviewing"

    if not saw_head_commit:
        return f"head commit {sha[:12]} not found before {LABEL} label in timeline"
    return None


def latest_runs(workflow_runs):
    """The newest run of each workflow, without the merge workflow's own runs."""
    latest = {}
    for run in workflow_runs:
        if run.get("path") == SELF_WORKFLOW_PATH:
            continue
        key = run["workflow_id"]
        if key not in latest or run["id"] > latest[key]["id"]:
            latest[key] = run
    return sorted(latest.values(), key=lambda r: (r.get("path") or "", r["name"]))


def with_trigger(workflow_runs, trigger, sha):
    """`workflow_runs` with the run that triggered this evaluation, as read directly: it replaces the
    listed copy, which may be missing or stale (KI-037). A run of another commit changes nothing."""
    if trigger is None or trigger.get("head_sha") != sha:
        return workflow_runs
    run = {key: trigger.get(key) for key in ("id", "workflow_id", "name", "path", "event", "status", "conclusion",
                                             "check_suite_id")}
    return [r for r in workflow_runs if r["id"] != run["id"]] + [run]


def _is_self_check(check):
    return (check.get("app") == SELF_CHECK_APP
            and check.get("name") in (SELF_NAME, "Remove merge-on-green on push"))


def decide(workflow_runs, check_runs, required_paths=REQUIRED_WORKFLOW_PATHS):
    """(ready, reason) for one commit. Pure, so the self-test can drive it."""
    ignored_suites = {run["check_suite_id"] for run in workflow_runs
                      if run.get("path") == NOT_BLOCKING_WORKFLOW_PATH and run.get("check_suite_id") is not None}
    workflow_runs = [run for run in workflow_runs if run.get("path") != NOT_BLOCKING_WORKFLOW_PATH]
    check_runs = [check for check in check_runs if check.get("suite") not in ignored_suites]
    runs = latest_runs(workflow_runs)

    # Required workflows must match exact path, originate from `pull_request`, and conclude `success`.
    latest_pr_by_path = {}
    for run in workflow_runs:
        if run.get("path") == SELF_WORKFLOW_PATH:
            continue
        if run.get("event") != "pull_request":
            continue
        p = run.get("path")
        if p and (p not in latest_pr_by_path or run["id"] > latest_pr_by_path[p]["id"]):
            latest_pr_by_path[p] = run

    for req_path in required_paths:
        req_run = latest_pr_by_path.get(req_path)
        if req_run is None:
            return False, f"no pull_request run of {req_path} on this commit yet"
        if req_run["status"] != "completed":
            return False, f"required workflow '{req_path}' is {req_run['status']}"
        if req_run["conclusion"] != "success":
            return False, f"required workflow '{req_path}' concluded {req_run['conclusion']} (must be success)"

    for run in runs:
        if run["status"] != "completed":
            return False, f"workflow '{run['name']}' is {run['status']}"
        if run["conclusion"] not in PASSED:
            return False, f"workflow '{run['name']}' concluded {run['conclusion']}"

    checks = sorted((c for c in check_runs if not _is_self_check(c)), key=lambda c: c["name"])
    if not checks:
        return False, "no check runs on this commit yet"
    for check in checks:
        if check["status"] != "completed":
            return False, f"check '{check['name']}' is {check['status']}"
        if check["conclusion"] not in PASSED:
            return False, f"check '{check['name']}' concluded {check['conclusion']}"
    return True, f"{len(checks)} checks in {len(runs)} workflow run(s) passed"


def skip_reason(pr, sha, repo):
    """Why this pull request must not be merged for `sha`, or None."""
    if pr["state"] != "open":
        return "merged" if pr.get("merged_at") else "closed"
    if pr["draft"]:
        return "draft"
    if pr["head_repo"] != repo:
        # The label stays on a pull request when its author pushes again, and the author of a fork
        # needs no write access to do so: whatever they push after the review would be merged as
        # soon as CI passes. Pull requests from forks are merged by a maintainer by hand.
        return "from a fork; merge it by hand after reviewing the final commit"
    if LABEL not in pr["labels"]:
        return f"not labeled {LABEL}"
    if pr["head"] != sha:
        return f"head moved to {pr['head'][:12]}"
    return None


def is_workflow_permission_error(message):
    """True when GitHub refused the merge because GITHUB_TOKEN lacks `workflows` permission (KI-059)."""
    low = message.lower()
    return ("create or update workflow" in low
            or "without `workflows` permission" in low
            or "without workflows permission" in low)


def notify_workflow_permission_error(repo, pr, sha):
    """Leave a visible PR comment (once per commit) explaining how to finish merging (KI-059)."""
    number = pr["number"]
    base = pr["base"]
    short_sha = sha[:12]
    try:
        # api_items() passes --paginate so every page of comments (beyond the first 100) is inspected.
        existing = api_items(f"repos/{repo}/issues/{number}/comments?per_page=100", ".[] | {body}")
        if any(WORKFLOW_PERM_MARKER in (c.get("body") or "") and short_sha in (c.get("body") or "")
               for c in existing):
            return
        body = (
            f"{WORKFLOW_PERM_MARKER}\n"
            f"`merge-on-green` 无法自动合并提交 `{short_sha}`：本 PR 修改了 `.github/workflows/*` "
            f"且合并提交会生成新的工作流文件变更，GitHub Actions 工作流令牌缺少 `workflows` 权限（KI-059）。\n\n"
            f"请任选其一处理：\n"
            f"1. **审查者手动合并**（推荐，核对头提交未变后执行）："
            f"`gh pr merge {number} --repo {repo} --merge --match-head-commit {sha}`\n"
            f"2. **先同步 `{base}`**：将 `{base}` 合并进本分支使工作流文件与 `{base}` 保持最新，等待 CI 通过后再合并。"
        )
        gh("pr", "comment", str(number), "--repo", repo, "--body", body)
        print(f"PR #{number}: posted workflow-permission notice comment (KI-059)")
    except RuntimeError as ce:
        print(f"merge_on_green: PR #{number}: failed to post workflow-permission comment: {ce}", file=sys.stderr)


def gh(*args):
    """Run gh and return its stdout; the self-test replaces this function."""
    proc = subprocess.run(["gh", *args], capture_output=True, text=True, encoding="utf-8")
    if proc.returncode != 0:
        raise RuntimeError(f"gh {' '.join(args[:3])} failed: {proc.stderr.strip()}")
    return proc.stdout


def api_items(path, jq):
    out = gh("api", "--paginate", path, "--jq", f"{jq} | tojson")
    return [json.loads(line) for line in out.splitlines() if line.strip()]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--repo", required=True, help="OWNER/NAME")
    which = ap.add_mutually_exclusive_group(required=True)
    which.add_argument("--sha", help="a commit whose checks finished; checks its open pull requests")
    which.add_argument("--pr", type=int, help="a pull request number; checks its head commit")
    ap.add_argument("--run-id", type=int,
                    help="the workflow run that just finished (workflow_run trigger); read directly (KI-037)")
    ap.add_argument("--dry-run", action="store_true", help="report, do not merge")
    args = ap.parse_args(argv)
    repo = args.repo
    trigger = None

    try:
        if args.pr is not None:
            prs = api_items(f"repos/{repo}/pulls/{args.pr}", PR_FIELDS)
            sha = prs[0]["head"]
        else:
            sha = args.sha
            prs = api_items(f"repos/{repo}/commits/{sha}/pulls", f".[] | {PR_FIELDS}")
        runs = api_items(f"repos/{repo}/actions/runs?head_sha={sha}&per_page=100",
                         f".workflow_runs[] | {RUN_FIELDS}")
        checks = api_items(f"repos/{repo}/commits/{sha}/check-runs?per_page=100",
                           f".check_runs[] | {CHECK_FIELDS}")
        if args.run_id is not None:
            found = api_items(f"repos/{repo}/actions/runs/{args.run_id}", TRIGGER_FIELDS)
            trigger = found[0] if found else None
    except RuntimeError as e:
        print(f"merge_on_green: {e}", file=sys.stderr)
        return 1

    if trigger is not None:
        if trigger["head_sha"] != sha:
            print(f"{sha[:12]}: run {trigger['id']} is for {trigger['head_sha'][:12]}, not this commit; ignored")
        elif not any(r["id"] == trigger["id"] for r in runs):
            print(f"{sha[:12]}: run {trigger['id']} ({trigger['name']}) was not listed yet; read directly (KI-037)")
    runs = with_trigger(runs, trigger, sha)
    base_ready, base_reason = decide(runs, checks)
    print(f"{sha[:12]}: {'ready' if base_ready else 'not ready'}: {base_reason}")
    if not prs:
        print(f"{sha[:12]}: no pull request has this commit")
    for pr in prs:
        number = pr["number"]
        why = skip_reason(pr, sha, repo)
        if why:
            print(f"PR #{number}: skipped ({why})")
            continue
        try:
            timeline = api_items(f"repos/{repo}/issues/{number}/timeline?per_page=100",
                                 f".[] | {TIMELINE_FIELDS}")
        except RuntimeError as e:
            print(f"merge_on_green: PR #{number}: {e}", file=sys.stderr)
            return 1
        fresh_err = label_freshness_error(timeline, sha)
        if fresh_err:
            print(f"PR #{number}: skipped ({fresh_err})")
            continue
        ready, reason = decide(runs, checks)
        if not ready:
            print(f"PR #{number}: waiting ({reason})")
            continue
        if args.dry_run:
            print(f"PR #{number}: would merge")
            continue
        try:
            gh("pr", "merge", str(number), "--repo", repo, "--merge", "--match-head-commit", sha,
               "--subject", f"Merge PR #{number}: {pr['title']}",
               "--body", f"Merged by merge-on-green: {reason} on {sha[:12]}.")
            print(f"PR #{number}: merged")
        except RuntimeError as e:
            print(f"merge_on_green: PR #{number}: {e}", file=sys.stderr)
            if is_workflow_permission_error(str(e)):
                notify_workflow_permission_error(repo, pr, sha)
            return 1
        try:
            if pr["head_repo"] == repo:
                # Deleting a branch through the API closes every open pull request based on it, and
                # one closed that way cannot be reopened while its base is gone. GitHub retargets
                # them only when it deletes the branch itself, so move them to this base first.
                stacked = api_items(f"repos/{repo}/pulls?state=open&base={quote(pr['head_ref'], safe='')}"
                                    "&per_page=100", ".[] | {number}")
                for dep in stacked:
                    gh("api", "-X", "PATCH", f"repos/{repo}/pulls/{dep['number']}", "-f", f"base={pr['base']}")
                    print(f"PR #{dep['number']}: base moved from {pr['head_ref']} to {pr['base']}")
                gh("api", "-X", "DELETE", f"repos/{repo}/git/refs/heads/{pr['head_ref']}")
                print(f"PR #{number}: deleted branch {pr['head_ref']}")
            restarted = set()
            for run in latest_runs(runs):
                if run.get("event") != "pull_request":
                    continue
                workflow = os.path.basename(run.get("path") or "")
                if not workflow or workflow in restarted:
                    continue
                restarted.add(workflow)
                gh("workflow", "run", workflow, "--repo", repo, "--ref", pr["base"])
                print(f"PR #{number}: started {workflow} on {pr['base']}")
        except RuntimeError as e:
            # The merge itself succeeded; fail the job so the missing follow-up is visible.
            print(f"merge_on_green: PR #{number} merged, but: {e}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
