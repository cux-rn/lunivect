# PoC-T2 · COLRv1 彩色 Emoji 渲染方案验证（T2-POC-T2）

> 实验代码，**不是正式实现**，不得被 `src/` 引用或复制（见 `docs/architecture/13-repo-layout.md` §3）。
> 完整结论报告见 [`docs/poc/results/poc-t2.md`](../../docs/poc/results/poc-t2.md)。

## 1. 验证问题（ADR-0005 决策 4 与决策 6）

在 Windows 11 上以系统自带的 `Segoe UI Emoji`（COLRv1，`seguiemj.ttf` Version 1.70）为基准字体，实测对比两条彩色字形路线：

- **方案 A（FreeType 绘制树自实现）**：使用已入库的 `lnv_freetype`（`FT_Get_Color_Glyph_Paint` / `FT_Get_Paint` / `FT_Get_Paint_Layers` / `FT_Get_Colorline_Stops` / `FT_Get_Color_Glyph_ClipBox` / `FT_Outline_Get_Bitmap`）遍历 COLRv1 有向无环图并在 CPU 端完成光栅化与合成（含 3 点线性渐变、双圆径向渐变、扇形渐变、28 种 W3C 合成/混合模式、ClipBox 与 COLRv0 回退）。
- **方案 B（DirectWrite / Direct2D 原生）**：使用 Windows 11 `IDWriteFactory8::TranslateColorGlyphRun` + `ID2D1DeviceContext7::DrawGlyphRunWithColorSupport` 在软件 WIC `PBGRA` 位图目标上光栅化并回读。

同时回答 ADR-0005 决策 6 与 PR #53 遗留的裁剪问题：量化 `lnv_harfbuzz` 开启 `HB_NO_PAINT`、`HB_NO_BITMAP`、`HB_NO_COLOR` 后的链接体积变化，并评估 `CBDT`/`sbix` 位图彩色字体在不引入 `libpng`/`zlib` 时的解码路径。

## 2. 复现步骤（Windows 11 x64，MSVC 2022）

```powershell
# 1. Release 构建（含 /W4 /WX）
cmake --preset win-msvc-release -DLNV_BUILD_POC=ON -DLNV_WARNINGS_AS_ERRORS=ON
cmake --build build/win-msvc-release --target poc_t2_emoji

# 2. 全量表审计 + 32/64/128 px 像素比对 + 性能基准
build\win-msvc-release\poc\t2-emoji\poc_t2_emoji.exe --mode=all --out=out\poc-t2

# 3. HarfBuzz COLOR/PAINT/BITMAP 宏体积对比（需在 x64 MSVC 环境下运行）
python poc\t2-emoji\measure_hb_color_size.py --repo . --out-dir out\poc-t2\hb_size

# 4. ASan 内存安全复核
cmake --preset win-msvc-asan -DLNV_BUILD_POC=ON -DLNV_WARNINGS_AS_ERRORS=ON
cmake --build build/win-msvc-asan --target poc_t2_emoji
build\win-msvc-asan\poc\t2-emoji\poc_t2_emoji.exe --mode=compare --out=out\poc-t2\asan
```

## 3. 原始数据清单（`poc/t2-emoji/data/`）

- `audit_seguiemj.json`：`seguiemj.ttf` 全部 64 883 个字形（含 3 487 个 COLRv1 字形）的绘制节点、合成模式、扩展模式、最大深度/层数/停止点统计与 DirectWrite 能力探测。
- `comparison_metrics.csv` / `comparison_metrics.json`：51 个测试字形（48 组语料 + 3 个审计检出的 `SRC_IN` 合成与 940 层极值字形）在 32/64/128 px 下的逐字形 MAE、RMSE、最大通道差与超差像素占比。
- `perf_summary.csv` / `perf_summary.json`：方案 A、方案 B（逐字形）与方案 B（批量图集）在 32/64/128 px 下的 5 轮中位耗时。
- `hb_color_size.json`：`lnv_harfbuzz` 基线与 `HB_NO_PAINT` / `HB_NO_BITMAP` / `HB_NO_COLOR+PAINT+BITMAP` 的 `.obj` 及 `/OPT:REF /OPT:ICF` 链接体积实测。
- 视觉并排对比图（左：方案 A FreeType CPU；中：方案 B DirectWrite；右：4× 绝对差热图）：[`docs/poc/results/poc-t2-images/`](../../docs/poc/results/poc-t2-images/)。

## 4. 结论摘要

**推荐采纳方案 A（FreeType COLRv1/v0 绘制树 CPU 光栅化）作为全平台唯一矢量彩色字形路径，配合 HarfBuzz `hb_ot_color_glyph_reference_png` + 已入库 Wuffs 解码 `CBDT`/`sbix` 位图彩色字形，并在 `lnv_harfbuzz` 开启 `HB_NO_PAINT`（省 51.5 KiB）同时保留 `HB_NO_COLOR` 与 `HB_NO_BITMAP` 关闭。** 详见 [`docs/poc/results/poc-t2.md`](../../docs/poc/results/poc-t2.md)。
