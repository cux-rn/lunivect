"""Make the pictures of tests/image/test_image_color.c (RFC-0055 section 15) and what they have to become.

SPDX-License-Identifier: MIT

    python tests/image/make_color_images.py

writes tests/image/data/color/*.png, *.jpg, *.webp and tests/image/image_color_expected.h. The expected values are worked out here
from the numbers in the standards, with Python floats and not with a line of src/image/: this file is the second opinion.
Needs Pillow for the JPEG and WebP files.
"""
import io
import math
import os
import struct
import zlib

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "data", "color")

# ---- matrices ------------------------------------------------------------------------------------


def mul(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)] for r in range(3)]


def apply(m, v):
    return [sum(m[r][k] * v[k] for k in range(3)) for r in range(3)]


def inv(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def xyz(x, y):
    return [x / y, 1.0, (1.0 - x - y) / y]


def rgb_to_xyz(xy):
    p = [xyz(*xy[k]) for k in range(3)]
    m = [[p[c][r] for c in range(3)] for r in range(3)]
    s = apply(inv(m), xyz(*xy[3]))
    return [[m[r][c] * s[c] for c in range(3)] for r in range(3)]


BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def adapt(white_from, white_to):
    a, b = apply(BRADFORD, white_from), apply(BRADFORD, white_to)
    scale = [[b[0] / a[0], 0, 0], [0, b[1] / a[1], 0], [0, 0, b[2] / a[2]]]
    return mul(inv(BRADFORD), mul(scale, BRADFORD))


D50 = [0.9642, 1.0, 0.8249]
D65 = (0.3127, 0.3290)
SRGB = [(0.640, 0.330), (0.300, 0.600), (0.150, 0.060), D65]
P3 = [(0.680, 0.320), (0.265, 0.690), (0.150, 0.060), D65]
ADOBE = [(0.640, 0.330), (0.210, 0.710), (0.150, 0.060), D65]
BT2020 = [(0.708, 0.292), (0.170, 0.797), (0.131, 0.046), D65]
XYZ_TO_SRGB = inv(rgb_to_xyz(SRGB))


def to_srgb(xy):
    return mul(XYZ_TO_SRGB, mul(adapt(xyz(*xy[3]), xyz(*D65)), rgb_to_xyz(xy)))


def colorants(xy):   # in the connection space of ICC
    return mul(adapt(xyz(*xy[3]), D50), rgb_to_xyz(xy))


# ---- curves --------------------------------------------------------------------------------------


def srgb_decode(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def srgb_encode(v):
    a = abs(v)
    e = a * 12.92 if a <= 0.0031308 else 1.055 * a ** (1 / 2.4) - 0.055
    return math.copysign(e, v)


M1, M2, C1, C2, C3 = 2610 / 16384, 2523 / 32, 3424 / 4096, 2413 / 128, 2392 / 128


def pq_eotf(e):   # cd/m2
    p = e ** (1 / M2)
    return 10000.0 * (max(p - C1, 0.0) / (C2 - C3 * p)) ** (1 / M1)


def pq_inverse(nits):
    y = (nits / 10000.0) ** M1
    return ((C1 + C2 * y) / (1 + C3 * y)) ** M2


def hlg_scene(e):
    a, b, c = 0.17883277, 0.28466892, 0.55991073
    return e * e / 3 if e <= 0.5 else (math.exp((e - c) / a) + b) / 12


def eetf(nits, peak, target):   # BT.2390-11 section 5.4.1, black at 0
    top = pq_inverse(peak)
    e1, m = pq_inverse(nits) / top, pq_inverse(target) / top
    if m >= 1.0:
        return nits
    ks = max(1.5 * m - 0.5, 0.0)
    if e1 <= ks:
        return nits
    t = (min(e1, 1.0) - ks) / (1 - ks)
    e2 = (2 * t ** 3 - 3 * t ** 2 + 1) * ks + (t ** 3 - 2 * t ** 2 + t) * (1 - ks) + (-2 * t ** 3 + 3 * t ** 2) * m
    return pq_eotf(e2 * top)


# ---- profiles ------------------------------------------------------------------------------------


def s15(v):
    return struct.pack(">i", int(round(v * 65536)))


def tag_xyz(v):
    return b"XYZ \0\0\0\0" + b"".join(s15(c) for c in v)


def curv(values):
    return b"curv\0\0\0\0" + struct.pack(">I", len(values)) + b"".join(struct.pack(">H", v) for v in values)


def para(kind, values):
    return b"para\0\0\0\0" + struct.pack(">HH", kind, 0) + b"".join(s15(v) for v in values)


def profile(tags, space=b"RGB ", pcs=b"XYZ ", version=4, cls=b"mntr"):
    data, table, body = b"", b"", b""
    start = 128 + 4 + 12 * len(tags)
    for name, content in tags:
        while (start + len(body)) % 4:
            body += b"\0"
        table += name + struct.pack(">II", start + len(body), len(content))
        body += content
    total = start + len(body)
    data = struct.pack(">I", total) + b"\0\0\0\0" + bytes([version, 0x20 if version == 2 else 0x40, 0, 0]) + cls + space + pcs
    data += struct.pack(">6H", 2026, 1, 1, 0, 0, 0) + b"acsp" + b"\0" * 28
    data += s15(D50[0]) + s15(D50[1]) + s15(D50[2])
    data = data.ljust(128, b"\0")
    return data + struct.pack(">I", len(tags)) + table + body


def matrix_profile(xy, curves, version=4, extra=(), white=1.0):
    m = colorants(xy)
    tags = [(b"wtpt", tag_xyz(D50))]
    for i, n in enumerate((b"r", b"g", b"b")):
        tags.append((n + b"XYZ", tag_xyz([m[r][i] * white for r in range(3)])))
    for i, n in enumerate((b"r", b"g", b"b")):
        tags.append((n + b"TRC", curves[i % len(curves)]))
    return profile(tags + list(extra), version=version)


SRGB_PARA = [2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045]

# ---- pictures ------------------------------------------------------------------------------------

# Greys, ramps, the corners of the cube, skin and sky, and a few with alpha: 16 colours of 16 bits, of which files with 8 have the
# high byte.
PICTURE = [(0, 0, 0, 255), (255, 255, 255, 255), (128, 128, 128, 255), (17, 17, 17, 255),
           (255, 255, 0, 255), (0, 255, 0, 255), (0, 255, 255, 255), (0, 0, 255, 255),   # each differs from the last in one channel
           (255, 0, 255, 255), (255, 0, 0, 255), (224, 172, 140, 255), (96, 150, 220, 255),
           (200, 40, 60, 128), (30, 160, 90, 64), (5, 9, 2, 200), (250, 251, 247, 0)]
GREY = [(v, v, v, a) for v, a in ((0, 255), (255, 255), (128, 255), (17, 255), (1, 255), (2, 255), (64, 255), (200, 255),
                                  (230, 255), (99, 255), (40, 255), (180, 255), (128, 128), (60, 64), (222, 200), (90, 0))]


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)


def png(chunks, pixels=PICTURE, depth=8, color=6, before=b"", after=b""):
    raw = b""
    for y in range(4):
        raw += b"\0"
        for p in pixels[y * 4:y * 4 + 4]:
            values = p if color == 6 else p[:3] if color == 2 else (p[0], p[3]) if color == 4 else p[:1]
            raw += b"".join(struct.pack(">H", v) if depth == 16 else bytes([v]) for v in values)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, depth, color, 0, 0, 0)) + before + \
        b"".join(chunk(k, d) for k, d in chunks) + chunk(b"IDAT", zlib.compress(raw, 9)) + after + chunk(b"IEND", b"")


def iccp(p):
    return b"iCCP", b"test\0\0" + zlib.compress(p, 9)


CASES = []   # (file, source, ignored, convert, wide, hdr, max nits, expected sRGB or None, expected wide or None)


def write(name, data):
    with open(os.path.join(OUT, name), "wb") as f:
        f.write(data)


def add(name, data, source, pixels=PICTURE, curves=None, matrix=None, ignored=False, wide=False, hdr=None, max_nits=0.0, depth=8,
        order=None):
    """`curves`: stored value 0..1 to light, one or three. `hdr`: 'pq' or 'hlg'."""
    write(name, data)
    full = 65535.0 if depth == 16 else 255.0
    small, large = None, None
    if curves is not None:
        small, large = [], []
        for p in pixels:
            v = [curves[i % len(curves)](p[i] / full) for i in range(3)]
            if hdr is None:
                v = apply(matrix, v)
                large.append([srgb_encode(c) for c in v] + [p[3] / full])
                small.append([min(max(int(math.floor(srgb_encode(c) * 255 + 0.5)), 0), 255) for c in v])
            else:
                # to cd/m2 in the primaries of the file; the screen of HLG has 1000 and a system gamma of 1.2
                if hdr == "hlg":
                    y = sum(a * b for a, b in zip((0.2126, 0.7152, 0.0722), apply(matrix, v)))
                    v = [c * 1000.0 * (y ** 0.2 if y > 0 else 0.0) for c in v]
                large.append([srgb_encode(c / 203.0) for c in apply(matrix, v)] + [p[3] / full])
                most = max(v)
                k = eetf(min(most, max_nits), max_nits, 203.0) / most if most > 0 else 0.0
                s = apply(matrix, [c * k / 203.0 for c in v])
                y = sum(a * b for a, b in zip((0.2126, 0.7152, 0.0722), s))
                low = min(s)
                if low < 0:
                    t = y / (y - low) if y > 0 else 0.0
                    s = [y + (c - y) * t for c in s]
                small.append([min(max(int(math.floor(srgb_encode(c) * 255 + 0.5)), 0), 255) for c in s])
            small[-1].append(p[3] >> 8 if depth == 16 else p[3])
        if order is None and not wide and hdr is None and depth == 8:
            large = None
    CASES.append((name, source, ignored, curves is not None, wide, hdr is not None, max_nits, small, large))


def deepen(pixels):
    return [tuple(min(c * 257 + (31 * i + 77 * k) % 200, 65535) if 0 < c < 255 else c * 257 for k, c in enumerate(p))
            for i, p in enumerate(pixels)]


def jpeg(pixels, icc, mode="RGB"):
    # Blocks of 8 x 8 of one colour each: what JPEG does to them is within the 1 that the test allows (see there).
    im = Image.new(mode, (32, 32))
    for i, p in enumerate(pixels):
        im.paste(p[:3] if mode == "RGB" else p[0], ((i % 4) * 8, (i // 4) * 8, (i % 4) * 8 + 8, (i // 4) * 8 + 8))
    f = io.BytesIO()
    im.save(f, "JPEG", quality=100, subsampling=0, **({"icc_profile": icc} if icc else {}))
    im2 = Image.open(io.BytesIO(f.getvalue())).convert("RGB")
    return f.getvalue(), [im2.getpixel(((i % 4) * 8 + 3, (i // 4) * 8 + 3)) + (255,) for i in range(16)]


def main():
    os.makedirs(OUT, exist_ok=True)
    m_p3, m_adobe, m_2020 = to_srgb(P3), to_srgb(ADOBE), to_srgb(BT2020)
    ident = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
    s = [srgb_decode]
    p3 = matrix_profile(P3, [para(3, SRGB_PARA)])
    gamma22 = [lambda v: v ** (563 / 256)]

    # Matrix and curves, each kind of curve
    add("p3_para3.png", png([iccp(p3)]), 3, curves=s, matrix=m_p3, wide=True)
    add("adobe_curv1.png", png([iccp(matrix_profile(ADOBE, [curv([563])], version=2))]), 3, curves=gamma22, matrix=m_adobe, wide=True)
    add("p3_curv0.png", png([iccp(matrix_profile(P3, [curv([])], version=2))]), 3, curves=[lambda v: v], matrix=m_p3, wide=True)
    add("p3_table.png", png([iccp(matrix_profile(P3, [curv([round(srgb_decode(i / 1023) * 65535) for i in range(1024)])], version=2))]), 3,
        curves=s, matrix=m_p3, wide=True)
    add("p3_para0.png", png([iccp(matrix_profile(P3, [para(0, [1.8])]))]), 3, curves=[lambda v: v ** 1.8],
        matrix=m_p3, wide=True)
    # 1: (a x + b)^g from -b/a; 2: the same + c, and c below; 4: 3 with two offsets
    add("p3_para1.png", png([iccp(matrix_profile(P3, [para(1, [2.0, 1.25, -0.25])]))]), 3,
        curves=[lambda v: (1.25 * v - 0.25) ** 2 if v >= 0.2 else 0.0], matrix=m_p3, wide=True)
    add("p3_para2.png", png([iccp(matrix_profile(P3, [para(2, [2.0, 1.125, -0.25, 0.125])]))]), 3,
        curves=[lambda v: (1.125 * v - 0.25) ** 2 + 0.125 if v >= 0.25 / 1.125 else 0.125], matrix=m_p3, wide=True)
    add("p3_para4.png", png([iccp(matrix_profile(P3, [para(4, [2.0, 0.875, 0.0625, 0.25, 0.25, 0.0625, 0.03125])]))]), 3,
        curves=[lambda v: (0.875 * v + 0.0625) ** 2 + 0.0625 if v >= 0.25 else 0.25 * v + 0.03125], matrix=m_p3, wide=True)
    # Each channel a curve of its own
    add("p3_three.png", png([iccp(matrix_profile(P3, [para(0, [1.5]), para(0, [2.0]), para(0, [2.5])]))]), 3,
        curves=[lambda v: v ** 1.5, lambda v: v ** 2.0, lambda v: v ** 2.5], matrix=m_p3, wide=True)
    # The colorants add up to a white that is a little darker than white: as rounded ones do, but more of it
    add("p3_white.png", png([iccp(matrix_profile(P3, [para(3, SRGB_PARA)], white=0.985))]), 3, curves=s, matrix=m_p3, wide=True)
    # Smaller than sRGB: 8 bits are enough for lnv_image_color_wide too
    small = [(0.600, 0.340), (0.310, 0.570), (0.160, 0.080), D65]
    add("small.png", png([iccp(matrix_profile(small, [para(3, SRGB_PARA)]))]), 3, curves=s, matrix=to_srgb(small))
    # Grey
    add("gray_xyz.png", png([iccp(profile([(b"kTRC", curv([0x01CD]))], space=b"GRAY"))], pixels=GREY, color=4), 3, pixels=GREY,
        curves=[lambda v: v ** (0x01CD / 256)], matrix=ident)

    def from_l(v):
        t = (v * 100 + 16) / 116
        return t ** 3 if t > 6 / 29 else 3 * (6 / 29) ** 2 * (t - 4 / 29)
    add("gray_lab.png", png([iccp(profile([(b"kTRC", curv([]))], space=b"GRAY", pcs=b"Lab "))], pixels=GREY, color=4), 3, pixels=GREY,
        curves=[from_l], matrix=ident)
    # A grey profile in a picture with colours, and the other way round
    add("gray_in_rgb.png", png([iccp(profile([(b"kTRC", curv([0x0200]))], space=b"GRAY"))]), 3, ignored=True)
    add("rgb_in_gray.png", png([iccp(p3)], pixels=GREY, color=4), 3, pixels=GREY, curves=s, matrix=m_p3, wide=True)

    # gAMA and cHRM
    def chrm(xy):
        return b"cHRM", b"".join(struct.pack(">I", round(v * 100000)) for v in [*xy[3], *xy[0], *xy[1], *xy[2]])
    add("gama22.png", png([(b"gAMA", struct.pack(">I", 45000 - 700))]), 2, curves=[lambda v: v ** (100000 / 44300)], matrix=ident)
    add("gama18.png", png([(b"gAMA", struct.pack(">I", 55556)), chrm(ADOBE)]), 2, curves=[lambda v: v ** (100000 / 55556)], matrix=m_adobe,
        wide=True)
    add("chrm.png", png([chrm(P3)]), 2, curves=s, matrix=m_p3, wide=True)
    add("gama_srgb.png", png([(b"gAMA", struct.pack(">I", 45455)), chrm(SRGB)]), 2)

    # cICP
    add("cicp_p3.png", png([(b"cICP", bytes([12, 13, 0, 1]))]), 4, curves=s, matrix=m_p3, wide=True)
    add("cicp_2020.png", png([(b"cICP", bytes([9, 14, 0, 1]))]), 4, curves=s, matrix=m_2020, wide=True)
    add("cicp_linear.png", png([(b"cICP", bytes([1, 8, 0, 1]))]), 4, curves=[lambda v: v], matrix=ident)
    deep = deepen(PICTURE)
    add("cicp_pq.png", png([(b"cICP", bytes([9, 16, 0, 1])), (b"mDCV", b"\0" * 16 + struct.pack(">II", 40000000, 50)),
                            (b"cLLI", struct.pack(">II", 20000000, 4000000))], pixels=deep, depth=16), 4, pixels=deep, curves=[pq_eotf],
        matrix=m_2020, wide=True, hdr="pq", max_nits=2000.0, depth=16)
    add("cicp_pq8.png", png([(b"mDCV", b"\0" * 16 + struct.pack(">II", 40000000, 50)), (b"cICP", bytes([12, 16, 0, 1]))]), 4,
        curves=[pq_eotf], matrix=m_p3, wide=True, hdr="pq", max_nits=4000.0)
    add("cicp_hlg.png", png([(b"cICP", bytes([9, 18, 0, 1]))]), 4, curves=[hlg_scene], matrix=m_2020, wide=True, hdr="hlg", max_nits=1000.0)
    add("icc_cicp.png", png([iccp(matrix_profile(ADOBE, [curv([563])], extra=[(b"cicp", b"cicp\0\0\0\0" + bytes([12, 13, 0, 1]))]))]), 4,
        curves=s, matrix=m_p3, wide=True)

    # 16 bits
    write("deep.png", png([], pixels=deep, depth=16))
    add("deep_p3.png", png([iccp(p3)], pixels=deep, depth=16), 3, pixels=deep, curves=s, matrix=m_p3, wide=True, depth=16)

    # p3_para3.png at half the size, scaled before the colours are converted: what the provider has to do
    half = []
    for i in range(4):
        block = [PICTURE[(i // 2) * 8 + (i % 2) * 2 + d] for d in (0, 1, 4, 5)]
        sums = [sum((c[k] * c[3] + 127) // 255 if k < 3 else c[3] for c in block) / 4 for k in range(4)]
        a = int(sums[3] + 0.5)
        half.append([min((int(v + 0.5) * 255 + a // 2) // a, 255) for v in sums[:3]] + [a])
    write("p3_half.png", png([iccp(p3)], pixels=[tuple(half[(i // 8) * 2 + (i % 4) // 2]) for i in range(16)]))

    # sRGB in several ways: nothing may change
    add("srgb_chunk.png", png([(b"sRGB", b"\0")]), 1)
    add("srgb_para.png", png([iccp(matrix_profile(SRGB, [para(3, SRGB_PARA)]))]), 1)
    add("srgb_table.png", png([iccp(matrix_profile(SRGB, [curv([round(srgb_decode(i / 1023) * 65535) for i in range(1024)])], version=2))]), 1)
    add("none.png", png([]), 0)

    # Profiles that are not read
    lut = struct.pack(">BBBB", 3, 3, 2, 0) + b"".join(s15(v) for v in (1, 0, 0, 0, 1, 0, 0, 0, 1))
    mft1 = b"mft1\0\0\0\0" + lut + bytes(range(256)) * 3 + bytes(24) + bytes(range(256)) * 3
    mft2 = b"mft2\0\0\0\0" + lut + struct.pack(">HH", 2, 2) + struct.pack(">2H", 0, 65535) * 3 + bytes(48) + struct.pack(">2H", 0, 65535) * 3
    mab = b"mAB \0\0\0\0" + bytes([3, 3, 0, 0]) + struct.pack(">5I", 32, 0, 0, 0, 0) + curv([]) * 3
    for name, t in (("mft1", mft1), ("mft2", mft2), ("mab", mab)):
        add("lut_%s.png" % name, png([iccp(profile([(b"A2B0", t)], pcs=b"Lab ", version=4 if name == "mab" else 2))]), 3, ignored=True)
    add("cmyk.png", png([iccp(profile([(b"A2B0", mft1)], space=b"CMYK", pcs=b"Lab ", cls=b"prtr"))]), 3, ignored=True)

    # Four that contradict each other, in the opposite order of what counts
    write("all.png", png([chrm(P3), (b"gAMA", struct.pack(">I", 55556)), (b"sRGB", b"\0"),
                          iccp(matrix_profile(ADOBE, [curv([563])], version=2)), (b"cICP", bytes([9, 13, 0, 1]))]))

    # More than says how large it is, after 1000 bytes that are fine: nothing after the size is unpacked
    write("bomb.png", png([(b"iCCP", b"test\0\0" + zlib.compress(p3 + b"\0" * (8 << 20), 9))]))
    huge = struct.pack(">I", (4 << 20) + 1) + p3[4:]
    write("huge.png", png([(b"iCCP", b"test\0\0" + zlib.compress(huge.ljust((4 << 20) + 1, b"\0"), 9))]))

    # JPEG and WebP
    data, seen = jpeg(PICTURE, matrix_profile(P3, [curv([563])], version=2))
    add("p3.jpg", data, 3, pixels=seen, curves=gamma22, matrix=m_p3, wide=True)
    data, seen = jpeg(GREY, profile([(b"kTRC", curv([0x0180]))], space=b"GRAY"), mode="L")
    add("gray.jpg", data, 3, pixels=seen, curves=[lambda v: v ** 1.5], matrix=ident)
    # In three segments, as those are written that are longer than 64 KB, and not in their order
    data, seen = jpeg(PICTURE, None)
    whole = matrix_profile(P3, [curv([563])], version=2)
    parts = [(1, whole[:200]), (3, whole[333:]), (2, whole[200:333])]
    segments = b"".join(b"\xff\xe2" + struct.pack(">H", 16 + len(part)) + b"ICC_PROFILE\0" + bytes([n, 3]) + part for n, part in parts)
    add("p3_parts.jpg", data[:2] + segments + data[2:], 3, pixels=seen, curves=gamma22, matrix=m_p3, wide=True)
    im = Image.new("RGBA", (4, 4))
    im.putdata(PICTURE)
    f = io.BytesIO()
    im.save(f, "WEBP", lossless=True, exact=True, icc_profile=p3)
    add("p3.webp", f.getvalue(), 3, curves=s, matrix=m_p3, wide=True)

    # Two frames, of which the second is a part and lies over the first
    raw1 = b"".join(b"\0" + b"".join(bytes(p) for p in PICTURE[y * 4:y * 4 + 4]) for y in range(4))
    raw2 = b"".join(b"\0" + bytes((10, 200, 30, 255)) * 2 for _ in range(2))
    apng = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0)) + chunk(*iccp(p3)) + \
        chunk(b"acTL", struct.pack(">II", 2, 0)) + chunk(b"fcTL", struct.pack(">IIIIIHHBB", 0, 4, 4, 0, 0, 1, 10, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw1, 9)) + chunk(b"fcTL", struct.pack(">IIIIIHHBB", 1, 2, 2, 1, 1, 1, 10, 0, 0)) + \
        chunk(b"fdAT", struct.pack(">I", 2) + zlib.compress(raw2, 9)) + chunk(b"IEND", b"")
    write("p3_anim.png", apng)

    lines = ["/* Made by make_color_images.py: what the files in data/color have to become. SPDX-License-Identifier: MIT */",
             "#ifndef LNV_TESTS_IMAGE_COLOR_EXPECTED_H", "#define LNV_TESTS_IMAGE_COLOR_EXPECTED_H", "", "#include <stdbool.h>",
             "#include <stddef.h>", "#include <stdint.h>", "", "typedef struct ColorCase {",
             "    const char *file;", "    uint32_t source;", "    bool ignored, convert, wide, hdr;", "    float max_nits;",
             "    const uint8_t (*srgb)[4];    /* 16 pixels, straight; NULL: as they are in the file */",
             "    const float (*extended)[4];  /* ... in extended sRGB; NULL: 8 bits do */", "} ColorCase;", ""]
    rows = []
    for name, source, ignored, convert, wide, hdr, nits, small_px, large_px in CASES:
        base = name.replace(".", "_")
        a = b = "NULL"
        if small_px is not None:
            a = "k_%s_8" % base
            lines.append("static const uint8_t %s[16][4] = {" % a)
            for i in range(0, 16, 4):
                lines.append("    " + ", ".join("{%s}" % ", ".join("%du" % v for v in p) for p in small_px[i:i + 4]) + ",")
            lines.append("};")
        if large_px is not None:
            b = "k_%s_f" % base
            lines.append("static const float %s[16][4] = {" % b)
            for i in range(0, 16, 2):
                lines.append("    " + ", ".join("{%s}" % ", ".join("%.6ff" % (v + 0.0) for v in p) for p in large_px[i:i + 2]) + ",")
            lines.append("};")
        flags = ", ".join("true" if v else "false" for v in (ignored, convert, wide, hdr))
        rows.append('    {"%s", %du, %s, %.1ff, %s, %s},' % (name, source, flags, nits, a, b))
    lines += ["", "static const ColorCase k_color_cases[] = {"] + rows + ["};", "", "#endif", ""]
    with open(os.path.join(HERE, "image_color_expected.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(len(CASES), "cases,", sum(os.path.getsize(os.path.join(OUT, n)) for n in os.listdir(OUT)), "bytes of files")


if __name__ == "__main__":
    main()
