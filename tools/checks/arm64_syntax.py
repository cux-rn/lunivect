#!/usr/bin/env python3
"""Read the sources as a compiler for Windows on ARM64 does, on a computer that cannot build for it (T7-WIN-01).

    python tools/checks/arm64_syntax.py --build <a build folder for x64, with Ninja> [part of a path ...] [--changed [<commit>]]

It takes the commands of that build, and has clang-cl only look at each file: with the headers of MSVC and the Windows SDK, for
arm64-pc-windows-msvc. So it knows what does not compile (an intrinsic of x64, a name that is only defined there) and what Clang warns of,
in a few seconds for what has changed and in about four minutes for everything. It does not know what does not link, nor what MSVC itself says:
.github/workflows/windows-arm.yml does.

--changed: only what is different from <commit> (origin/main) in the files themselves. With a changed header, look at everything.

SPDX-License-Identifier: MIT
"""
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
TARGET = "arm64-pc-windows-msvc"
KEPT = re.compile(r"^(?:[-/](?:I|D|U|external:I)|[-/]std:|/utf-8$|/permissive-$|/EH|/GR|/Zc:|/FI|/TP$|/TC$|-imsvc)")
OURS = ("src", "include", "tests", "examples", "apps", "tools", "benchmarks")
# As cmake/LunivectCompilerOptions.cmake has them for Clang.
STRICT = ["/W4", "-Werror", "-Wpedantic", "-Wnull-dereference", "-Wshadow", "-Wconversion", "-Wno-sign-conversion", "-Wcast-qual", "-Wformat=2", "-Wundef"]


def words_of(command):
    """A command of Windows as a list. Only what compilers are given: quotes, and a backslash before one."""
    out, word, quoted, seen = [], "", False, False
    i = 0
    while i < len(command):
        c = command[i]
        if c == "\\" and command[i + 1:i + 2] == '"':
            word += '"'
            i += 1
        elif c == '"':
            quoted = not quoted
            seen = True
        elif c in " \t" and not quoted:
            if word or seen:
                out.append(word)
            word, seen = "", False
        else:
            word += c
        i += 1
    if word or seen:
        out.append(word)
    return out


def arguments_for(words, file, ours):
    """What of a command for cl.exe says what the file means, and is the same for another processor."""
    out = []
    i = 1
    while i < len(words):
        word = words[i]
        if word in ("-imsvc", "/I", "-I", "/D", "-D", "/external:I", "-external:I"):
            out += [word, words[i + 1]]
            i += 1
        elif KEPT.match(word) and word != "/Zc:preprocessor":
            out.append(word)
        i += 1
    return (["--target=" + TARGET, "/nologo", "-fsyntax-only"] + out + (STRICT if ours else ["/w"]) + ["/clang:-fno-color-diagnostics", file])


def relative(path):
    full = os.path.normpath(path)
    try:
        inside = os.path.relpath(full, ROOT)
    except ValueError:                       # on another drive
        return full.replace("\\", "/")
    return full.replace("\\", "/") if inside.startswith("..") else inside.replace("\\", "/")


def changed_since(commit):
    out = subprocess.run(["git", "diff", "--name-only", commit, "--"], cwd=ROOT, check=True, capture_output=True, text=True, encoding="utf-8").stdout
    new = subprocess.run(["git", "ls-files", "-o", "--exclude-standard"], cwd=ROOT, check=True, capture_output=True, text=True, encoding="utf-8").stdout
    return set(out.split("\n") + new.split("\n")) - {""}


def jobs_of(commands):
    """file -> (arguments, folder); each file once."""
    out = {}
    for c in commands:
        name = relative(os.path.join(c["directory"], c["file"]))
        if not re.search(r"\.(c|cc|cpp)$", name) or name in out:
            continue
        words = words_of(c["command"])
        if not words or not re.search(r"cl(\.exe)?$", words[0], re.I):
            continue
        out[name] = (arguments_for(words, os.path.join(c["directory"], c["file"]), name.split("/")[0] in OURS), c["directory"])
    return out


def look_at(compiler, job):
    name, (arguments, folder) = job
    done = subprocess.run([compiler] + arguments, cwd=folder, capture_output=True, text=True, encoding="utf-8", errors="replace")
    lines = [line for line in (done.stdout + done.stderr).split("\n") if re.search(r"(error|warning)\b.*:|: (fatal )?error", line)]
    return name, done.returncode, lines


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", required=True)
    parser.add_argument("--compiler", default="clang-cl")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--changed", nargs="?", const="origin/main")
    parser.add_argument("parts", nargs="*")
    args = parser.parse_args(argv)
    text = subprocess.run(["ninja", "-C", args.build, "-t", "compdb"], check=True, capture_output=True, text=True, encoding="utf-8",
                          errors="replace").stdout
    commands = json.loads(text[text.index("["):])          # before it ninja says where it is
    jobs = jobs_of(commands)
    if args.parts:
        jobs = {name: job for name, job in jobs.items() if any(part in name for part in args.parts)}
    if args.changed:
        some = changed_since(args.changed)
        jobs = {name: job for name, job in jobs.items() if name in some}
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for name, code, lines in pool.map(lambda job: look_at(args.compiler, job), sorted(jobs.items())):
            if code == 0 and not lines:
                continue
            bad += 1
            print(f"== {name}: {code}")
            for line in lines[:6]:
                print("   " + line[:300])
    print(f"{len(jobs)} files, {bad} with something wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
