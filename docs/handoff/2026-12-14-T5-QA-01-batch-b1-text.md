# 交接 · 2026-12-14 · `T5-QA-01` 批次 B1（Text 模块，`09-text.md`）

- **状态**：`implemented (CI pending)`
- **范围**：`src/text/`（`text_engine.c`、`font_match.c`、`color_glyph.c`、`layout.c`、`caret.c`、`raster.c`）、`include/lunivect/text.h`、`docs/api/reference/text.md`、`tests/text/test_text.c`、`tests/unit/test_color_fonts.h`、`KNOWN_ISSUES.md`、`docs/security/2026-12-14-gemini-review-triage.md`
- **批次拆解说明**：原 `T5-QA-01` 批次 B（`09-text` + `11-layout` + `12-media`）共 72 项，按模块拆分为 B1（`09-text`，10 项，本 PR）、B2（`12-media`，20 项）、B3（`11-layout`，42 项）以保持每个 PR 可独立高效审查。

## 完成内容

1. **逐条核实与修复（10/10 确认，8 项中高危登记 `KI-076`，2 项低危一并修复）**：
   - **#1（高）**：`engine_init_fallback_cache` 钳制 `max_entries <= (1u << 18)` 并以 64 位运算保证 `fb_bucket_cap >= 2 * fb_node_cap`，消除 32 位回绕或封顶导致的开放寻址死循环。
   - **#2（高）**：`engine_init_fallback_cache` 任一分配失败时立即按确切 `nbytes`/`bbytes` 释放另一非空指针并清零，避免 `lnv_text_engine_destroy` 以 `size == 0` 调 `lnv_free` 触发跟踪分配器 panic。
   - **#3（高）**：`cg_affine_invert`、`cg_bbox_include_outline` 与 `cg_rasterize_colrv1`（含 `ClipBox` 与无 `ClipBox` 两路）补全 `isfinite` 与 `double` 边界检查，阻断 `float -> int32_t` UB 及非 UBSan 静默空图绕过。
   - **#4（中）**：`engine_purge_fallback_for_collection` 清理后原地紧凑存活节点、更新 `fb_node_used` 并重置已空槽 `prev`/`next = UINT32_MAX`，`fb_cache_put` 同步防御。
   - **#5（中）**：`lnv_text_layout_create` 在四数组 `lnv_alloc` 前赋值 `layout->total_glyphs = b.glyph_count`，消除 OOM 路径泄漏。
   - **#6（中）**：`ly_validate_desc` 拒绝 `NaN`/`Inf` 变体值，`lnv_text_face_create_` 防御跳过，`css_stretch_dist` 校验 `isfinite` 并钳制 `d <= 10000.0f` 防止 `float -> uint32_t` UB。
   - **#7（中）**：`layout.c` 将 `.notdef` cluster 查找、省略号/软换行行尾空格裁剪、SheenBidi run × `items` 区间定位全部改为二分查找，消除 $O(N^2)$ 热循环。
   - **#8（中）**：`caret.c` 在 `ct_build_line_boxes` 按行范围一次性计算 `set_graphemebreaks_utf8`，在 `lnv_text_layout_move` 按词移动分支一次性计算 `set_wordbreaks_utf8` 并 $O(1)$ 查表，消除逐簇/逐槽整段 `malloc` + 重算。
   - **#9（低，实测修正症状）**：实测 FreeType `FT_Set_Char_Size`（`ftobjs.c:3575-3578`）对 `< 1*64` 静默钳制为 1 pt 而非报 `LNV_ERR_INVALID_DATA`，但导致 `lnv_text_glyph_outline` 返回放大 200 倍的轮廓；补齐 `load_size >= 1.0f` 下限后 `ctx.scale` 精确缩放。
   - **#10（低）**：`lnv_font_collection_create` 跨线程统一返回 `LNV_ERR_WRONG_THREAD` 并同步更新 `include/lunivect/text.h` 与 `docs/api/reference/text.md`。
2. **先复现后验证**：
   - 在 `tests/unit/test_color_fonts.h` 新增 `lnv_build_synth_colrv1_overflow_ttf`，在 `tests/text/test_text.c` 新增 5 组回归测试（`text.qa01_fallback_cache_oom_and_clamp`、`text.qa01_colrv1_bbox_overflow`、`text.qa01_layout_oom_and_float_validation`、`text.qa01_layout_and_caret_linear_scaling`、`text.qa01_tiny_outline_and_collection_thread`）。
   - 修复前运行确认复现全部缺陷（跟踪分配器 panic、返回 `LNV_OK` 而非 `LIMIT_EXCEEDED`、12 块堆泄漏、`NaN`/`Inf` 放行、跨线程返回 `PRECONDITION` 等）；修复后 `lnv_text_tests` 28/28 全通过，`lnv_all_cpp_unity` C++17 构建通过，`check_abi.py --check` 通过。
