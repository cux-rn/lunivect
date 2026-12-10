#!/usr/bin/env python3
"""Lunivect 30-Task AI Coding Evaluation Runner (T3-AI-02, docs/ai/01-ai-native.md §5).

Modes:
  1. Self-test (`--self-test`):
     - Verifies all 30 reference solutions pass 30/30 and all 6 deliberate negative solutions fail
       at the exact expected stage (layoutc_check, layout_lint_zero_size, layout_lint_overflow,
       state_assert, c_compile).
     - Enforces the SKILL.md overlap gate: no reference deliverable may have >= 0.80 normalized
       coverage from any single fenced code block in SKILL.md.
     Used as CI test `ai_eval.self_test`.
  2. Agent evaluation (`--solutions DIR --agent NAME --out BASE`):
     - Evaluates an AI agent's submitted solutions for T01..T30 (produced in an isolated workspace
       containing ONLY SKILL.md + llms.txt + task prompts).
     - Runs a contamination check comparing each candidate deliverable against the corresponding
       reference solution and flags normalized similarity >= 0.95.
     - Writes machine-generated JSON and Markdown reports (no manual aggregation).
SPDX-License-Identifier: MIT
"""
import argparse
import datetime
import difflib
import json
import pathlib
import platform
import re
import statistics
import subprocess
import sys
import tempfile

EVAL_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = EVAL_DIR.parent.parent

SKILL_MAX_OVERLAP = 0.80
CONTAMINATION_THRESHOLD = 0.95


def git_head_commit():
    try:
        out = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=str(REPO_ROOT), stderr=subprocess.DEVNULL, text=True
        ).strip()
        dirty = subprocess.call(
            ["git", "diff", "--quiet"], cwd=str(REPO_ROOT), stderr=subprocess.DEVNULL
        ) != 0
        staged = subprocess.call(
            ["git", "diff", "--cached", "--quiet"], cwd=str(REPO_ROOT), stderr=subprocess.DEVNULL
        ) != 0
        return out + ("-modified" if (dirty or staged) else "")
    except Exception:
        return "unknown"


def normalize_code(text, is_c=False):
    """Strip comments and collapse whitespace for normalized similarity / coverage checks."""
    if is_c:
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
    else:
        text = re.sub(r"--\[\[.*?\]\]", "", text, flags=re.S)
        text = re.sub(r"--[^\n]*", "", text)
    return re.sub(r"\s+", "", text)


def normalized_similarity(a, b, is_c=False):
    na = normalize_code(a, is_c=is_c)
    nb = normalize_code(b, is_c=is_c)
    if not na and not nb:
        return 1.0
    if not na or not nb:
        return 0.0
    return difflib.SequenceMatcher(None, na, nb, autojunk=False).ratio()


def single_block_coverage(ref_text, block_text, is_c=False):
    """Fraction of normalized reference text covered by one SKILL.md fenced code block."""
    nr = normalize_code(ref_text, is_c=is_c)
    nb = normalize_code(block_text, is_c=is_c)
    if not nr or not nb:
        return 0.0
    sm = difflib.SequenceMatcher(None, nr, nb, autojunk=False)
    matched = sum(m.size for m in sm.get_matching_blocks())
    return max(matched / len(nr), sm.ratio())


def extract_skill_blocks(skill_path):
    """Extract all ```c and ```lnvl fenced blocks from SKILL.md."""
    text = skill_path.read_text(encoding="utf-8")
    blocks = []
    pat = re.compile(r"```(c|lnvl)\s*\n(.*?)```", flags=re.S)
    for idx, m in enumerate(pat.finditer(text)):
        blocks.append((idx, m.group(1), m.group(2)))
    return blocks


def sanitize_detail(text, sol_dir, tid):
    """Replace local filesystem paths with clean relative `Txx/<file>` references."""
    if not text:
        return ""
    out = text
    candidates = [
        str(sol_dir.resolve()),
        str(sol_dir),
        str(sol_dir.resolve()).replace("\\", "/"),
        str(sol_dir).replace("\\", "/"),
    ]
    try:
        rel = str(sol_dir.resolve().relative_to(REPO_ROOT.resolve()))
        candidates.append(rel)
        candidates.append(rel.replace("\\", "/"))
    except Exception:
        pass
    # Longest prefixes first so absolute path is replaced cleanly before relative.
    for prefix in sorted(set(candidates), key=len, reverse=True):
        if prefix:
            out = out.replace(prefix + "\\", f"{tid}/").replace(prefix + "/", f"{tid}/")
            out = out.replace(prefix, tid)
    # Normalize MSVC `Txx/solution.c(12,3):` -> `Txx/solution.c:12:3:`
    out = re.sub(rf"({re.escape(tid)}/[A-Za-z0-9_.-]+)\((\d+),(\d+)\):", r"\1:\2:\3:", out)
    out = re.sub(rf"({re.escape(tid)}/[A-Za-z0-9_.-]+)\((\d+)\):", r"\1:\2:", out)
    return out.strip()[:600]


def compile_c_snippet(cc_path, include_dir, c_file, tmp_dir, sol_dir, tid):
    """Compile a C17 solution snippet against include/lunivect headers (syntax + API check)."""
    cc_name = pathlib.Path(cc_path).name.lower()
    obj_path = tmp_dir / (c_file.stem + (".obj" if "cl" in cc_name else ".o"))
    if cc_name in ("cl.exe", "cl", "clang-cl.exe", "clang-cl"):
        cmd = [
            str(cc_path), "/nologo", "/c", "/std:c17", "/W3",
            "/we4013", "/we4020", "/we4024", "/we4047", "/we4133",
            "/DLNV_HAS_AUDIO=1", "/DLNV_HAS_MEDIA=1",
            f"/I{include_dir}", f"/Fo{obj_path}", str(c_file),
        ]
    else:
        cmd = [
            str(cc_path), "-c", "-std=c17", "-Wall", "-Wextra",
            "-Werror=implicit-function-declaration", "-Werror=incompatible-pointer-types",
            "-DLNV_HAS_AUDIO=1", "-DLNV_HAS_MEDIA=1",
            f"-I{include_dir}", "-o", str(obj_path), str(c_file),
        ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        return False, sanitize_detail(proc.stdout + proc.stderr, sol_dir, tid)
    return True, ""


def compute_ref_similarity(task, sol_dir, ref_root):
    """Compute max normalized similarity across all deliverables against the reference solution."""
    tid = task["id"]
    ref_dir = ref_root / tid
    sims = []
    for fname in task.get("deliverables", ["solution.lnvl"]):
        cand_p = sol_dir / fname
        ref_p = ref_dir / fname
        if cand_p.is_file() and ref_p.is_file():
            is_c = fname.endswith(".c")
            sims.append(normalized_similarity(
                cand_p.read_text(encoding="utf-8", errors="replace"),
                ref_p.read_text(encoding="utf-8", errors="replace"),
                is_c=is_c,
            ))
    return round(max(sims), 4) if sims else 0.0


def evaluate_one(task, sol_dir, layoutc, harness, cc_path, include_dir):
    tid = task["id"]
    lnvl_file = sol_dir / "solution.lnvl"
    if not lnvl_file.is_file():
        return {"id": tid, "passed": False, "stage": "missing_file", "detail": f"missing {tid}/solution.lnvl"}

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)

        # Stage 1: layoutc check (syntax + schema + binding bytecode + lint)
        p_chk = subprocess.run([str(layoutc), "check", str(lnvl_file)], capture_output=True, text=True)
        if p_chk.returncode != 0:
            return {
                "id": tid, "passed": False, "stage": "layoutc_check",
                "detail": sanitize_detail(p_chk.stdout + p_chk.stderr, sol_dir, tid),
            }

        # Stage 2: layoutc build (.lnvl -> .lnvlb)
        lnvlb_file = tmp / f"{tid}.lnvlb"
        p_bld = subprocess.run(
            [str(layoutc), "build", str(lnvl_file), "-o", str(lnvlb_file)],
            capture_output=True, text=True,
        )
        if p_bld.returncode != 0 or not lnvlb_file.is_file():
            return {
                "id": tid, "passed": False, "stage": "layoutc_build",
                "detail": sanitize_detail(p_bld.stdout + p_bld.stderr, sol_dir, tid),
            }

        # Stage 3: optional C17 companion compile check
        if task.get("requires_c"):
            c_file = sol_dir / "solution.c"
            if not c_file.is_file():
                return {"id": tid, "passed": False, "stage": "missing_file", "detail": f"missing {tid}/solution.c"}
            ok_c, err_c = compile_c_snippet(cc_path, include_dir, c_file, tmp, sol_dir, tid)
            if not ok_c:
                return {"id": tid, "passed": False, "stage": "c_compile", "detail": err_c}

        # Stage 4: headless runtime instantiate + layout lint + state & audio assertions
        hcmd = [str(harness), "--lnvl", str(lnvl_file), "--lnvlb", str(lnvlb_file)]
        if task.get("doc_kind"):
            hcmd += ["--doc-kind", task["doc_kind"]]
        if task.get("allow_popup_zero"):
            hcmd += ["--allow-popup-zero"]
        for kv in task.get("model_set", []):
            hcmd += ["--set", kv]
        for hn in task.get("handlers", []):
            hcmd += ["--handler", hn]
        if task.get("mutate_text"):
            hcmd += ["--mutate-text", task["mutate_text"]]
        if task.get("patch_file"):
            pfile = sol_dir / task["patch_file"]
            if not pfile.is_file():
                return {"id": tid, "passed": False, "stage": "missing_file", "detail": f"missing {tid}/{task['patch_file']}"}
            hcmd += ["--patch", str(pfile)]
        for x in task.get("expect_ids", []):
            hcmd += ["--expect-id", x]
        for x in task.get("expect_widgets", []):
            hcmd += ["--expect-widget", x]
        for x in task.get("expect_texts", []):
            hcmd += ["--expect-text", x]
        for x in task.get("expect_substrs", []):
            hcmd += ["--expect-substr", x]
        for x in task.get("expect_bools", []):
            hcmd += ["--expect-bool", x]
        for x in task.get("expect_floats", []):
            hcmd += ["--expect-float", x]
        for x in task.get("expect_min_children", []):
            hcmd += ["--expect-min-children", x]
        if task.get("audio_check"):
            hcmd += ["--audio-check", task["audio_check"]]

        p_h = subprocess.run(hcmd, capture_output=True, text=True)
        if p_h.returncode != 0:
            err = sanitize_detail(p_h.stdout + p_h.stderr, sol_dir, tid)
            if "LINT_ZERO_SIZE" in err:
                stage = "layout_lint_zero_size"
            elif "LINT_OVERFLOW" in err:
                stage = "layout_lint_overflow"
            elif "AUDIO_CHECK_FAIL" in err:
                stage = "audio_check"
            elif "LEAK_FAIL" in err:
                stage = "memory_leak"
            else:
                stage = "state_assert"
            return {"id": tid, "passed": False, "stage": stage, "detail": err}

    return {"id": tid, "passed": True, "stage": "pass", "detail": ""}


def check_skill_overlap(tasks, ref_root, skill_path):
    """Ensure no reference deliverable has >= SKILL_MAX_OVERLAP coverage from a single SKILL.md block."""
    blocks = extract_skill_blocks(skill_path)
    violations = []
    max_seen = 0.0
    max_info = ""
    for t in tasks:
        tid = t["id"]
        rdir = ref_root / tid
        for fname in t.get("deliverables", ["solution.lnvl"]):
            fpath = rdir / fname
            if not fpath.is_file():
                continue
            is_c = fname.endswith(".c")
            lang = "c" if is_c else "lnvl"
            rtext = fpath.read_text(encoding="utf-8")
            for bidx, blang, btext in blocks:
                if blang != lang:
                    continue
                cov = single_block_coverage(rtext, btext, is_c=is_c)
                if cov > max_seen:
                    max_seen = cov
                    max_info = f"{tid}/{fname} vs SKILL block #{bidx} ({blang})"
                if cov >= SKILL_MAX_OVERLAP:
                    violations.append((tid, fname, bidx, blang, cov))
    return violations, max_seen, max_info


def render_markdown(report):
    s = report["summary"]
    flagged = s["contamination_flagged_ids"]
    flagged_str = ", ".join(flagged) if flagged else "none"
    lines = [
        f"# AI Evaluation Report — {report['agent']} ({report['created_utc']})",
        "",
        "Generated by `tools/ai-eval/run_eval.py`; do not edit by hand.",
        "",
        "## Metadata",
        "",
        "| Field | Value |",
        "|---|---|",
        f"| agent | `{report['agent']}` |",
        f"| context_provided | {report['context_provided']} |",
        f"| solutions_dir | `{report['solutions_dir']}` |",
        f"| commit | `{report['commit']}` |",
        f"| platform | `{report['platform']}` |",
        f"| total_tasks | {s['total']} |",
        f"| passed | **{s['passed']} / {s['total']}** ({s['pass_rate_pct']:.1f}%) |",
        f"| failed | {s['failed']} |",
        f"| median_ref_similarity | {s['median_ref_similarity']:.4f} |",
        f"| max_ref_similarity | {s['max_ref_similarity']:.4f} |",
        f"| contamination_flagged (>= {CONTAMINATION_THRESHOLD:.2f}) | {s['contamination_flagged_count']} ({flagged_str}) |",
        "",
        "## Results by Category",
        "",
        "| Category | Passed | Total | Pass Rate |",
        "|---|---|---|---|",
    ]
    for cat, cs in report["by_category"].items():
        pct = 100.0 * cs["passed"] / cs["total"] if cs["total"] else 0.0
        lines.append(f"| {cat} | {cs['passed']} | {cs['total']} | {pct:.1f}% |")

    if report["failure_stages"]:
        lines += ["", "## Failure Stage Breakdown", "", "| Stage | Count |", "|---|---|"]
        for st, cnt in sorted(report["failure_stages"].items()):
            lines.append(f"| `{st}` | {cnt} |")

    lines += [
        "",
        "## Per-Task Results",
        "",
        "| ID | Category | Title | Difficulty | Result | Stage | Ref Sim | Detail |",
        "|---|---|---|---|---|---|---|---|",
    ]
    for r in report["results"]:
        mark = "PASS" if r["passed"] else "FAIL"
        sim_str = f"{r['ref_similarity']:.2f}" + (" [SUSPECT]" if r["contamination_suspect"] else "")
        det = r["detail"].replace("\n", " ").replace("|", "\\|")[:120]
        lines.append(
            f"| {r['id']} | {r['category']} | {r['title']} | {r['difficulty']} | {mark} | `{r['stage']}` | {sim_str} | {det} |"
        )
    lines.append("")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--tasks", type=pathlib.Path, default=EVAL_DIR / "tasks.json")
    ap.add_argument("--skill", type=pathlib.Path, default=REPO_ROOT / "SKILL.md")
    ap.add_argument("--layoutc", type=pathlib.Path, required=True)
    ap.add_argument("--harness", type=pathlib.Path, required=True)
    ap.add_argument("--cc", type=str, required=True)
    ap.add_argument("--include", type=pathlib.Path, default=REPO_ROOT / "include")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--solutions", type=pathlib.Path, help="Directory containing T01..T30 candidate subdirectories")
    ap.add_argument("--agent", type=str, default="reference")
    ap.add_argument("--context-note", type=str, default="SKILL.md v1 + llms.txt only (isolated external workspace)")
    ap.add_argument("--out", type=pathlib.Path, help="Output base path (writes .json and .md)")
    a = ap.parse_args(argv)

    spec = json.loads(a.tasks.read_text(encoding="utf-8"))
    tasks = spec["tasks"]
    tasks_by_id = {t["id"]: t for t in tasks}
    ref_root = EVAL_DIR / "reference"

    if a.self_test:
        if len(tasks) != 30:
            print(f"FAIL: expected exactly 30 tasks in tasks.json, got {len(tasks)}", file=sys.stderr)
            return 1
        ref_fails = []
        for t in tasks:
            r = evaluate_one(t, ref_root / t["id"], a.layoutc, a.harness, a.cc, a.include)
            if not r["passed"]:
                ref_fails.append(r)
        if ref_fails:
            for f in ref_fails:
                print(f"FAIL reference {f['id']} [{f['stage']}]: {f['detail']}", file=sys.stderr)
            print(f"ai-eval self-test FAILED: {len(tasks) - len(ref_fails)}/{len(tasks)} reference solutions passed", file=sys.stderr)
            return 1

        neg_root = EVAL_DIR / "negatives"
        neg_specs = spec["negatives"]
        neg_fails = []
        for ns in neg_specs:
            base_task = tasks_by_id[ns["base_task"]]
            r = evaluate_one(base_task, neg_root / ns["id"], a.layoutc, a.harness, a.cc, a.include)
            if r["passed"] or r["stage"] != ns["expected_stage"]:
                neg_fails.append((ns["id"], ns["expected_stage"], r))
        if neg_fails:
            for nid, exp, got in neg_fails:
                print(f"FAIL negative {nid}: expected fail stage '{exp}', got passed={got['passed']} stage='{got['stage']}' ({got['detail']})", file=sys.stderr)
            return 1

        if not a.skill.is_file():
            print(f"FAIL: SKILL.md not found at {a.skill}", file=sys.stderr)
            return 1
        violations, max_cov, max_info = check_skill_overlap(tasks, ref_root, a.skill)
        if violations:
            for tid, fname, bidx, blang, cov in violations:
                print(
                    f"FAIL skill-overlap: {tid}/{fname} has {cov:.3f} >= {SKILL_MAX_OVERLAP:.2f} coverage from SKILL.md block #{bidx} ({blang})",
                    file=sys.stderr,
                )
            return 1

        print(
            f"PASS: ai-eval self-test ({len(tasks)}/{len(tasks)} reference PASS, "
            f"{len(neg_specs)}/{len(neg_specs)} deliberate negatives intercepted, "
            f"max SKILL.md single-block coverage {max_cov:.3f} < {SKILL_MAX_OVERLAP:.2f} [{max_info}])"
        )
        return 0

    if a.solutions is None:
        print("run_eval: specify either --self-test or --solutions DIR", file=sys.stderr)
        return 2

    results = []
    by_cat = {}
    fail_stages = {}
    passed = 0
    sims = []
    flagged_ids = []
    for t in tasks:
        sol_sub = a.solutions / t["id"]
        r = evaluate_one(t, sol_sub, a.layoutc, a.harness, a.cc, a.include)
        sim = compute_ref_similarity(t, sol_sub, ref_root)
        suspect = sim >= CONTAMINATION_THRESHOLD
        r["category"] = t["category"]
        r["title"] = t["title"]
        r["difficulty"] = t["difficulty"]
        r["ref_similarity"] = sim
        r["contamination_suspect"] = suspect
        sims.append(sim)
        if suspect:
            flagged_ids.append(t["id"])
        results.append(r)
        cs = by_cat.setdefault(t["category"], {"passed": 0, "total": 0})
        cs["total"] += 1
        if r["passed"]:
            passed += 1
            cs["passed"] += 1
        else:
            fail_stages[r["stage"]] = fail_stages.get(r["stage"], 0) + 1

    try:
        sol_rel = str(a.solutions.resolve().relative_to(REPO_ROOT.resolve())).replace("\\", "/")
    except Exception:
        sol_rel = str(a.solutions).replace("\\", "/")

    now = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    report = {
        "schema_version": 1,
        "kind": "ai_eval_report",
        "agent": a.agent,
        "context_provided": a.context_note,
        "solutions_dir": sol_rel,
        "created_utc": now,
        "commit": git_head_commit(),
        "platform": f"{platform.system()} {platform.release()} ({platform.machine()})",
        "summary": {
            "total": len(tasks),
            "passed": passed,
            "failed": len(tasks) - passed,
            "pass_rate_pct": round(100.0 * passed / len(tasks), 2) if tasks else 0.0,
            "median_ref_similarity": round(statistics.median(sims), 4) if sims else 0.0,
            "max_ref_similarity": round(max(sims), 4) if sims else 0.0,
            "contamination_threshold": CONTAMINATION_THRESHOLD,
            "contamination_flagged_count": len(flagged_ids),
            "contamination_flagged_ids": flagged_ids,
        },
        "by_category": by_cat,
        "failure_stages": fail_stages,
        "results": results,
    }

    if a.out is not None:
        json_p = a.out.with_suffix(".json")
        md_p = a.out.with_suffix(".md")
        json_p.parent.mkdir(parents=True, exist_ok=True)
        json_p.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
        md_p.write_text(render_markdown(report), encoding="utf-8", newline="\n")
        print(
            f"ai-eval: wrote {json_p} and {md_p} ({passed}/{len(tasks)} passed, "
            f"median_ref_sim={report['summary']['median_ref_similarity']:.3f}, "
            f"flagged={len(flagged_ids)})"
        )
    else:
        print(json.dumps(report["summary"], indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
