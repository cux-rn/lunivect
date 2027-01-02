# RFC-0003: App 模块 Phase 1 API、平台的实时尺寸调整回调与交换链帧节拍等待

- 状态：Accepted（2026-12-03；Rev 2 于 2026-12-22 由 Claude 审定，见 §2.1）
- 作者：Claude
- 审查者：负责人按 2026-12-01 的长期决定采纳架构师方案（DECISIONS.md）；非作者技术复核待 T0-REVIEW
- 关联任务 / ADR：T1-APP-01；04-modules §1；05-context §3–4；09-frame-scheduling；RFC-0001（设备丢失后恢复）；RFC-0002（Platform）

## 动机

T1-APP-01 要交付 Standalone 胶水层：`lnv_app_*`、窗口与交换链绑定、帧调度器（09 §2 的循环）、尺寸调整（含 Windows 模态调整循环内渲染）、设备丢失自动恢复、帧统计与 CSV 导出。实现前有三处缺口：

1. **App 的公共 API 没有定稿**：04-modules 只列了名字，05-context 只有草图。
2. **09 §2 要求"先等交换链、后采样输入"**，但 RHI 只在 `lnv_gpu_swapchain_acquire` 里等帧延迟对象，而 acquire 必须在打开的帧里调用。于是采样输入（抽取平台事件）只能在等待之前、或在打开的帧里进行。后者有实际问题：在 Windows 上抽取事件可能进入系统的模态循环（用户按住标题栏或边框），模态循环里要渲染（见 3），而这时已经有一帧打开、交换链图像已取出。
3. **Windows 的模态尺寸调整循环**（09 §8）：用户拖动窗口边框时，`lnv_platform_poll_event`/`wait_event` 在松手前不返回，内容不会跟随。SDL3 在模态循环里约每 10 ms 发一个 `data1 = 1` 的 `SDL_EVENT_WINDOW_EXPOSED`，并且先调用事件监视回调再入队；Platform 需要把这个时机交给上层。

## 详细设计

### 1. GPU：`lnv_gpu_swapchain_wait(swapchain, timeout_ns)`

- 在帧外等待交换链可以接收下一帧：D3D11 用 DXGI 帧延迟可等待对象（已有 `SetMaximumFrameLatency(1)`），Vulkan 在设备有 `VK_KHR_present_wait` 时用 `vkWaitForPresentKHR`，Metal 数交出去还没显示的画布（2026-12-31 起，KI-2271）。等到的"名额"留给下一次 acquire，acquire 不再重复等待；名额未用前再次调用立即返回。
- 后端没有这种信号（或交换链为 0×0）时立即返回 `LNV_OK`，acquire/present 照旧按驱动需要阻塞。
- 返回 `LNV_OK`、`LNV_ERR_TIMEOUT`（不记为错误）、`LNV_ERR_PRECONDITION`（在帧内调用）、`LNV_ERR_DEVICE_LOST`。
- 后端 SPI（`include/lunivect/backend/gpu.h`）在接口末尾加可选成员 `swapchain_wait`。接口靠 `size` 字段判断版本，已按新头文件编译的后端不受影响；树外后端要重新编译（Phase 1 没有树外后端）。

### 2. Platform：`lnv_platform_set_live_resize_callback(platform, fn, user)`

- `fn(user, platform, window_id)` 在平台线程上、操作系统的模态循环里调用（Windows 拖动边框或标题栏；macOS 实时调整尺寸），约每 10 ms 一次。
- 回调里 `lnv_platform_poll_event` 只返回已收到的事件（新尺寸在其中），**不再向系统抽取**；`lnv_platform_wait_event` 不等待。这样不会在 SDL 的事件抽取中再嵌套抽取。
- 设了回调时，模态循环的这些 expose 事件不再入队（已由回调处理）。
- SDL3 后端用 `SDL_AddEventWatch` 实现：只处理 SDL 保证在主线程发出的这类事件；先用 `SDL_PeepEvents` 把 SDL 已排队的事件移入平台队列（不抽取），报告当前尺寸，再调用回调。X11、Wayland、host 后端没有模态循环，从不调用。

### 2.1 Rev 2（2026-12-22）：在窗口改变尺寸之前绘制，以及窗口底色

用真实鼠标输入拖动、逐帧读取合成画面后发现（KI-300）：模态循环里靠约 10 ms 的定时器重画，内容经常比边框晚一帧以上；普通窗口露出黑条，透明窗口露出后面的桌面。

1. **提前绘制（Windows，需要开启）**：
   ```c
   LNV_API LnvResult lnv_platform_set_resize_ahead(LnvPlatform *platform, bool enabled);
   ```
   开启后，收到 `WM_SIZING` 时（窗口还是旧尺寸），Platform 先让 SDL 处理这条消息（它可能按宽高比修改矩形），算出窗口即将采用的客户区像素尺寸，把它作为 `LNV_EVENT_WINDOW_RESIZED` 报告，然后调用实时调整回调。回调期间 `lnv_platform_window_size` / `_pixel_size` 返回的就是这个尺寸。
   - 默认关闭：`lnv_platform_set_live_resize_callback` 是 `stable`，已有调用方的行为不变。
   - 只有交换链可以与窗口尺寸不同时才应开启，即 D3D11 与 D3D12。Vulkan 的 `currentExtent` 和 GLES3 的默认帧缓冲跟随窗口，提前绘制只会得到尺寸不符的目标。App 按后端自动决定。
   - 尺寸没有变化、没有设置回调、回调正在执行，或系统设置为只显示虚线框（`SPI_GETDRAGFULLWINDOWS` 关闭，松手前窗口尺寸不变）时不调用。
   - 窗口随后采用同一尺寸，不会再报告一次；没有采用时（例如按 Esc），`WM_EXITSIZEMOVE` 时恢复为实际尺寸。
   - 回调里可以销毁窗口。
   - 定时器触发的回调保留，拖动停住时动画继续。
2. **窗口底色**：`LnvPlatformWindowDesc::background` 与
   ```c
   LNV_API LnvResult lnv_platform_window_set_background(LnvPlatformWindow *window, LnvColor8 color);
   ```
   给出系统在"应用还没有绘制到的区域"显示的颜色：第一帧之前，以及放大时某一帧晚到的边缘。`a == 0` 表示不设置，其他 alpha 当作不透明。`TRANSPARENT` 窗口不受影响。
3. `LnvPlatformCapsEx` 尾部增加 `window_background` 与 `resize_ahead`，没有实现的后端返回 `LNV_ERR_UNSUPPORTED`（KI-301）。底色：Windows、macOS（2027-01-01 起，要有 Metal 的交换链，底色由它的层来画）、Linux X11（2027-01-02 起，`XSetWindowBackground`，不 `XClearWindow`）、iOS、Android（2027-01-02 起，`ColorDrawable` 经 `LnvSystem.background`）；Linux Wayland 与 host 后端返回 `LNV_ERR_UNSUPPORTED`。提前调用：只有 Windows。macOS 用不着：拖边框时边框会等 `fn` 返回，期间交出去的那一帧和新的边框一起出现（`CAMetalLayer.presentsWithTransaction`，只在拖动时打开）；画得慢，边框就跟着慢，不会脱开。
4. **App**：对有 UI 的窗口（含浮动窗口）自动使用主题的 `window.background`，主题变化后随下一帧更新；平台不支持时不调用。没有 UI 的窗口由应用自己绘制，App 不知道它的底色，因此不设置，应用可以自己调用上面的函数。

没有采用的做法及其测量结果见 KI-300。

### 3. App：`lunivect/app.h`

对象：`LnvApp`（一个进程最多一个，持有 Platform 与一个 GPU 设备）、`LnvWindow`（平台窗口 + 交换链 + 调度状态）。

| 分组 | 函数 |
|---|---|
| 生命周期 | `lnv_app_create(ctx, desc)`、`lnv_app_destroy` |
| 主循环 | `lnv_app_run`（阻塞到退出）、`lnv_app_poll(app, &quit)`（不阻塞地走一轮，给有自己循环的程序）、`lnv_app_quit`（任意线程）、`lnv_app_wake`（任意线程） |
| 访问 | `lnv_app_context`、`lnv_app_platform`、`lnv_app_device`、`lnv_app_counters`（循环唤醒次数、帧数、恢复次数） |
| 帧统计 | `lnv_app_frame_stats(app, out, max)`（最近的帧，旧→新）、`lnv_app_write_frame_stats_csv(app, path)` |
| 窗口 | `lnv_window_create(app, desc)`、`lnv_window_destroy`、`lnv_window_id`、`lnv_window_from_id`、`lnv_window_platform`（取平台窗口，用 Platform 的函数改标题、光标等）、`lnv_window_user`、`lnv_window_request_frame`、`lnv_window_set_frame_mode` |

**回调**（`LnvAppDesc::callbacks`）：

- `frame(user, app, const LnvAppFrame *)`（必需）：App 已开始 GPU 帧、取出窗口的后台缓冲、取得命令缓冲；回调在 `frame->target` 上录制渲染通道，App 随后提交、呈现、结束帧。`LnvAppFrame` 含像素尺寸、内容缩放、每窗口帧号、**预测呈现时间**（动画在此时刻采样，09 §4）与估计的刷新周期，以及是否在实时调整尺寸中渲染。返回 `true` 表示还要下一帧（动画，即 09 §1 的 ANIMATING 子状态）。
- `event(user, app, const LnvEvent *)`（可选）：每个平台事件在 App 应用到自身状态之后交给它；返回 `true` 表示跳过 App 的默认处理：
  - `WINDOW_CLOSE_REQUESTED`：隐藏该窗口；没有可见窗口时退出；
  - `QUIT_REQUESTED`：退出。
  - App 自己产生的 `LNV_EVENT_GPU_DEVICE_LOST`/`_RESTORED`（`window_id` 为 0）也经这里送达。

**调度**（单线程，09 §2）：

- `LNV_FRAME_ON_DEMAND`（默认）：只在被请求时渲染——窗口出现、尺寸或缩放变化、expose、`lnv_window_request_frame`、上一帧回调返回 `true`。输入事件本身不触发重绘，由应用在事件回调里请求（Phase 1 没有 UI 判断脏区）。没有窗口要渲染时，循环在 `lnv_platform_wait_event(-1)` 上睡眠，**不定时唤醒**（B-IDLE）。
- `LNV_FRAME_CONTINUOUS`：每个显示周期渲染一次。
- 每轮：对要渲染的窗口先 `lnv_gpu_swapchain_wait`（帧外，等名额）→ 抽取并处理全部事件 → 逐个窗口渲染（每个窗口一帧 GPU 帧：调整交换链尺寸 → begin_frame → acquire → 回调 → submit → present → end_frame）。抽取事件只发生在帧外。
- 尺寸调整：渲染前把交换链调成平台窗口当前的像素尺寸（同一轮多次变化只做最后一次，09 §8）。最小化或 0×0 时跳过。
- 实时调整尺寸：App 设置平台回调，在回调里处理已收到的事件并立即渲染该窗口（`LnvAppFrame::live_resize = true`）。若回调发生时 App 正在一帧之内（理论上不会，因为抽取只在帧外），跳过。
- 预测呈现时间：Phase 1 用 09 §4 的第三级来源，即帧开始时刻 + 刷新周期；刷新周期取主显示器的刷新率（未知时 60 Hz）。平台计时（DXGI 呈现统计、CADisplayLink、Choreographer）是后续工作。
- 在回调里销毁窗口是允许的：App 推迟到本轮结束再真正销毁。

**设备丢失**（RFC-0001）：任何 GPU 调用返回 `LNV_ERR_DEVICE_LOST` 后，App 发出 `LNV_EVENT_GPU_DEVICE_LOST`（应用在此销毁导入的纹理），然后调用 `lnv_gpu_device_recover`：成功则发出 `LNV_EVENT_GPU_DEVICE_RESTORED`、所有窗口重绘；驱动还在重置时每 250 ms 重试；后端不能恢复（`LNV_ERR_NOT_IMPLEMENTED`/`LNV_ERR_UNSUPPORTED`，例如 Phase 1 的 Vulkan）时 `lnv_app_run`/`lnv_app_poll` 返回 `LNV_ERR_DEVICE_LOST`。

**帧统计**（09 §10）：每帧一条 `LnvFrameStats`：窗口 id、帧号、等待名额结束、事件采样、录制开始与结束、提交结束、present 返回、预测呈现时间、是否实时调整尺寸。环形缓冲默认 600 帧（2027-01-02 以前是 10 000 帧，每个程序都要多拿 860 KB，KI-2316），要更多的设 `frame_stats_capacity`；可导出 CSV。09 §10 里的 GPU 时间、实际呈现时间、draw call/三角形/上传字节数需要 RHI 的时间戳查询与计数器，Phase 1 **不记录**（不填假值），在 feature-matrix 登记。

**平台范围**：App 需要能创建窗口的平台后端（Phase 1 是 SDL3：Windows、Linux，macOS 未测）。没有这样的后端时（Android，host）`lnv_app_create` 返回 `LNV_ERR_UNSUPPORTED`。

## 兼容性

- Rev 2：`LnvPlatformWindowDesc` 按 RFC-0021 在尾部追加 `background`，旧调用方的 `size` 较小时取默认值（无）；新增两个 `@stability experimental` 函数和两个能力位。`stable` 接口的行为不变。

- GPU、Platform：新增函数；后端 SPI 末尾新增可选成员（见 §1）。
- App：新模块与新头文件。

## 备选方案

1. **在打开的帧里、acquire 之后抽取事件**（不加 `swapchain_wait`）：会在帧内进入 Windows 模态循环，此时无法为实时调整尺寸另开一帧；只能放弃拖动时的重绘。
2. **先抽取事件、再在 acquire 里等待**：简单，但输入比 09 §2 多晚一帧，正是该节要避免的。
3. **App 用 SDL 的主回调（`SDL_MAIN_USE_CALLBACKS`）**：会把 App 绑死在 SDL 上，违背 ADR-0004（按需换原生后端）。
4. **App 直接调用 Platform 的内部函数实现实时调整尺寸**：违反模块边界（只能用其他模块的公共 API）。

## 测试计划

- Rev 2：`conformance.platform.live_presize`（普通、自定义标题栏、透明窗口：直接发送 `WM_SIZING`）、`conformance.platform.window_background`（向内存 DC 发送 `WM_ERASEBKGND` 并读回像素）、`conformance.app.live_resize` 与 `live_resize_vulkan`（每帧的目标尺寸等于 `LnvAppFrame` 声明的尺寸）、`conformance.app.window_background`；真实鼠标拖动由 `tests/manual/win32_drag_resize.cpp` 手动验收。
- GPU：公共层规则（测试后端）；D3D11（WARP）与 Vulkan（lavapipe）在每帧前等待。
- Platform：`conformance.platform.live_resize` 在隐藏窗口上注入 SDL 的模态循环 expose，检查回调看到的事件与新尺寸、回调里不等待、expose 不入队。
- App（`tests/app/`）：参数校验（所有平台）；需要显示器的部分（标签 `conformance`）：两个窗口（按需与连续）各自的帧数、请求重绘与动画、尺寸跟随、回调里销毁窗口、关闭请求与退出、静止时不唤醒、帧统计与 CSV、实时调整尺寸、D3D11 上模拟设备丢失后自动恢复。
- 示例：`examples/hello-quad` 在 CI 上用 `--frames` 跑；拖动尺寸、多显示器 DPI、多窗口由负责人人工验收（Phase 1 DoD）。

## 未决问题

- 呈现时间的平台来源与滑动中位数（09 §4），GPU 时间统计（需要时间戳查询）。
- 多个 VSync 窗口在同一线程串行等待的影响（09 §7，PoC-6）。
- Android 的 App（GameActivity 后端，Phase 2）。
