#!/usr/bin/env python3
"""Verify 16 KB ELF PT_LOAD page alignment (and APK zip offset alignment) for Android artifacts.

RFC-0025 §10.1 gate: checks arm64-v8a and x86_64 native .so files inside .so / .aar / .apk inputs.
Zero external dependencies (pure Python ELF64 parser + zipfile).
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import struct
import sys
import zipfile

PAGE_SIZE_16K = 16384
PT_LOAD = 1
SUPPORTED_ABIS = ("arm64-v8a", "x86_64")


def check_elf_bytes(data: bytes, label: str) -> list[str]:
    errs: list[str] = []
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return [f"{label}: not a valid ELF file"]
    ei_class = data[4]
    ei_data = data[5]
    if ei_class != 2:
        return [f"{label}: expected ELF64, got class {ei_class}"]
    endian = "<" if ei_data == 1 else ">" if ei_data == 2 else None
    if endian is None:
        return [f"{label}: invalid ELF endianness {ei_data}"]
    e_phoff = struct.unpack_from(f"{endian}Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from(f"{endian}HH", data, 54)
    if e_phentsize < 56 or e_phoff + e_phentsize * e_phnum > len(data):
        return [f"{label}: truncated ELF program header table"]
    loads = 0
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from(f"{endian}I", data, off)[0]
        if p_type != PT_LOAD:
            continue
        loads += 1
        p_align = struct.unpack_from(f"{endian}Q", data, off + 48)[0]
        if p_align < PAGE_SIZE_16K or (p_align % PAGE_SIZE_16K) != 0:
            errs.append(f"{label}: PT_LOAD[{i}] p_align={p_align} is not a multiple of {PAGE_SIZE_16K}")
    if loads == 0:
        errs.append(f"{label}: contains no PT_LOAD segments")
    return errs


def _apk_local_data_offset(fp, info: zipfile.ZipInfo) -> int:
    fp.seek(info.header_offset)
    hdr = fp.read(30)
    if len(hdr) < 30 or hdr[:4] != b"PK\x03\x04":
        raise ValueError(f"bad local file header for {info.filename}")
    name_len, extra_len = struct.unpack_from("<HH", hdr, 26)
    return info.header_offset + 30 + name_len + extra_len


def check_path(path: pathlib.Path, require_abis: tuple[str, ...] = ()) -> tuple[int, list[str]]:
    errs: list[str] = []
    checked = 0
    suffix = path.suffix.lower()
    if suffix == ".so":
        checked += 1
        errs.extend(check_elf_bytes(path.read_bytes(), str(path)))
        return checked, errs
    if suffix not in (".apk", ".aar"):
        return 0, [f"{path}: unsupported artifact type (expected .so, .aar, or .apk)"]
    found_abis: set[str] = set()
    with path.open("rb") as fp, zipfile.ZipFile(fp) as zf:
        for info in zf.infolist():
            name = info.filename
            if not name.endswith(".so"):
                continue
            parts = name.split("/")
            abi = None
            if suffix == ".apk" and len(parts) >= 3 and parts[0] == "lib":
                abi = parts[1]
            elif suffix == ".aar" and len(parts) >= 3 and parts[0] == "jni":
                abi = parts[1]
            if abi is not None:
                found_abis.add(abi)
                if abi not in SUPPORTED_ABIS:
                    continue
            checked += 1
            data = zf.read(name)
            errs.extend(check_elf_bytes(data, f"{path}:{name}"))
            if suffix == ".apk" and info.compress_type == zipfile.ZIP_STORED:
                data_off = _apk_local_data_offset(fp, info)
                if (data_off % PAGE_SIZE_16K) != 0:
                    errs.append(
                        f"{path}:{name}: uncompressed zip data offset {data_off} "
                        f"is not aligned to {PAGE_SIZE_16K}"
                    )
    for abi in require_abis:
        if abi not in found_abis:
            errs.append(f"{path}: missing required ABI '{abi}'")
    if checked == 0:
        errs.append(f"{path}: no arm64-v8a/x86_64 native .so entries found")
    return checked, errs


def main() -> int:
    ap = argparse.ArgumentParser(description="Check Android 16 KB ELF & APK alignment.")
    ap.add_argument("artifacts", nargs="+", type=pathlib.Path)
    ap.add_argument("--require-abi", action="append", default=[], dest="require_abis")
    args = ap.parse_args()
    total_checked = 0
    all_errs: list[str] = []
    for p in args.artifacts:
        if not p.exists():
            all_errs.append(f"{p}: does not exist")
            continue
        n, errs = check_path(p, tuple(args.require_abis))
        total_checked += n
        all_errs.extend(errs)
    if all_errs:
        for e in all_errs:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1
    print(f"PASS: 16 KB alignment verified ({total_checked} ELF image(s))")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
