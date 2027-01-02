#!/usr/bin/env python3
"""iconc from the outside (ADR-0024 section 5): that it draws like resvg, and that its files are what Windows, macOS and the others read.

usage: test_iconc.py <iconc>
SPDX-License-Identifier: MIT
"""
import pathlib
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
RESVG = ROOT / "tests" / "golden" / "ref" / "resvg"
HEAD = '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24">'
# As in tests/golden/golden_svg.c: how many levels a pixel may be outside of the nine around it in the other picture. Two smooth edges lie in
# the same pixel in the first two, and the third one has lines of one pixel.
APART = {"stroke_transform": 28, "use": 14, "curves": 7}


def run(tool, *args):
    r = subprocess.run([tool, *map(str, args)], capture_output=True, timeout=120)
    return r.returncode, r.stdout.decode("utf-8").replace("\r\n", "\n"), r.stderr.decode("utf-8").replace("\r\n", "\n")


def png(data):
    """-> (size, channels, the rows one after the other)"""
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    at, packed, names = 8, b"", []
    while at < len(data):
        n, = struct.unpack(">I", data[at:at + 4])
        kind, body = data[at + 4:at + 8], data[at + 8:at + 8 + n]
        assert struct.unpack(">I", data[at + 8 + n:at + 12 + n])[0] == zlib.crc32(kind + body), kind
        names.append(kind)
        if kind == b"IHDR":
            width, height, depth, color, *rest = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed += body
        at += 12 + n
    assert width == height and depth == 8 and color in (2, 6) and rest == [0, 0, 0]
    assert names[0] == b"IHDR" and names[-1] == b"IEND" and b"IDAT" in names
    step = 3 if color == 2 else 4
    raw, length, out, up = zlib.decompress(packed), width * step, bytearray(), bytearray(width * step)
    assert len(raw) == (length + 1) * height
    for y in range(height):
        kind, line = raw[y * (length + 1)], bytearray(raw[y * (length + 1) + 1:(y + 1) * (length + 1)])
        for x in range(length) if kind else ():
            a, b, c = line[x - step] if x >= step else 0, up[x], up[x - step] if x >= step else 0
            if kind == 4:
                p = a + b - c
                guess = min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]
            else:
                guess = (a, b, (a + b) // 2)[kind - 1]
            line[x] = (line[x] + guess) & 255
        out += line
        up = line
    return width, step, bytes(out)


def like_resvg(tool, folder):
    """The same files as tests/golden/golden_svg.c, and the same measure: a pixel between the darkest and the brightest of nine."""
    for svg in sorted(RESVG.glob("*.svg")):
        size, step, want = png(svg.with_suffix(".png").read_bytes())
        out = folder / "like.png"
        assert run(tool, svg, "--opaque", "#FFFFFF", "--png", size, out) == (0, "", ""), svg.name
        size2, step2, got = png(out.read_bytes())
        assert (size2, step2, step) == (size, 3, 4)
        want = bytes(v for i, v in enumerate(want) if i % 4 != 3)
        assert abs(sum(got) - sum(want)) <= 0.2 * 30000, f"{svg.name}: lighter or darker by {(sum(got) - sum(want)) / 30000:+.3f}"
        for first, other in ((got, want), (want, got)):
            for y in range(size):
                rows = [other[r * size * 3:(r + 1) * size * 3] for r in range(max(y - 1, 0), min(y + 2, size))]
                for x in range(size * 3):
                    near = [row[k] for row in rows for k in (x - 3, x, x + 3) if 0 <= k < size * 3]
                    v, room = first[y * size * 3 + x], APART.get(svg.stem, 5)
                    assert min(near) - room <= v <= max(near) + room, f"{svg.name}: {v} at ({x // 3}, {y}), the other one has {min(near)} to {max(near)}"


def drawing(tool, folder):
    def draw(body, size=24, head=HEAD):
        (folder / "d.svg").write_text(head + body + "</svg>", encoding="utf-8")
        assert run(tool, folder / "d.svg", "--png", size, folder / "d.png") == (0, "", ""), body
        return png((folder / "d.png").read_bytes())[2]

    square = '<path d="M4 4H20V20H4z" fill="none" stroke="#08f" stroke-width="4" stroke-dasharray="%s" stroke-dashoffset="%s"/>'
    plain = draw(square % ("none", 0))
    assert draw(square % ("1000 1", 0)) == plain, "a dash longer than the line leaves the corner whole"
    # One dash goes over the place where the line begins and ends: the corner there is one corner.
    over = draw(square % ("32 32", 16))
    assert over[(2 * 24 + 2) * 4 + 3] == 255, "the first and the last dash are one"
    gap = draw(square % ("32 32", 48))
    assert gap[(2 * 24 + 2) * 4 + 3] == 0 and gap != over
    # An odd number of lengths counts twice.
    for odd in ("6", "9 4 2"):
        assert draw(square % (odd, 3)) == draw(square % (odd + " " + odd, 3)) != plain, f"dashes of {odd}"
    # No cap has a length, and round ones are to be seen.
    assert not any(draw('<path d="M12 12h0" stroke="red" stroke-width="8"/>'))
    assert draw('<path d="M12 12h0" stroke="red" stroke-width="8" stroke-linecap="round"/>')[(12 * 24 + 12) * 4 + 3] == 255
    # A mask counts only in its own rectangle, whatever is drawn beyond it.
    masked = draw('<mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="12" height="24"><rect width="24" height="24" fill="#fff"/></mask>'
                  '<rect width="24" height="24" fill="#123456" mask="url(#m)"/>')
    assert masked[12 * 24 * 4:12 * 24 * 4 + 12 * 4] == b"\x12\x34\x56\xff" * 12 and not any(masked[12 * 24 * 4 + 12 * 4:13 * 24 * 4]), "a mask has an end"
    # A gradient from a point to the same point is its last color, also when it repeats.
    for spread in ("pad", "repeat", "reflect"):
        flat = draw(f'<linearGradient id="g" gradientUnits="userSpaceOnUse" x1="6" y1="6" x2="6" y2="6" spreadMethod="{spread}"><stop stop-color="#f00"/>'
                    '<stop offset="1" stop-color="#123456"/></linearGradient><rect width="24" height="24" fill="url(#g)"/>')
        assert flat == b"\x12\x34\x56\xff" * (24 * 24), f"{spread}: a gradient without a length"
    # Twice as wide as high: it stands in the middle, and nothing above and below.
    wide = draw('<rect width="24" height="12" fill="#123456"/>', 24, '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="12">')
    assert not any(wide[:6 * 24 * 4]) and not any(wide[18 * 24 * 4:]) and wide[6 * 24 * 4:18 * 24 * 4] == b"\x12\x34\x56\xff" * (12 * 24)


def ico(tool, folder):
    sizes = [16, 20, 24, 32, 40, 48, 64, 256]
    args = [v for s in sizes for v in ("--png", s, folder / f"{s}.png")]
    assert run(tool, RESVG / "illustration.svg", "--ico", folder / "app.ico", *args) == (0, "", "")
    data = (folder / "app.ico").read_bytes()
    assert struct.unpack("<HHH", data[:6]) == (0, 1, len(sizes))
    end = 6 + 16 * len(sizes)
    for i, size in enumerate(sizes):
        w, h, colors, zero, planes, bits, count, at = struct.unpack("<BBBBHHII", data[6 + 16 * i:22 + 16 * i])
        assert (w, h, colors, zero, planes, bits, at) == (size % 256, size % 256, 0, 0, 1, 32, end)
        end, want = at + count, png((folder / f"{size}.png").read_bytes())
        if size == 256:
            assert png(data[at:end]) == want
            continue
        assert struct.unpack("<IiiHHIIiiII", data[at:at + 40]) == (40, size, size * 2, 1, 32, 0, count - 40, 0, 0, 0, 0)
        row = (size + 31) // 32 * 4
        assert count == 40 + size * size * 4 + row * size
        for y in range(size):
            for x in range(size):
                r, g, b, a = want[2][(y * size + x) * 4:(y * size + x) * 4 + 4]
                up = size - 1 - y
                assert data[at + 40 + (up * size + x) * 4:][:4] == bytes((b, g, r, a))
                assert (data[at + 40 + size * size * 4 + up * row + x // 8] >> (7 - x % 8) & 1) == (a == 0)
    assert end == len(data)


def icns(tool, folder):
    assert run(tool, RESVG / "illustration.svg", "--icns", folder / "app.icns", "--png", 16, folder / "16.png") == (0, "", "")
    data = (folder / "app.icns").read_bytes()
    assert data[:4] == b"icns" and struct.unpack(">I", data[4:8])[0] == len(data)
    at, parts = 8, {}
    while at < len(data):
        n, = struct.unpack(">I", data[at + 4:at + 8])
        parts[data[at:at + 4]] = data[at + 8:at + n]
        at += n
    assert at == len(data)
    want = {b"ic11": 32, b"ic12": 64, b"ic07": 128, b"ic13": 256, b"ic08": 256, b"ic14": 512, b"ic09": 512, b"ic10": 1024}
    assert set(parts) == {b"ic04", b"ic05", *want}
    for name, size in want.items():
        assert struct.unpack(">II", parts[name][16:24]) == (size, size), name
    for name, size, other in ((b"ic04", 16, (folder / "16.png").read_bytes()), (b"ic05", 32, parts[b"ic11"])):
        body, out, i = parts[name], bytearray(), 4
        assert body[:4] == b"ARGB"
        while i < len(body):
            if body[i] < 128:
                out += body[i + 1:i + 2 + body[i]]
                i += 2 + body[i]
            else:
                out += body[i + 1:i + 2] * (body[i] - 125)
                i += 2
        assert len(out) == size * size * 4
        planes = [out[k * size * size:(k + 1) * size * size] for k in (1, 2, 3, 0)]
        assert bytes(v for pixel in zip(*planes) for v in pixel) == png(other)[2], name


def from_png(tool, folder):
    """Each pixel is the average of 16 x 16; what cannot be seen does not change the color."""
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    def write(path, width, height, pixel):
        rows = b"".join(b"\0" + b"".join(pixel(x, y) for x in range(width)) for y in range(height))
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 1))
                         + chunk(b"IEND", b""))

    source = folder / "in.png"
    write(source, 1024, 512, lambda x, y: b"\xc8\x64\x32\xff" if x % 16 < 8 else b"\x00\xff\x00\x00")
    assert run(tool, source, "--png", 64, folder / "out.png", "--margin", 25, "--png", 64, folder / "small.png") == (0, "", "")
    out, small = png((folder / "out.png").read_bytes())[2], png((folder / "small.png").read_bytes())[2]
    assert out == bytes(16 * 64 * 4) + b"\xc8\x64\x32\x80" * (32 * 64) + bytes(16 * 64 * 4)
    for y in range(64):            # the margin: 16 pixels on each side, and the picture is half as large
        line = small[y * 256:(y + 1) * 256]
        assert line == (bytes(64) + b"\xc8\x64\x32\x80" * 32 + bytes(64) if 24 <= y < 40 else bytes(256)), y
    write(source, 1023, 1023, lambda x, y: b"\xff\xff\xff\xff")
    code, _, err = run(tool, source, "--png", 64, folder / "no.png")
    assert code == 1 and "1023 x 1023" in err and not (folder / "no.png").exists()


def android(tool, folder):
    res = folder / "res"
    assert run(tool, RESVG / "illustration.svg", "--android", res, "--opaque", "#0A64c8", "--android", folder / "res2", "--margin", 20, "--png", 108,
               folder / "108.png") == (0, "", "")
    names = {"mdpi": 108, "hdpi": 162, "xhdpi": 216, "xxhdpi": 324, "xxxhdpi": 432}
    files = sorted(p.relative_to(res).as_posix() for p in res.rglob("*") if p.is_file())
    assert files == sorted([f"mipmap-{n}/ic_launcher_foreground.png" for n in names] + ["mipmap-anydpi-v26/ic_launcher.xml", "values/ic_launcher_background.xml"])
    for name, size in names.items():
        got, step, rows = png((res / f"mipmap-{name}" / "ic_launcher_foreground.png").read_bytes())
        edge = size // 5
        assert (got, step) == (size, 4) and not any(rows[:edge * size * 4]), name      # what a launcher cuts off is empty
    assert (res / "mipmap-mdpi" / "ic_launcher_foreground.png").read_bytes() == (folder / "res2" / "mipmap-mdpi" / "ic_launcher_foreground.png").read_bytes()
    icon = ET.parse(res / "mipmap-anydpi-v26" / "ic_launcher.xml").getroot()
    assert icon.tag == "adaptive-icon" and [e.attrib.popitem()[1] for e in icon] == ["@color/ic_launcher_background", "@mipmap/ic_launcher_foreground"]
    for where, color in ((res, "#ffffff"), (folder / "res2", "#0a64c8")):
        assert ET.parse(where / "values" / "ic_launcher_background.xml").getroot().findtext("color") == color


def wrong(tool, folder):
    picture = RESVG / "holes.svg"
    for args, text in (([], "iconc PICTURE"), ([picture], "which files?"), ([picture, "--ico"], "missing after --ico"), ([picture, "--gif", "a.gif"], "--gif"),
                       ([picture, "--png", "0", "a.png"], "1 to 2048"), ([picture, "--png", "16x", "a.png"], "1 to 2048"),
                       ([picture, "--margin", "46", "--ico", "a.ico"], "0 to 45"), ([picture, "--opaque", "white", "--ico", "a.ico"], "#ffffff")):
        code, out, err = run(tool, *args)
        assert code == 2 and out == "" and text in err, (args, err)
    for path, text in ((folder / "nothing.svg", "cannot be read"), (pathlib.Path(__file__), "neither")):
        code, _, err = run(tool, path, "--ico", folder / "no.ico")
        assert code == 1 and text in err, err
    # What Lunivect does not draw is said, with the place, and nothing is written.
    source = folder / "text.svg"
    source.write_text(HEAD + '<rect width="9" height="9"/>\n<text>A</text></svg>', encoding="utf-8")
    code, _, err = run(tool, source, "--ico", folder / "no.ico")
    assert code == 1 and ":2:1: not drawn:" in err and not (folder / "no.ico").exists(), err
    assert run(tool, source, "--allow", "--ico", folder / "new" / "图标" / "yes.ico") == (0, "", "")
    assert (folder / "new" / "图标" / "yes.ico").stat().st_size > 10000
    assert run(tool, "--version")[:2][0] == 0 and run(tool, "--help")[1].startswith("iconc ")


def main():
    tool = sys.argv[1]
    for test in (like_resvg, drawing, ico, icns, android, from_png, wrong):
        with tempfile.TemporaryDirectory(prefix="iconc ") as folder:      # with a blank, as folders have
            test(tool, pathlib.Path(folder))
            print(f"iconc: {test.__name__} ok", flush=True)


if __name__ == "__main__":
    main()
