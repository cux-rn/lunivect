#!/usr/bin/env python3
"""Run a test executable built for Android on an attached device (T1-AND-01).

tests/CMakeLists.txt sets this script as CMAKE_CROSSCOMPILING_EMULATOR for Android builds, so CTest
runs every test as:

    python tools/android/adb_run.py <host executable> [arguments...]

The script pushes the executable to /data/local/tmp/lunivect (adb push --sync: only when it
changed), runs it there with the caller's LNV_* environment variables, streams its output and exits
with its exit code. Arguments that name existing host files are pushed too and replaced by their
device paths.

Host environment read by the script (not forwarded as is):
  ADB                        the adb executable (default: adb on PATH, then $ANDROID_HOME/platform-tools)
  ANDROID_SERIAL             which device, when several are attached (adb itself reads it)
  LNV_GOLDEN_REF_DIR         Golden references on the host: pushed to the device, and the device path is
                             passed to the test instead
  LNV_GOLDEN_OUT_DIR         where to copy the device's Golden output after the run
  LNV_IMAGE_TEST_DATA        the Image tests' files (tests/image/data): pushed like LNV_GOLDEN_REF_DIR
  LNV_MEDIA_FIXTURES_DIR     the Media tests' fixtures (tests/media/fixtures): pushed like LNV_GOLDEN_REF_DIR
  LNV_LAYOUT_DEMO_DIR        the Layout demo directory (examples/layout-demo): pushed like LNV_GOLDEN_REF_DIR
  LNV_GOLDEN_FONT_PATH       bundled TTF font file for Golden tests: pushed to the device and rewritten
  LNV_LAYOUT_TEST_FONT_PATH  bundled TTF font file for Layout runtime tests: pushed to the device and rewritten
  LNV_ANDROID_LIBS           shared libraries the executable needs, separated by ';' (pushed next to it,
                             LD_LIBRARY_PATH points there)

The device must run arm64-v8a code. `adb_run.py --info` prints the facts a test log should record:
model, Android version, ABIs, whether it is an emulator, and the Vulkan and GLES driver properties.

SPDX-License-Identifier: MIT
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

DEVICE_DIR = "/data/local/tmp/lunivect"
EXIT_MARKER = b"__LNV_EXIT__="
# Host directories a test reads, by environment variable -> sub-directory of DEVICE_DIR on the device.
INPUT_DIRS = {
    "LNV_GOLDEN_REF_DIR": "golden",
    "LNV_IMAGE_TEST_DATA": "image-data",
    "LNV_MEDIA_FIXTURES_DIR": "media-fixtures",
    "LNV_LAYOUT_DEMO_DIR": "layout-demo",
}
# Host files a test reads, by environment variable -> sub-directory of DEVICE_DIR on the device.
INPUT_FILES = {
    "LNV_GOLDEN_FONT_PATH": "fonts",
    "LNV_LAYOUT_TEST_FONT_PATH": "fonts",
    "LNV_BENCH_FONT_PATH": "fonts",
}
TRANSLATED = set(INPUT_DIRS) | set(INPUT_FILES) | {"LNV_GOLDEN_OUT_DIR"}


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


def device_command(exe_name, args, env, lib_dir):
    assignments = [f"{k}={shlex.quote(v)}" for k, v in sorted(env.items())]
    if lib_dir:
        assignments.append(f"LD_LIBRARY_PATH={shlex.quote(lib_dir)}")
    run = " ".join(assignments + ["./" + shlex.quote(exe_name)] + [shlex.quote(a) for a in args])
    return f"cd {shlex.quote(DEVICE_DIR)} && {run}; echo {EXIT_MARKER.decode()}$?"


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
    adb("shell", "mkdir", "-p", DEVICE_DIR)
    push(exe, f"{DEVICE_DIR}/{exe_name}")
    adb("shell", "chmod", "755", f"{DEVICE_DIR}/{exe_name}")

    env = {k: v for k, v in os.environ.items()
           if k.startswith("LNV_") and k not in TRANSLATED and not k.startswith("LNV_ANDROID_")}

    lib_dir = None
    libs = [p for p in os.environ.get("LNV_ANDROID_LIBS", "").split(";") if p]
    if libs:
        lib_dir = f"{DEVICE_DIR}/lib"
        adb("shell", "mkdir", "-p", lib_dir)
        for lib in libs:
            push(lib, f"{lib_dir}/{os.path.basename(lib)}")

    # Arguments naming host files or directories (e.g. the fuzz corpus dir of fuzz.*.replay)
    # are pushed and replaced by their device paths.
    device_args = []
    args_dir_ready = False
    for i, arg in enumerate(args):
        if os.path.isfile(arg):
            if not args_dir_ready:
                adb("shell", "rm", "-rf", f"{DEVICE_DIR}/args")
                adb("shell", "mkdir", "-p", f"{DEVICE_DIR}/args")
                args_dir_ready = True
            target = f"{DEVICE_DIR}/args/{i}_{os.path.basename(arg)}"
            push(arg, target)
            device_args.append(target)
        elif os.path.isdir(arg):
            if not args_dir_ready:
                adb("shell", "rm", "-rf", f"{DEVICE_DIR}/args")
                adb("shell", "mkdir", "-p", f"{DEVICE_DIR}/args")
                args_dir_ready = True
            slot_dir = f"{DEVICE_DIR}/args/{i}"
            adb("shell", "mkdir", "-p", slot_dir)
            push(arg, f"{slot_dir}/")
            device_args.append(f"{slot_dir}/{os.path.basename(os.path.normpath(arg))}")
        else:
            device_args.append(arg)
    args = device_args

    # Input directories named by environment variables: pushed, and the variable points to the copy.
    for var, sub in INPUT_DIRS.items():
        host_dir = os.environ.get(var)
        if host_dir:
            adb("shell", "mkdir", "-p", f"{DEVICE_DIR}/{sub}")
            push(host_dir, f"{DEVICE_DIR}/{sub}/")   # creates <sub>/<basename of host_dir>
            env[var] = f"{DEVICE_DIR}/{sub}/{os.path.basename(os.path.normpath(host_dir))}"
    # Input files named by environment variables: pushed, and the variable points to the copy.
    pushed_files = {}
    for var, sub in INPUT_FILES.items():
        host_file = os.environ.get(var)
        if host_file and os.path.isfile(host_file):
            target = f"{DEVICE_DIR}/{sub}/{os.path.basename(host_file)}"
            key = (os.path.abspath(host_file), target)
            if key not in pushed_files:
                adb("shell", "mkdir", "-p", f"{DEVICE_DIR}/{sub}")
                push(host_file, target)
                pushed_files[key] = True
            env[var] = target
    host_out = os.environ.get("LNV_GOLDEN_OUT_DIR")
    device_out = f"{DEVICE_DIR}/golden-out"
    if host_out:
        adb("shell", "rm", "-rf", device_out)
        env["LNV_GOLDEN_OUT_DIR"] = device_out

    code = stream(device_command(exe_name, args, env, lib_dir))

    if host_out and adb("shell", f"test -d {shlex.quote(device_out)} && echo yes", check=False).strip() == "yes":
        with tempfile.TemporaryDirectory() as tmp:
            adb("pull", device_out, tmp)
            shutil.copytree(os.path.join(tmp, "golden-out"), host_out, dirs_exist_ok=True)
        print(f"adb_run: copied the device's Golden output to {host_out}")
    return code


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
