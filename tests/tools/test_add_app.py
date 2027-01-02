#!/usr/bin/env python3
"""lnv_add_app (cmake/LunivectApp.cmake): what it says when something is wrong, and whose notices a program gets. What it makes is looked at
by tools/checks/check_app.py, with an installed package and a compiler; here CMake only reads the files.

usage: test_add_app.py <cmake>
SPDX-License-Identifier: MIT
"""
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
BAR = "=" * 78 + "\n"
NOTICES = ("THIRD-PARTY SOFTWARE NOTICES\n\n" + "".join(
    f"{BAR}{title}\nUpstream: https://example.org/[x];y\nLicence: {licence}\nUsed by: core\n\n--- LICENSE ---\nText of {title}; [with] ${{signs}} @and@ \\n.\n\n"
    for title, licence in (("Red 1.0", "MIT"), ("Green (the 2nd) 2+3", "FTL OR GPL-2.0-or-later, used under FTL"), ("Blue 3", "Zlib AND MIT, not its GPL-3.0 option"),
                           ("Lesser 4", "LGPL-2.1-or-later"))))

HEAD = """cmake_minimum_required(VERSION 3.25)
project(app_test LANGUAGES NONE)
set(CMAKE_RC_COMPILER none)
set(LNV_ICONC iconc)
include("{root}/cmake/LunivectApp.cmake")
set_property(GLOBAL PROPERTY LUNIVECT_LEGAL_DIR "${{CMAKE_CURRENT_SOURCE_DIR}}/legal")
set_property(GLOBAL PROPERTY LUNIVECT_MIME_FILE "${{CMAKE_CURRENT_SOURCE_DIR}}/mime.cmake")
"""
FINE = {"SOURCES": "main.c", "ID": "org.example.a", "NAME": '"A"', "VERSION": "1.2.3", "ICON": "icon.svg"}


def configure(cmake, folder, text, late=""):
    """-> what CMake says, and the notices of the program `a` if they were written"""
    source, build = folder / "source", folder / "build"
    for d in (source, source / "legal", source / "late"):
        d.mkdir(exist_ok=True)
    (source / "CMakeLists.txt").write_text(HEAD.format(root=ROOT.as_posix()) + text, encoding="utf-8")
    (source / "late" / "CMakeLists.txt").write_text(late, encoding="utf-8")
    (source / "legal" / "LICENSE").write_text("MIT License\n", encoding="utf-8")
    (source / "legal" / "THIRD_PARTY_NOTICES.txt").write_text(NOTICES, encoding="utf-8", newline="\n")
    (source / "mime.cmake").write_text('set(_lnv_app_mime "mp3 audio/mpeg")\n', encoding="utf-8")
    (source / "main.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
    (source / "icon.svg").write_text("<svg/>\n", encoding="utf-8")
    out = build / "lnv_app" / "a" / "THIRD_PARTY_NOTICES.txt"
    out.unlink(missing_ok=True)
    r = subprocess.run([cmake, "-Wno-dev", "-S", source, "-B", build], capture_output=True, timeout=120)
    said = " ".join((r.stdout + r.stderr).decode("utf-8", "replace").split())
    return said, out.read_text(encoding="utf-8") if out.is_file() else ""


def call(**changes):
    values = {**FINE, **changes}
    return "lnv_add_app(a " + " ".join(f"{k} {v}" for k, v in values.items() if v is not None) + ")\n"


def titles(text):
    return [part.split("\n", 1)[0] for part in text.split(BAR)[1:]]


def wrong_values(cmake, folder):
    for text, expected in (
            (call(ID=None), "ID is missing"), (call(NAME='""'), "NAME is missing"), (call(VERSION=None), "VERSION is missing"), (call(ICON=None), "ICON is missing"),
            (call(ID="player"), "a name like org.example.player"), (call(ID="org.example.a_b"), "a name like"), (call(ID="org.1example.a"), "a name like"),
            (call(ID="org." + "a" * 125), "a name like"), (call(ID='"org.example.a b"'), "a name like"),
            (call(VERSION="1.2.3.4"), "one to three numbers"), (call(VERSION="1.2-beta"), "one to three numbers"), (call(VERSION="1.70000"), "65535"),
            (call(NAME='"A\\nB"'), "NAME has to be one line"), (call(COPYRIGHT='"2027; me"'), "COPYRIGHT has to be one line"),
            (call(HOMEPAGE="example.org"), "an address like"), (call(CATEGORY="Music"), "one of AudioVideo"), (call(FILE_TYPES="mp3 .flac"), "the ending alone"),
            (call(ICON="no.svg"), "there is no"), (call(ICON_BACKGROUND="white"), "a color like #ffffff"), (call(NOTE="x"), "not understood: NOTE x"),
            (call(COPYRIGHT=""), "nothing is said behind: COPYRIGHT")):
        said, _ = configure(cmake, folder, text)
        assert "lnv_add_app(a): " in said and expected in said, (text, said)
    said, notices = configure(cmake, folder, call(VERSION="08.9", FILE_TYPES="MP3 x-y_z", HOMEPAGE='"http://a.b/c?d=e#f"'))
    assert "lnv_add_app(a)" not in said and titles(notices) == ["Lunivect"], said


def whose_notices(cmake, folder):
    def library(name, notices="", links="", kind="INTERFACE", more=""):
        return (f"add_library({name} {kind} {more})\n" + (f'set_property(TARGET {name} PROPERTY LNV_NOTICES "{notices}")\n' if notices else "")
                + (f"target_link_libraries({name} INTERFACE {links})\n" if links else ""))

    red, green = library("red", "Red 1.0"), library("green", "Green (the 2nd) 2+3;Blue 3", "red")
    # Through a library of the program, with a name inside of a generator expression, and each one once.
    text = red + green + library("mine", links="$<LINK_ONLY:green> red") + call() + "target_link_libraries(a PRIVATE mine)\n"
    said, notices = configure(cmake, folder, text)
    assert titles(notices) == ["Lunivect", "Red 1.0", "Green (the 2nd) 2+3", "Blue 3"], (said, notices)
    assert notices.startswith("A contains the software below") and "MIT License" in notices
    for title in ("Red 1.0", "Blue 3"):      # nothing is lost or replaced on the way through CMake
        assert f"Text of {title}; [with] ${{signs}} @and@ \\n.\n" in notices, notices
    assert "Lesser" not in notices

    # A library that is made after the program, in another folder.
    text = call() + "target_link_libraries(a PRIVATE later)\nadd_subdirectory(late)\n"
    said, notices = configure(cmake, folder, text, red + library("later", links="red"))
    assert titles(notices) == ["Lunivect", "Red 1.0"], (said, notices)
    # There it is linked with a module that only that folder knows: then everything, rather than too little.
    said, notices = configure(cmake, folder, text, library("Lunivect::Image", kind="INTERFACE IMPORTED") + library("later", links="Lunivect::Image"))
    assert len(titles(notices)) == 5, (said, notices)

    # Software under the LGPL: not inside of the program, but in a shared library.
    said, _ = configure(cmake, folder, library("lesser", "Lesser 4") + call() + "target_link_libraries(a PRIVATE lesser)\n")
    assert "Lesser 4 is linked into the program" in said and "LGPL-2.1-or-later" in said, said
    said, _ = configure(cmake, folder, library("other", "Nobody 5") + call() + "target_link_libraries(a PRIVATE other)\n")
    assert "has nothing about Nobody 5" in said, said


def main():
    for test in (wrong_values, whose_notices):
        with tempfile.TemporaryDirectory(prefix="add app ") as folder:
            test(sys.argv[1], pathlib.Path(folder))
            print(f"lnv_add_app: {test.__name__} ok", flush=True)


if __name__ == "__main__":
    main()
