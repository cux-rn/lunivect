#!/usr/bin/env python3
"""Interactive GameTextInput Chinese IME capture helper for PoC-7 (T2-AND-02).

Launches dev.lunivect.poc7/.MainActivity on the connected Android device, opens the soft
keyboard, streams all LnvPoc7 IME/TEXT_INPUT events live, and records a structured JSON
summary + raw UTF-8 log for docs/poc/results/poc-7.md.

Usage:
    python poc/7-android/scripts/capture_ime.py --out-dir out/neon/poc7-ime [--apk ...]
Press Ctrl+C when finished typing the checklist items.
SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import pathlib
import re
import subprocess
import sys

PKG = "dev.lunivect.poc7"
ACTIVITY = f"{PKG}/.MainActivity"

TEXT_RX = re.compile(
    r'TEXT_INPUT #(\d+) len=(\d+) sel=\[(-?\d+),(-?\d+)\) comp=\[(-?\d+),(-?\d+)\) text="(.*)" hex=([0-9a-fA-F]*)'
)


def adb_cmd(serial, *args):
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += list(args)
    return cmd


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--apk", default="", help="Optional APK to install before launching")
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""), help="ADB device serial")
    ap.add_argument("--out-dir", required=True, help="Output directory for IME log and JSON")
    args = ap.parse_args()

    out_dir = pathlib.Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    serial = args.serial

    if args.apk:
        subprocess.run(adb_cmd(serial, "install", "-r", args.apk), check=True)

    subprocess.run(adb_cmd(serial, "shell", "am", "force-stop", PKG), check=False)
    subprocess.run(adb_cmd(serial, "logcat", "-c"), check=True)
    subprocess.run(adb_cmd(serial, "shell", "am", "start", "-W", "-n", ACTIVITY), check=True)

    print("=== PoC-7 Chinese IME capture started ===")
    print("Tap the upper half of the screen on the phone to open the IME.")
    print("Press Ctrl+C here when finished with the checklist.\n")

    raw_lines = []
    events = []
    proc = subprocess.Popen(
        adb_cmd(serial, "logcat", "-v", "time", "LnvPoc7:V", "*:S"),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    try:
        for raw in proc.stdout:
            line = raw.decode("utf-8", "replace").rstrip("\r\n")
            raw_lines.append(line)
            if any(k in line for k in ("TEXT_INPUT", "IME_", "SOFTWARE_KB", "INSETS", "EDITOR_ACTION", "KEY_EVENT")):
                print(line, flush=True)
            m = TEXT_RX.search(line)
            if m:
                hex_str = m.group(8)
                try:
                    decoded = bytes.fromhex(hex_str).decode("utf-8", "replace")
                except ValueError:
                    decoded = m.group(7)
                events.append({
                    "seq": int(m.group(1)),
                    "byte_len": int(m.group(2)),
                    "selection": [int(m.group(3)), int(m.group(4))],
                    "composing": [int(m.group(5)), int(m.group(6))],
                    "text": decoded,
                    "hex": hex_str,
                })
    except KeyboardInterrupt:
        print("\nCapture stopped by user.")
    finally:
        proc.terminate()
        proc.wait(timeout=5)

    (out_dir / "ime_logcat.txt").write_text("\n".join(raw_lines) + "\n", encoding="utf-8")
    (out_dir / "ime_events.json").write_text(
        json.dumps({"event_count": len(events), "events": events}, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    print(f"Saved {len(events)} TEXT_INPUT events to {out_dir / 'ime_events.json'}")


if __name__ == "__main__":
    main()
