#!/usr/bin/env python3
"""Repository guard checks (task T1-INFRA-02).

Usage: python tools/checks/check_repo.py [--root DIR]

Checks:
  1. text files are UTF-8 without BOM and use LF line endings (.bat/.cmd: CRLF);
  2. a source file in src/<module>/ includes no internal header of another module;
  3. nothing outside poc/ includes anything from poc/;
  4. public headers (include/) do not include operating-system headers;
  5. every TODO/FIXME carries a task id, e.g. TODO(T1-GPU-02);
  6. C/C++ sources and headers in include/, src/, tests/ carry an SPDX license line;
  7. module dependencies follow tools/checks/modules.json: the declared graph has no cycle,
     every src/<dir> is a declared module, and a module's sources, public headers and CMake
     links use only itself, its (optional) dependencies and their dependencies;
  8. generated files listed in tools/checks/generated.json match a fresh generator run
     (an entry with "platforms" runs only there, e.g. ["win32"] for fxc);
  9. every function in src/ that returns LNV_ERR_NOT_IMPLEMENTED is registered in
     docs/status/feature-matrix.md, and every registered function still returns it
     (not_implemented.py; AGENTS.md §2.1);
 10. no text file contains an unresolved merge conflict marker (a line starting with
     <<<<<<<, ||||||| or >>>>>>>; a bare ======= line is a Markdown heading underline, so it is allowed);
 11. src/ and include/ never compare `.size`/`->size` of the RFC-0021 versioned structs listed in
     `RFC0021_SIZE_TYPES` against `sizeof(<Type>)` — validations must use the frozen
     `LNV_*_SIZE_1_0` constants or prefix clamping instead;
 12. 1.0 C ABI gate (tools/checks/check_abi.py): schemas/api.schema.json matches specs/abi-1.0.json
     with zero deleted/mutated stable symbols or constants and zero stable->experimental type back-refs;
 13. Markdown files (.md) contain no broken local relative links (ignoring external URLs,
     same-file #anchors, fenced code blocks, and inline code spans);
 14. Documentation files (README.md, SKILL.md, docs/guides/**, docs/migration/**) only cite
     `lnv_*` / `Lnv*` / `LNV_*` identifiers that exist in `include/` (expanding `{a,b}` brace
     shorthands and exempting old-name/0.x table columns in `docs/migration/**`);
 15. Known-issue entry files under docs/known-issues/KI-<NNN>.md have valid format, unique IDs,
     matching filename/heading, and cover every ID listed in KNOWN_ISSUES.md (tools/known_issues.py);
 16. CMakePresets.json linux-clang-fuzz keeps fuzzer-no-link;address;undefined in LNV_SANITIZE so
     library code retains SanitizerCoverage instrumentation during libFuzzer runs;
 17. every `@stability stable` `LNV_API` declaration in `include/lunivect/` carries `@thread`,
     `@ownership`, and `@return` doc tags (API conventions §2.4);
 18. every public `typedef struct Lnv*Desc` with a `uint32_t size;` field provides a matching
     `lnv_*_desc_default(void)` or `lnv_*_desc_init(void)` inline helper (allowlisting non-input
     descriptors like `LnvWidgetClassDesc`);
 19. new decision records live in `docs/decisions/<YYYY-MM-DD>-<task>-<short-name>.md` with a
     first non-empty line matching `<YYYY-MM-DD> · <who>：<decision>` (or `:` / `·`), and root
     `DECISIONS.md` contains no entries dated 2026-12-23 or later.
 20. C code in src/, examples/ and apps/ gives lnv_node_set and lnv_node_set_<type> a value of the
     property's type (KI-2044): another one is refused every time, and nobody looks at the result. The types are those
     in the comments of ui_widgets.h, and a property without one is an error itself. Left out, because the script does
     not see the type: a property that is not named in the call, `{.type = ...}`, an element of an array, a compound
     literal, a macro around the call, and lnv_node_animate_to. A variable counts with what was written to it last
     before the call in the text of the function, whichever branch that was in.
 21. every LNV_UI_EVENT_* of ui.h says in the comment behind it who hears of it, and that is what is registered: in
     lnv_uireg_core_events_ (src/ui/ui_registry.c) or in metadata/widgets (RFC-0043 §18.5).
 22. a struct with `size` that is declared bare is not handed to a public function that reads that `size`: what is in it
     is chance, and a Debug build of MSVC hides it (Viewport3D drew nothing in Release, 2026-12-29). Seen is only what
     stands in one function: `Lnv... v;`, and `&v` in the call as the first use of it.
Each check has a deliberately violating case in test_check_repo.py.
Exit code 0 = clean, 1 = violations found.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import pathlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import not_implemented  # noqa: E402  (check 9)
import check_abi  # noqa: E402  (check 12)
import known_issues  # noqa: E402  (check 15)

SKIP_DIRS = {".git", ".claude", "build", "out", "node_modules", "__pycache__", ".cxx", ".gradle"}
# Vendored upstream code lives in third_party/<dir>/ and is checked by tools/deps/deps.py instead;
# files directly in third_party/ (manifest, CMake, glue) are ours and are checked here.
VENDOR_ROOT = "third_party"
TEXT_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm", ".cmake", ".txt", ".md", ".json", ".yml", ".yaml",
                 ".py", ".svg", ".in", ".ebnf", ".lnvl", ".bat", ".cmd", ".sh", ".toml", ".hlsl", ".hlsli", ""}
CODE_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm"}
OS_HEADERS = re.compile(r'#\s*include\s*[<"](windows\.h|pthread\.h|unistd\.h|sys/[^>"]+|dlfcn\.h|X11/[^>"]+|'
                        r'wayland-[^>"]+|android/[^>"]+|Cocoa/[^>"]+|AppKit/[^>"]+)[>"]')
INCLUDE_QUOTED = re.compile(r'#\s*include\s*"([^"]+)"')
INCLUDE_LUNIVECT = re.compile(r'#\s*include\s*[<"]lunivect/(ext/[A-Za-z0-9_]+|[A-Za-z0-9_]+)(/|\.h)')
CMAKE_TARGET = re.compile(r"\bLunivect::([A-Za-z0-9_]+(?:::[A-Za-z0-9_]+)?)")
TODO = re.compile(r"\b(TODO|FIXME)\b")
TODO_OK = re.compile(r"\b(TODO|FIXME)\(T\d+-[A-Z0-9]+(-[A-Z0-9]+)*\)")
CONFLICT_MARKER = re.compile(r"^(<{7}|\|{7}|>{7})(?: |$)")
MD_LINK = re.compile(r'!?\[[^\]]*\]\(([^)\s]+)(?:\s+"[^"]*")?\)')
MD_INLINE_CODE = re.compile(r"`[^`]*`")
MD_EXTERNAL_PREFIXES = ("http://", "https://", "mailto:", "file:", "#", "<")
# Written by tools/shaderc into the header of a filter of the application, with the name of its file.
GENERATED_API_IDENT = re.compile(r"lnv_filter_effect_[a-z0-9_]+")
DOC_API_IDENT = re.compile(
    r"(?<![A-Za-z0-9_*])"
    r"((?:lnv_[A-Za-z0-9_]+|Lnv[A-Z][A-Za-z0-9_]*|LNV_[A-Z0-9_]+)"
    r"(?:\{[A-Za-z0-9_,]+\}[A-Za-z0-9_]*)?)"
    r"(?![A-Za-z0-9_*])"
)
HEADER_API_IDENT = re.compile(r"\b(?:lnv_[A-Za-z0-9_]+|Lnv[A-Z][A-Za-z0-9_]*|LNV_[A-Z0-9_]+)\b")
BRACE_EXPANSION = re.compile(r"^([A-Za-z0-9_]+)\{([A-Za-z0-9_,]+)\}([A-Za-z0-9_]*)$")
MD_TABLE_SEP = re.compile(r"^\s*\|(?:\s*:?-+:?\s*\|)+\s*$")
MIGRATION_OLD_COL = re.compile(r"(0\.x|旧|old|before|removed|deprecated)", re.IGNORECASE)
# Explicitly approved cross-module internal headers (must cite an Accepted RFC/ADR).
# All other cross-module internal includes remain forbidden (check #2).
ALLOWED_INTERNAL_INCLUDES = {
    # Accepted RFC-0048 §6: the pieces of a text with their glyphs, which the public function has to count from the start each time,
    # and lnv_canvas_draw_text_layout_ex in two passes, for EffectText. All of them depend on the module already.
    ("render2d", "src/text/text_pieces.h"),
    ("ui", "src/text/text_pieces.h"),
    ("ui", "src/render2d/text_draw_ex.h"),
    # Accepted RFC-0008 §7: the bitmaps of colour glyphs are PNG, and a program with nothing but text has no use for the other formats.
    # Text depends on Image already; the header has one function.
    ("text", "src/image/image_png.h"),
    # Accepted RFC-0056 §2.2, §6: the UI draws a drawing through the functions that the drawing brings along, so that a program without
    # one is not linked with the code that plays it, and tells the canvas what `currentColor` is in an Image.
    ("ui", "src/render2d/drawing_ops.h"),
    # Accepted RFC-0025 §8.5.2, §9: the classes of Lunivect in Java are found and called in one way. Both depend on Core already; the
    # header has the functions that enter Java, leave it and find a class, and nothing on a system without it.
    ("platform", "src/core/android_java.h"),
    ("audio", "src/core/android_java.h"),
    # Accepted RFC-0025 §3.1.2: lnv_ios_main gives the backend that has UIKit three functions, because Platform does not know App.
    ("app", "src/platform/ios_internal.h"),
    # Accepted RFC-0059 §3: the bridge to TalkBack is in App, which knows the UI; the activity whose window it is, and the way into Java, are
    # those of Platform and Core.
    ("app", "src/platform/android_parts.h"),
    ("app", "src/core/android_java.h"),
    # Accepted RFC-0026 §8.0: a snapshot reads the tree and what is registered, and changes nothing. Inspect depends on UI already;
    # the headers have only functions that read.
    ("inspect", "src/ui/ui_class_list.h"),
    ("inspect", "src/ui/ui_inspect_bridge.h"),
    # Accepted RFC-0029 §5.6.1: an error that comes again in every frame of a canvas is in the log once, and still the last error of
    # the context. Render2D depends on Core already; the header has nothing but the function that sets it without a line in the log.
    ("render2d", "src/core/context_internal.h"),
    # Accepted RFC-0030 (PR #395): internal Win32 overlay opacity bridge shared by Platform and GPU
    # with SRWLOCK synchronization and zero Platform <-> GPU dependency edge.
    ("gpu", "src/core/win32_overlay_bridge.h"),
    ("platform", "src/core/win32_overlay_bridge.h"),
    # Accepted RFC-0039 §4.2: one conversion of paths for the system. Every module depends on Core already.
    ("app", "src/core/os_path.h"),
    ("media", "src/core/os_path.h"),
    ("platform", "src/core/os_path.h"),
    # Accepted RFC-0023 §2.2 (note of 2026-12-24): the Layout runtime queues structural changes and the end of an
    # instance while the UI can only be read. Layout depends on UI already; the header has nothing but that queue.
    ("layout", "src/ui/ui_late.h"),
    # Accepted RFC-0011 §4.4 (notes of 2026-12-24): the UI shows the first value of an animation at once, and its own value
    # again when the handle is destroyed. UI depends on Animation already; the header has only what no callback tells it.
    ("ui", "src/animation/anim_peek.h"),
    # Accepted RFC-0040 §3.1: Platform and UI read and write lists of files ("text/uri-list") with the same code.
    ("platform", "src/core/transfer_internal.h"),
    ("ui", "src/core/transfer_internal.h"),
    # Accepted RFC-0041 §3.1: Platform makes the patterns of an LnvDateStyle, the UI edits a date part by part, both with the
    # reader that lnv_date_time_format has.
    ("platform", "src/core/date_pattern.h"),
    ("ui", "src/core/date_pattern.h"),
    # Accepted RFC-0058 §10: the Layout runtime gives a node the machine that a document has for it, through the table of functions that
    # only lnv_ui_enable_machines_ puts there. Layout depends on UI already; the header has only that table.
    ("layout", "src/ui/ui_machine_layout.h"),
    # Accepted RFC-0043 §9.5: the Layout runtime asks the UI which classes are registered, one after the other. Layout depends on
    # UI already; the header has only that.
    ("layout", "src/ui/ui_class_list.h"),
    # Accepted RFC-0056 §2.3: the data of a drawing, which Ext::Svg writes and Render2D reads. Only numbers, no functions.
    ("ext", "src/render2d/drawing_internal.h"),
    # Accepted RFC-0024 §5.4 (revision of 2026-12-29): Render3D tells Scene3D, and Scene3D a Viewport3D, that a picture is no longer right.
    # All of them depend on Core already; the header has only a list that allocates nothing.
    ("render3d", "src/core/watch.h"),
    ("scene3d", "src/core/watch.h"),
    ("ext", "src/core/watch.h"),
    # Accepted RFC-0024 §5.1 (revision of 2026-12-29): Viewport3D is one of the built-in widgets, with a fixed number, but in a module of
    # its own because it needs Scene3D. It is written as the widgets in src/ui/widgets are, and asks a scene for its notices and cameras.
    ("ext", "src/ui/widgets/widget_common.h"),
    ("ext", "src/ui/ui_late.h"),
    ("ext", "src/scene3d/s3d_internal.h"),
}

# RFC-0021 §3.3: frozen 1.0 versioned structs whose `.size`/`->size` must never be compared against sizeof(T).
RFC0021_SIZE_TYPES = (
    "LnvAllocator",
    "LnvFileSystem",
    "LnvJobExecutor",
    "LnvLogSink",
    "LnvPlatformHostServices",
    "LnvGlyphRasterDesc",
    "LnvPlatformRawInputCaps",
    "LnvGpuCaps",
    "LnvGpuRenderPassDesc",
    "LnvGpuComputePipelineDesc",
    "LnvGpuD3D12Import",
    "LnvGpuD3D12TextureImport",
    "LnvGpuD3D12TexturePlaneImport",
    "LnvPakOpenDesc",
    "LnvAudioEngineDesc",
    "LnvAudioOutputDesc",
    "LnvAudioStreamDesc",
    "LnvAudioBusDesc",
    "LnvAudioDspDesc",
    "LnvAudioTapDesc",
    "LnvAudioWaveformDesc",
    "LnvRender2DStats",
)
_RFC0021_TYPE_ALT = "|".join(RFC0021_SIZE_TYPES)
C_COMMENT_OR_STRING = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*', re.S)
RFC0021_SIZE_CMP_LHS = re.compile(
    r"(?:->|\.)size\s*(?:<=|>=|<|>|==|!=)\s*(?:\([^)]*\)\s*)*sizeof\s*\(\s*(?:struct\s+)?(" + _RFC0021_TYPE_ALT + r")\s*\)"
)
RFC0021_SIZE_CMP_RHS = re.compile(
    r"sizeof\s*\(\s*(?:struct\s+)?(" + _RFC0021_TYPE_ALT + r")\s*\)\s*(?:<=|>=|<|>|==|!=)\s*(?:\([^)]*\)\s*)*"
    r"[A-Za-z_][A-Za-z0-9_.\->()\[\]]*(?:->|\.)size\b"
)
STRICT_TEXT_SUFFIXES = CODE_SUFFIXES | {".py", ".md", ".json", ".yml", ".yaml", ".cmake"}


def strip_c_comments(text):
    def _repl(m):
        s = m.group(0)
        if s[0] in ('"', "'"):
            return s
        return re.sub(r"[^\n]", " ", s)
    return C_COMMENT_OR_STRING.sub(_repl, text)
# Headers under include/lunivect/ that belong to no module.
SHARED_HEADERS = {"config", "backend"}
# Header-only inline bridges (no library target, no modules.json edge): allowed to include only
# the listed modules (and their transitive deps), and any includer must already allow all of them.
BRIDGE_HEADERS = {"media_ui": ("media", "ui"), "image_ui": ("image", "ui")}


def walk(root):
    for p in sorted(root.rglob("*")):
        if not p.is_file():
            continue
        parts = p.relative_to(root).parts
        if set(parts) & SKIP_DIRS:
            continue
        if VENDOR_ROOT in parts[:-2]:
            continue   # inside third_party/<dir>/
        yield p


# ---- module graph ------------------------------------------------------------------------

def load_modules(root, errors, allow_missing=False):
    path = root / "tools" / "checks" / "modules.json"
    if not path.exists():
        if not allow_missing:
            errors.append("tools/checks/modules.json: missing required module graph configuration")
        return None
    try:
        modules = json.loads(path.read_text(encoding="utf-8"))["modules"]
    except (ValueError, KeyError) as e:
        errors.append(f"tools/checks/modules.json: unreadable ({e})")
        return None
    for name, m in modules.items():
        for dep in m.get("deps", []) + m.get("optional", []):
            if dep not in modules:
                errors.append(f"tools/checks/modules.json: {name} depends on unknown module {dep}")
        for sub, deps in m.get("subdirs", {}).items():
            for dep in deps:
                if dep not in modules:
                    errors.append(f"tools/checks/modules.json: {name}/{sub} depends on unknown module {dep}")
    # cycle detection (iterative DFS with colours)
    state = {}
    for start in modules:
        if state.get(start):
            continue
        stack = [(start, iter(edges(modules, start)))]
        path_nodes = [start]
        state[start] = 1
        while stack:
            node, it = stack[-1]
            nxt = next(it, None)
            if nxt is None:
                state[node] = 2
                stack.pop()
                path_nodes.pop()
                continue
            if nxt not in modules:
                continue
            if state.get(nxt) == 1:
                cycle = path_nodes[path_nodes.index(nxt):] + [nxt]
                errors.append("tools/checks/modules.json: dependency cycle " + " -> ".join(cycle))
                return None
            if not state.get(nxt):
                state[nxt] = 1
                stack.append((nxt, iter(edges(modules, nxt))))
                path_nodes.append(nxt)
    return modules


def edges(modules, name):
    m = modules[name]
    return list(m.get("deps", [])) + list(m.get("optional", []))


def closure(modules, roots):
    seen, todo = set(), list(roots)
    while todo:
        n = todo.pop()
        if n in seen or n not in modules:
            continue
        seen.add(n)
        todo.extend(edges(modules, n))
    return seen


def allowed_for(modules, module, subdir):
    m = modules[module]
    if subdir is not None and subdir in m.get("subdirs", {}):
        return {module} | closure(modules, m["subdirs"][subdir])
    return {module} | closure(modules, edges(modules, module))


HEADER_MODULE_OVERRIDES = {
    "drawing": "render2d",         # RFC-0056: lives in Lunivect::Render2D
    "media_controls": "platform",  # RFC-0031: lives in Lunivect::Platform, not Lunivect::Media
    "fs_watch": "platform",        # RFC-0035: lives in Lunivect::Platform (FSEvents/CoreServices)
    "folders": "platform",         # RFC-0039 section 8: needs shell32, ole32 and Foundation
    "collate": "platform",         # RFC-0042 section 7: needs CoreFoundation, and Java on Android
    "hotkeys": "platform",         # RFC-0042 section 5: works on an LnvPlatform
    "platform_ios": "app",         # RFC-0025 section 3.1.2: lnv_ios_main runs an LnvApp
}


def header_module(name):
    """lunivect/<name>/... or lunivect/<name>.h -> module ('ext/x' -> 'ext_x')."""
    base = name[:-2] if name.endswith(".h") else name
    if base in HEADER_MODULE_OVERRIDES:
        return HEADER_MODULE_OVERRIDES[base]
    if name.startswith("ext/"):
        return "ext_" + name.split("/", 1)[1].split(".", 1)[0]
    return name.split("_", 1)[0]


def owner_of(rel_parts):
    """(module, subdir) for files whose module is defined by location, else (None, None)."""
    if len(rel_parts) >= 4 and rel_parts[0] == "src" and rel_parts[1] == "ext":
        return f"ext_{rel_parts[2]}", (rel_parts[3] if len(rel_parts) >= 5 else None)
    if len(rel_parts) >= 3 and rel_parts[0] == "src":
        return rel_parts[1], (rel_parts[2] if len(rel_parts) >= 4 else None)
    if len(rel_parts) >= 4 and rel_parts[0] == "include" and rel_parts[1] == "lunivect" and rel_parts[2] == "ext":
        name = rel_parts[3][:-2] if rel_parts[3].endswith(".h") else rel_parts[3]
        return f"ext_{name}", None
    if len(rel_parts) >= 3 and rel_parts[0] == "include" and rel_parts[1] == "lunivect":
        name = rel_parts[2]
        if len(rel_parts) == 3:
            name = name[:-2] if name.endswith(".h") else name
        mod = header_module(name)
        return (None, None) if mod in SHARED_HEADERS else (mod, None)
    return None, None


# ---- generated files -----------------------------------------------------------------------

def check_generated(root, errors, allow_missing=False):
    path = root / "tools" / "checks" / "generated.json"
    if not path.exists():
        if not allow_missing:
            errors.append("tools/checks/generated.json: missing required generated-file manifest")
        return
    try:
        generators = json.loads(path.read_text(encoding="utf-8"))["generators"]
    except (ValueError, KeyError) as e:
        errors.append(f"tools/checks/generated.json: unreadable ({e})")
        return
    for g in generators:
        name = g.get("name", "?")
        platforms = g.get("platforms")
        if platforms and sys.platform not in platforms:
            # e.g. DXBC needs fxc, which only exists on Windows; a Windows CI job checks it.
            print(f"note: generator {name} skipped (runs on {', '.join(platforms)})")
            continue
        with tempfile.TemporaryDirectory() as out:
            cmd = [out if a == "{out}" else a.replace("{out}", out) for a in g["command"]]
            if cmd and cmd[0] == "python":
                cmd[0] = sys.executable
            try:
                res = subprocess.run(cmd, cwd=root, capture_output=True, text=True, timeout=300)
            except (OSError, subprocess.TimeoutExpired) as e:
                errors.append(f"generator {name}: could not run ({e})")
                continue
            if res.returncode != 0:
                errors.append(f"generator {name}: exit code {res.returncode}: {res.stderr.strip()[:300]}")
                continue
            for o in g.get("outputs", []):
                fresh, committed = pathlib.Path(out) / o, root / o
                if not fresh.exists():
                    errors.append(f"generator {name}: did not produce {o}")
                elif not committed.exists():
                    errors.append(f"{o}: generated file is not committed (generator {name})")
                elif fresh.read_bytes() != committed.read_bytes():
                    errors.append(f"{o}: out of date, re-run generator {name}")


FUZZ_CI_LOOP = re.compile(r"^\s*for\s+t\s+in\s+([^;]+);\s*do\s*$", re.MULTILINE)
FUZZ_STEP_HEADER = re.compile(r"^\s*-\s*name:\s*Run fuzzers\s*$", re.MULTILINE)
FUZZ_HARDCODED_COUNT = re.compile(
    r"\b(?:Build|all|the)\s+(\d+)\s+(?:(?:Linux|libFuzzer)\b[^\n]*?fuzzers?|targets?)\b",
    re.IGNORECASE,
)


def check_fuzz_ci(root, errors, allow_missing=False):
    fuzz_dir = root / "tests" / "fuzz"
    ci_path = root / ".github" / "workflows" / "ci.yml"
    if not fuzz_dir.is_dir():
        if not allow_missing:
            errors.append("tests/fuzz: missing fuzz target directory")
        return
    if not ci_path.is_file():
        if not allow_missing:
            errors.append(".github/workflows/ci.yml: missing CI workflow file")
        return
    disk_targets = sorted(
        p.stem[len("fuzz_"):]
        for p in fuzz_dir.glob("fuzz_*.c")
        if p.is_file()
    )
    if not disk_targets:
        return
    ci_text = ci_path.read_text(encoding="utf-8", errors="replace")
    # Prefer the loop directly inside the `Run fuzzers` step so an earlier `for t in ...` cannot hijack it.
    step_m = FUZZ_STEP_HEADER.search(ci_text)
    search_region = ci_text[step_m.start():] if step_m else ci_text
    m = FUZZ_CI_LOOP.search(search_region)
    if not m:
        errors.append(".github/workflows/ci.yml: missing fuzz target loop (`for t in ...; do`)")
        return
    ci_targets = m.group(1).split()
    ci_set = set(ci_targets)
    if len(ci_targets) != len(ci_set):
        dups = sorted({t for t in ci_targets if ci_targets.count(t) > 1})
        errors.append(f".github/workflows/ci.yml: duplicate fuzz target(s) in loop: {', '.join(dups)}")
    disk_set = set(disk_targets)
    for t in disk_targets:
        if t not in ci_set:
            errors.append(
                f"tests/fuzz/fuzz_{t}.c: fuzz target '{t}' is missing from .github/workflows/ci.yml fuzz list"
            )
        corpus_dir = fuzz_dir / "corpus" / t
        if not corpus_dir.is_dir() or not any(p.is_file() for p in corpus_dir.iterdir()):
            errors.append(f"tests/fuzz/fuzz_{t}.c: missing non-empty corpus directory tests/fuzz/corpus/{t}/")
    for t in sorted(ci_set - disk_set):
        errors.append(
            f".github/workflows/ci.yml: fuzz target '{t}' has no matching tests/fuzz/fuzz_{t}.c"
        )
    for cm_cnt in FUZZ_HARDCODED_COUNT.finditer(ci_text):
        if int(cm_cnt.group(1)) != len(disk_targets):
            errors.append(
                f".github/workflows/ci.yml: hardcoded fuzz target count {cm_cnt.group(1)} "
                f"does not match tests/fuzz/ ({len(disk_targets)})"
            )

    # Keep tests/CMakeLists.txt (LNV_FUZZ_TARGETS) and tools/fuzz/run_campaign.py (TARGETS)
    # strictly in sync with .github/workflows/ci.yml.
    cmake_path = root / "tests" / "CMakeLists.txt"
    if not cmake_path.is_file():
        if not allow_missing:
            errors.append("tests/CMakeLists.txt: missing tests CMake file")
    else:
        cmake_text = cmake_path.read_text(encoding="utf-8", errors="replace")
        cmake_targets = set()
        for cm in re.finditer(
            r"(?:set\s*\(\s*|list\s*\(\s*APPEND\s+)LNV_FUZZ_TARGETS\s+([^)]*)\)",
            cmake_text,
        ):
            for tok in cm.group(1).split():
                if not tok.startswith("$") and not tok.startswith("#"):
                    cmake_targets.add(tok)
        for fm in re.finditer(
            r"foreach\s*\(\s*_mft\s+([^)]*)\)\s*list\s*\(\s*APPEND\s+LNV_FUZZ_TARGETS\s+\$\{_mft\}\s*\)",
            cmake_text,
            re.DOTALL,
        ):
            for tok in fm.group(1).split():
                if not tok.startswith("#"):
                    cmake_targets.add(tok)
        for t in sorted(ci_set - cmake_targets):
            errors.append(f"tests/CMakeLists.txt: fuzz target '{t}' is missing from LNV_FUZZ_TARGETS")
        for t in sorted(cmake_targets - ci_set):
            errors.append(
                f"tests/CMakeLists.txt: fuzz target '{t}' in LNV_FUZZ_TARGETS is missing from .github/workflows/ci.yml"
            )

    camp_path = root / "tools" / "fuzz" / "run_campaign.py"
    if not camp_path.is_file():
        if not allow_missing:
            errors.append("tools/fuzz/run_campaign.py: missing fuzz campaign runner")
    else:
        camp_text = camp_path.read_text(encoding="utf-8", errors="replace")
        cm = re.search(r"^TARGETS\s*=\s*\[(.*?)\]", camp_text, re.MULTILINE | re.DOTALL)
        if not cm:
            errors.append("tools/fuzz/run_campaign.py: missing TARGETS = [...] list")
        else:
            camp_list = re.findall(r'"([^"]+)"', cm.group(1))
            camp_targets = set(camp_list)
            if len(camp_list) != len(camp_targets):
                dups = sorted({t for t in camp_list if camp_list.count(t) > 1})
                errors.append(f"tools/fuzz/run_campaign.py: duplicate target(s) in TARGETS: {', '.join(dups)}")
            for t in sorted(ci_set - camp_targets):
                errors.append(f"tools/fuzz/run_campaign.py: fuzz target '{t}' is missing from TARGETS")
            for t in sorted(camp_targets - ci_set):
                errors.append(
                    f"tools/fuzz/run_campaign.py: fuzz target '{t}' in TARGETS is missing from .github/workflows/ci.yml"
                )

    ext_path = root / ".github" / "workflows" / "fuzz-extended.yml"
    if not ext_path.is_file():
        if not allow_missing:
            errors.append(".github/workflows/fuzz-extended.yml: missing extended fuzz workflow")
    else:
        ext_text = ext_path.read_text(encoding="utf-8", errors="replace")
        if "import run_campaign" not in ext_text or ".TARGETS" not in ext_text:
            errors.append(
                ".github/workflows/fuzz-extended.yml: must select matrix from tools/fuzz/run_campaign.py TARGETS"
            )
        for em in FUZZ_HARDCODED_COUNT.finditer(ext_text):
            if int(em.group(1)) != len(disk_targets):
                errors.append(
                    f".github/workflows/fuzz-extended.yml: hardcoded fuzz target count {em.group(1)} "
                    f"does not match tests/fuzz/ ({len(disk_targets)})"
                )


def check_fuzz_preset(root, errors, allow_missing=False):
    """Check 16: linux-clang-fuzz must keep fuzzer-no-link coverage instrumentation."""
    presets_path = root / "CMakePresets.json"
    if not presets_path.is_file():
        if not allow_missing:
            errors.append("CMakePresets.json: missing presets file")
        return
    try:
        data = json.loads(presets_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"CMakePresets.json: invalid JSON ({exc})")
        return
    presets = data.get("configurePresets", [])
    fuzz_preset = next((p for p in presets if isinstance(p, dict) and p.get("name") == "linux-clang-fuzz"), None)
    if fuzz_preset is None:
        if not allow_missing:
            errors.append("CMakePresets.json: missing configurePreset 'linux-clang-fuzz'")
        return
    cache_vars = fuzz_preset.get("cacheVariables", {})
    raw_san = str(cache_vars.get("LNV_SANITIZE", ""))
    tokens = {tok.strip() for tok in raw_san.split(";") if tok.strip()}
    required = ("fuzzer-no-link", "address", "undefined")
    missing = [tok for tok in required if tok not in tokens]
    if missing:
        errors.append(
            f"CMakePresets.json: linux-clang-fuzz LNV_SANITIZE='{raw_san}' missing {', '.join(missing)}"
        )


def check_markdown_links(root, path, rel_str, lines, errors):
    """Check 13: local relative Markdown links must resolve to an existing file or directory in root."""
    in_fence = False
    fence_char = ""
    for lineno, line in enumerate(lines, 1):
        stripped = line.lstrip()
        if not in_fence and (stripped.startswith("```") or stripped.startswith("~~~")):
            in_fence = True
            fence_char = stripped[:3]
            continue
        if in_fence:
            if stripped.startswith(fence_char):
                in_fence = False
            continue
        clean = MD_INLINE_CODE.sub("", line)
        for m in MD_LINK.finditer(clean):
            raw = m.group(1)
            if raw.startswith(MD_EXTERNAL_PREFIXES):
                continue
            target_part = raw.split("#", 1)[0].split("?", 1)[0]
            if not target_part:
                continue
            dest = (path.parent / target_part).resolve()
            try:
                dest.relative_to(root)
            except ValueError:
                errors.append(f"{rel_str}:{lineno}: relative link escapes repository ({raw})")
                continue
            if not dest.exists():
                errors.append(f"{rel_str}:{lineno}: broken relative link ({raw})")


def collect_public_header_identifiers(root, errors=None, allow_missing=False):
    """Collect all `lnv_*` / `Lnv*` / `LNV_*` identifiers declared or used in include/**/*.h, in the .hlsli for the shaders of
    applications, and the functions of the CMake files that applications include."""
    inc_dir = root / "include"
    if not inc_dir.is_dir():
        if errors is not None and not allow_missing:
            errors.append("include/: missing public header directory")
        return None
    idents = set()
    for p in sorted([*inc_dir.rglob("*.h"), *inc_dir.rglob("*.hlsli")]):
        if not p.is_file():
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        stripped = strip_c_comments(text)
        idents.update(HEADER_API_IDENT.findall(stripped))
    shaderc_py = root / "tools" / "shaderc" / "shaderc.py"
    if shaderc_py.is_file():
        idents.update(re.findall(r"#define\s+(LNV_SHADERC_[A-Z0-9_]+)\b", shaderc_py.read_text(encoding="utf-8", errors="replace")))
    cmake_dir = root / "cmake"        # installed CMake helpers whose functions are for applications, too
    if cmake_dir.is_dir():
        for cmake_file in sorted(cmake_dir.glob("*.cmake")):
            idents.update(re.findall(r"^function\((lnv_[a-z0-9_]+)", cmake_file.read_text(encoding="utf-8", errors="replace"), re.M))
    # Planned CMake helper referenced by docs/guides/11..15 (TR-DIST-01, authored on a parallel branch).
    idents.add("lnv_add_app")
    # An Android application names these in its manifest and its CMakeLists.txt.
    for p in (root / "src" / "platform" / "android" / "java").rglob("*.java"):
        idents.update(re.findall(r"^public (?:final )?class (Lnv\w+)", p.read_text(encoding="utf-8", errors="replace"), re.M))
    third_party = root / "third_party" / "CMakeLists.txt"
    if third_party.is_file():
        idents.update(re.findall(r"^\s*add_library\((lnv_agdk)\b", third_party.read_text(encoding="utf-8", errors="replace"), re.M))
    return idents


def is_doc_api_checked_path(parts):
    if parts in {("README.md",), ("SKILL.md",)}:
        return True
    if len(parts) >= 3 and parts[0] == "docs" and parts[1] in {"guides", "migration"} and parts[-1].endswith(".md"):
        return True
    return False


def _split_md_table_row(line):
    s = line.strip()
    if not (s.startswith("|") and s.endswith("|")):
        return None
    # Split on unescaped pipes.
    cells = re.split(r"(?<!\\)\|", s[1:-1])
    return [c.strip() for c in cells]


def check_doc_api_identifiers(rel_str, parts, lines, header_idents, errors):
    """Check 14: `lnv_*`/`Lnv*`/`LNV_*` tokens in user docs must exist in `include/`."""
    if header_idents is None:
        return
    is_migration = len(parts) >= 3 and parts[0] == "docs" and parts[1] == "migration"
    prev_cells = None
    in_table = False
    old_cols = set()

    for lineno, line in enumerate(lines, 1):
        cells = _split_md_table_row(line)
        if cells is None:
            in_table = False
            old_cols = set()
            prev_cells = None
            text_to_check = line
        else:
            if MD_TABLE_SEP.match(line) and prev_cells is not None:
                in_table = True
                old_cols = set()
                if is_migration:
                    for idx, hdr in enumerate(prev_cells):
                        if MIGRATION_OLD_COL.search(hdr):
                            old_cols.add(idx)
                prev_cells = None
                continue
            if in_table and old_cols:
                kept = [c for idx, c in enumerate(cells) if idx not in old_cols]
                text_to_check = " | ".join(kept)
            else:
                prev_cells = cells
                text_to_check = line

        for m in DOC_API_IDENT.finditer(text_to_check):
            tok = m.group(1)
            # Local macro temporaries in C examples use trailing underscore (e.g. lnv_r_);
            # public Lunivect APIs never end with `_`.
            if tok.endswith("_") and tok.startswith("lnv_"):
                continue
            bm = BRACE_EXPANSION.match(tok)
            if bm:
                prefix, body, suffix = bm.group(1), bm.group(2), bm.group(3)
                expanded = [f"{prefix}{opt}{suffix}" for opt in body.split(",") if opt]
            else:
                expanded = [tok]
            for ident in expanded:
                if ident not in header_idents and not GENERATED_API_IDENT.fullmatch(ident):
                    errors.append(
                        f"{rel_str}:{lineno}: unknown API identifier '{ident}' "
                        f"(not found in include/)"
                    )


PARITY_STATUSES = {"implemented", "planned", "n/a", "gap"}
PARITY_CODE_SPAN = re.compile(r"`([^`]+)`")
PARITY_SYMBOL_IDENT = re.compile(r"^(?:lnv_[a-z0-9_]+|Lnv[A-Z][A-Za-z0-9_]*|LNV_[A-Z0-9_]+)$")
PARITY_TASK_ID = re.compile(r"^T[0-9R][A-Z]*-[A-Z0-9-]+$")
PARITY_TASK_ROW = re.compile(r"^\|\s*(T[0-9R][A-Z]*-[A-Z0-9-]+)\s*\|")
PARITY_RFC_PATH = re.compile(r"^docs/rfc/[^\s`]+\.md$")


def collect_task_ids(root):
    tasks_md = root / "TASKS.md"
    if not tasks_md.is_file():
        return None
    ids = set()
    for line in tasks_md.read_text(encoding="utf-8", errors="replace").splitlines():
        m = PARITY_TASK_ROW.match(line)
        if m:
            ids.add(m.group(1))
    return ids


def check_parity_tables(root, header_idents, errors):
    """Check 17: docs/status/parity/*.md rows cite real header symbols or TASKS.md IDs."""
    parity_dir = root / "docs" / "status" / "parity"
    if not parity_dir.is_dir():
        return
    task_ids = collect_task_ids(root)
    for md_path in sorted(parity_dir.glob("*.md")):
        rel_str = md_path.relative_to(root).as_posix()
        lines = md_path.read_text(encoding="utf-8", errors="replace").splitlines()
        in_table = False
        status_col = None
        ref_col = None
        note_col = None
        for lineno, line in enumerate(lines, 1):
            cells = _split_md_table_row(line)
            if cells is None:
                in_table = False
                status_col = ref_col = note_col = None
                continue
            if all(re.match(r"^:?-{2,}:?$", c.strip()) for c in cells if c.strip()):
                continue
            if not in_table:
                headers = [c.strip() for c in cells]
                if "状态" in headers and "依据" in headers:
                    in_table = True
                    status_col = headers.index("状态")
                    ref_col = headers.index("依据")
                    note_col = headers.index("备注") if "备注" in headers else None
                continue
            if status_col >= len(cells) or ref_col >= len(cells):
                errors.append(f"{rel_str}:{lineno}: malformed parity table row")
                continue
            status = cells[status_col].strip().strip("`")
            ref_cell = cells[ref_col].strip()
            note_cell = cells[note_col].strip() if (note_col is not None and note_col < len(cells)) else ""
            if status not in PARITY_STATUSES:
                errors.append(
                    f"{rel_str}:{lineno}: invalid parity status '{status}' "
                    f"(expected one of {sorted(PARITY_STATUSES)})"
                )
                continue
            spans = [m.group(1).strip() for m in PARITY_CODE_SPAN.finditer(ref_cell)]
            if status == "implemented":
                syms = [s for s in spans if PARITY_SYMBOL_IDENT.match(s)]
                if not syms:
                    errors.append(
                        f"{rel_str}:{lineno}: parity row 'implemented' must cite at least one "
                        f"backticked symbol in include/lunivect/"
                    )
                elif header_idents is not None:
                    for sym in syms:
                        if sym not in header_idents:
                            errors.append(
                                f"{rel_str}:{lineno}: parity row 'implemented' cites unknown symbol "
                                f"'{sym}' (not found in include/)"
                            )
            elif status == "planned":
                tids = [s for s in spans if PARITY_TASK_ID.match(s)]
                rfcs = [s for s in spans if PARITY_RFC_PATH.match(s)]
                if not tids and not rfcs:
                    errors.append(
                        f"{rel_str}:{lineno}: parity row 'planned' must cite at least one "
                        f"TASKS.md ID or docs/rfc/*.md path"
                    )
                if task_ids is not None:
                    for tid in tids:
                        if tid not in task_ids:
                            errors.append(
                                f"{rel_str}:{lineno}: parity row 'planned' cites unknown task '{tid}' "
                                f"(not found in TASKS.md)"
                            )
                for rfc in rfcs:
                    if not (root / rfc).is_file():
                        errors.append(
                            f"{rel_str}:{lineno}: parity row 'planned' cites missing RFC '{rfc}'"
                        )
            elif status == "n/a":
                if not note_cell or note_cell in {"—", "-"}:
                    errors.append(
                        f"{rel_str}:{lineno}: parity row 'n/a' must provide a reason in '备注'"
                    )
            elif status == "gap" and task_ids is not None:
                for tid in [s for s in spans if PARITY_TASK_ID.match(s)]:
                    if tid not in task_ids:
                        errors.append(
                            f"{rel_str}:{lineno}: parity row 'gap' cites unknown task '{tid}' "
                            f"(not found in TASKS.md)"
                        )


def check_stable_doc_tags(root, errors):
    """Rule 17 (A22): every @stability stable LNV_API declaration carries @thread, @ownership, @return."""
    inc_dir = root / "include" / "lunivect"
    if not inc_dir.is_dir():
        return
    tools_docs = pathlib.Path(__file__).resolve().parents[1] / "docs"
    if str(tools_docs) not in sys.path:
        sys.path.insert(0, str(tools_docs))
    import api_reference  # noqa: E402

    for p in sorted(inc_dir.rglob("*.h")):
        rel_p = p.relative_to(root).as_posix()
        for it, eff_stab in api_reference.resolve_stability(api_reference.parse(p)):
            if it[0] != "item" or eff_stab != "stable":
                continue
            _, name, code, comment = it
            if "LNV_API" not in " ".join(code.split()).split() or not name:
                continue
            missing = [tag for tag in ("@thread", "@ownership", "@return") if tag not in comment]
            if missing:
                errors.append(
                    f"{rel_p}: stable LNV_API '{name}' missing doc tag(s): {', '.join(missing)}"
                )


_DESC_STRUCT_RE = re.compile(r"\bstruct\s+(Lnv[A-Za-z0-9_]*Desc)\s*\{([^}]*)\}", re.S)
_DESC_DEFAULT_ALLOWLIST = {"LnvWidgetClassDesc"}


def _camel_to_snake_desc(name):
    s = name.replace("D3D11", "D3d11").replace("D3D12", "D3d12").replace("Render2D", "Render2d")
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    s = re.sub(r"([a-z]|[0-9](?!D(?![a-z])))([A-Z])", r"\1_\2", s)
    return s.lower()


def check_desc_defaults(root, errors):
    """Rule 18 (47-dogfood #12b): every public versioned Lnv*Desc provides *_default() or *_init()."""
    inc_dir = root / "include" / "lunivect"
    if not inc_dir.is_dir():
        return
    headers = sorted(inc_dir.rglob("*.h"))
    all_text = "\n".join(p.read_text(encoding="utf-8") for p in headers)
    for p in headers:
        rel_p = p.relative_to(root).as_posix()
        txt = strip_c_comments(p.read_text(encoding="utf-8"))
        seen_names = set()
        for m in _DESC_STRUCT_RE.finditer(txt):
            tname = m.group(1)
            if tname in seen_names or tname in _DESC_DEFAULT_ALLOWLIST:
                continue
            seen_names.add(tname)
            if not re.search(r"\buint32_t\s+size\s*;", m.group(2)):
                continue
            sn = _camel_to_snake_desc(tname)
            if not re.search(rf"\b{sn}_(default|init)\s*\(", all_text):
                errors.append(
                    f"{rel_p}: versioned descriptor '{tname}' is missing inline helper "
                    f"'{sn}_default(void)' (or '{sn}_init(void)')"
                )


# ---- check 20: a property is set with its own type (KI-2044) -----------------------------------

_PROP_TYPE_RE = re.compile(r"#define\s+(LNV_PROP_\w+)\s+\d+u\s*/\*\s*(\w+)\s*·")
_PROP_DEFINE_RE = re.compile(r"#define\s+(LNV_PROP_\w+)\s+\d+u")
_NODE_SET_RE = re.compile(r"\blnv_node_set(?:_(bool|int|float|length|color|string|string_n|enum))?\s*\(")
_VALUE_TYPES = {"BOOL": "Bool", "INT": "Int32", "INT32": "Int32", "FLOAT": "Float", "LENGTH": "Length", "COLOR": "Color",
                "STRING": "String", "STRING_N": "String", "ENUM": "Enum", "FLAGS": "Flags", "THICKNESS": "Thickness",
                "CORNER_RADII": "CornerRadii", "SIZE": "Size", "POINT": "Point", "TRANSFORM": "Transform2D",
                "IMAGE": "ImageRef", "BRUSH": "Brush", "DURATION": "Duration", "EASING": "Easing", "NODE": "NodeRef",
                "COMMAND": "CommandRef", "TRACKS": "Tracks", "SHADOWS": "Shadows", "FILTERS": "Filters"}


def _call_arguments(text, start):
    """The arguments of the call whose parenthesis has been opened before `start`, or [] if it does not end."""
    args, depth, begin = [], 0, start
    for i in range(start, len(text)):
        c = text[i]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                return args + [text[begin:i].strip()]
            depth -= 1
        elif c == "," and depth == 0:
            args.append(text[begin:i].strip())
            begin = i + 1
    return []


def _type_of_value(text, end, value):
    """The type that `&variable` was given last before `end` in the text of the same function, or None."""
    if not re.fullmatch(r"&\w+", value):
        return None
    v = re.escape(value[1:])
    begin = text.rfind("\n}", 0, end) + 1
    found = list(re.finditer(rf"\b{v}\.type\s*=\s*LNV_VALUE_(\w+)|\b{v}\s*=\s*(?:lnv_value_(\w+)\s*\()?", text[begin:end]))
    kind = (found[-1].group(1) or found[-1].group(2) or "").upper() if found else ""
    return _VALUE_TYPES.get(kind)


def check_property_types(root, errors):
    """Rule 20: see the list at the top."""
    header = root / "include" / "lunivect" / "ui_widgets.h"
    if not header.is_file():
        return
    text = header.read_text(encoding="utf-8")
    types = dict(_PROP_TYPE_RE.findall(text))
    for m in _PROP_DEFINE_RE.finditer(text.split("Built-in enum property values")[0]):
        if m.group(1) not in types:
            errors.append(f"include/lunivect/ui_widgets.h:{text.count(chr(10), 0, m.start()) + 1}: {m.group(1)} has no type in a "
                          "comment behind it (KI-2044; tools/metagen/metagen.py writes them)")
    paths = [p for top in ("src", "examples", "apps") if (root / top).is_dir() for p in sorted((root / top).rglob("*"))]
    for path in paths:
        if path.suffix not in (".c", ".h", ".cpp", ".hpp"):
            continue
        text = strip_c_comments(path.read_text(encoding="utf-8"))
        for m in _NODE_SET_RE.finditer(text):
            args = _call_arguments(text, m.end())
            if len(args) < 4 or args[2] not in types:
                continue
            given = _VALUE_TYPES[m.group(1).upper()] if m.group(1) else _type_of_value(text, m.start(), args[3])
            lineno = text.count("\n", 0, m.start()) + 1
            if types[args[2]] == "Unused":
                errors.append(f"{path.relative_to(root).as_posix()}:{lineno}: no widget has {args[2]} (KI-2044)")
            elif given is not None and given != types[args[2]]:
                errors.append(f"{path.relative_to(root).as_posix()}:{lineno}: {args[2]} is a {types[args[2]]}, "
                              f"and is never set to a {given} (KI-2044)")


# ---- check 21: who hears of an event -------------------------------------------------------------

_EVENT_DEFINE_RE = re.compile(r"^#define (LNV_UI_EVENT_\w+) \d+u[ \t]*(?:/\*[ \t]*(.*?)[ \t]*\*/)?[ \t]*$", re.M)
_EVENT_CORE_RE = re.compile(r'\{"on\w+", (LNV_UI_EVENT_\w+), (LNV_ROUTING_\w+)\}')
_EVENT_ROUTES = {
    "LNV_ROUTING_DIRECT": "only the node itself",
    "LNV_ROUTING_BUBBLE": "bubbles",
    "LNV_ROUTING_TUNNEL_BUBBLE": "preview, bubbles",
}
_EVENT_METADATA_ROUTES = {"direct": "only the node itself", "bubble": "bubbles", "tunnelBubble": "preview, bubbles"}


def check_event_routes(root, errors):
    """Rule 21: see the list at the top."""
    header = root / "include" / "lunivect" / "ui.h"
    registry = root / "src" / "ui" / "ui_registry.c"
    if not header.is_file() or not registry.is_file():
        return
    routes = {m.group(1): _EVENT_ROUTES.get(m.group(2)) for m in _EVENT_CORE_RE.finditer(registry.read_text(encoding="utf-8"))}
    for path in sorted((root / "metadata" / "widgets").glob("*.json")):
        for ev in json.loads(path.read_text(encoding="utf-8")).get("events", []):
            stem = re.sub(r"(?<!^)(?=[A-Z])", "_", ev["name"][2:]).upper()
            routes["LNV_UI_EVENT_" + stem] = _EVENT_METADATA_ROUTES.get(ev["routing"])
    text = header.read_text(encoding="utf-8")
    for m in _EVENT_DEFINE_RE.finditer(text):
        where = f"include/lunivect/ui.h:{text.count(chr(10), 0, m.start()) + 1}: {m.group(1)}"
        said = (m.group(2) or "").split(";")[0].strip()
        route = routes.get(m.group(1))
        if route is None:
            errors.append(f"{where} is registered neither in src/ui/ui_registry.c nor in metadata/widgets")
        elif said != route:
            errors.append(f"{where}: the comment behind it says {said!r}, but it is registered as {route!r}")


# ---- check 22: structs that a function fills up to their `size` -----------------------------------

_SIZED_STRUCT_RE = re.compile(r"\btypedef struct (Lnv\w+) \{\s*uint32_t\s+size;")
_PUBLIC_DEFINITION_RE = re.compile(r"^(?:LnvResult|void|bool) (lnv_\w*[a-z0-9])\(([^;{]*?)\)\s*\{", re.M)
_BARE_STRUCT_RE = re.compile(r"^[ \t]+(Lnv\w+) (\w+);", re.M)
_CALL_RE = re.compile(r"\b(lnv_\w+)\s*\(")


def check_sized_structs(root, errors):
    """Rule 22: see the list at the top."""
    sized, reads, texts = set(), set(), {}
    for path in sorted((root / "include").rglob("*.h")):
        sized.update(_SIZED_STRUCT_RE.findall(strip_c_comments(path.read_text(encoding="utf-8"))))
    for top in ("src", "apps", "examples", "benchmarks", "tests"):
        for path in sorted((root / top).rglob("*")):
            if path.suffix in (".c", ".h", ".cpp", ".hpp", ".m", ".mm"):
                texts[path] = strip_c_comments(path.read_text(encoding="utf-8", errors="replace"))
    for path, text in texts.items():
        if path.relative_to(root).parts[0] != "src":
            continue
        for m in _PUBLIC_DEFINITION_RE.finditer(text):
            body = text[m.end():text.find("\n}", m.end())]
            for index, parameter in enumerate(m.group(2).split(",")):
                p = re.fullmatch(r"\s*(Lnv\w+) \*(\w+)\s*", parameter)
                if p is None or p.group(1) not in sized:
                    continue
                use = re.search(rf"\b{p.group(2)}->size\b(?!\s*=[^=])|\bmemset\({p.group(2)},", body)
                if use is not None and not use.group(0).startswith("memset"):
                    reads.add((m.group(1), index))
    for path, text in texts.items():
        for m in _BARE_STRUCT_RE.finditer(text):
            if m.group(1) not in sized:
                continue
            end = text.find("\n}", m.end())
            first = re.search(rf"\b{m.group(2)}\b", text[m.end():end])
            if first is None or text[m.end() + first.start() - 1] != "&":
                continue
            at = m.end() + first.start()
            begin = text.rfind(";", 0, at) + 1
            for call in reversed(list(_CALL_RE.finditer(text, begin, at))):
                args = _call_arguments(text, call.end())
                if "&" + m.group(2) in args:
                    if (call.group(1), args.index("&" + m.group(2))) in reads:
                        errors.append(f"{path.relative_to(root).as_posix()}:{text.count(chr(10), 0, m.start()) + 1}: {m.group(2)} goes to "
                                      f"{call.group(1)} with whatever was in its `size`; begin with its ..._init() or ..._default()")
                    break


# ---- check 19: per-file decisions under docs/decisions/ and DECISIONS.md date cutoff ------

DECISIONS_SPLIT_DATE = "2026-12-23"
_DECISION_FILE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}-[A-Za-z0-9][A-Za-z0-9._-]*\.md$")
_DECISION_ENTRY_DATE_RE = re.compile(r"^\s*-\s+(\d{4}-\d{2}-\d{2})\s*·")
_DECISION_FIRST_LINE_RE = re.compile(r"^(?:-\s+)?\d{4}-\d{2}-\d{2}\s*·\s*[^·：:]+\s*[·：:]\s*\S")


_HLSL_VARIABLE_COMPONENT = re.compile(r"\]\s*\[(?!\s*\d+u?\s*\]|\[)")  # "]] [[" is between two attributes


def check_macro_names(root, errors):
    """One name for two macros of two source files under src/: in the single file they are one after the other. The compiler says so, but
    only the one of the system that has both."""
    seen = {}
    for path in sorted((root / "src").rglob("*.c")) if (root / "src").is_dir() else ():
        text = strip_c_comments(path.read_text(encoding="utf-8", errors="replace"))
        undefined = set(re.findall(r"^[ \t]*#[ \t]*undef[ \t]+(\w+)", text, re.M))
        for match in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+(\w+)((?:.*\\\n)*.*)$", text, re.M):
            if match.group(1) not in undefined:
                value = " ".join(match.group(2).replace("\\\n", " ").split())
                seen.setdefault(match.group(1), {}).setdefault(path.relative_to(root).as_posix(), set()).add(value)
    for name, files in seen.items():
        if len({tuple(sorted(values)) for values in files.values()}) > 1:
            errors.append(f"{', '.join(files)}: {name} is a macro in each of them, and not the same: the single-file version has both")


def check_hlsl_components(rel_str, text, errors):
    """The GLES driver of an Adreno 650 reads 0 when a component of a uniform is picked by a variable (KI-2254)."""
    code = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    for lineno, line in enumerate(code.splitlines(), 1):
        if _HLSL_VARIABLE_COMPONENT.search(line.split("//", 1)[0]):
            errors.append(f"{rel_str}:{lineno}: a component picked by a variable; take the whole float4 and choose with '?:' (KI-2254)")


def check_decisions(root, errors):
    """Rule 19: validate docs/decisions/*.md format and forbid DECISIONS.md entries >= 2026-12-23."""
    decisions_md = root / "DECISIONS.md"
    if decisions_md.is_file():
        for lineno, ln in enumerate(decisions_md.read_text(encoding="utf-8").splitlines(), 1):
            m = _DECISION_ENTRY_DATE_RE.match(ln)
            if m and m.group(1) >= DECISIONS_SPLIT_DATE:
                errors.append(
                    f"DECISIONS.md:{lineno}: decision entry dated {m.group(1)} (>= {DECISIONS_SPLIT_DATE}) "
                    "must live under docs/decisions/<YYYY-MM-DD>-<task>-<short-name>.md"
                )
    decisions_dir = root / "docs" / "decisions"
    if not decisions_dir.is_dir():
        return
    for p in sorted(decisions_dir.glob("*.md")):
        if p.name == "README.md":
            continue
        rel_p = p.relative_to(root).as_posix()
        if not _DECISION_FILE_RE.match(p.name):
            errors.append(
                f"{rel_p}: invalid decision filename; expected <YYYY-MM-DD>-<task>-<short-name>.md"
            )
        first_line = ""
        for ln in p.read_text(encoding="utf-8").splitlines():
            if ln.strip():
                first_line = ln.strip()
                break
        if not _DECISION_FIRST_LINE_RE.match(first_line):
            errors.append(
                f"{rel_p}: first line must match '<YYYY-MM-DD> · <who>：<decision>' (got {first_line!r})"
            )


# ---- all checks ------------------------------------------------------------------------------

def run_checks(root, allow_missing_configs=False):
    root = pathlib.Path(root).resolve()
    errors = []
    binary_dirs = [root / "tests" / "fuzz" / "corpus"]
    modules = load_modules(root, errors, allow_missing=allow_missing_configs)
    header_idents = collect_public_header_identifiers(root, errors, allow_missing=allow_missing_configs)

    def rel(p):
        return p.relative_to(root).as_posix()

    if modules is not None and (root / "src").is_dir():
        for d in sorted((root / "src").iterdir()):
            if not d.is_dir():
                continue
            if d.name == "ext":
                for sub in sorted(d.iterdir()):
                    if sub.is_dir() and f"ext_{sub.name}" not in modules:
                        errors.append(f"src/ext/{sub.name}: not a module declared in tools/checks/modules.json")
            elif d.name not in modules:
                errors.append(f"src/{d.name}: not a module declared in tools/checks/modules.json")

    for path in walk(root):
        if any(b in path.parents for b in binary_dirs):
            continue
        name = path.name
        suffix = path.suffix.lower()
        if suffix not in TEXT_SUFFIXES and name not in {"LICENSE", ".gitignore", ".gitattributes", ".editorconfig"}:
            continue
        data = path.read_bytes()
        if b"\0" in data:
            if suffix in STRICT_TEXT_SUFFIXES or name == "CMakeLists.txt":
                errors.append(f"{rel(path)}: unexpected NUL byte in source/text file")
            continue  # binary file with a text-like name
        if data.startswith(b"\xef\xbb\xbf"):
            errors.append(f"{rel(path)}: UTF-8 BOM")
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError as e:
            errors.append(f"{rel(path)}: not UTF-8 ({e})")
            continue
        if suffix in {".bat", ".cmd"}:
            if re.search(rb"(?<!\r)\n", data):
                errors.append(f"{rel(path)}: batch file must use CRLF")
        elif b"\r\n" in data:
            errors.append(f"{rel(path)}: CRLF line endings (repository uses LF)")

        parts = path.relative_to(root).parts
        lines = text.splitlines()

        for lineno, line in enumerate(lines, 1):
            if CONFLICT_MARKER.match(line):
                errors.append(f"{rel(path)}:{lineno}: unresolved merge conflict marker")

        if suffix in {".hlsl", ".hlsli"}:
            check_hlsl_components(rel(path), text, errors)

        if suffix == ".md":
            check_markdown_links(root, path, rel(path), lines, errors)
            if is_doc_api_checked_path(parts):
                check_doc_api_identifiers(rel(path), parts, lines, header_idents, errors)

        # Code and build files only: documents legitimately talk *about* the TODO rule.
        if suffix in CODE_SUFFIXES or suffix in {".py", ".cmake"} or name == "CMakeLists.txt":
            for lineno, line in enumerate(lines, 1):
                if not (parts[:2] == ("tools", "checks") and name.startswith(("check_repo", "test_check_repo"))):
                    matches = list(TODO.finditer(line))
                    if matches and not all(TODO_OK.match(line, m.start()) for m in matches):
                        errors.append(f"{rel(path)}:{lineno}: TODO/FIXME without task id, use TODO(T<phase>-<AREA>-<n>)")

        owner, subdir = owner_of(parts) if suffix not in {".hlsl", ".hlsli"} else (None, None)
        bridge_name = None
        if len(parts) == 3 and parts[0] == "include" and parts[1] == "lunivect":
            stem = parts[2][:-2] if parts[2].endswith(".h") else parts[2]
            if stem in BRIDGE_HEADERS:
                bridge_name = stem
                owner = None
        if modules is not None and owner is not None and owner not in modules:
            if parts[0] == "include":
                errors.append(f"{rel(path)}: public header of undeclared module {owner}")
            owner = None   # src/<dir> already reported above
        if modules is not None and bridge_name is not None:
            allowed = closure(modules, BRIDGE_HEADERS[bridge_name])
        else:
            allowed = allowed_for(modules, owner, subdir) if (modules is not None and owner) else None

        if name == "CMakeLists.txt" and allowed is not None:
            for lineno, line in enumerate(lines, 1):
                for m in CMAKE_TARGET.finditer(line):
                    target = "Lunivect::" + m.group(1)
                    dep = next((k for k, v in modules.items()
                                if v.get("target") == target or target in v.get("extra_targets", [])), None)
                    if dep is None:
                        errors.append(f"{rel(path)}:{lineno}: links unknown target {target}")
                    elif dep not in allowed:
                        errors.append(f"{rel(path)}:{lineno}: module {owner} must not link {target} "
                                      f"(not a declared dependency)")

        if suffix in CODE_SUFFIXES:
            if parts[0] in {"include", "src", "tests"} and "SPDX-License-Identifier" not in "\n".join(lines[:8]):
                errors.append(f"{rel(path)}: missing SPDX-License-Identifier in the first lines")
            if parts[0] in {"include", "src"}:
                stripped = strip_c_comments(text)
                for pat in (RFC0021_SIZE_CMP_LHS, RFC0021_SIZE_CMP_RHS):
                    for m in pat.finditer(stripped):
                        lineno = stripped.count("\n", 0, m.start()) + 1
                        tname = m.group(1)
                        errors.append(
                            f"{rel(path)}:{lineno}: compares .size/->size against sizeof({tname}); "
                            f"use the frozen LNV_*_SIZE_1_0 constant instead (RFC-0021 §3.3)"
                        )
            src_mod = parts[1] if len(parts) >= 2 and parts[0] == "src" else None
            for lineno, line in enumerate(lines, 1):
                m = INCLUDE_QUOTED.search(line)
                if m:
                    target = (path.parent / m.group(1)).resolve()
                    try:
                        target_rel = target.relative_to(root).parts
                    except ValueError:
                        target_rel = ()
                    if target_rel and target_rel[0] == "poc" and parts[0] != "poc":
                        errors.append(f"{rel(path)}:{lineno}: includes experimental code from poc/")
                    if src_mod and len(target_rel) >= 2 and target_rel[0] == "src" and target_rel[1] != src_mod:
                        if (src_mod, "/".join(target_rel)) not in ALLOWED_INTERNAL_INCLUDES:
                            errors.append(f"{rel(path)}:{lineno}: src/{src_mod} includes internal header of src/{target_rel[1]}")
                if parts[0] == "include" and OS_HEADERS.search(line):
                    errors.append(f"{rel(path)}:{lineno}: public header includes an OS header")
                if allowed is not None:
                    inc = INCLUDE_LUNIVECT.search(line)
                    if inc:
                        raw_inc = inc.group(1)
                        if raw_inc in BRIDGE_HEADERS:
                            missing = [m for m in BRIDGE_HEADERS[raw_inc] if m not in allowed]
                            if missing:
                                where = bridge_name or (f"{owner}/{subdir}" if subdir in modules[owner].get("subdirs", {}) else owner)
                                errors.append(f"{rel(path)}:{lineno}: module {where} must not use bridge {raw_inc} "
                                              f"(requires {', '.join(missing)})")
                            continue
                        dep = header_module(raw_inc)
                        if dep in SHARED_HEADERS:
                            continue
                        if dep not in modules:
                            errors.append(f"{rel(path)}:{lineno}: includes header of unknown module {dep}")
                        elif dep not in allowed:
                            where = bridge_name or (f"{owner}/{subdir}" if subdir in modules[owner].get("subdirs", {}) else owner)
                            errors.append(f"{rel(path)}:{lineno}: module {where} must not use {dep} "
                                          f"(not a declared dependency)")

    check_generated(root, errors, allow_missing=allow_missing_configs)
    check_fuzz_ci(root, errors, allow_missing=allow_missing_configs)
    check_fuzz_preset(root, errors, allow_missing=allow_missing_configs)
    check_parity_tables(root, header_idents, errors)


    check_stable_doc_tags(root, errors)
    check_desc_defaults(root, errors)
    check_decisions(root, errors)
    check_event_routes(root, errors)
    check_property_types(root, errors)
    check_sized_structs(root, errors)
    check_macro_names(root, errors)
    errors.extend(not_implemented.check(root))
    errors.extend(check_abi.check_repo_abi(root, allow_missing_baseline=allow_missing_configs))
    errors.extend(known_issues.check_repo_known_issues(root, allow_missing=allow_missing_configs))
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parents[2]))
    ap.add_argument("--allow-missing-configs", action="store_true",
                    help="Test-only flag: tolerate missing specs/abi-1.0.json, modules.json, generated.json, ci.yml")
    args = ap.parse_args(argv)
    errors = run_checks(args.root, allow_missing_configs=args.allow_missing_configs)
    if errors:
        print("Repository checks FAILED:")
        for e in errors:
            print("  " + e)
        return 1
    print("Repository checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
