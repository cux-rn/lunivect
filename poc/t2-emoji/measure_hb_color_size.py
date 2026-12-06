#!/usr/bin/env python3
"""Measure HarfBuzz COLOR/PAINT/BITMAP macro size impact for PoC-T2 (ADR-0005 decision 6).

Compiles harfbuzz.cc with the repository's current lnv_harfbuzz macro set (baseline) vs adding
HB_NO_COLOR, HB_NO_PAINT, HB_NO_BITMAP, links a minimal shaping probe with /OPT:REF /OPT:ICF,
and records exact .obj and linked .exe deltas.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import subprocess
import sys

BASE_MACROS = [
    "HB_DISABLE_DEPRECATED",
    "HB_NO_MATH",
    "HB_NO_META",
    "HB_NO_STYLE",
    "HB_NO_VERTICAL",
    "HB_NO_BUFFER_SERIALIZE",
    "HB_NO_BUFFER_MESSAGE",
    "HB_NO_BUFFER_VERIFY",
    "HB_NO_OT_FONT_GLYPH_NAMES",
    "HB_NO_NAME",
    "HB_NO_OPEN",
    "HB_NO_MMAP",
    "HB_NO_GETENV",
    "HB_NO_SETLOCALE",
    "HB_NO_ERRNO",
    "HB_NO_ATEXIT",
    "HB_NO_FACE_COLLECT_UNICODES",
    "HB_NO_LAYOUT_FEATURE_PARAMS",
    "HB_NO_LAYOUT_COLLECT_GLYPHS",
    "HB_NO_LAYOUT_RARELY_USED",
    "HB_NO_OT_FETCH",
    "HB_NO_AAT",
]

CONFIGS = [
    ("baseline_current", []),
    ("no_paint_only", ["HB_NO_PAINT"]),
    ("no_bitmap", ["HB_NO_BITMAP"]),
    ("no_color_paint_bitmap", ["HB_NO_COLOR", "HB_NO_PAINT", "HB_NO_BITMAP"]),
]

PROBE_C = r"""
#include <hb.h>
#include <hb-ot.h>
int main(void) {
    hb_blob_t *b = hb_blob_get_empty();
    hb_face_t *f = hb_face_create(b, 0);
    hb_font_t *fn = hb_font_create(f);
    hb_ot_font_set_funcs(fn);
    hb_buffer_t *buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, "Hello", 5, 0, 5);
    hb_buffer_guess_segment_properties(buf);
    hb_shape(fn, buf, 0, 0);
    unsigned n = hb_buffer_get_length(buf);
    hb_buffer_destroy(buf);
    hb_font_destroy(fn);
    hb_face_destroy(f);
    return (int)n;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=".")
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args()

    repo = pathlib.Path(args.repo).resolve()
    out_dir = pathlib.Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    hb_src = repo / "third_party" / "harfbuzz" / "src" / "harfbuzz.cc"
    hb_inc = repo / "third_party" / "harfbuzz" / "src"
    probe_c = out_dir / "hb_probe.c"
    probe_c.write_text(PROBE_C, encoding="utf-8")

    results = []
    for name, extra in CONFIGS:
        obj = out_dir / f"hb_{name}.obj"
        exe = out_dir / f"hb_{name}.exe"
        defines = [f"/D{m}" for m in (BASE_MACROS + extra)]
        cmd_cc = [
            "cl", "/nologo", "/c", "/O2", "/DNDEBUG", "/MT", "/bigobj", "/GR-", "/EHs-c-",
            f"/I{hb_inc}", *defines, str(hb_src), f"/Fo{obj}",
        ]
        subprocess.run(cmd_cc, check=True)
        cmd_link = [
            "cl", "/nologo", "/O2", "/DNDEBUG", "/MT", f"/I{hb_inc}",
            str(probe_c), str(obj), f"/Fe{exe}",
            "/link", "/OPT:REF", "/OPT:ICF", "/INCREMENTAL:NO",
        ]
        subprocess.run(cmd_link, check=True)
        results.append({
            "config": name,
            "extra_macros": extra,
            "obj_bytes": obj.stat().st_size,
            "exe_bytes": exe.stat().st_size,
        })

    base_exe = results[0]["exe_bytes"]
    for r in results:
        r["exe_delta_bytes"] = r["exe_bytes"] - base_exe

    out_json = out_dir / "hb_color_size.json"
    out_json.write_text(json.dumps({"results": results}, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(results, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
