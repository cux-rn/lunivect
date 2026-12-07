#!/usr/bin/env python3
"""Self-test for tools/bench/bench.py: statistics, the report schema (including "not measured"
entries and rejected malformed reports), the Markdown rendering, and the process-based suites
against a fake program (no GPU, no window), so it runs in CI's Repository checks job.

Run: python tools/bench/test_bench.py   (needs psutil and jsonschema)
SPDX-License-Identifier: MIT
"""
import copy
import json
import pathlib
import sys
import tempfile
import textwrap
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench  # noqa: E402

import jsonschema  # noqa: E402
import psutil  # noqa: E402

SCHEMA = json.loads(bench.SCHEMA.read_text(encoding="utf-8"))

# Behaves like hello-quad as far as the harness cares: a first-frame line, --seconds, a summary.
FAKE = textwrap.dedent("""\
    import sys, time
    args = sys.argv[1:]
    seconds = float(args[args.index("--seconds") + 1]) if "--seconds" in args else 0.0
    time.sleep(0.05)
    print("fake: first frame presented", flush=True)
    time.sleep(seconds)
    print("hello-quad: %.1f s, 1 frames, 2 loop wake-ups, 0 live-resize frames, 0 device recoveries" % seconds, flush=True)
    """)


def minimal_report():
    env = {g: {"x": bench.nm("not collected in the test")} for g in ("hardware", "display", "software", "build", "run")}
    env["build"]["commit"] = bench.val("abc", "test")
    return {"schema_version": 1, "generator": {"tool": "tools/bench/bench.py", "arguments": [], "quick": True},
            "created_utc": "2026-12-04T00:00:00Z", "environment": env,
            "suites": [{"id": "B-START", "subject": {"program": "fake"},
                        "metrics": [{"name": "warm_start_ms", "unit": "ms", "stats": bench.stats([1, 2, 3]), "source": "test"},
                                    {"name": "cold_start_ms", "not_measured": "needs a reboot"}]}]}


class StatsTest(unittest.TestCase):
    def test_percentiles(self):
        s = bench.stats(list(range(1, 101)))
        self.assertEqual((s["n"], s["min"], s["max"]), (100, 1.0, 100.0))
        self.assertAlmostEqual(s["p50"], 50.5)
        self.assertAlmostEqual(s["p95"], 95.05)
        self.assertAlmostEqual(s["mean"], 50.5)
        self.assertLessEqual(s["p50_ci95"][0], s["p50"])
        self.assertGreaterEqual(s["p50_ci95"][1], s["p50"])

    def test_deterministic_and_single_sample(self):
        data = [5.0, 1.0, 9.0, 3.0, 7.0]
        self.assertEqual(bench.stats(data), bench.stats(list(reversed(data))))   # fixed bootstrap seed
        one = bench.stats([4.0])
        self.assertEqual((one["stdev"], one["p50_ci95"]), (0.0, [4.0, 4.0]))


class SchemaTest(unittest.TestCase):
    def test_valid_report(self):
        jsonschema.validate(minimal_report(), SCHEMA)

    def test_rejects_blank_or_unsourced_values(self):
        bad = []
        r = minimal_report()
        r["environment"]["hardware"]["x"] = {"value": "something"}             # no source
        bad.append(r)
        r = minimal_report()
        r["environment"]["hardware"]["x"] = {"not_measured": ""}                # no reason
        bad.append(r)
        r = minimal_report()
        r["suites"][0]["metrics"][0].pop("stats")                               # neither value nor stats
        bad.append(r)
        r = minimal_report()
        r["suites"][0]["metrics"][0]["value"] = 3                               # both value and stats
        bad.append(r)
        r = minimal_report()
        r["generator"]["tool"] = "by hand"                                       # reports come from the tool only
        bad.append(r)
        for i, report in enumerate(bad):
            with self.assertRaises(jsonschema.ValidationError, msg=f"case {i}"):
                jsonschema.validate(report, SCHEMA)

    def test_markdown_names_not_measured_items(self):
        md = bench.render_md(minimal_report())
        self.assertIn("not measured: needs a reboot", md)
        self.assertIn("Quick run", md)


class ProcessNamesTest(unittest.TestCase):
    """Reports are published: only operating-system and driver process names are kept."""

    def test_labels(self):
        self.assertEqual(bench.process_label("svchost.exe"), "svchost.exe")
        self.assertEqual(bench.process_label("SVCHOST.EXE"), "SVCHOST.EXE")       # case-insensitive match
        self.assertEqual(bench.process_label("System Idle Process"), "System Idle Process")
        self.assertEqual(bench.process_label("kworker/3:1-events"), "kworker/3:1-events")
        self.assertEqual(bench.process_label("SomeChatApp.exe"), "(other)")
        self.assertEqual(bench.process_label("SomeChatApp.exe", keep_names=True), "SomeChatApp.exe")

    def test_snapshot_hides_other_programs(self):
        rows = bench.top_processes(psutil)
        self.assertLessEqual(len(rows), 20)
        for row in rows:
            name = row.rsplit(" ", 1)[0]
            self.assertTrue(name == "(other)" or bench.process_label(name) == name, row)


class SuitesTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self._tmp.name)
        script = self.dir / "fake.py"
        script.write_text(FAKE, encoding="utf-8")
        self.prog = bench.Program("hello-quad", pathlib.Path(sys.executable), r"^fake: first frame presented",
                                  prefix=[str(script)])

    def tearDown(self):
        self._tmp.cleanup()

    def test_start_mem_idle_against_fake_program(self):
        raw = self.dir / "raw"
        suites = bench.suite_start([self.prog], raw, quick=True)
        suites += bench.suite_mem_idle([self.prog], raw, quick=True, psutil=psutil)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        start = suites[0]["metrics"][0]
        self.assertEqual(start["stats"]["n"], 3)
        self.assertGreater(start["stats"]["min"], 40.0)   # the fake waits 50 ms before its marker
        self.assertTrue((raw / "hello-quad-start.csv").exists() and (raw / "hello-quad-memory.csv").exists())
        mem = {m["name"]: m for m in suites[1]["metrics"]}
        self.assertGreater(mem["private_working_set_mib"]["stats"]["p50"], 0.0)
        self.assertIn("not_measured", mem["framework_increment_mib"])   # no baseline program given
        idle = {m["name"]: m for m in suites[2]["metrics"]}
        self.assertEqual(idle["app_loop_wakeups_whole_run"]["value"], 2)
        self.assertIn("not_measured", idle["os_wakeups_per_s"])

    def test_missing_marker_is_an_error(self):
        prog = bench.Program("hello-quad", pathlib.Path(sys.executable), r"^never printed$", prefix=[str(self.dir / "fake.py")])
        with self.assertRaises(bench.BenchError):
            bench.start_until_marker(prog, prog.args("--frames", "1"), timeout=10)

    def test_render2d_suite_against_fake_program(self):
        fake_r2d = self.dir / "fake_r2d.py"
        fake_r2d.write_text(textwrap.dedent("""\
            import pathlib, sys
            args = sys.argv[1:]
            csv_path = pathlib.Path(args[args.index("--csv") + 1])
            csv_path.write_text(
                "frame,record_ms,batch_submit_ms,total_ms,batches,instances,upload_bytes,alloc_delta\\n"
                "0,0.50,0.25,0.75,10,17000,2176032,0\\n"
                "1,0.52,0.26,0.78,10,17000,2176032,0\\n"
                "2,0.48,0.24,0.72,10,17000,2176032,0\\n",
                encoding="utf-8",
            )
            print("bench-render2d: ok")
            """), encoding="utf-8")
        prog = bench.Program("bench-render2d", pathlib.Path(sys.executable), r"^bench-render2d:", prefix=[str(fake_r2d)])
        raw = self.dir / "raw_r2d"
        suites = bench.suite_render2d(prog, raw, quick=True, gradients=16)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        metrics = {m["name"]: m for m in suites[0]["metrics"]}
        self.assertAlmostEqual(metrics["cpu_total_ms"]["stats"]["p50"], 0.75)
        self.assertEqual(metrics["batches"]["value"], 10)
        self.assertEqual(metrics["steady_state_heap_allocs"]["value"], 0)
        self.assertTrue((raw / "bench-render2d.csv").exists())


    def test_start_breakdown_parsing_and_schema(self):
        fake_hq = self.dir / "fake_hq.py"
        fake_hq.write_text(textwrap.dedent("""\
            print("startup_timings: proc_to_main_ms=12.000 platform_init_ms=40.000 gpu_device_ms=250.000 "
                  "app_setup_ms=10.000 window_create_ms=20.000 swapchain_create_ms=30.000 "
                  "first_present_ms=15.000 main_to_present_ms=365.000 total_ms=377.000", flush=True)
            print("hello-quad: 0.0 s, 1 frames, 0 loop wake-ups, 0 live-resize frames, 0 device recoveries", flush=True)
            """), encoding="utf-8")
        fake_bs = self.dir / "fake_bs.py"
        fake_bs.write_text(textwrap.dedent("""\
            print("startup_timings: proc_to_main_ms=10.000 platform_init_ms=0.000 gpu_device_ms=245.000 "
                  "app_setup_ms=0.000 window_create_ms=5.000 swapchain_create_ms=25.000 "
                  "first_present_ms=10.000 main_to_present_ms=285.000 total_ms=295.000", flush=True)
            print("baseline: first frame presented", flush=True)
            """), encoding="utf-8")
        p_hq = bench.Program("hello-quad", pathlib.Path(sys.executable), r"^hello-quad: .*\d+ frames", prefix=[str(fake_hq)])
        p_bs = bench.Program("baseline-d3d11", pathlib.Path(sys.executable), r"^baseline: first frame presented", prefix=[str(fake_bs)])
        raw = self.dir / "raw_start_bd"
        suites = bench.suite_start([p_hq, p_bs], raw, quick=True, has_virtual_adapters=True)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        hq_m = {m["name"]: m for m in suites[0]["metrics"]}
        self.assertAlmostEqual(hq_m["gpu_device_ms"]["stats"]["p50"], 250.0)
        self.assertAlmostEqual(hq_m["platform_init_ms"]["stats"]["p50"], 40.0)
        self.assertAlmostEqual(hq_m["framework_increment_main_to_present_ms"]["value"], 80.0)
        self.assertIn("not_measured", hq_m["no_virtual_adapters_ms"])
        self.assertIn("not_measured", hq_m["cold_start_ms"])
        self.assertTrue((raw / "hello-quad-start.csv").exists() and (raw / "baseline-d3d11-start.csv").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
