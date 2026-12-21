# 2026-12-21 · `T5-EXT-01` 第 2a 部分：`CodeEditor` 分片树存储核、`fuzz_code_editor` 与 100 万行基准

- **分支**：`neon/T5-EXT-01-part2a-code-buf`（叠在 `#393` `neon/T5-EXT-01-part1-skeleton` 之上）
- **依据**：`RFC-0023 §12.2`（PR `#370`）
- **状态**：`in progress`（PR `#394` 审查修订完成；`fuzz_code_editor` 当前仅覆盖存储核 `code_editor_buf.c`，尚未覆盖上层 `CodeEditor` 控件）

## 审查修订说明（PR `#394`）

- `lnv_code_hl_cache_apply_edit` 改为接收 `(first_line, old_span, new_span, old_line_count, new_line_count)`，校验 `old_line_count == c->count` 并将 `[first_line, first_line + new_span)` 全部置为无效；覆盖等长、缩短、增长三种多行替换用例。
- `LNV_CODE_BUF_CHUNK_BYTES` 与 `LNV_CODE_BUF_COMPACT_MIN_ADD` 支持编译期覆盖；`fuzz_code_editor`（与 replay）使用 `32u` / `512u` 以覆盖分片与压缩路径。压缩在触发的那一次编辑内会复制全文。
- `lnv_code_decor_shift` 改为纯无符号运算（消除 `ds >= 2^63` 有符号溢出 UB）；上层 `set_decorations` 须拒绝 `start + len > byte_length`。
- `lnv_code_buf_find_next` 改为分片树流式 KMP（O(N+M)、零全文拷贝、`LNV_CODE_BUF_MAX_FIND_NEEDLE = 4096u`）；大小写不敏感仅限 ASCII，`>= 0x80` 字节视为单词字符。
- `lnv_code_buf_replace_range` 先检查长度上限再做 UTF-8 校验。
- `cb_reserve_nodes_` 合并计算“尾部余量 + 空闲链表”后再扩容。
- 基准新增中部插入 `\n` 并更新 `LnvCodeHighlightCache` 的耗时检查（<= 1 ms）。
- `fuzz_code_editor` 新增 `\n` / 行中 `offset_to_line`、中部起 `find_next` 回绕与参考实现对照、切开码点拒绝、4 字节 UTF-8 码点。

## 改动内容

1. **内部编辑存储核 `src/ext/code_editor_buf.{h,c}`（接入 `src/ext/CMakeLists.txt`）**
   - 基于 Join/Split AVL 树管理 4 KiB 分片（零递归释放、尾追加连续输入快路径、自动压缩），`line_index <-> byte_offset` 换算为 `O(log P)`。
   - 保留原文件 LF/CRLF 换行风格（按 `\n` 计数，`\r\n` 计为 1 个换行，显式拆分 `\r` 与 `\n` 仍保持准确计数）。
   - UTF-8 校验与边界保护（拒绝非法 UTF-8 与切开多字节码点的偏移）、硬上限 `64 MiB` / `1,000,000` 行、OOM 原子性（修改前预留 `add_buf` 与树节点，失败时原文不变）。
   - 纯文本查找（支持大小写敏感、整词匹配、回绕）、装饰区间自动位移 `lnv_code_decor_shift` 与状态收敛词法着色行缓存 `LnvCodeHighlightCache`。
   - 结构不变量校验器 `lnv_code_buf_verify`（AVL 高度与平衡因子、子树字节与换行统计、节点池 live+free 守恒）。
2. **测试、Fuzz 与基准**
   - `tests/ext/test_code_editor_buf.c`（接入 `tests/ext/test_ext.c` 与 `tests/CMakeLists.txt` 的 `ext.code_buf`）：LF/CRLF/UTF-8 边界与上限、300 步随机分片 oracle 对照、OOM 原子回滚、查找、装饰位移与着色状态收敛。
   - `tests/fuzz/fuzz_code_editor.c` 与种子语料 `tests/fuzz/corpus/code_editor/{seed_basic,seed_splits}.bin`（直接编译 `code_editor_buf.c` 链接 `Lunivect::Core`，接入 `tests/CMakeLists.txt`、`tools/fuzz/run_campaign.py` 与 `.github/workflows/ci.yml`）。
   - `benchmarks/ext/bench_code_editor.c`（接入 `benchmarks/CMakeLists.txt` 的 `bench-code-editor`）：1,000,000 行（46.73 MiB）打开、正中单字符增删与 1,000 次随机行定位。

## 验证结果

- `python tools/checks/check_repo.py`：除本机缺少 DXC 1.9.2609 的 9 个固定着色器生成器外无其他错误。
- `win-msvc-debug`（`LNV_ENABLE_EXT=ON`）：`lnv_ext_tests ext.` **4 tests, 0 failed**，`lnv_fuzz_code_editor_replay` **replayed 2 inputs**。
- `win-clang-debug`（`LNV_ENABLE_EXT=ON`）：`lnv_ext_tests ext.` **4 tests, 0 failed**，`lnv_fuzz_code_editor_replay` **replayed 2 inputs**。
- `win-msvc-release` `bench-code-editor`（参考开发机）：
  - `lines=1000000 bytes=46.73 MiB open=53.771 ms mid_insert=0.151 ms mid_delete=0.001 ms line_seek_1000=0.769 ms`
  - 全部满足 `RFC-0023 §12.2` 预算（打开 `<= 1,000 ms`、正中单字增删 `<= 1 ms`）。
- WSL `Lunivect-CI`：
  - Clang 18 ASan + LSan + UBSan + libFuzzer（`-Werror`）：`Done 179391 runs in 6 second(s)`，`cov: 1307`，`corp: 647/44Kb`，零崩溃、零泄漏、零不变量违例；
  - GCC 13 `-O3 -Werror` 语料回放：`replayed 646 inputs`。
- 未在 macOS / Android 上测试。
