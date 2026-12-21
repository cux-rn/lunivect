#!/usr/bin/env python3
"""Unit tests for tools/android/check_16k_alignment.py (RFC-0025 §10.1)."""
import pathlib
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_16k_alignment as chk  # noqa: E402


def make_elf64(p_align: int) -> bytes:
    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2  # ELF64
    ehdr[5] = 1  # little-endian
    struct.pack_into("<Q", ehdr, 32, 64)   # e_phoff
    struct.pack_into("<HH", ehdr, 54, 56, 1)  # e_phentsize, e_phnum
    phdr = bytearray(56)
    struct.pack_into("<I", phdr, 0, chk.PT_LOAD)
    struct.pack_into("<Q", phdr, 48, p_align)
    return bytes(ehdr + phdr)


class Check16kAlignmentTest(unittest.TestCase):
    def test_valid_16k_and_64k_elf(self) -> None:
        self.assertEqual(chk.check_elf_bytes(make_elf64(16384), "ok16"), [])
        self.assertEqual(chk.check_elf_bytes(make_elf64(65536), "ok64"), [])

    def test_rejects_4k_elf(self) -> None:
        errs = chk.check_elf_bytes(make_elf64(4096), "bad4k")
        self.assertTrue(any("4096" in e for e in errs))

    def test_rejects_non_elf_and_truncated(self) -> None:
        self.assertTrue(chk.check_elf_bytes(b"not-elf", "bad"))
        self.assertTrue(chk.check_elf_bytes(make_elf64(16384)[:70], "trunc"))

    def test_apk_uncompressed_offset_check(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            apk = pathlib.Path(td) / "t.apk"
            so = make_elf64(16384)
            with zipfile.ZipFile(apk, "w") as zf:
                zi = zipfile.ZipInfo("lib/arm64-v8a/libfoo.so")
                zi.compress_type = zipfile.ZIP_STORED
                zf.writestr(zi, so)
            _, errs = chk.check_path(apk, ("arm64-v8a",))
            self.assertTrue(any("offset" in e for e in errs))

            # Align data offset using zip extra field padding.
            apk_ok = pathlib.Path(td) / "ok.apk"
            name = b"lib/arm64-v8a/libfoo.so"
            pad = (16384 - (30 + len(name)) % 16384) % 16384
            with zipfile.ZipFile(apk_ok, "w") as zf:
                zi = zipfile.ZipInfo("lib/arm64-v8a/libfoo.so")
                zi.compress_type = zipfile.ZIP_STORED
                zi.extra = b"\x00" * pad
                zf.writestr(zi, so)
            n, errs = chk.check_path(apk_ok, ("arm64-v8a",))
            self.assertEqual(n, 1)
            self.assertEqual(errs, [])


if __name__ == "__main__":
    unittest.main()
