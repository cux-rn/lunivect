#!/usr/bin/env python3
"""svgc (RFC-0056 §4) from the outside: what it writes, what it says, and that the pictures of the gallery are up to date.

usage: test_svgc.py <svgc> [--update]      --update: write the files of the gallery again
SPDX-License-Identifier: MIT
"""
import pathlib
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
GALLERY = ROOT / "apps" / "gallery"
HEAD = '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24">'
DOT = HEAD + '<rect width="9" height="9"/></svg>'


def run(tool, *args):
    r = subprocess.run([tool, *map(str, args)], capture_output=True, timeout=60)
    return r.returncode, r.stdout.decode("utf-8").replace("\r\n", "\n"), r.stderr.decode("utf-8").replace("\r\n", "\n")


def words(source, name):
    body = source.split(f"{name}_data[", 1)[1].split("{", 1)[1].split("}", 1)[0]
    return [int(w.strip().rstrip("u"), 16) for w in body.split(",") if w.strip()]


def gallery(tool, update):
    """The gallery is built for systems that svgc does not run on, so what it makes is in the repository."""
    for name, prefix, files in (("gallery_icons", "gal_icon_", sorted((GALLERY / "svg" / "icons").glob("*.svg"))),
                                ("gallery_pictures", "gal_picture_", [GALLERY / "svg" / "landscape.svg"])):
        with tempfile.TemporaryDirectory() as td:
            out = pathlib.Path(td)
            code, _, err = run(tool, "build", *files, "-o", out / f"{name}.c", "--header", out / f"{name}.h", "--prefix", prefix)
            assert code == 0, err
            for ext in (".c", ".h"):
                new = (out / (name + ext)).read_bytes()
                assert b"\r" not in new and new.isascii()
                if update:
                    (GALLERY / (name + ext)).write_bytes(new)
                assert new == (GALLERY / (name + ext)).read_bytes().replace(b"\r\n", b"\n"), f"apps/gallery/{name}{ext} is old: python tests/ext/test_svgc.py <svgc> --update"


def build(tool, tmp):
    def put(name, text):
        (tmp / name).write_bytes(text if isinstance(text, bytes) else text.encode("utf-8"))
        return tmp / name

    a, b = put("Arrow-Left (1).svg", DOT), put("图标 star.svg", DOT.replace("rect", "ellipse"))
    c, h = tmp / "out" / "icons.c", tmp / "out" / "icons.h"
    c.parent.mkdir()
    code, out, err = run(tool, "build", a, b, "-o", c, "--header", h, "--prefix", "app_icon_")
    assert (code, out, err) == (0, "", ""), err
    first = c.read_bytes(), h.read_bytes()
    header = first[1].decode("ascii")
    assert "LnvResult app_icon_arrow_left_1(LnvContext *ctx, LnvDrawing **out_drawing);   /* Arrow-Left (1).svg, 24 x 24 */" in header, header
    assert "LnvResult app_icon_star(" in header
    assert '#define APP_ICON_LIST(X)' in header and 'X("Arrow-Left (1)", app_icon_arrow_left_1)' in header
    assert 'X("\\345\\233\\276\\346\\240\\207 star", app_icon_star)' in header, header       # other compilers take the bytes for something else
    source = first[0].decode("ascii")
    data = words(source, "app_icon_star")
    assert data[0] == 0x44564E4C and data[2] == len(data) * 4 and struct.unpack("<f", struct.pack("<I", data[3]))[0] == 24.0
    assert "parts" not in source                                  # nothing in them needs any
    # the same files make the same bytes, also from a list, and from somewhere else
    lst = put("list.txt", b"\xef\xbb\xbf" + f"{a}\r\n\r\n{b}".encode("utf-8"))
    assert run(tool, "build", f"@{lst}", "-o", c, "--header", h, "--prefix", "app_icon_")[0] == 0
    assert (c.read_bytes(), h.read_bytes()) == first

    # two files of one name; a name without letters; a wrong prefix
    d = put("arrow_left-1.svg", DOT)
    code, _, err = run(tool, "build", a, d, "-o", c, "--header", h)
    assert code == 1 and "svg_arrow_left_1" in err and "Arrow-Left (1).svg would have the same name" in err, err
    code, _, err = run(tool, "build", put("！.svg", DOT), "-o", c, "--header", h)
    assert code == 1 and "no letter or digit" in err, err
    code, _, err = run(tool, "build", tmp / ("a" * 201 + ".svg"), "-o", c, "--header", h)
    assert code == 1 and "too long" in err, err
    for prefix in ("", "3d_", "a-b"):
        assert run(tool, "build", a, "-o", c, "--header", h, "--prefix", prefix)[0] == 2, prefix
    assert (c.read_bytes(), h.read_bytes()) == first              # an error leaves the files alone

    # what is left out stops it, every kind with its line, unless it is allowed
    bad = put("bad.svg", HEAD + '\n<text>a</text>\n<rect width="9" height="9" filter="url(#f)"/>\n<text>b</text></svg>')
    code, _, err = run(tool, "build", a, bad, "-o", c, "--header", h)
    assert code == 1 and f"{bad}:2: error: text: " in err and f"{bad}:3: error: filter: " in err and "--allow text,filter" in err, err
    code, _, err = run(tool, "build", bad, "-o", c, "--header", h, "--allow", "text")
    assert code == 1 and "error: text" not in err and "error: filter" in err, err
    assert run(tool, "build", bad, "-o", c, "--header", h, "--allow", "text,filter") == (0, "", "")
    assert run(tool, "build", bad, "-o", c, "--header", h, "--allow", "all") == (0, "", "")
    code, _, err = run(tool, "build", bad, "-o", c, "--header", h, "--allow", "texts")
    assert code == 2 and "gradient" in err
    broken = put("broken.svg", HEAD + "\n  <g></svg>")
    code, _, err = run(tool, "build", broken, "-o", c, "--header", h, "--allow", "all")
    assert code == 1 and err.startswith(f"{broken}:2:6: error: "), err
    code, _, err = run(tool, "build", broken, bad, "-o", c, "--header", h)      # all that is wrong at once
    assert code == 1 and f"{broken}:2:6: error: " in err and f"{bad}:2: error: text: " in err, err

    # parts are named where a picture needs them
    both = put("both.svg", HEAD + '<mask id="m"><rect width="9" height="9" fill="#000"/></mask><path d="M0 0h9" stroke="#000" stroke-dasharray="1 2"/>'
               '<rect width="9" height="9" mask="url(#m)"/></svg>')
    assert run(tool, "build", both, "-o", c, "--header", h)[0] == 0
    source = c.read_text(encoding="ascii")
    assert "parts[0] = lnv_drawing_part_strokes();" in source and "parts[1] = lnv_drawing_part_masks();" in source and "desc.part_count = 2u;" in source

    # --current: black becomes the color of the text, but not in a mask, where it means hidden
    black = 0xFF000000
    assert words(source, "svg_both").count(black) == 3
    assert run(tool, "build", both, "-o", c, "--header", h, "--current", "black") == (0, "", "")
    data = words(c.read_text(encoding="ascii"), "svg_both")
    assert data[5] == 1 and data.count(black) == 1, data
    assert run(tool, "build", both, "-o", c, "--header", h, "--current", "#000")[0] == 0
    assert words(c.read_text(encoding="ascii"), "svg_both") == data
    code, _, err = run(tool, "build", both, "-o", c, "--header", h, "--current", "red")
    assert code == 0 and "both.svg: warning: nothing in it is red" in err, err
    for color in ("nocolor", "'/><g x='", "none"):
        code, _, err = run(tool, "build", both, "-o", c, "--header", h, "--current", color)
        assert code == 2 and "this is not a color" in err, err
    stops = put("stops.svg", HEAD + '<linearGradient id="g"><stop stop-color="#000"/><stop offset="1" stop-color="red"/></linearGradient><rect width="9" height="9" fill="url(#g)"/></svg>')
    assert run(tool, "build", stops, "-o", c, "--header", h, "--current", "black") == (0, "", "")
    assert words(c.read_text(encoding="ascii"), "svg_stops")[5] == 1      # something in it is currentColor

    # one file for lnv_drawing_create, and what is in it
    lnvd = tmp / "a.lnvd"
    assert run(tool, "build", both, "-o", lnvd) == (0, "", "")
    raw = lnvd.read_bytes()
    assert raw[:4] == b"LNVD" and struct.unpack_from("<I", raw, 8)[0] == len(raw)
    assert run(tool, "build", a, b, "-o", lnvd)[0] == 2 and lnvd.read_bytes() == raw
    code, out, _ = run(tool, "info", lnvd, both)
    lines = out.splitlines()
    said = [line.split(": ", 1)[1] for line in lines]
    assert code == 0 and said[0] == said[1] and said[0].startswith(f"24 x 24, {len(raw)} bytes, ") and said[0].endswith(", needs strokes, needs masks"), out
    for wrong in (b"", raw[:63], raw[:-4], b"X" + raw[1:]):
        assert run(tool, "info", put("wrong.lnvd", wrong))[0] == 1
    put("words.lnvd", raw[:64] + b"\xff" * (len(raw) - 64))      # a file may say anything
    assert run(tool, "info", tmp / "words.lnvd")[0] == 0

    # check: everything, for all files, and nothing is written
    code, out, err = run(tool, "check", a, bad, broken)
    assert code == 1 and out == "3 files: 1 whole, 1 with something left out, 1 not read\n", out
    assert f"{bad}:2: left out: text: " in err
    assert run(tool, "check", a) == (0, "1 files: 1 whole, 0 with something left out, 0 not read\n", "")

    # called in a wrong way
    # The name of the header is written into #include "...", where nothing can be escaped: what cannot stand there is refused, not replaced
    for name in ("图标.h", "a b.h", 'my"icons.h', "a+b.h", "icons.hpp", ".h", "icons"):
        if name == 'my"icons.h' and sys.platform == "win32":
            continue
        code, _, err = run(tool, "build", a, "-o", c, "--header", tmp / name)
        assert code == 2 and "--header" in err and "A-Z a-z 0-9 _ . -" in err and not (tmp / name).exists(), (name, err)
    folder = tmp / "文件夹 1"
    folder.mkdir()
    assert run(tool, "build", a, "-o", c, "--header", folder / "My-icons_2.v1.h") == (0, "", "")      # the folder does not matter
    for args in ((), ("nothing",), ("build",), ("build", a), ("build", a, "-o", c), ("build", a, "-o"), ("build", a, "--allow"), ("build", a, "--header", h), ("build", "--what", a), ("check",), ("check", "--allow", "all", a), ("build", f"@{tmp / 'none'}")):
        assert run(tool, *args)[0] == 2, args
    code, _, err = run(tool, "build", tmp / "none.svg", "-o", c, "--header", h)
    assert code == 1 and "there is no such file" in err
    assert run(tool, "build", a, "-o", tmp / "none" / "x.c", "--header", h)[0] == 2
    assert run(tool, "--version")[0] == 0 and run(tool, "--help")[0] == 0


def main():
    tool = sys.argv[1]
    gallery(tool, "--update" in sys.argv[2:])
    with tempfile.TemporaryDirectory(prefix="svgc ") as td:       # with a blank, as folders have
        build(tool, pathlib.Path(td))
    print("svgc: ok")


if __name__ == "__main__":
    main()
