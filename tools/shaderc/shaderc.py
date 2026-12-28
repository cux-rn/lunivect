#!/usr/bin/env python3
"""Lunivect shader compiler (task T1-GPU-04): HLSL -> C headers with bytecode and reflection.

Usage: python tools/shaderc/shaderc.py SPEC.shader.json [...] --out DIR

A spec names one HLSL file, its entry points and, for every resource the shaders use, the
bind group and binding (Vulkan set/binding) it belongs to:

    {
      "source": "basic.hlsl",
      "entries": [{"stage": "vertex", "entry": "vs_main"}, {"stage": "fragment", "entry": "ps_tex"}],
      "bindings": {"Params": {"group": 0, "binding": 0}, "tex": {"group": 1, "binding": 0}}
    }

For each entry the tool compiles the source for every format, checks that the compilers agree,
and writes DIR/<name>.h with the code and one LnvGpuBindingDecl array whose `slot` is the
register the compiler actually assigned. Outputs are deterministic, so they can be committed
and re-generated in CI (tools/checks/generated.json).

Formats (compiler versions are pinned in toolchain.json; fetch_toolchain.py installs DXC and
SPIRV-Cross, and shaderc refuses other versions so that every machine produces the same bytes):
  - DXBC (D3D11): FXC from the Windows SDK (or LNV_FXC), shader model 5.0.
  - DXIL (D3D12): DXC (LNV_DXC or `dxc` on PATH), shader model 6.0, HLSL 2018, stripped.
  - SPIR-V 1.3 (Vulkan 1.1): DXC with SPIR-V code generation (LNV_DXC or `dxc` on PATH), using
    HLSL 2018 rules like FXC. DXC numbers bindings by register; after checking that its registers
    equal FXC's, the descriptor set/binding are rewritten to the spec's group/binding.
  - MSL 2.1 (Metal): SPIRV-Cross (LNV_SPIRV_CROSS or `spirv-cross` on PATH) from the same SPIR-V,
    with [[buffer(n)]], [[texture(n)]] and [[sampler(n)]] equal to the D3D11 register (`slot`).
    The code is UTF-8 source; code_size excludes the terminating NUL that follows it.

Rules it enforces:
  - every resource a shader uses has a group/binding in the spec, and one shader uses each
    register once (arrays of resources are not supported);
  - vertex shader inputs use the semantic TEXCOORD<location> (the D3D11 backend matches
    pipeline attributes by that semantic) or a system value (SV_VertexID, SV_InstanceID), and
    TEXCOORD<n> gets SPIR-V location n;
  - constant buffer members (top level) have the same offset under D3D packing and Vulkan layout;
  - within one spec, a vertex output and a fragment input with the same semantic share a location.

What applications write is wrapped with a template from include/lunivect/shaders, named by "mode" in the spec or by an
option of the command line: "render2d_custom" (RFC-0007 §7), "render2d_filter" (RFC-0052), "render3d_custom" (RFC-0024).
SPDX-License-Identifier: MIT
"""
import argparse
import collections
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO_ROOT = HERE.parent.parent
R2D_CUSTOM_INCLUDE = REPO_ROOT / "include" / "lunivect" / "shaders"
R2D_CUSTOM_MAX_UNIFORM_BYTES = 256
R2D_CUSTOM_BINDINGS = {
    "FrameParams": {"group": 0, "binding": 0},
    "ClipTable": {"group": 0, "binding": 1},
    "lnv_tex0": {"group": 1, "binding": 0},
    "lnv_tex1": {"group": 1, "binding": 1},
    "lnv_mask_tex_": {"group": 1, "binding": 2},
    "lnv_sampler": {"group": 1, "binding": 3},
    "lnv_mask_sampler_": {"group": 1, "binding": 4},
    "LnvCustomUniforms": {"group": 2, "binding": 0},
}
R2D_FILTER_MAX_PASSES = 4
R2D_FILTER_BINDINGS = {
    "LnvFilterParams_": {"group": 0, "binding": 0},
    "lnv_f_tex0_": {"group": 1, "binding": 0},
    "lnv_f_tex1_": {"group": 1, "binding": 1},
    "lnv_f_smp_": {"group": 1, "binding": 2},
}
R3D_CUSTOM_MAX_UNIFORM_BYTES = 256
R3D_CUSTOM_BINDINGS = {
    "R3dFrameUBO":          {"group": 0, "binding": 0},
    "R3dLightUBO":          {"group": 0, "binding": 1},
    "R3dShadowUBO":         {"group": 0, "binding": 2},
    "tex_csm":              {"group": 0, "binding": 3},
    "smp_csm":              {"group": 0, "binding": 4},
    "tex_ibl_irr":          {"group": 0, "binding": 5},
    "tex_ibl_pref":         {"group": 0, "binding": 6},
    "tex_brdf_lut":         {"group": 0, "binding": 7},
    "smp_ibl":              {"group": 0, "binding": 8},
    "tex_csm_atlas":        {"group": 0, "binding": 9},
    "R3dCustomMatUBO_":     {"group": 1, "binding": 0},
    "LnvR3dCustomUniforms": {"group": 1, "binding": 1},
    "lnv_r3d_tex0":         {"group": 1, "binding": 2},
    "lnv_r3d_tex1":         {"group": 1, "binding": 3},
    "lnv_r3d_sampler":      {"group": 1, "binding": 4},
    "lnv_r3d_sampler1":     {"group": 1, "binding": 5},
}
TOOLCHAIN = json.loads((HERE / "toolchain.json").read_text(encoding="utf-8"))

STAGES = {
    "vertex": ("vs_5_0", "LNV_GPU_STAGE_VERTEX"),
    "fragment": ("ps_5_0", "LNV_GPU_STAGE_FRAGMENT"),
    "compute": ("cs_5_0", "LNV_GPU_STAGE_COMPUTE"),
}
KIND_BY_SIT = {
    0: "LNV_GPU_BINDING_UNIFORM_BUFFER",
    2: "LNV_GPU_BINDING_TEXTURE",
    3: "LNV_GPU_BINDING_SAMPLER",
    4: "LNV_GPU_BINDING_STORAGE_TEXTURE",
    7: "LNV_GPU_BINDING_STORAGE_BUFFER_RO",
    8: "LNV_GPU_BINDING_STORAGE_BUFFER_RW",
}
SRV_DIM_TEXTURE2D, SRV_DIM_TEXTURE2DARRAY = 4, 5
SRV_DIM_TEXTURECUBE, SRV_DIM_TEXTURECUBEARRAY = 9, 10
SRV_DIM_NAMES = {0: "unknown", 1: "buffer", 2: "Texture1D", 3: "Texture1DArray", 4: "Texture2D",
                 5: "Texture2DArray", 6: "TextureDMS", 7: "Texture2DMSArray", 8: "Texture3D",
                 9: "TextureCube", 10: "TextureCubeArray"}
SLOT_LIMITS = {
    "LNV_GPU_BINDING_UNIFORM_BUFFER": 14,
    "LNV_GPU_BINDING_TEXTURE": 64,
    "LNV_GPU_BINDING_TEXTURE_ARRAY": 64,
    "LNV_GPU_BINDING_TEXTURE_CUBE": 64,
    "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY": 64,
    "LNV_GPU_BINDING_SAMPLER": 16,
    "LNV_GPU_BINDING_STORAGE_BUFFER_RO": 64,
    "LNV_GPU_BINDING_STORAGE_BUFFER_RW": 8,
    "LNV_GPU_BINDING_STORAGE_TEXTURE": 8,
    "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY": 8,
}
REGISTER_LETTER = {
    "LNV_GPU_BINDING_UNIFORM_BUFFER": "b",
    "LNV_GPU_BINDING_TEXTURE": "t",
    "LNV_GPU_BINDING_TEXTURE_ARRAY": "t",
    "LNV_GPU_BINDING_TEXTURE_CUBE": "t",
    "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY": "t",
    "LNV_GPU_BINDING_SAMPLER": "s",
    "LNV_GPU_BINDING_STORAGE_BUFFER_RO": "t",
    "LNV_GPU_BINDING_STORAGE_BUFFER_RW": "u",
    "LNV_GPU_BINDING_STORAGE_TEXTURE": "u",
    "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY": "u",
}
SIT_NAMES = {0: "cbuffer", 1: "tbuffer", 2: "texture", 3: "sampler", 4: "RW texture", 5: "structured buffer",
             6: "RW structured buffer", 7: "byte-address buffer", 8: "RW byte-address buffer",
             9: "append buffer", 10: "consume buffer", 11: "RW structured buffer with counter"}

# DXC: b# registers keep their number as binding, t# (+100), s# (+200), u# (+300) are shifted so
# the four register classes never collide (and the class can be read back from the binding).
# shaderc rewrites them afterwards for Vulkan (group/binding) and Metal (non-colliding slot indices).
BINDING_SHIFT = {
    "LNV_GPU_BINDING_UNIFORM_BUFFER": 0,
    "LNV_GPU_BINDING_TEXTURE": 100,
    "LNV_GPU_BINDING_TEXTURE_ARRAY": 100,
    "LNV_GPU_BINDING_TEXTURE_CUBE": 100,
    "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY": 100,
    "LNV_GPU_BINDING_SAMPLER": 200,
    "LNV_GPU_BINDING_STORAGE_BUFFER_RO": 100,
    "LNV_GPU_BINDING_STORAGE_BUFFER_RW": 300,
    "LNV_GPU_BINDING_STORAGE_TEXTURE": 300,
    "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY": 300,
}
DXC_PROFILES = {"vertex": "vs_6_0", "fragment": "ps_6_0", "compute": "cs_6_0"}
DXC_ARGS = ["-spirv", "-HV", "2018", "-WX", "-O3", "-fspv-target-env=vulkan1.1", "-fvk-use-dx-position-w",
            "-fvk-t-shift", "100", "0", "-fvk-s-shift", "200", "0", "-fvk-u-shift", "300", "0"]
DXC_DXIL_ARGS = ["-HV", "2018", "-WX", "-O3", "-Qstrip_debug", "-Qstrip_reflect", "-Qstrip_priv"]
MSL_VERSION = "20100"
SPIRV_CROSS_STAGES = {"vertex": "vert", "fragment": "frag", "compute": "comp"}
MTL_STORAGE_BUF_BASE = 20   # 0..13 uniform, 16..19 vertex buffers, 20..27 storage buffers (<= 8 per stage)
MTL_STORAGE_TEX_BASE = 64   # 0..63 sampled textures, 64..71 storage textures (u0..u7)

Toolchain = collections.namedtuple("Toolchain", "fxc dxc spirv_cross")


class ShaderError(Exception):
    pass


# ---- DXBC container ------------------------------------------------------------------------------

def dxbc_chunks(blob):
    """Return {fourcc: chunk data} of a DXBC container."""
    if len(blob) < 32 or blob[:4] != b"DXBC":
        raise ShaderError("not a DXBC container")
    total, count = struct.unpack_from("<II", blob, 24)
    if total != len(blob) or count > 64 or 32 + 4 * count > len(blob):
        raise ShaderError("corrupt DXBC header")
    chunks = {}
    for i in range(count):
        (off,) = struct.unpack_from("<I", blob, 32 + 4 * i)
        if off + 8 > len(blob):
            raise ShaderError("corrupt DXBC chunk table")
        fourcc = blob[off:off + 4].decode("ascii", "replace")
        (size,) = struct.unpack_from("<I", blob, off + 4)
        if off + 8 + size > len(blob):
            raise ShaderError(f"DXBC chunk {fourcc} exceeds the container")
        chunks[fourcc] = blob[off + 8:off + 8 + size]
    return chunks


def _cstr(data, off):
    if off >= len(data):
        raise ShaderError("string offset outside the chunk")
    end = data.find(b"\0", off)
    if end < 0:
        raise ShaderError("unterminated string in chunk")
    return data[off:end].decode("utf-8", "replace")


def parse_rdef(data):
    """Resource bindings and constant buffers from an RDEF chunk.
    Returns ([{name, type, bind_point, bind_count}], {cbuffer name: {size, members: [(name, offset, size)]}})."""
    if len(data) < 28:
        raise ShaderError("RDEF chunk too small")
    cb_count, cb_off, res_count, res_off = struct.unpack_from("<IIII", data, 0)
    var_desc_size = 40 if data[28:32] == b"RD11" else 24   # shader model 5 adds texture/sampler fields
    resources = []
    for i in range(res_count):
        o = res_off + 32 * i
        if o + 32 > len(data):
            raise ShaderError("RDEF resource table exceeds the chunk")
        name_off, sit, _ret, dim, _samples, bind_point, bind_count, _flags = struct.unpack_from("<8I", data, o)
        resources.append({"name": _cstr(data, name_off), "type": sit, "dim": dim,
                          "bind_point": bind_point, "bind_count": bind_count})
    cbuffers = {}
    for i in range(cb_count):
        o = cb_off + 24 * i
        if o + 24 > len(data):
            raise ShaderError("RDEF constant buffer table exceeds the chunk")
        name_off, var_count, var_off, size, _flags, _type = struct.unpack_from("<6I", data, o)
        members = []
        for j in range(var_count):
            v = var_off + var_desc_size * j
            if v + var_desc_size > len(data):
                raise ShaderError("RDEF variable table exceeds the chunk")
            var_name, start, var_size = struct.unpack_from("<III", data, v)
            members.append((_cstr(data, var_name), start, var_size))
        cbuffers[_cstr(data, name_off)] = {"size": size, "members": members}
    return resources, cbuffers


def parse_signature(data):
    """Elements of an ISGN/OSGN chunk: [{semantic, index, system_value, register}]."""
    if len(data) < 8:
        raise ShaderError("signature chunk too small")
    (count,) = struct.unpack_from("<I", data, 0)
    out = []
    for i in range(count):
        o = 8 + 24 * i
        if o + 24 > len(data):
            raise ShaderError("signature exceeds the chunk")
        name_off, index, system_value, _comp, register = struct.unpack_from("<5I", data, o)
        out.append({"semantic": _cstr(data, name_off), "index": index, "system_value": system_value, "register": register})
    return out


# ---- SPIR-V module ---------------------------------------------------------------------------------

SPV_MAGIC = 0x07230203
OP_NAME, OP_MEMBER_NAME, OP_ENTRY_POINT, OP_EXECUTION_MODE, OP_CAPABILITY = 5, 6, 15, 16, 17
OP_TYPE_IMAGE, OP_TYPE_POINTER = 25, 32
OP_VARIABLE, OP_LOAD, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT = 59, 61, 65, 66, 83
OP_DECORATE, OP_MEMBER_DECORATE = 71, 72
OP_IMAGE_FETCH, OP_IMAGE_READ, OP_IMAGE_TEXEL_POINTER, OP_IMAGE_SPARSE_READ = 95, 98, 100, 320
SPV_DIM_2D = 1
SPV_DIM_CUBE = 3
SPV_CAP_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT = 56
SPV_EXEC_LOCAL_SIZE = 17
DEC_BLOCK, DEC_BUFFER_BLOCK, DEC_BUILTIN, DEC_NON_READABLE = 2, 3, 11, 25
DEC_LOCATION, DEC_BINDING, DEC_DESCRIPTOR_SET, DEC_OFFSET = 30, 33, 34, 35
SC_UNIFORM_CONSTANT, SC_INPUT, SC_UNIFORM, SC_OUTPUT, SC_WORKGROUP, SC_PRIVATE, SC_FUNCTION, SC_STORAGE_BUFFER = (
    0, 1, 2, 3, 4, 6, 7, 12
)
EXECUTION_MODEL = {"vertex": 0, "fragment": 4, "compute": 5}


def _spv_string(words):
    """Decode a SPIR-V literal string; return (text, words used)."""
    raw = b"".join(struct.pack("<I", w) for w in words)
    end = raw.find(b"\0")
    if end < 0:
        raise ShaderError("unterminated string in SPIR-V")
    return raw[:end].decode("utf-8", "replace"), end // 4 + 1


class SpirvModule:
    """The parts of a SPIR-V module shaderc checks and rewrites."""

    def __init__(self, blob):
        if len(blob) < 20 or len(blob) % 4:
            raise ShaderError("not a SPIR-V module")
        self.words = list(struct.unpack(f"<{len(blob) // 4}I", blob))
        if self.words[0] != SPV_MAGIC:
            raise ShaderError("not a SPIR-V module")
        self.names, self.member_names, self.member_offsets = {}, {}, {}
        self.decorations = {}      # id -> {decoration: (word index of its literal or None, literal)}
        self.images, self.pointers, self.variables, self.entry_points = {}, {}, {}, []
        self.capabilities = set()
        self.local_sizes = {}      # entry_point_id -> (x, y, z)
        self.instructions = []     # [(word_idx, op, ops)]
        self.last_decorate_end = None
        i = 5
        while i < len(self.words):
            count, op = self.words[i] >> 16, self.words[i] & 0xFFFF
            if count == 0 or i + count > len(self.words):
                raise ShaderError("corrupt SPIR-V instruction stream")
            ops = self.words[i + 1:i + count]
            self.instructions.append((i, op, ops))
            if op == OP_CAPABILITY and len(ops) >= 1:
                self.capabilities.add(ops[0])
            elif op == OP_NAME and len(ops) >= 2:
                self.names[ops[0]] = _spv_string(ops[1:])[0]
            elif op == OP_MEMBER_NAME and len(ops) >= 3:
                self.member_names[(ops[0], ops[1])] = _spv_string(ops[2:])[0]
            elif op == OP_ENTRY_POINT and len(ops) >= 3:
                name, used = _spv_string(ops[2:])
                self.entry_points.append((ops[0], ops[1], name, ops[2 + used:]))
            elif op == OP_EXECUTION_MODE and len(ops) >= 5 and ops[1] == SPV_EXEC_LOCAL_SIZE:
                self.local_sizes[ops[0]] = (ops[2], ops[3], ops[4])
            elif op == OP_TYPE_IMAGE and len(ops) >= 8:
                # (Dim, Arrayed, Sampled, ImageFormat, word_idx_of_ImageFormat)
                self.images[ops[0]] = (ops[2], ops[4], ops[6], ops[7], i + 8)
            elif op == OP_TYPE_POINTER and len(ops) == 3:
                self.pointers[ops[0]] = ops[2]
            elif op == OP_VARIABLE and len(ops) >= 3:
                self.variables[ops[1]] = (ops[0], ops[2])
            elif op == OP_DECORATE and len(ops) >= 2:
                self.decorations.setdefault(ops[0], {})[ops[1]] = (i + 3, ops[2]) if len(ops) >= 3 else (None, None)
                self.last_decorate_end = i + count
            elif op == OP_MEMBER_DECORATE and len(ops) >= 4:
                if ops[2] == DEC_OFFSET:
                    self.member_offsets[(ops[0], ops[1])] = ops[3]
                self.last_decorate_end = i + count
            i += count

    def decoration(self, target, decoration):
        return self.decorations.get(target, {}).get(decoration, (None, None))

    @staticmethod
    def pack(words):
        return struct.pack(f"<{len(words)}I", *words)


def split_semantic(semantic):
    """'TEXCOORD3' -> ('TEXCOORD', 3); 'SV_TARGET' -> ('SV_TARGET', 0)."""
    m = re.match(r"^(.*?)(\d*)$", semantic)
    return m.group(1), int(m.group(2) or 0)


def check_cbuffer_layout(entry, name, module, pointer_type, members):
    struct_id = module.pointers.get(pointer_type)
    offsets = {module.member_names.get(key): off for key, off in module.member_offsets.items() if key[0] == struct_id}
    for member, offset, _size in members:
        got = offsets.get(member)
        if got is None:
            raise ShaderError(f"{entry}: constant buffer '{name}' member '{member}' is missing from the SPIR-V")
        if got != offset:
            raise ShaderError(f"{entry}: constant buffer '{name}' member '{member}' is at offset {offset} under D3D packing "
                              f"but {got} under Vulkan layout; add explicit padding so both agree")


def _check_storage_images_write_only(entry, module, storage_img_vars):
    """RFC-0022 Rev-OQ-3: reject any shader that reads from a storage texture (RWTexture2D[_Array])."""
    if not storage_img_vars:
        return
    # Track pointer aliases and loaded image values derived from each storage image variable.
    ptr_origin = {var: name for var, name in storage_img_vars.items()}
    val_origin = {}
    for _idx, op, ops in module.instructions:
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and len(ops) >= 3:
            if ops[2] in ptr_origin:
                ptr_origin[ops[1]] = ptr_origin[ops[2]]
        elif op == OP_COPY_OBJECT and len(ops) >= 3:
            if ops[2] in ptr_origin:
                ptr_origin[ops[1]] = ptr_origin[ops[2]]
            if ops[2] in val_origin:
                val_origin[ops[1]] = val_origin[ops[2]]
        elif op == OP_LOAD and len(ops) >= 3:
            if ops[2] in ptr_origin:
                val_origin[ops[1]] = ptr_origin[ops[2]]
        elif op in (OP_IMAGE_READ, OP_IMAGE_FETCH, OP_IMAGE_SPARSE_READ) and len(ops) >= 3:
            if ops[2] in val_origin:
                raise ShaderError(
                    f"{entry}: storage texture '{val_origin[ops[2]]}' is read by the shader; "
                    f"Lunivect 1.0 only supports write-only storage textures (RFC-0022 Rev-OQ-3)"
                )
        elif op == OP_IMAGE_TEXEL_POINTER and len(ops) >= 3:
            if ops[2] in ptr_origin:
                raise ShaderError(
                    f"{entry}: storage texture '{ptr_origin[ops[2]]}' takes a texel pointer (read/atomic); "
                    f"Lunivect 1.0 only supports write-only storage textures (RFC-0022 Rev-OQ-3)"
                )


def _metal_slot_map(decls):
    """Deterministic per-shader Metal argument index matching src/gpu/metal/metal.m."""
    sbuf_rank = {}
    rank = 0
    for d in sorted(decls, key=lambda x: (x[0], x[1])):
        if d[2] in ("LNV_GPU_BINDING_STORAGE_BUFFER_RO", "LNV_GPU_BINDING_STORAGE_BUFFER_RW"):
            sbuf_rank[(d[0], d[1])] = MTL_STORAGE_BUF_BASE + rank
            rank += 1
    out = {}
    for d in decls:
        kind, slot = d[2], d[4]
        if kind in ("LNV_GPU_BINDING_STORAGE_BUFFER_RO", "LNV_GPU_BINDING_STORAGE_BUFFER_RW"):
            out[(d[0], d[1])] = sbuf_rank[(d[0], d[1])]
        elif kind in ("LNV_GPU_BINDING_STORAGE_TEXTURE", "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY"):
            out[(d[0], d[1])] = MTL_STORAGE_TEX_BASE + slot
        else:
            out[(d[0], d[1])] = slot
    return out


def reflect_spirv(entry, stage, blob, decls, cbuffers):
    """Check DXC's SPIR-V against the DXBC reflection (`decls` from reflect(), `cbuffers` from
    parse_rdef()). Returns (Vulkan words, words for SPIRV-Cross, io, workgroup_size, has_storage_tex).
    The Vulkan copy has the spec's set/binding; the SPIRV-Cross copy has set 0 and Metal slot indices."""
    module = SpirvModule(blob)
    eps = [ep for ep in module.entry_points if ep[2] == entry]
    if len(eps) != 1 or eps[0][0] != EXECUTION_MODEL[stage]:
        raise ShaderError(f"{entry}: the SPIR-V has no {stage} entry point '{entry}'")
    workgroup_size = (0, 0, 0)
    if stage == "compute":
        ls = module.local_sizes.get(eps[0][1])
        if ls is None or ls[0] == 0 or ls[1] == 0 or ls[2] == 0:
            raise ShaderError(f"{entry}: compute shader SPIR-V has no valid LocalSize ([numthreads])")
        workgroup_size = ls
    by_name = {d[5]: d for d in decls}
    mtl_slots = _metal_slot_map(decls)
    vulkan, cross = list(module.words), list(module.words)
    storage_img_vars = {}
    storage_img_fmt_indices = set()
    for var, (pointer_type, storage) in sorted(module.variables.items()):
        name = module.names.get(var, f"%{var}")
        if storage not in (SC_UNIFORM_CONSTANT, SC_UNIFORM, SC_STORAGE_BUFFER):
            if storage not in (SC_INPUT, SC_OUTPUT, SC_WORKGROUP, SC_PRIVATE, SC_FUNCTION):
                raise ShaderError(f"{entry}: '{name}' uses SPIR-V storage class {storage}, which is not supported")
            continue
        set_at, _set = module.decoration(var, DEC_DESCRIPTOR_SET)
        binding_at, binding = module.decoration(var, DEC_BINDING)
        if set_at is None or binding_at is None:
            raise ShaderError(f"{entry}: SPIR-V resource '{name}' has no descriptor set/binding")
        pointee = module.pointers.get(pointer_type)
        if storage in (SC_UNIFORM, SC_STORAGE_BUFFER):
            is_ssbo = (storage == SC_STORAGE_BUFFER) or (DEC_BUFFER_BLOCK in module.decorations.get(pointee, {}))
            if is_ssbo:
                if binding >= 300:
                    kind = "LNV_GPU_BINDING_STORAGE_BUFFER_RW"
                elif binding >= 100 and binding < 200:
                    kind = "LNV_GPU_BINDING_STORAGE_BUFFER_RO"
                else:
                    raise ShaderError(f"{entry}: storage buffer '{name}' has unexpected DXC binding {binding}")
            else:
                kind = "LNV_GPU_BINDING_UNIFORM_BUFFER"
        elif 200 <= binding < 300:
            kind = "LNV_GPU_BINDING_SAMPLER"
        else:
            img = module.images.get(pointee)
            if img is not None:
                spv_dim, arrayed, sampled, _img_fmt, fmt_word_idx = img
                if sampled == 2 or binding >= 300:
                    if spv_dim == SPV_DIM_2D:
                        kind = "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY" if arrayed else "LNV_GPU_BINDING_STORAGE_TEXTURE"
                    else:
                        raise ShaderError(f"{entry}: storage texture '{name}' has unsupported SPIR-V Dim {spv_dim}")
                    storage_img_vars[var] = name
                    storage_img_fmt_indices.add(fmt_word_idx)
                elif spv_dim == SPV_DIM_2D:
                    kind = "LNV_GPU_BINDING_TEXTURE_ARRAY" if arrayed else "LNV_GPU_BINDING_TEXTURE"
                elif spv_dim == SPV_DIM_CUBE:
                    kind = "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY" if arrayed else "LNV_GPU_BINDING_TEXTURE_CUBE"
                else:
                    raise ShaderError(f"{entry}: '{name}' has unsupported SPIR-V image Dim {spv_dim}")
            else:
                kind = "LNV_GPU_BINDING_TEXTURE"
        register = binding - BINDING_SHIFT[kind]
        decl = by_name.get(name)
        if decl is None:
            raise ShaderError(f"{entry}: DXC keeps resource '{name}', which FXC removed")
        letter = REGISTER_LETTER[kind]
        if decl[2] != kind or decl[4] != register:
            raise ShaderError(f"{entry}: '{name}' is {kind} ({letter}{register}) for DXC but "
                              f"{decl[2]} ({REGISTER_LETTER[decl[2]]}{decl[4]}) for FXC")
        vulkan[set_at], vulkan[binding_at] = decl[0], decl[1]
        cross[set_at], cross[binding_at] = 0, mtl_slots[(decl[0], decl[1])]
        if kind == "LNV_GPU_BINDING_UNIFORM_BUFFER":
            check_cbuffer_layout(entry, name, module, pointer_type, cbuffers.get(name, {}).get("members", []))

    _check_storage_images_write_only(entry, module, storage_img_vars)

    if storage_img_vars:
        # Patch write-only storage images to ImageFormat=Unknown(0) + NonReadable + StorageImageWriteWithoutFormat
        # so HLSL RWTexture2D<float4> binds cleanly to RGBA8_UNORM / RGBA16_FLOAT / RGBA32_FLOAT on Vulkan.
        for fmt_idx in storage_img_fmt_indices:
            vulkan[fmt_idx] = 0
            cross[fmt_idx] = 0
        extra_decs = []
        for var in sorted(storage_img_vars):
            if DEC_NON_READABLE not in module.decorations.get(var, {}):
                extra_decs += [(3 << 16) | OP_DECORATE, var, DEC_NON_READABLE]
        if extra_decs and module.last_decorate_end is not None:
            pos = module.last_decorate_end
            vulkan = vulkan[:pos] + extra_decs + vulkan[pos:]
            cross = cross[:pos] + extra_decs + cross[pos:]
        if SPV_CAP_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT not in module.capabilities:
            cap_words = [(2 << 16) | OP_CAPABILITY, SPV_CAP_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT]
            vulkan = vulkan[:5] + cap_words + vulkan[5:]
            cross = cross[:5] + cap_words + cross[5:]

    io = {"in": {}, "out": {}}
    for var in eps[0][3]:
        storage = module.variables.get(var, (None, None))[1]
        if storage not in (SC_INPUT, SC_OUTPUT) or module.decoration(var, DEC_BUILTIN)[0] is not None:
            continue
        direction = "in" if storage == SC_INPUT else "out"
        name = module.names.get(var, "")
        location = module.decoration(var, DEC_LOCATION)[1]
        prefix = f"{direction}.var."
        if location is None or not name.startswith(prefix):
            raise ShaderError(f"{entry}: unexpected SPIR-V stage variable '{name}' (DXC naming changed?)")
        io[direction][name[len(prefix):].upper()] = location
    if stage == "vertex":
        for semantic, location in sorted(io["in"].items()):
            index = split_semantic(semantic)[1]
            if index != location:
                raise ShaderError(f"{entry}: vertex input {semantic} gets SPIR-V location {location}; DXC numbers inputs in "
                                  f"declaration order, so declare TEXCOORD0, TEXCOORD1, ... in order without gaps")
    elif stage == "fragment":
        for semantic, location in sorted(io["out"].items()):
            base, index = split_semantic(semantic)
            if base == "SV_TARGET" and index != location:
                raise ShaderError(f"{entry}: {semantic} gets SPIR-V location {location}")
    return vulkan, cross, io, workgroup_size, bool(storage_img_vars)


def check_stage_interfaces(ios):
    """ios: [(entry, stage, io)]. A semantic written by a vertex entry and read by a fragment entry
    of the same spec must have the same location (Vulkan and Metal match by location)."""
    for vs_entry, vs_stage, vs_io in ios:
        if vs_stage != "vertex":
            continue
        for ps_entry, ps_stage, ps_io in ios:
            if ps_stage != "fragment":
                continue
            for semantic, location in sorted(ps_io["in"].items()):
                written = vs_io["out"].get(semantic)
                if written is not None and written != location:
                    raise ShaderError(f"{vs_entry} writes {semantic} at location {written} but {ps_entry} reads it at "
                                      f"location {location}; declare the members in the same order (share one struct)")


# ---- compilers ----------------------------------------------------------------------------------------

def find_fxc():
    env = os.environ.get("LNV_FXC")
    if env:
        return os.path.abspath(env) if os.path.isfile(env) else None
    roots = []
    if sys.platform == "win32":
        try:
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows Kits\Installed Roots") as k:
                roots.append(winreg.QueryValueEx(k, "KitsRoot10")[0])
        except OSError:
            pass
        roots.append(os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Windows Kits", "10"))
    for root in roots:
        bin_dir = pathlib.Path(root) / "bin"
        if not bin_dir.is_dir():
            continue
        versions = sorted((p for p in bin_dir.iterdir() if p.name.startswith("10.")), key=lambda p: [int(x) for x in p.name.split(".") if x.isdigit()])
        for v in reversed(versions):
            fxc = v / "x64" / "fxc.exe"
            if fxc.is_file():
                return str(fxc)
    return shutil.which("fxc")


def _find_tool(env, exe):
    path = os.environ.get(env)
    if path:
        return os.path.abspath(path) if os.path.isfile(path) else None   # relative paths fail in CreateProcess
    return shutil.which(exe)


def find_toolchain():
    return Toolchain(find_fxc(), _find_tool("LNV_DXC", "dxc"), _find_tool("LNV_SPIRV_CROSS", "spirv-cross"))


def _run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace")


def check_pinned(dxc, spirv_cross):
    """Raise ShaderError unless DXC and SPIRV-Cross are present and are the versions in toolchain.json."""
    hint = "install them with: python tools/shaderc/fetch_toolchain.py --dest DIR (it prints LNV_DXC/LNV_SPIRV_CROSS)"
    dxc_version = TOOLCHAIN["dxc"]["version"]
    if dxc is None:
        raise ShaderError(f"SPIR-V needs DXC {dxc_version} (set LNV_DXC or put dxc on PATH); {hint}")
    res = _run([dxc, "--version"])
    if f"({dxc_version}." not in res.stdout + res.stderr:
        raise ShaderError(f"{dxc} is not DXC {dxc_version} (it reports: {(res.stdout + res.stderr).strip()[:120]}); "
                          f"generated headers must come from the pinned version; {hint}")
    tag = TOOLCHAIN["spirv_cross"]["tag"]
    if spirv_cross is None:
        raise ShaderError(f"MSL needs SPIRV-Cross {tag} (set LNV_SPIRV_CROSS or put spirv-cross on PATH); {hint}")
    res = _run([spirv_cross, "--revision"])
    if tag not in res.stdout + res.stderr:
        raise ShaderError(f"{spirv_cross} is not SPIRV-Cross {tag} (it reports: {(res.stdout + res.stderr).strip()[:120]}); {hint}")


def check_toolchain(tools):
    """Raise ShaderError unless all compilers are present and DXC/SPIRV-Cross are the pinned versions."""
    if tools.fxc is None:
        raise ShaderError("DXBC needs fxc.exe from the Windows SDK (or set LNV_FXC)")
    check_pinned(tools.dxc, tools.spirv_cross)


def compile_fxc(fxc, source, entry, profile, strip, workdir, include_dirs=()):
    out = pathlib.Path(workdir) / f"{entry}.{'stripped' if strip else 'full'}.dxbc"
    cmd = [fxc, "/nologo", "/WX", "/O3", "/T", profile, "/E", entry, "/Fo", str(out)]
    for inc in include_dirs:
        cmd += ["/I", str(inc)]
    if strip:
        cmd += ["/Qstrip_reflect", "/Qstrip_debug", "/Qstrip_priv"]
    cmd.append(str(source))
    res = _run(cmd)
    if res.returncode != 0:
        raise ShaderError(f"fxc failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    return out.read_bytes()


def compile_dxc(dxc, source, entry, stage, workdir, include_dirs=()):
    out = pathlib.Path(workdir) / f"{entry}.spv"
    cmd = [dxc, *DXC_ARGS, "-T", DXC_PROFILES[stage], "-E", entry, "-Fo", str(out)]
    for inc in include_dirs:
        cmd += ["-I", str(inc)]
    cmd.append(str(source))
    res = _run(cmd)
    if res.returncode != 0:
        raise ShaderError(f"dxc failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    return out.read_bytes()


def validate_dxil(entry, blob):
    """Verify a DXC SM 6.0 DXIL container: valid DXBC envelope, DXIL chunk, and non-zero digest."""
    chunks = dxbc_chunks(blob)
    if "DXIL" not in chunks:
        raise ShaderError(f"{entry}: DXIL output lacks a DXIL chunk")
    if blob[4:20] == bytes(16):
        raise ShaderError(f"{entry}: DXIL container has an all-zero digest (unsigned DXIL)")
    return blob


def compile_dxil(dxc, source, entry, stage, workdir, include_dirs=()):
    out = pathlib.Path(workdir) / f"{entry}.dxil"
    cmd = [dxc, *DXC_DXIL_ARGS, "-T", DXC_PROFILES[stage], "-E", entry, "-Fo", str(out)]
    for inc in include_dirs:
        cmd += ["-I", str(inc)]
    cmd.append(str(source))
    res = _run(cmd)
    if res.returncode != 0:
        raise ShaderError(f"dxc (DXIL) failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    return validate_dxil(entry, out.read_bytes())


def compile_msl(spirv_cross, spirv, entry, stage, workdir):
    """Returns (MSL source bytes with LF line ends, MSL function name)."""
    src = pathlib.Path(workdir) / f"{entry}.cross.spv"
    out = pathlib.Path(workdir) / f"{entry}.metal"
    src.write_bytes(spirv)
    res = _run([spirv_cross, str(src), "--msl", "--msl-version", MSL_VERSION, "--msl-decoration-binding",
                "--entry", entry, "--stage", SPIRV_CROSS_STAGES[stage], "--output", str(out)])
    if res.returncode != 0:
        raise ShaderError(f"spirv-cross failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    text = out.read_bytes().replace(b"\r\n", b"\n")
    names = re.findall(rb"^(?:vertex|fragment|kernel)\s+\S+\s+(\w+)\(", text, re.M)
    if len(names) != 1:
        raise ShaderError(f"{entry}: expected one entry function in the MSL, found {len(names)}")
    if stage == "compute" and re.search(rb"texture2d(?:_array)?<[^>]+,\s*access::read(?:_write)?\s*>", text):
        raise ShaderError(f"{entry}: MSL contains readable storage texture; Lunivect 1.0 only supports write-only storage textures")
    return text, names[0].decode("ascii")


GLES3_UNSUPPORTED_BINDINGS = {
    "LNV_GPU_BINDING_STORAGE_BUFFER_RO",
    "LNV_GPU_BINDING_STORAGE_BUFFER_RW",
    "LNV_GPU_BINDING_STORAGE_TEXTURE",
    "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY",
    "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY",
}
GLES3_TEXTURE_BINDINGS = {
    "LNV_GPU_BINDING_TEXTURE",
    "LNV_GPU_BINDING_TEXTURE_ARRAY",
    "LNV_GPU_BINDING_TEXTURE_CUBE",
}


def _supports_gles3(stage, decls):
    if stage not in ("vertex", "fragment"):
        return False
    return all(d[2] not in GLES3_UNSUPPORTED_BINDINGS for d in decls)


def _insert_after_glsl_prologue(src, decl_line):
    lines = src.split("\n")
    idx = 0
    while idx < len(lines):
        s = lines[idx].strip()
        if (s == "" or s.startswith("#version") or s.startswith("#extension") or s.startswith("#if")
                or s.startswith("#define") or s.startswith("#else") or s.startswith("#endif")
                or s.startswith("precision ")):
            idx += 1
        else:
            break
    lines.insert(idx, decl_line)
    return "\n".join(lines)


def _postprocess_glsl(entry, stage, decls, text, is_es):
    """Apply ADR-0020 §4.2 deterministic resource naming and §4.3 u_lnv_ndc_fix injection."""
    src = text.decode("utf-8").replace("\r\n", "\n")
    if not is_es:
        src = re.sub(r"^#version 330\b(?! core)", "#version 330 core", src, count=1)
    stage_ch = "v" if stage == "vertex" else "f"

    # 1. Rename UBO block names to lnv_<v|f>b<slot> so VS b0 and FS b0 never collide.
    for _group, _binding, kind, _min_size, slot, rname in decls:
        if kind != "LNV_GPU_BINDING_UNIFORM_BUFFER":
            continue
        esc = re.escape(rname)
        new_block = f"lnv_{stage_ch}b{slot}"
        pat_type = re.compile(rf"\buniform\s+type_{esc}\b")
        pat_bare = re.compile(rf"\buniform\s+{esc}\b")
        if pat_type.search(src):
            src = pat_type.sub(f"uniform {new_block}", src)
        elif pat_bare.search(src):
            src = pat_bare.sub(f"uniform {new_block}", src)
        else:
            raise ShaderError(f"{entry}: GLSL output missing UBO block for '{rname}'")

    # 2. Rename SPIRV_Cross_Combined<tex><smp> to lnv_s_<v|f>_t<tex_slot>_s<smp_slot>.
    tex_decls = [(d[4], d[5]) for d in decls if d[2] in GLES3_TEXTURE_BINDINGS]
    smp_decls = [(d[4], d[5]) for d in decls if d[2] == "LNV_GPU_BINDING_SAMPLER"]
    combined_map = {}
    for t_slot, t_name in tex_decls:
        dummy_key = f"SPIRV_Cross_Combined{t_name}SPIRV_Cross_DummySampler"
        combined_map[dummy_key] = f"lnv_s_{stage_ch}_t{t_slot}_s255"
        for s_slot, s_name in smp_decls:
            key = f"SPIRV_Cross_Combined{t_name}{s_name}"
            val = f"lnv_s_{stage_ch}_t{t_slot}_s{s_slot}"
            if key in combined_map and combined_map[key] != val:
                raise ShaderError(f"{entry}: ambiguous combined sampler name '{key}' in GLSL")
            combined_map[key] = val

    def _repl_combined(m):
        ident = m.group(0)
        if ident not in combined_map:
            raise ShaderError(f"{entry}: unmapped combined sampler '{ident}' in GLSL")
        return combined_map[ident]

    src = re.sub(r"\bSPIRV_Cross_Combined\w+\b", _repl_combined, src)

    # Also catch samplerless textures (texelFetch / textureSize without dummy sampler):
    # SPIRV-Cross emits `uniform [highp ]sampler2D[Array|Cube] <t_name>;` directly.
    for t_slot, t_name in tex_decls:
        esc = re.escape(t_name)
        if re.search(rf"\buniform\s+(?:(?:lowp|mediump|highp)\s+)?[iu]?sampler\w+\s+{esc}\s*;", src):
            src = re.sub(rf"\b{esc}\b", f"lnv_s_{stage_ch}_t{t_slot}_s255", src)

    # 3. ADR-0020 §4.3: inject u_lnv_ndc_fix in VS (wrapper main handles early returns) and FS gl_FragCoord.
    if stage == "vertex":
        if not re.search(r"\bvoid\s+main\s*\(\s*\)", src):
            raise ShaderError(f"{entry}: GLSL vertex shader has no void main()")
        u_decl = "uniform highp vec4 u_lnv_ndc_fix;" if is_es else "uniform vec4 u_lnv_ndc_fix;"
        src = _insert_after_glsl_prologue(src, u_decl)
        src = re.sub(r"\bvoid\s+main\s*\(\s*\)", "void lnv_vs_main_()", src, count=1)
        src = src.rstrip("\n") + (
            "\n\nvoid main()\n"
            "{\n"
            "    lnv_vs_main_();\n"
            "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
            "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
            "}\n"
        )
    elif stage == "fragment" and re.search(r"\bgl_FragCoord\b", src):
        u_decl = "uniform highp vec4 u_lnv_ndc_fix;" if is_es else "uniform vec4 u_lnv_ndc_fix;"
        src = _insert_after_glsl_prologue(src, u_decl)
        src = re.sub(
            r"\bgl_FragCoord\b",
            "vec4(gl_FragCoord.x, (u_lnv_ndc_fix.x > 0.0) ? (u_lnv_ndc_fix.w - gl_FragCoord.y) : gl_FragCoord.y, gl_FragCoord.z, gl_FragCoord.w)",
            src,
        )

    return src.encode("utf-8")


def compile_glsl(spirv_cross, spirv, entry, stage, decls, io, workdir, is_es):
    """Compile SPIR-V to GLSL ES 300 (is_es=True) or GLSL 330 core (is_es=False)."""
    tag = "es3" if is_es else "330"
    src = pathlib.Path(workdir) / f"{entry}.glsl.{tag}.spv"
    out = pathlib.Path(workdir) / f"{entry}.{tag}.glsl"
    src.write_bytes(spirv)
    # HLSL says what max(NaN, x) is, GLSL does not, so that every min, max and clamp came out with isnan() around each
    # operand: a quarter of the text, which drivers compile when the program starts. Our shaders must not make NaN
    # (one still does: KI-376).
    cmd = [spirv_cross, str(src), "--no-420pack-extension", "--relax-nan-checks",
           "--entry", entry, "--stage", SPIRV_CROSS_STAGES[stage], "--output", str(out)]
    if is_es:
        cmd += ["--es", "--version", "300"]
    else:
        cmd += ["--no-es", "--version", "330", "--no-support-nonzero-baseinstance"]
    if stage == "vertex":
        for _sem, loc in sorted(io["out"].items(), key=lambda x: x[1]):
            cmd += ["--rename-interface-variable", "out", str(loc), f"lnv_v{loc}"]
    elif stage == "fragment":
        for _sem, loc in sorted(io["in"].items(), key=lambda x: x[1]):
            cmd += ["--rename-interface-variable", "in", str(loc), f"lnv_v{loc}"]
    res = _run(cmd)
    if res.returncode != 0:
        raise ShaderError(f"spirv-cross (GLSL {tag}) failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    return _postprocess_glsl(entry, stage, decls, out.read_bytes(), is_es)


# ---- reflection -> binding declarations -----------------------------------------------------------------

def reflect(spec_path, spec, stage, entry, full_blob):
    chunks = dxbc_chunks(full_blob)
    if "RDEF" not in chunks:
        raise ShaderError(f"{entry}: no reflection (RDEF) in the compiler output")
    resources, cbuffers = parse_rdef(chunks["RDEF"])
    table = spec.get("bindings", {})
    decls, used_slots = [], set()
    for r in sorted(resources, key=lambda r: (r["type"], r["bind_point"])):
        kind = KIND_BY_SIT.get(r["type"])
        if kind is None:
            raise ShaderError(f"{entry}: '{r['name']}' is a {SIT_NAMES.get(r['type'], 'resource')}, which is not supported")
        if kind == "LNV_GPU_BINDING_TEXTURE":
            if r["dim"] == SRV_DIM_TEXTURE2DARRAY:
                kind = "LNV_GPU_BINDING_TEXTURE_ARRAY"
            elif r["dim"] == SRV_DIM_TEXTURECUBE:
                kind = "LNV_GPU_BINDING_TEXTURE_CUBE"
            elif r["dim"] == SRV_DIM_TEXTURECUBEARRAY:
                kind = "LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY"
            elif r["dim"] != SRV_DIM_TEXTURE2D:
                dname = SRV_DIM_NAMES.get(r["dim"], f"dim {r['dim']}")
                raise ShaderError(f"{entry}: '{r['name']}' is a {dname}, which is not supported")
        elif kind == "LNV_GPU_BINDING_STORAGE_TEXTURE":
            if r["dim"] == SRV_DIM_TEXTURE2DARRAY:
                kind = "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY"
            elif r["dim"] != SRV_DIM_TEXTURE2D:
                dname = SRV_DIM_NAMES.get(r["dim"], f"dim {r['dim']}")
                raise ShaderError(f"{entry}: '{r['name']}' is an RW {dname}, which is not supported (only RWTexture2D and RWTexture2DArray)")
        if kind in ("LNV_GPU_BINDING_STORAGE_BUFFER_RW", "LNV_GPU_BINDING_STORAGE_TEXTURE",
                    "LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY") and stage != "compute":
            raise ShaderError(f"{entry}: '{r['name']}' ({kind}) is only valid in compute shaders")
        if r["bind_count"] != 1:
            raise ShaderError(f"{entry}: '{r['name']}' is an array of {r['bind_count']}; resource arrays are not supported")
        if r["name"] not in table:
            raise ShaderError(f"{entry}: '{r['name']}' has no group/binding in {spec_path.name} (\"bindings\")")
        gb = table[r["name"]]
        group, binding = int(gb["group"]), int(gb["binding"])
        if not (0 <= group < 4 and 0 <= binding < 16):
            raise ShaderError(f"{spec_path.name}: '{r['name']}' group {group}/binding {binding} out of range (4 groups x 16)")
        if r["bind_point"] >= SLOT_LIMITS[kind]:
            raise ShaderError(f"{entry}: '{r['name']}' uses register {r['bind_point']}; the limit is {SLOT_LIMITS[kind]}")
        key = (REGISTER_LETTER[kind], r["bind_point"])
        if key in used_slots:
            raise ShaderError(f"{entry}: register {REGISTER_LETTER[kind]}{r['bind_point']} is used twice")
        used_slots.add(key)
        min_size = cbuffers.get(r["name"], {}).get("size", 0) if kind == "LNV_GPU_BINDING_UNIFORM_BUFFER" else 0
        decls.append((group, binding, kind, min_size, r["bind_point"], r["name"]))
    if len({(d[0], d[1]) for d in decls}) != len(decls):
        raise ShaderError(f"{entry}: two resources share one group/binding")
    if stage == "vertex":
        if "ISGN" not in chunks:
            raise ShaderError(f"{entry}: no input signature")
        for e in parse_signature(chunks["ISGN"]):
            if e["system_value"] != 0:
                continue   # SV_VertexID, SV_InstanceID
            if e["semantic"].upper() != "TEXCOORD":
                raise ShaderError(f"{entry}: vertex input {e['semantic']}{e['index']} must use the semantic TEXCOORD<location>")
    return sorted(decls)


# ---- header generation ------------------------------------------------------------------------------------

def c_ident(s):
    out = "".join(c if c.isalnum() else "_" for c in s)
    return out if not out[:1].isdigit() else "_" + out


def bytes_literal(blob, indent="    "):
    lines = []
    for i in range(0, len(blob), 16):
        lines.append(indent + ", ".join(f"0x{b:02x}" for b in blob[i:i + 16]) + ",")
    return "\n".join(lines)


def words_literal(words, indent="    "):
    lines = []
    for i in range(0, len(words), 8):
        lines.append(indent + ", ".join(f"0x{w:08x}u" for w in words[i:i + 8]) + ",")
    return "\n".join(lines)


def compile_entry(spec_path, spec, source, stage, entry, tools, work, include_dirs=()):
    """Compile one entry for every format; returns a dict for header generation."""
    profile, _ = STAGES[stage]
    full = compile_fxc(tools.fxc, source, entry, profile, False, work, include_dirs=include_dirs)
    stripped = compile_fxc(tools.fxc, source, entry, profile, True, work, include_dirs=include_dirs)
    decls = reflect(spec_path, spec, stage, entry, full)
    cbuffers = parse_rdef(dxbc_chunks(full)["RDEF"])[1]
    dxil = compile_dxil(tools.dxc, source, entry, stage, work, include_dirs=include_dirs)
    spirv = compile_dxc(tools.dxc, source, entry, stage, work, include_dirs=include_dirs)
    vulkan, cross, io, workgroup_size, has_storage_tex = reflect_spirv(entry, stage, spirv, decls, cbuffers)
    msl, msl_entry = compile_msl(tools.spirv_cross, SpirvModule.pack(cross), entry, stage, work)
    glsl_es3 = None
    glsl_330 = None
    if _supports_gles3(stage, decls):
        cross_bytes = SpirvModule.pack(cross)
        glsl_es3 = compile_glsl(tools.spirv_cross, cross_bytes, entry, stage, decls, io, work, is_es=True)
        glsl_330 = compile_glsl(tools.spirv_cross, cross_bytes, entry, stage, decls, io, work, is_es=False)
    return {"stage": stage, "entry": entry, "decls": decls, "cbuffers": cbuffers,
            "dxbc": stripped, "dxil": dxil, "spirv": vulkan, "msl": msl, "msl_entry": msl_entry,
            "glsl_es3": glsl_es3, "glsl_330": glsl_330, "io": io,
            "workgroup_size": workgroup_size, "has_storage_tex": has_storage_tex}


SHADER_PRUNE_PROLOGUE = [
    "/* Prune unused backend shader bytecodes when built against configured GPU backends. */",
    "#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_D3D12) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL) || defined(LNV_GPU_HAS_GLES3)",
    "#  define LNV_SHADER_PRUNE_ 1",
    "#else",
    "#  define LNV_SHADER_PRUNE_ 0",
    "#endif",
    "",
]


def emit_entry(name, c, loader=True):
    """The code of all formats; with `loader` the function that fills in an LnvGpuShaderDesc as well."""
    stage, entry, decls = c["stage"], c["entry"], c["decls"]
    base = f"lnv_shader_{name}_{c_ident(entry)}"
    parts = [f"/* {stage} shader '{entry}' */",
             "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D11)",
             f"static const unsigned char {base}_dxbc[{len(c['dxbc'])}] = {{", bytes_literal(c["dxbc"]), "};",
             "#endif",
             "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D12)",
             f"static const unsigned char {base}_dxil[{len(c['dxil'])}] = {{", bytes_literal(c["dxil"]), "};",
             "#endif",
             "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_VULKAN)",
             f"static const uint32_t {base}_spirv[{len(c['spirv'])}] = {{", words_literal(c["spirv"]), "};",
             "#endif",
             "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_METAL)",
             f"static const unsigned char {base}_msl[{len(c['msl']) + 1}] = {{ /* MSL source + NUL */",
             bytes_literal(c["msl"] + b"\0"), "};",
             "#endif"]
    if c.get("glsl_es3") is not None:
        parts += [
            "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_GLES3_ES)",
            f"static const unsigned char {base}_glsl_es3[{len(c['glsl_es3']) + 1}] = {{ /* GLSL ES 300 + NUL */",
            bytes_literal(c["glsl_es3"] + b"\0"), "};",
            "#endif",
        ]
    if c.get("glsl_330") is not None:
        parts += [
            "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_GLES3_330)",
            f"static const unsigned char {base}_glsl_330[{len(c['glsl_330']) + 1}] = {{ /* GLSL 330 core + NUL */",
            bytes_literal(c["glsl_330"] + b"\0"), "};",
            "#endif",
        ]
    if decls:
        parts.append(f"static const LnvGpuBindingDecl {base}_bindings[{len(decls)}] = {{")
        for group, binding, kind, min_size, slot, rname in decls:
            parts.append(f"    {{{group}, {binding}, {kind}, {min_size}, {slot}}}, /* {rname} */")
        parts.append("};")
    bind_ptr = f"{base}_bindings" if decls else "NULL"
    msl_entry_line = [] if c["msl_entry"] == entry else [f'        out->entry_point = "{c["msl_entry"]}";']
    if not loader:
        return parts
    wg = c.get("workgroup_size", (0, 0, 0))
    flags_expr = "LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY" if c.get("has_storage_tex") else "0u"
    parts += [
        f"/** Fill `out` with shader '{entry}' for `format`; false if this header has no code for it. */",
        f"LNV_INLINE bool {base}(LnvGpuShaderFormat format, LnvGpuShaderDesc *out)",
        "{",
        "    out->size = (uint32_t)sizeof(LnvGpuShaderDesc);",
        f"    out->stage = {STAGES[stage][1]};",
        "    out->format = format;",
        f'    out->entry_point = "{entry}";',
        f"    out->bindings = {bind_ptr};",
        f"    out->binding_count = {len(decls)}u;",
        f'    out->debug_name = "{name}.{entry}";',
        f"    out->workgroup_size[0] = {wg[0]}u;",
        f"    out->workgroup_size[1] = {wg[1]}u;",
        f"    out->workgroup_size[2] = {wg[2]}u;",
        f"    out->flags = {flags_expr};",
        "    switch (format) {",
        "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D11)",
        "    case LNV_GPU_SHADER_DXBC:",
        f"        out->code = {base}_dxbc;",
        f"        out->code_size = sizeof({base}_dxbc);",
        "        return true;",
        "#endif",
        "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_D3D12)",
        "    case LNV_GPU_SHADER_DXIL:",
        f"        out->code = {base}_dxil;",
        f"        out->code_size = sizeof({base}_dxil);",
        "        return true;",
        "#endif",
        "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_VULKAN)",
        "    case LNV_GPU_SHADER_SPIRV:",
        f"        out->code = {base}_spirv;",
        f"        out->code_size = sizeof({base}_spirv);",
        "        return true;",
        "#endif",
        "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_METAL)",
        "    case LNV_GPU_SHADER_MSL:",
        f"        out->code = {base}_msl;",
        f"        out->code_size = sizeof({base}_msl) - 1u;",
        *msl_entry_line,
        "        return true;",
        "#endif",
    ]
    if c.get("glsl_es3") is not None:
        parts += [
            "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_GLES3_ES)",
            "    case LNV_GPU_SHADER_GLSL_ES3:",
            f"        out->code = {base}_glsl_es3;",
            f"        out->code_size = sizeof({base}_glsl_es3) - 1u;",
            '        out->entry_point = "main";',
            "        return true;",
            "#endif",
        ]
    if c.get("glsl_330") is not None:
        parts += [
            "#if !LNV_SHADER_PRUNE_ || defined(LNV_GPU_HAS_GLES3_330)",
            "    case LNV_GPU_SHADER_GLSL_330:",
            f"        out->code = {base}_glsl_330;",
            f"        out->code_size = sizeof({base}_glsl_330) - 1u;",
            '        out->entry_point = "main";',
            "        return true;",
            "#endif",
        ]
    parts += [
        "    default:",
        "        break;",
        "    }",
        "    out->code = NULL;",
        "    out->code_size = 0;",
        "    return false;",
        "}",
        "",
    ]
    return parts


def put_source(source, work):
    """A copy without the byte order mark of some editors, which fxc refuses, where the wrapper looks first."""
    data = source.read_bytes()
    if data.startswith(b"\xef\xbb\xbf"):
        (pathlib.Path(work) / source.name).write_bytes(data[3:])


def generate_render2d_custom(spec_path, spec, source, name, out_dir, tools):
    """Compile a Render2D custom fragment shader (RFC-0007 §7) wrapped with render2d_custom.hlsli."""
    if not (R2D_CUSTOM_INCLUDE / "render2d_custom.hlsli").is_file():
        raise ShaderError(f"Render2D custom template not found: {R2D_CUSTOM_INCLUDE / 'render2d_custom.hlsli'}")
    merged_spec = dict(spec)
    merged_spec["bindings"] = dict(R2D_CUSTOM_BINDINGS)
    with tempfile.TemporaryDirectory() as work:
        put_source(source, work)
        wrapper = pathlib.Path(work) / f"{name}_custom_wrapper.hlsl"
        wrapper.write_text(
            '#include "render2d_custom.hlsli"\n'
            f'#include "{source.name}"\n'
            "#define LNV_RENDER2D_CUSTOM_EMIT_MAIN_\n"
            '#include "render2d_custom.hlsli"\n',
            encoding="utf-8",
        )
        compiled = compile_entry(
            spec_path, merged_spec, wrapper, "fragment", "ps_custom", tools, work,
            include_dirs=(R2D_CUSTOM_INCLUDE, source.parent),
        )
    rdef_ubuf = compiled["cbuffers"].get("LnvCustomUniforms", {}).get("size", 0)
    if rdef_ubuf > R2D_CUSTOM_MAX_UNIFORM_BYTES:
        raise ShaderError(
            f"{spec_path.name}: LnvCustomUniforms is {rdef_ubuf} bytes; limit is {R2D_CUSTOM_MAX_UNIFORM_BYTES}")
    if "uniform_size" in spec:
        uniform_size = int(spec["uniform_size"])
        if uniform_size < 0 or uniform_size > R2D_CUSTOM_MAX_UNIFORM_BYTES:
            raise ShaderError(
                f"{spec_path.name}: uniform_size {uniform_size} out of range 0..{R2D_CUSTOM_MAX_UNIFORM_BYTES}")
        if uniform_size < rdef_ubuf:
            raise ShaderError(
                f"{spec_path.name}: uniform_size {uniform_size} is smaller than LnvCustomUniforms ({rdef_ubuf} bytes)")
    else:
        uniform_size = rdef_ubuf

    guard = f"LUNIVECT_SHADER_{name.upper()}_H"
    base = f"lnv_shader_{name}_ps_custom"
    parts = [
        f"/* Generated by tools/shaderc (render2d_custom) from {spec_path.name} ({source.name}). Do not edit; re-run shaderc.",
        " * SPDX-License-Identifier: MIT",
        f" * Formats: DXBC (fxc, shader model 5.0); DXIL (DXC {TOOLCHAIN['dxc']['version']}, shader model 6.0);",
        f" * SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']}); MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/render2d.h"',
        "",
        *SHADER_PRUNE_PROLOGUE,
    ]
    parts += emit_entry(name, compiled)
    parts += [
        "#ifndef LNV_SHADERC_MAX_FORMATS",
        "#define LNV_SHADERC_MAX_FORMATS 6",
        "#endif",
        "",
        f"/** Fill `out_frags` (up to LNV_SHADERC_MAX_FORMATS enabled formats) and `out_desc` for lnv_render2d_shader_create (uniform_size = {uniform_size}). */",
        f"LNV_INLINE void lnv_r2d_custom_shader_{name}(LnvGpuShaderDesc out_frags[LNV_SHADERC_MAX_FORMATS], LnvRender2DShaderDesc *out_desc)",
        "{",
        "    uint32_t n = 0u;",
        f"    if ({base}(LNV_GPU_SHADER_DXBC, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_DXIL, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_SPIRV, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_MSL, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_GLSL_ES3, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_GLSL_330, &out_frags[n])) n++;",
        "    out_desc->size = (uint32_t)sizeof(LnvRender2DShaderDesc);",
        "    out_desc->fragment = out_frags;",
        "    out_desc->fragment_count = n;",
        f"    out_desc->uniform_size = {uniform_size}u;",
        f'    out_desc->debug_name = "{name}";',
        "}",
        "",
        "#undef LNV_SHADER_PRUNE_",
        f"#endif /* {guard} */",
    ]
    out_dir = pathlib.Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / f"{name}.h"
    out_path.write_bytes(("\n".join(parts) + "\n").encode("utf-8"))
    return out_path


def filter_effect_parts(name, c, passes, function):
    """The table of all formats, and with `function` the one that returns the LnvFilterEffect."""
    entry, decls = c["entry"], c["decls"]
    base = f"lnv_shader_{name}_{c_ident(entry)}"
    bindings = f"{base}_bindings" if decls else "NULL"
    formats = [("LNV_GPU_HAS_D3D11", "DXBC", "dxbc", entry, 0), ("LNV_GPU_HAS_D3D12", "DXIL", "dxil", entry, 0),
               ("LNV_GPU_HAS_VULKAN", "SPIRV", "spirv", entry, 0), ("LNV_GPU_HAS_METAL", "MSL", "msl", c["msl_entry"], 1)]
    if c.get("glsl_es3") is not None:
        formats.append(("LNV_GPU_HAS_GLES3_ES", "GLSL_ES3", "glsl_es3", "main", 1))
    if c.get("glsl_330") is not None:
        formats.append(("LNV_GPU_HAS_GLES3_330", "GLSL_330", "glsl_330", "main", 1))
    frags = f"lnv_filter_effect_{name}_frags_"
    stage = STAGES["fragment"][1]
    parts = [f"static const LnvGpuShaderDesc {frags}[] = {{"]
    for macro, fmt, suffix, entry_point, nul in formats:
        size = f"sizeof({base}_{suffix})" + (" - 1u" if nul else "")
        parts += [
            f"#if !LNV_SHADER_PRUNE_ || defined({macro})",
            f"    {{(uint32_t)sizeof(LnvGpuShaderDesc), {stage}, LNV_GPU_SHADER_{fmt}, {base}_{suffix}, {size},",
            f'     "{entry_point}", {bindings}, {len(decls)}u, "{name}", {{0u, 0u, 0u}}, 0u}},',
            "#endif",
        ]
    parts += [
        "    {0u, 0u, 0u, NULL, 0u, NULL, NULL, 0u, NULL, {0u, 0u, 0u}, 0u}   /* the end */",
        "};",
        "",
    ]
    if not function:
        return parts
    parts += [
        f"/** For lnv_filter_custom(). Every C or C++ file that includes this header has an effect of its own: include it in one. */",
        f"LNV_INLINE const LnvFilterEffect *lnv_filter_effect_{name}(void)",
        "{",
        f"    static const LnvFilterEffect effect = {{(uint32_t)sizeof(LnvFilterEffect), {frags},",
        f"                                           (uint32_t)(sizeof({frags}) / sizeof({frags}[0])) - 1u, {passes}u,",
        f'                                           "{name}", NULL}};',
        "    return &effect;",
        "}",
        "",
    ]
    return parts


def generate_render2d_filter(spec_path, spec, source, name, out_dir, tools):
    """Compile a filter of an application (RFC-0052 §3) wrapped with render2d_filter.hlsli."""
    passes = spec.get("passes", 1)
    if not isinstance(passes, int) or isinstance(passes, bool) or not 1 <= passes <= R2D_FILTER_MAX_PASSES:
        raise ShaderError(f"{spec_path.name}: passes must be 1..{R2D_FILTER_MAX_PASSES}")
    merged_spec = dict(spec)
    merged_spec["bindings"] = dict(R2D_FILTER_BINDINGS)
    with tempfile.TemporaryDirectory() as work:
        put_source(source, work)
        wrapper = pathlib.Path(work) / f"{name}_filter_wrapper.hlsl"
        wrapper.write_text(
            '#include "render2d_filter.hlsli"\n'
            f'#include "{source.name}"\n'
            "#define LNV_RENDER2D_FILTER_EMIT_MAIN_\n"
            '#include "render2d_filter.hlsli"\n',
            encoding="utf-8",
        )
        try:
            compiled = compile_entry(
                spec_path, merged_spec, wrapper, "fragment", "ps_filter_custom", tools, work,
                include_dirs=(R2D_CUSTOM_INCLUDE, source.parent),
            )
        except ShaderError as e:
            if "render2d_filter.hlsli(" in str(e) and f"{source.name}(" not in str(e):   # the call in the template does not fit
                raise ShaderError(f"{e}\n{source.name}: needs a function `float4 lnv_filter(LnvFilterInput i)`") from e
            raise
    guard = f"LUNIVECT_SHADER_{name.upper()}_H"
    parts = [
        f"/* Generated by tools/shaderc (render2d_filter) from {spec_path.name} ({source.name}). Do not edit; re-run shaderc.",
        " * SPDX-License-Identifier: MIT",
        f" * Formats: DXBC (fxc, shader model 5.0); DXIL (DXC {TOOLCHAIN['dxc']['version']}, shader model 6.0);",
        f" * SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']}); MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/render2d.h"',
        "",
        *SHADER_PRUNE_PROLOGUE,
    ]
    # A function that nobody calls is an error of clang when headers are part of one large C file.
    parts += emit_entry(name, compiled, loader=False)
    parts += filter_effect_parts(name, compiled, passes, function=not spec.get("internal", False))
    parts += ["#undef LNV_SHADER_PRUNE_", f"#endif /* {guard} */"]
    out_dir = pathlib.Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / f"{name}.h"
    out_path.write_bytes(("\n".join(parts) + "\n").encode("utf-8"))
    return out_path


def generate_render3d_custom(spec_path, spec, source, name, out_dir, tools):
    """Compile a Render3D custom fragment shader (RFC-0024 §2.7) wrapped with render3d_custom.hlsli."""
    if not (R2D_CUSTOM_INCLUDE / "render3d_custom.hlsli").is_file():
        raise ShaderError(f"Render3D custom template not found: {R2D_CUSTOM_INCLUDE / 'render3d_custom.hlsli'}")
    shader_mode_str = str(spec.get("shader_mode", "surface_pbr")).lower()
    if shader_mode_str not in ("surface_pbr", "unlit"):
        raise ShaderError(f"{spec_path.name}: unknown shader_mode '{shader_mode_str}' (expected surface_pbr or unlit)")
    mode_macro = "#define LNV_R3D_CUSTOM_MODE_UNLIT 1\n" if shader_mode_str == "unlit" else ""
    c_mode = "LNV_R3D_SHADER_UNLIT" if shader_mode_str == "unlit" else "LNV_R3D_SHADER_SURFACE_PBR"

    merged_spec = dict(spec)
    merged_spec["bindings"] = dict(R3D_CUSTOM_BINDINGS)
    with tempfile.TemporaryDirectory() as work:
        put_source(source, work)
        wrapper = pathlib.Path(work) / f"{name}_r3d_custom_wrapper.hlsl"
        wrapper.write_text(
            mode_macro
            + '#include "render3d_custom.hlsli"\n'
            f'#include "{source.name}"\n'
            "#define LNV_RENDER3D_CUSTOM_EMIT_MAIN_\n"
            '#include "render3d_custom.hlsli"\n',
            encoding="utf-8",
        )
        compiled = compile_entry(
            spec_path, merged_spec, wrapper, "fragment", "ps_custom", tools, work,
            include_dirs=(R2D_CUSTOM_INCLUDE, source.parent),
        )
    rdef_ubuf = compiled["cbuffers"].get("LnvR3dCustomUniforms", {}).get("size", 0)
    if rdef_ubuf > R3D_CUSTOM_MAX_UNIFORM_BYTES:
        raise ShaderError(
            f"{spec_path.name}: LnvR3dCustomUniforms is {rdef_ubuf} bytes; limit is {R3D_CUSTOM_MAX_UNIFORM_BYTES}")
    if "uniform_size" in spec:
        uniform_size = int(spec["uniform_size"])
        if uniform_size < 0 or uniform_size > R3D_CUSTOM_MAX_UNIFORM_BYTES:
            raise ShaderError(
                f"{spec_path.name}: uniform_size {uniform_size} out of range 0..{R3D_CUSTOM_MAX_UNIFORM_BYTES}")
        if uniform_size < rdef_ubuf:
            raise ShaderError(
                f"{spec_path.name}: uniform_size {uniform_size} is smaller than LnvR3dCustomUniforms ({rdef_ubuf} bytes)")
    else:
        uniform_size = rdef_ubuf

    guard = f"LUNIVECT_SHADER_{name.upper()}_H"
    base = f"lnv_shader_{name}_ps_custom"
    parts = [
        f"/* Generated by tools/shaderc (render3d_custom) from {spec_path.name} ({source.name}). Do not edit; re-run shaderc.",
        " * SPDX-License-Identifier: MIT",
        f" * Formats: DXBC (fxc, shader model 5.0); DXIL (DXC {TOOLCHAIN['dxc']['version']}, shader model 6.0);",
        f" * SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']}); MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/render3d.h"',
        "",
        *SHADER_PRUNE_PROLOGUE,
    ]
    parts += emit_entry(name, compiled)
    parts += [
        "#ifndef LNV_SHADERC_MAX_FORMATS",
        "#define LNV_SHADERC_MAX_FORMATS 6",
        "#endif",
        "",
        f"/** Fill `out_frags` (up to LNV_SHADERC_MAX_FORMATS enabled formats) and `out_desc` for lnv_r3d_shader_create (uniform_size = {uniform_size}). */",
        f"LNV_INLINE void lnv_r3d_custom_shader_{name}(LnvGpuShaderDesc out_frags[LNV_SHADERC_MAX_FORMATS], LnvR3dShaderDesc *out_desc)",
        "{",
        "    uint32_t n = 0u;",
        f"    if ({base}(LNV_GPU_SHADER_DXBC, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_DXIL, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_SPIRV, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_MSL, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_GLSL_ES3, &out_frags[n])) n++;",
        f"    if ({base}(LNV_GPU_SHADER_GLSL_330, &out_frags[n])) n++;",
        "    out_desc->size = (uint32_t)sizeof(LnvR3dShaderDesc);",
        f"    out_desc->mode = {c_mode};",
        "    out_desc->fragment = out_frags;",
        "    out_desc->fragment_count = n;",
        f"    out_desc->uniform_size = {uniform_size}u;",
        f'    out_desc->debug_name = "{name}";',
        "}",
        "",
        "#undef LNV_SHADER_PRUNE_",
        f"#endif /* {guard} */",
    ]
    out_dir = pathlib.Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / f"{name}.h"
    out_path.write_bytes(("\n".join(parts) + "\n").encode("utf-8"))
    return out_path


def generate(spec_path, out_dir, tools):
    spec_path = pathlib.Path(spec_path)
    spec = json.loads(spec_path.read_text(encoding="utf-8"))
    if spec.get("mode") == "render2d_filter" and "filters" in spec:   # several small ones, a header for each
        paths = []
        names = set()
        for one in spec["filters"]:
            source = (spec_path.parent / one["source"]).resolve()
            if not source.is_file():
                raise ShaderError(f"{spec_path.name}: source {one['source']} not found")
            one = {"internal": spec.get("internal", False), **one}   # only the table: src/render2d/effects has its own descriptors
            name = c_ident(one.get("name", source.stem))
            if name.lower() in names:   # the second header would take the place of the first
                raise ShaderError(f"{spec_path.name}: two filters are called {name}; give one of them a \"name\"")
            names.add(name.lower())
            paths.append(generate_render2d_filter(spec_path, one, source, name, out_dir, tools))
        return paths
    source = (spec_path.parent / spec["source"]).resolve()
    name = c_ident(spec.get("name", spec_path.name.split(".")[0]))
    if not source.is_file():
        raise ShaderError(f"{spec_path.name}: source {spec['source']} not found")
    for tool, what in ((tools.fxc, "fxc"), (tools.dxc, "dxc"), (tools.spirv_cross, "spirv-cross")):
        if tool is None:
            raise ShaderError(f"{what} not found (see check_toolchain)")
    if spec.get("mode") == "render2d_custom":
        return generate_render2d_custom(spec_path, spec, source, name, out_dir, tools)
    if spec.get("mode") == "render2d_filter":
        return generate_render2d_filter(spec_path, spec, source, name, out_dir, tools)
    if spec.get("mode") == "render3d_custom":
        return generate_render3d_custom(spec_path, spec, source, name, out_dir, tools)
    compiled = []
    with tempfile.TemporaryDirectory() as work:
        for e in spec["entries"]:
            if e["stage"] not in STAGES:
                raise ShaderError(f"{spec_path.name}: unknown stage {e['stage']}")
            compiled.append(compile_entry(spec_path, spec, source, e["stage"], e["entry"], tools, work))
    check_stage_interfaces([(c["entry"], c["stage"], c["io"]) for c in compiled])
    guard = f"LUNIVECT_SHADER_{name.upper()}_H"
    parts = [
        f"/* Generated by tools/shaderc from {spec_path.name} ({spec['source']}). Do not edit; re-run shaderc.",
        " * SPDX-License-Identifier: MIT",
        f" * Formats: DXBC (fxc, shader model 5.0); DXIL (DXC {TOOLCHAIN['dxc']['version']}, shader model 6.0);",
        f" * SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']}); MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/gpu.h"',
        "",
        *SHADER_PRUNE_PROLOGUE,
    ]
    for c in compiled:
        parts += emit_entry(name, c)
    parts.append("#undef LNV_SHADER_PRUNE_")
    parts.append(f"#endif /* {guard} */")
    out_dir = pathlib.Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / f"{name}.h"
    out_path.write_bytes(("\n".join(parts) + "\n").encode("utf-8"))
    return out_path


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("specs", nargs="*", help="*.shader.json files")
    ap.add_argument("--render2d-custom", dest="custom_hlsl", help="compile one Render2D custom HLSL file directly")
    ap.add_argument("--render2d-filter", dest="filter_hlsl", help="compile one Render2D layer filter directly")
    ap.add_argument("--passes", type=int, default=1, help="for --render2d-filter: how often it runs, each time on its own result (1..4)")
    ap.add_argument("--render3d-custom", dest="custom3d_hlsl", help="compile one Render3D custom HLSL file directly")
    ap.add_argument("--shader-mode", choices=["surface_pbr", "unlit"], default="surface_pbr",
                    help="shader mode for --render3d-custom (default: surface_pbr)")
    ap.add_argument("--name", help="output C symbol/header name for --render2d-custom / --render2d-filter / --render3d-custom")
    ap.add_argument("--uniform-size", type=int, default=None, help="explicit uniform byte size (<= 256) for custom shader modes")
    ap.add_argument("--out", required=True, help="directory for the generated headers")
    args = ap.parse_args(argv)
    if not args.specs and not args.custom_hlsl and not args.filter_hlsl and not args.custom3d_hlsl:
        ap.error("provide one or more *.shader.json specs or --render2d-custom / --render2d-filter / --render3d-custom FILE")
    tools = find_toolchain()
    try:
        check_toolchain(tools)
        if args.custom_hlsl:
            src = pathlib.Path(args.custom_hlsl).resolve()
            if not src.is_file():
                raise ShaderError(f"source {args.custom_hlsl} not found")
            cname = c_ident(args.name or src.stem)
            cspec = {"mode": "render2d_custom", "source": src.name, "name": cname}
            if args.uniform_size is not None:
                cspec["uniform_size"] = args.uniform_size
            path = generate_render2d_custom(src, cspec, src, cname, args.out, tools)
            print(f"shaderc: wrote {path}")
        if args.filter_hlsl:
            src = pathlib.Path(args.filter_hlsl).resolve()
            if not src.is_file():
                raise ShaderError(f"source {args.filter_hlsl} not found")
            cname = c_ident(args.name or src.stem)
            cspec = {"mode": "render2d_filter", "source": src.name, "name": cname, "passes": args.passes}
            path = generate_render2d_filter(src, cspec, src, cname, args.out, tools)
            print(f"shaderc: wrote {path}")
        if args.custom3d_hlsl:
            src = pathlib.Path(args.custom3d_hlsl).resolve()
            if not src.is_file():
                raise ShaderError(f"source {args.custom3d_hlsl} not found")
            cname = c_ident(args.name or src.stem)
            cspec = {"mode": "render3d_custom", "shader_mode": args.shader_mode, "source": src.name, "name": cname}
            if args.uniform_size is not None:
                cspec["uniform_size"] = args.uniform_size
            path = generate_render3d_custom(src, cspec, src, cname, args.out, tools)
            print(f"shaderc: wrote {path}")
        for spec in args.specs:
            paths = generate(spec, args.out, tools)
            for path in paths if isinstance(paths, list) else [paths]:
                print(f"shaderc: wrote {path}")
    except (ShaderError, OSError, ValueError, KeyError) as e:
        print(f"shaderc: error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
