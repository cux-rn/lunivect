# PoC-T2 结论报告：COLRv1 彩色 Emoji 渲染方案对比（T2-POC-T2）

> 日期：2026-12-06 · 执行：Neon · 关联决策：[ADR-0005](../../adr/0005-text-stack.md)（决策 4、决策 6）· 支撑任务：`T2-TEXT-02`
> PoC 代码与原始数据：`poc/t2-emoji/`（实验代码，不得被 `src/` 引用或复制）
> 状态标注（AGENTS §6）：本报告全部实测在 **Windows 11 x64（MSVC 19.44 Release `/O2` 与 ASan）** 上针对 `Segoe UI Emoji`（COLRv1）完成；Linux（Noto Color Emoji COLRv1 / CBDT）、macOS（Apple Color Emoji `sbix`）、Android 与 Direct2D 硬件 GPU 目标均为 **未测量**。

---

## 实验环境与构建配置

| 项 | 值 |
|---|---|
| CPU | Intel Core i7-14650HX（16 核 / 24 线程） |
| 内存 | 64 GiB |
| 操作系统 | Windows 11（10.0.26300，x64） |
| 编译器 / SDK | MSVC 19.44 / Windows SDK 10.0.26100.0 |
| 构建预设 | `win-msvc-release`（`/O2 /DNDEBUG /W4 /WX`，`-DLNV_BUILD_POC=ON`）；内存安全复核 `win-msvc-asan` |
| 文本栈版本 | 入库 `lnv_freetype`（FreeType 2.15.0）、`lnv_harfbuzz`（HarfBuzz 15.2.0） |
| 测试字体 | Windows 11 系统 `seguiemj.ttf`（`Version 1.70`，12 934 920 字节，64 883 字形，UPEM = 2048，含 `COLR` 7.08 MiB + `CPAL` 255.6 KiB） |
| DirectWrite 能力实测 | `IDWriteFactory8 = true`、`ID2D1DeviceContext7 = true`、`GetPaintFeatureLevel() = 2`（`DWRITE_PAINT_FEATURE_LEVEL_COLR_V1`） |

---

## 1. 全字体 COLRv1 静态审计（`seguiemj.ttf` Version 1.70）

通过 FreeType 遍历 `seguiemj.ttf` 全部 64 883 个字形的 `COLR` 表（原始数据见 `poc/t2-emoji/data/audit_seguiemj.json`），明确现代商用 COLRv1 Emoji 字体的真实特性分布：

| 统计项 | 实测值 | 说明 |
|---|---:|---|
| COLRv1 字形总数 | **3 487** | 全部附带 `ClipBox`（3 487 / 3 487）；纯 COLRv0 字形 0 个（同时保留 v0 表作旧系统回退） |
| 最大绘制树深度 | **8** | 远低于 64 层防环上限 |
| 单字形最大层数 | **940** | `gid = 1605`（卷发女性头像），说明绘制树实现必须避免每层重复全画布分配 |
| 单渐变最大停止点数 | **26** | 不能写死 8 或 16 个停止点的固定小数组 |
| 不支持的格式节点数 | **0** | FreeType 2.15.0 完整解析全部节点 |
| `GLYPH` / `TRANSFORM` | 225 545 / 221 489 | 几乎每个图元都由 `TRANSFORM -> GLYPH -> 填充` 构成 |
| `RADIAL_GRADIENT` / `LINEAR_GRADIENT` / `SOLID` | 133 725 / 57 211 / 34 789 | 径向与线性渐变合计占叶子填充的 **84.6%**，是视觉还原的关键 |
| `COLR_LAYERS` / `SCALE` / `TRANSLATE` | 11 611 / 7 890 / 31 | — |
| `COMPOSITE` | **180**（分布于 **71** 个字形） | 全部为 `SRC_IN`；其他 27 种模式在 `seguiemj.ttf` 中未出现（但方案 A 已完整实现全部 28 种 W3C 模式以兼容 Noto Color Emoji） |
| `SWEEP_GRADIENT` / `SKEW` | 0 / 0 | `seguiemj.ttf` 未使用；方案 A 已按规范实现 |
| 渐变扩展模式 `PAD` / `REPEAT` / `REFLECT` | 190 936 / 0 / 0 | 全部为 `PAD` |

---

## 2. 正确性对比：方案 A（FreeType CPU）vs 方案 B（DirectWrite / D2D1）

语料包含 **51 个测试字形**：Text §9 的 48 组 Emoji（人脸渐变 10 组、肤色修饰 8 组、ZWJ 序列 8 组、国旗区域指示符 6 组、复杂物体与自然 16 组），外加全字体审计检出的 2 个 `SRC_IN` 合成字形（`gid = 818` 甜筒、`gid = 865` 风铃）与最大层数字形（`gid = 1605`，940 层）。全部 48 组语料经 HarfBuzz `hb-ot` 整形获取完全相同的字形 ID 后，分别交由方案 A 与方案 B 在同一画布、同一基线位置渲染为预乘 RGBA8 并逐像素比对。

> 注：经 HarfBuzz 整形核实，Windows 11 `seguiemj.ttf` 将 6 组国旗区域指示符拆为双字母单色字形（如 `🇺🇸` → 2 字形，首字形 `U`，`ft_v1 = 0`、`dw_paint_tree = 0`），并将 `👨‍👩‍👧‍👦`（`family_mwgb`）拆为 4 个独立人像字形（首字形 `gid = 1283`）；其余 45 个彩色字形在方案 A 均走 COLRv1（45/45），在方案 B 经 `IDWriteFactory8::TranslateColorGlyphRun` 验证全部返回 `DWRITE_GLYPH_IMAGE_FORMATS_COLR_PAINT_TREE`（`0x100`，45/45）。

### 汇总像素误差（全部 51 字形，仅统计非全透明活跃像素）

| 字号 | 活跃像素总数 | 平均 MAE（0–255） | 最大单字形 MAE | 通道差 > 4/255 占比 | 通道差 > 16/255 占比 | 并排对比图（左 A / 中 B / 右 4× 差图） |
|---:|---:|---:|---:|---:|---:|---|
| 32 px | 32 769 | **5.843** | 11.911 | 36.14% | 18.94% | [cmp_colrv1_32px.png](poc-t2-images/cmp_colrv1_32px.png) |
| 64 px | 127 723 | **3.181** | 6.716 | 22.72% | 10.26% | [cmp_colrv1_64px.png](poc-t2-images/cmp_colrv1_64px.png) |
| 128 px | 506 238 | **1.238** | 3.084 | 12.98% | 3.79% | [cmp_colrv1_128px.png](poc-t2-images/cmp_colrv1_128px.png) |

原始逐字形明细见 `poc/t2-emoji/data/comparison_metrics.csv` 与 `comparison_metrics.json`。视觉上 51 个字形（含全部渐变、高光、阴影、肤色、ZWJ 合字、`SRC_IN` 合成与 940 层极值字形）在 64 px 与 128 px 下**肉眼几乎不可区分**。

### 两类实测残余差异的精确归因

1. **边缘轮廓与小字号垂直网格对齐（随分辨率加倍近似减半：5.84 → 3.18 → 1.24）**：
   - 在 `rainbow_flag` 64 px 的纵向切片（`x = 48`）上，所有差异均集中在 6 条色带的水平交界（`y = 36, 42, 49, 57, 64, 72`），垂直左右边缘无明显偏移；原因是 DirectWrite `DWRITE_MEASURING_MODE_NATURAL` 在小字号下对轮廓做垂直网格对齐/微调，而方案 A 严格按 `FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING` 光栅化。到 128 px 时该差异大幅收敛（例如 `gem` MAE = 0.55、`sun` = 0.58、`cold_face` = 0.64、`rainbow_flag` = 0.77、`composite_818` = 0.91）。
2. **异色透明停止点的渐变插值空间差异（`woman_tech` 3.08、`cherry_blossom` 2.66、`thumbs_up` 2.40 @ 128 px）**：
   - 经转储 `woman_tech`（`gid = 1623`）笔记本电脑图层 `gid = 8778` 核实，其叠加了一层椭圆径向渐变：停止点 0 为 `pal[25701] = RGBA(144, 126, 167, 255)`（`alpha = 1.0`），停止点 1 为 `pal[34069] = RGBA(178, 158, 203, 255)`（`alpha = 0.0`，RGB 与停止点 0 不同）。
   - **OpenType COLRv1 规范明确要求在预乘 sRGB 空间插值**（`t = 0.5` 时预乘结果为 `(72, 63, 83.5, 0.5)`，叠加在底色 `(194, 175, 219)` 上得 `(169, 151, 193)`，与方案 A 实测像素 `(169, 151, 193)` 逐位一致）；
   - Windows 11 Direct2D `ID2D1DeviceContext7` 在该渐变上使用**直通（straight）alpha 插值**（`t = 0.5` 时直通均值 `(161, 142, 185)` 乘以 `0.5` 再叠加底色得 `(178, 159, 202)`，与方案 B 实测像素 `(178, 159, 202)` 逐位一致）。
   - 也就是说，该类内部 ~8/255 差异源于 Direct2D 偏离 OpenType COLRv1 预乘插值规范，**方案 A 反而是严格符合 OpenType 规范的一方**。

---

## 3. 性能对比（MSVC Release `/O2`，51 字形，5 轮中位数）

原始数据见 `poc/t2-emoji/data/perf_summary.csv` 与 `perf_summary.json`：

| 字号 | 方案 A：FreeType CPU | 方案 B1：DirectWrite 逐字形 | 方案 B2：DirectWrite 批量图集 | 方案 A 相对 B1 加速 | 方案 A 相对 B2 加速 |
|---:|---:|---:|---:|---:|---:|
| 32 px | **10.33 ms**（**202.5 µs**/字形） | 189.40 ms（3 713.7 µs/字形） | 184.87 ms（3 625.0 µs/字形） | **18.3×** | **17.9×** |
| 64 px | **31.18 ms**（**611.4 µs**/字形） | 194.54 ms（3 814.5 µs/字形） | 187.91 ms（3 684.6 µs/字形） | **6.2×** | **6.0×** |
| 128 px | **105.00 ms**（**2 058.8 µs**/字形） | 213.31 ms（4 182.6 µs/字形） | 186.19 ms（3 650.9 µs/字形） | **2.0×** | **1.8×** |

分析：
- 常见 UI Emoji 尺寸（20–64 px）下，方案 A 单个彩色字形仅需 **0.2–0.6 ms**（且彩色字形首次光栅化后缓存于 Render2D RGBA8 图集，稳态帧开销为 0），比 DirectWrite/D2D1 软件 WIC 路径快 **6×–18×**。
- 方案 B 即便将 51 个字形合批为单次 `BeginDraw`/`EndDraw` 与单次 WIC `Lock` 回读，每字形仍固定消耗 ~3.6–3.8 ms，瓶颈在 D2D1 软件渲染器逐字形重建并评估 COLRv1 几何/画刷图。
- 注：本 PoC **未测量** Direct2D 硬件 GPU 目标（需额外 D3D11 设备互操作或 GPU 回读且仅限 Windows 11，无法跨平台）。
- 内存安全：`win-msvc-asan` 下执行全量 3 487 字形审计 + 51 字形 × 3 字号对比，**0 条 ASan 报告**。

---

## 4. 工作量、跨平台一致性、体积与 `CBDT`/`sbix` 影响

### 4.1 工作量与跨平台对比

| 维度 | 方案 A：FreeType 绘制树 CPU 光栅化 | 方案 B：DirectWrite / Direct2D |
|---|---|---|
| PoC 实测代码量 | `colrv1_ft.{h,cpp}` 共 1 084 行（其中完整 COLRv1+v0 光栅化器 ~860 行，审计代码 ~160 行）；`.obj` 220.9 KiB | `colrv1_dwrite.{h,cpp}` 共 397 行（含 ~100 行 WIC PNG 导出）；`.obj` 80.4 KiB |
| Windows 10 兼容性 | **完整支持 COLRv1**（只依赖 FreeType 2.15.0） | **不支持 COLRv1**（`IDWriteFactory8` / `ID2D1DeviceContext7` 仅 Windows 11 可用，Win10 退化为平面 COLRv0） |
| Linux / macOS / Android | **同一份 C17 代码直接运行**（直接覆盖 Android 13+ / Linux 的 Noto Color Emoji COLRv1） | 不可用，必须在非 Windows 平台重新实现方案 A 或维护三套平台原生路径（CoreText / Skia / 平台 API） |
| 跨平台 Golden 确定性 | **预期一致**（未在 Linux/macOS/Android 上测试；相同字体由同一套软件路径光栅化，无平台图形 API 差异） | 随 Windows 版本与 D2D1 驱动变动 |
| 线程与模块边界 | 属主线程纯 CPU 计算，`Lunivect::Text` 仍仅依赖 Core，**不引入 D2D1/WIC/COM 依赖** | `Lunivect::Text` 需额外链接 `d2d1.lib`、`windowscodecs.lib` 并维护 COM/D2D 目标状态 |

### 4.2 HarfBuzz 精简宏体积实测（ADR-0005 决策 6 与 PR #53 `HB_NO_BITMAP`）

使用 `poc/t2-emoji/measure_hb_color_size.py` 在当前仓库 `lnv_harfbuzz` 宏基线上分别叠加裁剪宏（MSVC `/O2 /MT /OPT:REF /OPT:ICF`，原始数据见 `poc/t2-emoji/data/hb_color_size.json`）：

| HarfBuzz 配置 | 额外宏 | `harfbuzz.obj` 大小 | 最小整形 `.exe` 大小 | 相对基线变化 |
|---|---|---:|---:|---:|
| `baseline_current`（当前仓库） | 无 | 12 503 547 B | 995 328 B | 0 B |
| `no_paint_only` | `HB_NO_PAINT` | 12 109 216 B | 942 592 B | **-52 736 B（-51.5 KiB）** |
| `no_bitmap` | `HB_NO_BITMAP` | 12 490 198 B | 979 456 B | -15 872 B（-15.5 KiB） |
| `no_color_paint_bitmap` | `HB_NO_COLOR`, `HB_NO_PAINT`, `HB_NO_BITMAP` | 11 386 587 B | 924 672 B | -70 656 B（-69.0 KiB） |

### 4.3 关键发现：`CBDT`/`sbix` 位图彩色字体的零新依赖解码路径

检查 `third_party/freetype/src/sfnt/ttsbit.c` 与 `third_party/harfbuzz/src/hb-ot-color.cc` 发现：

1. FreeType 内置的 `CBDT`/`CBLC`（旧版 Noto Color Emoji）与 `sbix`（Apple Color Emoji）PNG 位图解码**强依赖 `FT_CONFIG_OPTION_USE_PNG`**（需引入 `libpng` + `zlib`）；当前仓库未入库 `libpng`/`zlib`，因此 FreeType 无法直接解出 PNG 位图彩色字形。
2. HarfBuzz 的 `hb_ot_color_glyph_reference_png(hb_font, gid)`（受 `HB_NO_COLOR` 与 `HB_NO_OT_FONT_BITMAP` 控制）可以直接从 `CBDT`/`CBLC` 和 `sbix` 表**零拷贝取出原始 PNG 字节流**，完全不需要 `libpng` 或 `zlib`。
3. 仓库已入库 **Wuffs**（`third_party/wuffs/`，单头文件纯 C 安全 PNG 解码器），`T2-TEXT-02` 只需用 HarfBuzz 取出 `CBDT`/`sbix` 原始 PNG 并经 Wuffs 解码为 RGBA8，即可覆盖 Linux/Android/macOS 全部位图彩色 Emoji 字体，**零新增第三方依赖**。
4. 同时，因为 COLRv1 走 FreeType `FT_Get_Color_Glyph_Paint` 而非 HarfBuzz Paint API，`third_party/CMakeLists.txt` 的 `lnv_harfbuzz` 可以安全开启 **`HB_NO_PAINT`**（立刻省下 **51.5 KiB**），而保持 **`HB_NO_COLOR` 与 `HB_NO_BITMAP` 关闭**以保留 `hb_ot_color_glyph_reference_png` 与位图度量支持。

---

## 5. 对 ADR-0005 与 `T2-TEXT-02` 的具体建议

1. **ADR-0005 决策 4（COLRv1 彩色字形方案）**：**采纳方案 A**——在 `src/text/` 中以纯 C17 实现基于 FreeType `FT_Get_Color_Glyph_Paint` 的 COLRv1 + COLRv0 CPU 光栅化器（约 700–900 行，严格遵循 OpenType COLRv1 预乘 sRGB 与 28 种 W3C 合成规范，无平台分支、无 D2D1/COM 依赖，覆盖 Windows 10/11、Linux、macOS、Android）。
   - 优化备忘（`T2-TEXT-02` 实现时）：复用于 `LnvTextEngine` 的可重用临时像素/遮罩缓冲（避免 PoC 中逐层 `std::vector` 分配，特别对 940 层的 `gid = 1605` 意义显著），并对大尺寸（> 128 px）或深层数/循环图设置显式安全上限并配入 `fuzz_font`。
2. **ADR-0005 决策 6（HarfBuzz 精简配置）**：在 `T2-TEXT-02` 中为 `lnv_harfbuzz` 增加 **`HB_NO_PAINT`**（省 51.5 KiB），**不定义 `HB_NO_COLOR` 与 `HB_NO_BITMAP`**，供 `CBDT`/`CBLC` 与 `sbix` 走 `hb_ot_color_glyph_reference_png` + Wuffs（需在 `tools/checks/modules.json` 或 `src/text/` 复用 Wuffs PNG 解码，零新增上游依赖；是否让 `Text` 依赖 `Image` 或共用 `third_party/wuffs` 由 Claude 在修订 ADR-0005 / RFC-0008 时定）。
3. **公共 API（`T2-TEXT-02` 前置）**：RFC-0008 §7 预留了 `LnvGlyphRasterMode` 扩展位（`LNV_GLYPH_RASTER_COLOR` / `RGBA8` 输出 + `palette_index` / 前景色）；待 Claude 采纳本结论并补充 ADR-0005 与 RFC-0008 修订后即可开展 `T2-TEXT-02`。
