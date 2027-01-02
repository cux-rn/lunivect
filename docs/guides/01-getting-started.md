# 1. 快速开始：构建、SDK 与合并发行版

本教程说明如何通过三种受支持的方式把 Lunivect 接入你的 C17 或 C++17 项目，并运行第一个原生窗口。

## 1.1 前置要求

- CMake ≥ 3.25、Ninja
- 编译器：Windows（MSVC 2022 或 clang-cl）、Linux（GCC 或 Clang）、macOS（AppleClang / Xcode）、Android（NDK r30，API 26+）
- 编出来的程序面向的最低系统：Windows 10 1809、macOS 12、Android 8.0（API 26）、iOS 15（Windows 10 和 26 以前的 macOS 还没有实际试过）

## 1.2 从源码构建并运行示例

```sh
# Windows（在 x64 Native Tools 命令行中执行；ARM64 的电脑上用 ARM64 Native Tools，命令一样）
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release
ctest --preset win-msvc-release --output-on-failure

# Linux
cmake --preset linux-gcc-release
cmake --build --preset linux-gcc-release
ctest --preset linux-gcc-release --output-on-failure

# macOS (arm64)
cmake --preset macos-clang-release
cmake --build --preset macos-clang-release
ctest --preset macos-clang-release --output-on-failure
```

构建完成后，可直接运行示例程序：
- 最小 GPU 四边形：[`examples/hello-quad/main.c`](../../examples/hello-quad/main.c)
- 独立 UI 应用（自定义标题栏 + 内置控件）：[`examples/hello-ui/main.c`](../../examples/hello-ui/main.c)
- 声明式 `.lnvl` 布局应用：[`examples/layout-demo/main.c`](../../examples/layout-demo/main.c)

## 1.3 通过已安装的 SDK（`find_package`）接入

先安装到目标前缀（例如 `dist/`）：

```sh
cmake --install build/win-msvc-release --prefix dist
```

安装到 `dist/` 这类非系统前缀后，CMake 默认找不到它：配置你的工程时用 `CMAKE_PREFIX_PATH` 指向安装前缀（也可以设 `Lunivect_DIR` 指向其中的包配置目录，通常是 `<前缀>/lib/cmake/Lunivect`）：

```sh
cmake -S my_app -B my_app/build -DCMAKE_PREFIX_PATH=/path/to/dist
```

在你的外部 CMake 工程中二选一：

1. **推荐（共享库单一目标，涵盖 1.0 全部稳定模块）**：
   当你的应用本身也链接 SDL3、FreeType 或 HarfBuzz 时，**请优先链接共享库** `Lunivect::Lunivect`（仅导出 `lnv_*` 符号，避免私有静态依赖与宿主冲突，详见 [ADR-0018](../adr/0018-abi-gate-sdk-and-amalgamation.md)）：

   ```cmake
   find_package(Lunivect REQUIRED)
   add_executable(my_app main.c)
   target_link_libraries(my_app PRIVATE Lunivect::Lunivect)
   ```

2. **按需链接静态模块**（仅引入需要的子集）：

   ```cmake
   find_package(Lunivect REQUIRED)
   add_executable(my_app main.c)
   target_link_libraries(my_app PRIVATE Lunivect::App Lunivect::Layout)
   ```

   **macOS**：SDK 里的库是给 macOS 12.0 和以后的系统编的。你的工程不写目标版本时，编出来的程序只能在和你一样新的系统上打开，所以在 `project()` 之前写上：

   ```cmake
   set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "")
   ```

   比 12.0 低的写法不支持，链接时会有警告。从源码编、或者用 `add_subdirectory` 时，Lunivect 自己的库没有写就是 12.0，你写了别的就照你的。

   静态目标会自动传递已安装的私有静态依赖（如 `Lunivect::Platform` 依赖私有 SDL3，`Lunivect::Text` 在 Linux 上需要 `fontconfig` 开发包）。

## 1.4 通过合并发行版（Amalgamation，无 CMake）接入

运行 [`tools/amalgamate/amalgamate.py`](../../tools/amalgamate/amalgamate.py) 生成自包含目录，共提供四个配置档（`core`、`render2d`、`ui`、`full`）：

```sh
python tools/amalgamate/amalgamate.py --profile ui --out out/
```

生成的 `lunivect-<version>-ui/` 包含：
- `lunivect.h` / `lunivect.c`（纯 C17，可直接以 C++17 编译）、`lunivect_config.h` 以及各 GPU 后端公共头文件（`lunivect_gpu_d3d11.h`、`lunivect_gpu_d3d12.h`、`lunivect_gpu_vulkan.h`、`lunivect_gpu_metal.h`）；
- `backends/`：平台或图形后端源码，按需加入构建（如 `lunivect_gpu_d3d11.c` / `lunivect_gpu_d3d12.c` / `lunivect_gpu_d3d12_alloc.cpp` / `lunivect_gpu_dcomp_win32.cpp` / `lunivect_gpu_vulkan.c` / `lunivect_gpu_metal.m` / `lunivect_platform_sdl3.c` / `lunivect_text_win.cpp` / `lunivect_app_a11y_win32.cpp` 及各平台原生后端源文件）；
- `third_party/` 与自动生成的 `THIRD_PARTY_NOTICES.txt`；
- `AMALGAMATION.txt`：各平台精确的编译宏与系统库链接清单。

## 1.5 基本编程铁律

1. **检查每一个 `LnvResult`**：所有可能失败的调用均返回 `LnvResult`，出错时调用 `lnv_context_last_error(ctx)` 读取当前线程的详细错误消息。
2. **用 `*_desc_default()` / `*_init()` 初始化描述符与宿主接口表**：1.0 的全部描述符与宿主接口表均以 `uint32_t size` 开头，严禁把未设 `.size` 的零初始化结构体传给库函数（详见 [0.x 到 1.0 迁移指南](../migration/0.x-to-1.0.md)）。
3. **显式上下文与零隐式全局状态**：所有对象归属于 `LnvContext`，销毁前 `lnv_context_live_objects(ctx)` 应归零（详见 [Core API 参考](../api/reference/core.md)）。

## 1.6 读写 JSON

`lunivect/core.h` 里有 JSON 的读写，配置、歌单、网络接口的数据都用它，不需要别的库（[RFC-0039](../rfc/0039-core-json-files-urls.md) §3，`@stability experimental`）。

读一次得到一棵只读的树，内存一次分配完。取值的函数接受 `NULL`，所以可以连着写；没有的键返回 `LNV_ERR_NOT_FOUND`，类型不对返回 `LNV_ERR_INVALID_DATA`：

```c
const char *text = "{ \"width\": 1280, /* by hand */ \"tracks\": [ { \"title\": \"A\" }, ] }";
LnvJsonParseDesc d = lnv_json_parse_desc_default();
LnvJsonDoc *doc = NULL;
LnvJsonError err;
d.flags = LNV_JSON_ALLOW_COMMENTS | LNV_JSON_ALLOW_TRAILING_COMMAS;   /* a file that people edit by hand */
if (lnv_json_parse(NULL, text, strlen(text), &d, &doc, &err) != LNV_OK) {
    fprintf(stderr, "settings.json:%u:%u: %s\n", err.line, err.column, err.message);
    return;
}

int64_t width = 0;
if (lnv_json_get_i64(lnv_json_find(lnv_json_root(doc), "width"), &width) != LNV_OK) width = 1024;

const LnvJsonValue *tracks = lnv_json_find(lnv_json_root(doc), "tracks");
for (uint32_t i = 0; i < lnv_json_count(tracks); ++i) {
    const char *title = NULL;
    if (lnv_json_get_cstr(lnv_json_find(lnv_json_at(tracks, i), "title"), &title) == LNV_OK) puts(title);
}
printf("%lld\n", (long long)width);
lnv_json_doc_destroy(doc);   /* also ends the life of `title` */
```

写不需要先建树。写入器记住第一个错误，之后的调用什么也不做，所以只检查最后一个结果；出错时缓冲回到开始时的长度：

```c
LnvStrBuf text;
LnvJsonWriter w;
lnv_strbuf_init(&text, NULL);
lnv_json_writer_init(&w, &text, 2);   /* two spaces per level; 0 = one line */
lnv_json_begin_object(&w);
lnv_json_write_key(&w, "title");
lnv_json_write_string(&w, "A");
lnv_json_write_key(&w, "seconds");
lnv_json_write_f64(&w, 215.5);
lnv_json_write_key(&w, "tags");
lnv_json_begin_array(&w);
lnv_json_write_string(&w, "live");
lnv_json_end_array(&w);
lnv_json_end_object(&w);
if (lnv_json_writer_finish(&w) == LNV_OK) puts(lnv_strbuf_cstr(&text));
lnv_strbuf_destroy(&text);
```

要改一个现有的文件：读进来，一边遍历一边写，不变的部分用 `lnv_json_write_value` 整块抄过去。

## 1.7 文件路径与自然排序

`lunivect/core/file_path.h` 取出路径的各部分、拼接、化成统一的写法、求相对路径。它只处理文字，不碰磁盘，规则是当前系统的：Windows 上认 `/`、`\`、盘符和 UNC，别的系统只认 `/`。结果一律用 `/`；显示给用户之前用 `lnv_file_path_to_native`。

播放列表里存相对路径，整个文件夹搬走以后仍然能用：

```c
const LnvStr list = lnv_str_from_cstr("/music/lists/recent.m3u");
const LnvStr song = lnv_str_from_cstr("/music/album/track 2.flac");
const LnvStr folder = lnv_file_path_parent(list);
LnvStrBuf entry, path;
lnv_strbuf_init(&entry, NULL);
lnv_strbuf_init(&path, NULL);
if (lnv_file_path_relative(folder, song, &entry) == LNV_OK) {   /* LNV_ERR_NOT_FOUND: on another drive, keep the whole path */
    puts(lnv_strbuf_cstr(&entry));                              /* "../album/track 2.flac" */

    /* and back: the folder of the list, the entry, one spelling */
    if (lnv_strbuf_append(&path, folder) == LNV_OK && lnv_file_path_append(&path, lnv_strbuf_view(&entry)) == LNV_OK &&
        lnv_file_path_normalize(lnv_strbuf_view(&path), &entry) == LNV_OK) {
        puts(lnv_strbuf_cstr(&entry));                          /* "/music/album/track 2.flac" */
    }
}
lnv_strbuf_destroy(&path);
lnv_strbuf_destroy(&entry);
```

`lnv_file_path_append` 不接受绝对路径，在 Windows 上也不接受带 `:` 的名字（`C:x`、`a.txt:流`），所以拼接不会悄悄指到别处。它允许 `..`，所以来自文件或网络的名字要先检查：不该有 `..` 的用 `lnv_path_normalize`（它拒绝越界的路径）；像上面的播放列表这样本来就可以有 `..` 的，拼接、化简之后看结果是否还在允许的文件夹里（比较时文件夹后面要有 `/`，`/music2` 不在 `/music` 里），并且只打开化简出来的路径。

给人看的名字用 `lnv_str_cmp_natural` 排序，数字按大小比，`track 2` 在 `track 10` 前面。其余按码位，中文不是按拼音。

## 1.8 文件信息与列目录

`lunivect/core/files.h` 处理用户自己的文件：`lnv_fs_stat` 查一个文件的种类、大小、修改时间，`lnv_dir_open` 列出一个文件夹里直接有什么。应用自己的资源用 `lunivect/core/fs.h`，它限制在一个文件夹里。

把一个文件夹里的内容列出来：

```c
LnvDir *dir = NULL;
LnvDirEntry e;
LnvResult r = lnv_dir_open(NULL, "/music", LNV_FS_FOLLOW_LINKS, &dir);   /* the user chose it: it may be a link */
if (r != LNV_OK) {
    fprintf(stderr, "%s\n", lnv_result_description(r));
    return;
}
while ((r = lnv_dir_next(dir, &e)) == LNV_OK && e.name != NULL) {
    LnvFileInfo info = lnv_file_info_default();
    if (e.type == LNV_FILE_TYPE_FOLDER) {
        printf("%s/\n", e.name);     /* to go in: lnv_file_path_append, then lnv_dir_open with flags 0 */
    } else if (e.type == LNV_FILE_TYPE_FILE && lnv_dir_entry_info(dir, &info) == LNV_OK) {
        printf("%s, %llu bytes\n", e.name, (unsigned long long)info.byte_size);
    }
}
if (r != LNV_OK) fprintf(stderr, "stopped early: %s\n", lnv_result_description(r));
lnv_dir_close(dir);
```

- 顺序不固定，要排序就先收集起来，用 `lnv_str_cmp_natural`。`e.name` 只在下一次调用之前有效。
- 列出来的子文件夹再打开时标志用 `0`，不跟随链接，这样不会绕圈。
- 大小和时间用 `lnv_dir_entry_info` 取，不要对每一项再调用 `lnv_fs_stat`：Windows 上这些信息随目录一起来，一万个文件 4 毫秒，逐个查询要 1.4 秒。
- 读磁盘和网络文件夹会等，放到工作线程里（`lnv_job_*`）。随时可以停下来，直接 `lnv_dir_close`。
- 没有“文件存不存在”的函数：等用到答案时它可能已经变了。直接做想做的事，看返回什么。
- 超过 260 个字符的路径在 Windows 上也能用，包括 `lnv_fs_read_all`、资源包和设置存储，不需要改清单。

## 1.9 保存、改名、删除

也在 `lunivect/core/files.h` 里。保存用户的文档用 `lnv_fs_write_all`：先写到旁边的临时文件，落盘之后一步换上去，所以断电或者磁盘满都不会弄坏原来的文件。

```c
const char *text = "track 1\n";
/* Replace the old file; if the path is a link, keep it and save to the file it leads to. */
LnvResult r = lnv_fs_make_dir("exports/2026", LNV_FS_PARENTS);
if (r == LNV_OK) r = lnv_fs_write_all("exports/2026/list.txt", text, strlen(text), LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS);
if (r == LNV_ERR_NO_SPACE) fprintf(stderr, "the disk is full; the old file is still there\n");

/* Without LNV_FS_REPLACE nothing is ever lost: */
r = lnv_fs_rename("exports/2026/list.txt", "exports/2026/songs.txt", 0u);
if (r == LNV_ERR_ALREADY_EXISTS) printf("ask whether to replace it\n");
if (r == LNV_ERR_UNSUPPORTED) printf("on another volume: copy it, then delete it\n");

/* The copy has its name only when it is complete. For large files give a function that shows how far it is, or cancels. */
if (r == LNV_OK) r = lnv_fs_copy_file("exports/2026/songs.txt", "exports/2026/copy.txt", NULL);
if (r != LNV_OK) fprintf(stderr, "copy failed: %s\n", lnv_result_name(r));
r = lnv_fs_remove("exports/2026/songs.txt");

/* Everything in a folder of the application, for good. Links in it are deleted, what they lead to stays. */
r = lnv_fs_remove_tree("exports/2026", NULL, NULL);
if (r != LNV_OK && r != LNV_ERR_NOT_FOUND) printf("something is left: %s\n", lnv_result_name(r));
```

- 默认什么也不覆盖，要覆盖就给 `LNV_FS_REPLACE`。文件夹永远不会被盖掉。
- 用户的文档给 `LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS`；口令、令牌这类文件加上 `LNV_FS_PRIVATE`（POSIX 上只有自己能读）。
- `lnv_fs_remove` 直接删除；只删文件、链接和空文件夹。用户自己的文件先用 `lnv_move_to_trash`（§1.11）。
- `lnv_fs_copy_file` 复制内容、修改时间和权限，Windows 上还有属性和附加的数据流。要显示进度或者能取消，就用 `lnv_file_copy_desc_default()` 填一份 `LnvFileCopyDesc`，给出 `progress`；它返回 `false` 就取消，不留下半个文件。
- `lnv_fs_remove_tree` 会删掉整个文件夹，只用在应用自己的缓存、临时文件上，路径不要来自用户或文件内容。它能删多少删多少，返回第一个错误；根目录和以 `.`、`..` 结尾的路径一律拒绝。
- `lnv_fs_disk_space` 查还剩多少空间，`lnv_fs_current_dir` 取当前文件夹。空间只能用来提前提醒：写的时候仍然可能不够，要看 `lnv_fs_write_all` 的结果。
- 这些函数都要等磁盘，大文件放到工作线程里。

## 1.10 URL 与文件类型

`lunivect/core/url.h` 拆开地址、算相对地址、编码和解码。它不联网。用户点了一个链接，或者从别处粘贴了一个地址：

```c
const char *link = "https://example.com/search?q=blue%20note&page=2";
LnvUrl u;
LnvStr rest, name, value;
LnvStrBuf text;
/* Only the schemes that you expect: "file:" or "javascript:" from a document is a trap. */
if (lnv_url_parse(lnv_str_from_cstr(link), &u) != LNV_OK || !lnv_url_scheme_is(&u, "https")) return;
if (u.host.len == 0u) return;                /* a browser goes to a.com with "https:/a.com", too */
if ((u.flags & LNV_URL_HOST_UNICODE) != 0u) printf("the name of the site may not be what it looks like\n");
lnv_strbuf_init(&text, NULL);
rest = u.query;
while (lnv_url_next_param(&rest, &name, &value)) {
    if (lnv_str_eq(name, LNV_STR("q")) && lnv_url_decode(value, LNV_URL_PLUS_IS_SPACE, &text) == LNV_OK) {
        puts(lnv_strbuf_cstr(&text));        /* "blue note" */
    }
}
/* A link on that page: */
if (lnv_url_resolve(lnv_str_from_cstr(link), LNV_STR("../help#keys"), &text) == LNV_OK) puts(lnv_strbuf_cstr(&text));   /* "https://example.com/help#keys" */
lnv_strbuf_destroy(&text);
```

- 先拆开，再解码各部分。反过来就分不清名字里的 `&`、`/` 和分隔用的了。
- 自己拼地址时，每一段用 `lnv_url_append_encoded` 编码；整个路径给 `LNV_URL_KEEP_SLASH`。
- 本地文件用 `lnv_url_from_file_path` 和 `lnv_url_to_file_path` 互转，不要自己加 `file://`。文件夹的路径以 `/` 结尾，才能当 `lnv_url_resolve` 的 `base`。
- Windows 上 `file://server/share/x` 是别的电脑上的文件，一打开就会把用户的登录信息发过去，所以默认是 `LNV_ERR_UNSUPPORTED`。来自文档或网页的地址不要给 `LNV_URL_ALLOW_NETWORK`。

`lunivect/core/mime.h` 说出文件是什么类型，用来选图标、过滤列表、挑读取的代码：

```c
const char *file = "/music/cover.jpg";
char head[LNV_MIME_SNIFF_BYTES];
size_t count = 0u;
const LnvFileSystem *disk = lnv_native_file_system();
LnvFile *f = NULL;
const char *type = lnv_mime_from_name(lnv_str_from_cstr(file));     /* fast: opens nothing, so it is the one for long lists */
if (type != NULL && strncmp(type, "image/", 6) == 0) printf("a picture, as its name says\n");

if (disk->open_read(disk->user, file, &f) == LNV_OK) {
    if (disk->read(disk->user, f, head, sizeof(head), &count) != LNV_OK) count = 0u;
    disk->close(disk->user, f);
}
type = lnv_mime_detect(lnv_str_from_cstr(file), head, count);       /* what is in it decides */
printf("%s\n", type != NULL ? type : "unknown");
```

内容和名字不一致时听内容的：叫 `photo.png` 的 JPEG 是 `image/jpeg`。结果只是提示，读文件的代码仍然要检查每一个字节。

## 1.11 常用文件夹与回收站

`lunivect/folders.h`（在 `Lunivect::Platform` 里）说出设置、数据、缓存该放在哪，用户的桌面、下载、音乐在哪，还能把文件移到回收站。

```c
#include "lunivect/folders.h"

const char *app_id = "com.example.player";      /* the same as for lnv_single_instance_acquire; do not change it later */
LnvPlatform *platform = NULL;                   /* the one of your application; only Android looks at it */
const char *song = "/music/old.flac";
LnvStrBuf path;
LnvResult r;
lnv_strbuf_init(&path, NULL);
/* The folder of this application. It may not be there yet. */
r = lnv_folder_path(platform, LNV_FOLDER_CONFIG, app_id, &path);
if (r == LNV_OK) r = lnv_fs_make_dir(lnv_strbuf_cstr(&path), LNV_FS_PARENTS | LNV_FS_PRIVATE);
if (r == LNV_OK) r = lnv_file_path_append(&path, LNV_STR("settings.json"));
if (r == LNV_OK) printf("settings: %s\n", lnv_strbuf_cstr(&path));

/* Where a dialog for files should begin. Not everybody has such a folder. */
if (lnv_folder_path(platform, LNV_FOLDER_MUSIC, NULL, &path) == LNV_OK) puts(lnv_strbuf_cstr(&path));

/* The user has pressed "Delete". */
r = lnv_move_to_trash(song);
if (r == LNV_ERR_UNSUPPORTED) printf("no trash for this file; ask, and only then call lnv_fs_remove\n");
else if (r != LNV_OK) printf("nothing has happened: %s\n", lnv_result_name(r));
lnv_strbuf_destroy(&path);
```

- `lnv_folder_path` 只给出路径，不新建文件夹。`CONFIG`、`DATA`、`CACHE` 要 `app_id`，路径里已经带上它；`app_id` 只能有字母、数字、`.`、`_`、`-`，不能以 `.` 结尾，也不能是 Windows 的保留名（`con`、`com1.player`），在哪个系统上都一样。
- `CACHE` 里的东西系统或用户随时可能清掉。`PROGRAM` 是程序所在的文件夹，macOS 的 `.app` 里是 `Resources`：自带的资源从那里找，不要往里写。
- 桌面、下载、音乐可能没有（`LNV_ERR_NOT_FOUND`，Linux 上用户可以关掉）；Android 上是 `LNV_ERR_UNSUPPORTED`，用文件选择框。
- `lnv_move_to_trash` 从不直接删除。返回错误时文件还在原处。`LNV_ERR_UNSUPPORTED` 表示这个文件没有回收站可放：网络盘、比回收站还大的文件、用户关掉了回收站、Flatpak 和 Snap 里的应用（`KI-2056`）、Android 和 iOS。先问用户，再决定要不要直接删除。
- 它要等磁盘；整个文件夹也只是改个名字，通常很快。

## 1.12 全局热键

`lunivect/hotkeys.h`（在 `Lunivect::Platform` 里）注册别的程序在前台时也收得到的键。一次给出整张表；用户在设置里改了键，就给新的整张。

```c
#include "lunivect/hotkeys.h"

LnvPlatform *platform = NULL;                   /* the one of your application */
LnvHotkey keys[2] = {
    {1u, 'r', LNV_MOD_CTRL | LNV_MOD_ALT, "toggle-recording", "Start or stop the recording"},
    {2u, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 8u), 0u, "marker", "Set a marker"},   /* F9 */
};
LnvEvent ev;
uint32_t i;
LnvResult r = lnv_platform_hotkeys_set(platform, keys, 2u);
for (i = 0u; r == LNV_OK && i < 2u; ++i) {
    LnvHotkeyState state = lnv_hotkey_state_default();
    if (lnv_platform_hotkey_state(platform, keys[i].id, &state) != LNV_OK) continue;
    if (state.result == LNV_ERR_ALREADY_EXISTS) printf("%s: another program uses this key\n", keys[i].description);
    else if (state.result != LNV_OK) printf("%s: this key does not work here\n", keys[i].description);
}
while (r == LNV_OK && lnv_platform_poll_event(platform, &ev)) {
    if (ev.type == LNV_EVENT_HOTKEY && ev.u.hotkey.id == 1u) puts("toggle the recording");
    if (ev.type == LNV_EVENT_HOTKEYS_CHANGED) puts("ask lnv_platform_hotkey_state again");
}
```

- 返回 `LNV_OK` 只表示表收下了。每个热键能不能用要单独问，在设置里显示出来，让用户换一个。
- 字母、数字、标点、空格、回车、退格之类要带 Ctrl、Alt 或 Super（macOS 上是 Command），不然用户就打不了字了；F1 到 F24、Print Screen、小键盘可以单独用。
- 键是字符，不是位置：用户换了键盘布局，热键跟着字符走。在别的程序里换也一样；只有 Windows 上的标点要等我们的窗口下一次收到按键才跟过来（KI-2127）。
- 不要写死，要让用户能改、能关。Windows 上 Ctrl+Alt 就是很多键盘的 AltGr，会挡住打字；F12 留给调试器。
- 支持 Windows、macOS、X11。**Wayland 会话里还没有做**，每个热键的状态是 `LNV_ERR_UNSUPPORTED`；Android、iOS 上 `lnv_platform_hotkeys_set` 返回这个错误（清空除外）。
- 播放、暂停这些媒体键不用注册，见 `lunivect/media_controls.h`。

## 1.13 用你的程序打开文件

用户在访达、资源管理器里双击一个文件，或者选“打开方式”，你的程序收到 `LNV_EVENT_OPEN_FILES`：

```c
static void on_event(const LnvEvent *ev)
{
    uint32_t i;
    if (ev->type != LNV_EVENT_OPEN_FILES) return;
    for (i = 0u; i < ev->u.open_files.count; ++i) puts(ev->u.open_files.paths[i]); /* 只在这一次有效，要留着就复制 */
}
```

- **macOS**：程序开没开都是这个事件，启动它的那个文件也是，不在命令行参数里。要让访达知道你能开什么，在 `.app` 的 `Info.plist` 里写：

  ```xml
  <key>CFBundleDocumentTypes</key>
  <array>
    <dict>
      <key>CFBundleTypeName</key><string>Text</string>
      <key>CFBundleTypeRole</key><string>Editor</string>
      <key>LSItemContentTypes</key><array><string>public.plain-text</string></array>
    </dict>
  </array>
  ```

- **Windows、Linux**：系统每次都启动一个新的程序，文件在命令行参数里。只想开一个，就写 `LnvAppDesc.single_instance`，后来的把命令行参数（不含程序名）原样交给先开的就退出，先开的收到这个事件；第一次启动的文件还是在参数里。
- Android 见《[做一个安卓程序](10-android-app.md)》。

## 1.14 按语言排序

`lnv_str_cmp_natural`（§1.7）按码位排，“李”和“张”谁在前没有道理。给用户看的列表用 `lunivect/collate.h`（在 `Lunivect::Platform` 里）：中文按拼音，德语的 ä 挨着 a，数字按大小（Windows 上不超过 19 位）。

```c
#include "lunivect/collate.h"

LnvStr names[4] = {LNV_STR("\xE5\xBC\xA0\xE4\xB8\x89"), LNV_STR("\xE6\x9D\x8E\xE5\x9B\x9B"),   /* Zhang San, Li Si */
                   LNV_STR("\xE7\xAC\xAC" "10" "\xE9\x9B\x86"), LNV_STR("\xE7\xAC\xAC" "2" "\xE9\x9B\x86")};   /* episodes 10 and 2 */
uint32_t order[4], i;
LnvCollator *collator = NULL;
LnvCollatorDesc desc = lnv_collator_desc_default();
desc.language = "zh-CN";                        /* the language of your user interface; NULL: that of the system */
desc.platform = NULL;                           /* the one of your application; only Android looks at it */
if (lnv_collator_create(&desc, &collator) == LNV_OK) {
    if (lnv_collator_sort(collator, names, 4u, order, NULL) == LNV_OK) {
        for (i = 0u; i < 4u; ++i) printf("%s\n", names[order[i]].ptr);
    }
    if (lnv_collator_compare(collator, names[0], names[1]) > 0) puts("Zhang San comes after Li Si");
    lnv_collator_destroy(collator);
}
```

- 整个列表用 `lnv_collator_sort`，比一次次 `lnv_collator_compare` 快几倍。10 万个名字几十毫秒，放到后台线程（`lnv_job_*`）；一个 `LnvCollator` 可以给几个线程同时用。
- 第四个参数给的是次序，第五个是名次：`rank[a] < rank[b]` 就是 `a` 在前。表格按列排序时先算好名次，比较函数里只比两个整数。
- 次序是系统的，各系统、各版本不一样，多音字也只有一个读音（“重庆”在 Windows 和 Linux 上按 zhong 排，在 Android 上按 chong）。只用来显示，不要存进文件，也不要拿存下来的次序做二分查找。
- Linux 上只有装了的语言才有。没有中文数据时按 `lnv_str_cmp_natural` 排，`lnv_collator_has_language` 返回假。
- `language` 是 `NULL` 时，收到 `LNV_EVENT_LOCALE_CHANGED` 后重新建一个。

下一步：[2. Render2D 与 Text 绘制](02-render2d-and-text.md)。
