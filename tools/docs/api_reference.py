#!/usr/bin/env python3
"""Generates the API reference (docs/api/reference/) from the public headers (task T1-DOC-01).

    python tools/docs/api_reference.py --out docs/api/reference

One Markdown file per module (core, gpu, platform, ...), plus README.md as the index. Every
header contributes, in file order: its opening comment, section banners (/* ==== Name ==== */),
and each declaration with the comment right above it - LNV_API functions, LNV_INLINE helpers
(signature only), typedefs (structs in full) and runs of #define constants.

The headers are the source of truth; this is a reading aid. The output depends only on the
headers (no dates), so check_repo.py (tools/checks/generated.json) can require it to be current.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
INCLUDE = ROOT / "include" / "lunivect"
BANNER = re.compile(r"^/\*\s*=+\s*(.*?)\s*=+\s*\*/$")
STABILITY_RE = re.compile(r"@stability\s+(stable|experimental)\b")
MODULE_ORDER = ["core", "gpu", "render2d", "render3d", "scene3d", "ext_model_import", "text", "animation", "audio", "media", "platform", "image", "ui", "ext", "layout", "app", "game2d"]


def load_declared_modules():
    path = ROOT / "tools" / "checks" / "modules.json"
    if not path.is_file():
        return set()
    return set(json.loads(path.read_text(encoding="utf-8")).get("modules", {}))


HEADER_MODULE_OVERRIDES = {
    "media_controls": "platform",  # RFC-0031: lives in Lunivect::Platform, not Lunivect::Media
    "fs_watch": "platform",        # RFC-0035: lives in Lunivect::Platform (FSEvents/CoreServices)
    "folders": "platform",         # RFC-0039 section 8: needs shell32, ole32 and Foundation
    "collate": "platform",         # RFC-0042 section 7: needs CoreFoundation, and Java on Android
    "hotkeys": "platform",         # RFC-0042 section 5: works on an LnvPlatform
}


def module_of(rel, declared=None):
    """lunivect/core/x.h, config.h -> core; gpu.h, gpu_d3d11.h, backend/gpu.h -> gpu; ext/x.h -> ext_x or ext."""
    stem = rel[:-2] if rel.endswith(".h") else rel
    if stem in HEADER_MODULE_OVERRIDES:
        return HEADER_MODULE_OVERRIDES[stem]
    parts = rel.split("/")
    if parts[0] == "core" or rel == "config.h":
        return "core"
    if parts[0] == "ext" and len(parts) >= 2:
        sub = "ext_" + parts[1].split(".")[0]
        if declared and sub not in declared and "ext" in declared:
            return "ext"
        return sub
    if parts[0] == "backend":
        return parts[1].split(".")[0].split("_")[0]
    return parts[0].split(".")[0].split("_")[0]


def clean_comment(lines):
    text = "\n".join(lines).strip()
    text = re.sub(r"^/\*+", "", text)
    text = re.sub(r"\*+/$", "", text)
    out = []
    for line in text.split("\n"):
        line = re.sub(r"^\s*\* ?", "", line.rstrip())
        out.append(line)
    while out and not out[0].strip():
        out.pop(0)
    while out and not out[-1].strip():
        out.pop()
    if out:
        out[0] = out[0].lstrip()   # a one-line comment keeps the space after its opening marker
    return "\n".join(out)


def declaration_name(code):
    """The declared function or type name, for the item heading."""
    no_cmt = re.sub(r"/\*.*?\*/", "", code, flags=re.S)
    no_cmt = re.sub(r"//[^\n]*", "", no_cmt)
    flat = " ".join(no_cmt.split())
    m = re.search(r"\b([A-Za-z_]\w*)\s*\(", flat)
    if flat.startswith("typedef"):
        m2 = re.search(r"\}\s*([A-Za-z_]\w*)\s*;$", flat) or re.search(r"\(\s*\*\s*([A-Za-z_]\w*)\s*\)", flat) \
            or re.search(r"\b([A-Za-z_]\w*)\s*;$", flat)
        return m2.group(1) if m2 else None
    m_agg = re.match(r"^(?:struct|union)\s+([A-Za-z_]\w*)\s*\{", flat)
    if m_agg:
        return m_agg.group(1)
    if flat.startswith("#define"):
        return None
    return m.group(1) if m else None


def parse(path):
    """Items: ("intro", text), ("section", title), ("item", name, code, comment)."""
    lines = path.read_text(encoding="utf-8").split("\n")
    items, pending, i, n, first_comment = [], [], 0, len(lines), True
    guard = None
    while i < n:
        s = lines[i].strip()
        if s.startswith("/*"):
            block = [lines[i]]
            while "*/" not in lines[i] and i + 1 < n:
                i += 1
                block.append(lines[i])
            i += 1
            m = BANNER.match(s) if len(block) == 1 else None
            if m:
                items.append(("section", m.group(1)))
                pending = []
            elif first_comment:
                items.append(("intro", clean_comment(block)))
                first_comment = False
            else:
                pending = block
            continue
        first_comment = False
        if not s:
            pending = []
            i += 1
            continue
        if s.startswith("#ifndef ") and guard is None:
            guard = s.split()[1]
            i += 1
            continue
        if s.startswith("#define "):
            run = []
            while i < n and lines[i].strip().startswith("#define "):
                name = lines[i].split()[1]
                if name != guard and "(" not in name:
                    run.append(lines[i].rstrip())
                i += 1
            if run:
                items.append(("item", None, "\n".join(run), clean_comment(pending) if pending else ""))
            pending = []
            continue
        if s.startswith("#") or s.startswith("LNV_EXTERN_C") or s.startswith("struct ") and s.endswith(";"):
            pending = []
            i += 1
            continue
        if s.startswith(("LNV_API", "LNV_NORETURN LNV_API", "LNV_DEPRECATED(", "typedef", "LNV_INLINE")) or (
            s.startswith(("struct ", "union ")) and "{" in s
        ):
            code, depth = [], 0
            inline = s.startswith("LNV_INLINE")
            while i < n:
                line = lines[i]
                if inline and "{" in line and depth == 0:
                    code.append(line.split("{")[0].rstrip() + ";")
                    depth = line.count("{") - line.count("}")
                    i += 1
                    while i < n and depth > 0:
                        depth += lines[i].count("{") - lines[i].count("}")
                        i += 1
                    break
                code.append(line.rstrip())
                no_cmt_line = re.sub(r"/\*.*?\*/|//.*$", "", line).rstrip()
                depth += no_cmt_line.count("{") - no_cmt_line.count("}")
                i += 1
                if depth == 0 and no_cmt_line.endswith(";"):
                    break
            text = "\n".join(code)
            items.append(("item", declaration_name(text), text, clean_comment(pending) if pending else ""))
            pending = []
            continue
        pending = []
        i += 1
    return items


def resolve_stability(items):
    """Resolve effective @stability ('stable', 'experimental', or None) for each parsed item.

    Precedence: item doc comment > section banner > file intro comment. A section banner
    without an explicit @stability resets back to the file-level default so an experimental
    section cannot leak into subsequent sections.
    """
    file_stab = None
    section_stab = None
    last_typedef_stab = None
    out = []
    for it in items:
        kind = it[0]
        if kind == "intro":
            m = STABILITY_RE.search(it[1])
            if m:
                file_stab = m.group(1)
                section_stab = file_stab
            last_typedef_stab = None
            out.append((it, file_stab))
        elif kind == "section":
            m = STABILITY_RE.search(it[1])
            section_stab = m.group(1) if m else file_stab
            last_typedef_stab = None
            out.append((it, section_stab))
        else:
            _, _name, code, comment = it
            m = STABILITY_RE.search(comment)
            stripped = code.lstrip()
            if m:
                eff = m.group(1)
            elif stripped.startswith("#define") and last_typedef_stab is not None:
                # Constants immediately following a typedef inherit its @stability unless explicitly overridden.
                eff = last_typedef_stab
            else:
                eff = section_stab
            if stripped.startswith("typedef") and "{" not in code:
                last_typedef_stab = eff
            elif not stripped.startswith("#define"):
                last_typedef_stab = None
            out.append((it, eff))
    return out


def render_header(rel, items):
    out = [f"## `lunivect/{rel}`", ""]
    for it in items:
        if it[0] == "intro":
            out += [it[1], ""]
        elif it[0] == "section":
            out += [f"### {it[1]}", ""]
        else:
            _, name, code, comment = it
            if name:
                out += [f"#### `{name}`", ""]
            out += ["```c", code, "```", ""]
            if comment:
                out += [comment, ""]
    return out


def generate(out_dir):
    headers = sorted(p.relative_to(INCLUDE).as_posix() for p in INCLUDE.rglob("*.h"))
    declared = load_declared_modules()
    by_module = {}
    for rel in headers:
        by_module.setdefault(module_of(rel, declared), []).append(rel)
    modules = [m for m in MODULE_ORDER if m in by_module] + sorted(m for m in by_module if m not in MODULE_ORDER)
    files = {}
    index = ["# Lunivect API reference", "",
             "Generated by `tools/docs/api_reference.py` from the public headers in `include/lunivect/`; do not edit.",
             "The headers are authoritative. Conventions (results, threading, ownership): "
             "[docs/api/01-c-api-conventions.md](../01-c-api-conventions.md). "
             "What is implemented: [docs/status/feature-matrix.md](../../status/feature-matrix.md).", "",
             "| Module | Headers | Functions |", "|---|---|---|"]
    for m in modules:
        body = [f"# Module `{m}`", "", "Generated from the headers below; do not edit.", ""]
        count = 0
        for rel in by_module[m]:
            items = parse(INCLUDE / rel)
            count += sum(1 for it in items if it[0] == "item" and it[2].lstrip().startswith("LNV_API"))
            body += render_header(rel, items)
        files[f"{m}.md"] = "\n".join(body).rstrip("\n") + "\n"
        index.append(f"| [{m}]({m}.md) | {', '.join('`' + h + '`' for h in by_module[m])} | {count} |")
    files["README.md"] = "\n".join(index) + "\n"
    out_dir.mkdir(parents=True, exist_ok=True)
    for name, text in files.items():
        with open(out_dir / name, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    return sorted(files)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", required=True, type=pathlib.Path)
    a = ap.parse_args(argv)
    names = generate(a.out)
    print(f"api_reference: wrote {len(names)} files to {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
