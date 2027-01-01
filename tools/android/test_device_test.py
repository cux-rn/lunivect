#!/usr/bin/env python3
"""Tests of tools/android/device_test.py: python tools/android/test_device_test.py. There is no device in them.

SPDX-License-Identifier: MIT
"""
import os
import queue
import re
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import device_test  # noqa: E402

APP = os.path.join(HERE, "..", "..", "examples", "device-test")


def read(*path):
    with open(os.path.join(APP, *path), encoding="utf-8") as file:
        return file.read()


class Program(unittest.TestCase):
    def test_names_are_those_of_the_program(self):
        self.assertIn(f"applicationId '{device_test.BUNDLE}'", read("android", "app", "build.gradle"))
        self.assertIn(f'android:name="{device_test.ACTIVITY.split("/")[1]}"', read("android", "app", "src", "main", "AndroidManifest.xml"))
        self.assertIn(f'"{device_test.TAG}", "DEVICE-TEST %s %s"', read("main.c"))
        self.assertIn(f'"{os.path.basename(device_test.REPORT)}"', read("report.h"))

    def test_both_sides_name_the_same_answers(self):
        java = read("android", "app", "src", "main", "java", "org", "lunivect", "devicetest", "SystemSide.java")
        asked = set(re.findall(r'dt_ask\("([a-z-]+)"', read("device_android.c")))
        typed = re.search(r"k_what\[\] = \{(.*?)\}", read("device_android.c")).group(1)
        asked |= set(re.findall(r'"([a-z-]+)"', typed))
        self.assertGreater(len(asked), 10)
        for what in asked:
            self.assertIn(f'case "{what}":', java, what)


class Fake(device_test.Device):
    """adb that writes down what it is told."""

    def __init__(self, answers=()):
        super().__init__("adb")
        self.told, self.answers = [], dict(answers)

    def run(self, *args):
        self.told.append(args)
        return self.answers.get(args[0], b"")


class ScreenReader(unittest.TestCase):
    ALL = "".join(f"INSTRUMENTATION_STATUS: heard={page}|{kind}|{name}||{marks}|[0,0][1,1]\nINSTRUMENTATION_STATUS_CODE: 0\n"
                  for (page, name), (kind, marks) in device_test.HEARD.items())
    END = "INSTRUMENTATION_STATUS: check=good: one\nINSTRUMENTATION_STATUS_CODE: 0\nINSTRUMENTATION_CODE: 0\n"

    def test_all_is_well(self):
        heard, wrong = device_test.reader_said(self.ALL + self.END)
        self.assertEqual((len(heard), wrong), (len(device_test.HEARD), []))

    def test_what_is_wrong_is_said(self):
        _, wrong = device_test.reader_said(self.ALL + "INSTRUMENTATION_STATUS: check=bad: two\n" + self.END)
        self.assertEqual(wrong, ["screen reader: two"])

    def test_it_has_to_come_to_its_end(self):
        for text in ("", self.ALL + self.END.replace("INSTRUMENTATION_CODE: 0", ""), self.ALL + "INSTRUMENTATION_FAILED: x\n"):
            self.assertIn("the screen reader has not come to its end", device_test.reader_said(text)[1])

    def test_a_field_is_a_field(self):
        _, wrong = device_test.reader_said(self.ALL.replace("EditText|密码", "TextView|密码") + self.END)
        self.assertEqual(len(wrong), 1)
        self.assertIn("密码", wrong[0])
        _, wrong = device_test.reader_said(self.ALL.replace("能点 能写 密码", "能点 能写") + self.END)
        self.assertEqual(len(wrong), 1)
        self.assertEqual(len(device_test.reader_said(self.ALL.replace("|灯|", "|灯灯|") + self.END)[1]), 1)

    def test_names_are_those_of_the_program(self):
        java = read("android", "app", "src", "main", "java", "org", "lunivect", "devicetest", "Reader.java")
        pages = re.findall(r'"([^"]+)"', re.search(r"PAGES = \{(.*?)\};", java).group(1))
        tabs = re.findall(r'id = "tab\d";.*?text = "([^"]+)"', read("device-test.lnvl"))      # tab10 is only on a computer
        self.assertEqual(pages, tabs)
        self.assertLessEqual({page for page, _ in device_test.HEARD}, set(pages))
        self.assertIn('android:name=".Reader"', read("android", "app", "src", "main", "AndroidManifest.xml"))


def layer(name, space, more=""):
    return f"  Layer [7] {name}#7\n    bounds={{0}}\n\n      composition type=DEVICE (2)\n      isOpaque=true dataspace={space} hdr types=0{more} x=1\n"


VIEW = "51f SurfaceView[org.lunivect.devicetest/org.lunivect.devicetest.DeviceTestActivity]"


class Colours(unittest.TestCase):
    PHONE = (layer("Background for " + VIEW, "V0_SRGB (142671872)") +
             layer(VIEW + "(BLAST)", "V0_SCRGB_LINEAR (406913024)", " current hdr/sdr ratio=1.000000 desired hdr/sdr ratio=8.000000") +
             layer("org.lunivect.devicetest/org.lunivect.devicetest.DeviceTestActivity", "V0_SRGB (142671872)"))

    def test_the_window_and_not_what_is_around_it(self):
        self.assertEqual(device_test.window_space(self.PHONE), (406913024, "V0_SCRGB_LINEAR, 8 times as bright as white wanted"))
        self.assertEqual(device_test.window_space("* Layer 0xb4 (" + (VIEW + "(BLAST)#8120)") + "\n  isOpaque dataspace=DISPLAY_P3 (143261696) hdr\n"),
                         (143261696, "DISPLAY_P3"))
        self.assertIsNone(device_test.window_space(layer("SurfaceView[org.other/org.other.Activity](BLAST)", "DISPLAY_P3 (143261696)")))
        none = f"  Layer [7] {VIEW}(BLAST)#7\n    bounds={{0}}\n" + layer("other", "DISPLAY_P3 (143261696)")
        self.assertIsNone(device_test.window_space(none))      # that is the next one's

    def test_both_say_the_same(self):
        wide = "1.2  颜色：屏幕广色域，窗口用广色域（Display P3），余量 1.00 倍\n"
        linear = "1.3  颜色：屏幕HDR，能比白更亮，窗口用广色域和 HDR（浮点），余量 1.00 倍\n"
        self.assertEqual(device_test.same_space(wide + linear, self.PHONE), "")
        self.assertIn("V0_SCRGB_LINEAR", device_test.same_space(linear + wide, self.PHONE))
        self.assertNotEqual(device_test.same_space(linear, ""), "")
        self.assertNotEqual(device_test.same_space("", self.PHONE), "")
        plain = layer(VIEW + "(BLAST)", "UNKNOWN (0)")
        self.assertEqual(device_test.same_space("颜色：窗口用普通（sRGB），余量", plain), "")


class Words(unittest.TestCase):
    def test_words_arrive_as_they_are(self):
        device = Fake()
        device.start("--self-test --hold", fresh=True)
        self.assertEqual(device.told[0], ("shell", f"am force-stop {device_test.BUNDLE}"))
        self.assertEqual(device.told[1], ("shell", f"am start -n {device_test.ACTIVITY} --es args '--self-test --hold'"))

    def test_picture(self):
        device = Fake({"exec-out": b"[Warning] two displays\n\x89PNG\r\n\x1a\nrest"})
        with tempfile.TemporaryDirectory() as folder:
            device.picture(os.path.join(folder, "a.png"))
            with open(os.path.join(folder, "a.png"), "rb") as file:
                self.assertEqual(file.read(), b"\x89PNG\r\n\x1a\nrest")
            Fake({"exec-out": b"error"}).picture(os.path.join(folder, "b.png"))
            self.assertFalse(os.path.exists(os.path.join(folder, "b.png")))

    def test_report(self):
        with tempfile.TemporaryDirectory() as folder:
            to = os.path.join(folder, "r.txt")
            self.assertFalse(Fake({"exec-out": b"cat: no such file"}).report(to))
            self.assertFalse(Fake().report(to))
            self.assertTrue(Fake({"exec-out": "自检结束".encode()}).report(to))

    def test_with_root_it_is_installed_from_the_device(self):
        device = Fake({"shell": b"Success"})
        self.assertEqual(device.install("x.apk", True), "Success")
        self.assertEqual(device.told[0], ("push", "x.apk", device_test.STAGED))
        self.assertEqual(device.told[1][1], f"su -c 'pm install -r -t {device_test.STAGED}'")
        self.assertEqual(device.told[2][1], f"rm -f {device_test.STAGED}")


    def test_a_language_is_only_for_this_program(self):
        device = Fake()
        device.speak("ar-EG")
        device.speak("")
        self.assertEqual(device.told, [("shell", "cmd locale set-app-locales org.lunivect.devicetest --user current --locales ar-EG"),
                                       ("shell", "cmd locale set-app-locales org.lunivect.devicetest --user current --locales ''")])

    def test_whether_it_is_there(self):
        self.assertTrue(Fake({"shell": b"package:/data/app/x/base.apk\n"}).installed())
        self.assertFalse(Fake().installed())


class Listening(unittest.TestCase):
    def test_until_it_says_so(self):
        lines, got = queue.Queue(), []
        for line in ("a", "b", "c"):
            lines.put(line)
        device_test.listen(lines, lambda: True, lambda line: got.append(line) or line == "b", silence=0.01)
        self.assertEqual(got, ["a", "b"])

    def test_until_the_program_is_gone(self):
        asked = []
        device_test.listen(queue.Queue(), lambda: asked.append(1) or len(asked) < 3, lambda line: False, silence=0.001)
        self.assertEqual(len(asked), 3)

    def test_until_the_log_ends_or_it_takes_too_long(self):
        lines = queue.Queue()
        lines.put(None)
        device_test.listen(lines, lambda: self.fail("it was not silent"), lambda line: self.fail("no line"))
        clock = iter(range(100))
        device_test.listen(queue.Queue(), lambda: True, lambda line: False, longest=5, silence=0.001, now=lambda: next(clock))


if __name__ == "__main__":
    unittest.main()
