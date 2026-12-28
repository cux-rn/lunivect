# `.lnvlb` v1 Binary Layout Format Specification (Normative)

> Version: v1.0 **Normative** · 2026-12-09 · Reference: `RFC-0015` §4, `T3-LAY-02`
> SPDX-License-Identifier: MIT

All multi-byte integers are **Little-Endian**. IEEE-754 `float` (32-bit) and `double` (64-bit) are encoded as their Little-Endian `uint32_t` / `uint64_t` bit representations. Every section starts at a **4-byte aligned** byte offset from byte `0` of the file. Decoders **must** parse field-by-field with explicit bounds checks and must **never** cast or `memcpy` raw input bytes into C structs.

---

## 1. File Header (64 bytes, offsets `0..63`)

| Offset | Size | Type | Field | Normative Rules |
|---:|---:|---|---|---|
| `0` | 4 | `u8[4]` | `magic` | Exact ASCII `'L','N','V','L'` (`0x4C, 0x4E, 0x56, 0x4C`) |
| `4` | 2 | `u16` | `format_version` | `1`, or `2` if the file has a color that sRGB does not have: a value of kind `26`, or a brush with bit `0x80` (RFC-0055 §4.6). A compiler writes `2` only then, so a file without such colors is the same as before. Anything else is `LNV_ERR_UNSUPPORTED` |
| `6` | 2 | `u16` | `lang_major` | Must equal `1` (otherwise `LNV_ERR_UNSUPPORTED`) |
| `8` | 4 | `u32` | `flags` | Bit `0`: `HAS_DEBUG (0x1)`; Bit `1`: `HAS_THEME (0x2)`; bits `2..31` reserved (must be `0`) |
| `12` | 4 | `u32` | `total_size` | Must equal exact input byte length; range `[64, 8 388 608]` (8 MiB) |
| `16` | 8 | `u64` | `metadata_hash` | 64-bit FNV-1a hash of the widget/property/event/token table that was used when compiling: the built-in one, going on over the widgets of the application if `layoutc --widgets` gave some (RFC-0043 §9.5). Not checked on load: properties are found by name |
| `24` | 4 | `u32` | `crc32c` | Castagnoli CRC32C (poly `0x82F63B78`, init `~0`, final XOR `~0`) over `[0..total_size)` with bytes `[24..28)` zeroed |
| `28` | 2 | `u16` | `doc_kind` | `0=UI`, `1=Library`, `2=Component`, `3=StyleSheet`, `4=Theme` (`>4` → `LNV_ERR_INVALID_DATA`) |
| `30` | 2 | `u16` | `section_count` | Number of section directory entries; `<= 32` |
| `32` | 32 | `u32[8]` | `reserved` | Must all be `0` |

---

## 2. Section Directory (`section_count * 16` bytes, starting at offset `64`)

Each 16-byte entry:

| Offset | Size | Type | Field | Normative Rules |
|---:|---:|---|---|---|
| `0` | 4 | `u8[4]` | `fourcc` | ASCII section tag (unique within file) |
| `4` | 4 | `u32` | `flags` | Bit `0`: `REQUIRED (0x1)`; unknown section with `REQUIRED=1` → `LNV_ERR_UNSUPPORTED`, `REQUIRED=0` → skipped |
| `8` | 4 | `u32` | `offset` | 4-byte aligned, `>= 64 + section_count * 16`, `<= total_size` |
| `12` | 4 | `u32` | `size` | Overflow-safe `offset + size <= total_size`; no two sections may overlap |

Required sections by `doc_kind`:
- Always required: `STRT`, `SYMT`, `VALP`.
- `UI` (`0`) and `Component` (`2`): `NODE` required.
- `StyleSheet` (`3`) and `Theme` (`4`): `STYL` required.

---

## 3. Standard Sections

### 3.1 `STRT` — UTF-8 String Pool (Required)
- `u32 count` (`>= 1`, entry `0` must be empty string `""`).
- Followed by `count` entries: `u32 byte_len` + `u8 bytes[byte_len]` + `u8 nul (0x00)`.
- Decoder validates valid UTF-8 and exact trailing `0x00` for every entry; total pool capped by file size (`<= 8 MiB`).

### 3.2 `SYMT` — Symbol Table (Required)
- `u32 count`.
- Followed by `count` entries (8 bytes each):
  - `u8 kind` (`0=WIDGET`, `1=PROP`, `2=EVENT`, `3=TOKEN`)
  - `u8 vtype` (`0..20`, matching `LnvValueType`)
  - `u8 is_attached` (`0` or `1`)
  - `u8 reserved` (`0`)
  - `u32 name_str` (valid `STRT` index)

### 3.3 `VALP` — Constant & Intrinsic Value Pool (Required)
- `u32 count`.
- Followed by `count` variable-length records: `u8 kind` (`0..25`; `0..26` in version 2) + typed payload:
  - `0 (NONE/nil)`: 0 bytes.
  - `1 (BOOL)`: `u8 b` (`0` or `1`).
  - `2 (INT32)`: `i32 v`.
  - `3 (FLOAT)`: `f32 v`.
  - `4 (LENGTH)`: `f32 value`, `u8 unit` (`0..5`).
  - `5 (COLOR)`: `u8 rgba[4]`.
  - `6 (STRING)`: `u32 str_idx`.
  - `7 (ENUM)`: **`u32 value_name_str_idx`** (by value name, NEVER numeric enum index; remapped at instantiation against current `value_names`, RFC-0015 §4.2).
  - `8 (FLAGS)`: **`u32 flag_count`** (`<= 32`) + `u32 value_name_str_idx[flag_count]` (by value name, NEVER bitmask).
  - `9 (THICKNESS)` / `10 (CORNER_RADII)`: `f32 quad[4]`.
  - `11 (SIZE)` / `12 (POINT)`: `f32 vec2[2]`.
  - `13 (TRANSFORM)`: `f32 mat6[6]` (`a, b, c, d, tx, ty`).
  - `14 (IMAGE)`: `u32 res_uri_str_idx`.
  - `15 (BRUSH)`: `u8 brush_type` (`0=solid, 1=linear, 2=radial`), `u8 spread` (`0..2`), `u8 rgba[4]`, `f32 p0[2]`, `f32 p1[2]`, `u32 stop_count` (`0` for solid, `2..64` for gradient) + `stop_count * (f32 offset + u8 rgba[4])`.
    - In version 2, bit `0x80` of `brush_type` marks a brush with colors that sRGB does not have. `rgba` and the `rgba` of the stops are then the nearest colors of sRGB. A solid one has its linear red and green in `p0`, blue and alpha (`0..1`) in `p1`; each stop of a gradient is `f32 offset, u8 rgba[4], f32 linear[4]`, checked as for kind `26`.
  - `16 (DURATION)`: `i64 duration_ns`.
  - `17 (EASING)`: `u8 ease_kind` (`0..10`), `u8 step_jump` (`0..3`), `u32 step_count`, `f32 bezier[4]`.
  - `18 (NODE)`: `u32 node_idx` (validated after `NODE` loads).
  - `19 (COMMAND)`: `u32 cmd_name_str_idx`.
  - `20 (TRACKS)`: `u32 track_count` (`<= 256`) + `track_count * (f32 size_val, u8 size_unit, f32 min_size, f32 max_size, u32 group_str)`.
  - `21 (THEME_TOKEN)`: `u32 token_name_str_idx`.
  - `22 (TR)`: `u32 key_str_idx`, `u32 arg_count` (`<= 16`) + `arg_count * (u8 is_bind, u32 val_or_bcod_idx)` (validated after `BCOD` loads).
  - `23 (PARAM)`: `u16 param_slot`.
  - `24 (SHADOWS)`: `u32 count` (`<= 8`) + `count * (f32 x, f32 y, f32 blur, f32 spread, u8 rgba[4], u8 inset)`; `blur >= 0`, `inset` is `0` or `1`. Added with RFC-0029 §6.4.
  - `25 (FILTERS)`: `u32 count` (`<= 16`) + `count * (u8 type, payload)`. Added with RFC-0029 §6.4. Payload by type:
    - `1 (blur)`: `f32 sigma`; `2 (saturate)`, `3 (brightness)`, `4 (contrast)`: `f32 amount`; all `>= 0`.
    - `5 (matrix)`: `f32 m[20]`.
    - `6 (dropShadow)`, `7 (innerShadow)`: `f32 x`, `f32 y`, `f32 sigma`, `f32 spread`, `f32 intensity`, `u8 rgba[4]`; `sigma` and `intensity` `>= 0`.
    - `8 (outline)`: `f32 outer`, `f32 inner` (both `>= 0`), `u8 rgba[4]`.
    - `9 (noise)`: `f32 amount` (`0..1`), `f32 size` (`>= 0`), `u32 seed`, `u8 color` (`0` or `1`).
    - `10 (bloom)`: `f32 radius`, `f32 intensity` (both `>= 0`), `f32 threshold`, `f32 softKnee` (both `0..1`), `u8 rgba[4]` (`tint`). Added with RFC-0029 §3.4; an older reader rejects it as an unknown type.
  - `26 (COLOR_WIDE)`, version 2 only: `u8 rgba[4]` (the nearest color of sRGB), `f32 linear[4]` (linear red, green and blue with the primaries of sRGB, straight alpha; below `0` and above `1` are allowed; alpha `0..1`). In a file of version 1 it is invalid data. Added with RFC-0055 §4.6.
- Every number must be finite. A document holds at most 65536 shadows and filters.
- Kinds `24` and `25` and the value types `21` and `22` that go with them are new in format version 1. A reader from before RFC-0029 §6.4 rejects a file with one of them as invalid data (unknown kind). Nothing that a file could contain before has changed.

### 3.4 `BCOD` — Binding Bytecode Programs (Optional)
- `u32 count`.
- Followed by `count` records:
  - `u8 mode` (`0=oneway`, `1=twoway`, `2=onetime`)
  - `u8 has_fallback` (`0` or `1`)
  - `u8 is_pure_path` (`0` or `1`)
  - `u8 flags` (`bit0: uses_repeat_item`, `bit1: uses_repeat_index`)
  - `u32 fallback_val_idx` (`0` or valid `VALP` index)
  - `u32 i64_count` + `i64[i64_count]`
  - `u32 f64_count` + `f64[f64_count]`
  - `u32 str_count` + `u32 str_idx[str_count]` (indices into `STRT`)
  - `u32 dep_count` (`<= 64`) + `u32 dep_str_idx[dep_count]` (indices into `STRT`, validated as model paths)
  - `u32 code_len` (`1..2048`) + `u8 code[code_len]`
- Every program is statically verified by `lnvl_bind_verify_bytecode`: valid opcodes (`OP_INDEX_GET (0x13)` carries a 2-byte LE `u16` suffix string-constant index, `""` if none, and pops dynamic index + static base path to query `P[i]S`), forward-only jumps landing on instruction boundaries, exact consistent stack height in `[0..64]`, ending at `OP_RET (0xFF)` with height `1`.

### 3.5 `NODE` — Flat Preorder Node Table (Required for `UI`/`Component`)
- `u32 root_node_idx` (`0xFFFFFFFF` if none), `u32 node_count` (`<= 200 000`).
- Followed by `node_count` records:
  - `u8 kind` (`0=WIDGET`, `1=REPEAT`, `2=SLOT`, `3=COMPONENT_REF`)
  - `u8 has_when`, `u8 when_is_bind`, `u8 reserved (0)`
  - `u32 parent_idx`, `u32 first_child_idx`, `u32 next_sibling_idx`, `u32 child_count`
  - `u32 sym_widget` (`SYMT` index for `WIDGET`, `COMP` index for `COMPONENT_REF`, `0xFFFFFFFF` else)
  - `u32 id_str`, `u32 slot_name_str`, `u32 data_context_str`
  - `u32 when_val_or_bcod`, `u32 repeat_items_bcod`, `u32 repeat_key_str`, `u32 inline_style_idx`
  - `u32 class_count` (`<= 32`) + `u32 class_str[class_count]`
  - `u32 prop_count` + `prop_count * (u32 sym_prop, u8 is_bind, u32 val_or_bcod)`
  - `u32 event_count` + `event_count * (u32 sym_event, u8 is_cmd, u32 target_str)`
- Decoder verifies every tree link is in-bounds, acyclic, and nesting depth `<= 256`.

### 3.6 `COMP` — Component Definitions (Optional; includes transitively linked `uses`)
- `u32 count`.
- Each record: `u32 name_str`, `u32 template_root_node`, `u32 param_count` + `param_count * (u32 name_str, u8 vtype, u8 has_default, u32 default_val_idx)`.

### 3.7 `STYL` — StyleSheet & Theme Blocks (Required for `StyleSheet`/`Theme`; optional otherwise)
- `u32 block_count`.
- Each block:
  - `u8 is_theme`, `u32 name_str`, `u32 base_str`
  - `u32 token_count` + `token_count * (u32 name_str, u8 vtype, u32 val_idx)`
  - `u32 rule_count` + `rule_count * (u32 widget_str, u32 class_str, u32 state_mask, u32 setter_count + setters(u32 sym_prop, u32 val_idx), u32 trans_count + transitions(u32 sym_prop, i64 duration_ns, u8 ease_kind, u8 step_jump, u32 step_count, f32 bezier[4]))`

### 3.8 `RESR` — Resource URI Manifest (Optional)
- `u32 count` + `u32 uri_str_idx[count]`; every entry validated with `lnv_res_uri_to_path` (no path traversal).

### 3.9 `DBUG` — Optional Debug Source Mapping (Stripped by `layoutc build --strip-debug`)
- `u32 node_count` (must equal `NODE::node_count`) + `node_count * (u32 src_file_str, u32 src_off, u32 src_len, u32 src_line, u32 src_col)`.

---

## 4. `layoutc` Sidecar Schema Formats (`RFC-0015` §7.1)

- **`--handlers FILE`**: UTF-8 JSON array of non-empty handler identifier strings:
  ```json
  ["handleStart", "handleStop", "onVolumeChanged"]
  ```
- **`--model-schema FILE`**: UTF-8 JSON object mapping canonical model path patterns (`ident { "." ident | "[]" | "[" index "]" }`) to `LnvValueType` names (`Bool`, `Int32`, `Float`, `String`, `Length`, `Color`, ...):
  ```json
  {
    "player.title": "String",
    "player.playing": "Bool",
    "tracks.count": "Int32",
    "tracks[].name": "String"
  }
  ```
