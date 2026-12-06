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
TOOLCHAIN = json.loads((HERE / "toolchain.json").read_text(encoding="utf-8"))

STAGES = {"vertex": ("vs_5_0", "LNV_GPU_STAGE_VERTEX"), "fragment": ("ps_5_0", "LNV_GPU_STAGE_FRAGMENT")}
KIND_BY_SIT = {0: "LNV_GPU_BINDING_UNIFORM_BUFFER", 2: "LNV_GPU_BINDING_TEXTURE", 3: "LNV_GPU_BINDING_SAMPLER"}
SRV_DIM_TEXTURE2D, SRV_DIM_TEXTURE2DARRAY = 4, 5
SRV_DIM_NAMES = {0: "unknown", 1: "buffer", 2: "Texture1D", 3: "Texture1DArray", 4: "Texture2D",
                 5: "Texture2DArray", 6: "Texture2DMS", 7: "Texture2DMSArray", 8: "Texture3D",
                 9: "TextureCube", 10: "TextureCubeArray"}
SLOT_LIMITS = {"LNV_GPU_BINDING_UNIFORM_BUFFER": 14, "LNV_GPU_BINDING_TEXTURE": 64,
               "LNV_GPU_BINDING_TEXTURE_ARRAY": 64, "LNV_GPU_BINDING_SAMPLER": 16}
REGISTER_LETTER = {"LNV_GPU_BINDING_UNIFORM_BUFFER": "b", "LNV_GPU_BINDING_TEXTURE": "t",
                   "LNV_GPU_BINDING_TEXTURE_ARRAY": "t", "LNV_GPU_BINDING_SAMPLER": "s"}
SIT_NAMES = {0: "cbuffer", 1: "tbuffer", 2: "texture", 3: "sampler", 4: "RW texture", 5: "structured buffer",
             6: "RW structured buffer", 7: "byte-address buffer", 8: "RW byte-address buffer",
             9: "append buffer", 10: "consume buffer", 11: "RW structured buffer with counter"}

# DXC: b# registers keep their number as binding, t# and s# are shifted so the three kinds never
# collide (and the kind can be read back from the binding). shaderc rewrites them afterwards.
BINDING_SHIFT = {"LNV_GPU_BINDING_UNIFORM_BUFFER": 0, "LNV_GPU_BINDING_TEXTURE": 100,
                 "LNV_GPU_BINDING_TEXTURE_ARRAY": 100, "LNV_GPU_BINDING_SAMPLER": 200}
DXC_PROFILES = {"vertex": "vs_6_0", "fragment": "ps_6_0"}
DXC_ARGS = ["-spirv", "-HV", "2018", "-WX", "-O3", "-fspv-target-env=vulkan1.1", "-fvk-use-dx-position-w",
            "-fvk-t-shift", "100", "0", "-fvk-s-shift", "200", "0"]
MSL_VERSION = "20100"
SPIRV_CROSS_STAGES = {"vertex": "vert", "fragment": "frag"}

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
OP_NAME, OP_MEMBER_NAME, OP_ENTRY_POINT, OP_TYPE_IMAGE, OP_TYPE_POINTER = 5, 6, 15, 25, 32
OP_VARIABLE, OP_DECORATE, OP_MEMBER_DECORATE = 59, 71, 72
SPV_DIM_2D = 1
DEC_BUILTIN, DEC_LOCATION, DEC_BINDING, DEC_DESCRIPTOR_SET, DEC_OFFSET = 11, 30, 33, 34, 35
SC_UNIFORM_CONSTANT, SC_INPUT, SC_UNIFORM, SC_OUTPUT, SC_PRIVATE, SC_FUNCTION = 0, 1, 2, 3, 6, 7
EXECUTION_MODEL = {"vertex": 0, "fragment": 4}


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
        i = 5
        while i < len(self.words):
            count, op = self.words[i] >> 16, self.words[i] & 0xFFFF
            if count == 0 or i + count > len(self.words):
                raise ShaderError("corrupt SPIR-V instruction stream")
            ops = self.words[i + 1:i + count]
            if op == OP_NAME and len(ops) >= 2:
                self.names[ops[0]] = _spv_string(ops[1:])[0]
            elif op == OP_MEMBER_NAME and len(ops) >= 3:
                self.member_names[(ops[0], ops[1])] = _spv_string(ops[2:])[0]
            elif op == OP_ENTRY_POINT and len(ops) >= 3:
                name, used = _spv_string(ops[2:])
                self.entry_points.append((ops[0], name, ops[2 + used:]))
            elif op == OP_TYPE_IMAGE and len(ops) >= 7:
                self.images[ops[0]] = (ops[2], ops[4])   # (Dim, Arrayed)
            elif op == OP_TYPE_POINTER and len(ops) == 3:
                self.pointers[ops[0]] = ops[2]
            elif op == OP_VARIABLE and len(ops) >= 3:
                self.variables[ops[1]] = (ops[0], ops[2])
            elif op == OP_DECORATE and len(ops) >= 2:
                self.decorations.setdefault(ops[0], {})[ops[1]] = (i + 3, ops[2]) if len(ops) >= 3 else (None, None)
            elif op == OP_MEMBER_DECORATE and len(ops) >= 4 and ops[2] == DEC_OFFSET:
                self.member_offsets[(ops[0], ops[1])] = ops[3]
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


def reflect_spirv(entry, stage, blob, decls, cbuffers):
    """Check DXC's SPIR-V against the DXBC reflection (`decls` from reflect(), `cbuffers` from
    parse_rdef()). Returns (Vulkan words, words for SPIRV-Cross, {"in"/"out": {semantic: location}}).
    The Vulkan copy has the spec's set/binding; the SPIRV-Cross copy has set 0 and binding = slot."""
    module = SpirvModule(blob)
    eps = [ep for ep in module.entry_points if ep[1] == entry]
    if len(eps) != 1 or eps[0][0] != EXECUTION_MODEL[stage]:
        raise ShaderError(f"{entry}: the SPIR-V has no {stage} entry point '{entry}'")
    by_name = {d[5]: d for d in decls}
    vulkan, cross = list(module.words), list(module.words)
    for var, (pointer_type, storage) in sorted(module.variables.items()):
        name = module.names.get(var, f"%{var}")
        if storage not in (SC_UNIFORM_CONSTANT, SC_UNIFORM):
            if storage not in (SC_INPUT, SC_OUTPUT, SC_PRIVATE, SC_FUNCTION):
                raise ShaderError(f"{entry}: '{name}' uses SPIR-V storage class {storage}, which Phase 1 does not support")
            continue
        set_at, _set = module.decoration(var, DEC_DESCRIPTOR_SET)
        binding_at, binding = module.decoration(var, DEC_BINDING)
        if set_at is None or binding_at is None:
            raise ShaderError(f"{entry}: SPIR-V resource '{name}' has no descriptor set/binding")
        if storage == SC_UNIFORM:
            kind = "LNV_GPU_BINDING_UNIFORM_BUFFER"
        elif binding >= 200:
            kind = "LNV_GPU_BINDING_SAMPLER"
        else:
            img = module.images.get(module.pointers.get(pointer_type))
            if img is not None:
                spv_dim, arrayed = img
                if spv_dim != SPV_DIM_2D:
                    raise ShaderError(f"{entry}: '{name}' has unsupported SPIR-V image Dim {spv_dim}")
                kind = "LNV_GPU_BINDING_TEXTURE_ARRAY" if arrayed else "LNV_GPU_BINDING_TEXTURE"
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
        cross[set_at], cross[binding_at] = 0, decl[4]
        if kind == "LNV_GPU_BINDING_UNIFORM_BUFFER":
            check_cbuffer_layout(entry, name, module, pointer_type, cbuffers.get(name, {}).get("members", []))
    io = {"in": {}, "out": {}}
    for var in eps[0][2]:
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
    else:
        for semantic, location in sorted(io["out"].items()):
            base, index = split_semantic(semantic)
            if base == "SV_TARGET" and index != location:
                raise ShaderError(f"{entry}: {semantic} gets SPIR-V location {location}")
    return vulkan, cross, io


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
    names = re.findall(rb"^(?:vertex|fragment)\s+\S+\s+(\w+)\(", text, re.M)
    if len(names) != 1:
        raise ShaderError(f"{entry}: expected one entry function in the MSL, found {len(names)}")
    return text, names[0].decode("ascii")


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
            raise ShaderError(f"{entry}: '{r['name']}' is a {SIT_NAMES.get(r['type'], 'resource')}, which Phase 1 does not support")
        if kind == "LNV_GPU_BINDING_TEXTURE":
            if r["dim"] == SRV_DIM_TEXTURE2DARRAY:
                kind = "LNV_GPU_BINDING_TEXTURE_ARRAY"
            elif r["dim"] != SRV_DIM_TEXTURE2D:
                dname = SRV_DIM_NAMES.get(r["dim"], f"dim {r['dim']}")
                raise ShaderError(f"{entry}: '{r['name']}' is a {dname}, which is not supported")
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
    spirv = compile_dxc(tools.dxc, source, entry, stage, work, include_dirs=include_dirs)
    vulkan, cross, io = reflect_spirv(entry, stage, spirv, decls, cbuffers)
    msl, msl_entry = compile_msl(tools.spirv_cross, SpirvModule.pack(cross), entry, stage, work)
    return {"stage": stage, "entry": entry, "decls": decls, "cbuffers": cbuffers,
            "dxbc": stripped, "spirv": vulkan, "msl": msl, "msl_entry": msl_entry, "io": io}


def emit_entry(name, c):
    stage, entry, decls = c["stage"], c["entry"], c["decls"]
    base = f"lnv_shader_{name}_{c_ident(entry)}"
    parts = [f"/* {stage} shader '{entry}' */",
             f"static const unsigned char {base}_dxbc[{len(c['dxbc'])}] = {{", bytes_literal(c["dxbc"]), "};",
             f"static const uint32_t {base}_spirv[{len(c['spirv'])}] = {{", words_literal(c["spirv"]), "};",
             f"static const unsigned char {base}_msl[{len(c['msl']) + 1}] = {{ /* MSL source + NUL */",
             bytes_literal(c["msl"] + b"\0"), "};"]
    if decls:
        parts.append(f"static const LnvGpuBindingDecl {base}_bindings[{len(decls)}] = {{")
        for group, binding, kind, min_size, slot, rname in decls:
            parts.append(f"    {{{group}, {binding}, {kind}, {min_size}, {slot}}}, /* {rname} */")
        parts.append("};")
    bind_ptr = f"{base}_bindings" if decls else "NULL"
    msl_entry_line = [] if c["msl_entry"] == entry else [f'        out->entry_point = "{c["msl_entry"]}";']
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
        "    switch (format) {",
        "    case LNV_GPU_SHADER_DXBC:",
        f"        out->code = {base}_dxbc;",
        f"        out->code_size = sizeof({base}_dxbc);",
        "        return true;",
        "    case LNV_GPU_SHADER_SPIRV:",
        f"        out->code = {base}_spirv;",
        f"        out->code_size = sizeof({base}_spirv);",
        "        return true;",
        "    case LNV_GPU_SHADER_MSL:",
        f"        out->code = {base}_msl;",
        f"        out->code_size = sizeof({base}_msl) - 1u;",
        *msl_entry_line,
        "        return true;",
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


def generate_render2d_custom(spec_path, spec, source, name, out_dir, tools):
    """Compile a Render2D custom fragment shader (RFC-0007 §7) wrapped with render2d_custom.hlsli."""
    if not (R2D_CUSTOM_INCLUDE / "render2d_custom.hlsli").is_file():
        raise ShaderError(f"Render2D custom template not found: {R2D_CUSTOM_INCLUDE / 'render2d_custom.hlsli'}")
    merged_spec = dict(spec)
    merged_spec["bindings"] = dict(R2D_CUSTOM_BINDINGS)
    with tempfile.TemporaryDirectory() as work:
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
        f" * Formats: DXBC (fxc, shader model 5.0); SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']});",
        f" * MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/render2d.h"',
        "",
    ]
    parts += emit_entry(name, compiled)
    parts += [
        f"/** Fill `out_frags[3]` and `out_desc` for lnv_render2d_shader_create (uniform_size = {uniform_size}). */",
        f"LNV_INLINE void lnv_r2d_custom_shader_{name}(LnvGpuShaderDesc out_frags[3], LnvRender2DShaderDesc *out_desc)",
        "{",
        f"    (void){base}(LNV_GPU_SHADER_DXBC, &out_frags[0]);",
        f"    (void){base}(LNV_GPU_SHADER_SPIRV, &out_frags[1]);",
        f"    (void){base}(LNV_GPU_SHADER_MSL, &out_frags[2]);",
        "    out_desc->size = (uint32_t)sizeof(LnvRender2DShaderDesc);",
        "    out_desc->fragment = out_frags;",
        "    out_desc->fragment_count = 3u;",
        f"    out_desc->uniform_size = {uniform_size}u;",
        f'    out_desc->debug_name = "{name}";',
        "}",
        "",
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
    source = (spec_path.parent / spec["source"]).resolve()
    name = c_ident(spec.get("name", spec_path.name.split(".")[0]))
    if not source.is_file():
        raise ShaderError(f"{spec_path.name}: source {spec['source']} not found")
    for tool, what in ((tools.fxc, "fxc"), (tools.dxc, "dxc"), (tools.spirv_cross, "spirv-cross")):
        if tool is None:
            raise ShaderError(f"{what} not found (see check_toolchain)")
    if spec.get("mode") == "render2d_custom":
        return generate_render2d_custom(spec_path, spec, source, name, out_dir, tools)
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
        f" * Formats: DXBC (fxc, shader model 5.0); SPIR-V 1.3 for Vulkan 1.1 (DXC {TOOLCHAIN['dxc']['version']});",
        f" * MSL {int(MSL_VERSION[:-4])}.{int(MSL_VERSION[-4:-2])} (SPIRV-Cross {TOOLCHAIN['spirv_cross']['tag']}). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/gpu.h"',
        "",
    ]
    for c in compiled:
        parts += emit_entry(name, c)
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
    ap.add_argument("--name", help="output C symbol/header name for --render2d-custom")
    ap.add_argument("--uniform-size", type=int, default=None, help="explicit uniform byte size (<= 256) for --render2d-custom")
    ap.add_argument("--out", required=True, help="directory for the generated headers")
    args = ap.parse_args(argv)
    if not args.specs and not args.custom_hlsl:
        ap.error("provide one or more *.shader.json specs or --render2d-custom FILE")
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
        for spec in args.specs:
            path = generate(spec, args.out, tools)
            print(f"shaderc: wrote {path}")
    except (ShaderError, OSError, ValueError, KeyError) as e:
        print(f"shaderc: error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
