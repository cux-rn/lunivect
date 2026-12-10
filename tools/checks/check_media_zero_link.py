#!/usr/bin/env python3
"""Verify LNV_ENABLE_MEDIA=OFF zero-linking & Opus decoder-only isolation (ADR-0015 §4, PR #113 #1).

Checks:
  1. Linker map file (MSVC/lld-link /MAP, GNU ld -Wl,-Map, Apple ld64 -Wl,-map):
     - Default (OFF mode): asserts ZERO object files / symbols from media_*, lnv_dr_libs,
       lnv_ogg, lnv_opus, lnv_vorbis, or src/media/.
     - --expect-present (ON counter-proof): asserts media & codec objects ARE present, AND
       asserts ZERO Opus encoder symbols (opus_encode*, silk_Encode*, silk_InitEncoder).
  2. Dynamic dependency table (optional --binary):
     - Windows PE import table: asserts zero mfplat.dll, mfreadwrite.dll, mf.dll, avcodec*,
       avformat*, avutil*, swresample* (even in MEDIA=ON, MF must be delay-loaded!).
     - Linux (readelf -d DT_NEEDED): asserts zero libavcodec/libavformat/libavutil/libswresample/
       libopus/libvorbis/libogg.
     - macOS (otool -L): asserts zero AVFoundation/CoreMedia/VideoToolbox (and AudioToolbox if
       --no-audio is passed).

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import struct
import subprocess
import sys


FORBIDDEN_MEDIA_MAP_PATTERNS = [
    r"lunivect_media",
    r"media_source\.c",
    r"media_metadata\.c",
    r"media_decoder\.c",
    r"media_dec_drlibs\.c",
    r"media_dec_xiph\.c",
    r"media_dec_platform\.c",
    r"media_video_demux\.c",
    r"media_video_dav1d\.c",
    r"media_video_mf\.c",
    r"media_video_apple\.m",
    r"media_video_android\.c",
    r"media_video_ffmpeg\.c",
    r"media_video\.c",
    r"media_subtitle\.c",
    r"media_player\.c",
    r"audio_feeder\.c",
    r"\blnv_ogg\b",
    r"\blnv_opus\b",
    r"\blnv_vorbis\b",
    r"\blnv_dav1d\b",
    r"\bdav1d_open\b",
    r"\bdrwav_init\b",
    r"\bdrflac_open\b",
    r"\bdrmp3_init\b",
    r"\blnv_media_source_open",
]

EXPECTED_MEDIA_ON_GROUPS = {
    "media_core": [r"media_source", r"lnv_media_source_open"],
    "dr_libs":    [r"media_dec_drlibs", r"drwav_", r"drflac_", r"drmp3_"],
    "ogg":        [r"lnv_ogg", r"ogg_sync_init", r"framing\.c"],
    "opus":       [r"lnv_opus", r"opus_multistream_decoder_create", r"opus_decoder\.c"],
    "vorbis":     [r"lnv_vorbis", r"ov_open_callbacks", r"vorbisfile\.c"],
    "dav1d":      [r"lnv_dav1d", r"dav1d_open", r"media_video_dav1d"],
}

FORBIDDEN_OPUS_ENC_PATTERNS = [
    r"\bopus_encode\b",
    r"\bopus_encode_float\b",
    r"\bopus_encoder_create\b",
    r"\bsilk_Encode\b",
    r"\bsilk_InitEncoder\b",
]


def parse_pe_imports(path: pathlib.Path) -> list[str]:
    """Minimal pure-Python PE32/PE32+ import DLL name extractor (zero external tools required)."""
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
    if dd_off + 16 > len(data):
        return []
    imp_rva, imp_sz = struct.unpack_from("<II", data, dd_off + 8)
    if imp_rva == 0 or imp_sz == 0:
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

    off = rva_to_off(imp_rva)
    if off is None:
        return []
    dlls = []
    while off + 20 <= len(data):
        orig_ft, ts, fwd, name_rva, ft = struct.unpack_from("<IIIII", data, off)
        if orig_ft == 0 and name_rva == 0 and ft == 0:
            break
        noff = rva_to_off(name_rva)
        if noff is not None:
            end = data.find(b"\x00", noff)
            if end != -1:
                dlls.append(data[noff:end].decode("ascii", errors="replace").lower())
        off += 20
    return dlls


def check_binary_deps(binary: pathlib.Path, no_audio: bool, no_platform: bool, expect_present: bool, errors: list[str]) -> None:
    if not binary.is_file():
        errors.append(f"binary not found: {binary}")
        return
    if sys.platform == "win32":
        dlls = parse_pe_imports(binary)
        forbidden = ("mfplat.dll", "mfreadwrite.dll", "mf.dll",
                     "avcodec", "avformat", "avutil", "swresample")
        for d in dlls:
            for bad in forbidden:
                if bad in d:
                    errors.append(f"{binary.name}: forbidden static PE import '{d}'")
    elif sys.platform == "darwin":
        out = subprocess.check_output(["otool", "-L", str(binary)], text=True)
        # FFmpeg must never be statically/directly linked on macOS even in MEDIA=ON builds.
        always_forbidden = ["libavcodec", "libavformat", "libavutil", "libswresample"]
        for bad in always_forbidden:
            if bad in out:
                errors.append(f"{binary.name}: forbidden Mach-O dependency '{bad}'")
        if expect_present:
            # Counter-proof (MEDIA=ON on macOS): AVFoundation & VideoToolbox must be linked.
            for req in ("AVFoundation", "VideoToolbox"):
                if req not in out:
                    errors.append(f"{binary.name}: --expect-present failed: expected Mach-O framework '{req}' not found")
        else:
            # Note: third_party/SDL3/CMakeLists.txt:2767 unconditionally links CoreMedia via SDL3's
            # corevideo dependency when LNV_ENABLE_PLATFORM=ON; only require CoreMedia absent when --no-platform.
            forbidden = ["AVFoundation", "VideoToolbox"]
            if no_platform:
                forbidden.append("CoreMedia")
            if no_audio:
                forbidden.append("AudioToolbox")
            for bad in forbidden:
                if bad in out:
                    errors.append(f"{binary.name}: forbidden Mach-O dependency '{bad}'")
    else:
        out = subprocess.check_output(["readelf", "-d", str(binary)], text=True)
        forbidden = ("libavcodec", "libavformat", "libavutil", "libswresample",
                     "libopus", "libvorbis", "libogg", "libdav1d")
        for line in out.splitlines():
            if "(NEEDED)" in line:
                for bad in forbidden:
                    if bad in line:
                        errors.append(f"{binary.name}: forbidden ELF DT_NEEDED '{bad}' ({line.strip()})")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--map", dest="map_file", help="Path to linker map file")
    ap.add_argument("--binary", help="Path to executable/shared library for dynamic import inspection")
    ap.add_argument("--expect-present", action="store_true",
                    help="Counter-proof mode (MEDIA=ON): assert media/codec objects ARE in map and Opus encoder is ABSENT")
    ap.add_argument("--no-audio", action="store_true",
                    help="Also assert macOS AudioToolbox is absent (when LNV_ENABLE_AUDIO=OFF)")
    ap.add_argument("--no-platform", action="store_true",
                    help="Also assert macOS CoreMedia is absent (when LNV_ENABLE_PLATFORM=OFF; SDL3 corevideo links it)")
    args = ap.parse_args(argv)

    errors: list[str] = []

    if args.map_file:
        mp = pathlib.Path(args.map_file)
        if not mp.is_file():
            errors.append(f"map file not found: {mp}")
        else:
            text = mp.read_text(encoding="utf-8", errors="replace")
            if args.expect_present:
                for grp, pats in EXPECTED_MEDIA_ON_GROUPS.items():
                    if not any(re.search(p, text) for p in pats):
                        errors.append(f"{mp.name}: --expect-present failed: group '{grp}' not found in map")
                for pat in FORBIDDEN_OPUS_ENC_PATTERNS:
                    m = re.search(pat, text)
                    if m:
                        errors.append(f"{mp.name}: forbidden Opus encoder symbol '{m.group(0)}' linked into production target")
            else:
                for pat in FORBIDDEN_MEDIA_MAP_PATTERNS:
                    m = re.search(pat, text)
                    if m:
                        errors.append(f"{mp.name}: forbidden Media object/symbol '{m.group(0)}' found in MEDIA=OFF build")

    if args.binary:
        check_binary_deps(pathlib.Path(args.binary), args.no_audio, args.no_platform, args.expect_present, errors)

    if errors:
        print("check_media_zero_link FAILED:", file=sys.stderr)
        for e in errors:
            print(f"  {e}", file=sys.stderr)
        return 1

    mode = "MEDIA=ON (--expect-present + no-opus-enc)" if args.expect_present else "MEDIA=OFF (zero-link)"
    print(f"check_media_zero_link OK [{mode}]")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
