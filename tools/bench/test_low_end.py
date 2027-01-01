"""Self-test of low_end.py. Nothing of Lunivect is started. SPDX-License-Identifier: MIT"""
import json
import os
import pathlib
import subprocess
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import low_end  # noqa: E402

SAID = """Microsoft Basic Render Driver, d3d11, 1280x720 at 1.50, a frame every 16.67 ms
home: 120 frames
  ui                     P50    0.089  P95    0.239  P99    1.807  max    3.222 ms
  all of the CPU         P50    1.201  P95    2.641  P99    5.862  max   51.128 ms
  GPU                    P50   20.731  P95   38.948  P99   50.409  max   91.983 ms
"""


class LowEnd(unittest.TestCase):
    def test_reads_the_frames(self):
        self.assertEqual(low_end.read_frames(SAID), {"all of the CPU": (1.201, 2.641), "GPU": (20.731, 38.948)})
        self.assertEqual(low_end.read_frames("no device"), {})

    def test_table(self):
        row = {"cores": 1, "memory": 0, "start_ms": {"median": 400.4, "min": 380, "max": 512}, "memory_mb": 61.2, "failed": [],
               "frames": {"home": low_end.read_frames(SAID)}}
        bad = {"cores": 1, "memory": 64, "start_ms": None, "memory_mb": None, "frames": {}, "failed": ["hello-ui: 0x1: no memory"]}
        lines = low_end.table([row, bad]).splitlines()
        self.assertEqual(lines[2], "| 1 | all | 400 (380 to 512) | 61 | 1.2 / 2.6, 20.7 / 38.9 | - |")
        self.assertEqual(lines[3], "| 1 | 64 MB | - | - | - | - |")
        self.assertIn("no memory", lines[4])

    @unittest.skipUnless(os.name == "nt", "a job object")
    def test_a_process_is_held(self):
        say = "import ctypes,os; k=ctypes.windll.kernel32; a=ctypes.c_size_t(); b=ctypes.c_size_t(); k.GetCurrentProcess.restype=ctypes.c_void_p; " \
              "k.GetProcessAffinityMask(ctypes.c_void_p(k.GetCurrentProcess()),ctypes.byref(a),ctypes.byref(b))\n" \
              "try:\n  x=bytearray(200<<20); big=True\nexcept MemoryError:\n  big=False\nimport json; print(json.dumps([a.value,big]))"
        inside = f"import sys,subprocess; sys.path.insert(0,{str(HERE)!r}); import low_end; low_end.hold_this_process(1,int(sys.argv[1])); " \
                 f"sys.exit(subprocess.run([sys.executable,'-c',{say!r}]).returncode)"
        for limit, big in ((0, True), (100, False)):
            out = subprocess.run([sys.executable, "-c", inside, str(limit)], capture_output=True, text=True, check=True).stdout
            self.assertEqual(json.loads(out), [1, big])


if __name__ == "__main__":
    unittest.main()
