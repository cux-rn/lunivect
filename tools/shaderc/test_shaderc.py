#!/usr/bin/env python3
"""Self-test for shaderc's DXBC reflection and rules, on synthetic containers (no fxc needed).

Run: python tools/shaderc/test_shaderc.py      (CI runs it in the "Repository checks" job)
On Windows with fxc available, an end-to-end case also compiles a small shader.
SPDX-License-Identifier: MIT
"""
import json
import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import shaderc  # noqa: E402

SIT_CBUFFER, SIT_TEXTURE, SIT_SAMPLER, SIT_UAV = 0, 2, 3, 4


def strings_blob(names, base):
    """Pack NUL-terminated names; return (bytes, {name: absolute offset})."""
    out, offs = b"", {}
    for n in names:
        offs[n] = base + len(out)
        out += n.encode() + b"\0"
    return out, offs


def make_rdef(resources, cbuffers):
    """resources: [(name, type, bind_point, bind_count)], cbuffers: [(name, size)]."""
    header = 28
    res_off = header
    cb_off = res_off + 32 * len(resources)
    names_off = cb_off + 24 * len(cbuffers)
    names, offs = strings_blob(sorted({r[0] for r in resources} | {c[0] for c in cbuffers}), names_off)
    data = struct.pack("<IIII", len(cbuffers), cb_off, len(resources), res_off) + struct.pack("<II", 0x05000000, 0) + struct.pack("<I", 0)
    for name, sit, bp, bc in resources:
        data += struct.pack("<8I", offs[name], sit, 5, 4, 0, bp, bc, 0)
    for name, size in cbuffers:
        data += struct.pack("<6I", offs[name], 2, 0, size, 0, 0)
    return data + names


def make_isgn(elements):
    """elements: [(semantic, index, system_value)]."""
    base = 8 + 24 * len(elements)
    names, offs = strings_blob(sorted({e[0] for e in elements}), base)
    data = struct.pack("<II", len(elements), 8)
    for reg, (sem, idx, sv) in enumerate(elements):
        data += struct.pack("<5I", offs[sem], idx, sv, 3, reg) + bytes([3, 3, 0, 0])
    return data + names


def make_dxbc(chunks):
    """chunks: {fourcc: data} -> container bytes."""
    items = list(chunks.items())
    header = 32 + 4 * len(items)
    offsets, body = [], b""
    for fourcc, data in items:
        offsets.append(header + len(body))
        body += fourcc.encode() + struct.pack("<I", len(data)) + data
    total = header + len(body)
    return b"DXBC" + bytes(16) + struct.pack("<III", 1, total, len(items)) + b"".join(struct.pack("<I", o) for o in offsets) + body


SPEC = {"bindings": {"Params": {"group": 0, "binding": 0}, "tex": {"group": 1, "binding": 0}, "smp": {"group": 1, "binding": 1}}}
SPEC_PATH = pathlib.Path("test.shader.json")


class ReflectTest(unittest.TestCase):
    def reflect(self, resources, cbuffers=(), inputs=None, stage="fragment", spec=SPEC):
        chunks = {"RDEF": make_rdef(resources, list(cbuffers))}
        if inputs is not None:
            chunks["ISGN"] = make_isgn(inputs)
        return shaderc.reflect(SPEC_PATH, spec, stage, "main", make_dxbc(chunks))

    def assertRaisesMsg(self, fragment, fn, *args, **kw):
        with self.assertRaises(shaderc.ShaderError) as cm:
            fn(*args, **kw)
        self.assertIn(fragment, str(cm.exception))

    def test_bindings_and_slots(self):
        decls = self.reflect([("Params", SIT_CBUFFER, 3, 1), ("tex", SIT_TEXTURE, 5, 1), ("smp", SIT_SAMPLER, 2, 1)],
                             [("Params", 48)])
        self.assertEqual(decls, [(0, 0, "LNV_GPU_BINDING_UNIFORM_BUFFER", 48, 3, "Params"),
                                 (1, 0, "LNV_GPU_BINDING_TEXTURE", 0, 5, "tex"),
                                 (1, 1, "LNV_GPU_BINDING_SAMPLER", 0, 2, "smp")])

    def test_vertex_inputs(self):
        ok = self.reflect([], inputs=[("TEXCOORD", 0, 0), ("TEXCOORD", 1, 0), ("SV_VertexID", 0, 6)], stage="vertex")
        self.assertEqual(ok, [])
        self.assertRaisesMsg("vertex input POSITION0 must use the semantic TEXCOORD<location>", self.reflect, [],
                             inputs=[("POSITION", 0, 0)], stage="vertex")

    def test_missing_binding(self):
        self.assertRaisesMsg("'other' has no group/binding", self.reflect, [("other", SIT_TEXTURE, 0, 1)])

    def test_unsupported_kind(self):
        self.assertRaisesMsg("is a RW texture", self.reflect, [("tex", SIT_UAV, 0, 1)])

    def test_resource_array(self):
        self.assertRaisesMsg("array of 4", self.reflect, [("tex", SIT_TEXTURE, 0, 4)])

    def test_register_limit(self):
        self.assertRaisesMsg("uses register 14; the limit is 14", self.reflect, [("Params", SIT_CBUFFER, 14, 1)], [("Params", 16)])

    def test_shared_group_binding(self):
        spec = {"bindings": {"a": {"group": 0, "binding": 0}, "b": {"group": 0, "binding": 0}}}
        self.assertRaisesMsg("share one group/binding", self.reflect, [("a", SIT_TEXTURE, 0, 1), ("b", SIT_SAMPLER, 0, 1)],
                             spec=spec)

    def test_group_out_of_range(self):
        spec = {"bindings": {"tex": {"group": 4, "binding": 0}}}
        self.assertRaisesMsg("out of range", self.reflect, [("tex", SIT_TEXTURE, 0, 1)], spec=spec)

    def test_corrupt_containers(self):
        self.assertRaisesMsg("not a DXBC container", shaderc.dxbc_chunks, b"XXXX" + bytes(40))
        good = make_dxbc({"RDEF": make_rdef([], [])})
        self.assertRaisesMsg("corrupt DXBC header", shaderc.dxbc_chunks, good + b"extra")
        truncated = bytearray(good)
        struct.pack_into("<I", truncated, 40, 0xFFFF)   # size of the only chunk (fourcc at 36): beyond the end
        self.assertRaisesMsg("exceeds the container", shaderc.dxbc_chunks, bytes(truncated))
        self.assertRaisesMsg("no reflection", shaderc.reflect, SPEC_PATH, SPEC, "fragment", "main", make_dxbc({"SHEX": b"\0" * 8}))


@unittest.skipUnless(shaderc.find_fxc(), "fxc (Windows SDK) not available")
class EndToEndTest(unittest.TestCase):
    def test_compile_and_generate(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "s.hlsl").write_text("cbuffer C : register(b2) { float4 k; };\n"
                                      "float4 vs(float2 p : TEXCOORD0) : SV_Position { return float4(p, 0, 1) + k; }\n")
            (d / "s.shader.json").write_text(json.dumps({"source": "s.hlsl", "entries": [{"stage": "vertex", "entry": "vs"}],
                                                         "bindings": {"C": {"group": 2, "binding": 7}}}))
            out = shaderc.generate(d / "s.shader.json", d / "gen", shaderc.find_fxc())
            text = out.read_text()
            self.assertIn("{2, 7, LNV_GPU_BINDING_UNIFORM_BUFFER, 16, 2}, /* C */", text)
            self.assertIn("lnv_shader_s_vs_dxbc[", text)
            again = shaderc.generate(d / "s.shader.json", d / "gen2", shaderc.find_fxc()).read_bytes()
            self.assertEqual(again, out.read_bytes())   # deterministic


if __name__ == "__main__":
    unittest.main(verbosity=2)
