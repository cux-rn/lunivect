# RFC-0039 · Core 基础：JSON、目录与文件信息、路径、URL 与文件类型

- **状态**：Accepted（2026-12-24，Claude）
- **任务**：`T5-PAR-01`（目录与文件信息）、`T5-PAR-03`（JSON）、`T5-PAR-04`（URL 与 MIME）；§5.3 取走 `T5-REF-12` 里的自然数字排序
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/06-core.md` §7、`07-memory-and-lifetime.md`、`08-threading.md`、`docs/security/01-threat-model.md`、`RFC-0021`、`RFC-0028` §7（设置存储）、`RFC-0035`（文件监视）、`docs/decisions/2026-12-23-base-only-scope.md`

标着“实测”的是 2026-12-24 用小程序测出来的：Windows 11（10.0.26300，NTFS），以及 WSL 里的 Ubuntu 24.04（内核 6.18，ext4）。标着“没有核实”的只是推断，实现那一步要先写测试。

---

## 1. 现状

| 能力 | 仓库里已有 | 缺什么 |
|---|---|---|
| JSON | `src/core/core_json_internal.{h,c}`：解析成树，写字符串和数字。设置存储、快捷键表、停靠布局和 `lnvl-ls` 在用 | 没有公开；大于 `INT64_MAX` 的整数悄悄变成 `double`；`-0` 丢了符号；出错不知道在哪一行；写的时候逗号和括号靠手拼；查重复键要比较 n² 次；每个数组元素占 48 字节 |
| 读文件 | `LnvFileSystem`、`lnv_fs_read_all`、`lnv_fs_view_open` | Windows 上打不开 260 个字符以上的路径（见下；第 3 个 PR 已修，`KI-2050`） |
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
- 本文把同类函数的注释合成一段；头文件里每个函数各写一份，`metagen` 才读得到。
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
#define LNV_JSON_DOUBLE  4u   /* every other number, also -0 */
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
 * The document is one block of memory, whose size is known before it is allocated: at most
 * 64 + 16 * (values + keys) + len bytes. LNV_JSON_REJECT_DUPLICATE_KEYS needs more for a moment, if an object has
 * more than 32 members.
 * Does not recurse: a deep document cannot overflow the stack.
 * Rejected besides wrong syntax: invalid UTF-8, a \u escape that is half of a surrogate pair, control characters
 * inside strings.
 * The limits are checked first: a text that is over a limit and also has wrong syntax gives LNV_ERR_LIMIT_EXCEEDED.
 * @thread any-thread
 * @param allocator  NULL = default allocator. Must outlive the document.
 * @param text       Not kept after the call; need not end with NUL.
 * @param desc       NULL = defaults.
 * @param out_doc    Receives the document; NULL on failure.
 * @param out_error  Optional; where and why it failed.
 * @return LNV_OK, LNV_ERR_PARSE (not valid JSON), LNV_ERR_INVALID_DATA (duplicate key, with
 *         LNV_JSON_REJECT_DUPLICATE_KEYS), LNV_ERR_LIMIT_EXCEEDED (a limit of `desc`; or a number outside the range of
 *         double or longer than 127 characters), LNV_ERR_INVALID_ARGUMENT (also: unknown flags, a limit above
 *         LNV_JSON_LIMIT_*), LNV_ERR_OUT_OF_MEMORY.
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
- **不递归**。没有结束的数组和对象的内容先从同一块内存的前面往后排，结束时移到后面，父子关系也记在里面，不需要别的内存。
- 与现在的内存比较（实测现状，新的按上式计算）：

| 内容 | 原文 | 现在 | 新的 |
|---|---|---|---|
| 10 万条曲目 | 10.8 MB | 72 MB，4346 次分配 | 不超过 35 MB，1 次 |
| 100 万个小数 | 7.8 MB | 48 MB，2444 次 | 不超过 24 MB，1 次 |
| 200 万个 `1` | 4.0 MB | 96 MB，4886 次 | 不超过 36 MB，1 次 |

- **重复键的检查**用一张开放寻址的小表，种子取自时钟和地址，时间与成员数成正比；故意选键也很难让它们撞在一起（`lnv_hash_bytes` 把种子和每一块数据一起搅拌，`KI-2058`），但这不是密码学的保证。32 个成员以内的对象用栈上的表，更大的临时分配一张。以前的写法是 n²，靠别处的上限保护。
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
 * length it had here. The text is complete only after lnv_json_writer_finish.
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
 *  - f64 writes 15 digits if that reads back as the same double, otherwise 16 or 17, always with a '.' or an exponent
 *    (1.0), so that it is read back as LNV_JSON_DOUBLE.
 *  - value copies a value of a parsed document with everything in it. This is how to change a document: go through it,
 *    write the new values, copy the rest.
 * @thread owner-thread (as the writer)
 * @ownership Borrows all arguments for the call. Texts must not be a part of the buffer that is written to.
 * @return LNV_OK; the first error of this writer: LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, NaN, infinity, NULL),
 *         LNV_ERR_PRECONDITION (a key, value or end that cannot stand here, or a writer without init),
 *         LNV_ERR_LIMIT_EXCEEDED (deeper than LNV_JSON_WRITER_MAX_DEPTH), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW,
 *         or what the callback returned.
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

- 文件格式不变，旧文件照样能读。写出的小数变短。停靠布局里整数值的坐标照旧不带 `.0`（按整数写），各处的版本号等整数也照旧必须写成整数，`1.0` 不接受。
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
#define LNV_FS_PRIVATE      0x8u   /* what is created is for this user only (folders 0700, files 0600); no effect on Windows */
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

已有的 `lnv_native_file_system`、`lnv_dir_file_system_create`、`lnv_pak_builder_write_file`、设置存储、文件监视、帧统计的 CSV 和媒体文件改用同一个内部转换函数（`src/core/os_path.c`）。前两个是稳定接口，只在路径放不进 260 个字符时才转换，别的情况行为不变。

所以有两种规则（2026-12-24 实现时补）：

| | `files.h` 的函数 | 以前就有的函数 |
|---|---|---|
| 名字 | 按原样：`a.` 就是 `a.`，`NUL` 是文件 | 与系统相同：`a.` 是 `a`，`NUL` 是设备；路径多长都一样，长的由 `GetFullPathNameW` 化简后再加前缀 |
| `C:a`、设备、名字里的 `:` | 拒绝 | 与系统相同 |
| 什么算“放得下” | — | 文字本身和化简后的完整路径都不超过 259 个字符。实测系统也看文字本身：化简后 257 个字符、写出来 264 个的打不开 |
| 恰好以 `\\?\` 开头 | 与没有前缀时相同 | 原样交给系统（`\??\` 开头也是），只把 `/` 换成 `\`（系统不认，本来必定失败），最长 32766 个字符 |
| 没有前缀，超过 4096 个字符 | `LIMIT_EXCEEDED` | 不加前缀，原样交给系统，与以前相同：清单里声明了 `longPathAware` 的程序能打开，别的程序是 `NOT_FOUND`。文件监视的上限是 4096 字节 |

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
- Windows 上被系统独占的文件（如 `pagefile.sys`，错误 32）和没有权限打开的文件（错误 5），改从所在文件夹的目录项里取，没有文件标识。实测 `swapfile.sys` 可以。跟随链接时不这样做，因为目录项说的是链接，返回 `ACCESS_DENIED`。
- Windows 的目录联接指向的文件夹后来变成了文件时，系统报 267；当作链接指向的东西不存在，`NOT_FOUND`。

### 4.4 列目录

一次给一项的迭代器。**不用回调**：调用方可以随时停、分几帧做、在自己的循环里检查取消；回调里要做到这些得另外传状态。内存固定，与目录大小无关：一次分配，Windows 上约 64 KiB。

```c
typedef struct LnvDir LnvDir;

typedef struct LnvDirEntry {
    const char *name;      /* without the folder; valid until the next call for this LnvDir; NULL at the end */
    size_t name_len;
    LnvFileType type;      /* a link is LNV_FILE_TYPE_LINK, whatever it leads to. 0 (rare, never on Windows): the system did not
                            * say, and may not be asked; lnv_dir_entry_info tells why */
} LnvDirEntry;

/**
 * Open a folder to list what is directly inside it.
 * Pass LNV_FS_FOLLOW_LINKS for a folder the user chose (it is often a link), and 0 for the folders found inside: then
 * links cannot lead in circles.
 * @thread any-thread (blocks); the LnvDir belongs to one thread at a time
 * @param allocator NULL = default allocator.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (not a folder, or a link without LNV_FS_FOLLOW_LINKS),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program has the folder for itself; Windows), LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_LIMIT_EXCEEDED (path too long, too many open files), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Caller owns *out_dir; release it with lnv_dir_close. `allocator` must outlive it.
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

- 有的 Linux 文件系统在 `readdir` 里不给种类，这时补一次 `fstatat`；连它也失败（没有权限）时照样返回名字，`type` 是 0，不让整个目录列不下去。
- 云盘的文件夹是重解析点但不是链接。先不进入重解析点地打开、确认不是链接，再按平常的方式打开一次来列（文件标识要相同），因为管理云盘的驱动可能只在这样打开时才补齐内容（没有在云盘上核实）。

### 4.5 新建文件夹、改名、删除

```c
/**
 * Create a folder. LNV_FS_PARENTS also makes those above that are missing; they stay if a later one cannot be made.
 * "a/b/../c" then makes "a/b" too, except on Windows, where "b/.." is taken out of the text first.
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
 * Changing only upper and lower case works. Windows: a folder cannot be renamed while a file in it is open
 * (LNV_ERR_ACCESS_DENIED). If `to` is the name that it has already, written in another way, nothing changes: LNV_OK. If `from`
 * and `to` are two names of one file (hard links), it can return LNV_OK and leave both.
 * @thread any-thread (blocks)
 * @param flags LNV_FS_REPLACE: replace an existing file or link (the link itself, not what it leads to). A folder is never
 *              replaced, and never replaces anything; a link to a folder is a link.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY (Windows: in use by
 *         another program; elsewhere: a volume is mounted there, or the path ends with "." or ".."), LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: a folder into itself; Windows says LNV_ERR_ACCESS_DENIED if that
 *         is further down than directly in it), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows both paths.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_rename(const char *from, const char *to, LnvFsFlags flags);

/**
 * Delete a file, a link (not what it leads to) or an empty folder. It does not go to the trash: for something the user
 * deletes, use lnv_move_to_trash.
 * @thread any-thread (blocks)
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (the folder is not empty), LNV_ERR_BUSY (Windows: in use by
 *         another program; elsewhere: a volume is mounted there), LNV_ERR_ACCESS_DENIED (Windows: also a read-only file),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_remove(const char *path);
```

各系统用什么：

| | Windows | Linux、Android | macOS |
|---|---|---|---|
| 文件信息 | `CreateFileW`（只要属性权限，不进入重解析点）+ `GetFileInformationByHandleEx` | `lstat`、`stat` | 同左，加 `st_flags` 的隐藏位 |
| 列目录 | `GetFileInformationByHandleEx`（`FileIdExtdDirectoryInfo`） | `open(O_DIRECTORY)`、`fdopendir`、`readdir`、`fstatat` | 同左 |
| 新建文件夹 | `CreateDirectoryW` | `mkdir` | `mkdir` |
| 改名，不覆盖 | `MoveFileExW`，标志 0（实测：已存在时错误 183，跨卷错误 17） | `renameat2(RENAME_NOREPLACE)`；文件系统不支持（[`EINVAL`](https://man7.org/linux/man-pages/man2/rename.2.html)）时，文件用 `link` 再删旧名；文件夹，或者没有硬链接的文件系统，先用一个空的占住名字，再 `rename` 盖掉它 | [`renamex_np(RENAME_EXCL)`](https://keith.github.io/xcode-man-pages/rename.2.html)；`ENOTSUP` 时同 Linux |
| 改名，覆盖 | `FileRenameInfoEx`，POSIX 语义；不支持时 `FileRenameInfo` | `rename` | `rename` |
| 删除 | `FileDispositionInfoEx`，POSIX 语义；不支持时 `FileDispositionInfo` | `unlink`、`rmdir` | 同左 |

- “文件夹从不被盖掉”要自己保证：`rename` 和 `FileRenameInfoEx` 都会用一个文件夹盖掉另一个**空**文件夹（两边都实测）。所以源是文件夹时一律走“不覆盖”的那一行。Windows 上用文件去盖文件夹返回错误 5，换成 `LNV_ERR_ALREADY_EXISTS` 要再看一眼目标的种类，只影响错误码。
- 覆盖不用 `MoveFileExW`：目标正被别的程序打开时，即使对方允许删除也会失败（实测错误 5），`FileRenameInfoEx` 可以（实测）。设置存储原来靠重试 16 次绕过（`KI-2052`），改用同一个函数后重试只留给真正不让删的情况。
- 后备里占住名字用的是 `mkdir` 和 `open(O_EXCL)`，已经有人用了就失败，不是先查再改（2026-12-24 实现时改的）。占住之后到改名之前仍有一个很小的空隙，见下面的列表。代价是别人可能有一瞬间看到一个空的文件或文件夹；正好在这时断电，它会留下来，原来的文件还在原处。
- 后备里要删一个名字（建好链接之后的旧名，或者撤销时的新名）时，不直接 `unlink`：看过它是哪个文件之后，别的程序可能刚好把新版本存到这个名字上，删掉的就是它。做法（2026-12-25 改了两次，第一版会丢文件）：
  1. 先用 `open(O_EXCL)` 建一个空文件占住临时名 `<名字>.tmp.<进程号>.<序号>`，已经有了就换下一个序号。不占的话，`rename` 会盖掉崩溃留下的同名文件，也会盖掉另一个容器里正在写的临时文件：容器里的进程号常常都是 1。在 WSL 的 9p 上实测，两个 1 号进程一个保存、一个改名，旧代码 394 次保存丢了 390 次，现在 385 次一次没丢。
  2. 把要删的名字改成这个临时名，再看它是不是原来那个文件。不是就放回去；是，但它没有别的名字了，也放回去。有的文件系统不数链接的个数，所以除了看个数，还看另一个名字是不是同一个文件。
- 建链接之后认的是 `to` 现在是哪个文件，不是建链接之前看到的 `from`：别人在这之间存了两次 `from` 时，文件系统会把旧的编号给新的文件；而 `to` 还在，它的编号就不会给别人。
- 剩下的空隙，都只在没有“不覆盖的改名”的文件系统上，也没有办法补上：
  - 又建不成硬链接时：占住 `to` 和改名之间，别人存到 `to` 的，或者打开这个空文件往里写的，会被盖掉。建不成的原因有：文件系统没有硬链接；系统不许（许多 Linux 发行版默认不让普通用户给别人的、自己不能写的文件[建硬链接](https://man7.org/linux/man-pages/man5/proc_sys_fs.5.html)）；路径长到放不下临时名，离上限不到 40 个字节。
  - 又建不成硬链接时，把别人的文件放回原名也要先占住再改名，这中间别人再存一次，同样会被盖掉。要别人动两次。
  - `from` 的路径中间有文件夹链接，删旧名的时候正好被别人改指到别处：返回 `NOT_FOUND`，文件还在原来的文件夹里，但只剩临时名。
  - 进程在中途被结束：别人的内容都还在，但可能只在临时名下，没有人会清理，也没有人会告诉用户。空的占位文件或文件夹也会留下。
  - 不是丢内容，但会看到：放回去之前的一瞬间，那个名字不在；路径太长放不下临时名、改名又失败时，空的占位文件会留下。

  建得成硬链接时没有找到会丢内容的情况，数不数链接个数、`to` 本来是不是同一个文件的另一个硬链接，都一样：用例 `files_ops.rename_others` 让别人在每一次系统调用之前动一次、再叠加后面某一步失败，`files_ops.rename_others_twice` 让别人在任意两次系统调用之前各动一次（8 种动作两两组合），谁写的内容都必须还在。
- Android 的 `renameat2` 在 NDK 里要 API 30，所以直接发系统调用。不会被 seccomp 拦下：从 Android 8.0（我们支持的最低版本）起它就在[允许的名单](https://android.googlesource.com/platform/bionic/+/refs/tags/android-8.0.0_r1/libc/SECCOMP_WHITELIST.TXT)里。内核或文件系统不认识时走后备。
- 只改大小写：Windows 实测可以。别的系统在“不覆盖”报“已存在”时比较两边的文件标识，是同一个文件，而且在这个文件夹里只有一个名字，就改用 `rename`（在 WSL 的 `/mnt/d` 上实测，那里不分大小写）。几个名字要列一遍文件夹来数：`st_nlink` 不能用，有的文件系统总说是 1，两个硬链接看起来就像一个名字，这时别人存到 `to` 的会被盖掉（2026-12-25 审查时发现）；而在别的文件夹里的硬链接又不相干。不比较文字：大小写和 Unicode 规范化（APFS）的规则各个文件系统不同。文件夹列不出来，或者这个文件在同一个文件夹里还有别的名字时，只改大小写也返回 `ALREADY_EXISTS`。`rename` 的两个名字都放在 `to` 的那个文件夹里、用同一段路径：`from` 的路径中间如果有链接正好被换掉，也不会从别处拿来一个文件盖上去。macOS 的 `RENAME_EXCL` 在这种情况下是否报“已存在”没有核实，报不报都能处理。

实现时量到的（Windows 11 26300；Linux 6.18），都照文档返回：

| 情况 | Windows | Linux |
|---|---|---|
| 文件夹移进它自己 | 87。`to` 的上一级是个文件时也是 87，所以再看一眼上一级，是文件就换成 `NOT_FOUND`。移进更深的地方（`a` → `a/y/z`）是 5 | 都是 `EINVAL`。文件系统不支持不覆盖的改名也报它，所以后备再试一次 |
| 把文件移到它所在的文件夹上（`d/a` → `d`） | 5，换成 `ALREADY_EXISTS` | `ENOTEMPTY`，换成 `ALREADY_EXISTS` |
| 两个名字是同一个文件（硬链接） | 成功，两个名字都还在 | 不覆盖时 `EEXIST`；覆盖时成功，两个名字都还在 |
| 把指向文件夹的链接或联接改名到已有的文件、链接上，允许覆盖 | 系统把它当文件夹，所以要看它的重解析标签是不是名字代理。新的方式都能换掉，它指向的东西不动；旧的方式换得掉文件，换不掉另一个指向文件夹的链接，这时两边都不变 | 链接都能换掉 |
| 用文件覆盖目录联接 | 新的方式换掉联接本身；旧的方式报 5，得到 `ALREADY_EXISTS` | 链接都能换掉 |
| 在根目录、已有的只读位置新建文件夹 | 报 5 而不是 183。路径已经存在就换成 `ALREADY_EXISTS` | `EEXIST` 优先 |
| 删除文件夹 | — | `unlink` 报 `EISDIR`（Linux）或 `EPERM`（POSIX），再用 `rmdir` |

### 4.6 保存与复制

`lnv_fs_write_all` 不在任务书里，建议加上：没有它，应用在 Windows 上连一个中文名的文件都存不了，JSON 写出来也没处放。代码已经在设置存储里，这里只是搬出来共用。

```c
/**
 * Save a whole file. The data goes to a temporary file in the same folder, is flushed to the disk, and then takes the
 * place of `path` in one step: after a crash or a power cut there is either the old file or the new one.
 * The new file keeps the permissions of the one it replaces, on Linux and Android with its POSIX access list (not on macOS),
 * and its owner and group if this user may give files to them. What cannot be kept is left out, so that nobody else may do
 * more than before. Two cases where that is not certain: lists of NFSv4, of which only the permissions can be seen here, and
 * folders of macOS that give each new file a list. On Windows the new file gets the permissions of the folder.
 * @thread any-thread (blocks)
 * @param data  May be NULL if `size` is 0.
 * @param flags LNV_FS_REPLACE: replace an existing file. LNV_FS_FOLLOW_LINKS: if `path` is a link, save to the file it
 *              leads to and keep the link; without it the link itself is replaced. Pass both for documents of the user.
 *              LNV_FS_PRIVATE: for passwords, tokens and the like. Only for a new file, and not on Windows: what
 *              replaces a file gets permissions as above.
 * @return LNV_OK, LNV_ERR_ALREADY_EXISTS (also: a folder or a device has this name, or `path` leads to a link that cannot
 *         be followed), LNV_ERR_NOT_FOUND (the folder is missing), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also a
 *         read-only file), LNV_ERR_BUSY (Windows), LNV_ERR_UNSUPPORTED (Windows: a link on a network folder that does not
 *         say where links lead, such as a folder of WSL), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 *         On failure the old file is unchanged and nothing is left behind (after a crash a file <name>.tmp.* can be).
 * @ownership Borrows `path` and `data`.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags);

/**
 * Called on the calling thread. `total` is 0 if it is not known. For a copy: in bytes, at least once per 4 MiB and once at
 * the end, when `done` is `total`.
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
 * Copy one file: the contents, the time of the last change and the permissions (elsewhere than on Windows without those that the
 * umask of the process takes away; an access list is not copied on Linux and Android, and then the group and everybody may do
 * only what everybody in the list may). Windows: also the attributes and the extra streams, such as the mark of a downloaded file;
 * macOS: also the extended attributes; as far as the file system of `to` has them. Lets the file system copy where it can.
 * The copy gets its name when it is complete, so there is never half a file, and nothing is left after a failure or a
 * cancellation (after a crash a file <name>.tmp.* can be). A copy that replaces a file is on the disk by then; others get there
 * when the system writes them, so after a power cut a new copy can be missing or empty: keep the original until you can check.
 * What is added to `from` after the start is not copied.
 * @thread any-thread (blocks)
 * @param to   The new file. If it is a link, LNV_FS_REPLACE replaces the link itself.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_CANCELLED, LNV_ERR_NOT_FOUND, LNV_ERR_PRECONDITION (`from` is a folder or a device, or a link without
 *         LNV_FS_FOLLOW_LINKS; or with LNV_FS_REPLACE: both are the same file), LNV_ERR_ALREADY_EXISTS (with LNV_FS_REPLACE: a
 *         folder or a device has this name), LNV_ERR_NO_SPACE, LNV_ERR_ACCESS_DENIED (Windows: also if a read-only file would
 *         be replaced), LNV_ERR_BUSY (`from` got shorter meanwhile; Windows: also if another program does not let it be read,
 *         or the other file be replaced), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc);
```

`lnv_fs_write_all` 的做法（`src/core/files_save.c`，2026-12-24 实现）：

1. 目标是链接而且要跟随，就先找出最后指向哪里。那里没有文件也可以，文件建在那里；链接绕圈返回 `NOT_FOUND`，链接本身不动。怎么走与系统相同，见下表。
2. 在同一个文件夹里建 `<名字>.tmp.<进程号>.<序号>`。名字太长就截短，不截断一个字。
3. 写完落盘（macOS 用 `F_FULLFSYNC`，因为那里的 `fsync` 只到磁盘的缓存），再改名。改名之后，POSIX 把文件夹也落盘；Windows 用 `FILE_FLAG_WRITE_THROUGH` 打开临时文件，[改名随之落盘](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew#caching-behavior)，不必为了落盘多占着文件。
4. Windows 上目标被别的程序打开、又不让删时，每 5 ms 再试一次，共 16 次，之后返回 `BUSY`。只读的目标不等。
5. 任何一步失败都删掉临时文件，原来的文件不变。

Windows 怎么走链接（26300 上实测：让系统自己经过链接新建文件，看它建在哪里；用例 `files_ops.link_forms` 逐条对照）：

| 目标 | 系统的做法 | 我们 |
|---|---|---|
| 里面的名字 | 原样：`x.` 不是 `x`，`NUL` 是文件 | 相同，所以走出来的路径一直带着 `\\?\` |
| 相对目标里的 `.`、`..`、连续的分隔符 | 从文字里去掉，不看中间是不是链接 | 相同 |
| 链接所在的文件夹经过**目录联接** | 联接和普通文件夹一样，`..` 回到联接所在的地方 | 相同 |
| 链接所在的文件夹经过**目录符号链接** | 先换成它指向的文件夹，再算 `..` | 相同 |
| 从 `\` 开头 | 从这个卷或共享的根算起 | 相同 |
| 名字后面有 U+0000 | 到那里为止 | 相同 |
| 末尾有分隔符（`x\`），那里还没有文件 | 26300 建出 `x`；Windows Server 2025（26100）打不开（CI 上实测） | 到 `x`，两个版本都一样 |
| `..` 多到越过根；绝对目标没有 `\??\` | 打不开 | `NOT_FOUND` |
| 绝对目标里有 `..`（只有直接写重解析数据或用 `\\?\` 才造得出） | 前一段是目录符号链接时，从它指向的地方往上一级；否则打不开（错误 123） | 一律 `NOT_FOUND`，什么都不写。以前的设置存储按文字去掉 `..`，会写到另一个文件 |
| 绝对目标用 `/` 分隔，或者从 `\\.\` 开头 | 打不开 | 按意思走。`\\.\` 换成 `\\?\`，否则名字末尾的点和空格会丢，写到另一个文件（以前的设置存储是这样） |
| 走到最后还是一个不能跟随的链接：目录联接，或者别家程序的链接（例如 WSL 造的） | — | `ALREADY_EXISTS`，那个链接不动。目录联接指向的文件夹已经不在时也一样 |
| 名字不是合法的 Unicode | 照样能建 | `INVALID_ARGUMENT`，没有 UTF-8 可写 |

权限：替换时谁也不能比原来多做什么，所有者除外。所有者改不过去时，旧的所有者也除外：那个人本来就能随时自己改权限。

- POSIX 上沿用原来的所有者、组和权限（`setuid` 之类的位去掉），Linux 和 Android 上连同 POSIX ACL（`system.posix_acl_access`）。先改所有者和组，再设 ACL，都在写内容之前；在那之前临时文件只有自己能读。
- 有 ACL 时，`st_mode` 里组的那三位不是组的权限，而是 ACL 里各项的上限（[acl(5)](https://man7.org/linux/man-pages/man5/acl.5.html)）。所以 ACL 拷不过去（设不上、组改不过去）时不能照抄：组和其他人都降到各项里最少的那个。ACL 读不出来，或者大到 4 KB 放不下时，只留所有者的权限。
- 组改不过去、又没有 ACL 时，组和其他人都降到两者共有的权限：原来那个组的成员现在是“其他人”。
- 文件夹给新文件的 ACL（default ACL）只用在新文件上；替换旧文件时去掉它。
- macOS 的 ACL 不保留。文件夹的 ACL 可以给新文件也加上一份，加上什么没有核实，所以头注释把它列为例外。
- NFSv4 有自己的 ACL，不认 `system.posix_acl_access`。那里看到的组权限可能仍然是上限而不是组自己的，照抄就会多给。这是推断，没有 NFS 可测，头注释也列为例外。复制文件时一样。
- Windows 上保留“隐藏”属性，其余属性和权限按所在的文件夹来。

用三个以上的真实用户实测（WSL，root 起进程再换成各个用户打开文件）：用例 `files_ops.write_lists`，10 种权限和 ACL、文件夹有没有 default ACL、由 root 或别的用户保存，再让每一次系统调用失败一遍。

设置存储用同样的两步：先写好临时文件，再给坏掉的旧文件改名留底，最后换上去。留底和（换不上去时）改回来都不覆盖：同一秒里已经有一份留底，名字后面就加 `.2`、`.3`；别人这时存了好的设置，坏的就不改回来，留在留底的名字下。

```c
static bool on_copy(void *user, uint64_t done, uint64_t total)
{
    ImportJob *job = (ImportJob *)user;
    lnv_atomic_store_u32(&job->percent, total != 0u ? (uint32_t)(done * 100u / total) : 0u, LNV_ORDER_RELAXED);
    return lnv_atomic_load_u32(&job->cancel, LNV_ORDER_RELAXED) == 0u;
}
/* on a worker thread: */
LnvFileCopyDesc d = lnv_file_copy_desc_default();
d.flags = LNV_FS_FOLLOW_LINKS;      /* the user picked this file */
d.progress = on_copy;
d.user = job;
LnvResult r = lnv_fs_copy_file(from, to, &d);
if (r == LNV_ERR_ALREADY_EXISTS) ask_whether_to_replace(job);
```

复制用什么：

- **Windows**：`CopyFileExW` 复制到临时名字，再改名。实测它保留修改时间、只读和隐藏属性、`Zone.Identifier` 数据流，取消后不留文件。源先用不进入链接、不许别人改名删除的方式打开并一直开着，确认过的文件就换不掉。
- **Linux、Android**：依次试 `FICLONE`（只在 Linux 上；真机的 `/data` 是 F2FS，实测不支持）、[`copy_file_range`](https://man7.org/linux/man-pages/man2/copy_file_range.2.html)、普通读写。内核 5.3–5.18 的 `copy_file_range` 在某些虚拟文件系统上什么也没复制却返回成功，所以没读到结尾就返回 0 时改用普通读写。不复制扩展属性。
- **macOS**：`fclonefileat` 按打开的源文件克隆，用 `CLONE_NOOWNERCOPY`，不拷贝所有者。[克隆不看 `umask`](https://keith.github.io/xcode-man-pages/clonefile.2.html)，所以先照常建一个空文件，从它看出该有哪些权限，和源一样才克隆；克隆不成（跨卷、不支持的文件系统）就普通读写，再用 `fcopyfile` 带 `COPYFILE_XATTR` 补上扩展属性。在 macOS 26.7（APFS）上测过。

实现时定下来的（2026-12-25）：

| 情况 | 结果 |
|---|---|
| `from` 和 `to` 是同一个文件（同一个名字、硬链接、只差大小写） | 带 `REPLACE` 是 `PRECONDITION`，不带是 `ALREADY_EXISTS`，文件不动。`to` 是指向 `from` 的链接时，替换的是链接本身 |
| 复制的时候源变短 | `BUSY`，不留下副本 |
| 复制的时候源变长 | 只复制开始时的长度 |
| 落盘 | 只在替换已有文件时先落盘再换上去。新的副本不等落盘，断电后可能没有或是空的：源还在，等每个文件落盘会慢很多 |
| 权限（POSIX） | 源的权限再去掉 `umask` 的，不改所有者。源带 POSIX ACL 时不拷贝 ACL，组和其他人只留各项里最少的权限 |
| 副本的组和源的组不同（POSIX） | 组和其他人都降到两者共有的权限，和 `lnv_fs_write_all` 同一个规则，从写内容之前就是。`cp` 不降：源是 `secret` 组的 `0640` 时，副本的主组能读到它（2026-12-25 审查后改） |
| 副本的权限比源少时（macOS） | 不克隆：克隆一出来就有源的全部权限，内容也在里面，`umask` 或组的规则要到下一步才收回来。那一刻别人能打开它，之后写的内容也读得到（2026-12-25 在 macOS 上测试后改） |
| 源是锁定的（macOS 的 `uchg`、`schg`、`uappnd`、`sappnd`） | 不克隆，照普通办法复制，副本不带这些标志。[克隆的属性和源相同](https://keith.github.io/xcode-man-pages/clonefile.2.html)，锁也跟着来的话，就改不了名也删不掉 |
| 落盘（Windows） | 每个数据流结束时各落盘一次：`FlushFileBuffers` 只管句柄打开的那个流。以前只落最后一个，来自网上的文件落的是 26 字节的 `Zone.Identifier` |
| 进度 | 克隆和跳过大空洞时一步就到结尾 |
| 刚写好的副本被别的程序占住（Windows，如杀毒软件） | 试约 80 毫秒。还打不开就返回错误，这时会留下 `<名字>.tmp.*` |
| 时间、扩展属性、空洞存不下 | 忽略，照样成功。能存的文件系统上，空洞仍是空洞；Windows 上不是：稀疏文件的副本占满全部长度（审查时实测，100 MB 的文件从 64 KB 变成 100 MB） |
| Windows 上加密的文件复制到不能加密的卷 | 失败，不悄悄变成不加密的（照 [`CopyFileExW`](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copyfileexw) 的说明，没有实测） |
| 最后一次回调返回“取消” | 算取消，不留下副本。那时 `done` 等于 `total` |

### 4.7 删除整个文件夹

不在任务书的必做项里，**建议做**。

- 应用自己写不出正确的：名字不合法的条目列目录时看不到，文件夹就永远不空；先查“是不是链接”再进去删，中间被换成链接就会删到别处。这个漏洞 Rust 标准库出过（[CVE-2022-21658](https://github.com/rust-lang/rust/security/advisories/GHSA-r9cc-f5pr-p3j2)）。实测 Windows 上文件夹打开之后仍然可以被改名、原处换成目录联接；按路径删就删到了联接的目标，相对句柄删没有事。
- 坏处：一个传错的路径就能删掉很多东西。所以单独一个函数，不做成 `lnv_fs_remove` 的标志；拒绝空路径、`.`、`..`、根目录、盘符和共享的根；用户要删的东西走回收站（§8.2）。

```c
#define LNV_FS_MAX_TREE_DEPTH 128u

/**
 * Delete a folder with everything in it, for folders of the application: caches, temporary files. Nothing goes to the trash.
 * Never follows a link, not even one that takes the place of a folder meanwhile: links are deleted, and what they lead to stays.
 * Does not go into another volume that is mounted there either, nor if `path` is one itself (LNV_ERR_BUSY). On Linux and Android
 * another folder of the same volume that is mounted there (a bind mount) counts as one, unless neither the kernel (statx, 5.8) nor
 * /proc says where a mount begins; on macOS and iOS it is not told apart.
 * Also deletes read-only files. Elsewhere than on Windows the contents of a folder can only be deleted if this user may write to
 * that folder: its permissions are not changed.
 * Deletes as much as it can. What cannot be deleted stays, a folder that cannot be opened with everything in it, and so do the
 * folders above it; then the first error is returned, never LNV_OK. A folder that somebody moves elsewhere while it is being
 * emptied is emptied all the same: to move it out does not save what is in it. Windows: some file systems, and old versions of
 * the system, can only mark for deletion what a program has open. Then `path` keeps its name until that program closes it, although
 * this returns LNV_OK; and for what is open in it like that the error is LNV_ERR_ACCESS_DENIED.
 * Folders deeper than LNV_FS_MAX_TREE_DEPTH stay. For those: call this for a folder further down first, then again for `path`. If
 * the path of that one is too long, move it up with lnv_fs_rename() before.
 * @thread any-thread (blocks)
 * @param path     Refused, LNV_ERR_INVALID_ARGUMENT, before anything is looked at: "", a root ("/", "C:/", "//server/share"), and
 *                 every path that ends with "." or "..", such as "a/.."; what that would mean is not worked out.
 * @param progress Optional. After every deleted entry, `done` is how many there were; `total` is 0. To stop after the last one
 *                 is no cancellation: nothing is left.
 * @return LNV_OK (nothing is left), else LNV_ERR_CANCELLED, or else the first error: LNV_ERR_NOT_FOUND (there is no such
 *         folder), LNV_ERR_PRECONDITION (it is not a folder), LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (Windows: another program has something
 *         open and does not let it be deleted; elsewhere: another volume is mounted on this folder or on one in it; all systems:
 *         others keep putting something into a folder, and after 64 times through it this gives up), LNV_ERR_INVALID_ARGUMENT,
 *         LNV_ERR_LIMIT_EXCEEDED (more than LNV_FS_MAX_TREE_DEPTH folders in one another, this one included),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Borrows all arguments for the call.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user);
```

- **POSIX**：`openat(O_NOFOLLOW | O_DIRECTORY)`、`fdopendir`、`unlinkat`。每一级占一个文件描述符，所以深度有上限；macOS 的图形程序默认只有 256 个（没有核实）。一边列一边删会漏项的文件系统，重新列到一项都没有为止。
- **Windows**：`NtCreateFile`，`RootDirectory` 填已打开的上一级，不进入重解析点，再用 `FileDispositionInfoEx` 删打开的句柄。实测 2023 项（含只读文件、名字不合法的文件、目录联接）全部删掉，联接的目标没有动；打开之后把子文件夹换成联接，目标也没有动。

实现时定下来的（2026-12-25）：

| 情况 | 结果 |
|---|---|
| 里面挂载了别的卷（POSIX，包括同一个卷的绑定挂载） | 不进去，也不删，返回 `BUSY`；给出的文件夹自己是挂载点也一样。每打开一个文件夹都和上一级比较是不是同一个挂载（2026-12-25 审查后改）。只靠 `rmdir` 的 `EBUSY` 不行：系统先查权限，上一级不可写时报的是 `EACCES`、`EPERM` 或 `EROFS`，以前就会进到 `/media/<用户>/<U 盘>` 里把它清空 |
| 怎样比较（Linux、Android） | 先用 [`statx`](https://man7.org/linux/man-pages/man2/statx.2.html) 的 `STATX_MNT_ID`（内核 5.8），再用 `/proc/self/fdinfo/<fd>` 里的 `mnt_id`，都没有才比 `st_dev`。只剩 `st_dev` 时认不出同一个卷的绑定挂载，btrfs 的子卷会被当成别的卷。什么都问不到就当作别的卷。Android 上不用 `statx`：应用的系统调用名单从 Android 11 才有它，之前会结束进程 |
| 怎样比较（macOS、iOS） | `st_dev`。没有在 macOS 上测试 |
| 里面挂载了别的卷（Windows） | 那是一个重解析点，按链接处理：删掉挂载点，不进到卷里（没有实测，要管理员才能挂） |
| 路径以 `.` 或 `..` 结尾，包括 `a/..`、`a/.` | 一律拒绝，不去化简。这时一次系统调用也还没有做 |
| POSIX 上没有写权限的文件夹 | 不改它的权限，里面的各项留下，返回 `ACCESS_DENIED`；其中能写的子文件夹照样清空。和 `rm -rf` 一样 |
| 打不开的子文件夹（Windows 上正被占用，或者没有权限） | 整个跳过，连同里面的都留下，返回打开时的错误：被占用是 `BUSY`，没有权限是 `ACCESS_DENIED` |
| 别人不停往里放东西 | 每个文件夹最多走 64 遍，之后返回 `BUSY` |
| 有好几种错误 | 返回第一个。只要还有东西留下，就不会是 `OK` |
| 删完最后一项时要求取消 | 什么都不剩了，返回 `OK` |
| 出过错之后取消 | `CANCELLED` |
| 里面的文件夹刚好被换成文件 | 照样删掉。macOS 对文件夹做 `unlink` 报 `EPERM`，和“不许删”分不开，所以知道不是文件夹以后再试一次 |
| 别人先把它删掉了 | 打开之后才删的返回 `OK`；之前就删了的是 `NOT_FOUND`。Windows 对已经删掉的句柄报 `ERROR_ACCESS_DENIED`，这时看 `DeletePending` |
| 正在删的时候，里面的文件夹被移到别处 | 按句柄删，所以里面的东西照样会删掉 |
| 不认新删除方式的 Windows 或共享上，要删的只读文件在外面还有硬链接 | 先去掉只读才能删，删完把属性放回去，外面那个名字的属性不变。只读的文件夹也一样：去掉之后才知道它空不空，不空就进去 |
| 同上，别的程序开着给出的文件夹，但允许删除 | 返回 `OK`，名字要等那边关掉才消失。里面的文件被这样开着时返回 `ACCESS_DENIED`（审查时实测，让新方式“不支持”来模拟） |

超过 128 层的部分留下，其余照删，返回 `LIMIT_EXCEEDED`。应用重复调用就能删干净，两种办法都有用例（`files_tree.deeper`）：

- 先对更深处的文件夹调用，再对它自己调用。300 层、名字一个字母的，Windows 和 Linux 上都删干净了。
- 更深处的路径超过 4096 字节时写不出来，先用 `lnv_fs_rename` 把它移到上面，再分别删。300 层的在两个系统上都行；名字 100 个字母、200 层的只在 Windows 上测过，因为 Linux 上测试的护栏认不出这么长的位置，不让跑。

### 4.8 其他

```c
/**
 * Space on the volume of an existing file or folder. If the path is a link, on the volume of what it leads to.
 * @thread any-thread (blocks)
 * @param out_available Bytes this user can still write. macOS can free more than this when it is needed.
 * @param out_total     Optional. Both are 0 after a failure.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_IO.
 * @ownership Writes caller-owned outputs.
 * @stability experimental
 */
LNV_API LnvResult lnv_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total);

/**
 * The current folder, absolute, with '/'. To make a path from the command line absolute: this, then lnv_file_path_append,
 * then lnv_file_path_normalize.
 * @thread any-thread
 * @param out Is replaced; empty after a failure.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (it was deleted), LNV_ERR_INVALID_DATA (its name is not valid Unicode),
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Writes `out`.
 * @stability experimental
 */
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

只做字符串计算，不碰磁盘，不分配内存（写入 `LnvStrBuf` 的三个除外）。按当前系统的规则分隔：Windows 上认 `/`、`\`、盘符和 UNC，别的系统只认 `/`。用哪种规则在编译 `file_path.c` 时定下来，程序里只有一种；测试和 fuzz 把同一个源文件按两种规则各编一次（`tests/unit/file_path_rules.h`），所以每个系统上两种都跑。

框架给出的路径一律用 `/`（`fs.h` 的约定）。显示给用户或交给别的程序时用 `lnv_file_path_to_native`。

Windows 上容易弄错的形式，按“不会悄悄指到别处”处理。“系统的行为”都在 Windows 11 26300 上用 `GetFullPathNameW`、`CreateFileW` 实测过，Windows 10 上没有核实：

| 形式 | 系统的行为 | 这里 |
|---|---|---|
| `\\?\C:\a`、`\\?\UNC\server\share\a` | 原样交给文件系统，`.`、`..`、`/` 都当作名字，所以带这些的打不开；名字结尾的点和空格保留，`NUL` 是文件。写成 `//?/` 时系统先化简，`..` 会越过盘符或共享（实测） | 当作 `C:/a`、`//server/share/a`；`normalize` 去掉前缀。去掉以后会变成别的文件的拒绝：以点或空格结尾的名字、越过根的 `..`。`NUL` 去掉前缀后是设备，头文件里写明，不查。`append` 加的是 `/`，前缀后面系统不认，所以先 `normalize` 再接 |
| `\\.\…`、`\\?\Volume{…}\…`、`\??\…`、`//server/pipe/…`、`//server/mailslot/…` | 设备。`\??\C:\a` 能直接打开 `C:\a`；`//localhost/pipe/a` 打开的是命名管道（实测），这两个名字不能用作共享名 | 不是文件路径：各部分为空，不是绝对路径，`normalize`、`relative` 拒绝。`append` 不会拼出这样的路径（`/` 加 `??/a`），`normalize` 也不会（`/a/../??/b`） |
| `//server`、`///a/b`、`//server/../a`；服务器名以 `.` 或 `?` 开头 | 没有共享名或服务器名，不能当文件用 | 同上。`append` 可以给 `//server` 接上共享名 |
| `//server//share/a` | 能打开，但再接 `/../b` 会得到 `//server/b`，离开了共享 | 同上：拒绝比猜好 |
| `//server/share` 的上一级 | `..` 不能越过共享 | 它是根：名字和上一级都为空，和 `C:/`、`/` 一样 |
| `C:a`、`C:` | 相对 C 盘的当前文件夹，由进程里最后一次切换决定 | 不是绝对路径。`parent("C:a")` 是 `"C:"`；`normalize`、`relative`、`append` 拒绝。不能把 `C:` 当成 `C:/` |
| `/a` | 当前盘的根下 | 不是绝对路径，但有根：`normalize` 照常处理，`relative` 的两个都是这种才行 |
| 名字里的 `:`（`a.txt:b`） | 文件 `a.txt` 里看不见的另一份内容 | 扩展名为空（`a.exe:b.txt` 不是文本文件）；`normalize`、`relative`、`append` 拒绝。`./C:/a` 因此也被拒绝，不会化简成 `C:/a` |
| 名字以点或空格结尾、`NUL`、`a?` | 去掉结尾的点和空格；`.. ` 不会变成 `..`，不能借此往上走 | 不检查，原样保留。新建时由 §4.2 拒绝，外来的名字先用 `lnv_path_normalize` 检查 |

### 5.2 接口

```c
#define LNV_FILE_PATH_MAX_BYTES 4096u

/*
 * The parts of a path. They look at the text only: the parent of "a/.." is "a". Use lnv_file_path_normalize first if
 * the path can contain "..". '/' at the end does not count: "a/b/" is "a/b".
 */

/** The last part: "a/b.txt" -> "b.txt", "a/b/" -> "b"; empty for a root ("/", "C:/", "//server/share"), for "", and on Windows for "C:" and what is not a path of a file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_name(LnvStr path);
/** Without the dot: "a.tar.gz" -> "gz"; empty for "a", "a." and ".profile" (dots at the start of a name do not count), and on Windows for a name with ':', whose ending says nothing about the file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_extension(LnvStr path);
/** The name without the extension and its dot: "a.tar.gz" -> "a.tar". The whole name if the extension is empty: "a." -> "a.", ".profile" -> ".profile". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_stem(LnvStr path);
/** The path without its last part: "a/b.txt" -> "a", "/a" -> "/", "C:/a" -> "C:/", "//server/share/a" -> "//server/share", "C:a" -> "C:"; empty if that leaves nothing ("a") and if lnv_file_path_name is empty ("/"). @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_parent(LnvStr path);
/** Windows: "C:/a" and "//server/share/a" are absolute; "/a", "C:a", "//server" and devices are not. Elsewhere: starts with '/'. @thread any-thread @ownership Borrows `path`. @return true if absolute. @stability experimental */
LNV_API bool lnv_file_path_is_absolute(LnvStr path);

/**
 * Add '/' if needed (not to an empty path), then `name`, to the path in `path`. `name` can have several parts, and ".."
 * is allowed: check names that come from outside with lnv_path_normalize first. An empty `name` changes nothing.
 * So that joining cannot lead somewhere else entirely, `name` must not start with a separator. On Windows it must not
 * contain ':' either ("C:/a", "C:a", "a:b"), nothing can be added to "C:", and "/" and "??/a" do not become a device.
 * @thread owner-thread (`path` is unsynchronized)
 * @param path  Not checked, apart from "C:".
 * @param name  UTF-8 without U+0000. Can be a part of `path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW. On failure `path` is unchanged.
 * @ownership Borrows `name`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name);

/**
 * The same path in one spelling: '/' only, no "." or empty parts, ".." resolved where possible, no '/' at the end (but
 * "/" and "C:/"), on Windows an upper-case drive letter and no \\?\ prefix. "" becomes ".". ".." above a root is
 * dropped; at the start of a relative path it stays: "a/../../b" -> "../b".
 * Works on the text alone: if a part before ".." is a link, the result can be another place than what the system finds.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, U+0000; on Windows a device, "//server", "C:a", ':' in a
 *         name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out);

/**
 * How to get from the folder `from` to `path`: ("/a/b", "/a/c/d") -> "../c/d"; "." if they are the same.
 * Both must be absolute, or both relative to the same folder, or both start at the root of the current drive ("/a" on
 * Windows). Names are compared exactly, so on a disk that ignores case the way can be longer than needed, but it
 * leads there; on Windows the drive letter, server and share are compared without regard to the case of A-Z.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_NOT_FOUND (there is no way: another drive or share, or `from` starts with more ".."),
 *         LNV_ERR_INVALID_ARGUMENT (one absolute and one not, or as lnv_file_path_normalize), LNV_ERR_LIMIT_EXCEEDED
 *         (a path or the result is longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. Neither path may be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out);

/** Replace '/' by '\' on Windows, for display and for other programs; does nothing elsewhere. @thread owner-thread (`path` is unsynchronized) @ownership Changes `path` in place. @return None. @stability experimental */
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

- 名字开头的点不算扩展名：`.profile`、`..a` 都没有扩展名。
- `normalize`、`relative` 的输入不能是 `out` 的一部分，写错了返回 `INVALID_ARGUMENT`，不会得到乱掉的结果。`append` 可以，与 `lnv_strbuf_append` 相同。
- `append` 不限长度，和 `lnv_strbuf_append` 一样；上限在用这个路径的函数里查。
- 相对路径比较名字时区分大小写：结果可能绕一段（`../../Users/…`），但能走到。NTFS 的大小写规则在磁盘上，字符串计算里不知道。`from` 里有链接时，系统从链接指向的地方算起，就走不到了（实测）；macOS 的 `/tmp`、`/var` 本身就是链接。
- 不做“解析出真实路径”（`realpath`）：判断是不是同一个文件用文件标识（§4.3）。

### 5.3 自然排序

加在 `text.h`，和 `lnv_str_cmp` 并列。

```c
/**
 * Order for names that people read: "track 2" before "track 10". Runs of the digits 0-9 are compared as numbers of any
 * length, A-Z like a-z, everything else by code point. Names that are equal by these rules are ordered byte by byte, so
 * 0 means identical and sorting always gives the same result.
 * Not the order of a language: Chinese is ordered by code point, not by pinyin.
 * @thread any-thread
 * @ownership Borrows both views.
 * @return <0, 0, or >0.
 * @stability experimental
 */
LNV_API int lnv_str_cmp_natural(LnvStr a, LnvStr b);
```

- 数字串先去掉前导零，再比长度，再逐位比，不会溢出。
- 资源管理器（`StrCmpLogicalW`）把“李”排在“张”前面（实测，按拼音），这里按码位，“张”在前。按语言排序对应 Qt 的 `QCollator`，要用系统的排序函数，每个系统不同，应当放在 Platform。它不在本文范围，另立为 `T5-PAR-10`。

## 6. URL

### 6.1 拆分

按 [RFC 3986](https://www.rfc-editor.org/rfc/rfc3986.html) 的语法，不分配内存，结果是指向原串的片段，都没有解码。

```c
#define LNV_URL_MAX_BYTES (1024u * 1024u)

typedef uint32_t LnvUrlFlags;
#define LNV_URL_HAS_AUTHORITY 0x01u   /* "//" was there, even if the host is empty (file:///a) */
#define LNV_URL_HAS_USERINFO  0x02u
#define LNV_URL_HAS_PORT      0x04u   /* `port` is a number; "host:" has none */
#define LNV_URL_HAS_QUERY     0x08u   /* "a?" has an empty query, "a" has none */
#define LNV_URL_HAS_FRAGMENT  0x10u
#define LNV_URL_HOST_IPV6     0x20u   /* `host` was in brackets, which are not part of it; not checked any further */
/*
 * `host` is not plain ASCII: it has letters outside ASCII, or %XX. The name that a browser goes to is another text then: it
 * decodes "%65vil.com" to "evil.com", and a Cyrillic letter can look like "a". So do not compare such a host with a list of
 * names, and be careful with showing it.
 */
#define LNV_URL_HOST_UNICODE  0x40u

/** The parts of a URL, as they are in the text: not decoded. A part that is not there is empty. */
typedef struct LnvUrl {
    LnvUrlFlags flags;
    LnvStr scheme;       /* without ':'; empty: a relative reference */
    LnvStr userinfo;     /* without '@' */
    LnvStr host;
    LnvStr path;
    LnvStr query;        /* without '?' */
    LnvStr fragment;     /* without '#' */
    uint16_t port;       /* 0 without LNV_URL_HAS_PORT; the usual port of a scheme is not filled in */
} LnvUrl;

/**
 * Split a URL or a relative reference ("../a?b"; "" is one, too). Nothing is decoded or changed.
 * Errors are, among others: spaces, ASCII control characters, '\', '"', '<' and '>', '%' without two hex digits, a second '@' in
 * front of the path, a port above 65535. Browsers take '\' for '/', so they would find another host in "https://a\@b/".
 * "C:/music" is a valid URL with the scheme "C": when a text can be a path or a URL, test for a path first
 * (lnv_file_path_is_absolute).
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_LIMIT_EXCEEDED (longer than LNV_URL_MAX_BYTES), LNV_ERR_INVALID_ARGUMENT. After a
 *         failure all of `*out_url` is zero.
 * @ownership The parts are borrowed from `text`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_parse(LnvStr text, LnvUrl *out_url);

/** Compare the scheme without regard to case: lnv_url_scheme_is(&u, "https"). @thread any-thread @ownership Borrows both. @return true if equal. @stability experimental */
LNV_API bool lnv_url_scheme_is(const LnvUrl *url, const char *scheme);

/**
 * The address that `reference` means on the page `base` (RFC 3986 section 5.2, strict): ("http://a/b/c?x", "../g") ->
 * "http://a/g". "." and ".." are taken out of the path, but not "%2E". A `base` that is a folder has to end with '/'.
 * Where the path would begin with "//" and there is no host, "/." is put in front: ("a:/b", "..//c") -> "a:/.//c", because
 * in "a://c" the name "c" would be a host.
 * @thread any-thread
 * @param base Must have a scheme.
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (`base` has no scheme), LNV_ERR_LIMIT_EXCEEDED (also if the result is
 *         longer than LNV_URL_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. Neither text may be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_resolve(LnvStr base, LnvStr reference, LnvStrBuf *out);
```

- **拒绝 `\`**：浏览器把 `https://good.com\@evil.com` 里的 `\` 当 `/`，按 RFC 写的解析器不这么看，两边看到的主机不同，检查就会被绕过。报错最安全。
- 方括号里只检查字符，是不是有效的 IPv6 地址由联网的一方判断。
- **路径、查询、片段里放宽**（2026-12-25 补）：另外收下 `[ ] { } | ^` 和反引号。RFC 3986 不允许，但浏览器不编码它们，`?id[]=1` 这样的地址到处都是，全部拒绝就用不了。主机和用户信息不放宽。`\` 仍然到处拒绝。
- **和浏览器看到的主机仍有不同**：`https:/a.com`、`https:///a.com` 在这里没有主机，浏览器去 `a.com`；`http://0x7f.1/`、`http://2130706433/` 浏览器去 `127.0.0.1`。两种都符合 RFC 3986，所以收下，头文件写明应用要拒绝没有主机的 `http`、`https`。
- **结果路径以 `//` 开头而没有主机**（2026-12-25 补）：`lnv_url_resolve("a:/b", "..//c")` 按 RFC 3986 §5.3 拼出来是 `a://c`，再读一遍 `c` 就成了主机。照 [WHATWG](https://url.spec.whatwg.org/#url-serializing) 的办法写成 `a:/.//c`。
- `lnv_url_resolve` 的结果再拆分，有没有主机、主机是什么，一定和参与计算的那一侧相同；对结果再解析空引用不变，只是去掉片段（RFC 3986 §5.2.2：空引用不带 `base` 的片段）。

### 6.2 国际化域名

**原样保留，并置 `LNV_URL_HOST_UNICODE`；不做 Punycode。**

- 显示、编辑、交给浏览器打开都不需要转换。需要转换的只有真正去连接的一方，`Ext::Net` 用的是系统的网络库，由它转换或拒绝。
- 自己做要带 IDNA 的映射表，并随 Unicode 更新，只有联网的程序用得上。
- 长得像的字符（西里尔字母的 `а`）是显示安全问题。标志位让应用知道这个主机名要小心。
- 主机里有 `%XX` 也置这个标志（2026-12-25 补）。浏览器先解码再连接，`https://%65vil.com/` 去的是 `evil.com`，所以这样的主机名不能拿来和名单比较。标志的意思是“主机名不是照字面的 ASCII”，名字不变。

### 6.3 百分号编码与查询串

```c
#define LNV_URL_KEEP_SLASH    0x1u   /* lnv_url_append_encoded: leave '/' as it is, for a whole path */
#define LNV_URL_PLUS_IS_SPACE 0x2u   /* lnv_url_decode: '+' means a space, as in the query of a web form */
#define LNV_URL_ALLOW_NETWORK 0x4u   /* lnv_url_to_file_path: also shares of other computers */

/**
 * Append `text` to `out` with every byte but A-Z a-z 0-9 - . _ ~ written as %XX. Good for any part of a URL.
 * @thread owner-thread (`out` is unsynchronized)
 * @param text  Any bytes. Must not be a part of `out`.
 * @param flags 0 or LNV_URL_KEEP_SLASH.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW; on failure `out` is unchanged.
 * @ownership Borrows `text`, appends to `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_append_encoded(LnvStrBuf *out, LnvStr text, uint32_t flags);

/**
 * Replace %XX by the byte it stands for. Split a URL first and decode the parts: afterwards nobody can tell a '/' or '&'
 * that belongs to a name from one that separates.
 * @thread any-thread
 * @param flags 0 or LNV_URL_PLUS_IS_SPACE.
 * @return LNV_OK, LNV_ERR_PARSE ('%' without two hex digits), LNV_ERR_INVALID_DATA (the result is not valid UTF-8 or contains
 *         U+0000), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `text` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_decode(LnvStr text, uint32_t flags, LnvStrBuf *out);

/**
 * Take the next "name=value" off the front of `*query`, not decoded: "a=1&b" gives ("a", "1"), then ("b", ""). Empty
 * places are left out: "&&a&" has one parameter. The first '=' separates: "a=b=c" is ("a", "b=c").
 * @thread any-thread
 * @return false when there is no more; then all three are empty.
 * @ownership The parts are borrowed from `*query`.
 * @stability experimental
 */
LNV_API bool lnv_url_next_param(LnvStr *query, LnvStr *out_name, LnvStr *out_value);
```

例子：

```c
LnvUrl u;
LnvStr name, value, rest;
if (lnv_url_parse(lnv_str_from_cstr(link), &u) != LNV_OK || !lnv_url_scheme_is(&u, "https")) return;
rest = u.query;
while (lnv_url_next_param(&rest, &name, &value)) {
    if (lnv_str_eq(name, LNV_STR("q")) && lnv_url_decode(value, LNV_URL_PLUS_IS_SPACE, &text) == LNV_OK)
        search(lnv_strbuf_cstr(&text));
}
```

### 6.4 `file:` 与本地路径

```c
/**
 * "C:/a b.txt" -> "file:///C:/a%20b.txt"; "//server/share/x" -> "file://server/share/x"; "/a" -> "file:///a".
 * The path is normalized as lnv_file_path_normalize does ("\\?\C:\a\..\b" -> "file:///C:/b"), but '/' at the end stays: a
 * folder needs it to be the `base` of lnv_url_resolve.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not absolute, or refused by lnv_file_path_normalize: invalid UTF-8, U+0000, on
 *         Windows a device or ':' in a name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_from_file_path(LnvStr path, LnvStrBuf *out);

/**
 * The path that a file: address means, normalized: with '/' only, without "." and "..", and without '/' at the end. So there
 * and back again gives what lnv_file_path_normalize makes of a path. The query and the fragment are ignored. The host may be
 * missing, empty or "localhost", in capitals or not.
 * Windows: another host is a network share ("file://server/share/x" and the older "file:////server/share/x" are
 * "//server/share/x"). "localhost" is no host in front of a drive ("file://localhost/C:/x" is "C:/x"), and otherwise the
 * share of this computer that "//localhost/share/x" is. To open a file of a share sends the sign-in of the user to that
 * server, so all shares are refused unless `flags` has LNV_URL_ALLOW_NETWORK; do not set it for addresses that come from a
 * document.
 * The result can be any file of this computer: whether the address may be used at all is for the caller to decide.
 * @thread any-thread
 * @param flags 0 or LNV_URL_ALLOW_NETWORK, which changes nothing on other systems than Windows.
 * @return LNV_OK, LNV_ERR_PARSE, LNV_ERR_INVALID_ARGUMENT (not a file: URL, or the path is not absolute or refused by
 *         lnv_file_path_normalize), LNV_ERR_UNSUPPORTED (another host, on Windows only without
 *         LNV_URL_ALLOW_NETWORK; a port or a user name), LNV_ERR_INVALID_DATA (an encoded '/', on Windows also '\'; U+0000
 *         or invalid UTF-8 after decoding), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `url` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_url_to_file_path(LnvStr url, uint32_t flags, LnvStrBuf *out);
```

- 依据 [RFC 8089](https://www.rfc-editor.org/rfc/rfc8089.html)。旧写法 `file:////server/share` 当作网络共享；`file:///C|/x` 拒绝。
- **来回转换得到化简后的路径**（2026-12-25 补）：`lnv_url_from_file_path` 先按 `lnv_file_path_normalize` 化简，`\\?\C:\a\..\b` 是 `file:///C:/b`。末尾的 `/` 保留，因为文件夹的地址要以 `/` 结尾才能当 `lnv_url_resolve` 的 `base`；`lnv_url_to_file_path` 的结果没有末尾的 `/`。
- **`localhost`**（2026-12-25 补，模糊测试找到的）：Windows 上后面是盘符时当作没有主机，否则是名叫 localhost 的电脑上的共享。所以 `//localhost/share/a` 转成 `file://localhost/share/a` 后能转回来；打开它同样会登录，没有 `LNV_URL_ALLOW_NETWORK` 时是 `UNSUPPORTED`。只认 `localhost` 这个词，不分大小写。Windows 自己的 `UrlCreateFromPathW` 会丢掉服务器名（实测得到 `file:///share/a`），转不回来，没有照做。

  | 地址（Windows） | 不给标志 | 给 `LNV_URL_ALLOW_NETWORK` |
  |---|---|---|
  | `file://LOCALHOST/C:/a` | `C:/a` | `C:/a` |
  | `file://localhost/share/a` | `UNSUPPORTED` | `//localhost/share/a` |
  | `file://localhost/C\|/a` | `UNSUPPORTED` | `//localhost/C\|/a`（一个叫 `C\|` 的共享，打不开） |
  | `file://localhost/C:` | `INVALID_ARGUMENT`（`C:` 不是绝对路径） | 同左 |
  | `file://localhost/`、`file://localhost` | `UNSUPPORTED` | `INVALID_ARGUMENT`（没有共享名） |
  | `file://localhost./share/a` | `UNSUPPORTED`（`localhost.` 是别的电脑） | `//localhost./share/a` |
- 查询和片段忽略：文件名里的 `?`、`#` 必须已经编码。
- **拖放的 `text/uri-list`**（2026-12-25 改）：编码一侧和 `lnv_url_append_encoded` 共用逐字节编码的内部函数，前缀仍由它自己写，给别的程序的字节和以前相同。它不化简路径，所以不能直接用 `lnv_url_from_file_path`。解码一侧只共用读 `%XX` 的函数，不换成 `lnv_url_to_file_path`：别的程序给的地址写法不严（没有编码的空格），换了就拖不进来。
- `lnv_image_fetch_file` 加上 `lnv_url_decode`：`file:///my%20cover.png` 以前找的是名字里真的有 `%20` 的文件（`KI-2051`）。它的地址是相对资源根的（`file://cover.png`），不是本地路径，所以不能换成 `lnv_url_to_file_path`。

## 7. 文件类型

```c
#define LNV_MIME_SNIFF_BYTES 512u   /* the start of a file that these functions can make use of; what is behind it is not read */

/**
 * By the extension of a file name or path (lnv_file_path_extension), without regard to case: "a.JPG" -> "image/jpeg". Opens
 * nothing, so it is the one for long lists.
 * @thread any-thread
 * @return A MIME type, or NULL if the extension is not in the table.
 * @ownership Borrows `name`; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_from_name(LnvStr name);

/**
 * By the first bytes; pass LNV_MIME_SNIFF_BYTES, or the whole file if it is shorter. Text is "text/plain" in any encoding
 * without binary bytes (control characters other than tab, line ends, form feed and escape), also UTF-16 with a byte order
 * mark. Not told apart here, because the start does not say it: HTML, XML, scripts and other kinds of text; MP3 without a tag
 * in front (NULL).
 * @thread any-thread
 * @return A MIME type, or NULL for unknown binary data and for no data.
 * @ownership Borrows `data`; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_from_data(const void *data, size_t size);

/**
 * By both. The contents decide; the name only picks the exact type where the contents cannot tell (a .docx is a ZIP file, JSON
 * is text, audio and video share the MP4 container, the start of an MP3 file is hardly to be told from noise). A file whose
 * contents contradict its name gets the type of its contents: "photo.png" with JPEG data is "image/jpeg", with unknown data
 * NULL. An empty file gets the type of its name.
 * @thread any-thread
 * @param data As for lnv_mime_from_data.
 * @return A MIME type or NULL.
 * @ownership Borrows both; the result has static storage.
 * @stability experimental
 */
LNV_API const char *lnv_mime_detect(LnvStr name, const void *data, size_t size);
```

例子：

```c
if (e.type == LNV_FILE_TYPE_FILE) {
    const char *mime = lnv_mime_from_name(lnv_str_make(e.name, e.name_len));   /* for a long list: no file is opened */
    icon = mime == NULL ? ICON_FILE : strncmp(mime, "image/", 6) == 0 ? ICON_IMAGE : strncmp(mime, "audio/", 6) == 0 ? ICON_AUDIO : ICON_FILE;
}
```

- **表里有什么**（76 个扩展名，完整的表在下面）：框架自己能读的（PNG、JPEG、WAV、FLAC、MP3、Ogg、MP4/M4A、AAC、IVF、SRT、VTT、TTF/OTF/TTC、glTF、OBJ），计划要读的（GIF、WebP、BMP、ICO、TIFF、AVIF、HEIC、SVG），以及到处都会碰到的（MKV/WebM、MOV、AVI、WOFF/WOFF2、ZIP、7z、RAR、gzip、xz、bzip2、zstd、tar、PDF、Office 和 EPUB、纯文本、Markdown、CSV、JSON、XML、HTML、CSS、JS、YAML）。新的条目要有框架内的读者，或者在至少两类软件里用得到。
- 判断文本用 [WHATWG](https://mimesniff.spec.whatwg.org/) §3 的“二进制字节”定义，并认 UTF-8、UTF-16 的字节顺序标记。所以 GBK 的歌词文件也是 `text/plain`，编码是另一回事。
- **不从内容判断 HTML、XML、脚本**，只认扩展名。同一份规范 §7.2 也要求这样：把普通文本当网页打开有安全风险。
- MP3 没有 ID3 标签时只有 11 位同步标记，太容易认错，名字也是 `.mp3` 才算。同样要名字相符的（2026-12-25 补）：`.aac` 的同步标记；`ID3` 开头的 `.aac`、`.flac`（有的软件会在前面写这种标签）；没有 `ftyp` 的老 `.mov`。
- 内容认不出就是 NULL，不看名字，没有例外（2026-12-25 补）。没有 `ustar` 标记的老 `.tar` 因此是 NULL。
- 先看是不是文本，再看文件头：一篇以 `RIFF` 开头的文章仍然是文本。文本里只认 `%PDF-` 和 `WEBVTT`。
- 类型名用 [IANA 登记的](https://www.iana.org/assignments/media-types/media-types.xhtml)，没有登记的用 [freedesktop 的数据库](https://gitlab.freedesktop.org/xdg/shared-mime-info)里的（2026-12-25 补）。所以 `.wav` 是 `audio/vnd.wave`：IANA 没有登记它，也没有登记常见的 `audio/wav`，后者在 freedesktop 那里是别名。比较大类（`audio/`）的程序不受影响。
- 没有 `is_image` 之类的函数，比较 `image/` 前缀即可。
- 表是只读数据，不含指针，不需要启动时初始化。图片和媒体模块仍用自己的判断来选解码器；加一个测试，保证它们能解码的样例在这里也认得出。

不读系统注册表和 `/usr/share/mime`：结果会随机器而变，而且启动时要读文件。

完整的表（2026-12-25 补，由 `src/core/mime.c` 整理）。“看名字”：内容只能说出大类，名字相符时取名字的类型，否则是大类自己的类型（ZIP、OLE、纯文本、MP4、Ogg、Matroska）。

| 类型 | 扩展名 | 内容 | 名字的来源 |
|---|---|---|---|
| `image/png` | `.png` | `89 PNG 0D 0A 1A 0A` | IANA |
| `image/jpeg` | `.jfif` `.jpeg` `.jpg` | `FF D8 FF` | IANA |
| `image/gif` | `.gif` | `GIF87a`、`GIF89a` | IANA |
| `image/webp` | `.webp` | `RIFF`，第 8 字节 `WEBP` | IANA |
| `image/bmp` | `.bmp` | `BM`，第 6–9 字节是 0，第 14 字节起的头长度是 12、40、52、56、64、108、124 之一 | IANA |
| `image/vnd.microsoft.icon` | `.ico` | `00 00 01 00` | IANA |
| `image/tiff` | `.tif` `.tiff` | `II*`、`MM*`，BigTIFF 的 `II+`、`MM+` | IANA |
| `image/avif` | `.avif` | `ftyp` 的品牌里有 `avif`、`avis` | IANA |
| `image/heic` | `.heic` | `ftyp` 的品牌里有 `heic`、`heix` | IANA |
| `image/heif` | `.heif` | `ftyp` 主品牌 `mif1`、`msf1`，没有上面两种 | IANA |
| `image/svg+xml` | `.svg` | 文本，看名字 | IANA |
| `audio/vnd.wave` | `.wav` | `RIFF`、`RIFX`、`RF64`，第 8 字节 `WAVE` | freedesktop |
| `audio/flac` | `.flac` | `fLaC`；`ID3` 开头且名字是 `.flac` | IANA |
| `audio/mpeg` | `.mp3` | `ID3`；同步标记且名字是 `.mp3` | IANA |
| `audio/ogg` | `.oga` `.ogg` `.opus` | `OggS` | IANA |
| `audio/aac` | `.aac` | ADTS 同步标记或 `ID3`，且名字是 `.aac` | IANA |
| `audio/mp4` | `.m4a` `.m4b` | `ftyp` 主品牌 `M4A`、`M4B`；其余 MP4 看名字 | IANA |
| `audio/matroska` | `.mka` | EBML 头，看名字 | IANA |
| `video/ogg` | `.ogv` | `OggS`，第一个流是 Theora；其余看名字 | IANA |
| `video/mp4` | `.m4v` `.mp4` | `ftyp`，不是上面和下面的品牌 | IANA |
| `video/quicktime` | `.mov` | `ftyp` 主品牌 `qt`；没有 `ftyp` 的老文件（第 4–7 字节 `moov`、`mdat`、`wide`、`free`、`skip`）且名字是 `.mov` | IANA |
| `video/matroska` | `.mkv` | EBML 头 | IANA |
| `video/webm` | `.webm` | EBML 头，前 512 字节里 DocType 是 `webm` | freedesktop |
| `video/vnd.avi` | `.avi` | `RIFF`，第 8 字节 `AVI ` | freedesktop |
| `video/x-ivf` | `.ivf` | `DKIF` | 两边都没有 |
| `font/ttf` | `.ttf` | `00 01 00 00` | IANA |
| `font/otf` | `.otf` | `OTTO` | IANA |
| `font/collection` | `.ttc` | `ttcf` | IANA |
| `font/woff` | `.woff` | `wOFF` | IANA |
| `font/woff2` | `.woff2` | `wOF2` | IANA |
| `model/gltf+json` | `.gltf` | 文本，看名字 | IANA |
| `model/gltf-binary` | `.glb` | `glTF` | IANA |
| `model/obj` | `.obj` | 文本，看名字 | IANA |
| `model/mtl` | `.mtl` | 文本，看名字 | IANA |
| `application/zip` | `.zip` | `PK 03 04`、`PK 05 06` | IANA |
| `application/x-7z-compressed` | `.7z` | `7z BC AF 27 1C` | freedesktop |
| `application/vnd.rar` | `.rar` | `Rar! 1A 07` | IANA |
| `application/gzip` | `.gz` `.tgz` | `1F 8B 08` | IANA |
| `application/x-xz` | `.xz` | `FD 7zXZ 00` | freedesktop |
| `application/x-bzip2` | `.bz2` | `BZh1`–`BZh9`，后面是块标记 | freedesktop |
| `application/zstd` | `.zst` | `28 B5 2F FD` | IANA |
| `application/x-tar` | `.tar` | 第 257 字节 `ustar`；没有这个标记的老 tar 认不出 | freedesktop |
| `application/pdf` | `.pdf` | `%PDF-` | IANA |
| `application/vnd.openxmlformats-officedocument.wordprocessingml.document` | `.docx` | ZIP，看名字 | IANA |
| `application/vnd.openxmlformats-officedocument.spreadsheetml.sheet` | `.xlsx` | ZIP，看名字 | IANA |
| `application/vnd.openxmlformats-officedocument.presentationml.presentation` | `.pptx` | ZIP，看名字 | IANA |
| `application/x-ole-storage` | — | `D0 CF 11 E0 A1 B1 1A E1` | freedesktop |
| `application/msword` | `.doc` | OLE，看名字 | IANA |
| `application/vnd.ms-excel` | `.xls` | OLE，看名字 | IANA |
| `application/vnd.ms-powerpoint` | `.ppt` | OLE，看名字 | IANA |
| `application/vnd.oasis.opendocument.text` | `.odt` | 同 EPUB；没有 `mimetype` 时是 ZIP，看名字 | IANA |
| `application/vnd.oasis.opendocument.spreadsheet` | `.ods` | 同 EPUB；没有 `mimetype` 时是 ZIP，看名字 | IANA |
| `application/vnd.oasis.opendocument.presentation` | `.odp` | 同 EPUB；没有 `mimetype` 时是 ZIP，看名字 | IANA |
| `application/epub+zip` | `.epub` | ZIP，第一个文件是没有压缩的 `mimetype`，内容就是类型名 | IANA |
| `text/plain` | `.log` `.txt` | 没有二进制字节，或有 UTF-8、UTF-16 的字节顺序标记 | IANA |
| `text/markdown` | `.md` | 文本，看名字 | IANA |
| `text/csv` | `.csv` | 文本，看名字 | IANA |
| `text/html` | `.htm` `.html` | 文本，看名字 | IANA |
| `text/css` | `.css` | 文本，看名字 | IANA |
| `text/javascript` | `.js` `.mjs` | 文本，看名字 | IANA |
| `text/vtt` | `.vtt` | `WEBVTT` 后面是空白或结束 | IANA |
| `application/x-subrip` | `.srt` | 文本，看名字 | freedesktop |
| `application/json` | `.json` | 文本，看名字 | IANA |
| `application/xml` | `.xml` | 文本，看名字 | IANA |
| `application/yaml` | `.yaml` `.yml` | 文本，看名字 | IANA |

## 8. 常用文件夹与回收站（Platform）

### 8.1 常用文件夹

```c
/* include/lunivect/folders.h */
typedef uint32_t LnvFolder;
#define LNV_FOLDER_CONFIG     1u    /* settings of the application */
#define LNV_FOLDER_DATA       2u    /* everything else it keeps: databases, downloaded models */
#define LNV_FOLDER_CACHE      3u    /* can be deleted at any time */
#define LNV_FOLDER_TEMP       4u
#define LNV_FOLDER_HOME       5u
#define LNV_FOLDER_DESKTOP    6u
#define LNV_FOLDER_DOCUMENTS  7u
#define LNV_FOLDER_DOWNLOADS  8u
#define LNV_FOLDER_MUSIC      9u
#define LNV_FOLDER_PICTURES   10u
#define LNV_FOLDER_VIDEOS     11u
#define LNV_FOLDER_PROGRAM    12u   /* where the executable is; macOS: the Resources folder of the application bundle */

/**
 * Path of a well-known folder: absolute, with '/', none at the end. The folder may not exist yet; before writing to
 * CONFIG, DATA or CACHE call lnv_fs_make_dir with LNV_FS_PARENTS | LNV_FS_PRIVATE.
 * @thread any-thread (Android: platform thread)
 * @param platform Needed on Android only; may be NULL elsewhere.
 * @param app_id   As in LnvSingleInstanceDesc ("com.example.player"): 1 to 128 letters, digits, '.', '_' and '-', no '.' at
 *                 the end, and no name that Windows reserves ("con"). CONFIG, DATA and CACHE get a folder of this name;
 *                 ignored for the others.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (the user has no such folder), LNV_ERR_UNSUPPORTED (this system has none),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (the path is not valid Unicode), LNV_ERR_LIMIT_EXCEEDED (it is
 *         longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_PRECONDITION (`platform` is not one of an activity).
 * @ownership Borrows `platform` and `app_id`, writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_folder_path(LnvPlatform *platform, LnvFolder folder, const char *app_id, LnvStrBuf *out);
```

```c
LnvStrBuf path;
lnv_strbuf_init(&path, NULL);
LnvResult r = lnv_folder_path(platform, LNV_FOLDER_CONFIG, "com.example.player", &path);
if (r == LNV_OK) r = lnv_fs_make_dir(lnv_strbuf_cstr(&path), LNV_FS_PARENTS | LNV_FS_PRIVATE);
if (r == LNV_OK) r = lnv_file_path_append(&path, LNV_STR("settings.json"));
if (r == LNV_OK) r = lnv_settings_load_file(settings, LNV_SETTINGS_LAYER_USER, lnv_strbuf_cstr(&path), NULL);
lnv_strbuf_destroy(&path);
```

`app_id` 由函数拼进去，不留给应用拼：Windows 上 `DATA` 和 `CACHE` 的上级是同一个文件夹，各自拼名字会混在一起。

| | Windows（`SHGetKnownFolderPath`） | macOS（[`sysdir`](https://keith.github.io/xcode-man-pages/sysdir.3.html)，不需要额外的框架） | Linux | Android |
|---|---|---|---|---|
| `CONFIG` | `RoamingAppData/<id>` | `~/Library/Application Support/<id>` | [`$XDG_CONFIG_HOME`](https://specifications.freedesktop.org/basedir/latest/) 或 `~/.config`，加 `/<id>` | `internalDataPath` |
| `DATA` | `LocalAppData/<id>/data` | 同上 | `$XDG_DATA_HOME` 或 `~/.local/share` | `internalDataPath` |
| `CACHE` | `LocalAppData/<id>/cache` | `~/Library/Caches/<id>` | `$XDG_CACHE_HOME` 或 `~/.cache` | `Context.getCacheDir()` |
| `TEMP` | `GetTempPath2W`，没有时 `GetTempPathW` | `confstr(_CS_DARWIN_USER_TEMP_DIR)` | `$TMPDIR` 或 `/tmp` | 同 `CACHE` |
| 桌面、文档、下载等 | 对应的已知文件夹 | `sysdir` | `user-dirs.dirs` | `LNV_ERR_UNSUPPORTED`，用文件选择框 |
| `PROGRAM` | `GetModuleFileNameW` | `_NSGetExecutablePath`，在 `.app` 里换成 `Resources` | `/proc/self/exe` | `LNV_ERR_UNSUPPORTED` |

- XDG 变量里的相对路径按规范当作没有设置。`user-dirs.dirs` 自己解析：只认 `XDG_…_DIR="$HOME/…"` 和 `="/…"` 两种行，不执行脚本；指向家目录本身表示用户关掉了这一项，返回 `LNV_ERR_NOT_FOUND`。文件的确切写法[项目页面](https://wiki.freedesktop.org/Software/xdg-user-dirs/)没有写全，照 [`xdg-user-dir-lookup.c`](https://sources.debian.org/src/xdg-user-dirs/0.18-1/xdg-user-dir-lookup.c/) 的规则：行首、`=` 两边可以有空格和制表符；`\x` 就是 `x`；同一项写了几次时最后一次算数；写坏的行跳过。没有这一项时返回 `LNV_ERR_NOT_FOUND`，只有桌面是 `$HOME/Desktop`（那份源码也这样）。
- `app_id` 只收 `LnvSingleInstanceDesc` 收的那些字符，每个系统都一样：在 Linux 上能用的名字换到 Windows 上不会失败。`LnvAppDesc` 里没有这个字段，本文原来写错了。
- 任务书没有列的 `HOME`、`MUSIC`、`PICTURES`、`VIDEOS`、`PROGRAM`：前四个每个系统只多一行表；`PROGRAM` 是应用找自己资源文件的起点，现在每个应用都要自己写三份。
- `lnv_platform_android_app_data_dir` 保留，这里调用它。
- Windows 上和老接口 `SHGetFolderPathW`、`GetTempPathW` 的结果对照过，Linux 上用临时的环境变量和 `user-dirs.dirs` 测过。macOS 没有测试；iOS 随 `T7-IOS-01` 验证。

### 8.2 回收站

**建议做，放在最后一个 PR**，可以单独砍掉。

- 好处：用户在应用里点“删除”时应该能找回来，播放器、图片、笔记、IDE 都需要。每个系统的做法不同，Linux 上要按规范写三步文件操作，应用很难写对。
- 坏处：约 3 KB 代码；Windows 要用 COM；Linux 只能自己实现规范。

```c
/**
 * Move a file, a link (not what it leads to) or a folder with everything in it to the trash of the user. Never deletes for
 * good: where there is no trash, or it does not take this, it returns LNV_ERR_UNSUPPORTED and leaves the file alone; the
 * application can then ask the user. That is so for: Android and iOS; many network drives; Flatpak and Snap, whose trash
 * the user would never see; a file or folder larger than the whole trash; what is in the trash already. Windows also: a
 * user who has turned the recycle bin off; a name in the path that ends with '.' or ' '; on many volumes a path of more
 * than 259 characters.
 * Linux: only what the trash itself lists counts as in it already. A file in a folder that is there is taken out of that
 * folder, and without the records in the folder "info" the user cannot restore anything: do not pass paths in there.
 * Shows no dialog. Windows: Explorer cannot undo it, but the user can restore the file from the recycle bin.
 * @thread any-thread (blocks)
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program uses it, or
 *         something is mounted there), LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: the root of a volume),
 *         LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_move_to_trash(const char *path);
```

- **Windows**：[`ITransferSource::RecycleItem`](https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-itransfersource-recycleitem)（从上级文件夹的 `BHID_Transfer` 取得），在自己的 STA 线程上。它只做“放进回收站”这一步，做不到就返回错误，不会改成直接删除。

  本文原来写的是 `IFileOperation`，用 `PreDeleteItem` 拦住直接删除。2026-12-25 的探针（Windows 11 26300）说明它会丢文件：

  | 情形 | `IFileOperation` 加 `PreDeleteItem` | `RecycleItem` |
  |---|---|---|
  | 比回收站上限还大的文件（60 GB 稀疏文件，上限 42 GB） | 标志和平常一样，结果是成功，**文件被直接删掉** | `COPYENGINE_E_RECYCLE_SIZE_TOO_BIG`，文件还在 |
  | 总共比上限大的文件夹 | 拦得住 | 同上 |
  | 网络共享 | 拦得住 | `COPYENGINE_E_RECYCLE_BIN_NOT_FOUND`，还在 |
  | 260 个字符起的路径 | 拦得住 | `COPYENGINE_E_RECYCLE_PATH_TOO_LONG`，还在。有短文件名（8.3）的卷收得下，记录里是 `\\?\C:\…`，用外壳的还原动作能还原（实测到 300 个字符） |
  | 已经在回收站里的 | 没有试 | `COPYENGINE_E_RECYCLE_FORCE_NUKE`，还在 |
  | 别的程序开着、没有删除权限（文件夹里有一个这样的也算） | 不动 | 不动 |
  | 目录联接、符号链接 | 只移走链接 | 只移走链接 |
  | 文件夹，用时 | 约 700 毫秒 | 约 10 毫秒 |

  `FOF_WANTNUKEWARNING` 会弹对话框，不能用。代价：资源管理器里不能用 Ctrl+Z 撤销，用户要从回收站还原。

  用户设了“不将文件移到回收站”时 `RecycleItem` 返回错误，文件还在（2026-12-25 在 GitHub 的 Windows Server 2025 上核实；Windows 10、11 没有核实）。仍然按最坏的情况写：动手前先查这个卷的设置（注册表 `Explorer\BitBucket\Volume\{卷}` 的 `NukeOnDelete`，策略 `NoRecycleFiles`），设了就返回 `LNV_ERR_UNSUPPORTED`；查不出是哪个卷时（网络盘）也这样。有一个用例真的改这项设置，只在 GitHub 的 CI 机器上跑。

  外壳把 `d.`、`d `（末尾是空格）当成 `d`，会移走另一个文件；所以路径里任何一段以 `.` 或空格结尾就返回 `LNV_ERR_UNSUPPORTED`；再用 §4.3 的文件号核对外壳找到的是不是同一个（`CON`、`NUL` 靠它）。只核对文件号不够：两个名字是同一个文件的硬链接时，文件号相同，会移走另一个名字。
- **macOS**：[`NSFileManager trashItemAtURL:`](https://developer.apple.com/documentation/foundation/filemanager/trashitem(at:resultingitemurl:))，用 C 调 Objective-C 运行时，没有在 macOS 上测试。iOS 不调用它，返回 `LNV_ERR_UNSUPPORTED`。
- **Linux**：[freedesktop 回收站规范](https://specifications.freedesktop.org/trash/latest/)：先独占新建 `.trashinfo`，再改名移入。和家目录在同一个卷上的文件用 `$XDG_DATA_HOME/Trash`；它用不了（比如没有写权限）就返回 `LNV_ERR_UNSUPPORTED`，不改去根目录建一个。别的卷用该卷顶层的 `.Trash/$uid`（检查不是链接、有粘滞位）或 `.Trash-$uid`，都不行就返回 `LNV_ERR_UNSUPPORTED`，不跨卷复制。改名不成就删掉 `.trashinfo`。突然断电可能丢掉刚写的 `.trashinfo`，文件仍在回收站的 `files` 里，所以不为它落盘。规范里的 `directorysizes` 是可有可无的缓存，不写。
- **Flatpak 和 Snap**（有 `/.flatpak-info`，或设了环境变量 `SNAP`）：返回 `LNV_ERR_UNSUPPORTED`。沙箱的 `XDG_DATA_HOME` 是应用私有的，文件会进到用户看不见的回收站。要改走桌面门户（`org.freedesktop.portal.Trash`），见 KI-2056。

## 9. 错误码与上限

### 9.1 错误码

新增一个：

```c
    X(LNV_ERR_NO_SPACE, -20, "no space left on the volume")
```

磁盘满是用户自己能解决的错误，必须和别的读写错误分开说。现有的码里没有合适的：`LNV_ERR_IO` 太笼统，`LNV_ERR_LIMIT_EXCEEDED` 在同一个函数里已经表示路径太长。只在列表末尾加一项，不影响已有的值。

文件函数的换算（Windows 错误号；POSIX errno）：

| 结果 | Windows | POSIX |
|---|---|---|
| `NOT_FOUND` | 2、3、53、67、1921 | `ENOENT`、`ENOTDIR`；跟随链接时的 `ELOOP`（链接绕圈） |
| `ACCESS_DENIED` | 5、19 | `EACCES`、`EPERM`、`EROFS` |
| `BUSY` | 32、33、303、1224 | `EBUSY`、`ETXTBSY` |
| `ALREADY_EXISTS` | 80、183 | `EEXIST` |
| `PRECONDITION`（种类不对，文件夹不空） | 145、267 | `EISDIR`、`ENOTEMPTY`；不跟随链接时的 `ELOOP` |
| `UNSUPPORTED` | 1、17、50 | `EXDEV`、`ENOTSUP`、`EOPNOTSUPP` |
| `NO_SPACE` | 39、112、223、1295 | `ENOSPC`、`EDQUOT`、`EFBIG` |
| `INVALID_ARGUMENT` | 87、123 | `EINVAL`、`EILSEQ` |
| `LIMIT_EXCEEDED` | 4、206 | `ENAMETOOLONG`、`EMFILE`、`ENFILE` |
| `OUT_OF_MEMORY` | 8、14 | `ENOMEM` |
| `CANCELLED` | 1235 | — |
| `IO` | 其余 | 其余 |

`ENOTDIR` 有两种意思：路径中间有一段不是文件夹，或者要打开的本身不是文件夹（带 `O_NOFOLLOW` 时链接也报它，Linux 实测；别的系统可能报 `ELOOP`，同样处理）。后一种要再看一次路径本身，存在就换成 `PRECONDITION`。

已有的 `lnv_fs_read_all` 等函数保持原来的换算（“正被别的程序使用”是 `ACCESS_DENIED`），它们的头注释已经是稳定承诺。`EINTR` 在内部重试。

### 9.2 上限

| 上限 | 默认 | 可以调到 | 超出时 |
|---|---|---|---|
| JSON 原文 | 16 MiB | 1 GiB | `LIMIT_EXCEEDED`，分配之前 |
| JSON 深度（读） | 64 | 1024 | 同上，带位置 |
| JSON 值和键的总数 | 1 048 576 | 67 108 864 | 同上，分配之前 |
| JSON 数字的长度 | 127 字符 | — | `LIMIT_EXCEEDED`，带位置 |
| JSON 深度（写） | 64 | — | `LIMIT_EXCEEDED` |
| 路径 | 4096 字节；macOS、iOS 的系统只收 1023 | — | `LIMIT_EXCEEDED` |
| 删除文件夹的深度 | 128 | — | `LIMIT_EXCEEDED`，已经删掉的不恢复 |
| URL | 1 MiB | — | `LIMIT_EXCEEDED` |
| 识别类型时看的字节 | 512 | — | 后面的不看 |
| `user-dirs.dirs` | 64 KiB | — | 当作没有 |

## 10. 体积

**没用到的部分为零**，靠四条，都已经是仓库的规矩：

1. 每个函数单独成段，发布版由链接器去掉没有引用的（MSVC `/Gy` + `/OPT:REF`，ELF `--gc-sections`，Apple `-dead_strip`）。实测（动态 CRT）：只调用 `lnv_version` 的程序静态链接现在的 `lunivect_core.lib`，10.5 KB，里面没有任何 `lnv_json`、`lnv_settings`、`lnv_fs` 符号；用了 `lnv_fs_read_all` 的是 16.5 KB，仍然没有 JSON。
2. 没有启动时初始化，没有把所有功能登记在一起的表。MIME 表只有 `mime.c` 引用。
3. 读和写、复制和删除文件夹分成不同的源文件，互不引用。
4. `shell32`、`ole32` 只由 Platform 的 `folders.c`、`trash_win32.c` 引用。

动态库 `liblunivect` 导出全部函数，会增加下表的总和。

预算（x64、MSVC Release，代码加只读数据）。参照：现在的 `core_json_internal.c` 775 行是 7.2 KB 代码，`fs.c` 的 Windows 部分是 7.0 KB。

| 部分 | 预算 | 说明 |
|---|---|---|
| JSON 读 | 6.5 KB | 取代现有的 7.2 KB（读写合计） |
| JSON 写 | 3 KB | 已经用设置存储的程序，读写合计净增不超过 2.5 KB |
| 路径转换、文件信息、列目录 | 4 KB | 路径转换从文件监视搬来 |
| 新建、改名、删除、空间、当前文件夹 | 3 KB | |
| `lnv_fs_write_all` | 2 KB | 从设置存储搬来，用设置存储的程序净增约 0 |
| 复制文件 | 2.5 KB | |
| 删除整个文件夹 | 2 KB | |
| 路径字符串、自然排序 | 3 KB | 实测 4.7 KB（路径 4.3，排序 0.4）。Windows 的各种路径形式（§5.1 的表）占 1.3 KB，参数检查的文字和调用占 0.3 KB，定预算时都没有算进去 |
| URL | 5 KB | 拖放改用它之后减少约 0.7 KB。实测见下表 |
| MIME | 1.5 KB + 表 3 KB | 表超过 3 KB 就要删条目 |
| 常用文件夹 | 2.5 KB | 实测见下表 |
| 回收站 | 3 KB | 实测见下表 |
| **全部都用** | **41 KB** | |

已实现部分的实测（全部函数都引用时，链接后的代码加只读数据，不含异常展开表）：

| 部分 | 预算 | 实测 | 说明 |
|---|---|---|---|
| JSON 读 | 6.5 KB | 6.8 KB | 超 0.3 KB：参数检查的文字和出错说明占 0.7 KB |
| JSON 写 | 3 KB | 3.6 KB | 超 0.6 KB：抄写已有的值 0.6 KB，检查调用顺序 0.6 KB |
| 用设置存储的程序，净增 | 2.5 KB | 2.1 KB | 含展开表；设置存储自己的代码和只读数据少了 1.3 KB |
| 新建、改名、删除、空间、当前文件夹 | 3 KB | 3.2 KB | |
| `lnv_fs_write_all` | 2 KB | 4.0 KB | 超 2 KB：找出链接指向哪里占 2.2 KB，预算漏了这一段。用设置存储的程序净增 1.6 KB，换来链接按系统的规则走（以前会写错文件，见 §4.6 的表） |
| 复制文件 | 2.5 KB | 1.8 KB | 与保存共用的部分算在上一行；单独用是 2.5 KB。第 4 个 PR 把保存拆成“打开、写、写完”三步给资源包用，`lnv_fs_write_all` 和设置存储各多 0.3 KB |
| 删除整个文件夹 | 2 KB | 2.8 KB | 超 0.8 KB：旧版 Windows 的删除方式和只读属性 0.4 KB，给出的路径是不是真的文件夹、错误的先后 0.3 KB，别人先删掉的情形 0.1 KB |
| 路径转换、文件信息、列目录 | 4 KB | 4.5 KB | 超 0.5 KB：参数检查的文字和调用占 0.4 KB。另外用到路径化简 2.1 KB（算在“路径字符串”里）。长路径让只用 `lnv_fs_read_all` 的程序多 0.7 KB；用设置存储的少 0.7 KB |
| URL | 5 KB | 6.3 KB | 超 1.3 KB：`file:` 和本地路径互转 1.6 KB（Windows 的盘符、共享、localhost），定预算时少算了；参数检查的文字 0.3 KB。只用 `lnv_url_parse` 的程序是 2.0 KB。另外用到路径化简 2.7 KB（算在“路径字符串”里） |
| 只用拖放列表的程序，净增 | −0.7 KB | +0.2 KB | 拖放自己的代码少了 0.3 KB，共用的编码和字符表是 0.5 KB。两样都用的程序少 0.3 KB。前缀和解码仍是它自己的（§6.4），所以没有少那么多 |
| MIME | 1.5 KB + 表 3 KB | 2.5 KB + 表 2.2 KB | 合计超 0.2 KB。代码主要是读 MP4 的品牌、ZIP 里的 `mimetype`、RIFF、Ogg、EBML 的第二层 |
| 常用文件夹 | 2.5 KB | 1.4 KB | 另外用到路径化简等，程序共增 2.2 KB |
| 回收站 | 3 KB | 2.9 KB | 查“不移到回收站”的设置占 1.1 KB。还没有用过线程的程序另加 1.6 KB |

每个 PR 附 `Perf and size report` 的增量，超出预算要说明原因。第一个 PR 加一项检查：最小程序的链接映射里不能出现这些新函数。

## 11. 与 Qt 对照

| Qt | 有 | 没有，为什么 |
|---|---|---|
| `QJsonDocument`、`QJsonObject`、`QJsonValue` | 解析（带位置）、取值、遍历、紧凑和缩进输出 | 可以修改的树、`QVariant` 转换：§3.4。比 Qt 多：注释和尾逗号、重复键检查、`uint64_t`、写到回调 |
| `QCborValue` | — | `qt6.md` 已定不做 |
| `QDir`、`QDirIterator`、`QDirListing` | 列目录、建、删、改名、当前文件夹、整个文件夹删除 | 名字过滤和排序：应用在循环里自己比较，排序用 §5.3。递归遍历：§4.4 的例子。更改当前文件夹：影响整个进程，不提供 |
| `QFileInfo` | 类型、大小、修改时间、隐藏、只读、链接、是否同一文件；名字的各部分 | 所有者、组、创建和访问时间、可执行、链接目标、真实路径：少数软件用 |
| `QFile::copy/rename/remove`、`QSaveFile` | 有，另有进度、取消和一步替换 | 边写边存：`T5-REF-02` |
| `QStandardPaths`、`QStorageInfo` | 12 个常用文件夹、可用空间 | 多个候选位置、查找可执行文件、列出所有卷 |
| `QFile::moveToTrash` | 有 | 不返回在回收站里的位置 |
| `QUrl`、`QUrlQuery` | 拆分、相对引用、编码解码、参数遍历、`file:` 互转 | 逐项修改：用 §6.3 拼。Punycode：§6.2。猜测用户输入（`fromUserInput`）：每个应用的规则不同 |
| `QMimeDatabase` | 按名字、按内容、两者结合 | 类型的继承关系、说明文字、图标名、通配规则、系统数据库：框架用不到，表会大很多 |
| `QCollator`（数字模式） | 数字排序 | 按语言排序：§5.3 |

## 12. 测试

1. **JSON 读**：RFC 8259 每条规则的正例和反例，每个错误核对行列（含 `\r\n`、多字节字符、BOM）；数字的边界（`INT64_MIN`、`UINT64_MAX` 及其 ±1、2^53 ±1、`-0`、`1e400`、127 和 128 个字符）；每个上限的临界值；逐个失败的内存分配；1024 层深；多线程同时读（TSan）。
2. **JSON 写**：每种不允许的调用顺序；错误之后全部调用无效，缓冲回到原长；随机 `double` 100 万个写出再读回逐位相同；`LC_NUMERIC` 换成逗号小数的地区结果不变。
3. **迁移**：设置、快捷键、停靠布局现有的测试全部不改就通过；用旧版写出的文件做样本，读入结果相同。
4. **文件**：参照模型加真实文件夹的随机操作（`RFC-0035` 的办法），固定种子。脚本用例：长路径、保留名、结尾的点和空格、`a:b`、只读、被占用、链接和目录联接、只改大小写、跨卷（Linux 用 `/dev/shm`；Windows 用 WSL 共享，设了 `LNV_TEST_WSL` 才跑，CI 上没有就注明跳过原因）、名字不合法的条目、磁盘满（Linux 用小的 tmpfs，挂在 `/tmp/lnv_small_volume` 才跑）、取消复制后没有残留。每个系统调用的失败注入。测试不从环境变量或命令行取路径。
5. **中途换掉**：一个线程不停地把子文件夹和链接对调，另一个线程反复 `lnv_fs_remove_tree`、`lnv_fs_copy_file`；外面的哨兵文件必须一个不少。
6. **断电**：`lnv_fs_write_all` 在每一步之后强行结束进程，文件要么是旧的要么是新的，临时文件不影响下次保存。
7. **路径**：两种规则在每个系统上都跑，结果与另写的一份简单实现相同（15 种片段的全部 4 段组合，加 20 万个随机路径）。Windows 上普通的绝对路径与 `GetFullPathNameW` 的结果相同。`normalize` 做两次与一次相同；`relative` 的结果接回去等于原路径；自然排序的反对称和传递性用随机三元组检查。
8. **URL**：RFC 3986 §5.4 的全部例子；路径 → URL → 路径不变；与 `drag_out.c` 现有的编码测试结果相同。
9. **类型**：图片和媒体测试里的样例全部认得出；每个文件头截短到 0..n 字节不越界。

**fuzz 目标**（ASan + UBSan）：

| 目标 | 检查 |
|---|---|
| `json_read` | 不崩溃、内存不超过 §3.1 的公式；读到的树用写入器写出、再读，两棵树相同 |
| `json_write` | 随机的调用顺序；`finish` 成功则结果一定能被读回 |
| `url` | 拆分后各部分按顺序覆盖原串；`resolve` 的结果能再拆分；`to_file_path` 的结果再转回得到等价的 URL |
| `file_path` | 两种规则；上面第 7 条的性质 |
| `mime` | 不越界，返回值在表里 |
| `user_dirs` | `user-dirs.dirs` 的解析 |

现有的 `settings_json`、`keymap_json`、`dock_layout`、`lnvl_lsp` 目标继续覆盖迁移后的调用方。

## 13. 实现顺序

每个 PR 都要：Windows、Linux 的 CI 全绿，头注释齐全，指南里各加一段示例，更新 `qt6.md` 和 `feature-matrix.md`，附体积增量。

| PR | 内容 | 另外的完成标准 |
|---|---|---|
| 1 | JSON（§3），四处迁移，删除 `core_json_internal` | 仓库里没有第二份 JSON；内存符合 §3.1 的表；速度不低于现在；最小程序的体积检查 |
| 2 | 路径字符串与自然排序（§5） | 两种规则的 fuzz |
| 3 | `os_path.c`、`LNV_ERR_NO_SPACE`、文件信息、列目录、新建、改名、删除、保存、空间、当前文件夹（§4.2–§4.6、§4.8，不含复制） | 335 个字符的路径能被 `lnv_fs_read_all`、设置存储、文件监视和本 PR 的每个函数使用；设置存储和文件监视各自的转换代码删掉；改正 `RFC-0035` §4 的那句话、`fs.h` 开头“让应用自己调系统接口”的注释、`docs/architecture/06-core.md` §7（写着 `LnvFileSystem` 有 `stat`、`list`，其实没有） |
| 4 | 复制文件、删除整个文件夹（§4.6、§4.7） | “中途换掉”的测试在 Windows 和 Linux 上各跑 60 秒 |
| 5 | URL 与文件类型（§6、§7） | `drag_out.c`、`image_fetch_file.c` 改用它，删掉原来的编码代码 |
| 6 | 常用文件夹（§8.1） | Android 在真机上验证 |
| 7 | 回收站（§8.2） | 先做探针；没有回收站的卷上文件必须还在 |

依赖：2 → 3 → 4，5 依赖 2，6 依赖 3，7 依赖 6。1 是独立的，可以先做。

macOS 的部分随每周一次的 macOS CI 验证，本文里写着“没有核实”的几条在第一次运行时确认。

完成后 `T5-REF-11` 还剩：限定根目录的写入、安全解压、`LnvFileView` 被截断时的保护。`T5-REF-12` 还剩：NFC/NFD、路径中间省略。

## 14. 已定

2026-12-24 定案，记录在 `docs/decisions/2026-12-24-rfc-0039-core-basics.md`。

1. **新增 `LNV_ERR_NO_SPACE`**（§9.1）。没有它，磁盘满只能报 `LNV_ERR_IO`，应用没法告诉用户该怎么办。
2. **做 `lnv_fs_write_all`**（§4.6）。代码已经在设置存储里。
3. **做 `lnv_fs_remove_tree`**（§4.7）。应用自己写既删不干净又不安全。
4. **回收站进 1.0**（§8.2），最后做。
5. **`HOME`、`MUSIC`、`PICTURES`、`VIDEOS`、`PROGRAM` 五个文件夹都做**（§8.1）。
6. **JSON 大整数取 `double` 得到最近的值**，不报错；`i64`、`u64` 才严格。`double` 本来就是近似值，报错会让“坐标写成大整数”这类正常文件读不进来。
7. **名字不合法的文件跳过并计数**（§4.2），与文件监视一致。不转义成特殊的 UTF-8（Python 的做法）：那种字符串在别处会被当成非法。
8. **按语言排序不在本文**，另立 `T5-PAR-10`，放在 Platform，用系统的排序函数。
