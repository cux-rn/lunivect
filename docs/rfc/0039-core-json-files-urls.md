# RFC-0039 · Core 基础：JSON、目录与文件信息、路径、URL 与文件类型

- **状态**：Draft（2026-12-24，Claude 起草，待首席架构师定案）
- **任务**：`T5-PAR-01`（目录与文件信息）、`T5-PAR-03`（JSON）、`T5-PAR-04`（URL 与 MIME）；§5.3 取走 `T5-REF-12` 里的自然数字排序
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/06-core.md` §7、`07-memory-and-lifetime.md`、`08-threading.md`、`docs/security/01-threat-model.md`、`RFC-0021`、`RFC-0028` §7（设置存储）、`RFC-0035`（文件监视）、`docs/decisions/2026-12-23-base-only-scope.md`

标着“实测”的是 2026-12-24 用小程序测出来的：Windows 11（10.0.26300，NTFS），以及 WSL 里的 Ubuntu 24.04（内核 6.18，ext4）。标着“没有核实”的只是推断，实现那一步要先写测试。

---

## 1. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| JSON | `src/core/core_json_internal.{h,c}`：解析成树，写字符串和数字。设置存储、快捷键表、停靠布局和 `lnvl-ls` 在用 | 没有公开；大于 `INT64_MAX` 的整数悄悄变成 `double`；`-0` 丢了符号；出错不知道在哪一行；写的时候逗号和括号靠手拼；查重复键要比较 n² 次；每个数组元素占 48 字节 |
| 读文件 | `LnvFileSystem`、`lnv_fs_read_all`、`lnv_fs_view_open` | Windows 上打不开 260 个字符以上的路径（见下） |
| 写文件 | 设置存储内部有“写临时文件 → 落盘 → 改名替换” | 没有公开。应用只能用 `fopen`，而它在 Windows 上不认 UTF-8 路径 |
| 目录、文件信息、改名、删除、复制 | 没有；`fs.h` 让应用自己调系统接口 | 全部 |
| 常用文件夹 | 只有 `lnv_platform_android_app_data_dir` | 桌面系统 |
| 路径字符串 | `lnv_path_normalize`：只收不可信的相对路径，用于资源名 | 本地路径的拼接、取文件名等 |
| URL | `drag_out.c` 会把路径编码成 `file:`；`image_fetch_file.c` 只去掉 `file://`，不解码 `%20` | 解析、解码、相对引用 |
| 文件类型 | 图片和媒体模块各自认自己能解码的格式 | 应用拿到一个文件时先问“这是什么” |

**长路径**：`fs.c`、`settings.c`、`pak.c`、`app.c` 都把路径原样交给系统。实测 335 个字符的文件夹里的文件，不加 `\\?\` 前缀时 `CreateFileW` 返回错误 3，即使系统已经打开了 `LongPathsEnabled`：程序自己的清单里还要有 `longPathAware`（[Microsoft](https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation)），框架替应用保证不了。`RFC-0035` §4 写的“长路径遵循 `fs.c` 的 `\\?\` 约定”在 `fs.c` 里并不存在，只有 `fs_watch_win32.c` 自己有一份。所以现在文件监视能报告的文件，`lnv_fs_read_all` 可能打不开。§4.2 用一个共用的转换函数解决。

## 2. 总则

### 2.1 放在哪里

| 头文件 | 模块 | 源文件 | 内容 |
|---|---|---|---|
| `lunivect/core/json.h` | Core | `json_read.c`、`json_write.c` | §3 |
| `lunivect/core/files.h` | Core | `files.c`、`file_write.c`、`file_copy.c`、`file_tree.c`，内部 `os_path.c` | §4 |
| `lunivect/core/file_path.h` | Core | `file_path.c` | §5.1、§5.2 |
| `lunivect/core/text.h`（加一个函数） | Core | `text_natural.c` | §5.3 |
| `lunivect/core/url.h` | Core | `url.c` | §6 |
| `lunivect/core/mime.h` | Core | `mime.c` | §7 |
| `lunivect/folders.h` | Platform | `folders.c`、`trash_*.c` | §8 |

- 不加第三方依赖，不加模块依赖边。Core 在 Windows 上仍然只用 `kernel32`，删除整个文件夹时加 `ntdll`。
- 常用文件夹和回收站放在 Platform：它们在 Windows 上要 `shell32`、`ole32`，在 Android 上要应用的私有目录。理由和 `RFC-0035` 把文件监视放在 Platform 相同。
- `lnv_path_*` 已经用在矢量路径上，路径字符串的函数因此叫 `lnv_file_path_*`。

### 2.2 共同规则

- 全部 `@stability experimental`。`core.h` 包含这些 Core 头文件。
- 不要 `LnvContext`：这些都是没有共享状态的函数，命令行工具和工作线程也要用。错误只靠返回值，JSON 另有出错位置。
- 会碰磁盘的函数一律阻塞，可以在任何线程调用。界面里请放到工作线程（`lnv_job_*`）；可以取消的异步读写是 `T5-REF-02` 的事。
- 字符串输入是 UTF-8。路径用 `const char *`（要交给系统，必须以 NUL 结尾）；只做字符串计算的函数用 `LnvStr`。
- 结果长度不定的函数写进 `LnvStrBuf *out`：**替换**原内容，失败时清空。输入不能是 `out` 的一部分。例外写在各函数的注释里。
- 失败时输出参数置零。
- 标志位里有不认识的位，或这个函数不用的位，返回 `LNV_ERR_INVALID_ARGUMENT`。

## 3. JSON

### 3.1 读

解析一次得到一棵只读的树，之后任意线程同时读都不用加锁。

```c
typedef struct LnvJsonDoc LnvJsonDoc;       /* a parsed document; never changes */
typedef struct LnvJsonValue LnvJsonValue;   /* a value inside a document; lives as long as the document */

typedef uint32_t LnvJsonType;
#define LNV_JSON_NONE    0u   /* there is no value (NULL was passed) */
#define LNV_JSON_NULL    1u
#define LNV_JSON_BOOL    2u
#define LNV_JSON_INTEGER 3u   /* written without fraction and exponent, and int64_t or uint64_t holds it */
#define LNV_JSON_DOUBLE  4u   /* every other number */
#define LNV_JSON_STRING  5u
#define LNV_JSON_ARRAY   6u
#define LNV_JSON_OBJECT  7u

typedef uint32_t LnvJsonParseFlags;
#define LNV_JSON_ALLOW_COMMENTS        0x1u   /* line comments and block comments, as in C */
#define LNV_JSON_ALLOW_TRAILING_COMMAS 0x2u   /* one comma after the last item of an array or object */
#define LNV_JSON_REJECT_DUPLICATE_KEYS 0x4u   /* the same key twice in one object is an error */

#define LNV_JSON_DEFAULT_MAX_BYTES  (16u * 1024u * 1024u)
#define LNV_JSON_DEFAULT_MAX_DEPTH  64u
#define LNV_JSON_DEFAULT_MAX_VALUES (1024u * 1024u)
/* What the fields of LnvJsonParseDesc may be raised to. */
#define LNV_JSON_LIMIT_BYTES  (1024u * 1024u * 1024u)
#define LNV_JSON_LIMIT_DEPTH  1024u
#define LNV_JSON_LIMIT_VALUES (64u * 1024u * 1024u)

typedef struct LnvJsonParseDesc {
    uint32_t size;             /* = sizeof(LnvJsonParseDesc) */
    LnvJsonParseFlags flags;
    size_t max_bytes;          /* 0 = LNV_JSON_DEFAULT_MAX_BYTES */
    uint32_t max_depth;        /* 0 = LNV_JSON_DEFAULT_MAX_DEPTH; [[1]] has depth 2 */
    uint32_t max_values;       /* 0 = LNV_JSON_DEFAULT_MAX_VALUES; every value and every key counts as one */
} LnvJsonParseDesc;

/** @thread any-thread @ownership None. @return Defaults: strict JSON, default limits. */
LNV_INLINE LnvJsonParseDesc lnv_json_parse_desc_default(void);

typedef struct LnvJsonError {
    uint32_t line, column;     /* from 1; the column counts code points. 0 when the error has no place */
    size_t offset;             /* bytes from the start of the text */
    const char *message;       /* English, static storage; "" when there is no error */
} LnvJsonError;

/**
 * Parse a complete JSON text (RFC 8259) into a document. A UTF-8 byte order mark at the start is skipped.
 * Makes one allocation, whose size is known before it is made: at most 64 + 16 * (values + keys) + len bytes.
 * Does not recurse: a deep document cannot overflow the stack.
 * Rejected besides wrong syntax: invalid UTF-8, a \u escape that is half of a surrogate pair, control characters
 * inside strings.
 * @thread any-thread
 * @param allocator  NULL = default allocator. Must outlive the document.
 * @param text       Not kept after the call; need not end with NUL.
 * @param desc       NULL = defaults.
 * @param out_doc    Receives the document; NULL on failure.
 * @param out_error  Optional; where and why it failed.
 * @return LNV_OK, LNV_ERR_PARSE (not valid JSON), LNV_ERR_INVALID_DATA (duplicate key, with
 *         LNV_JSON_REJECT_DUPLICATE_KEYS), LNV_ERR_LIMIT_EXCEEDED (a limit of `desc`; or a number outside the range of
 *         double or longer than 127 characters), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns *out_doc; release it with lnv_json_doc_destroy.
 * @since 0.1  @stability experimental
 */
LNV_API LnvResult lnv_json_parse(const LnvAllocator *allocator, const char *text, size_t len,
                                 const LnvJsonParseDesc *desc, LnvJsonDoc **out_doc, LnvJsonError *out_error);

/** Destroy a document and all its values. Accepts NULL. @thread any-thread (no other call may be using it) @ownership Consumes `doc`. @return None. */
LNV_API void lnv_json_doc_destroy(LnvJsonDoc *doc);

/** @thread any-thread @ownership Borrowed from `doc`. @return The outermost value; NULL for NULL. */
LNV_API const LnvJsonValue *lnv_json_root(const LnvJsonDoc *doc);

/** @thread any-thread @ownership Borrows `value`. @return The type; LNV_JSON_NONE for NULL. */
LNV_API LnvJsonType lnv_json_type(const LnvJsonValue *value);

/** @thread any-thread @ownership Borrows `value`. @return Items of an array or members of an object; 0 for anything else and for NULL. */
LNV_API uint32_t lnv_json_count(const LnvJsonValue *value);

/** Item `index` of an array, or the value of member `index` of an object, in the order of the text. Constant time. @thread any-thread @ownership Borrowed from the document. @return NULL if there is none. */
LNV_API const LnvJsonValue *lnv_json_at(const LnvJsonValue *value, uint32_t index);

/** Key of member `index` of an object, NUL-terminated. Constant time. @thread any-thread @ownership Borrowed from the document. @return An empty view if there is none. */
LNV_API LnvStr lnv_json_key_at(const LnvJsonValue *object, uint32_t index);

/**
 * Value of a member of an object. If a key occurs more than once, the last one counts (as in JavaScript).
 * Compares with every key: to look up many keys in a large object, go through it once with lnv_json_at.
 * @thread any-thread
 * @ownership Borrows `key`; the result is borrowed from the document.
 * @return NULL if there is no such key, or `object` is NULL or not an object.
 * @stability experimental
 */
LNV_API const LnvJsonValue *lnv_json_find(const LnvJsonValue *object, const char *key);
```

取值。五个函数的返回值相同，`value` 可以是 `NULL`，所以能连着写：`lnv_json_get_i64(lnv_json_find(lnv_json_find(root, "window"), "width"), &w)`。

```c
/**
 * Read a value. `value` may be NULL, which gives LNV_ERR_NOT_FOUND, so that calls can be nested.
 *  - i64, u64: exact or an error, never rounded. A number written with a fraction or exponent is accepted if it is a
 *    whole number of at most 2^53 (1.0, 1e3).
 *  - f64: the double nearest to what is written. Read integers above 2^53 with i64 or u64 to keep every digit.
 *  - string: the text can contain U+0000 (written \u0000). `out->ptr` is NUL-terminated.
 *  - cstr: for functions that take a C string; a text that contains U+0000 is LNV_ERR_INVALID_DATA instead of being
 *    cut off.
 * @thread any-thread
 * @ownership Strings are borrowed from the document.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (`value` is NULL), LNV_ERR_INVALID_DATA (another type, or not a whole number),
 *         LNV_ERR_OVERFLOW (does not fit, or i64/u64 of a number above 2^53 with fraction or exponent),
 *         LNV_ERR_INVALID_ARGUMENT. On failure *out is 0, false, or an empty string.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_get_bool(const LnvJsonValue *value, bool *out);
LNV_API LnvResult lnv_json_get_i64(const LnvJsonValue *value, int64_t *out);
LNV_API LnvResult lnv_json_get_u64(const LnvJsonValue *value, uint64_t *out);
LNV_API LnvResult lnv_json_get_f64(const LnvJsonValue *value, double *out);
LNV_API LnvResult lnv_json_get_string(const LnvJsonValue *value, LnvStr *out);
LNV_API LnvResult lnv_json_get_cstr(const LnvJsonValue *value, const char **out);
```

例子：

```c
LnvJsonDoc *doc = NULL;
LnvJsonError err;
LnvJsonParseDesc d = lnv_json_parse_desc_default();
d.flags = LNV_JSON_ALLOW_COMMENTS | LNV_JSON_ALLOW_TRAILING_COMMAS;   /* a file that people edit by hand */
if (lnv_json_parse(NULL, text, text_len, &d, &doc, &err) != LNV_OK) {
    fprintf(stderr, "settings.json:%u:%u: %s\n", err.line, err.column, err.message);
    return;
}
int64_t width;
if (lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "width"), &width) != LNV_OK) width = 1280;

const LnvJsonValue *tracks = lnv_json_find(lnv_json_root(doc), "tracks");
for (uint32_t i = 0; i < lnv_json_count(tracks); ++i) {
    const char *title;
    if (lnv_json_get_cstr(lnv_json_find(lnv_json_at(tracks, i), "title"), &title) == LNV_OK) add_track(title);
}
lnv_json_doc_destroy(doc);
```

做法：

- **每个值 16 字节**（类型、长度、8 字节的数或指针），一个对象成员是键和值两个。数组和对象的内容连续存放，所以按下标取是一步。
- **先扫一遍**：检查 UTF-8，数出值的个数和字符串的字节数，超限就在这里返回，还没有分配内存。然后一次分配，再解析。转义之后的字符串不会比原文长，所以上限是准的。
- **不递归**。没有结束的数组和对象的内容先堆在同一块内存的末尾，结束时移到前面，父子关系也记在里面，不需要别的内存。
- 与现在的内存比较（实测现状，新的按上式计算）：

| 内容 | 原文 | 现在 | 新的 |
|---|---|---|---|
| 10 万条曲目 | 10.8 MB | 72 MB，4346 次分配 | 不超过 35 MB，1 次 |
| 100 万个小数 | 7.8 MB | 48 MB，2444 次 | 不超过 24 MB，1 次 |
| 200 万个 `1` | 4.0 MB | 96 MB，4886 次 | 不超过 36 MB，1 次 |

- **重复键的检查**用 `LnvHashMapU64`，随机种子，期望时间与成员数成正比。现在的写法是 n²，靠别处的上限保护。
- 出错的行列在出错之后才从头数，正常情况没有开销。`\n`、`\r\n`、单独的 `\r` 都算一次换行。
- 速度：现在 49–129 MB/s，瓶颈是 `lnv_parse_f64`。验收要求不比现在慢，提速不在本文范围。

### 3.2 写

流式写入器：不建树，写到 `LnvStrBuf` 或回调。每个函数都返回结果，但**第一个错误会记住**，之后的调用什么也不做并返回同一个错误，所以中间可以不检查，最后看 `lnv_json_writer_finish` 就够。

```c
/** Receives pieces of the text, in order. An error stops the writer and comes back from every later call. Must not use the writer. */
typedef LnvResult (*LnvJsonWriteFn)(void *user, const char *data, size_t len);

#define LNV_JSON_WRITER_MAX_DEPTH 64u   /* what lnv_json_parse reads by default */

/** Can live on the stack; nothing has to be released. All fields are private. */
typedef struct LnvJsonWriter {
    LnvStrBuf *buffer_;
    LnvJsonWriteFn write_;
    void *user_;
    size_t start_;
    uint64_t objects_, filled_;   /* one bit per open level */
    LnvResult result_;
    uint32_t depth_, indent_, state_, used_;
    char chunk_[256];
} LnvJsonWriter;

/**
 * Start writing one JSON value at the end of `out`. If anything fails, lnv_json_writer_finish cuts `out` back to the
 * length it had here.
 * @thread owner-thread (`out` is unsynchronized)
 * @param indent Spaces per level, 0..8; 0 writes everything on one line without spaces.
 * @ownership Borrows `out` until lnv_json_writer_finish.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_writer_init(LnvJsonWriter *w, LnvStrBuf *out, uint32_t indent);

/** The same, but the text goes to `write` in pieces. Long strings are passed on without a copy. @thread owner-thread @ownership Borrows `user` until lnv_json_writer_finish. @return LNV_OK or LNV_ERR_INVALID_ARGUMENT. @stability experimental */
LNV_API LnvResult lnv_json_writer_init_callback(LnvJsonWriter *w, LnvJsonWriteFn write, void *user, uint32_t indent);

/**
 * Write the next part. In an object every value needs a key before it; elsewhere a key is an error.
 *  - f64 writes the shortest text that reads back as the same double, always with a '.' or an exponent (1.0), so that
 *    it is read back as LNV_JSON_DOUBLE.
 *  - value copies a value of a parsed document with everything in it. This is how to change a document: go through it,
 *    write the new values, copy the rest.
 * @thread owner-thread (as the writer)
 * @ownership Borrows all arguments for the call.
 * @return LNV_OK; the first error of this writer: LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, NaN, infinity, NULL),
 *         LNV_ERR_PRECONDITION (a key, value or end that cannot stand here), LNV_ERR_LIMIT_EXCEEDED (deeper than
 *         LNV_JSON_WRITER_MAX_DEPTH), LNV_ERR_OUT_OF_MEMORY, or what the callback returned.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_begin_object(LnvJsonWriter *w);
LNV_API LnvResult lnv_json_end_object(LnvJsonWriter *w);
LNV_API LnvResult lnv_json_begin_array(LnvJsonWriter *w);
LNV_API LnvResult lnv_json_end_array(LnvJsonWriter *w);
LNV_API LnvResult lnv_json_write_key(LnvJsonWriter *w, const char *key);
LNV_API LnvResult lnv_json_write_key_n(LnvJsonWriter *w, LnvStr key);
LNV_API LnvResult lnv_json_write_null(LnvJsonWriter *w);
LNV_API LnvResult lnv_json_write_bool(LnvJsonWriter *w, bool v);
LNV_API LnvResult lnv_json_write_i64(LnvJsonWriter *w, int64_t v);
LNV_API LnvResult lnv_json_write_u64(LnvJsonWriter *w, uint64_t v);
LNV_API LnvResult lnv_json_write_f64(LnvJsonWriter *w, double v);
LNV_API LnvResult lnv_json_write_string(LnvJsonWriter *w, const char *utf8);
LNV_API LnvResult lnv_json_write_string_n(LnvJsonWriter *w, LnvStr utf8);
LNV_API LnvResult lnv_json_write_value(LnvJsonWriter *w, const LnvJsonValue *value);

/**
 * End the text and pass on what is left. The writer is empty afterwards and can be initialized again.
 * @thread owner-thread
 * @ownership Stops borrowing what init was given.
 * @return LNV_OK if a complete value was written; LNV_ERR_PRECONDITION if an object or array is still open or nothing
 *         was written; otherwise the first error.
 * @stability experimental
 */
LNV_API LnvResult lnv_json_writer_finish(LnvJsonWriter *w);
```

例子（写完直接保存，`lnv_fs_write_all` 见 §4.6）：

```c
LnvStrBuf text;
LnvJsonWriter w;
lnv_strbuf_init(&text, NULL);
lnv_json_writer_init(&w, &text, 2);
lnv_json_begin_object(&w);
lnv_json_write_key(&w, "title");   lnv_json_write_string(&w, title);
lnv_json_write_key(&w, "seconds"); lnv_json_write_f64(&w, seconds);
lnv_json_write_key(&w, "tags");
lnv_json_begin_array(&w);
for (uint32_t i = 0; i < tag_count; ++i) lnv_json_write_string(&w, tags[i]);
lnv_json_end_array(&w);
lnv_json_end_object(&w);
LnvResult r = lnv_json_writer_finish(&w);   /* the only check that is needed */
if (r == LNV_OK) r = lnv_fs_write_all("playlist.json", text.data, text.len, LNV_FS_REPLACE);
lnv_strbuf_destroy(&text);
```

- 小数先试 15 位有效数字，读回来不同再试 16、17 位。现在固定写 17 位，`0.1` 会写成 `0.10000000000000001`（实测）。设置存储一直在整数值的小数后面补 `.0` 来保住类型，这条规则移到写入器里，三处用同一份。
- 不检查重复键：要记住所有写过的键，代价和好处不成比例。

### 3.3 内部使用者改用公开接口

`core_json_internal.{h,c}` 删除，设置存储、快捷键表、停靠布局、`lnvl-ls` 都改用上面的函数，`check_repo.py` 里允许 UI 包含它的例外也删掉。仓库里只剩一份 JSON。

- 文件格式不变，旧文件照样能读。写出的小数变短，停靠布局里整数值的小数多出 `.0`。
- `lnv_json_str_is_clean_id` 只有停靠布局用，搬过去作静态函数。
- `lnv_json_obj_has_duplicate_keys` 改用 `LNV_JSON_REJECT_DUPLICATE_KEYS`。它检查整篇而不只是问过的对象，迁移时逐处核对有没有变严。
- 各处原有的上限（设置 1 MiB、快捷键 256 KiB 等）照旧，从 `LnvJsonParseDesc` 传入。

### 3.4 不做

- **可以修改的树**：每个值要单独分配，或者带一个内存池；用 `lnv_json_write_value` 边抄边改能覆盖“读进来改几项再写回”。
- JSON Schema、JSONPath、结构体反射、JSON5、流式读取（SAX）。最后一项只有几百 MB 的文件才用得到，以后加不影响现有接口。
- 数字的原文。需要任意精度小数的软件（账务）把金额写成字符串。
