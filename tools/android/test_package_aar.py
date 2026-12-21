#!/usr/bin/env python3
"""Unit tests for tools/android/package_aar.py (RFC-0025 §10.1 item 6)."""
import json
import pathlib
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402
import package_aar as pkg  # noqa: E402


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


class PackageAarTest(unittest.TestCase):
    def test_deterministic_prefab_v2_layout_and_16k_gate(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            arm_so = root / "arm64" / "liblunivect.so"
            x64_so = root / "x86_64" / "liblunivect.so"
            inc_dir = root / "include"
            lnv_dir = inc_dir / "lunivect"
            notices = root / "THIRD_PARTY_NOTICES.txt"
            arm_so.parent.mkdir()
            x64_so.parent.mkdir()
            lnv_dir.mkdir(parents=True)
            arm_so.write_bytes(make_elf64(16384))
            x64_so.write_bytes(make_elf64(16384))
            (lnv_dir / "core.h").write_text("/* stub */\n", encoding="utf-8")
            notices.write_text("MIT\n", encoding="utf-8")

            out1 = root / "a.aar"
            out2 = root / "b.aar"
            pkg.build_aar(
                arm64_so=arm_so,
                x86_64_so=x64_so,
                include_dir=inc_dir,
                notices_path=notices,
                out_aar=out1,
                version="1.0.0",
            )
            pkg.build_aar(
                arm64_so=arm_so,
                x86_64_so=x64_so,
                include_dir=inc_dir,
                notices_path=notices,
                out_aar=out2,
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
                ):
                    self.assertIn(req, names)
                pj = json.loads(zf.read("prefab/prefab.json"))
                self.assertEqual(pj["schema_version"], 2)
                self.assertEqual(pj["name"], "lunivect")
                aj = json.loads(zf.read("prefab/modules/lunivect/libs/android.x86_64/abi.json"))
                self.assertEqual(aj["abi"], "x86_64")
                self.assertEqual(aj["api"], 26)
                self.assertEqual(aj["ndk"], 30)
                self.assertEqual(aj["stl"], "c++_static")
                self.assertFalse(aj["static"])

            n, errs = chk.check_path(out1, ("arm64-v8a", "x86_64"))
            self.assertEqual(n, 4)  # jni/* + prefab/modules/lunivect/libs/*
            self.assertEqual(errs, [])

    def test_rejects_4k_aligned_so(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            arm_so = root / "arm64.so"
            x64_so = root / "x64.so"
            inc_dir = root / "include"
            (inc_dir / "lunivect").mkdir(parents=True)
            (inc_dir / "lunivect" / "core.h").write_text("/* stub */\n", encoding="utf-8")
            notices = root / "NOTICE"
            notices.write_text("MIT\n", encoding="utf-8")
            arm_so.write_bytes(make_elf64(4096))
            x64_so.write_bytes(make_elf64(16384))
            with self.assertRaises(ValueError):
                pkg.build_aar(
                    arm64_so=arm_so,
                    x86_64_so=x64_so,
                    include_dir=inc_dir,
                    notices_path=notices,
                    out_aar=root / "bad.aar",
                )


if __name__ == "__main__":
    unittest.main()
