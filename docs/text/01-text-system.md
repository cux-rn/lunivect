# Text 01 · 文本系统设计

> 状态：Phase 0 草案 · 2026-12-01 · 对应决策：ADR-0005（Proposed）
> 原则：**不允许把"能画出 UTF-8 字符串"描述为国际化支持**。本模块的完成标准是 §9 的多脚本测试集。

## 1. 处理管线

```
UTF-8 文本 + 属性跑段（字体族、字号、字重、样式、颜色、语言标签、OpenType 特性）
  │
  ├─① 段落切分（硬换行 U+000A/U+2029 等）
  ├─② 双向分析（SheenBidi，UAX #9）：段落基础方向、嵌入层级
  ├─③ 脚本分段（Unicode Script 属性，含 Common/Inherited 归并规则）
  ├─④ 字体选择与回退：按 (族, 风格, 语言, 脚本) 选择字体；逐字素簇检查覆盖，缺失时沿回退链查找
  ├─⑤ 整形（HarfBuzz）：每个 (方向, 脚本, 语言, 字体, 特性) 一致的跑段
  ├─⑥ 断行（libunibreak，UAX #14 断点）+ 宽度测量 → 行
  ├─⑦ 行内双向重排（UAX #9 L1–L2）
  └─⑧ 输出：行（基线、上升、下降、宽度）+ 定位字形跑段 + 字素簇映射表
```

## 2. 依赖选择（详见依赖矩阵）

| 功能 | 选择 | 拒绝的替代 | 理由 |
|---|---|---|---|
| 字体解析/光栅化 | FreeType 2.15 | stb_truetype；仅用平台光栅化 | 跨平台一致；支持可变字体、彩色字体格式、提示 |
| 整形 | HarfBuzz 15.2 | 平台整形器（DirectWrite/CoreText） | 跨平台结果一致；行业标准 |
| 双向 | SheenBidi 3.0（Apache-2.0） | FriBidi（LGPL）、ICU（体积） | 小、C 实现、许可宽松 |
| 断行/字素簇/断词 | libunibreak 8.0（Zlib） | ICU | 体积 |
| 规范化/大小写折叠 | utf8proc（可选） | ICU | 仅在搜索、比较时需要 |
| 系统字体发现与回退列表 | 平台 API：DirectWrite / fontconfig / Core Text / Android 字体配置（`AFontMatcher` API 29+） | 硬编码字体列表 | 跟随系统设置与已安装字体 |

## 3. 字体管理

- `LnvFontCollection`：系统字体 + 应用注册字体（文件或内存）。不可变快照，可在多个 Context 之间只读共享。
- 匹配：CSS 字体匹配算法的子集（族名 → 宽度 → 样式 → 字重最近邻）；可变字体按轴实例化（`wght`、`wdth`、`slnt`、`ital`、`opsz`）。
- **汉字统一（Han Unification）**：同一码位在简体中文、繁体中文、日文、韩文中字形不同。字体选择必须使用语言标签（`zh-Hans`、`zh-Hant`、`ja`、`ko`），默认取应用语言/系统语言。这是 CJK 正确性的关键，不是可选项。
- 回退链：`[用户指定族] → [按脚本+语言的系统回退] → [Emoji 字体] → [最终兜底字体]`；仍缺失时绘制 `.notdef`（豆腐块）并在调试模式下记录缺字报告。
- 字体加载为不可信输入：文件大小上限、表解析错误即拒绝、FreeType/HarfBuzz 持续更新、fuzz。

## 4. 光栅化与彩色字形

- 灰度抗锯齿，默认**无提示或轻提示**（高 DPI 下无提示，100% 缩放下轻提示，PoC 对比系统观感后定）。
- 亚像素定位：水平 1/4 像素量化（与 Render2D 图集键一致）。
- 彩色字形格式：

| 格式 | 常见字体 | 处理 |
|---|---|---|
| CBDT/CBLC、sbix（位图） | Noto Color Emoji（旧版）、Apple Color Emoji | FreeType 位图加载 → RGBA 图集，按需缩放 |
| COLR v0（分层纯色） | Segoe UI Emoji（旧版本） | 逐层光栅化合成 |
| **COLR v1**（渐变、变换、合成树） | Windows 11 新版 Segoe UI Emoji、Noto Color Emoji（新版） | FreeType 只提供绘制树遍历接口（`FT_Get_Color_Glyph_Paint` 等），**光栅化需要自己实现**：把绘制树翻译为 Render2D 的 CPU 光栅化或离屏 GPU 绘制。工作量显著，PoC-T2 评估"自实现 vs 在 Windows 上调用 DirectWrite 光栅化彩色字形"两种方案 |
| SVG-in-OpenType | 少数字体 | 1.0 不支持（显示单色回退），登记为已知限制 |

## 5. 段落排版 API（草案）

```c
typedef struct LnvTextStyle { LnvFontQuery font; float size_px; LnvColor8 color; LnvStr lang;
                              const LnvFontFeature *features; uint32_t feature_count; } LnvTextStyle;

LNV_API LnvResult lnv_text_layout_create(LnvTextEngine *eng, const LnvTextLayoutDesc *desc, LnvTextLayout *out);
/* desc: UTF-8 文本、样式跑段、最大宽度、对齐、方向（auto/LTR/RTL）、行高、换行模式（词/字符/不换行）、省略号 */
LNV_API void      lnv_text_layout_metrics(LnvTextLayout l, LnvTextMetrics *out);       /* 尺寸、行数 */
LNV_API LnvResult lnv_text_layout_hit_test(LnvTextLayout l, LnvVec2 point, LnvTextHit *out); /* → 字节偏移 + 前/后亲和 */
LNV_API LnvResult lnv_text_layout_caret(LnvTextLayout l, size_t byte_offset, LnvTextAffinity aff, LnvTextCaret *out);
/* bidi 边界处返回主/次两个光标位置 */
LNV_API uint32_t  lnv_text_layout_selection_rects(LnvTextLayout l, size_t start, size_t end, LnvRect *rects, uint32_t cap);
/* 双向文本中选择区域可能不连续，返回多个矩形 */
LNV_API size_t    lnv_text_next_grapheme(LnvStr text, size_t offset);  /* 光标移动、删除以字素簇为单位 */
LNV_API size_t    lnv_text_next_word(LnvStr text, size_t offset, LnvStr lang);
```

偏移量一律为 UTF-8 **字节偏移**，并保证落在字素簇边界上（API 会把非边界偏移调整到最近边界并在 Debug 中警告）。

## 6. 输入法组合文本

- 平台层产生 `TEXT_EDITING` 事件（预编辑字符串、各子句属性：输入中/已转换/目标子句、预编辑内光标）与 `TEXT_INPUT`（提交）。
- 文本控件把预编辑字符串**插入到排版中**显示（带平台风格下划线），而不是悬浮显示；排版后把光标矩形通过 `LnvUiHostServices.set_text_input_area` 报告给平台，让候选窗跟随。
- 预编辑期间不触发数据绑定提交、不进入撤销历史；提交时作为一次编辑事务。
- 测试矩阵：微软拼音、搜狗拼音、微软日语 IME、微软韩语 IME（Windows）；macOS 系统拼音/日语；Linux Fcitx5、IBus。

## 7. 简化文本配置（`LNV_TEXT_COMPLEX=OFF`，可选，Phase 4 后评估是否提供）

- 用途：游戏调试叠加层、极小体积嵌入场景。
- 行为：不链接 HarfBuzz/SheenBidi；字形映射使用 cmap 一对一 + `kern` 表；**不支持**复杂脚本、RTL、连字、组合字符正确定位。
- 诚实性要求：能力查询返回 `complex_shaping = false`；遇到需要复杂整形的脚本（阿拉伯文、天城文等）时 Debug 日志警告一次；文档明确标注"仅适用于拉丁/西里尔/希腊及不需整形的 CJK 显示"。
- 若维护两条路径的成本过高，则不提供此配置（ADR 决定）。

## 8. 缓存与性能

| 缓存 | 键 | 淘汰 |
|---|---|---|
| 整形结果 | (文本片段哈希, 字体实例, 字号, 特性, 方向, 脚本, 语言) | LRU，默认 4 MB |
| 段落排版 | (段落内容版本, 最大宽度, 样式版本) | 随控件生命周期 |
| 字形位图 | 见 Render2D §5 | 图集 LRU |
| 字体回退结果 | (码位, 语言, 请求样式) | LRU |

大文档（CodeEditor、TerminalView）：按行/段落增量排版，只排版可见区域 ± 缓冲；等宽字体快路径仍走整形（保证连字与组合字符正确），但按行缓存。

初步目标（PoC-T1 验证，**非实测**）：Gallery 典型页面首次排版 ≤ 2 ms；1 万行代码文件滚动时每帧新增排版 ≤ 0.5 ms。

## 9. 验收测试集（Phase 2 DoD 的一部分）

| 测试 | 内容 |
|---|---|
| 多脚本渲染 | 拉丁（含组合变音符）、西里尔、希腊、简中、繁中、日文（含假名混排）、韩文、阿拉伯文（连写、数字 LTR 嵌入）、希伯来文、天城文（复杂合字）、泰文（无空格断行）、Emoji（ZWJ 序列、肤色修饰、国旗） |
| 汉字统一 | 同一字符串在 `zh-Hans`/`ja` 下选择不同字体，Golden 比较 |
| 光标/选择 | 双向混排中左右移动、Shift 选择、双击选词、字素簇删除（Backspace 删除组合字符的行为按平台约定） |
| 断行 | UAX #14 测试数据（Unicode 官方 LineBreakTest）通过率记录；中文标点禁则 |
| 字素簇 | Unicode 官方 GraphemeBreakTest 全部通过 |
| IME | §6 矩阵手工 + 自动化（事件注入） |
| 缺字 | 回退链耗尽时绘制 `.notdef` 并产生缺字报告 |

## 10. 1.0 非目标

竖排文字（CJK 竖排）、自动断字（hyphenation）、Ruby 注音、完整 OpenType 数学排版、SVG-in-OT 彩色字形。均登记在功能矩阵中，状态为"未计划"。
