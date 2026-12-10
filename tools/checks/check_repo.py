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
     <<<<<<<, ||||||| or >>>>>>>; a bare ======= line is a Markdown heading underline, so it is allowed).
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
import not_implemented  # noqa: E402  (check 9)

SKIP_DIRS = {".git", ".claude", "build", "out", "node_modules", "__pycache__"}
# Vendored upstream code lives in third_party/<dir>/ and is checked by tools/deps/deps.py instead;
# files directly in third_party/ (manifest, CMake, glue) are ours and are checked here.
VENDOR_ROOT = "third_party"
TEXT_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm", ".cmake", ".txt", ".md", ".json", ".yml", ".yaml",
                 ".py", ".svg", ".in", ".ebnf", ".lnvl", ".bat", ".cmd", ".sh", ".toml", ""}
CODE_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm"}
OS_HEADERS = re.compile(r'#\s*include\s*[<"](windows\.h|pthread\.h|unistd\.h|sys/[^>"]+|dlfcn\.h|X11/[^>"]+|'
                        r'wayland-[^>"]+|android/[^>"]+|Cocoa/[^>"]+|AppKit/[^>"]+)[>"]')
INCLUDE_QUOTED = re.compile(r'#\s*include\s*"([^"]+)"')
INCLUDE_LUNIVECT = re.compile(r'#\s*include\s*[<"]lunivect/([A-Za-z0-9_]+)(/|\.h)')
CMAKE_TARGET = re.compile(r"\bLunivect::([A-Za-z0-9_]+)")
TODO = re.compile(r"\b(TODO|FIXME)\b")
TODO_OK = re.compile(r"\b(TODO|FIXME)\(T\d+-[A-Z0-9]+(-[A-Z0-9]+)*\)")
CONFLICT_MARKER = re.compile(r"^(<{7}|\|{7}|>{7})(?: |$)")
# Headers under include/lunivect/ that belong to no module.
SHARED_HEADERS = {"config", "backend"}
# Header-only inline bridges (no library target, no modules.json edge): allowed to include only
# the listed modules (and their transitive deps), and any includer must already allow all of them.
BRIDGE_HEADERS = {"media_ui": ("media", "ui")}


def walk(root):
    for p in root.rglob("*"):
        if not p.is_file():
            continue
        parts = p.relative_to(root).parts
        if set(parts) & SKIP_DIRS:
            continue
        if VENDOR_ROOT in parts[:-2]:
            continue   # inside third_party/<dir>/
        yield p


# ---- module graph ------------------------------------------------------------------------

def load_modules(root, errors):
    path = root / "tools" / "checks" / "modules.json"
    if not path.exists():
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


def header_module(name):
    """lunivect/<name>/... or lunivect/<name>.h -> module ('gpu_d3d11.h' belongs to gpu)."""
    return name.split("_", 1)[0]


def owner_of(rel_parts):
    """(module, subdir) for files whose module is defined by location, else (None, None)."""
    if len(rel_parts) >= 3 and rel_parts[0] == "src":
        return rel_parts[1], (rel_parts[2] if len(rel_parts) >= 4 else None)
    if len(rel_parts) >= 3 and rel_parts[0] == "include" and rel_parts[1] == "lunivect":
        name = rel_parts[2]
        if len(rel_parts) == 3:
            name = name[:-2] if name.endswith(".h") else name
        mod = header_module(name)
        return (None, None) if mod in SHARED_HEADERS else (mod, None)
    return None, None


# ---- generated files -----------------------------------------------------------------------

def check_generated(root, errors):
    path = root / "tools" / "checks" / "generated.json"
    if not path.exists():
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


def check_fuzz_ci(root, errors):
    fuzz_dir = root / "tests" / "fuzz"
    ci_path = root / ".github" / "workflows" / "ci.yml"
    if not fuzz_dir.is_dir() or not ci_path.is_file():
        return
    disk_targets = sorted(
        p.stem[len("fuzz_"):]
        for p in fuzz_dir.glob("fuzz_*.c")
        if p.is_file()
    )
    if not disk_targets:
        return
    ci_text = ci_path.read_text(encoding="utf-8", errors="replace")
    m = FUZZ_CI_LOOP.search(ci_text)
    if not m:
        errors.append(".github/workflows/ci.yml: missing fuzz target loop (`for t in ...; do`)")
        return
    ci_targets = m.group(1).split()
    ci_set = set(ci_targets)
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


# ---- all checks ------------------------------------------------------------------------------

def run_checks(root):
    root = pathlib.Path(root).resolve()
    errors = []
    binary_dirs = [root / "tests" / "fuzz" / "corpus"]
    modules = load_modules(root, errors)

    def rel(p):
        return p.relative_to(root).as_posix()

    if modules is not None and (root / "src").is_dir():
        for d in sorted((root / "src").iterdir()):
            if d.is_dir() and d.name not in modules:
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

        # Code and build files only: documents legitimately talk *about* the TODO rule.
        if suffix in CODE_SUFFIXES or suffix in {".py", ".cmake"} or name == "CMakeLists.txt":
            for lineno, line in enumerate(lines, 1):
                if TODO.search(line) and not TODO_OK.search(line) and not (
                        parts[:2] == ("tools", "checks") and name.startswith(("check_repo", "test_check_repo"))):
                    errors.append(f"{rel(path)}:{lineno}: TODO/FIXME without task id, use TODO(T<phase>-<AREA>-<n>)")

        owner, subdir = owner_of(parts)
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

    check_generated(root, errors)
    check_fuzz_ci(root, errors)
    errors.extend(not_implemented.check(root))
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parents[2]))
    args = ap.parse_args(argv)
    errors = run_checks(args.root)
    if errors:
        print("Repository checks FAILED:")
        for e in errors:
            print("  " + e)
        return 1
    print("Repository checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
