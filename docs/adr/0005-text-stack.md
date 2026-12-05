# ADR-0005: 文本栈 FreeType + HarfBuzz + SheenBidi + libunibreak，系统 API 只用于字体发现与回退

- 状态：**Accepted**（2026-12-04，依据 PoC-T1，见文末；彩色字形的实现方式仍待 PoC-T2）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §14 要求完整的 Unicode 文本能力（整形、双向、回退、CJK、Emoji、IME），且不能把简单 UTF-8 绘制当作国际化。

## 决策
1. 光栅化：FreeType；整形：HarfBuzz；双向：SheenBidi（Apache-2.0）；断行/字素簇/断词：libunibreak（Zlib）；规范化：utf8proc（可选）。
2. 系统字体枚举与回退列表来自平台 API（DirectWrite / fontconfig / Core Text / Android）。
3. 不默认使用 ICU（体积）。
4. COLRv1 彩色字形的实现方式由 PoC-T2 决定。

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
   - COLOR 与 PAINT 等 PoC-T2 选定彩色字形方案后再决定关不关。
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

## 修订
- 2026-12-04：Proposed → Accepted（依据 PoC-T1）；补充决策 5–13。彩色字形（决策 4）仍待 PoC-T2。
- 2026-12-05：留给 T2-RFC-02 的问题（决策 7 的自定义分词器、决策 8 的 strict 选项、决策 10 的对象类别、决策 12 的行高公式）已由 RFC-0008 回答。
