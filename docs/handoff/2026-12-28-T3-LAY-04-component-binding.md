# 2026-12-28 · T3-LAY-04 组件参数绑定运行时重写（RFC-0044 §3 v2）与 KI-1324 / KI-1325 交接

- 分支：`neon/T3-LAY-04-v2`（基于 `origin/neon/T3-LAY-04-component-binding` `11127cab2` 并合并 `origin/main` `1c31c0da9`）
- 状态：`implemented (untested on macOS, Android, iOS)`（Neon 写，Claude 审查并改了四处）
- 涉及提交（按序）：
  1. `c5167a3ad` — `T3-LAY-04`: 合并 `origin/main`（含 PR #529）
  2. `0342717ef` — `T3-LAY-04`: 还原 `src/layout/runtime` 至基线 `936c9e6f5`；记忆化 `LNVL6007`（消除 40 层菱形指数复杂度，补 `layout.sema.rfc0044_twoway_param_40_level_diamond`）；审计全部 `LnvModelVtbl::subscribe` 实现并在 `include/lunivect/ui.h` 与 `docs/api/reference/ui.md` 写明 `path` 仅在调用期间有效；补 `layout.runtime.param_bind.tr_param_in_concat`（先在第一版上复现 6/6 失败）
  3. `54cdc86db` — `T3-LAY-04`（Stage 1）: 将 `LnvLayoutParamFrame_` 与 `LnvLayoutCallerFrame_` 合并为单块分配帧（挂在组件根 `param_frames`，后代与 `Slot` 借用 `scope_frame`/`outer`）；`repeat_prefix` 仅由行根持有（`owned_repeat_prefix`），其余节点与帧借用
  4. `c804a8fc0` — `T3-LAY-04`（Stage 2）: 单一 `frame_eval_param_` + 按需合并外层掩码的 `frame_refresh_`；无栈大数组按需遍历依赖（16 槽栈数组仅超 16 条才堆扩、上限 256 并报组件名）；`path_join_` 栈上拼接（不存 `dep_paths`/`twoway_path`/`repeat_items_path`）；`LnvLayoutVmEvalEnv_.steps` 跨帧共享 10,000 步上限与颜色/文字互换；统一 `eval_tr_val_`、`eval_when_cond_` 与 `style_sync_`；全常量组件分配计数由 `40` 降至 `35`
  5. `e00a31f3f` — `T3-LAY-04`（Stage 3）: `KI-1325` 带 `key` `Repeat` 移位改为预分配新前缀（失败全列表回滚进 `wait` 队列）→ `inst_unsub_model_rec_` → `inst_rewrite_row_prefix_` → 释放旧前缀 → `inst_rebind_model_rec_`；订阅失败行标记 `needs_rebind` 并在下次 `lnv_ui_update` 重试（补 `layout.runtime.param_bind.keyed_row_subscribe_retry`）；合并 `inst_build_repeat_node_` 与 `repeat_sync_at_`
  6. `c65e25152` — `T3-LAY-04`（Stage 4）: 迭代堆分配展开嵌套 `COMPONENT_REF`（`inst_unwind_comp_refs_`）；建实例与热重载共用回调式 `inst_walk_slot_children_` / `inst_walk_widget_children_`（`lnv_layout_instantiate` 不引用任何热重载函数，链接时可裁剪）；`inst_patch_node_` 原地保留组件并在 Phase 0 完成全部预检与快照、`attrs_committed` 前失败零改动，部分子节点失败时各节点按自身 `scope_frame` 保持 `retranslate`/`set_model`/重试一致；补 20 层单次查询、240 层直套 + 100 层控件嵌套深层栈安全（#18）与热重载失败帧一致性（Bug #5）用例

## 体积与分配测量

- **全常量参数组件实例分配次数**（`layout.runtime.rfc0044_const_param_alloc_count`）：基线 `alloc=40, realloc=0`，重写后 **`alloc=35, realloc=0`**（单块帧减少 5 次分配）。
- **Windows MSVC Release (`/O2`) `.text` 体积（对比基线 `936c9e6f5`）**：
  - 基线：`layout_runtime.c.obj` `65,728 B` + `layout_vm.c.obj` `14,433 B` = `80,161 B`
  - Stage 1（帧合并）：`58,834 + 14,433 = 73,267 B`（**`-6,894 B`**）
  - Stage 2（算值 + 依赖 + VM）：`70,299 + 14,903 = 85,202 B`（`+5,041 B`）
  - Stage 3（带 `key` `Repeat` 移位）：`70,060 + 14,903 = 84,963 B`（**`+4,802 B` / `+4.69 KB`**，预算 ≤ `+6 KB`）
  - Stage 4（热重载 + 共用 `Slot` 遍历）：`71,575 + 14,903 = 86,478 B`（**第 6 步增量 `+1,515 B` / `+1.48 KB`**，预算 ≤ `+3 KB`；**全量合计 `+6,317 B` / `+6.17 KB`**，预算 ≤ `+9 KB`；较第一版 `+40 KB` 减少约 `34 KB`）
- **Linux GCC 13.3.0 (`-O3`) `.text` 体积**：`layout_runtime.c.o` `89,574 B`（较第一版 `120,473 B` 减少 `30,899 B`），`layout_vm.c.o` `20,856 B`（较第一版 `23,088 B` 减少 `2,232 B`），`layout_doc.c.o` `21,916 B`。

## 故意改坏验证（RFC-0044 §7，全部检出并已还原）

1. 跳过 `bind_slot_sub_model_` 外层参数依赖遍历 → `layout.runtime.param_bind.all_usages_three_levels` 失败（5 处检查）。
2. `bind_slot_sub_model_` 误用模板消费方 `repeat_prefix` 替代 `pf->repeat_prefix` → `layout.runtime.param_bind.repeat_scoping_and_reorder` 失败（3 处检查）。
3. `frame_refresh_` 跳过外层帧刷新 → `layout.runtime.param_bind.all_usages_three_levels` 失败（9 处检查）。
4. `inst_rewrite_row_prefix_` 跳过改写帧的 `repeat_prefix` → `layout.runtime.ki1325_repeat_keyed_reorder` 失败（321 处检查）。

## 验证摘要

- **Windows MSVC Debug**：`lnv_layout_runtime_tests` 139/139、`lnv_layout_sema_tests` 33/33、`lnv_layout_syntax_tests` 13/13、`lnv_layout_lsp_tests` 15/15；`lnv_ui_tests ui.binding.` 10/10、`ui.layout.` 38/38；4 项 fuzz 回放（`layout_syntax` 1,619 / `layout_bind` 1,869 / `layout_sema_inc` 2,084 / `layout_binary` 962）全部 0 失败。
- **Windows MSVC Release**：`lnv_layout_runtime_tests` 139/139、`lnv_layout_sema_tests` 33/33、`lnv_layout_syntax_tests` 13/13、`lnv_layout_lsp_tests` 15/15；4 项 fuzz 回放全部 0 失败；`lnv_header_cpp`、`lnv_abi_layout_c`、`lnv_abi_layout_cpp` 全部通过。
- **Linux Clang ASan+UBSan+LSan**：`deep_nesting_stack` 在 `ulimit -s 1024`（1 MB 栈限）下 `LSan=1` 通过；`layout.runtime.param_bind.` 18/18、`ki1325_repeat_keyed_reorder` 1/1、`rfc0044_const_param_alloc_count` 1/1、`sema` 33/33、`syntax` 13/13、`lsp` 15/15、`ui.binding.` 10/10、`ui.layout.` 38/38 及 4 项 fuzz 回放均在 `LSan=1` 下 0 失败、0 泄漏；全量 `lnv_layout_runtime_tests` 139/139（含 GPU 测试）在 ASan+UBSan 下 0 失败（Mesa lavapipe 驱动线程的 112 B 泄漏与本改动无关）。
- **Linux GCC 13.3.0 Release**：`lnv_layout_runtime_tests` 139/139、`sema` 33/33、`syntax` 13/13、`lsp` 15/15 及 4 项 fuzz 回放全部 0 失败。
- **静态与合并版检查**：`clang-cl`（全部 7 个改动 `.c` 清洁）、`gccsyn.sh`（`rc=0`）、`gccamal.sh`（`rc=0`）、`clangamal.sh`（`render2d`/`full` C17+C++17 四项 `rc=0`）、`check_repo.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_registered_tests.py` 全部通过。
- **未测项**：未在 macOS、Android、iOS 上测试；未另跑 libFuzzer 长时压测（仅跑种子回放）。

## 审查（Claude）

通读 RFC 与全部源码，另写了一个临时的随机对比程序（没有提交）：随机生成带 1–4 层组件、插槽、嵌套 `Repeat`、`when`、`tr`、后备值和双向绑定的界面文件，用一个几百行的简单模型算出应有的文字，再随机改数据、插入、删除、交换行、换语言、换数据源、热重载、在输入框里打字，每步比较。Windows 上前后共约 26 万次比对（改正以后的代码 7.2 万次），其中 1.9 万次带有失败的订阅；Linux Clang ASan 上用改正以后的代码跑了 1.2 万次，一半带随机的内存不足。结果全部一致。

另用 13 种属性、各 120 个随机取值（含类型不对的），比较直接绑定和隔着一层、两层组件绑定。

查出并改正：

1. `Enum` 参数的名字（例如 `"center"`）传到第二层组件时丢失，属性变回默认值。`eval_static_for_param_`；用例 `layout.runtime.param_bind.same_as_direct`，旧代码 50 处失败。
2. 移动过的行订阅一直失败时，每次更新都写日志并调用 `on_eval_error`，现在只说一次。用例 `layout.runtime.param_bind.keyed_row_subscribe_retry` 加了这一段。
3. `KI-2238`（以前就有）：双向绑定写回时，路径在数据源还在用的时候被释放。
4. 第 65 个组件参数以前被悄悄忽略，现在在声明处报 `LNVL3003`。用例 `layout.sema.component_param_limit`。
