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

For each entry the tool compiles the source, reads the reflection the compiler produced and
writes DIR/<name>.h with the bytecode and an LnvGpuBindingDecl array whose `slot` is the
register the compiler actually assigned. Outputs are deterministic, so they can be committed
and re-generated in CI (tools/checks/generated.json).

Formats: DXBC (D3D11) through FXC from the Windows SDK. SPIR-V (DXC with SPIR-V code generation)
and MSL (SPIRV-Cross) are not implemented yet (docs/status/feature-matrix.md).

Rules it enforces:
  - every resource a shader uses has a group/binding in the spec, and one shader uses each
    register once (arrays of resources are not supported);
  - vertex shader inputs use the semantic TEXCOORD<location> (the D3D11 backend matches
    pipeline attributes by that semantic) or a system value (SV_VertexID, SV_InstanceID).
SPDX-License-Identifier: MIT
"""
import argparse
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

STAGES = {"vertex": ("vs_5_0", "LNV_GPU_STAGE_VERTEX"), "fragment": ("ps_5_0", "LNV_GPU_STAGE_FRAGMENT")}
KIND_BY_SIT = {0: "LNV_GPU_BINDING_UNIFORM_BUFFER", 2: "LNV_GPU_BINDING_TEXTURE", 3: "LNV_GPU_BINDING_SAMPLER"}
SLOT_LIMITS = {"LNV_GPU_BINDING_UNIFORM_BUFFER": 14, "LNV_GPU_BINDING_TEXTURE": 64, "LNV_GPU_BINDING_SAMPLER": 16}
SIT_NAMES = {0: "cbuffer", 1: "tbuffer", 2: "texture", 3: "sampler", 4: "RW texture", 5: "structured buffer",
             6: "RW structured buffer", 7: "byte-address buffer", 8: "RW byte-address buffer",
             9: "append buffer", 10: "consume buffer", 11: "RW structured buffer with counter"}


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
    """Resource bindings and constant buffer sizes from an RDEF chunk.
    Returns ([{name, type, bind_point, bind_count}], {cbuffer name: size})."""
    if len(data) < 28:
        raise ShaderError("RDEF chunk too small")
    cb_count, cb_off, res_count, res_off = struct.unpack_from("<IIII", data, 0)
    resources = []
    for i in range(res_count):
        o = res_off + 32 * i
        if o + 32 > len(data):
            raise ShaderError("RDEF resource table exceeds the chunk")
        name_off, sit, _ret, _dim, _samples, bind_point, bind_count, _flags = struct.unpack_from("<8I", data, o)
        resources.append({"name": _cstr(data, name_off), "type": sit, "bind_point": bind_point, "bind_count": bind_count})
    cbuffers = {}
    for i in range(cb_count):
        o = cb_off + 24 * i
        if o + 24 > len(data):
            raise ShaderError("RDEF constant buffer table exceeds the chunk")
        name_off, _vars, _var_off, size, _flags, _type = struct.unpack_from("<6I", data, o)
        cbuffers[_cstr(data, name_off)] = size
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


# ---- compiler discovery -----------------------------------------------------------------------------

def find_fxc():
    env = os.environ.get("LNV_FXC")
    if env:
        return env if os.path.isfile(env) else None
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


def compile_fxc(fxc, source, entry, profile, strip, workdir):
    out = pathlib.Path(workdir) / f"{entry}.{'stripped' if strip else 'full'}.dxbc"
    cmd = [fxc, "/nologo", "/WX", "/O3", "/T", profile, "/E", entry, "/Fo", str(out)]
    if strip:
        cmd += ["/Qstrip_reflect", "/Qstrip_debug", "/Qstrip_priv"]
    cmd.append(str(source))
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise ShaderError(f"fxc failed for {entry}:\n{(res.stdout + res.stderr).strip()}")
    return out.read_bytes()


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
        key = (kind, r["bind_point"])
        if key in used_slots:
            raise ShaderError(f"{entry}: register {r['bind_point']} is used twice")
        used_slots.add(key)
        min_size = cbuffers.get(r["name"], 0) if kind == "LNV_GPU_BINDING_UNIFORM_BUFFER" else 0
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


def generate(spec_path, out_dir, fxc):
    spec_path = pathlib.Path(spec_path)
    spec = json.loads(spec_path.read_text(encoding="utf-8"))
    source = (spec_path.parent / spec["source"]).resolve()
    name = c_ident(spec.get("name", spec_path.name.split(".")[0]))
    if not source.is_file():
        raise ShaderError(f"{spec_path.name}: source {spec['source']} not found")
    if fxc is None:
        raise ShaderError("DXBC needs fxc.exe from the Windows SDK (or set LNV_FXC)")
    guard = f"LUNIVECT_SHADER_{name.upper()}_H"
    parts = [
        f"/* Generated by tools/shaderc from {spec_path.name} ({spec['source']}). Do not edit; re-run shaderc.",
        " * SPDX-License-Identifier: MIT",
        " * Formats: DXBC (fxc, shader model 5.0). */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lunivect/gpu.h"',
        "",
    ]
    with tempfile.TemporaryDirectory() as work:
        for e in spec["entries"]:
            stage, entry = e["stage"], e["entry"]
            if stage not in STAGES:
                raise ShaderError(f"{spec_path.name}: unknown stage {stage}")
            profile, stage_c = STAGES[stage]
            full = compile_fxc(fxc, source, entry, profile, False, work)
            stripped = compile_fxc(fxc, source, entry, profile, True, work)
            decls = reflect(spec_path, spec, stage, entry, full)
            base = f"lnv_shader_{name}_{c_ident(entry)}"
            parts.append(f"/* {stage} shader '{entry}' */")
            parts.append(f"static const unsigned char {base}_dxbc[{len(stripped)}] = {{")
            parts.append(bytes_literal(stripped))
            parts.append("};")
            if decls:
                parts.append(f"static const LnvGpuBindingDecl {base}_bindings[{len(decls)}] = {{")
                for group, binding, kind, min_size, slot, rname in decls:
                    parts.append(f"    {{{group}, {binding}, {kind}, {min_size}, {slot}}}, /* {rname} */")
                parts.append("};")
            bind_ptr = f"{base}_bindings" if decls else "NULL"
            parts += [
                f"/** Fill `out` with shader '{entry}' for `format`; false if this header has no code for it. */",
                f"LNV_INLINE bool {base}(LnvGpuShaderFormat format, LnvGpuShaderDesc *out)",
                "{",
                "    out->size = (uint32_t)sizeof(LnvGpuShaderDesc);",
                f"    out->stage = {stage_c};",
                "    out->format = format;",
                f'    out->entry_point = "{entry}";',
                f"    out->bindings = {bind_ptr};",
                f"    out->binding_count = {len(decls)}u;",
                f'    out->debug_name = "{name}.{entry}";',
                "    if (format == LNV_GPU_SHADER_DXBC) {",
                f"        out->code = {base}_dxbc;",
                f"        out->code_size = sizeof({base}_dxbc);",
                "        return true;",
                "    }",
                "    out->code = NULL;",
                "    out->code_size = 0;",
                "    return false;",
                "}",
                "",
            ]
    parts.append(f"#endif /* {guard} */")
    out_dir = pathlib.Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path = out_dir / f"{name}.h"
    out_path.write_bytes(("\n".join(parts) + "\n").encode("utf-8"))
    return out_path


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("specs", nargs="+", help="*.shader.json files")
    ap.add_argument("--out", required=True, help="directory for the generated headers")
    args = ap.parse_args(argv)
    fxc = find_fxc()
    try:
        for spec in args.specs:
            path = generate(spec, args.out, fxc)
            print(f"shaderc: wrote {path}")
    except (ShaderError, OSError, ValueError, KeyError) as e:
        print(f"shaderc: error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
