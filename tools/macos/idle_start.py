#!/usr/bin/env python3
"""How long a program takes until its first frame on a Mac, and what it does when nothing happens (T5-PERF-05).

    python3 tools/macos/idle_start.py --hello-quad <program> --hello-ui <program> [--starts 15] [--idle 60] [--json-out <file>]

Cold: the cache of the disk is emptied (`sudo purge`) and the program is a new copy, which macOS has to check again. That is not the same as
after a restart: what other programs have in memory, such as AppKit, stays there. Warm: the same copy again.
Idle: the time that the process has used on all processors and how often it has woken one, from proc_pid_rusage, and the frames that it has drawn.

SPDX-License-Identifier: MIT
"""
import argparse
import ctypes
import json
import pathlib
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


class Usage(ctypes.Structure):
    """The first fields of rusage_info_v4 (sys/resource.h)."""

    _fields_ = [("uuid", ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in (
        "user", "system", "idle_wakeups", "interrupt_wakeups", "pageins", "wired", "resident", "footprint")] + [("rest", ctypes.c_uint64 * 40)]


class Timebase(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


def usage(pid):
    """(seconds on processors, wake-ups, bytes of memory)"""
    lib = ctypes.CDLL("/usr/lib/libSystem.dylib")
    base, got = Timebase(), Usage()
    lib.mach_timebase_info(ctypes.byref(base))
    if lib.proc_pid_rusage(pid, 4, ctypes.byref(got)) != 0:
        raise RuntimeError("proc_pid_rusage failed")
    # The times are in ticks of mach_absolute_time, which are nanoseconds only on Intel.
    seconds = (got.user + got.system) * base.numer / base.denom / 1e9
    return seconds, got.idle_wakeups + got.interrupt_wakeups, got.footprint


def spread(values):
    """The median, and how far the middle half of the values lies apart, in percent of it."""
    v = sorted(values)
    middle = statistics.median(v)
    if len(v) < 4 or middle <= 0:
        return {"median": middle, "min": v[0], "max": v[-1], "middle_half_percent": None}
    low, _, high = statistics.quantiles(v, n=4)
    return {"median": middle, "min": v[0], "max": v[-1], "middle_half_percent": 100.0 * (high - low) / middle}


def frames_and_wakeups(text):
    """From the last lines of hello-quad: "... 12 frames ... 34 loop wake-ups"."""
    frames, loops = re.search(r"(\d+) frames", text), re.search(r"(\d+) loop wake-ups", text)
    return int(frames.group(1)) if frames else None, int(loops.group(1)) if loops else None


def one_start(program):
    begin = time.perf_counter()
    subprocess.run([str(program), "--frames", "1"], check=True, capture_output=True, timeout=120)
    return (time.perf_counter() - begin) * 1000.0


def starts(program, count):
    """(cold, warm) in milliseconds, from the start of the process to its end after one frame."""
    cold, warm = [], []
    with tempfile.TemporaryDirectory() as folder:
        for i in range(count):
            copy = pathlib.Path(folder) / ("copy%d" % i)
            shutil.copy2(program, copy)
            subprocess.run(["sync"], check=True)
            subprocess.run(["sudo", "-n", "purge"], check=True)
            time.sleep(1.0)
            cold.append(one_start(copy))
            warm.append(one_start(copy))
            copy.unlink()
    return cold, warm


def idle(args, seconds, settle=10.0):
    """What `args` does in `seconds`, once it has settled."""
    process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        time.sleep(settle)
        before = usage(process.pid)
        time.sleep(seconds)
        after = usage(process.pid)
        try:
            out, _ = process.communicate(timeout=8.0)        # hello-quad ends by itself and says how many frames it has drawn
        except subprocess.TimeoutExpired:
            process.terminate()
            out, _ = process.communicate(timeout=20.0)
    finally:
        if process.poll() is None:
            process.kill()
    frames, loops = frames_and_wakeups(out or "")
    return {"cpu_percent_of_one": 100.0 * (after[0] - before[0]) / seconds, "wakeups_per_second": (after[1] - before[1]) / seconds,
            "memory_mb": after[2] / 1048576.0, "frames_in_the_whole_run": frames, "loop_wakeups_in_the_whole_run": loops}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--hello-quad", required=True, type=pathlib.Path)
    ap.add_argument("--hello-ui", required=True, type=pathlib.Path)
    ap.add_argument("--starts", type=int, default=15)
    ap.add_argument("--idle", type=float, default=60.0)
    ap.add_argument("--json-out", type=pathlib.Path)
    a = ap.parse_args(argv)
    report = {}
    for name, program in (("hello-quad", a.hello_quad), ("hello-ui", a.hello_ui)):
        cold, warm = starts(program, a.starts)
        report[name] = {"cold_ms": spread(cold), "warm_ms": spread(warm), "cold_runs": cold, "warm_runs": warm}
        args = [str(program)] + (["--on-demand", "--seconds", "%g" % (a.idle + 14.0)] if name == "hello-quad" else [])
        report[name]["idle"] = idle(args, a.idle)
        for kind in ("cold", "warm"):
            s = report[name][kind + "_ms"]
            print("%-10s %s start to the end of one frame: median %7.1f ms, %.1f to %.1f, the middle half within %s %%" % (
                name, kind, s["median"], s["min"], s["max"], "?" if s["middle_half_percent"] is None else "%.0f" % s["middle_half_percent"]))
        i = report[name]["idle"]
        print("%-10s idle for %g s: %.3f %% of one processor, %.2f wake-ups a second, %.1f MB, frames in the whole run: %s" % (
            name, a.idle, i["cpu_percent_of_one"], i["wakeups_per_second"], i["memory_mb"], i["frames_in_the_whole_run"]))
    if a.json_out:
        a.json_out.parent.mkdir(parents=True, exist_ok=True)
        a.json_out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
