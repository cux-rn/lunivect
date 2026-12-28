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


def make_gif_lzw(indices, min_code_size=8):
    """Minimal valid uncompressed-style GIF LZW stream (emits Clear codes frequently) for tiny test frames."""
    clear = 1 << min_code_size
    eoi = clear + 1
    code_size = min_code_size + 1
    bits = 0
    nbits = 0
    raw = bytearray()

    def emit(code):
        nonlocal bits, nbits
        bits |= code << nbits
        nbits += code_size
        while nbits >= 8:
            raw.append(bits & 0xFF)
            bits >>= 8
            nbits -= 8

    emit(clear)
    count = 0
    max_before_clear = (1 << min_code_size) - 2
    for idx in indices:
        emit(idx)
        count += 1
        if count >= max_before_clear:
            emit(clear)
            count = 0
    emit(eoi)
    if nbits > 0:
        raw.append(bits & 0xFF)
    out = bytearray([min_code_size])
    pos = 0
    while pos < len(raw):
        chunk = raw[pos:pos + 255]
        out.append(len(chunk))
        out += chunk
        pos += len(chunk)
    out.append(0)
    return bytes(out)


def write_gif_anim(w, h, palette_rgb, frames, loop_repeat=None, bg_index=0):
    """Build an exact GIF89a animation with explicit disposal, delay_cs, transparency, and NETSCAPE2.0."""
    # Pad palette to 16 entries (size_field=3 -> 2^(3+1)=16 colours, min_code_size=4).
    pal = list(palette_rgb)
    while len(pal) < 16:
        pal.append((0, 0, 0))
    out = bytearray(b"GIF89a")
    out += struct.pack("<HHBBB", w, h, 0x80 | 0x70 | 3, bg_index, 0)
    for r, g, b in pal[:16]:
        out += bytes((r, g, b))
    if loop_repeat is not None:
        out += b"\x21\xFF\x0BNETSCAPE2.0\x03\x01" + struct.pack("<H", loop_repeat) + b"\x00"
    for fx, fy, fw, fh, delay_cs, disposal, trans_idx, indices in frames:
        flags = ((disposal & 7) << 2) | (1 if trans_idx is not None else 0)
        out += b"\x21\xF9\x04" + struct.pack("<BHB", flags, delay_cs, trans_idx if trans_idx is not None else 0) + b"\x00"
        out += b"\x2C" + struct.pack("<HHHHB", fx, fy, fw, fh, 0)
        out += make_gif_lzw(indices, min_code_size=4)
    out.append(0x3B)
    return bytes(out)


def write_apng_anim(w, h, num_plays, frames, fake_num_frames=None):
    """Build an exact RGBA8 APNG with explicit fcTL bounds, delays, dispose_op, and blend_op."""
    out = bytearray(b"\x89PNG\r\n\x1a\n")
    out += png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    out += png_chunk(b"acTL", struct.pack(">II", fake_num_frames if fake_num_frames is not None else len(frames), num_plays))
    seq = 0
    for i, (fx, fy, fw, fh, d_num, d_den, disp, blend, rgba_bytes) in enumerate(frames):
        fctl = struct.pack(">IIIIIHHBB", seq, fw, fh, fx, fy, d_num, d_den, disp, blend)
        out += png_chunk(b"fcTL", fctl)
        seq += 1
        raw = bytearray()
        for row in range(fh):
            raw.append(0)
            raw += rgba_bytes[row * fw * 4:(row + 1) * fw * 4]
        zdata = zlib.compress(bytes(raw), 9)
        if i == 0:
            out += png_chunk(b"IDAT", zdata)
        else:
            out += png_chunk(b"fdAT", struct.pack(">I", seq) + zdata)
            seq += 1
    out += png_chunk(b"IEND", b"")
    return bytes(out)


def webp_chunk(fourcc, payload):
    pad = b"\x00" if (len(payload) & 1) else b""
    return fourcc + struct.pack("<I", len(payload)) + payload + pad


def webp_encode_subframe(im, lossless=True, quality=90):
    """Encode a single frame with Pillow as WebP and extract its inner chunks (ALPH + VP8 or VP8L)."""
    buf = io.BytesIO()
    im.save(buf, "WEBP", lossless=lossless, exact=lossless, quality=quality)
    raw = buf.getvalue()
    assert raw[:4] == b"RIFF" and raw[8:12] == b"WEBP"
    pos = 12
    chunks = bytearray()
    while pos + 8 <= len(raw):
        tag = raw[pos:pos + 4]
        sz = struct.unpack("<I", raw[pos + 4:pos + 8])[0]
        end = pos + 8 + sz
        if tag in (b"ALPH", b"VP8 ", b"VP8L"):
            chunks += webp_chunk(tag, raw[pos + 8:end])
        pos = end + (sz & 1)
    return bytes(chunks)


def write_webp_anim(w, h, loop_count, frames, bg_bgra=(0, 0, 0, 0)):
    """Build an exact animated WebP (VP8X + ANIM + ANMF chunks) with explicit flags."""
    body = bytearray(b"WEBP")
    vp8x = bytes((0x12, 0, 0, 0)) + struct.pack("<I", w - 1)[:3] + struct.pack("<I", h - 1)[:3]
    body += webp_chunk(b"VP8X", vp8x)
    body += webp_chunk(b"ANIM", bytes(bg_bgra) + struct.pack("<H", loop_count))
    for fx, fy, fw, fh, dur_ms, dispose, overwrite, sub_chunks in frames:
        assert (fx & 1) == 0 and (fy & 1) == 0
        flags = (1 if dispose else 0) | (2 if overwrite else 0)
        hdr = (struct.pack("<I", fx // 2)[:3] + struct.pack("<I", fy // 2)[:3] +
               struct.pack("<I", fw - 1)[:3] + struct.pack("<I", fh - 1)[:3] +
               struct.pack("<I", dur_ms)[:3] + bytes((flags,)))
        body += webp_chunk(b"ANMF", hdr + sub_chunks)
    return b"RIFF" + struct.pack("<I", len(body)) + bytes(body)


def composite_ref(w, h, frames):
    """Reference compositor following browser/RFC-0049 rules (transparent initial canvas and background clear)."""
    canvas = bytearray(w * h * 4)
    prev = None
    out = []
    pending_disp = 0
    pr = (0, 0, 0, 0)
    for fx, fy, fw, fh, disp, overwrite, src in frames:
        if pending_disp == 1:
            px0, py0, pw, ph = pr
            for y in range(py0, py0 + ph):
                off = (y * w + px0) * 4
                canvas[off:off + pw * 4] = bytes(pw * 4)
        elif pending_disp == 2 and prev is not None:
            canvas[:] = prev
        if disp == 2:
            prev = bytearray(canvas)
        for y in range(fh):
            for x in range(fw):
                si = (y * fw + x) * 4
                di = ((fy + y) * w + (fx + x)) * 4
                sr, sg, sb, sa = src[si], src[si + 1], src[si + 2], src[si + 3]
                if overwrite or sa == 255:
                    canvas[di:di + 4] = bytes((sr, sg, sb, sa))
                elif sa == 0:
                    pass
                else:
                    dr, dg, db, da = canvas[di], canvas[di + 1], canvas[di + 2], canvas[di + 3]
                    if da == 0:
                        canvas[di:di + 4] = bytes((sr, sg, sb, sa))
                    else:
                        inv = 255 - sa
                        oa255 = sa * 255 + da * inv
                        oa = (oa255 + 127) // 255
                        orr = (sr * sa * 255 + dr * da * inv + (oa255 >> 1)) // oa255
                        og = (sg * sa * 255 + dg * da * inv + (oa255 >> 1)) // oa255
                        ob = (sb * sa * 255 + db * da * inv + (oa255 >> 1)) // oa255
                        canvas[di:di + 4] = bytes((orr, og, ob, oa))
        out.append(bytes(canvas))
        pending_disp = disp
        pr = (fx, fy, fw, fh)
    return out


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

    # RFC-0049 §3 & §8: animated GIF, APNG, and WebP fixtures (<= 4 KB each), with Pillow checks.
    anim_files = {}
    anim_refs = ["# file format width height loop_count frame_index duration_ms max_diff sha256_or_raw"]

    # 1. GIF disposals (NONE, BACKGROUND, PREVIOUS), durations (0->100, 10->100, 20->20, 50->50), NETSCAPE2.0 loop=2 -> 3.
    gpal = [(0, 0, 0), (200, 30, 30), (30, 200, 30), (30, 30, 200), (230, 210, 20), (255, 0, 255)]
    gf0_idx = [0 if (x < 4 and y < 4) else 1 for y in range(16) for x in range(16)]
    gf1_idx = [0 if (2 <= x < 6 and 2 <= y < 6) else 2 for y in range(8) for x in range(8)]
    gf2_idx = [3] * (8 * 8)
    gf3_idx = [4] * (6 * 6)
    gif_disp_bytes = write_gif_anim(16, 16, gpal, [
        (0, 0, 16, 16, 0, 1, 0, gf0_idx),   # delay 0 -> 100 ms, NONE
        (4, 4, 8, 8, 1, 2, 0, gf1_idx),     # delay 10 ms -> 100 ms, BACKGROUND
        (6, 6, 8, 8, 2, 3, None, gf2_idx),  # delay 20 ms -> 20 ms, PREVIOUS
        (10, 10, 6, 6, 5, 1, None, gf3_idx),
    ], loop_repeat=2, bg_index=0)
    anim_files["anim_gif_disposals.gif"] = gif_disp_bytes
    # Verify Pillow matches our browser-spec compositor on this transparent-bg GIF.
    def idx_to_rgba(indices, trans):
        out_b = bytearray()
        for i in indices:
            if trans is not None and i == trans:
                out_b += b"\x00\x00\x00\x00"
            else:
                r, g, b = gpal[i]
                out_b += bytes((r, g, b, 255))
        return bytes(out_b)
    gif_disp_ref = composite_ref(16, 16, [
        (0, 0, 16, 16, 0, False, idx_to_rgba(gf0_idx, 0)),
        (4, 4, 8, 8, 1, False, idx_to_rgba(gf1_idx, 0)),
        (6, 6, 8, 8, 2, False, idx_to_rgba(gf2_idx, None)),
        (10, 10, 6, 6, 0, False, idx_to_rgba(gf3_idx, None)),
    ])
    pil_g = Image.open(io.BytesIO(gif_disp_bytes))
    for fi, ref_px in enumerate(gif_disp_ref):
        pil_g.seek(fi)
        # Note: Pillow handles transparent index 0 + disposals identically here when bg_index==trans_index.
        assert pil_g.convert("RGBA").tobytes() == ref_px, f"anim_gif_disposals frame {fi} Pillow mismatch"
        dur_ms = [100, 100, 20, 50][fi]
        anim_refs.append(f"anim_gif_disposals.gif gif 16 16 3 {fi} {dur_ms} 0 {hashlib.sha256(ref_px).hexdigest()}")

    # 2. GIF without NETSCAPE2.0 (loop_count=1) & non-zero magenta LSD background (browser clears to transparent, not magenta).
    gif_once_bytes = write_gif_anim(12, 12, gpal, [
        (2, 2, 8, 8, 4, 2, 0, [2] * 64),
        (4, 4, 4, 4, 6, 1, 0, [3] * 16),
    ], loop_repeat=None, bg_index=5)
    anim_files["anim_gif_once.gif"] = gif_once_bytes
    gif_once_ref = composite_ref(12, 12, [
        (2, 2, 8, 8, 1, False, idx_to_rgba([2] * 64, 0)),
        (4, 4, 4, 4, 0, False, idx_to_rgba([3] * 16, 0)),
    ])
    for fi, ref_px in enumerate(gif_once_ref):
        anim_refs.append(f"anim_gif_once.gif gif 12 12 1 {fi} {[40, 60][fi]} 0 {hashlib.sha256(ref_px).hexdigest()}")

    # 3. GIF with NETSCAPE2.0 loop=0 (forever).
    gif_inf_bytes = write_gif_anim(12, 12, gpal, [
        (0, 0, 12, 12, 3, 1, 0, [1] * 144),
        (2, 2, 8, 8, 3, 1, 0, [0 if (x + y) % 2 == 0 else 4 for y in range(8) for x in range(8)]),
    ], loop_repeat=0, bg_index=0)
    anim_files["anim_gif_forever.gif"] = gif_inf_bytes
    pil_inf = Image.open(io.BytesIO(gif_inf_bytes))
    for fi in range(2):
        pil_inf.seek(fi)
        px = pil_inf.convert("RGBA").tobytes()
        anim_refs.append(f"anim_gif_forever.gif gif 12 12 0 {fi} 30 0 {hashlib.sha256(px).hexdigest()}")

    # 4. APNG: all 3 disposals + both blend ops (SOURCE & OVER) + 0/100->100ms, loop=2.
    def solid_rect(w, h, rgba):
        return bytes(rgba) * (w * h)
    af0 = bytearray(solid_rect(16, 16, (200, 30, 30, 255)))
    for y in range(4):
        for x in range(16):
            af0[(y * 16 + x) * 4:(y * 16 + x) * 4 + 4] = bytes((200, 30, 30, 128))
    af1 = solid_rect(10, 10, (20, 220, 40, 128))
    af2 = solid_rect(10, 10, (20, 60, 230, 128))
    af3 = solid_rect(8, 8, (240, 210, 30, 255))
    apng_ops_bytes = write_apng_anim(16, 16, 2, [
        (0, 0, 16, 16, 0, 100, 0, 0, bytes(af0)),  # 0/100 -> 100 ms, NONE, SOURCE
        (2, 2, 10, 10, 1, 20, 1, 1, af1),          # 50 ms, BACKGROUND, OVER
        (4, 4, 10, 10, 3, 100, 2, 0, af2),         # 30 ms, PREVIOUS, SOURCE
        (8, 8, 8, 8, 1, 10, 0, 1, af3),            # 100 ms, NONE, OVER
    ])
    anim_files["anim_apng_ops.png"] = apng_ops_bytes
    # Pillow 10.4 composites APNG BLEND_OP_OVER via Image.paste(..., mask), which corrupts alpha
    # when blending semi-transparent pixels over opaque/translucent destinations (e.g. a=128 over
    # a=255 becomes 191 instead of 255). Use the exact Porter-Duff SRC_OVER browser/APNG reference.
    apng_ops_ref = composite_ref(16, 16, [
        (0, 0, 16, 16, 0, True, bytes(af0)),
        (2, 2, 10, 10, 1, False, af1),
        (4, 4, 10, 10, 2, True, af2),
        (8, 8, 8, 8, 0, False, af3),
    ])
    for fi, ref_px in enumerate(apng_ops_ref):
        raw_name = f"anim_apng_ops_f{fi}.rgba"
        (OUT / raw_name).write_bytes(ref_px)
        # Allow <= 1 LSB difference for Wuffs's 16-bit premul SRC_OVER rounding vs 8-bit integer formula.
        anim_refs.append(f"anim_apng_ops.png png 16 16 2 {fi} {[100, 50, 30, 100][fi]} 1 {raw_name}")

    # 5. APNG loop=0 (forever)
    apng_inf_bytes = write_apng_anim(12, 12, 0, [
        (0, 0, 12, 12, 1, 25, 0, 0, solid_rect(12, 12, (40, 80, 160, 255))),
        (2, 2, 8, 8, 1, 25, 0, 1, solid_rect(8, 8, (250, 100, 50, 128))),
    ])
    anim_files["anim_apng_forever.png"] = apng_inf_bytes
    apng_inf_ref = composite_ref(12, 12, [
        (0, 0, 12, 12, 0, True, solid_rect(12, 12, (40, 80, 160, 255))),
        (2, 2, 8, 8, 0, False, solid_rect(8, 8, (250, 100, 50, 128))),
    ])
    for fi, ref_px in enumerate(apng_inf_ref):
        raw_name = f"anim_apng_forever_f{fi}.rgba"
        (OUT / raw_name).write_bytes(ref_px)
        anim_refs.append(f"anim_apng_forever.png png 12 12 0 {fi} 40 1 {raw_name}")

    # 6. Animated WebP (lossless VP8L sub-frames): disposal NONE & BACKGROUND, blend OVER & SOURCE, dur 0->100ms, loop=3.
    wf0_im = Image.new("RGBA", (16, 16), (200, 30, 30, 255))
    for y in range(4):
        for x in range(4):
            wf0_im.putpixel((x, y), (0, 0, 0, 0))
    wf1_im = Image.new("RGBA", (10, 10), (20, 220, 40, 128))
    wf2_im = Image.new("RGBA", (10, 10), (20, 60, 230, 128))
    wf3_im = Image.new("RGBA", (8, 8), (240, 210, 30, 200))
    webp_ops_bytes = write_webp_anim(16, 16, 3, [
        (0, 0, 16, 16, 0, 0, True, webp_encode_subframe(wf0_im, lossless=True)),    # 0 -> 100 ms
        (2, 2, 10, 10, 40, 1, False, webp_encode_subframe(wf1_im, lossless=True)),  # 40 ms, BG, OVER
        (4, 4, 10, 10, 80, 0, True, webp_encode_subframe(wf2_im, lossless=True)),   # 80 ms, NONE, SOURCE
        (6, 6, 8, 8, 120, 0, False, webp_encode_subframe(wf3_im, lossless=True)),   # 120 ms, NONE, OVER
    ], bg_bgra=(255, 0, 255, 255))  # Non-zero ANIM bg: browser/RFC clears to transparent, not magenta.
    anim_files["anim_webp_ops.webp"] = webp_ops_bytes
    webp_ops_ref = composite_ref(16, 16, [
        (0, 0, 16, 16, 0, True, wf0_im.tobytes()),
        (2, 2, 10, 10, 1, False, wf1_im.tobytes()),
        (4, 4, 10, 10, 0, True, wf2_im.tobytes()),
        (6, 6, 8, 8, 0, False, wf3_im.tobytes()),
    ])
    for fi, ref_px in enumerate(webp_ops_ref):
        anim_refs.append(f"anim_webp_ops.webp webp 16 16 3 {fi} {[100, 40, 80, 120][fi]} 0 {hashlib.sha256(ref_px).hexdigest()}")

    # 7. Animated WebP with lossy VP8 + ALPH sub-frames (loop=0 forever), compared against Pillow within <= 2.
    wl0 = picture(16, 16)
    wl1 = Image.new("RGBA", (12, 12), (40, 180, 240, 180))
    webp_lossy_bytes = write_webp_anim(16, 16, 0, [
        (0, 0, 16, 16, 60, 0, True, webp_encode_subframe(wl0, lossless=False, quality=90)),
        (2, 2, 12, 12, 70, 0, False, webp_encode_subframe(wl1, lossless=False, quality=90)),
    ], bg_bgra=(0, 0, 0, 0))
    anim_files["anim_webp_lossy_alpha.webp"] = webp_lossy_bytes
    pil_wl = Image.open(io.BytesIO(webp_lossy_bytes))
    for fi in range(2):
        pil_wl.seek(fi)
        raw_name = f"anim_webp_lossy_alpha_f{fi}.rgba"
        (OUT / raw_name).write_bytes(pil_wl.convert("RGBA").tobytes())
        anim_refs.append(f"anim_webp_lossy_alpha.webp webp 16 16 0 {fi} {[60, 70][fi]} 2 {raw_name}")

    for name, data in sorted(anim_files.items()):
        assert len(data) <= 4096, f"{name} exceeds 4 KB ({len(data)})"
        (OUT / name).write_bytes(data)
    (OUT / "refs_anim.txt").write_text("\n".join(anim_refs) + "\n", encoding="utf-8", newline="\n")

    # Malformed / truncated-mid-stream animation fixtures (frame 0 valid, later frame broken or OOB).
    bad_anim = {
        "anim_gif_corrupt_f2.gif": gif_disp_bytes[:-25],
        "anim_apng_corrupt_f2.png": apng_ops_bytes[:-40],
        "anim_apng_4billion.png": write_apng_anim(8, 8, 1, [(0, 0, 8, 8, 1, 10, 0, 0, solid_rect(8, 8, (10, 20, 30, 255)))],
                                                  fake_num_frames=4000000000),
        "anim_webp_corrupt_f2.webp": webp_ops_bytes[:-30],
        "anim_webp_oob_frame.webp": write_webp_anim(16, 16, 1, [
            (10, 10, 10, 10, 50, 0, True, webp_encode_subframe(wf1_im, lossless=True)),
        ]),
    }
    for name, data in bad_anim.items():
        (OUT / name).write_bytes(data)

    print(f"{len(files)} base + {len(extra)} extra + {len(anim_files)} anim decodable and {len(bad) + len(bad_extra) + len(bad_anim)} invalid files in {OUT}")


if __name__ == "__main__":
    main()
