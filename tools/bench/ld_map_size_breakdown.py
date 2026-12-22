#!/usr/bin/env python3
"""Parse GNU ld `-Wl,-Map=...` files into per-module ELF size breakdowns.

Replaces symbol-heuristic attribution for Linux shared libraries (`T5-PERF-04`),
attributing `.text`, `.rodata`, `.data`, and `.bss` directly by object/archive path
(eliminating the multi-MiB unclassified bucket) and optionally reporting stripped
on-disk size using `strip --strip-unneeded` on a temporary copy.

Uses only Python stdlib and binutils `strip` (zero new dependencies).
SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple

MODULE_ORDER = [
    "SDL3",
    "HarfBuzz",
    "FreeType",
    "SheenBidi",
    "libunibreak",
    "Image / Media / Audio 3P",
    "Built-in Shaders",
    "GPU: Vulkan",
    "GPU: D3D12",
    "GPU: D3D11",
    "GPU: GLES3",
    "GPU: RHI Core",
    "Lunivect::Render3D",
    "Lunivect::Scene3D",
    "Lunivect::ModelImport",
    "Lunivect::Game2D",
    "Lunivect::Media",
    "Lunivect::Audio",
    "Lunivect::UI",
    "Lunivect::Layout",
    "Lunivect::Render2D (excl. shaders)",
    "Lunivect::Text",
    "Lunivect::Image",
    "Lunivect::Animation",
    "Lunivect::App",
    "Lunivect::Platform",
    "Lunivect::Ext",
    "Lunivect::Core",
    "CRT / OS / Linker",
]

# Input section line inside the linker map:
#   Single-line: " .text.foo  0x0000000000010000  0x40 path/to/lib.a(obj.o)"
#   Wrapped:     " .text.very_long_section_name\n                0x0000000000010000  0x40 path/to/obj.o"
_SEC_ONE_LINE_RE = re.compile(
    r"^\s(\.[^\s]+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(.+?)\s*$"
)
_SEC_NAME_ONLY_RE = re.compile(r"^\s(\.[^\s]+)\s*$")
_SEC_CONT_RE = re.compile(
    r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(.+?)\s*$"
)
# Output section header at column 0: ".text   0x0000...  0x..."
_OUT_SEC_RE = re.compile(r"^(\.[A-Za-z0-9_.\-]+)\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+")
_OUT_SEC_CONT_RE = re.compile(r"^(\.[A-Za-z0-9_.\-]+)\s*$")


def _bucket_for_output_section(out_sec: str) -> Optional[str]:
    if out_sec in (".text", ".init", ".fini", ".plt", ".plt.got", ".plt.sec"):
        return "text"
    if out_sec.startswith(".rodata") or out_sec in (".eh_frame", ".eh_frame_hdr", ".gcc_except_table"):
        return "rdata"
    if out_sec.startswith((".data", ".init_array", ".fini_array", ".got", ".dynamic", ".ctors", ".dtors")):
        return "data"
    if out_sec.startswith((".bss", ".tbss")):
        return "bss"
    if out_sec in (".comment", ".note", ".shstrtab", ".symtab", ".strtab") or out_sec.startswith((".debug", ".note.")):
        return None
    return "other"


def _classify_shader_format(in_sec: str, obj_norm: str) -> Optional[str]:
    low = in_sec.lower()
    obj_l = obj_norm.lower()
    if "lnv_shader_" not in low and "/shaders/" not in obj_l and "shader" not in obj_l:
        return None
    # Distinguish generated shader tables from render logic files whose name lacks shader_gen/shaders_.
    if "lnv_shader_" in low or "_shader_data" in obj_l or "_shaders_" in obj_l or "shaders.c" in obj_l or "shader_table" in obj_l:
        if "_dxbc" in low:
            return "dxbc"
        if "_dxil" in low:
            return "dxil"
        if "_spirv" in low or low.endswith("_spv"):
            return "spirv"
        if "_msl" in low:
            return "msl"
        if "_glsl" in low:
            return "glsl"
        if "lnv_shader_" in low or "_shaders_" in obj_l or "shaders.c" in obj_l:
            return "other"
    return None


def classify_object(in_sec: str, obj_path: str) -> Tuple[str, Optional[str]]:
    """Classify a GNU ld input section + archive/object path into (module, shader_format)."""
    norm = obj_path.replace("\\", "/")
    low = norm.lower()
    # Extract member name inside archive(...) if present for finer matching.
    if "(" in norm and norm.endswith(")"):
        arch, member = norm[:-1].split("(", 1)
        arch_l = arch.lower()
        mem_l = member.lower()
    else:
        arch_l = ""
        mem_l = low

    # Shader data sections placed in .rodata.
    sh_fmt = _classify_shader_format(in_sec, mem_l)
    if sh_fmt is not None and (in_sec.startswith(".rodata") or "lnv_shader_" in in_sec.lower()):
        return "Built-in Shaders", sh_fmt

    if "libsdl3" in arch_l or "sdl3-static" in low or "/third_party/sdl3/" in low or mem_l.startswith("sdl_"):
        return "SDL3", None
    if "harfbuzz" in low or "lnv_harfbuzz" in arch_l:
        return "HarfBuzz", None
    if "freetype" in low or "lnv_freetype" in arch_l:
        return "FreeType", None
    if "sheenbidi" in low or "lnv_sheenbidi" in arch_l:
        return "SheenBidi", None
    if "unibreak" in low or "libunibreak" in low or "lnv_unibreak" in arch_l:
        return "libunibreak", None
    if any(k in low for k in (
        "lnv_dav1d", "dav1d", "lnv_opus", "libopus", "lnv_vorbis", "vorbis",
        "lnv_ogg", "libogg", "miniaudio", "speex", "wuffs", "dr_libs", "drlibs",
        "signalsmith", "kissfft", "cgltf", "libpng", "stb_",
    )):
        return "Image / Media / Audio 3P", None
    if any(k in low for k in ("lnv_volk", "volk_impl", "lnv_vma", "vma_impl")):
        return "GPU: Vulkan", None
    if any(k in low for k in ("lnv_d3d12ma", "d3d12ma")):
        return "GPU: D3D12", None

    # Lunivect module libraries or direct CMake object paths (src/<module>/...).
    if "src/gpu/vulkan/" in low or ("lunivect_gpu" in arch_l and "vulkan" in mem_l):
        return "GPU: Vulkan", None
    if "src/gpu/d3d12/" in low or ("lunivect_gpu" in arch_l and "d3d12" in mem_l):
        return "GPU: D3D12", None
    if "src/gpu/d3d11/" in low or ("lunivect_gpu" in arch_l and "d3d11" in mem_l):
        return "GPU: D3D11", None
    if "src/gpu/gles3/" in low or ("lunivect_gpu" in arch_l and "gles3" in mem_l):
        return "GPU: GLES3", None
    if "src/gpu/" in low or "lunivect_gpu" in arch_l:
        return "GPU: RHI Core", None
    if "src/render3d/" in low or "lunivect_render3d" in arch_l:
        return "Lunivect::Render3D", None
    if "src/scene3d/" in low or "lunivect_scene3d" in arch_l:
        return "Lunivect::Scene3D", None
    if "src/model_import/" in low or "lunivect_model_import" in arch_l:
        return "Lunivect::ModelImport", None
    if "src/game2d/" in low or "lunivect_game2d" in arch_l:
        return "Lunivect::Game2D", None
    if "src/media/" in low or "lunivect_media" in arch_l:
        return "Lunivect::Media", None
    if "src/audio/" in low or "lunivect_audio" in arch_l:
        return "Lunivect::Audio", None
    if "src/ui/" in low or "lunivect_ui" in arch_l:
        return "Lunivect::UI", None
    if "src/layout/" in low or "lunivect_layout" in arch_l:
        return "Lunivect::Layout", None
    if "src/render2d/" in low or "lunivect_render2d" in arch_l:
        return "Lunivect::Render2D (excl. shaders)", None
    if "src/text/" in low or "lunivect_text" in arch_l:
        return "Lunivect::Text", None
    if "src/image/" in low or "lunivect_image" in arch_l:
        return "Lunivect::Image", None
    if "src/animation/" in low or "lunivect_animation" in arch_l:
        return "Lunivect::Animation", None
    if "src/app/" in low or "lunivect_app" in arch_l:
        return "Lunivect::App", None
    if "src/platform/" in low or "lunivect_platform" in arch_l:
        return "Lunivect::Platform", None
    if "src/ext/" in low or "lunivect_ext" in arch_l:
        return "Lunivect::Ext", None
    if "src/core/" in low or "lunivect_core" in arch_l:
        return "Lunivect::Core", None

    # Handle inline fill/padding or linker-synthesized lines.
    return "CRT / OS / Linker", None


def parse_ld_map_text(
    text: str,
    file_bytes: Optional[int] = None,
    stripped_bytes: Optional[int] = None,
) -> Dict[str, object]:
    """Parse GNU ld `-Wl,-Map=...` text into structured section and module totals."""
    section_totals: Dict[str, int] = {"text": 0, "rdata": 0, "data": 0, "bss": 0, "other": 0}
    modules: Dict[str, Dict[str, int]] = {
        m: {"text": 0, "rdata": 0, "text_plus_rdata": 0, "data": 0, "bss": 0, "other": 0, "total_on_disk": 0}
        for m in MODULE_ORDER
    }
    shader_by_format: Dict[str, int] = {"dxbc": 0, "dxil": 0, "spirv": 0, "msl": 0, "glsl": 0, "other": 0}

    in_memory_map = False
    cur_out_sec: Optional[str] = None
    cur_bucket: Optional[str] = None
    pending_in_sec: Optional[str] = None
    entry_count = 0

    for raw_line in text.splitlines():
        if raw_line.startswith("Linker script and memory map"):
            in_memory_map = True
            continue
        if not in_memory_map:
            continue
        if raw_line.startswith(("OUTPUT(", "Cross Reference Table")):
            break

        # Top-level output section header at column 0.
        if raw_line and raw_line[0] == ".":
            pending_in_sec = None
            m_out = _OUT_SEC_RE.match(raw_line)
            if m_out:
                cur_out_sec = m_out.group(1)
                cur_bucket = _bucket_for_output_section(cur_out_sec)
            else:
                m_out_c = _OUT_SEC_CONT_RE.match(raw_line)
                if m_out_c:
                    cur_out_sec = m_out_c.group(1)
                    cur_bucket = _bucket_for_output_section(cur_out_sec)
            continue

        if cur_bucket is None or cur_out_sec is None:
            pending_in_sec = None
            continue

        # Handle wrapped input section name line followed by addr/size/object line.
        if pending_in_sec is not None:
            m_cont = _SEC_CONT_RE.match(raw_line)
            if m_cont:
                size = int(m_cont.group(2), 16)
                obj = m_cont.group(3)
                in_sec = pending_in_sec
                pending_in_sec = None
                if size > 0 and not obj.startswith("load address "):
                    mod, sh_fmt = classify_object(in_sec, obj)
                    section_totals[cur_bucket] = section_totals.get(cur_bucket, 0) + size
                    e = modules[mod]
                    e[cur_bucket] = e.get(cur_bucket, 0) + size
                    e["text_plus_rdata"] = e["text"] + e["rdata"]
                    e["total_on_disk"] = e["text"] + e["rdata"] + e["data"] + e["other"]
                    if sh_fmt is not None and cur_bucket == "rdata":
                        shader_by_format[sh_fmt] += size
                    entry_count += 1
                continue
            pending_in_sec = None

        m_one = _SEC_ONE_LINE_RE.match(raw_line)
        if m_one:
            in_sec = m_one.group(1)
            size = int(m_one.group(3), 16)
            obj = m_one.group(4)
            if size > 0 and not obj.startswith("load address "):
                mod, sh_fmt = classify_object(in_sec, obj)
                section_totals[cur_bucket] = section_totals.get(cur_bucket, 0) + size
                e = modules[mod]
                e[cur_bucket] = e.get(cur_bucket, 0) + size
                e["text_plus_rdata"] = e["text"] + e["rdata"]
                e["total_on_disk"] = e["text"] + e["rdata"] + e["data"] + e["other"]
                if sh_fmt is not None and cur_bucket == "rdata":
                    shader_by_format[sh_fmt] += size
                entry_count += 1
            continue

        m_name = _SEC_NAME_ONLY_RE.match(raw_line)
        if m_name:
            pending_in_sec = m_name.group(1)

    if entry_count == 0:
        raise ValueError("no input section entries found in GNU ld linker map")

    shader_by_format = {k: v for k, v in shader_by_format.items() if v > 0}
    return {
        "source": "gnu-ld-map",
        "file_bytes": file_bytes,
        "stripped_bytes": stripped_bytes,
        "entry_count": entry_count,
        "section_totals": section_totals,
        "shader_rdata_by_format": shader_by_format,
        "modules": modules,
    }


def measure_stripped_bytes(binary_path: pathlib.Path, strip_tool: str) -> int:
    with tempfile.TemporaryDirectory() as td:
        tmp_out = pathlib.Path(td) / binary_path.name
        shutil.copy2(binary_path, tmp_out)
        res = subprocess.run(
            [strip_tool, "--strip-unneeded", str(tmp_out)],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"{strip_tool} failed ({res.returncode}): {res.stderr.strip()}")
        return tmp_out.stat().st_size


def _fmt_kib(n: int) -> str:
    return f"{n / 1024.0:.1f} KiB"


def _fmt_mib(n: int) -> str:
    return f"{n / (1024.0 * 1024.0):.2f} MiB"


def render_summary_markdown(title: str, configs: List[Tuple[str, Dict[str, object]]], commit: str, date_str: str) -> str:
    has_stripped = any(d.get("stripped_bytes") is not None for _, d in configs)
    lines = [
        f"## {title}",
        "",
        f"- Date: `{date_str}` | Commit: `{commit}` | Report-only (`T5-PERF-04`)",
        "",
    ]
    if has_stripped:
        lines.append("| Config | File size | Stripped | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` |")
        lines.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: |")
    else:
        lines.append("| Config | File size | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` |")
        lines.append("| --- | ---: | ---: | ---: | ---: | ---: |")

    for label, data in configs:
        fb = int(data.get("file_bytes") or 0)
        sb = data.get("stripped_bytes")
        sec = data.get("section_totals", {})
        if has_stripped:
            s_col = f"**{_fmt_mib(int(sb))}** ({int(sb):,} B)" if sb is not None else "n/a"
            lines.append(
                f"| `{label}` | **{_fmt_mib(fb)}** ({fb:,} B) | {s_col} | {_fmt_kib(sec.get('text', 0))} | "
                f"{_fmt_kib(sec.get('rdata', 0))} | {_fmt_kib(sec.get('data', 0))} | {_fmt_kib(sec.get('bss', 0))} |"
            )
        else:
            lines.append(
                f"| `{label}` | **{_fmt_mib(fb)}** ({fb:,} B) | {_fmt_kib(sec.get('text', 0))} | "
                f"{_fmt_kib(sec.get('rdata', 0))} | {_fmt_kib(sec.get('data', 0))} | {_fmt_kib(sec.get('bss', 0))} |"
            )

    all_mods: List[str] = []
    for _, data in configs:
        for mod, st in data.get("modules", {}).items():
            if st.get("text_plus_rdata", 0) > 0 and mod not in all_mods:
                all_mods.append(mod)

    if all_mods:
        header = "| Module (`.text`+`.rodata`/`.rdata`) | " + " | ".join(f"`{lbl}`" for lbl, _ in configs) + " |"
        sep = "| --- | " + " | ".join("---:" for _ in configs) + " |"
        lines.extend(["", header, sep])
        for mod in all_mods:
            vals = [_fmt_kib(int(data.get("modules", {}).get(mod, {}).get("text_plus_rdata", 0))) for _, data in configs]
            lines.append(f"| {mod} | " + " | ".join(vals) + " |")
    lines.append("")
    return "\n".join(lines)


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Analyze Linux ELF size breakdown using GNU ld linker map.")
    ap.add_argument("--map", dest="map_file", help="Path to GNU ld `-Wl,-Map=...` file")
    ap.add_argument("--binary", help="Path to ELF binary (.so or executable) for file and stripped sizes")
    ap.add_argument("--strip", action="store_true", help="Report stripped size via `strip --strip-unneeded` on a temp copy")
    ap.add_argument("--strip-tool", default="strip", help="strip executable name/path (default: strip)")
    ap.add_argument("--file-bytes", type=int, help="Override exact on-disk file size in bytes")
    ap.add_argument("--stripped-bytes", type=int, help="Override stripped file size in bytes")
    ap.add_argument("--commit", default="unknown", help="Git commit SHA")
    ap.add_argument("--date", default=datetime.date.today().isoformat(), help="Date YYYY-MM-DD")
    ap.add_argument("--json-out", help="Write structured JSON breakdown")
    ap.add_argument("--summary-title", default="Linux shared library size breakdown (GNU ld map)", help="Title for --md-out")
    ap.add_argument("--summary-input", action="append", default=[], help="label=path/to/breakdown.json (repeatable)")
    ap.add_argument("--md-out", help="Write Markdown summary table to file")
    args = ap.parse_args(argv)

    if args.summary_input:
        configs: List[Tuple[str, Dict[str, object]]] = []
        for item in args.summary_input:
            if "=" not in item:
                ap.error(f"--summary-input must be label=path, got {item!r}")
            lbl, path_str = item.split("=", 1)
            configs.append((lbl, json.loads(pathlib.Path(path_str).read_text(encoding="utf-8"))))
        md = render_summary_markdown(args.summary_title, configs, commit=args.commit, date_str=args.date)
        if args.md_out:
            out_m = pathlib.Path(args.md_out)
            out_m.parent.mkdir(parents=True, exist_ok=True)
            out_m.write_text(md, encoding="utf-8", newline="\n")
        else:
            sys.stdout.write(md)
        return 0

    if not args.map_file:
        ap.error("provide --map or --summary-input")

    file_bytes = args.file_bytes
    stripped_bytes = args.stripped_bytes
    if args.binary:
        bp = pathlib.Path(args.binary)
        if file_bytes is None:
            file_bytes = bp.stat().st_size
        if args.strip and stripped_bytes is None:
            stripped_bytes = measure_stripped_bytes(bp, args.strip_tool)

    map_text = pathlib.Path(args.map_file).read_text(encoding="utf-8", errors="replace")
    parsed = parse_ld_map_text(map_text, file_bytes=file_bytes, stripped_bytes=stripped_bytes)
    payload: Dict[str, object] = {"commit": args.commit, "date": args.date, **parsed}

    if args.json_out:
        out_p = pathlib.Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    else:
        for mod in MODULE_ORDER:
            st = parsed["modules"][mod]  # type: ignore[index]
            if st["text_plus_rdata"] > 0:
                print(
                    f"{mod:36s} text={_fmt_kib(st['text']):>10s}  "
                    f"rdata={_fmt_kib(st['rdata']):>10s}  sum={_fmt_kib(st['text_plus_rdata']):>10s}"
                )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
