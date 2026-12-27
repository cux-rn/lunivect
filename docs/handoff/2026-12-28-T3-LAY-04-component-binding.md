# 2026-12-28 · T3-LAY-04 组件参数绑定（RFC-0044）与 KI-1324 / KI-1325 交接

- 分支：`neon/T3-LAY-04-component-binding`（基于 `origin/claude/T3-LAY-04-rfc`，已合并 `origin/neon/scan-fixes-6` `936c9e6f5`）
- 状态：`implemented (untested on macOS, Android, iOS)`（待 Claude 审查）
- 涉及提交（按序）：
  1. `89cea8ef9` — `KI-1324`: `when = param "x"` 按参数真假求值 + 全常量参数组件分配基线用例（`alloc=40, realloc=0`）
  2. `b01f19435` / `688e23e68` — `T3-LAY-04`: `LNVL6007` 只读 `twoway` 参数警告与 `.lnvlb` `COMPONENT_REF` `twoway` 静态路径解码校验
  3. `d54114837` — `T3-LAY-04`: RFC-0044 本体（按需嵌套 VM 求值、四级回退、256 路径去重依赖收集、`twoway` 透传、`onetime`、内联 `style` 状态子规则与绑定参数联动、原地 `COMPONENT_REF` 热重载、嵌套销毁重入保护）
  4. `c909554fd` — `KI-1325`: 带 `key` 的 `Repeat` 行下标变化时原地复用（两阶段零分配回滚 `RetargetPlan_` + 单行重建回退 + 7 类绑定同步重绑）
  5. `178a6e2a9` / `6fae9972b` — RFC-0044 §8 文档、`SKILL.md` 重生成、5 类 fuzz 种子及测试可移植性修正

## 实现要点

- **参数帧与零额外分配**：`LnvLayoutParamFrame_` 仅在存在动态绑定/转发参数时分配 `binds` 数组；全常量组件 `binds == NULL`，建实例分配次数前后一致（实测 `alloc=40, realloc=0`）。
- **嵌套 VM 与共享上限**：`lnv_layout_vm_eval_ex_` 共享调用栈（上限 64）、10,000 步计数器和只追加不清空的 `str_scratch`，并在每层 `model->get` / `resolve_param` 返回后检查 `destroying`/`destroy_pending`。
- **四级取值与依赖收集**：`eval_param_slot_` 按 模型绑定（参数边界类型转换）→ 调用处 `fallback` → 参数 `default` → 缺失 求值；`LnvLayoutDepCollector_` 去重并限制 256 条路径及 256 跳转发（超限时报错并写出组件名）。
- **内联 `style` 联动**：`lnvl_sema_values.c` 支持内联 `style = style { ...; [":hover"] = { ... }; }` 状态子规则；仅对含动态参数的样式块登记 `LNV_LAYOUT_BIND_KIND_STYLE`，经 `sync_queue` 合并延迟重建，OOM 或求值出错时保留旧主题并只报一次 `on_eval_error`。
- **原地组件热重载**：`inst_patch_node_` 仅在模板根为同类 `WIDGET`、无 `when` 且组件链深度 `comp_chain_depth` 不变时原地修补并更新 `owner_node`，保留 `TextField`/`ScrollView`/焦点；失败时双帧保活零 UAF；其余情况照旧整棵替换。
- **`KI-1325` 带 `key` `Repeat` 原地复用**：更新全部 7 类用法（单向订阅、`TWOWAY` 直接/参数直转、`when`、内层 `Repeat` `items` 与子行前缀、内联 `style`、`tr` 实参、`Slot` 的 `owned_repeat_prefix`）；准备阶段 OOM 零分配恢复该行并回退单行重建，重建也失败时整列表原子回滚；无 `key`（`idx:`）行为不变。

## 体积与分配测量

- **全常量参数组件实例分配次数**（`layout.runtime.rfc0044_const_param_alloc_count`）：改造前 `alloc=40, realloc=0`，改造后 `alloc=40, realloc=0`（无变化）。
- **Release 目标文件 `.text` 体积（分开报告）**：
  - **Linux GCC 13.3.0 (`-O3`)**：
    - 基线（`de3228501`）：`layout_runtime.c.o` `79,177 B`，`layout_vm.c.o` `20,537 B`，`layout_doc.c.o` `21,660 B`
    - 提交 1（`d54114837`，RFC-0044 本体 + 内联 `style` + 原地热重载）：`layout_runtime.c.o` `109,735 B`（`+30,558 B`），`layout_vm.c.o` `23,088 B`（`+2,551 B`），`layout_doc.c.o` `21,768 B`（`+108 B`）
    - 提交 2（`c909554fd`，`KI-1325` `Repeat` 复用）：`layout_runtime.c.o` `120,473 B`（较提交 1 `+10,738 B`）
  - **Windows MSVC Release (`/O2`)**：
    - 基线（`de3228501`）：`layout_runtime.c.obj` `65,419 B`，`layout_vm.c.obj` `14,433 B`，`lunivect_layout.lib` `319,618 B`
    - 提交 1（`d54114837`）：`layout_runtime.c.obj` `93,456 B`（`+28,037 B`），`layout_vm.c.obj` `16,042 B`（`+1,609 B`），`layout_doc.c.obj` `21,622 B`，`lunivect_layout.lib` `381,318 B`（`+61,700 B`）
    - 提交 2（`c909554fd`）：`layout_runtime.c.obj` `103,225 B`（较提交 1 `+9,769 B`），`lunivect_layout.lib` `399,598 B`（较提交 1 `+18,280 B`）
  - 不加载布局的程序不链接 `lunivect_layout`，增量为 `0 B`。两项增量均高于 3 KB / 1 KB 预算（详见 `done-11.md` 拆解），未为凑体积牺牲可读性。

## 验证摘要

- **Windows Debug**：`lnv_layout_runtime_tests` 135/135、`lnv_layout_sema_tests` 33/33、`lnv_layout_syntax_tests` 13/13、`lnv_layout_lsp_tests` 15/15；全量 33 组非 drag `ui.*`（1,361 项）+ `LNV_TEST_DERIVED=1` `ui.widgets.`（173 项）全部 0 失败；`lnv_guide_examples_c` / `lnv_guide_examples_cpp` 编译通过；5 个 `lnv_fuzz_*_replay` 全部 0 失败。
- **Windows Release**：`lnv_layout_runtime_tests` 135/135、`lnv_layout_sema_tests` 33/33、`lnv_layout_syntax_tests` 13/13、`lnv_layout_lsp_tests` 15/15；5 个 `lnv_fuzz_*_replay`（`layout_syntax` 1,619 / `layout_bind` 1,869 / `layout_sema_inc` 2,084 / `layout_binary` 962 / `lnvl_lsp` 3,131）全部 0 失败。
- **Linux Clang ASan+UBSan+LSan**：`lnv_layout_runtime_tests` 135/135（含 `destroy_reentry_and_owner_node` 与 250 轮 `ki1325_repeat_keyed_reorder`）、`sema` 33/33、`syntax` 13/13、`lsp` 15/15、`ui.core./binding./style./layout./widgets.` 全部 0 失败、0 泄漏。
- **Linux GCC 13.3.0 Release**：`lnv_layout_runtime_tests` 135/135、`sema` 33/33、`syntax` 13/13、`lsp` 15/15 全部 0 失败。
- **Linux Clang libFuzzer（各 120s）**：`layout_syntax` 178,165、`layout_bind` 4,173,018、`layout_sema_inc` 18,607、`layout_binary` 715,382、`lnvl_lsp` 46,910，均 `rc=0` 零崩溃零泄漏。
- **静态与合并版检查**：`clang-cl`（10/10 `.c`）、`gccsyn`（10/10 `.c`）、`clangamal`（`render2d`/`full` C17+C++17 四项 `rc=0`）、`gccamal`（`rc=0`）、`test_metagen.py`、`check_repo.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_registered_tests.py` 全部通过。
- **未测平台**：未在 macOS、Android、iOS 上测试。
