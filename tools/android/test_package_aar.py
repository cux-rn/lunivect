#!/usr/bin/env python3
"""Unit tests for tools/android/package_aar.py (RFC-0025 §10.1 item 6)."""
import io
import json
import pathlib
import struct
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402
import package_aar as pkg  # noqa: E402

REQUIRED_CLASSES = (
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
                    notices_path=notices,
                    out_aar=root / "bad.aar",
                )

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
            "LnvAudioFocus.java",
            "LnvBackHelper.java",
            "LnvClipProvider.java",
            "LnvMediaPlaybackService.java",
            "LnvMediaSession.java",
            "LnvSystem.java",
        ):
            self.assertIn(expected, names)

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


if __name__ == "__main__":
    unittest.main()
