#!/usr/bin/env python3
"""Self-test for tools/bench/bench.py: statistics, the report schema (including "not measured"
entries and rejected malformed reports), the Markdown rendering, and the process-based suites
against a fake program (no GPU, no window), so it runs in CI's Repository checks job.

Run: python tools/bench/test_bench.py   (needs psutil and jsonschema)
SPDX-License-Identifier: MIT
"""
import contextlib
import copy
import io
import json
import pathlib
import sys
import tempfile
import textwrap
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench  # noqa: E402
import check_regression  # noqa: E402

import jsonschema  # noqa: E402
import psutil  # noqa: E402

SCHEMA = json.loads(bench.SCHEMA.read_text(encoding="utf-8"))
from test_map_size_breakdown import MapSizeBreakdownTest  # noqa: E402,F401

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


class WithoutPsutilTest(unittest.TestCase):
    """KI-1114: the size of a program is read from the file; a machine without psutil can do it, and is told what it cannot do."""

    def run_main(self, suites):
        with tempfile.TemporaryDirectory() as tmp:
            build = pathlib.Path(tmp) / "build"
            (build / "examples").mkdir(parents=True)
            (build / "examples" / f"hello-quad{bench.EXE}").write_bytes(b"x" * 4096)
            out = pathlib.Path(tmp) / "out"
            err, text = io.StringIO(), io.StringIO()
            had = sys.modules.get("psutil")
            sys.modules["psutil"] = None
            try:
                with contextlib.redirect_stderr(err), contextlib.redirect_stdout(text):
                    rc = bench.main(["--build-dir", str(build), "--out", str(out), "--suites", suites, "--quick", "--software"])
            finally:
                sys.modules["psutil"] = had
            reports = [json.loads(p.read_text(encoding="utf-8")) for p in out.glob("*.json")] if out.exists() else []
            return rc, err.getvalue(), reports

    def test_size_does_not_need_it(self):
        rc, err, reports = self.run_main("size")
        self.assertEqual((rc, len(reports)), (0, 1), err)
        jsonschema.validate(reports[0], SCHEMA)
        self.assertEqual(reports[0]["environment"]["software"]["top_processes"], {"not_measured": "psutil not installed"})
        self.assertTrue(reports[0]["suites"])

    def test_memory_does(self):
        rc, err, reports = self.run_main("size,mem")
        self.assertEqual((rc, reports), (1, []))
        self.assertIn("psutil", err)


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

    def test_virtual_display_adapters_sanitized(self):
        cim_gpus = [
            {"Name": "MuMuPlayer Virtual Display Adapter", "DriverVersion": "22.3.52.447"},
            {"Name": "GameViewer Virtual Display Adapter", "DriverVersion": "15.6.5.199"},
            {"Name": "Todesk Virtual Display Adapter", "DriverVersion": "16.44.2.509"},
            {"Name": "USB Mobile Monitor Virtual Display", "DriverVersion": "2.0.0.1",
             "CurrentHorizontalResolution": 2560, "CurrentVerticalResolution": 1440, "CurrentRefreshRate": 60},
            {"Name": "NVIDIA GeForce RTX 4070 Laptop GPU", "DriverVersion": "32.0.16.2124",
             "CurrentHorizontalResolution": 2560, "CurrentVerticalResolution": 1600, "CurrentRefreshRate": 165},
        ]
        gpus, vdisp, modes = bench.sanitize_win_video_controllers(cim_gpus)
        self.assertEqual(gpus, [
            "virtual display adapter #1",
            "virtual display adapter #2",
            "virtual display adapter #3",
            "virtual display adapter #4",
            "NVIDIA GeForce RTX 4070 Laptop GPU (driver 32.0.16.2124)",
        ])
        self.assertEqual(vdisp, [
            "virtual display adapter #1",
            "virtual display adapter #2",
            "virtual display adapter #3",
            "virtual display adapter #4",
        ])
        self.assertEqual(modes, [
            "virtual display adapter #4: 2560x1440 @ 60 Hz",
            "NVIDIA GeForce RTX 4070 Laptop GPU: 2560x1600 @ 165 Hz",
        ])

        # Also verify in-place sanitization of legacy reports and rendered Markdown
        rep = minimal_report()
        rep["environment"]["hardware"]["gpus"] = bench.val([
            "MuMuPlayer Virtual Display Adapter (driver 22.3.52.447)",
            "GameViewer Virtual Display Adapter (driver 15.6.5.199)",
            "Todesk Virtual Display Adapter (driver 16.44.2.509)",
            "USB Mobile Monitor Virtual Display (driver 2.0.0.1)",
            "NVIDIA GeForce RTX 4070 Laptop GPU (driver 32.0.16.2124)",
        ], "Win32_VideoController")
        rep["environment"]["hardware"]["virtual_display_adapters"] = bench.val([
            "MuMuPlayer Virtual Display Adapter",
            "GameViewer Virtual Display Adapter",
            "Todesk Virtual Display Adapter",
            "USB Mobile Monitor Virtual Display",
        ], "Win32_VideoController")
        rep["environment"]["software"]["gpu_driver"] = copy.deepcopy(rep["environment"]["hardware"]["gpus"])
        rep["environment"]["display"]["modes"] = bench.val([
            "USB Mobile Monitor Virtual Display: 2560x1440 @ 60 Hz",
            "NVIDIA GeForce RTX 4070 Laptop GPU: 2560x1600 @ 165 Hz",
        ], "Win32_VideoController")

        bench.sanitize_report_adapters(rep)
        jsonschema.validate(rep, SCHEMA)
        serialized = json.dumps(rep) + "\n" + bench.render_md(rep)
        for forbidden in ("mumu", "gameviewer", "todesk", "usb mobile monitor", "22.3.52.447", "15.6.5.199", "16.44.2.509", "2.0.0.1"):
            self.assertNotIn(forbidden, serialized.lower())
        self.assertEqual(len(rep["environment"]["hardware"]["virtual_display_adapters"]["value"]), 4)
        self.assertIn("NVIDIA GeForce RTX 4070 Laptop GPU (driver 32.0.16.2124)", serialized)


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

    def test_gallery_suite_gpu_time_and_vram(self):
        fake_gal = self.dir / "fake_gal.py"
        fake_gal.write_text(textwrap.dedent("""\
            import pathlib, sys
            args = sys.argv[1:]
            csv_path = pathlib.Path(args[args.index("--csv") + 1])
            csv_path.write_text(
                "frame,ui_update_ms,render_cpu_ms,frame_cpu_ms,gpu_time_ms,batches,instances,upload_bytes,alloc_delta\\n"
                "0,0.22,0.40,0.65,0.31,6,820,104960,0\\n"
                "1,0.20,0.38,0.61,0.29,6,820,104960,0\\n"
                "2,0.24,0.42,0.69,0.33,6,820,104960,0\\n",
                encoding="utf-8",
            )
            print("vram_info: local_usage_mib=24.500 local_budget_mib=7200.000 nonlocal_usage_mib=1.250 nonlocal_budget_mib=16000.000")
            print("bench-gallery-ui: ok")
            """), encoding="utf-8")
        prog = bench.Program("bench-gallery-ui", pathlib.Path(sys.executable), r"^bench-gallery-ui:", prefix=[str(fake_gal)])
        raw = self.dir / "raw_gal"
        suites = bench.suite_gallery(prog, raw, quick=True, page="overview", width=1920, height=1080)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        metrics = {m["name"]: m for m in suites[0]["metrics"]}
        self.assertAlmostEqual(metrics["frame_cpu_ms"]["stats"]["p50"], 0.65)
        self.assertAlmostEqual(metrics["gpu_time_ms"]["stats"]["p50"], 0.31)
        self.assertAlmostEqual(metrics["video_memory_local_mib"]["value"], 24.5)
        self.assertEqual(metrics["batches"]["value"], 6)
        self.assertEqual(metrics["steady_state_heap_allocs"]["value"], 0)
        self.assertTrue((raw / "bench-gallery-ui.csv").exists())

    def test_frames_gpu_time_parsing(self):
        fake_fr = self.dir / "fake_fr.py"
        fake_fr.write_text(textwrap.dedent("""\
            import pathlib, sys
            args = sys.argv[1:]
            csv_path = pathlib.Path(args[args.index("--stats") + 1])
            csv_path.write_text(
                "frame,t_submit_end_ns,t_present_end_ns,t_present_predicted_ns,gpu_time_ns\\n"
                "1,1000000,16666667,16666667,420000\\n"
                "2,17666667,33333334,33333334,450000\\n"
                "3,34333334,50000001,50000001,410000\\n"
                "4,51000001,66666668,66666668,-1\\n",
                encoding="utf-8",
            )
            """), encoding="utf-8")
        prog = bench.Program("hello-quad", pathlib.Path(sys.executable), r"^$", prefix=[str(fake_fr)])
        raw = self.dir / "raw_fr"
        suites = bench.suite_frames(prog, raw, quick=True, pm=None)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        metrics = {m["name"]: m for m in suites[0]["metrics"]}
        self.assertAlmostEqual(metrics["gpu_time_ms"]["stats"]["p50"], 0.42)
        self.assertEqual(metrics["gpu_time_ms"]["stats"]["n"], 3)

    def test_linux_environment_and_elf_sections(self):
        files = {
            "/proc/cpuinfo": (
                "processor\t: 0\nmodel name\t: AMD Ryzen 7 7840U\nphysical id\t: 0\ncore id\t\t: 0\n\n"
                "processor\t: 1\nmodel name\t: AMD Ryzen 7 7840U\nphysical id\t: 0\ncore id\t\t: 1\n"
            ),
            "/proc/meminfo": "MemTotal:       16777216 kB\n",
            "/sys/block/nvme0n1/queue/rotational": "0\n",
            "/sys/block/nvme0n1/device/model": "Test NVMe SSD\n",
            "/sys/devices/virtual/dmi/id/sys_vendor": "ExampleVendor\n",
            "/sys/devices/virtual/dmi/id/product_name": "Laptop-R4\n",
            "/etc/os-release": 'PRETTY_NAME="Ubuntu 24.04.1 LTS"\n',
            "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor": "performance\n",
            "/sys/class/power_supply/AC/type": "Mains\n",
            "/sys/class/power_supply/AC/online": "1\n",
        }
        dirs = {"/sys/block": ["loop0", "nvme0n1"], "/sys/class/power_supply": ["AC", "BAT0"]}
        cmds = {
            ("lspci",): "03:00.0 VGA compatible controller: AMD Radeon 780M\n",
            ("vulkaninfo", "--summary"): "deviceName = AMD Radeon 780M (RADV PHOENIX)\ndriverName = radv\ndriverInfo = Mesa 24.2.0\n",
            ("xrandr", "--current"): "eDP-1 connected primary 1920x1080+0+0\n   1920x1080     60.00*+\n",
            ("xrdb", "-query"): "Xft.dpi:\t144\n",
            ("uname", "-r"): "6.8.0-generic\n",
        }
        hw, disp, sw = bench.collect_linux_environment(
            read_file=lambda p: files.get(p),
            run_cmd=lambda argv: cmds.get(tuple(argv)),
            env_vars={"DISPLAY": ":0", "XDG_SESSION_TYPE": "x11"},
            list_dir=lambda p: dirs.get(p, []),
            cpu_count=16,
        )
        self.assertEqual(hw["cpu"]["value"], "AMD Ryzen 7 7840U")
        self.assertEqual(hw["cpu_cores"]["value"], "2 cores / 16 threads")
        self.assertEqual(hw["memory"]["value"], "16 GiB")
        self.assertEqual(hw["storage"]["value"], ["Test NVMe SSD (SSD)"])
        self.assertEqual(hw["device"]["value"], "ExampleVendor Laptop-R4")
        self.assertEqual(disp["modes"]["value"], ["eDP-1: 1920x1080 @ 60.00 Hz"])
        self.assertEqual(disp["scale"]["value"], "150%")
        self.assertEqual(sw["gpu_driver"]["value"], ["radv (Mesa 24.2.0)"])
        self.assertEqual(sw["power_plan"]["value"], "performance")
        self.assertEqual(sw["on_ac_power"]["value"], True)
        self.assertEqual(sw["display_server"]["value"], "x11")

        # Validate schema compatibility with the collected Linux environment
        report = copy.deepcopy(minimal_report())
        report["environment"]["hardware"] = hw
        report["environment"]["display"] = disp
        report["environment"]["software"] = sw
        jsonschema.validate(report, SCHEMA)

        # Synthetic minimal ELF64 binary with .text (4096 B) and .shstrtab
        import struct
        shstrtab = b"\x00.text\x00.shstrtab\x00"
        shoff = 64 + len(shstrtab)
        ehdr = bytearray(64)
        ehdr[0:4] = b"\x7fELF"
        ehdr[4] = 2  # 64-bit
        ehdr[5] = 1  # little-endian
        struct.pack_into("<Q", ehdr, 40, shoff)
        struct.pack_into("<HHH", ehdr, 58, 64, 3, 2)
        sh_null = bytes(64)
        sh_text = bytearray(64)
        struct.pack_into("<II", sh_text, 0, 1, 1)    # .text, SHT_PROGBITS
        struct.pack_into("<Q", sh_text, 32, 4096)    # sh_size
        sh_str = bytearray(64)
        struct.pack_into("<II", sh_str, 0, 7, 3)     # .shstrtab, SHT_STRTAB
        struct.pack_into("<QQ", sh_str, 24, 64, len(shstrtab))
        elf_path = self.dir / "tiny.elf"
        elf_path.write_bytes(bytes(ehdr) + shstrtab + sh_null + bytes(sh_text) + bytes(sh_str))
        secs = bench.elf_sections(elf_path)
        self.assertEqual(secs, {".text": 4096})

    def test_phase3_layout_and_audio_dsp_suites_validate_against_schema(self):
        # Mock scripts writing valid bench-layout-parse and bench-audio-dsp CSVs.
        lp_script = self.dir / "mock_layout_parse.py"
        lp_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('phase,round,elapsed_ms,input_bytes\\n'\n"
            "  'parse_sema,0,8.2,400000\\nparse_sema,1,8.5,400000\\nparse_sema,2,8.1,400000\\n'\n"
            "  'lnvlb_instantiate,0,1.4,95000\\nlnvlb_instantiate,1,1.6,95000\\nlnvlb_instantiate,2,1.5,95000\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-LAYOUT-PARSE ok')\n",
            encoding="utf-8",
        )
        ad_script = self.dir / "mock_audio_dsp.py"
        ad_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('block,block_us,cpu_pct,fft_us,rt_allocs\\n'\n"
            "  '0,145.0,1.359,32.0,0\\n1,152.0,1.425,35.0,0\\n2,148.0,1.387,31.0,0\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-AUDIO-DSP ok')\n",
            encoding="utf-8",
        )
        raw_dir = self.dir / "raw"
        lp_prog = bench.Program("bench-layout-parse", pathlib.Path(sys.executable), r"^B-LAYOUT-PARSE", prefix=[str(lp_script)])
        ad_prog = bench.Program("bench-audio-dsp", pathlib.Path(sys.executable), r"^B-AUDIO-DSP", prefix=[str(ad_script)])
        suites = bench.suite_layout_parse(lp_prog, raw_dir, quick=True) + bench.suite_audio_dsp(ad_prog, raw_dir, quick=True)
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        ids = [s["id"] for s in suites]
        self.assertEqual(ids, ["B-LAYOUT-PARSE", "B-AUDIO-DSP"])
        ad_metrics = {m["name"]: m for m in suites[1]["metrics"]}
        self.assertEqual(ad_metrics["rt_callback_heap_allocs"]["value"], 0)

    def test_render3d_suites(self):
        script = self.dir / "mock_render3d.py"
        script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "gpu = '-1.0' if 'voxel' in sys.argv else '2.5'\n"
            "csv_p.write_text('frame,frame_ms,cpu_ms,gpu_ms,draw_calls,shadow_draw_calls,triangles,alloc_delta\\n'\n"
            "  + ''.join(f'{i},3.{i},0.5,{gpu},{5 + i},1,500000,{i // 2}\\n' for i in range(3)), encoding='utf-8')\n"
            "print('bench-render3d: ' + ' '.join(sys.argv[1:]))\n",
            encoding="utf-8",
        )
        prog = bench.Program("bench-render3d", pathlib.Path(sys.executable), r"^bench-render3d:", prefix=[str(script)])
        suites = [bench.suite_render3d(prog, self.dir / "raw_r3d", True, s, 640, 360, "d3d12")[0] for s in ("model", "voxel")]
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        self.assertEqual([s["id"] for s in suites], ["B-R3D-MODEL", "B-R3D-VOXEL"])
        self.assertEqual(suites[0]["subject"]["arguments"][-2:], ["--backend", "d3d12"])
        self.assertIn("640x360", suites[0]["method"])
        model, voxel = ({m["name"]: m for m in s["metrics"]} for s in suites)
        self.assertAlmostEqual(model["frame_ms"]["stats"]["p50"], 3.1)
        self.assertEqual((model["draw_calls"]["value"], model["steady_state_heap_allocs"]["value"]), (7, 1))
        self.assertAlmostEqual(model["gpu_time_ms"]["stats"]["p50"], 2.5)
        self.assertIn("not_measured", voxel["gpu_time_ms"])
        self.assertIn("not_measured", voxel["chunk_update_ms"])
        script.write_text("import sys\nsys.exit('no device')\n", encoding="utf-8")
        with self.assertRaises(bench.BenchError):
            bench.suite_render3d(prog, self.dir / "raw_none", True, "model")

    def test_frame_parts_suite(self):
        script = self.dir / "mock_parts.py"
        script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "stall = '--stall' in sys.argv\n"
            "rows = ['scene,frame,ui_ms,record_ms,translate_ms,submit_ms,gpu_ms,gap_ms,targets,layer_mb,stalled']\n"
            "for s in ('home', 'table', 'icons', 'video', 'view3d'):\n"
            "    for i in range(3):\n"
            "        held = stall and i == 1 and s != 'video'\n"
            "        rows.append(f'{s},{i},0.1,0.2,0.4,0.8,{-1.0 if s == \"table\" else 2.0},{57.5 if held else 6.9},{i + 1},2.5,{int(held)}')\n"
            "csv_p.write_text('\\n'.join(rows) + '\\n', encoding='utf-8')\n",
            encoding="utf-8",
        )
        prog = bench.Program("bench-frame-parts", pathlib.Path(sys.executable), r"^home: ", prefix=[str(script)])
        suites = bench.suite_frame_parts(prog, self.dir / "raw_parts", True, 640, 480, "d3d12")
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        self.assertEqual([s["id"] for s in suites], ["B-FRAME-PARTS-" + n for n in ("HOME", "TABLE", "ICONS", "VIDEO", "VIEW3D")])
        home, table, _, video, _ = ({m["name"]: m for m in s["metrics"]} for s in suites)
        self.assertAlmostEqual(home["translate_submit_ms"]["stats"]["p50"], 1.2)
        self.assertAlmostEqual(home["cpu_ms"]["stats"]["p50"], 1.5)
        self.assertEqual((home["render_targets"]["value"], home["layer_textures_mib"]["value"]), (3, 2.5))
        self.assertAlmostEqual(home["gap_after_stall_ms"]["stats"]["p50"], 57.5)
        self.assertIn("not_measured", table["gpu_time_ms"])
        self.assertIn("not_measured", video["gap_after_stall_ms"])
        self.assertIn("not_measured", home["display_wait_ms"])
        script.write_text("import sys\nsys.exit('no device')\n", encoding="utf-8")
        with self.assertRaises(bench.BenchError):
            bench.suite_frame_parts(prog, self.dir / "raw_no_parts", True)

    def test_nothing_is_measured_while_the_quiet_file_is_there(self):
        quiet = self.dir / "quiet"
        args = ["--build-dir", str(self.dir), "--out", str(self.dir / "out"), "--suites", "r3dmodel", "--quiet-file", str(quiet)]
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(bench.main(args), 1)   # the program is not there
        self.assertIn("bench-render3d", err.getvalue())
        quiet.write_text("", encoding="utf-8")
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(bench.main(args), 3)
        self.assertIn("quiet file", err.getvalue())
        self.assertFalse((self.dir / "out").exists())

    def test_phase4_lsp_g2d_media_suites_validate_against_schema(self):
        lsp_script = self.dir / "mock_lsp_inc.py"
        lsp_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('edit,edit_ms,open_ms,reused_green_nodes,reused_tokens,diag_bytes\\n'\n"
            "  '0,3.2,16.5,2480,19200,128\\n1,3.5,16.5,2480,19200,128\\n2,3.1,16.5,2480,19200,128\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-LSP-INC ok')\n",
            encoding="utf-8",
        )
        g2d_script = self.dir / "mock_g2d_rhythm.py"
        g2d_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('frame,sim_ms,render_cpu_ms,frame_cpu_ms,gpu_time_ms,batches,instances,alloc_delta\\n'\n"
            "  '0,0.04,0.18,0.22,0.12,4,96,0\\n1,0.05,0.20,0.25,0.13,4,96,0\\n2,0.04,0.19,0.23,0.11,4,96,0\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-G2D-RHYTHM ok')\n",
            encoding="utf-8",
        )
        med_script = self.dir / "mock_media_video.py"
        med_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('phase,sample,value_ms,extra_ms\\n'\n"
            "  'first_frame,0,4.2,0.0\\nfirst_frame,1,4.0,0.0\\nfirst_frame,2,4.1,0.0\\n'\n"
            "  'exact_seek,0,1.5,0.0\\nexact_seek,1,1.8,12.5\\nexact_seek,2,1.6,8.0\\n'\n"
            "  'av_sync,0,0.2,0.0\\nav_sync,1,0.4,33.3\\nav_sync,2,0.3,66.6\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-MEDIA-VIDEO ok')\n",
            encoding="utf-8",
        )
        raw_dir = self.dir / "raw_p4"
        lsp_prog = bench.Program("bench-lsp-inc", pathlib.Path(sys.executable), r"^B-LSP-INC", prefix=[str(lsp_script)])
        g2d_prog = bench.Program("bench-g2d-rhythm", pathlib.Path(sys.executable), r"^B-G2D-RHYTHM", prefix=[str(g2d_script)])
        med_prog = bench.Program("bench-media-video", pathlib.Path(sys.executable), r"^B-MEDIA-VIDEO", prefix=[str(med_script)])
        suites = (
            bench.suite_lsp_inc(lsp_prog, raw_dir, quick=True)
            + bench.suite_g2d_rhythm(g2d_prog, raw_dir, quick=True)
            + bench.suite_media_video(med_prog, raw_dir, quick=True)
        )
        report = copy.deepcopy(minimal_report())
        report["suites"] = suites
        jsonschema.validate(report, SCHEMA)
        self.assertEqual([s["id"] for s in suites], ["B-LSP-INC", "B-G2D-RHYTHM", "B-MEDIA-VIDEO"])
        lsp_m = {m["name"]: m for m in suites[0]["metrics"]}
        self.assertAlmostEqual(lsp_m["incremental_diag_ms"]["stats"]["p50"], 3.2)
        self.assertEqual(lsp_m["target_p95_20ms_pass"]["value"], 1)
        self.assertIn("PASS", lsp_m["incremental_diag_ms"]["note"])
        self.assertIn("P99=", lsp_m["incremental_diag_ms"]["note"])
        g2d_m = {m["name"]: m for m in suites[1]["metrics"]}
        self.assertEqual(g2d_m["steady_state_heap_allocs"]["value"], 0)
        self.assertGreater(g2d_m["fps_1pct_low"]["value"], 1000.0)
        self.assertIn("not_measured", g2d_m["real_240hz_display_present_ms"])
        med_m = {m["name"]: m for m in suites[2]["metrics"]}
        self.assertAlmostEqual(med_m["exact_seek_max_pts_error_ms"]["value"], 12.5)
        self.assertIn("av_sync_deterministic_residual_ms", med_m)
        self.assertNotIn("av_sync_error_ms", med_m)
        self.assertIn("not_measured", med_m["hw_1080p60_h264_1h_sync_p99_ms"])
        md = bench.render_md(report)
        self.assertIn("PASS (P95=", md)
        self.assertIn("av_sync_deterministic_residual_ms", md)

        # Verify FAIL verdict + P99 exceeded reporting when P95 > 20 ms
        lsp_slow = self.dir / "mock_lsp_slow.py"
        lsp_slow.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "csv_p.write_text('edit,edit_ms,open_ms,reused_green_nodes,reused_tokens,diag_bytes\\n'\n"
            "  '0,19.0,22.0,2480,19200,128\\n1,21.5,22.0,2480,19200,128\\n2,22.5,22.0,2480,19200,128\\n',\n"
            "  encoding='utf-8')\n"
            "print('B-LSP-INC ok')\n",
            encoding="utf-8",
        )
        slow_prog = bench.Program("bench-lsp-inc", pathlib.Path(sys.executable), r"^B-LSP-INC", prefix=[str(lsp_slow)])
        slow_suite = bench.suite_lsp_inc(slow_prog, self.dir / "raw_slow", quick=True)
        slow_m = {m["name"]: m for m in slow_suite[0]["metrics"]}
        self.assertEqual(slow_m["target_p95_20ms_pass"]["value"], 0)
        self.assertIn("FAIL", slow_m["incremental_diag_ms"]["note"])
        self.assertIn("exceeds 20.0 ms", slow_m["incremental_diag_ms"]["note"])

    def test_env_interference_detection(self):
        # 1. Flat clean series -> no warning
        self.assertIsNone(bench.detect_env_interference([4.4 + (i % 3) * 0.05 for i in range(200)]))
        # 2. Near-zero deterministic series -> no false positive
        self.assertIsNone(bench.detect_env_interference([0.0] * 100 + [0.001] * 100))
        # 3. Half-split > 20% drift -> warning
        w_half = bench.detect_env_interference([10.0] * 100 + [13.5] * 100)
        self.assertIsNotNone(w_half)
        self.assertIn("ENV WARNING:", w_half)
        self.assertIn("half-split median drift", w_half)
        # 4. Tail step-change (176 @ 15.5 ms + 24 @ 28.0 ms, matching PR #163) -> step warning
        w_step = bench.detect_env_interference([15.5] * 176 + [28.0] * 24)
        self.assertIsNotNone(w_step)
        self.assertIn("ENV WARNING:", w_step)
        self.assertIn("step change", w_step)

        # 5. End-to-end suite_lsp_inc + render_md surfaces ENV WARNING cleanly and validates schema
        noisy_script = self.dir / "mock_lsp_noisy.py"
        noisy_script.write_text(
            "import sys, pathlib\n"
            "csv_p = pathlib.Path(sys.argv[sys.argv.index('--csv') + 1])\n"
            "lines = ['edit,edit_ms,open_ms,reused_green_nodes,reused_tokens,diag_bytes']\n"
            "for i in range(40):\n"
            "    v = 10.0 if i < 34 else 25.0\n"
            "    lines.append(f'{i},{v:.3f},15.0,1256,157439,128')\n"
            "csv_p.write_text('\\n'.join(lines) + '\\n', encoding='utf-8')\n"
            "print('B-LSP-INC ok')\n",
            encoding="utf-8",
        )
        noisy_prog = bench.Program("bench-lsp-inc", pathlib.Path(sys.executable), r"^B-LSP-INC", prefix=[str(noisy_script)])
        noisy_suite = bench.suite_lsp_inc(noisy_prog, self.dir / "raw_noisy", quick=True)
        rep = copy.deepcopy(minimal_report())
        rep["suites"] = noisy_suite
        jsonschema.validate(rep, SCHEMA)
        md = bench.render_md(rep)
        self.assertIn("Environment interference warning", md)
        self.assertIn("ENV WARNING:", noisy_suite[0]["metrics"][0]["note"])


class RegressionGateTest(unittest.TestCase):
    """Tests for tools/bench/check_regression.py and specs/perf-thresholds-1.0.json (T4S-PERF-01, G-06)."""

    def setUp(self):
        self.thresholds = json.loads(check_regression.DEFAULT_THRESHOLDS.read_text(encoding="utf-8"))

    def _full_passing_report(self, quick=False):
        rep = copy.deepcopy(minimal_report())
        rep["generator"]["quick"] = quick
        rep["suites"] = [
            {
                "id": "B-LSP-INC",
                "subject": {"program": "bench-lsp-inc"},
                "metrics": [
                    {"name": "incremental_diag_ms", "unit": "ms", "stats": bench.stats([3.5, 4.0, 4.1, 4.2]), "source": "t"},
                    {"name": "min_reused_green_nodes", "unit": "count", "value": 1200, "source": "t"},
                ],
            },
            {
                "id": "B-START",
                "subject": {"program": "hello-quad"},
                "metrics": [
                    {"name": "framework_increment_warm_start_ms", "unit": "ms", "value": 18.5, "source": "t"},
                ],
            },
            {
                "id": "B-LAYOUT-PARSE",
                "subject": {"program": "bench-layout-parse"},
                "metrics": [
                    {"name": "parse_sema_10k_lines_ms", "unit": "ms", "stats": bench.stats([16.5, 16.8, 17.0]), "source": "t"},
                    {"name": "lnvlb_instantiate_1000_nodes_ms", "unit": "ms", "stats": bench.stats([1.5, 1.6, 1.7]), "source": "t"},
                ],
            },
            {
                "id": "B-R2D-UI",
                "subject": {"program": "bench-render2d"},
                "metrics": [
                    {"name": "batches", "unit": "count", "value": 10, "source": "t"},
                    {"name": "steady_state_heap_allocs", "unit": "count", "value": 0, "source": "t"},
                    {"name": "cpu_total_ms", "unit": "ms", "stats": bench.stats([0.9, 1.0, 1.1]), "source": "t"},
                ],
            },
            {
                "id": "B-R2D-UI",
                "subject": {"program": "bench-gallery-ui"},
                "metrics": [
                    {"name": "batches", "unit": "count", "value": 18, "source": "t"},
                    {"name": "steady_state_heap_allocs", "unit": "count", "value": 0, "source": "t"},
                    {"name": "frame_cpu_ms", "unit": "ms", "stats": bench.stats([1.2, 1.5, 1.8]), "source": "t"},
                ],
            },
            {
                "id": "B-LIST-1M",
                "subject": {"program": "bench-list-1m (fixed)"},
                "metrics": [
                    {"name": "frame_ms", "unit": "ms", "stats": bench.stats([0.2, 0.3, 0.4]), "source": "t"},
                    {"name": "live_heap_mib", "unit": "MiB", "value": 4.2, "source": "t"},
                ],
            },
            {
                "id": "B-LIST-1M",
                "subject": {"program": "bench-list-1m (variable)"},
                "metrics": [
                    {"name": "frame_ms", "unit": "ms", "stats": bench.stats([0.3, 0.4, 0.5]), "source": "t"},
                    {"name": "live_heap_mib", "unit": "MiB", "value": 12.0, "source": "t"},
                ],
            },
            {
                "id": "B-AUDIO-DSP",
                "subject": {"program": "bench-audio-dsp"},
                "metrics": [
                    {"name": "rt_callback_heap_allocs", "unit": "count", "value": 0, "source": "t"},
                    {"name": "callback_cpu_pct", "unit": "%", "stats": bench.stats([2.5, 3.0, 3.5]), "source": "t"},
                ],
            },
            {
                "id": "B-G2D-RHYTHM",
                "subject": {"program": "bench-g2d-rhythm"},
                "metrics": [
                    {"name": "steady_state_heap_allocs", "unit": "count", "value": 0, "source": "t"},
                    {"name": "frame_cpu_ms", "unit": "ms", "stats": bench.stats([0.2, 0.25, 0.3]), "source": "t"},
                ],
            },
            {
                "id": "B-MEDIA-VIDEO",
                "subject": {"program": "bench-media-video"},
                "metrics": [
                    {"name": "first_frame_ms", "unit": "ms", "stats": bench.stats([1.0, 1.1, 1.2]), "source": "t"},
                    {"name": "exact_seek_ms", "unit": "ms", "stats": bench.stats([2.0, 2.5, 3.0]), "source": "t"},
                    {"name": "av_sync_deterministic_residual_ms", "unit": "ms", "stats": bench.stats([0.0, 0.1, 0.2]), "source": "t"},
                ],
            },
            {
                "id": "B-SIZE",
                "subject": {"program": "hello-quad"},
                "metrics": [{"name": "file_bytes", "unit": "bytes", "value": 1800000, "source": "t"}],
            },
            {
                "id": "B-MEM",
                "subject": {"program": "hello-quad"},
                "metrics": [{"name": "framework_increment_mib", "unit": "MiB", "value": 6.5, "source": "t"}],
            },
            {
                "id": "B-IDLE",
                "subject": {"program": "hello-quad"},
                "metrics": [
                    {"name": "cpu_percent_one_core", "unit": "%", "value": 0.02, "source": "t"},
                    {"name": "app_loop_wakeups_whole_run", "unit": "count", "value": 1, "source": "t"},
                ],
            },
        ]
        return rep

    def test_thresholds_cover_all_g06_suites(self):
        expected = {
            "B-LSP-INC", "B-START", "B-LAYOUT-PARSE", "B-R2D-UI", "B-LIST-1M",
            "B-AUDIO-DSP", "B-G2D-RHYTHM", "B-MEDIA-VIDEO", "B-SIZE", "B-MEM", "B-IDLE",
        }
        covered = {r["suite_id"] for r in self.thresholds["rules"]}
        self.assertTrue(expected.issubset(covered), f"missing suites: {expected - covered}")

    def test_release_and_ci_pass_on_clean_report(self):
        rep = self._full_passing_report(quick=False)
        v_rel = check_regression.evaluate(rep, self.thresholds, profile="release", require_all=True)
        self.assertTrue(v_rel["passed"], v_rel["reasons"])
        self.assertEqual(v_rel["failed"], 0)
        self.assertEqual(v_rel["skipped"], 0)
        v_ci = check_regression.evaluate(rep, self.thresholds, profile="ci", require_all=True)
        self.assertTrue(v_ci["passed"], v_ci["reasons"])

    def test_quick_report_rejected_for_release_allowed_for_ci(self):
        rep = self._full_passing_report(quick=True)
        v_rel = check_regression.evaluate(rep, self.thresholds, profile="release")
        self.assertFalse(v_rel["passed"])
        self.assertTrue(any("quick-mode" in r for r in v_rel["reasons"]))
        v_ci = check_regression.evaluate(rep, self.thresholds, profile="ci")
        self.assertTrue(v_ci["passed"])

    def test_profile_separation_and_regressions(self):
        rep = self._full_passing_report(quick=False)
        # B-LSP-INC P95 = 25 ms: fails strict release (<= 20 ms) but passes loose CI (<= 60 ms).
        rep["suites"][0]["metrics"][0]["stats"] = bench.stats([24.0, 25.0, 26.0])
        v_rel = check_regression.evaluate(rep, self.thresholds, profile="release")
        self.assertFalse(v_rel["passed"])
        self.assertTrue(any("B-LSP-INC.incremental_diag_p95" in r for r in v_rel["reasons"]))
        v_ci = check_regression.evaluate(rep, self.thresholds, profile="ci")
        self.assertTrue(v_ci["passed"])

        # Real-time audio heap allocation must fail BOTH release and CI.
        rep2 = self._full_passing_report(quick=False)
        for s in rep2["suites"]:
            if s["id"] == "B-AUDIO-DSP":
                s["metrics"][0]["value"] = 1
        self.assertFalse(check_regression.evaluate(rep2, self.thresholds, profile="release")["passed"])
        self.assertFalse(check_regression.evaluate(rep2, self.thresholds, profile="ci")["passed"])

    def test_baseline_relative_regression_and_interference_warning(self):
        base = self._full_passing_report(quick=False)
        cand = self._full_passing_report(quick=False)
        # Still under 20 ms absolute, but regressed +100% vs 4 ms baseline -> caught by --baseline!
        cand["suites"][0]["metrics"][0]["stats"] = bench.stats([8.0, 8.2, 8.4])
        cand["suites"][0]["metrics"][0]["note"] = "ENV WARNING: half-split median drift +30%"
        verdict = check_regression.evaluate(
            cand, self.thresholds, profile="release", baseline=base, max_regression_pct=25.0
        )
        self.assertFalse(verdict["passed"])
        self.assertTrue(any("regressed +" in r for r in verdict["reasons"]))
        self.assertEqual(len(verdict["interference_warnings"]), 1)
        summary = check_regression.format_summary(verdict)
        self.assertIn("Environment interference warnings:", summary)
        self.assertIn("FAIL", summary)

    def test_regression_gate_15_tools_hardening(self):
        # 15-tools.md #12: bool/NaN rejected, unknown op raises, zero-baseline regression caught, strict schema fails when missing.
        self.assertIsNone(check_regression.extract_numeric({"value": True}, "value"))
        self.assertIsNone(check_regression.extract_numeric({"value": float("nan")}, "value"))
        self.assertIsNone(check_regression.extract_numeric({"value": float("inf")}, "value"))

        report = {
            "schema_version": 1,
            "generator": {"tool": "tools/bench/bench.py", "quick": False},
            "suites": [
                {"id": "B-MEM", "subject": {"program": "hello-quad"},
                 "metrics": [{"name": "allocs", "value": 100}]},
            ],
        }
        baseline = {
            "schema_version": 1,
            "generator": {"tool": "tools/bench/bench.py", "quick": False},
            "suites": [
                {"id": "B-MEM", "subject": {"program": "hello-quad"},
                 "metrics": [{"name": "allocs", "value": 0}]},
            ],
        }
        bad_op_thresh = {"rules": [{"id": "R1", "suite_id": "B-MEM", "metric": "allocs", "stat": "value",
                                    "op": "<", "release_limit": 200, "ci_limit": 200}]}
        with self.assertRaises(check_regression.RegressionGateError):
            check_regression.evaluate(report, bad_op_thresh, profile="release", validate_schema=False)

        zero_base_thresh = {"rules": [{"id": "R1", "suite_id": "B-MEM", "metric": "allocs", "stat": "value",
                                       "op": "<=", "release_limit": 200, "ci_limit": 200}]}
        verdict = check_regression.evaluate(report, zero_base_thresh, profile="release", baseline=baseline, validate_schema=False)
        self.assertFalse(verdict["passed"])
        self.assertTrue(any("zero baseline" in r for r in verdict["reasons"]), verdict["reasons"])

    def test_bench_rejects_unknown_suites(self):
        # 15-tools.md #13: unknown --suites must fail non-zero.
        with tempfile.TemporaryDirectory() as td:
            rc = bench.main(["--build-dir", td, "--out", td, "--suites", "nonexistent_suite"])
            self.assertNotEqual(rc, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
