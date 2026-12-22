# Text 模块 Unicode 17.0.0 断行与字素簇一致性核对报告（T2-TEXT-01）

> 日期：2026-12-06 · 模块：`Lunivect::Text`（RFC-0008、ADR-0005）
> 核对程序：`tests/text/test_unicode_breaks.c`（目标 `lnv_text_unicode`）
> 状态标注（AGENTS §6）：本报告由 `lnv_text_unicode` 在 Windows x64 `win-msvc-debug` 上运行官方 Unicode 17.0.0 数据文件生成；`libunibreak 8.0.1` 的规则表与操作系统无关。

## 1. 测试数据来源

数据来自 Unicode 17.0.0 官方 UCD 辅助测试集（`https://www.unicode.org/Public/17.0.0/ucd/auxiliary/`），与入库 `libunibreak 8.0.1` 的规则表版本一致：

| 文件 | 规范 | SHA-256 |
|---|---|---|
| `GraphemeBreakTest.txt` | UAX #29（Extended Grapheme Cluster Boundaries） | `E2D134D2C52919BACE503EBB6A551C1855FE1A1FAEC18478C78FFF254A1793EC` |
| `LineBreakTest.txt` | UAX #14（Unicode Line Breaking Algorithm） | `E69884E0DDE6A8724873F885D68C52DC14518ABF9AE4CA9E2283B8773DB3B752` |

## 2. 实测结果

| 测试集 | 被测接口 | 模式 | 总用例 | 通过 | 通过率 | 多断点（false） | 漏断点（missed） |
|---|---|---|---:|---:|---:|---:|---:|
| `GraphemeBreakTest.txt` | `lnv_text_next_grapheme`（正向） | UAX #29 | 766 | 766 | **100.00%** | 0 | 0 |
| `GraphemeBreakTest.txt` | `lnv_text_prev_grapheme`（反向） | UAX #29 | 766 | 766 | **100.00%** | 0 | 0 |
| `LineBreakTest.txt` | `lnv_text_compute_uax14_breaks_`（`lnv_text_layout_create` 断行内核） | `LNV_TEXT_LINE_BREAK_NORMAL` | 19 338 | 19 196 | **99.27%** | 153（138 例） | 4（4 例） |
| `LineBreakTest.txt` | `lnv_text_compute_uax14_breaks_`（`lnv_text_layout_create` 断行内核） | `LNV_TEXT_LINE_BREAK_STRICT` | 19 338 | 19 338 | **100.00%** | 0 | 0 |

## 3. NORMAL 与 STRICT 差异说明（ADR-0005 决策 8）

- Unicode 官方 `LineBreakTest.txt` 的参考结果按 CSS `line-break: strict`（将 `CJ` 条件日语行首禁则字符归入 `NS`）生成。
- `LNV_TEXT_LINE_BREAK_NORMAL`（默认，对应 CSS `line-break: normal`）将 `CJ` 归入 `ID`，因此与官方参考产生 142 条用例差异（0.73%，含 138 例允许在 `CJ` 前折行与 4 例 `CJ × PO` 不断行）。
- `LNV_TEXT_LINE_BREAK_STRICT`（在内部向 `libunibreak` 附加 `-strict` 后缀）全部 **19 338 / 19 338（100.00%）** 通过。
- 端到端布局验证：`tests/text/test_text.c` 中的 `text.layout_bidi_and_linebreak_modes` 通过 `lnv_text_layout_create` 实际对比了日语小假名 `"ああぁ"` 在 `NORMAL`（`ああ | ぁ`）与 `STRICT`（`あ | あぁ`）下的折行行为，以及中文标点禁则（`。` 不落行首）。

## 4. 复现命令

下载 Unicode 17.0.0 两个测试文件到任意目录 `<ucd_dir>` 后执行：

```sh
lnv_text_unicode --grapheme <ucd_dir>/GraphemeBreakTest.txt --linebreak <ucd_dir>/LineBreakTest.txt
```

`.github/workflows/weekly.yml` 每周下载同样两个文件，核对哈希后运行一次。
