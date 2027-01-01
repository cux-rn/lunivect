# RFC-0030 · 叠加窗口、透明交换链与点击穿透

- **状态**：Accepted（2026-12-21，Claude，PR #380）
- **任务**：`T5-OPUS-A`（Opus 参考应用工作包 A；Phase 5）
- **起草**：Neon（2026-12-21）
- **审定**：Claude（2026-12-21，`OQ-1`–`OQ-3` 已定案，见 §6）
- **关联文档**：`RFC-0029` §7.1 / 决策 G（引用本 RFC 作为**透明交换链唯一权威定义**）、`RFC-0021`、`RFC-0026`、`docs/api/01-c-api-conventions.md`

---

## 1. 背景与目标

桌面歌词条、悬浮迷你播放卡片、自绘系统托盘菜单与覆盖层工具需要以下组合能力：

1. 逐像素 alpha 透明顶层窗口（与 `RFC-0029` §7.1 窗口材质共享同一个 GPU 透明交换链能力，避免两套重复 API）；
2. 运行时可切换的整窗跨进程点击穿透（click-through）；
3. 运行时可调节的整窗不透明度（opacity）；
4. 不抢焦点 / 不激活（no-activate）；
5. 不归属主窗口（**复用现有** `lnv_platform_window_set_parent(p, win, NULL)`，`include/lunivect/platform.h:716`）；
6. 不进任务栏与窗口切换列表（**复用现有** `LNV_PLATFORM_WINDOW_UTILITY = 0x100u`，`include/lunivect/platform.h:344`）。

当前仓库现状核对：
- `src/gpu/d3d11/d3d11.c:2471` 使用 `DXGI_ALPHA_MODE_UNSPECIFIED`；
- `src/gpu/vulkan/vulkan.c:2900` 优先选择 `VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR`；
- `include/lunivect/platform.h:331-344` 已占用位 `0x1u`–`0x100u`，尚无 `TRANSPARENT`、`NO_ACTIVATE`、点击穿透与不透明度接口；
- 仓库绑定 SDL3 版本为 **`3.4.22`**（`cmake/LunivectConfig.cmake.in:31`）。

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
- **D3D11 / D3D12（Windows）**：`alpha_mode == PREMULTIPLIED` 时改用 `CreateSwapChainForComposition` + `DXGI_ALPHA_MODE_PREMULTIPLIED` + DirectComposition 绑定到 `HWND`；**`WS_EX_NOREDIRECTIONBITMAP` 必须在创建窗口时设置，不可事后追加，故调用方建窗时必须传入 `LNV_PLATFORM_WINDOW_TRANSPARENT`**（若建窗未设该标志，后续创建透明交换链必须返回 `LNV_ERR_PRECONDITION`）。**注意整窗不透明度由 DirectComposition 根视觉（`IDCompositionVisual`）的 `opacity` 承担，不调用 `SetLayeredWindowAttributes`。**
- **Metal（macOS / iOS）**：设 `CAMetalLayer.isOpaque = NO`（清屏 alpha = 0 预乘）。
- **Vulkan**：查询 `VkSurfaceCapabilitiesKHR.supportedCompositeAlpha`；Linux Wayland 常支持 `PRE_MULTIPLIED`，**Windows 上 Vulkan 通常仅支持 `OPAQUE`，故不置位能力位，返回 `LNV_ERR_UNSUPPORTED`（窗口材质回退应用内模糊）**。
- **GLES3**：EGL `EGL_ALPHA_SIZE >= 8` 且表面/合成器支持预乘透明（Wayland/Android 局部支持），否则返回 `LNV_ERR_UNSUPPORTED`。

若应用以 `LNV_PLATFORM_WINDOW_TRANSPARENT` 创建窗口并请求 `LNV_GPU_ALPHA_PREMULTIPLIED`，而底层 GPU 后端或合成器不支持该能力位，必须显式返回 `LNV_ERR_UNSUPPORTED`（禁止静默退回不透明并假装成功）。清屏及绘制输出均为**预乘 Alpha**（`RGB <= A`）。

---

## 3. 平台窗口 API 草案（`@stability experimental`）

### 3.1 新窗口创建标志（`include/lunivect/platform.h`）

```c
#define LNV_PLATFORM_WINDOW_TRANSPARENT 0x200u  /* per-pixel premultiplied alpha backing; required at creation on Windows (WS_EX_NOREDIRECTIONBITMAP) */
#define LNV_PLATFORM_WINDOW_NO_ACTIVATE 0x400u  /* do not steal keyboard focus on show/click */
```

- 与既有 `LNV_PLATFORM_WINDOW_BORDERLESS`（`0x4u`）、`LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP`（`0x40u`）、`LNV_PLATFORM_WINDOW_UTILITY`（`0x100u`）自由组合。
- 不归属主窗口直接传 `parent = NULL` 或运行时调 `lnv_platform_window_set_parent(platform, win, NULL)`。

### 3.2 平台能力位（追加至 `LnvPlatformCapsEx` 尾部）

> 说明：既有 `LnvPlatformCaps`（`include/lunivect/platform.h:199`）**没有 `size` 字段**（按 `RFC-0021` 不可尾部追加）；而 **`LnvPlatformCapsEx`**（`include/lunivect/platform.h:230`）带 `uint32_t size` 并已承载 `RFC-0026`/`RFC-0025` 全部新增能力位。因此将以下 4 个字段追加到 `LnvPlatformCapsEx` 尾部（若审定要求同步处理 `LnvPlatformCaps` 则另记勘误）：

```c
/* Tail additions on LnvPlatformCapsEx (guarded by size; @stability experimental) */
bool window_transparent;     /* LNV_PLATFORM_WINDOW_TRANSPARENT supported */
bool window_click_through;   /* lnv_platform_window_set_click_through supported */
bool window_opacity;         /* lnv_platform_window_set_opacity supported */
bool window_no_activate;     /* LNV_PLATFORM_WINDOW_NO_ACTIVATE supported */
```

### 3.3 运行时控制函数

```c
/**
 * Toggle whole-window cross-process pointer click-through at runtime.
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

## 4. 全平台实现矩阵、SDL3 核实与诚实退化

### 4.1 SDL3 Windows 透明实现核实（`OQ-2`）

已核实 SDL3 上游实现与本仓库绑定版本（**SDL3 3.4.22**）：
1. **`SDL_WINDOW_TRANSPARENT`**：在 Windows `WIN_CreateWindow`（`SDL_windowswindow.c`）中通过 **`DwmEnableBlurBehindWindow`** 配合空区域 `CreateRectRgn(-1, -1, 0, 0)` 开启 DWM 合成透明，**不设置 `WS_EX_NOREDIRECTIONBITMAP`，也不是 DirectComposition 交换链路径**，因此不能在 Windows 上直接依赖 `SDL_WINDOW_TRANSPARENT` 替代 D3D 透明交换链。
2. **自定义 `WS_EX_*` 属性版本**：`SDL_PROP_WINDOW_CREATE_WIN32_STYLE_EX_NUMBER` 为 SDL3 后续版本（3.6.0+）新增属性，本仓库当前锁定的 **`3.4.22` 不含该属性**。
3. **结论**：Windows 透明窗口路径由平台层自行调用 `CreateWindowExW`（带 `WS_EX_NOREDIRECTIONBITMAP`，按需叠加 `WS_EX_NOACTIVATE`），再经 `SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER` 交由 SDL3 包装（保留 SDL3 事件/DPI/键盘/IME 管线，不维护两套窗口壳）。若未来升级 SDL3 至 `>= 3.6.0`，可评估改用 `SDL_PROP_WINDOW_CREATE_WIN32_STYLE_EX_NUMBER`。

### 4.2 平台矩阵

| 平台 / 后端 | 逐像素透明交换链 | 点击穿透 | 窗口不透明度 | 不抢焦点 / 无激活 | 约束与退化 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Windows · D3D11 / D3D12** | 自建 `HWND`（`WS_EX_NOREDIRECTIONBITMAP`）+ `SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER` + DirectComposition + `CreateSwapChainForComposition`（`DXGI_ALPHA_MODE_PREMULTIPLIED`） | **`WS_EX_LAYERED \| WS_EX_TRANSPARENT`**（`WM_NCHITTEST` `HTTRANSPARENT` 仅转给同线程窗口，无法穿透至其他进程，故弃用） | **DComp 根视觉 opacity**（**不**调用 `SetLayeredWindowAttributes`） | `WS_EX_NOACTIVATE` + `ShowWindow(SW_SHOWNOACTIVATE)` | 实现 PR 第 1 步先做原型，在 **Win10 22H2 与 Win11** 实测“layered + transparent + DComp 交换链”正常显示与跨进程穿透并将结果回写本 RFC。 |
| **Windows · Vulkan** | 通常仅支持 `OPAQUE`（返回 `LNV_ERR_UNSUPPORTED`） | 同上 | 同上 | 同上 | 透明需求须走 D3D11/D3D12 或由应用回退不透明边框。 |
| **macOS · Metal** | `CAMetalLayer.isOpaque = NO` + `NSWindow.opaque = NO` + `backgroundColor = clearColor` | `NSWindow.ignoresMouseEvents = YES` | `NSWindow.alphaValue` | 平台层自己建 `NSPanel` 交给 SDL，只在写了 `NO_ACTIVATE` 时（§4.3） | 实测见 §8。全屏空间、多屏异倍 DPI 切换未测试。 |
| **Linux · X11** | 本仓库构建 SDL3 未启用 GL/EGL，`X11_CreateWindow` 忽略 `SDL_WINDOW_TRANSPARENT` 与 `SDL_HINT_VIDEO_X11_WINDOW_VISUALID`；由平台层在 SDL 的 `Display*` 上自建 32-bit ARGB TrueColor `Window` + `Colormap`，经 `SDL_PROP_WINDOW_CREATE_X11_WINDOW_NUMBER` 交 SDL 包装；无合成器（`_NET_WM_CM_S<screen>` 无主）能力位不置、建窗返回 `LNV_ERR_UNSUPPORTED` | XShape `ShapeInput` 设为空区域（`dlopen("libXext.so.6")`），恢复传 `None` 保留 `CUSTOM_CHROME` 命中 | `_NET_WM_WINDOW_OPACITY`（`SDL_SetWindowOpacity`）；无合成器返回 `LNV_ERR_UNSUPPORTED` | `WM_HINTS.input = False` + `_NET_WM_USER_TIME = 0`（无 WM 环境下 `show` 时还原前焦点）；显示/点击/IME 不抢焦点，XDND 可正常投递，显式 `raise` 才给焦点 | 无运行中合成器时透明与不透明度返回 `LNV_ERR_UNSUPPORTED`；材质（RFC-0054）1.0 不做。 |
| **Linux · Wayland** | `SDL_WINDOW_TRANSPARENT`（不设 `opaque_region`，交换链用 `PRE_MULTIPLIED` 或 EGL `ALPHA_SIZE=8`） | `wl_surface.set_input_region(空 wl_region)` + `commit`，恢复传 `NULL` + `commit`（显示时重套，与 `CUSTOM_CHROME`、拖入不冲突） | `wp_alpha_modifier_v1`（`SDL_SetWindowOpacity` + `wl_surface.commit`）；合成器无此协议时能力位为假并返回 `LNV_ERR_UNSUPPORTED` | **1.0 不做**（不抢焦点、置顶、定位均需 `wlr-layer-shell`，GNOME 与 SDL3 不支持；对应能力位为假，调用返回 `LNV_ERR_UNSUPPORTED`） | 材质（RFC-0054）1.0 不做（返回 `LNV_ERR_UNSUPPORTED`，退回程序内模糊）。 |
| **Android** | 应用内透明 Surface（`PixelFormat.TRANSLUCENT`）；跨应用悬浮窗放 1.x | 仅应用内叠加视图（跨应用返回 `LNV_ERR_UNSUPPORTED`） | 应用内视图 alpha | 跨应用返回 `LNV_ERR_UNSUPPORTED` | 1.0 不引入 `SYSTEM_ALERT_WINDOW` 权限流程（`OQ-3`）。 |
| **iOS** | `UIView.opaque = NO`（仅应用内场景） | `UIView.isUserInteractionEnabled = false`（仅应用内叠加视图） | `UIView.alpha` | 不适用（返回 `LNV_ERR_UNSUPPORTED`） | `UTILITY` / 跨应用透明叠加在 iOS 一律返回 `LNV_ERR_UNSUPPORTED`。 |

---

### 4.3 macOS 的“不抢焦点”（2027-01-01）

点一下不把程序带到前台，在 macOS 上只有 `NSPanel` 能做到。在 GitHub 的 macOS 26 上逐个试过（`tests/platform/macos_facts.m` 的 `focus` 组，别的程序在前台时用鼠标点我们的窗口）：

| 窗口 | 点一下以后 |
| :--- | :--- |
| `NSWindow` | 程序到前台 |
| `NSWindow` 或 SDL 的窗口，另设 `NSWindowStyleMaskNonactivatingPanel` | 程序到前台：这一位只对 `NSPanel` 有用 |
| `SDL_WINDOW_NOT_FOCUSABLE` | 程序到前台 |
| `acceptsFirstMouse:` 里调用 `preventWindowOrdering` | 程序到前台 |
| `NSPanel` 加 `NSWindowStyleMaskNonactivatingPanel` | 不动 |
| 同一个 `NSPanel`，经 `SDL_PROP_WINDOW_CREATE_COCOA_WINDOW_POINTER` 交给 SDL 包装 | 不动 |

所以走最后一行：写了 `LNV_PLATFORM_WINDOW_NO_ACTIVATE` 的窗口由平台层建（`src/platform/window_cocoa.m`），别的窗口仍由 SDL 建，一行不变。约定和 Windows 一样：

| 做什么 | 结果 |
| :--- | :--- |
| 显示、点击、在里面拖 | 活动程序和它的键盘窗口都不变；按键仍然给它。窗口收得到点击、悬停、滚轮，光标也跟着变 |
| 点里面的文字框 | 框里有光标，但按键不来：键盘还在前面的程序手里 |
| `lnv_platform_window_raise` | 这个窗口拿到键盘，可以打字；我们的程序仍然不到前台，菜单栏还是对方的 |
| 拿到键盘以后用户点了别处 | 键盘还给别处。再点这个窗口不会自己拿回来，要再调一次 `raise` |
| 前面的程序在全屏 | 窗口显示在全屏的上面（再加 `ALWAYS_ON_TOP`），不把用户带离那个空间 |
| 自己全屏 | 写了 `RESIZABLE` 才能。和普通窗口一样占一个单独的空间，这时程序会到前台，键盘仍然不拿；出来以后是原来的大小 |
| 关掉 | SDL 不关不是它建的窗口，由平台层关 |
| 加上材质 | 一直是窗口不在前面时的样子，系统按活动程序来画 |

和 Windows 不同的一处：macOS 上程序不在前台时，这个窗口里的快捷键也到不了菜单栏。没有试过的：输入法的候选窗、旁白、两块屏之间。

## 5. 安全、生命周期、文字输入与验证计划

- **无障碍与焦点**：`NO_ACTIVATE` 窗口不打断其他应用 IME 组合或抢占焦点；`click_through = true` 时 `LnvApp` 不向其派发悬停/点击事件。
- **IME 候选框变换映射（DR 补充）**：若叠加窗或内部画布应用了 2D/3D 缩放、旋转或倾斜变换，IME 候选框与预编辑下划线坐标须经完整变换映射后再上报平台（细则同步在 `RFC-0029` Rev 2 §6.1）。
- **验收测试**：
  1. **Windows 原型门禁（实现 PR 第 1 步）**：在 Win10 22H2 与 Win11 验证 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT` + DirectComposition 交换链正常显示、拖动缩放无黑边闪烁、跨进程点击确实穿透至下层其他程序；
  2. Host 单测：参数边界（NaN/Inf/`<0`/`>1` opacity）、标志组合、`LnvPlatformCapsEx` 4 个新字段与 `size` 守卫、生命周期销毁安全；
  3. Windows / Linux（Xvfb + XComposite / Weston）/ macOS：像素回读验证透明合成（alpha=0 与 alpha=128 预乘）、穿透切回恢复、无激活 `show` 不改变前台窗口句柄；Wayland 无 `wlr-layer-shell` 环境验证置顶/定位返回 `LNV_ERR_UNSUPPORTED`；
  4. 与 `RFC-0029` §7.1 `DWMWA_SYSTEMBACKDROP_TYPE` 联动回归。

---

## 6. 开放问题定案（2026-12-21，Claude）

- **OQ-1（已定案：方案 A）**：`WM_NCHITTEST` 返回 `HTTRANSPARENT` 仅转给**同线程**下层窗口，无法实现跨程序点击穿透，故方案 B 不成立。使用 `WS_EX_LAYERED | WS_EX_TRANSPARENT`；在 `WS_EX_NOREDIRECTIONBITMAP` + DirectComposition 路径下，整窗不透明度走 **DComp 视觉 opacity**（不调 `SetLayeredWindowAttributes`）。实现 PR 第一步在 Win10 22H2 和 Win11 做原型验证并回写结果。
- **OQ-2（已定案：方案 A，自建 HWND 包装）**：复用 SDL3，但 Windows 上不依赖 `SDL_WINDOW_TRANSPARENT`（其走 `DwmEnableBlurBehindWindow` 空区域，非 DComp 交换链）。本仓库 SDL3 3.4.22 无 `SDL_PROP_WINDOW_CREATE_WIN32_STYLE_EX_NUMBER`，因此由平台层自建带 `WS_EX_NOREDIRECTIONBITMAP` 的 `HWND`，经 `SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER` 交 SDL3 包装。
- **OQ-3（已定案：方案 A）**：1.0 仅做桌面端完整叠加窗口 + 移动端应用内透明 Surface，跨应用悬浮窗（`SYSTEM_ALERT_WINDOW`）留 1.x。

---

## 7. Windows 原型门禁实测记录（2026-12-22）

按 §4.2 / §5 要求，在仓库外构建了独立 Windows 原型（未改动公共头或模块源码），验证 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE` + SDL3 3.4.22 包装 + DirectComposition 预乘透明交换链 + `WS_EX_LAYERED | WS_EX_TRANSPARENT` 跨进程点击穿透 + DComp 视觉不透明度。

- **实测环境**：Windows 11（`10.0.26300`），硬件 D3D11 适配器，SDL3 `3.4.22`；**未在 Windows 10 22H2 上测试**（本机无 Win10 环境，需补测）。
- **隐私受控截图**：[rfc0030-win11-proto.png](assets/rfc0030-win11-proto.png)（左：不透明度 `1.0`、穿透关闭；右：DComp 视觉不透明度 `0.45`、穿透开启）。截取前校验四角与中心均属于测试自有进程（自有不透明棋盘格背景窗 + 子进程目标窗 + 叠加窗），不含桌面、任务栏或其他应用像素。

| 验证项 | 结果 | 实测输出 / 像素核对 |
| :--- | :--- | :--- |
| SDL3 3.4.22 包装外部 `HWND`（`SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER`） | 通过 | `sdl_wrap=ok exstyle=0x8200080 has_noredir=1 has_noactivate=1`（保留 `WS_EX_NOREDIRECTIONBITMAP` 与 `WS_EX_NOACTIVATE`） |
| `ShowWindow(SW_SHOWNOACTIVATE)` 不抢焦点 | 通过 | `no_activate_preserved_fg=1`（子进程目标窗保持前台） |
| D3D11 + DirectComposition `CreateSwapChainForComposition`（`DXGI_ALPHA_MODE_PREMULTIPLIED`） | 通过 | `dcomp_swapchain=ok driver=hardware`；左图蓝色目标上叠加 `alpha=0.72` 翠绿卡片像素 `(21, 133, 131)`、珊瑚红胶囊 `(235, 71, 56)` |
| 穿透关闭（Phase A） | 通过 | `phase_a_hit_is_ov=1`、`overlay_delta=1 child_delta=0` |
| 穿透开启（Phase B，`WS_EX_LAYERED \| WS_EX_TRANSPARENT`，不调 `SetLayeredWindowAttributes`）+ DComp 视觉不透明度 `0.45` | 通过 | `phase_b_exstyle=0x82800a8 gle=0 hit_is_target=1 hit_pid_is_child=1`、`overlay_delta=0 child_delta=1`；胶囊合成像素 `(126, 86, 123)`（理论 `0.45*(235,71,56)+0.55*(36,98,178)=(125.6,85.9,123.1)`，无黑边闪烁） |
| 穿透关闭恢复（Phase C，不透明度恢复 `1.0`） | 通过 | `phase_c_ct_recovered overlay_delta=1 child_delta=0` |
| 调整尺寸 `ResizeBuffers` | 通过 | `resize_buffers=0x00000000` |

### 实现注意（供 `T6-FX-09` 参考）

1. **Windows SDK `<dcomp.h>` 仅支持 C++ 编译**（含重载成员函数与引用参数，按 C17 编译报 `C2020`/`C2143`）。`T6-FX-09` 的 DirectComposition 辅助层须放在独立 `.cpp` 编译单元中（类似 `d3d12_alloc.cpp` / `a11y_win32.cpp`），对外暴露 C ABI 内部头。
2. 跨进程目标窗若未开启 Per-Monitor DPI v2，GDI 文本居中坐标会受系统缩放影响（上图中子进程 `TARGET (CHILD PID)` 文字偏右下即此原因），不影响 DComp 合成与点击穿透结论。
3. **剩余未测项**：Windows 10 22H2 实测、多屏异倍 DPI 跨屏移动（本机仅单屏 150%）、`DWMWA_SYSTEMBACKDROP_TYPE` 联动回归。

### 实现阶段补充记录（Part 1：API + Host + Win32 / D3D11 / D3D12）

- **真实拖动缩放闪烁门禁（2026-12-22 在 Win11 单显示器上由程序测量，无黑帧；负责人亲自拖动的验收仍未进行，见 `KI-1106`）**：`tests/manual/win32_drag_resize.cpp` 用 `SendInput` 进入模态循环、逐帧读取合成画面，透明窗口四组共 3834 帧无黑帧（Debug 构建）。内容落后于边框的问题由 RFC-0003 Rev 2 处理，修复前后的数据见 `KI-300`。更早的一次测量使用 `SetWindowPos` 驱动的仓库外探针，没有进入 `WM_ENTERSIZEMOVE` / `WM_SIZING`，不作为证据。
- **SDL3 3.4.22 包装外部 `HWND` 实现踩坑（已修复）**：
  1. `lnv_sdl_show` 不能绕过 `SDL_ShowWindow` 直接调 `ShowWindow(SW_SHOWNOACTIVATE)`：否则 SDL 内部 `showing_window` 仍为 `false`，`WM_SHOWWINDOW` → `SDL_OnWindowShown` → `WIN_RestoreWindow` 会调用 `ShowWindow(SW_RESTORE)` 反而抢占前台焦点。统一走 `SDL_ShowWindow`（`WIN_ShowWindow` 原生识别 `WS_EX_NOACTIVATE` 并走 `SetWindowPos(SWP_SHOWWINDOW | SWP_NOACTIVATE)`）并设 `SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN = false`。
  2. 传入 `SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER` 时，须同步传入 `ALWAYS_ON_TOP` / `BORDERLESS` / `RESIZABLE` 属性；否则 `SetupWindowData` 会把已设的 `WS_EX_TOPMOST` 清掉。
  3. Windows 11 上添加 `WS_EX_LAYERED` 但未调用 `SetLayeredWindowAttributes` 时，`GetLayeredWindowAttributes` 可返回 `TRUE` 且 `flags=0x0`；校验应断言 `(flags & (LWA_ALPHA | LWA_COLORKEY)) == 0`。
  4. 非 `TRANSPARENT` 普通窗口开启点击穿透并首次添加 `WS_EX_LAYERED` 时，须调用 `SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)`（仅 DComp `TRANSPARENT` 窗口禁止调用 SLWA），否则分层窗口不会显示。
- **返回码勘误（相对于 §2 / §3.3）**：
  - `lnv_gpu_swapchain_create` 对 `LNV_GPU_ALPHA_PREMULTIPLIED` 额外可能返回 `LNV_ERR_PRECONDITION`（HWND 缺少 `WS_EX_NOREDIRECTIONBITMAP`）、`LNV_ERR_BUSY`（同 HWND 已绑定活动透明交换链）和 `LNV_ERR_IO`（DirectComposition / DXGI 调用失败），已同步至 `include/lunivect/gpu.h`。
  - `lnv_platform_window_set_click_through` 与 `lnv_platform_window_set_opacity` 除 §3.3 所列返回码外，还可能返回 `LNV_ERR_PRECONDITION`（窗口句柄丢失或透明桥接状态缺失）、`LNV_ERR_IO`（Win32 `SetWindowLongPtrW` / `SetLayeredWindowAttributes` 或 DComp `SetOpacity` 失败）和 `LNV_ERR_WRONG_THREAD`（非所属线程调用），已与 `include/lunivect/platform.h` 对齐。
  - Android 后端对 `LNV_PLATFORM_WINDOW_TRANSPARENT` / `LNV_PLATFORM_WINDOW_NO_ACTIVATE` 返回 `LNV_ERR_UNSUPPORTED`。
- **Part 1 范围与未测项**：Part 1 落地公共 API、Host 后端、Windows Win32/SDL3 与 D3D11/D3D12 DirectComposition（`dcomp.dll` 按需在首次 `attach` 加载，能力位通过 `RtlGetVersion` 按 Win8+ 判断），以及 Vulkan `supportedCompositeAlpha` 校验分支（`LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN` 在 Vulkan/Metal/GLES3 暂不置位，macOS/Linux/Android/iOS 窗口壳与点击穿透/不透明度返回 `LNV_ERR_UNSUPPORTED`，留 Part 2）。**未在 Windows 10 22H2 与物理多屏异倍 DPI 上测试**（详见 `KI-1106`）。

## 8. macOS 实测记录（2027-01-01）

GitHub 的 macOS 26 虚拟机，1024×768，1 倍，有 Metal。用例是 `conformance.platform.cocoa.transparent`、`material`、`fullscreen`、`click_through` 和 `gpu.metal.transparent`；屏幕上的像素用系统的截图函数读回来，那台机器允许，不弹授权。

- **逐像素透明**：左蓝右白的窗口垫在下面，上面画一半不透明的绿，蓝底上读到 (0,128,127)；整个窗口再设 0.5 的不透明度，读到 (0,64,191)。
- **点击穿透**：打开时点击落到下面那个窗口，关掉以后又落到我们的。SDL 每次收到鼠标移动都会把 `ignoresMouseEvents` 改回去，所以平台层在每次取事件之后重设。
- **进出全屏**：透明的窗口进全屏再出来仍然透明。
- **没有阴影**：SDL 给透明的窗口关掉阴影；有材质时打开。
- **未测试**：真的显示器、2 倍屏、多屏、HDR；macOS 26 以前的系统。
