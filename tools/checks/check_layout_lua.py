#!/usr/bin/env python3
"""
Verify that every valid .lnvl v1 positive corpus document is a strict subset of a
Lua 5.4/5.5 table constructor expression (T3-LAY-01, RFC-0015 §9, ADR-0006).

Runs only in CI/developer verification; Lunivect has ZERO Lua runtime dependency.
Per RFC-0015 §9, strips an optional 3-byte UTF-8 BOM before checking/prepending
`return `, because Lua's load() does not skip BOM on in-memory strings.
SPDX-License-Identifier: MIT
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile


LUA_CHECKER = r"""
local dir = arg[1]
local count = 0
local failed = 0
for line in io.lines(arg[2]) do
    local f, err = io.open(line, "rb")
    if not f then
        io.stderr:write("open failed: " .. line .. ": " .. tostring(err) .. "\n")
        failed = failed + 1
    else
        local src = f:read("*a")
        f:close()
        -- Strip optional UTF-8 BOM (0xEF 0xBB 0xBF) per RFC-0015 §9.
        if src:sub(1, 3) == "\239\187\191" then
            src = src:sub(4)
        end
        -- Try loading as-is (if document already uses optional `return`), else prepend `return `.
        local chunk, lerr = load(src, "@" .. line, "t")
        if not chunk then
            -- Skip optional leading line-1 version pragma comment before inserting `return `
            -- so `--! lnvl 1\nreturn { ... }` stays a valid Lua chunk.
            local wrapped
            local pragma_end = src:match("^%-%-![^\r\n]*\r?\n()")
            if pragma_end then
                wrapped = src:sub(1, pragma_end - 1) .. "return " .. src:sub(pragma_end)
            else
                wrapped = "return " .. src
            end
            chunk, lerr = load(wrapped, "@" .. line, "t")
        end
        if not chunk then
            io.stderr:write("Lua load() FAILED for " .. line .. ": " .. tostring(lerr) .. "\n")
            failed = failed + 1
        else
            count = count + 1
        end
    end
end
print(string.format("check_layout_lua: %d valid .lnvl documents accepted by %s (failed=%d)", count, _VERSION, failed))
if failed > 0 or count < 300 then
    os.exit(1)
end
"""


def find_lua(explicit: str | None) -> str | None:
    if explicit:
        return explicit if os.path.exists(explicit) or shutil.which(explicit) else None
    for cand in ("lua5.4", "lua5.5", "lua"):
        found = shutil.which(cand)
        if found:
            return found
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate .lnvl positive corpus with Lua 5.4/5.5 load()")
    ap.add_argument("--test-bin", required=True, help="Path to lnv_layout_syntax_tests binary")
    ap.add_argument("--lua", default=None, help="Path to lua5.4 / lua5.5 executable")
    args = ap.parse_args()

    lua_exe = find_lua(args.lua)
    if not lua_exe:
        print("check_layout_lua: lua5.4/lua5.5 not found", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="lnvl_lua_") as tmpdir:
        corpus_dir = os.path.join(tmpdir, "corpus")
        os.makedirs(corpus_dir, exist_ok=True)
        rc = subprocess.run([args.test_bin, "--dump-positive", corpus_dir], check=False).returncode
        if rc != 0:
            print(f"check_layout_lua: --dump-positive exited with {rc}", file=sys.stderr)
            return 1

        files = sorted(glob.glob(os.path.join(corpus_dir, "*.lnvl")))
        if len(files) < 300:
            print(f"check_layout_lua: expected >= 300 positive docs, got {len(files)}", file=sys.stderr)
            return 1

        list_file = os.path.join(tmpdir, "files.txt")
        with open(list_file, "w", encoding="utf-8", newline="\n") as lf:
            for p in files:
                lf.write(p + "\n")

        lua_script = os.path.join(tmpdir, "check.lua")
        with open(lua_script, "w", encoding="utf-8", newline="\n") as sf:
            sf.write(LUA_CHECKER)

        res = subprocess.run([lua_exe, lua_script, corpus_dir, list_file], check=False)
        return res.returncode


if __name__ == "__main__":
    sys.exit(main())
