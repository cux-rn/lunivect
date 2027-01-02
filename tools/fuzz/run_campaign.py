#!/usr/bin/env python3
"""Run an extended multi-target libFuzzer campaign and emit machine-generated JSON + Markdown reports.

Implements the G-07 completion criteria (`docs/tasks/phase4s-taskbook.md` §2 & §5.3):
  1. Streams libFuzzer output with wall-clock timestamps to record a real coverage timeline.
  2. Supports adaptive extension (`--min-seconds` .. `--max-seconds` in `--chunk-seconds` steps)
     until coverage saturates: new edges in the final 25% of elapsed time <= 1.0% of total edges.
  3. Supports `-merge=1` corpus minimization (`--minimize-out`) capped per target
     (`--max-corpus-bytes`, default 2 MiB) while always preserving checked-in regression seeds.
  4. Emits machine-generated JSON + Markdown reports with explicit G-07 gate verdict (zero
     hand-written metrics) and supports merging per-target matrix runs (`--merge-json`).

SPDX-License-Identifier: MIT
"""
import argparse
import concurrent.futures
import datetime
import json
import os
import pathlib
import platform
import re
import shutil
import subprocess
import sys
import time

TARGETS = [
    "utf8",
    "parse_f64",
    "path",
    "path_ops",
    "file_path",
    "url",
    "mime",
    "date_text",
    "lnvpak",
    "drop_uri_list",
    "image_png",
    "image_jpeg",
    "image_gif",
    "image_webp",
    "image_apng",
    "image_color",
    "icc",
    "clipboard_bmp",
    "clip_html",
    "drop_hdrop",
    "xdnd_messages",
    "locale_tag",
    "date_style",
    "dbus_reply",
    "single_instance_ipc",
    "fs_watch_queue",
    "user_dirs",
    "collate",
    "pipeline_cache",
    "r2d_path",
    "cube_lut",
    "particle_homes",
    "drawing",
    "svg",
    "font",
    "text_layout",
    "android_fonts_xml",
    "text_field",
    "text_area",
    "dock_layout",
    "keymap_json",
    "machine",
    "drop_types",
    "ui_drop_input",
    "layout_syntax",
    "layout_bind",
    "layout_sema_inc",
    "layout_binary",
    "widgets_json",
    "lnvl_lsp",
    "settings_json",
    "json_read",
    "json_write",
    "media_wav",
    "media_flac",
    "media_mp3",
    "media_ogg_opus",
    "media_ogg_vorbis",
    "media_meta_id3",
    "media_meta_flac",
    "media_meta_ogg",
    "media_meta_mp4",
    "media_video_container",
    "media_subtitle",
    "rhythm_chart",
    "osu_parser",
    "gltf",
    "obj",
]

RE_INITED = re.compile(r"INITED\s+cov:\s*(\d+)\s+ft:\s*(\d+)")
RE_COV_FT = re.compile(r"\bcov:\s*(\d+)\s+ft:\s*(\d+)")
RE_EXECS = re.compile(r"stat::number_of_executed_units:\s*(\d+)")
RE_EXEC_S = re.compile(r"stat::average_exec_per_sec:\s*(\d+)")
RE_RSS = re.compile(r"stat::peak_rss_mb:\s*(\d+)")
RE_STATUS_RSS = re.compile(r"\brss:\s*(\d+)\s*Mb\b")
RE_DONE = re.compile(r"Done\s+(\d+)\s+runs\s+in\s+(\d+)\s+second")
RE_SANITIZER_START = re.compile(
    r"(?:==\d+==(?:ERROR|WARNING|ABORTING|HINT):|"
    r"AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|"
    r"runtime error:|ALARM:\s+working on the last Unit|"
    r"ERROR:\s+libFuzzer:|SUMMARY:|Assertion\s+.*failed|"
    r"Input validation check\s+.*failed|Segmentation fault)"
)

DEFAULT_MIN_SECONDS = 3600
DEFAULT_SATURATION_TAIL_FRAC = 0.25
DEFAULT_SATURATION_MAX_PCT = 1.0
DEFAULT_MAX_CORPUS_BYTES = 256 * 1024
DEFAULT_LOG_TAIL_LINES = 300
DEFAULT_MAX_RSS_TIMELINE_POINTS = 240
RE_SHA1_NAME = re.compile(r"^[0-9a-f]{40}$")


def parse_fuzz_log(text):
    """Extract coverage, feature, execution, throughput, and peak RSS metrics from a libFuzzer log."""
    init_cov = None
    init_ft = None
    final_cov = None
    final_ft = None
    execs = None
    exec_per_sec = None
    peak_rss_mb = None

    m = RE_INITED.search(text)
    if m:
        init_cov = int(m.group(1))
        init_ft = int(m.group(2))

    for m in RE_COV_FT.finditer(text):
        final_cov = int(m.group(1))
        final_ft = int(m.group(2))
        if init_cov is None:
            init_cov = final_cov
            init_ft = final_ft

    m = RE_EXECS.search(text)
    if m:
        execs = int(m.group(1))
    else:
        m2 = RE_DONE.search(text)
        if m2:
            execs = int(m2.group(1))

    m = RE_EXEC_S.search(text)
    if m:
        exec_per_sec = int(m.group(1))

    m = RE_RSS.search(text)
    if m:
        peak_rss_mb = int(m.group(1))

    rss_start_mb = None
    rss_end_mb = None
    status_peak_rss = 0
    for m in RE_STATUS_RSS.finditer(text):
        v = int(m.group(1))
        if rss_start_mb is None:
            rss_start_mb = v
        rss_end_mb = v
        if v > status_peak_rss:
            status_peak_rss = v
    if peak_rss_mb is None or status_peak_rss > peak_rss_mb:
        peak_rss_mb = status_peak_rss

    parsed_stats = (execs is not None) or (final_cov is not None)
    return {
        "init_cov": init_cov if init_cov is not None else 0,
        "init_ft": init_ft if init_ft is not None else 0,
        "final_cov": final_cov if final_cov is not None else 0,
        "final_ft": final_ft if final_ft is not None else 0,
        "execs": execs if execs is not None else 0,
        "exec_per_sec": exec_per_sec if exec_per_sec is not None else 0,
        "peak_rss_mb": peak_rss_mb if peak_rss_mb is not None else 0,
        "rss_start_mb": rss_start_mb if rss_start_mb is not None else 0,
        "rss_end_mb": rss_end_mb if rss_end_mb is not None else 0,
        "parsed_stats": parsed_stats,
    }


def extract_chunk_log_excerpt(text, tail_lines=DEFAULT_LOG_TAIL_LINES, head_lines=10, err_context=20):
    """Preserve startup header, any full sanitizer/crash report, and at least the last `tail_lines` lines."""
    lines = text.splitlines()
    n = len(lines)
    if n <= head_lines + tail_lines:
        return text if text.endswith("\n") or not text else text + "\n"

    first_err = None
    for idx, line in enumerate(lines):
        if RE_SANITIZER_START.search(line):
            first_err = idx
            break

    tail_start = max(0, n - tail_lines)
    if first_err is not None:
        keep_from = min(max(0, first_err - err_context), tail_start)
    else:
        keep_from = tail_start

    if keep_from <= head_lines:
        return "\n".join(lines) + "\n"

    omitted = keep_from - head_lines
    out = lines[:head_lines]
    out.append(f"# [run_campaign: omitted {omitted} middle lines; kept full sanitizer report + last {tail_lines} lines]")
    out.extend(lines[keep_from:])
    return "\n".join(out) + "\n"


def downsample_rss_timeline(points, max_points=DEFAULT_MAX_RSS_TIMELINE_POINTS):
    """Compact an RSS timeline [(t_sec, rss_mb), ...] while keeping start, end, global peak, and stride points."""
    if len(points) <= max_points:
        return [[round(float(t), 2), int(mb)] for t, mb in points]
    must_keep = {0, len(points) - 1}
    peak_idx = max(range(len(points)), key=lambda i: points[i][1])
    must_keep.add(peak_idx)
    budget = max(2, max_points - len(must_keep))
    step = (len(points) - 1) / float(budget)
    for k in range(budget):
        must_keep.add(int(round(k * step)))
    return [[round(float(points[i][0]), 2), int(points[i][1])] for i in sorted(must_keep)]


def evaluate_saturation(
    timeline,
    elapsed_sec,
    init_cov,
    final_cov,
    min_seconds=DEFAULT_MIN_SECONDS,
    tail_frac=DEFAULT_SATURATION_TAIL_FRAC,
    max_tail_pct=DEFAULT_SATURATION_MAX_PCT,
):
    """Evaluate G-07 coverage saturation from a timestamped [(t_sec, cov), ...] curve.

    A target is saturated iff elapsed_sec >= min_seconds and new edges discovered in the final
    `tail_frac` (default 25%) of elapsed time are <= `max_tail_pct` (default 1.0%) of `final_cov`.
    """
    cutoff = float(elapsed_sec) * (1.0 - float(tail_frac))
    cov_at_cutoff = int(init_cov)
    for t_sec, cov in timeline:
        if float(t_sec) <= cutoff:
            cov_at_cutoff = int(cov)
        else:
            break
    tail_gain = max(0, int(final_cov) - cov_at_cutoff)
    tail_pct = (100.0 * tail_gain / float(final_cov)) if final_cov > 0 else 0.0
    saturated = (
        float(elapsed_sec) >= float(min_seconds)
        and final_cov > 0
        and tail_pct <= float(max_tail_pct)
    )
    return {
        "cov_at_75pct": cov_at_cutoff,
        "tail_cov_gain": tail_gain,
        "tail_cov_gain_pct": round(tail_pct, 3),
        "saturated": saturated,
    }


def cap_corpus_dir(merged_dir, preserve_names, max_bytes):
    """Enforce a per-target byte budget on `merged_dir` while preserving all existing seed files.

    Newly added minimized files are retained in smallest-first order (libFuzzer `-merge=1` prefers
    compact inputs for equivalent coverage) until `max_bytes` is reached; excess files are removed.
    """
    merged_dir = pathlib.Path(merged_dir)
    preserve = set(preserve_names)
    kept = []
    candidates = []
    for p in sorted(merged_dir.iterdir()):
        if not p.is_file():
            continue
        sz = p.stat().st_size
        if p.name in preserve:
            kept.append((p, sz))
        else:
            candidates.append((p, sz))

    total_bytes = sum(sz for _, sz in kept)
    candidates.sort(key=lambda item: (item[1], item[0].name))
    dropped = 0
    for p, sz in candidates:
        if max_bytes <= 0 or total_bytes + sz <= max_bytes:
            kept.append((p, sz))
            total_bytes += sz
        else:
            p.unlink()
            dropped += 1

    return {
        "minimized_files": len(kept),
        "minimized_bytes": total_bytes,
        "minimized_dropped_over_cap": dropped,
    }


def minimize_corpus(exe, seed_src, work_corpus, out_dir, env, max_bytes,
                    timeout_s=10, rss_mb=2048, log_path=None):
    """Run libFuzzer `-merge=1` to minimize `work_corpus` onto named regression seeds and cap total size.

    Human-named seed/regression files (names not matching a 40-hex SHA-1 libFuzzer output) are
    always preserved; previously merged SHA-1 corpus files participate in `-merge=1` via
    `work_corpus` so bloated targets can be re-minimized cleanly down to `max_bytes`.
    """
    out_dir = pathlib.Path(out_dir)
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    preserve = []
    if seed_src.is_dir():
        for p in sorted(seed_src.iterdir()):
            if p.is_file() and not RE_SHA1_NAME.match(p.name):
                shutil.copy2(p, out_dir / p.name)
                preserve.append(p.name)

    cmd = [
        str(exe),
        "-merge=1",
        f"-timeout={timeout_s}",
        f"-rss_limit_mb={rss_mb}",
        str(out_dir),
        str(work_corpus),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", env=env)
    combined = (proc.stdout or "") + (proc.stderr or "")
    if log_path is not None and (proc.returncode != 0 or combined):
        lp = pathlib.Path(log_path)
        lp.parent.mkdir(parents=True, exist_ok=True)
        excerpt = extract_chunk_log_excerpt(combined, tail_lines=DEFAULT_LOG_TAIL_LINES)
        lp.write_bytes(excerpt.encode("utf-8", errors="replace"))
    if proc.returncode != 0:
        tail = "\n".join(combined.splitlines()[-30:])
        print(f"minimize_corpus failed (rc={proc.returncode}) for {exe}:\n{tail}", file=sys.stderr, flush=True)
    info = cap_corpus_dir(out_dir, preserve, max_bytes)
    info["merge_exit_code"] = proc.returncode
    return info


def run_chunk_streaming(cmd, env, t_offset, timeline, rss_timeline, log_fh):
    """Run one libFuzzer chunk, streaming stderr+stdout to record `(t_sec, cov)` and `(t_sec, rss_mb)` timelines."""
    t0 = time.monotonic()
    chunks = []
    max_rss_seen = max((mb for _, mb in rss_timeline), default=0)
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        bufsize=1,
    )
    assert proc.stdout is not None
    for line in proc.stdout:
        chunks.append(line)
        log_fh.write(line)
        m = RE_COV_FT.search(line)
        m_rss = RE_STATUS_RSS.search(line)
        t_now = None
        if m:
            t_now = round(t_offset + (time.monotonic() - t0), 2)
            cov = int(m.group(1))
            if not timeline or timeline[-1][1] != cov or (t_now - timeline[-1][0]) >= 15.0:
                timeline.append((t_now, cov))
        if m_rss:
            if t_now is None:
                t_now = round(t_offset + (time.monotonic() - t0), 2)
            rss_val = int(m_rss.group(1))
            if (
                not rss_timeline
                or rss_val > max_rss_seen
                or abs(rss_val - rss_timeline[-1][1]) >= 8
                or (t_now - rss_timeline[-1][0]) >= 30.0
            ):
                rss_timeline.append((t_now, rss_val))
            if rss_val > max_rss_seen:
                max_rss_seen = rss_val
    rc = proc.wait()
    elapsed = time.monotonic() - t0
    return rc, elapsed, "".join(chunks)


def run_one(
    target,
    bin_dir,
    repo_root,
    work_root,
    min_seconds,
    max_seconds,
    chunk_seconds,
    timeout_s,
    rss_mb,
    extra_path,
    minimize_root=None,
    max_corpus_bytes=DEFAULT_MAX_CORPUS_BYTES,
    tail_frac=DEFAULT_SATURATION_TAIL_FRAC,
    max_tail_pct=DEFAULT_SATURATION_MAX_PCT,
    logs_root=None,
    log_tail_lines=DEFAULT_LOG_TAIL_LINES,
):
    exe_name = f"lnv_fuzz_{target}.exe" if os.name == "nt" else f"lnv_fuzz_{target}"
    exe = bin_dir / exe_name
    if not exe.is_file():
        return {"target": target, "error": f"missing binary: {exe_name}", "exit_code": -1}

    seed_src = repo_root / "tests" / "fuzz" / "corpus" / target
    tdir = work_root / target
    corpus_dir = tdir / "corpus"
    art_dir = tdir / "artifacts"
    if tdir.exists():
        shutil.rmtree(tdir)
    corpus_dir.mkdir(parents=True, exist_ok=True)
    art_dir.mkdir(parents=True, exist_ok=True)

    seed_files = []
    if seed_src.is_dir():
        for p in sorted(seed_src.iterdir()):
            if p.is_file():
                shutil.copy2(p, corpus_dir / p.name)
                seed_files.append(p.name)

    env = os.environ.copy()
    if extra_path:
        env["PATH"] = extra_path + os.pathsep + env.get("PATH", "")
    if os.name == "nt":
        env.setdefault("ASAN_OPTIONS", "detect_leaks=0:abort_on_error=1:symbolize=1")
    else:
        env.setdefault("ASAN_OPTIONS", "detect_leaks=1:abort_on_error=1:symbolize=1")
        env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1")
        supp = (repo_root / "tests" / "fuzz" / "lsan.supp").resolve()
        if supp.is_file():
            cur_lsan = env.get("LSAN_OPTIONS", "").strip()
            if "suppressions=" not in cur_lsan:
                supp_opt = f"suppressions={supp}"
                env["LSAN_OPTIONS"] = f"{cur_lsan}:{supp_opt}" if cur_lsan else supp_opt

    art_prefix = str(art_dir) + os.sep
    timeline = []
    rss_timeline = []
    saved_logs = []
    log_export_dir = (pathlib.Path(logs_root) / target) if logs_root is not None else (tdir / "logs")
    log_export_dir.mkdir(parents=True, exist_ok=True)
    total_elapsed = 0.0
    total_execs = 0
    init_cov = None
    init_ft = None
    final_cov = 0
    final_ft = 0
    peak_rss_mb = 0
    rss_start_mb = None
    rss_end_mb = 0
    last_rc = 0
    chunks_run = 0
    any_stats_parsed = False

    with (tdir / "fuzz.log").open("w", encoding="utf-8", errors="replace") as log_fh:
        while True:
            remaining = max(0.0, float(max_seconds) - total_elapsed)
            if chunks_run == 0:
                budget = int(max(1, min(min_seconds, max_seconds)))
            else:
                budget = int(min(chunk_seconds, remaining))
                if budget < 1:
                    break

            cmd = [
                str(exe),
                f"-max_total_time={budget}",
                f"-timeout={timeout_s}",
                f"-rss_limit_mb={rss_mb}",
                "-print_final_stats=1",
                f"-artifact_prefix={art_prefix}",
                str(corpus_dir),
            ]
            rc, dt, chunk_log = run_chunk_streaming(cmd, env, total_elapsed, timeline, rss_timeline, log_fh)
            chunks_run += 1
            total_elapsed += dt
            last_rc = rc

            chunk_log_name = f"{target}-chunk-{chunks_run:02d}.log"
            excerpt = extract_chunk_log_excerpt(chunk_log, tail_lines=log_tail_lines)
            (log_export_dir / chunk_log_name).write_bytes(excerpt.encode("utf-8", errors="replace"))
            saved_logs.append(chunk_log_name)

            stats = parse_fuzz_log(chunk_log)
            chunk_log = ""
            if stats.get("parsed_stats"):
                any_stats_parsed = True
            if init_cov is None:
                init_cov = stats["init_cov"]
                init_ft = stats["init_ft"]
            if rss_start_mb is None and stats["rss_start_mb"] > 0:
                rss_start_mb = stats["rss_start_mb"]
            if stats["rss_end_mb"] > 0:
                rss_end_mb = stats["rss_end_mb"]
            final_cov = max(final_cov, stats["final_cov"])
            final_ft = max(final_ft, stats["final_ft"])
            total_execs += stats["execs"]
            peak_rss_mb = max(peak_rss_mb, stats["peak_rss_mb"])

            artifacts = sorted(p.name for p in art_dir.iterdir() if p.is_file())
            if rc != 0 or artifacts:
                break

            sat = evaluate_saturation(
                timeline, total_elapsed, init_cov, final_cov,
                min_seconds=min_seconds, tail_frac=tail_frac, max_tail_pct=max_tail_pct,
            )
            if sat["saturated"] or total_elapsed >= float(max_seconds):
                break

    if init_cov is None:
        init_cov = 0
        init_ft = 0

    sat = evaluate_saturation(
        timeline, total_elapsed, init_cov, final_cov,
        min_seconds=min_seconds, tail_frac=tail_frac, max_tail_pct=max_tail_pct,
    )
    final_files = sorted(p.name for p in corpus_dir.iterdir() if p.is_file())
    artifacts = sorted(p.name for p in art_dir.iterdir() if p.is_file())
    exec_per_sec = int(round(total_execs / total_elapsed)) if total_elapsed > 0 else 0

    min_info = {}
    if minimize_root is not None and last_rc == 0 and not artifacts:
        merge_log = log_export_dir / f"{target}-merge.log"
        min_info = minimize_corpus(
            exe, seed_src, corpus_dir, pathlib.Path(minimize_root) / target,
            env, max_corpus_bytes, timeout_s=timeout_s, rss_mb=rss_mb, log_path=merge_log,
        )
        if merge_log.is_file():
            saved_logs.append(merge_log.name)

    if rss_timeline and rss_timeline[-1][1] != rss_end_mb and rss_end_mb > 0:
        rss_timeline.append((round(total_elapsed, 2), rss_end_mb))
    rss_compact = downsample_rss_timeline(rss_timeline)

    res = {
        "target": target,
        "exit_code": last_rc,
        "elapsed_sec": round(total_elapsed, 2),
        "chunks": chunks_run,
        "seed_initial": len(seed_files),
        "corpus_final": len(final_files),
        "corpus_added": max(0, len(final_files) - len(seed_files)),
        "init_cov": init_cov,
        "final_cov": final_cov,
        "cov_delta": final_cov - init_cov,
        "init_ft": init_ft,
        "final_ft": final_ft,
        "ft_delta": final_ft - init_ft,
        "cov_at_75pct": sat["cov_at_75pct"],
        "tail_cov_gain": sat["tail_cov_gain"],
        "tail_cov_gain_pct": sat["tail_cov_gain_pct"],
        "saturated": sat["saturated"],
        "execs": total_execs,
        "exec_per_sec": exec_per_sec,
        "peak_rss_mb": peak_rss_mb,
        "rss_start_mb": rss_start_mb if rss_start_mb is not None else 0,
        "rss_end_mb": rss_end_mb,
        "rss_timeline": rss_compact,
        "log_files": saved_logs,
        "artifacts": artifacts,
    }
    if last_rc == 0 and not any_stats_parsed:
        res["log_parse_error"] = "no libFuzzer execution or coverage stats parsed from log"
    res.update(min_info)
    return res


def verify_binary_sanitizers(exe: pathlib.Path, sanitizers_spec: str) -> list:
    """Verify a built fuzzer binary actually contains requested ASan/UBSan runtime symbols."""
    spec = sanitizers_spec.lower()
    need_asan = "address" in spec
    need_ubsan = "undefined" in spec
    if not (need_asan or need_ubsan) or not exe.is_file():
        return []
    errors = []
    # Prefer nm/readelf on ELF; fall back to scanning binary bytes for runtime markers.
    text = ""
    for tool_cmd in (["nm", "-C", str(exe)], ["readelf", "-sW", str(exe)]):
        try:
            proc = subprocess.run(tool_cmd, capture_output=True, text=True, errors="replace", timeout=15)
            if proc.returncode == 0 and proc.stdout:
                text = proc.stdout
                break
        except (OSError, subprocess.TimeoutExpired):
            continue
    if not text:
        try:
            raw = exe.read_bytes()
            if need_asan and b"__asan_init" not in raw and b"asan_init" not in raw:
                errors.append(f"{exe.name}: missing ASan runtime symbol (__asan_init)")
            if need_ubsan and b"__ubsan_handle_" not in raw:
                errors.append(f"{exe.name}: missing UBSan runtime symbol (__ubsan_handle_)")
            return errors
        except OSError as exc:
            return [f"{exe.name}: could not inspect sanitizer instrumentation: {exc}"]
    if need_asan and "__asan_init" not in text:
        errors.append(f"{exe.name}: missing ASan runtime symbol (__asan_init)")
    if need_ubsan and "__ubsan_handle_" not in text:
        errors.append(f"{exe.name}: missing UBSan runtime symbol (__ubsan_handle_)")
    return errors


def merge_reports(reports):
    """Overlay later campaign JSON reports onto earlier ones by target name (preserving TARGETS order).
    Refuses to merge reports from mismatched OS or sanitizer configurations."""
    if not reports:
        raise ValueError("merge_reports requires at least one report")
    by_target = {}
    base_meta = dict(reports[0]["meta"])
    base_os = str(base_meta.get("os", "")).strip().lower()
    base_san = str(base_meta.get("sanitizers", "")).strip().lower()
    commits = []
    wall_total = 0.0
    for idx, rep in enumerate(reports):
        m = rep.get("meta")
        if not isinstance(m, dict):
            raise ValueError(f"report #{idx} missing 'meta' dict")
        rep_os = str(m.get("os", "")).strip().lower()
        rep_san = str(m.get("sanitizers", "")).strip().lower()
        if rep_os != base_os:
            raise ValueError(f"cannot merge heterogeneous OS reports: {base_os!r} vs {rep_os!r}")
        if rep_san != base_san:
            raise ValueError(f"cannot merge heterogeneous sanitizer reports: {base_san!r} vs {rep_san!r}")
        c = m.get("commit")
        if c and c not in commits:
            commits.append(c)
        wall_total += float(m.get("wall_sec", 0.0))
        for row in rep["results"]:
            by_target[row["target"]] = row

    ordered = [by_target[t] for t in TARGETS if t in by_target]
    for t, row in by_target.items():
        if t not in TARGETS:
            ordered.append(row)

    merged_meta = dict(base_meta)
    merged_meta["timestamp_utc"] = reports[-1]["meta"].get("timestamp_utc", base_meta.get("timestamp_utc", ""))
    merged_meta["commit"] = reports[-1]["meta"].get("commit", base_meta.get("commit", ""))
    if len(commits) > 1:
        merged_meta["commits"] = commits
    merged_meta["wall_sec"] = round(wall_total, 1)
    return {"meta": merged_meta, "results": ordered}


def g07_verdict(report):
    """Compute strict G-07 release-gate verdict directly from recorded metadata and per-target results."""
    if not isinstance(report, dict) or not isinstance(report.get("meta"), dict) or not isinstance(report.get("results"), list):
        return "INCOMPLETE", ["malformed G-07 report (missing 'meta' dict or 'results' list)"]
    meta = report["meta"]
    rows = report["results"]
    reasons = []
    os_name = str(meta.get("os", "")).lower()
    san = str(meta.get("sanitizers", "")).lower()
    if "linux" not in os_name:
        reasons.append(f"non-Linux host ({meta.get('os', 'unknown')})")
    if "address" not in san or "undefined" not in san:
        reasons.append(f"sanitizers missing ASan+UBSan ({meta.get('sanitizers', '')})")

    seen_targets = []
    dups = []
    for r in rows:
        t = r.get("target") if isinstance(r, dict) else None
        if not t:
            reasons.append("row missing target name")
            continue
        if t in seen_targets:
            dups.append(t)
        seen_targets.append(t)
    if dups:
        reasons.append(f"duplicate target row(s): {', '.join(sorted(set(dups)))}")
    missing_targets = [t for t in TARGETS if t not in set(seen_targets)]
    if missing_targets:
        reasons.append(f"missing {len(missing_targets)}/{len(TARGETS)} required target(s): {', '.join(missing_targets[:5])}")

    crashed = []
    merge_failed = []
    parse_failed = []
    short = []
    unsat = []
    for r in rows:
        if not isinstance(r, dict) or not r.get("target"):
            continue
        t = r["target"]
        if "exit_code" not in r or r["exit_code"] != 0 or r.get("artifacts"):
            crashed.append(t)
        if r.get("merge_exit_code", 0) != 0:
            merge_failed.append(t)
        if r.get("log_parse_error"):
            parse_failed.append(t)
        elapsed = float(r.get("elapsed_sec", 0.0))
        if elapsed < float(DEFAULT_MIN_SECONDS):
            short.append(t)
        # Recompute G-07 saturation strictly against fixed G-07 constants (never blindly trust
        # `saturated: true` from a relaxed --saturation-max-pct run or zero-exec stub).
        execs = int(r.get("execs", 0))
        final_cov = int(r.get("final_cov", 0))
        tail_pct = r.get("tail_cov_gain_pct")
        strictly_sat = (
            bool(r.get("saturated", False))
            and elapsed >= float(DEFAULT_MIN_SECONDS)
            and execs > 0
            and final_cov > 0
            and isinstance(tail_pct, (int, float))
            and not isinstance(tail_pct, bool)
            and float(tail_pct) <= float(DEFAULT_SATURATION_MAX_PCT)
        )
        if not strictly_sat:
            unsat.append(t)

    if crashed:
        reasons.append(f"{len(crashed)} target(s) crashed/timed out or missing exit_code: {', '.join(crashed)}")
    if merge_failed:
        reasons.append(f"{len(merge_failed)} target(s) failed -merge=1 minimization: {', '.join(merge_failed)}")
    if parse_failed:
        reasons.append(f"{len(parse_failed)} target(s) had unparsed libFuzzer stats: {', '.join(parse_failed)}")
    if short:
        reasons.append(f"{len(short)} target(s) below 3600 s minimum")
    if unsat:
        reasons.append(f"{len(unsat)} target(s) not saturated")
    return ("PASS" if not reasons else "INCOMPLETE"), reasons


def render_markdown(report):
    meta = report["meta"]
    rows = report["results"]
    total_execs = sum(r.get("execs", 0) for r in rows)
    total_cpu_sec = round(sum(r.get("elapsed_sec", 0.0) for r in rows), 1)
    crashed = [r["target"] for r in rows if r.get("exit_code", 0) != 0 or r.get("artifacts")]
    sat_count = sum(1 for r in rows if r.get("saturated", False))
    verdict, reasons = g07_verdict(report)
    commit_str = ", ".join(meta["commits"]) if "commits" in meta else meta["commit"]
    min_s = meta.get("min_seconds", meta.get("seconds_per_target", 0))
    max_s = meta.get("max_seconds", min_s)

    lines = [
        "# Lunivect G-07 Extended Fuzzing Report",
        "",
        "> Machine-generated by `tools/fuzz/run_campaign.py` directly from libFuzzer `-print_final_stats=1` output.",
        "",
        f"- **Date (UTC)**: `{meta['timestamp_utc']}`",
        f"- **Git commit(s)**: `{commit_str}`",
        f"- **Host**: `{meta['os']} {meta['arch']}` (`{meta['compiler']}`)",
        f"- **Sanitizers**: `{meta['sanitizers']}`",
        f"- **Per-target budget**: `min={min_s} s, max={max_s} s` (`-timeout={meta['timeout_s']} -rss_limit_mb={meta['rss_limit_mb']}`, concurrency `{meta['jobs']}`)",
        f"- **Targets run**: `{len(rows)} / {len(TARGETS)}`",
        f"- **Saturated targets (last 25% cov gain <= 1.0% and >= {min_s} s)**: `{sat_count} / {len(rows)}`",
        f"- **Cumulative target time**: `{total_cpu_sec} s` ({total_cpu_sec / 60.0:.1f} min); wall clock `{meta['wall_sec']} s`",
        f"- **Total executions**: `{total_execs:,}`",
        f"- **Unfixed crashes / timeouts / OOMs**: `{len(crashed)}`" + (f" ({', '.join(crashed)})" if crashed else " (0)"),
        f"- **G-07 Gate Verdict**: **{verdict}**" + (f" ({'; '.join(reasons)})" if reasons else " (all 4 criteria met)"),
        "",
        "| Target | Exit | Time (s) | Execs | Exec/s | Seeds | Final Corpus | Cov (init -> final, delta) | Last 25% Gain | Saturated | Minimized | Peak RSS (MB) | Artifacts |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---|---:|---|",
    ]
    for r in rows:
        art = ", ".join(r.get("artifacts", [])) if r.get("artifacts") else "none"
        tail_str = (
            f"+{r['tail_cov_gain']} ({r['tail_cov_gain_pct']:.2f}%)"
            if "tail_cov_gain_pct" in r
            else "n/a"
        )
        sat_str = "YES" if r.get("saturated", False) else "NO"
        if "minimized_files" in r:
            min_str = f"{r['minimized_files']} ({r['minimized_bytes'] / 1024.0:.1f} KiB)"
        else:
            min_str = "n/a"
        if "rss_start_mb" in r and r["rss_start_mb"] > 0:
            rss_str = f"{r['rss_start_mb']} -> {r['peak_rss_mb']}"
        else:
            rss_str = str(r.get("peak_rss_mb", 0))
        lines.append(
            f"| `{r['target']}` | {r['exit_code']} | {r['elapsed_sec']:.1f} | {r['execs']:,} | {r['exec_per_sec']:,} "
            f"| {r['seed_initial']} | {r['corpus_final']} (+{r['corpus_added']}) "
            f"| {r['init_cov']} -> {r['final_cov']} (+{r['cov_delta']}) "
            f"| {tail_str} | {sat_str} | {min_str} | {rss_str} | {art} |"
        )
    rss_rows = [r for r in rows if r.get("rss_timeline")]
    if rss_rows:
        lines.extend([
            "",
            "## RSS Timeline Summary",
            "",
            "| Target | Samples | Start (MB) | Peak (MB @ t) | End (MB) | Saved Logs |",
            "|---|---:|---:|---|---:|---|",
        ])
        for r in rss_rows:
            tl = r["rss_timeline"]
            pk_t, pk_mb = max(tl, key=lambda pt: pt[1])
            logs_s = ", ".join(r.get("log_files", [])) if r.get("log_files") else "none"
            lines.append(
                f"| `{r['target']}` | {len(tl)} | {r.get('rss_start_mb', tl[0][1])} "
                f"| {max(pk_mb, r.get('peak_rss_mb', 0))} (@ {pk_t:.1f}s) "
                f"| {r.get('rss_end_mb', tl[-1][1])} | {logs_s} |"
            )
    lines.append("")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--merge-json", nargs="+", help="Merge existing campaign JSON files in order (later overrides earlier)")
    ap.add_argument("--repo", help="Repository root")
    ap.add_argument("--bin-dir", help="Directory containing lnv_fuzz_* binaries")
    ap.add_argument("--work-dir", help="Scratch directory for copied corpora, logs, and artifacts")
    ap.add_argument("--out-json", required=True)
    ap.add_argument("--out-md", required=True)
    ap.add_argument("--seconds", type=int, default=None, help="Fixed per-target duration (sets min=max=seconds)")
    ap.add_argument("--min-seconds", type=int, default=DEFAULT_MIN_SECONDS, help="Minimum per-target duration (default 3600)")
    ap.add_argument("--max-seconds", type=int, default=None, help="Maximum per-target duration when extending for saturation")
    ap.add_argument("--chunk-seconds", type=int, default=1800, help="Extension chunk size in seconds (default 1800)")
    ap.add_argument("--saturation-tail-frac", type=float, default=DEFAULT_SATURATION_TAIL_FRAC)
    ap.add_argument("--saturation-max-pct", type=float, default=DEFAULT_SATURATION_MAX_PCT)
    ap.add_argument("--minimize-out", default=None, help="Output directory for -merge=1 minimized corpora")
    ap.add_argument("--logs-out", default=None, help="Output directory for preserved per-chunk libFuzzer logs")
    ap.add_argument("--log-tail-lines", type=int, default=DEFAULT_LOG_TAIL_LINES,
                    help="Minimum trailing lines preserved per chunk log (default 300)")
    ap.add_argument("--max-corpus-bytes", type=int, default=DEFAULT_MAX_CORPUS_BYTES)
    ap.add_argument("--timeout", type=int, default=10)
    ap.add_argument("--rss-mb", type=int, default=2048)
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--extra-path", default="")
    ap.add_argument("--compiler", default="clang")
    ap.add_argument("--sanitizers", default="fuzzer-no-link,address,undefined")
    ap.add_argument("--no-verify-sanitizers", action="store_true",
                    help="Skip ELF/binary sanitizer symbol check before running (for synthetic test stubs)")
    ap.add_argument("--targets", nargs="*", default=None)
    args = ap.parse_args(argv)

    if args.merge_json:
        loaded = [json.loads(pathlib.Path(p).read_text(encoding="utf-8")) for p in args.merge_json]
        report = merge_reports(loaded)
    else:
        if not args.repo or not args.bin_dir or not args.work_dir:
            ap.error("--repo, --bin-dir, and --work-dir are required unless --merge-json is used")
        min_s = args.seconds if args.seconds is not None else args.min_seconds
        max_s = args.seconds if args.seconds is not None else (args.max_seconds if args.max_seconds is not None else min_s)
        if max_s < min_s:
            max_s = min_s
        repo = pathlib.Path(args.repo).resolve()
        bin_dir = pathlib.Path(args.bin_dir).resolve()
        work_dir = pathlib.Path(args.work_dir).resolve()
        work_dir.mkdir(parents=True, exist_ok=True)
        targets = args.targets if args.targets else TARGETS
        if not args.no_verify_sanitizers:
            ext = ".exe" if os.name == "nt" else ""
            san_errs = []
            for t in targets:
                san_errs.extend(verify_binary_sanitizers(bin_dir / f"lnv_fuzz_{t}{ext}", args.sanitizers))
            if san_errs:
                for e in san_errs:
                    print(f"run_campaign: sanitizer check failed: {e}", file=sys.stderr)
                return 1
        commit = subprocess.check_output(["git", "rev-parse", "--short=12", "HEAD"], cwd=repo, text=True).strip()

        wall0 = time.monotonic()
        results_map = {}
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
            fut_to_t = {
                ex.submit(
                    run_one, t, bin_dir, repo, work_dir,
                    min_s, max_s, args.chunk_seconds,
                    args.timeout, args.rss_mb, args.extra_path,
                    args.minimize_out, args.max_corpus_bytes,
                    args.saturation_tail_frac, args.saturation_max_pct,
                    args.logs_out, args.log_tail_lines,
                ): t
                for t in targets
            }
            for fut in concurrent.futures.as_completed(fut_to_t):
                res = fut.result()
                results_map[res["target"]] = res
                status = "OK" if (res.get("exit_code") == 0 and not res.get("artifacts")) else f"FAIL({res.get('exit_code')})"
                sat_tag = "SAT" if res.get("saturated") else "EXT"
                print(
                    f"[{len(results_map):2d}/{len(targets)}] {res['target']:22s} {status:8s} {sat_tag} "
                    f"{res.get('elapsed_sec', 0):6.1f}s execs={res.get('execs', 0):10,d} "
                    f"cov={res.get('init_cov', 0)}->{res.get('final_cov', 0)} "
                    f"tail25=+{res.get('tail_cov_gain', 0)} ({res.get('tail_cov_gain_pct', 0.0):.2f}%)",
                    flush=True,
                )

        wall = round(time.monotonic() - wall0, 1)
        ordered = [results_map[t] for t in targets]
        report = {
            "meta": {
                "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "commit": commit,
                "os": platform.system(),
                "arch": platform.machine(),
                "compiler": args.compiler,
                "sanitizers": args.sanitizers,
                "min_seconds": min_s,
                "max_seconds": max_s,
                "seconds_per_target": min_s,
                "timeout_s": args.timeout,
                "rss_limit_mb": args.rss_mb,
                "jobs": args.jobs,
                "wall_sec": wall,
            },
            "results": ordered,
        }

    out_json = pathlib.Path(args.out_json)
    out_md = pathlib.Path(args.out_md)
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_md.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_bytes((json.dumps(report, indent=2) + "\n").encode("utf-8"))
    out_md.write_bytes(render_markdown(report).encode("utf-8"))
    failed = [
        r for r in report["results"]
        if r.get("exit_code", 1) != 0
        or r.get("artifacts")
        or r.get("merge_exit_code", 0) != 0
        or r.get("log_parse_error")
    ]
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
