# 交接：T5-UI-08 分隔线与边框物理像素对齐（PR #323 遗留）

- **日期**：2026-12-21
- **任务**：`T5-UI-08`（第 028 轮第 2 项 / PR #323 遗留）
- **分支**：`neon/T5-UI-08-pixel-snap-dividers`（基于 `origin/main` `6b1ec82be`）
- **状态**：`in progress`（本地已完成并提交：D3D11 与 Vulkan 4 张参考图已重生成并核验，Windows 双预设与 WSL `linux-gcc-release` / `linux-clang-asan` 均通过；**Metal 4 张参考图须在开 PR 后从 macOS CI 制品替换，严禁跨后端代用**）

## 根因与修复

- **根因（PR #323）**：`gallery_pro_{light,rtl}_125.png`（800×525）中 Metal 与 Vulkan/D3D11 仅在 `y=328` 一行有差异（263 px，maxdiff 75）。原因在于 `widget_property_grid.c` 直接以未对齐的 `dr.y = bounds.y + list_h` 绘制 `1.0f` DIP 分隔线（`desc_h = 46.0f` 在 `1.25×` 下为 `57.5 px`，使 `dr.y * 1.25` 恰好落在 `.5` 半像素边界），导致各后端 `floorf(... + 0.5f)` 舍入分歧。此外 `1.25×`、`1.5×`、`1.75×` 下多处 `1.0f` DIP `fill_rect` 分隔线粗细不均。
- **修复**：
  - `src/ui/widgets/widget_common.{h,c}` 新增 `lnv_w_snap_px_`、`lnv_w_snap_hrule_`、`lnv_w_snap_vrule_`，按 `lnv_ui_effective_content_scale_(ui, n->self_handle)` 将起点与终点对齐到精确整数物理像素（1 DIP 在 `1.25×` 为 `1 px`，`1.5×`/`1.75×`/`2.0×` 为 `2 px`）。
  - 接入 `widget_property_grid.c`（同步对齐 `list_bottom` 裁剪边界、`dr.y` 与分隔线）、`widget_table_view.c`、`widget_tree_view.c`、`widget_spin_box.c`、`widget_dock_space.c`、`widget_tab_view.c`、`widget_dialog.c` 与 `widget_menu.c`（保留 `floorf(bounds.y + bounds.h * 0.5f)` 以保持 100% 下 `gallery_overlays_menu_100` 像素居中且零变化）。
- **测试（先失败后通过）**：
  - `tests/ui/widgets/test_widgets_pro.c` 新增 `ui.pro.divider_pixel_snap_fractional_dpi`（在两层非零偏移 `Stack` 容器内于 `1.25×`、`1.5×`、`1.75×` 渲染 `PropertyGrid`，校验红/蓝分隔线实际像素厚度与半像素输入对齐结果）。
  - 修复前 `win-msvc-debug` 稳定失败 5 checks（`1.25×` `2 px`、`1.5×` `1 px`、`1.75×` `1 px`）；修复后通过。

## 黄金图更新与验证

- **受影响参考图（其余 22/26 Gallery 与 17/17 `ui_*` 均为 `0/255` 未变）**：
  - `gallery_pro_light_125.png`、`gallery_pro_dark_125.png`、`gallery_pro_dark_150.png`、`gallery_pro_rtl_125.png`。
- **D3D11**：`app.gallery.golden.d3d11` 26/26 全 `0/255`（已目视核对 4 张新图与差异图，以及 `gallery_overlays_menu_100` 恢复 `0/255`）。
- **Vulkan（WSL `Lunivect-CI` Mesa llvmpipe）**：4 张差异像素与最大差与 D3D11 逐像素一致（`2260/156`、`990/52`、`2092/66`、`2386/156`），已目视核对并更新 `tests/golden/ref/vulkan/`。
- **Metal（待补）**：`tests/golden/ref/metal/gallery_pro_{light_125,dark_125,dark_150,rtl_125}.png` 尚未更新，开 PR 后从 macOS CI 制品取回并核对替换。
- **构建/测试**：`win-msvc-debug` `ui.pro.*` 54/54、`win-clang-debug`（Clang 21.1.0）`ui.pro.*` 54/54、`golden.d3d11.ui_*` 17/17（`0/255`）、WSL `linux-gcc-release` `ui.pro.*` 54/54、WSL `linux-clang-asan` `ui.pro.*` 54/54。
