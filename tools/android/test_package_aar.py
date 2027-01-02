#!/usr/bin/env python3
"""Unit tests for tools/android/package_aar.py (RFC-0025 §10.1 item 6)."""
import io
import json
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402
import package_aar as pkg  # noqa: E402

REQUIRED_CLASSES = (
    "org/lunivect/app/LnvAccessibility.class",
    "org/lunivect/app/LnvActivity.class",
    "org/lunivect/app/LnvFirstFrame.class",
    "com/google/androidgamesdk/GameActivity.class",
    "com/google/androidgamesdk/gametextinput/GameTextInput.class",
    "com/google/androidgamesdk/gametextinput/InputConnection.class",
    "com/google/androidgamesdk/gametextinput/Listener.class",
    "com/google/androidgamesdk/gametextinput/Settings.class",
    "com/google/androidgamesdk/gametextinput/State.class",
    "org/lunivect/audio/LnvAudioFocus.class",
    "org/lunivect/platform/LnvBackHelper.class",
    "org/lunivect/platform/LnvClipProvider.class",
    "org/lunivect/platform/LnvMediaPlaybackService.class",
    "org/lunivect/platform/LnvMediaSession.class",
    "org/lunivect/platform/LnvSystem.class",
)


def make_elf64(p_align: int) -> bytes:
    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2
    ehdr[5] = 1
    struct.pack_into("<Q", ehdr, 32, 64)
    struct.pack_into("<HH", ehdr, 54, 56, 1)
    phdr = bytearray(56)
    struct.pack_into("<I", phdr, 0, chk.PT_LOAD)
    struct.pack_into("<Q", phdr, 48, p_align)
    return bytes(ehdr + phdr)


def make_fake_class(major: int = 55) -> bytes:
    return struct.pack(">IHH", 0xCAFEBABE, 0, major) + b"\x00\x00"


def make_stub_classes_jar() -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as jf:
        jf.writestr("META-INF/MANIFEST.MF", b"Manifest-Version: 1.0\n\n")
        for rel in REQUIRED_CLASSES:
            jf.writestr(rel, make_fake_class(55))
    return buf.getvalue()


class PackageAarTest(unittest.TestCase):
    def test_deterministic_prefab_v2_layout_and_16k_gate(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            arm_so = root / "arm64" / "liblunivect.so"
            x64_so = root / "x86_64" / "liblunivect.so"
            arm_a = root / "arm64" / "liblunivect_android_entry.a"
            x64_a = root / "x86_64" / "liblunivect_android_entry.a"
            inc_dir = root / "include"
            lnv_dir = inc_dir / "lunivect"
            notices = root / "THIRD_PARTY_NOTICES.txt"
            arm_so.parent.mkdir()
            x64_so.parent.mkdir()
            lnv_dir.mkdir(parents=True)
            arm_so.write_bytes(make_elf64(16384))
            x64_so.write_bytes(make_elf64(16384))
            arm_a.write_bytes(b"!<arch>\nstub-arm64")
            x64_a.write_bytes(b"!<arch>\nstub-x86_64")
            (lnv_dir / "core.h").write_text("/* stub */\n", encoding="utf-8")
            notices.write_text("MIT\n", encoding="utf-8")
            jar_bytes = make_stub_classes_jar()

            out1 = root / "a.aar"
            out2 = root / "b.aar"
            for out in (out1, out2):
                pkg.build_aar(
                    arm64_so=arm_so,
                    x86_64_so=x64_so,
                    arm64_entry_a=arm_a,
                    x86_64_entry_a=x64_a,
                    classes_jar_bytes=jar_bytes,
                    include_dir=inc_dir,
                    entry_headers=pkg.agdk_headers(pkg.REPO_ROOT),
                    notices_path=notices,
                    out_aar=out,
                    version="1.0.0",
                )
            self.assertEqual(out1.read_bytes(), out2.read_bytes())

            with zipfile.ZipFile(out1) as zf:
                names = set(zf.namelist())
                for req in (
                    "AndroidManifest.xml",
                    "R.txt",
                    "proguard.txt",
                    "classes.jar",
                    "THIRD_PARTY_NOTICES.txt",
                    "META-INF/THIRD_PARTY_NOTICES.txt",
                    "prefab/prefab.json",
                    "prefab/modules/lunivect/module.json",
                    "prefab/modules/lunivect/include/lunivect/core.h",
                    "jni/arm64-v8a/liblunivect.so",
                    "jni/x86_64/liblunivect.so",
                    "prefab/modules/lunivect/libs/android.arm64-v8a/abi.json",
                    "prefab/modules/lunivect/libs/android.arm64-v8a/liblunivect.so",
                    "prefab/modules/lunivect/libs/android.x86_64/abi.json",
                    "prefab/modules/lunivect/libs/android.x86_64/liblunivect.so",
                    "prefab/modules/lunivect_android_entry/module.json",
                    "prefab/modules/lunivect_android_entry/libs/android.arm64-v8a/abi.json",
                    "prefab/modules/lunivect_android_entry/libs/android.arm64-v8a/liblunivect_android_entry.a",
                    "prefab/modules/lunivect_android_entry/libs/android.x86_64/abi.json",
                    "prefab/modules/lunivect_android_entry/libs/android.x86_64/liblunivect_android_entry.a",
                ):
                    self.assertIn(req, names)

                manifest_xml = zf.read("AndroidManifest.xml").decode("utf-8")
                root_el = ET.fromstring(manifest_xml)
                self.assertEqual(root_el.attrib.get("package"), "org.lunivect.sdk")
                self.assertEqual(list(root_el.iter("activity")), [])

                rules = zf.read("proguard.txt").decode("utf-8")
                for cls in REQUIRED_CLASSES:       # native code asks for them by name: R8 cannot see that
                    package = cls.rsplit("/", 1)[0].replace("/", ".")
                    kept = re.findall(r"^-keep class ([\w.]+)\.\*\* \{ \*; \}$", rules, re.M)
                    self.assertTrue(any((package + ".").startswith(k + ".") for k in kept), cls)

                pj = json.loads(zf.read("prefab/prefab.json"))
                self.assertEqual(pj["schema_version"], 2)
                self.assertEqual(pj["name"], "lunivect")
                aj = json.loads(zf.read("prefab/modules/lunivect/libs/android.x86_64/abi.json"))
                self.assertEqual(aj["abi"], "x86_64")
                self.assertEqual(aj["api"], 26)
                self.assertEqual(aj["ndk"], 30)
                self.assertEqual(aj["stl"], "none")
                self.assertFalse(aj["static"])

                ej = json.loads(zf.read("prefab/modules/lunivect_android_entry/module.json"))
                self.assertEqual(ej["library_name"], "liblunivect_android_entry")
                self.assertIn(":lunivect", ej["export_libraries"])
                for abi in ("arm64-v8a", "x86_64"):
                    eaj = json.loads(
                        zf.read(f"prefab/modules/lunivect_android_entry/libs/android.{abi}/abi.json")
                    )
                    self.assertEqual(eaj["abi"], abi)
                    self.assertEqual(eaj["api"], 26)
                    self.assertEqual(eaj["ndk"], 30)
                    self.assertEqual(eaj["stl"], "c++_static")
                    self.assertTrue(eaj["static"])

                with zipfile.ZipFile(io.BytesIO(zf.read("classes.jar"))) as cjf:
                    cnames = set(cjf.namelist())
                    for cls in REQUIRED_CLASSES:
                        self.assertIn(cls, cnames)
                        pkg.check_class_bytes(cjf.read(cls), cls)

            n, errs = chk.check_path(out1, ("arm64-v8a", "x86_64"))
            self.assertEqual(n, 4)  # jni/* + prefab/modules/lunivect/libs/*
            self.assertEqual(errs, [])

    def test_rejects_4k_aligned_so(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            arm_so = root / "arm64.so"
            x64_so = root / "x64.so"
            arm_a = root / "arm64.a"
            x64_a = root / "x64.a"
            inc_dir = root / "include"
            (inc_dir / "lunivect").mkdir(parents=True)
            (inc_dir / "lunivect" / "core.h").write_text("/* stub */\n", encoding="utf-8")
            notices = root / "NOTICE"
            notices.write_text("MIT\n", encoding="utf-8")
            arm_so.write_bytes(make_elf64(4096))
            x64_so.write_bytes(make_elf64(16384))
            arm_a.write_bytes(b"!<arch>\n")
            x64_a.write_bytes(b"!<arch>\n")
            with self.assertRaises(ValueError):
                pkg.build_aar(
                    arm64_so=arm_so,
                    x86_64_so=x64_so,
                    arm64_entry_a=arm_a,
                    x86_64_entry_a=x64_a,
                    classes_jar_bytes=make_stub_classes_jar(),
                    include_dir=inc_dir,
                    entry_headers=pkg.agdk_headers(pkg.REPO_ROOT),
                    notices_path=notices,
                    out_aar=root / "bad.aar",
                )

    def test_what_a_build_folder_has(self) -> None:
        self.assertRegex(pkg.project_version(pkg.REPO_ROOT), r"^\d+\.\d+\.\d+$")
        with tempfile.TemporaryDirectory() as td:
            folder = pathlib.Path(td)
            with self.assertRaisesRegex(FileNotFoundError, "android-package-arm64"):
                pkg.of_build(folder)
            for name in ("liblunivect.so", "src/platform/liblunivect_android_entry.a", "third_party/liblnv_agdk.a"):
                (folder / name).parent.mkdir(parents=True, exist_ok=True)
                (folder / name).write_bytes(b"x")
            self.assertEqual([p.name for p in pkg.of_build(folder)], ["liblunivect.so", "liblunivect_android_entry.a", "liblnv_agdk.a"])

    def test_merge_static_archives_resolves_relative_paths(self) -> None:
        """Relative archive paths must resolve before llvm-ar runs with cwd inside a temp dir."""
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            rel_dir = root / "sub"
            rel_dir.mkdir()
            arc = rel_dir / "sample.a"
            arc.write_bytes(b"!<arch>\n")
            seen_cmds: list[list[str]] = []

            def fake_run(cmd, cwd=None, capture_output=False, text=False):
                seen_cmds.append(list(cmd))
                if cmd[1] == "x":
                    arc_arg = pathlib.Path(cmd[2])
                    self.assertTrue(arc_arg.is_absolute(), f"expected absolute path, got {cmd[2]}")
                    self.assertTrue(arc_arg.is_file(), f"archive missing at {cmd[2]}")
                    (pathlib.Path(cwd) / "a.o").write_bytes(b"OBJ")
                elif cmd[1] == "rcsD":
                    pathlib.Path(cmd[2]).write_bytes(b"!<arch>\nMERGED")
                return subprocess.CompletedProcess(cmd, 0, "", "")

            old_cwd = pathlib.Path.cwd()
            try:
                os.chdir(root)
                with mock.patch.object(pkg.subprocess, "run", side_effect=fake_run):
                    merged = pkg.merge_static_archives_deterministic(
                        [pathlib.Path("sub/sample.a")], pathlib.Path("/fake/llvm-ar")
                    )
            finally:
                os.chdir(old_cwd)
            self.assertEqual(merged, b"!<arch>\nMERGED")
            self.assertEqual(len(seen_cmds), 2)

    def test_rejects_java_12_bytecode(self) -> None:
        with self.assertRaises(ValueError):
            pkg.check_class_bytes(make_fake_class(56), "TooNew.class")

    def test_default_java_sources_exist(self) -> None:
        sources = pkg.default_java_sources(pkg.REPO_ROOT)
        names = {p.name for p in sources}
        for expected in (
            "GameActivity.java",
            "GameTextInput.java",
            "InputConnection.java",
            "Listener.java",
            "Settings.java",
            "State.java",
            "LnvAccessibility.java",
            "LnvActivity.java",
            "LnvAudioFocus.java",
            "LnvBackHelper.java",
            "LnvClipProvider.java",
            "LnvFirstFrame.java",
            "LnvMediaPlaybackService.java",
            "LnvMediaSession.java",
            "LnvSystem.java",
        ):
            self.assertIn(expected, names)

    def test_what_native_code_asks_for_is_there(self) -> None:
        """A class that the libraries look for by its name, and that is not in the AAR, only shows when that part does nothing."""
        there = {p.relative_to(pkg.REPO_ROOT / "src/platform/android/java").as_posix()[:-5].replace("/", ".")
                 for p in pkg.default_java_sources(pkg.REPO_ROOT) if "src/platform/android/java" in p.as_posix()}
        asked = set()
        for part in ("app", "audio", "core", "media", "platform"):
            for source in (pkg.REPO_ROOT / "src" / part).glob("*.[ch]"):
                asked |= set(re.findall(r'"(org\.lunivect\.\w+\.Lnv\w+)"', source.read_text(encoding="utf-8")))
        self.assertGreaterEqual(len(asked), 4)
        self.assertEqual(asked - there, set())
        self.assertEqual({c.replace(".", "/") + ".class" for c in there} - set(REQUIRED_CLASSES), set())

    def test_r8_leaves_what_native_code_asks_for(self) -> None:
        """GameActivity stops the program if R8 has given the Insets of AndroidX another name: only a program with minifyEnabled shows it."""
        named = set()
        for folder in ("third_party/agdk", "src/app", "src/audio", "src/core", "src/media", "src/platform"):
            for source in (pkg.REPO_ROOT / folder).rglob("*.c*"):
                text = source.read_text(encoding="utf-8")
                named |= {n.replace("/", ".") for n in re.findall(r"\b((?:androidx|com/google|org/lunivect)/[\w/$]+)[;\"]", text)}
        self.assertIn("androidx.core.graphics.Insets", named)
        kept = re.findall(r"^-keep class (\S+) \{ \*; \}$", pkg.CONSUMER_RULES, re.M)
        for name in sorted(named):
            self.assertTrue(any(name == k or (k.endswith(".**") and name.startswith(k[:-2])) for k in kept), name)

    def test_the_headers_of_the_activity_are_whole(self) -> None:
        """Each header of AGDK that is asked for comes along: the program has no other copy."""
        have = pkg.agdk_headers(pkg.REPO_ROOT)
        texts = {name: path.read_text(encoding="utf-8") for name, path in have.items()}
        for path in sorted((pkg.REPO_ROOT / "examples" / "android-app").rglob("main.c")):
            texts[path.parent.as_posix()] = path.read_text(encoding="utf-8")
        for where, text in texts.items():
            for asked in re.findall(r'#include [<"]((?:common|game-activity|game-text-input)/[^>"]+)[>"]', text):
                self.assertIn(asked, have, where)
        self.assertIn("jobject javaGameActivity;", texts["game-activity/GameActivity.h"])

    def test_nothing_typed_is_logged(self) -> None:
        """KI-2287: InputConnection logs the whole text with every edit."""
        text = 'a(); Log.d(TAG,\n  f("x)\\"", \')\') + s); if (b) Log.v(T, s); Log.w(T, "kept"); myLog.d(1); c();\n'
        self.assertEqual(pkg.quiet_java(text), 'a(); \n; if (b) ; Log.w(T, "kept"); my; c();\n'.replace("my;", "myLog.d(1);"))
        with tempfile.TemporaryDirectory() as td:
            before = pkg.default_java_sources(pkg.REPO_ROOT)
            after = pkg.quiet_sources(before, pathlib.Path(td) / "agdk")
            self.assertEqual([p.name for p in before], [p.name for p in after])
            logged = 0
            for was, now in zip(before, after):
                a, b = was.read_text(encoding="utf-8"), now.read_text(encoding="utf-8")
                self.assertEqual(a.count("\n"), b.count("\n"), was.name)
                self.assertNotRegex(b, r"\bLog\.[dv]\(", was.name)
                logged += a.count("Log.d(")
            self.assertGreater(logged, 20)


class GuideTest(unittest.TestCase):
    def test_the_guide_shows_the_examples(self) -> None:
        """What docs/guides/10-android-app.md shows is in examples/android-app, where it is compiled."""
        def flat(text: str) -> str:
            return " ".join(text.split())

        guide = (pkg.REPO_ROOT / "docs/guides/10-android-app.md").read_text(encoding="utf-8")
        folder = pkg.REPO_ROOT / "examples/android-app"
        there = {p.relative_to(folder).as_posix(): p.read_text(encoding="utf-8") for p in folder.rglob("*")
                 if p.suffix in (".c", ".java", ".gradle", ".properties", ".xml", ".txt") and "build" not in p.relative_to(folder).parts[:-1]
                 and ".cxx" not in p.parts}
        there["the AAR"] = pkg._android_manifest("x").decode("utf-8")
        blocks = re.findall(r"^ *```(c|java|groovy|properties|xml|cmake)\n(.*?)^ *```$", guide, re.M | re.S)
        self.assertGreater(len(blocks), 15)
        for language, code in blocks:
            self.assertTrue(any(flat(code) in flat(text) for text in there.values()), f"{language}: {code[:120]}")
        for whole in ("settings.gradle", "build.gradle", "gradle.properties", "hello/build.gradle", "hello/src/main/AndroidManifest.xml",
                      "hello/src/main/cpp/CMakeLists.txt", "hello/src/main/res/values/themes.xml"):
            self.assertIn(there[whole].rstrip(), guide, whole)
        main = there["hello/src/main/cpp/main.c"]
        self.assertIn(main[main.index("#include"):].rstrip(), guide)
        self.assertIn(pkg.CONSUMER_RULES, guide)


if __name__ == "__main__":
    unittest.main()
