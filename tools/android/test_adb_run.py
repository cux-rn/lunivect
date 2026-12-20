#!/usr/bin/env python3
"""Self-test for tools/android/adb_run.py against a fake adb (no device, no network): what is
pushed where, which environment reaches the device, per-process run directory isolation, atomic
shared-asset publishing, CMake <-> adb_run.py fixed path consistency, and exit status parsing.

Run: python tools/android/test_adb_run.py      (CI runs it in the "Repository checks" job)
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import os
import pathlib
import re
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import adb_run  # noqa: E402

D = adb_run.DEVICE_DIR
A = adb_run.ASSETS_DIR
R = adb_run.RUNS_DIR
REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]


class FakeAdb:
    """Stands in for adb_run.adb and adb_run.stream and records every call."""

    def __init__(self, abis="arm64-v8a,armeabi-v7a", state="device", exit_code=0, device_out=True, stored_dirs=None):
        self.abis, self.state, self.exit_code, self.device_out = abis, state, exit_code, device_out
        self.stored_dirs = set(stored_dirs or ())
        self.calls, self.commands = [], []

    def adb(self, *args, check=True):
        self.calls.append(args)
        if args[0] == "get-state":
            return self.state + "\n"
        if args[:3] == ("shell", "getprop", "ro.product.cpu.abilist"):
            return self.abis + "\n"
        if args[0] == "shell" and len(args) == 2 and args[1].startswith("test -d "):
            m = re.match(r"test -d (?:'([^']+)'|(\S+)) && echo yes$", args[1])
            path = (m.group(1) or m.group(2)) if m else ""
            if path.endswith("/golden-out"):
                return "yes\n" if self.device_out else ""
            return "yes\n" if path in self.stored_dirs else ""
        if args[0] == "shell" and len(args) == 2 and "mv " in args[1] and ".store/" in args[1]:
            m = re.search(r"if \[ ! -d (?:'([^']+)'|(\S+)) \]", args[1])
            if m:
                self.stored_dirs.add(m.group(1) or m.group(2))
            return ""
        if args[0] == "pull":
            out = pathlib.Path(args[2]) / "golden-out" / "vulkan"
            out.mkdir(parents=True)
            (out / "clear-actual.png").write_bytes(b"png")
        return ""

    def stream(self, command):
        self.commands.append(command)
        return self.exit_code

    def pushes(self):
        return [c[2:] for c in self.calls if c[:2] == ("push", "--sync")]

    def shell_cmds(self):
        return [c[1:] for c in self.calls if c and c[0] == "shell"]


class AdbRunTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)
        self.exe = self.root / "lnv_gpu_tests"
        self.exe.write_bytes(b"\x7fELF")

    def tearDown(self):
        self.tmp.cleanup()

    def run_with(self, fake, args, env, run_id="1001-deadbeef"):
        out, err = io.StringIO(), io.StringIO()
        patches = [
            mock.patch.object(adb_run, "adb", fake.adb),
            mock.patch.object(adb_run, "stream", fake.stream),
            mock.patch.dict(os.environ, env, clear=True),
        ]
        if run_id is not None:
            patches.append(mock.patch.object(adb_run, "make_run_id", return_value=run_id))
        with contextlib.ExitStack() as stack:
            for p in patches:
                stack.enter_context(p)
            stack.enter_context(contextlib.redirect_stdout(out))
            stack.enter_context(contextlib.redirect_stderr(err))
            code = adb_run.main(["adb_run.py", str(self.exe), *args])
        return code, out.getvalue() + err.getvalue()

    def test_pushes_runs_and_returns_the_device_exit_code(self):
        fake = FakeAdb(exit_code=3)
        run_dir = f"{R}/1001-deadbeef"
        code, _ = self.run_with(fake, ["gpu.vulkan."], {"LNV_TEST_VK_HARDWARE": "1", "PATH": "/host/bin", "HOME": "/h"})
        self.assertEqual(code, 3)
        self.assertIn((str(self.exe), f"{run_dir}/lnv_gpu_tests"), fake.pushes())
        self.assertIn(("shell", "chmod", "755", f"{run_dir}/lnv_gpu_tests"), fake.calls)
        self.assertIn(("shell", "rm", "-rf", run_dir), fake.calls)
        (command,) = fake.commands
        self.assertTrue(command.startswith(f"cd {run_dir} && "), command)
        self.assertIn("LNV_TEST_VK_HARDWARE=1 ./lnv_gpu_tests gpu.vulkan.", command)
        self.assertNotIn("PATH=", command)       # only non-path LNV_* variables reach the device
        self.assertNotIn("HOME=", command)
        self.assertTrue(command.endswith("; echo __LNV_EXIT__=$?"), command)

    def test_golden_directories_are_synced_without_forwarding_and_output_copied_back(self):
        ref = self.root / "golden" / "ref"
        (ref / "vulkan").mkdir(parents=True)
        (ref / "vulkan" / "clear.png").write_bytes(b"PNG")
        out = self.root / "golden-out"
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        code, log = self.run_with(
            fake,
            ["golden.vulkan."],
            {"LNV_GOLDEN_REF_DIR": str(ref), "LNV_GOLDEN_OUT_DIR": str(out), "LNV_GOLDEN_HARDWARE": "1"},
        )
        self.assertEqual(code, 0, log)
        self.assertIn((str(ref), f"{run_dir}/stage/golden_ref/"), fake.pushes())
        self.assertTrue(any("ln -sfn" in c[0] and f"{A}/golden_ref" in c[0] for c in fake.shell_cmds() if len(c) == 1))
        (command,) = fake.commands
        self.assertIn("LNV_GOLDEN_HARDWARE=1", command)
        # Path env vars must NOT be forwarded to the on-device test executable.
        self.assertNotIn("LNV_GOLDEN_REF_DIR=", command)
        self.assertNotIn("LNV_GOLDEN_OUT_DIR=", command)
        self.assertNotIn(str(ref), command)
        self.assertNotIn(str(out), command)
        self.assertIn(("pull", f"{run_dir}/golden-out", mock.ANY), fake.calls)
        self.assertEqual((out / "vulkan" / "clear-actual.png").read_bytes(), b"png")
        self.assertIn(("shell", "rm", "-rf", run_dir), fake.calls)

    def test_file_arguments_are_pushed_and_replaced(self):
        corpus = self.root / "seed"
        corpus.write_bytes(b"abc")
        other = self.root / "seed2"
        other.write_bytes(b"def")
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        self.run_with(fake, ["--flag", str(corpus), "name.", str(other)], {})
        self.assertIn((str(corpus), f"{run_dir}/args/1_seed"), fake.pushes())
        self.assertIn((str(other), f"{run_dir}/args/3_seed2"), fake.pushes())
        self.assertEqual(fake.calls.count(("shell", "mkdir", "-p", f"{run_dir}/args")), 1)
        (command,) = fake.commands
        self.assertIn(f"./lnv_gpu_tests --flag {run_dir}/args/1_seed name. {run_dir}/args/3_seed2", command)

    def test_directory_arguments_are_pushed_and_replaced(self):
        cdir = self.root / "corpus" / "utf8"
        cdir.mkdir(parents=True)
        (cdir / "seed1").write_bytes(b"hello")
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        code, log = self.run_with(fake, [str(cdir)], {})
        self.assertEqual(code, 0, log)
        self.assertIn(("shell", "mkdir", "-p", f"{run_dir}/args/0"), fake.calls)
        self.assertIn((str(cdir), f"{run_dir}/args/0/"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"./lnv_gpu_tests {run_dir}/args/0/utf8", command)
        self.assertNotIn(str(cdir), command)

    def test_fixture_dirs_and_font_files_are_synced_without_forwarding(self):
        fixtures = self.root / "media" / "fixtures"
        fixtures.mkdir(parents=True)
        (fixtures / "clip.mp4").write_bytes(b"MP4")
        demo = self.root / "layout-demo"
        demo.mkdir(parents=True)
        (demo / "main.lnvl").write_bytes(b"Root {}")
        font = self.root / "IBMPlexSans-Regular.ttf"
        font.write_bytes(b"TTF")
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        code, log = self.run_with(
            fake,
            [],
            {
                "LNV_MEDIA_FIXTURES_DIR": str(fixtures),
                "LNV_LAYOUT_DEMO_DIR": str(demo),
                "LNV_GOLDEN_FONT_PATH": str(font),
                "LNV_LAYOUT_TEST_FONT_PATH": str(font),
                "LNV_BENCH_FONT_PATH": str(font),
            },
        )
        self.assertEqual(code, 0, log)
        self.assertIn((str(fixtures), f"{run_dir}/stage/media_fixtures/"), fake.pushes())
        self.assertIn((str(demo), f"{run_dir}/stage/layout_demo/"), fake.pushes())
        # Same host font file pushed once even when referenced by all three font env vars,
        # staged inside run_dir and atomically mv -f into assets/fonts/.
        font_pushes = [p for p in fake.pushes() if p[0] == str(font)]
        self.assertEqual(len(font_pushes), 1)
        staged_font = font_pushes[0][1]
        self.assertTrue(staged_font.startswith(f"{run_dir}/stage_files/"), staged_font)
        self.assertIn(("shell", "mv", "-f", staged_font, f"{A}/fonts/IBMPlexSans-Regular.ttf"), fake.calls)
        (command,) = fake.commands
        for var in (
            "LNV_MEDIA_FIXTURES_DIR",
            "LNV_LAYOUT_DEMO_DIR",
            "LNV_GOLDEN_FONT_PATH",
            "LNV_LAYOUT_TEST_FONT_PATH",
            "LNV_BENCH_FONT_PATH",
        ):
            self.assertNotIn(f"{var}=", command)
        self.assertNotIn(str(fixtures), command)
        self.assertNotIn(str(demo), command)
        self.assertNotIn(str(font), command)

    def test_image_test_data_is_synced_and_forwarded(self):
        img_data = self.root / "image" / "data"
        img_data.mkdir(parents=True)
        (img_data / "sample.png").write_bytes(b"PNG")
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        code, log = self.run_with(fake, ["image."], {"LNV_IMAGE_TEST_DATA": str(img_data)})
        self.assertEqual(code, 0, log)
        self.assertIn((str(img_data), f"{run_dir}/stage/image_data/"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"LNV_IMAGE_TEST_DATA={A}/image_data", command)
        self.assertNotIn(str(img_data), command)

    def test_shared_libraries_are_pushed_and_found(self):
        lib = self.root / "liblunivect.so"
        lib.write_bytes(b"\x7fELF")
        fake = FakeAdb()
        run_dir = f"{R}/1001-deadbeef"
        self.run_with(fake, [], {"LNV_ANDROID_LIBS": str(lib)})
        self.assertIn((str(lib), f"{run_dir}/lib/liblunivect.so"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"LD_LIBRARY_PATH={run_dir}/lib ./lnv_gpu_tests", command)
        self.assertNotIn("LNV_ANDROID_LIBS", command)

    def test_per_process_run_dir_isolation_and_store_reuse(self):
        corpus = self.root / "seed"
        corpus.write_bytes(b"abc")
        lib = self.root / "liblunivect.so"
        lib.write_bytes(b"\x7fELF")
        fixtures = self.root / "media" / "fixtures"
        fixtures.mkdir(parents=True)
        (fixtures / "clip.mp4").write_bytes(b"MP4")
        out1 = self.root / "out1"
        out2 = self.root / "out2"

        fake1 = FakeAdb(exit_code=0)
        code1, log1 = self.run_with(
            fake1,
            [str(corpus)],
            {
                "LNV_ANDROID_LIBS": str(lib),
                "LNV_MEDIA_FIXTURES_DIR": str(fixtures),
                "LNV_GOLDEN_OUT_DIR": str(out1),
            },
            run_id=None,
        )
        self.assertEqual(code1, 0, log1)

        # Second invocation shares the device store created by the first, but uses its own run_dir.
        fake2 = FakeAdb(exit_code=1, stored_dirs=fake1.stored_dirs)
        code2, log2 = self.run_with(
            fake2,
            [str(corpus)],
            {
                "LNV_ANDROID_LIBS": str(lib),
                "LNV_MEDIA_FIXTURES_DIR": str(fixtures),
                "LNV_GOLDEN_OUT_DIR": str(out2),
            },
            run_id=None,
        )
        self.assertEqual(code2, 1, log2)

        m1 = re.match(rf"^cd ({re.escape(R)}/[^ ]+) && ", fake1.commands[0])
        m2 = re.match(rf"^cd ({re.escape(R)}/[^ ]+) && ", fake2.commands[0])
        self.assertIsNotNone(m1, fake1.commands[0])
        self.assertIsNotNone(m2, fake2.commands[0])
        run_dir_1, run_dir_2 = m1.group(1), m2.group(1)
        self.assertNotEqual(run_dir_1, run_dir_2)

        # Executable, libs, args, and golden-out are isolated per invocation and cleaned up on exit.
        self.assertIn((str(self.exe), f"{run_dir_1}/lnv_gpu_tests"), fake1.pushes())
        self.assertIn((str(self.exe), f"{run_dir_2}/lnv_gpu_tests"), fake2.pushes())
        self.assertIn((str(lib), f"{run_dir_1}/lib/liblunivect.so"), fake1.pushes())
        self.assertIn((str(lib), f"{run_dir_2}/lib/liblunivect.so"), fake2.pushes())
        self.assertIn((str(corpus), f"{run_dir_1}/args/0_seed"), fake1.pushes())
        self.assertIn((str(corpus), f"{run_dir_2}/args/0_seed"), fake2.pushes())
        self.assertIn(("shell", "rm", "-rf", run_dir_1), fake1.calls)
        self.assertIn(("shell", "rm", "-rf", run_dir_2), fake2.calls)
        # Neither process deletes the other's run_dir or the shared root DEVICE_DIR.
        self.assertNotIn(("shell", "rm", "-rf", run_dir_2), fake1.calls)
        self.assertNotIn(("shell", "rm", "-rf", run_dir_1), fake2.calls)
        self.assertNotIn(("shell", "rm", "-rf", f"{D}/args"), fake1.calls)
        self.assertNotIn(("shell", "rm", "-rf", f"{D}/golden-out"), fake1.calls)
        # Second run reuses the already-populated content-addressed store without re-pushing fixtures.
        self.assertEqual([p for p in fake2.pushes() if p[0] == str(fixtures)], [])

    def test_fixed_asset_paths_match_cmake_android_definitions(self):
        cmake_files = [
            REPO_ROOT / "tests" / "CMakeLists.txt",
            REPO_ROOT / "benchmarks" / "CMakeLists.txt",
        ]
        cmake_paths = {}
        cmake_defs = {}
        set_re = re.compile(r'set\(\s*LNV_ANDROID_([A-Z0-9_]+)\s+"([^"]+)"\s*\)')
        def_re = re.compile(r'LNV_([A-Z0-9_]+)="\$\{LNV_ANDROID_([A-Z0-9_]+)\}"')

        for path in cmake_files:
            text = path.read_text(encoding="utf-8")
            for m in set_re.finditer(text):
                name, val = f"LNV_{m.group(1)}", m.group(2)
                if name in cmake_paths:
                    self.assertEqual(cmake_paths[name], val, f"conflicting CMake Android path for {name}")
                cmake_paths[name] = val
            for m in def_re.finditer(text):
                macro, var = f"LNV_{m.group(1)}", f"LNV_{m.group(2)}"
                self.assertEqual(macro, var, f"mismatched compile definition in {path}: {m.group(0)}")
                cmake_defs[macro] = var

        expected = {}
        expected.update(adb_run.FIXED_ASSET_DIRS)
        expected.update(adb_run.FIXED_ASSET_FILES)
        expected["LNV_GOLDEN_OUT_DIR"] = adb_run.GOLDEN_OUT_REL

        self.assertEqual(
            cmake_paths,
            expected,
            "Android compile-time asset paths in CMakeLists.txt drifted from tools/android/adb_run.py",
        )
        self.assertEqual(
            set(cmake_defs),
            set(expected),
            "Every LNV_ANDROID_* path variable in CMake must be wired into target_compile_definitions",
        )

    def test_values_are_shell_quoted(self):
        fake = FakeAdb()
        self.run_with(fake, ["a b"], {"LNV_X": "it's here"})
        (command,) = fake.commands
        self.assertIn("LNV_X='it'\"'\"'s here'", command)
        self.assertIn("./lnv_gpu_tests 'a b'", command)

    def test_device_without_arm64_is_refused(self):
        fake = FakeAdb(abis="x86_64,x86")
        code, log = self.run_with(fake, [], {})
        self.assertEqual(code, 1)
        self.assertIn("arm64-v8a", log)
        self.assertEqual(fake.commands, [])

    def test_no_device_is_reported(self):
        fake = FakeAdb(state="")
        code, log = self.run_with(fake, [], {})
        self.assertEqual(code, 1)
        self.assertIn("no Android device", log)

    def test_relay_strips_the_marker_and_returns_its_status(self):
        out = io.BytesIO()
        code = adb_run.relay([b"line 1\r\n", b"line 2\n", b"__LNV_EXIT__=7\n"], out)
        self.assertEqual(code, 7)
        self.assertEqual(out.getvalue(), b"line 1\nline 2\n")
        self.assertIsNone(adb_run.relay([b"no marker\n"], io.BytesIO()))


if __name__ == "__main__":
    unittest.main(verbosity=1)
