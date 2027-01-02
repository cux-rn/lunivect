#!/usr/bin/env python3
"""Self-test for tools/fuzz/run_campaign.py (no binaries required).

SPDX-License-Identifier: MIT
"""
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import run_campaign as rc  # noqa: E402


SAMPLE_LOG = """
INFO: Running with entropic power schedule (0xFF, 100).
#6\tINITED cov: 120 ft: 340 corp: 6/512b exec/s: 0 rss: 45Mb
#1024\tNEW    cov: 185 ft: 512 corp: 42/2Kb lim: 32 exec/s: 1024 rss: 48Mb
#50000\tDONE   cov: 210 ft: 640 corp: 90/4Kb lim: 64 exec/s: 5000 rss: 52Mb
Done 50000 runs in 10 second(s)
stat::number_of_executed_units: 50000
stat::average_exec_per_sec:     5000
stat::peak_rss_mb:              52
"""


class RunCampaignTests(unittest.TestCase):
    def test_parse_fuzz_log_extracts_exact_stats(self):
        s = rc.parse_fuzz_log(SAMPLE_LOG)
        self.assertEqual(s["init_cov"], 120)
        self.assertEqual(s["init_ft"], 340)
        self.assertEqual(s["final_cov"], 210)
        self.assertEqual(s["final_ft"], 640)
        self.assertEqual(s["execs"], 50000)
        self.assertEqual(s["exec_per_sec"], 5000)
        self.assertEqual(s["peak_rss_mb"], 52)
        self.assertEqual(s["rss_start_mb"], 45)
        self.assertEqual(s["rss_end_mb"], 52)

    def test_extract_chunk_log_excerpt_keeps_full_sanitizer_report_and_tail(self):
        lines = [f"INFO: hdr {i}" for i in range(12)]
        lines += [f"#{i}\tNEW cov: {i} ft: {i} rss: 100Mb" for i in range(500)]
        lines += [
            "==1234==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x1234",
            "    #0 0xdeadbeef in target_fn src/foo.c:42",
            "SUMMARY: AddressSanitizer: heap-buffer-overflow",
        ]
        lines += [f"tail line {i}" for i in range(350)]
        excerpt = rc.extract_chunk_log_excerpt("\n".join(lines) + "\n", tail_lines=300)
        self.assertIn("INFO: hdr 0", excerpt)
        self.assertIn("==1234==ERROR: AddressSanitizer: heap-buffer-overflow", excerpt)
        self.assertIn("#0 0xdeadbeef in target_fn src/foo.c:42", excerpt)
        self.assertIn("SUMMARY: AddressSanitizer: heap-buffer-overflow", excerpt)
        self.assertIn("tail line 349", excerpt)
        # Clean long log without sanitizer error keeps head + last 300 lines.
        clean_lines = [f"INFO: hdr {i}" for i in range(12)] + [f"#{i}\tPULSE rss: 60Mb" for i in range(800)]
        clean_ex = rc.extract_chunk_log_excerpt("\n".join(clean_lines) + "\n", tail_lines=300)
        self.assertIn("omitted", clean_ex)
        self.assertIn("#799\tPULSE rss: 60Mb", clean_ex)
        self.assertNotIn("#200\tPULSE rss: 60Mb", clean_ex)

    def test_rss_timeline_downsampling_and_markdown_rendering(self):
        pts = [(float(i * 10), 100 + (i % 20)) for i in range(400)]
        pts[137] = (1370.0, 2699)  # sudden OOM spike
        compact = rc.downsample_rss_timeline(pts, max_points=60)
        self.assertLessEqual(len(compact), 60)
        self.assertEqual(compact[0], [0.0, 100])
        self.assertEqual(compact[-1], [3990.0, pts[-1][1]])
        self.assertIn([1370.0, 2699], compact)

        # Parse log where OOM aborted before stat::peak_rss_mb was printed.
        oom_log = "#1 INITED cov: 10 ft: 10 rss: 50Mb\n#200 NEW cov: 50 ft: 80 rss: 2699Mb\nERROR: libFuzzer: out-of-memory\n"
        st = rc.parse_fuzz_log(oom_log)
        self.assertEqual(st["rss_start_mb"], 50)
        self.assertEqual(st["rss_end_mb"], 2699)
        self.assertEqual(st["peak_rss_mb"], 2699)

        # Render markdown with mixed Round 1 (no rss_timeline) + Round 2 (with rss_timeline) rows.
        rep = {
            "meta": {
                "timestamp_utc": "2026-12-13T20:00:00Z", "commit": "cccc2222dddd",
                "os": "Linux", "arch": "x86_64", "compiler": "clang 18",
                "sanitizers": "fuzzer-no-link,address,undefined",
                "min_seconds": 3600, "max_seconds": 18000, "timeout_s": 10,
                "rss_limit_mb": 2048, "jobs": 1, "wall_sec": 3600.0,
            },
            "results": [
                {
                    "target": "utf8", "exit_code": 0, "elapsed_sec": 3600.0,
                    "seed_initial": 5, "corpus_final": 100, "corpus_added": 95,
                    "init_cov": 100, "final_cov": 120, "cov_delta": 20,
                    "tail_cov_gain": 0, "tail_cov_gain_pct": 0.0, "saturated": True,
                    "execs": 100000, "exec_per_sec": 27, "peak_rss_mb": 497, "artifacts": [],
                },
                {
                    "target": "media_meta_mp4", "exit_code": 0, "elapsed_sec": 3600.0,
                    "seed_initial": 2, "corpus_final": 500, "corpus_added": 498,
                    "init_cov": 300, "final_cov": 2000, "cov_delta": 1700,
                    "tail_cov_gain": 5, "tail_cov_gain_pct": 0.25, "saturated": True,
                    "execs": 500000, "exec_per_sec": 138, "peak_rss_mb": 540,
                    "rss_start_mb": 48, "rss_end_mb": 520,
                    "rss_timeline": [[0.0, 48], [1800.0, 540], [3600.0, 520]],
                    "log_files": ["media_meta_mp4-chunk-01.log"],
                    "artifacts": [],
                },
            ],
        }
        md = rc.render_markdown(rep)
        self.assertIn("48 -> 540", md)
        self.assertIn("## RSS Timeline Summary", md)
        self.assertIn("540 (@ 1800.0s)", md)
        self.assertIn("media_meta_mp4-chunk-01.log", md)

    def test_evaluate_saturation_criteria(self):
        # 1 hour elapsed, coverage rose 100 -> 1000 by 75% (2700s), then +5 edges (+0.5%) in final 25%.
        curve = [(0.0, 100), (600.0, 800), (2600.0, 1000), (3500.0, 1005)]
        sat = rc.evaluate_saturation(curve, elapsed_sec=3600.0, init_cov=100, final_cov=1005, min_seconds=3600)
        self.assertTrue(sat["saturated"])
        self.assertEqual(sat["cov_at_75pct"], 1000)
        self.assertEqual(sat["tail_cov_gain"], 5)
        self.assertAlmostEqual(sat["tail_cov_gain_pct"], 0.498, places=2)

        # Still gaining 5% in final 25% -> not saturated.
        unsat = rc.evaluate_saturation([(0.0, 100), (2600.0, 950), (3500.0, 1000)],
                                       elapsed_sec=3600.0, init_cov=100, final_cov=1000, min_seconds=3600)
        self.assertFalse(unsat["saturated"])
        self.assertEqual(unsat["tail_cov_gain"], 50)

        # Flat curve but below 3600 s minimum -> not saturated.
        too_short = rc.evaluate_saturation([(0.0, 100), (200.0, 100)],
                                           elapsed_sec=300.0, init_cov=100, final_cov=100, min_seconds=3600)
        self.assertFalse(too_short["saturated"])

    def test_cap_corpus_dir_preserves_seeds_and_enforces_byte_cap(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            (d / "01_seed.bin").write_bytes(b"a" * 60)
            (d / "new_small.bin").write_bytes(b"b" * 20)
            (d / "new_med.bin").write_bytes(b"c" * 30)
            (d / "new_big.bin").write_bytes(b"d" * 100)
            info = rc.cap_corpus_dir(d, preserve_names=["01_seed.bin"], max_bytes=100)
            self.assertEqual(info["minimized_files"], 2)  # 01_seed (60) + new_small (20) = 80 <= 100
            self.assertEqual(info["minimized_bytes"], 80)
            self.assertEqual(info["minimized_dropped_over_cap"], 2)
            self.assertTrue((d / "01_seed.bin").is_file())
            self.assertTrue((d / "new_small.bin").is_file())
            self.assertFalse((d / "new_big.bin").is_file())

    def test_sha1_name_pattern_distinguishes_regression_seeds(self):
        self.assertIsNotNone(rc.RE_SHA1_NAME.match("0123456789abcdef0123456789abcdef01234567"))
        self.assertIsNone(rc.RE_SHA1_NAME.match("01_seed.bin"))
        self.assertIsNone(rc.RE_SHA1_NAME.match("crash_mp4_edit_start_max.mp4"))
        self.assertEqual(rc.DEFAULT_MAX_CORPUS_BYTES, 256 * 1024)

    def test_merge_reports_and_g07_verdict(self):
        def make_row(target, elapsed=3600.0, saturated=True, exit_code=0):
            return {
                "target": target, "exit_code": exit_code, "elapsed_sec": elapsed,
                "seed_initial": 2, "corpus_final": 100, "corpus_added": 98,
                "init_cov": 100, "final_cov": 500, "cov_delta": 400,
                "init_ft": 200, "final_ft": 1000, "ft_delta": 800,
                "cov_at_75pct": 498, "tail_cov_gain": 2, "tail_cov_gain_pct": 0.4,
                "saturated": saturated, "minimized_files": 40, "minimized_bytes": 16384,
                "execs": 1000000, "exec_per_sec": 277, "peak_rss_mb": 120,
                "artifacts": [],
            }

        full_pass = {
            "meta": {
                "timestamp_utc": "2026-12-13T10:00:00Z",
                "commit": "aaaa1111bbbb",
                "os": "Linux",
                "arch": "x86_64",
                "compiler": "clang 18",
                "sanitizers": "fuzzer-no-link,address,undefined",
                "min_seconds": 3600,
                "max_seconds": 18000,
                "timeout_s": 10,
                "rss_limit_mb": 2048,
                "jobs": 1,
                "wall_sec": 3600.0,
            },
            "results": [make_row(t) for t in rc.TARGETS],
        }
        verdict, reasons = rc.g07_verdict(full_pass)
        self.assertEqual(verdict, "PASS", reasons)
        md = rc.render_markdown(full_pass)
        self.assertIn("**PASS**", md)
        self.assertIn(f"{len(rc.TARGETS)} / {len(rc.TARGETS)}", md)

        # Windows ASan-only report must be marked INCOMPLETE, never PASS.
        win_rep = dict(full_pass, meta=dict(full_pass["meta"], os="Windows", sanitizers="fuzzer-no-link,address"))
        verdict_w, reasons_w = rc.g07_verdict(win_rep)
        self.assertEqual(verdict_w, "INCOMPLETE")
        self.assertTrue(any("non-Linux" in r for r in reasons_w))
        self.assertTrue(any("ASan+UBSan" in r for r in reasons_w))

        # 15-tools.md #2: duplicate/non-standard target padding to 27 must fail.
        dup_rep = dict(full_pass, results=[make_row("utf8") for _ in rc.TARGETS])
        v_dup, r_dup = rc.g07_verdict(dup_rep)
        self.assertEqual(v_dup, "INCOMPLETE")
        self.assertTrue(any("duplicate" in r or "missing" in r for r in r_dup))

        # 15-tools.md #2: missing exit_code must fail closed (not default 0).
        no_exit = [dict(row) for row in full_pass["results"]]
        del no_exit[0]["exit_code"]
        v_ne, _ = rc.g07_verdict(dict(full_pass, results=no_exit))
        self.assertEqual(v_ne, "INCOMPLETE")

        # 15-tools.md #2: saturated=True with tail_cov_gain_pct > 1.0% (relaxed run) must fail.
        relaxed = [dict(row) for row in full_pass["results"]]
        relaxed[0]["tail_cov_gain_pct"] = 5.0
        relaxed[0]["saturated"] = True
        v_rel, _ = rc.g07_verdict(dict(full_pass, results=relaxed))
        self.assertEqual(v_rel, "INCOMPLETE")

        # 15-tools.md #2: merge_reports refuses heterogeneous OS or sanitizer configs.
        with self.assertRaises(ValueError):
            rc.merge_reports([full_pass, win_rep])

        # 15-tools.md #14: parse_fuzz_log marks empty/non-libFuzzer log as parsed_stats=False,
        # and merge_exit_code != 0 fails g07_verdict.
        empty_st = rc.parse_fuzz_log("hello world\n")
        self.assertFalse(empty_st["parsed_stats"])
        bad_merge = [dict(row) for row in full_pass["results"]]
        bad_merge[0]["merge_exit_code"] = 77
        v_bm, r_bm = rc.g07_verdict(dict(full_pass, results=bad_merge))
        self.assertEqual(v_bm, "INCOMPLETE")
        self.assertTrue(any("-merge=1" in r for r in r_bm))


if __name__ == "__main__":
    unittest.main(verbosity=1)
