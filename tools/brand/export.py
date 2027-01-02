#!/usr/bin/env python3
"""Exports application icons from the brand masters (task T1-BRAND-01, BRAND.md §6).

    python tools/brand/export.py --resvg PATH --out DIR [--check tools/brand/icons.sha256]
    python tools/brand/export.py --resvg PATH --out DIR --write-hashes tools/brand/icons.sha256

Rasterizes with the resvg CLI (pinned version: RESVG_VERSION; a build-time tool, not shipped) and
writes, per product (the framework "lunivect", the "studio" application):
    windows/<product>.ico            16 20 24 32 40 48 64 256 (256 as PNG, the rest 32-bit BMP)
    macos/<product>.iconset/         icon_16x16.png ... icon_512x512@2x.png (full-bleed Obsidian square)
    android/mipmap-*/<product>.png   mdpi 48 ... xxxhdpi 192, and play-store-512.png
    linux/hicolor/<n>x<n>/apps/      16 22 24 32 48 64 128 256 512, and scalable/apps/<product>.svg
    web/                             favicon.ico (16 32 48, Obsidian), favicon.svg, apple-touch-icon.png (180, Obsidian)
Small sizes follow BRAND.md §6: the framework mark uses logo-small.svg geometry at <= 32 px; the
Studio icon drops its #selection layer below 48 px.

Then it checks what it wrote: every PNG and ICO entry has the size BRAND.md asks for, the set of
files is complete, and with --check every file's SHA-256 matches the committed list (resvg is
deterministic for a given version, so a change means the masters or the renderer changed).
The outputs are not committed (BRAND.md §6); CI generates them and keeps them as an artifact.
The Linux file names are placeholders until the app-id is decided (BRAND.md §6.5, KI-001).
SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import pathlib
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]
BRAND = ROOT / "assets" / "branding"
RESVG_VERSION = "0.50.0"
OBSIDIAN = "#131820"
SVG_NS = "http://www.w3.org/2000/svg"
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 256]
MAC_SIZES = [16, 32, 128, 256, 512]
ANDROID = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
LINUX_SIZES = [16, 22, 24, 32, 48, 64, 128, 256, 512]
WEB_ICO_SIZES = [16, 32, 48]


class BrandError(Exception):
    pass


def master(product, size):
    """The SVG to rasterize for a product at a pixel size (BRAND.md §6 small-size rule)."""
    if product == "lunivect":
        return BRAND / ("logo-small.svg" if size <= 32 else "logo.svg")
    return BRAND / "studio-icon.svg"


def prepared_svg(path, size, tmp, background=False, drop_selection=False):
    """A copy of `path` without #selection and/or with a full-bleed Obsidian square behind it."""
    if not background and not drop_selection:
        return path
    ET.register_namespace("", SVG_NS)
    tree = ET.parse(path)
    root = tree.getroot()
    if drop_selection:
        for parent in root.iter():
            for child in list(parent):
                if child.get("id") == "selection":
                    parent.remove(child)
    if background:
        x, y, w, h = (float(v) for v in root.get("viewBox").split())
        rect = ET.Element(f"{{{SVG_NS}}}rect", {"x": f"{x:g}", "y": f"{y:g}", "width": f"{w:g}", "height": f"{h:g}",
                                                 "fill": OBSIDIAN})
        root.insert(0, rect)
    out = pathlib.Path(tmp) / f"{path.stem}-{size}{'-bg' if background else ''}{'-nosel' if drop_selection else ''}.svg"
    tree.write(out, encoding="utf-8", xml_declaration=False)
    return out


def rasterize(resvg, svg, size, out):
    out.parent.mkdir(parents=True, exist_ok=True)
    res = subprocess.run([str(resvg), "-w", str(size), "-h", str(size), str(svg), str(out)], capture_output=True, text=True)
    if res.returncode != 0:
        raise BrandError(f"resvg failed for {svg.name} at {size}px: {res.stderr.strip()}")


def png_size(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise BrandError("not a PNG file")
    return struct.unpack(">II", data[16:24])


def png_rgba(data):
    """Decode a non-interlaced 8-bit RGBA PNG (what resvg writes) to rows of bytes, for BMP entries."""
    import zlib
    w, h = png_size(data)
    if data[24] != 8 or data[25] != 6 or data[28] != 0:
        raise BrandError("expected an 8-bit RGBA, non-interlaced PNG from resvg")
    pos, idat = 8, b""
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        if kind == b"IDAT":
            idat += data[pos + 8:pos + 8 + length]
        pos += 12 + length
    raw, stride, rows, prev = zlib.decompress(idat), w * 4, [], bytearray(w * 4)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b, c = prev[i], prev[i - 4] if i >= 4 else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def bmp_entry(png):
    """A 32-bit BGRA DIB (bottom-up, height doubled for the AND mask) for an ICO entry."""
    w, h, rows = png_rgba(png)
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for row in reversed(rows):
        for x in range(w):
            r, g, b, a = row[x * 4:x * 4 + 4]
            pixels += bytes((b, g, r, a))
    mask_stride = ((w + 31) // 32) * 4
    mask = bytes(mask_stride * h)   # all zero: alpha decides
    return header + bytes(pixels) + mask


def write_ico(path, pngs):
    """pngs: {size: png bytes}. Sizes >= 256 are stored as PNG, the rest as BMP (BRAND.md §6.1)."""
    sizes = sorted(pngs)
    entries = [(s, pngs[s] if s >= 256 else bmp_entry(pngs[s])) for s in sizes]
    out = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    for s, data in entries:
        dim = 0 if s >= 256 else s
        out += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    out += b"".join(d for _, d in entries)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(out)


def ico_sizes(data):
    reserved, kind, count = struct.unpack("<HHH", data[:6])
    if reserved != 0 or kind != 1:
        raise BrandError("not an ICO file")
    sizes = []
    for i in range(count):
        w, h, _, _, _, bpp, length, offset = struct.unpack("<BBBBHHII", data[6 + 16 * i:22 + 16 * i])
        body = data[offset:offset + length]
        if body[:8] == b"\x89PNG\r\n\x1a\n":
            pw, ph = png_size(body)
        else:
            pw, ph = struct.unpack("<ii", body[4:12])
            ph //= 2
        if (w or 256) != pw or (h or 256) != ph or bpp != 32:
            raise BrandError(f"ICO entry {i}: directory says {w or 256}x{h or 256}, image is {pw}x{ph}")
        sizes.append(pw)
    return sizes


def export(resvg, out):
    """Write every icon; return the expected sizes, {relative path: [sizes]}."""
    expected = {}
    with tempfile.TemporaryDirectory() as tmp:
        cache = {}

        def png(product, size, background=False):
            key = (product, size, background)
            if key not in cache:
                svg = prepared_svg(master(product, size), size, tmp, background=background,
                                   drop_selection=(product == "studio" and size < 48))
                target = pathlib.Path(tmp) / f"{product}-{size}{'-bg' if background else ''}.png"
                rasterize(resvg, svg, size, target)
                cache[key] = target.read_bytes()
            return cache[key]

        def put(rel, data, sizes):
            p = out / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            expected[rel] = sizes

        for product in ["lunivect", "studio"]:
            write_ico(out / f"windows/{product}.ico", {s: png(product, s) for s in ICO_SIZES})
            expected[f"windows/{product}.ico"] = ICO_SIZES
            bg = product == "lunivect"   # the Studio master already has its Obsidian plate
            for s in MAC_SIZES:
                put(f"macos/{product}.iconset/icon_{s}x{s}.png", png(product, s, background=bg), [s])
                put(f"macos/{product}.iconset/icon_{s}x{s}@2x.png", png(product, 2 * s, background=bg), [2 * s])
            for density, s in ANDROID.items():
                put(f"android/mipmap-{density}/{product}.png", png(product, s), [s])
            put(f"android/{product}-play-store-512.png", png(product, 512, background=bg), [512])
            for s in LINUX_SIZES:
                put(f"linux/hicolor/{s}x{s}/apps/{product}.png", png(product, s), [s])
            svg = master(product, 1024)
            put(f"linux/hicolor/scalable/apps/{product}.svg", svg.read_bytes(), [])
        write_ico(out / "web/favicon.ico", {s: png("lunivect", s, background=True) for s in WEB_ICO_SIZES})
        expected["web/favicon.ico"] = WEB_ICO_SIZES
        put("web/favicon.svg", (BRAND / "favicon.svg").read_bytes(), [])
        put("web/apple-touch-icon.png", png("lunivect", 180, background=True), [180])
    return expected


def verify(out, expected):
    """Sizes as BRAND.md §6 asks, no missing or extra files. Returns {relative path: sha256}."""
    files = {p.relative_to(out).as_posix(): p for p in sorted(out.rglob("*")) if p.is_file()}
    if set(files) != set(expected):
        raise BrandError(f"unexpected file set: missing {sorted(set(expected) - set(files))}, extra {sorted(set(files) - set(expected))}")
    hashes = {}
    for rel, path in files.items():
        data = path.read_bytes()
        if rel.endswith(".ico"):
            got = ico_sizes(data)
        elif rel.endswith(".png"):
            got = [png_size(data)[0]] if png_size(data)[0] == png_size(data)[1] else [-1]
        else:
            got = []
        if got != expected[rel]:
            raise BrandError(f"{rel}: sizes {got}, BRAND.md §6 asks for {expected[rel]}")
        hashes[rel] = hashlib.sha256(data).hexdigest()
    return hashes


def read_hashes(path):
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip() and not line.startswith("#"):
            digest, rel = line.split(None, 1)
            out[rel.strip()] = digest
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--resvg", required=True, type=pathlib.Path, help=f"resvg {RESVG_VERSION} executable")
    ap.add_argument("--out", required=True, type=pathlib.Path)
    ap.add_argument("--check", type=pathlib.Path, help="compare with this committed SHA-256 list")
    ap.add_argument("--write-hashes", type=pathlib.Path, help="write the SHA-256 list (after changing masters)")
    a = ap.parse_args(argv)
    try:
        try:
            probe = subprocess.run([str(a.resvg), "--version"], capture_output=True, text=True)
        except OSError as e:
            raise BrandError(f"cannot run {a.resvg}: {e}") from e
        version = probe.stdout.strip()
        if version != RESVG_VERSION:
            # A binary that cannot start (e.g. a missing glibc version) prints nothing on stdout.
            detail = f" (exit {probe.returncode}: {probe.stderr.strip()})" if probe.returncode or probe.stderr.strip() else ""
            raise BrandError(f"resvg {version or '(unknown)'} found{detail}; the hashes are for {RESVG_VERSION}")
        out = a.out.resolve()
        if out.exists() and any(out.iterdir()):
            raise BrandError(f"{out} is not empty")
        hashes = verify(out, export(a.resvg, out))
        if a.write_hashes:
            lines = [f"# SHA-256 of tools/brand/export.py output with resvg {RESVG_VERSION}; regenerate with --write-hashes"]
            lines += [f"{d}  {rel}" for rel, d in sorted(hashes.items())]
            a.write_hashes.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        if a.check:
            want = read_hashes(a.check)
            bad = sorted(rel for rel in set(want) | set(hashes) if want.get(rel) != hashes.get(rel))
            if bad:
                raise BrandError(f"{len(bad)} file(s) differ from {a.check}: {', '.join(bad[:6])}")
    except BrandError as e:
        print(f"brand: {e}", file=sys.stderr)
        return 1
    print(f"brand: {len(hashes)} files in {a.out}, sizes as BRAND.md §6" + (", hashes match" if a.check else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
