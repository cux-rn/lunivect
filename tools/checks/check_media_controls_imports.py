#!/usr/bin/env python3
"""Verify lunivect.dll has zero hard WinRT / combase.dll imports (RFC-0031 §6).

Parses the PE import directory directly (works on any OS, no dumpbin dependency).
Usage: python tools/checks/check_media_controls_imports.py --binary path/to/lunivect.dll
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import struct
import sys

FORBIDDEN_DLL_SUBSTRS = ("combase.dll", "api-ms-win-core-winrt", "windows.media.")
FORBIDDEN_SYMBOLS = {
    "RoGetActivationFactory",
    "RoActivateInstance",
    "RoInitialize",
    "RoUninitialize",
    "WindowsCreateString",
    "WindowsCreateStringReference",
    "WindowsDeleteString",
}


def rva_to_off(rva, sections):
    for va, vsize, raw_ptr, raw_size in sections:
        span = max(vsize, raw_size)
        if va <= rva < va + span:
            return raw_ptr + (rva - va)
    return None


def read_cstr(data, off):
    end = data.find(b"\x00", off)
    if end < 0:
        return ""
    return data[off:end].decode("ascii", "replace")


def pe_imports(path):
    data = pathlib.Path(path).read_bytes()
    if data[:2] != b"MZ":
        raise ValueError(f"{path}: not a PE file (missing MZ)")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise ValueError(f"{path}: invalid PE signature")
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x20B:  # PE32+
        dd_off = opt_off + 112
        is_pe64 = True
    elif magic == 0x10B:  # PE32
        dd_off = opt_off + 96
        is_pe64 = False
    else:
        raise ValueError(f"{path}: unknown optional header magic 0x{magic:x}")

    imp_rva, imp_sz = struct.unpack_from("<II", data, dd_off + 8)
    sections = []
    sec_off = opt_off + opt_sz
    for i in range(num_sec):
        s = sec_off + i * 40
        vsize, va, raw_size, raw_ptr = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, vsize, raw_ptr, raw_size))

    dlls = []
    funcs = []
    if imp_rva == 0 or imp_sz == 0:
        return dlls, funcs

    desc_off = rva_to_off(imp_rva, sections)
    if desc_off is None:
        return dlls, funcs

    while True:
        orig_first, _ts, _fwd, name_rva, first_thunk = struct.unpack_from("<IIIII", data, desc_off)
        if orig_first == 0 and name_rva == 0 and first_thunk == 0:
            break
        noff = rva_to_off(name_rva, sections)
        if noff is not None:
            dlls.append(read_cstr(data, noff))
        thunk_rva = orig_first if orig_first != 0 else first_thunk
        toff = rva_to_off(thunk_rva, sections)
        if toff is not None:
            step = 8 if is_pe64 else 4
            ord_flag = (1 << 63) if is_pe64 else (1 << 31)
            while True:
                val = struct.unpack_from("<Q" if is_pe64 else "<I", data, toff)[0]
                if val == 0:
                    break
                if (val & ord_flag) == 0:
                    hn_off = rva_to_off(val & 0x7FFFFFFF, sections)
                    if hn_off is not None:
                        funcs.append(read_cstr(data, hn_off + 2))
                toff += step
        desc_off += 20
    return dlls, funcs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    args = ap.parse_args()
    dlls, funcs = pe_imports(args.binary)
    if not dlls or not funcs:
        print(
            f"FAIL: {args.binary}: import table parsed 0 DLLs or 0 symbols "
            f"(dlls={len(dlls)}, symbols={len(funcs)})",
            file=sys.stderr,
        )
        return 1
    bad = []
    for d in dlls:
        dl = d.lower()
        if any(s in dl for s in FORBIDDEN_DLL_SUBSTRS):
            bad.append(f"forbidden DLL import: {d}")
    for f in funcs:
        if f in FORBIDDEN_SYMBOLS:
            bad.append(f"forbidden WinRT symbol import: {f}")
    if bad:
        for b in bad:
            print(f"FAIL: {b}", file=sys.stderr)
        return 1
    print(f"OK: {args.binary} ({len(dlls)} DLL imports, {len(funcs)} symbols, 0 WinRT/combase hard imports)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
