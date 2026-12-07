#!/usr/bin/env python3
"""PoC-3 automated measurement script: Release static binary size (PE sections) and input timestamps.
SPDX-License-Identifier: MIT

Usage:
    python poc/3-platform/measure_poc3.py --build-dir build/win-msvc-release
"""
import argparse
import json
import os
import pathlib
import struct
import subprocess
import sys


def parse_pe_sections(path: pathlib.Path) -> dict:
    data = path.read_bytes()
    if data[:2] != b"MZ":
        return {"file_bytes": len(data), "sections": {}}
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\x00\x00":
        return {"file_bytes": len(data), "sections": {}}
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_sz
    sections = {}
    for i in range(num_sec):
        off = sec_off + i * 40
        name = data[off : off + 8].split(b"\x00", 1)[0].decode("ascii", "replace")
        vsize, _vaddr, raw_sz = struct.unpack_from("<III", data, off + 8)
        sections[name] = {"virtual_bytes": vsize, "raw_bytes": raw_sz}
    return {"file_bytes": len(data), "sections": sections}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", required=True, help="Release build directory containing poc/3-platform/")
    ap.add_argument("--out-dir", default="poc/3-platform/data", help="Directory for raw JSON outputs")
    args = ap.parse_args()

    bdir = pathlib.Path(args.build_dir)
    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    exe_win32 = bdir / "poc" / "3-platform" / "poc3_win32.exe"
    exe_sdl3 = bdir / "poc" / "3-platform" / "poc3_sdl3.exe"
    for p in (exe_win32, exe_sdl3):
        if not p.is_file():
            print(f"error: missing {p} (configure with -DLNV_BUILD_POC=ON and build poc3_win32 poc3_sdl3)", file=sys.stderr)
            return 1

    sizes = {
        "poc3_win32": parse_pe_sections(exe_win32),
        "poc3_sdl3": parse_pe_sections(exe_sdl3),
    }
    sizes["delta_sdl3_minus_win32_bytes"] = (
        sizes["poc3_sdl3"]["file_bytes"] - sizes["poc3_win32"]["file_bytes"]
    )
    (out_dir / "sizes.json").write_text(
        json.dumps(sizes, indent=2) + "\n", encoding="utf-8", newline="\n"
    )

    ts_win32 = out_dir / "timestamps_win32.json"
    ts_sdl3 = out_dir / "timestamps_sdl3.json"
    subprocess.check_call([str(exe_win32), "--bench-timestamps", "--out", str(ts_win32)])
    subprocess.check_call([str(exe_sdl3), "--bench-timestamps", "--out", str(ts_sdl3)])

    print("=== PoC-3 Static Size (Release x64) ===")
    print(f"  poc3_win32.exe : {sizes['poc3_win32']['file_bytes']:,} bytes ({sizes['poc3_win32']['file_bytes']/1024:.1f} KiB)")
    print(f"  poc3_sdl3.exe  : {sizes['poc3_sdl3']['file_bytes']:,} bytes ({sizes['poc3_sdl3']['file_bytes']/1024:.1f} KiB)")
    print(f"  SDL3 delta     : +{sizes['delta_sdl3_minus_win32_bytes']:,} bytes (+{sizes['delta_sdl3_minus_win32_bytes']/1024:.1f} KiB)")
    print("=== PoC-3 Timestamps (Win32) ===")
    print(ts_win32.read_text(encoding="utf-8").strip())
    print("=== PoC-3 Timestamps (SDL3 3.4.22) ===")
    print(ts_sdl3.read_text(encoding="utf-8").strip())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
