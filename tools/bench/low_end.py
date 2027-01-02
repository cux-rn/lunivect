#!/usr/bin/env python3
"""A weak computer, made from another one: the software renderer, few processors, little memory (T7-COMPAT-01).

    python tools/bench/low_end.py --build <a Release build> [--cores 4,2,1] [--memory 0,512,256] [--starts 9] [--json-out <file>]

For each number of processors, and then on one processor for each limit of memory (MB, 0: none):
  start   hello-ui from the start of the process to its end after one frame, the median of the warm ones, and how much memory it has used
  frames  bench-frame-parts, a page of the gallery and a table, 1280 x 720 into a texture, asked for 60 times a second. "GPU" is here the software
          renderer: it works on the processors too, while the program makes the next frame. A frame is as long as the longer of the two.

Windows: a job object holds the process to its processors and to so many bytes of memory of its own. Linux: the affinity, and a cgroup of systemd
(`sudo -n systemd-run`) with no swap. It opens windows: not for a desktop that somebody is using.

SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import pathlib
import platform
import re
import statistics
import subprocess
import sys
import time

WINDOWS = os.name == "nt"
LINE = re.compile(r"^\s+(?P<part>all of the CPU|GPU)\s+P50\s+(?P<p50>[\d.]+)\s+P95\s+(?P<p95>[\d.]+)")


def hold_this_process(cores, memory_mb):
    """What this process starts from now on has no more than that. Windows."""
    import ctypes
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [("process_time", ctypes.c_int64), ("job_time", ctypes.c_int64), ("flags", wintypes.DWORD), ("min_set", ctypes.c_size_t),
                    ("max_set", ctypes.c_size_t), ("processes", wintypes.DWORD), ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD),
                    ("scheduling", wintypes.DWORD)]

    class Extended(ctypes.Structure):
        _fields_ = [("basic", Basic), ("io", ctypes.c_uint64 * 6), ("process_memory", ctypes.c_size_t), ("job_memory", ctypes.c_size_t),
                    ("peak_process", ctypes.c_size_t), ("peak_job", ctypes.c_size_t)]

    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateJobObjectW.restype = wintypes.HANDLE
    k.GetCurrentProcess.restype = wintypes.HANDLE
    k.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    k.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    job = k.CreateJobObjectW(None, None)
    info = Extended()
    info.basic.flags = 0x10                                     # JOB_OBJECT_LIMIT_AFFINITY
    info.basic.affinity = (1 << cores) - 1
    if memory_mb:
        info.basic.flags |= 0x100                               # JOB_OBJECT_LIMIT_PROCESS_MEMORY
        info.process_memory = memory_mb << 20
    if not job or not k.SetInformationJobObject(job, 9, ctypes.byref(info), ctypes.sizeof(info)) or \
            not k.AssignProcessToJobObject(job, k.GetCurrentProcess()):
        raise ctypes.WinError(ctypes.get_last_error())


def peak_memory(process):
    """The most that a process which has ended had of its own, in MB. Windows; elsewhere None."""
    if not WINDOWS:
        return None
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [(n, ctypes.c_size_t) for n in (
            "peak_set", "set", "peak_paged", "paged", "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile")]

    counters = Counters(cb=ctypes.sizeof(Counters))
    call = ctypes.WinDLL("psapi").GetProcessMemoryInfo
    call.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]
    return counters.peak_pagefile / 1048576.0 if call(int(process._handle), ctypes.byref(counters), counters.cb) else None


def measure(hello, frames, starts, seconds):
    """Runs in a process that is held to its limits already."""
    out = {"start_ms": None, "memory_mb": None, "frames": {}, "failed": []}
    times, memory = [], []
    for i in range(starts + 1):
        begin = time.perf_counter()
        p = subprocess.Popen([hello, "--software", "--frames", "1"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text, _ = p.communicate(timeout=120)
        if p.returncode != 0:
            last = (text.decode("utf-8", "replace").strip() or "nothing said").splitlines()[-1]
            out["failed"].append(f"hello-ui: {p.returncode & 0xffffffff:#x}: {last[:160]}")
            break
        if i:                                                   # the first one fills the cache of the disk
            times.append((time.perf_counter() - begin) * 1000.0)
            memory.append(peak_memory(p))
    if times:
        out["start_ms"] = {"median": statistics.median(times), "min": min(times), "max": max(times)}
        if None not in memory:
            out["memory_mb"] = max(memory)
    for scene in ("home", "table"):
        p = subprocess.run([frames, "--software", "--scene", scene, "--width", "1280", "--height", "720", "--seconds", str(seconds), "--hz", "60"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
        got = read_frames(p.stdout)
        if p.returncode != 0 or len(got) != 2:
            last = ((p.stderr + p.stdout).strip() or "nothing said").splitlines()[-1]
            out["failed"].append(f"{scene}: {p.returncode & 0xffffffff:#x}: {last[:160]}")
        else:
            out["frames"][scene] = got
    return out


def read_frames(text):
    """{"all of the CPU": (P50, P95), "GPU": (P50, P95)} in ms, from what bench-frame-parts prints."""
    found = (LINE.match(line) for line in text.splitlines())
    return {m["part"]: (float(m["p50"]), float(m["p95"])) for m in found if m}


def table(rows):
    out = ["| Processors | Memory | Start, ms (least to most) | Memory used, MB | Gallery page: CPU P50 / P95, renderer P50 / P95, ms | Table: the same |",
           "|---:|---:|---:|---:|---:|---:|"]
    for r in rows:
        s, cells = r["start_ms"], []
        for scene in ("home", "table"):
            f = r["frames"].get(scene)
            cells.append("{:.1f} / {:.1f}, {:.1f} / {:.1f}".format(*f["all of the CPU"], *f["GPU"]) if f else "-")
        out.append("| {} | {} | {} | {} | {} | {} |".format(
            r["cores"], "all" if not r["memory"] else f"{r['memory']} MB", f"{s['median']:.0f} ({s['min']:.0f} to {s['max']:.0f})" if s else "-",
            f"{r['memory_mb']:.0f}" if r["memory_mb"] else "-", *cells))
        out += [f"<!-- {r['cores']} processors, {r['memory'] or 'all'} MB: {f} -->" for f in r["failed"]]
    return "\n".join(out)


def program(build, name):
    found = [p for p in pathlib.Path(build).rglob(name + (".exe" if WINDOWS else "")) if p.is_file()]
    if not found:
        raise SystemExit(f"{name} is not in {build}")
    return str(found[0].resolve())


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--build", required=True)
    ap.add_argument("--cores", default="4,2,1")
    ap.add_argument("--memory", default="0,512,256")
    ap.add_argument("--starts", type=int, default=9)
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--json-out", type=pathlib.Path)
    ap.add_argument("--held", help=argparse.SUPPRESS)           # "<cores>,<MB>": this is the process inside
    a = ap.parse_args(argv)
    hello, frames = program(a.build, "hello-ui"), program(a.build, "bench-frame-parts")
    if a.held:
        cores, memory = (int(v) for v in a.held.split(","))
        if WINDOWS:
            hold_this_process(cores, memory)
        else:
            os.sched_setaffinity(0, range(cores))
        print(json.dumps(measure(hello, frames, a.starts, a.seconds)))
        return 0
    most = os.cpu_count() or 1
    cores = [c for c in (int(v) for v in a.cores.split(",")) if c <= most]
    cases = [(c, 0) for c in cores] + [(cores[-1], int(m)) for m in a.memory.split(",") if int(m)]
    rows = []
    for c, m in cases:
        command = [sys.executable, os.path.abspath(__file__), "--build", a.build, "--starts", str(a.starts), "--seconds", str(a.seconds),
                   "--held", f"{c},{m}"]
        if m and not WINDOWS:
            command = ["sudo", "-n", "-E", "systemd-run", "--quiet", "--scope", "-p", f"MemoryMax={m}M", "-p", "MemorySwapMax=0",
                       f"--uid={os.getuid()}"] + command
        p = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if p.returncode != 0:
            raise SystemExit(f"{c} processors, {m} MB: {p.stderr.strip()[-600:]}")
        rows.append(dict(json.loads(p.stdout.splitlines()[-1]), cores=c, memory=m))
    print(f"{platform.system()} {platform.release()}, {platform.machine()}, {most} processors\n")
    print(table(rows))
    if a.json_out:
        a.json_out.write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
