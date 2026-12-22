# 交接：T5-QA-02 无头文本度量与命中测试浮点转 `uint32_t` UBSan 修复（KI-1105）

- 日期：2026-12-22
- 分支：`neon/T5-QA-02-widget-common-ceilf-ubsan`
- 状态：`done (CI)`（待 CI 绿灯与 Claude 审查；已在本机 MSVC/Clang-cl 与 WSL GCC/ASan+UBSan 验证，未在 macOS/Android 上测试）

## 背景

PR `#386` 的 CI `Fuzz smoke 2/4`（job `156955533780`）中，`lnv_fuzz_layout_binary` 命中 `origin/main` 既有的 UBSan 未定义行为：

```
src/ui/widgets/widget_common.c:408:21: runtime error: inf is outside the range of representable values of type 'unsigned int'
```

全仓审计 `src/ui/` 的 `(uint32_t)ceilf/floorf(...)` 后确认同类风险共 5 处：`widget_common.c:408`、`widget_text_area.c:883/1063/1302`、`widget_text_field.c:660`。

## 改动

1. `src/ui/widgets/widget_common.h` / `widget_common.c`：新增 `lnv_w_clamp_u32_d_(double v, uint32_t max_val)`（`double` 比较避免 `float` 上溢到 `2^32`，拦截 `NaN`、负数与 `+inf`）。
2. `widget_common.c:408` 与 `widget_text_area.c:883`：改用 `double` 计算商；商非有限或 `<= 0` 时按 `1u` 处理，其余经 `lnv_w_clamp_u32_d_` 钳制（`Text` 上限 `UINT32_MAX`，后续仍受 `max_lines` 钳制并置 `truncated`；`TextArea` 上限 `LNV_WTA_MAX_WRAP_SEGS`）。
3. `widget_text_area.c:1063/1302` 与 `widget_text_field.c:660`：改用 `double` 计算列宽/索引，检查 `cw > 0.0 && isfinite(cw)`，经 `lnv_w_clamp_u32_d_` 钳制。
4. 回归语料：`tests/fuzz/corpus/layout_binary/text_measure_ceilf_inf_ubsan.bin`（来自 run `50853199658` 制品 `fuzz-crashes-2` / `crash-d585b17229403ab0039aa91b67dd125fb08249f3`）。
5. 单元测试（`tests/ui/widgets/test_widgets_basic.c`）：新增 `ui.widgets.basic.headless_text_measure_extreme_width_no_ub`、`headless_text_field_hit_test_extreme_x_no_ub`、`headless_text_area_hit_test_extreme_x_no_ub`。
6. 已知问题：登记 `docs/known-issues/KI-1105.md`。
