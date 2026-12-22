# 2026-12-23 · T5-UI-scan-menu-scroll（N8 长菜单滚动）

- 分支：`neon/T5-UI-scan-menu-scroll`（基于 `origin/main` `8b0d41df0`；按第 083 轮约定仅推送分支，不开 PR）
- 状态：`implemented (untested on Linux/macOS/Android)`

## 范围与改动

1. **规范修订（`docs/rfc/0014-phase3-widgets-and-list-model.md` §5.5）**
   - 新增「长菜单滚动」规则：弹出层可用高度上限、溢出时上下固定保留 `18 DIP` 箭头滚动区（极小高度下按 `0.25 * content_h` 收敛）、裁剪与命中、滚轮 `-wheel_y * 48 DIP`、悬停连续滚动（`30 ms`、`8 DIP`/步、连续滚动期间零堆分配）、键盘 `Up`/`Down`/`Home`/`End` 保持当前项可见、子菜单复用与重开/关闭复位。
2. **实现**
   - `src/ui/widgets/widget_menu.c`：
     - `LnvUiMenuState_` 增加滚动偏移与状态（`scroll_y`、`max_scroll`、`content_h`、`vis_h`、`arrow_h`、`content_rect`、`scroll_dir`、`overflowing`、`scroll_timer_pending`）。
     - `lnv_wmenu_measure_` 依据 `constraints.max_height` 判定溢出并钳位菜单高度；`lnv_wmenu_arrange_` 固定预留上下箭头带并按 `scroll_y` 排布子项。
     - `lnv_w_menu_item_clip_` 返回子项视口裁剪框；`lnv_w_menu_post_draw_` 在内容区顶部与底部绘制居中 `chevron-up`/`chevron-down` 箭头、边界禁用色、可滚动方向 `1 DIP` 分割线与悬停高亮。
     - 事件处理：`POINTER_WHEEL` 仅在偏移变化时消费（符合 N3）；`POINTER_MOVE`/`POINTER_ENTER` 悬停箭头区启动 `30 ms` 定时连续滚动，离开或触边停止；`POINTER_LEAVE` 清除滚动方向；`POINTER_DOWN` 点击箭头区步进半格并消费；`TIMER` 零堆分配持续滚动；`POPUP_CLOSED` 与重开复位 `scroll_y = 0`。
     - 键盘：`lnv_wmenu_ensure_item_visible_` 在 `focus_first_item_`、`move_item_focus_` 中保持聚焦项落在视口内，首尾可见项分别对齐 `0` / `max_scroll`。
     - 子菜单同为 `Menu` 节点，自动复用全部滚动与裁剪逻辑。
   - `src/ui/ui_internal.h`：声明 `lnv_w_menu_item_clip_` 与 `lnv_w_menu_post_draw_`。
   - `src/ui/ui_draw.c`：`LNV_WIDGET_MENU` 隐式裁剪到边框盒；子节点绘制前压入 `lnv_w_menu_item_clip_`，弹出后调用 `lnv_w_menu_post_draw_` 绘制上下箭头区。
   - `src/ui/ui_events.c`（仅命中测试最小改动，共 14 行增改）：`LNV_WIDGET_MENU` 隐式裁剪到边框盒；指针落在上下箭头带时跳过子项命中，返回菜单节点本身。
3. **测试（`tests/ui/widgets/test_widgets_overlays.c`）**
   - `ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu`：40 项菜单 + 40 项子菜单（`640x480` 视口），覆盖菜单高度上限、`End`/`Home`、滚轮滚动与回顶、箭头区命中返回菜单、上下箭头悬停连续滚动 10 帧零堆分配（`alloc_count == 0` 且 `realloc_count == 0`）、连续 `Down`/`Up` 保持聚焦项可见、子菜单滚动、重开复位。
   - `ui.widgets.overlays.menu_scroll_offscreen_pixels`：软件 GPU 离屏渲染 4 种模式（Light 100%、Dark 100%、Light 150%、Light RTL 100%），断言被滚出的红色首尾项在菜单外及上下箭头带内均为 0 个红色像素，且上下箭头带中心均绘制出箭头像素；当 `LNV_SCAN_SHOT_DIR` 设置时导出 4 张 PPM。

## 修复前失败输出（`origin/main` `8b0d41df0` + 仅测试提交前运行）

```text
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1029): last_b.y >= mb.y && last_b.y + last_b.h <= mb.y + mb.h + 0.5f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1030): last_b.y + last_b.h <= 480.5f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1054): y_after < y_before - 1.0f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1066): lnv_node_eq(hit, menu)
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1079): y_after < y_before - 10.0f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1096): y_after > y_before + 10.0f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1097): ca.alloc_count == 0u (2 vs 0)
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1117): sub_last_b.y >= smb.y && sub_last_b.y + sub_last_b.h <= smb.y + smb.h + 0.5f
  FAIL ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (tests/ui/widgets/test_widgets_overlays.c:1118): lnv_node_window_bounds(ui, sub_items[0]).y < sub_y0 - 1.0f
[FAIL] ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu (9 checks)
```

## 验证结果

- 构建配置：Windows Clang 21.1.0 (`clang-cl`) Debug，目标 `lnv_ui_tests`（`-j 4`，零警告）。
- `lnv_ui_tests` 全套：**`216 tests, 0 failed`**。
- 离屏截图人工核对（Light `360x260`、Dark `360x260`、150% `540x390`、RTL `360x260`）：4 张 PNG 均可见上下居中箭头、1px 分割线、严格裁剪在分割线与圆角边框内、RTL 下子菜单箭头正确镜像至左侧且无溢出。
- `tools/checks/check_repo.py`：`Repository checks passed.`

## 未测试范围

- 未在 Linux / macOS / Android 上测试。
- 未在 ASan / TSan / UBSan 预设下运行。
- 未用真实窗口或真实 UIA 客户端验证交互。
- 未修改元数据/主题/公共头文件，无需重跑 metagen/api_reference。
