#!/usr/bin/env python3
"""Self-test for shaderc's reflection and rules on synthetic DXBC and SPIR-V (no compilers needed).

Run: python tools/shaderc/test_shaderc.py      (CI runs it in the "Repository checks" job)
With fxc and the pinned DXC/SPIRV-Cross available (see fetch_toolchain.py), end-to-end cases also
compile real shaders. LNV_SHADERC_REQUIRE_TOOLCHAIN=1 turns a missing toolchain into a failure
instead of a skip (the Windows CI job sets it).
SPDX-License-Identifier: MIT
"""
import json
import os
import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import shaderc  # noqa: E402

SIT_CBUFFER, SIT_TEXTURE, SIT_SAMPLER, SIT_UAV = 0, 2, 3, 4
UB, TEX, TEX_ARR, SMP = (
    "LNV_GPU_BINDING_UNIFORM_BUFFER",
    "LNV_GPU_BINDING_TEXTURE",
    "LNV_GPU_BINDING_TEXTURE_ARRAY",
    "LNV_GPU_BINDING_SAMPLER",
)


def strings_blob(names, base):
    """Pack NUL-terminated names; return (bytes, {name: absolute offset})."""
    out, offs = b"", {}
    for n in names:
        offs[n] = base + len(out)
        out += n.encode() + b"\0"
    return out, offs


def make_rdef(resources, cbuffers, rd11=True):
    """resources: [(name, type, bind_point, bind_count)]; cbuffers: [(name, size)] or
    [(name, size, [(member, offset, size)])]. rd11 selects the shader model 5 layout."""
    cbuffers = [c if len(c) == 3 else (c[0], c[1], []) for c in cbuffers]
    var_size = 40 if rd11 else 24
    header = 60 if rd11 else 28
    res_off = header
    cb_off = res_off + 32 * len(resources)
    var_off = cb_off + 24 * len(cbuffers)
    n_vars = sum(len(c[2]) for c in cbuffers)
    names_off = var_off + var_size * n_vars
    all_names = {r[0] for r in resources} | {c[0] for c in cbuffers} | {m[0] for c in cbuffers for m in c[2]}
    names, offs = strings_blob(sorted(all_names), names_off)
    data = struct.pack("<IIII", len(cbuffers), cb_off, len(resources), res_off) + struct.pack("<III", 0x05000000, 0, 0)
    if rd11:
        data += b"RD11" + struct.pack("<7I", 60, 24, 32, 40, 36, 12, 0)
    for r in resources:
        name, sit, bp, bc = r[0], r[1], r[2], r[3]
        dim = r[4] if len(r) > 4 else 4
        data += struct.pack("<8I", offs[name], sit, 5, dim, 0, bp, bc, 0)
    next_var = var_off
    for name, size, members in cbuffers:
        data += struct.pack("<6I", offs[name], len(members), next_var if members else 0, size, 0, 0)
        next_var += var_size * len(members)
    for _name, _size, members in cbuffers:
        for member, offset, msize in members:
            data += struct.pack("<6I", offs[member], offset, msize, 2, 0, 0) + bytes(var_size - 24)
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


# ---- synthetic SPIR-V ---------------------------------------------------------------------------------

def spv_string(s):
    raw = s.encode() + b"\0"
    raw += b"\0" * (-len(raw) % 4)
    return list(struct.unpack(f"<{len(raw) // 4}I", raw))


def inst(op, *operands):
    words = []
    for o in operands:
        words += spv_string(o) if isinstance(o, str) else [o]
    return [((len(words) + 1) << 16) | op] + words


def make_spirv(instructions):
    words = [shaderc.SPV_MAGIC, 0x00010300, 0, 100, 0]
    for i in instructions:
        words += i
    return struct.pack(f"<{len(words)}I", *words)


S = shaderc
LOC, SET, BIND, OFFSET, BUILTIN, BLOCK = S.DEC_LOCATION, S.DEC_DESCRIPTOR_SET, S.DEC_BINDING, S.DEC_OFFSET, S.DEC_BUILTIN, 2


def fragment_module(member_offsets=(0, 16), tex_binding=103, extra=()):
    """Like DXC's output for a pixel shader using Params (b0), tex (t3) and smp (s2).
    Ids: 1 entry, 2 Params, 3 tex, 4 smp, 5 input, 6 output, 10 cbuffer struct, 11-15 pointer types."""
    return make_spirv([
        inst(S.OP_ENTRY_POINT, 4, 1, "ps", 5, 6),
        inst(S.OP_NAME, 2, "Params"), inst(S.OP_NAME, 3, "tex"), inst(S.OP_NAME, 4, "smp"),
        inst(S.OP_NAME, 5, "in.var.TEXCOORD0"), inst(S.OP_NAME, 6, "out.var.SV_Target"),
        inst(S.OP_MEMBER_NAME, 10, 0, "color"), inst(S.OP_MEMBER_NAME, 10, 1, "offset"),
        inst(S.OP_DECORATE, 5, LOC, 0), inst(S.OP_DECORATE, 6, LOC, 0),
        inst(S.OP_DECORATE, 2, SET, 0), inst(S.OP_DECORATE, 2, BIND, 0),
        inst(S.OP_DECORATE, 3, SET, 0), inst(S.OP_DECORATE, 3, BIND, tex_binding),
        inst(S.OP_DECORATE, 4, SET, 0), inst(S.OP_DECORATE, 4, BIND, 202),
        inst(S.OP_DECORATE, 10, BLOCK),
        inst(S.OP_MEMBER_DECORATE, 10, 0, OFFSET, member_offsets[0]),
        inst(S.OP_MEMBER_DECORATE, 10, 1, OFFSET, member_offsets[1]),
        inst(S.OP_TYPE_POINTER, 11, S.SC_UNIFORM, 10), inst(S.OP_TYPE_POINTER, 12, S.SC_UNIFORM_CONSTANT, 20),
        inst(S.OP_TYPE_POINTER, 13, S.SC_UNIFORM_CONSTANT, 21), inst(S.OP_TYPE_POINTER, 14, S.SC_INPUT, 22),
        inst(S.OP_TYPE_POINTER, 15, S.SC_OUTPUT, 23),
        inst(S.OP_VARIABLE, 11, 2, S.SC_UNIFORM), inst(S.OP_VARIABLE, 12, 3, S.SC_UNIFORM_CONSTANT),
        inst(S.OP_VARIABLE, 13, 4, S.SC_UNIFORM_CONSTANT), inst(S.OP_VARIABLE, 14, 5, S.SC_INPUT),
        inst(S.OP_VARIABLE, 15, 6, S.SC_OUTPUT),
        *extra])


def vertex_module(inputs):
    """inputs: [(semantic, location)]; also writes SV_Position (built-in) and out.var.TEXCOORD0."""
    ins = list(range(30, 30 + len(inputs)))
    ops = [inst(S.OP_ENTRY_POINT, 0, 1, "vs", *ins, 7, 8), inst(S.OP_NAME, 8, "out.var.TEXCOORD0"),
           inst(S.OP_DECORATE, 7, BUILTIN, 0), inst(S.OP_DECORATE, 8, LOC, 0),
           inst(S.OP_VARIABLE, 14, 7, S.SC_OUTPUT), inst(S.OP_VARIABLE, 14, 8, S.SC_OUTPUT)]
    for var, (semantic, location) in zip(ins, inputs):
        ops += [inst(S.OP_NAME, var, f"in.var.{semantic}"), inst(S.OP_DECORATE, var, LOC, location),
                inst(S.OP_VARIABLE, 15, var, S.SC_INPUT)]
    return make_spirv(ops)


FRAG_DECLS = [(0, 0, UB, 32, 0, "Params"), (1, 0, TEX, 0, 3, "tex"), (1, 1, SMP, 0, 2, "smp")]
FRAG_CBUFFERS = {"Params": {"size": 32, "members": [("color", 0, 16), ("offset", 16, 16)]}}

SPEC = {"bindings": {"Params": {"group": 0, "binding": 0}, "tex": {"group": 1, "binding": 0}, "smp": {"group": 1, "binding": 1}}}
SPEC_PATH = pathlib.Path("test.shader.json")


class Base(unittest.TestCase):
    def assertRaisesMsg(self, fragment, fn, *args, **kw):
        with self.assertRaises(shaderc.ShaderError) as cm:
            fn(*args, **kw)
        self.assertIn(fragment, str(cm.exception))


class ReflectTest(Base):
    def reflect(self, resources, cbuffers=(), inputs=None, stage="fragment", spec=SPEC):
        chunks = {"RDEF": make_rdef(resources, list(cbuffers))}
        if inputs is not None:
            chunks["ISGN"] = make_isgn(inputs)
        return shaderc.reflect(SPEC_PATH, spec, stage, "main", make_dxbc(chunks))

    def test_texture_array_reflection(self):
        spec = {"bindings": {"tex": {"group": 1, "binding": 0}, "arr": {"group": 1, "binding": 2},
                             "smp": {"group": 1, "binding": 1}}}
        decls = self.reflect([("tex", SIT_TEXTURE, 0, 1, shaderc.SRV_DIM_TEXTURE2D),
                              ("arr", SIT_TEXTURE, 1, 1, shaderc.SRV_DIM_TEXTURE2DARRAY),
                              ("smp", SIT_SAMPLER, 0, 1)], spec=spec)
        self.assertEqual(decls, [(1, 0, TEX, 0, 0, "tex"), (1, 1, SMP, 0, 0, "smp"), (1, 2, TEX_ARR, 0, 1, "arr")])
        # Texture2D and Texture2DArray share t# registers
        self.assertRaisesMsg("register t0 is used twice", self.reflect,
                             [("tex", SIT_TEXTURE, 0, 1, shaderc.SRV_DIM_TEXTURE2D),
                              ("arr", SIT_TEXTURE, 0, 1, shaderc.SRV_DIM_TEXTURE2DARRAY)], spec=spec)
        # Unsupported texture dimensions (e.g. Texture3D = 8) are rejected
        self.assertRaisesMsg("is a Texture3D, which is not supported", self.reflect,
                             [("tex", SIT_TEXTURE, 0, 1, 8)], spec=spec)

    def test_bindings_and_slots(self):
        decls = self.reflect([("Params", SIT_CBUFFER, 3, 1), ("tex", SIT_TEXTURE, 5, 1), ("smp", SIT_SAMPLER, 2, 1)],
                             [("Params", 48)])
        self.assertEqual(decls, [(0, 0, UB, 48, 3, "Params"), (1, 0, TEX, 0, 5, "tex"), (1, 1, SMP, 0, 2, "smp")])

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

    def test_cbuffer_members(self):
        members = [("color", 0, 16), ("x", 44, 4)]
        for rd11 in (True, False):   # shader model 5 (40-byte variables) and 4 (24-byte variables)
            _, cbuffers = shaderc.parse_rdef(make_rdef([("C", SIT_CBUFFER, 0, 1)], [("C", 48, members)], rd11=rd11))
            self.assertEqual(cbuffers, {"C": {"size": 48, "members": members}})
        bad = bytearray(make_rdef([], [("C", 16, [("m", 0, 16)])]))
        struct.pack_into("<I", bad, 60 + 4, 50)   # variable count of the only cbuffer: past the end
        self.assertRaisesMsg("variable table exceeds", shaderc.parse_rdef, bytes(bad))

    def test_corrupt_containers(self):
        self.assertRaisesMsg("not a DXBC container", shaderc.dxbc_chunks, b"XXXX" + bytes(40))
        good = make_dxbc({"RDEF": make_rdef([], [])})
        self.assertRaisesMsg("corrupt DXBC header", shaderc.dxbc_chunks, good + b"extra")
        truncated = bytearray(good)
        struct.pack_into("<I", truncated, 40, 0xFFFF)   # size of the only chunk (fourcc at 36): beyond the end
        self.assertRaisesMsg("exceeds the container", shaderc.dxbc_chunks, bytes(truncated))
        self.assertRaisesMsg("no reflection", shaderc.reflect, SPEC_PATH, SPEC, "fragment", "main", make_dxbc({"SHEX": b"\0" * 8}))


class SpirvTest(Base):
    def test_rewrites_bindings(self):
        vulkan, cross, io = shaderc.reflect_spirv("ps", "fragment", fragment_module(), FRAG_DECLS, FRAG_CBUFFERS)
        vk, cr = shaderc.SpirvModule(S.SpirvModule.pack(vulkan)), shaderc.SpirvModule(S.SpirvModule.pack(cross))
        got_vk = {v: (vk.decoration(v, SET)[1], vk.decoration(v, BIND)[1]) for v in (2, 3, 4)}
        got_cr = {v: (cr.decoration(v, SET)[1], cr.decoration(v, BIND)[1]) for v in (2, 3, 4)}
        self.assertEqual(got_vk, {2: (0, 0), 3: (1, 0), 4: (1, 1)})    # spec group/binding
        self.assertEqual(got_cr, {2: (0, 0), 3: (0, 3), 4: (0, 2)})    # binding = D3D11 register
        self.assertEqual(io, {"in": {"TEXCOORD0": 0}, "out": {"SV_TARGET": 0}})
        self.assertEqual(len(vulkan), len(fragment_module()) // 4)        # rewritten in place

    def test_register_mismatch(self):
        self.assertRaisesMsg("'tex' is LNV_GPU_BINDING_TEXTURE (t4) for DXC but LNV_GPU_BINDING_TEXTURE (t3) for FXC",
                             shaderc.reflect_spirv, "ps", "fragment",
                             fragment_module(tex_binding=104), FRAG_DECLS, FRAG_CBUFFERS)

    def test_texture_array_spirv(self):
        extra = [inst(S.OP_TYPE_IMAGE, 20, 99, S.SPV_DIM_2D, 0, 1, 0, 1, 0)]   # arrayed 2D image
        arr_decls = [(0, 0, UB, 32, 0, "Params"), (1, 0, TEX_ARR, 0, 3, "tex"), (1, 1, SMP, 0, 2, "smp")]
        vulkan, cross, _ = shaderc.reflect_spirv("ps", "fragment", fragment_module(extra=extra), arr_decls, FRAG_CBUFFERS)
        vk, cr = shaderc.SpirvModule(S.SpirvModule.pack(vulkan)), shaderc.SpirvModule(S.SpirvModule.pack(cross))
        self.assertEqual((vk.decoration(3, SET)[1], vk.decoration(3, BIND)[1]), (1, 0))
        self.assertEqual((cr.decoration(3, SET)[1], cr.decoration(3, BIND)[1]), (0, 3))
        # Mismatch: SPIR-V is Texture2DArray but DXBC declared Texture2D
        self.assertRaisesMsg("'tex' is LNV_GPU_BINDING_TEXTURE_ARRAY (t3) for DXC but LNV_GPU_BINDING_TEXTURE (t3) for FXC",
                             shaderc.reflect_spirv, "ps", "fragment", fragment_module(extra=extra), FRAG_DECLS, FRAG_CBUFFERS)

    def test_resource_fxc_removed(self):
        self.assertRaisesMsg("DXC keeps resource 'smp'", shaderc.reflect_spirv, "ps", "fragment", fragment_module(),
                             FRAG_DECLS[:2], FRAG_CBUFFERS)

    def test_cbuffer_layout(self):
        self.assertRaisesMsg("'offset' is at offset 16 under D3D packing but 32 under Vulkan layout", shaderc.reflect_spirv,
                             "ps", "fragment", fragment_module(member_offsets=(0, 32)), FRAG_DECLS, FRAG_CBUFFERS)
        missing = {"Params": {"size": 32, "members": [("color", 0, 16), ("gone", 16, 16)]}}
        self.assertRaisesMsg("member 'gone' is missing", shaderc.reflect_spirv, "ps", "fragment", fragment_module(),
                             FRAG_DECLS, missing)

    def test_unsupported_storage_class(self):
        extra = [inst(S.OP_NAME, 40, "buf"), inst(S.OP_VARIABLE, 11, 40, 12)]   # StorageBuffer
        self.assertRaisesMsg("'buf' uses SPIR-V storage class 12", shaderc.reflect_spirv, "ps", "fragment",
                             fragment_module(extra=extra), FRAG_DECLS, FRAG_CBUFFERS)

    def test_vertex_locations(self):
        _, _, io = shaderc.reflect_spirv("vs", "vertex", vertex_module([("TEXCOORD0", 0), ("TEXCOORD1", 1)]), [], {})
        self.assertEqual(io, {"in": {"TEXCOORD0": 0, "TEXCOORD1": 1}, "out": {"TEXCOORD0": 0}})
        self.assertRaisesMsg("vertex input TEXCOORD2 gets SPIR-V location 1", shaderc.reflect_spirv, "vs", "vertex",
                             vertex_module([("TEXCOORD0", 0), ("TEXCOORD2", 1)]), [], {})

    def test_stage_interfaces(self):
        vs = {"in": {}, "out": {"TEXCOORD0": 0, "TEXCOORD1": 1}}
        ok = {"in": {"TEXCOORD1": 1}, "out": {}}
        bad = {"in": {"TEXCOORD1": 0}, "out": {}}
        shaderc.check_stage_interfaces([("vs", "vertex", vs), ("ps", "fragment", ok)])
        self.assertRaisesMsg("vs writes TEXCOORD1 at location 1 but ps reads it at location 0", shaderc.check_stage_interfaces,
                             [("vs", "vertex", vs), ("ps", "fragment", bad)])

    def test_corrupt_modules(self):
        self.assertRaisesMsg("not a SPIR-V module", shaderc.SpirvModule, b"\0" * 20)
        self.assertRaisesMsg("not a SPIR-V module", shaderc.SpirvModule, fragment_module()[:-2])
        broken = fragment_module() + struct.pack("<I", (9 << 16) | S.OP_NAME)   # claims 9 words, has 1
        self.assertRaisesMsg("corrupt SPIR-V instruction stream", shaderc.SpirvModule, broken)
        self.assertRaisesMsg("has no vertex entry point 'ps'", shaderc.reflect_spirv, "ps", "vertex", fragment_module(),
                             FRAG_DECLS, FRAG_CBUFFERS)

    def test_split_semantic(self):
        self.assertEqual(shaderc.split_semantic("TEXCOORD12"), ("TEXCOORD", 12))
        self.assertEqual(shaderc.split_semantic("SV_TARGET"), ("SV_TARGET", 0))

    def test_missing_tools_message(self):
        self.assertRaisesMsg("fetch_toolchain.py", shaderc.check_pinned, None, None)


def toolchain_ready():
    try:
        shaderc.check_toolchain(shaderc.find_toolchain())
        return True
    except shaderc.ShaderError:
        return False


REQUIRE = os.environ.get("LNV_SHADERC_REQUIRE_TOOLCHAIN") == "1"


@unittest.skipUnless(REQUIRE or toolchain_ready(), "fxc and the pinned DXC/SPIRV-Cross are not available")
class EndToEndTest(Base):
    def setUp(self):
        self.tools = shaderc.find_toolchain()
        shaderc.check_toolchain(self.tools)        # with LNV_SHADERC_REQUIRE_TOOLCHAIN=1 this fails loudly
        self.dir = tempfile.TemporaryDirectory()
        self.d = pathlib.Path(self.dir.name)

    def tearDown(self):
        self.dir.cleanup()

    def spec(self, hlsl, entries, bindings):
        (self.d / "s.hlsl").write_text(hlsl)
        (self.d / "s.shader.json").write_text(json.dumps({"source": "s.hlsl", "entries": entries, "bindings": bindings}))
        return self.d / "s.shader.json"

    def test_compile_and_generate(self):
        spec = self.spec("cbuffer C : register(b2) { float4 k; };\n"
                         "Texture2D t : register(t5); SamplerState s : register(s1);\n"
                         "float4 vs(float2 p : TEXCOORD0) : SV_Position { return float4(p, 0, 1) + k; }\n"
                         "float4 ps(float4 q : SV_Position) : SV_Target { return t.Sample(s, q.xy) * k; }\n",
                         [{"stage": "vertex", "entry": "vs"}, {"stage": "fragment", "entry": "ps"}],
                         {"C": {"group": 2, "binding": 7}, "t": {"group": 1, "binding": 0}, "s": {"group": 1, "binding": 1}})
        out = shaderc.generate(spec, self.d / "gen", self.tools)
        text = out.read_text()
        self.assertIn("{2, 7, LNV_GPU_BINDING_UNIFORM_BUFFER, 16, 2}, /* C */", text)
        for suffix in ("vs_dxbc[", "vs_spirv[", "vs_msl[", "ps_dxbc[", "ps_spirv[", "ps_msl["):
            self.assertIn("lnv_shader_s_" + suffix, text)
        again = shaderc.generate(spec, self.d / "gen2", self.tools).read_bytes()
        self.assertEqual(again, out.read_bytes())   # deterministic
        c = shaderc.compile_entry(spec, json.loads(spec.read_text()), self.d / "s.hlsl", "fragment", "ps", self.tools, self.d)
        vk = shaderc.SpirvModule(shaderc.SpirvModule.pack(c["spirv"]))
        by_name = {vk.names[v]: (vk.decoration(v, SET)[1], vk.decoration(v, BIND)[1]) for v in vk.variables if v in vk.names}
        self.assertEqual((by_name["C"], by_name["t"], by_name["s"]), ((2, 7), (1, 0), (1, 1)))
        for attr in (b"[[buffer(2)]]", b"[[texture(5)]]", b"[[sampler(1)]]"):
            self.assertIn(attr, c["msl"])
        self.assertEqual(c["msl_entry"], "ps")

    def test_cbuffer_layout_mismatch(self):
        spec = self.spec("cbuffer C : register(b0) { float3x3 m; float x; };\n"
                         "float4 ps() : SV_Target { return float4(m[0], x); }\n",
                         [{"stage": "fragment", "entry": "ps"}], {"C": {"group": 0, "binding": 0}})
        self.assertRaisesMsg("member 'x' is at offset 44 under D3D packing but 48 under Vulkan layout",
                             shaderc.generate, spec, self.d / "gen", self.tools)

    def test_compile_texture_array(self):
        spec = self.spec("Texture2DArray arr : register(t2); SamplerState s : register(s0);\n"
                         "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; float layer : TEXCOORD1; };\n"
                         "V vs(float2 p : TEXCOORD0, float2 uv : TEXCOORD1, float layer : TEXCOORD2) {\n"
                         "  V o; o.pos = float4(p, 0, 1); o.uv = uv; o.layer = layer; return o;\n"
                         "}\n"
                         "float4 ps(V i) : SV_Target { return arr.Sample(s, float3(i.uv, i.layer)); }\n",
                         [{"stage": "vertex", "entry": "vs"}, {"stage": "fragment", "entry": "ps"}],
                         {"arr": {"group": 1, "binding": 0}, "s": {"group": 1, "binding": 1}})
        out = shaderc.generate(spec, self.d / "gen_arr", self.tools)
        text = out.read_text()
        self.assertIn("{1, 0, LNV_GPU_BINDING_TEXTURE_ARRAY, 0, 2}, /* arr */", text)
        self.assertIn("{1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}, /* s */", text)
        c = shaderc.compile_entry(spec, json.loads(spec.read_text()), self.d / "s.hlsl", "fragment", "ps", self.tools, self.d)
        self.assertIn(b"texture2d_array<float>", c["msl"])
        self.assertIn(b"[[texture(2)]]", c["msl"])

    def test_vertex_input_order(self):
        spec = self.spec("float4 vs(float2 a : TEXCOORD1, float2 b : TEXCOORD0) : SV_Position { return float4(a + b, 0, 1); }\n",
                         [{"stage": "vertex", "entry": "vs"}], {})
        self.assertRaisesMsg("vertex input TEXCOORD0 gets SPIR-V location 1", shaderc.generate, spec, self.d / "gen", self.tools)


if __name__ == "__main__":
    unittest.main(verbosity=2)
