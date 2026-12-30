#!/usr/bin/env python3
"""The pictures that Ext::Svg is compared with (RFC-0056 §9): each tests/golden/ref/resvg/*.svg, drawn by resvg on white, eight times
as large, and then the average of each 8 x 8 pixels: at its own size, resvg measures an edge in quarters of a pixel only.

    python tools/golden/resvg_refs.py --resvg PATH [--check]

resvg 0.50.0 (https://github.com/linebender/resvg/releases, resvg-win-x86_64.zip, sha256
e4817e40ac63d3eb5c9e5762526cf6cc91f0cc108de38cd09dd60be765184efd), the version of tools/brand/export.py: another one may draw edges
another way. The PNG files are written without compression, because the reader of the tests has none.

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "brand"))
import export  # noqa: E402  (its PNG reader)

VERSION = "0.50.0"
ZOOM = 8


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def stored(width, height, lines):
    rows = b"".join(b"\0" + line for line in lines)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 0)) + chunk(b"IEND", b"")


def smaller(width, height, rows):
    """The average of each ZOOM x ZOOM pixels; no pixel has alpha."""
    if width % ZOOM or height % ZOOM:
        sys.exit("the size is no multiple of ZOOM")
    out, step, count = [], 4 * ZOOM, ZOOM * ZOOM
    for y in range(0, height, ZOOM):
        block = rows[y:y + ZOOM]
        line = bytearray(width // ZOOM * 4)
        for i in range(len(line)):
            at = i // 4 * step + i % 4
            line[i] = (sum(sum(row[at:at + step:4]) for row in block) + count // 2) // count
        out.append(bytes(line))
    return width // ZOOM, height // ZOOM, out


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--resvg", required=True)
    parser.add_argument("--check", action="store_true", help="compare, and write nothing")
    args = parser.parse_args()
    version = subprocess.run([args.resvg, "--version"], capture_output=True, text=True, check=True).stdout.strip()
    if version.split()[-1] != VERSION:
        sys.exit(f"this is resvg {version}, and not {VERSION}")
    wrong = 0
    files = sorted((ROOT / "tests" / "golden" / "ref" / "resvg").glob("*.svg"))
    with tempfile.TemporaryDirectory() as folder:
        for svg in files:
            png = pathlib.Path(folder) / "out.png"
            subprocess.run([args.resvg, "--background", "white", "--zoom", str(ZOOM), str(svg), str(png)], check=True)
            width, height, rows = smaller(*export.png_rgba(png.read_bytes()))
            data, target = stored(width, height, rows), svg.with_suffix(".png")
            if args.check:
                if not target.is_file() or target.read_bytes() != data:
                    print(f"{target.name} is another picture")
                    wrong += 1
            else:
                target.write_bytes(data)
    print(f"{len(files)} pictures, {wrong} different" if args.check else f"{len(files)} pictures written")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
