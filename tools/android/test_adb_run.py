#!/usr/bin/env python3
"""Self-test for tools/android/adb_run.py against a fake adb (no device, no network): what is
pushed where, which environment reaches the device, how arguments and Golden directories are
translated, and how the exit status is read.

Run: python tools/android/test_adb_run.py      (CI runs it in the "Repository checks" job)
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import os
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import adb_run  # noqa: E402

D = adb_run.DEVICE_DIR


class FakeAdb:
    """Stands in for adb_run.adb and adb_run.stream and records every call."""

    def __init__(self, abis="arm64-v8a,armeabi-v7a", state="device", exit_code=0, device_out=True):
        self.abis, self.state, self.exit_code, self.device_out = abis, state, exit_code, device_out
        self.calls, self.commands = [], []

    def adb(self, *args, check=True):
        self.calls.append(args)
        if args[0] == "get-state":
            return self.state + "\n"
        if args[:3] == ("shell", "getprop", "ro.product.cpu.abilist"):
            return self.abis + "\n"
        if args[0] == "shell" and len(args) == 2 and args[1].startswith("test -d"):
            return "yes\n" if self.device_out else ""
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


class AdbRunTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)
        self.exe = self.root / "lnv_gpu_tests"
        self.exe.write_bytes(b"\x7fELF")

    def tearDown(self):
        self.tmp.cleanup()

    def run_with(self, fake, args, env):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(adb_run, "adb", fake.adb), mock.patch.object(adb_run, "stream", fake.stream), \
                mock.patch.dict(os.environ, env, clear=True), contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = adb_run.main(["adb_run.py", str(self.exe), *args])
        return code, out.getvalue() + err.getvalue()

    def test_pushes_runs_and_returns_the_device_exit_code(self):
        fake = FakeAdb(exit_code=3)
        code, _ = self.run_with(fake, ["gpu.vulkan."], {"LNV_TEST_VK_HARDWARE": "1", "PATH": "/host/bin", "HOME": "/h"})
        self.assertEqual(code, 3)
        self.assertIn((str(self.exe), f"{D}/lnv_gpu_tests"), fake.pushes())
        self.assertIn(("shell", "chmod", "755", f"{D}/lnv_gpu_tests"), fake.calls)
        (command,) = fake.commands
        self.assertTrue(command.startswith(f"cd {D} && "), command)
        self.assertIn("LNV_TEST_VK_HARDWARE=1 ./lnv_gpu_tests gpu.vulkan.", command)
        self.assertNotIn("PATH=", command)       # only LNV_* variables reach the device
        self.assertNotIn("HOME=", command)
        self.assertTrue(command.endswith("; echo __LNV_EXIT__=$?"), command)

    def test_golden_directories_are_translated_and_output_copied_back(self):
        ref = self.root / "golden" / "ref"
        (ref / "vulkan").mkdir(parents=True)
        out = self.root / "golden-out"
        fake = FakeAdb()
        code, log = self.run_with(fake, ["golden.vulkan."],
                                  {"LNV_GOLDEN_REF_DIR": str(ref), "LNV_GOLDEN_OUT_DIR": str(out), "LNV_GOLDEN_HARDWARE": "1"})
        self.assertEqual(code, 0, log)
        self.assertIn((str(ref), f"{D}/golden/"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"LNV_GOLDEN_REF_DIR={D}/golden/ref", command)
        self.assertIn(f"LNV_GOLDEN_OUT_DIR={D}/golden-out", command)
        self.assertNotIn(str(ref), command)      # host paths never reach the device
        self.assertIn(("shell", "rm", "-rf", f"{D}/golden-out"), fake.calls)
        self.assertEqual((out / "vulkan" / "clear-actual.png").read_bytes(), b"png")

    def test_file_arguments_are_pushed_and_replaced(self):
        corpus = self.root / "seed"
        corpus.write_bytes(b"abc")
        other = self.root / "seed2"
        other.write_bytes(b"def")
        fake = FakeAdb()
        self.run_with(fake, ["--flag", str(corpus), "name.", str(other)], {})
        self.assertIn((str(corpus), f"{D}/args/1_seed"), fake.pushes())
        self.assertIn((str(other), f"{D}/args/3_seed2"), fake.pushes())
        self.assertEqual(fake.calls.count(("shell", "mkdir", "-p", f"{D}/args")), 1)
        (command,) = fake.commands
        self.assertIn(f"./lnv_gpu_tests --flag {D}/args/1_seed name. {D}/args/3_seed2", command)

    def test_directory_arguments_are_pushed_and_replaced(self):
        cdir = self.root / "corpus" / "utf8"
        cdir.mkdir(parents=True)
        (cdir / "seed1").write_bytes(b"hello")
        fake = FakeAdb()
        code, log = self.run_with(fake, [str(cdir)], {})
        self.assertEqual(code, 0, log)
        self.assertIn(("shell", "mkdir", "-p", f"{D}/args/0"), fake.calls)
        self.assertIn((str(cdir), f"{D}/args/0/"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"./lnv_gpu_tests {D}/args/0/utf8", command)
        self.assertNotIn(str(cdir), command)

    def test_fixture_dirs_and_font_files_are_translated(self):
        fixtures = self.root / "media" / "fixtures"
        fixtures.mkdir(parents=True)
        demo = self.root / "layout-demo"
        demo.mkdir(parents=True)
        font = self.root / "IBMPlexSans-Regular.ttf"
        font.write_bytes(b"TTF")
        fake = FakeAdb()
        code, log = self.run_with(
            fake,
            [],
            {
                "LNV_MEDIA_FIXTURES_DIR": str(fixtures),
                "LNV_LAYOUT_DEMO_DIR": str(demo),
                "LNV_GOLDEN_FONT_PATH": str(font),
                "LNV_LAYOUT_TEST_FONT_PATH": str(font),
            },
        )
        self.assertEqual(code, 0, log)
        self.assertIn((str(fixtures), f"{D}/media-fixtures/"), fake.pushes())
        self.assertIn((str(demo), f"{D}/layout-demo/"), fake.pushes())
        # Same host font file pushed once even when referenced by both font env vars.
        self.assertEqual(fake.pushes().count((str(font), f"{D}/fonts/IBMPlexSans-Regular.ttf")), 1)
        (command,) = fake.commands
        self.assertIn(f"LNV_MEDIA_FIXTURES_DIR={D}/media-fixtures/fixtures", command)
        self.assertIn(f"LNV_LAYOUT_DEMO_DIR={D}/layout-demo/layout-demo", command)
        self.assertIn(f"LNV_GOLDEN_FONT_PATH={D}/fonts/IBMPlexSans-Regular.ttf", command)
        self.assertIn(f"LNV_LAYOUT_TEST_FONT_PATH={D}/fonts/IBMPlexSans-Regular.ttf", command)
        self.assertNotIn(str(fixtures), command)
        self.assertNotIn(str(font), command)

    def test_shared_libraries_are_pushed_and_found(self):
        lib = self.root / "liblunivect.so"
        lib.write_bytes(b"\x7fELF")
        fake = FakeAdb()
        self.run_with(fake, [], {"LNV_ANDROID_LIBS": str(lib)})
        self.assertIn((str(lib), f"{D}/lib/liblunivect.so"), fake.pushes())
        (command,) = fake.commands
        self.assertIn(f"LD_LIBRARY_PATH={D}/lib ./lnv_gpu_tests", command)
        self.assertNotIn("LNV_ANDROID_LIBS", command)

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
