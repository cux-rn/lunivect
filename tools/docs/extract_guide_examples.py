#!/usr/bin/env python3
"""Extract ```c code blocks from docs/guides/*.md for C17 + C++17 compile verification (T4S-DOC-01).

Generates `<out>/guide_examples.c` and `<out>/guide_examples.cpp` (compile-only translation units)
with a shared preamble providing public Lunivect headers, `TRY(ctx, expr)`, and typed context
parameters / stub callbacks so every C snippet in `docs/guides/*.md` is type-checked in both C17
and C++17 by CI.
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys
import textwrap

FENCE_C_RE = re.compile(r"^[ \t]*```c[ \t]*\n(.*?)^[ \t]*```[ \t]*$", re.MULTILINE | re.DOTALL)
# A snippet with a function (or a type for it) defines handlers: it stays at file scope, and later snippets can use them.
FILE_SCOPE_RE = re.compile(r"^static\s[^;=]*?\b(\w+)\([^;]*?\)[^;]*\n\{", re.MULTILINE)
# Some snippets are whole programs. There can be one `main` in a file: each gets a name of its own.
MAIN_RE = re.compile(r"^int main\((.*?)\)$", re.MULTILINE)
INCLUDE_LINE_RE = re.compile(r'^\s*#\s*include\s+[<"][^>"]+[>"]\s*$')

PREAMBLE = """\
/* Extracted from docs/guides/ Markdown files for C17 and C++17 compile verification; do not edit.
 * SPDX-License-Identifier: MIT */
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/render2d_text.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_machine.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/layout.h"
#include "lunivect/audio.h"
#include "lunivect/platform.h"
#include "lunivect/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRY(ctx, expr)                                                                 \\
    do {                                                                               \\
        LnvResult lnv_guide_r_ = (expr);                                               \\
        if (lnv_guide_r_ != LNV_OK) {                                                  \\
            (void)(ctx);                                                               \\
            goto fail;                                                                 \\
        }                                                                              \\
    } while (0)

static LnvMeasureResult my_widget_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    memset(&m, 0, sizeof(m));
    return m;
}

static void my_widget_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(self);
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
}

static void my_on_inc(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    LNV_UNUSED(user);
}

static LnvResult my_host_set_cursor(void *user, LnvSystemCursor cursor)
{
    LNV_UNUSED(user);
    LNV_UNUSED(cursor);
    return LNV_OK;
}

static LnvResult my_host_get_clipboard(void *user, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(out);
    return LNV_OK;
}

static LnvResult my_host_set_clipboard(void *user, const char *utf8)
{
    LNV_UNUSED(user);
    LNV_UNUSED(utf8);
    return LNV_OK;
}

static LnvResult my_host_set_text_input(void *user, bool enabled, LnvRect caret)
{
    LNV_UNUSED(user);
    LNV_UNUSED(enabled);
    LNV_UNUSED(caret);
    return LNV_OK;
}

static LnvResult my_host_open_url(void *user, const char *url)
{
    LNV_UNUSED(user);
    LNV_UNUSED(url);
    return LNV_OK;
}

static void my_host_request_frame(void *user)
{
    LNV_UNUSED(user);
}
"""


# Its code is pieces of whole programs: examples/android-app, which the Android build compiles; tools/android/test_package_aar.py
# compares the two.
WHOLE_PROGRAMS = ("10-android-app.md",)


def extract_guide_snippets(guides_dir, only_files=None):
    snippets = []
    allowed = set(only_files) if only_files else None
    for p in sorted(guides_dir.glob("*.md")):
        if p.name in WHOLE_PROGRAMS:
            continue
        if allowed is not None and p.name not in allowed:
            continue
        text = p.read_text(encoding="utf-8")
        for idx, m in enumerate(FENCE_C_RE.finditer(text)):
            raw = textwrap.dedent(m.group(1)).rstrip()
            includes = []
            body_lines = []
            for line in raw.splitlines():
                if INCLUDE_LINE_RE.match(line):
                    includes.append(line.strip())
                else:
                    body_lines.append(line)
            snippets.append((p.name, idx, includes, "\n".join(body_lines).strip()))
    return snippets


def stays_at_file_scope(body):
    return FILE_SCOPE_RE.search(body) is not None or body.startswith("typedef ")


def _guide_tag(filename):
    stem = pathlib.Path(filename).stem
    return re.sub(r"[^A-Za-z0-9]+", "_", stem).strip("_")


def build_tu(snippets, is_cpp):
    out = [PREAMBLE]
    seen_inc = set()
    for name, idx, includes, _ in snippets:
        for inc in includes:
            if inc not in seen_inc:
                seen_inc.add(inc)
                out.append(f"{inc} /* cited in {name} #{idx} */")
    out.append("")

    handlers = []
    snippet_fns = []
    for i, (name, idx, _, body) in enumerate(snippets):
        tag = _guide_tag(name)
        if stays_at_file_scope(body):
            handlers.extend(FILE_SCOPE_RE.findall(body))
            body = MAIN_RE.sub(
                lambda m, t=tag, k=idx: f"int lnv_guide_{t}_main_{k:02d}({m.group(1)});\nint lnv_guide_{t}_main_{k:02d}({m.group(1)})",
                body,
            )
            out += [f"/* Source: docs/guides/{name} snippet #{idx} */", body, ""]
            continue
        fn_name = f"guide_{tag}_{idx:02d}"
        snippet_fns.append(fn_name)
        has_try = "TRY(" in body
        # Avoid shadowing local declarations (e.g. `LnvTextEngine *te = NULL;` or `LnvUi *ui = ...`)
        decl_te = bool(re.search(r"\bLnvTextEngine\s*\*\s*te\b", body))
        decl_ui = bool(re.search(r"\bLnvUi\s*\*\s*ui\b", body))
        decl_r2d = bool(re.search(r"\bLnvRender2D\s*\*\s*r2d\b", body))
        params = [
            "LnvContext *ctx",
            "LnvGpuDevice *gpu_device",
            "LnvCanvas *canvas",
            "LnvWindow *win",
            "void *my_window_ctx",
        ]
        unused = ["ctx", "gpu_device", "canvas", "win", "my_window_ctx"]
        if not decl_te:
            params.append("LnvTextEngine *te")
            unused.append("te")
        if not decl_ui:
            params.append("LnvUi *ui")
            unused.append("ui")
        if not decl_r2d:
            params.append("LnvRender2D *r2d")
            unused.append("r2d")

        # C99 designated initializer blocks require C99/C17 or C++20 (MSVC /std:c++17 rejects them with C7555).
        uses_designator = bool(re.search(r"\{\s*\.[A-Za-z_]", body))
        if is_cpp and uses_designator:
            out.append("#if !defined(__cplusplus) || (__cplusplus >= 202002L)")

        out.append(f"/* Source: docs/guides/{name} snippet #{idx} */")
        out.append(f"static void {fn_name}({', '.join(params)})")
        out.append("{")
        for u in unused:
            out.append(f"    LNV_UNUSED({u});")
        for line in body.splitlines():
            out.append(f"    {line}" if line else "")
        if has_try:
            out.append("fail:")
            out.append("    return;")
        out.append("}")

        if is_cpp and uses_designator:
            out.append("#else")
            out.append(f"static void {fn_name}({', '.join(params)})")
            out.append("{")
            for u in unused:
                out.append(f"    LNV_UNUSED({u});")
            out.append("}")
            out.append("#endif")
        out.append("")

    # Reference all snippet functions and stub callbacks so -Wunused-function stays clean (take &fn for MSVC C4551).
    out.append("void lnv_guide_examples_touch_(void);")
    out.append("void lnv_guide_examples_touch_(void)")
    out.append("{")
    out.append("    (void)&my_widget_measure;")
    out.append("    (void)&my_widget_draw;")
    out.append("    (void)&my_on_inc;")
    out.append("    (void)&my_host_set_cursor;")
    out.append("    (void)&my_host_get_clipboard;")
    out.append("    (void)&my_host_set_clipboard;")
    out.append("    (void)&my_host_set_text_input;")
    out.append("    (void)&my_host_open_url;")
    out.append("    (void)&my_host_request_frame;")
    for name in handlers:
        out.append(f"    (void)&{name};")
    for fn_name in snippet_fns:
        out.append(f"    (void)&{fn_name};")
    out.append("}")
    out.append("")
    return "\n".join(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--guides-dir", type=pathlib.Path, required=True)
    ap.add_argument("--out", type=pathlib.Path)
    ap.add_argument("--out-c", type=pathlib.Path, help="Write only the C TU to this exact path")
    ap.add_argument("--files", nargs="*", help="Only extract snippets from these markdown basenames")
    a = ap.parse_args(argv)

    snippets = extract_guide_snippets(a.guides_dir, only_files=a.files)
    if not snippets:
        print(f"extract_guide_examples: no ```c snippets found in {a.guides_dir}", file=sys.stderr)
        return 1

    if a.out_c is not None:
        a.out_c.parent.mkdir(parents=True, exist_ok=True)
        a.out_c.write_text(build_tu(snippets, is_cpp=False), encoding="utf-8", newline="\n")
        print(f"extract_guide_examples: extracted {len(snippets)} C snippets to {a.out_c}")
        return 0

    if a.out is None:
        print("extract_guide_examples: pass --out or --out-c", file=sys.stderr)
        return 2

    a.out.mkdir(parents=True, exist_ok=True)
    c_path = a.out / "guide_examples.c"
    cpp_path = a.out / "guide_examples.cpp"
    c_path.write_text(build_tu(snippets, is_cpp=False), encoding="utf-8", newline="\n")
    cpp_path.write_text(build_tu(snippets, is_cpp=True), encoding="utf-8", newline="\n")
    print(f"extract_guide_examples: extracted {len(snippets)} C snippets from {a.guides_dir} to {a.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
