#!/usr/bin/env python3
"""Parse MSVC linker /MAP files and aggregate per-module binary size breakdowns.

Used for T4S-PERF-01 / B-SIZE 1.x size follow-up data (DECISIONS.md 2026-12-14):
attributes .text, .rdata, .xdata, .idata, and .data bytes from an MSVC .map file
into logical third-party, built-in shader, and Lunivect module buckets, with
exact reconciliation against the map's section table.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import bisect
import datetime
import json
import pathlib
import re
import sys
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple


_SUBSEC_RE = re.compile(
    r"^\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+([0-9a-fA-F]{8})H\s+(\S+)\s+(\S+)"
)
_SYM_RE = re.compile(
    r"^\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+(\S+)\s+([0-9a-fA-F]{16})\s+(?:[fi\s]{3}\s+)?(.+)$"
)

ATTRIBUTION_VERSION = 2

# Ordered module display list for deterministic reports.
MODULE_ORDER = [
    "SDL3",
    "HarfBuzz",
    "FreeType",
    "SheenBidi",
    "libunibreak",
    "Image / Media / Audio 3P",
    "Built-in Shaders",
    "GPU: Vulkan (vulkan.c + volk + VMA)",
    "GPU: D3D12",
    "GPU: GLES3",
    "GPU: D3D11 + RHI Core",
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
    "Lunivect::Image (Wuffs)",
    "Lunivect::Render2D (excl. shaders)",
    "Lunivect::Text",
    "Lunivect::App (app + a11y_win32)",
    "Lunivect::Animation",
    "Lunivect::Platform",
    "Lunivect::Core",
    "Example Entry (hello-quad)",
    "CRT / OS / Linker",
]

_DIR_TO_MODULE: Dict[str, str] = {
    "ext/model_import": "Lunivect::ModelImport",
    "ext/svg": "Lunivect::Ext::Svg",
    "ext/viewport3d": "Lunivect::Ext::Viewport3D",
    "gpu/vulkan": "GPU: Vulkan (vulkan.c + volk + VMA)",
    "gpu/d3d12": "GPU: D3D12",
    "gpu/gles3": "GPU: GLES3",
    "gpu/d3d11": "GPU: D3D11 + RHI Core",
    "gpu": "GPU: D3D11 + RHI Core",
    "render3d": "Lunivect::Render3D",
    "scene3d": "Lunivect::Scene3D",
    "game2d": "Lunivect::Game2D",
    "media": "Lunivect::Media",
    "audio": "Lunivect::Audio",
    "ui": "Lunivect::UI",
    "inspect": "Lunivect::Inspect",
    "layout": "Lunivect::Layout",
    "render2d": "Lunivect::Render2D (excl. shaders)",
    "text": "Lunivect::Text",
    "image": "Lunivect::Image (Wuffs)",
    "animation": "Lunivect::Animation",
    "app": "Lunivect::App (app + a11y_win32)",
    "platform": "Lunivect::Platform",
    "core": "Lunivect::Core",
}

_SRC_MODULE_CACHE: Optional[Dict[str, Optional[str]]] = None


def build_src_module_map(src_root: Optional[pathlib.Path] = None) -> Dict[str, Optional[str]]:
    """Map source filename (lower-case, e.g. 'widget_combo_box.c') to its module bucket.

    Duplicate basenames across modules map to `None` so callers disambiguate explicitly
    (currently only `path.c`, shared by `src/core/path.c` and `src/render2d/path.c`).
    """
    global _SRC_MODULE_CACHE
    if src_root is None and _SRC_MODULE_CACHE is not None:
        return _SRC_MODULE_CACHE
    root = src_root if src_root is not None else (pathlib.Path(__file__).resolve().parents[2] / "src")
    table: Dict[str, Optional[str]] = {}
    if root.is_dir():
        for p in sorted(root.rglob("*")):
            if not p.is_file() or p.suffix.lower() not in (".c", ".cpp", ".cc", ".m", ".mm"):
                continue
            rel = p.relative_to(root).as_posix()
            parts = rel.split("/")
            mod = None
            if len(parts) >= 2:
                two = f"{parts[0]}/{parts[1]}"
                mod = _DIR_TO_MODULE.get(two) or _DIR_TO_MODULE.get(parts[0])
            if mod is None:
                continue
            key = p.name.lower()
            if key in table and table[key] != mod:
                table[key] = None
            else:
                table[key] = mod
    if src_root is None:
        _SRC_MODULE_CACHE = table
    return table


@dataclass
class Subsection:
    sec: int
    start: int
    length: int
    name: str
    cls: str

    @property
    def end(self) -> int:
        return self.start + self.length

    @property
    def bucket(self) -> str:
        n = self.name
        if n.startswith(".text"):
            return "text"
        if n.startswith(".rdata") or n in (".00cfg",) or n.startswith((".CRT", ".rtc", ".tls")):
            return "rdata"
        if n.startswith(".xdata"):
            return "xdata"
        if n.startswith(".idata"):
            return "idata"
        if n.startswith(".data"):
            return "data"
        if n.startswith(".bss"):
            return "bss"
        if n.startswith(".pdata"):
            return "pdata"
        if n.startswith(".rsrc"):
            return "rsrc"
        return "other"


@dataclass
class ModuleStats:
    text: int = 0
    rdata: int = 0
    xdata: int = 0
    idata: int = 0
    data: int = 0
    bss: int = 0
    other: int = 0

    def add(self, bucket: str, n: int) -> None:
        if bucket == "text":
            self.text += n
        elif bucket == "rdata":
            self.rdata += n
        elif bucket == "xdata":
            self.xdata += n
        elif bucket == "idata":
            self.idata += n
        elif bucket == "data":
            self.data += n
        elif bucket == "bss":
            self.bss += n
        else:
            self.other += n

    @property
    def text_plus_rdata(self) -> int:
        return self.text + self.rdata

    @property
    def total_on_disk(self) -> int:
        return self.text + self.rdata + self.xdata + self.idata + self.data + self.other

    def to_dict(self) -> Dict[str, int]:
        return {
            "text": self.text,
            "rdata": self.rdata,
            "text_plus_rdata": self.text_plus_rdata,
            "xdata": self.xdata,
            "idata": self.idata,
            "data": self.data,
            "bss": self.bss,
            "other": self.other,
            "total_on_disk": self.total_on_disk,
        }


def _classify_shader_format(sym_name: str) -> Optional[str]:
    low = sym_name.lower()
    if "lnv_shader_" not in low:
        return None
    if low.endswith("_dxbc") or "_dxbc_" in low:
        return "dxbc"
    if low.endswith("_spirv") or "_spirv_" in low or low.endswith("_spv"):
        return "spirv"
    if low.endswith("_msl") or "_msl_" in low:
        return "msl"
    return "other"


def classify_symbol(sym_name: str, obj_spec: str) -> Tuple[str, Optional[str]]:
    """Classify (symbol_name, lib:obj) into (module_bucket, shader_format_or_none)."""
    sh_fmt = _classify_shader_format(sym_name)
    if sh_fmt is not None:
        return "Built-in Shaders", sh_fmt

    lib, _, obj = obj_spec.partition(":")
    lib_l = lib.lower()
    obj_l = obj.lower()

    if lib_l.startswith("sdl3"):
        return "SDL3", None
    if lib_l == "lnv_harfbuzz":
        return "HarfBuzz", None
    if lib_l == "lnv_freetype":
        return "FreeType", None
    if lib_l == "lnv_sheenbidi":
        return "SheenBidi", None
    if lib_l == "lnv_unibreak":
        return "libunibreak", None
    if lib_l in ("lnv_volk", "lnv_vma"):
        return "GPU: Vulkan (vulkan.c + volk + VMA)", None
    if lib_l == "lnv_d3d12ma":
        return "GPU: D3D12", None
    if lib_l in ("lnv_dav1d", "lnv_opus", "lnv_vorbis", "lnv_ogg", "lnv_wuffs", "lnv_miniaudio", "lnv_speexdsp", "lnv_kissfft", "lnv_cgltf"):
        return "Image / Media / Audio 3P", None
    if lib_l == "lunivect_gpu":
        if "vulkan" in obj_l:
            return "GPU: Vulkan (vulkan.c + volk + VMA)", None
        if "d3d12" in obj_l:
            return "GPU: D3D12", None
        if "gles3" in obj_l:
            return "GPU: GLES3", None
        return "GPU: D3D11 + RHI Core", None
    if lib_l == "lunivect_render3d":
        return "Lunivect::Render3D", None
    if lib_l == "lunivect_scene3d":
        return "Lunivect::Scene3D", None
    if lib_l == "lunivect_model_import":
        return "Lunivect::ModelImport", None
    if lib_l == "lunivect_ext_svg":
        return "Lunivect::Ext::Svg", None
    if lib_l == "lunivect_ext_viewport3d":
        return "Lunivect::Ext::Viewport3D", None
    if lib_l == "lunivect_game2d":
        return "Lunivect::Game2D", None
    if lib_l == "lunivect_media":
        return "Lunivect::Media", None
    if lib_l == "lunivect_audio":
        return "Lunivect::Audio", None
    if lib_l == "lunivect_ui":
        return "Lunivect::UI", None
    if lib_l == "lunivect_inspect":
        return "Lunivect::Inspect", None
    if lib_l == "lunivect_layout":
        return "Lunivect::Layout", None
    if lib_l == "lunivect_image":
        return "Lunivect::Image (Wuffs)", None
    if lib_l == "lunivect_render2d":
        return "Lunivect::Render2D (excl. shaders)", None
    if lib_l == "lunivect_text":
        return "Lunivect::Text", None
    if lib_l == "lunivect_app":
        return "Lunivect::App (app + a11y_win32)", None
    if lib_l == "lunivect_animation":
        return "Lunivect::Animation", None
    if lib_l == "lunivect_platform":
        return "Lunivect::Platform", None
    if lib_l == "lunivect_core":
        return "Lunivect::Core", None
    if ":" not in obj_spec and lib_l.endswith(".obj"):
        # Direct CMake .obj entries inside lunivect.dll strip directory prefixes in MSVC /MAP.
        # Look up the exact filename in src/**; only path.c exists in two modules (core vs render2d).
        src_name = lib_l[:-4]  # strip ".obj"
        if src_name.startswith("volk"):
            return "GPU: Vulkan (vulkan.c + volk + VMA)", None
        if src_name.startswith("vma"):
            return "GPU: Vulkan (vulkan.c + volk + VMA)", None
        if src_name.startswith("d3d12ma"):
            return "GPU: D3D12", None
        src_map = build_src_module_map()
        if src_name in src_map:
            mapped = src_map[src_name]
            if mapped is not None:
                return mapped, None
            # Disambiguate path.c (core vs render2d) by symbol prefix.
            sn = sym_name.lstrip("_").lower()
            if sn.startswith(("lnv_r2d_", "r2d_")):
                return "Lunivect::Render2D (excl. shaders)", None
            return "Lunivect::Core", None
        if src_name.startswith(("sdl_", "sdl3")):
            return "SDL3", None
        return "Example Entry (hello-quad)", None
    return "CRT / OS / Linker", None


def parse_map_text(text: str, exe_bytes: Optional[int] = None) -> Dict[str, object]:
    """Parse MSVC /MAP text into structured section, module, and shader totals."""
    subsecs: List[Subsection] = []
    syms_by_sec: Dict[int, List[Tuple[int, str, str]]] = {}
    mode = "head"

    for line in text.splitlines():
        if "Publics by Value" in line:
            mode = "publics"
            continue
        if "Static symbols" in line:
            mode = "statics"
            continue
        if mode == "head":
            m = _SUBSEC_RE.match(line)
            if m:
                subsecs.append(
                    Subsection(
                        sec=int(m.group(1), 16),
                        start=int(m.group(2), 16),
                        length=int(m.group(3), 16),
                        name=m.group(4),
                        cls=m.group(5),
                    )
                )
        else:
            m = _SYM_RE.match(line)
            if m:
                sec = int(m.group(1), 16)
                off = int(m.group(2), 16)
                if sec > 0:
                    syms_by_sec.setdefault(sec, []).append((off, m.group(3), m.group(5).strip()))

    if not subsecs:
        raise ValueError("no section table found in MSVC .map input")

    # Section totals from section header table (ground truth).
    section_totals: Dict[str, int] = {}
    subsecs_by_sec: Dict[int, List[Subsection]] = {}
    for ss in subsecs:
        section_totals[ss.bucket] = section_totals.get(ss.bucket, 0) + ss.length
        if ss.length > 0:
            subsecs_by_sec.setdefault(ss.sec, []).append(ss)
    for sec_id in subsecs_by_sec:
        subsecs_by_sec[sec_id].sort(key=lambda s: s.start)

    modules: Dict[str, ModuleStats] = {m: ModuleStats() for m in MODULE_ORDER}
    shader_by_format: Dict[str, int] = {"dxbc": 0, "spirv": 0, "msl": 0, "other": 0}
    sub_highlights: Dict[str, Dict[str, int]] = {
        "a11y_win32": {"text": 0, "rdata": 0},
        "app_core": {"text": 0, "rdata": 0},
        "ui_widgets": {"text": 0, "rdata": 0},
        "ui_core_and_themes": {"text": 0, "rdata": 0},
    }
    unattributed_by_bucket: Dict[str, int] = {}

    for sec_id, sec_subs in sorted(subsecs_by_sec.items()):
        raw_syms = syms_by_sec.get(sec_id, [])
        raw_syms.sort(key=lambda t: t[0])
        # Deduplicate aliases / ICF-folded symbols at identical offset (keep first).
        uniq: List[Tuple[int, str, str]] = []
        for off, nm, obj in raw_syms:
            if not uniq or uniq[-1][0] != off:
                uniq.append((off, nm, obj))

        starts = [off for off, _, _ in uniq]

        for ss in sec_subs:
            bkt = ss.bucket
            if bkt in ("pdata", "rsrc"):
                # PE unwind directory and resources have no symbol-level map attribution.
                continue
            lo = bisect.bisect_left(starts, ss.start)
            hi = bisect.bisect_left(starts, ss.end)
            if lo >= hi:
                # Try the symbol immediately preceding ss.start if it spans into ss.
                if lo > 0 and bkt not in ("pdata", "rsrc"):
                    prev_off, prev_nm, prev_obj = uniq[lo - 1]
                    # Only borrow preceding symbol if it lies in the same bucket.
                    prev_ss = None
                    for cand in sec_subs:
                        if cand.start <= prev_off < cand.end:
                            prev_ss = cand
                            break
                    if prev_ss is not None and prev_ss.bucket == bkt:
                        mod, sh_fmt = classify_symbol(prev_nm, prev_obj)
                        modules[mod].add(bkt, ss.length)
                        if sh_fmt is not None and bkt == "rdata":
                            shader_by_format[sh_fmt] += ss.length
                        continue
                unattributed_by_bucket[bkt] = unattributed_by_bucket.get(bkt, 0) + ss.length
                continue

            # Leading gap before first symbol in this subsection.
            lead_gap = uniq[lo][0] - ss.start
            if lead_gap > 0:
                unattributed_by_bucket[bkt] = unattributed_by_bucket.get(bkt, 0) + lead_gap

            for idx in range(lo, hi):
                off, nm, obj = uniq[idx]
                nxt = uniq[idx + 1][0] if idx + 1 < hi else ss.end
                span = max(0, min(nxt, ss.end) - off)
                if span == 0:
                    continue
                mod, sh_fmt = classify_symbol(nm, obj)
                modules[mod].add(bkt, span)
                if sh_fmt is not None and bkt == "rdata":
                    shader_by_format[sh_fmt] += span
                # Track sub-highlights for 1.x optimization guidance.
                obj_l = obj.lower()
                if bkt in ("text", "rdata"):
                    if obj_l.startswith("lunivect_app:a11y_win32"):
                        sub_highlights["a11y_win32"][bkt] += span
                    elif obj_l.startswith("lunivect_app:"):
                        sub_highlights["app_core"][bkt] += span
                    elif obj_l.startswith("lunivect_ui:widget_"):
                        sub_highlights["ui_widgets"][bkt] += span
                    elif obj_l.startswith("lunivect_ui:"):
                        sub_highlights["ui_core_and_themes"][bkt] += span

    # Remove empty trailing shader formats if zero (keep dxbc/spirv/msl always).
    if shader_by_format["other"] == 0:
        del shader_by_format["other"]

    return {
        "source": "msvc-map",
        "attribution_version": ATTRIBUTION_VERSION,
        "exe_bytes": exe_bytes,
        "section_totals": section_totals,
        "unattributed_by_bucket": unattributed_by_bucket,
        "shader_rdata_by_format": shader_by_format,
        "sub_highlights": sub_highlights,
        "modules": {m: modules[m].to_dict() for m in MODULE_ORDER},
    }


def _fmt_kib(n: int) -> str:
    return f"{n / 1024.0:.1f} KiB"


def _fmt_mib(n: int) -> str:
    return f"{n / (1024.0 * 1024.0):.2f} MiB"


def render_comparison_markdown(
    dual: Dict[str, object],
    d3d11_only: Dict[str, object],
    commit: str,
    date_str: str,
) -> str:
    dual_exe = int(dual["exe_bytes"] or 0)
    d3d_exe = int(d3d11_only["exe_bytes"] or 0)
    delta_exe = d3d_exe - dual_exe

    dual_sec = dual["section_totals"]
    d3d_sec = d3d11_only["section_totals"]
    dual_mods = dual["modules"]
    d3d_mods = d3d11_only["modules"]
    dual_sh = dual["shader_rdata_by_format"]
    d3d_sh = d3d11_only["shader_rdata_by_format"]
    dual_hi = dual["sub_highlights"]

    if not commit or commit == "unknown":
        commit_line = "- **提交**：`unknown`（未提供提交号）"
    elif commit.endswith("-modified"):
        commit_line = f"- **提交**：`{commit}`（含本地未提交改动，不可作为正式 1.0 基线）"
    else:
        commit_line = f"- **提交**：`{commit}`"

    delta_pct_str = f"{delta_exe * 100.0 / dual_exe:+.2f}%" if dual_exe > 0 else "n/a"

    lines: List[str] = [
        "# B-SIZE 模块体积分解与 D3D11-only 对照报告（T4S-PERF-01 / 1.x 前置实测）",
        "",
        f"- **日期**：{date_str}",
        commit_line,
        "- **工具链**：Windows x64 MSVC Release（`/O2 /Ob2`，自动启用 `/Gy` 与 `/OPT:REF,ICF`，外置 `/MAP` 不改写 `.exe` 字节）",
        "- **复现脚本**：`tools/bench/map_size_breakdown.py`",
        "- **关联决策**：`DECISIONS.md`（2026-12-14，`B-SIZE` 1.0 接受 4.24 MiB、发布回归门禁 4.5 MiB）与 `docs/performance/01-budget.md` §3",
        "",
        "## 1. 总体体积对照（默认双后端 vs `LNV_GPU_VULKAN=OFF` 单后端）",
        "",
        "| 配置 | `hello-quad.exe` 文件体积 | `.text` | `.rdata` | `.xdata` | `.data` | `.pdata` |",
        "|---|---:|---:|---:|---:|---:|---:|",
        (
            f"| 默认 Release（D3D11 + Vulkan） | **{dual_exe:,} B**（{_fmt_mib(dual_exe)}） | "
            f"{dual_sec.get('text', 0):,} B ({_fmt_kib(dual_sec.get('text', 0))}) | "
            f"{dual_sec.get('rdata', 0):,} B ({_fmt_kib(dual_sec.get('rdata', 0))}) | "
            f"{dual_sec.get('xdata', 0):,} B ({_fmt_kib(dual_sec.get('xdata', 0))}) | "
            f"{dual_sec.get('data', 0):,} B ({_fmt_kib(dual_sec.get('data', 0))}) | "
            f"{dual_sec.get('pdata', 0):,} B ({_fmt_kib(dual_sec.get('pdata', 0))}) |"
        ),
        (
            f"| D3D11-only（`LNV_GPU_VULKAN=OFF`） | **{d3d_exe:,} B**（{_fmt_mib(d3d_exe)}） | "
            f"{d3d_sec.get('text', 0):,} B ({_fmt_kib(d3d_sec.get('text', 0))}) | "
            f"{d3d_sec.get('rdata', 0):,} B ({_fmt_kib(d3d_sec.get('rdata', 0))}) | "
            f"{d3d_sec.get('xdata', 0):,} B ({_fmt_kib(d3d_sec.get('xdata', 0))}) | "
            f"{d3d_sec.get('data', 0):,} B ({_fmt_kib(d3d_sec.get('data', 0))}) | "
            f"{d3d_sec.get('pdata', 0):,} B ({_fmt_kib(d3d_sec.get('pdata', 0))}) |"
        ),
        (
            f"| 差值（单后端 − 双后端） | **{delta_exe:+,} B**（{delta_exe / 1024.0:+.1f} KiB，{delta_pct_str}） | "
            f"{d3d_sec.get('text', 0) - dual_sec.get('text', 0):+,} B | "
            f"{d3d_sec.get('rdata', 0) - dual_sec.get('rdata', 0):+,} B | "
            f"{d3d_sec.get('xdata', 0) - dual_sec.get('xdata', 0):+,} B | "
            f"{d3d_sec.get('data', 0) - dual_sec.get('data', 0):+,} B | "
            f"{d3d_sec.get('pdata', 0) - dual_sec.get('pdata', 0):+,} B |"
        ),
        "",
        "## 2. 按模块 `.text` / `.rdata` 分解（由 MSVC `/MAP` 统计）",
        "",
        "> 说明：按 MSVC `/MAP` 的 `Publics by Value` 与 `Static symbols` 在各子节内逐偏移差值聚合（同偏移 ICF/别名不重复计数，子节边界截断，不混入 `.xdata`/`.idata`/`.pdata`）。",
        "",
        "| 模块 | 双后端 `.text` | 双后端 `.rdata` | 双后端 `.text+.rdata` | 占双后端 `.text+.rdata` | D3D11-only `.text+.rdata` | 差值 |",
        "|---|---:|---:|---:|---:|---:|---:|",
    ]

    dual_tr_sum = sum(dual_mods[m]["text_plus_rdata"] for m in MODULE_ORDER)
    d3d_tr_sum = sum(d3d_mods[m]["text_plus_rdata"] for m in MODULE_ORDER)
    for m in MODULE_ORDER:
        dm = dual_mods[m]
        sm = d3d_mods[m]
        pct = (dm["text_plus_rdata"] * 100.0 / dual_tr_sum) if dual_tr_sum else 0.0
        diff = sm["text_plus_rdata"] - dm["text_plus_rdata"]
        lines.append(
            f"| {m} | {_fmt_kib(dm['text'])} | {_fmt_kib(dm['rdata'])} | "
            f"**{_fmt_kib(dm['text_plus_rdata'])}** | {pct:.1f}% | "
            f"{_fmt_kib(sm['text_plus_rdata'])} | {diff / 1024.0:+.1f} KiB |"
        )

    lines.append(
        f"| **合计（已归因 `.text+.rdata`）** | **{_fmt_kib(sum(dual_mods[m]['text'] for m in MODULE_ORDER))}** | "
        f"**{_fmt_kib(sum(dual_mods[m]['rdata'] for m in MODULE_ORDER))}** | "
        f"**{_fmt_kib(dual_tr_sum)}**（{_fmt_mib(dual_tr_sum)}） | 100.0% | "
        f"**{_fmt_kib(d3d_tr_sum)}**（{_fmt_mib(d3d_tr_sum)}） | "
        f"**{(d3d_tr_sum - dual_tr_sum) / 1024.0:+.1f} KiB** |"
    )

    lines.extend([
        "",
        "## 3. 与 `docs/performance/01-budget.md` §3 原始单后端假设对照",
        "",
        "| `01-budget.md` §3 组件 | 原始估算 | 实测（D3D11-only `.text+.rdata`） | 实测（双后端 `.text+.rdata`） | 判定 |",
        "|---|---:|---:|---:|---|",
    ])

    def _sum_tr(mods: Dict[str, Dict[str, int]], keys: List[str]) -> int:
        return sum(mods[k]["text_plus_rdata"] for k in keys)

    lnv_core_keys = [
        "GPU: D3D11 + RHI Core",
        "Lunivect::UI",
        "Lunivect::Image (Wuffs)",
        "Lunivect::Render2D (excl. shaders)",
        "Lunivect::Text",
        "Lunivect::App (app + a11y_win32)",
        "Lunivect::Animation",
        "Lunivect::Platform",
        "Lunivect::Core",
    ]
    def _judge_range(d3d_v: int, dual_v: int, lo_mb: float, hi_mb: float) -> str:
        lo_b = int(lo_mb * 1024 * 1024)
        hi_b = int(hi_mb * 1024 * 1024)
        def _one(v: int) -> str:
            if v == 0:
                return "未测量"
            if v > hi_b:
                return f"超出上限（{_fmt_mib(v)} > {hi_mb:g} MiB）"
            if lo_b > 0 and v < lo_b:
                return f"低于下沿（{_fmt_mib(v)}）"
            return f"落在估算区间内（{_fmt_mib(v)}）"
        return f"单后端：{_one(d3d_v)}；双后端：{_one(dual_v)}"

    lnv_dual_keys = lnv_core_keys + ["GPU: Vulkan (vulkan.c + volk + VMA)"]
    budget_rows = [
        ("SDL3（精简静态）", "0.8–1.5 MB", _sum_tr(d3d_mods, ["SDL3"]), _sum_tr(dual_mods, ["SDL3"]), 0.8, 1.5),
        ("FreeType", "0.4–0.7 MB", _sum_tr(d3d_mods, ["FreeType"]), _sum_tr(dual_mods, ["FreeType"]), 0.4, 0.7),
        ("HarfBuzz", "0.6–1.2 MB", _sum_tr(d3d_mods, ["HarfBuzz"]), _sum_tr(dual_mods, ["HarfBuzz"]), 0.6, 1.2),
        ("SheenBidi + libunibreak", "0.2–0.3 MB", _sum_tr(d3d_mods, ["SheenBidi", "libunibreak"]), _sum_tr(dual_mods, ["SheenBidi", "libunibreak"]), 0.2, 0.3),
        ("Lunivect 自研模块（含 UIA 与 Wuffs Image）", "0.5–1.0 MB", _sum_tr(d3d_mods, lnv_core_keys), _sum_tr(dual_mods, lnv_dual_keys), 0.5, 1.0),
        ("内置着色器（DXBC + SPIR-V + MSL）", "< 0.1 MB", _sum_tr(d3d_mods, ["Built-in Shaders"]), _sum_tr(dual_mods, ["Built-in Shaders"]), 0.0, 0.1),
        ("整文件 `.exe`（含 `.xdata`/`.pdata`/`.data`/对齐）", "2.5–4.8 MB", d3d_exe, dual_exe, 2.5, 4.8),
    ]
    for name, est, d3d_v, dual_v, lo_mb, hi_mb in budget_rows:
        note = _judge_range(d3d_v, dual_v, lo_mb, hi_mb)
        lines.append(f"| {name} | {est} | {_fmt_mib(d3d_v)} ({_fmt_kib(d3d_v)}) | {_fmt_mib(dual_v)} ({_fmt_kib(dual_v)}) | {note} |")

    sh_total_dual = sum(dual_sh.values())
    sh_total_d3d = sum(d3d_sh.values())
    lines.extend([
        "",
        "## 4. 面向 1.x 体积优化的实测关键发现（低风险可量化空间）",
        "",
        f"1. **内置着色器未按启用后端裁剪（实测总计 {_fmt_kib(sh_total_dual)}）**：",
        f"   - DXBC：`{_fmt_kib(dual_sh.get('dxbc', 0))}`（D3D11 使用）；",
        f"   - SPIR-V：`{_fmt_kib(dual_sh.get('spirv', 0))}`（在 `LNV_GPU_VULKAN=OFF` 构建中仍残留 `{_fmt_kib(d3d_sh.get('spirv', 0))}`）；",
        f"   - MSL：`{_fmt_kib(dual_sh.get('msl', 0))}`（Apple Metal 着色器文本，在 Windows 两个构建中均被无条件编入，完全未使用）；",
        f"   - 着色器元数据表：`{_fmt_kib(dual_sh.get('other', 0))}`。",
        f"   - **1.x 动作**：按 `LNV_GPU_D3D11`/`LNV_GPU_VULKAN`/`LNV_GPU_METAL` 条件编译内置着色器数组，Windows 双后端立减 ~{_fmt_kib(dual_sh.get('msl', 0))}，D3D11-only 立减 ~{_fmt_kib(d3d_sh.get('msl', 0) + d3d_sh.get('spirv', 0))}（且单后端体积将落入 `< 4.0 MiB`）。",
        f"2. **`Lunivect::UI` 在纯 `hello-quad` 中拉入了全部控件代码与主题表**：",
        f"   - `widget_*.c.obj` 合计 `.text` `{_fmt_kib(dual_hi['ui_widgets']['text'])}` + `.rdata` `{_fmt_kib(dual_hi['ui_widgets']['rdata'])}` = **`{_fmt_kib(dual_hi['ui_widgets']['text'] + dual_hi['ui_widgets']['rdata'])}`**（含 `ListView`/`SplitView`/`TabView`/`Menu`/`VideoView`/`Dialog`/`TextField`）；",
        f"   - `ui_*` 核心与内置主题表合计 `.text` `{_fmt_kib(dual_hi['ui_core_and_themes']['text'])}` + `.rdata` `{_fmt_kib(dual_hi['ui_core_and_themes']['rdata'])}` = **`{_fmt_kib(dual_hi['ui_core_and_themes']['text'] + dual_hi['ui_core_and_themes']['rdata'])}`**；",
        f"   - `Lunivect::App` 内 `a11y_win32.cpp.obj` 占 `.text` `{_fmt_kib(dual_hi['a11y_win32']['text'])}` + `.rdata` `{_fmt_kib(dual_hi['a11y_win32']['rdata'])}`（`app.c.obj` 仅 `{_fmt_kib(dual_hi['app_core']['text'] + dual_hi['app_core']['rdata'])}`）。",
        "   - **1.x 动作**：评估 `App` 仅在启用 UI 时按需挂载 `LnvUi` / 控件显式按组注册（对齐 `01-budget.md` §3“控件显式注册”控制手段）。",
        f"3. **第三方大头仍由 SDL3（{_fmt_mib(_sum_tr(dual_mods, ['SDL3']))}）与 HarfBuzz（{_fmt_mib(_sum_tr(dual_mods, ['HarfBuzz']))}）主导**：合计占 `.text+.rdata` 的 **{( (_sum_tr(dual_mods, ['SDL3', 'HarfBuzz'])) * 100.0 / dual_tr_sum ):.1f}%**，后续若冲刺 ≤ 3 MiB 目标，需在 1.x 评估 HarfBuzz `HB_LEAN`/子集编译与 SDL3 裁剪。",
        "",
    ])
    return "\n".join(lines)


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Analyze MSVC /MAP binary size breakdown per module.")
    ap.add_argument("--map", required=True, help="Primary (dual-backend) MSVC .map file")
    ap.add_argument("--exe", help="Primary .exe file for exact on-disk size")
    ap.add_argument("--compare-map", help="Optional second (D3D11-only) MSVC .map file")
    ap.add_argument("--compare-exe", help="Optional second .exe file")
    ap.add_argument("--commit", default="unknown", help="Clean git commit SHA recorded in report")
    ap.add_argument("--date", default=datetime.date.today().isoformat(), help="Report date YYYY-MM-DD (default: today)")
    ap.add_argument("--json-out", help="Write structured JSON breakdown to path")
    ap.add_argument("--md-out", help="Write Markdown comparison report to path (requires --compare-map)")
    args = ap.parse_args(argv)

    map_path = pathlib.Path(args.map)
    exe_bytes = pathlib.Path(args.exe).stat().st_size if args.exe else None
    primary = parse_map_text(map_path.read_text(encoding="utf-8", errors="replace"), exe_bytes=exe_bytes)

    result: Dict[str, object] = {"commit": args.commit, "date": args.date, "dual_backend": primary}
    secondary = None
    if args.compare_map:
        cmp_exe = pathlib.Path(args.compare_exe).stat().st_size if args.compare_exe else None
        secondary = parse_map_text(
            pathlib.Path(args.compare_map).read_text(encoding="utf-8", errors="replace"),
            exe_bytes=cmp_exe,
        )
        result["d3d11_only"] = secondary

    if args.json_out:
        out_p = pathlib.Path(args.json_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")

    if args.md_out:
        if secondary is None:
            ap.error("--md-out requires --compare-map")
        md = render_comparison_markdown(primary, secondary, commit=args.commit, date_str=args.date)
        out_m = pathlib.Path(args.md_out)
        out_m.parent.mkdir(parents=True, exist_ok=True)
        out_m.write_text(md, encoding="utf-8", newline="\n")
    else:
        for mod in MODULE_ORDER:
            st = primary["modules"][mod]
            if st["text_plus_rdata"] > 0:
                print(
                    f"{mod:38s} text={_fmt_kib(st['text']):>10s}  "
                    f"rdata={_fmt_kib(st['rdata']):>10s}  sum={_fmt_kib(st['text_plus_rdata']):>10s}"
                )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
