# T7-AND-01 Part 4 — Android 系统字体发现与 SA 字典断行

- 日期：2026-12-21
- 分支：`neon/T7-AND-01-part4-android-fonts`（基线 `origin/main` `09a0ab8cf`）
- 依据：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §10.1 第 5 项（Accepted，PR #324）
- **状态**：`implemented (tested on Android API 33 & API 36 Zygote APK + standalone CLI; API 26-28 & x86_64 emulator untested)`（宿主单测、fuzz 语料回放与 26 秒 libFuzzer 冒烟、多工具链编译、NDK r30 交叉编译及双真机 APK/CLI 均已验证）

## 1. 改动范围

- `src/text/platform_android.c`（新增）：纯 C17（同时兼容 C++17，无 VLA、无编译器扩展、`dlsym` 经 `memcpy` 转换函数指针）实现：
  1. **API 29+ 动态加载 `libandroid.so`**：经 `dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL)` 与 `dlsym` 解析 `ASystemFontIterator_*`、`AFont_*` 与 `AFontMatcher_*`（使用匹配 NDK r30 的 ABI 稳定声明，不直接链接 API 29+ 符号以兼容 `minSdk` API 26，避免 `-Wunguarded-availability`）。
     - 按 CSS 字重（100..900）、斜体/倾斜与 BCP-47 locale（保留 `zh-Hans` / `zh-Hant` / `ja` / `ko` 区分）匹配系统字体；
     - `lnv_text_plat_match_family_` 对通用族（`system-ui` / `sans-serif` / `serif` / `monospace`）优先走 `AFontMatcher` 并回退 `fonts.xml`，对 `emoji` 依次尝试 `fonts.xml`、`AFontMatcher`（`und-Zsye` + `COLR`/`CBDT`/`sbix` 校验）与 `ASystemFontIterator`；对非通用族名仅走 `fonts.xml`（精确名、别名链、规范化文件名 stem）与 `ASystemFontIterator`，绝不将未知族名直接交给会回退 `sans-serif` 的 `AFontMatcher_match`；
     - `lnv_text_plat_fallback_cluster_` 校验 HarfBuzz cmap 覆盖率（避免将 `U+0378` 等未分配码点误判为 tofu 回退字体）；当 `prefer_monochrome` 为真（UTS #51 `U+FE0E`）时剥离 `U+FE0F` 并追加 `U+FE0E`，若 `AFontMatcher` 仍返回彩色字体（含 `COLR`/`CBDT`/`sbix` 表），则在 `fonts.xml` 中最多探测 16 个非彩色回退候选；
     - 按路径哈希在 `LnvMutex` 下缓存 `LnvTextBlob_`，文件 I/O（`lnv_text_blob_from_file_`）与 HarfBuzz 覆盖/彩色表检查均在锁外执行，多线程竞态加载同路径去重并在锁外释放落败副本（遵循 KI-117 模式）。`lnv_text_plat_destroy_` 完整释放 `AFontMatcher`、`fonts.xml` 表、缓存 blob 与动态库句柄。
  2. **API 26–28 与回退：有界 `/system/etc/fonts.xml` 解析器**：
     - 零外部 XML 依赖，硬上限 **512 KiB**（`LNV_AND_FONTS_XML_MAX_BYTES`），通过 `lnv_fs_read_all` 有界读取；
     - 拒绝超限文件、嵌入 NUL、`<!DOCTYPE`/`<![CDATA[`、未闭合/错配标签、超深嵌套（`> 16`）、超量族/字体/别名（`512`/`2048`/`512`）、非法 `weight`/`index`/`style`、以及任何路径穿越文件名（先完成 XML 实体解码与 `<axis/>` 子元素跳过，再拒绝 `..`、`/`、`\`、`:`、`.`、控制字符及首尾空白）；
     - 支持 `<family name="..." lang="...">`、`<alias name="..." to="..." weight="..."/>`（限 8 跳防环）、`<font weight="..." style="..." index="..." fallbackFor="...">filename</font>` 及内嵌 `<axis .../>`；BCP-47 匹配显式阻止 `zh-Hans` / `zh-Hant` / `ja` / `ko` 交叉误配，并支持 `und-Arab` / `und-Jpan` / `und-Kore` / `und-Thai` / `und-Laoo` / `und-Khmr` / `und-Mymr` / `und-Zsye` 映射；
     - 仅在 `cache_on_success` 命中后才写入路径缓存，避免回退探测污染缓存或常驻大量未用 TTC。
  3. **API 31+ SA 字典断行（泰文/老挝文/高棉文/缅甸文）**：
     - 仅在 `android_get_device_api_level() >= 31` 时尝试 `dlopen("libicu.so", RTLD_NOW | RTLD_LOCAL)` 与 `dlsym` 解析无版本 NDK 稳定 C API 符号 `ubrk_open`、`ubrk_setText`、`ubrk_next`、`ubrk_close`（已在 NDK r30 `api-31/libicu.so` 确认导出名；`UBRK_LINE = 2`、`UBRK_DONE = -1`）；
     - 经 `lnv_and_utf32_to_utf16_map_` 将 UTF-32 码点转为 UTF-16 并记录 UTF-16 → 码点索引映射（处理代理对，拒绝溢出，将孤立代理项与 `> U+10FFFF` 替换为 `U+FFFD`），经 `lnv_and_icu_boundary_to_cp_` 忽略 `UBRK_DONE` / `0` / 越界 / 代理对中间边界；
     - API 26–30 或加载/打开失败时返回 `false`，平滑退回既有 `libunibreak`。
  4. 未修改任何公共头文件（`include/lunivect/*`），不新增导出符号。
- `src/text/platform_stub.c`：守卫收紧为 `!defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__) && !defined(__ANDROID__)`。
- `src/text/CMakeLists.txt`：新增 `elseif(ANDROID)` 分支选中 `platform_android.c` 并链接 `dl`、`m`。
- `src/text/text_internal.h`：在 `#if defined(__ANDROID__) || defined(LNV_TEXT_ANDROID_HELPERS_TEST)` 下声明宿主可测的 `fonts.xml` 解析/匹配与 UTF-32↔UTF-16 映射辅助函数。
- `tools/amalgamate/amalgamate.py`：在 `text` 模块源文件列表纳入 `src/text/platform_android.c`（`defined(__ANDROID__)`）并更新 `platform_stub.c` 守卫与 `AMALGAMATION.txt` 说明。
- `tests/text/test_text.c`：在非 Android 平台定义 `LNV_TEXT_ANDROID_HELPERS_TEST=1` 直接引入生产代码 `src/text/platform_android.c`，新增：
  - `text.android_fonts_xml_and_matching`（覆盖 BOM/注释/`<axis/>`、通用族/别名/权重/斜体/stem/环路保护、`zh-Hans`/`zh-Hant`/`ja`/`ko`/`und-Arab`/`th` 区分与回退排序、`fallbackFor`、`skip_emoji`、34 条畸形/实体编码路径穿越/拆标签穿越、嵌入 NUL、超 512 KiB、超深嵌套、超量 family 与跟踪分配器零泄漏）；
  - `text.android_utf16_sa_breaks`（覆盖 BMP/代理对/非法码点替换、容量不足拒写、`prefer_monochrome` 剥离 `U+FE0F`、空输入与 ICU 边界回映含代理对中间边界忽略）。

## 2. 验证结果

全部构建均启用 `-DLNV_WARNINGS_AS_ERRORS=ON`：

- **Windows `win-msvc-debug`**：`lnv_text_tests`、`lnv_all_cpp_unity` 编译通过；`lnv_text_tests text.` **37/37 通过**（含 `text.android_fonts_xml_and_matching`、`text.android_utf16_sa_breaks`）。
- **Windows `win-clang-debug`**：`lnv_text_tests`、`lnv_all_cpp_unity` 编译通过；`lnv_text_tests text.` **37/37 通过**。
- **WSL `linux-gcc-release`**（含 `LNV_BUILD_SHARED=ON`）：全量构建通过，`ctest -LE conformance` **175/175 通过**（含 `text.core` 0.17 s、`shared.exports` 0.04 s、`amal.reproducible.*`）。
  - 注：首轮 `linux-gcc-release` 在 `-O3 -Werror` 下检出 `test_android_utf16_sa_breaks` 中 `u16`/`map` 因 `LNV_REQUIRE` 非 noreturn 触发 `-Werror=maybe-uninitialized`，补 `memset` 清零后全量通过。
- **WSL `linux-clang-asan`**（ASan + UBSan + LSan）：首轮全量 `ctest -LE conformance` **172/172 通过**；补 `memset` 后增量重编运行 `lnv_text_tests text.` **37/37 通过**，零 ASan/UBSan/LSan 报错。
- **Android NDK r30 `android-arm64-release`**（API 26，`LNV_BUILD_SHARED=ON`）：`liblunivect.so` 与 `lnv_text_tests` 编译通过；`shared.exports` **1/1 通过**（0.20 s）；`check_16k_alignment.py` **PASS**（1 ELF image）。
- **Android NDK r30 `android-arm64-debug`**（API 26）：`lunivect_text` 与 `lnv_text_tests` 编译通过。
- **独立 C++17 严格语法检查**（`-std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only`）：NDK r30 `aarch64-linux-android26-clang++`（exit 0）与宿主 LLVM `clang++`（`LNV_TEXT_ANDROID_HELPERS_TEST=1`，exit 0）均通过。
- **ABI 与整合包检查**：`tools/checks/check_abi.py --check` 通过（716 baseline functions / 1017 baseline constants / 236 experimental types / 0 back-references）；`tools/amalgamate/amalgamate.py --profile full --check-reproducible` 通过（两次输出 2516 文件完全一致）。

## 3. 未测试项与后续

- **Android 真机 CLI 验证**（`adb push` 运行 `lnv_text_tests text.`，未改系统设置，已删除临时二进制）：
  - 发现并修复真实崩溃：在非 Zygote/ART 的独立 `adb shell` 原生进程中，`ASystemFontIterator_open()` 正常（API 36 枚举 637 项、API 33 枚举 477 项），`libicu.so` `ubrk_open` 正常加载，但 `AFontMatcher_match()` 因 `libminikin.so` 未初始化 `SystemFonts`（`FontCollection::getFamilyForChar(this=NULL)`）触发 SIGSEGV；因 `libandroid.so` 自身 `DT_NEEDED` 了 `libandroid_runtime.so`，改为以 `dlopen("libart.so", RTLD_NOLOAD) != NULL` 守卫 `AFontMatcher`（独立进程回退 `ASystemFontIterator` + `/system/etc/fonts.xml`）。
  - **Android 13 平板（API 33）**：`lnv_text_tests text.` **36 tests, 0 failed**（`rc=0`）。
  - **Android 16 手机（API 36）**：`lnv_text_tests text.` **36 tests, 0 failed**（`rc=0`）。

## 4. PR #363 审查修改（`issuecomment-7902057678`）

1. **`libart.so` 进程守卫修复（APEX 命名空间隔离）**：
   - Android 10+ 将 `libart.so` 隔离在 ART APEX linker namespace 内，此前 `dlopen("libart.so", RTLD_NOLOAD)` 在真实 Zygote APK 内同样返回 `NULL`。
   - **修复前双真机 APK 实测**：Android 13 平板（API 33）与 Android 16 手机（API 36）均输出 `rtld_noload_libart=0 maps_has_libart=1`、`has_matcher=0`，9 项查询全部回退 `xml_hits`。
   - **修复**：改为 `and_proc_has_libart_()` 扫描 `/proc/self/maps` 检查 `/libart.so`（带路径后缀边界校验）。
   - **修复后双真机实测**（已卸载 APK 并删除 CLI 二进制，临时探针已还原）：
     - Android 13 平板（API 33）与 Android 16 手机（API 36）APK 均输出 `has_matcher=1`，9/9 项查询全部命中 `AFontMatcher`（`dm>0, dx=0, di=0`：`system-ui`=2、`sans-serif`=2、`serif`=2、`monospace`=2、`emoji`=2、`zh-Hans`=5、`ja`=7、`ko`=5、`emoji` fallback=3）。
     - 两台真机独立 CLI 进程均输出 `has_matcher=0`，零崩溃，正常回退 `fonts.xml`/`ASystemFontIterator`（`dx/di > 0`）。
2. **`emoji` 族匹配顺序**：`src/text/platform_android.c` 中 `emoji` 分支调整为优先尝试 `AFontMatcher`（`und-Zsye` + 彩色表校验），再回退 `fonts.xml` 与 `ASystemFontIterator`。
3. **独立 fuzz 目标 `fuzz_android_fonts_xml`**：
   - 新增 `tests/fuzz/fuzz_android_fonts_xml.c`（检查解析边界、安全文件名、字重 1..1000、匹配/回退无环无崩溃、跟踪分配器零泄漏并调用 `lnv_tracking_allocator_destroy`）及 `tests/fuzz/corpus/android_fonts_xml/` **35 个种子**（含 1 个空种子 `bad_01.xml`，libFuzzer 载入 34 个非空文件）。
   - 接入 `tests/CMakeLists.txt`（`LNV_FUZZ_TARGETS` + `lnv_harfbuzz` 依赖）、`.github/workflows/ci.yml` fuzz 列表与 `tools/fuzz/run_campaign.py` `TARGETS`。
   - **验证**：`win-msvc-debug` / `win-clang-debug` `fuzz.android_fonts_xml.replay` 1/1（0.23 s / 0.20 s）；`android-arm64-release` `lnv_fuzz_android_fonts_xml_replay` 与 `shared.exports` 1/1 通过；WSL `linux-gcc-release` `lnv_text_tests text.` 37/37 与 `fuzz.android_fonts_xml.replay` 1/1（0.01 s）；WSL `linux-clang-fuzz` 运行 26 秒（**1,019,746 runs / 39,221 exec/s**），覆盖率自 `cov: 479 ft: 819 corp: 32` 增至 **`cov: 658 ft: 2720 corp: 624/354Kb`**，零崩溃/泄漏。（注：首轮 libFuzzer 检出 `fuzz_android_fonts_xml.c` 漏调 `lnv_tracking_allocator_destroy`，已修复并重跑通过。）
4. **文档标注**：`docs/status/feature-matrix.md` 明确标注东南亚文字 `libicu.so` 字典断行 **API 31+ 支持**，API 26–30 退回 `libunibreak`。

## 5. 未测试项

- 未在 API 26–28 真机、API 26–30 东南亚文字断行回退、Mali/PowerVR 或 `x86_64` 模拟器上运行。
