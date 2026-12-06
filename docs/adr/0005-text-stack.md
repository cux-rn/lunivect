# ADR-0005: 文本栈 FreeType + HarfBuzz + SheenBidi + libunibreak，系统 API 只用于字体发现与回退

- 状态：**Accepted**（2026-12-04，依据 PoC-T1；决策 4 的彩色字形于 2026-12-07 依据 PoC-T2 确定，见文末）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §14 要求完整的 Unicode 文本能力（整形、双向、回退、CJK、Emoji、IME），且不能把简单 UTF-8 绘制当作国际化。

## 决策
1. 光栅化：FreeType；整形：HarfBuzz；双向：SheenBidi（Apache-2.0）；断行/字素簇/断词：libunibreak（Zlib）；规范化：utf8proc（可选）。
2. 系统字体枚举与回退列表来自平台 API（DirectWrite / fontconfig / Core Text / Android）。
3. 不默认使用 ICU（体积）。
4. 彩色字形由 Text 自己光栅化，输出预乘 sRGB 的 RGBA8，不用平台的文本渲染（2026-12-07 依据 PoC-T2 确定，细则见文末"补充决策（2026-12-07）"）：
   - COLRv1 与 COLRv0：用 FreeType 的绘制树接口（`FT_Get_Color_Glyph_Paint` 等）遍历，由 `src/text/` 里的 CPU 合成器画出来。
   - CBDT/CBLC 与 sbix：用 HarfBuzz 取出 PNG 字节，交给 Image 模块解码（决策 14）。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| 各平台原生文本栈（DirectWrite/CoreText/…） | 跨平台排版结果不一致；Linux 无对应物；Golden 测试困难 |
| ICU 全套 | 数据 20 MB+，与体积目标冲突 |
| FriBidi | LGPL，静态链接不便 |
| stb_truetype | 无整形、无彩色字体、无提示 |

## 后果
- HarfBuzz 为 C++，启用完整文本时需要 C++ 编译器。
- FreeType FTL 要求在产品文档中署名，`lnv_third_party_notices()` 与 `lunivect pack` 自动处理。

## 验证
PoC-T1 多脚本测试集；PoC-5 体积测量。

## PoC-T1 的结果（2026-12-04，`docs/poc/results/poc-t1.md`，PR #27）
Neon 在 Windows 11 上用四个入库的库搭了最小排版器（双向、脚本分段、DirectWrite 回退、整形、断行、重排、光栅化），与 DirectWrite 原生渲染并排对比。Claude 审查时独立复跑了渲染、并发、性能与 Unicode 测试，结果一致。
- **正确性**：Text §9 的 12 类脚本各 3 段、4 种语言的汉字统一、`.notdef`，共 41 段，行数全部与 DirectWrite 一致；按 BCP-47 语言标签选出了 4 种不同的 CJK 字体。差异有三类：泰文等无空格脚本（UAX #14 的 SA 类）没有词级断点（KI-034）；行高公式；灰度对比度。
- **Unicode 17.0.0 官方测试**：GraphemeBreakTest 766/766、WordBreakTest 1944/1944。LineBreakTest 默认 19 196/19 338，142 条差异全是 CJ（日语小假名等）的 normal/strict 策略：libunibreak 默认按 normal 处理。语言标签加 `-strict` 后缀时 19 338/19 338（Claude 复验）。
- **性能**（Release）：36 段多脚本不缓存时 4.43 ms，75%–93% 花在 DirectWrite 的回退查询上；加上逐码位的回退缓存是 1.91 ms，再加整形缓存（Gallery 场景命中 98.4%）是 1.27 ms，在 Text §8 的 2 ms 目标内。冷启动光栅化 1224 个字形共 5.64 ms，单个字形的中位数 2.7 µs。
- **线程**：8 个线程共享不可变的 `hb_font_t`（`hb-ot`），各自用私有的 `hb_buffer_t`，排版 82 000 次，与单线程结果 0 差异；ASan 下也是 0 报告。Linux TSan 没有测。
- **HarfBuzz**：`hb-ot` 与 `hb-ft`（不提示）的 2543 个字形逐个一致；`hb-ot` 更快（快 18%），也更小（少 39 KiB）。自定义精简宏加 `/O1` 能把 HarfBuzz 从 1043 KiB 降到 643 KiB（保留 AAT）或 528 KiB（不要 AAT）。

## 补充决策（2026-12-04，依据 PoC-T1）
5. **HarfBuzz 只用内置的 OpenType 字体函数（`hb-ot`），不接 `hb-ft`**。整形因此不接触 FreeType 的对象，可以在工作线程上进行。
6. **HarfBuzz 精简配置**（T2-TEXT-01 实现，`third_party/CMakeLists.txt` 的 `lnv_harfbuzz`）：
   - 用自定义的 `HB_NO_*` 组合，不用 `HB_LEAN`、`HB_MINI`、`HB_TINY`：前两个会去掉可变字体与度量（`HB_LEAN`）或旧式 `kern` 与 macOS 的 AAT（`HB_MINI`），`HB_TINY` 会去掉线程锁。
   - 保留 VAR、MT、METRICS、LEGACY、DRAW。DRAW 要保留，因为 `HB_NO_DRAW` 会连带关掉 `hb-ot` 的 CFF 支持。
   - 只在非 Apple 平台定义 `HB_NO_AAT`。
   - 定义 `HB_NO_PAINT`（COLRv1 走 FreeType，PoC-T2 测得省 51.5 KiB）；不定义 `HB_NO_COLOR` 和 `HB_NO_BITMAP`，因为取 CBDT/sbix 的 PNG 要用 `hb_ot_color_glyph_reference_png`（2026-12-07 依据 PoC-T2 确定，在 T2-TEXT-02 实现）。
   - `/O1`（`-Os`）：T2-TEXT-01 先测整形耗时，比 `/O2` 慢不超过 10% 就采用。
7. **无空格的东南亚脚本**（SA 类：泰文、老挝文、高棉文、缅甸文，KI-034）：断行仍以 libunibreak 为主，Text 内部对 SA 段落再调用平台的分词：
   - Windows：DirectWrite `IDWriteTextAnalyzer::AnalyzeLineBreakpoints`，在 T2-TEXT-01 实现。
   - macOS/iOS：`CFStringTokenizer`；Android：NDK 的 ICU4C（API 31 起）。这两个在各自平台的文本任务里做。
   - Linux 没有这样的系统接口，先退回按字素簇折行，在 feature-matrix 登记为已知限制。以后如果要做，可考虑入库 ICU 的分词词典（Unicode 许可）加最长匹配，届时另写 ADR。
   - 不引入完整的 ICU。是否允许应用提供自己的分词器，由 T2-RFC-02 决定。
8. **日语 CJ 默认按 normal**（与 libunibreak 默认、CSS `line-break: normal` 一致）；strict 作为段落选项，由 T2-RFC-02 定义，实现上向 libunibreak 传 `-strict` 后缀。
9. **位置映射**：
   - HarfBuzz cluster level 0（`MONOTONE_GRAPHEMES`，默认值）。
   - 字素簇边界以 libunibreak 的 UAX #29 结果为准；HarfBuzz 的 cluster 只用来把字形映射回字节区间。
   - 连字内部的光标位置：优先用 `GDEF` 的 LigCaretList；没有时按字素簇数等分。测过的 10 种 Windows 系统字体都没有这张表。
10. **线程**：`LnvFontCollection` 是不可变快照，持有字体数据与不可变的 `hb_face_t`、`hb_font_t`；排版可以在工作线程进行，每个线程用自己的 `hb_buffer_t`。FreeType 的 `FT_Library` 与 `FT_Face` 不跨线程共享。对象类别与 API 由 T2-RFC-02 定。
11. **回退缓存是必需的**：
    - 键：（码位, 语言, 请求样式）。
    - Emoji ZWJ 序列和带变体选择符的码位按字素簇缓存，不拆成单个码位。
12. **行高**用字体自己的度量（`hhea`，或设置了 `USE_TYPO_METRICS` 时用 `OS/2`），不加人工下限；公式由 T2-RFC-02 定。
13. **字形混合的 gamma 校正**与可选的 stem darkening 放进 T2-R2D-03。

## PoC-T2 的结果（2026-12-07，`docs/poc/results/poc-t2.md`，PR #65）
Neon 在 Windows 11 上用系统自带的 COLRv1 字体 `seguiemj.ttf`（Version 1.70）对比了两种做法：
- 方案 A：FreeType 2.15.0 的绘制树接口，加上自己写的 CPU 合成器；
- 方案 B：DirectWrite 的 `IDWriteFactory8` 加 Direct2D 的 `DrawGlyphRunWithColorSupport`，画到软件 WIC 目标上。

Linux、macOS、Android 和 Direct2D 的 GPU 目标没有测。
- **字体审计**：64 883 个字形里有 3 487 个 COLRv1 字形，全部带 ClipBox。绘制树最深 8 层，单个字形最多 940 层，一个渐变最多 26 个停止点。FreeType 能解析全部节点。180 个 `COMPOSITE` 全是 `SRC_IN`；扇形渐变、`SKEW`、`REPEAT`/`REFLECT` 没有出现。
- **正确性**：51 个字形在 32/64/128 px 下逐像素对比，有效像素的平均误差是 5.8/3.2/1.2（满分 255）。差异有两个来源：
  - DirectWrite 小字号时做垂直网格对齐；
  - 透明停止点上，Direct2D 用直通 alpha 插值，方案 A 按 COLRv1 规范在预乘空间插值。报告给出了逐位一致的像素值作证据，所以这里方案 A 才是符合规范的一方。
- **性能**（Release，每字形中位数）：方案 A 在 32/64/128 px 下是 0.20/0.61/2.06 ms，方案 B 是 3.6–4.2 ms。常用字号下方案 A 快 6–18 倍。
- **平台**：Direct2D 的 COLRv1 只有 Windows 11 有，Windows 10 上会退回 COLRv0；Linux、Android 没有对应的接口。
- **体积与位图字体**：
  - HarfBuzz 定义 `HB_NO_PAINT` 省 51.5 KiB。
  - FreeType 解 CBDT/sbix 里的 PNG 需要 libpng 和 zlib；HarfBuzz 的 `hb_ot_color_glyph_reference_png` 可以直接取出 PNG 字节，不需要新库。

## 补充决策（2026-12-07，依据 PoC-T2）
14. **Text 可选依赖 Image**（04-modules；`tools/checks/modules.json` 在 T2-TEXT-02 里改）：
    - CBDT/CBLC 与 sbix 的 PNG 字节交给 Image 解码，合并发行版里只有一份 Wuffs。
    - 关闭 Image 时，位图彩色字形按"字体里没有这个字形"处理，走回退链；COLRv1/COLRv0 不受影响。
15. **彩色字形合成器的规则**（T2-TEXT-02 实现，公共接口由 RFC-0008 的彩色字形修订给出）：
    - 渐变在预乘 sRGB 空间插值，合成模式按 COLRv1 规范实现全部模式，包括 `seguiemj.ttf` 里没出现的扇形渐变、`SKEW`、`REPEAT`/`REFLECT`。
    - 临时像素缓冲由引擎持有并复用，不按层分配；绘制树深度、访问的节点数和位图尺寸都有上限，超出时返回错误，不画半个字形；`fuzz_font` 覆盖 COLR/CPAL 表。
    - 跨平台的 Golden 用现有容差比较，不追求逐位一致；合成器编译时关闭乘加合并（`-ffp-contract=off`），以减小 arm64 与 x86 的差异。
16. **不用平台的彩色文字渲染**（DirectWrite/Direct2D、Core Text）：
    - Windows 10 不支持 COLRv1，常用字号下慢 6–18 倍；
    - 每个平台要单独维护一套，结果也不一致，没法做跨平台 Golden。

## 修订
- 2026-12-04：Proposed → Accepted（依据 PoC-T1）；补充决策 5–13。彩色字形（决策 4）仍待 PoC-T2。
- 2026-12-05：留给 T2-RFC-02 的问题（决策 7 的自定义分词器、决策 8 的 strict 选项、决策 10 的对象类别、决策 12 的行高公式）已由 RFC-0008 回答。
- 2026-12-07：依据 PoC-T2 确定决策 4（彩色字形由 Text 自己光栅化），决策 6 里定义 `HB_NO_PAINT`；补充决策 14–16。
