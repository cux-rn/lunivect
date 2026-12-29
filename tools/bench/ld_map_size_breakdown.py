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
import bisect
import datetime
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple

ATTRIBUTION_VERSION = 2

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
    "Merged Strings / Constants Pool",
    "Unwind / Exception Tables",
    "CRT / OS / Linker",
]

# Input section line inside the linker map:
#   Single-line: " .text.foo  0x0000000000010000  0x40 path/to/lib.a(obj.o)"
#   Fill:        " *fill*     0x0000000000010040  0x08 "
#   Wrapped:     " .text.very_long_section_name\n                0x0000000000010000  0x40 path/to/obj.o"
_SEC_ONE_LINE_RE = re.compile(
    r"^\s(\.[^\s]+|\*fill\*|COMMON)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)(?:\s+(.+?))?\s*$"
)
_SEC_NAME_ONLY_RE = re.compile(r"^\s(\.[^\s]+)\s*$")
_SEC_CONT_RE = re.compile(
    r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(.+?)\s*$"
)
_RELAX_RE = re.compile(r"^\s+0x([0-9a-fA-F]+)\s+\(size before relaxing\)\s*$")
# Output section header at column 0: ".text   0x0000...  0x..."
_OUT_SEC_RE = re.compile(r"^(\.[A-Za-z0-9_.\-]+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)")
_OUT_SEC_NAME_RE = re.compile(r"^(\.[A-Za-z0-9_.\-]+)\s*$")
_OUT_SEC_CONT_RE = re.compile(r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)")
_NM_SYM_LINE_RE = re.compile(r"^([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+[rRdDbBtT]\s+(lnv_shader_\S+)\s*$")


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
    del obj_norm
    low = in_sec.lower()
    # Only trust per-symbol section names (e.g. -fdata-sections `.rodata.lnv_shader_*`).
    # Plain `.rodata` stays in its owning module until `nm -S` deducts exact `lnv_shader_*` bytes.
    if "lnv_shader_" not in low:
        return None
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
    return "other"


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
    if "src/ext/model_import/" in low or "src/model_import/" in low or "lunivect_model_import" in arch_l:
        return "Lunivect::ModelImport", None
    if "src/ext/svg/" in low or "lunivect_ext_svg" in arch_l:
        return "Lunivect::Ext::Svg", None
    if "src/ext/viewport3d/" in low or "lunivect_ext_viewport3d" in arch_l:
        return "Lunivect::Ext::Viewport3D", None
    if "src/game2d/" in low or "lunivect_game2d" in arch_l:
        return "Lunivect::Game2D", None
    if "src/media/" in low or "lunivect_media" in arch_l:
        return "Lunivect::Media", None
    if "src/audio/" in low or "lunivect_audio" in arch_l:
        return "Lunivect::Audio", None
    if "src/ui/" in low or "lunivect_ui" in arch_l:
        return "Lunivect::UI", None
    if "src/inspect/" in low or "lunivect_inspect" in arch_l:
        return "Lunivect::Inspect", None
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
    if "src/core/" in low or "lunivect_core" in arch_l:
        return "Lunivect::Core", None

    # Handle inline fill/padding or linker-synthesized lines.
    return "CRT / OS / Linker", None


def _shader_fmt_from_name(sym_name: str) -> str:
    low = sym_name.lower()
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
    return "other"


def parse_nm_shader_symbols(nm_text: str) -> List[Tuple[int, int, str]]:
    """Parse `nm -S --defined-only` output into (addr, size, sym_name) for `lnv_shader_*` symbols."""
    out: List[Tuple[int, int, str]] = []
    for line in nm_text.splitlines():
        m = _NM_SYM_LINE_RE.match(line.strip())
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16)
        if size > 0:
            out.append((addr, size, m.group(3)))
    return out


def measure_shader_symbols(binary_path: pathlib.Path, nm_tool: str = "nm") -> List[Tuple[int, int, str]]:
    res = subprocess.run(
        [nm_tool, "-S", "--defined-only", str(binary_path)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"{nm_tool} failed ({res.returncode}): {res.stderr.strip()}")
    return parse_nm_shader_symbols(res.stdout)


def apply_shader_symbols(
    parsed: Dict[str, object],
    shader_syms: List[Tuple[int, int, str]],
    rodata_ranges: List[Tuple[int, int, str]],
) -> None:
    """Re-attribute `lnv_shader_*` symbols found via `nm -S` into Built-in Shaders."""
    if not shader_syms or not rodata_ranges:
        return
    modules: Dict[str, Dict[str, int]] = parsed["modules"]  # type: ignore[assignment]
    sh_fmt_map: Dict[str, int] = parsed["shader_rdata_by_format"]  # type: ignore[assignment]
    rodata_ranges_sorted = sorted(rodata_ranges, key=lambda r: r[0])
    starts = [r[0] for r in rodata_ranges_sorted]

    for addr, size, sym_name in shader_syms:
        idx = bisect.bisect_right(starts, addr) - 1
        if idx < 0:
            continue
        r_start, r_end, owner = rodata_ranges_sorted[idx]
        if not (r_start <= addr < r_end):
            continue
        if owner == "Built-in Shaders":
            continue
        deduct = min(size, modules[owner]["rdata"])
        if deduct <= 0:
            continue
        modules[owner]["rdata"] -= deduct
        modules[owner]["text_plus_rdata"] = modules[owner]["text"] + modules[owner]["rdata"]
        modules[owner]["total_on_disk"] = (
            modules[owner]["text"] + modules[owner]["rdata"] + modules[owner]["data"] + modules[owner]["other"]
        )
        sh_mod = modules["Built-in Shaders"]
        sh_mod["rdata"] += deduct
        sh_mod["text_plus_rdata"] = sh_mod["text"] + sh_mod["rdata"]
        sh_mod["total_on_disk"] = sh_mod["text"] + sh_mod["rdata"] + sh_mod["data"] + sh_mod["other"]
        fmt = _shader_fmt_from_name(sym_name)
        sh_fmt_map[fmt] = sh_fmt_map.get(fmt, 0) + deduct

    # Preserve strict reconciliation after re-attribution.
    sec: Dict[str, int] = parsed["section_totals"]  # type: ignore[assignment]
    fill: Dict[str, int] = parsed["fill_by_bucket"]  # type: ignore[assignment]
    got = sum(m["rdata"] for m in modules.values()) + fill.get("rdata", 0)
    if got != sec.get("rdata", 0):
        raise ValueError(
            f"rdata reconciliation failed after shader re-attribution: {got} != {sec.get('rdata', 0)}"
        )


def parse_ld_map_text(
    text: str,
    file_bytes: Optional[int] = None,
    stripped_bytes: Optional[int] = None,
    shader_syms: Optional[List[Tuple[int, int, str]]] = None,
) -> Dict[str, object]:
    """Parse GNU ld `-Wl,-Map=...` text into structured section and module totals.

    Handles merged string/constant sections by clamping every input entry to
    `min(size, next_entry_addr - entry_addr)` (including `*fill*` and the output
    section end), takes `section_totals` from the output section headers, and
    raises ValueError if attributed bytes + fill do not reconcile exactly.
    """
    section_totals: Dict[str, int] = {"text": 0, "rdata": 0, "data": 0, "bss": 0, "other": 0}
    fill_by_bucket: Dict[str, int] = {"text": 0, "rdata": 0, "data": 0, "bss": 0, "other": 0}
    modules: Dict[str, Dict[str, int]] = {
        m: {"text": 0, "rdata": 0, "text_plus_rdata": 0, "data": 0, "bss": 0, "other": 0, "total_on_disk": 0}
        for m in MODULE_ORDER
    }
    shader_by_format: Dict[str, int] = {}

    # List of [out_sec, bucket, out_start, out_size, items]
    # item = [in_sec, addr, size, obj, pre_relax_size]
    out_sections: List[List[object]] = []
    cur_sec: Optional[List[object]] = None
    in_memory_map = False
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
                out_name = m_out.group(1)
                cur_sec = [
                    out_name,
                    _bucket_for_output_section(out_name),
                    int(m_out.group(2), 16),
                    int(m_out.group(3), 16),
                    [],
                ]
                out_sections.append(cur_sec)
            else:
                m_out_n = _OUT_SEC_NAME_RE.match(raw_line)
                if m_out_n:
                    out_name = m_out_n.group(1)
                    cur_sec = [out_name, _bucket_for_output_section(out_name), None, None, []]
                    out_sections.append(cur_sec)
            continue

        if cur_sec is None:
            pending_in_sec = None
            continue

        if cur_sec[2] is None:
            m_oc = _OUT_SEC_CONT_RE.match(raw_line)
            if m_oc:
                cur_sec[2] = int(m_oc.group(1), 16)
                cur_sec[3] = int(m_oc.group(2), 16)
            continue

        if cur_sec[1] is None:
            pending_in_sec = None
            continue

        items: List[List[object]] = cur_sec[4]  # type: ignore[assignment]
        m_relax = _RELAX_RE.match(raw_line)
        if m_relax and items:
            items[-1][4] = int(m_relax.group(1), 16)
            continue

        # Handle wrapped input section name line followed by addr/size/object line.
        if pending_in_sec is not None:
            m_cont = _SEC_CONT_RE.match(raw_line)
            if m_cont:
                obj = m_cont.group(3)
                if not obj.startswith("load address "):
                    items.append([pending_in_sec, int(m_cont.group(1), 16), int(m_cont.group(2), 16), obj, None])
                pending_in_sec = None
                continue
            pending_in_sec = None

        m_one = _SEC_ONE_LINE_RE.match(raw_line)
        if m_one:
            in_sec = m_one.group(1)
            addr = int(m_one.group(2), 16)
            size = int(m_one.group(3), 16)
            obj = m_one.group(4) or ("*fill*" if in_sec == "*fill*" else "")
            if not obj.startswith("load address "):
                items.append([in_sec, addr, size, obj, None])
            continue

        m_name = _SEC_NAME_ONLY_RE.match(raw_line)
        if m_name:
            pending_in_sec = m_name.group(1)

    rodata_ranges: List[Tuple[int, int, str]] = []
    for sec_obj in out_sections:
        out_name = str(sec_obj[0])
        bucket = sec_obj[1]
        out_start = sec_obj[2]
        out_size = sec_obj[3]
        items = sec_obj[4]  # type: ignore[assignment]
        if bucket is None or out_start is None or out_size is None:
            continue
        bkt = str(bucket)
        start_i = int(out_start)
        size_i = int(out_size)
        if size_i == 0:
            continue
        out_end = start_i + size_i
        section_totals[bkt] = section_totals.get(bkt, 0) + size_i

        for idx, item in enumerate(items):
            in_sec = str(item[0])
            addr = int(item[1])
            raw_size = int(item[2])
            obj = str(item[3])
            pre_relax = item[4]
            nxt_addr = int(items[idx + 1][1]) if idx + 1 < len(items) else out_end
            eff_size = max(0, min(raw_size, nxt_addr - addr))
            if eff_size == 0:
                continue
            entry_count += 1
            if in_sec == "*fill*":
                fill_by_bucket[bkt] = fill_by_bucket.get(bkt, 0) + eff_size
                continue
            if out_name in (".eh_frame", ".eh_frame_hdr", ".gcc_except_table"):
                mod, sh_fmt = "Unwind / Exception Tables", None
            elif pre_relax is not None and bkt == "rdata":
                mod, sh_fmt = "Merged Strings / Constants Pool", None
            else:
                mod, sh_fmt = classify_object(in_sec, obj)
            e = modules[mod]
            e[bkt] = e.get(bkt, 0) + eff_size
            e["text_plus_rdata"] = e["text"] + e["rdata"]
            e["total_on_disk"] = e["text"] + e["rdata"] + e["data"] + e["other"]
            if bkt == "rdata" and out_name.startswith(".rodata"):
                rodata_ranges.append((addr, addr + eff_size, mod))
            if sh_fmt is not None and bkt == "rdata":
                shader_by_format[sh_fmt] = shader_by_format.get(sh_fmt, 0) + eff_size

    if entry_count == 0:
        raise ValueError("no input section entries found in GNU ld linker map")

    # Strict reconciliation against output section headers.
    for bkt in ("text", "rdata", "data", "bss", "other"):
        got = sum(m[bkt] for m in modules.values()) + fill_by_bucket.get(bkt, 0)
        want = section_totals.get(bkt, 0)
        if got != want:
            raise ValueError(
                f"section {bkt!r} reconciliation mismatch: attributed {got} + fill "
                f"{fill_by_bucket.get(bkt, 0)} (sum={got}) != output section headers {want}"
            )

    parsed: Dict[str, object] = {
        "source": "gnu-ld-map",
        "attribution_version": ATTRIBUTION_VERSION,
        "file_bytes": file_bytes,
        "stripped_bytes": stripped_bytes,
        "entry_count": entry_count,
        "section_totals": section_totals,
        "fill_by_bucket": fill_by_bucket,
        "shader_rdata_by_format": shader_by_format,
        "modules": modules,
    }
    if shader_syms:
        apply_shader_symbols(parsed, shader_syms, rodata_ranges)
    return parsed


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
        lines.append("| Config | File size | Stripped | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` | `other` | Fill |")
        lines.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    else:
        lines.append("| Config | File size | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` | `other` | Fill |")
        lines.append("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")

    for label, data in configs:
        fb = int(data.get("file_bytes") or 0)
        sb = data.get("stripped_bytes")
        sec = data.get("section_totals", {})
        fill = data.get("fill_by_bucket", {})
        fill_total = sum(int(v) for v in fill.values()) if isinstance(fill, dict) else 0
        if has_stripped:
            s_col = f"**{_fmt_mib(int(sb))}** ({int(sb):,} B)" if sb is not None else "n/a"
            lines.append(
                f"| `{label}` | **{_fmt_mib(fb)}** ({fb:,} B) | {s_col} | {_fmt_kib(sec.get('text', 0))} | "
                f"{_fmt_kib(sec.get('rdata', 0))} | {_fmt_kib(sec.get('data', 0))} | {_fmt_kib(sec.get('bss', 0))} | "
                f"{_fmt_kib(sec.get('other', 0))} | {_fmt_kib(fill_total)} |"
            )
        else:
            lines.append(
                f"| `{label}` | **{_fmt_mib(fb)}** ({fb:,} B) | {_fmt_kib(sec.get('text', 0))} | "
                f"{_fmt_kib(sec.get('rdata', 0))} | {_fmt_kib(sec.get('data', 0))} | {_fmt_kib(sec.get('bss', 0))} | "
                f"{_fmt_kib(sec.get('other', 0))} | {_fmt_kib(fill_total)} |"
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
    ap.add_argument("--nm-tool", default="nm", help="nm executable name/path for lnv_shader_* sizing (default: nm)")
    ap.add_argument("--no-nm", action="store_true", help="Skip nm -S shader symbol re-attribution")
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
    shader_syms: Optional[List[Tuple[int, int, str]]] = None
    if args.binary:
        bp = pathlib.Path(args.binary)
        if file_bytes is None:
            file_bytes = bp.stat().st_size
        if args.strip and stripped_bytes is None:
            stripped_bytes = measure_stripped_bytes(bp, args.strip_tool)
        if not args.no_nm:
            shader_syms = measure_shader_symbols(bp, args.nm_tool)

    map_text = pathlib.Path(args.map_file).read_text(encoding="utf-8", errors="replace")
    parsed = parse_ld_map_text(
        map_text,
        file_bytes=file_bytes,
        stripped_bytes=stripped_bytes,
        shader_syms=shader_syms,
    )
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
