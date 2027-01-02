#!/usr/bin/env python3
"""Lunivect benchmark harness (task T1-BENCH-01, docs/performance/02-benchmark-spec.md).

    python tools/bench/bench.py --build-dir build/win-msvc-release --out reports [--suites ...] [--quick]
        [--presentmon D:/Tool/PresentMon-2.6.0/PresentMon-2.6.0-x64.exe] [--software]

Runs examples/hello-quad and, on Windows, benchmarks/baseline-d3d11 (window + device + clear, the
reference of 01-budget §2) from the build directory, and writes
    <out>/<date>-phase1-<device>-<commit>.json   (schemas/benchmark-report.schema.json)
    <out>/<date>-phase1-<device>-<commit>.md     (rendered from the JSON)
    <out>/<date>-phase1-<device>-<commit>/*.csv  (raw samples)
Suites (02 §4): B-SIZE (file and section sizes), B-START (process creation -> first frame, warm),
B-MEM (private working set after settling), B-IDLE (CPU while idle; App's loop wake-ups),
B-FRAMES (hello-quad's frame intervals from its built-in frame statistics, and PresentMon if it
can run). Every number comes from a measurement made here; anything that cannot be measured is
written as not measured, with the reason (02 §5). --quick shortens every duration for the
self-test (tools/bench/test_bench.py); such reports are marked and are not for comparisons.
SPDX-License-Identifier: MIT
"""
import argparse
import csv
import datetime
import json
import math
import os
import pathlib
import platform
import random
import re
import shutil
import statistics
import struct
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "schemas" / "benchmark-report.schema.json"
EXE = ".exe" if os.name == "nt" else ""


class BenchError(Exception):
    pass


def nm(reason):
    return {"not_measured": reason}


def val(value, source, manual=False):
    out = {"value": value, "source": source}
    if manual:
        out["manual"] = True
    return out


# ==== Statistics (02 §2.3) ======================================================================

def percentile(sorted_values, p):
    """Linear interpolation between closest ranks."""
    if not sorted_values:
        raise ValueError("no samples")
    k = (len(sorted_values) - 1) * p / 100.0
    f, c = math.floor(k), math.ceil(k)
    if f == c:
        return sorted_values[int(k)]
    return sorted_values[f] + (sorted_values[c] - sorted_values[f]) * (k - f)


def stats(samples, seed=1):
    s = sorted(float(x) for x in samples)
    n = len(s)
    mean = sum(s) / n
    stdev = math.sqrt(sum((x - mean) ** 2 for x in s) / (n - 1)) if n > 1 else 0.0
    rnd = random.Random(seed)   # fixed seed: the same samples give the same report
    medians = sorted(percentile(sorted(rnd.choice(s) for _ in range(n)), 50) for _ in range(1000))
    r = lambda x: round(x, 6)
    return {"n": n, "min": r(s[0]), "p50": r(percentile(s, 50)), "p95": r(percentile(s, 95)), "p99": r(percentile(s, 99)),
            "max": r(s[-1]), "mean": r(mean), "stdev": r(stdev),
            "p50_ci95": [r(percentile(medians, 2.5)), r(percentile(medians, 97.5))]}


# ==== Environment (02 §1) ======================================================================

def run_text(args, timeout=30):
    try:
        res = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
        return res.stdout if res.returncode == 0 else None
    except (OSError, subprocess.TimeoutExpired):
        return None


def cim(cls, props):
    """Windows: CIM instances as a list of dicts (PowerShell Get-CimInstance)."""
    ps = shutil.which("pwsh") or shutil.which("powershell")
    if ps is None:
        return None
    cmd = f"Get-CimInstance {cls} | Select-Object {','.join(props)} | ConvertTo-Json -Compress"
    out = run_text([ps, "-NoProfile", "-NonInteractive", "-Command", cmd], timeout=60)
    if not out or not out.strip():
        return None
    data = json.loads(out)
    return data if isinstance(data, list) else [data]


def cmake_cache(build):
    cache = {}
    path = build / "CMakeCache.txt"
    if path.is_file():
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.match(r"^([A-Za-z0-9_]+):[A-Z]+=(.*)$", line)
            if m:
                cache[m.group(1)] = m.group(2)
    return cache


def compiler_info(build):
    for p in sorted((build / "CMakeFiles").glob("*/CMakeCCompiler.cmake")):
        text = p.read_text(encoding="utf-8", errors="replace")
        cid = re.search(r'set\(CMAKE_C_COMPILER_ID "([^"]*)"\)', text)
        ver = re.search(r'set\(CMAKE_C_COMPILER_VERSION "([^"]*)"\)', text)
        if cid:
            return f"{cid.group(1)} {ver.group(1) if ver else ''}".strip()
    return None


def git_commit():
    head = run_text(["git", "-C", str(ROOT), "rev-parse", "HEAD"])
    if not head:
        return None
    dirty = run_text(["git", "-C", str(ROOT), "status", "--porcelain", "--untracked-files=no"])
    return head.strip() + ("-modified" if dirty and dirty.strip() else "")


# Background load belongs in the environment (02-benchmark-spec section 1), but the names of the
# programs someone runs are personal, and reports are published with the repository. Names of
# operating-system and GPU-driver processes are kept; everything else is reported as "(other)".
# --keep-process-names keeps every name, for local investigation only: do not commit such a report.
SYSTEM_PROCESSES = frozenset(n.lower() for n in (
    # Windows
    "System Idle Process", "System", "Registry", "Memory Compression", "Secure System", "smss.exe", "csrss.exe",
    "wininit.exe", "winlogon.exe", "services.exe", "lsass.exe", "LsaIso.exe", "svchost.exe", "dwm.exe",
    "fontdrvhost.exe", "explorer.exe", "sihost.exe", "taskhostw.exe", "RuntimeBroker.exe", "SearchIndexer.exe",
    "SearchHost.exe", "StartMenuExperienceHost.exe", "ShellExperienceHost.exe", "TextInputHost.exe", "ctfmon.exe",
    "conhost.exe", "audiodg.exe", "spoolsv.exe", "WmiPrvSE.exe", "MsMpEng.exe", "MpDefenderCoreService.exe",
    "NisSrv.exe", "SecurityHealthService.exe", "Taskmgr.exe", "dllhost.exe", "WUDFHost.exe", "dasHost.exe",
    "ApplicationFrameHost.exe", "SystemSettings.exe", "smartscreen.exe", "msedgewebview2.exe", "TiWorker.exe",
    "TrustedInstaller.exe", "MoUsoCoreWorker.exe", "CompPkgSrv.exe", "WmiApSrv.exe",
    # GPU drivers
    "NVDisplay.Container.exe", "nvcontainer.exe", "NVIDIA Web Helper.exe", "igfxEM.exe", "IntelCpHDCPSvc.exe",
    "atieclxx.exe", "amdfendrsr.exe", "RadeonSoftware.exe",
    # Linux and macOS
    "systemd", "systemd-journald", "systemd-udevd", "systemd-logind", "kthreadd", "dbus-daemon", "Xorg", "Xwayland",
    "gnome-shell", "kwin_x11", "kwin_wayland", "plasmashell", "pipewire", "pulseaudio", "wireplumber",
    "kernel_task", "WindowServer", "launchd", "mds", "mds_stores", "coreaudiod",
))
KERNEL_THREAD_PREFIXES = ("kworker/", "ksoftirqd/", "migration/", "irq/", "rcu_", "kswapd")


def process_label(name, keep_names=False):
    """The name to report for a background process (see SYSTEM_PROCESSES)."""
    if keep_names or name.lower() in SYSTEM_PROCESSES or name.startswith(KERNEL_THREAD_PREFIXES):
        return name
    return "(other)"


def top_processes(psutil, keep_names=False):
    # The harness itself (and anything it started) is not background load.
    own = {os.getpid()}
    try:
        own.update(c.pid for c in psutil.Process().children(recursive=True))
    except psutil.Error:
        pass
    procs = [p for p in psutil.process_iter(["name"]) if p.pid not in own]
    for p in procs:
        try:
            p.cpu_percent(None)
        except psutil.Error:
            pass
    time.sleep(1.0)
    rows = []
    for p in procs:
        try:
            rows.append((p.cpu_percent(None), p.info["name"] or "?"))
        except psutil.Error:
            pass
    rows.sort(key=lambda r: (-r[0], r[1]))
    return [f"{process_label(name, keep_names)} {cpu:.1f}%" for cpu, name in rows[:20]]


PROCESS_SOURCE = "psutil, 1 s CPU sample; names of programs other than operating-system and GPU-driver processes " \
                 "are reported as '(other)'"

# Virtual display adapters often come from third-party remote-desktop / emulator apps whose names
# are personal (AGENTS.md §7). Replace them with "virtual display adapter #1..#N" (no driver version)
# while preserving the count (needed for KI-030) and keeping real GPU names/drivers intact.
VIRTUAL_ADAPTER_RE = re.compile(
    r"virtual|mumu|todesk|gameviewer|usb mobile monitor|parsec|spacedesk|sunshine|anydesk|teamviewer|oray",
    re.I,
)


def is_virtual_display_adapter(name):
    return bool(VIRTUAL_ADAPTER_RE.search(name or ""))


def sanitize_win_video_controllers(gpus):
    """Sanitize Win32_VideoController rows -> (gpus_list, vdisp_list, active_modes_list)."""
    gpu_out, vdisp_out, modes_out = [], [], []
    v_idx = 0
    for g in gpus or []:
        raw_name = str(g.get("Name") or "").strip()
        drv = g.get("DriverVersion")
        if is_virtual_display_adapter(raw_name):
            v_idx += 1
            label = f"virtual display adapter #{v_idx}"
            gpu_out.append(label)
            vdisp_out.append(label)
        else:
            label = raw_name
            gpu_out.append(f"{raw_name} (driver {drv})" if drv else raw_name)
        if g.get("CurrentHorizontalResolution"):
            modes_out.append(
                f"{label}: {g['CurrentHorizontalResolution']}x{g['CurrentVerticalResolution']} "
                f"@ {g['CurrentRefreshRate']} Hz"
            )
    return gpu_out, (vdisp_out if vdisp_out else ["none"]), modes_out


def sanitize_report_adapters(report):
    """Rewrite virtual display adapter names inside an existing report dict in place (idempotent)."""
    env = report.get("environment", {})
    hw = env.get("hardware", {})
    disp = env.get("display", {})
    sw = env.get("software", {})
    name_map = {}

    def map_virtual(raw_name):
        base = re.sub(r"\s*\(driver\s+[^)]*\)\s*$", "", str(raw_name)).strip()
        m = re.match(r"^virtual display adapter #(\d+)$", base, re.I)
        if m:
            return f"virtual display adapter #{m.group(1)}"
        key = base.lower()
        if key not in name_map:
            name_map[key] = f"virtual display adapter #{len(name_map) + 1}"
        return name_map[key]

    def clean_gpu_list(items):
        out = []
        for item in items:
            s = str(item)
            if is_virtual_display_adapter(s):
                out.append(map_virtual(s))
            else:
                out.append(s)
        return out

    if isinstance(hw.get("gpus"), dict) and isinstance(hw["gpus"].get("value"), list):
        hw["gpus"]["value"] = clean_gpu_list(hw["gpus"]["value"])
        hw["gpus"]["source"] = "Win32_VideoController (virtual display adapters anonymized)"
    if isinstance(hw.get("virtual_display_adapters"), dict) and isinstance(hw["virtual_display_adapters"].get("value"), list):
        vals = hw["virtual_display_adapters"]["value"]
        if vals != ["none"]:
            hw["virtual_display_adapters"]["value"] = [
                map_virtual(v) if is_virtual_display_adapter(str(v)) else str(v) for v in vals
            ]
        hw["virtual_display_adapters"]["source"] = "Win32_VideoController (virtual display adapters anonymized)"
    if isinstance(sw.get("gpu_driver"), dict) and isinstance(sw["gpu_driver"].get("value"), list):
        sw["gpu_driver"]["value"] = clean_gpu_list(sw["gpu_driver"]["value"])
        if "Win32_VideoController" in sw["gpu_driver"].get("source", ""):
            sw["gpu_driver"]["source"] = "Win32_VideoController (virtual display adapters anonymized)"
    if isinstance(disp.get("modes"), dict) and isinstance(disp["modes"].get("value"), list):
        new_modes = []
        for entry in disp["modes"]["value"]:
            s = str(entry)
            if ":" in s:
                head, rest = s.split(":", 1)
                if is_virtual_display_adapter(head):
                    new_modes.append(f"{map_virtual(head)}:{rest}")
                    continue
            new_modes.append(s)
        disp["modes"]["value"] = new_modes
    return report


def environment(build, psutil, keep_names=False):
    hw, disp, sw, bld = {}, {}, {}, {}
    win = os.name == "nt"
    if win:
        cpu = cim("Win32_Processor", ["Name", "NumberOfCores", "NumberOfLogicalProcessors"])
        hw["cpu"] = val(cpu[0]["Name"].strip(), "Win32_Processor") if cpu else nm("Win32_Processor query failed")
        hw["cpu_cores"] = val(f"{cpu[0]['NumberOfCores']} cores / {cpu[0]['NumberOfLogicalProcessors']} threads",
                              "Win32_Processor") if cpu else nm("Win32_Processor query failed")
        mem = cim("Win32_PhysicalMemory", ["Capacity", "ConfiguredClockSpeed"])
        if mem:
            hw["memory"] = val(f"{sum(int(m['Capacity']) for m in mem) // 2**30} GiB, "
                               f"{','.join(sorted({str(m.get('ConfiguredClockSpeed')) for m in mem}))} MT/s", "Win32_PhysicalMemory")
        else:
            hw["memory"] = nm("Win32_PhysicalMemory query failed")
        gpus = cim("Win32_VideoController", ["Name", "DriverVersion", "CurrentHorizontalResolution",
                                             "CurrentVerticalResolution", "CurrentRefreshRate"])
        if gpus:
            gpu_list, vdisp_list, active_modes = sanitize_win_video_controllers(gpus)
            hw["gpus"] = val(gpu_list, "Win32_VideoController (virtual display adapters anonymized)")
            hw["virtual_display_adapters"] = val(vdisp_list, "Win32_VideoController (virtual display adapters anonymized)")
        else:
            active_modes = []
            hw["gpus"] = nm("Win32_VideoController query failed")
            hw["virtual_display_adapters"] = nm("Win32_VideoController query failed")
        disks = cim("MSFT_PhysicalDisk -Namespace root/Microsoft/Windows/Storage", ["FriendlyName", "MediaType"])
        media = {0: "unspecified", 3: "HDD", 4: "SSD", 5: "SCM"}
        hw["storage"] = val([f"{d['FriendlyName']} ({media.get(d.get('MediaType'), d.get('MediaType'))})" for d in disks],
                            "MSFT_PhysicalDisk") if disks else nm("MSFT_PhysicalDisk query failed")
        cs = cim("Win32_ComputerSystem", ["Manufacturer", "Model"])
        hw["device"] = val(f"{cs[0]['Manufacturer']} {cs[0]['Model']}", "Win32_ComputerSystem") if cs else nm("query failed")
        hw["core_types"] = nm("P/E core split needs GetLogicalProcessorInformationEx (EfficiencyClass); not read yet")
        disp["modes"] = val(active_modes, "Win32_VideoController") if active_modes \
            else nm("no active display mode reported")
        try:
            import ctypes
            dpi = ctypes.windll.user32.GetDpiForSystem()
            disp["scale"] = val(f"{dpi / 96 * 100:.0f}%", "GetDpiForSystem")
        except (AttributeError, OSError):
            disp["scale"] = nm("GetDpiForSystem unavailable")
        for key, why in [("render_gpu_vs_output_gpu", "needs DXGI adapter/output enumeration inside the app; not reported yet"),
                         ("mux_direct_mode", "not exposed by a public API; enter by hand"),
                         ("vrr", "not queried yet (DXGI_FEATURE_PRESENT_ALLOW_TEARING is a capability, not the setting)"),
                         ("hdr", "not queried yet (IDXGIOutput6::GetDesc1 color space)")]:
            disp[key] = nm(why)
        os_ = cim("Win32_OperatingSystem", ["Caption", "Version", "BuildNumber"])
        sw["os"] = val(f"{os_[0]['Caption']} {os_[0]['Version']}", "Win32_OperatingSystem") if os_ else nm("query failed")
        plan = run_text(["powercfg", "/getactivescheme"])
        sw["power_plan"] = val(plan.strip().split(":", 1)[-1].strip(), "powercfg /getactivescheme") if plan else nm("powercfg failed")
        bat = cim("Win32_Battery", ["BatteryStatus"])
        if bat is None:
            sw["on_ac_power"] = nm("Win32_Battery query failed")
        elif not bat:
            sw["on_ac_power"] = val(True, "no battery reported")
        else:
            sw["on_ac_power"] = val(bat[0].get("BatteryStatus") == 2, "Win32_Battery.BatteryStatus (2 = AC)")
    else:
        hw, disp, sw = collect_linux_environment()
    sw["gpu_driver"] = sw.get("gpu_driver") or (
        val(hw["gpus"]["value"], hw["gpus"]["source"]) if "value" in hw["gpus"] else nm("see hardware.gpus")
    )
    sw["top_processes"] = (val(top_processes(psutil, keep_names),
                               "psutil, 1 s CPU sample (all names kept: --keep-process-names)" if keep_names
                               else PROCESS_SOURCE)
                           if psutil else nm("psutil not installed"))
    cache = cmake_cache(build)
    commit = git_commit()
    bld["commit"] = val(commit, "git rev-parse HEAD") if commit else nm("not a git checkout")
    comp = compiler_info(build)
    bld["compiler"] = val(comp, "CMakeFiles/*/CMakeCCompiler.cmake") if comp else nm("CMake compiler record not found")
    btype = cache.get("CMAKE_BUILD_TYPE")
    bld["build_type"] = val(btype, "CMakeCache.txt") if btype else nm("CMAKE_BUILD_TYPE not in the cache")
    flags = " ".join(x for x in [cache.get("CMAKE_C_FLAGS", ""), cache.get(f"CMAKE_C_FLAGS_{(btype or '').upper()}", "")] if x)
    bld["c_flags"] = val(flags, "CMakeCache.txt (plus lnv_apply_defaults in cmake/LunivectCompilerOptions.cmake)")
    bld["modules"] = val(sorted(k[len("LNV_ENABLE_"):].lower() for k, v in cache.items() if k.startswith("LNV_ENABLE_") and v == "ON"),
                         "CMakeCache.txt LNV_ENABLE_*")
    bld["gpu_backends"] = val(sorted(k[len("LNV_GPU_"):].lower() for k in ("LNV_GPU_D3D11", "LNV_GPU_VULKAN") if cache.get(k) == "ON"),
                              "CMakeCache.txt LNV_GPU_*")
    bld["lto"] = val(cache.get("CMAKE_INTERPROCEDURAL_OPTIMIZATION", "OFF") in ("ON", "TRUE", "1"),
                     "CMakeCache.txt CMAKE_INTERPROCEDURAL_OPTIMIZATION")
    return {"hardware": hw, "display": disp, "software": sw, "build": bld}


def collect_linux_environment(read_file=None, run_cmd=None, env_vars=None, list_dir=None, cpu_count=None):
    """Collect Linux hardware, display, and software environment (testable via dependency injection)."""
    if read_file is None:
        def read_file(path):
            p = pathlib.Path(path)
            return p.read_text(encoding="utf-8", errors="replace") if p.is_file() else None
    if run_cmd is None:
        run_cmd = run_text
    if env_vars is None:
        env_vars = os.environ
    if list_dir is None:
        def list_dir(path):
            p = pathlib.Path(path)
            return sorted(c.name for c in p.iterdir()) if p.is_dir() else []
    if cpu_count is None:
        cpu_count = os.cpu_count() or 0

    hw, disp, sw = {}, {}, {}

    # CPU model & physical/logical core topology
    cpuinfo = read_file("/proc/cpuinfo") or ""
    m = re.search(r"^model name\s*:\s*(.+)$", cpuinfo, re.M)
    hw["cpu"] = val(m.group(1).strip(), "/proc/cpuinfo") if m else nm("/proc/cpuinfo has no model name")
    phys_pairs = set()
    cur_phys = cur_core = None
    for line in cpuinfo.splitlines():
        if not line.strip():
            if cur_phys is not None and cur_core is not None:
                phys_pairs.add((cur_phys, cur_core))
            cur_phys = cur_core = None
        elif line.startswith("physical id"):
            cur_phys = line.split(":", 1)[-1].strip()
        elif line.startswith("core id"):
            cur_core = line.split(":", 1)[-1].strip()
    if cur_phys is not None and cur_core is not None:
        phys_pairs.add((cur_phys, cur_core))
    if phys_pairs and cpu_count:
        hw["cpu_cores"] = val(f"{len(phys_pairs)} cores / {cpu_count} threads", "/proc/cpuinfo + os.cpu_count")
    elif cpu_count:
        hw["cpu_cores"] = val(f"{cpu_count} logical", "os.cpu_count")
    else:
        hw["cpu_cores"] = nm("cpu count unavailable")

    # Memory
    meminfo = read_file("/proc/meminfo") or ""
    m = re.search(r"^MemTotal:\s*(\d+)\s*kB", meminfo, re.M)
    hw["memory"] = val(f"{int(m.group(1)) // 2**20} GiB", "/proc/meminfo") if m else nm("/proc/meminfo unreadable")

    # GPUs & driver
    lspci = run_cmd(["lspci"])
    gpu_list = [l.split(": ", 1)[-1].strip() for l in (lspci or "").splitlines()
                if re.search(r"VGA|3D|Display", l)]
    vkinfo = run_cmd(["vulkaninfo", "--summary"])
    vk_devs = [m.group(1).strip() for m in re.finditer(r"^\s*deviceName\s*=\s*(.+)$", vkinfo or "", re.M)]
    if gpu_list:
        hw["gpus"] = val(gpu_list, "lspci")
    elif vk_devs:
        hw["gpus"] = val(vk_devs, "vulkaninfo --summary")
    else:
        hw["gpus"] = nm("lspci and vulkaninfo unavailable")

    drv_names = [m.group(1).strip() for m in re.finditer(r"^\s*driverName\s*=\s*(.+)$", vkinfo or "", re.M)]
    drv_infos = [m.group(1).strip() for m in re.finditer(r"^\s*driverInfo\s*=\s*(.+)$", vkinfo or "", re.M)]
    if drv_names:
        combined = [f"{n} ({i})" if i else n for n, i in zip(drv_names, drv_infos + [""] * len(drv_names))]
        sw["gpu_driver"] = val(combined, "vulkaninfo --summary")
    else:
        glx = run_cmd(["glxinfo", "-B"])
        gm = re.search(r"OpenGL version string:\s*(.+)", glx or "")
        if gm:
            sw["gpu_driver"] = val(gm.group(1).strip(), "glxinfo -B")

    # Storage devices from /sys/block
    disks = []
    for dev in list_dir("/sys/block"):
        if re.match(r"^(loop|ram|dm-|sr|zram)", dev):
            continue
        rot = read_file(f"/sys/block/{dev}/queue/rotational")
        if rot is None:
            continue
        model = (read_file(f"/sys/block/{dev}/device/model") or dev).strip()
        kind = "SSD" if rot.strip() == "0" else "HDD"
        disks.append(f"{model} ({kind})")
    hw["storage"] = val(disks, "/sys/block/*/queue/rotational") if disks else nm("no block devices reported in /sys/block")

    # Device vendor / model via DMI
    vendor = (read_file("/sys/devices/virtual/dmi/id/sys_vendor") or "").strip()
    prod = (read_file("/sys/devices/virtual/dmi/id/product_name") or "").strip()
    if vendor or prod:
        hw["device"] = val(" ".join(x for x in (vendor, prod) if x), "/sys/devices/virtual/dmi/id")
    else:
        hw["device"] = nm("DMI sys_vendor/product_name unavailable")
    hw["core_types"] = nm("Linux heterogeneous P/E core split not queried yet")

    # Display modes & scale
    modes = []
    xrandr = run_cmd(["xrandr", "--current"]) if env_vars.get("DISPLAY") else None
    if xrandr:
        cur_out = None
        for line in xrandr.splitlines():
            om = re.match(r"^(\S+)\s+connected\b", line)
            if om:
                cur_out = om.group(1)
            elif cur_out:
                mm = re.match(r"^\s+(\d+x\d+)\s+([\d.]+)\*", line)
                if mm:
                    modes.append(f"{cur_out}: {mm.group(1)} @ {mm.group(2)} Hz")
                    cur_out = None
    if not modes and env_vars.get("WAYLAND_DISPLAY"):
        wlr = run_cmd(["wlr-randr"])
        if wlr:
            cur_out = None
            for line in wlr.splitlines():
                if line and not line[0].isspace():
                    cur_out = line.split()[0]
                elif cur_out and "current" in line:
                    mm = re.search(r"(\d+x\d+)\s+px,\s*([\d.]+)\s*Hz", line)
                    if mm:
                        modes.append(f"{cur_out}: {mm.group(1)} @ {mm.group(2)} Hz")
    disp["modes"] = val(modes, "xrandr / wlr-randr") if modes else nm("no active display mode reported (headless or no randr tool)")

    scale_env = env_vars.get("GDK_SCALE") or env_vars.get("QT_SCALE_FACTOR")
    if scale_env:
        disp["scale"] = val(scale_env, "GDK_SCALE / QT_SCALE_FACTOR")
    else:
        xrdb = run_cmd(["xrdb", "-query"]) if env_vars.get("DISPLAY") else None
        dm = re.search(r"^Xft\.dpi:\s*([\d.]+)", xrdb or "", re.M)
        if dm:
            disp["scale"] = val(f"{float(dm.group(1)) / 96.0 * 100.0:.0f}%", "xrdb Xft.dpi")
        else:
            disp["scale"] = nm("display scale not exposed (no GDK_SCALE / Xft.dpi)")
    for key, why in [("render_gpu_vs_output_gpu", "needs Vulkan DRM/KMS connector mapping; not queried yet"),
                     ("mux_direct_mode", "not exposed by a public Linux API; enter by hand"),
                     ("vrr", "compositor VRR state not queried yet"),
                     ("hdr", "compositor HDR state not queried yet")]:
        disp[key] = nm(why)

    # Software: OS, display server, CPU governor, AC power
    os_rel = read_file("/etc/os-release") or ""
    pm = re.search(r'^PRETTY_NAME="?([^"\n]+)"?', os_rel, re.M)
    krel = (run_cmd(["uname", "-r"]) or "").strip()
    if pm:
        sw["os"] = val(f"{pm.group(1)} (kernel {krel})" if krel else pm.group(1), "/etc/os-release + uname -r")
    else:
        sw["os"] = val(platform.platform(), "platform.platform")

    sess = env_vars.get("XDG_SESSION_TYPE")
    if sess:
        sw["display_server"] = val(sess, "XDG_SESSION_TYPE")
    elif env_vars.get("WAYLAND_DISPLAY"):
        sw["display_server"] = val("wayland", "WAYLAND_DISPLAY")
    elif env_vars.get("DISPLAY"):
        sw["display_server"] = val("x11", "DISPLAY")
    else:
        sw["display_server"] = nm("no WAYLAND_DISPLAY or DISPLAY set")

    gov = read_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor")
    sw["power_plan"] = val(gov.strip(), "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor") if gov \
        else nm("cpufreq scaling_governor unavailable (VM or container)")

    ac_found = None
    for ps_name in list_dir("/sys/class/power_supply"):
        ptype = (read_file(f"/sys/class/power_supply/{ps_name}/type") or "").strip()
        if ptype == "Mains":
            online = (read_file(f"/sys/class/power_supply/{ps_name}/online") or "").strip()
            if online in ("0", "1"):
                ac_found = (online == "1")
                break
    sw["on_ac_power"] = val(ac_found, "/sys/class/power_supply/*/online") if ac_found is not None \
        else nm("no Mains power_supply entry in /sys/class/power_supply")

    return hw, disp, sw


def parse_vram_info(lines):
    """Parse 'vram_info: local_usage_mib=... local_budget_mib=... nonlocal_usage_mib=...' from stdout."""
    for line in lines:
        m = re.match(r"^vram_info:\s+(.*)$", line)
        if m:
            out = {}
            for tok in m.group(1).split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    try:
                        out[k] = float(v)
                    except ValueError:
                        pass
            if "local_usage_mib" in out:
                return out
    return None


def elf_sections(path):
    """Parse ELF64 little-endian section headers (for Linux B-SIZE section breakdown)."""
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None
    shoff = struct.unpack_from("<Q", data, 40)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 58)
    if shoff == 0 or shnum == 0 or shentsize < 64 or shstrndx >= shnum:
        return None
    str_off = shoff + shstrndx * shentsize
    if str_off + 64 > len(data):
        return None
    strtab_off, strtab_sz = struct.unpack_from("<QQ", data, str_off + 24)
    if strtab_off + strtab_sz > len(data):
        return None
    strtab = data[strtab_off:strtab_off + strtab_sz]
    out = {}
    for i in range(shnum):
        off = shoff + i * shentsize
        if off + 64 > len(data):
            break
        sh_name, sh_type = struct.unpack_from("<II", data, off)
        sh_size = struct.unpack_from("<Q", data, off + 32)[0]
        if sh_type == 0 or sh_size == 0 or sh_name >= len(strtab):
            continue
        end = strtab.find(b"\0", sh_name)
        name = strtab[sh_name:end if end != -1 else len(strtab)].decode("ascii", "replace")
        if name in (".text", ".rodata", ".data", ".bss", ".rela.dyn", ".eh_frame"):
            out[name] = sh_size
    return out or None


# ==== Programs ==================================================================================

class Program:
    """A benchmarked program. `prefix` goes between the executable and the options (an interpreter's script)."""

    def __init__(self, name, path, marker, extra=(), prefix=()):
        self.name, self.path, self.marker = name, path, re.compile(marker)
        self.extra, self.prefix = list(extra), list(prefix)

    def args(self, *more):
        return [str(self.path)] + self.prefix + list(more) + self.extra


def start_until_marker(prog, args, timeout):
    """Spawn, return (seconds from spawn to the marker line, all output lines, exit code)."""
    lines = []
    found = threading.Event()
    t_marker = [None]
    t0 = time.perf_counter()
    proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)

    def reader():
        for line in proc.stdout:
            lines.append(line.rstrip("\n"))
            if t_marker[0] is None and prog.marker.search(line):
                t_marker[0] = time.perf_counter()
                found.set()

    th = threading.Thread(target=reader, daemon=True)
    th.start()
    found.wait(timeout)
    try:
        code = proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        code = proc.wait()
    th.join(5)
    if proc.stdout is not None:
        proc.stdout.close()
    if t_marker[0] is None:
        raise BenchError(f"{prog.name}: no first-frame marker within {timeout} s; output: {' | '.join(lines[-5:])}")
    return t_marker[0] - t0, lines, code


def write_csv(path, header, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(header)
        w.writerows(rows)


# ==== Suites (02 §4) ============================================================================

def pe_sections(path):
    data = path.read_bytes()
    if data[:2] != b"MZ":
        return None
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return None
    count = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    table = pe + 24 + opt_size
    out = {}
    for i in range(count):
        name = data[table + 40 * i:table + 40 * i + 8].rstrip(b"\0").decode("ascii", "replace")
        out[name] = struct.unpack_from("<I", data, table + 40 * i + 16)[0]   # SizeOfRawData
    return out


def suite_size(programs, build):
    suites = []
    for prog in programs:
        metrics = [{"name": "file_bytes", "unit": "bytes", "value": prog.path.stat().st_size, "source": "file size on disk"}]
        sections = pe_sections(prog.path) if os.name == "nt" else elf_sections(prog.path)
        sec_src = "PE section table (SizeOfRawData)" if os.name == "nt" else "ELF64 section header table (sh_size)"
        if sections:
            for sec, size in sorted(sections.items()):
                metrics.append({"name": "section_" + re.sub(r"[^a-z0-9]", "", sec.lower()) + "_bytes", "unit": "bytes",
                                "value": size, "source": sec_src})
        else:
            metrics.append({"name": "sections", "not_measured": "section sizes could not be read from this binary format"})
        metrics.append({"name": "attribution_by_module", "not_measured":
                        "needs a link-map parser (MSVC /MAP, ld -Map); not implemented in Phase 1"})
        suites.append({"id": "B-SIZE", "subject": {"program": prog.name, "path": prog.path.name}, "metrics": metrics,
                       "method": f"build type of {build.name}; the program links its modules statically"})
    return suites


STARTUP_FIELDS = (
    ("proc_to_main_ms", "in-process: GetProcessTimes creation time to main() entry (Windows)"),
    ("platform_init_ms", "in-process QPC: main() to lnv_platform_create (0 on baseline-d3d11)"),
    ("gpu_device_ms", "in-process QPC: GPU device creation (lnv_gpu_device_create / D3D11CreateDevice+DXGI)"),
    ("app_setup_ms", "in-process QPC: remaining App init + shader/pipeline setup (0 on baseline-d3d11)"),
    ("window_create_ms", "in-process QPC: window creation (lnv_platform_window_create / CreateWindowExW)"),
    ("swapchain_create_ms", "in-process QPC: swapchain creation (lnv_gpu_swapchain_create / CreateSwapChainForHwnd+ShowWindow)"),
    ("first_present_ms", "in-process QPC: swapchain ready to first Present return"),
    ("main_to_present_ms", "in-process QPC: main() entry to first Present return"),
    ("total_ms", "in-process: GetProcessTimes creation time to first Present return"),
)


def parse_startup_timings(lines):
    for line in lines:
        m = re.match(r"^startup_timings:\s+(.*)$", line)
        if m:
            out = {}
            for tok in m.group(1).split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    try:
                        out[k] = float(v)
                    except ValueError:
                        pass
            if out:
                return out
    return None


def suite_start(programs, raw_dir, quick, start_runs=30, has_virtual_adapters=False):
    warmup, runs = (1, 3) if quick else (3, start_runs)
    suites = []
    medians = {}
    for prog in programs:
        args = prog.args("--frames", "1", "--startup-timings")
        samples = []
        breakdowns = []
        for i in range(warmup + runs):
            secs, lines, code = start_until_marker(prog, args, timeout=60)
            if code != 0:
                raise BenchError(f"{prog.name} exited with {code} in B-START")
            if i >= warmup:
                samples.append(secs * 1000.0)
                bd = parse_startup_timings(lines)
                if bd is not None:
                    breakdowns.append(bd)
        raw = f"{prog.name}-start.csv"
        has_bd = len(breakdowns) == len(samples) and len(samples) > 0
        if has_bd:
            header = ["run", "start_to_first_frame_ms"] + [k for k, _ in STARTUP_FIELDS]
            rows = [[i + 1, f"{v:.3f}"] + [f"{breakdowns[i].get(k, -1.0):.3f}" for k, _ in STARTUP_FIELDS]
                    for i, v in enumerate(samples)]
        else:
            header = ["run", "start_to_first_frame_ms"]
            rows = [[i + 1, f"{v:.3f}"] for i, v in enumerate(samples)]
        write_csv(raw_dir / raw, header, rows)
        warm_st = stats(samples)
        medians[prog.name] = {"warm_start_ms": warm_st["p50"]}
        metrics = [{"name": "warm_start_ms", "unit": "ms", "stats": warm_st, "raw": f"{raw_dir.name}/{raw}",
                    "source": "harness: process spawn to the program's first-frame line on stdout"}]
        if has_bd:
            for key, src in STARTUP_FIELDS:
                vals = [b[key] for b in breakdowns if key in b and b[key] >= 0.0]
                mname = "in_process_total_ms" if key == "total_ms" else key
                if len(vals) == len(samples):
                    st = stats(vals)
                    medians[prog.name][mname] = st["p50"]
                    metrics.append({"name": mname, "unit": "ms", "stats": st, "raw": f"{raw_dir.name}/{raw}",
                                    "source": src})
                else:
                    metrics.append({"name": mname,
                                    "not_measured": "not tested: GetProcessTimes is Windows-only"})
        metrics.append({"name": "cold_start_ms",
                        "not_measured": "not tested: needs a reboot and 2 idle minutes per sample (02 §2.5)"})
        if has_virtual_adapters:
            metrics.append({"name": "no_virtual_adapters_ms",
                            "not_measured": "not tested: virtual display adapters are installed on this machine "
                                            "(see environment.hardware.virtual_display_adapters)"})
        suites.append({"id": "B-START", "subject": {"program": prog.name, "path": prog.path.name, "arguments": args[1:]},
                       "method": f"warm starts: {warmup} discarded, then {runs} measured" +
                                 ("; in-process QPC + GetProcessTimes milestone breakdown" if has_bd else ""),
                       "metrics": metrics})
    base_name = next((n for n in ("baseline-d3d11", "baseline-linux") if n in medians), None)
    if "hello-quad" in medians and base_name is not None:
        hq_m = medians["hello-quad"]
        bs_m = medians[base_name]
        suites[0]["metrics"].append({
            "name": "framework_increment_warm_start_ms", "unit": "ms",
            "value": round(hq_m["warm_start_ms"] - bs_m["warm_start_ms"], 3),
            "source": f"median warm_start_ms: hello-quad minus {base_name}",
        })
        if "main_to_present_ms" in hq_m and "main_to_present_ms" in bs_m:
            suites[0]["metrics"].append({
                "name": "framework_increment_main_to_present_ms", "unit": "ms",
                "value": round(hq_m["main_to_present_ms"] - bs_m["main_to_present_ms"], 3),
                "source": f"median main_to_present_ms: hello-quad minus {base_name}",
            })
    return suites


def suite_mem_idle(programs, raw_dir, quick, psutil):
    settle, sample = (2.0, 3.0) if quick else (30.0, 60.0)
    results = {}
    vram_results = {}
    mem_suites, idle_suites = [], []
    for prog in programs:
        args = prog.args("--seconds", f"{settle + sample + 2:g}") + (["--on-demand"] if prog.name == "hello-quad" else [])
        proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        p = psutil.Process(proc.pid)
        time.sleep(settle)
        rows, uss, private, ws = [], [], [], []
        cpu0, t0 = p.cpu_times(), time.perf_counter()
        end = t0 + sample
        while time.perf_counter() < end:
            info = p.memory_full_info()
            uss.append(info.uss / 2**20)
            private.append(getattr(info, "private", info.rss) / 2**20)
            ws.append(info.rss / 2**20)
            rows.append([f"{time.perf_counter() - t0:.2f}", f"{uss[-1]:.3f}", f"{private[-1]:.3f}", f"{ws[-1]:.3f}"])
            time.sleep(1.0)
        cpu1, t1 = p.cpu_times(), time.perf_counter()
        out, _ = proc.communicate(timeout=60)
        if proc.returncode != 0:
            tail = ((out or "").strip().splitlines() or ["(no output)"])[-1]
            raise BenchError(f"{prog.name} exited with {proc.returncode} during B-MEM/B-IDLE: {tail}")
        cpu_pct = ((cpu1.user + cpu1.system) - (cpu0.user + cpu0.system)) / (t1 - t0) * 100.0
        raw = f"{prog.name}-memory.csv"
        write_csv(raw_dir / raw, ["t_s", "private_working_set_mib", "private_commit_mib", "working_set_mib"], rows)
        results[prog.name] = stats(uss)["p50"]
        vram = parse_vram_info((out or "").splitlines())
        mem_metrics = [
            {"name": "private_working_set_mib", "unit": "MiB", "stats": stats(uss), "raw": f"{raw_dir.name}/{raw}",
             "source": "psutil memory_full_info().uss (private working set)"},
            {"name": "private_commit_mib", "unit": "MiB", "stats": stats(private), "raw": f"{raw_dir.name}/{raw}",
             "source": "psutil memory_full_info().private (Windows PrivateUsage) or rss"},
            {"name": "working_set_mib", "unit": "MiB", "stats": stats(ws), "raw": f"{raw_dir.name}/{raw}",
             "source": "psutil memory_full_info().rss"},
        ]
        if vram is not None:
            vram_results[prog.name] = vram["local_usage_mib"]
            mem_metrics.append({"name": "video_memory_local_mib", "unit": "MiB",
                                "value": round(vram["local_usage_mib"], 3),
                                "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_LOCAL)"})
            if "nonlocal_usage_mib" in vram:
                mem_metrics.append({"name": "video_memory_nonlocal_mib", "unit": "MiB",
                                    "value": round(vram["nonlocal_usage_mib"], 3),
                                    "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL)"})
            if "local_budget_mib" in vram:
                mem_metrics.append({"name": "video_memory_budget_mib", "unit": "MiB",
                                    "value": round(vram["local_budget_mib"], 3),
                                    "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (Budget)"})
        else:
            mem_metrics.append({"name": "video_memory_local_mib",
                                "not_measured": "DXGI QueryVideoMemoryInfo is Windows-only or not reported by this program"})
        mem_suites.append({"id": "B-MEM", "subject": {"program": prog.name, "path": prog.path.name, "arguments": args[1:]},
                           "method": f"idle (on demand); settle {settle:g} s, then sample every second for {sample:g} s",
                           "metrics": mem_metrics})
        wake = re.search(r"(\d+) loop wake-ups", out or "")
        idle_metrics = [{"name": "cpu_percent_one_core", "unit": "%", "value": round(cpu_pct, 4),
                         "source": f"psutil cpu_times() over the {sample:g} s sampling window"},
                        {"name": "os_wakeups_per_s", "not_measured": "needs ETW (Windows Performance Recorder) or perf, with "
                                                                    "administrator rights; not available to the harness"},
                        {"name": "gpu_activity", "not_measured": "needs ETW GPU events (administrator rights)"},
                        {"name": "cursor_blink_cpu_percent", "not_measured": "cursor-blink idle profile not wired into harness yet"}]
        if wake and prog.name == "hello-quad":
            idle_metrics.append({"name": "app_loop_wakeups_whole_run", "unit": "count", "value": int(wake.group(1)),
                                 "source": "hello-quad's lnv_app_counters at exit (start-up included)",
                                 "note": "Lunivect's own loop wake-ups, not OS thread wake-ups"})
        idle_suites.append({"id": "B-IDLE", "subject": {"program": prog.name, "path": prog.path.name, "arguments": args[1:]},
                            "method": f"same run as B-MEM; idle {sample:g} s after {settle:g} s settling", "metrics": idle_metrics})
    base_name = next((n for n in ("baseline-d3d11", "baseline-linux") if n in results), None)
    if "hello-quad" in results and base_name is not None:
        mem_suites[0]["metrics"].append({"name": "framework_increment_mib", "unit": "MiB",
                                         "value": round(results["hello-quad"] - results[base_name], 3),
                                         "source": f"median private working set: hello-quad minus {base_name} (01-budget §2)"})
        if "hello-quad" in vram_results and base_name in vram_results:
            mem_suites[0]["metrics"].append({"name": "video_memory_increment_mib", "unit": "MiB",
                                             "value": round(vram_results["hello-quad"] - vram_results[base_name], 3),
                                             "source": f"DXGI local VRAM: hello-quad minus {base_name}"})
    elif mem_suites:
        mem_suites[0]["metrics"].append({"name": "framework_increment_mib",
                                         "not_measured": "no baseline program available on this platform"})
    return mem_suites + idle_suites


def presentmon(pm, prog, raw_dir, seconds):
    """Run PresentMon on hello-quad; return metrics or a not_measured reason."""
    if pm is None:
        return [{"name": "presentmon_ms_between_presents", "not_measured": "PresentMon not given (--presentmon) or not on Windows"}]
    out_csv = raw_dir / "presentmon.csv"
    app = subprocess.Popen(prog.args("--seconds", f"{seconds + 3:g}"), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    res = subprocess.run([str(pm), "--process_name", prog.path.name, "--output_file", str(out_csv), "--timed", f"{seconds:g}",
                          "--terminate_after_timed", "--no_console_stats"], capture_output=True, text=True)
    app.wait(timeout=seconds + 30)
    if res.returncode != 0 or not out_csv.exists():
        why = " ".join((res.stdout + res.stderr).split())[:300]
        return [{"name": "presentmon_ms_between_presents", "not_measured": f"PresentMon could not trace (exit {res.returncode}): {why}"}]
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    col = next((c for c in ("MsBetweenPresents", "msBetweenPresents", "MsBetweenAppStart") if rows and c in rows[0]), None)
    disp = next((c for c in ("MsBetweenDisplayChange", "msBetweenDisplayChange") if rows and c in rows[0]), None)
    out = []
    if col:
        vals = [float(r[col]) for r in rows if r[col] not in ("", "NA")]
        out.append({"name": "presentmon_ms_between_presents", "unit": "ms", "stats": stats(vals), "raw": f"{raw_dir.name}/presentmon.csv",
                    "source": f"PresentMon {col}"})
    if disp:
        vals = [float(r[disp]) for r in rows if r[disp] not in ("", "NA", "0")]
        if vals:
            out.append({"name": "presentmon_ms_between_display_changes", "unit": "ms", "stats": stats(vals),
                        "raw": f"{raw_dir.name}/presentmon.csv", "source": f"PresentMon {disp}"})
    return out or [{"name": "presentmon_ms_between_presents", "not_measured": "PresentMon wrote no frames for hello-quad"}]


def suite_frames(prog, raw_dir, quick, pm):
    rounds, seconds = (1, 3.0) if quick else (3, 60.0)
    intervals = []
    gpu_ms = []
    for r in range(rounds):
        stats_csv = raw_dir / f"hello-quad-frames-{r + 1}.csv"
        stats_csv.parent.mkdir(parents=True, exist_ok=True)
        res = subprocess.run(prog.args("--seconds", f"{seconds:g}", "--stats", str(stats_csv)), capture_output=True, text=True,
                             timeout=seconds + 60)
        if res.returncode != 0 or not stats_csv.exists():
            raise BenchError(f"hello-quad frame run failed: {res.stdout[-300:]} {res.stderr[-300:]}")
        with open(stats_csv, newline="", encoding="utf-8") as f:
            rows = list(csv.DictReader(f))
        ends = [int(row["t_present_end_ns"]) for row in rows]
        skip = 0 if quick else next((i for i, t in enumerate(ends) if t - ends[0] >= 10e9), 0)   # 10 s warm-up (02 §2.1)
        rows = rows[skip:]
        ends = ends[skip:]
        intervals += [(b - a) / 1e6 for a, b in zip(ends, ends[1:])]
        for row in rows:
            g = row.get("gpu_time_ns")
            if g is not None:
                try:
                    gns = int(g)
                    if gns > 0:
                        gpu_ms.append(gns / 1e6)
                except ValueError:
                    pass
    if len(intervals) < 2:
        raise BenchError("hello-quad recorded fewer than three frames")
    st = stats(intervals)
    dropped = sum(1 for x in intervals if x > 1.5 * st["p50"])
    metrics = [{"name": "frame_interval_ms", "unit": "ms", "stats": st, "raw": f"{raw_dir.name}/hello-quad-frames-1.csv",
                "source": "hello-quad --stats (App frame statistics): intervals between lnv_gpu_swapchain_present returns",
                "note": "time the present call returned, not the time the image reached the display"},
               {"name": "intervals_over_1_5x_median", "unit": "count", "value": dropped,
                "source": "frame_interval_ms samples (09-frame-scheduling §5 drop rule)"}]
    if gpu_ms:
        metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu_ms),
                        "raw": f"{raw_dir.name}/hello-quad-frames-1.csv",
                        "source": "hello-quad --stats: RHI timestamp queries (lnv_gpu_frame_timing)"})
    else:
        metrics.append({"name": "gpu_time_ms",
                        "not_measured": "no GPU time for any frame (without LNV_GPU_FEAT_FRAME_TIMING)"})
    metrics += presentmon(pm, prog, raw_dir, min(seconds, 10.0))
    return [{"id": "B-FRAMES", "subject": {"program": "hello-quad", "path": prog.path.name, "arguments": ["--seconds", f"{seconds:g}"]},
             "method": f"continuous rendering, {rounds} x {seconds:g} s" + ("" if quick else ", first 10 s of each run discarded"),
             "metrics": metrics}]


def suite_render2d(prog, raw_dir, quick, gradients=16):
    frames, warmup = (20, 5) if quick else (300, 30)
    out_csv = raw_dir / "bench-render2d.csv"
    path_csv = raw_dir / "bench-render2d-paths.csv"
    text128_csv = raw_dir / "bench-render2d-text128.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--frames", str(frames), "--warmup", str(warmup),
                     "--gradients", str(gradients), "--csv", str(out_csv),
                     "--path-csv", str(path_csv), "--text128-csv", str(text128_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-render2d failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-render2d wrote no samples")
    rec = [float(r["record_ms"]) for r in rows]
    sub = [float(r["batch_submit_ms"]) for r in rows]
    tot = [float(r["total_ms"]) for r in rows]
    batches = int(rows[-1]["batches"])
    instances = int(rows[-1]["instances"])
    upload_bytes = int(rows[-1]["upload_bytes"])
    allocs = sum(int(r["alloc_delta"]) for r in rows)
    gpu_ms = [float(r["gpu_time_ms"]) for r in rows if "gpu_time_ms" in r and float(r["gpu_time_ms"]) >= 0.0]
    vram = parse_vram_info((res.stdout or "").splitlines())
    raw_rel = f"{raw_dir.name}/bench-render2d.csv"
    metrics = [
        {"name": "cpu_record_ms", "unit": "ms", "stats": stats(rec), "raw": raw_rel,
         "source": "bench-render2d --csv: lnv_render2d_begin + 10,000 mixed UI primitives + 2,000 A8 glyph quads"},
        {"name": "cpu_batch_submit_ms", "unit": "ms", "stats": stats(sub), "raw": raw_rel,
         "source": "bench-render2d --csv: lnv_render2d_end (batching, instance upload, RHI command recording)"},
        {"name": "cpu_total_ms", "unit": "ms", "stats": stats(tot), "raw": raw_rel,
         "source": "bench-render2d --csv: begin -> end total CPU time (02-renderer2d.md §11 row 1)"},
        {"name": "batches", "unit": "count", "value": batches, "source": "LnvRender2DStats::batches"},
        {"name": "instances", "unit": "count", "value": instances, "source": "LnvRender2DStats::instances"},
        {"name": "upload_bytes_per_frame", "unit": "bytes", "value": upload_bytes,
         "source": "LnvRender2DStats::upload_bytes"},
        {"name": "steady_state_heap_allocs", "unit": "count", "value": allocs,
         "source": "LnvTrackingAllocator allocation delta across all measured frames"},
    ]
    if gpu_ms:
        metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu_ms), "raw": raw_rel,
                        "source": "bench-render2d --csv: RHI timestamp queries (lnv_gpu_frame_timing)"})
    else:
        metrics.append({"name": "gpu_time_ms",
                        "not_measured": "RHI timestamp queries unavailable on this device/backend"})
    if vram is not None:
        metrics.append({"name": "video_memory_local_mib", "unit": "MiB", "value": round(vram["local_usage_mib"], 3),
                        "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_LOCAL)"})
    else:
        metrics.append({"name": "video_memory_local_mib",
                        "not_measured": "DXGI QueryVideoMemoryInfo is Windows-only or not reported"})
    suites = [{
        "id": "B-R2D-UI",
        "subject": {"program": "bench-render2d", "path": prog.path.name,
                    "arguments": ["--frames", str(frames), "--warmup", str(warmup), "--gradients", str(gradients)]},
        "method": (f"offscreen 2560x1440 RGBA8_UNORM target, 10 scissor sections x 50 UI cards "
                   f"(10,000 mixed UI primitives + 2,000 A8 glyph quads, {gradients} distinct gradients), "
                   f"{warmup} warm-up + {frames} measured frames"),
        "metrics": metrics,
    }]
    if path_csv.exists():
        with open(path_csv, newline="", encoding="utf-8") as f:
            prows = list(csv.DictReader(f))
        if prows:
            by_case = {}
            for r in prows:
                by_case.setdefault(r["case"], []).append(r)
            path_rel = f"{raw_dir.name}/bench-render2d-paths.csv"
            pmetrics = []
            for cname in ("convex_4096", "convex_65535", "sawtooth_4096", "sawtooth_65535"):
                if cname in by_case:
                    ts = [float(r["tess_ms"]) for r in by_case[cname]]
                    tris = int(by_case[cname][-1]["path_triangles"])
                    pmetrics.append({
                        "name": f"{cname}_tess_ms", "unit": "ms", "stats": stats(ts), "raw": path_rel,
                        "source": f"bench-render2d --path-csv: lnv_canvas_fill_path CPU tessellation ({tris} triangles)",
                    })
            if pmetrics:
                suites.append({
                    "id": "B-R2D-PATH",
                    "subject": {"program": "bench-render2d", "path": prog.path.name,
                                "arguments": ["--path-csv", path_csv.name]},
                    "method": "lnv_canvas_fill_path CPU flattening + Morton z-order ear-clipping + centered AA fringe",
                    "metrics": pmetrics,
                })
    if text128_csv.exists():
        with open(text128_csv, newline="", encoding="utf-8") as f:
            trows = list(csv.DictReader(f))
        if trows:
            tby_case = {}
            for r in trows:
                tby_case.setdefault(r["case"], []).append(r)
            trel = f"{raw_dir.name}/bench-render2d-text128.csv"
            tmetrics = []
            for cname in ("synth_128px_uncached", "synth_128px_cached",
                          "system_128px_uncached", "system_128px_cached"):
                if cname in tby_case:
                    recs = [float(r["record_ms"]) for r in tby_case[cname]]
                    tots = [float(r["total_ms"]) for r in tby_case[cname]]
                    tris = int(tby_case[cname][-1]["path_triangles"])
                    gpaths = int(tby_case[cname][-1]["glyph_paths"])
                    tmetrics.append({
                        "name": f"{cname}_record_ms", "unit": "ms", "stats": stats(recs), "raw": trel,
                        "source": f"bench-render2d --text128-csv: 128 px line recording ({gpaths} glyphs, {tris} triangles)",
                    })
                    tmetrics.append({
                        "name": f"{cname}_total_ms", "unit": "ms", "stats": stats(tots), "raw": trel,
                        "source": f"bench-render2d --text128-csv: 128 px line begin->end CPU ({gpaths} glyphs, {tris} triangles)",
                    })
            if tmetrics:
                suites.append({
                    "id": "B-R2D-TEXT-128",
                    "subject": {"program": "bench-render2d", "path": prog.path.name,
                                "arguments": ["--text128-csv", text128_csv.name]},
                    "method": "32-char 128 px text line (>96 px outline path fill, RFC-0008 §8): uncached per-frame triangulation vs 256-slot LRU triangulation cache",
                    "metrics": tmetrics,
                })
    return suites


def suite_gallery(prog, raw_dir, quick, page="overview", width=1920, height=1080):
    frames, warmup = (30, 5) if quick else (600, 60)
    out_csv = raw_dir / "bench-gallery-ui.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--page", page, "--width", str(width), "--height", str(height),
                     "--frames", str(frames), "--warmup", str(warmup), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=300)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-gallery-ui failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-gallery-ui wrote no samples")
    upd = [float(r["ui_update_ms"]) for r in rows]
    ren = [float(r["render_cpu_ms"]) for r in rows]
    tot = [float(r["frame_cpu_ms"]) for r in rows]
    gpu = [float(r["gpu_time_ms"]) for r in rows if "gpu_time_ms" in r and float(r["gpu_time_ms"]) >= 0.0]
    batches = max(int(r["batches"]) for r in rows)
    instances = max(int(r["instances"]) for r in rows)
    upload_bytes = max(int(r["upload_bytes"]) for r in rows)
    allocs = sum(int(r["alloc_delta"]) for r in rows)
    vram = parse_vram_info((res.stdout or "").splitlines())
    raw_rel = f"{raw_dir.name}/bench-gallery-ui.csv"
    metrics = [
        {"name": "ui_update_ms", "unit": "ms", "stats": stats(upd), "raw": raw_rel,
         "source": "bench-gallery-ui --csv: scripted hover+scroll events, style reconciliation & layout"},
        {"name": "render_cpu_ms", "unit": "ms", "stats": stats(ren), "raw": raw_rel,
         "source": "bench-gallery-ui --csv: lnv_render2d_begin + lnv_ui_draw + lnv_render2d_end"},
        {"name": "frame_cpu_ms", "unit": "ms", "stats": stats(tot), "raw": raw_rel,
         "source": "bench-gallery-ui --csv: full UI update + Render2D + GPU submit CPU time"},
        {"name": "max_frame_cpu_ms", "unit": "ms", "value": round(max(tot), 4),
         "source": "maximum frame_cpu_ms across measured frames (01-budget §2 max hitch)"},
    ]
    if gpu:
        metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu), "raw": raw_rel,
                        "source": "bench-gallery-ui --csv: RHI timestamp queries (lnv_gpu_frame_timing)"})
    else:
        metrics.append({"name": "gpu_time_ms",
                        "not_measured": "RHI timestamp queries unavailable on this device/backend"})
    metrics += [
        {"name": "batches", "unit": "count", "value": batches,
         "source": "max LnvRender2DStats::batches per frame (01-budget §2 target <= 30)"},
        {"name": "instances", "unit": "count", "value": instances, "source": "max LnvRender2DStats::instances per frame"},
        {"name": "upload_bytes_per_frame", "unit": "bytes", "value": upload_bytes,
         "source": "max LnvRender2DStats::upload_bytes per frame"},
        {"name": "steady_state_heap_allocs", "unit": "count", "value": allocs,
         "source": "LnvTrackingAllocator allocation delta across all measured frames (01-budget §2 target 0)"},
    ]
    if vram is not None:
        metrics.append({"name": "video_memory_local_mib", "unit": "MiB", "value": round(vram["local_usage_mib"], 3),
                        "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_LOCAL)"})
        if "nonlocal_usage_mib" in vram:
            metrics.append({"name": "video_memory_nonlocal_mib", "unit": "MiB",
                            "value": round(vram["nonlocal_usage_mib"], 3),
                            "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL)"})
        if "local_budget_mib" in vram:
            metrics.append({"name": "video_memory_budget_mib", "unit": "MiB",
                            "value": round(vram["local_budget_mib"], 3),
                            "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (Budget)"})
    else:
        metrics.append({"name": "video_memory_local_mib",
                        "not_measured": "DXGI QueryVideoMemoryInfo is Windows-only or not reported"})
    return [{
        "id": "B-R2D-UI",
        "subject": {"program": "bench-gallery-ui", "path": prog.path.name,
                    "arguments": ["--page", page, "--width", str(width), "--height", str(height),
                                  "--frames", str(frames), "--warmup", str(warmup)]},
        "method": (f"Gallery v1 ({page} + 24 scrollable interactive cards) on offscreen {width}x{height} RGBA8_UNORM target, "
                   f"deterministic scripted wheel scrolling & toolbar/sidebar hover sweep, {warmup} warm-up + {frames} measured frames"),
        "metrics": metrics,
    }]


def suite_list1m(prog, raw_dir, quick, rows=1000000):
    frames, warmup = (30, 5) if quick else (200, 20)
    out_csv = raw_dir / "bench-list-1m.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--rows", str(rows), "--frames", str(frames), "--warmup", str(warmup),
                     "--mode", "all", "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-list-1m failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        all_rows = list(csv.DictReader(f))
    if not all_rows:
        raise BenchError("bench-list-1m wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-list-1m.csv"
    suites = []
    for mode, label in (("fixed", "fixed-extent 28 dp"), ("variable", "variable-extent Fenwick 24..64 dp"),
                        ("tiles", "grid of tiles of at least 160 dp")):
        mrows = [r for r in all_rows if r.get("mode") == mode]
        if not mrows:
            continue
        fms = [float(r["frame_ms"]) for r in mrows]
        allocs = sum(int(r["alloc_delta"]) for r in mrows)
        live_end = int(mrows[-1]["live_bytes"])
        live_delta = live_end - int(mrows[0]["live_bytes"])
        max_realized = max(int(r["realized_children"]) for r in mrows)
        suites.append({
            "id": "B-LIST-1M",
            "subject": {"program": f"bench-list-1m ({mode})", "path": prog.path.name,
                        "arguments": ["--rows", str(rows), "--frames", str(frames), "--warmup", str(warmup),
                                      "--mode", mode]},
            "method": (f"Virtualized ListView with {rows} synthetic rows ({label}), "
                       f"{warmup} warm-up + {frames} measured frames mixing inertial wheel scrolling and "
                       f"large scrollbar-thumb jumps across the full span (1280x720 DIP)"),
            "metrics": [
                {"name": "frame_ms", "unit": "ms", "stats": stats(fms), "raw": raw_rel,
                 "source": f"bench-list-1m --csv ({mode}): lnv_ui_update + scroll step CPU time"},
                {"name": "max_frame_ms", "unit": "ms", "value": round(max(fms), 4),
                 "source": f"maximum frame_ms across {frames} measured frames ({mode})"},
                {"name": "steady_state_heap_allocs", "unit": "count", "value": allocs,
                 "source": f"LnvAllocator allocation delta across all measured frames ({mode})"},
                {"name": "live_heap_mib", "unit": "MiB", "value": round(live_end / (1024.0 * 1024.0), 4),
                 "source": f"LnvAllocator live bytes at end of measured window ({mode})"},
                {"name": "live_heap_delta_bytes", "unit": "bytes", "value": live_delta,
                 "source": f"LnvAllocator live bytes change across measured window ({mode})"},
                {"name": "max_realized_rows", "unit": "count", "value": max_realized,
                 "source": f"maximum lnv_node_child_count(ListView) during scrolling ({mode})"},
            ],
        })
    return suites


def suite_layout_parse(prog, raw_dir, quick, lines=10000, nodes=1000):
    rounds, warmup = (3, 1) if quick else (15, 3)
    out_csv = raw_dir / "bench-layout-parse.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--lines", str(lines), "--nodes", str(nodes),
                     "--rounds", str(rounds), "--warmup", str(warmup), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-layout-parse failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        all_rows = list(csv.DictReader(f))
    if not all_rows:
        raise BenchError("bench-layout-parse wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-layout-parse.csv"
    parse_ms = [float(r["elapsed_ms"]) for r in all_rows if r.get("phase") == "parse_sema"]
    inst_ms = [float(r["elapsed_ms"]) for r in all_rows if r.get("phase") == "lnvlb_instantiate"]
    parse_bytes = int(next((r["input_bytes"] for r in all_rows if r.get("phase") == "parse_sema"), 0))
    bin_bytes = int(next((r["input_bytes"] for r in all_rows if r.get("phase") == "lnvlb_instantiate"), 0))
    metrics = []
    if parse_ms:
        metrics.append({"name": "parse_sema_10k_lines_ms", "unit": "ms", "stats": stats(parse_ms), "raw": raw_rel,
                        "source": f"bench-layout-parse --csv (parse_sema, {lines} lines, {parse_bytes} B)"})
    if inst_ms:
        metrics.append({"name": "lnvlb_instantiate_1000_nodes_ms", "unit": "ms", "stats": stats(inst_ms), "raw": raw_rel,
                        "source": f"bench-layout-parse --csv (lnvlb_instantiate, {nodes} nodes, {bin_bytes} B)"})
    return [{
        "id": "B-LAYOUT-PARSE",
        "subject": {"program": "bench-layout-parse", "path": prog.path.name,
                    "arguments": ["--lines", str(lines), "--nodes", str(nodes),
                                  "--rounds", str(rounds), "--warmup", str(warmup)]},
        "method": (f"Single-threaded Layout v1 parse+semantic analysis ({lines} lines .lnvl, target <= 20 ms) and "
                   f".lnvlb load+instantiation ({nodes} nodes, target <= 5 ms), {warmup} warm-up + {rounds} rounds"),
        "metrics": metrics,
    }]


def suite_audio_dsp(prog, raw_dir, quick, block_frames=512, sample_rate=48000):
    blocks, warmup = (30, 5) if quick else (400, 40)
    out_csv = raw_dir / "bench-audio-dsp.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--blocks", str(blocks), "--warmup", str(warmup),
                     "--block-frames", str(block_frames), "--rate", str(sample_rate), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-audio-dsp failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        all_rows = list(csv.DictReader(f))
    if not all_rows:
        raise BenchError("bench-audio-dsp wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-audio-dsp.csv"
    block_us = [float(r["block_us"]) for r in all_rows]
    cpu_pct = [float(r["cpu_pct"]) for r in all_rows]
    fft_us = [float(r["fft_us"]) for r in all_rows]
    rt_allocs = sum(int(r["rt_allocs"]) for r in all_rows)
    return [{
        "id": "B-AUDIO-DSP",
        "subject": {"program": "bench-audio-dsp", "path": prog.path.name,
                    "arguments": ["--blocks", str(blocks), "--warmup", str(warmup),
                                  "--block-frames", str(block_frames), "--rate", str(sample_rate)]},
        "method": (f"Offline deterministic audio DSP callback ({block_frames} frames @ {sample_rate} Hz stereo F32): "
                   f"10-band cascaded biquad EQ + Signalsmith Stretch (1.25x/+2st) + lookahead limiter + "
                   f"2048-pt Hann FFT tap, {warmup} warm-up + {blocks} measured blocks with counting LnvAllocator"),
        "metrics": [
            {"name": "callback_cpu_pct", "unit": "%", "stats": stats(cpu_pct), "raw": raw_rel,
             "source": "bench-audio-dsp --csv: offline RT render wall time / audio block duration * 100"},
            {"name": "callback_block_us", "unit": "us", "stats": stats(block_us), "raw": raw_rel,
             "source": "bench-audio-dsp --csv: lnv_audio_output_render_offline per-block CPU time"},
            {"name": "fft_read_us", "unit": "us", "stats": stats(fft_us), "raw": raw_rel,
             "source": "bench-audio-dsp --csv: lnv_audio_tap_read_spectrum (2048-pt Hann + A-weighting)"},
            {"name": "rt_callback_heap_allocs", "unit": "count", "value": rt_allocs,
             "source": "counting LnvAllocator alloc+realloc delta during lnv_audio_output_render_offline (LnvAllocator only; see audio.rt_probe for global operator new/delete)"},
        ],
    }]


def detect_env_interference(samples):
    """Detect environmental load interference / throttling in an ordered time-series of samples.

    Flags two conditions (requires >= 20 samples and non-near-zero baseline > 0.05):
      1. First-half vs second-half median differs by > 20%.
      2. A step change at any split point k (both sides >= max(10, n//10)) where the
         prefix and suffix medians differ by > 35%.
    Returns a human-readable warning string prefixed with 'ENV WARNING: ', or None if clean.
    """
    n = len(samples)
    if n < 20:
        return None
    half = n // 2
    m1 = statistics.median(samples[:half])
    m2 = statistics.median(samples[half:])
    reasons = []
    lo_half = min(m1, m2)
    if lo_half > 0.05:
        rel_half = abs(m2 - m1) / lo_half
        if rel_half > 0.20:
            reasons.append(f"half-split median drift {rel_half * 100.0:.1f}% ({m1:.3f} -> {m2:.3f})")

    min_seg = max(10, n // 10)
    best_rel = 0.0
    best_info = None
    for k in range(min_seg, n - min_seg + 1):
        mp = statistics.median(samples[:k])
        ms = statistics.median(samples[k:])
        lo = min(mp, ms)
        if lo > 0.05:
            rel = abs(ms - mp) / lo
            if rel > best_rel:
                best_rel = rel
                best_info = (k, mp, ms, rel)
    if best_info is not None and best_rel > 0.35:
        k, mp, ms, rel = best_info
        reasons.append(f"step change at sample {k}/{n} ({mp:.3f} -> {ms:.3f}, {rel * 100.0:.1f}%)")

    if not reasons:
        return None
    return "ENV WARNING: possible background load or throttling (" + "; ".join(reasons) + ")"


def suite_lsp_inc(prog, raw_dir, quick, lines=10000):
    edits, warmup = (10, 2) if quick else (200, 10)
    out_csv = raw_dir / "bench-lsp-inc.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--lines", str(lines), "--warmup", str(warmup), "--edits", str(edits), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-lsp-inc failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-lsp-inc wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-lsp-inc.csv"
    edit_ms = [float(r["edit_ms"]) for r in rows]
    open_ms = float(rows[0]["open_ms"])
    reused_green = int(rows[-1]["reused_green_nodes"])
    min_reused_green = min(int(r["reused_green_nodes"]) for r in rows)
    reused_tokens = int(rows[-1]["reused_tokens"])
    edit_st = stats(edit_ms)
    env_warn = detect_env_interference(edit_ms)
    p95_pass = edit_st["p95"] <= 20.0
    p99_over = edit_st["p99"] > 20.0
    verdict = (
        f"PASS (P95={edit_st['p95']:.3f} ms <= 20.0 ms)"
        if p95_pass else
        f"FAIL (P95={edit_st['p95']:.3f} ms > 20.0 ms)"
    )
    p99_note = (
        f"P99={edit_st['p99']:.3f} ms exceeds 20.0 ms target"
        if p99_over else
        f"P99={edit_st['p99']:.3f} ms <= 20.0 ms target"
    )
    verdict_note = f"criterion: P95 <= 20.0 ms -> {verdict}; {p99_note}"
    if env_warn:
        verdict_note = f"{verdict_note}; {env_warn}"
    return [{
        "id": "B-LSP-INC",
        "subject": {"program": "bench-lsp-inc", "path": prog.path.name,
                    "arguments": ["--lines", str(lines), "--warmup", str(warmup), "--edits", str(edits)]},
        "method": (f"lnvl-ls incremental single-character textDocument/didChange edits in a {lines}-line .lnvl document "
                   f"(Release acceptance criterion: P95 <= 20.0 ms; {verdict}; {p99_note}), measuring full parse + "
                   f"semantic analysis + publishDiagnostics emission; {warmup} warm-up + {edits} measured edits"),
        "metrics": [
            {"name": "incremental_diag_ms", "unit": "ms", "stats": edit_st, "raw": raw_rel,
             "source": f"bench-lsp-inc --csv: didChange -> publishDiagnostics ({lines} lines, P95 target <= 20.0 ms)",
             "note": verdict_note},
            {"name": "target_p95_20ms_pass", "unit": "bool", "value": 1 if p95_pass else 0,
             "source": "explicit verdict: 1 = PASS (incremental_diag_ms P95 <= 20.0 ms), 0 = FAIL",
             "note": verdict_note},
            {"name": "initial_open_diag_ms", "unit": "ms", "value": round(open_ms, 4),
             "source": f"bench-lsp-inc --csv: initial full textDocument/didOpen ({lines} lines)"},
            {"name": "min_reused_green_nodes", "unit": "count", "value": min_reused_green,
             "source": "minimum LnvlIncrementalStats::cst_reused_green_nodes across all measured edits (must stay > 0)"},
            {"name": "last_edit_reused_green_nodes", "unit": "count", "value": reused_green,
             "source": "LnvlIncrementalStats::cst_reused_green_nodes on last incremental edit"},
            {"name": "last_edit_reused_tokens", "unit": "count", "value": reused_tokens,
             "source": "LnvlIncrementalStats::lex_reused_prefix_tokens + lex_reused_suffix_tokens on last incremental edit"},
        ],
    }]


def suite_g2d_rhythm(prog, raw_dir, quick, width=1280, height=720):
    frames, warmup = (60, 10) if quick else (1200, 60)
    out_csv = raw_dir / "bench-g2d-rhythm.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--width", str(width), "--height", str(height),
                     "--frames", str(frames), "--warmup", str(warmup), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=300)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-g2d-rhythm failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-g2d-rhythm wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-g2d-rhythm.csv"
    sim_ms = [float(r["sim_ms"]) for r in rows]
    ren_ms = [float(r["render_cpu_ms"]) for r in rows]
    tot_ms = [float(r["frame_cpu_ms"]) for r in rows]
    gpu_ms = [float(r["gpu_time_ms"]) for r in rows if "gpu_time_ms" in r and float(r["gpu_time_ms"]) >= 0.0]
    batches = max(int(r["batches"]) for r in rows)
    instances = max(int(r["instances"]) for r in rows)
    allocs = sum(int(r["alloc_delta"]) for r in rows)
    sorted_tot = sorted(tot_ms)
    top1 = max(1, len(sorted_tot) // 100)
    mean_slow1 = sum(sorted_tot[-top1:]) / top1
    fps_1pct_low = round(1000.0 / mean_slow1, 2) if mean_slow1 > 0.0 else 0.0
    tot_warn = detect_env_interference(tot_ms)
    frame_cpu_metric = {
        "name": "frame_cpu_ms", "unit": "ms", "stats": stats(tot_ms), "raw": raw_rel,
        "source": "bench-g2d-rhythm --csv: 240 Hz fixed-step sim + Game2D sprite/particle draw + Render2D/GPU submit",
    }
    if tot_warn:
        frame_cpu_metric["note"] = tot_warn
    metrics = [
        frame_cpu_metric,
        {"name": "fps_1pct_low", "unit": "fps", "value": fps_1pct_low,
         "source": "1000 / mean(slowest 1% frame_cpu_ms) across measured offscreen frames"},
        {"name": "sim_ms", "unit": "ms", "stats": stats(sim_ms), "raw": raw_rel,
         "source": "bench-g2d-rhythm --csv: lnv_g2d_loop_advance (240 Hz fixed step + 4 particle emitters)"},
        {"name": "render_cpu_ms", "unit": "ms", "stats": stats(ren_ms), "raw": raw_rel,
         "source": "bench-g2d-rhythm --csv: lnv_g2d_draw_sprites + lnv_g2d_emitter_draw + lnv_render2d_end"},
    ]
    if gpu_ms:
        metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu_ms), "raw": raw_rel,
                        "source": "bench-g2d-rhythm --csv: RHI timestamp queries (lnv_gpu_frame_timing)"})
    else:
        metrics.append({"name": "gpu_time_ms",
                        "not_measured": "RHI timestamp queries unavailable on this device/backend"})
    metrics += [
        {"name": "batches", "unit": "count", "value": batches,
         "source": "max LnvRender2DStats::batches per frame"},
        {"name": "instances", "unit": "count", "value": instances,
         "source": "max LnvRender2DStats::instances per frame"},
        {"name": "steady_state_heap_allocs", "unit": "count", "value": allocs,
         "source": "LnvTrackingAllocator alloc+realloc delta across all measured frames (target 0)"},
        {"name": "real_240hz_display_present_ms",
         "not_measured": "requires physical 240 Hz display + PresentMon manual validation (phase4-taskbook T4-VAL-02)"},
    ]
    return [{
        "id": "B-G2D-RHYTHM",
        "subject": {"program": "bench-g2d-rhythm", "path": prog.path.name,
                    "arguments": ["--width", str(width), "--height", str(height),
                                  "--frames", str(frames), "--warmup", str(warmup)]},
        "method": (f"Simulated 240 Hz high-density 4-lane rhythm scene (64 simultaneous tap/hold notes, 4 receptors, "
                   f"4 CPU particle emitters @ ~13.3 bursts/s) on offscreen {width}x{height} RGBA8_UNORM target, "
                   f"{warmup} warm-up + {frames} measured frames"),
        "metrics": metrics,
    }]


def suite_media_video(prog, raw_dir, quick):
    rounds, seeks = (3, 10) if quick else (20, 100)
    out_csv = raw_dir / "bench-media-video.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    args = prog.args("--rounds", str(rounds), "--seeks", str(seeks), "--csv", str(out_csv))
    res = subprocess.run(args, capture_output=True, text=True, timeout=300)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-media-video failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-media-video wrote no samples")
    raw_rel = f"{raw_dir.name}/bench-media-video.csv"
    ff_ms = [float(r["value_ms"]) for r in rows if r.get("phase") == "first_frame"]
    seek_ms = [float(r["value_ms"]) for r in rows if r.get("phase") == "exact_seek"]
    seek_err = [float(r["extra_ms"]) for r in rows if r.get("phase") == "exact_seek"]
    sync_ms = [float(r["value_ms"]) for r in rows if r.get("phase") == "av_sync"]
    metrics = []
    if ff_ms:
        ff_m = {"name": "first_frame_ms", "unit": "ms", "stats": stats(ff_ms), "raw": raw_rel,
                "source": "bench-media-video --csv: open AV1 fixture -> LnvMediaPlayer decode+upload -> Render2D draw"}
        ff_warn = detect_env_interference(ff_ms)
        if ff_warn:
            ff_m["note"] = ff_warn
        metrics.append(ff_m)
    if seek_ms:
        sk_m = {"name": "exact_seek_ms", "unit": "ms", "stats": stats(seek_ms), "raw": raw_rel,
                "source": f"bench-media-video --csv: {seeks} deterministic EXACT seeks across GOP=15 AV1 MP4"}
        sk_warn = detect_env_interference(seek_ms)
        if sk_warn:
            sk_m["note"] = sk_warn
        metrics.append(sk_m)
        metrics.append({"name": "exact_seek_max_pts_error_ms", "unit": "ms", "value": round(max(seek_err), 4),
                        "source": "max |landed_pts - target_pts| across EXACT seeks (target <= 33.34 ms / 1 frame)"})
    if sync_ms:
        metrics.append({"name": "av_sync_deterministic_residual_ms", "unit": "ms", "stats": stats(sync_ms), "raw": raw_rel,
                        "source": "bench-media-video --csv: deterministic manual-clock alignment logic check (|LnvMediaPosition::av_sync_error_ns|; near-zero by construction, not real hardware A/V sync)"})
    metrics.append({"name": "hw_1080p60_h264_1h_sync_p99_ms",
                    "not_measured": "requires 1h physical hardware decode validation (manual, phase4-taskbook T4-MED-02)"})
    return [{
        "id": "B-MEDIA-VIDEO",
        "subject": {"program": "bench-media-video", "path": prog.path.name,
                    "arguments": ["--rounds", str(rounds), "--seeks", str(seeks)]},
        "method": (f"Local royalty-free synthetic AV1 fixtures (av1_bt709_8bit_gop15.ivf & av1_bt601_8bit_gop15.mp4, "
                   f"built-in dav1d 1.5.5 + Render2D YUV shader): {rounds} first-frame opens, {seeks} random EXACT seeks, "
                   f"and deterministic manual-clock alignment logic check (real 1h hardware A/V sync is manual)"),
        "metrics": metrics,
    }]


# ==== Report ====================================================================================

RENDER3D_METHODS = {
    "model": ("B-R3D-MODEL", "Viewport3D as large as the picture in a UI with some panels: 100 rings of 5,000 triangles in 5 PBR materials, "
              "a sky as light, a sun with one shadow cascade of 2048 pixels, tone mapping, 4 samples; the camera turns in every frame"),
    "voxel": ("B-R3D-VOXEL", "fixed landscape of 16 x 16 chunks of 16 x 16 columns up to 128 blocks high, one mesh per chunk with the faces "
              "that touch the air, one 64 x 64 texture, a sun with two shadow cascades of 2048 pixels, sky, fog and FXAA drawn with Render3D, "
              "and a HUD drawn with Render2D; the camera flies along one side. Nothing is loaded or built while it runs"),
}


def suite_render3d(prog, raw_dir, quick, scene, width=2560, height=1440, backend=None):
    suite_id, scene_text = RENDER3D_METHODS[scene]
    frames, warmup, seconds = (20, 5, 2) if quick else (2000, 60, 8)
    out_csv = raw_dir / f"bench-render3d-{scene}.csv"
    out_csv.parent.mkdir(parents=True, exist_ok=True)
    shown = ["--scene", scene, "--width", str(width), "--height", str(height), "--frames", str(frames), "--warmup", str(warmup),
             "--seconds", str(seconds)] + (["--backend", backend] if backend else [])
    res = subprocess.run(prog.args(*shown, "--csv", str(out_csv)), capture_output=True, text=True, timeout=60)
    if res.returncode != 0 or not out_csv.exists():
        raise BenchError(f"bench-render3d failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
    with open(out_csv, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise BenchError("bench-render3d wrote no samples")
    raw_rel = f"{raw_dir.name}/{out_csv.name}"
    frame_ms = [float(r["frame_ms"]) for r in rows]
    gpu_ms = [float(r["gpu_ms"]) for r in rows if float(r["gpu_ms"]) >= 0.0]
    frame_metric = {"name": "frame_ms", "unit": "ms", "stats": stats(frame_ms), "raw": raw_rel,
                    "source": "bench-render3d --csv: from the end of one frame to the end of the next, two on their way, no screen to wait for"}
    warning = detect_env_interference(frame_ms)
    if warning:
        frame_metric["note"] = warning
    metrics = [frame_metric,
               {"name": "cpu_ms", "unit": "ms", "stats": stats([float(r["cpu_ms"]) for r in rows]), "raw": raw_rel,
                "source": "bench-render3d --csv: recording and handing over one frame, without waiting for the GPU"}]
    if gpu_ms:
        metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu_ms), "raw": raw_rel,
                        "source": "bench-render3d --csv: RHI timestamp queries (lnv_gpu_frame_timing)"})
    else:
        metrics.append({"name": "gpu_time_ms", "not_measured": "RHI timestamp queries unavailable on this device/backend"})
    for name, column, what in (("draw_calls", "draw_calls", "of the picture"), ("shadow_draw_calls", "shadow_draw_calls", "of the shadow maps"),
                               ("triangles", "triangles", "of the picture, without those of the shadow maps")):
        metrics.append({"name": name, "unit": "count", "value": max(int(r[column]) for r in rows),
                        "source": f"max LnvR3dStats::{column} per frame, {what}"})
    metrics.append({"name": "steady_state_heap_allocs", "unit": "count", "value": sum(int(r["alloc_delta"]) for r in rows),
                    "source": "LnvTrackingAllocator allocations in all measured frames (01-budget section 5: 0)"})
    vram = parse_vram_info((res.stdout or "").splitlines())
    if vram is not None:
        metrics.append({"name": "video_memory_local_mib", "unit": "MiB", "value": round(vram["local_usage_mib"], 3),
                        "source": "DXGI IDXGIAdapter3::QueryVideoMemoryInfo (DXGI_MEMORY_SEGMENT_GROUP_LOCAL), no swap chain"})
    else:
        metrics.append({"name": "video_memory_local_mib", "not_measured": "DXGI QueryVideoMemoryInfo is Windows-only or not reported"})
    if scene == "voxel":
        metrics.append({"name": "chunk_update_ms", "not_measured": "the landscape is fixed; building and loading chunks is the game's own"})
    return [{"id": suite_id,
             "subject": {"program": f"bench-render3d ({scene})", "path": prog.path.name, "arguments": shown},
             "method": f"offscreen {width}x{height} RGBA8_UNORM target: {scene_text}. {warmup} warm-up frames, then {len(rows)} measured ones "
                       f"(at most {frames} or {seconds} s)",
             "metrics": metrics}]


FRAME_PARTS_SCENES = {
    "home": "first page of the gallery with 30 more cards, scrolling",
    "table": "TableView of 10,000 rows and 6 columns, scrolling",
    "icons": "200 icons of 24 DIP that scroll below a GlassView with five buttons",
    "video": "NV12 pictures of 1920x1080 that are in textures already, shown by a VideoView, with a bar of controls above them",
    "view3d": "Viewport3D with 36 rings of 4,608 triangles, one light with shadows and a camera that goes round, beside a column of text",
}


def suite_frame_parts(prog, raw_dir, quick, width=2560, height=1440, backend=None):
    seconds = 0.2 if quick else 6
    shown = ["--width", str(width), "--height", str(height), "--scale", "1.5", "--seconds", str(seconds)] + (["--backend", backend] if backend else [])
    raw_dir.mkdir(parents=True, exist_ok=True)

    def run(name, *more):
        out_csv = raw_dir / f"bench-frame-parts{name}.csv"
        res = subprocess.run(prog.args(*shown, *more, "--csv", str(out_csv)), capture_output=True, text=True, timeout=120)
        if res.returncode != 0 or not out_csv.exists():
            raise BenchError(f"bench-frame-parts failed (exit {res.returncode}): {res.stdout[-300:]} {res.stderr[-300:]}")
        with open(out_csv, newline="", encoding="utf-8") as f:
            return f"{raw_dir.name}/{out_csv.name}", list(csv.DictReader(f))

    raw, rows = run("")
    raw_stall, stall_rows = run("-stall", "--stall", "50")
    suites = []
    for scene, text in FRAME_PARTS_SCENES.items():
        mine = [r for r in rows if r["scene"] == scene]
        stalls = [float(r["gap_ms"]) for r in stall_rows if r["scene"] == scene and r["stalled"] == "1"]
        if not mine:
            raise BenchError(f"bench-frame-parts wrote no samples of {scene}")

        def metric(name, columns, what):
            return {"name": name, "unit": "ms", "stats": stats([sum(float(r[c]) for c in columns) for r in mine]), "raw": raw,
                    "source": f"bench-frame-parts --csv: {what}"}

        metrics = [metric("ui_ms", ["ui_ms"], "event, changes of the application, lnv_ui_begin_frame and lnv_ui_update"),
                   metric("record_ms", ["record_ms"], "lnv_ui_draw; with a Viewport3D also recording and submitting its picture"),
                   metric("translate_ms", ["translate_ms"], "lnv_render2d_end"),
                   metric("submit_ms", ["submit_ms"], "lnv_gpu_submit and lnv_gpu_end_frame"),
                   metric("translate_submit_ms", ["translate_ms", "submit_ms"], "what a render thread would take off the UI thread"),
                   metric("cpu_ms", ["ui_ms", "record_ms", "translate_ms", "submit_ms"], "all four parts")]
        gpu = [float(r["gpu_ms"]) for r in mine if float(r["gpu_ms"]) >= 0.0]
        if gpu:
            metrics.append({"name": "gpu_time_ms", "unit": "ms", "stats": stats(gpu), "raw": raw,
                            "source": "bench-frame-parts --csv: RHI timestamp queries (lnv_gpu_frame_timing)"})
        else:
            metrics.append({"name": "gpu_time_ms", "not_measured": "RHI timestamp queries unavailable on this device/backend"})
        metrics.append({"name": "render_targets", "unit": "count", "value": max(int(r["targets"]) for r in mine),
                        "source": "1 + LnvRender2DStats::layers + ::filter_passes, max per frame; without the passes of a Viewport3D"})
        metrics.append({"name": "layer_textures_mib", "unit": "MiB", "value": max(float(r["layer_mb"]) for r in mine),
                        "source": "temporary textures of Render2D used in a frame, max per frame"})
        if stalls:
            metrics.append({"name": "gap_after_stall_ms", "unit": "ms", "stats": stats(stalls), "raw": raw_stall,
                            "source": "bench-frame-parts --stall 50 --csv: between two frames handed over, with 50 ms of sleep on the UI thread in between"})
        else:
            metrics.append({"name": "gap_after_stall_ms", "not_measured": "the run was too short for a stall"})
        metrics.append({"name": "display_wait_ms", "not_measured": "offscreen: there is nothing to present (bench-frame-parts --window measures it)"})
        suites.append({"id": f"B-FRAME-PARTS-{scene.upper()}",
                       "subject": {"program": f"bench-frame-parts ({scene})", "path": prog.path.name, "arguments": shown},
                       "method": f"offscreen {width}x{height} RGBA8_UNORM target at 1.5: {text}. A frame is started every 1/144 s, in the order of "
                                 f"LnvApp; 90 warm-up frames, then {len(mine)} measured ones",
                       "metrics": metrics})
    return suites


def device_slug(env):
    gpus = env["hardware"].get("gpus", {}).get("value") or []
    real = [g for g in gpus if not re.search(r"virtual|mumu|todesk|gameviewer|basic render", g, re.I)]
    name = (real or gpus or [platform.machine()])[0].split(" (driver")[0]
    return re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")[:40] or "unknown"


def render_md(report):
    lines = [f"# Benchmark report {report['created_utc']}", "",
             "Generated by `tools/bench/bench.py`; do not edit. Not measured items say why (02-benchmark-spec §5).", ""]
    if report["generator"].get("quick"):
        lines += ["**Quick run (shortened durations): not valid for comparisons.**", ""]
    for group, fields in report["environment"].items():
        lines += [f"## Environment: {group}", "", "| Item | Value | Source |", "|---|---|---|"]
        for k, f in fields.items():
            v = f.get("value", f"not measured: {f.get('not_measured')}")
            if isinstance(v, list):
                v = "<br>".join(str(x) for x in v)
            lines.append(f"| {k} | {v} | {f.get('source', '')} |")
        lines.append("")
    for s in report["suites"]:
        lines += [f"## {s['id']}: {s['subject']['program']}", ""]
        if s.get("method"):
            lines += [s["method"], ""]
        env_warnings = []
        for m in s["metrics"]:
            note = m.get("note", "")
            if "ENV WARNING:" in note and note not in env_warnings:
                env_warnings.append(f"`{m['name']}`: {note[note.index('ENV WARNING:'):]}")
        for w in env_warnings:
            lines += [f"> **Environment interference warning:** {w}", ""]
        lines += ["| Metric | Unit | Value / P50 | P95 | P99 | min | max | n | Source |", "|---|---|---|---|---|---|---|---|---|"]
        for m in s["metrics"]:
            if "not_measured" in m:
                lines.append(f"| {m['name']} | | not measured: {m['not_measured']} | | | | | | |")
            elif "stats" in m:
                st = m["stats"]
                src_col = f"{m['source']} ({m['note']})" if m.get("note") else m["source"]
                lines.append(f"| {m['name']} | {m['unit']} | {st['p50']:.3f} (95% CI {st['p50_ci95'][0]:.3f}–{st['p50_ci95'][1]:.3f}) | "
                             f"{st['p95']:.3f} | {st['p99']:.3f} | {st['min']:.3f} | {st['max']:.3f} | {st['n']} | {src_col} |")
            else:
                src_col = f"{m['source']} ({m['note']})" if m.get("note") else m["source"]
                lines.append(f"| {m['name']} | {m['unit']} | {m['value']} | | | | | | {src_col} |")
        lines.append("")
    return "\n".join(lines) + "\n"


def validate(report):
    """Validate against the schema; returns a note when jsonschema is not installed."""
    try:
        import jsonschema
    except ImportError:
        return "jsonschema is not installed: the report was not validated"
    jsonschema.validate(report, json.loads(SCHEMA.read_text(encoding="utf-8")))
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--build-dir", type=pathlib.Path)
    ap.add_argument("--out", type=pathlib.Path)
    ap.add_argument("--sanitize-report", nargs="+", type=pathlib.Path,
                    help="anonymize virtual display adapters in existing report JSON file(s) and re-render .md")
    ap.add_argument("--suites", default="size,start,mem,frames",
                    help="size,start,mem (with idle),frames,render2d,gallery,list1m,layoutparse,audiodsp,lspinc,g2drhythm,mediavideo,r3dmodel,r3dvoxel,frameparts")
    ap.add_argument("--quick", action="store_true", help="short durations (self-test only)")
    ap.add_argument("--software", action="store_true", help="WARP/lavapipe instead of the hardware GPU")
    ap.add_argument("--presentmon", type=pathlib.Path)
    ap.add_argument("--hello-quad", type=pathlib.Path, help="override the program path (self-test)")
    ap.add_argument("--baseline", type=pathlib.Path, help="override the baseline path (self-test); 'none' to skip")
    ap.add_argument("--bench-render2d", type=pathlib.Path, help="override bench-render2d path (self-test)")
    ap.add_argument("--bench-gallery-ui", type=pathlib.Path, help="override bench-gallery-ui path (self-test)")
    ap.add_argument("--bench-list-1m", type=pathlib.Path, help="override bench-list-1m path (self-test)")
    ap.add_argument("--bench-layout-parse", type=pathlib.Path, help="override bench-layout-parse path (self-test)")
    ap.add_argument("--bench-audio-dsp", type=pathlib.Path, help="override bench-audio-dsp path (self-test)")
    ap.add_argument("--bench-lsp-inc", type=pathlib.Path, help="override bench-lsp-inc path (self-test)")
    ap.add_argument("--bench-g2d-rhythm", type=pathlib.Path, help="override bench-g2d-rhythm path (self-test)")
    ap.add_argument("--bench-media-video", type=pathlib.Path, help="override bench-media-video path (self-test)")
    ap.add_argument("--bench-render3d", type=pathlib.Path, help="override bench-render3d path (self-test)")
    ap.add_argument("--bench-frame-parts", type=pathlib.Path, help="override bench-frame-parts path (self-test)")
    ap.add_argument("--render3d-width", type=int, default=2560, help="target width of r3dmodel, r3dvoxel and frameparts in px (default 2560)")
    ap.add_argument("--render3d-height", type=int, default=1440, help="target height of r3dmodel, r3dvoxel and frameparts in px (default 1440)")
    ap.add_argument("--render3d-backend", choices=("d3d11", "d3d12", "vulkan", "metal", "gles3"),
                    help="backend of r3dmodel, r3dvoxel and frameparts (default: the platform's)")
    ap.add_argument("--quiet-file", type=pathlib.Path, default=os.environ.get("LNV_BENCH_QUIET_FILE"),
                    help="measure nothing while this file exists: somebody is using the computer (default: $LNV_BENCH_QUIET_FILE)")
    ap.add_argument("--list1m-rows", type=int, default=1000000, help="row count for list1m suite (default 1000000)")
    ap.add_argument("--gallery-page", default="overview", help="Gallery page slug for gallery suite (default overview)")
    ap.add_argument("--gallery-width", type=int, default=1920, help="Gallery target width in px (default 1920)")
    ap.add_argument("--gallery-height", type=int, default=1080, help="Gallery target height in px (default 1080)")
    ap.add_argument("--gradients", type=int, default=16, help="distinct gradients for render2d suite (default 16)")
    ap.add_argument("--start-runs", type=int, default=30, help="measured warm starts in B-START (default 30)")
    ap.add_argument("--keep-process-names", action="store_true",
                    help="report every background process by name (local investigation only; do not commit)")
    a = ap.parse_args(argv)
    if a.sanitize_report:
        for jp in a.sanitize_report:
            report = json.loads(jp.read_text(encoding="utf-8"))
            sanitize_report_adapters(report)
            note = validate(report)
            jp.write_text(json.dumps(report, indent=1, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
            md_path = jp.with_suffix(".md")
            md_path.write_text(render_md(report), encoding="utf-8", newline="\n")
            print(f"bench: sanitized {jp} and {md_path}" + (f" ({note})" if note else " (valid against the schema)"))
        return 0
    if a.quiet_file and pathlib.Path(a.quiet_file).exists():
        print("bench: nothing measured: the quiet file is there, somebody is using this computer", file=sys.stderr)
        return 3
    if a.build_dir is None or a.out is None:
        ap.error("--build-dir and --out are required unless --sanitize-report is given")
    build = a.build_dir.resolve()
    extra = ["--software"] if a.software else []
    VALID_SUITES = {
        "size", "start", "mem", "frames", "render2d", "gallery",
        "list1m", "layoutparse", "audiodsp", "lspinc", "g2drhythm", "mediavideo",
        "r3dmodel", "r3dvoxel", "frameparts",
    }
    chosen = {s.strip() for s in a.suites.split(",") if s.strip()}
    unknown_suites = sorted(chosen - VALID_SUITES)
    if not chosen or unknown_suites:
        print(
            f"bench: unknown or empty --suites: {', '.join(unknown_suites) or '(empty)'} "
            f"(valid: {', '.join(sorted(VALID_SUITES))})",
            file=sys.stderr,
        )
        return 2
    # Only the memory of a running program is asked for through psutil; the other suites go without the list of what else was running.
    try:
        import psutil
    except ImportError:
        psutil = None
    if psutil is None and "mem" in chosen:
        print("bench: the suite mem needs psutil (python -m pip install psutil)", file=sys.stderr)
        return 1
    need_hq = bool(chosen & {"size", "start", "mem", "frames"})
    programs = []
    hq = None
    if need_hq:
        hq_path = a.hello_quad or build / "examples" / f"hello-quad{EXE}"
        if not pathlib.Path(hq_path).exists():
            print(f"bench: {hq_path} not found (build the examples)", file=sys.stderr)
            return 1
        hq = Program("hello-quad", pathlib.Path(hq_path), r"^hello-quad: .*\d+ frames", extra)
        programs.append(hq)
        default_base_name = "baseline-d3d11" if os.name == "nt" else "baseline-linux"
        base_path = a.baseline if a.baseline is not None else build / "benchmarks" / f"{default_base_name}{EXE}"
        if str(base_path) != "none" and pathlib.Path(base_path).exists():
            base_prog_name = pathlib.Path(base_path).stem
            if base_prog_name not in ("baseline-d3d11", "baseline-linux"):
                base_prog_name = default_base_name
            programs.append(Program(base_prog_name, pathlib.Path(base_path), r"^baseline: first frame presented", extra))
    r2d_prog = None
    if "render2d" in chosen:
        r2d_path = a.bench_render2d or build / "benchmarks" / f"bench-render2d{EXE}"
        if not pathlib.Path(r2d_path).exists():
            print(f"bench: {r2d_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        r2d_prog = Program("bench-render2d", pathlib.Path(r2d_path), r"^bench-render2d:", extra)
    gal_prog = None
    if "gallery" in chosen:
        gal_path = a.bench_gallery_ui or build / "benchmarks" / f"bench-gallery-ui{EXE}"
        if not pathlib.Path(gal_path).exists():
            print(f"bench: {gal_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        gal_prog = Program("bench-gallery-ui", pathlib.Path(gal_path), r"^bench-gallery-ui:", extra)
    list1m_prog = None
    if "list1m" in chosen:
        l1m_path = a.bench_list_1m or build / "benchmarks" / f"bench-list-1m{EXE}"
        if not pathlib.Path(l1m_path).exists():
            print(f"bench: {l1m_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        list1m_prog = Program("bench-list-1m", pathlib.Path(l1m_path), r"^bench-list-1m:", [])
    layout_prog = None
    if "layoutparse" in chosen:
        lp_path = a.bench_layout_parse or build / "benchmarks" / f"bench-layout-parse{EXE}"
        if not pathlib.Path(lp_path).exists():
            print(f"bench: {lp_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        layout_prog = Program("bench-layout-parse", pathlib.Path(lp_path), r"^B-LAYOUT-PARSE", [])
    audiodsp_prog = None
    if "audiodsp" in chosen:
        ad_path = a.bench_audio_dsp or build / "benchmarks" / f"bench-audio-dsp{EXE}"
        if not pathlib.Path(ad_path).exists():
            print(f"bench: {ad_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        audiodsp_prog = Program("bench-audio-dsp", pathlib.Path(ad_path), r"^B-AUDIO-DSP", [])
    lspinc_prog = None
    if "lspinc" in chosen:
        li_path = a.bench_lsp_inc or build / "benchmarks" / f"bench-lsp-inc{EXE}"
        if not pathlib.Path(li_path).exists():
            print(f"bench: {li_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        lspinc_prog = Program("bench-lsp-inc", pathlib.Path(li_path), r"^B-LSP-INC", [])
    g2d_prog = None
    if "g2drhythm" in chosen:
        g2_path = a.bench_g2d_rhythm or build / "benchmarks" / f"bench-g2d-rhythm{EXE}"
        if not pathlib.Path(g2_path).exists():
            print(f"bench: {g2_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        g2d_prog = Program("bench-g2d-rhythm", pathlib.Path(g2_path), r"^B-G2D-RHYTHM", extra)
    mvid_prog = None
    if "mediavideo" in chosen:
        mv_path = a.bench_media_video or build / "benchmarks" / f"bench-media-video{EXE}"
        if not pathlib.Path(mv_path).exists():
            print(f"bench: {mv_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        mvid_prog = Program("bench-media-video", pathlib.Path(mv_path), r"^B-MEDIA-VIDEO", extra)
    r3d_prog = None
    if chosen & {"r3dmodel", "r3dvoxel"}:
        r3_path = a.bench_render3d or build / "benchmarks" / f"bench-render3d{EXE}"
        if not pathlib.Path(r3_path).exists():
            print(f"bench: {r3_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        r3d_prog = Program("bench-render3d", pathlib.Path(r3_path), r"^bench-render3d:", extra)
    parts_prog = None
    if "frameparts" in chosen:
        parts_path = a.bench_frame_parts or build / "benchmarks" / f"bench-frame-parts{EXE}"
        if not pathlib.Path(parts_path).exists():
            print(f"bench: {parts_path} not found (build benchmarks)", file=sys.stderr)
            return 1
        parts_prog = Program("bench-frame-parts", pathlib.Path(parts_path), r"^home: ", extra)
    try:
        env = environment(build, psutil, a.keep_process_names)
        if chosen == {"render2d"}:
            env["run"] = {"backend": val("D3D11" if os.name == "nt" else ("Metal" if sys.platform == "darwin" else "Vulkan"),
                                         "default backend of bench-render2d"),
                          "rasterizer": val("software (WARP/lavapipe)" if a.software else "hardware", "--software flag"),
                          "present_mode": nm("offscreen render target (no swapchain)"),
                          "frames_in_flight": val(2, "LnvGpuDeviceDesc default"),
                          "window": val("offscreen, 2560x1440 px (1440p)", "bench-render2d target")}
            tag = "render2d"
        elif chosen == {"gallery"}:
            env["run"] = {"backend": val("D3D11" if os.name == "nt" else ("Metal" if sys.platform == "darwin" else "Vulkan"),
                                         "default backend of bench-gallery-ui"),
                          "rasterizer": val("software (WARP/lavapipe)" if a.software else "hardware", "--software flag"),
                          "present_mode": nm("offscreen render target (no swapchain)"),
                          "frames_in_flight": val(2, "LnvGpuDeviceDesc default"),
                          "window": val(f"offscreen, {a.gallery_width}x{a.gallery_height} px", "bench-gallery-ui target")}
            tag = "gallery"
        elif chosen <= {"list1m", "layoutparse", "audiodsp"}:
            env["run"] = {"backend": nm("headless CPU Phase 3 suites (no GPU)"),
                          "rasterizer": nm("CPU-only (ListView / Layout / Offline Audio DSP)"),
                          "present_mode": nm("headless (no swapchain)"),
                          "frames_in_flight": nm("headless (no GPU)"),
                          "window": val("headless, 1280x720 DIP (ListView) / offline", "Phase 3 suite defaults")}
            tag = "list1m" if chosen == {"list1m"} else "phase3"
        elif chosen <= {"r3dmodel", "r3dvoxel"} or chosen == {"frameparts"}:
            offscreen_prog = "bench-frame-parts" if chosen == {"frameparts"} else "bench-render3d"
            default_backend = "D3D11" if os.name == "nt" else ("Metal" if sys.platform == "darwin" else "Vulkan")
            env["run"] = {"backend": val(a.render3d_backend.upper(), "--render3d-backend") if a.render3d_backend
                          else val(default_backend, f"default backend of {offscreen_prog}"),
                          "rasterizer": val("software (WARP/lavapipe)" if a.software else "hardware", "--software flag"),
                          "present_mode": nm("offscreen render target (no swapchain)"),
                          "frames_in_flight": val(2, "LnvGpuDeviceDesc default"),
                          "window": val(f"offscreen, {a.render3d_width}x{a.render3d_height} px", f"{offscreen_prog} target")}
            tag = ("frameparts" if chosen == {"frameparts"} else "render3d") + (f"-{a.render3d_backend}" if a.render3d_backend else "")
        elif chosen <= {"lspinc", "g2drhythm", "mediavideo"}:
            env["run"] = {"backend": val("D3D11" if os.name == "nt" else ("Metal" if sys.platform == "darwin" else "Vulkan"),
                                         "default offscreen backend of Phase 4 suites (B-LSP-INC is CPU-only)"),
                          "rasterizer": val("software (WARP/lavapipe)" if a.software else "hardware", "--software flag"),
                          "present_mode": nm("offscreen render target / headless LSP (no swapchain)"),
                          "frames_in_flight": val(2, "LnvGpuDeviceDesc default"),
                          "window": val("offscreen 1280x720 (B-G2D-RHYTHM) / 128x64 (B-MEDIA-VIDEO) / headless (B-LSP-INC)",
                                        "Phase 4 suite defaults")}
            tag = "phase4"
        else:
            env["run"] = {"backend": val("D3D11" if os.name == "nt" else ("Metal" if sys.platform == "darwin" else "Vulkan"),
                                         "the platform default of hello-quad (--backend not given)"),
                          "rasterizer": val("software (WARP/lavapipe)" if a.software else "hardware", "--software flag"),
                          "present_mode": val("FIFO", "LnvWindowDesc default"),
                          "frames_in_flight": val(2, "LnvGpuDeviceDesc default"),
                          "window": val("windowed, 640x480 DIP (plus offscreen suites if selected)", "benchmark suite defaults")}
            tag = "startup" if chosen == {"start"} else ("phase2" if "gallery" in chosen else "phase1")
        date = datetime.datetime.now(datetime.timezone.utc)
        commit = (env["build"]["commit"].get("value") or "nocommit")[:12]
        base = f"{date:%Y-%m-%d}-{tag}-{device_slug(env)}-{commit}"
        out = a.out.resolve()
        raw_dir = out / base
        suites = []
        vdisp = env["hardware"].get("virtual_display_adapters", {}).get("value") or []
        has_vdisp = bool(vdisp) and vdisp != ["none"]
        if "size" in chosen:
            suites += suite_size(programs, build)
        if "start" in chosen:
            suites += suite_start(programs, raw_dir, a.quick, start_runs=a.start_runs, has_virtual_adapters=has_vdisp)
        if "mem" in chosen:
            suites += suite_mem_idle(programs, raw_dir, a.quick, psutil)
        if "frames" in chosen:
            pm = a.presentmon if (a.presentmon and os.name == "nt") else None
            suites += suite_frames(hq, raw_dir, a.quick, pm)
        if "render2d" in chosen:
            suites += suite_render2d(r2d_prog, raw_dir, a.quick, gradients=a.gradients)
        if "gallery" in chosen:
            suites += suite_gallery(gal_prog, raw_dir, a.quick,
                                    page=a.gallery_page, width=a.gallery_width, height=a.gallery_height)
        if "list1m" in chosen:
            suites += suite_list1m(list1m_prog, raw_dir, a.quick, rows=a.list1m_rows)
        if "layoutparse" in chosen:
            suites += suite_layout_parse(layout_prog, raw_dir, a.quick)
        if "audiodsp" in chosen:
            suites += suite_audio_dsp(audiodsp_prog, raw_dir, a.quick)
        if "lspinc" in chosen:
            suites += suite_lsp_inc(lspinc_prog, raw_dir, a.quick)
        if "g2drhythm" in chosen:
            suites += suite_g2d_rhythm(g2d_prog, raw_dir, a.quick)
        if "mediavideo" in chosen:
            suites += suite_media_video(mvid_prog, raw_dir, a.quick)
        for scene in ("model", "voxel"):
            if f"r3d{scene}" in chosen:
                suites += suite_render3d(r3d_prog, raw_dir, a.quick, scene, a.render3d_width, a.render3d_height, a.render3d_backend)
        if "frameparts" in chosen:
            suites += suite_frame_parts(parts_prog, raw_dir, a.quick, a.render3d_width, a.render3d_height, a.render3d_backend)
        def _sanitize_cli_args(raw_args):
            path_flags = {
                "--build-dir", "--out", "--hello-quad", "--baseline", "--presentmon",
                "--bench-render2d", "--bench-gallery-ui", "--bench-list-1m",
                "--bench-layout-parse", "--bench-audio-dsp", "--bench-lsp-inc",
                "--bench-g2d-rhythm", "--bench-media-video", "--bench-render3d", "--bench-frame-parts", "--quiet-file",
            }
            sanitized = []
            redact_next = False
            for tok in raw_args:
                if redact_next:
                    name = pathlib.Path(tok).name or "<path>"
                    sanitized.append(f"<redacted>/{name}")
                    redact_next = False
                    continue
                if tok in path_flags:
                    sanitized.append(tok)
                    redact_next = True
                    continue
                matched = False
                for pf in path_flags:
                    if tok.startswith(pf + "="):
                        val_part = tok[len(pf) + 1:]
                        name = pathlib.Path(val_part).name or "<path>"
                        sanitized.append(f"{pf}=<redacted>/{name}")
                        matched = True
                        break
                if not matched:
                    sanitized.append(tok)
            return sanitized

        report = {"schema_version": 1, "generator": {"tool": "tools/bench/bench.py", "arguments": _sanitize_cli_args(list(argv or sys.argv[1:])),
                                                     "quick": a.quick},
                  "created_utc": f"{date:%Y-%m-%dT%H:%M:%SZ}", "environment": env, "suites": suites}
        note = validate(report)
    except BenchError as e:
        print(f"bench: {e}", file=sys.stderr)
        return 1
    out.mkdir(parents=True, exist_ok=True)
    (out / f"{base}.json").write_text(json.dumps(report, indent=1, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    (out / f"{base}.md").write_text(render_md(report), encoding="utf-8", newline="\n")
    print(f"bench: wrote {out / base}.json and .md" + (f" ({note})" if note else " (valid against the schema)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
