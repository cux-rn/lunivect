#!/usr/bin/env python3
"""Parse Linux `nm -S --size-sort --defined-only` output into per-module size breakdowns.

Companion to tools/bench/map_size_breakdown.py (MSVC /MAP) for task T5-PERF-02.
Uses only Python stdlib and binutils/LLVM `nm` (zero new dependencies).

Also supports rendering a Markdown summary table across multiple reference configs
(accepting JSON outputs from either nm_size_breakdown.py or map_size_breakdown.py)
for CI artifacts and $GITHUB_STEP_SUMMARY.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import subprocess
import sys
from typing import Dict, List, Optional, Tuple


# Matches `nm -S --size-sort --defined-only` lines: `<addr> <size> <type> <name>`
_NM_LINE_RE = re.compile(r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([A-Za-z])\s+(\S+)(?:\s+.*)?$")

MODULE_ORDER = [
    "SDL3",
    "HarfBuzz",
    "FreeType",
    "SheenBidi",
    "libunibreak",
    "Image / Media / Audio 3P",
    "Built-in Shaders",
    "GPU: Vulkan",
    "GPU: GLES3",
    "GPU: RHI Core",
    "Lunivect::Render3D",
    "Lunivect::Scene3D",
    "Lunivect::ModelImport",
    "Lunivect::Ext::Svg",
    "Lunivect::Ext::Viewport3D",
    "Lunivect::Game2D",
    "Lunivect::Media",
    "Lunivect::Audio",
    "Lunivect::UI",
    "Lunivect::Inspect",
    "Lunivect::Layout",
    "Lunivect::Render2D (excl. shaders)",
    "Lunivect::Text",
    "Lunivect::Image",
    "Lunivect::Animation",
    "Lunivect::App",
    "Lunivect::Platform",
    "Lunivect::Core",
    "Other / CRT / Unclassified",
]


def _bucket_for_nm_type(sym_type: str) -> str:
    if sym_type in ("T", "t", "W", "w"):
        return "text"
    if sym_type in ("R", "r", "V", "v"):
        return "rdata"
    if sym_type in ("D", "d", "G", "g"):
        return "data"
    if sym_type in ("B", "b", "S", "s"):
        return "bss"
    return "other"


def _classify_shader_format(sym_name: str) -> Optional[str]:
    low = sym_name.lower()
    if "lnv_shader_" not in low:
        return None
    if low.endswith("_dxbc") or "_dxbc_" in low:
        return "dxbc"
    if low.endswith("_dxil") or "_dxil_" in low:
        return "dxil"
    if low.endswith("_spirv") or "_spirv_" in low or low.endswith("_spv"):
        return "spirv"
    if low.endswith("_msl") or "_msl_" in low:
        return "msl"
    if low.endswith("_glsl") or "_glsl_" in low:
        return "glsl"
    return "other"


def classify_symbol(sym_name: str) -> Tuple[str, Optional[str]]:
    """Classify an ELF symbol name into (module_bucket, shader_format_or_none)."""
    sh_fmt = _classify_shader_format(sym_name)
    if sh_fmt is not None:
        return "Built-in Shaders", sh_fmt

    name = sym_name.lstrip("_")
    low = name.lower()

    if name.startswith("SDL_") or low.startswith("sdl_"):
        return "SDL3", None
    if name.startswith(("hb_", "_hb_", "HB_")) or "harfbuzz" in low:
        return "HarfBuzz", None
    if name.startswith(("FT_", "TT_", "AF_", "CFF_", "PS_", "ps_", "cf2_", "ft_")) or "freetype" in low:
        return "FreeType", None
    if name.startswith(("SB", "sb_")) and (name.startswith("SB") or "bidi" in low):
        return "SheenBidi", None
    if name.startswith(("ub_", "lb_", "wb_", "gb_", "set_linebreaks", "set_wordbreaks", "set_graphemebreaks", "init_linebreak", "init_wordbreak")):
        return "libunibreak", None
    if low.startswith(("dav1d_", "opus_", "vorbis", "ogg_", "ma_", "miniaudio", "speex_", "wuffs_", "drflac_", "drmp3_", "drwav_", "signalsmith", "kiss_fft")):
        return "Image / Media / Audio 3P", None

    if low.startswith(("lnv_vk_", "lnv_gpu_vk_", "vk_", "vma")):
        return "GPU: Vulkan", None
    if low.startswith(("lnv_gles3_", "lnv_gpu_gles3_")):
        return "GPU: GLES3", None
    if low.startswith("lnv_gpu_"):
        return "GPU: RHI Core", None
    if low.startswith("lnv_r3d_"):
        return "Lunivect::Render3D", None
    if low.startswith("lnv_s3d_"):
        return "Lunivect::Scene3D", None
    if low.startswith(("lnv_model_import_", "lnv_mi_")):
        return "Lunivect::ModelImport", None
    if low.startswith("lnv_svg_"):
        return "Lunivect::Ext::Svg", None
    if low.startswith(("lnv_viewport3d_", "lnv_v3d_")):
        return "Lunivect::Ext::Viewport3D", None
    if low.startswith("lnv_g2d_"):
        return "Lunivect::Game2D", None
    if low.startswith("lnv_media_"):
        return "Lunivect::Media", None
    if low.startswith("lnv_audio_"):
        return "Lunivect::Audio", None
    if low.startswith(("lnv_layout_", "lnvl_")):
        return "Lunivect::Layout", None
    if low.startswith("lnv_inspect_"):
        return "Lunivect::Inspect", None
    if low.startswith(("lnv_ui_", "lnv_node_", "lnv_widget_", "lnv_theme_", "lnv_w", "lnv_dock_", "lnv_tree_", "lnv_table_", "lnv_prop_", "lnv_toast_", "lnv_combo_", "lnv_spin_", "lnv_rich_text_", "lnv_text_area_", "lnv_text_field_", "lnv_text_edit_")):
        return "Lunivect::UI", None
    if low.startswith(("lnv_render2d_", "lnv_r2d_", "lnv_canvas_")):
        return "Lunivect::Render2D (excl. shaders)", None
    if low.startswith(("lnv_text_", "lnv_font_", "lnv_glyph_", "lnv_locale_")):
        return "Lunivect::Text", None
    if low.startswith("lnv_image_"):
        return "Lunivect::Image", None
    if low.startswith(("lnv_anim_", "lnv_spring_")):
        return "Lunivect::Animation", None
    if low.startswith(("lnv_app_", "lnv_a11y_")):
        return "Lunivect::App", None
    if low.startswith(("lnv_platform_", "lnv_sdl_", "lnv_clip_", "lnv_dnd_", "lnv_tray_")):
        return "Lunivect::Platform", None
    if low.startswith("lnv_"):
        return "Lunivect::Core", None

    return "Other / CRT / Unclassified", None


def parse_nm_text(text: str, file_bytes: Optional[int] = None) -> Dict[str, object]:
    """Parse `nm -S --size-sort --defined-only` output into module totals."""
    section_totals: Dict[str, int] = {"text": 0, "rdata": 0, "data": 0, "bss": 0, "other": 0}
    modules: Dict[str, Dict[str, int]] = {
        m: {"text": 0, "rdata": 0, "text_plus_rdata": 0, "data": 0, "bss": 0, "other": 0, "total_on_disk": 0}
        for m in MODULE_ORDER
    }
    shader_by_format: Dict[str, int] = {"dxbc": 0, "dxil": 0, "spirv": 0, "msl": 0, "glsl": 0, "other": 0}
    seen_addr_name = set()
    parsed_symbols = 0

    for line in text.splitlines():
        m = _NM_LINE_RE.match(line)
        if not m:
            continue
        addr_hex, size_hex, sym_type, sym_name = m.group(1), m.group(2), m.group(3), m.group(4)
        size = int(size_hex, 16)
        if size == 0:
            continue
        # Deduplicate exact alias entries at the same address & symbol name.
        key = (addr_hex, sym_type, sym_name)
        if key in seen_addr_name:
            continue
        seen_addr_name.add(key)

        bucket = _bucket_for_nm_type(sym_type)
        mod, sh_fmt = classify_symbol(sym_name)
        section_totals[bucket] = section_totals.get(bucket, 0) + size
        entry = modules[mod]
        entry[bucket] = entry.get(bucket, 0) + size
        entry["text_plus_rdata"] = entry["text"] + entry["rdata"]
        entry["total_on_disk"] = entry["text"] + entry["rdata"] + entry["data"] + entry["other"]
        if sh_fmt is not None and bucket == "rdata":
            shader_by_format[sh_fmt] += size
        parsed_symbols += 1

    if parsed_symbols == 0:
        raise ValueError("no sized symbols found in `nm -S --size-sort --defined-only` output")

    shader_by_format = {k: v for k, v in shader_by_format.items() if v > 0}
    return {
        "file_bytes": file_bytes,
        "symbol_count": parsed_symbols,
        "section_totals": section_totals,
        "shader_rdata_by_format": shader_by_format,
        "modules": modules,
    }


def _fmt_kib(n: int) -> str:
    return f"{n / 1024.0:.1f} KiB"


def _fmt_mib(n: int) -> str:
    return f"{n / (1024.0 * 1024.0):.2f} MiB"


def _extract_file_bytes(entry: Dict[str, object]) -> int:
    # Support both nm_size_breakdown.py (file_bytes) and map_size_breakdown.py (dual_backend.exe_bytes).
    if "file_bytes" in entry and entry["file_bytes"] is not None:
        return int(entry["file_bytes"])  # type: ignore[arg-type]
    if "exe_bytes" in entry and entry["exe_bytes"] is not None:
        return int(entry["exe_bytes"])  # type: ignore[arg-type]
    if "dual_backend" in entry and isinstance(entry["dual_backend"], dict):
        return _extract_file_bytes(entry["dual_backend"])
    return 0


def _extract_sections(entry: Dict[str, object]) -> Dict[str, int]:
    if "section_totals" in entry and isinstance(entry["section_totals"], dict):
        return entry["section_totals"]  # type: ignore[return-value]
    if "dual_backend" in entry and isinstance(entry["dual_backend"], dict):
        return _extract_sections(entry["dual_backend"])
    return {}


def _extract_modules(entry: Dict[str, object]) -> Dict[str, Dict[str, int]]:
    if "modules" in entry and isinstance(entry["modules"], dict):
        return entry["modules"]  # type: ignore[return-value]
    if "dual_backend" in entry and isinstance(entry["dual_backend"], dict):
        return _extract_modules(entry["dual_backend"])
    return {}


def render_summary_markdown(title: str, configs: List[Tuple[str, Dict[str, object]]], commit: str, date_str: str) -> str:
    lines = [
        f"## {title}",
        "",
        f"- Date: `{date_str}` | Commit: `{commit}` | Report-only (non-blocking, `T5-PERF-02`)",
        "",
        "| Config | File size | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` |",
        "| --- | ---: | ---: | ---: | ---: | ---: |",
    ]
    for label, data in configs:
        fb = _extract_file_bytes(data)
        sec = _extract_sections(data)
        lines.append(
            f"| `{label}` | **{_fmt_mib(fb)}** ({fb:,} B) | {_fmt_kib(sec.get('text', 0))} | "
            f"{_fmt_kib(sec.get('rdata', 0))} | {_fmt_kib(sec.get('data', 0))} | {_fmt_kib(sec.get('bss', 0))} |"
        )

    all_mods: List[str] = []
    for _, data in configs:
        for mod, st in _extract_modules(data).items():
            if st.get("text_plus_rdata", 0) > 0 and mod not in all_mods:
                all_mods.append(mod)

    if all_mods:
        header = "| Module (`.text`+`.rodata`/`.rdata`) | " + " | ".join(f"`{lbl}`" for lbl, _ in configs) + " |"
        sep = "| --- | " + " | ".join("---:" for _ in configs) + " |"
        lines.extend(["", header, sep])
        for mod in all_mods:
            vals = []
            for _, data in configs:
                st = _extract_modules(data).get(mod, {})
                vals.append(_fmt_kib(int(st.get("text_plus_rdata", 0))))
            lines.append(f"| {mod} | " + " | ".join(vals) + " |")
    lines.append("")
    return "\n".join(lines)


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Analyze Linux ELF size breakdown using `nm --size-sort`.")
    ap.add_argument("--binary", help="Path to ELF binary (.so or executable) to inspect via `nm`")
    ap.add_argument("--nm-file", help="Path to pre-captured `nm -S --size-sort --defined-only` text")
    ap.add_argument("--nm-tool", default="nm", help="nm executable name/path (default: nm)")
    ap.add_argument("--file-bytes", type=int, help="Override exact on-disk file size in bytes")
    ap.add_argument("--commit", default="unknown", help="Git commit SHA")
    ap.add_argument("--date", default=datetime.date.today().isoformat(), help="Date YYYY-MM-DD")
    ap.add_argument("--json-out", help="Write structured JSON breakdown")
    ap.add_argument("--summary-title", default="Binary Size Breakdown", help="Title for --md-summary")
    ap.add_argument(
        "--summary-input",
        action="append",
        default=[],
        help="Render Markdown table across configs: label=path/to/breakdown.json (repeatable)",
    )
    ap.add_argument("--md-out", help="Write Markdown summary table to file")
    args = ap.parse_args(argv)

    if args.summary_input:
        configs: List[Tuple[str, Dict[str, object]]] = []
        for item in args.summary_input:
            if "=" not in item:
                ap.error(f"--summary-input must be label=path, got {item!r}")
            lbl, path_str = item.split("=", 1)
            data = json.loads(pathlib.Path(path_str).read_text(encoding="utf-8"))
            configs.append((lbl, data))
        md = render_summary_markdown(args.summary_title, configs, commit=args.commit, date_str=args.date)
        if args.md_out:
            out_m = pathlib.Path(args.md_out)
            out_m.parent.mkdir(parents=True, exist_ok=True)
            out_m.write_text(md, encoding="utf-8", newline="\n")
        else:
            sys.stdout.write(md)
        return 0

    if not args.binary and not args.nm_file:
        ap.error("provide --binary, --nm-file, or --summary-input")

    file_bytes = args.file_bytes
    if args.nm_file:
        nm_text = pathlib.Path(args.nm_file).read_text(encoding="utf-8", errors="replace")
    else:
        bin_path = pathlib.Path(args.binary)
        if file_bytes is None:
            file_bytes = bin_path.stat().st_size
        res = subprocess.run(
            [args.nm_tool, "-S", "--size-sort", "--defined-only", str(bin_path)],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        if res.returncode != 0:
            print(f"nm_size_breakdown: {args.nm_tool} failed ({res.returncode}): {res.stderr.strip()}", file=sys.stderr)
            return res.returncode or 1
        nm_text = res.stdout

    parsed = parse_nm_text(nm_text, file_bytes=file_bytes)
    payload: Dict[str, object] = {"commit": args.commit, "date": args.date, **parsed}

    if args.json_out:
        out_p = pathlib.Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    else:
        for mod in MODULE_ORDER:
            st = parsed["modules"][mod]  # type: ignore[index]
            if st["text_plus_rdata"] > 0:
                print(f"{mod:36s} text={_fmt_kib(st['text']):>10s}  rdata={_fmt_kib(st['rdata']):>10s}  sum={_fmt_kib(st['text_plus_rdata']):>10s}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
