# 18. 排障手册

> 只收写真实会遇到、且能在仓库源码或 `KNOWN_ISSUES.md` 中查到出处的故障现象与处置办法。
> 关于 1.0 明确不修改的边界与已知限制，请同时查阅[第 11 章：已知的限制](11-known-limits.md)；Android / iOS 打包特有报错详见[10.11](10-android-app.md)与[9.12](09-ios-app.md)。

## 18.1 先拿到错误文字、能力位与泄漏计数

Lunivect 几乎所有可能失败的接口都返回 `LnvResult`，并在当前线程记录可读的错误详情。定位任何问题前，先打开日志接收器、打印 `lnv_context_last_error(ctx)`、核对 GPU/平台能力位，并在销毁上下文前检查存活对象数：

```c
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"

#include <stdio.h>

static void diag_log_sink(const LnvLogRecord *rec, void *user)
{
    LNV_UNUSED(user);
    fprintf(stderr, "[%d][%s] %s\n", (int)rec->level, rec->module != NULL ? rec->module : "core",
            rec->message != NULL ? rec->message : "");
}

static void diag_print_caps(LnvContext *ctx, const LnvGpuDevice *gpu, const LnvPlatform *platform)
{
    if (gpu != NULL) {
        LnvGpuCaps gc = lnv_gpu_caps_init();
        if (lnv_gpu_device_caps(gpu, &gc) == LNV_OK) {
            fprintf(stderr, "gpu backend=%u software=%d name=%s max_tex2d=%u transparent=%d\n", (unsigned)gc.backend,
                    gc.software ? 1 : 0, gc.device_name, (unsigned)gc.max_texture_2d,
                    (gc.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u ? 1 : 0);
        }
    }
    if (platform != NULL) {
        LnvPlatformCapsEx pc = lnv_platform_caps_ex_default();
        if (lnv_platform_caps_ex(platform, &pc) == LNV_OK) {
            fprintf(stderr, "platform transparent=%d click_through=%d opacity=%d no_activate=%d bg=%d\n",
                    pc.window_transparent ? 1 : 0, pc.window_click_through ? 1 : 0, pc.window_opacity ? 1 : 0,
                    pc.window_no_activate ? 1 : 0, pc.window_background ? 1 : 0);
        }
    }
    if (ctx != NULL) {
        fprintf(stderr, "live_objects=%llu last_error=%s\n", (unsigned long long)lnv_context_live_objects(ctx),
                lnv_context_last_error(ctx));
    }
}
```

常见返回码与代码中的真实成因：

| 返回码 | 常见成因 | 处置办法 |
|---|---|---|
| `LNV_ERR_INVALID_ARGUMENT` | 描述符未初始化导致 `desc.size == 0`（日志写 `size is not set`），或数值越界（含 `NaN`/负尺寸） | 所有带 `size` 字段的结构体一律用 `*_desc_default()` / `*_init()` 初始化（见 [1.5](01-getting-started.md)） |
| `LNV_ERR_WRONG_THREAD` | 在非属主线程调用 `LnvUi`、`LnvGpuDevice`、`LnvPlatform` 或 `LnvAudioOutput` 控制接口 | 工作线程通过 `lnv_ui_post` 或 `lnv_app_wake` 切回属主线程再操作；仅明确标注 `@thread any-thread` 的函数可跨线程调用 |
| `LNV_ERR_PRECONDITION` | 在帧未关闭时调 `lnv_gpu_device_lost` / 恢复；在 `draw`/`measure` 内修改界面树；对非透明窗口调 `lnv_platform_window_set_material`；在 `LNV_AUDIO_MODE_LOW_LATENCY` 下挂 `LNV_AUDIO_DSP_STRETCH` | 按报错提示补齐前置步骤：见 [6.3–6.4](06-embedding.md)、[7.3](07-custom-widgets.md) 与 [5.1](05-audio-and-clocks.md) |
| `LNV_ERR_STALE_HANDLE` | 使用了已销毁的 `LnvNode` / GPU 句柄，或在事件/模型回调销毁节点后继续访问旧句柄或 `self->state` | 回调返回后重新通过 `lnv_node_widget_state` 取状态，不再复用回调前缓存的指针（见 [7.5](07-custom-widgets.md)） |
| `LNV_ERR_BUSY` | 嵌入模式（Vulkan / Metal / D3D12）未按帧调用 `lnv_gpu_frame_completed` 导致在途帧满；iOS/Android 云端文件尚在下载 | 宿主在 GPU 完成第 N 帧后调用 `lnv_gpu_frame_completed(dev, N)`（[6.3](06-embedding.md)）；移动端云文件稍后重试（[8.8](08-ios.md)、[10.5](10-android-app.md)） |
| `LNV_ERR_UNSUPPORTED` | 当前后端或平台未提供该能力（如 Wayland 全局热键/窗口底色/剪贴板 `flush`、无合成器 X11 透明窗、Android `BITPERFECT`） | 先查询 `LnvPlatformCapsEx` / `LnvGpuCaps` 或按文档走退路，不要忽略返回值 |

## 18.2 构建、链接与着色器工具链

| 现象 | 原因 | 解决办法 |
|---|---|---|
| Release（MSVC `/O2`）结果异常，Debug 与 Clang/GCC 均正常 | MSVC 19.44 / 19.52 `/O2` 对固定次数循环中先 `==` 后比较另一常数且携带累加变量的模式存在代码生成错误（`KI-2400`） | 详见 [11.6](11-known-limits.md)：把循环上限放进变量或把 `==` 移到更新累加变量之后 |
| `find_package(Lunivect REQUIRED)` 找不到包 | 安装到了非系统目录（如 `dist/`）而未告诉 CMake | 配置时传 `-DCMAKE_PREFIX_PATH=<安装前缀>` 或 `-DLunivect_DIR=<安装前缀>/lib/cmake/Lunivect`（见 [1.3](01-getting-started.md)） |
| 链接静态目标时报 SDL3 / FreeType / HarfBuzz 符号重复 | 宿主程序自己也链接了同一第三方库 | 改为链接单一共享库目标 `Lunivect::Lunivect`，它仅导出 `lnv_*` 符号（见 [1.3](01-getting-started.md) 与 [ADR-0018](../adr/0018-abi-gate-sdk-and-amalgamation.md)） |
| macOS 链接出版本警告，或编出的程序在较旧 macOS 上打不开 | SDK 目标为 macOS 12.0，外部工程未设置部署目标 | 在外部工程 `project()` 之前写 `set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "")`（见 [1.3](01-getting-started.md)） |
| `tools/shaderc/shaderc.py` 报找不到 `fxc`、`dxc` 或 `spirv-cross` | 缺少 Windows SDK 的 `fxc` 或未安装锁定的 DXC / SPIRV-Cross 工具链 | 在 VS Native Tools 命令行中运行 `python tools/shaderc/fetch_toolchain.py` 安装锁定版本的 DXC 与 SPIRV-Cross（或按 `tools/shaderc/shaderc.py` 顶部注释配置外部路径环境变量） |
| 自定义 Render2D 着色器调用 `lnv_r2d_custom_shader_<name>` 时越界或编不过 | 把 `LnvGpuShaderDesc frags[...]` 的长度写死成了旧长度 4 | 必须使用生成头文件提供的宏 `LNV_SHADERC_MAX_FORMATS`（当前为 6 种格式，见 [2.4](02-render2d-and-text.md)） |
| 打开 `-DLNV_MEDIA_FFMPEG=ON` 后尝试静态链接 FFmpeg 失败 | 项目策略禁止静态链接 LGPL 库，可选 FFmpeg 后端只允许运行时动态加载（`ADR-0008`、`ADR-0015`） | 不要静态链接 `libavcodec`/`libavutil`，按平台动态库版本（59/57、60/58、61/59）放置于应用目录或系统库路径 |

## 18.3 图形、交换链、透明叠加窗与设备丢失

- **在无显卡环境（远程桌面、虚拟机、CI）下自动退回软件渲染**：
  Windows 自动退回 WARP、Linux 退回 Lavapipe/llvmpipe，`lnv_gpu_device_caps` 返回的 `LnvGpuCaps.software` 为 `true`（需要显式强制软件设备时可在 `LnvGpuDeviceDesc.flags` 中设置 `LNV_GPU_DEVICE_SOFTWARE`）。若程序需要按硬件/软件区分性能档位，不要只看 `backend`，同时看 `software`。
- **透明窗口、点击穿透、不透明度或窗口材质不生效或返回 `LNV_ERR_UNSUPPORTED`（`KI-1106`）**：
  - 建窗前先查 `LnvPlatformCapsEx`（`window_transparent`、`window_click_through`、`window_opacity`、`window_no_activate`、`window_materials`）与 `LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN`。
  - **Windows**：必须在创建窗口时传 `LNV_PLATFORM_WINDOW_TRANSPARENT`（内部建 `WS_EX_NOREDIRECTIONBITMAP` 窗口并按需动态加载 `dcomp.dll`），交换链设 `alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED`；DWM 材质（Mica / Acrylic）仅 Windows 11 22621+ 且使用 D3D11/D3D12 时生效，高对比度主题下保持不透明。
  - **Linux X11**：必须有合成器占有 `_NET_WM_CM_S<屏幕号>`，否则 `window_transparent` 为假、建透明窗返回 `LNV_ERR_UNSUPPORTED`。
  - **Linux Wayland**：无 `window_always_on_top`、`window_no_activate`、`window_background`（`KI-301`）与窗口材质。
  - **macOS**：调 `lnv_platform_window_set_material` 前窗口须带 `LNV_PLATFORM_WINDOW_TRANSPARENT`；若系统“辅助功能 → 降低透明度”打开，材质会呈纯色。
  - **Android / iOS**：透明叠加窗与 `LNV_PLATFORM_WINDOW_NO_ACTIVATE` 返回 `LNV_ERR_UNSUPPORTED`。
- **Render2D 某笔图形凭空消失，但 `lnv_render2d_end` 返回 `LNV_OK`**：
  单条绘制命令超限或参数非法（如 `NaN`、路径坐标 `> 1e7`、路径点 `> 65536`、折线点 `> 1024`、`_stroke_curves` `> 65536`、裁剪/变换栈 `> 64`、图层栈 `> 8`）只跳过该命令，其余内容照常绘制。在 `lnv_render2d_end` 之前检查 `lnv_canvas_error(canvas)` 并读 `lnv_context_last_error(ctx)`（见 [2.2](02-render2d-and-text.md) 与 [7.16](07-custom-widgets.md)）。
- **图案画刷（`LNV_PAINT_PATTERN`）始终画不出来**：
  不要在每帧绘制期间新建 `LnvRender2DImage`——新建的图片要到下一次 `lnv_render2d_begin` 才可用，应在初始化或资源变更时创建并复用（见 [2.2](02-render2d-and-text.md)）。
- **嵌入既有引擎时报错 `LNV_ERR_PRECONDITION` 或第 N 帧卡住返回 `LNV_ERR_BUSY`**：
  - Vulkan / D3D12 / Metal 嵌入必须在 `lnv_gpu_begin_frame` **之后**、首次 `lnv_gpu_submit`（`lnv_render2d_end`）**之前**绑定宿主命令缓冲/命令列表（`lnv_gpu_vulkan_set_command_buffer` / `lnv_gpu_d3d12_set_command_list` / `lnv_gpu_metal_set_command_buffer`）；
  - 宿主在 GPU 执行完第 N 帧后必须调用 `lnv_gpu_frame_completed(dev, N)`，否则 `frames_in_flight` 帧后返回 `LNV_ERR_BUSY`；
  - 宿主恢复设备（`lnv_gpu_device_restore_*`）前必须先 `lnv_gpu_end_frame`、`lnv_gpu_device_lost` 并销毁全部旧的导入纹理（`lnv_gpu_texture_destroy`）；Vulkan 导入设备目前无恢复函数，需按顺序销毁并重新导入（见 [6.3–6.4](06-embedding.md)）。
- **设备丢失恢复后自建纹理变成黑的或内容错乱**：
  设备恢复后句柄保持有效，但纹理与缓冲内容不会自动保留。监听 `LNV_EVENT_GPU_DEVICE_RESTORED` 或比较 `lnv_gpu_device_generation(dev)` 变化后重新上传内容（见 [6.4](06-embedding.md) 与 [7.15](07-custom-widgets.md)）。
- **Vulkan 管线缓存文件（`pipelines.bin`）损坏或驱动升级后**：
  加载前由 `pipeline_cache` 校验魔数、版本、设备 UUID 与 CRC32C；不匹配或损坏的文件会自动丢弃重建，不会传给驱动导致崩溃。

## 18.4 界面、布局、文字与输入法

- **创建内置控件失败，日志报 `widget class … is not registered`**：
  Lunivect 按需链接控件：使用前须按组调用 `lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | ...)` 或逐个注册；重型与特效控件（`EffectText`、`AnimatedImage`、`ParticleView`、`TiltView`、`MirrorView`、`GlassView`、`Viewport3D`、`VideoView`）不在通用分组内，须调用各自的 `lnv_ui_register_widget_*` 函数。
- **`.lnvl` 文件中写了自定义控件，`layoutc` / `lnvl-ls` 报未知控件**：
  运行期需把 `lnv_layout_schema_create(ui, &schema)` 传入 `LnvLayoutLoadDesc.schema`；离线检查与编辑器补全需通过 `lnv_layout_schema_write_json` 导出 `widgets.json` 并传给 `layoutc --widgets` / `lnvl-ls --widgets`（见 [7.13](07-custom-widgets.md)）。
- **`.lnvl` 中写 `submenu = { Menu; ... }` 报 `LNVL3002`（`KI-2176`）**：
  1.0 布局语言不支持为 `NodeRef` 属性写内联节点（`nil` 除外）；请在 C 代码中设置或改用 `LnvMenuModel`。
- **`TextArea` 打开压缩成一行的超大日志/JSON 后输入卡顿（`KI-295`）**：
  单行 64 KB 重排约 12–19 ms、1 MB 约 250–550 ms、超 16 MB 显示不全。打开前先按合理长度分行（见 [11.1](11-known-limits.md)）。
- **`ListView` 多选超过 4,096 项后发 `LNV_LIST_CHANGE_RESET` 丢失选中项（`KI-049`）**：
  排序、过滤后优先发细粒度的插入/删除/移动变更，不要整表 `RESET`（见 [11.1](11-known-limits.md)）。
- **Windows 上输入框随机崩溃且调用栈落在外部输入法 DLL（`KI-305`、`KI-2268`）**：
  已确认为第三方“手心输入法”模块破坏内存所致；收集报告时先排查已安装输入法（见 [11.1](11-known-limits.md)）。
- **Linux 或 Android 11 及更旧设备上的泰文/老挝文/高棉文/缅甸文在词中断行（`KI-034`）**：
  缺少系统词典断行器时的预期退路；在词间插入零宽空格 `U+200B` 可控制断点（见 [11.3](11-known-limits.md)）。
- **125% / 150% / 175% 缩放下自定义控件的 1 DIP 细线发虚**：
  `arrange` 给出的内容框可能带小数，细线与格子按 `roundf(x * scale) / scale` 对齐像素，其中 `scale = lnv_node_content_scale(ui, node)`（见 [7.4](07-custom-widgets.md)）。

## 18.5 文件系统、单实例、目录监视、热键与剪贴板

- **Windows 上 `lnv_dir_file_system_create` 打开资源文件总是返回 `LNV_ERR_IO`（`KI-012`）**：
  严格大小写与防符号链接逃逸依赖 `GetFinalPathNameByHandleW`；部分网络盘或虚拟盘不支持该查询时框架宁可拒绝也不绕过校验。请把资源打进 `.lnvpak` 或放回本地磁盘（见 [11.4](11-known-limits.md)）。
- **Windows 上 `lnv_single_instance_acquire` 返回 `LNV_ERR_ACCESS_DENIED`（`KI-1100`）**：
  主实例以管理员权限运行而新实例是普通用户时，SID 校验按 fail-closed 拒绝转发参数。提示用户以相同权限级别启动（见 [11.4](11-known-limits.md)）。
- **`lnv_move_to_trash` 返回 `LNV_ERR_UNSUPPORTED`**：
  常见于网络盘、文件大于回收站上限、系统关闭回收站、Linux Flatpak/Snap 沙盒受限（`KI-2056`）以及 Android/iOS。该函数从不静默永久删除；收到该错误后请先向用户确认，再决定是否调用 `lnv_fs_remove`（见 [1.11](01-getting-started.md)）。
- **Linux 上 `lnv_fs_watch_add` 阻塞明显或收到 `OVERFLOW` 后新子目录不再触发事件（`KI-368`、`KI-369`）**：
  `inotify` 需在添加时遍历目录树并受系统 `fs.inotify.max_user_watches` 上限约束。请把 `lnv_fs_watch_add` 放到工作线程调用，并在收到 `OVERFLOW` 时全量重扫目录（见 [11.4](11-known-limits.md)）。
- **`lnv_platform_hotkeys_set` 返回 `LNV_OK`，但某个热键按了没反应**：
  `set` 成功仅代表表已接收；必须逐个查 `lnv_platform_hotkey_state`：`LNV_ERR_ALREADY_EXISTS` 表示被其他程序占用，`LNV_ERR_UNSUPPORTED` 表示 Wayland / Android / iOS 尚不支持，字母/数字/标点缺少修饰键也会被拒（见 [1.12](01-getting-started.md)）。
- **X11 下外部复制没有触发 `LNV_EVENT_CLIPBOARD_CHANGED`（`KI-2403`）**：
  精简 X 服务器缺少 XFixes 扩展时无法监听剪贴板变更事件，请在用户触发粘贴时直接读取（见 [11.4](11-known-limits.md)）。
- **Wayland 下 `lnv_platform_clipboard_flush` 返回 `LNV_ERR_UNSUPPORTED`**：
  Wayland 核心协议没有类似 X11 `SAVE_TARGETS` 的持久化交接机制；程序退出后剪贴板内容默认不再保留，属协议限制。

## 18.6 声音与视频

- **`LNV_AUDIO_MODE_BITPERFECT` 打开失败（`LNV_ERR_UNSUPPORTED` 或 `LNV_ERR_BUSY`）**：
  `BITPERFECT` 按设计绝不静默降级（见 [5.1](05-audio-and-clocks.md)）：检查是否有其他程序独占音频设备、流格式是否为设备硬件支持的整数格式（macOS 物理整数有效位宽 ≤ 24，满 32 位 `S32` 返回 `LNV_ERR_UNSUPPORTED`）、Linux 是否指定了直通 `hw:` 设备；Android 1.0 返回 `LNV_ERR_UNSUPPORTED`。需要兜底时由应用显式改用 `LNV_AUDIO_MODE_STANDARD` 重试。
- **挂载 `LNV_AUDIO_DSP_STRETCH` 返回 `LNV_ERR_PRECONDITION`**：
  低延迟（`LNV_AUDIO_MODE_LOW_LATENCY`）与直通（`LNV_AUDIO_MODE_BITPERFECT`）模式禁止高延迟变速变调 DSP；改用 `STANDARD` 或 `CREATIVE` 模式（见 [5.1](05-audio-and-clocks.md)）。
- **嵌入 D3D11 时硬件视频解码上报 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD`**：
  宿主自建的 `ID3D11Device` 未调用 `ID3D11Multithread::SetMultithreadProtected(TRUE)`；Lunivect 不会擅自修改宿主设备状态，而是自动退回 CPU 上传路径（见 [6.5](06-embedding.md)）。
- **Windows 无硬件显卡（远程桌面/虚拟机）播放 HEVC 跳转偶尔停顿约 1 秒（`KI-2182`）**：
  系 Windows Media Foundation 软件 HEVC 解码器内部等待导致，有硬件解码器时不会出现（见 [11.5](11-known-limits.md)）。
- **锁屏或切到后台后音乐中断**：
  - iOS：检查 `Info.plist` 是否配置 `UIBackgroundModes = [audio]`，且在播放前调用了 `lnv_platform_set_audio_session(platform, LNV_AUDIO_SESSION_PLAYBACK)`（见 [8.11](08-ios.md)、[9.8](09-ios-app.md)）。
  - Android：检查 `AndroidManifest.xml` 是否声明 `LnvMediaPlaybackService`、`FOREGROUND_SERVICE`、`FOREGROUND_SERVICE_MEDIA_PLAYBACK`，且 `LnvMediaControlsDesc.enable_bg_audio = true`（见 [10.6](10-android-app.md)）。

## 18.7 移动端与 macOS 常见报错索引

- **Android 构建、16 KB 对齐、Activity 与 R8 崩溃**：完整对照表见 [10.11](10-android-app.md)；上架 Google Play 前务必运行 `python tools/android/check_16k_alignment.py <apk_or_aab>` 验证全部 64 位 `.so` 按 16 KB 对齐（见 [10.9](10-android-app.md)、[15.3](15-distribute-android.md)）。
- **iOS Xcode 打包、白边/黑框、60 Hz 上限与隐私清单**：完整对照表见 [9.12](09-ios-app.md)；如果程序调用了 `lnv_fs_disk_space`，必须在应用自身的 `PrivacyInfo.xcprivacy` 中声明 `NSPrivacyAccessedAPICategoryDiskSpace` 并用 `tools/ios/privacy.py` 校验（见 [9.9](09-ios-app.md)、[16.3](16-distribute-ios.md)）。
- **macOS 公证、沙盒与真机实时调整窗口大小**：公证与 App Store 常见失败见 [13.5](13-distribute-macos.md)；真机显示与拖动改大小排查可运行 `examples/device-test`（Windows 侧拖动滞后见 `KI-300`）。
