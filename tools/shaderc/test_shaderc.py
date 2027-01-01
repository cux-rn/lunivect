#!/usr/bin/env python3
"""Self-test for shaderc's reflection and rules on synthetic DXBC and SPIR-V (no compilers needed).

Run: python tools/shaderc/test_shaderc.py      (CI runs it in the "Repository checks" job)
With fxc and the pinned DXC/SPIRV-Cross available (see fetch_toolchain.py), end-to-end cases also
compile real shaders. LNV_SHADERC_REQUIRE_TOOLCHAIN=1 turns a missing toolchain into a failure
instead of a skip (the Windows CI job sets it).
SPDX-License-Identifier: MIT
"""
import contextlib
import io
import json
import os
import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import shaderc  # noqa: E402
import validate  # noqa: E402

SIT_CBUFFER, SIT_TEXTURE, SIT_SAMPLER, SIT_UAV = 0, 2, 3, 4
UB, TEX, TEX_ARR, TEX_CUBE, TEX_CUBE_ARR, SMP = (
    "LNV_GPU_BINDING_UNIFORM_BUFFER",
    "LNV_GPU_BINDING_TEXTURE",
    "LNV_GPU_BINDING_TEXTURE_ARRAY",
    "LNV_GPU_BINDING_TEXTURE_CUBE",
    "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY",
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

    def test_texture_cube_reflection(self):
        spec = {"bindings": {"cube": {"group": 1, "binding": 0}, "carr": {"group": 1, "binding": 2},
                             "smp": {"group": 1, "binding": 1}}}
        decls = self.reflect([("cube", SIT_TEXTURE, 0, 1, shaderc.SRV_DIM_TEXTURECUBE),
                              ("carr", SIT_TEXTURE, 1, 1, shaderc.SRV_DIM_TEXTURECUBEARRAY),
                              ("smp", SIT_SAMPLER, 0, 1)], spec=spec)
        self.assertEqual(decls, [(1, 0, TEX_CUBE, 0, 0, "cube"), (1, 1, SMP, 0, 0, "smp"),
                                 (1, 2, TEX_CUBE_ARR, 0, 1, "carr")])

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
        self.assertRaisesMsg("only valid in compute shaders", self.reflect, [("tex", SIT_UAV, 0, 1)])
        self.assertRaisesMsg("is a structured buffer", self.reflect, [("tex", 5, 0, 1)])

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
        vulkan, cross, io, wg, has_st = shaderc.reflect_spirv("ps", "fragment", fragment_module(), FRAG_DECLS, FRAG_CBUFFERS)
        vk, cr = shaderc.SpirvModule(S.SpirvModule.pack(vulkan)), shaderc.SpirvModule(S.SpirvModule.pack(cross))
        got_vk = {v: (vk.decoration(v, SET)[1], vk.decoration(v, BIND)[1]) for v in (2, 3, 4)}
        got_cr = {v: (cr.decoration(v, SET)[1], cr.decoration(v, BIND)[1]) for v in (2, 3, 4)}
        self.assertEqual(got_vk, {2: (0, 0), 3: (1, 0), 4: (1, 1)})    # spec group/binding
        self.assertEqual(got_cr, {2: (0, 0), 3: (0, 3), 4: (0, 2)})    # binding = D3D11 register
        self.assertEqual(io, {"in": {"TEXCOORD0": 0}, "out": {"SV_TARGET": 0}})
        self.assertEqual(wg, (0, 0, 0))
        self.assertFalse(has_st)
        self.assertEqual(len(vulkan), len(fragment_module()) // 4)        # rewritten in place

    def test_register_mismatch(self):
        self.assertRaisesMsg("'tex' is LNV_GPU_BINDING_TEXTURE (t4) for DXC but LNV_GPU_BINDING_TEXTURE (t3) for FXC",
                             shaderc.reflect_spirv, "ps", "fragment",
                             fragment_module(tex_binding=104), FRAG_DECLS, FRAG_CBUFFERS)

    def test_texture_array_spirv(self):
        extra = [inst(S.OP_TYPE_IMAGE, 20, 99, S.SPV_DIM_2D, 0, 1, 0, 1, 0)]   # arrayed 2D image
        arr_decls = [(0, 0, UB, 32, 0, "Params"), (1, 0, TEX_ARR, 0, 3, "tex"), (1, 1, SMP, 0, 2, "smp")]
        vulkan, cross, _, _, _ = shaderc.reflect_spirv("ps", "fragment", fragment_module(extra=extra), arr_decls, FRAG_CBUFFERS)
        vk, cr = shaderc.SpirvModule(S.SpirvModule.pack(vulkan)), shaderc.SpirvModule(S.SpirvModule.pack(cross))
        self.assertEqual((vk.decoration(3, SET)[1], vk.decoration(3, BIND)[1]), (1, 0))
        self.assertEqual((cr.decoration(3, SET)[1], cr.decoration(3, BIND)[1]), (0, 3))
        # Mismatch: SPIR-V is Texture2DArray but DXBC declared Texture2D
        self.assertRaisesMsg("'tex' is LNV_GPU_BINDING_TEXTURE_ARRAY (t3) for DXC but LNV_GPU_BINDING_TEXTURE (t3) for FXC",
                             shaderc.reflect_spirv, "ps", "fragment", fragment_module(extra=extra), FRAG_DECLS, FRAG_CBUFFERS)

    def test_texture_cube_spirv(self):
        extra_cube = [inst(S.OP_TYPE_IMAGE, 20, 99, S.SPV_DIM_CUBE, 0, 0, 0, 1, 0)]
        cube_decls = [(0, 0, UB, 32, 0, "Params"), (1, 0, TEX_CUBE, 0, 3, "tex"), (1, 1, SMP, 0, 2, "smp")]
        vulkan, cross, _, _, _ = shaderc.reflect_spirv("ps", "fragment", fragment_module(extra=extra_cube), cube_decls, FRAG_CBUFFERS)
        vk = shaderc.SpirvModule(S.SpirvModule.pack(vulkan))
        self.assertEqual((vk.decoration(3, SET)[1], vk.decoration(3, BIND)[1]), (1, 0))
        extra_carr = [inst(S.OP_TYPE_IMAGE, 20, 99, S.SPV_DIM_CUBE, 0, 1, 0, 1, 0)]
        carr_decls = [(0, 0, UB, 32, 0, "Params"), (1, 0, TEX_CUBE_ARR, 0, 3, "tex"), (1, 1, SMP, 0, 2, "smp")]
        shaderc.reflect_spirv("ps", "fragment", fragment_module(extra=extra_carr), carr_decls, FRAG_CBUFFERS)
        self.assertRaisesMsg("'tex' is LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY (t3) for DXC but LNV_GPU_BINDING_TEXTURE_CUBE (t3) for FXC",
                             shaderc.reflect_spirv, "ps", "fragment", fragment_module(extra=extra_carr), cube_decls, FRAG_CBUFFERS)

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
        extra = [inst(S.OP_NAME, 40, "pc"), inst(S.OP_VARIABLE, 11, 40, 9)]   # PushConstant
        self.assertRaisesMsg("'pc' uses SPIR-V storage class 9", shaderc.reflect_spirv, "ps", "fragment",
                             fragment_module(extra=extra), FRAG_DECLS, FRAG_CBUFFERS)

    def test_vertex_locations(self):
        _, _, io, _, _ = shaderc.reflect_spirv("vs", "vertex", vertex_module([("TEXCOORD0", 0), ("TEXCOORD1", 1)]), [], {})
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

    def test_emit_entry_has_backend_prune_guards(self):
        c = {
            "stage": "vertex",
            "entry": "vs_main",
            "decls": [],
            "dxbc": b"DXBC",
            "dxil": b"DXBC",
            "spirv": [0x07230203],
            "msl": b"// msl",
            "msl_entry": "vs_main",
        }
        body = "\n".join(shaderc.SHADER_PRUNE_PROLOGUE + shaderc.emit_entry("t", c))
        self.assertIn(
            "#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_D3D12) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)",
            body,
        )
        self.assertIn("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D11)", body)
        self.assertIn("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D12)", body)
        self.assertIn("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_VULKAN)", body)
        self.assertIn("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_METAL)", body)
        self.assertEqual(body.count("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D11)"), 2)
        self.assertEqual(body.count("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D12)"), 2)
        self.assertEqual(body.count("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_VULKAN)"), 2)
        self.assertEqual(body.count("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_METAL)"), 2)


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

    def test_compile_texture_cube_and_cmp_sampler(self):
        spec = self.spec("Texture2D shadow : register(t0); TextureCube cube : register(t1); "
                         "TextureCubeArray carr : register(t2);\n"
                         "SamplerState s : register(s0); SamplerComparisonState cs : register(s1);\n"
                         "float4 ps(float4 p : SV_Position) : SV_Target {\n"
                         "  float sh = shadow.SampleCmpLevelZero(cs, p.xy, 0.5);\n"
                         "  return cube.Sample(s, p.xyz) + carr.Sample(s, p) * sh;\n"
                         "}\n",
                         [{"stage": "fragment", "entry": "ps"}],
                         {"shadow": {"group": 1, "binding": 0}, "cube": {"group": 1, "binding": 1},
                          "carr": {"group": 1, "binding": 2}, "s": {"group": 1, "binding": 3},
                          "cs": {"group": 1, "binding": 4}})
        out = shaderc.generate(spec, self.d / "gen_cube", self.tools)
        text = out.read_text()
        self.assertIn("{1, 1, LNV_GPU_BINDING_TEXTURE_CUBE, 0, 1}, /* cube */", text)
        self.assertIn("{1, 2, LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY, 0, 2}, /* carr */", text)
        self.assertIn("{1, 4, LNV_GPU_BINDING_SAMPLER, 0, 1}, /* cs */", text)
        c = shaderc.compile_entry(spec, json.loads(spec.read_text()), self.d / "s.hlsl", "fragment", "ps", self.tools, self.d)
        self.assertIn(b"texturecube<float>", c["msl"])
        self.assertIn(b"texturecube_array<float>", c["msl"])
        self.assertIn(b".sample_compare(", c["msl"])

    def test_vertex_input_order(self):
        spec = self.spec("float4 vs(float2 a : TEXCOORD1, float2 b : TEXCOORD0) : SV_Position { return float4(a + b, 0, 1); }\n",
                         [{"stage": "vertex", "entry": "vs"}], {})
        self.assertRaisesMsg("vertex input TEXCOORD0 gets SPIR-V location 1", shaderc.generate, spec, self.d / "gen", self.tools)

    def test_compile_compute_storage_and_workgroup_size(self):
        hlsl = (
            "cbuffer Params : register(b0) { uint add_val; };\n"
            "ByteAddressBuffer in_buf : register(t0);\n"
            "Texture2D in_tex : register(t1);\n"
            "SamplerState smp : register(s0);\n"
            "RWByteAddressBuffer out_buf : register(u0);\n"
            "RWTexture2D<float4> out_tex : register(u1);\n"
            "RWTexture2DArray<float4> out_arr : register(u2);\n"
            "[numthreads(8, 4, 2)]\n"
            "void cs_main(uint3 tid : SV_DispatchThreadID) {\n"
            "  uint v = in_buf.Load(tid.x * 4u);\n"
            "  float4 c = in_tex.SampleLevel(smp, float2(0.5, 0.5), 0.0);\n"
            "  out_buf.Store(tid.x * 4u, v + add_val);\n"
            "  out_tex[tid.xy] = c;\n"
            "  out_arr[tid] = c;\n"
            "}\n"
        )
        spec = self.spec(
            hlsl,
            [{"stage": "compute", "entry": "cs_main"}],
            {
                "Params": {"group": 0, "binding": 0},
                "in_buf": {"group": 0, "binding": 1},
                "in_tex": {"group": 0, "binding": 2},
                "smp": {"group": 0, "binding": 3},
                "out_buf": {"group": 1, "binding": 0},
                "out_tex": {"group": 1, "binding": 1},
                "out_arr": {"group": 1, "binding": 2},
            },
        )
        out = shaderc.generate(spec, self.d / "gen_cs", self.tools)
        text = out.read_text()
        self.assertIn("out->stage = LNV_GPU_STAGE_COMPUTE;", text)
        self.assertIn("defined(LNV_GPU_HAS_D3D12)", text)
        self.assertIn("case LNV_GPU_SHADER_DXIL:", text)
        self.assertIn("out->workgroup_size[0] = 8u;", text)
        self.assertIn("out->workgroup_size[1] = 4u;", text)
        self.assertIn("out->workgroup_size[2] = 2u;", text)
        self.assertIn("out->flags = LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY;", text)
        self.assertIn("{0, 1, LNV_GPU_BINDING_STORAGE_BUFFER_RO, 0, 0}, /* in_buf */", text)
        self.assertIn("{1, 0, LNV_GPU_BINDING_STORAGE_BUFFER_RW, 0, 0}, /* out_buf */", text)
        self.assertIn("{1, 1, LNV_GPU_BINDING_STORAGE_TEXTURE, 0, 1}, /* out_tex */", text)
        self.assertIn("{1, 2, LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY, 0, 2}, /* out_arr */", text)
        c = shaderc.compile_entry(spec, json.loads(spec.read_text()), self.d / "s.hlsl", "compute", "cs_main", self.tools, self.d)
        self.assertEqual(c["workgroup_size"], (8, 4, 2))
        self.assertTrue(c["has_storage_tex"])
        self.assertIn("DXIL", shaderc.dxbc_chunks(c["dxil"]))
        self.assertNotEqual(c["dxil"][4:20], bytes(16))
        # Non-colliding Metal argument slots: b0->buffer(0), in_buf->buffer(20), out_buf->buffer(21),
        # in_tex->texture(1), out_tex->texture(65), out_arr->texture(66), smp->sampler(0).
        for attr in (b"[[buffer(0)]]", b"[[buffer(20)]]", b"[[buffer(21)]]",
                     b"[[texture(1)]]", b"[[texture(65)]]", b"[[texture(66)]]", b"[[sampler(0)]]"):
            self.assertIn(attr, c["msl"])
        # Vulkan SPIR-V carries StorageImageWriteWithoutFormat + NonReadable + ImageFormat=Unknown(0).
        vk = shaderc.SpirvModule(shaderc.SpirvModule.pack(c["spirv"]))
        self.assertIn(S.SPV_CAP_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT, vk.capabilities)
        for img_id, (_dim, _arr, sampled, fmt, _idx) in vk.images.items():
            if sampled == 2:
                self.assertEqual(fmt, 0)

    def test_reject_readable_storage_texture(self):
        hlsl = (
            "RWTexture2D<float4> rw_tex : register(u0);\n"
            "[numthreads(1, 1, 1)]\n"
            "void cs_read(uint3 tid : SV_DispatchThreadID) {\n"
            "  float4 c = rw_tex[tid.xy];\n"
            "  rw_tex[tid.xy] = c + float4(1, 0, 0, 0);\n"
            "}\n"
        )
        spec = self.spec(hlsl, [{"stage": "compute", "entry": "cs_read"}], {"rw_tex": {"group": 0, "binding": 0}})
        self.assertRaisesMsg("only supports write-only storage textures", shaderc.generate, spec, self.d / "gen_rw", self.tools)

    def test_compile_vertex_storage_buffer_ro(self):
        hlsl = (
            "ByteAddressBuffer verts : register(t0);\n"
            "float4 vs(uint vid : SV_VertexID) : SV_Position {\n"
            "  float x = asfloat(verts.Load(vid * 8u));\n"
            "  float y = asfloat(verts.Load(vid * 8u + 4u));\n"
            "  return float4(x, y, 0.0, 1.0);\n"
            "}\n"
        )
        spec = self.spec(hlsl, [{"stage": "vertex", "entry": "vs"}], {"verts": {"group": 0, "binding": 0}})
        out = shaderc.generate(spec, self.d / "gen_vs_ssbo", self.tools)
        text = out.read_text()
        self.assertIn("{0, 0, LNV_GPU_BINDING_STORAGE_BUFFER_RO, 0, 0}, /* verts */", text)
        self.assertIn("out->flags = 0u;", text)
        c = shaderc.compile_entry(spec, json.loads(spec.read_text()), self.d / "s.hlsl", "vertex", "vs", self.tools, self.d)
        self.assertIn(b"[[buffer(20)]]", c["msl"])
        self.assertIn("DXIL", shaderc.dxbc_chunks(c["dxil"]))
        self.assertNotEqual(c["dxil"][4:20], bytes(16))


class DxilValidationTest(unittest.TestCase):
    """Pure-Python unit tests for DXIL container validation and pruning guards (no compilers needed)."""

    def test_validate_dxil_accepts_signed_dxil_chunk(self):
        raw = bytearray(make_dxbc({"DXIL": b"\x00\x00\x00\x00"}))
        raw[4:20] = b"\x11" * 16
        self.assertEqual(shaderc.validate_dxil("vs_test", bytes(raw)), bytes(raw))

    def test_validate_dxil_rejects_missing_chunk_or_zero_digest(self):
        no_dxil = bytearray(make_dxbc({"SHDR": b"\x00\x00\x00\x00"}))
        no_dxil[4:20] = b"\x22" * 16
        with self.assertRaisesRegex(shaderc.ShaderError, "lacks a DXIL chunk"):
            shaderc.validate_dxil("vs_test", bytes(no_dxil))
        unsigned = make_dxbc({"DXIL": b"\x00\x00\x00\x00"})
        with self.assertRaisesRegex(shaderc.ShaderError, "all-zero digest"):
            shaderc.validate_dxil("vs_test", unsigned)

    def test_emit_entry_emits_d3d12_prune_guard(self):
        entry = {
            "stage": "vertex",
            "entry": "vs_p",
            "decls": [],
            "dxbc": b"\x01\x02",
            "dxil": b"\x03\x04",
            "spirv": [0x07230203],
            "msl": b"vertex void vs_p() {}",
            "msl_entry": "vs_p",
        }
        code = "\n".join(shaderc.emit_entry("sample", entry))
        self.assertIn("#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D12)", code)
        self.assertIn("static const unsigned char lnv_shader_sample_vs_p_dxil[2]", code)
        self.assertIn("case LNV_GPU_SHADER_DXIL:", code)


class Render3dCustomShaderTest(unittest.TestCase):
    """End-to-end shaderc --render3d-custom tests (skipped unless toolchain is installed)."""

    def setUp(self):
        self.tools = shaderc.find_toolchain()
        try:
            shaderc.check_toolchain(self.tools)
        except shaderc.ShaderError as e:
            if os.environ.get("LNV_SHADERC_REQUIRE_TOOLCHAIN") == "1":
                raise
            self.skipTest(str(e))
        self.tmp = tempfile.TemporaryDirectory()
        self.d = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_compile_surface_pbr_and_unlit(self):
        pbr_hlsl = self.d / "pbr_user.hlsl"
        pbr_hlsl.write_text(
            "cbuffer LnvR3dCustomUniforms : register(b3) { float4 u_tint; };\n"
            "LnvR3dSurface lnv_r3d_surface(LnvR3dFragInput i) {\n"
            "  LnvR3dSurface s = lnv_r3d_surface_default(i);\n"
            "  s.base_color = lnv_r3d_tex0.Sample(lnv_r3d_sampler, i.uv0).rgb * u_tint.rgb;\n"
            "  return s;\n"
            "}\n",
            encoding="utf-8",
        )
        rc = shaderc.main(["--render3d-custom", str(pbr_hlsl), "--name", "pbr_user", "--out", str(self.d / "out")])
        self.assertEqual(rc, 0)
        hdr = (self.d / "out" / "pbr_user.h").read_text(encoding="utf-8")
        self.assertIn("#define LNV_SHADERC_MAX_FORMATS 6", hdr)
        self.assertIn("LnvGpuShaderDesc out_frags[LNV_SHADERC_MAX_FORMATS]", hdr)
        self.assertIn("lnv_r3d_custom_shader_pbr_user", hdr)
        self.assertIn("out_desc->mode = LNV_R3D_SHADER_SURFACE_PBR;", hdr)
        self.assertIn("out_desc->uniform_size = 16u;", hdr)

        unlit_hlsl = self.d / "unlit_user.hlsl"
        unlit_hlsl.write_text(
            "float4 lnv_r3d_unlit(LnvR3dFragInput i) {\n"
            "  return float4(i.uv0, 0.5, 1.0);\n"
            "}\n",
            encoding="utf-8",
        )
        rc = shaderc.main([
            "--render3d-custom", str(unlit_hlsl), "--shader-mode", "unlit",
            "--name", "unlit_user", "--out", str(self.d / "out"),
        ])
        self.assertEqual(rc, 0)
        uhdr = (self.d / "out" / "unlit_user.h").read_text(encoding="utf-8")
        self.assertIn("out_desc->mode = LNV_R3D_SHADER_UNLIT;", uhdr)
        self.assertIn("out_desc->uniform_size = 0u;", uhdr)

    def test_reject_oversized_custom_uniforms(self):
        bad_hlsl = self.d / "too_big.hlsl"
        bad_hlsl.write_text(
            "cbuffer LnvR3dCustomUniforms : register(b3) { float4 u_big[17]; };\n"
            "float4 lnv_r3d_unlit(LnvR3dFragInput i) {\n"
            "  return u_big[0] + u_big[16];\n"
            "}\n",
            encoding="utf-8",
        )
        rc = shaderc.main([
            "--render3d-custom", str(bad_hlsl), "--shader-mode", "unlit",
            "--name", "too_big", "--out", str(self.d / "out"),
        ])
        self.assertEqual(rc, 1)


class Render2dFilterTest(unittest.TestCase):
    """End-to-end shaderc --render2d-filter tests (RFC-0052; skipped unless the toolchain is installed)."""

    def setUp(self):
        self.tools = shaderc.find_toolchain()
        try:
            shaderc.check_toolchain(self.tools)
        except shaderc.ShaderError as e:
            if os.environ.get("LNV_SHADERC_REQUIRE_TOOLCHAIN") == "1":
                raise
            self.skipTest(str(e))
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = pathlib.Path(self.tmp.name)

    def run_main(self, *args):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            rc = shaderc.main([*map(str, args), "--out", str(self.d / "out")])
        return rc, err.getvalue()

    def test_one_file(self):
        src = self.d / "haze.hlsl"
        src.write_text("float4 lnv_filter(LnvFilterInput i)\n"
                       "{\n"
                       "    return lnv_source(i.pos + float2(sin(i.pos.y * lnv_param[0].y) * lnv_param[0].x, (float)lnv_pass));\n"
                       "}\n", encoding="utf-8")
        self.assertEqual(self.run_main("--render2d-filter", src, "--passes", "3")[0], 0)
        hdr = (self.d / "out" / "haze.h").read_text(encoding="utf-8")
        self.assertIn("LNV_INLINE const LnvFilterEffect *lnv_filter_effect_haze(void)", hdr)
        self.assertIn("(uint32_t)(sizeof(lnv_filter_effect_haze_frags_) / sizeof(lnv_filter_effect_haze_frags_[0])) - 1u, 3u,", hdr)
        for fmt in ("DXBC", "DXIL", "SPIRV", "MSL", "GLSL_ES3", "GLSL_330"):
            self.assertIn(f"LNV_GPU_SHADER_{fmt}, lnv_shader_haze_ps_filter_custom_{fmt.lower()}", hdr)

    def test_errors_name_the_line_of_the_file(self):
        src = self.d / "wrong.hlsl"
        src.write_text("float4 lnv_filter(LnvFilterInput i)\n{\n    return lnv_nothing(i.pos);\n}\n", encoding="utf-8")
        rc, err = self.run_main("--render2d-filter", src)
        self.assertEqual(rc, 1)
        self.assertRegex(err, r"wrong\.hlsl\(3,")

    def test_byte_order_mark(self):
        src = self.d / "marked.hlsl"
        src.write_text("// \u6ee4\u955c\nfloat4 lnv_filter(LnvFilterInput i) { return lnv_source(i.pos); }\n", encoding="utf-8-sig")
        self.assertEqual(self.run_main("--render2d-filter", src), (0, ""))
        src.write_text("\nfloat4 lnv_filter(LnvFilterInput i) { return lnv_nothing(i.pos); }\n", encoding="utf-8-sig")
        rc, err = self.run_main("--render2d-filter", src)
        self.assertEqual(rc, 1)
        self.assertRegex(err, r"marked\.hlsl\(2,")

    def test_wrong_function(self):
        src = self.d / "other.hlsl"
        for text in ("float4 lnv_filter(float2 pos) { return lnv_source(pos); }\n", "float4 filter(LnvFilterInput i) { return lnv_source(i.pos); }\n"):
            src.write_text(text, encoding="utf-8")
            rc, err = self.run_main("--render2d-filter", src)
            self.assertEqual(rc, 1)
            self.assertIn("other.hlsl: needs a function `float4 lnv_filter(LnvFilterInput i)`", err)

    def test_early_return(self):
        src = self.d / "early.hlsl"
        src.write_text("float4 lnv_filter(LnvFilterInput i)\n"
                       "{\n"
                       "    if (lnv_pass == 0u) return lnv_source(i.pos + float2(1.0, 0.0));\n"
                       "    return lnv_source(i.pos + float2(0.0, 1.0));\n"
                       "}\n", encoding="utf-8")
        self.assertEqual(self.run_main("--render2d-filter", src, "--passes", "2"), (0, ""))

    def test_passes(self):
        src = self.d / "a.hlsl"
        src.write_text("float4 lnv_filter(LnvFilterInput i) { return lnv_source(i.pos); }\n", encoding="utf-8")
        for bad in ("0", "5"):
            rc, err = self.run_main("--render2d-filter", src, "--passes", bad)
            self.assertEqual(rc, 1)
            self.assertIn("passes must be 1..4", err)

    def test_two_of_one_name(self):
        (self.d / "a.hlsl").write_text("float4 lnv_filter(LnvFilterInput i) { return lnv_source(i.pos); }\n", encoding="utf-8")
        spec = self.d / "all.shader.json"
        spec.write_text('{"mode": "render2d_filter", "filters": [{"source": "a.hlsl"}, {"source": "a.hlsl"}]}', encoding="utf-8")
        rc, err = self.run_main(spec)
        self.assertEqual(rc, 1)
        self.assertIn("two filters are called a", err)

    def test_several_in_one_spec(self):
        (self.d / "a.hlsl").write_text("#define LNV_FILTER_STORED\n"
                                       "float4 lnv_filter(LnvFilterInput i) { return lnv_blurred(i.pos) + lnv_texture(i.pos); }\n",
                                       encoding="utf-8")
        spec = self.d / "all.shader.json"
        spec.write_text('{"mode": "render2d_filter", "filters": [{"source": "a.hlsl"}, {"source": "a.hlsl", "name": "b", "passes": 2}]}',
                        encoding="utf-8")
        self.assertEqual(self.run_main(spec)[0], 0)
        self.assertTrue((self.d / "out" / "a.h").is_file())
        self.assertIn("lnv_filter_effect_b(void)", (self.d / "out" / "b.h").read_text(encoding="utf-8"))
        spec.write_text('{"mode": "render2d_filter", "filters": [{"source": "none.hlsl"}]}', encoding="utf-8")
        rc, err = self.run_main(spec)
        self.assertEqual(rc, 1)
        self.assertIn("none.hlsl not found", err)


class GlslOutputTest(unittest.TestCase):
    """ADR-0020 §4 GLSL ES 300 / GLSL 330 core post-processing and end-to-end checks."""

    def test_postprocess_names_and_ndc_fix(self):
        vs_in = (
            b"#version 330\n\n"
            b"layout(std140) uniform type_Params\n{\n    vec4 offset;\n} Params;\n"
            b"layout(location = 0) in vec2 in_var_TEXCOORD0;\n"
            b"out vec2 lnv_v0;\n\n"
            b"void main()\n{\n    gl_Position = vec4(in_var_TEXCOORD0 + Params.offset.xy, 0.0, 1.0);\n    lnv_v0 = in_var_TEXCOORD0;\n}\n"
        )
        decls_vs = [(0, 0, "LNV_GPU_BINDING_UNIFORM_BUFFER", 16, 0, "Params")]
        vs_out = shaderc._postprocess_glsl("vs_main", "vertex", decls_vs, vs_in, is_es=False).decode("utf-8")
        self.assertTrue(vs_out.startswith("#version 330 core\n"))
        self.assertIn("uniform lnv_vb0", vs_out)
        self.assertIn("uniform vec4 u_lnv_ndc_fix;", vs_out)
        self.assertIn("void lnv_vs_main_()", vs_out)
        self.assertIn("gl_Position.y *= u_lnv_ndc_fix.x;", vs_out)

        fs_in = (
            b"#version 300 es\nprecision mediump float;\n\n"
            b"layout(std140) uniform type_Params\n{\n    highp vec4 color;\n} Params;\n"
            b"uniform highp sampler2D SPIRV_Cross_Combinedtexsmp;\n"
            b"in highp vec2 lnv_v0;\n"
            b"layout(location = 0) out highp vec4 out_var_SV_Target;\n\n"
            b"void main()\n{\n    out_var_SV_Target = texture(SPIRV_Cross_Combinedtexsmp, lnv_v0) * Params.color;\n}\n"
        )
        decls_fs = [
            (0, 0, "LNV_GPU_BINDING_UNIFORM_BUFFER", 16, 0, "Params"),
            (1, 0, "LNV_GPU_BINDING_TEXTURE", 0, 0, "tex"),
            (1, 1, "LNV_GPU_BINDING_SAMPLER", 0, 0, "smp"),
        ]
        fs_out = shaderc._postprocess_glsl("ps_tex", "fragment", decls_fs, fs_in, is_es=True).decode("utf-8")
        self.assertIn("uniform lnv_fb0", fs_out)
        self.assertIn("lnv_s_f_t0_s0", fs_out)
        self.assertNotIn("SPIRV_Cross_Combined", fs_out)

    def test_emit_entry_gles3_prune_guards_and_compute_skip(self):
        c_gfx = {
            "stage": "vertex", "entry": "vs_main", "decls": [],
            "dxbc": b"\x01", "dxil": b"\x02", "spirv": [1], "msl": b"vertex void vs_main(){}",
            "msl_entry": "vs_main", "glsl_es3": b"#version 300 es\n", "glsl_330": b"#version 330 core\n",
            "workgroup_size": (0, 0, 0), "has_storage_tex": False,
        }
        hdr = "\n".join(shaderc.emit_entry("t", c_gfx))
        self.assertIn("defined(LNV_GPU_HAS_GLES3_ES)", hdr)
        self.assertIn("defined(LNV_GPU_HAS_GLES3_330)", hdr)
        self.assertIn("LNV_GPU_SHADER_GLSL_ES3", hdr)
        self.assertIn("LNV_GPU_SHADER_GLSL_330", hdr)
        self.assertFalse(shaderc._supports_gles3("compute", []))
        self.assertFalse(shaderc._supports_gles3(
            "vertex", [(0, 0, "LNV_GPU_BINDING_STORAGE_BUFFER_RO", 0, 0, "sb")]
        ))


class GeneratedHeaders(unittest.TestCase):
    def test_validate_finds_the_code_of_every_one(self):
        """ci.yml and macos.yml give all of them to validate.py, which ends with an error for one that it does not understand."""
        root = pathlib.Path(__file__).resolve().parents[2]
        headers = [path for folder in ("src", "examples", "tests", "benchmarks", "extensions") if (root / folder).is_dir()
                   for path in (root / folder).glob("**/shaders/generated/*.h")]
        self.assertGreater(len(headers), 20)
        for header in headers:
            self.assertTrue(validate.extract(header.read_text(encoding="utf-8")), f"no shader code found in {header.relative_to(root)}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
