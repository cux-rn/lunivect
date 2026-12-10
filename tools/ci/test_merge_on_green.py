#!/usr/bin/env python3
"""Self-test for tools/ci/merge_on_green.py: the merge decision on synthetic check results, and a
full run against a fake `gh` that records the calls (no network).

Run: python tools/ci/test_merge_on_green.py      (CI runs it in the "Repository checks" job)
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import json
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import merge_on_green as mog  # noqa: E402

SHA = "a" * 40
REPO = "owner/repo"


def run(name, status="completed", conclusion="success", run_id=1, workflow_id=1, path=None):
    return {"id": run_id, "workflow_id": workflow_id, "name": name,
            "path": path or f".github/workflows/{name.lower().split()[0]}.yml",
            "status": status, "conclusion": conclusion}


def check(name, status="completed", conclusion="success"):
    return {"name": name, "status": status, "conclusion": conclusion}


def pr(**overrides):
    base = {"number": 7, "state": "open", "draft": False, "title": "T1-X: Do a thing", "merged_at": None,
            "head": SHA, "head_ref": "claude/x", "head_repo": REPO, "base": "main",
            "labels": [mog.LABEL]}
    base.update(overrides)
    return base


GREEN_RUNS = [run("CI", run_id=10, workflow_id=1)]
GREEN_CHECKS = [check("Linux linux-gcc-release"), check("Windows win-msvc-debug")]


class Decide(unittest.TestCase):
    def test_all_green_is_ready(self):
        ready, reason = mog.decide(GREEN_RUNS, GREEN_CHECKS)
        self.assertTrue(ready, reason)
        self.assertIn("2 checks", reason)

    def test_no_ci_run_waits(self):
        ready, reason = mog.decide([run("Shaders (macOS)", workflow_id=2)], GREEN_CHECKS)
        self.assertFalse(ready)
        self.assertIn("no CI run", reason)

    def test_running_workflow_waits(self):
        runs = GREEN_RUNS + [run("Shaders (macOS)", status="in_progress", conclusion=None, workflow_id=2)]
        ready, reason = mog.decide(runs, GREEN_CHECKS)
        self.assertFalse(ready)
        self.assertIn("in_progress", reason)

    def test_queued_workflow_without_jobs_waits(self):
        runs = GREEN_RUNS + [run("Shaders (macOS)", status="queued", conclusion=None, workflow_id=2)]
        self.assertFalse(mog.decide(runs, GREEN_CHECKS)[0])

    def test_failed_workflow_blocks(self):
        ready, reason = mog.decide([run("CI", conclusion="failure", workflow_id=1)], GREEN_CHECKS)
        self.assertFalse(ready)
        self.assertIn("failure", reason)

    def test_failed_or_running_check_blocks(self):
        for bad in (check("Fuzz", conclusion="failure"), check("Fuzz", conclusion="cancelled"),
                    check("Fuzz", conclusion="timed_out"), check("Fuzz", conclusion="action_required"),
                    check("Fuzz", status="queued", conclusion=None),
                    check("Fuzz", status="in_progress", conclusion=None)):
            with self.subTest(bad=bad):
                self.assertFalse(mog.decide(GREEN_RUNS, GREEN_CHECKS + [bad])[0])

    def test_skipped_and_neutral_pass(self):
        checks = GREEN_CHECKS + [check("Optional", conclusion="skipped"), check("Info", conclusion="neutral")]
        self.assertTrue(mog.decide(GREEN_RUNS, checks)[0])

    def test_no_checks_waits(self):
        self.assertFalse(mog.decide(GREEN_RUNS, [])[0])

    def test_own_runs_and_checks_are_ignored(self):
        runs = GREEN_RUNS + [run(mog.SELF_NAME, status="in_progress", conclusion=None, workflow_id=3)]
        checks = GREEN_CHECKS + [check(mog.SELF_NAME, status="in_progress", conclusion=None)]
        self.assertTrue(mog.decide(runs, checks)[0])

    def test_only_the_latest_run_of_a_workflow_counts(self):
        cancelled_then_green = [run("CI", conclusion="cancelled", run_id=5, workflow_id=1),
                                run("CI", run_id=9, workflow_id=1)]
        self.assertTrue(mog.decide(cancelled_then_green, GREEN_CHECKS)[0])
        green_then_failed = [run("CI", run_id=5, workflow_id=1),
                             run("CI", conclusion="failure", run_id=9, workflow_id=1)]
        self.assertFalse(mog.decide(green_then_failed, GREEN_CHECKS)[0])


class SkipReason(unittest.TestCase):
    def test_mergeable(self):
        self.assertIsNone(mog.skip_reason(pr(), SHA, REPO))

    def test_reasons(self):
        cases = [(pr(state="closed"), "closed"),
                 (pr(state="closed", merged_at="2026-12-03T00:00:00Z"), "merged"),
                 (pr(draft=True), "draft"),
                 (pr(head_repo="someone/lunivect"), "from a fork"),
                 (pr(labels=["docs"]), "not labeled"),
                 (pr(head="b" * 40), "head moved")]
        for p, expected in cases:
            with self.subTest(expected=expected):
                self.assertIn(expected, mog.skip_reason(p, SHA, REPO))


class FakeGh:
    """Answers the API paths merge_on_green.py reads and records every call."""

    def __init__(self, prs, runs, checks, fail_merge=False, stacked=(), direct=None,
                 merge_error=None, comments=()):
        self.prs, self.runs, self.checks, self.fail_merge = prs, runs, checks, fail_merge
        self.merge_error = merge_error
        self.comments = list(comments)
        self.stacked = list(stacked)   # open pull requests whose base is the merged branch
        self.direct = direct or {}     # run id -> the run as `actions/runs/{id}` returns it
        self.calls = []

    def __call__(self, *args):
        self.calls.append(args)
        if args[0] == "api" and args[1] == "--paginate":
            path = args[2]
            if "/issues/" in path and "/comments" in path:
                items = self.comments
            elif "/pulls?" in path:
                items = self.stacked
            elif path.endswith(f"commits/{SHA}/pulls") or "/pulls/" in path:
                items = self.prs
            elif "actions/runs/" in path:
                items = [self.direct[int(path.rsplit("/", 1)[1])]]
            elif "actions/runs" in path:
                items = self.runs
            elif "check-runs" in path:
                items = self.checks
            else:
                raise AssertionError(f"unexpected API path {path}")
            return "".join(json.dumps(i) + "\n" for i in items)
        if args[:3] == ("pr", "merge", "7") and (self.fail_merge or self.merge_error):
            raise RuntimeError(self.merge_error or "gh pr merge failed: merge conflict")
        return ""

    def merged(self):
        return [c for c in self.calls if c[:2] == ("pr", "merge")]

    def posted_comments(self):
        return [c for c in self.calls if c[:2] == ("pr", "comment")]


class Main(unittest.TestCase):
    def run_main(self, fake, *extra):
        saved = mog.gh
        mog.gh = fake
        out, err = io.StringIO(), io.StringIO()
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = mog.main(["--repo", REPO, *extra])
        finally:
            mog.gh = saved
        return code, out.getvalue() + err.getvalue()

    def test_merges_deletes_branch_and_restarts_workflows(self):
        runs = GREEN_RUNS + [run("Shaders (macOS)", run_id=11, workflow_id=2,
                                 path=".github/workflows/shaders-macos.yml")]
        fake = FakeGh([pr()], runs, GREEN_CHECKS)
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 0, out)
        merge = fake.merged()
        self.assertEqual(len(merge), 1)
        self.assertIn("--match-head-commit", merge[0])
        self.assertEqual(merge[0][merge[0].index("--match-head-commit") + 1], SHA)
        self.assertIn("Merge PR #7: T1-X: Do a thing", merge[0])
        self.assertIn(("api", "-X", "DELETE", f"repos/{REPO}/git/refs/heads/claude/x"), fake.calls)
        started = sorted(c[2] for c in fake.calls if c[:2] == ("workflow", "run"))
        self.assertEqual(started, ["ci.yml", "shaders-macos.yml"])
        self.assertTrue(all(c[c.index("--ref") + 1] == "main" for c in fake.calls if c[:2] == ("workflow", "run")))

    def test_waits_while_checks_run(self):
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS + [check("Fuzz", status="in_progress", conclusion=None)])
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 0)
        self.assertEqual(fake.merged(), [])
        self.assertIn("waiting", out)

    def test_unlabeled_pr_is_left_alone(self):
        fake = FakeGh([pr(labels=[])], GREEN_RUNS, GREEN_CHECKS)
        self.assertEqual(self.run_main(fake, "--sha", SHA)[0], 0)
        self.assertEqual(fake.merged(), [])

    def test_dry_run_does_not_merge(self):
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS)
        code, out = self.run_main(fake, "--pr", "7", "--dry-run")
        self.assertEqual(code, 0)
        self.assertEqual(fake.merged(), [])
        self.assertIn("would merge", out)

    def test_stacked_prs_move_to_the_base_before_the_branch_is_deleted(self):
        # Deleting a branch through the API closes the pull requests based on it (PR #26 was closed
        # that way when #25 merged), so they must be moved to the merged pull request's base first.
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, stacked=[{"number": 8}, {"number": 9}])
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 0, out)
        listing = [c for c in fake.calls if c[:2] == ("api", "--paginate") and "/pulls?" in c[2]]
        self.assertEqual(len(listing), 1)
        self.assertIn("state=open", listing[0][2])
        self.assertIn("base=claude%2Fx", listing[0][2])
        moves = [c for c in fake.calls if c[:3] == ("api", "-X", "PATCH")]
        self.assertEqual(moves, [("api", "-X", "PATCH", f"repos/{REPO}/pulls/8", "-f", "base=main"),
                                 ("api", "-X", "PATCH", f"repos/{REPO}/pulls/9", "-f", "base=main")])
        delete = fake.calls.index(("api", "-X", "DELETE", f"repos/{REPO}/git/refs/heads/claude/x"))
        self.assertTrue(all(fake.calls.index(m) < delete for m in moves))

    def test_trigger_missing_from_the_run_list_is_read_directly(self):
        # KI-037: CI on PR #36 finished, the workflow_run trigger came 4 s later, and the list of
        # runs for the commit did not contain the CI run yet: "no CI run on this commit yet".
        trigger = dict(run("CI", run_id=10, workflow_id=1), head_sha=SHA)
        fake = FakeGh([pr()], [], GREEN_CHECKS, direct={10: trigger})
        code, out = self.run_main(fake, "--sha", SHA, "--run-id", "10")
        self.assertEqual(code, 0, out)
        self.assertEqual(len(fake.merged()), 1, out)
        self.assertIn("was not listed yet", out)
        self.assertIn(("api", "--paginate", f"repos/{REPO}/actions/runs/10", "--jq",
                       f"{mog.TRIGGER_FIELDS} | tojson"), fake.calls)

    def test_trigger_replaces_a_stale_listed_copy(self):
        stale = [run("CI", status="in_progress", conclusion=None, run_id=10, workflow_id=1)]
        trigger = dict(run("CI", run_id=10, workflow_id=1), head_sha=SHA)
        fake = FakeGh([pr()], stale, GREEN_CHECKS, direct={10: trigger})
        code, out = self.run_main(fake, "--sha", SHA, "--run-id", "10")
        self.assertEqual(code, 0, out)
        self.assertEqual(len(fake.merged()), 1, out)

    def test_trigger_of_another_commit_is_ignored(self):
        trigger = dict(run("CI", run_id=10, workflow_id=1), head_sha="b" * 40)
        fake = FakeGh([pr()], [], GREEN_CHECKS, direct={10: trigger})
        code, out = self.run_main(fake, "--sha", SHA, "--run-id", "10")
        self.assertEqual(code, 0, out)
        self.assertEqual(fake.merged(), [])
        self.assertIn("not this commit; ignored", out)

    def test_failed_trigger_still_blocks(self):
        trigger = dict(run("CI", conclusion="failure", run_id=10, workflow_id=1), head_sha=SHA)
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, direct={10: trigger})
        code, out = self.run_main(fake, "--sha", SHA, "--run-id", "10")
        self.assertEqual(code, 0, out)
        self.assertEqual(fake.merged(), [])
        self.assertIn("concluded failure", out)

    def test_fork_branch_is_not_deleted(self):
        fake = FakeGh([pr(head_repo="someone/fork")], GREEN_RUNS, GREEN_CHECKS)
        self.assertEqual(self.run_main(fake, "--sha", SHA)[0], 0)
        self.assertFalse(any(c[:3] == ("api", "-X", "DELETE") for c in fake.calls))

    def test_failed_merge_fails_the_job_and_stops(self):
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, fail_merge=True)
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 1)
        self.assertIn("merge conflict", out)
        self.assertEqual(fake.posted_comments(), [])
        self.assertFalse(any(c[:2] == ("workflow", "run") for c in fake.calls))

    def test_workflow_permission_error_posts_comment(self):
        err = ("gh pr merge failed: refusing to allow a GitHub App to create or update workflow "
               ".github/workflows/ci.yml without workflows permission")
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, merge_error=err)
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 1)
        self.assertIn("workflows permission", out)
        posted = fake.posted_comments()
        self.assertEqual(len(posted), 1)
        body = posted[0][posted[0].index("--body") + 1]
        self.assertIn(mog.WORKFLOW_PERM_MARKER, body)
        self.assertIn(SHA[:12], body)
        self.assertIn("--match-head-commit", body)
        self.assertIn("KI-059", body)
        self.assertFalse(any(c[:2] == ("workflow", "run") for c in fake.calls))

    def test_workflow_permission_error_deduplicates_comment_for_same_sha(self):
        err = ("gh pr merge failed: refusing to allow a GitHub App to create or update workflow "
               ".github/workflows/ci.yml without `workflows` permission")
        existing = [{"body": f"{mog.WORKFLOW_PERM_MARKER}\nalready noted for `{SHA[:12]}`"}]
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, merge_error=err, comments=existing)
        code, _ = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 1)
        self.assertEqual(fake.posted_comments(), [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
