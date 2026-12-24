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

## 4. 目录、文件信息与文件操作

### 4.1 规则

**路径**：`const char *`，UTF-8，不超过 `LNV_FS_MAX_PATH_BYTES`（4096 字节，与文件监视、拖放相同），可以是绝对的，也可以相对当前文件夹。Windows 上 `/` 和 `\` 都认；别的系统上 `\` 是普通字符。末尾多余的分隔符先去掉：Linux 上 `lstat("链接/")` 看到的是链接指向的文件夹（实测），不去掉就等于跟随了链接。

**链接**：默认不跟随。这里的“链接”是符号链接和 Windows 的目录联接；云盘占位文件之类的重解析点按普通文件处理（用 `IsReparseTagNameSurrogate` 区分，与文件监视相同）。只管路径的最后一段；前面各段里的链接照常解析。要防住前面各段（解压不可信的压缩包），用限定根目录的接口，那是 `T5-REF-11`。

**检查与使用之间被换掉**：没有“先看一眼再动手”的写法。

| 操作 | 靠什么做到 |
|---|---|
| 新建文件、文件夹 | 系统的“只在不存在时新建”（`CREATE_NEW`、`O_EXCL`、`mkdir`） |
| 改名时不覆盖 | 系统一步完成（`MoveFileExW` 不带替换标志、`renameat2(RENAME_NOREPLACE)`、`renamex_np(RENAME_EXCL)`） |
| 打开源文件 | 打开时就不跟随链接，再从打开的句柄问类型 |
| 删除 | Windows 先打开（不进入链接），再删打开的那个；POSIX 的 `unlink` 本来就不跟随 |
| 删除整个文件夹 | 逐级相对已打开的文件夹操作，见 §4.7 |

也因此没有 `lnv_fs_exists`：需要知道有没有，用 `lnv_fs_stat`；要新建就直接新建，看是不是 `LNV_ERR_ALREADY_EXISTS`。

```c
#define LNV_FS_MAX_PATH_BYTES 4096u

typedef uint32_t LnvFsFlags;
#define LNV_FS_FOLLOW_LINKS 0x1u   /* if the path itself is a link, use what it leads to */
#define LNV_FS_REPLACE      0x2u   /* replace an existing file; without it LNV_ERR_ALREADY_EXISTS. Never replaces a folder */
#define LNV_FS_PARENTS      0x4u   /* also create the missing folders above; it is fine if the folder exists */
#define LNV_FS_PRIVATE      0x8u   /* new folders are for this user only (mode 0700); no effect on Windows */
```

### 4.2 名字和长路径

| 情况 | 行为 |
|---|---|
| Windows 超过 260 个字符 | 能用。所有路径在内部转成 `\\?\` 形式（UNC 转成 `\\?\UNC\`），不靠清单和注册表。实测：`\\?\` 里不能有 `/`，所以由转换函数换成 `\` 并处理 `.` 和 `..` |
| Windows 保留名（`CON`、`NUL.txt`、`COM1`…） | **新建**时拒绝，`LNV_ERR_INVALID_ARGUMENT`。实测 Windows 11 26300 上只有单独的 `nul` 还是设备，`con.txt`、`aux.c`、`com1` 已经是普通文件；[文档](https://learn.microsoft.com/en-us/windows/win32/fileio/naming-a-file)仍把它们都列为保留，旧系统打不开这样的文件。Windows 10 上没有核实 |
| Windows 名字以 `.` 或空格结尾 | **新建**时拒绝。实测不带前缀时系统会悄悄去掉结尾，建出来的是另一个名字 |
| 上面两种名字已经在磁盘上（WSL 等程序建的） | 能列出、查看、改名、删除：`\\?\` 形式按原样交给文件系统（实测能删掉名为 `odd name. ` 的文件） |
| Windows 名字里有 `:` | 一律拒绝。实测 `a:b` 不报错，而是在文件 `a` 上建了一个看不见的数据流 |
| 设备路径 `\\.\…`、`C:x`（相对 C 盘的当前文件夹） | 拒绝 |
| Linux 名字不是合法 UTF-8；Windows 名字里有孤立代理项 | 列目录时跳过并计数（`lnv_dir_skipped`），与文件监视相同。这样的路径不能传入。`lnv_fs_remove_tree` 照样能删 |
| macOS 名字的 Unicode 写法 | 原样返回，不转换。比较时要注意同一个字可以有两种写法，见 `T5-REF-12` |

新建时要不要顾及别的系统，由应用决定：`lnv_path_normalize` 对单个名字返回 `LNV_OK`，就表示所有系统都能用。

已有的 `lnv_native_file_system`、`lnv_dir_file_system_create`、`lnv_pak_builder_write_file`、设置存储和文件监视改用同一个内部转换函数（`src/core/os_path.c`）。前两个是稳定接口，只在路径放不进 260 个字符时才转换，别的情况行为不变。

### 4.3 文件信息

```c
typedef uint32_t LnvFileType;
#define LNV_FILE_TYPE_FILE   1u
#define LNV_FILE_TYPE_FOLDER 2u
#define LNV_FILE_TYPE_LINK   3u   /* symbolic link or Windows junction */
#define LNV_FILE_TYPE_OTHER  4u   /* device, pipe, socket */

typedef uint32_t LnvFileAttributes;
#define LNV_FILE_ATTR_READ_ONLY 0x1u   /* Windows: the read-only attribute of a file; elsewhere: nobody has write permission.
                                        * Does not say whether this program may write: to know that, try */
#define LNV_FILE_ATTR_HIDDEN    0x2u   /* Windows: the hidden attribute; elsewhere: the name starts with '.'; macOS: also the hidden flag */
#define LNV_FILE_ATTR_HAS_ID    0x4u   /* `id` is known */

/** Two paths with the same id lead to the same file, for as long as the file exists. */
typedef struct LnvFileId {
    uint64_t volume;
    uint64_t file[2];
} LnvFileId;

typedef struct LnvFileInfo {
    uint32_t size;               /* = sizeof(LnvFileInfo); not the size of the file */
    LnvFileType type;
    LnvFileAttributes attributes;
    uint64_t byte_size;          /* of the contents; 0 for everything but files */
    int64_t modified_ns;         /* nanoseconds since 1970-01-01 00:00 UTC, limited to what int64_t holds (1677..2262) */
    LnvFileId id;
} LnvFileInfo;

/** @thread any-thread @ownership None. @return A zeroed LnvFileInfo with `size` set. */
LNV_INLINE LnvFileInfo lnv_file_info_default(void);

/**
 * What the system knows about a file or folder.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_FOLLOW_LINKS or 0. With 0 a link is reported as LNV_FILE_TYPE_LINK.
 * @param info  `size` must be set.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (also: a link that leads nowhere, with LNV_FS_FOLLOW_LINKS), LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (path too long), LNV_ERR_IO.
 * @ownership Borrows `path`; writes caller-owned `*info`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info);
```

- 文件标识：Windows 用 `FileIdInfo`（128 位，加卷序列号），POSIX 用设备号和 inode。实测 WSL 的网络共享不支持 `FileIdInfo`（错误 50），所以有 `HAS_ID` 位。
- Windows 上被系统独占的文件（如 `pagefile.sys`）打不开时，改从所在文件夹的目录项里取（没有核实，实现时先写测试）。

### 4.4 列目录

一次给一项的迭代器。**不用回调**：调用方可以随时停、分几帧做、在自己的循环里检查取消；回调里要做到这些得另外传状态。内存固定，与目录大小无关：一次分配，Windows 上约 64 KiB。

```c
typedef struct LnvDir LnvDir;

typedef struct LnvDirEntry {
    const char *name;      /* without the folder; valid until the next call for this LnvDir; NULL at the end */
    size_t name_len;
    LnvFileType type;      /* a link is LNV_FILE_TYPE_LINK, whatever it leads to */
} LnvDirEntry;

/**
 * Open a folder to list what is directly inside it.
 * Pass LNV_FS_FOLLOW_LINKS for a folder the user chose (it is often a link), and 0 for the folders found inside: then
 * links cannot lead in circles.
 * @thread any-thread (blocks); the LnvDir belongs to one thread at a time
 * @param allocator NULL = default allocator.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (not a folder, or a link without LNV_FS_FOLLOW_LINKS),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Caller owns *out_dir; release it with lnv_dir_close.
 * @stability experimental
 */
LNV_API LnvResult lnv_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);

/**
 * The next entry, in no particular order, without "." and "..". At the end returns LNV_OK with entry->name == NULL.
 * Entries that are created or deleted meanwhile may or may not appear.
 * @thread as the LnvDir (blocks)
 * @return LNV_OK, LNV_ERR_IO, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT.
 * @ownership `entry->name` is borrowed from `dir`.
 * @stability experimental
 */
LNV_API LnvResult lnv_dir_next(LnvDir *dir, LnvDirEntry *entry);

/**
 * Size, time and the rest for the entry lnv_dir_next has just returned, without following links.
 * Windows: comes with the listing and costs nothing, but can be a little out of date for a file that is being written;
 * lnv_fs_stat is exact. Elsewhere: one system call.
 * @thread as the LnvDir (blocks)
 * @return LNV_OK, LNV_ERR_NOT_FOUND (deleted meanwhile), LNV_ERR_PRECONDITION (no current entry),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO.
 * @ownership Writes caller-owned `*info`.
 * @stability experimental
 */
LNV_API LnvResult lnv_dir_entry_info(LnvDir *dir, LnvFileInfo *info);

/** Entries left out so far because their names are not valid Unicode. @thread as the LnvDir @ownership Borrows `dir`. @return Count; 0 for NULL. */
LNV_API uint64_t lnv_dir_skipped(const LnvDir *dir);

/** Accepts NULL. @thread as the LnvDir @ownership Consumes `dir`. @return None. */
LNV_API void lnv_dir_close(LnvDir *dir);
```

例子：在工作线程里找出一个文件夹下所有的音乐。

```c
static LnvResult scan(LnvStrBuf *path, LnvFsFlags flags, uint32_t depth)
{
    LnvDir *dir = NULL;
    LnvDirEntry e;
    LnvResult r = lnv_dir_open(NULL, lnv_strbuf_cstr(path), flags, &dir);
    const size_t len = path->len;
    if (r != LNV_OK) return r;
    while ((r = lnv_dir_next(dir, &e)) == LNV_OK && e.name != NULL && !cancelled()) {
        LnvStr name = lnv_str_make(e.name, e.name_len);
        const char *mime = lnv_mime_from_name(name);
        if (lnv_file_path_append(path, name) != LNV_OK) continue;
        if (e.type == LNV_FILE_TYPE_FOLDER && depth < 32u) (void)scan(path, 0u, depth + 1u);   /* 0: not through links */
        else if (e.type == LNV_FILE_TYPE_FILE && mime != NULL && strncmp(mime, "audio/", 6) == 0) add_song(lnv_strbuf_cstr(path));
        path->data[len] = '\0';
        path->len = len;
    }
    lnv_dir_close(dir);
    return r;
}
/* scan(&music_folder, LNV_FS_FOLLOW_LINKS, 0); */
```

实测一万个文件：

| | 只列名字和类型 | 带大小、时间、标识 |
|---|---|---|
| Windows，目录句柄 + `FileIdExtdDirectoryInfo` | 2–4 ms | 相同，信息随目录一起来 |
| Windows，列完逐个打开查询 | — | 约 1400 ms |
| Linux，`readdir`，再逐个 `fstatat` | 1.4 ms | 7 ms |

所以 `lnv_dir_entry_info` 是单独的函数，而且不能用 `lnv_fs_stat` 代替。不支持 `FileIdExtdDirectoryInfo` 的网络共享（实测 WSL 的共享返回错误 87）退回 `FileFullDirectoryInfo`，没有文件标识。

### 4.5 新建文件夹、改名、删除

```c
/**
 * Create a folder.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_PARENTS, LNV_FS_PRIVATE.
 * @return LNV_OK, LNV_ERR_ALREADY_EXISTS (without LNV_FS_PARENTS; with it, if something that is not a folder is in the
 *         way), LNV_ERR_NOT_FOUND (the folder above is missing), LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE,
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_make_dir(const char *path, LnvFsFlags flags);

/**
 * Rename or move a file, a folder with everything in it, or a link (not what it leads to). One step: nobody sees half of it.
 * Works within one volume. Between volumes it returns LNV_ERR_UNSUPPORTED and does nothing: copy, then delete.
 * Changing only upper and lower case works.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_REPLACE: replace an existing file. A folder is never replaced.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY (in use by another
 *         program; Windows), LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: a folder into
 *         itself), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows both paths.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags);

/**
 * Delete a file, a link (not what it leads to) or an empty folder. It does not go to the trash: for something the user
 * deletes, use lnv_move_to_trash.
 * @thread any-thread (blocks)
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (the folder is not empty), LNV_ERR_BUSY (Windows),
 *         LNV_ERR_ACCESS_DENIED (Windows: also a read-only file), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_remove(const char *path);
```

| | Windows | Linux、Android | macOS |
|---|---|---|---|
| 改名，不覆盖 | `MoveFileExW`，标志 0（实测：已存在时错误 183，跨卷错误 17） | `renameat2(RENAME_NOREPLACE)`；文件系统不支持（[`EINVAL`](https://man7.org/linux/man-pages/man2/rename.2.html)）时，文件用 `link` + `unlink`，文件夹先查再 `rename` | [`renamex_np(RENAME_EXCL)`](https://keith.github.io/xcode-man-pages/rename.2.html)；`ENOTSUP` 时同 Linux |
| 改名，覆盖 | `FileRenameInfoEx`，POSIX 语义；不支持时 `MoveFileExW` | `rename` | `rename` |
| 删除 | `FileDispositionInfoEx`，POSIX 语义；不支持时 `FileDispositionInfo` | `unlink`、`rmdir` | 同左 |

- 覆盖不用 `MoveFileExW`：目标正被别的程序打开时，即使对方允许删除也会失败（实测错误 5），`FileRenameInfoEx` 可以（实测）。设置存储现在靠重试 16 次绕过，改用同一个函数后重试只留给真正不让删的情况。
- 唯一有空隙的是不支持 `RENAME_NOREPLACE` 的文件系统上给文件夹改名：检查之后刚好有人建了同名的**空**文件夹，它会被盖掉（实测 `rename` 盖空文件夹成功，盖有内容的报 `ENOTEMPTY`）。不会丢内容。
- Android 的 `renameat2` 要 API 30（NDK 头文件），最低支持 26，所以运行时判断，没有就走上面的后备。
- 只改大小写：Windows 实测可以。macOS 的 `RENAME_EXCL` 在不分大小写的卷上是否报“已存在”没有核实；若是，先比较文件标识，相同就改用 `rename`。

### 4.6 保存与复制

`lnv_fs_write_all` 不在任务书里，建议加上：没有它，应用在 Windows 上连一个中文名的文件都存不了，JSON 写出来也没处放。代码已经在设置存储里，这里只是搬出来共用。

```c
/**
 * Save a whole file. The data goes to a temporary file in the same folder, is flushed to the disk, and then takes the
 * place of `path` in one step: after a crash or a power cut there is either the old file or the new one.
 * Keeps the permissions of the replaced file on POSIX. On Windows the new file gets the permissions of the folder.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_REPLACE: replace an existing file. LNV_FS_FOLLOW_LINKS: if `path` is a link, save to the file it
 *              leads to and keep the link; without it the link itself is replaced. Pass both for documents of the user.
 * @return LNV_OK, LNV_ERR_ALREADY_EXISTS, LNV_ERR_NOT_FOUND (the folder is missing), LNV_ERR_NO_SPACE,
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (Windows), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 *         On failure the old file is unchanged and nothing is left behind.
 * @ownership Borrows `path` and `data`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags);

/**
 * Called on the calling thread, at least once per 4 MiB and once at the end. `total` is 0 if it is not known.
 * @return true to go on, false to cancel.
 */
typedef bool (*LnvFsProgressFn)(void *user, uint64_t done, uint64_t total);

typedef struct LnvFileCopyDesc {
    uint32_t size;               /* = sizeof(LnvFileCopyDesc) */
    LnvFsFlags flags;            /* LNV_FS_REPLACE; LNV_FS_FOLLOW_LINKS: copy what `from` leads to */
    LnvFsProgressFn progress;    /* optional; bytes */
    void *user;
} LnvFileCopyDesc;

/** @thread any-thread @ownership None. @return Defaults: no flags, no callback. */
LNV_INLINE LnvFileCopyDesc lnv_file_copy_desc_default(void);

/**
 * Copy one file: the contents, the modification time and the permissions (Windows: attributes and extra streams, such
 * as the mark of a downloaded file; macOS: extended attributes). Uses the fast copy of the file system where there is one.
 * The copy gets its name only when it is complete; after a failure or cancellation nothing is left behind.
 * @thread any-thread (blocks)
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_CANCELLED, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (`from` is a folder, or a link without
 *         LNV_FS_FOLLOW_LINKS), LNV_ERR_ALREADY_EXISTS, LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (Windows),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc);
```

复制用什么：

- **Windows**：`CopyFileExW` 复制到临时名字，再改名。实测它保留修改时间、只读和隐藏属性、`Zone.Identifier` 数据流，取消后不留文件。源先用不进入链接、不许别人改名删除的方式打开并一直开着，确认过的文件就换不掉。
- **Linux、Android**：依次试 `FICLONE`、[`copy_file_range`](https://man7.org/linux/man-pages/man2/copy_file_range.2.html)、普通读写。内核 5.3–5.18 的 `copy_file_range` 在某些虚拟文件系统上什么也没复制却返回成功，所以没读到结尾就返回 0 时改用普通读写。不复制扩展属性。
- **macOS**：[`copyfile`](https://keith.github.io/xcode-man-pages/copyfile.3.html) 带 `COPYFILE_CLONE`，克隆不成自动改为复制。克隆时没有进度回调，由我们在结束时补一次。没有在 macOS 上核实。

### 4.7 删除整个文件夹

不在任务书的必做项里，**建议做**。

- 应用自己写不出正确的：名字不合法的条目列目录时看不到，文件夹就永远不空；先查“是不是链接”再进去删，中间被换成链接就会删到别处。这个漏洞 Rust 标准库出过（[CVE-2022-21658](https://blog.rust-lang.org/2022/01/20/cve-2022-21658.html)）。实测 Windows 上文件夹打开之后仍然可以被改名、原处换成目录联接；按路径删就删到了联接的目标，相对句柄删没有事。
- 坏处：一个传错的路径就能删掉很多东西。所以单独一个函数，不做成 `lnv_fs_remove` 的标志；拒绝空路径、`.`、`..`、根目录、盘符和共享的根；用户要删的东西走回收站（§8.2）。

```c
/**
 * Delete a folder with everything in it. Never follows links: they are deleted, what they lead to stays.
 * For folders of the application (caches, temporary files); not to the trash. Also deletes read-only files.
 * Deletes as much as it can and returns the first error.
 * @thread any-thread (blocks)
 * @param progress Optional; `done` counts deleted entries, `total` is 0.
 * @return LNV_OK, LNV_ERR_CANCELLED, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (not a folder), LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_BUSY (Windows), LNV_ERR_INVALID_ARGUMENT (also the paths that are refused), LNV_ERR_LIMIT_EXCEEDED
 *         (more than LNV_FS_MAX_TREE_DEPTH folders deep), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
#define LNV_FS_MAX_TREE_DEPTH 128u
LNV_API LnvResult lnv_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user);
```

- **POSIX**：`openat(O_NOFOLLOW | O_DIRECTORY)`、`fdopendir`、`unlinkat`。每一级占一个文件描述符，所以深度有上限；macOS 的图形程序默认只有 256 个（没有核实）。一边列一边删会漏项的文件系统，重新列到一项都没有为止。
- **Windows**：`NtCreateFile`，`RootDirectory` 填已打开的上一级，不进入重解析点，再用 `FileDispositionInfoEx` 删打开的句柄。实测 2023 项（含只读文件、名字不合法的文件、目录联接）全部删掉，联接的目标没有动；打开之后把子文件夹换成联接，目标也没有动。

### 4.8 其他

```c
/**
 * Space on the volume of an existing file or folder.
 * @thread any-thread (blocks)
 * @param out_available Bytes this user can still write. macOS can free more than this when it is needed.
 * @param out_total     Optional.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Writes caller-owned outputs.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total);

/** The current folder, absolute, with '/'. To make a path from the command line absolute: this, then lnv_file_path_append, then lnv_file_path_normalize. @thread any-thread @ownership Writes `out`. @return LNV_OK, LNV_ERR_NOT_FOUND (it was deleted), LNV_ERR_INVALID_DATA (its name is not valid Unicode), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO. @stability experimental */
LNV_API LnvResult lnv_fs_current_dir(LnvStrBuf *out);
```

磁盘空间用 `GetDiskFreeSpaceExW`（实测只收文件夹，给文件时要换成它的上一级）、`statvfs`、macOS 的 `statfs`。

### 4.9 不做

- **复制整个文件夹**：冲突怎么处理（跳过、覆盖、改名、问用户）只有应用知道，用 §4.4 和 §4.6 拼得出来。
- 改权限、所有者、扩展属性，建链接，读链接的目标，创建时间和访问时间：少数软件才用。`LnvFileInfo` 带 `size`，以后可以在末尾加字段。
- **打开文件边写边存**（大文件导出）：放到 `T5-REF-02`，和异步读写一起设计。
- **给 `LnvFileSystem` 加列目录**：那张函数表是稳定接口，资源包和 `res://` 目录里的内容在打包时就知道。需要时可以在末尾加，不影响现在的设计。

## 5. 路径与排序

### 5.1 规则

只做字符串计算，不碰磁盘，不分配内存（写入 `LnvStrBuf` 的两个除外）。按当前系统的规则分隔：Windows 上认 `/`、`\`、盘符和 UNC，别的系统只认 `/`。内部实现带一个“按哪种规则”的参数，测试和 fuzz 在每个系统上把两种都跑一遍。

框架给出的路径一律用 `/`（`fs.h` 的约定）。显示给用户或交给别的程序时用 `lnv_file_path_to_native`。

### 5.2 接口

```c
/** The last part: "a/b.txt" -> "b.txt", "a/b/" -> "b"; empty for a root ("/", "C:/", "//server/share") and for "". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. */
LNV_API LnvStr lnv_file_path_name(LnvStr path);
/** Without the dot: "a.tar.gz" -> "gz"; empty for "a", "a." and ".profile". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. */
LNV_API LnvStr lnv_file_path_extension(LnvStr path);
/** The name without the extension and its dot: "a.tar.gz" -> "a.tar", ".profile" -> ".profile". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. */
LNV_API LnvStr lnv_file_path_stem(LnvStr path);
/** The folder above: "a/b.txt" -> "a", "/a" -> "/", "C:/a" -> "C:/"; empty if `path` names none ("a", "/"). @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. */
LNV_API LnvStr lnv_file_path_parent(LnvStr path);
/** Windows: "C:/x" and "//server/share/x" are absolute, "/x" and "C:x" are not. Elsewhere: starts with '/'. @thread any-thread @ownership Borrows `path`. @return true if absolute. */
LNV_API bool lnv_file_path_is_absolute(LnvStr path);

/**
 * Add `/` if needed, then `name`, to the path in `path`. `name` can have several parts; it must not be absolute, so
 * that joining cannot lead somewhere else entirely. ".." is allowed: check names that come from outside with
 * lnv_path_normalize first.
 * @thread owner-thread (`path` is unsynchronized)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY. On failure `path` is unchanged.
 * @ownership Borrows `name`, which may be a part of `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name);

/**
 * The same path in one spelling: '/' only, no "." or empty parts, ".." resolved where possible, no '/' at the end, on
 * Windows an upper-case drive letter and no \\?\ prefix. "" becomes ".". ".." above a root is dropped; at the start of a
 * relative path it stays.
 * Works on the text alone: if a part before ".." is a link, the result can be another place than what the system finds.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, U+0000, a device path), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out);

/**
 * How to get from the folder `from` to `path`: ("/a/b", "/a/c/d") -> "../c/d"; "." if they are the same.
 * Both must be absolute, or both relative to the same folder. Names are compared exactly; on Windows the drive letter,
 * server and share without regard to case.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_NOT_FOUND (there is no way: other drive or share, or "from" starts with more ".."),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out);

/** Replace '/' by '\' on Windows, for display and for other programs; does nothing elsewhere. @thread owner-thread @ownership Borrows `path`. @return None. */
LNV_API void lnv_file_path_to_native(LnvStrBuf *path);
```

例子：把播放列表里的歌曲存成相对路径。

```c
LnvStrBuf rel;
lnv_strbuf_init(&rel, NULL);
LnvStr folder = lnv_file_path_parent(lnv_str_from_cstr(playlist_path));
if (lnv_file_path_relative(folder, lnv_str_from_cstr(song_path), &rel) == LNV_OK)
    lnv_json_write_string_n(&w, lnv_strbuf_view(&rel));     /* "../Music/01.flac" */
else
    lnv_json_write_string(&w, song_path);                   /* on another drive */
lnv_strbuf_destroy(&rel);
```

- 相对路径比较名字时区分大小写：结果可能绕一段（`../../Users/…`），但一定对。NTFS 的大小写规则在磁盘上，字符串计算里不知道。
- 不做“解析出真实路径”（`realpath`）：判断是不是同一个文件用文件标识（§4.3）。

### 5.3 自然排序

加在 `text.h`，和 `lnv_str_cmp` 并列。

```c
/**
 * Order for names that people read: "track 2" before "track 10". Runs of the digits 0-9 are compared as numbers of any
 * length, ASCII letters without regard to case, everything else by code point. Names that are equal by these rules are
 * ordered byte by byte, so 0 means identical and sorting always gives the same result.
 * Not the order of a language: Chinese is ordered by code point, not by pinyin.
 * @thread any-thread
 * @ownership Borrows both views.
 * @return <0, 0, or >0.
 * @stability experimental
 */
LNV_API int lnv_str_cmp_natural(LnvStr a, LnvStr b);
```

- 数字串先去掉前导零，再比长度，再逐位比，不会溢出。
- 资源管理器（`StrCmpLogicalW`）把“李”排在“张”前面（实测，按拼音），这里按码位，“张”在前。按语言排序对应 Qt 的 `QCollator`，要用系统的排序函数，每个系统不同，应当放在 Platform。它不在本文范围，见 §14 第 8 条。
