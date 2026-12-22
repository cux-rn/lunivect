2026-12-22 · Neon（工具修复，待审） · 修正 `metagen.py` 多行注释泄漏导致的 `LNV_GLYPH_RASTER_COLOR` 基线文本

- **背景**：`tools/metagen/metagen.py` 中的 `comment_tail_re` 原为 `(?:/\*.*?\*/|//.*$)`，当 `#define` 行的块注释 `/*` 跨行闭合时无法剥离尾部注释，导致 `schemas/api.schema.json` 与 `specs/abi-1.0.json` 中 `LNV_GLYPH_RASTER_COLOR` 的 `"value"` 字段误包含 `"1u    /* the glyph's color data (COLRv1, else COLRv0, else CBDT/sbix) as"`。
- **说明**：`include/lunivect/text.h:472` 中该常量的真实 C 值始终为 **`1u`**，**并未发生任何 ABI 或语义变更**；本次仅修复 `metagen.py` 的正则（`(?:/\*.*?(?:\*/|$)|//.*$)`）、重生成 `schemas/api.schema.json` 并更正 `specs/abi-1.0.json` 中的该条基线文本，同时补充 `test_multiline_comment_constant_stripping`。
