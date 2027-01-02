# 6. 嵌入既有 D3D11 / Vulkan / Metal / OpenGL 引擎

Lunivect 支持像 Dear ImGui 一样嵌入到已有的 C/C++ 应用或游戏引擎中：**不接管宿主的窗口、消息循环、线程模型或 GPU 设备**，你可以只嵌入 `Render2D`，也可以嵌入完整的 `UI + Layout`。

完整可编译示例：
- D3D11 嵌入：[`examples/embed-d3d11/main.c`](../../examples/embed-d3d11/main.c)
- Vulkan 嵌入：[`examples/embed-vulkan/main.c`](../../examples/embed-vulkan/main.c)
- OpenGL 嵌入（ES 3.0 和桌面 3.3）：[`examples/embed-gles3/main.c`](../../examples/embed-gles3/main.c)
- 完整 UI 嵌入：[`examples/embed-ui/main.c`](../../examples/embed-ui/main.c)

## 6.1 导入宿主 GPU 设备与纹理

根据宿主的图形后端包含对应公共头文件（都能以 C17 和 C++17 编译；各自依赖哪些系统头文件见每行说明）：
- Direct3D 11：`include/lunivect/gpu_d3d11.h` → `lnv_gpu_device_import_d3d11` + `lnv_gpu_texture_import_d3d11`。D3D11 类型只做前置声明，不包含 `<d3d11.h>`；只在 Windows 上可用；
- Vulkan：`include/lunivect/gpu_vulkan.h` → `lnv_gpu_device_import_vulkan` + `lnv_gpu_texture_import_vulkan`。**包含 `<vulkan/vulkan_core.h>`**，编译时需要 Vulkan 头文件：Lunivect 安装时附带它构建所用的 Vulkan-Headers（版本见 `third_party/MANIFEST.json`）；
- Metal：`include/lunivect/gpu_metal.h` → `lnv_gpu_device_import_metal` + `lnv_gpu_texture_import_metal`。不包含任何 Apple 系统头文件，Metal 对象以 `void *` 传递；函数只在 Apple 平台启用 Metal 后端时有定义。
- OpenGL ES 3.0、桌面 OpenGL 3.3：`include/lunivect/gpu_gles3.h` → `lnv_gpu_device_import_gles3`，再用 `lnv_gpu_texture_import_gles3_fbo`（宿主的帧缓冲，例如 Qt 的 `defaultFramebufferObject()`）或 `lnv_gpu_texture_import_gles3`（宿主的纹理）。不包含任何 OpenGL 头文件，函数通过你给的 `get_proc_address` 取。苹果系统上没有。

关键契约（详见 [GPU API 参考](../api/reference/gpu.md)）：
1. **宿主设备生命周期**：Lunivect 持有导入设备的引用，**宿主在 Lunivect 仍在使用该设备期间不得强制释放或析构其底层上下文**；销毁顺序应为先销毁 `LnvUi` / `LnvRender2D` / `LnvGpuDevice`，再销毁宿主 GPU 设备。
2. **不创建交换链、不主动 Submit/Present**：嵌入模式下，每帧把宿主的命令列表/命令缓冲与当前后台缓冲纹理传给 Lunivect 录制，提交与呈现完全由宿主控制。
3. **稳态零分配**：每帧导入临时纹理包装走内部空闲链表复用，稳态帧零堆分配。

OpenGL 没有设备对象和命令缓冲，所以多三条（例子里每条都查了一遍）：
- **调用 Lunivect 的 GPU 函数时，宿主的上下文必须在这个线程上是当前的**，销毁时也一样。只有调用过 `lnv_gpu_device_lost` 以后的销毁例外，那时一个 OpenGL 函数也不会调用。
- **画面在 `lnv_gpu_submit`（`lnv_render2d_end` 里面会调用）时就画了。** Lunivect 动到的状态（绑定的程序、顶点数组、帧缓冲、混合、裁剪、视口……）画完都放回原样。宿主本来就每次重设状态的，给 `LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY`，省掉查询和放回。
- **行是从下往上数的。** 宿主的帧缓冲和纹理通常都这样，所以两个导入描述里 `y_up` 默认是 `true`；自己从上往下存的纹理写 `false`。画倒了先查这一项。

着色器按 `lnv_gpu_device_caps(dev, &caps)` 得到的 `caps.shader_format` 选：ES 和桌面用的不是同一种 GLSL。没有 OpenGL 3 的 Windows（没装显卡驱动）返回 `LNV_ERR_UNSUPPORTED`。

## 6.2 宿主服务（`LnvUiHostServices`）

嵌入完整 UI 而不链接 `Lunivect::Platform` / `Lunivect::App` 时（见 [`examples/embed-ui`](../../examples/embed-ui/main.c)），UI 通过 `LnvUiHostServices`（`ui.h`）回调宿主：剪贴板、光标形状、输入法候选框位置、打开链接与请求重绘。这张表在创建 `LnvUi` 时由 `LnvUiDesc.host` 传入；`host` 为 NULL 时所有服务返回 `LNV_ERR_UNSUPPORTED`。

```c
#include "lunivect/ui.h"

LnvUiHostServices host;   /* borrowed by the UI: must stay valid until lnv_ui_destroy */
LnvUiDesc ud = lnv_ui_desc_default();
LnvRender2D *r2d = NULL;
LnvUi *ui = NULL;
LnvResult r;

memset(&host, 0, sizeof(host));
host.size = (uint32_t)sizeof(host);
host.user = my_window_ctx;                  /* passed back to every callback */
host.get_clipboard_text = my_host_get_clipboard;
host.set_clipboard_text = my_host_set_clipboard;
host.set_cursor = my_host_set_cursor;
host.set_text_input = my_host_set_text_input;
host.open_url = my_host_open_url;
host.request_frame = my_host_request_frame; /* any NULL callback is simply not offered */

r = lnv_render2d_create(gpu_device, NULL, &r2d);
if (r != LNV_OK) goto fail;
ud.render2d = r2d;
ud.text = te;
ud.host = &host;
r = lnv_ui_create(ctx, &ud, &ui);
if (r != LNV_OK) goto fail;

/* ... host frames (6.3) ... */

fail:
if (r != LNV_OK) fprintf(stderr, "embed: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
if (ui != NULL) lnv_ui_destroy(ui);
if (r2d != NULL) lnv_render2d_destroy(r2d);
```

然后在宿主事件循环中把鼠标、键盘与 IME 事件翻译为 `LnvEvent` 并调用 `lnv_ui_push_event(ui, &ev)`。

`platform.h` 里的 `LnvPlatformHostServices` 是另一张表：它只给 `Lunivect::Platform` 的 host 后端（`LnvPlatformDesc.backend = LNV_PLATFORM_BACKEND_HOST`，`LnvPlatformDesc.host`）使用，回调多一个 `window_id` 参数，`LnvUi` 不读取它。只嵌入 UI 时不需要创建 `LnvPlatform`。

## 6.3 帧内录制顺序

在宿主的每帧渲染循环中（都在 Lunivect 上下文的所有者线程上）：
1. 推送本帧累计的输入事件（`lnv_ui_push_event`），它们由下一次 `lnv_ui_update` 处理；
2. 调用 `lnv_ui_begin_frame(ui, &fi)` 与 `lnv_ui_update(ui)`；
3. 导入宿主本帧的目标纹理（`lnv_gpu_texture_import_{d3d11,vulkan,metal}`，OpenGL 是 `lnv_gpu_texture_import_gles3_fbo` 或 `lnv_gpu_texture_import_gles3`）；
4. 调用 `lnv_gpu_begin_frame(dev, &info)`；`info.frame` 是本帧的帧号；
5. 仅 Vulkan / Metal：在 `lnv_gpu_begin_frame` **之后**、本帧第一次 `lnv_gpu_submit`（`lnv_render2d_end` 内部提交）之前，用 `lnv_gpu_vulkan_set_command_buffer` / `lnv_gpu_metal_set_command_buffer` 绑定宿主本帧的命令缓冲；在 `lnv_gpu_begin_frame` 之前调用会返回 `LNV_ERR_PRECONDITION`。Vulkan 命令缓冲要一直处于录制状态、不在任何 render pass 内，直到 `lnv_gpu_end_frame`；Metal 命令缓冲在 `lnv_gpu_submit` 与 `lnv_gpu_end_frame` 期间不能有宿主自己打开的 encoder；
6. `lnv_render2d_begin(r2d, &target, &canvas)` → `lnv_ui_draw(ui, canvas)` → `lnv_render2d_end(r2d, canvas, NULL)` → `lnv_gpu_end_frame(dev)`。`lnv_gpu_begin_frame` 成功后，中间任何一步失败也要调用 `lnv_gpu_end_frame` 关闭这一帧（`lnv_render2d_begin` 成功后同样要调用 `lnv_render2d_end`），否则下一次 `lnv_gpu_begin_frame` 返回 `LNV_ERR_PRECONDITION`；
7. 由宿主自行提交命令缓冲并 Present：Vulkan 在导入时声明的 `queue_family` 的队列上提交；Metal 在 `lnv_gpu_end_frame` 之后（或更晚）commit，不能更早；
8. 仅 Vulkan / Metal：宿主确认 GPU 已执行完第 N 帧后（Vulkan 的 fence；Metal 的 completed handler 要转到所有者线程），调用 `lnv_gpu_frame_completed(dev, N)`。Lunivect 据此回收上传内存和待释放的资源；一直不报告时，`frames_in_flight` 帧之后 `lnv_gpu_begin_frame` 返回 `LNV_ERR_BUSY`。D3D11 由 Lunivect 用事件查询自行跟踪完成，不需要报告。

## 6.4 宿主设备丢失恢复

当宿主检测到设备丢失（如 D3D11 `DXGI_ERROR_DEVICE_REMOVED`）时，在所有者线程上依次：
1. 如果有打开的帧，先调用 `lnv_gpu_end_frame` 关闭（帧打开时 `lnv_gpu_device_lost` 和恢复函数都返回 `LNV_ERR_PRECONDITION`）；
2. 调用 `lnv_gpu_device_lost(dev)`：Lunivect 释放所有原生对象以及对宿主设备的引用，宿主随后可以销毁旧设备；
3. 用 `lnv_gpu_texture_destroy` 销毁所有从宿主导入的纹理（它们属于旧设备；还有导入纹理存活时恢复函数返回 `LNV_ERR_PRECONDITION`）；
4. 宿主重建自己的设备后，传入新设备调用 `lnv_gpu_device_restore_d3d11`、`lnv_gpu_device_restore_metal` 或 `lnv_gpu_device_restore_gles3`（新的上下文要先设成当前的），Lunivect 在新设备上重建所有存活对象（内部管线、图集等），无需重建整个 UI 树；
5. 在新设备上重新导入宿主纹理。缓冲和纹理的内容不会恢复，内容的所有者在 `lnv_gpu_device_generation` 变化后重新上传。

Vulkan 导入设备目前没有恢复函数（`gpu_vulkan.h` 没有 `restore`，见 [`05-context-and-embedding.md`](../architecture/05-context-and-embedding.md) §4.2）：设备丢失后只能按 6.1 的销毁顺序销毁 Lunivect 对象和设备，再用 `lnv_gpu_device_import_vulkan` 重新导入并重建。

## 6.5 多线程保护说明（D3D11 + 视频）

若宿主自行创建的 D3D11 设备同时启用了试验性 `Lunivect::Media` 硬件视频解码，但宿主未开启 `ID3D11Multithread::SetMultithreadProtected(TRUE)`，Lunivect **不会擅自修改宿主设备状态**，而是自动安全退回 CPU 上传路径并上报 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD`（见 [RFC-0019](../rfc/0019-media-video-player-and-subtitles.md)）。
