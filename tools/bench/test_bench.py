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


if __name__ == "__main__":
    unittest.main(verbosity=2)
