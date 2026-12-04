#!/usr/bin/env python3
"""PoC-T1: Measure HarfBuzz configuration binary sizes (via lld-link /MAP) and feature impact.

Builds hb_config_probe.c against multiple HarfBuzz macro/optimization profiles using MSVC cl.exe
and lld-link /MAP (matching the methodology recorded in HANDOFF.md T2-DEP-01), parses the link
map to attribute exact linked bytes per library, and runs each binary to verify shaping & features.

Experimental PoC script -- must not be referenced or copied by src/.
SPDX-License-Identifier: MIT
"""

import argparse
import csv
import json
import os
import pathlib
import re
import subprocess
import sys

# Recommended Lunivect slim macro set: strips unused HarfBuzz subsystems while keeping
# variable fonts (VAR), multithreading (MT), metrics (METRICS), legacy kern/fallback (LEGACY),
# and >64k glyph indices (BEYOND_64K).
LNV_SLIM_BASE = [
    "HB_DISABLE_DEPRECATED",
    "HB_NO_ATEXIT",
    "HB_NO_BUFFER_MESSAGE",
    "HB_NO_BUFFER_SERIALIZE",
    "HB_NO_BUFFER_VERIFY",
    "HB_NO_BITMAP",
    "HB_NO_COLOR",
    "HB_NO_DRAW",
    "HB_NO_ERRNO",
    "HB_NO_FACE_COLLECT_UNICODES",
    "HB_NO_GETENV",
    "HB_NO_HINTING",
    "HB_NO_LAYOUT_COLLECT_GLYPHS",
    "HB_NO_LAYOUT_FEATURE_PARAMS",
    "HB_NO_LAYOUT_RARELY_USED",
    "HB_NO_LAYOUT_UNUSED",
    "HB_NO_MATH",
    "HB_NO_META",
    "HB_NO_MMAP",
    "HB_NO_NAME",
    "HB_NO_OPEN",
    "HB_NO_OT_FETCH",
    "HB_NO_OT_FONT_GLYPH_NAMES",
    "HB_NO_PAINT",
    "HB_NO_SETLOCALE",
    "HB_NO_STYLE",
    "HB_NO_SUBSET_DEPEND",
    "HB_NO_VERTICAL",
]

CONFIGS = [
    {"name": "default_O2", "opt": "/O2", "defines": [], "desc": "Default HarfBuzz (/O2)"},
    {"name": "default_O1", "opt": "/O1", "defines": [], "desc": "Default HarfBuzz (/O1, size-optimized)"},
    {"name": "default_hb_ft_O2", "opt": "/O2", "defines": ["HAVE_FREETYPE"], "desc": "Default + hb-ft (/O2)"},
    {"name": "hb_lean_O2", "opt": "/O2", "defines": ["HB_LEAN"], "desc": "HB_LEAN (/O2)"},
    {"name": "hb_lean_O1", "opt": "/O1", "defines": ["HB_LEAN"], "desc": "HB_LEAN (/O1)"},
    {"name": "hb_mini_O2", "opt": "/O2", "defines": ["HB_MINI"], "desc": "HB_MINI (/O2)"},
    {"name": "hb_lean_mini_O1", "opt": "/O1", "defines": ["HB_LEAN", "HB_MINI"], "desc": "HB_LEAN + HB_MINI (/O1)"},
    {"name": "lnv_slim_keep_aat_O2", "opt": "/O2", "defines": LNV_SLIM_BASE,
     "desc": "Custom slim keeping VAR+MT+METRICS+LEGACY+AAT (/O2)"},
    {"name": "lnv_slim_keep_aat_O1", "opt": "/O1", "defines": LNV_SLIM_BASE,
     "desc": "Custom slim keeping VAR+MT+METRICS+LEGACY+AAT (/O1)"},
    {"name": "lnv_slim_no_aat_O1", "opt": "/O1", "defines": LNV_SLIM_BASE + ["HB_NO_AAT"],
     "desc": "Custom slim keeping VAR+MT+METRICS+LEGACY, no AAT (/O1)"},
]

# lld-link /MAP format line:
#   Address  Size     Align Out     In      Symbol
#   00001000 00000420     16 .text   path\to\lib.lib(obj.obj):(.text$mn)
MAP_LINE_RE = re.compile(
    r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+\d+\s+(\S+)\s+(\S.*)$"
)


def classify_obj(in_field: str) -> str:
    low = in_field.lower()
    if "hb_cfg_" in low or "harfbuzz" in low:
        return "harfbuzz"
    if "lnv_freetype" in low or "freetype" in low:
        return "freetype"
    if "lnv_sheenbidi" in low or "sheenbidi" in low:
        return "sheenbidi"
    if "lnv_unibreak" in low or "unibreak" in low:
        return "unibreak"
    if "hb_config_probe" in low:
        return "probe"
    return "crt_other"


def parse_lld_map(map_path: pathlib.Path) -> dict:
    """Attribute linked section bytes by input object/archive from lld-link /LLDMAP."""
    totals = {"harfbuzz": 0, "freetype": 0, "sheenbidi": 0, "unibreak": 0, "probe": 0, "crt_other": 0}
    in_input_section = False
    cur_out = ""
    countable_outs = {".text", ".rdata", ".data", ".pdata", ".xdata"}
    line_re = re.compile(r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+(\d+) (.*)$")
    for line in map_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m_hdr = line_re.match(line)
        if not m_hdr:
            continue
        size = int(m_hdr.group(2), 16)
        tail = m_hdr.group(4)
        # Out lines start immediately with section name (no leading spaces);
        # In lines are indented by 8 spaces and contain ':('; Symbol lines by 16 spaces.
        if not tail.startswith(" "):
            cur_out = tail.split()[0]
        elif tail.startswith("        ") and not tail.startswith("         ") and ":(" in tail:
            if cur_out in countable_outs:
                bucket = classify_obj(tail.strip())
                totals[bucket] += size
                in_input_section = True
    if not in_input_section:
        raise RuntimeError(f"Failed to parse any input sections from lld-link map: {map_path}")
    return totals


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--build-dir", required=True, help="Release build dir containing lnv_freetype/sheenbidi/unibreak libs")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    repo = pathlib.Path(args.repo).resolve()
    bdir = pathlib.Path(args.build_dir).resolve()
    out_dir = pathlib.Path(args.out_dir).resolve()
    work_dir = out_dir / "hb_size_work"
    work_dir.mkdir(parents=True, exist_ok=True)

    ft_lib = bdir / "third_party" / "lnv_freetype.lib"
    sb_lib = bdir / "third_party" / "lnv_sheenbidi.lib"
    ub_lib = bdir / "third_party" / "lnv_unibreak.lib"
    for lib in (ft_lib, sb_lib, ub_lib):
        if not lib.exists():
            print(f"Missing required library: {lib}", file=sys.stderr)
            return 1

    hb_src = repo / "third_party" / "harfbuzz" / "src" / "harfbuzz.cc"
    probe_src = repo / "poc" / "t1-text" / "hb_config_probe.c"

    inc_flags = [
        f"/I{repo / 'third_party' / 'harfbuzz' / 'src'}",
        f"/I{repo / 'third_party' / 'freetype' / 'include'}",
        f"/I{repo / 'third_party'}",
        f"/I{repo / 'third_party' / 'sheenbidi' / 'Headers'}",
        f"/I{repo / 'third_party' / 'libunibreak' / 'src'}",
    ]
    ft_defs = [
        '/DFT_CONFIG_OPTIONS_H=<lnv_ftoption.h>',
        '/DFT_CONFIG_MODULES_H=<lnv_ftmodule.h>',
    ]

    results = []
    baseline_ck = None

    for cfg in CONFIGS:
        name = cfg["name"]
        opt = cfg["opt"]
        defs = cfg["defines"]
        hb_obj = work_dir / f"hb_cfg_{name}.obj"
        probe_obj = work_dir / f"hb_config_probe_{name}.obj"
        exe_path = work_dir / f"probe_{name}.exe"
        map_path = work_dir / f"probe_{name}.map"

        def_flags = [f"/D{d}" for d in defs]

        # 1. Compile HarfBuzz single-file build with this config's flags.
        cmd_hb = [
            "cl.exe", "/nologo", "/c", "/std:c++17", "/utf-8", "/MD", opt, "/DNDEBUG",
            "/Gy", "/Gw", "/bigobj", "/GR-", "/EHs-c-", "/W0",
            *inc_flags, *ft_defs, *def_flags,
            f"/Fo{hb_obj}", str(hb_src),
        ]
        print(f"[{name}] compiling harfbuzz.cc ({opt}, {len(defs)} defines)...", flush=True)
        r = subprocess.run(cmd_hb, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAILED compiling harfbuzz for {name}:\n{r.stdout}\n{r.stderr}", file=sys.stderr)
            return 1

        # 2. Compile probe C file with matching feature defines so stripped APIs are gated out.
        cmd_pr = [
            "cl.exe", "/nologo", "/c", "/std:c17", "/utf-8", "/MD", opt, "/DNDEBUG",
            "/Gy", "/Gw", "/W3",
            *inc_flags, *ft_defs, *def_flags,
            f"/Fo{probe_obj}", str(probe_src),
        ]
        r = subprocess.run(cmd_pr, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAILED compiling probe for {name}:\n{r.stdout}\n{r.stderr}", file=sys.stderr)
            return 1

        # 3. Link with lld-link /LLDMAP /OPT:REF /OPT:ICF.
        cmd_ld = [
            "lld-link.exe", "/NOLOGO", "/OPT:REF", "/OPT:ICF",
            f"/LLDMAP:{map_path}",
            f"/OUT:{exe_path}",
            str(probe_obj), str(hb_obj), str(ft_lib), str(sb_lib), str(ub_lib),
            "msvcrt.lib", "ucrt.lib", "vcruntime.lib", "kernel32.lib",
        ]
        r = subprocess.run(cmd_ld, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAILED linking {name}:\n{r.stdout}\n{r.stderr}", file=sys.stderr)
            return 1

        # 4. Run probe binary to check actual shaping parity & feature availability.
        r = subprocess.run([str(exe_path)], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAILED running {name}:\n{r.stdout}\n{r.stderr}", file=sys.stderr)
            return 1
        feat = json.loads(r.stdout.strip())
        if baseline_ck is None:
            baseline_ck = {k: feat[k] for k in ("lat_ck", "ara_ck", "dev_ck", "tha_ck", "emj_ck")}

        shaping_identical = all(feat[k] == baseline_ck[k] for k in baseline_ck)
        sizes = parse_lld_map(map_path)
        exe_bytes = exe_path.stat().st_size

        entry = {
            "name": name,
            "opt": opt,
            "desc": cfg["desc"],
            "defines": defs,
            "exe_bytes": exe_bytes,
            "harfbuzz_bytes": sizes["harfbuzz"],
            "freetype_bytes": sizes["freetype"],
            "sheenbidi_bytes": sizes["sheenbidi"],
            "unibreak_bytes": sizes["unibreak"],
            "crt_other_bytes": sizes["crt_other"] + sizes["probe"],
            "harfbuzz_kib": round(sizes["harfbuzz"] / 1024.0, 1),
            "freetype_kib": round(sizes["freetype"] / 1024.0, 1),
            "sheenbidi_kib": round(sizes["sheenbidi"] / 1024.0, 1),
            "unibreak_kib": round(sizes["unibreak"] / 1024.0, 1),
            "exe_kib": round(exe_bytes / 1024.0, 1),
            "shaping_identical_to_default": shaping_identical,
            "features": feat,
        }
        results.append(entry)
        print(
            f"  -> HB={entry['harfbuzz_kib']} KiB | FT={entry['freetype_kib']} KiB | "
            f"EXE={entry['exe_kib']} KiB | shaping_eq={shaping_identical} | "
            f"var={feat['var_adv_changes']} metrics={feat['ot_metrics_ok']} "
            f"color={feat['color_layers']}/{feat['color_paint']} math={feat['math_data']}",
            flush=True,
        )

    out_json = out_dir / "hb_configs_size_and_features.json"
    out_json.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")

    out_csv = out_dir / "hb_configs_size_and_features.csv"
    with out_csv.open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow([
            "name", "opt", "harfbuzz_kib", "freetype_kib", "sheenbidi_kib", "unibreak_kib",
            "exe_kib", "shaping_eq", "var_adv_changes", "h_extents_ok", "ot_metrics_ok",
            "color_layers", "color_paint", "math_data", "serialize_ok", "desc"
        ])
        for e in results:
            ft = e["features"]
            w.writerow([
                e["name"], e["opt"], e["harfbuzz_kib"], e["freetype_kib"],
                e["sheenbidi_kib"], e["unibreak_kib"], e["exe_kib"],
                int(e["shaping_identical_to_default"]),
                ft["var_adv_changes"], ft["h_extents_ok"], ft["ot_metrics_ok"],
                ft["color_layers"], ft["color_paint"], ft["math_data"], ft["serialize_ok"],
                e["desc"]
            ])

    print(f"Wrote {out_json} and {out_csv}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
