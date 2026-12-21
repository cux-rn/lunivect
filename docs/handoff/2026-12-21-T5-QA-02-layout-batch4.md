# 交接：T5-QA-02 Layout 运行时高危与中危修复（Batch 4：`44-A..I, K, L, M, S`）

- **日期**：2026-12-21
- **分支**：`neon/T5-QA-02-layout-batch4`（基于 `b5b604e3d`）
- **范围**：`44-A`、`44-B`、`44-C`、`44-D`、`44-E`、`44-F`、`44-G`、`44-H`、`44-I`、`44-K`、`44-L`、`44-M`、`44-S`（登记 `KI-1005`–`KI-1017`；低风险项 `N–W` 与 `J` 留待下一份 Layout PR）

## 变更摘要

1. **`44-A` / `KI-1005`（`layout_runtime.c`）**：`LnvLayoutInstance` 维护 `model_gen`，每次 `lnv_layout_instance_set_model` 递增，`bind_slot_sub_model_` 写入 `s->bound_model_gen`，`inst_rebind_model_rec_` 跳过当轮已订阅槽位，消除对新建 `when`/`Repeat` 子树的重复订阅与 token 泄漏。
2. **`44-B` / `KI-1006`（`layout_runtime.c`）**：`proxy_model_get_` 外层同步设置 `struct_sync_active` 并递增 `eval_depth`；`eval_depth > 0` 期间的 `PROP`/`TR` 更新入 `prop_sync` 双向链表延迟队列；排空前把返回字符串拷入 `proxy_ret_buf`，排空后复核 `bind_slots[sid] == slot && slot->alive`。回归测试使用 `text = tr("trig", bind "x")` 触发 `proxy_model_get_` 自毁，并新增 `on_eval_error` 改模型变体。
3. **`44-C` / `KI-1007`（`lnvl_binary.c`、`layout_runtime.c`）**：`validate_node_dag_` 拒绝 `LNVL_SNODE_REPEAT` 的 `child_count != 1u || first_child_idx == UINT32_MAX`；`inst_build_repeat_node_` 同步拦截并返回 `LNV_ERR_INVALID_DATA`。新增语料 `tests/fuzz/corpus/layout_binary/repeat_zero_children.lnvlb`（588 B）。
4. **`44-D` / `KI-1008`（`layout_runtime.c`）**：新增 `inst_move_all_live_ui_nodes_` 递归按前序移动全部直接隶属 `parent_ui` 的活 UI 节点并跳过 `uin.id == before_ui.id` 自锚点，用于 `repeat_sync_` 与 `inst_patch_node_`。回归测试逐项校验 `A, B, C, END` 顺序，并补充嵌套 `Repeat`（每逻辑子节点 2 个 UI 节点）打乱 key 后的顺序校验。
5. **`44-E` / `KI-1009`（`layout_runtime.c`）**：`inst_widget_is_single_child_`（查 `lnvl_builtin_schema()`）仅对单子节点容器在构建前直接摘除旧 UI 节点、失败按原位置挂回（避免试建报错日志与重复回调）；多子节点容器不再对 `LNV_ERR_INVALID_ARGUMENT` 重试，并通过 `old_order` 快照与 `inst_restore_child_order_` 保证失败时 UI 树与实例链顺序完全一致。
6. **`44-F` / `KI-1010`（`layout_runtime.c`）**：在 `LnvLayoutInstNode_` 上保存 `caller_doc`、`caller_comp_node`、`caller_param_vals`、`caller_param_count`，并在 `when_sync_`、`repeat_sync_`、`inst_build_repeat_node_` 与 `LNVL_SNODE_SLOT` 展开中完整透传。
7. **`44-G` / `KI-1011` / `KI-1065`（`layout_runtime.c`）**：按 RFC-0015 §4.3 对未知属性、缺元数据、未知枚举/标志、类型不符及不适用属性发 `LNV_LOG_WARN` + `on_eval_error` 诊断并跳过；按 §6.3 #7 在 Phase 1 先准备 `new_classes`、`new_th`、`prep[]`、`new_ev_types`、`new_props`、`new_events` 与绑定槽位/依赖，扩容 `bind_slots` 并订阅新模型槽位，全部成功后才在 Phase 2 改写 `id`、`class`、`theme`、安装新 UI 绑定并写静态属性；`commit_fail` 时丢弃过期 `applied_props` 以保证重试收敛。
8. **`44-H` / `KI-1012`（`lnvl_binary.c`、`layout_doc.c`、`layout_runtime.c`）**：`STRT` 解码、`lnv_layout_load_text` 语义分析后、`comp_eval_params_` 与宿主 `resolve_tr` 返回值均以 `memchr(..., '\0', len)` 拒绝内嵌 NUL 并返回 `LNV_ERR_INVALID_DATA`。
9. **`44-I` / `KI-1013`（`layout_vm.c`）**：新增单次求值 `1 MiB` `str_scratch` 上限（`LNV_LAYOUT_MAX_VM_SCRATCH_BYTES`）与 `vm_scratch_check_add_`，拦截全部追加路径并返回 `LNV_ERR_LIMIT_EXCEEDED`。
10. **`44-K` / `KI-1014`（`layout_runtime.c`）**：`install_tr_binding_` 与 `inst_build_repeat_node_` 在 `dep_paths`/`dep_tokens` 部分分配失败时立即按准确尺寸释放非空一半并置空。
11. **`44-L` / `KI-1015`（`layout_runtime.c`）**：`repeat_sync_` 维护 `is_reused` 标记，失败回滚仅销毁新建条目，复用条目重新 `inst_link_child_` 挂回 `rep`。
12. **`44-M` / `KI-1016`（`layout_runtime.c`）**：以 `free_slots` 空闲 ID 栈替换未使用的 `free_slot_head`，复用已销毁的 `bind_slots` 下标。
13. **`44-S` / `KI-1017`（`layout_runtime.c`）**：`lnv_layout_instance_destroy` 在销毁子树与清理队列期间升高 `busy_depth`，阻断模型 `unsubscribe` 重入双重释放。

## 测试与验证

- **修复前复现（红灯）**：`win-msvc-debug` 运行新增的 `layout.runtime.b4_*`：`b4_a`（重复订阅 `1 vs 0`、`sub/unsub 3 vs 2`）、`b4_c`/`b4_h`（误返回 `LNV_OK`）、`b4_e`（返回 `-1`）、`b4_g`（旧绑定丢失）、`b4_l`（复用条目被毁）、`b4_m`（`bind_slots` 超过 4096 B）、`b4_s`（崩溃 `0xC0000005`）均如期复现。
- **`win-msvc-debug`**：`layout.runtime.` **32/32 通过**。
- **`win-clang-debug`（Clang 21.1.0 `-Werror`）**：`layout.runtime.` **32/32**、`layout.sema.` **12/12**、`lnv_all_cpp_unity` 编译通过。
- **WSL `linux-gcc-release`（GCC 13.3 `-Werror`）**：`layout.runtime.` **32/32**、`layout.sema.` **12/12**、`lnv_fuzz_layout_binary_replay` `replayed 958 inputs`。
- **WSL `linux-clang-asan`（ASan + LSan + UBSan `-Werror`）**：`b4_` **13/13**、`ki299_` **5/5**、`layout.sema.` **12/12**、`lnv_fuzz_layout_binary_replay` `replayed 958 inputs` 全部 0 错误 / 0 泄漏（全量 `layout.runtime.` 中 112 B `<unknown module>` 来自未挂载驱动抑制规则的 Mesa llvmpipe）。
- `python tools/known_issues.py check`：261 entries passed。

## 未在本 PR 处理

- Batch 4 `44-layout` 低风险项：`J, N, O, P, Q, R, T, U, V, W`（后续单独 PR 处理）。
- `b4_e` 在单子节点容器初次试建时仍会打印一条预期的 `[error] core: LNV_ERR_INVALID_ARGUMENT`（重试后成功返回 `LNV_OK`）。
