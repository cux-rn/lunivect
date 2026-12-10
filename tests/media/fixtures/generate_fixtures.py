#!/usr/bin/env python3
"""
Generate 100% programmatically synthesized, royalty-free AV1 CI test fixtures (ADR-0008 OQ-3).
SPDX-License-Identifier: MIT

Usage:
    python tests/media/fixtures/generate_fixtures.py --ffmpeg <path-to-ffmpeg>

Outputs under tests/media/fixtures/:
  - av1_bt709_8bit_gop15.ivf  (128x64, 30 fps, 30 frames, GOP=15, 8-bit I420, BT.709 limited)
  - av1_bt601_8bit_gop15.mp4  (128x64, 30 fps, 30 frames, GOP=15, 8-bit I420, BT.601 limited, MP4 av01)
  - av1_bt709_10bit_gop15.ivf (128x64, 30 fps, 15 frames, GOP=15, 10-bit I420_10LE, BT.709 limited)
"""
import argparse
import hashlib
import math
import os
import struct
import subprocess
import tempfile


def rgb_to_yuv_limited(r, g, b, kr, kb, bits):
    kg = 1.0 - kr - kb
    y = kr * r + kg * g + kb * b
    cb = (b - y) / (2.0 * (1.0 - kb))
    cr = (r - y) / (2.0 * (1.0 - kr))
    if bits == 10:
        yi = int(math.floor(64.0 + y * 876.0 + 0.5))
        ui = int(math.floor(512.0 + cb * 896.0 + 0.5))
        vi = int(math.floor(512.0 + cr * 896.0 + 0.5))
        mx = 1023
    else:
        yi = int(math.floor(16.0 + y * 219.0 + 0.5))
        ui = int(math.floor(128.0 + cb * 224.0 + 0.5))
        vi = int(math.floor(128.0 + cr * 224.0 + 0.5))
        mx = 255
    return max(0, min(mx, yi)), max(0, min(mx, ui)), max(0, min(mx, vi))


def synth_yuv420_frames(width, height, num_frames, kr, kb, bits):
    """Synthesize 4 static top color bars (R, G, B, W) + bottom per-frame luma step."""
    bars = [
        rgb_to_yuv_limited(1.0, 0.0, 0.0, kr, kb, bits),
        rgb_to_yuv_limited(0.0, 1.0, 0.0, kr, kb, bits),
        rgb_to_yuv_limited(0.0, 0.0, 1.0, kr, kb, bits),
        rgb_to_yuv_limited(1.0, 1.0, 1.0, kr, kb, bits),
    ]
    cw, ch = width // 2, height // 2
    out = bytearray()
    for fi in range(num_frames):
        # Distinct per-frame gray luma in bottom half so exact seeks can be verified visually/numerically
        gray = (fi + 1) / float(num_frames + 1)
        by, bu, bv = rgb_to_yuv_limited(gray, gray, gray, kr, kb, bits)
        if bits == 8:
            y_plane = bytearray(width * height)
            u_plane = bytearray(cw * ch)
            v_plane = bytearray(cw * ch)
            for y in range(height):
                for x in range(width):
                    if y < height // 2:
                        yv = bars[(x * 4) // width][0]
                    else:
                        yv = by
                    y_plane[y * width + x] = yv
            for y in range(ch):
                for x in range(cw):
                    if y < ch // 2:
                        _, uv, vv = bars[(x * 4) // cw]
                    else:
                        uv, vv = bu, bv
                    u_plane[y * cw + x] = uv
                    v_plane[y * cw + x] = vv
            out += y_plane + u_plane + v_plane
        else:
            y_plane = bytearray(width * height * 2)
            u_plane = bytearray(cw * ch * 2)
            v_plane = bytearray(cw * ch * 2)
            for y in range(height):
                for x in range(width):
                    yv = bars[(x * 4) // width][0] if y < height // 2 else by
                    struct.pack_into("<H", y_plane, (y * width + x) * 2, yv)
            for y in range(ch):
                for x in range(cw):
                    if y < ch // 2:
                        _, uv, vv = bars[(x * 4) // cw]
                    else:
                        uv, vv = bu, bv
                    struct.pack_into("<H", u_plane, (y * cw + x) * 2, uv)
                    struct.pack_into("<H", v_plane, (y * cw + x) * 2, vv)
            out += y_plane + u_plane + v_plane
    return bytes(out)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def run_encode(ffmpeg, raw_bytes, pix_fmt, width, height, fps, out_path, extra_args):
    with tempfile.NamedTemporaryFile(suffix=".yuv", delete=False) as tf:
        tf.write(raw_bytes)
        raw_path = tf.name
    try:
        cmd = [
            ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
            "-f", "rawvideo", "-pix_fmt", pix_fmt,
            "-s", f"{width}x{height}", "-r", str(fps), "-i", raw_path,
            "-c:v", "libaom-av1", "-crf", "4", "-b:v", "0", "-cpu-used", "6",
            "-g", "15", "-keyint_min", "15", "-lag-in-frames", "0",
            "-aom-params", "enable-cdef=0:enable-restoration=0",
        ] + extra_args + [out_path]
        subprocess.run(cmd, check=True)
    finally:
        if os.path.exists(raw_path):
            os.remove(raw_path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--out", default=os.path.dirname(os.path.abspath(__file__)))
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    ver_line = subprocess.check_output([args.ffmpeg, "-version"], text=True).splitlines()[0]

    specs = [
        (
            "av1_bt709_8bit_gop15.ivf", 128, 64, 30, 30, 0.2126, 0.0722, 8, "yuv420p",
            ["-vf", "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709:range=tv",
             "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709", "-color_range", "tv", "-f", "ivf"],
        ),
        (
            "av1_bt601_8bit_gop15.mp4", 128, 64, 30, 30, 0.299, 0.114, 8, "yuv420p",
            ["-vf", "setparams=color_primaries=smpte170m:color_trc=bt709:colorspace=smpte170m:range=tv",
             "-colorspace", "smpte170m", "-color_trc", "bt709", "-color_primaries", "smpte170m", "-color_range", "tv",
             "-movflags", "+faststart", "-f", "mp4"],
        ),
        (
            "av1_bt709_10bit_gop15.ivf", 128, 64, 15, 30, 0.2126, 0.0722, 10, "yuv420p10le",
            ["-vf", "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709:range=tv",
             "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709", "-color_range", "tv", "-f", "ivf"],
        ),
    ]

    print(f"Encoder: {ver_line}")
    for name, w, h, nf, fps, kr, kb, bits, pix_fmt, extra in specs:
        raw = synth_yuv420_frames(w, h, nf, kr, kb, bits)
        dst = os.path.join(args.out, name)
        run_encode(args.ffmpeg, raw, pix_fmt, w, h, fps, dst, extra)
        sz = os.path.getsize(dst)
        h256 = sha256_file(dst)
        print(f"  {name}: {sz} bytes, sha256={h256}")


if __name__ == "__main__":
    main()
