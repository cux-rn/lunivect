#!/usr/bin/env python3
"""Run a test executable built for Android on an attached device (T1-AND-01 / T7-ANDROID-01).

The root CMakeLists.txt sets this script as CMAKE_CROSSCOMPILING_EMULATOR for Android test builds,
so CTest runs every test as:

    python tools/android/adb_run.py <host executable> [arguments...]

Each invocation runs inside its own isolated per-process directory on the device:

    /data/local/tmp/lunivect/runs/<pid>-<rand>/

which holds the pushed executable, shared libraries (LNV_ANDROID_LIBS), file/directory arguments,
staging area, and relative ./golden-out directory, and is removed on exit. Two processes running
concurrently on the same device never overwrite each other's binaries, arguments, or outputs.

Read-only test assets (Golden references, media fixtures, layout demo, bundled font, image test
data) are published atomically into shared read-only paths under /data/local/tmp/lunivect/assets/
matching the compile-time paths baked into Android binaries by CMake.

Host environment read by the script (NOT forwarded to the device unless noted):
  ADB                        the adb executable (default: adb on PATH, then $ANDROID_HOME/platform-tools)
  ANDROID_SERIAL             which device, when several are attached (adb itself reads it)
  LNV_GOLDEN_REF_DIR         host Golden references -> pushed to assets/golden_ref (not forwarded)
  LNV_GOLDEN_OUT_DIR         host directory to copy the run's ./golden-out into after exit (not forwarded)
  LNV_MEDIA_FIXTURES_DIR     host Media fixtures -> pushed to assets/media_fixtures (not forwarded)
  LNV_LAYOUT_DEMO_DIR        host Layout demo -> pushed to assets/layout_demo (not forwarded)
  LNV_GOLDEN_FONT_PATH       host bundled font -> pushed to assets/fonts/IBMPlexSans-Regular.ttf (not forwarded)
  LNV_LAYOUT_TEST_FONT_PATH  host bundled font -> pushed to assets/fonts/IBMPlexSans-Regular.ttf (not forwarded)
  LNV_BENCH_FONT_PATH        host bundled font -> pushed to assets/fonts/IBMPlexSans-Regular.ttf (not forwarded)
  LNV_IMAGE_TEST_DATA        legacy Image test data -> pushed to assets/image_data (forwarded for test_image.c)
  LNV_ANDROID_LIBS           shared libraries the executable needs, separated by ';' (pushed into
                             <run_dir>/lib, LD_LIBRARY_PATH points there)

The device must run arm64-v8a code. `adb_run.py --info` prints the facts a test log should record:
model, Android version, ABIs, whether it is an emulator, and the Vulkan and GLES driver properties.

SPDX-License-Identifier: MIT
"""
import hashlib
import os
import posixpath
import secrets
import shlex
import shutil
import subprocess
import sys
import tempfile

DEVICE_DIR = "/data/local/tmp/lunivect"
ASSETS_DIR = f"{DEVICE_DIR}/assets"
ASSET_STORE_DIR = f"{ASSETS_DIR}/.store"
RUNS_DIR = f"{DEVICE_DIR}/runs"
EXIT_MARKER = b"__LNV_EXIT__="

# Fixed read-only asset directories matching Android CMake compile definitions (never forwarded).
FIXED_ASSET_DIRS = {
    "LNV_GOLDEN_REF_DIR": f"{ASSETS_DIR}/golden_ref",
    "LNV_MEDIA_FIXTURES_DIR": f"{ASSETS_DIR}/media_fixtures",
    "LNV_LAYOUT_DEMO_DIR": f"{ASSETS_DIR}/layout_demo",
}
# Fixed read-only asset files matching Android CMake compile definitions (never forwarded).
FIXED_ASSET_FILES = {
    "LNV_GOLDEN_FONT_PATH": f"{ASSETS_DIR}/fonts/IBMPlexSans-Regular.ttf",
    "LNV_LAYOUT_TEST_FONT_PATH": f"{ASSETS_DIR}/fonts/IBMPlexSans-Regular.ttf",
    "LNV_BENCH_FONT_PATH": f"{ASSETS_DIR}/fonts/IBMPlexSans-Regular.ttf",
}
# Legacy asset directory read via getenv() by untouched tests/image/test_image.c: pushed into the
# shared read-only assets tree and forwarded to the device executable.
FORWARDED_ASSET_DIRS = {
    "LNV_IMAGE_TEST_DATA": f"{ASSETS_DIR}/image_data",
}
# Relative writable Golden output directory compiled into Android binaries (resolved under run_dir).
GOLDEN_OUT_REL = "./golden-out"

TRANSLATED = (
    set(FIXED_ASSET_DIRS)
    | set(FIXED_ASSET_FILES)
    | set(FORWARDED_ASSET_DIRS)
    | {"LNV_GOLDEN_OUT_DIR"}
)


class AdbError(Exception):
    pass


def find_adb():
    explicit = os.environ.get("ADB")
    if explicit:
        return explicit
    found = shutil.which("adb")
    if found:
        return found
    for var in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        root = os.environ.get(var)
        if root:
            for name in ("adb.exe", "adb"):
                candidate = os.path.join(root, "platform-tools", name)
                if os.path.isfile(candidate):
                    return candidate
    raise AdbError("adb not found: set ADB, put adb on PATH, or set ANDROID_HOME")


def adb(*args, check=True):
    proc = subprocess.run([find_adb(), *args], capture_output=True)
    out = proc.stdout.decode("utf-8", "replace")
    if check and proc.returncode != 0:
        err = proc.stderr.decode("utf-8", "replace").strip() or out.strip()
        raise AdbError(f"adb {' '.join(args[:2])} failed: {err}")
    return out


def getprop(name):
    return adb("shell", "getprop", name).strip()


def check_device():
    state = adb("get-state", check=False).strip()
    if state != "device":
        raise AdbError("no Android device is ready (adb get-state: %r). Connect one with USB debugging on, "
                       "or `adb connect` to an emulator; set ANDROID_SERIAL if several are attached" % state)
    abis = getprop("ro.product.cpu.abilist")
    if "arm64-v8a" not in abis.split(","):
        raise AdbError(f"the device does not run arm64-v8a code (ro.product.cpu.abilist={abis})")


def emulator_hint():
    """'yes (...)', 'no' or 'unknown': emulators are only a reference for T1-AND-01."""
    qemu = getprop("ro.kernel.qemu") or getprop("ro.boot.qemu")
    hardware = getprop("ro.hardware")
    fingerprint = getprop("ro.build.fingerprint")
    if qemu == "1" or hardware in ("goldfish", "ranchu", "vbox86"):
        return f"yes (ro.hardware={hardware})"
    if getprop("ro.dalvik.vm.native.bridge") not in ("", "0"):
        return f"yes (native bridge {getprop('ro.dalvik.vm.native.bridge')}: arm64 code is translated)"
    if "generic" in fingerprint or "emulator" in fingerprint.lower():
        return f"yes (fingerprint {fingerprint})"
    return "no"


def print_info():
    rows = [
        ("serial", adb("get-serialno").strip()),
        ("model", f"{getprop('ro.product.manufacturer')} {getprop('ro.product.model')}"),
        ("android", f"{getprop('ro.build.version.release')} (API {getprop('ro.build.version.sdk')})"),
        ("abis", getprop("ro.product.cpu.abilist")),
        ("soc", getprop("ro.soc.model") or getprop("ro.board.platform")),
        ("vulkan driver", getprop("ro.hardware.vulkan") or "(ro.hardware.vulkan not set)"),
        ("gles driver", getprop("ro.hardware.egl") or "(ro.hardware.egl not set)"),
        ("emulator", emulator_hint()),
    ]
    for key, value in rows:
        print(f"{key:14} {value}")


def push(host_path, device_path):
    adb("push", "--sync", host_path, device_path)


def make_run_id():
    return f"{os.getpid()}-{secrets.token_hex(4)}"


def dir_fingerprint(host_dir):
    """Fast deterministic fingerprint of a host directory tree (relpath, size, mtime_ns)."""
    h = hashlib.sha256()
    root = os.path.normpath(host_dir)
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        filenames.sort()
        rel_dir = os.path.relpath(dirpath, root).replace("\\", "/")
        for fn in filenames:
            full = os.path.join(dirpath, fn)
            st = os.stat(full)
            rel = fn if rel_dir == "." else f"{rel_dir}/{fn}"
            h.update(f"{rel}\0{st.st_size}\0{st.st_mtime_ns}\n".encode("utf-8"))
    return h.hexdigest()[:16]


def sync_asset_dir(host_dir, device_target, run_dir):
    """Publish host_dir to fixed read-only device_target safely across concurrent processes."""
    norm = os.path.normpath(host_dir)
    asset_name = posixpath.basename(device_target)
    digest = dir_fingerprint(norm)
    store_rel = f".store/{asset_name}-{digest}"
    store_entry = f"{ASSETS_DIR}/{store_rel}"

    if adb("shell", f"test -d {shlex.quote(store_entry)} && echo yes", check=False).strip() != "yes":
        stage_parent = f"{run_dir}/stage/{asset_name}"
        adb("shell", "mkdir", "-p", stage_parent, ASSET_STORE_DIR)
        push(norm, f"{stage_parent}/")
        staged_src = f"{stage_parent}/{os.path.basename(norm)}"
        # Atomic rename into the content-addressed store; harmless no-op if a peer process won the race.
        adb("shell",
            f"if [ ! -d {shlex.quote(store_entry)} ]; then "
            f"mv {shlex.quote(staged_src)} {shlex.quote(store_entry)} 2>/dev/null || true; "
            f"fi")

    # Point device_target at the immutable store entry (no-op once already synced, safe under concurrency).
    adb("shell",
        f"if [ \"$(readlink {shlex.quote(device_target)} 2>/dev/null)\" != {shlex.quote(store_rel)} ]; then "
        f"if [ -d {shlex.quote(device_target)} ] && [ ! -L {shlex.quote(device_target)} ]; then "
        f"rm -rf {shlex.quote(device_target)}; "
        f"fi; "
        f"ln -sfn {shlex.quote(store_rel)} {shlex.quote(device_target)}; "
        f"fi")


def sync_asset_file(host_file, device_target, run_dir, idx):
    """Atomically install host_file at fixed read-only device_target via per-run staging + mv -f."""
    parent = posixpath.dirname(device_target)
    stage_dir = f"{run_dir}/stage_files"
    staged = f"{stage_dir}/{idx}_{posixpath.basename(device_target)}"
    adb("shell", "mkdir", "-p", stage_dir, parent)
    push(host_file, staged)
    adb("shell", "mv", "-f", staged, device_target)


def device_command(run_dir, exe_name, args, env, lib_dir):
    assignments = [f"{k}={shlex.quote(v)}" for k, v in sorted(env.items())]
    if lib_dir:
        assignments.append(f"LD_LIBRARY_PATH={shlex.quote(lib_dir)}")
    run = " ".join(assignments + ["./" + shlex.quote(exe_name)] + [shlex.quote(a) for a in args])
    return f"cd {shlex.quote(run_dir)} && {run}; echo {EXIT_MARKER.decode()}$?"


def relay(lines, out):
    """Copy device output lines to `out` without the exit marker; return the exit code it carries."""
    code = None
    for line in lines:
        stripped = line.rstrip(b"\r\n")
        if stripped.startswith(EXIT_MARKER):
            try:
                code = int(stripped[len(EXIT_MARKER):])
            except ValueError:
                code = None
            continue
        out.write(stripped + b"\n")
        out.flush()
    return code


def stream(command):
    """Run `command` in the device shell, copy its output to stdout, return its exit code."""
    proc = subprocess.Popen([find_adb(), "shell", "-T", command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    code = relay(proc.stdout, sys.stdout.buffer)
    proc.wait()
    if code is None:
        print(f"adb_run: the device shell ended without an exit status (adb exit code {proc.returncode})", file=sys.stderr)
        return 1
    return code


def run(exe, args):
    check_device()
    exe_name = os.path.basename(exe)
    run_dir = f"{RUNS_DIR}/{make_run_id()}"
    adb("shell", "mkdir", "-p", run_dir)
    try:
        exe_target = f"{run_dir}/{exe_name}"
        push(exe, exe_target)
        adb("shell", "chmod", "755", exe_target)

        env = {k: v for k, v in os.environ.items()
               if k.startswith("LNV_") and k not in TRANSLATED and not k.startswith("LNV_ANDROID_")}

        lib_dir = None
        libs = [p for p in os.environ.get("LNV_ANDROID_LIBS", "").split(";") if p]
        if libs:
            lib_dir = f"{run_dir}/lib"
            adb("shell", "mkdir", "-p", lib_dir)
            for lib in libs:
                push(lib, f"{lib_dir}/{os.path.basename(lib)}")

        # Arguments naming host files or directories (e.g. fuzz corpus dir of fuzz.*.replay)
        # are pushed into this invocation's isolated run_dir/args.
        device_args = []
        args_dir = f"{run_dir}/args"
        args_dir_ready = False
        for i, arg in enumerate(args):
            if os.path.isfile(arg):
                if not args_dir_ready:
                    adb("shell", "mkdir", "-p", args_dir)
                    args_dir_ready = True
                target = f"{args_dir}/{i}_{os.path.basename(arg)}"
                push(arg, target)
                device_args.append(target)
            elif os.path.isdir(arg):
                if not args_dir_ready:
                    adb("shell", "mkdir", "-p", args_dir)
                    args_dir_ready = True
                slot_dir = f"{args_dir}/{i}"
                adb("shell", "mkdir", "-p", slot_dir)
                push(arg, f"{slot_dir}/")
                device_args.append(f"{slot_dir}/{os.path.basename(os.path.normpath(arg))}")
            else:
                device_args.append(arg)
        args = device_args

        # Fixed read-only asset directories (never forwarded to device; CMake bakes the exact path).
        for var, target in FIXED_ASSET_DIRS.items():
            host_dir = os.environ.get(var)
            if host_dir:
                if not os.path.isdir(host_dir):
                    raise AdbError(f"{var} directory not found on host: {host_dir}")
                sync_asset_dir(host_dir, target, run_dir)

        # Legacy asset directories still read via getenv() on device (e.g. LNV_IMAGE_TEST_DATA).
        for var, target in FORWARDED_ASSET_DIRS.items():
            host_dir = os.environ.get(var)
            if host_dir:
                if not os.path.isdir(host_dir):
                    raise AdbError(f"{var} directory not found on host: {host_dir}")
                sync_asset_dir(host_dir, target, run_dir)
                env[var] = target

        # Fixed read-only asset files (never forwarded to device; deduplicated per host+target pair).
        pushed_files = set()
        for idx, (var, target) in enumerate(FIXED_ASSET_FILES.items()):
            host_file = os.environ.get(var)
            if host_file:
                if not os.path.isfile(host_file):
                    raise AdbError(f"{var} file not found on host: {host_file}")
                key = (os.path.abspath(host_file), target)
                if key not in pushed_files:
                    sync_asset_file(host_file, target, run_dir, idx)
                    pushed_files.add(key)

        host_out = os.environ.get("LNV_GOLDEN_OUT_DIR")
        device_out = f"{run_dir}/{GOLDEN_OUT_REL.lstrip('./')}"

        code = stream(device_command(run_dir, exe_name, args, env, lib_dir))

        if host_out and adb("shell", f"test -d {shlex.quote(device_out)} && echo yes", check=False).strip() == "yes":
            with tempfile.TemporaryDirectory() as tmp:
                adb("pull", device_out, tmp)
                shutil.copytree(os.path.join(tmp, "golden-out"), host_out, dirs_exist_ok=True)
            print(f"adb_run: copied the device's Golden output to {host_out}")
        return code
    finally:
        adb("shell", "rm", "-rf", run_dir, check=False)


def main(argv):
    try:
        if argv[1:] == ["--info"]:
            check_device()
            print_info()
            return 0
        if len(argv) < 2 or argv[1].startswith("-"):
            print(__doc__, file=sys.stderr)
            return 2
        return run(argv[1], argv[2:])
    except AdbError as e:
        print(f"adb_run: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
