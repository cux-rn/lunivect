# RFC-0030 · 叠加窗口、透明交换链与点击穿透

- **状态**：Draft（待 Claude 审定；**接受前不编写任何实现代码**）
- **任务**：`T5-OPUS-A`（Opus 参考应用工作包 A；Phase 5）
- **起草**：Neon（2026-12-21）
- **审定**：待 Claude 审定（开放问题见 §6）
- **关联文档**：`RFC-0029` §7.1 / 决策 G（引用本 RFC 作为**透明交换链唯一权威定义**）、`RFC-0021`、`RFC-0026`、`docs/api/01-c-api-conventions.md`

---

## 1. 背景与目标

桌面歌词条、悬浮迷你播放卡片、自绘系统托盘菜单与覆盖层工具需要以下组合能力：

1. 逐像素 alpha 透明顶层窗口（与 `RFC-0029` §7.1 窗口材质共享同一个 GPU 透明交换链能力，避免两套重复 API）；
2. 运行时可切换的整窗点击穿透（click-through）；
3. 运行时可调节的整窗不透明度（opacity）；
4. 不抢焦点 / 不激活（no-activate）；
5. 不归属主窗口（**复用现有** `lnv_platform_window_set_parent(p, win, NULL)`，`include/lunivect/platform.h:716`）；
6. 不进任务栏与窗口切换列表（**复用现有** `LNV_PLATFORM_WINDOW_UTILITY = 0x100u`，`include/lunivect/platform.h:344`）。

当前仓库现状核对：
- `src/gpu/d3d11/d3d11.c:2471` 使用 `DXGI_ALPHA_MODE_UNSPECIFIED`；
- `src/gpu/vulkan/vulkan.c:2900` 优先选择 `VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR`；
- `include/lunivect/platform.h:331-344` 已占用位 `0x1u`–`0x100u`，尚无 `TRANSPARENT`、`NO_ACTIVATE`、点击穿透与不透明度接口。

---

## 2. 透明交换链 GPU API（唯一权威定义，由 `RFC-0029` §7.1 引用）

按 2026-12-21 Claude 审定（PR #378 `OQ-3`），透明交换链 GPU 扩展统一在本节定义，`RFC-0029` 窗口材质直接引用本节、不重复声明：

```c
/* include/lunivect/gpu.h (@stability experimental, RFC-0021 tail extension) */
typedef uint32_t LnvGpuAlphaMode;
#define LNV_GPU_ALPHA_OPAQUE        0u   /* default: preserves existing opaque behavior */
#define LNV_GPU_ALPHA_PREMULTIPLIED 1u   /* transparent window backing (RGB premultiplied by A) */

/* Cap bit in LnvGpuCaps::features: LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN */
/* Tail field on LnvGpuSwapchainDesc (guarded by size): LnvGpuAlphaMode alpha_mode; */
```

五后端影响概览：
- **D3D11 / D3D12（Windows）**：`alpha_mode == PREMULTIPLIED` 时改用 `CreateSwapChainForComposition` + `DXGI_ALPHA_MODE_PREMULTIPLIED` + DirectComposition 绑定到 `HWND`；**注意 Windows 上 `WS_EX_NOREDIRECTIONBITMAP` 必须在创建窗口时设置，不可事后追加，故调用方建窗时必须传入 `LNV_PLATFORM_WINDOW_TRANSPARENT`**（若窗口创建时未设该标志，后续创建透明交换链必须返回 `LNV_ERR_PRECONDITION`）。需实测拖动/缩放无边缘闪烁。
- **Metal（macOS / iOS）**：设 `CAMetalLayer.isOpaque = NO`（清屏 alpha = 0 预乘）。
- **Vulkan**：查询 `VkSurfaceCapabilitiesKHR.supportedCompositeAlpha`；Linux Wayland 常支持 `PRE_MULTIPLIED`，**Windows 上 Vulkan 通常仅支持 `OPAQUE`，故不置位能力位，返回 `LNV_ERR_UNSUPPORTED`（窗口材质回退应用内模糊）**。
- **GLES3**：EGL `EGL_ALPHA_SIZE >= 8` 且表面/合成器支持预乘透明（Wayland/Android 局部支持），否则返回 `LNV_ERR_UNSUPPORTED`。

若应用以 `LNV_PLATFORM_WINDOW_TRANSPARENT` 创建窗口并请求 `LNV_GPU_ALPHA_PREMULTIPLIED`，而底层 GPU 后端或合成器不支持该能力位，必须显式返回 `LNV_ERR_UNSUPPORTED`（禁止静默退回不透明并假装成功）。清屏及绘制输出均为**预乘 Alpha**（RGB ≤ A）。

---

## 3. 平台窗口 API 草案（`@stability experimental`）

### 3.1 新窗口创建标志（`include/lunivect/platform.h`）

```c
#define LNV_PLATFORM_WINDOW_TRANSPARENT 0x200u  /* per-pixel premultiplied alpha backing; required at creation on Windows (WS_EX_NOREDIRECTIONBITMAP) */
#define LNV_PLATFORM_WINDOW_NO_ACTIVATE 0x400u  /* do not steal keyboard focus on show/click */
```

- 与既有 `LNV_PLATFORM_WINDOW_BORDERLESS`（`0x4u`）、`LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP`（`0x40u`）、`LNV_PLATFORM_WINDOW_UTILITY`（`0x100u`）自由组合。
- 不归属主窗口直接传 `parent = NULL` 或运行时调 `lnv_platform_window_set_parent(platform, win, NULL)`。

### 3.2 运行时控制函数

```c
/**
 * Toggle whole-window pointer click-through at runtime.
 * @thread owner thread @ownership Borrows `platform` and `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
 */
LNV_API LnvResult lnv_platform_window_set_click_through(LnvPlatform *platform,
                                                      LnvPlatformWindow *window,
                                                      bool enabled);

/**
 * Set whole-window opacity multiplier in [0.0f, 1.0f].
 * Non-finite or out-of-[0, 1] values return LNV_ERR_INVALID_ARGUMENT without mutating window state.
 * @thread owner thread @ownership Borrows `platform` and `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
 */
LNV_API LnvResult lnv_platform_window_set_opacity(LnvPlatform *platform,
                                                  LnvPlatformWindow *window,
                                                  float opacity);
```

- `lnv_platform_window_set_opacity` 仅接受有限值且 `0.0f <= opacity && opacity <= 1.0f`；非法值返回 `LNV_ERR_INVALID_ARGUMENT` 且不改变当前窗口状态。
- `lnv_platform_window_set_click_through` 从 `true` 切回 `false` 后，必须恢复原窗口命中测试/输入区域（不得丢失 `CUSTOM_CHROME` 标题栏命中回调）。

---

## 4. 全平台实现矩阵与诚实退化

| 平台 / 后端 | 逐像素透明交换链 | 点击穿透 | 窗口不透明度 | 不抢焦点 / 无激活 | 约束与退化 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Windows · D3D11 / D3D12** | `WS_EX_NOREDIRECTIONBITMAP` + DirectComposition + `CreateSwapChainForComposition`（`DXGI_ALPHA_MODE_PREMULTIPLIED`） | `WS_EX_TRANSPARENT` + `WS_EX_LAYERED`（或 `WM_NCHITTEST` 返回 `HTTRANSPARENT`；注意与 DComp 兼容性实测，见 OQ-1） | `SetLayeredWindowAttributes` / DComp 根视觉 opacity | `WS_EX_NOACTIVATE` + `ShowWindow(SW_SHOWNOACTIVATE)` | 拖动/缩放须验证无边缘闪烁；Win10/Win11 均支持。 |
| **Windows · Vulkan** | 通常仅支持 `OPAQUE`（返回 `LNV_ERR_UNSUPPORTED`） | 同上 | 同上 | 同上 | 透明需求须走 D3D11/D3D12 或由应用回退不透明边框。 |
| **macOS · Metal** | `CAMetalLayer.isOpaque = NO` + `NSWindow.opaque = NO` + `backgroundColor = clearColor` | `NSWindow.ignoresMouseEvents = YES` | `NSWindow.alphaValue` | `NSWindowStyleMaskNonactivatingPanel`（`NSPanel`） | 全屏空间与多屏异倍 DPI 切换须验证输入穿透仍生效。 |
| **Linux · X11** | 32-bit ARGB visual（匹配合成器 `XComposite`；无合成器返回 `LNV_ERR_UNSUPPORTED`） | XShape `ShapeInput` 设为空区域（恢复时清空覆盖） | `_NET_WM_WINDOW_OPACITY` | `_NET_WM_STATE` / `override_redirect` 慎用，优先 `WM_HINTS.input = False` | 无运行中合成器时透明与不透明度返回 `LNV_ERR_UNSUPPORTED`。 |
| **Linux · Wayland** | 透明 `wl_surface`（`compositeAlpha = PRE_MULTIPLIED` 或 EGL `ALPHA_SIZE=8`） | `wl_surface.set_input_region(空 wl_region)`，恢复传 `NULL` | 视合成器协议，无协议则返回 `LNV_ERR_UNSUPPORTED` | 无标准无激活创建提示时由 `xdg_surface` 默认，或按 `ext-layer-shell` 未来评估 | 须在 `wl_surface.commit` 后生效。 |
| **Android** | 活动窗口或 `WindowManager` 叠加窗 `PixelFormat.TRANSLUCENT`（跨应用悬浮窗需用户授予 `SYSTEM_ALERT_WINDOW`，否则 `LNV_ERR_ACCESS_DENIED` / `UNSUPPORTED`） | `FLAG_NOT_TOUCHABLE`（仅同进程浮动层/已授权叠加窗） | `WindowManager.LayoutParams.alpha` | `FLAG_NOT_FOCUSABLE` | 非叠加 Activity 请求无激活/穿透时如实返回 `LNV_ERR_UNSUPPORTED`。 |
| **iOS** | `UIView.opaque = NO`（仅应用内场景；系统不支持独立桌面顶层悬浮窗） | `UIView.isUserInteractionEnabled = false`（仅应用内叠加视图） | `UIView.alpha` | 不适用（返回 `LNV_ERR_UNSUPPORTED`） | `UTILITY` / 跨应用透明叠加在 iOS 一律返回 `LNV_ERR_UNSUPPORTED`。 |

---

## 5. 安全、生命周期与验证计划

- **无障碍与焦点**：`NO_ACTIVATE` 窗口不打断其他应用 IME 组合或抢占焦点；`click_through = true` 时 `LnvApp` 不向其派发悬停/点击事件。
- **验收测试**：
  1. Host 测试：参数边界（NaN/Inf/`<0`/`>1` opacity）、标志组合、生命周期销毁安全；
  2. Windows / Linux（Xvfb + XComposite / Weston）/ macOS：透明窗口像素回读验证背景穿透（alpha=0 区域与 alpha=128 预乘合成）、点击穿透切回恢复、无激活 `show` 不改变前台窗口句柄；
  3. 与 `RFC-0029` §7.1 `DWMWA_SYSTEMBACKDROP_TYPE` 联动回归（无双重透明或黑边闪烁）。

---

## 6. 开放问题（交 Claude 审定）

- **OQ-1（Windows DComp + `WS_EX_LAYERED` 组合）**：`WS_EX_NOREDIRECTIONBITMAP` 与 `SetLayeredWindowAttributes` 在部分 Windows 版本不能混用。建议**方案 A**：Windows 透明交换链下，`opacity` 由 DirectComposition 根视觉（或着色器全局透明度系数）承载，`click_through` 使用 `WS_EX_TRANSPARENT | WS_EX_LAYERED`（仅验证不影响 DComp 提交）或 `SetWindowLongPtr(GWL_EXSTYLE)` + 独立实测矩阵；否则退回**方案 B**（DComp + `WM_NCHITTEST` `HTTRANSPARENT`）。
- **OQ-2（SDL3 vs 原生分支）**：SDL3 3.4.22 已提供 `SDL_WINDOW_TRANSPARENT`、`SDL_SetWindowOpacity`、`SDL_SetWindowShape` 与 `SDL_WINDOW_NOT_FOCUSABLE`。建议**方案 A**：复用 SDL3 创建标志与不透明度，点击穿透与 DComp 交换链在 Windows/macOS/Linux 原生钩子实现并逐后端实测；避免完全绕过 SDL3 维护两套窗口壳。
- **OQ-3（Android 跨应用悬浮窗）**：1.0 仅覆盖**应用内透明 Surface**（返回 `UNSUPPORTED` 给跨应用 `SYSTEM_ALERT_WINDOW`）还是同时引入前台悬浮权限流程？建议**方案 A**：1.0 仅做桌面端完整叠加窗口 + 移动端应用内透明 Surface，跨应用悬浮窗留 1.x。
