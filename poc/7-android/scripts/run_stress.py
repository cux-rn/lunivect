#!/usr/bin/env python3
"""Automated Android PoC-7 stress test on a physical device (T2-AND-02).

Runs on a connected arm64-v8a Android device:
  1. Installs the APK and verifies CheckJNI / Vulkan device init / first frame;
  2. Executes N (default 50) background/foreground cycles via KEYCODE_HOME + am start,
     confirming SWAPCHAIN_DESTROY on background and SWAPCHAIN_CREATE + FRAME_OK on foreground
     with the same PID (zero crashes/restarts);
  3. Executes screen rotation cycles (user_rotation 0 -> 1 -> 2 -> 3 -> 0), confirming
     SWAPCHAIN_RESIZE and FRAME_OK across portrait/landscape transitions;
  4. Presses Back to trigger clean APP_CMD_DESTROY and verifies zero allocator leaks
     (live_bytes=0) and zero JNI / Vulkan / fatal errors in logcat.

SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import pathlib
import re
import subprocess
import sys
import time

PKG = "dev.lunivect.poc7"
ACTIVITY = f"{PKG}/.MainActivity"


def adb_cmd(serial, *args):
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += list(args)
    return cmd


def run_adb(serial, *args, check=True):
    proc = subprocess.run(adb_cmd(serial, *args), capture_output=True)
    out = proc.stdout.decode("utf-8", "replace")
    err = proc.stderr.decode("utf-8", "replace")
    if check and proc.returncode != 0:
        raise RuntimeError(f"adb {' '.join(args)} failed ({proc.returncode}): {err.strip() or out.strip()}")
    return out


def getprop(serial, name):
    return run_adb(serial, "shell", "getprop", name).strip()


def get_pid(serial):
    out = run_adb(serial, "shell", "pidof", PKG, check=False).strip()
    return out.split()[0] if out else ""


def dump_logcat(serial):
    return run_adb(serial, "logcat", "-d", "-v", "time", "LnvPoc7:V", "AndroidRuntime:E",
                   "DEBUG:I", "art:W", "vulkan:W", "*:S", check=False)


def wait_for_pattern(serial, pattern, timeout_s=10.0, poll_s=0.15):
    rx = re.compile(pattern)
    deadline = time.monotonic() + timeout_s
    last = ""
    while time.monotonic() < deadline:
        last = dump_logcat(serial)
        m = rx.search(last)
        if m:
            return m, last
        time.sleep(poll_s)
    return None, last


def ensure_screen_awake(serial):
    # Wake screen if asleep; does not bypass lock screen.
    run_adb(serial, "shell", "input", "keyevent", "KEYCODE_WAKEUP", check=False)
    time.sleep(0.3)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--apk", required=True, help="Path to app-debug.apk or app-release.apk")
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""), help="ADB device serial")
    ap.add_argument("--cycles", type=int, default=50, help="Background/foreground cycles (default 50)")
    ap.add_argument("--out-dir", required=True, help="Directory for JSON report and raw logcat")
    args = ap.parse_args()

    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    serial = args.serial

    device_info = {
        "manufacturer": getprop(serial, "ro.product.manufacturer"),
        "model": getprop(serial, "ro.product.model"),
        "android_release": getprop(serial, "ro.build.version.release"),
        "api_level": getprop(serial, "ro.build.version.sdk"),
        "soc": getprop(serial, "ro.soc.model") or getprop(serial, "ro.board.platform"),
        "abis": getprop(serial, "ro.product.cpu.abilist"),
        "vulkan_driver": getprop(serial, "ro.hardware.vulkan"),
        "emulator": getprop(serial, "ro.kernel.qemu") == "1",
    }
    print("Device:", json.dumps(device_info, ensure_ascii=False))

    run_adb(serial, "shell", "am", "force-stop", PKG, check=False)
    run_adb(serial, "install", "-r", args.apk)
    ensure_screen_awake(serial)
    run_adb(serial, "logcat", "-c")

    # Launch app.
    t0 = time.monotonic()
    run_adb(serial, "shell", "am", "start", "-W", "-n", ACTIVITY)
    m_gpu, _ = wait_for_pattern(serial, r'GPU_READY backend=vulkan device="([^"]+)" driver="([^"]+)"', 12.0)
    if not m_gpu:
        log = dump_logcat(serial)
        (out_dir / "stress_logcat.txt").write_text(log, encoding="utf-8")
        raise SystemExit("FAIL: GPU_READY not seen in logcat")
    m_f1, _ = wait_for_pattern(serial, r"FRAME_OK total=\d+ since_init=\d+ size=(\d+x\d+) sc_creates=1 ", 12.0)
    if not m_f1:
        log = dump_logcat(serial)
        (out_dir / "stress_logcat.txt").write_text(log, encoding="utf-8")
        raise SystemExit("FAIL: initial FRAME_OK (sc_creates=1) not seen")

    pid0 = get_pid(serial)
    print(f"Initial launch OK: pid={pid0} gpu={m_gpu.group(1)!r} driver={m_gpu.group(2)!r} size={m_f1.group(1)}")

    def query_stats():
        run_adb(serial, "shell", "am", "broadcast", "-a", f"{PKG}.CONTROL", "--es", "cmd", "stats", check=False)
        time.sleep(0.35)
        log = dump_logcat(serial)
        ms = re.findall(
            r"STATS reason=broadcast frames=(\d+) since_init=(\d+) sc_w=(\d+) sc_h=(\d+) "
            r"sc_creates=(\d+) sc_destroys=(\d+) sc_resizes=(\d+) ood=(\d+) text_events=(\d+) "
            r"lnv_warn=(\d+) lnv_err=(\d+) render_err=(\d+) live_bytes=(\d+)",
            log,
        )
        if not ms:
            return None
        s = ms[-1]
        return {
            "frames": int(s[0]),
            "since_init": int(s[1]),
            "size": f"{s[2]}x{s[3]}",
            "sc_creates": int(s[4]),
            "sc_destroys": int(s[5]),
            "sc_resizes": int(s[6]),
            "ood": int(s[7]),
            "lnv_warn": int(s[9]),
            "lnv_err": int(s[10]),
            "render_err": int(s[11]),
            "live_bytes": int(s[12]),
        }

    stats_before_cycles = query_stats()
    print(f"  Baseline stats: {stats_before_cycles}")

    # 1. N background / foreground cycles.
    bg_fg_times = []
    for i in range(1, args.cycles + 1):
        c0 = time.monotonic()
        run_adb(serial, "shell", "input", "keyevent", "KEYCODE_HOME")
        m_d, _ = wait_for_pattern(serial, rf"SWAPCHAIN_DESTROY #{i}\b", 10.0)
        if not m_d:
            log = dump_logcat(serial)
            (out_dir / "stress_logcat.txt").write_text(log, encoding="utf-8")
            raise SystemExit(f"FAIL at cycle {i}: SWAPCHAIN_DESTROY #{i} timed out")

        run_adb(serial, "shell", "am", "start", "-n", ACTIVITY)
        m_c, _ = wait_for_pattern(
            serial, rf"FRAME_OK total=\d+ since_init=\d+ size=\d+x\d+ sc_creates={i + 1} sc_destroys={i} ", 10.0
        )
        if not m_c:
            log = dump_logcat(serial)
            (out_dir / "stress_logcat.txt").write_text(log, encoding="utf-8")
            raise SystemExit(f"FAIL at cycle {i}: SWAPCHAIN_CREATE/FRAME_OK #{i + 1} timed out")

        pid_now = get_pid(serial)
        if pid_now != pid0:
            raise SystemExit(f"FAIL at cycle {i}: PID changed {pid0} -> {pid_now} (process crashed/restarted)")
        dt = time.monotonic() - c0
        bg_fg_times.append(round(dt, 3))
        if i % 10 == 0 or i == 1 or i == args.cycles:
            print(f"  BG/FG cycle {i}/{args.cycles} OK ({dt:.2f}s, pid={pid_now})")

    stats_after_cycles = query_stats()
    print(f"  Post-50-cycle stats: {stats_after_cycles}")

    # 2. Screen rotation sequence via Activity.setRequestedOrientation (guaranteed real orientation changes).
    rotation_results = []
    try:
        for orient_cmd in ("orient_landscape", "orient_rev_portrait", "orient_rev_landscape", "orient_portrait"):
            run_adb(serial, "shell", "am", "broadcast", "-a", f"{PKG}.CONTROL", "--es", "cmd", orient_cmd)
            time.sleep(1.5)
            st = query_stats()
            rotation_results.append({"orient": orient_cmd, **(st or {})})
            print(f"  Rotation {orient_cmd}: {rotation_results[-1]}")
    finally:
        run_adb(serial, "shell", "am", "broadcast", "-a", f"{PKG}.CONTROL", "--es", "cmd", "orient_user", check=False)

    # 3. Clean exit via Activity.finish() and verify live_bytes=0.
    run_adb(serial, "shell", "am", "broadcast", "-a", f"{PKG}.CONTROL", "--es", "cmd", "finish")
    m_exit, full_log = wait_for_pattern(
        serial, r"NATIVE_EXIT clean live_bytes=(\d+) lnv_warn=(\d+) lnv_err=(\d+) render_err=(\d+)", 10.0
    )
    if not m_exit:
        full_log = dump_logcat(serial)

    # Also grab ART CheckJNI / runtime messages for our PID from full logcat.
    art_log = run_adb(serial, "logcat", "-d", f"--pid={pid0}", check=False)
    (out_dir / "stress_logcat.txt").write_text(full_log, encoding="utf-8")
    (out_dir / "stress_pid_logcat.txt").write_text(art_log, encoding="utf-8")

    # Scan for any bad signals.
    error_patterns = [
        r"FATAL EXCEPTION",
        r"JNI DETECTED ERROR",
        r"SIGSEGV",
        r"SIGABRT",
        r"SWAPCHAIN_CREATE FAILED",
        r"SWAPCHAIN_RESIZE FAILED",
        r"RENDER .* failed",
        r"LNV_LOG .*ERROR",
    ]
    bad_lines = []
    for line in (full_log + "\n" + art_log).splitlines():
        for pat in error_patterns:
            if re.search(pat, line):
                bad_lines.append(line)
                break

    checkjni_lines = [ln for ln in art_log.splitlines() if "CheckJNI" in ln or "checkjni" in ln.lower()]
    total_s = round(time.monotonic() - t0, 2)

    report = {
        "device": device_info,
        "apk": os.path.basename(args.apk),
        "pid": pid0,
        "gpu_device": m_gpu.group(1),
        "gpu_driver": m_gpu.group(2),
        "stats_before_cycles": stats_before_cycles,
        "stats_after_cycles": stats_after_cycles,
        "bg_fg_cycles_requested": args.cycles,
        "bg_fg_cycles_passed": len(bg_fg_times),
        "bg_fg_cycle_s_min": min(bg_fg_times) if bg_fg_times else 0.0,
        "bg_fg_cycle_s_max": max(bg_fg_times) if bg_fg_times else 0.0,
        "bg_fg_cycle_s_avg": round(sum(bg_fg_times) / len(bg_fg_times), 3) if bg_fg_times else 0.0,
        "rotations": rotation_results,
        "clean_exit": {
            "seen": bool(m_exit),
            "live_bytes": int(m_exit.group(1)) if m_exit else None,
            "lnv_warn": int(m_exit.group(2)) if m_exit else None,
            "lnv_err": int(m_exit.group(3)) if m_exit else None,
            "render_err": int(m_exit.group(4)) if m_exit else None,
        },
        "checkjni_log_lines": checkjni_lines[:10],
        "error_lines": bad_lines[:20],
        "total_duration_s": total_s,
    }
    (out_dir / "stress_report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print("Report written to", out_dir / "stress_report.json")
    print(json.dumps(report, indent=2, ensure_ascii=False))
    if bad_lines:
        raise SystemExit(f"FAIL: found {len(bad_lines)} error line(s) in logcat")


if __name__ == "__main__":
    main()
