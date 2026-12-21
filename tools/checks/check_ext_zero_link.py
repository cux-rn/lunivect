#!/usr/bin/env python3
"""Verify LNV_ENABLE_EXT=OFF zero-linking & EXT=ON counter-proof (RFC-0023 §12.1, T5-EXT-01).

Checks:
  1. Linker map file (MSVC/lld-link /MAP, GNU ld -Wl,-Map, Apple ld64 -Wl,-map):
     - Default (OFF mode): asserts ZERO object files / symbols from lunivect_ext,
       ext_register.c, or lnv_ext_register_all. Also asserts Core + UI remain linked intact.
     - --expect-present (ON counter-proof): asserts Ext objects and representative
       lnv_ext_* symbols ARE present in the map.
  2. Exported symbol table (optional --binary):
     - Windows PE export directory (pure-Python parser), Linux nm -D, or macOS nm -gU.

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import struct
import subprocess
import sys


FORBIDDEN_EXT_MAP_PATTERNS = [
    r"\blunivect_ext\b",
    r"ext_register\.c",
    r"code_editor_buf",
    r"src[\\/]ext[\\/](?!model_import[\\/])",
    r"(?<![A-Za-z0-9_])_?lnv_ext_",
    r"(?<![A-Za-z0-9_])_?lnv_code_buf_",
]

EXPECTED_EXT_ON_GROUPS = {
    "register": [r"ext_register\.c", r"\b_?lnv_ext_register_all\b"],
}

EXPECTED_BASE_INTACT_PATTERNS = [
    r"\b_?lnv_context_create\b",
    r"\b_?lnv_ui_create\b",
]

EXPECTED_EXT_EXPORTS = [
    "lnv_ext_register_all",
]


def parse_pe_exports(path: pathlib.Path) -> list[str]:
    data = path.read_bytes()
    if len(data) < 0x40 or data[0:2] != b"MZ":
        return []
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return []
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    dd_off = opt_off + (112 if magic == 0x20B else 96)
    if dd_off + 8 > len(data):
        return []
    exp_rva, exp_sz = struct.unpack_from("<II", data, dd_off)
    if exp_rva == 0 or exp_sz == 0:
        return []

    sec_off = opt_off + opt_sz
    sections = []
    for i in range(num_sec):
        s = sec_off + i * 40
        if s + 40 > len(data):
            break
        vsz, va, rsz, ra = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, max(vsz, rsz), ra))

    def rva_to_off(rva: int):
        for va, span, ra in sections:
            if va <= rva < va + span:
                return ra + (rva - va)
        return None

    off = rva_to_off(exp_rva)
    if off is None or off + 40 > len(data):
        return []
    num_names = struct.unpack_from("<I", data, off + 24)[0]
    names_rva = struct.unpack_from("<I", data, off + 32)[0]
    names_off = rva_to_off(names_rva)
    if names_off is None:
        return []
    names = []
    for i in range(num_names):
        pos = names_off + i * 4
        if pos + 4 > len(data):
            break
        nrva = struct.unpack_from("<I", data, pos)[0]
        noff = rva_to_off(nrva)
        if noff is None:
            continue
        end = data.find(b"\x00", noff)
        if end != -1:
            names.append(data[noff:end].decode("ascii", errors="replace"))
    return names


def list_binary_exports(binary: pathlib.Path, errors: list[str]) -> list[str]:
    if not binary.is_file():
        errors.append(f"binary not found: {binary}")
        return []
    suffix = binary.suffix.lower()
    if suffix in (".dll", ".exe"):
        return parse_pe_exports(binary)
    cmd = ["nm", "-gU", str(binary)] if suffix == ".dylib" else ["nm", "-D", "--defined-only", str(binary)]
    try:
        out = subprocess.check_output(cmd, text=True, stderr=subprocess.STDOUT)
    except (OSError, subprocess.CalledProcessError) as exc:
        errors.append(f"failed to list exports via {cmd}: {exc}")
        return []
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if parts:
            sym = parts[-1]
            if suffix == ".dylib" and sym.startswith("_"):
                sym = sym[1:]
            syms.append(sym)
    return syms


def check_map_text(map_text: str, expect_present: bool) -> list[str]:
    errors: list[str] = []
    if not expect_present:
        for pat in FORBIDDEN_EXT_MAP_PATTERNS:
            if re.search(pat, map_text):
                errors.append(f"zero-link FAIL: found forbidden Ext pattern '{pat}' in map")
        for pat in EXPECTED_BASE_INTACT_PATTERNS:
            if not re.search(pat, map_text):
                errors.append(f"base-intact FAIL: missing expected base pattern '{pat}' in map")
    else:
        for group, pats in EXPECTED_EXT_ON_GROUPS.items():
            if not any(re.search(pat, map_text) for pat in pats):
                errors.append(f"counter-proof FAIL: missing Ext group '{group}' ({pats}) in map")
    return errors


def check_exports_list(exports: list[str], expect_present: bool) -> list[str]:
    errors: list[str] = []
    if not exports:
        errors.append("export-table FAIL: binary export table is empty")
        return errors
    exp_set = set(exports)
    if "lnv_context_create" not in exp_set:
        errors.append("export-table FAIL: missing baseline export 'lnv_context_create'")
    if not expect_present:
        leaked = sorted(s for s in exp_set if s.startswith(("lnv_ext_", "lnv_code_buf_")))
        if leaked:
            errors.append(f"zero-link FAIL: unexpected Ext exports in binary: {leaked}")
    else:
        missing = sorted(s for s in EXPECTED_EXT_EXPORTS if s not in exp_set)
        if missing:
            errors.append(f"counter-proof FAIL: missing Ext exports in binary: {missing}")
    return errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Check LNV_ENABLE_EXT zero-linking and ON counter-proof")
    ap.add_argument("--map", required=True, help="Path to linker map file")
    ap.add_argument("--binary", help="Optional path to shared library (.dll/.so/.dylib)")
    ap.add_argument("--expect-present", action="store_true", help="Assert Ext IS linked (ON counter-proof)")
    args = ap.parse_args(argv)

    map_path = pathlib.Path(args.map)
    if not map_path.is_file():
        print(f"error: map file not found: {map_path}", file=sys.stderr)
        return 1
    errors = check_map_text(map_path.read_text(encoding="utf-8", errors="replace"), args.expect_present)
    if args.binary:
        exports = list_binary_exports(pathlib.Path(args.binary), errors)
        if not errors or exports:
            errors.extend(check_exports_list(exports, args.expect_present))
    if errors:
        for e in errors:
            print(e, file=sys.stderr)
        return 1
    mode = "ON counter-proof" if args.expect_present else "OFF zero-link"
    print(f"PASS: Ext {mode} verified ({map_path.name})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
