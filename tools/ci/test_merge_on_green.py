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


def run(name, status="completed", conclusion="success", run_id=1, workflow_id=1, path=None,
        event="pull_request", suite=None):
    default_paths = {
        "CI": ".github/workflows/ci.yml",
        "CodeQL": ".github/workflows/codeql.yml",
        mog.SELF_NAME: ".github/workflows/merge-on-green.yml",
    }
    resolved_path = path or default_paths.get(name, f".github/workflows/{name.lower().split()[0]}.yml")
    return {"id": run_id, "workflow_id": workflow_id, "name": name, "path": resolved_path,
            "event": event, "status": status, "conclusion": conclusion, "check_suite_id": suite}


def check(name, status="completed", conclusion="success", app="github-actions", suite=None):
    return {"name": name, "status": status, "conclusion": conclusion, "app": app, "suite": suite}


def pr(**overrides):
    base = {"number": 7, "state": "open", "draft": False, "title": "T1-X: Do a thing", "merged_at": None,
            "head": SHA, "head_ref": "claude/x", "head_repo": REPO, "base": "main",
            "labels": [mog.LABEL]}
    base.update(overrides)
    return base


def ev_commit(sha=SHA, date="2026-12-14T04:00:00Z"):
    return {"event": "committed", "sha": sha, "created_at": None, "label": None, "committer_date": date}


def ev_label(label=mog.LABEL, created_at="2026-12-14T04:05:00Z"):
    return {"event": "labeled", "sha": None, "created_at": created_at, "label": label, "committer_date": None}


def ev_unlabel(label=mog.LABEL, created_at="2026-12-14T04:04:00Z"):
    return {"event": "unlabeled", "sha": None, "created_at": created_at, "label": label, "committer_date": None}


def ev_force_push(created_at="2026-12-14T04:06:00Z"):
    return {"event": "head_ref_force_pushed", "sha": None, "created_at": created_at,
            "label": None, "committer_date": None}


GREEN_RUNS = [run("CI", run_id=10, workflow_id=1)]
GREEN_CHECKS = [check("Linux linux-gcc-release"), check("Windows win-msvc-debug")]
CLEAN_TIMELINE = [ev_commit(SHA, "2026-12-14T04:00:00Z"), ev_label(mog.LABEL, "2026-12-14T04:05:00Z")]


class Decide(unittest.TestCase):
    def test_all_green_is_ready(self):
        ready, reason = mog.decide(GREEN_RUNS, GREEN_CHECKS)
        self.assertTrue(ready, reason)
        self.assertIn("2 checks", reason)

    def test_no_ci_run_waits(self):
        ready, reason = mog.decide([run("Shaders (macOS)", workflow_id=2)], GREEN_CHECKS)
        self.assertFalse(ready)
        self.assertIn("ci.yml", reason)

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

    def test_spoofed_ci_name_or_non_pr_event_blocks(self):
        # 16-ci.md 6.4: matching only by workflow name or ignoring event allows bypass.
        fake_path = [run("CI", path=".github/workflows/fake.yml", workflow_id=9)]
        self.assertFalse(mog.decide(fake_path, GREEN_CHECKS)[0])
        push_event = [run("CI", event="push", workflow_id=1)]
        self.assertFalse(mog.decide(push_event, GREEN_CHECKS)[0])

    def test_required_workflow_skipped_or_neutral_blocks(self):
        # 16-ci.md 6.4: required workflows must conclude strictly 'success'.
        for concl in ("skipped", "neutral"):
            with self.subTest(conclusion=concl):
                ready, reason = mog.decide([run("CI", conclusion=concl, workflow_id=1)], GREEN_CHECKS)
                self.assertFalse(ready, reason)

    def test_external_app_check_named_merge_on_green_is_not_ignored(self):
        # 16-ci.md 6.4: only github-actions' own Merge on green check is ignored.
        bad = check(mog.SELF_NAME, conclusion="failure", app="external-security-app")
        ready, reason = mog.decide(GREEN_RUNS, GREEN_CHECKS + [bad])
        self.assertFalse(ready, reason)

    def test_spoofed_self_workflow_name_with_different_path_is_not_ignored(self):
        # 16-ci.md 6.4: ignore self by exact workflow path, not display name.
        bad = run(mog.SELF_NAME, path=".github/workflows/other.yml", conclusion="failure", workflow_id=99)
        ready, reason = mog.decide(GREEN_RUNS + [bad], GREEN_CHECKS)
        self.assertFalse(ready, reason)


class MacosDoesNotBlock(unittest.TestCase):
    """macos.yml is started by hand on a pull request's branch, and nobody waits for it."""

    @staticmethod
    def with_macos(status, conclusion):
        runs = GREEN_RUNS + [run("macOS", status, conclusion, run_id=50, workflow_id=60, suite=700,
                                 path=".github/workflows/macos.yml", event="workflow_dispatch")]
        return runs, GREEN_CHECKS + [check("macOS macos-clang-debug", status, conclusion, suite=700)]

    def test_ready_whatever_macos_does(self):
        for status, conclusion in (("queued", None), ("in_progress", None), ("completed", "failure"),
                                   ("completed", "cancelled"), ("completed", "success")):
            ready, reason = mog.decide(*self.with_macos(status, conclusion))
            self.assertTrue(ready, f"{status}/{conclusion}: {reason}")

    def test_only_its_own_checks_are_ignored(self):
        runs, checks = self.with_macos("queued", None)
        for other in (check("macOS macos-clang-debug", conclusion="failure", suite=701),
                      check("Linux linux-gcc-release", conclusion="failure")):
            ready, reason = mog.decide(runs, checks + [other])
            self.assertFalse(ready, reason)

    def test_does_not_stand_in_for_ci(self):
        runs, checks = self.with_macos("completed", "success")
        ready, reason = mog.decide([r for r in runs if r["name"] != "CI"], checks)
        self.assertFalse(ready, reason)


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


class LabelFreshness(unittest.TestCase):
    def test_label_after_head_commit_passes(self):
        self.assertIsNone(mog.label_freshness_error(CLEAN_TIMELINE, SHA))

    def test_commit_pushed_after_label_blocks(self):
        # 16-ci.md 6.1: new commit after merge-on-green label must block merge.
        tl = [
            ev_commit("1" * 40, "2026-12-14T04:00:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:05:00Z"),
            ev_commit(SHA, "2026-12-14T04:10:00Z"),
        ]
        err = mog.label_freshness_error(tl, SHA)
        self.assertIsNotNone(err)
        self.assertIn("after", err)

    def test_force_push_after_label_blocks(self):
        tl = [
            ev_commit(SHA, "2026-12-14T04:00:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:05:00Z"),
            ev_force_push("2026-12-14T04:06:00Z"),
        ]
        err = mog.label_freshness_error(tl, SHA)
        self.assertIsNotNone(err)
        self.assertIn("force-push", err)

    def test_reapplied_label_after_new_commit_passes(self):
        tl = [
            ev_commit("1" * 40, "2026-12-14T04:00:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:02:00Z"),
            ev_unlabel(mog.LABEL, "2026-12-14T04:03:00Z"),
            ev_commit(SHA, "2026-12-14T04:04:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:05:00Z"),
        ]
        self.assertIsNone(mog.label_freshness_error(tl, SHA))

    def test_committer_date_after_label_blocks(self):
        tl = [
            ev_commit(SHA, "2026-12-14T04:10:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:05:00Z"),
        ]
        err = mog.label_freshness_error(tl, SHA)
        self.assertIsNotNone(err)
        self.assertIn("timestamp", err)

    def test_missing_label_event_blocks(self):
        err = mog.label_freshness_error([ev_commit(SHA)], SHA)
        self.assertIsNotNone(err)
        self.assertIn("no merge-on-green label event", err)


class FakeGh:
    """Answers the API paths merge_on_green.py reads and records every call."""

    def __init__(self, prs, runs, checks, fail_merge=False, stacked=(), direct=None,
                 merge_error=None, comments=(), timeline=None):
        self.prs, self.runs, self.checks, self.fail_merge = prs, runs, checks, fail_merge
        self.merge_error = merge_error
        self.comments = list(comments)
        self.stacked = list(stacked)   # open pull requests whose base is the merged branch
        self.direct = direct or {}     # run id -> the run as `actions/runs/{id}` returns it
        self.timeline = list(CLEAN_TIMELINE if timeline is None else timeline)
        self.calls = []

    def __call__(self, *args):
        self.calls.append(args)
        if args[0] == "api" and args[1] == "--paginate":
            path = args[2]
            if "/issues/" in path and "/comments" in path:
                items = self.comments
            elif "/issues/" in path and "/timeline" in path:
                items = self.timeline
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
        runs = GREEN_RUNS + [run("Performance and size", run_id=11, workflow_id=2,
                                 path=".github/workflows/perf-size.yml")]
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
        self.assertEqual(started, ["ci.yml", "perf-size.yml"])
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

    def test_push_after_label_skips_merge_in_main(self):
        tl = [
            ev_commit("1" * 40, "2026-12-14T04:00:00Z"),
            ev_label(mog.LABEL, "2026-12-14T04:05:00Z"),
            ev_commit(SHA, "2026-12-14T04:08:00Z"),
        ]
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, timeline=tl)
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 0, out)
        self.assertEqual(fake.merged(), [])
        self.assertIn("skipped", out)

    def test_synchronize_unlabels_even_when_commit_predates_label(self):
        # 16-ci.md 6.1 (commit-before-label, push-after-label):
        # 10:00 commit SHA authored locally; 10:05 reviewer labels older head; 10:10 SHA is pushed.
        # 1) Verify merge-on-green.yml has an unlabel-on-push job on pull_request: [synchronize]
        #    with ONLY pull-requests: write, same-repo filter, and NO checkout of PR code.
        #    Never pull_request_target: GitHub refuses it on public repositories, so neither job
        #    would ever run (startup_failure; KI-036, KI-118).
        repo_root = pathlib.Path(__file__).resolve().parents[2]
        wf = (repo_root / ".github" / "workflows" / "merge-on-green.yml").read_text(encoding="utf-8")
        on_block = wf.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
        self.assertNotIn("pull_request_target", on_block)
        self.assertNotIn("'pull_request_target'", wf)
        self.assertIn("  pull_request:\n    types: [labeled, synchronize]", on_block)
        self.assertIn("unlabel-on-push:", wf)
        unlabel_block = wf.split("unlabel-on-push:", 1)[1].split("\n  merge:", 1)[0]
        self.assertIn("github.event_name == 'pull_request'", unlabel_block)
        self.assertIn("github.event.action == 'synchronize'", unlabel_block)
        self.assertIn("github.event.pull_request.head.repo.full_name == github.repository", unlabel_block)
        self.assertIn("contains(github.event.pull_request.labels.*.name, 'merge-on-green')", unlabel_block)
        self.assertIn("pull-requests: write", unlabel_block)
        self.assertNotIn("contents: write", unlabel_block)
        self.assertNotIn("actions: write", unlabel_block)
        self.assertNotIn("actions/checkout", unlabel_block)
        self.assertIn("/labels/merge-on-green", unlabel_block)

        # 2) Simulate the exact 10:00 commit / 10:05 label / 10:10 push sequence:
        #    - Timeline places the 10:00 commit before the 10:05 label, so timeline alone passes;
        #    - `unlabel-on-push` removes `merge-on-green` on the 10:10 synchronize event (labels=[]
        #      and an unlabeled event at 10:10), which guarantees merge_on_green.py skips the PR.
        pre_unlabel_tl = [
            ev_commit(SHA, "2026-12-14T10:00:00Z"),
            ev_label(mog.LABEL, "2026-12-14T10:05:00Z"),
        ]
        self.assertIsNone(mog.label_freshness_error(pre_unlabel_tl, SHA))
        post_unlabel_tl = pre_unlabel_tl + [ev_unlabel(mog.LABEL, "2026-12-14T10:10:01Z")]
        self.assertIsNotNone(mog.label_freshness_error(post_unlabel_tl, SHA))
        fake = FakeGh([pr(labels=[])], GREEN_RUNS, GREEN_CHECKS, timeline=post_unlabel_tl)
        code, out = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 0, out)
        self.assertEqual(fake.merged(), [])
        self.assertIn("not labeled", out)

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

    def test_workflow_permission_error_deduplicates_across_paginated_comments(self):
        err = ("gh pr merge failed: refusing to allow a GitHub App to create or update workflow "
               ".github/workflows/ci.yml without workflows permission")
        # 104 unrelated comments on page 1 + matching marker on comment #105 (page 2).
        existing = [{"body": f"review comment #{i}"} for i in range(104)]
        existing.append({"body": f"{mog.WORKFLOW_PERM_MARKER}\nnoted for `{SHA[:12]}`"})
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, merge_error=err, comments=existing)
        code, _ = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 1)
        self.assertIn(("api", "--paginate", f"repos/{REPO}/issues/7/comments?per_page=100",
                       "--jq", ".[] | {body} | tojson"), fake.calls)
        self.assertEqual(fake.posted_comments(), [])

    def test_workflow_permission_error_posts_when_marker_only_for_older_sha(self):
        err = ("gh pr merge failed: refusing to allow a GitHub App to create or update workflow "
               ".github/workflows/ci.yml without workflows permission")
        existing = [{"body": f"comment #{i}"} for i in range(104)]
        existing.append({"body": f"{mog.WORKFLOW_PERM_MARKER}\nnoted for `bbbbbbbbbbbb`"})
        fake = FakeGh([pr()], GREEN_RUNS, GREEN_CHECKS, merge_error=err, comments=existing)
        code, _ = self.run_main(fake, "--sha", SHA)
        self.assertEqual(code, 1)
        self.assertEqual(len(fake.posted_comments()), 1)


if __name__ == "__main__":
    unittest.main(verbosity=1)
