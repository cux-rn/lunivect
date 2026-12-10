# `.lnvpak` v1 Binary Asset Archive Format Specification (Normative)

> Version: v1.0 **Normative** · 2026-12-10 · Reference: `RFC-0020` (Accepted), `ADR-0017` §4 (OQ-3), `T4-RFC-05`, `T4-G2D-01`
> SPDX-License-Identifier: MIT

All multi-byte integers are **Little-Endian**. Decoders **must** parse field-by-field with explicit bounds and overflow checks (`lnv_checked_*`) and must **never** cast or `memcpy` raw input bytes into C structs. All paths are canonical relative UTF-8 strings using `/` separators. Checksums use Castagnoli **CRC32C** (`lnv_crc32c`, polynomial `0x82F63B78`, initial `0xFFFFFFFF`, final XOR `0xFFFFFFFF`, matching `specs/lnvlb-format.md`).

---

## 1. File Layout Overview

```
+-------------------------------------------------------+  offset 0
| Header (64 bytes, fixed)                              |
+-------------------------------------------------------+  offset 64 (8-byte aligned)
| Entry Payload 0 (padded to 8-byte boundary)           |
| Entry Payload 1 (padded to 8-byte boundary)           |
| ...                                                   |
| Entry Payload (entry_count - 1)                       |
+-------------------------------------------------------+  toc_offset (8-byte aligned)
| TOC Entry Table (entry_count * 48 bytes)              |
|   sorted strictly ascending by (path_hash, path)      |
+-------------------------------------------------------+  path_pool_offset (4-byte aligned)
| UTF-8 NUL-Terminated Path Pool (path_pool_size bytes) |
+-------------------------------------------------------+  total_size
```

Placing the TOC and Path Pool at the end of the archive enables single-pass streaming creation without buffering all entry payloads in RAM, while keeping opening O(1) seek + single sequential TOC read.

---

## 2. Hard Untrusted Input Limits (`07-memory-and-lifetime.md` §6, `ADR-0017` §4)

| Limit | Constant | Value | Exceeding Behavior |
|---|---|---:|---|
| Maximum archive file size (FS / stream) | `LNVPAK_MAX_FILE_BYTES` | `4 294 967 296` (4 GiB) | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum memory-buffer archive size | `LNVPAK_MAX_MEMORY_BYTES` | `1 073 741 824` (1 GiB) | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum entry count | `LNVPAK_MAX_ENTRIES` | `65 536` | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum single entry stored / unpacked size | `LNVPAK_MAX_ENTRY_BYTES` | `1 073 741 824` (1 GiB) | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum TOC block size (`toc_size`) | `LNVPAK_MAX_TOC_BYTES` | `67 108 864` (64 MiB) | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum Path Pool size (`path_pool_size`) | `LNVPAK_MAX_PATH_POOL_BYTES` | `33 554 432` (32 MiB) | `LNV_ERR_LIMIT_EXCEEDED` |
| Maximum single canonical path length | `LNVPAK_MAX_PATH_LEN` | `512` bytes (excl. NUL) | `LNV_ERR_INVALID_DATA` |
| Maximum future compression ratio (`unpacked / stored`) | `LNVPAK_MAX_COMPRESSION_RATIO` | `100` (1:100 bomb guard) | `LNV_ERR_LIMIT_EXCEEDED` |

---

## 3. File Header (64 bytes, offsets `0..63`)

| Offset | Size | Type | Field | Normative Rules |
|---:|---:|---|---|---|
| `0` | 4 | `u8[4]` | `magic` | Exact ASCII `'L','N','V','P'` (`0x4C, 0x4E, 0x56, 0x50`); mismatch → `LNV_ERR_INVALID_DATA` |
| `4` | 2 | `u16` | `format_version` | Must equal `1`; any other value → `LNV_ERR_UNSUPPORTED` |
| `6` | 2 | `u16` | `flags` | Reserved for v1; must equal `0`; non-zero → `LNV_ERR_UNSUPPORTED` |
| `8` | 4 | `u32` | `entry_count` | Number of TOC entries; `> 65 536` → `LNV_ERR_LIMIT_EXCEEDED` |
| `12` | 4 | `u32` | `toc_crc32c` | Castagnoli CRC32C over exact `[toc_offset, toc_offset + toc_size)` (0 if `toc_size == 0`) |
| `16` | 8 | `u64` | `total_size` | Must equal exact archive byte length; `< 64` → `LNV_ERR_INVALID_DATA`; `> limit` → `LNV_ERR_LIMIT_EXCEEDED` |
| `24` | 8 | `u64` | `toc_offset` | Must be 8-byte aligned (`(toc_offset & 7) == 0`), `>= 64`, `<= total_size` |
| `32` | 8 | `u64` | `toc_size` | Overflow-safe `toc_offset + toc_size == total_size`; `toc_size > 64 MiB` → `LNV_ERR_LIMIT_EXCEEDED` |
| `40` | 8 | `u64` | `path_pool_offset` | MUST strictly equal `toc_offset + (u64)entry_count * 48` (naturally 8-byte aligned because `toc_offset` is 8-byte aligned and each TOC entry is 48 bytes; any mismatch → `LNV_ERR_INVALID_DATA`) |
| `48` | 8 | `u64` | `path_pool_size` | Overflow-safe `path_pool_offset + path_pool_size <= toc_offset + toc_size`; `> 32 MiB` → `LNV_ERR_LIMIT_EXCEEDED` |
| `56` | 4 | `u32` | `header_crc32c` | Castagnoli CRC32C over header bytes `[0..64)` with bytes `[56..60)` zeroed; mismatch → `LNV_ERR_INVALID_DATA` |
| `60` | 4 | `u32` | `reserved` | Must equal `0`; non-zero → `LNV_ERR_INVALID_DATA` |

---

## 4. TOC Entry Table (`entry_count * 48` bytes, starting at `toc_offset`)

Each 48-byte entry (all fields Little-Endian):

| Offset | Size | Type | Field | Normative Rules |
|---:|---:|---|---|---|
| `0` | 8 | `u64` | `path_hash` | 64-bit FNV-1a (`offset = 0xCBF29CE484222325ULL`, `prime = 0x00000100000001B3ULL`) of exact canonical UTF-8 `path` bytes; mismatch → `LNV_ERR_INVALID_DATA` |
| `8` | 4 | `u32` | `path_off` | Byte offset within `path_pool`; overflow-safe `path_off + path_len + 1 <= path_pool_size` |
| `12` | 4 | `u32` | `path_len` | `1..512` bytes; `path_pool[path_off + path_len]` MUST equal `0x00` |
| `16` | 8 | `u64` | `data_offset` | 8-byte aligned, `>= 64`, overflow-safe `data_offset + stored_size <= toc_offset` (payload may never overlap Header or TOC) |
| `24` | 8 | `u64` | `stored_size` | `<= 1 GiB`; in v1 (`compression == 0`) MUST equal `unpacked_size` |
| `32` | 8 | `u64` | `unpacked_size` | `<= 1 GiB`; in v1 MUST equal `stored_size` |
| `40` | 4 | `u32` | `data_crc32c` | Castagnoli CRC32C of the `unpacked_size` payload bytes (`0` for 0-byte empty entry) |
| `44` | 1 | `u8` | `compression` | `0 = NONE` (v1 only); `1 = LZ4` (reserved); `2 = ZSTD` (reserved); any non-zero value in v1 → `LNV_ERR_UNSUPPORTED` (`ADR-0017` OQ-3) |
| `45` | 1 | `u8` | `asset_kind` | Advisory hint: `0 = RAW`, `1 = IMAGE`, `2 = AUDIO`, `3 = LAYOUT_BIN`, `4 = FONT`, `5 = DATA` (unknown values treated as `0 = RAW` for forward compatibility) |
| `46` | 2 | `u16` | `reserved` | Must equal `0`; non-zero → `LNV_ERR_INVALID_DATA` |

---

## 5. Path Canonicalization, Ordering & Overlap Validation

Every entry path is validated at archive open time (so lookup is guaranteed safe and O(log N)):

1. **Encoding & Character Set**:
   - Must be valid UTF-8 (`1..512` bytes), containing no NUL (`0x00`), no ASCII control characters (`0x01..0x1F`, `0x7F`), and no backslash (`\`).
2. **Relative Canonical Form (Anti-Path-Traversal)**:
   - Must NOT start with `/` or end with `/`;
   - Must NOT contain `//` (empty segment);
   - Must NOT contain `:` in the first segment (rejects Windows drive prefixes such as `C:/foo`);
   - Every `/`-delimited segment must NOT equal `.` or `..`.
3. **Case Sensitivity, Strict Sort Order & Uniqueness**:
   - Paths are **case-sensitive** and compared **bytewise as raw UTF-8 with NO Unicode normalization (no NFC/NFD folding)**.
   - Entries in the TOC table MUST be strictly ascending by `(path_hash, bytewise UTF-8 path)`:
     - For every `i > 0`: `entry[i-1].path_hash < entry[i].path_hash`, OR (`entry[i-1].path_hash == entry[i].path_hash` AND `strcmp(path[i-1], path[i]) < 0`).
   - Duplicate or unsorted entries are rejected at open with `LNV_ERR_INVALID_DATA`.
   - **Packer case-collision guard**: `LnvPakBuilder` MUST reject adding two entries whose paths differ only in ASCII case (e.g. `UI/Icon.png` and `ui/icon.png`) with `LNV_ERR_INVALID_ARGUMENT`, preventing collisions if an archive is unpacked on case-insensitive filesystems (Windows/macOS).
   - Lookup (`lnv_pak_find`) computes `fnv1a64(canonical_path)` and binary-searches `(path_hash, path)` in O(log N) with zero heap allocation.
4. **Payload Non-Overlap**:
   - All non-empty payloads (`stored_size > 0`) MUST reside inside `[64, toc_offset)` and MUST NOT overlap one another.
   - Decoders verify non-overlap at open time (sorting a temporary `(data_offset, stored_size)` index array in O(N log N) and asserting `prev.end <= cur.start`; empty `stored_size == 0` entries are permitted to share any valid aligned offset in `[64, toc_offset]`).

---

## 6. Checksum & Verification Rules

- **At Open**:
  1. Read and validate Header (64 B) + `header_crc32c`;
  2. Read entire TOC + Path Pool (`[toc_offset, total_size)`) and verify `toc_crc32c`;
  3. Validate all `entry_count` TOC records, `path_hash` values, canonical UTF-8 paths, strict sort order, `compression == 0`, and non-overlapping payload bounds.
- **At Entry Read**:
  - **Threat-model boundary**: Entry CRC32C is strictly for **corruption detection**, **NOT a security boundary**. Every downstream parser (image, audio, video, `.lnvlb`, charts) MUST independently validate untrusted input and remain safe against malformed or malicious payloads regardless of CRC status. Header and TOC CRCs remain mandatory at archive open time.
  - **`lnv_pak_read_entry` (full buffer read)**: reads the complete entry into the caller's buffer and verifies `data_crc32c` immediately upon completion (unless `LNV_PAK_SKIP_ENTRY_CRC` was set), returning `LNV_ERR_INVALID_DATA` on mismatch.
  - **`lnv_pak_as_file_system` (`LnvFileSystem` handle)**:
    1. `open_read` **MUST NOT** pre-read the entire entry (avoiding multi-hundred-MB stalls for video/audio assets);
    2. While the handle is read sequentially from byte `0` without calling `seek` (and `LNV_PAK_SKIP_ENTRY_CRC` is not set), each `read` incrementally updates a per-handle running `lnv_crc32c_update`. When the sequential read reaches exact EOF (`offset == unpacked_size`), the handle checks the final CRC against `data_crc32c`: on mismatch, that final `read` returns `LNV_ERR_INVALID_DATA` (with `crc_verified = false`); on match, `crc_verified` becomes `true`;
    3. Once any `seek` occurs on the handle (`LnvFileSystem::seek`), incremental CRC verification stops immediately for that handle and its status honestly reports `crc_verified = false` (queriable via `lnv_pak_file_crc_verified`);
    4. When `map` is invoked on a handle backed by an already-mapped or in-memory archive, it returns a zero-copy pointer into the entry payload and verifies the entire entry's `data_crc32c` before returning (returning `LNV_ERR_INVALID_DATA` on mismatch unless `LNV_PAK_SKIP_ENTRY_CRC` was set). When the underlying archive is not mapped/in-memory (opened for streaming `seek` + `read`), `map` returns `LNV_ERR_UNSUPPORTED`.

---

## 7. Reference Test Vectors

- Standard Castagnoli CRC32C check value (iSCSI / RFC 3720):
  - `lnv_crc32c("", 0) == 0x00000000u`
  - `lnv_crc32c("123456789", 9) == 0xE3069283u`
- Minimal valid empty `.lnvpak` (0 entries, 64 bytes total):
  - `magic = "LNVP"`, `format_version = 1`, `flags = 0`, `entry_count = 0`, `toc_crc32c = 0`, `total_size = 64`, `toc_offset = 64`, `toc_size = 0`, `path_pool_offset = 64`, `path_pool_size = 0`, `reserved = 0`, `header_crc32c = lnv_crc32c(header_with_zeroed_crc, 64)`.
