# PoC-T1 结论报告：文本栈集成验证（T2-POC-T1）

> 日期：2026-12-04 · 执行：Neon · 关联决策：[ADR-0005](../../adr/0005-text-stack.md) · 支撑 RFC：T2-RFC-02
> PoC 代码与原始数据：`poc/t1-text/`（实验代码，不得被 `src/` 引用或复制）
> 状态标注（AGENTS §6）：本报告全部实测在 **Windows 11 x64（MSVC 19.44 Release / ASan）** 完成；Linux（含 TSan）、macOS、Android 均为 **未测量**。

---

## 实验环境与构建配置

| 项 | 值 |
|---|---|
| CPU | Intel Core i7-14650HX（16 核 / 24 线程） |
| 内存 | 64 GiB |
| 操作系统 | Windows 11（10.0.26300，x64） |
| 编译器 / 链接器 | MSVC 19.44.35222.0 / LLVM `lld-link` 21.1.0 |
| 构建预设 | `win-msvc-release`（`/O2 /Ob2 /DNDEBUG`，`-DLNV_BUILD_POC=ON`）；体积对比另测 `/O1`；并发内存验证另测 `win-msvc-asan` |
| 文本栈版本 | FreeType 2.15.0、HarfBuzz 15.2.0、SheenBidi 3.0.0、libunibreak 8.0.1（Unicode 17.0.0） |
| 系统回退与原生对照 | Windows DirectWrite（`IDWriteFontFallback::MapCharacters` + `IDWriteTextLayout` / Direct2D 灰度渲染） |

---

## 1. 正确性：多脚本排版与 DirectWrite 原生对照

完整跑通 9 阶段管线：**段落切分 → SheenBidi 双向 → `SBScriptLocator`（UAX #24 脚本分段）→ DirectWrite `IDWriteFontFallback::MapCharacters` → HarfBuzz 整形 → libunibreak 断行 → SheenBidi 行内重排（UAX #9 L1–L2）→ FreeType 灰度光栅化到 R8 图集 → RGBA8 合成**。

语料覆盖 `docs/text/01-text-system.md` §9 的全部 **12 类脚本 × 3 段 = 36 段**，外加 **4 语种汉字统一对照**（完全相同 UTF-8 码位分别以 `zh-Hans`/`zh-Hant`/`ja`/`ko` 排版）与 **1 段 `.notdef` 缺字测试**（共 41 段）。完整度量见 `poc/t1-text/data/render_summary.json`。

### 并排对比结果总览（左：Lunivect PoC，右：DirectWrite 原生）

| 组别 | 行数（PoC / DW） | 选中系统字体 | 视觉与排版对比结论 | 对比图 |
|---|---:|---|---|---|
| Latin（含 NFD 组合音标、连字、越南语） | 3/3, 3/3, 2/2 | Segoe UI | 组合变音符、连字、越南语多声调定位一致；`latin_02` 折行点存在细微差异（见下） | [cmp_Latin.png](poc-t1-images/cmp_Latin.png) |
| Cyrillic（俄语、乌克兰语） | 2/2, 2/2, 3/3 | Segoe UI | 字形、折行与标点完全一致 | [cmp_Cyrillic.png](poc-t1-images/cmp_Cyrillic.png) |
| Greek（含重音、分音符、词尾 `ς`） | 3/3, 3/3, 2/2 | Segoe UI | 全部重音、数学符号与折行一致 | [cmp_Greek.png](poc-t1-images/cmp_Greek.png) |
| zh-Hans（简中、标点禁则、中英混排） | 3/3, 3/3, 3/3 | Segoe UI + Microsoft YaHei UI | 标点避头尾均生效（行首无 `。、》！？`）；`zh_hans_02` 第 2 行折行位置差 1 字（见下） | [cmp_zh-Hans.png](poc-t1-images/cmp_zh-Hans.png) |
| zh-Hant（繁中） | 3/3, 3/3, 3/3 | Segoe UI + Microsoft JhengHei UI | 字形、标点避头尾与折行完全一致 | [cmp_zh-Hant.png](poc-t1-images/cmp_zh-Hant.png) |
| Japanese（汉字+平/片假名混排） | 3/3, 3/3, 2/2 | Segoe UI + Yu Gothic UI | 假名混排、长音符与折行完全一致 | [cmp_Japanese.png](poc-t1-images/cmp_Japanese.png) |
| Korean（谚文+拉丁/数字混排） | 3/3, 3/3, 3/3 | Segoe UI + Malgun Gothic | 谚文音节与折行完全一致 | [cmp_Korean.png](poc-t1-images/cmp_Korean.png) |
| Arabic（RTL 连写、`لا` 合字、Tashkeel、LTR 数字/英文嵌入） | 3/3, 3/3, 2/2 | Segoe UI | 上下文连写、合字、元音符定位、行内双向重排与右对齐完全一致 | [cmp_Arabic.png](poc-t1-images/cmp_Arabic.png) |
| Hebrew（RTL、Niqqud 元音点、LTR 括号与数字混排） | 3/3, 2/2, 2/2 | Segoe UI | Niqqud 定位及 `hebrew_03` 双向嵌套顺序与 DirectWrite 完全一致 | [cmp_Hebrew.png](poc-t1-images/cmp_Hebrew.png) |
| Devanagari（合字 `क्ष/त्र/ज्ञ`、前置 i-matra、Reph） | 2/2, 2/2, 2/2 | Segoe UI + Nirmala UI | 复杂合字、i-matra 左移重排与折行完全一致 | [cmp_Devanagari.png](poc-t1-images/cmp_Devanagari.png) |
| Thai（无空格长句、声调/元音多层堆叠） | 2/2, 2/2, 3/3 | Segoe UI + Leelawadee UI | **整形（声调/元音堆叠）一致，但无空格词级断行有显著差异**（见下） | [cmp_Thai.png](poc-t1-images/cmp_Thai.png) |
| Emoji（ZWJ 家庭/职业、肤色、国旗，单色轮廓） | 2/2, 2/2, 2/2 | Segoe UI + Segoe UI Emoji | ZWJ 序列合并与单色轮廓整形一致（彩色 COLRv1 属 PoC-T2，不在本范围） | [cmp_Emoji.png](poc-t1-images/cmp_Emoji.png) |
| 汉字统一（4 语种同码位对比） | 2/2 × 4 | YaHei UI / JhengHei UI / Yu Gothic UI / Malgun Gothic | 同一字符串 `直骨海角次今刃返草誤曜門復關` 按 BCP-47 精确选出 4 种不同字形，行宽误差 ≤ 0.02 px | [cmp_HanUnification.png](poc-t1-images/cmp_HanUnification.png) |
| 缺字 `.notdef` | 1/1 | Segoe UI + Segoe UI Historic | U+E001 与 U+10FFB0 回退链耗尽绘制 `.notdef` 并报告 `missing_glyph_runs=2`；U+12000 正常回退 | [cmp_Notdef.png](poc-t1-images/cmp_Notdef.png) |

### 实测差异清单

1. **泰文无空格断行（架构级差异，最重要）**：
   - `thai_01` 为纯无空格泰文长句：DirectWrite 内置系统泰文词典分词器，在词边界 `...จึง | เป็นความท้าทาย...` 断行；PoC 使用 `libunibreak`（纯 UAX #14，无东南亚词典），对泰文 `SA`（Complex Context Dependent）类不产生任何词级断点，触发超宽回退按字素簇切分，将词 `เป็น` 切成了 `เป็ | น`。`thai_02`、`thai_03` 同样只能在显式空格/标点处折行。
   - 该问题同样适用于老挝文、高棉文、缅甸文等 `SA` 脚本；而泰文本身的复杂整形（元音与声调多层堆叠）由 HarfBuzz 完成，与 DirectWrite 完全一致。
2. **拉丁算术符号断行差异（`latin_02`）**：
   - PoC 在 `å` 与 `(a+ring)` 间断行，保持 `(a+ring)` 完整（遵循 UAX #14）；DirectWrite 在 `(a` 与 `+ring)` 之间允许于 `+` 前断行。这是 UAX #14 严格模式与 DirectWrite 启发式断行的正常差异。
3. **中文连续全角标点断行差异（`zh_hans_02`）**：
   - 两者均遵守行首禁出现 `》`、`、`、`！`、`？`；PoC 在 `《书名 | 号》、！？` 提前一字折行，DirectWrite 将 `号》、！？` 留在第 2 行，源于 DirectWrite 的全角标点挤压及行尾宽容度策略，而 PoC 严格按自然 advance 折行。
4. **行高差异（每行约 +2–3 px）**：
   - 例如 3 行段落 PoC 为 87.00 px，DirectWrite 为 79.80 px。原因：PoC 按 `ceil(ascent + descent + max(2.0f, line_gap))` 计算且多字体混排取行内最大值；正式模块（T2-TEXT-01）需在 RFC-02 中明确标准行高与基线计算公式（直接使用字体 `hhea`/`OS/2` 度量，不加 2 px 人工下限）。
5. **字形笔划对比度差异**：
   - PoC 用 FreeType `FT_LOAD_NO_HINTING` + 线性 alpha 混合，20 px CJK/小字号笔划较柔和偏浅；DirectWrite/Direct2D 带系统默认 gamma 曲线与对比度增强，笔划略深锐利。这属于渲染器混合空间问题，应在 Render2D 字形着色器（T2-R2D-03）加入 gamma 校正与可选 stem darkening。

---

## 2. Unicode 17.0.0 一致性测试（UAX #14 / UAX #29）

测试数据来自 `unicode.org/Public/17.0.0/ucd/auxiliary/`，与入库 `libunibreak 8.0.1` 的内置数据表版本（17.0.0）完全一致。由 `poc_t1_unicode` 同时以 UTF-8 与 UTF-32 接口运行，原始结果见 `poc/t1-text/data/unicode_conformance.json`（默认 `lang=""`）与 `poc/t1-text/data/unicode_conformance_strict.json`（`--lang=xx-strict`）。

| 测试套件 | 标准 | 语言参数 | 总用例数 | UTF-8 通过 | UTF-32 通过 | 通过率 | UTF-8 vs UTF-32 差异 |
|---|---|---|---:|---:|---:|---:|---:|
| `LineBreakTest.txt` | UAX #14 | `""`（默认 normal） | 19 338 | 19 196 | 19 196 | **99.27%** | 0 |
| `LineBreakTest.txt` | UAX #14 | `"xx-strict"`（strict 复验） | 19 338 | 19 338 | 19 338 | **100.00%** | 0 |
| `GraphemeBreakTest.txt` | UAX #29 | `""` | 766 | 766 | 766 | **100.00%** | 0 |
| `WordBreakTest.txt` | UAX #29 | `""` | 1 944 | 1 944 | 1 944 | **100.00%** | 0 |

### 关键细节与默认模式下 142 条 `LineBreakTest` 失败归因

1. **API 契约注意点（LB3 文本末尾）**：`libunibreak` 对非换行字符结尾的最后一个码位返回 `LINEBREAK_INDETERMINATE`（4），而非 `LINEBREAK_ALLOWBREAK`（1），调用方需按 UAX #14 LB3 将文本末尾的 `INDETERMINATE` 视为段尾可断。若未处理此契约，直接比对会误判末尾边界。
2. **全部 142 条失败（0.73%）的归因**：在默认 `lang=""` 下，`false_break_utf8 = 138`（多断）、`missed_break_utf8 = 4`（漏断），**100% 源自 UAX #14 对日语条件行首禁则字符 `CJ`（Conditional Japanese Starter，如小假名 `ぁ`、片假名长音符 `ー`、中点 `・`）的可选定制规则（LB1 / LB21.04 / LB16.0 / LB23a）**：
   - Unicode 官方 `LineBreakTest.txt` 默认采用 CSS `line-break: strict`（将 `CJ` 归入 `NS`）；
   - `libunibreak` 在 `lang=""` 时默认采用 CSS `line-break: normal`（将 `CJ` 归入 `ID`），因此产生 138 条在 `CJ` 前允许断行的多断，以及 4 条漏断（`LineBreakTest.txt` 第 17595、17597、17599、17601 行：小假名后接 `PO`（`﹪`/`%`），按 `ID × PO`（LB23a）不断行，而 strict 下 `CJ` 为 `NS` 应断行）；
   - **strict 模式复验**：使用 `poc_t1_unicode --lang=xx-strict` 复测（`libunibreak` 根据 `-strict` 后缀将 `CJ` 解析为 `NS`），`LineBreakTest.txt` 全部 **19 338 / 19 338（100.00%）** 通过（UTF-8 与 UTF-32 一致），证实 `libunibreak 8.0.1` 的规则实现本身无错误。
3. **结论**：`GraphemeBreakTest`（100%）、`WordBreakTest`（100%）以及 strict 模式下的 `LineBreakTest`（100%）全部通过，完全满足 `docs/text/01-text-system.md` §9 验收要求。

---

## 3. 性能测量（Release `/O2`）

测试配置：`win-msvc-release`（MSVC 19.44 `/O2 /DNDEBUG`），独立无后台负载串行运行 `poc_t1_text --mode=perf`。原始数据见 `poc/t1-text/data/perf_stages.csv` 与 `perf_summary.json`。

### 3.1 每段排版耗时按阶段拆分（100 轮中位数，单位 µs；暖字体、无缓存）

| 代表段落（脚本） | 字形数 / 行数 | 段落+双向 | 脚本分段 | 字体回退（未缓存） | 整形（HarfBuzz） | 断行+重排 | 排版小计（中位 / P95） | 暖图集合成 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `latin_01` (Latin) | 99 / 3 | 1.85 | 1.20 | 8.20 | 9.50 | 18.15 | 42.70 / 51.95 | 28.85 |
| `cyrillic_03` (Cyrillic) | 92 / 3 | 2.20 | 0.80 | 5.45 | 6.10 | 13.30 | 29.00 / 38.09 | 23.40 |
| `greek_02` (Greek) | 104 / 3 | 2.95 | 1.25 | 6.30 | 9.90 | 14.85 | 39.85 / 59.10 | 29.65 |
| `zh_hans_01` (zh-Hans) | 73 / 3 | 1.80 | 0.80 | **101.10** | 8.80 | 12.15 | 128.25 / 147.05 | 47.80 |
| `zh_hans_03` (zh-Hans) | 38 / 3 | 1.60 | 0.60 | **305.55** | 4.80 | 8.80 | 325.15 / 392.70 | 21.40 |
| `ja_02` (Japanese) | 71 / 3 | 1.90 | 1.20 | **137.60** | 12.40 | 11.60 | 169.70 / 215.72 | 31.55 |
| `ko_01` (Korean) | 51 / 3 | 1.90 | 0.55 | **168.35** | 13.70 | 10.25 | 201.15 / 268.76 | 26.80 |
| `arabic_01` (Arabic) | 84 / 3 | 2.50 | 0.70 | 6.20 | 25.90 | 24.30 | 50.90 / 101.35 | 22.90 |
| `hebrew_02` (Hebrew+Niqqud) | 74 / 2 | 2.10 | 0.70 | 5.60 | 68.35 | 42.60 | 89.10 / 150.02 | 15.00 |
| `devanagari_01` (Devanagari) | 75 / 2 | 3.00 | 1.00 | **176.15** | 53.10 | 12.70 | 254.45 / 387.16 | 33.00 |
| `thai_01` (Thai) | 87 / 2 | 1.70 | 0.60 | 14.60 | 30.15 | 24.15 | 60.40 / 91.98 | 18.20 |
| `emoji_01` (Emoji) | 64 / 2 | 1.50 | 0.90 | 45.70 | 12.40 | 8.10 | 72.75 / 104.49 | 14.85 |

**关键瓶颈发现（字体回退缓存的必要性）**：
- 未缓存 DirectWrite `MapCharacters` 时，**36 段多脚本总排版耗时 4.43 ms**，其中 CJK/天城文每段 `fallback_us` 高达 **96–348 µs**（占整段排版时间的 **75%–93%**），而实际 SheenBidi（1–3 µs）+ 脚本（0.5–1.3 µs）+ HarfBuzz（5–68 µs）+ 断行重排（7–43 µs）开销极低。
- **开启逐码位字体回退缓存（`docs/text/01-text-system.md` §8）后**：36 段排版总耗时从 **4.43 ms 降至 1.91 ms（提速 2.32×）**，进入 Text §8 提出的“Gallery 典型页面首次排版 ≤ 2 ms”目标内。
- 注意：正式实现中字体回退缓存需跳过上下文相关的 Emoji ZWJ（U+200D）与变体选择符（U+FE0E/U+FE0F）序列，仅缓存上下文无关单码位或按字素簇缓存。

### 3.2 整形缓存命中率与收益

| 模拟场景 | 命中数 / 总查询数 | 命中率 | 关整形缓存平均帧耗时 | 开整形缓存平均帧耗时 | 降幅 |
|---|---:|---:|---:|---:|---:|
| Gallery 60 帧（36 段/帧，每 5 帧变更 3 段） | 22 135 / 22 500 | **98.38%** | 2.09 ms | **1.27 ms** | -39.2% |
| 代码编辑器滚动 200 帧（可见 40 行，每帧滚 2 行） | 7 562 / 8 000 | **94.53%** | 1.21 ms | **1.14 ms** | -5.8% |

> 说明：代码滚动场景模拟中每帧对全部 40 个可见行执行了 `layout_paragraph`（含 bidi/脚本/断行），因此缓存只省去 shaping 占比；若按 Text §8 结合“段落/行级排版缓存”，滚动每帧仅需增量排版新增 2 行，耗时约 **~0.06 ms**（远低于 0.5 ms 目标）。

### 3.3 首次光栅化字形的时间尖峰（清空图集冷启动）

| 探测组 | 冷字形数 | 突发总耗时 | 单字形均值 | 单字形中位 | P95 | P99 | 最大单字形尖峰 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 全部 36 段 @ 20 px | 1 224 | **5.64 ms** | 3.39 µs | 2.70 µs | 6.90 µs | 10.70 µs | **235.50 µs** |
| Latin @ 16 px | 125 | 0.53 ms | 3.60 µs | 1.80 µs | 3.18 µs | 5.14 µs | 218.10 µs |
| Latin @ 48 px | 123 | 1.07 ms | 5.09 µs | 3.50 µs | 5.50 µs | 7.00 µs | 214.90 µs |
| zh-Hans @ 16 px | 123 | 1.36 ms | 8.86 µs | 3.50 µs | 13.08 µs | 28.40 µs | **494.60 µs** |
| zh-Hans @ 48 px | 122 | 2.23 ms | 9.84 µs | 7.90 µs | 16.10 µs | 19.32 µs | 238.30 µs |
| Arabic @ 20 px | 157 | 0.73 ms | 3.55 µs | 2.20 µs | 3.74 µs | 6.93 µs | 218.10 µs |
| Devanagari @ 20 px | 118 | 0.68 ms | 4.76 µs | 2.50 µs | 6.79 µs | 8.66 µs | 227.60 µs |
| Thai @ 20 px | 149 | 0.70 ms | 3.94 µs | 2.70 µs | 4.00 µs | 6.26 µs | 202.50 µs |

**尖峰成因分析**：单字形稳态光栅化极快（中位数 1.8–7.9 µs，即使 48 px 复杂汉字 P99 仅 19.3 µs）；每次出现的 202–495 µs 单次尖峰均落在**首个字形**，来自该线程首次分配 1024×1024 图集页与 FreeType 首次触发 `FT_New_Memory_Face` + 字体表惰性初始化。对于首次加载含大量不重复 CJK 字形的新页面（如 1 224 冷字形合计 5.64 ms），建议在 T2-R2D-03 中对首帧热启动采用预热常见 ASCII 字形或按帧预算分批光栅化（或工作线程预光栅化）。

---

## 4. HarfBuzz 字体函数：`hb-ot` vs `hb-ft`

在同一进程中对全部 36 段（共 **2 543 个字形**）分别以 `hb-ot`（内置 OpenType）、`hb-ft (FT_LOAD_NO_HINTING)` 与 `hb-ft (FT_LOAD_DEFAULT)` 整形并连续基准 200 轮；体积用 `lld-link /LLDMAP` 对比 `default_O2` 与 `default_hb_ft_O2`（`poc/t1-text/data/hb_funcs_comparison.json`、`hb_configs_size_and_features.csv`）。

| 指标 | `hb-ot`（HarfBuzz 内置） | `hb-ft`（unhinted） | `hb-ft`（hinted） |
|---|---:|---:|---:|
| Glyph ID 差异（vs `hb-ot`） | 0（基线） | **0 / 2 543** | **0 / 2 543** |
| Cluster 差异（vs `hb-ot`） | 0（基线） | **0 / 2 543** | **0 / 2 543** |
| Advance 差异字形数（> 0.001 px） | 0（基线） | **0 / 2 543**（最大 0.0000 px） | **2 014 / 2 543**（最大 0.5000 px） |
| 折行行数差异（36 段） | 0（基线） | 0 / 36 | 0 / 36（部分段行宽变化） |
| 纯整形耗时（36 段，200 轮中位） | **828.7 µs** | 980.5 µs（**慢 18.3%**） | 6 278.9 µs（**慢 7.58×**） |
| HarfBuzz 链接体积（`/O2`） | **1 043.4 KiB** | 1 078.5 KiB（**+35.1 KiB**） | 同左（+35.1 KiB） |
| 整程序 EXE 体积（`/O2`） | **1 721.5 KiB** | 1 760.5 KiB（**+39.0 KiB**） | 同左（+39.0 KiB） |
| 线程安全性 | **完全线程安全**（不可变 `hb_font_t` 无锁共享） | **受限于 FreeType 非线程安全**（`hb-ft.cc:66-67` 明确警告，内部每次加锁访问 `FT_Face`） | 同左 |

**结论**：**必须采用 `hb-ot`（HarfBuzz 内置 OpenType 字体函数），不接 `hb-ft`**。理由：
1. 与 `hb-ft` unhinted 在全部 12 类脚本 2 543 字形上输出**逐位一致**（且 Lunivect 架构 Text §4 默认使用无提示/亚像素定位，不需要 `hb-ft` hinted 的整数网格对齐 advance）；
2. `hb-ot` 纯整形更快（快 18.3% vs unhinted，快 7.6× vs hinted）且省 ~39 KiB 体积；
3. 最关键：`hb-ot` 使整形阶段**彻底脱离 FreeType 状态**，工作线程可以无锁共享同一不可变 `hb_font_t`，完美支撑多线程排版（见 §6）。

---

## 5. HarfBuzz 精简配置（体积与功能矩阵）

使用与 `HANDOFF.md` T2-DEP-01 一致的方法（MSVC 19.44 Release + `lld-link /OPT:REF /OPT:ICF /LLDMAP`），编译 10 组配置并按库统计精确链接体积（`.text`/`.rdata`/`.data`/`.pdata`/`.xdata`），同时实际运行每组程序检验 5 类脚本整形校验和、可变字体（`SegUIVar.ttf` `wght` 400→700 宽度变化）、度量 API、彩色表（`seguiemj.ttf`）、数学表（`cambria.ttc#1`）与缓冲序列化（完整数据见 `poc/t1-text/data/hb_configs_size_and_features.csv`）。

| 配置 | 优化 | HarfBuzz | FreeType | SheenBidi | libunibreak | EXE 总计 | HB 较基线 | 多脚本整形一致 | 可变字体 (VAR) | `ot_metrics` | Color/Paint | Math |
|---|---|---:|---:|---:|---:|---:|---:|:---:|:---:|:---:|:---:|:---:|
| `default_O2` | `/O2` | 1 043.4 KiB | 436.5 KiB | 96.1 KiB | 127.6 KiB | 1 721.5 KiB | 基线 | 是 | 是 | 是 | 是/是 | 是 |
| `default_O1` | `/O1` | 873.2 KiB | 436.8 KiB | 96.1 KiB | 127.6 KiB | 1 542.5 KiB | **-16.3%** | 是 | 是 | 是 | 是/是 | 是 |
| `default_hb_ft_O2` | `/O2` | 1 078.5 KiB | 438.9 KiB | 96.1 KiB | 127.6 KiB | 1 760.5 KiB | +3.4% | 是 | 是 | 是 | 是/是 | 是 |
| `hb_lean_O2` | `/O2` | 684.8 KiB | 436.6 KiB | 96.1 KiB | 127.6 KiB | 1 357.0 KiB | -34.4% | 是 | **否** | **否** | 否/否 | 否 |
| `hb_lean_O1` | `/O1` | 580.9 KiB | 436.8 KiB | 96.1 KiB | 127.6 KiB | 1 247.0 KiB | -44.3% | 是 | **否** | **否** | 否/否 | 否 |
| `hb_mini_O2` | `/O2` | 717.3 KiB | 436.7 KiB | 96.1 KiB | 127.6 KiB | 1 391.5 KiB | -31.3% | 是（Win） | 是 | 是 | 是/是 | 是 |
| `hb_lean_mini_O1` | `/O1` | 332.7 KiB | 437.0 KiB | 96.1 KiB | 127.6 KiB | 997.5 KiB | -68.1% | 是（Win） | **否** | **否** | 否/否 | 否 |
| `lnv_slim_keep_aat_O2` | `/O2` | 766.6 KiB | 436.6 KiB | 96.1 KiB | 127.6 KiB | 1 439.5 KiB | -26.5% | 是 | **是** | **是** | 否/否 | 否 |
| `lnv_slim_keep_aat_O1` | `/O1` | **643.4 KiB** | 436.8 KiB | 96.1 KiB | 127.6 KiB | 1 309.5 KiB | **-38.3%** | 是 | **是** | **是** | 否/否 | 否 |
| `lnv_slim_no_aat_O1` | `/O1` | **527.9 KiB** | 436.9 KiB | 96.1 KiB | 127.6 KiB | 1 193.5 KiB | **-49.4%** | 是（非 macOS） | **是** | **是** | 否/否 | 否 |

### 各宏影响与裁剪建议（依据 `third_party/harfbuzz/src/hb-config.hh` 实测）

1. **不可直接全局开启的预设宏**：
   - `HB_LEAN`：编译期直接移除 `HB_NO_VAR`（丧失可变字体支持，违反 Text §3）与 `HB_NO_METRICS`（丧失下划线/删除线等 `OS/2`/`post` 度量查询），**不能直接开**。
   - `HB_MINI`：展开为 `HB_NO_AAT` + `HB_NO_LEGACY` + `HB_NO_BEYOND_64K`。关闭 `HB_NO_LEGACY` 会失去旧式 TrueType `kern` 表以及缺乏 GSUB/GPOS 表时的阿拉伯/希伯来/泰文回退整形；关闭 `HB_NO_AAT` 会破坏 macOS 系统字体（PingFang、Geeza Pro、Helvetica Neue 等依赖 AAT `morx`/`kerx` 表），**不能直接开**。
   - `HB_TINY`：额外展开 `HB_NO_MT`，直接将 `hb-mutex.hh:83-90` 置为空宏，**破坏多线程安全，禁止开启**。
2. **安全可关的宏（自定义组合）**：
   - 全平台安全关闭：`HB_DISABLE_DEPRECATED`、`HB_NO_MATH`（Text §10 明确 1.0 非目标）、`HB_NO_META`、`HB_NO_STYLE`、`HB_NO_VERTICAL`（Text §10 明确不做竖排）、`HB_NO_SUBSET_DEPEND`、`HB_NO_BUFFER_SERIALIZE`、`HB_NO_BUFFER_MESSAGE`、`HB_NO_BUFFER_VERIFY`、`HB_NO_OT_FONT_GLYPH_NAMES`、`HB_NO_NAME`、`HB_NO_OPEN`、`HB_NO_MMAP`、`HB_NO_GETENV`、`HB_NO_SETLOCALE`、`HB_NO_ERRNO`、`HB_NO_ATEXIT`、`HB_NO_FACE_COLLECT_UNICODES`、`HB_NO_LAYOUT_FEATURE_PARAMS`、`HB_NO_LAYOUT_COLLECT_GLYPHS`、`HB_NO_LAYOUT_RARELY_USED`、`HB_NO_LAYOUT_UNUSED`、`HB_NO_OT_FETCH`、`HB_NO_BITMAP`、`HB_NO_COLOR`、`HB_NO_PAINT`（若 PoC-T2 由 FreeType 或 DirectWrite 处理彩色字形，则 HarfBuzz 无需 `COLOR`/`PAINT`）。
   - **关于 `HB_NO_DRAW` 的注意事项**：`hb-config.hh:139-143` 中 `HB_NO_DRAW` 会连带定义 `HB_NO_OT_FONT_CFF`，影响 CFF/OTF 字体在 `hb-ot` 下的字形边界框与 CFF2 可变轮廓计算。若需要完整 OTF/CFF 字体支持，正式配置应**保留 `DRAW`（不定义 `HB_NO_DRAW`）**，仅关 `HB_NO_PAINT`/`HB_NO_COLOR`。
   - **按平台关闭 `HB_NO_AAT`**：仅在非 Apple 平台（Windows/Linux/Android）定义 `HB_NO_AAT`，可额外省 **115.5 KiB**；macOS/iOS 保留 AAT。
   - **大小优化 `/O1`（Linux/Android 对应 `-Os`）**：对 `lnv_harfbuzz` 单独使用 `/O1`/`-Os` 可在无损功能下直接省 **123–170 KiB**（且整形速度在实测中对非微基准几乎无感；若关心微秒级整形速度，可在后续基准中复核 `/O1` vs `/O2` 整形耗时，本次未单测 `/O1` 整形速度）。

---

## 6. 线程安全分析与实测（供 T2-RFC-02）

### 6.1 上游源码审计矩阵

| 库 | 可跨线程并发只读共享 | 必须每线程独立（或外部加锁） | 源码 / 上游文档依据 |
|---|---|---|---|
| **FreeType 2.15.0** | 字体原始只读字节缓冲（`const uint8_t*`） | **`FT_Library`**（推荐每线程一份；若共享则 `FT_New_Face`/`FT_Done_Face` 必须加锁）、**`FT_Face`**（含单个 `FT_GlyphSlot` 与当前激活 `FT_Size`，同一时刻严禁多线程使用） | `third_party/freetype/include/freetype/freetype.h:547-550`、`622-635` |
| **HarfBuzz 15.2.0**（使用 `hb-ot`，严禁开 `HB_NO_MT`） | 设为不可变后的 **`hb_blob_t`**、**`hb_face_t`**、**`hb_font_t`**（需显式调用 `hb_font_make_immutable`）、**`hb_shape_plan_t`**（内部引用计数原子操作 + 惰性缓存带互斥锁：`CRITICAL_SECTION` / `pthread_mutex_t`） | **`hb_buffer_t`**（可变工作缓冲，整形时断言非不可变）；配置中的可变 `hb_font_t`；若用 `hb-ft` 则不线程安全 | `third_party/harfbuzz/src/hb-mutex.hh:50-71`、`hb-object.hh`、`hb-face.cc:680`、`hb-font.cc:2113,2382`、`hb-shape-plan.cc:276,430`、`hb-ft.cc:66-67` |
| **SheenBidi 3.0.0** | 静态只读属性表（`Source/Data/*.c`）；对象原子引用计数（`Retain`/`Release`）；创建后的只读查询（`SBAlgorithmRef`/`SBParagraphRef`/`SBLineRef`） | **`SBScriptLocatorRef`**、**`SBMirrorLocatorRef`**（带内部迭代游标）；默认 scratch pool 内部已通过 `ThreadLocalStorage` + 无锁原子栈隔离，建议排版对象按次在工作线程局部创建释放 | `third_party/sheenbidi/Source/Core/Object.c:51,68,77`、`Source/API/SBAllocator.c:53-55`、`Source/API/SBScriptLocator.c:67` |
| **libunibreak 8.0.1** | 全部 API（`set_linebreaks_*`、`set_graphemebreaks_*`、`set_wordbreaks_*`）完全无全局可变状态，所有表为只读静态数组，`init_*()` 均为空函数，天然可重入且线程安全 | 无（调用方传入各自的输出 `brks` 缓冲即可） | `third_party/libunibreak/src/linebreak.c:112,548,1245`、`graphemebreak.c:77`、`wordbreak.c:63` |
| **DirectWrite（Windows 回退）** | `DWRITE_FACTORY_TYPE_SHARED` 创建的 `IDWriteFactory2`、`IDWriteFontCollection`、`IDWriteFontFallback` 均为 free-threaded，可多线程并发调 `MapCharacters` | 每次调用传入的 `IDWriteTextAnalysisSource`（栈上局部对象） | Microsoft DirectWrite 线程模型规范 + 本 PoC 8 线程实测 |

### 6.2 多线程并发排版实测与验证方式

**限制说明**：Windows 平台没有 ThreadSanitizer（TSan），Linux TSan 下的实测状态为 **未测量**（待 Linux CI 跑 TSan 复验）。本机采用两项可验证手段交叉检验：

1. **确定性逐字形黄金校验（Release，`poc/t1-text/data/thread_test.json`）**：
   - 先单线程生成全部 41 段语料的黄金参考（记录每行每个字形的 `font_id`/`glyph_id`/`cluster_byte`/`x`/`y`/`x_advance`）；
   - 启动 **8 个工作线程**共享只读 `DWriteContext` 与 `SharedFontStore`（含不可变 `hb_blob_t`/`hb_face_t`/`hb_font_t`），每线程持有私有 `ThreadTextContext`（独立 `FT_Library`/`FT_Face`/`hb_buffer_t`/图集），各执行 250 轮 × 41 段（含并发 FreeType 光栅化）；
   - **实测结果**：共完成 **82 000 次段落排版**，逐项核对 **5 258 000 个字形**，总耗时 **3 592.7 ms**（吞吐 **22 824 paragraphs/sec**），与单线程黄金参考 **0 差异（`mismatches = 0`）**。
2. **MSVC AddressSanitizer 并发内存验证（`win-msvc-asan`，`poc/t1-text/data/thread_test_asan.json`）**：
   - 同架构 8 线程 × 25 轮 = **8 200 次并发排版**（含并发 FreeType 光栅化，核对 525 800 个字形），耗时 3 331.5 ms，**ASan 零报告、结果零差异**。

### 6.3 给 T2-RFC-02 的架构建议

- **排版完全可以放到工作线程并发执行**：`LnvFontCollection` 保持不可变快照，持有共享字体内存块与不可变 `hb_face_t`/`hb_font_t`（`hb-ot`）；工作线程仅需线程局部（TLS）的 `hb_buffer_t`（复用 + `hb_buffer_reset`）和局部 SheenBidi 对象即可完全无锁地并发排版！
- **光栅化分离**：工作线程做纯排版时**不需要接触 FreeType**；若未来需要并行光栅化，每个工作线程按需懒创建独立 `FT_Library` + 从共享内存块创建的线程私有 `FT_Face`（不跨线程共享 `FT_Face`）。

---

## 7. 位置映射与连字光标（供 T2-RFC-02）

原始实测输出见 `poc/t1-text/data/cluster_mapping.json`。

### 7.1 UTF-8 字节偏移、字素簇边界与 HarfBuzz Cluster 的对应关系

将整段 UTF-8 传给 `hb_buffer_add_utf8(buf, para, para_len, run_start, run_len)` 后，HarfBuzz 自动以**段内 UTF-8 字节偏移**初始化每个码位的 `cluster`。整形后，一个 cluster 区间 `[c_start, c_end)` 与 UAX #29 字素簇（由 `libunibreak` `set_graphemebreaks_utf8` 计算）之间存在四种拓扑：

1. **1 对 1**：普通字符，1 个字素簇 → 1 个 cluster → 1 个字形；
2. **1 字素簇 → 多字形**：如天城文 `कि`（`U+0915 + U+093F`，6 字节，1 个字素簇）或 Emoji 家庭 ZWJ（25 字节，1 个字素簇 → 4 个合成字形），在 Level 0 下共享同一个起始字节偏移 `cluster = 0`；
3. **多字素簇 → 1 连字字形**：如 `Calibri` 中的 `"office"`，`"ffi"` 覆盖 3 个字素簇（字节 `[1, 4)`），合并为 1 个字形（`gid = 312`, `cluster = 1`, `adv = 16.16 px`）；
4. **多字素簇 → 多字形**：如阿拉伯文带音符连字或重排合字，合并后仍保持区间 `[c_start, c_end)` 整体单调。

### 7.2 三种 Cluster Level 实测对比与选择

| 样例（UTF-8 字节长 / UAX #29 字素簇边界） | Level 0 (`MONOTONE_GRAPHEMES`) | Level 1 (`MONOTONE_CHARACTERS`) | Level 2 (`CHARACTERS`) |
|---|---|---|---|
| `e + U+0301 + x` (`4 B`, `[0, 3, 4]`) | `c=0, c=3`（NFC 合并） | `c=0, c=3` | `c=0, c=3` |
| `Calibri` `"office"` (`6 B`, `[0..6]`) | `c=0, c=1(ffi), c=4, c=5` | 同左 | 同左 |
| 阿拉伯 `لَ ا` (`6 B`, `[0, 4, 6]`) | `c=4, c=0, c=0`（base+tashkeel 同簇） | `c=4, c=2, c=0`（**tashkeel 拆裂到字素簇内部字节 2**） | `c=4, c=2, c=0` |
| 天城文 `कि` (`6 B`, `[0, 6]`) | `c=0, c=0`（重排后仍单调） | `c=0, c=0` | `c=3, c=0`（**非单调乱序**） |
| Emoji 家庭 ZWJ (`25 B`, `[0, 25]`) | `c=0, c=0, c=0, c=0`（4 字形保持单簇） | `c=0, c=4, c=11, c=18`（**拆裂家庭 Emoji**） | `c=0, c=4, c=11, c=18` |

**选择结论**：**选用 Level 0（`HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES`，HarfBuzz 默认值）**。理由：
- 严格保证 cluster 值在每段逻辑方向内单调（LTR 递增、RTL 递减），命中测试与选区区间只需二分查找，无需复杂重排索引；
- 自动将组合音标、天城文重排元音与 Emoji ZWJ 归并到字素簇起始字节偏移，不会像 Level 1/2 那样产出落在字素簇内部的非法字节偏移，与 `docs/text/01-text-system.md` §5 “字节偏移保证落在字素簇边界上”天然对齐。
- **注意边界补充**：HarfBuzz Level 0 内部对扩展字素簇（如含复杂 Indic conjunct 或跨字体回退边界）的合并规则与 UAX #29 不完全等价，因此公开的 `lnv_text_next_grapheme`、光标步进、Backspace 与边界对齐校验应始终以 **`libunibreak` 的 UAX #29 字素簇边界表为唯一权威**，HarfBuzz cluster 仅用于把视觉字形映射回逻辑字节区间 `[c_start, c_end)`。

### 7.3 光标落在连字内部的位置计算与 `GDEF LigCaretList` 实测

在 10 种常见 Windows 系统字体（`Segoe UI`、`Calibri`、`Cambria`、`Consolas`、`Arial`、`Times New Roman`、`Georgia`、`Tahoma`、`Nirmala UI`、`Microsoft YaHei`）上测试 `fi`/`fl`/`ffi`/`ffl` 与阿拉伯 `لا`（Lam-Alef），并调用 `hb_ot_layout_get_ligature_carets` 查询 OpenType `GDEF` `LigCaretList` 表：

- **实测结果**：`Calibri` 对全部 5 组、`Arial`/`Times New Roman`/`Tahoma` 对 `لا` 均生成了单字形连字，但 **所有已测系统字体返回 `gdef_caret_count = 0`**（Windows 常见系统字体普遍未填写 `GDEF LigCaretList` 表）。

**推荐给 T2-RFC-02 的连字光标计算规则**：
设连字所在 cluster 的视觉范围覆盖逻辑字节 `[c_start, c_end)`，视觉总推进宽度为 `W`，起始 X 坐标为 `x0`；通过 `libunibreak` 查得 `[c_start, c_end)` 内包含 `N` 个 UAX #29 字素簇（`N ≥ 2`），目标字节偏移位于第 `k` 个字素簇边界（`0 ≤ k ≤ N`）：
1. 若该 cluster 仅由单个连字字形构成，且 `hb_ot_layout_get_ligature_carets(font, dir, gid, ...)` 返回 `N - 1` 个有效光标偏移 `carets[0..N-2]`（按字形原点相对值），直接使用 `x0 + carets[k - 1]`（RTL 按从右向左顺序取对应分割点）；
2. 否则（绝大多数真实字体情形），**按字素簇数线性等分**：
   - LTR run：`caret_x = x0 + W * (k / (float)N)`
   - RTL run：`caret_x = x0 + W * ((N - k) / (float)N)`
3. 命中测试（`hit_test`）执行逆运算：根据点击点在 `[x0, x0 + W)` 中的相对比例落入第 `k` 个字素簇的前半/后半段，返回对应字素簇起始/结束 UTF-8 字节偏移及前后亲和性（`LnvTextAffinity`）。

---

## 8. 结论与对 ADR-0005 的建议

### 总体结论

**ADR-0005 的选型（FreeType 2.15 + HarfBuzz 15.2 + SheenBidi 3.0 + libunibreak 8.0 + 平台字体发现与回退）成立，建议将 ADR-0005 状态由 `Proposed` 转为 `Accepted`**，并在 ADR-0005 与后续 T2-RFC-02 中补充以下 5 项经实测确立的工程约束：

1. **HarfBuzz 固定采用内置 `hb-ot`，不接 `hb-ft`**（与 `hb-ft` unhinted 零差异、快 18.3%、省 ~39 KiB，且彻底解耦 FreeType 的非线程安全限制）。
2. **HarfBuzz 体积裁剪策略**：不直接开启 `HB_LEAN`（会砍可变字体与度量 API）、`HB_MINI`（会砍 macOS AAT 与旧式 `kern`）或 `HB_TINY`（会砍多线程锁）；改用自定义宏组合 + 对 `lnv_harfbuzz` 启用 `/O1`/`-Os`（保留 `VAR`/`MT`/`METRICS`/`LEGACY`/`DRAW`，非 Apple 平台加 `HB_NO_AAT`），可将 HarfBuzz 从 ~1.04 MiB 压至 ~530–640 KiB（减幅 38%–49%）。
3. **无空格东南亚脚本（`SA` 类：泰文、老挝文、高棉文、缅甸文）的已知限制**：明确记录 `libunibreak`（纯 UAX #14）不含词典，无空格泰文长句会退回按字素簇折行；1.0 阶段可接受并在功能矩阵标注，或后续通过平台分词 API（Windows `IDWriteTextAnalyzer` / macOS `CFStringTokenizer` / Android `BreakIterator`）提供可选扩展点，避免引入 20 MB+ ICU 数据。
4. **线程模型（供 T2-RFC-02）**：`LnvFontCollection` 持有不可变字体字节与 `hb_font_make_immutable()` 的 `hb-ot` 字体，**允许工作线程完全并发排版**；`hb_buffer_t` 与 `FT_Library`/`FT_Face` 严格每线程私有（工作线程做纯排版时不持有 FreeType 对象）。
5. **性能必备缓存**：实测证明无缓存时 `IDWriteFontFallback::MapCharacters` 在 CJK/天城文上占总排版耗时的 75%–93%，**字体回退结果缓存（按码位+语言+请求样式，跳过 Emoji ZWJ/VS 上下文码位）是达成 ≤ 2 ms 目标的硬性前提**；叠加整形缓存后 Gallery 典型页命中率达 98.4%，满足性能目标。
