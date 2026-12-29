#!/usr/bin/env python3
"""Ext::Svg reads files that nobody knows (RFC-0056, ADR-0023): it must not be able to open one, or a connection, or a program.

    check_svg_symbols.py --library LIB --nm TOOL      what the library needs from outside of itself is in ALLOWED and nothing else;
                                                      TOOL is nm, llvm-nm or dumpbin
    check_svg_symbols.py --map MAP [--expect-present] the link map of a shared Lunivect: without LNV_ENABLE_SVG nothing of it is there

SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import subprocess
import sys

# Of Lunivect: memory, arrays, numbers, UTF-8, paths, error messages and drawings.
ALLOWED = [
    r"lnv_(?:alloc|realloc|free|alloc_array|context_(?:allocator|fail)|vec_\w+|hashmap_\w+|path_\w+|parse_f64|parse_u64|utf8_\w+|hash_bytes|panic)",
    r"lnv_drawing_(?:create|part_shapes|part_masks|release)",
    # Of the C library: memory, text and numbers.
    r"mem(?:cpy|move|set|cmp|chr)", r"str(?:len|chr|cmp|ncmp|str)", r"v?sn?printf(?:_s)?",
    r"(?:sin|cos|tan|acos|asin|atan|atan2|sqrt|fabs|floor|ceil|fmod|hypot|pow|fmin|fmax)f?", r"_f?dclass|_f?dtest|_hypotf?",
    # Of compilers: checks of the stack, of numbers and of memory.
    r"__stdio_common_vsn?w?printf\w*", r"__local_stdio_printf_options", r"_fltused", r"__chkstk\w*|__report_rangecheckfailure|\?_OptionsStorage@\S*", r"__security_\w+", r"__GSHandler\w*", r"_RTC_\w+",
    r"__stack_chk_\w+", r"_?_?(?:asan|ubsan|sanitizer|sancov|gcov|llvm|start__|stop__)\w*", r"__\w+_chk", r"_GLOBAL_OFFSET_TABLE_", r"__xmm@\w+", r"__real@\w+",
    r"_tls_get_addr|__tls_get_addr", r"__sincosf?(?:_stret)?|sincosf?", r"bzero|__bzero", r"dyld_stub_binder", r"_{0,2}(?:vsnprintf|snprintf)\w*",
    r"__ImageBase|__CxxFrameHandler\d*|__C_specific_handler|_guard_\w+|__isa_available",
]
PARTS = [r"\b_?lnv_svg_(?:compile|load|detect)\b", r"\bsvg_(?:doc|xml|draw|write)\.c"]


def needed(tool, library):
    """The names that the objects of `library` need, and those that they have."""
    dumpbin = pathlib.Path(tool).stem.lower() == "dumpbin"
    cmd = [tool, "/nologo", "/symbols", library] if dumpbin else [tool, library]
    out = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", check=True).stdout
    need, have = set(), set()
    for line in out.splitlines():
        if dumpbin:
            m = re.match(r"\s*[0-9A-F]+ [0-9A-F]+ (\S+)\s+\S+(?:\s+\(\))?\s+(External|WeakExternal|Static)\s*\|\s*(\S+)", line)
            if m and m.group(2) != "Static":
                (need if m.group(1) == "UNDEF" else have).add(m.group(3))
        else:
            m = re.match(r"\s*(?:[0-9a-fA-F]+)?\s+([A-Za-z])\s+(\S+)$", line)
            if m:
                name = m.group(2).split("@")[0]
                (need if m.group(1) in "Uwv" else have).add(name[1:] if sys.platform == "darwin" and name.startswith("_") else name)
    return {name.removeprefix("__imp_") for name in need}, have


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--library")
    parser.add_argument("--nm")
    parser.add_argument("--map")
    parser.add_argument("--expect-present", action="store_true")
    args = parser.parse_args()
    errors = []
    if args.map:
        text = pathlib.Path(args.map).read_text(encoding="utf-8", errors="replace")
        for pattern in PARTS:
            if (re.search(pattern, text) is not None) != args.expect_present:
                errors.append(f"{args.map}: {pattern} is {'not ' if args.expect_present else ''}there")
    if args.library:
        need, have = needed(args.nm, args.library)
        if "lnv_svg_compile" not in have or "memcpy" not in need | have:
            errors.append(f"{args.library}: {args.nm} does not say what is in it")
        errors += [f"{args.library} has {name}: a function that other files can see begins with lnv_svg_" for name in sorted(have) if re.match(r"_?(?:svg|s[a-z])_", name)]
        allowed = re.compile("|".join(f"(?:{p})" for p in ALLOWED))
        errors += [f"{args.library} needs {name}, which is not in ALLOWED of {pathlib.Path(__file__).name}" for name in sorted(need - have) if not allowed.fullmatch(name)]
    for error in errors:
        print("FAIL:", error)
    if not errors:
        print("Ext::Svg: OK")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
