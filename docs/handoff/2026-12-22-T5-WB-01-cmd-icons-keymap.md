# 2026-12-22 — `T5-WB-01` 工作台基础设施 PR 1（命令扩展、自定义图标与多键位）

- **分支**：`neon/T5-WB-01-cmd-icons-keymap`（基于 `origin/main` `185dbb009`）
- **规范**：`RFC-0028` §1.2–§1.4、§4、§10、§11 PR 1
- **状态**：`in progress`（待 Claude 审定与 CI 验证）

## 改动摘要

- **命令尾扩展与监听（`include/lunivect/ui.h`、`include/lunivect/ui_workbench.h`、`src/ui/ui_events.c`、`src/ui/ui_registry.c`）**：
  - `LnvCommandDesc` 尾部向后兼容追加 `shortcut_second`、`icon_name`、`checkable`、`checked`、`radio_group`、`category`（经 `LNV_DESC_HAS` 读取，兼容旧 `size`）；
  - 强校验 UTF-8、控制字符（`<0x20`/`0x7F`）、字节上限（`name`/`label <= 256B`，其余 `<= 128B`）、`LNV_UI_MAX_COMMANDS = 4096u`、`shortcut_second` 依赖 `shortcut.key`、`radio_group` 依赖 `checkable`；
  - 同 `(scope, radio_group)` 原子互斥（先收集并清除兄弟 `checked`，再触发监听通知）；
  - 新增 `lnv_ui_command_{set_checked,is_checked,set_label,set_icon,get_info,count,enumerate,add_listener,remove_listener}`；`enumerate` 按稳定注册序号 `reg_seq` 排序；`DESTROYED` 通知期间保留只读 `get_info` 且通过 `destroying` 防止重入二次销毁；监听器经 `cmd_listener_dispatch_depth` + `callback_depth` 延迟压缩确保重入安全；
  - 注册内置 UI 事件 `LNV_UI_EVENT_KEY_CHORD_PENDING (25u)` 与 `LNV_UI_EVENT_KEY_CHORD_CANCELLED (26u)`。
- **自定义图标注册（`src/ui/ui_icons.c`）**：
  - 实现 `lnv_ui_icon_{register,unregister,exists}`（矢量路径与直通 Alpha RGBA8 位图深拷贝、上限校验、同名覆盖内置图标、注销恢复内置、位图惰性上传并在 GPU 设备丢失恢复后按 `device_generation` 自动重建）；
  - 将 11 个内置控件文件（`widget_basic`、`widget_menu`、`widget_tab_view`、`widget_tree_view`、`widget_combo_box`、`widget_dialog`、`widget_dock_space`、`widget_property_grid`、`widget_spin_box`、`widget_table_view`、`widget_toast`）的图标绘制统一切换至 `lnv_ui_icon_draw_`。
- **多键位与两段连按状态机（`src/ui/ui_keymap.c`）**：
  - 支持每命令 `0..4` 键位覆盖（`count == 0` 显式解绑）、未注册命令延迟生效与无损保存、按首段 `(key, mods)` 构建 $O(1)$ 哈希索引、作用域重叠与 `EXACT`/`PREFIX` 冲突检测；
  - `PENDING_CHORD` 在控件/弹层之前拦截第二段：`Esc`/不匹配/超时/失焦/IME 均按契约取消回 `IDLE` 并派发对应原因；第二段消费同步抑制随后的 `TEXT_INPUT`；
  - 队列前瞻实现欧洲 Windows AltGr（`Ctrl+Alt` 无 `Super` 且后续在下一 `KEY_DOWN`/`KEY_UP` 前产生非空 `TEXT_INPUT`）抑制快捷键；
  - `lnv_ui_keymap_{save,load}_json` 复用 `core_json_internal`，严格上限（`256 KiB`、深度 `8`、`2048` 绑定、重复键/重复命令/未知版本/非法键串全拒绝）并保持失败原子性；
  - 通知路径先拷贝匹配 `LnvCommand` 句柄再回调，避免监听器销毁命令导致 `sn->name` 悬空。
- **测试、Fuzz 与生成物**：
  - `tests/ui/test_workbench_p1.c`（6 项测试覆盖全部 §10 PR 1 条目，含 `4096` 命令键位索引实测 `0.98 ms`）；
  - `tests/fuzz/fuzz_keymap_json.c`（静音日志 + `LnvTrackingAllocator` + 原子回滚与往返幂等检查）及 3 个最小语料，接入 `tests/CMakeLists.txt` 与 `.github/workflows/ci.yml`；
  - 已纳入 `tests/cpp/header_cpp.cpp`、`tests/cpp/all_unity.cpp`、`tools/amalgamate/amalgamate.py`；
  - 已重生成 `docs/api/reference/`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。
- **注**：改动了 `.github/workflows/ci.yml` 的 fuzz 列表，审定通过后需由审查者手动合并。
