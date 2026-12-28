#!/usr/bin/env python3
"""Generates the Image module's test files (tests/image/data/) and their reference decodes
(tests/image/data/refs.txt: size, alpha and SHA-256 of Pillow's RGBA8 output).

Run by hand when the set changes; the outputs are committed, so neither CI nor the tests need
Pillow. Pillow decodes PNG with zlib and JPEG with libjpeg-turbo (default settings), which is the
reference that T1-IMG-01 requires the decoder to match pixel for pixel. Interlaced and 16-bit PNGs
come from a minimal writer below (Pillow cannot write them); Pillow still decodes them for the
reference.

Usage: python tests/image/make_test_images.py   (needs Pillow; deterministic output)
SPDX-License-Identifier: MIT
"""
import hashlib
import io
import pathlib
import struct
import zlib

from PIL import Image

OUT = pathlib.Path(__file__).resolve().parent / "data"


def picture(w, h):
    """A deterministic test picture: gradients, a checker of alpha values, a little 'noise'."""
    im = Image.new("RGBA", (w, h))
    px = im.load()
    seed = 12345
    for y in range(h):
        for x in range(w):
            seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
            n = (seed >> 16) % 17 - 8
            r = max(0, min(255, (x * 255) // max(1, w - 1) + n))
            g = max(0, min(255, (y * 255) // max(1, h - 1) - n))
            b = ((x ^ y) * 7) & 255
            a = 255 if (x // 8 + y // 8) % 3 else (x * 37 + y * 11) & 255
            px[x, y] = (r, g, b, a)
    return im


def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)


def write_png(w, h, color_type, bit_depth, rows, interlace=False):
    """rows: one bytes object per row of raw samples (big-endian for 16-bit)."""
    bpp = {0: 1, 2: 3, 4: 2, 6: 4}[color_type] * bit_depth // 8
    raw = bytearray()
    if not interlace:
        for row in rows:
            raw += b"\x00" + row
    else:   # Adam7: each pass's sub-image, filter type 0
        passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
        for x0, y0, dx, dy in passes:
            for y in range(y0, h, dy):
                sub = b"".join(rows[y][x * bpp:(x + 1) * bpp] for x in range(x0, w, dx))
                if sub:
                    raw += b"\x00" + sub
    ihdr = struct.pack(">IIBBBBB", w, h, bit_depth, color_type, 0, 0, 1 if interlace else 0)
    return b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + \
        png_chunk(b"IEND", b"")


def rows8(im):
    w, h = im.size
    data = im.tobytes()
    stride = len(data) // h
    return [data[y * stride:(y + 1) * stride] for y in range(h)]


def rows16(im):
    """16-bit samples whose high byte is the 8-bit value and low byte varies (tests the reduction)."""
    out = []
    for row in rows8(im):
        out.append(b"".join(struct.pack(">H", (v << 8) | ((v * 7 + 3) & 255)) for v in row))
    return out


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    pic = picture(64, 48)
    files = {}

    def save_pil(name, im, fmt, **kw):
        buf = io.BytesIO()
        im.save(buf, fmt, **kw)
        files[name] = buf.getvalue()

    save_pil("rgba8.png", pic, "PNG")
    save_pil("rgb8.png", pic.convert("RGB"), "PNG")
    save_pil("gray8.png", pic.convert("L"), "PNG")
    save_pil("graya8.png", pic.convert("LA"), "PNG")
    save_pil("palette.png", pic.convert("RGB").quantize(100), "PNG")
    save_pil("palette4.png", pic.convert("RGB").quantize(16), "PNG", bits=4)
    save_pil("palette_trns.png", pic.convert("RGB").quantize(32), "PNG", transparency=3)
    files["interlaced_rgba8.png"] = write_png(64, 48, 6, 8, rows8(pic), interlace=True)
    files["rgba16.png"] = write_png(64, 48, 6, 16, rows16(pic))
    files["gray16.png"] = write_png(64, 48, 0, 16, rows16(pic.convert("L")))
    save_pil("q90_420.jpg", pic.convert("RGB"), "JPEG", quality=90, subsampling=2)
    save_pil("q90_444.jpg", pic.convert("RGB"), "JPEG", quality=90, subsampling=0)
    save_pil("q75_422.jpg", pic.convert("RGB"), "JPEG", quality=75, subsampling=1)
    save_pil("progressive.jpg", pic.convert("RGB"), "JPEG", quality=85, progressive=True)
    save_pil("gray.jpg", pic.convert("L"), "JPEG", quality=90)
    save_pil("odd_size.jpg", pic.convert("RGB").crop((0, 0, 33, 21)), "JPEG", quality=88)

    refs = {}
    for name, data in sorted(files.items()):
        (OUT / name).write_bytes(data)
        im = Image.open(io.BytesIO(data))
        im.load()
        if im.mode == "I;16":
            # Pillow decodes the 16-bit samples exactly but converts I;16 to 8 bits by clipping;
            # the reference keeps the high byte, as Lunivect documents (and Pillow does for RGB(A)16).
            rgba = b"".join(bytes((v >> 8, v >> 8, v >> 8, 255)) for v in im.getdata())
        else:
            rgba = im.convert("RGBA").tobytes()
        refs[name] = {"width": im.width, "height": im.height,
                      "has_alpha": im.mode in ("RGBA", "LA", "PA") or "transparency" in im.info,
                      "rgba_sha256": hashlib.sha256(rgba).hexdigest()}

    # Files the decoder must refuse (not decoded by Pillow).
    bad = {
        "truncated.png": files["rgba8.png"][:200],
        "truncated.jpg": files["q90_420.jpg"][:300],
        "not_an_image.bin": b"NOTIMG this is not a supported image",
        # A valid header that claims 100000 x 100000 pixels: refused before any pixel memory.
        "huge.png": write_png(1, 1, 0, 8, [b"\x00"])[:8] + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 100000, 100000, 8, 0, 0, 0, 0)) +
        png_chunk(b"IDAT", zlib.compress(b"\x00\x00")) + png_chunk(b"IEND", b""),
    }
    for name, data in bad.items():
        (OUT / name).write_bytes(data)
    lines = ["# file width height has_alpha sha256(RGBA8, straight alpha) - generated by make_test_images.py"]
    for name, r in sorted(refs.items()):
        lines.append(f"{name} {r['width']} {r['height']} {int(r['has_alpha'])} {r['rgba_sha256']}")
    (OUT / "refs.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")

    # RFC-0049 §2: static GIF and WebP fixtures (<= 4 KB each), references in refs_extra.txt.
    small = picture(24, 18)
    extra = {}

    def save_extra(name, im, fmt, **kw):
        buf = io.BytesIO()
        im.save(buf, fmt, **kw)
        extra[name] = buf.getvalue()

    save_extra("still_opaque.gif", small.convert("RGB").quantize(64), "GIF")
    # GIF with explicit transparency index 0 (pixels with alpha < 128 map to index 0).
    pal_img = small.convert("RGB").quantize(63)
    pal = pal_img.getpalette()
    pal_shifted = [0, 0, 0] + pal[:63 * 3]
    alpha_gif = Image.new("P", small.size)
    alpha_gif.putpalette(pal_shifted)
    sp = small.load()
    pp = pal_img.load()
    ap = alpha_gif.load()
    for y in range(small.height):
        for x in range(small.width):
            ap[x, y] = 0 if sp[x, y][3] < 128 else (pp[x, y] + 1)
    save_extra("still_alpha.gif", alpha_gif, "GIF", transparency=0)
    save_extra("still_lossless.webp", small, "WEBP", lossless=True, exact=True)
    save_extra("still_lossless_rgb.webp", small.convert("RGB"), "WEBP", lossless=True)
    save_extra("still_lossy.webp", small.convert("RGB"), "WEBP", lossless=False, quality=90)
    save_extra("still_lossy_alpha.webp", small, "WEBP", lossless=False, quality=90)

    extra_lines = ["# file format width height has_alpha max_diff sha256_or_raw"]
    for name, data in sorted(extra.items()):
        assert len(data) <= 4096, f"{name} exceeds 4 KB ({len(data)})"
        (OUT / name).write_bytes(data)
        im = Image.open(io.BytesIO(data))
        im.load()
        rgba = im.convert("RGBA").tobytes()
        fmt_tag = "gif" if name.endswith(".gif") else "webp"
        has_a = 1 if (im.mode in ("RGBA", "LA", "PA") or "transparency" in im.info) else 0
        # Lossy VP8 YUV->RGB rounding can differ by up to 2 between libwebp and Wuffs (RFC-0049 §8).
        max_diff = 2 if "lossy" in name else 0
        if max_diff == 0:
            extra_lines.append(f"{name} {fmt_tag} {im.width} {im.height} {has_a} 0 {hashlib.sha256(rgba).hexdigest()}")
        else:
            raw_name = name + ".rgba"
            (OUT / raw_name).write_bytes(rgba)
            extra_lines.append(f"{name} {fmt_tag} {im.width} {im.height} {has_a} {max_diff} {raw_name}")
    (OUT / "refs_extra.txt").write_text("\n".join(extra_lines) + "\n", encoding="utf-8", newline="\n")

    # Malformed / oversized GIF and WebP inputs (not decoded by Pillow).
    vp8x_huge = bytearray(b"RIFF\x16\x00\x00\x00WEBPVP8X\x0a\x00\x00\x00\x00\x00\x00\x00")
    vp8x_huge += struct.pack("<I", 99999)[:3] + struct.pack("<I", 99999)[:3]
    bad_extra = {
        "truncated.gif": extra["still_opaque.gif"][:24],
        "truncated.webp": extra["still_lossless.webp"][:24],
        "huge.gif": b"GIF89a" + struct.pack("<HHBBB", 65535, 65535, 0x00, 0, 0) + b"\x3b",
        "huge.webp": bytes(vp8x_huge),
    }
    for name, data in bad_extra.items():
        (OUT / name).write_bytes(data)
    print(f"{len(files)} base + {len(extra)} extra decodable and {len(bad) + len(bad_extra)} invalid files in {OUT}")


if __name__ == "__main__":
    main()
