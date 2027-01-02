#!/usr/bin/env python3
"""Verify guide commands, presets, tool invocations, includes, example sync, and SUPPORT.md (TR-DOC-01).

Covers what `check_repo.py` and `doc.skill.*` do not check:
  1. Every `cmake --preset`, `cmake --build --preset`, and `ctest --preset` in `docs/guides/*.md`
     and `README.md` exists in `CMakePresets.json`.
  2. Every repo-local `tools/...`, `examples/...`, `include/...`, `specs/...`, `.github/workflows/...`
     path cited in `docs/guides/*.md` and `SUPPORT.md` exists.
  3. Every `--<flag>` passed to a repo `tools/**/*.py` script in `docs/guides/*.md` exists in that script.
  4. Every `#include "lunivect/..."` across ALL `docs/guides/*.md` (including `10-android-app.md`,
     skipped by `extract_guide_examples.py`) exists under `include/`.
  5. `docs/guides/09-ios-app.md` C and Swift blocks stay verbatim-synced with `examples/ios-app/`.
  6. `SUPPORT.md` relative links resolve to existing files and its `lnv_*`/`Lnv*`/`LNV_*` API
     identifiers exist in public headers.
  7. Every `KI-<NNN>` reference in `docs/guides/11-known-limits.md` and `18-troubleshooting.md`
     points to an existing `docs/known-issues/KI-<NNN>.md`.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import re
import shlex
import sys

TOOLS_CHECKS = pathlib.Path(__file__).resolve().parents[1] / "checks"
if str(TOOLS_CHECKS) not in sys.path:
    sys.path.insert(0, str(TOOLS_CHECKS))
import check_repo  # noqa: E402

FENCE_RE = re.compile(r"^[ \t]*```([A-Za-z0-9_+-]*)[ \t]*\n(.*?)^[ \t]*```[ \t]*$", re.MULTILINE | re.DOTALL)
INC_RE = re.compile(r'#\s*include\s+"(lunivect/[^"]+)"')
PRESET_CFG_RE = re.compile(r"\bcmake\s+--preset\s+([A-Za-z0-9_$-]+)")
PRESET_BLD_RE = re.compile(r"\bcmake\s+--build\s+--preset\s+([A-Za-z0-9_$-]+)")
PRESET_TST_RE = re.compile(r"\bctest\s+--preset\s+([A-Za-z0-9_$-]+)")
URL_RE = re.compile(r"https?://[^\s)>]+")
REPO_PATH_RE = re.compile(
    r"(?<![A-Za-z0-9_./:-])((?:tools|examples|include|specs|\.github/workflows)/[A-Za-z0-9_./-]+)"
)
TOOL_CMD_RE = re.compile(r"\bpython3?\s+(tools/[A-Za-z0-9_./-]+\.py)([^\n]*)")
KI_RE = re.compile(r"\bKI-(\d+)\b")


def _strip_urls(text):
    return URL_RE.sub("", text)


def _check_presets(rel_str, text, cfg_p, bld_p, tst_p, errors):
    for m in PRESET_CFG_RE.finditer(text):
        p = m.group(1)
        if not p.startswith("$") and p not in cfg_p:
            errors.append(f"{rel_str}: unknown configure preset '{p}' in cmake --preset")
    for m in PRESET_BLD_RE.finditer(text):
        p = m.group(1)
        if not p.startswith("$") and p not in bld_p:
            errors.append(f"{rel_str}: unknown build preset '{p}' in cmake --build --preset")
    for m in PRESET_TST_RE.finditer(text):
        p = m.group(1)
        if not p.startswith("$") and p not in tst_p:
            errors.append(f"{rel_str}: unknown test preset '{p}' in ctest --preset")


def _check_repo_paths(root, rel_str, text, errors):
    clean = _strip_urls(text)
    seen = set()
    for m in REPO_PATH_RE.finditer(clean):
        raw = m.group(1).rstrip(".,:;)")
        if raw in seen or "<" in raw or "*" in raw or "..." in raw or "$" in raw:
            continue
        seen.add(raw)
        if not (root / raw).exists():
            errors.append(f"{rel_str}: referenced repo path does not exist: '{raw}'")


def _check_tool_flags(root, rel_str, text, errors):
    joined = re.sub(r"\\\r?\n", " ", text)
    for m in TOOL_CMD_RE.finditer(joined):
        script_rel = m.group(1)
        rest = m.group(2)
        script = root / script_rel
        if not script.is_file():
            errors.append(f"{rel_str}: referenced tool script missing: '{script_rel}'")
            continue
        src = script.read_text(encoding="utf-8", errors="replace")
        # Ignore command substitutions like $(...), trailing shell comments, and separate chained/inline commands.
        rest = re.split(r"`|;|&&|\|\||\|", rest, maxsplit=1)[0]
        rest = re.sub(r"#.*$", "", rest)
        rest = re.sub(r"\$\([^)]*\)", "", rest)
        for flag in re.findall(r"(--[A-Za-z0-9][A-Za-z0-9_-]*)", rest):
            if flag not in src:
                errors.append(f"{rel_str}: flag '{flag}' not found in '{script_rel}'")


def _check_includes(root, rel_str, text, errors):
    for m in INC_RE.finditer(text):
        hdr = m.group(1)
        if not (root / "include" / hdr).is_file():
            errors.append(f"{rel_str}: missing public header '#include \"{hdr}\"'")


def _check_ios_guide_sync(root, errors):
    guide = root / "docs" / "guides" / "09-ios-app.md"
    ex_c = root / "examples" / "ios-app" / "HelloC" / "main.c"
    ex_s = root / "examples" / "ios-app" / "HelloSwift" / "main.swift"
    if not (guide.is_file() and ex_c.is_file() and ex_s.is_file()):
        return
    gtxt = guide.read_text(encoding="utf-8")
    cm = re.search(r"```c\n(.*?)```", gtxt, re.S)
    sm = re.search(r"```swift\n(.*?)```", gtxt, re.S)
    if cm is None or cm.group(1).strip() not in ex_c.read_text(encoding="utf-8"):
        errors.append("docs/guides/09-ios-app.md: C example block out of sync with examples/ios-app/HelloC/main.c")
    if sm is None or sm.group(1).strip() not in ex_s.read_text(encoding="utf-8"):
        errors.append("docs/guides/09-ios-app.md: Swift example block out of sync with examples/ios-app/HelloSwift/main.swift")


def _check_ki_refs(root, rel_str, text, errors):
    ki_dir = root / "docs" / "known-issues"
    if not ki_dir.is_dir():
        return
    for num in sorted(set(KI_RE.findall(text))):
        if not (ki_dir / f"KI-{num}.md").is_file():
            errors.append(f"{rel_str}: references non-existent known issue 'KI-{num}'")


def check_guides(root):
    root = pathlib.Path(root).resolve()
    errors = []

    presets_path = root / "CMakePresets.json"
    if not presets_path.is_file():
        return ["CMakePresets.json: missing"]
    presets = json.loads(presets_path.read_text(encoding="utf-8"))
    cfg_p = {p["name"] for p in presets.get("configurePresets", [])}
    bld_p = {p["name"] for p in presets.get("buildPresets", [])}
    tst_p = {p["name"] for p in presets.get("testPresets", [])}

    guides_dir = root / "docs" / "guides"
    if guides_dir.is_dir():
        for p in sorted(guides_dir.glob("*.md")):
            rel_str = p.relative_to(root).as_posix()
            text = p.read_text(encoding="utf-8")
            _check_presets(rel_str, text, cfg_p, bld_p, tst_p, errors)
            _check_repo_paths(root, rel_str, text, errors)
            _check_tool_flags(root, rel_str, text, errors)
            _check_includes(root, rel_str, text, errors)
            if p.name in ("11-known-limits.md", "18-troubleshooting.md"):
                _check_ki_refs(root, rel_str, text, errors)

    readme = root / "README.md"
    if readme.is_file():
        _check_presets("README.md", readme.read_text(encoding="utf-8"), cfg_p, bld_p, tst_p, errors)

    support = root / "SUPPORT.md"
    if support.is_file():
        text = support.read_text(encoding="utf-8")
        lines = text.splitlines()
        check_repo.check_markdown_links(root, support, "SUPPORT.md", lines, errors)
        header_idents = check_repo.collect_public_header_identifiers(root, errors=errors, allow_missing=True)
        check_repo.check_doc_api_identifiers("SUPPORT.md", ("SUPPORT.md",), lines, header_idents, errors)
        _check_repo_paths(root, "SUPPORT.md", text, errors)

    _check_ios_guide_sync(root, errors)
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2])
    a = ap.parse_args(argv)
    errs = check_guides(a.root)
    if errs:
        print("Guide checks FAILED:", file=sys.stderr)
        for e in errs:
            print("  " + e, file=sys.stderr)
        return 1
    print("Guide checks passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
