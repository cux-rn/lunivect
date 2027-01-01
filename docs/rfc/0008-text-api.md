# RFC-0008: Text 公共 API（字体、段落排版、命中测试与光标、光栅化，以及 Render2D 的字形绘制）

- 状态：Accepted（2026-12-05；彩色字形 2026-12-07 修订）
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；非作者的技术复核由实现者 Neon 在 T2-TEXT-01、T2-R2D-03 中完成，发现问题走修订
- 关联任务 / ADR：T2-RFC-02；T2-TEXT-01、T2-R2D-03、T2-POC-T2、T2-TEXT-02；Text 设计 `docs/text/01-text-system.md`；ADR-0005（含 2026-12-04 的补充决策 5–13）；PoC-T1 结果 `docs/poc/results/poc-t1.md`；RFC-0007（Render2D）

## 动机

T2-TEXT-01 要实现 Text 设计 §1 的管线 ①–⑧，需要先定下 `include/lunivect/text.h`。ADR-0005 的补充决策把以下几件事留给了本 RFC：
- 对象类别与线程规则（决策 10）；
- 行高公式（决策 12）；
- 日语 CJ strict 的选项（决策 8）；
- 是否允许应用提供自己的分词器（决策 7）。

RFC-0007 §八把 Render2D 画字形的公共函数留到这里，因为它们要用 Text 的类型。

## 范围

| 部分 | 任务 | 本 RFC |
|---|---|---|
| 引擎、字体集合、匹配与回退、段落排版、度量、命中测试、光标、选择、字素簇与单词导航、灰度光栅化、字形轮廓 | T2-TEXT-01 | 完整定义 |
| Render2D 画排版结果和字形跑段（`lunivect/render2d_text.h`） | T2-R2D-03 | 完整定义 |
| 彩色字形（CBDT/sbix、COLR v0/v1）与 Emoji 呈现方式 | T2-TEXT-02 | 完整定义（2026-12-07 修订，依据 PoC-T2 与 ADR-0005 决策 4、14–16） |
| 简化文本配置（`LNV_TEXT_COMPLEX=OFF`）、竖排、断字、Ruby | — | 不在 Phase 2（Text 设计 §7、§10） |

## 详细设计

### 一、对象类别与线程

| 对象 | 类别 | 创建与销毁 | 并发 |
|---|---|---|---|
| `LnvTextEngine` | 系统对象，不透明指针 | 属主线程 | 排版函数可在任意线程并发调用；光栅化只在属主线程 |
| `LnvFontCollection` | 不可变快照，引用计数（`retain`/`release`） | 创建在属主线程；`retain`/`release` 任意线程 | 只读，任意线程共享 |
| `LnvFontFace` | 集合拥有的不可变对象，`const` 指针 | 随集合释放 | 只读 |
| `LnvTextLayout` | 不可变的排版结果，不透明指针 | 任意线程创建和销毁 | 创建后只读，任意线程查询 |

依据 ADR-0005 决策 5、10 和 PoC-T1 §6：
- 整形只用 HarfBuzz 的 `hb-ot`，不接触 FreeType；字体数据、`hb_face_t`、`hb_font_t` 都不可变，可以共享；每个线程有自己的 `hb_buffer_t` 和 SheenBidi 对象（线程局部，用完复用）。
- 引擎的整形缓存和回退缓存在线程之间共享，内部加锁。这些锁不在实时音频路径上，AGENTS §2.9 不适用。
- FreeType 的 `FT_Library`、`FT_Face` 只在属主线程用，所以光栅化和取轮廓都限定在属主线程。Render2D 也在这个线程上画字。
- **Phase 2 的约束**：引擎与使用它画字的 Render2D 必须在同一个属主线程，并且属于同一个 `LnvContext`（§八）。

### 二、引擎与字体集合

```c
/* lunivect/text.h — needs Lunivect::Core only. */

typedef struct LnvTextEngine LnvTextEngine;
typedef struct LnvFontCollection LnvFontCollection;
typedef struct LnvFontFace LnvFontFace;

typedef struct LnvTextEngineDesc {
    uint32_t size;                   /* = sizeof(LnvTextEngineDesc) */
    const char *default_lang;        /* BCP-47; NULL = the system UI language */
    uint32_t shaping_cache_bytes;    /* 0 = 4 MiB (Text §8) */
    uint32_t fallback_cache_entries; /* 0 = 4096 (ADR-0005 decision 11) */
    uint32_t flags;                  /* LNV_TEXT_ENGINE_* */
} LnvTextEngineDesc;
#define LNV_TEXT_ENGINE_REPORT_MISSING 0x1u   /* log every code point no font covers (debugging) */

/**
 * Create a text engine: FreeType, the caches, and the default font collection (system fonts).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (no system font discovery on this
 *         platform and no fonts given later), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns it; destroy after every layout and collection made from it.
 * @thread owner thread of `ctx`
 */
LNV_API LnvResult lnv_text_engine_create(LnvContext *ctx, const LnvTextEngineDesc *desc, LnvTextEngine **out_engine);
LNV_API void lnv_text_engine_destroy(LnvTextEngine *engine);
/** The engine's collection of system fonts (borrowed; retain it to keep it past the engine call). @thread any */
LNV_API LnvFontCollection *lnv_text_engine_system_fonts(LnvTextEngine *engine);

typedef struct LnvFontSource {
    const char *path;                /* font file (TTF, OTF, TTC); or NULL with data */
    const void *data;                /* font data in memory, borrowed: valid until the collection is released */
    size_t data_size;
} LnvFontSource;

typedef struct LnvFontCollectionDesc {
    uint32_t size;                   /* = sizeof(LnvFontCollectionDesc) */
    const LnvFontSource *sources;    /* the application's fonts; searched before the system fonts */
    uint32_t source_count;
    uint32_t flags;                  /* LNV_FONT_COLLECTION_* */
} LnvFontCollectionDesc;
#define LNV_FONT_COLLECTION_NO_SYSTEM 0x1u   /* only `sources`: no system fonts, no system fallback */

#define LNV_TEXT_MAX_FONT_BYTES (256u << 20)   /* per font file or blob; untrusted input */

/**
 * Create an immutable font collection. Faces are parsed lazily on first use; a source that fails to
 * parse is rejected here when it is a file or blob given in `sources`, and skipped (logged) when it
 * is a system font.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO, LNV_ERR_INVALID_DATA (not a font, or a table
 *         FreeType or HarfBuzz rejects), LNV_ERR_LIMIT_EXCEEDED (above LNV_TEXT_MAX_FONT_BYTES),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Starts with one reference; release with lnv_font_collection_release.
 * @thread owner thread of the engine
 */
LNV_API LnvResult lnv_font_collection_create(LnvTextEngine *engine, const LnvFontCollectionDesc *desc,
                                             LnvFontCollection **out_collection);
LNV_API void lnv_font_collection_retain(LnvFontCollection *collection);    /* @thread any */
LNV_API void lnv_font_collection_release(LnvFontCollection *collection);   /* @thread any; accepts NULL */
```

**系统字体**：
- 发现与回退用平台 API（ADR-0005 决策 2）。T2-TEXT-01 做 Windows（DirectWrite）和 Linux（fontconfig）；macOS（Core Text）和 Android（`AFontMatcher`）在各自平台的文本任务里做，在那之前这两个平台只能用应用字体（`NO_SYSTEM` 或者没有系统回退），登记在 feature-matrix。
- 系统字体的集合是创建引擎时的快照。之后新装的字体，要重新创建引擎才能看到。

**字体文件是不可信输入**：
- 有大小上限；
- 表解析错误就拒绝；
- `fuzz_font` 覆盖加载、整形和光栅化。

### 三、字体查询与样式

```c
typedef uint32_t LnvFontStyle;
#define LNV_FONT_STYLE_NORMAL 0u
#define LNV_FONT_STYLE_ITALIC 1u
#define LNV_FONT_STYLE_OBLIQUE 2u

typedef struct LnvFontVariation { uint32_t tag; float value; } LnvFontVariation;   /* tag: LNV_FONT_TAG('w','g','h','t') */
typedef struct LnvFontFeature { uint32_t tag; uint32_t value; } LnvFontFeature;     /* OpenType feature, e.g. 'liga' = 0 */
#define LNV_FONT_TAG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct LnvFontQuery {
    const char *family;              /* CSS-style list: "Inter, \"Noto Sans\", sans-serif"; NULL = "system-ui" */
    uint16_t weight;                 /* 1..1000; 0 = 400 */
    LnvFontStyle style;
    float stretch;                   /* percent of normal width; 0 = 100 */
    const LnvFontVariation *variations;   /* explicit axes, applied after weight/stretch/style; copied */
    uint32_t variation_count;
} LnvFontQuery;

typedef uint32_t LnvTextDecorationLine;
#define LNV_TEXT_UNDERLINE 0x1u
#define LNV_TEXT_STRIKETHROUGH 0x2u
typedef uint32_t LnvTextDecorationStyle;
#define LNV_TEXT_DECORATION_SOLID 0u
#define LNV_TEXT_DECORATION_DOTTED 1u    /* input method composition */
#define LNV_TEXT_DECORATION_THICK 2u     /* input method target clause */

typedef struct LnvTextStyle {
    LnvFontQuery font;
    float size;                      /* font size in DIP, > 0 */
    LnvColor8 color;                 /* carried to the glyph runs; layout does not use it */
    const char *lang;                /* BCP-47 ("zh-Hans", "ja", "ar"); NULL = engine default; copied */
    const LnvFontFeature *features;  /* copied */
    uint32_t feature_count;
    float letter_spacing;            /* DIP after each grapheme cluster; not applied inside cursive joins */
    LnvTextDecorationLine decoration;
    LnvTextDecorationStyle decoration_style;
    LnvColor8 decoration_color;      /* alpha 0 = the text color */
} LnvTextStyle;
```

**匹配**：
- 用 CSS 字体匹配算法的子集（族名 → 宽度 → 样式 → 字重最近邻）。
- 通用族名对应系统默认：`system-ui`、`sans-serif`、`serif`、`monospace`、`emoji`。
- 可变字体按 `wght`、`wdth`、`slnt`、`ital` 自动取实例，`opsz` 按字号自动设置。
- 找不到匹配的字重或斜体时合成（合成粗体、合成倾斜），在字形跑段里标出。

**语言标签**：
- 决定汉字统一时选哪种字形（`zh-Hans`、`zh-Hant`、`ja`、`ko`），并传给 HarfBuzz 的 `locl`。
- 后缀 `-strict` 由 `LnvTextLineBreak` 控制，调用方不要自己加（见 §四）。

### 四、段落排版

```c
typedef struct LnvTextLayout LnvTextLayout;

typedef struct LnvTextStyleRun {
    size_t start, end;               /* byte range in the text; runs are sorted and cover the whole text */
    uint32_t style;                  /* index into LnvTextLayoutDesc::styles */
} LnvTextStyleRun;

typedef uint32_t LnvTextDirection;
#define LNV_TEXT_DIRECTION_AUTO 0u   /* per paragraph: first strong character (UAX #9 P2-P3); LTR if none */
#define LNV_TEXT_DIRECTION_LTR 1u
#define LNV_TEXT_DIRECTION_RTL 2u

typedef uint32_t LnvTextAlign;
#define LNV_TEXT_ALIGN_START 0u      /* left in LTR paragraphs, right in RTL */
#define LNV_TEXT_ALIGN_END 1u
#define LNV_TEXT_ALIGN_LEFT 2u
#define LNV_TEXT_ALIGN_RIGHT 3u
#define LNV_TEXT_ALIGN_CENTER 4u

typedef uint32_t LnvTextWrap;
#define LNV_TEXT_WRAP_WORD 0u        /* UAX #14 opportunities; a word wider than the line breaks at grapheme boundaries */
#define LNV_TEXT_WRAP_CHAR 1u        /* any grapheme boundary */
#define LNV_TEXT_WRAP_NONE 2u        /* only hard line breaks */

typedef uint32_t LnvTextLineBreak;
#define LNV_TEXT_LINE_BREAK_NORMAL 0u   /* CSS line-break: normal (ADR-0005 decision 8) */
#define LNV_TEXT_LINE_BREAK_STRICT 1u   /* Japanese small kana etc. may not start a line */

typedef uint32_t LnvTextOverflow;
#define LNV_TEXT_OVERFLOW_CLIP 0u
#define LNV_TEXT_OVERFLOW_ELLIPSIS 1u   /* "…" at the end of the last line kept */

#define LNV_TEXT_MAX_LAYOUT_BYTES (16u << 20)
#define LNV_TEXT_MAX_STYLES 65535u

typedef struct LnvTextLayoutDesc {
    uint32_t size;                   /* = sizeof(LnvTextLayoutDesc) */
    LnvFontCollection *fonts;        /* NULL = the engine's system fonts; retained by the layout */
    const char *text;                /* UTF-8; invalid sequences become U+FFFD; copied */
    size_t text_len;                 /* bytes; SIZE_MAX = NUL-terminated */
    const LnvTextStyle *styles;      /* 1..LNV_TEXT_MAX_STYLES; copied */
    uint32_t style_count;
    const LnvTextStyleRun *runs;     /* NULL = styles[0] for all text */
    uint32_t run_count;
    float max_width;                 /* DIP; 0 = unlimited */
    uint32_t max_lines;              /* 0 = unlimited */
    LnvTextDirection direction;
    LnvTextAlign align;
    LnvTextWrap wrap;
    LnvTextLineBreak line_break;
    LnvTextOverflow overflow;
    float line_height;               /* 0 = from the font metrics; > 0 = multiple of styles[0].size */
    uint32_t tab_size;               /* in spaces of styles[0]; 0 = 8 */
} LnvTextLayoutDesc;

/**
 * Lay out a text: paragraphs, bidi, script itemization, font selection and fallback, shaping, line
 * breaking, reordering (Text §1). The result is immutable.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (runs out of order or not covering the text, bad style
 *         index, size <= 0, NaN), LNV_ERR_LIMIT_EXCEEDED (LNV_TEXT_MAX_LAYOUT_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Destroy with lnv_text_layout_destroy (any thread), before the engine.
 * @thread any; concurrent calls on one engine are allowed
 */
LNV_API LnvResult lnv_text_layout_create(LnvTextEngine *engine, const LnvTextLayoutDesc *desc, LnvTextLayout **out_layout);
LNV_API void lnv_text_layout_destroy(LnvTextLayout *layout);
```

**语义**：
- **段落**：U+000A、U+000D U+000A、U+2029 等硬换行把文本分成段落。`AUTO` 方向时，每个段落各自按 UAX #9 确定基础方向。
- **回退**：
  - 回退链：样式里的族列表 → 按脚本加语言的系统回退 → Emoji 字体 → 最终兜底字体。
  - 逐字素簇检查覆盖；Emoji ZWJ 序列和带变体选择符的字符按整个字素簇查（ADR-0005 决策 11）。
  - 全部缺失时画 `.notdef`，计入 `LnvTextMetrics::missing_glyphs`。
  - 关闭 Image 模块时，只有位图彩色数据（CBDT/sbix）的字形算作不覆盖，继续往后找（ADR-0005 决策 14）。
- **Emoji 呈现方式**（UTS #51，2026-12-07 修订，T2-TEXT-02）：
  - 每个字素簇先判定呈现方式：
    - **Emoji 呈现**：满足下面任意一条：
      - 含 U+FE0F；
      - 含肤色修饰符 U+1F3FB–U+1F3FF；
      - 含键帽 U+20E3；
      - 是一对地区指示符（旗帜）；
      - 是带 `Extended_Pictographic` 的 ZWJ 序列；
      - 第一个码位的 `Emoji_Presentation=Yes`，并且后面没有 U+FE0E。
    - **文本呈现**：第一个码位后面紧跟 U+FE0E。
    - 其余为默认。
  - Emoji 呈现的字素簇先试有彩色数据的字体（`lnv_font_face_has_color`）：先找样式族列表里的，再找系统 Emoji 字体，然后才走普通回退链。
  - 文本呈现的字素簇，如果有不带彩色数据的字体能覆盖，就跳过彩色字体。
  - 默认呈现的字素簇按原来的回退链。
  - 回退缓存的键加上呈现方式。
  - 系统 Emoji 字体：
    - Windows：`Segoe UI Emoji`；
    - Linux：fontconfig 中 `color=true` 且语言为 `und-zsye` 的字体；
    - macOS（`Apple Color Emoji`）和 Android（`Noto Color Emoji`）随各自平台的文本任务。
  - `Emoji_Presentation` 的数据由 Unicode 17.0.0 的 `emoji/emoji-data.txt` 生成成码位区间表（生成脚本放在 `tools/`，生成的文件里记下数据文件的 SHA-256），与入库的 libunibreak 用同一个 Unicode 版本。负责人已于 2026-12-07 确认下载这个数据文件（AGENTS §3.7，DECISIONS.md 同日）。
- **SA 脚本**（泰文、老挝文、高棉文、缅甸文）：
  - Windows 上用 DirectWrite 分词补上词级断点（ADR-0005 决策 7）；Linux 退回按字素簇折行，这是已知限制。
  - **不提供**应用自定义分词器的接口：Phase 2 没有需求，以后真需要时另写修订。
- **只影响画的属性不切断整形**（2027-01-02 修订，KI-072）：相邻的两段样式只有颜色、装饰线（线的种类、样式、颜色、粗细、偏移）不同时，作为一段整形，输出时再按字簇分成颜色不同的 `LnvGlyphRun`，它们的字节范围相接，字形和位置与单色时逐个相同。字体查询、字号、字距、特性、语言不同才切断。一个字簇（连字、带附加符号的字母、合成表情）只有一种颜色，是它第一个字符的；装饰线仍按字符分段。
- **行高**（ADR-0005 决策 12，本 RFC 定下的公式）：
  - 每种字体的上升、下降、行距取自 `hhea`；字体设置了 `USE_TYPO_METRICS` 时改用 `OS/2` 的 typo 值，都按字号缩放。
  - `line_height = 0`：每行的上升 = 该行用到的字体的最大上升，下降 = 最大下降，行距 = 最大行距，行高 = 三者之和。不取整，不加人工下限；基线对齐到物理像素由绘制时完成。
  - `line_height > 0`：行高 = `line_height × styles[0].size`。多出或不足的部分按 CSS 的 half-leading 在上下平分；字形可以超出行框。
- **对齐和宽度**：`max_width = 0` 时，对齐以最宽的一行为准。
- **截断**：`max_lines` 截断时 `metrics.truncated = true`。`ELLIPSIS` 把省略号放在最后保留行的末尾（用该处的字体整形 U+2026，字体没有这个字形时用 "..."），必要时删去行尾的字素簇来腾出位置；没有截断时，`ELLIPSIS` 只作用于 `WRAP_NONE` 下超出 `max_width` 的单行。
- **单位**：排版在 DIP 中进行，与 DPI 无关。`hb-ot` 不做提示，字形推进与像素尺寸无关，所以同一个排版结果在任何缩放下都能用。光栅化按物理尺寸进行（§七）。

### 五、结果查询

```c
typedef struct LnvTextMetrics {
    float width;                     /* widest line advance, DIP */
    float height;                    /* sum of line heights */
    float first_baseline;            /* y of the first line's baseline */
    uint32_t line_count;
    uint32_t missing_glyphs;         /* .notdef glyphs drawn because no font covered the text */
    bool truncated;                  /* max_lines or max_width cut text off */
} LnvTextMetrics;

typedef struct LnvTextLine {
    size_t start, end;               /* byte range (end includes the trailing break, if any) */
    float x;                         /* left edge after alignment, DIP */
    float baseline;                  /* y */
    float ascent, descent, gap;      /* as used for this line */
    float width;                     /* advance width of the line */
    bool rtl;                        /* paragraph direction */
} LnvTextLine;

typedef struct LnvGlyphRun {
    const LnvFontFace *face;
    float size;                      /* DIP */
    uint32_t synthesis;              /* LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC */
    uint32_t style;                  /* index into the layout's styles */
    LnvColor8 color;
    uint8_t bidi_level;              /* odd = right to left */
    uint32_t line;
    uint32_t glyph_count;
    const uint32_t *glyphs;          /* glyph ids in visual order */
    const LnvVec2 *positions;        /* baseline origin of each glyph, DIP, relative to the layout origin */
    size_t text_start, text_end;     /* byte range of the run */
} LnvGlyphRun;
#define LNV_FONT_SYNTHETIC_BOLD 0x1u
#define LNV_FONT_SYNTHETIC_ITALIC 0x2u

typedef struct LnvTextDecorationRect {
    LnvRect rect;                    /* DIP, relative to the layout origin */
    LnvTextDecorationStyle style;
    LnvColor8 color;
} LnvTextDecorationRect;

LNV_API void lnv_text_layout_metrics(const LnvTextLayout *layout, LnvTextMetrics *out_metrics);
LNV_API bool lnv_text_layout_line(const LnvTextLayout *layout, uint32_t index, LnvTextLine *out_line);
LNV_API uint32_t lnv_text_layout_run_count(const LnvTextLayout *layout);
/* Pointers in *out_run stay valid while the layout lives. */
LNV_API bool lnv_text_layout_run(const LnvTextLayout *layout, uint32_t index, LnvGlyphRun *out_run);
LNV_API uint32_t lnv_text_layout_decoration_count(const LnvTextLayout *layout);
LNV_API bool lnv_text_layout_decoration(const LnvTextLayout *layout, uint32_t index, LnvTextDecorationRect *out_rect);
```

**装饰线**：位置和粗细来自字体（`post` 的下划线、`OS/2` 的删除线），同一行里相邻、样式相同的部分合并成一个矩形。`THICK` 是两倍粗细。画的时候由 Render2D 负责（§八）。

### 六、命中测试、光标、选择与导航

```c
typedef uint32_t LnvTextAffinity;
#define LNV_TEXT_AFFINITY_DOWNSTREAM 0u   /* the caret belongs to the character after the offset */
#define LNV_TEXT_AFFINITY_UPSTREAM 1u     /* ... to the character before it (end of a wrapped line, bidi edges) */

typedef struct LnvTextPosition { size_t offset; LnvTextAffinity affinity; } LnvTextPosition;

typedef struct LnvTextCaret {
    LnvRect primary;                 /* DIP, width 0: callers widen it */
    LnvRect secondary;               /* at a bidi boundary: where the other direction's text continues */
    bool has_secondary;
    uint32_t line;
} LnvTextCaret;

typedef uint32_t LnvTextMovement;
#define LNV_TEXT_MOVE_LEFT 0u            /* one grapheme cluster, visually */
#define LNV_TEXT_MOVE_RIGHT 1u
#define LNV_TEXT_MOVE_WORD_LEFT 2u       /* to the previous word start, visually */
#define LNV_TEXT_MOVE_WORD_RIGHT 3u
#define LNV_TEXT_MOVE_LINE_START 4u      /* visual start of the line */
#define LNV_TEXT_MOVE_LINE_END 5u
#define LNV_TEXT_MOVE_NEXT 6u            /* one grapheme cluster, logically (delete forward) */
#define LNV_TEXT_MOVE_PREV 7u            /* (backspace) */

/** Closest position to `point` (DIP, relative to the layout origin). @return true if inside a line's box. */
LNV_API bool lnv_text_layout_hit_test(const LnvTextLayout *layout, LnvVec2 point, LnvTextPosition *out_position);
LNV_API void lnv_text_layout_caret(const LnvTextLayout *layout, LnvTextPosition position, LnvTextCaret *out_caret);
/** Rectangles covering [start, end) (bidi selections may be disjoint). Writes up to `capacity`;
 *  returns the total count. */
LNV_API uint32_t lnv_text_layout_selection_rects(const LnvTextLayout *layout, size_t start, size_t end,
                                                 LnvRect *rects, uint32_t capacity);
LNV_API LnvTextPosition lnv_text_layout_move(const LnvTextLayout *layout, LnvTextPosition from, LnvTextMovement movement);

/* Boundaries of plain text (no layout needed). Offsets snap to the nearest boundary. @thread any */
LNV_API size_t lnv_text_next_grapheme(const char *text, size_t len, size_t offset);
LNV_API size_t lnv_text_prev_grapheme(const char *text, size_t len, size_t offset);
LNV_API size_t lnv_text_next_word(const char *text, size_t len, size_t offset, const char *lang);
LNV_API size_t lnv_text_prev_word(const char *text, size_t len, size_t offset, const char *lang);
```

**位置映射**（ADR-0005 决策 9）：
- 偏移一律是 UTF-8 字节偏移。不在字素簇边界上的偏移会调整到最近的边界，Debug 构建下警告一次。
- 字素簇边界以 libunibreak 的 UAX #29 结果为准；HarfBuzz 的 cluster（level 0）只用来把字形映射回字节区间。
- **连字内部的光标位置**：先用 `GDEF` 的 LigCaretList；字体没有这张表时，按字素簇数等分（PoC-T1 §7.3 的公式，RTL 从右往左数）。
- **双向边界**：在方向交界处，光标有主、次两个位置。`affinity` 决定哪个是主位置。`MOVE_LEFT`/`RIGHT` 按视觉方向移动，跨越方向边界时按 UAX #9 的视觉顺序走。
- **删除**：`MOVE_PREV` 是按字素簇退格。有些平台对组合字符的退格只删一个码位，这类平台约定由 UI 处理，Core 提供码位级的 UTF-8 解码。

**输入法组合文本**（Text §6）：
- UI 把预编辑字符串插进文本，给它一个带 `DOTTED` 下划线的样式（目标子句用 `THICK`）再排版，用 `lnv_text_layout_caret` 取光标矩形报告给平台。
- Text 不需要专门的组合 API。

### 七、光栅化与轮廓（属主线程）

```c
typedef struct LnvFontMetrics {      /* scaled to `size` */
    float ascent, descent, line_gap;
    float underline_position, underline_thickness;
    float strikeout_position, strikeout_thickness;
    float x_height, cap_height;
} LnvFontMetrics;

LNV_API void lnv_font_face_metrics(const LnvFontFace *face, float size, LnvFontMetrics *out_metrics);   /* @thread any */
/** Unique within the engine's LnvContext (all engines of the context) and never reused while the context
 *  lives; equal ids mean the same font data and instance (cache key). Allocated with lnv_context_next_id. */
LNV_API uint32_t lnv_font_face_id(const LnvFontFace *face);                                               /* @thread any */
LNV_API const char *lnv_font_face_family(const LnvFontFace *face);                                        /* @thread any */

typedef uint32_t LnvGlyphRasterMode;
#define LNV_GLYPH_RASTER_GRAY 0u     /* 8-bit coverage (A8) */
#define LNV_GLYPH_RASTER_COLOR 1u    /* the glyph's color data (COLRv1, else COLRv0, else CBDT/sbix) as premultiplied
                                        sRGB RGBA8; a glyph without color data comes out as with GRAY (format A8) */

typedef uint32_t LnvGlyphHinting;
#define LNV_GLYPH_HINTING_NONE 0u
#define LNV_GLYPH_HINTING_LIGHT 1u   /* vertical-only (FT_LOAD_TARGET_LIGHT); advances unchanged */

typedef struct LnvGlyphRasterDesc {
    float size_px;                   /* physical pixels */
    uint32_t subpixel_x;             /* 0..3: x offset in quarter pixels (Text §4, Render2D cache key) */
    uint32_t synthesis;              /* LNV_FONT_SYNTHETIC_* from the glyph run */
    LnvGlyphRasterMode mode;
    LnvGlyphHinting hinting;         /* part of the Render2D cache key */
    /* Added 2026-12-07 for COLOR (T2-TEXT-02); ignored by GRAY. Zero-initialize for the defaults. */
    LnvColor8 foreground;            /* COLR "current color": palette index 0xFFFF and foreground paints; straight alpha */
    uint32_t palette;                /* CPAL palette index; out of range means 0 */
} LnvGlyphRasterDesc;

typedef uint32_t LnvGlyphBitmapFormat;
#define LNV_GLYPH_BITMAP_A8 0u
#define LNV_GLYPH_BITMAP_RGBA8_PREMUL 1u    /* bytes R, G, B, A; sRGB encoded, premultiplied alpha */

#define LNV_GLYPH_BITMAP_USES_FOREGROUND 0x1u   /* the pixels depend on desc->foreground (cache key) */

typedef struct LnvGlyphBitmap {
    uint32_t width, height;          /* 0, 0 for blank glyphs (space) */
    int32_t left, top;               /* bitmap origin relative to the pen position, pixels, y up */
    uint32_t pitch;                  /* bytes per row */
    const uint8_t *pixels;           /* valid until the next rasterize call on this engine */
    LnvGlyphBitmapFormat format;     /* added 2026-12-07: always A8 for GRAY */
    uint32_t flags;                  /* added 2026-12-07: LNV_GLYPH_BITMAP_* */
} LnvGlyphBitmap;

/** True if the face has color glyph data this build can draw: COLR (v0 or v1) with CPAL, or CBDT/CBLC or sbix
 *  when Lunivect::Image is enabled. Computed when the face is created. @thread any */
LNV_API bool lnv_font_face_has_color(const LnvFontFace *face);

/* Limits for COLOR (fonts are untrusted input; ADR-0005 decision 15). Going over one fails the glyph with
 * LNV_ERR_LIMIT_EXCEEDED; nothing is half drawn. */
#define LNV_TEXT_MAX_COLOR_DEPTH 32u                  /* nested paints along one path of the paint graph */
#define LNV_TEXT_MAX_COLOR_PAINTS 65536u              /* paint records visited for one glyph */
#define LNV_TEXT_MAX_COLOR_STOPS 1024u                /* stops in one color line */
#define LNV_TEXT_MAX_COLOR_SCRATCH_BYTES (64u << 20)  /* compositor buffers for one glyph */
#define LNV_TEXT_MAX_BITMAP_STRIKE_PX 2048u           /* CBDT/sbix PNG width and height before scaling */

/**
 * Rasterize one glyph with FreeType. Render2D asks for LIGHT hinting when the content scale is below
 * 1.5 and NONE otherwise (Text §4; the threshold may be revised after T2-R2D-03 compares with the
 * system rendering). Hinting never changes the advances, so layouts stay valid at every scale.
 * `face` must belong to a collection of `engine` (otherwise LNV_ERR_INVALID_ARGUMENT, 2026-12-07).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (size_px above 512, or a COLOR limit),
 *         LNV_ERR_INVALID_DATA (malformed glyph or paint graph, paint cycle, PNG that does not decode).
 * @thread owner thread of the engine
 */
LNV_API LnvResult lnv_text_rasterize_glyph(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                           const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap);

/**
 * Outline of a glyph at `size` (DIP or pixels, the caller's choice), y down, origin at the pen
 * position, as path data (lunivect/core/path.h). The arrays are valid until the next call on this engine.
 * `face` must belong to a collection of `engine`, as for lnv_text_rasterize_glyph.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (bitmap-only glyph), LNV_ERR_INVALID_DATA.
 * @thread owner thread of the engine
 */
LNV_API LnvResult lnv_text_glyph_outline(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size,
                                         uint32_t synthesis, LnvPathData *out_path);
```

**字体面的归属**（2026-12-07 修订）：
- 字体面只能交给创建它的引擎光栅化。否则这个引擎的 FreeType 缓存会为别的引擎的字体数据建 `FT_Face`，而那个集合释放时只会让它自己引擎的缓存失效。
- `LnvFontFace` 在内部记下所属引擎；两个函数发现不一致时返回 `LNV_ERR_INVALID_ARGUMENT`。

**`COLOR` 模式**（2026-12-07 修订，T2-TEXT-02；做法见 ADR-0005 决策 4、14–16）：
- **数据来源的顺序**：COLRv1 的绘制树 → COLRv0 的图层 → CBDT/sbix 的 PNG → 都没有就按 `GRAY` 输出（格式 A8，照常使用请求的提示和亚像素）。
- **彩色结果**：
  - 忽略 `subpixel_x` 和 `hinting`。Render2D 请求彩色时传 0 和 `NONE`，所以不会因此多出缓存条目。
  - 合成斜体对 COLR 按整棵绘制树加一个斜切变换实现；合成粗体不作用于彩色结果。位图字形不做合成。
- **COLRv1 / COLRv0**：
  - 用 FreeType 遍历绘制树（`FT_Get_Color_Glyph_Paint`，带根变换），由 `src/text/` 里的合成器画出来。
  - 合成器的规则见 ADR-0005 决策 15：
    - 在预乘 sRGB 空间插值；
    - 实现 COLRv1 的全部合成模式，以及线性、径向、扇形渐变的 `PAD`/`REPEAT`/`REFLECT`；
    - 可变字体的 `Var` 节点按字体面的变体实例取值。
  - 字形的范围：
    - 有 ClipBox 时用 ClipBox；
    - 没有时，先遍历一遍，求出所有 `PaintGlyph` 轮廓变换后的包围盒的并集（受同样的上限约束），再向外取整到像素。
  - 颜色：
    - 调色板颜色是直通 alpha 的 sRGB，乘上绘制节点自己的 alpha；
    - 调色板索引 0xFFFF 用 `desc->foreground`。只要用到了前景色，结果就带 `LNV_GLYPH_BITMAP_USES_FOREGROUND`。
  - 安全：
    - `PaintColrGlyph` 重新进入当前路径上已经在画的字形，就是环，返回 `LNV_ERR_INVALID_DATA`；
    - 深度、访问的节点数、停止点数和临时缓冲字节数超过上面的上限时，返回 `LNV_ERR_LIMIT_EXCEEDED`；
    - 临时缓冲由引擎持有并复用：同样大小或更小的字形，第二次起不再分配内存；
    - 合成器的源文件在 GCC/Clang 上用 `-ffp-contract=off` 编译，MSVC 保持 `/fp:precise` 不开 `/fp:contract`。
- **CBDT/sbix**：
  - 选 ppem 不小于 `size_px` 的最小档位，没有就选最大档。
  - 用共享 `hb_font` 的子字体设置 ppem（`hb_font_create_sub_font`，在属主线程上）。不能改共享的 `hb_font`：其他线程正在用它排版。
  - 用 `hb_ot_color_glyph_reference_png` 取出 PNG 字节，交给 Image 解码：
    - 用 RFC-0004 的 `desc->limits` 把宽高限制在 `LNV_TEXT_MAX_BITMAP_STRIKE_PX` 以内；
    - 用 `desc->alpha` 直接要预乘输出。
    - 只解 PNG（2026-12-31，`lnv_image_decode_png_`）：只画文字的程序不带 JPEG 解码器。`CBDT` 的 17、18、19 三种按规范都是 PNG；`sbix` 的规范还允许 `jpg ` 和 `tiff`，HarfBuzz 只交出 `png `，所以那两种一直没有颜色，画的是字体里的轮廓（KI-2286 以前是空白）。标成 PNG 而其实是 JPEG 的，以前解得开，现在是 `LNV_ERR_INVALID_DATA`，Render2D 同样改画轮廓。
  - 再缩放到 `size_px`：缩小用面积平均，放大用双线性，都在预乘空间做。
  - `left`/`top` 取自子字体上 `hb_font_get_glyph_extents` 的结果，按同样的比例缩放。
- **尺寸**：与 `GRAY` 一样，最大 512 px（`LNV_TEXT_MAX_RASTER_PX`）。更大的字形由调用方按 512 px 光栅化后自己放大（Render2D 的做法见 §八）。
- **性能目标**（Release、参考机，PoC-T2 的数据加上余量）：每个 COLRv1 字形在 32 px 下不超过 0.3 ms，128 px 下不超过 2.5 ms。T2-TEXT-02 的基准报告要记录这两项。

### 八、Render2D 画文字（`lunivect/render2d_text.h`，T2-R2D-03）

只有 Render2D 和 Text 两个模块都打开时才编译。Text 本身不依赖 Render2D，也不依赖 GPU（04-modules）。

```c
/* Draw every glyph run and decoration of the layout at `origin` (DIP, current transform). */
LNV_API void lnv_canvas_draw_text_layout(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin);
/* Draw one run (custom text effects, games). `engine` rasterizes the glyphs. */
LNV_API void lnv_canvas_draw_glyph_run(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run, LnvVec2 origin);
```

Render2D 需要从排版结果找到引擎，还要确认引擎和自己属于同一个 Context。为此 `text.h` 增加两个查询（2026-12-07 修订）：

```c
/* lunivect/text.h */
/** The engine that created `layout` (borrowed; valid until the engine is destroyed). NULL for NULL. */
LNV_API LnvTextEngine *lnv_text_layout_engine(const LnvTextLayout *layout);   /* @thread any */
/** The context the engine was created with (borrowed). NULL for NULL. */
LNV_API LnvContext *lnv_text_engine_context(const LnvTextEngine *engine);     /* @thread any */
```

- **引擎与 Context**：引擎的 Context 与 Render2D 的 Context 不同时，两个画字函数都在画布上记录 `LNV_ERR_INVALID_ARGUMENT`，什么也不画。这个检查在 Release 里也做，只比较一个指针。
- **字体面 ID**：同一个 Context 里的所有引擎共用一个编号来源（Core 的 `lnv_context_next_id`），所以多个引擎可以共用一个 Render2D 的字形缓存。字体面销毁后，它的编号不会再分配给别的字体面；缓存里的旧条目按 LRU 淘汰。

- **颜色**：用跑段自己的颜色。Phase 2 不支持用 `LnvPaint` 给文字上渐变。
- **位置换算**：字形的物理位置 = (origin + 位置) × `content_scale`。x 量化到 1/4 像素做缓存键（RFC-0007 §八）；当前变换只有平移和正缩放时，基线 y 取整到物理像素。
- **提示方式**：内容缩放小于 1.5 时请求 `LIGHT`，否则 `NONE`；提示方式也是缓存键的一部分。
- **旋转或斜切**：字形按位图变换后采样，不重新光栅化（Phase 2 的已知限制）。
- **大字号**：物理字号大于 96 像素的字形用 `lnv_text_glyph_outline` 取轮廓，走路径填充，不进图集（需要 T2-R2D-02 的路径）。
  - 路径的三角化目前每帧重做。R2D-03 的基准报告要记录一行 128 px 文字的 CPU 耗时；单帧超过 0.5 ms 时，按字形缓存键缓存三角化结果。只在当前变换是平移加正缩放时复用，复用时加上平移量。
  - 彩色字形（T2-TEXT-02）不走路径，任何字号都是位图。
- **装饰线**：按 `LnvTextDecorationRect` 画。`DOTTED` 由一串小方块组成。
- **字形缓存**：按 `lnv_font_face_id` 区分字体面，引擎可以有多个。
- **文本对比度**：gamma 和对比度增强在这里实现（ADR-0005 决策 13）。默认值由 R2D-03 对比系统渲染截图后确定，写进 R2D-03 的结论。

**彩色字形**（2026-12-07 修订，T2-TEXT-02）：
- **请求方式**：字体面 `lnv_font_face_has_color` 为真时，请求 `COLOR`，并传 `subpixel_x = 0`、`NONE`、`palette = 0`、`foreground = 跑段颜色`。缓存键里的渲染模式是 `COLOR`。
- **存放**：
  - 结果是 A8：进 A8 页，像普通灰度字形一样画，包括文本对比度曲线；
  - 结果是 RGBA8：进 RGBA8 页。
  - RGBA8 页的按页 LRU 和字形页上限与 A8 相同（T2-R2D-03 审查的第 2 项）：不能让用户的 RGBA8 图片分配不到空间。
- **前景色**：
  - 结果带 `USES_FOREGROUND` 时，缓存键加上跑段颜色。
  - 查找分两步：不带颜色的键只记"这个字形用前景色"，不存像素；再用带颜色的键取像素。
  - 这样不用前景色的字形（绝大多数 Emoji）不会因为文字颜色不同而重复光栅化。
- **画法**：
  - RGBA8 结果按预乘图片画，乘上跑段颜色的 alpha 和画布不透明度。跑段颜色的 RGB 不染色。
  - 不走文本对比度曲线。
- **位置**：x 取整到物理像素（彩色结果的亚像素固定为 0）；基线 y 与灰度字形相同。
- **尺寸**：
  - 彩色字形不走路径，任何字号都是位图。
  - 物理字号超过 512 px 时按 512 px 光栅化，画的时候按 `size_px / 512` 放大，双线性采样。
  - 只有位图的灰度字形从大字号路径退回图集时，也按同样的比例放大（R2D-03 审查的遗留项）。
- **统计**：彩色字形和灰度字形一样计入 `glyph_cache_hits`/`glyph_cache_misses`。

**单个字形失败时**（2026-12-07 修订，灰度和彩色都适用，T2-TEXT-02 实现）：字体是不可信输入，一个坏字形不能让整帧画不出来。
- `COLOR` 返回 `LNV_ERR_INVALID_DATA` 或 `LNV_ERR_LIMIT_EXCEEDED`：改用 `GRAY` 再试一次，结果存在 `COLOR` 的键下，以后不再每帧重试。
- `GRAY` 返回 `LNV_ERR_INVALID_DATA`（大字号取轮廓时也一样）：
  - 这个字形不画，存一个空白条目；
  - 每个字体面只记一次警告日志；
  - 不让画布进入错误状态。
- 其他错误照旧记录在画布上：`OUT_OF_MEMORY`、`WRONG_THREAD`、`INVALID_ARGUMENT`，以及超过 512 px 的 `LIMIT_EXCEEDED`。

## 兼容性

- **新模块**：`Lunivect::Text`，依赖 Core 和入库的四个文本库，`LNV_ENABLE_TEXT` 控制编译。合并发行版的配置档按 04-modules 的组合加入它。
- **新头文件**：`render2d_text.h` 在两个模块都打开时安装。
- **依赖 RFC-0007**：使用 Core 的 `core/path.h`，由 RFC-0007 引入。
- **Core 增加一个给模块用的函数**（2026-12-07 修订，`core/context.h`，与 `lnv_context_object_created` 放在一起）：

  ```c
  /** Next id from a per-context atomic counter: non-zero, unique within `ctx`, never reused.
   *  Returns 0 when the 32-bit range is exhausted (callers report LNV_ERR_LIMIT_EXCEEDED). @thread any-thread */
  LNV_API uint32_t lnv_context_next_id(LnvContext *ctx);
  ```

  计数器放在 Context 上，不用进程级的全局计数（ADR-0007 决策 1）。
- **彩色字形的接口变化**（2026-12-07 修订）：
  - `LnvGlyphRasterDesc` 末尾加 `foreground`、`palette`；`LnvGlyphBitmap` 末尾加 `format`、`flags`。这两个结构没有 `size` 字段，现在是 experimental，所以直接追加；调用方要把 `LnvGlyphRasterDesc` 清零后再填。
  - 新增 `lnv_font_face_has_color` 和五个上限常量。
- **Text 可选依赖 Image**（ADR-0005 决策 14）：
  - `tools/checks/modules.json` 加上可选边 text → image；
  - `LNV_ENABLE_IMAGE=OFF` 时，Text 编译时不带位图彩色字形；
  - 合并发行版的配置档按 04-modules 的组合处理。
- **HarfBuzz 配置**：定义 `HB_NO_PAINT`，保留 COLOR 和 BITMAP（ADR-0005 决策 6）。
- **稳定性**：所有声明标 `@stability experimental`。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 排版只能在属主线程 | ADR-0005 决策 10 已经根据 PoC-T1 的 8 线程实测决定允许并发排版；UI 以后要在工作线程上测量文本 |
| 每个线程一个引擎 | 缓存不能共享（PoC-T1 里回退缓存是最大的收益），内存也翻倍 |
| 字形跑段带 `LnvPaint`（文字渐变） | Text 不能依赖 Render2D 的类型；有需求时再在 `render2d_text.h` 加一个带 paint 的函数 |
| 专门的输入法组合 API | 组合文本本质上就是带特殊下划线的样式，排版和光标查询现有接口都能做 |
| 应用自定义分词器的回调 | Phase 2 没有使用者；回调又会让排版的并发更复杂（回调要能在任意线程调用） |
| 偏移用 UTF-16 或码位 | Lunivect 全程 UTF-8（API 约定 §2.2）；字节偏移查找最快，也不需要转换 |

## 测试计划

- **T2-TEXT-01**：按任务书，即 Text §9 中除输入法和彩色 Emoji 以外的项：
  - Unicode 官方测试：GraphemeBreakTest 全部通过；LineBreakTest 的通过率写进报告（normal 与 strict 两种）；
  - 汉字统一：同一字符串在 `zh-Hans`、`ja` 下选到不同的字体（比较字体面的 id，以及 R2D-03 之后的 Golden）；
  - 双向光标与选择：左右移动、选择区域、主次光标；
  - 回退链耗尽：画 `.notdef`，`missing_glyphs` 计数；
  - 行高公式：用几种已知度量的字体验证；
  - 并发排版：Linux TSan 下多线程创建排版，与单线程结果逐字形一致；
  - `fuzz_font`，加上排版输入（随机 UTF-8、随机样式跑段）的 fuzz。
- **T2-R2D-03**：
  - Text §9 多脚本页面的 Golden（WARP、lavapipe、Metal）；
  - 图集淘汰的压力测试；
  - 大字号走路径；
  - 与系统文本渲染并排对比的报告（Text §12、02-renderer2d §12）。
- **T2-TEXT-02**（彩色字形，2026-12-07 修订）：
  - **测试字体**：在测试代码里生成，像 `tests/unit/test_synth_font.h` 那样，不入库第三方字体：
    - COLRv1：覆盖全部绘制节点，包括纯色、三种渐变配三种延伸方式、平移/缩放/旋转/斜切（含绕中心）、全部合成模式、`ColrLayers`、`ColrGlyph` 复用、两个变体实例下的 `Var` 节点、前景色 0xFFFF；
    - COLRv0；
    - CBDT 和 sbix，其中的 PNG 也在测试里生成（deflate 的存储块即可）；
    - 环、深度炸弹、节点数炸弹，分别期望 `INVALID_DATA` 和 `LIMIT_EXCEEDED`。
  - **合成器**：与测试里独立写的双精度参考实现比较，在容差内。
  - **Golden**：彩色文字页面（用上面的测试字体），四个 DPI，WARP、lavapipe、Metal 三个后端，按现有容差比较。
  - **Windows 系统字体**（不做 Golden，系统字体的版本会变）：`seguiemj.ttf` 存在时，PoC-T2 的 51 个字形都能光栅化成功；它的耗时写进基准报告。
  - **`fuzz_font`**：对前若干个字形用 `COLOR` 在三个字号下光栅化，种子包括上面的测试字体。
  - **Emoji 呈现方式**：VS15/VS16、ZWJ 家庭、旗帜、键帽、肤色，分别检查选中的是彩色字体还是文本字体。
  - **Render2D**：
    - `USES_FOREGROUND`：两种颜色产生两个条目，不用前景色的字形只有一个条目；
    - 跑段颜色的 alpha 作用于彩色字形；
    - 超过 512 px 时放大画；
    - RGBA8 字形页的上限与淘汰；
    - 坏字形不让画布出错，其余文字照常画出。

## 未决问题

- **深色背景的调色板**：CPAL v1 标记了适合深色背景的调色板。Render2D 目前总用调色板 0，按主题选择留给 UI 的主题系统（Phase 3 按需）。
- **macOS 和 Android 的系统字体**：随各自平台的文本任务。
- **轻提示与不提示的阈值**（暂定内容缩放 1.5）：R2D-03 对比后可能修订。
- **字形缓存的跨线程预光栅化**：Phase 3 按需。

## 修订

- 2026-12-07：为 T2-R2D-03 增加 `lnv_text_layout_engine`、`lnv_text_engine_context` 与 Core 的 `lnv_context_next_id`。`lnv_font_face_id` 改为在 Context 内唯一；引擎与 Render2D 的 Context 不同时，画字函数记录错误；补充大字形三角化缓存的条件。起因是 Neon 在 R2D-03 开工前的提问（PR #65 的 HANDOFF）。彩色字形的光栅化模式另行修订。
- 2026-12-07（彩色字形）：依据 PoC-T2 与 ADR-0005 决策 4、14–16，定义 `COLOR` 光栅化模式、位图格式与标志、`lnv_font_face_has_color`、彩色字形上限、Emoji 呈现方式的字体选择、Render2D 画彩色字形的规则，以及单个字形失败时不让整帧失败。另外要求字体面只交给创建它的引擎光栅化（来自 PR #67 的审查）。
