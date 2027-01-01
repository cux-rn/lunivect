# 参考应用能力对齐总表（`docs/status/parity/reference-apps.md`）

- **对照范围**：8 类专业软件（1 视频剪辑、2 编曲/DAW、3 办公、4 位图绘画、5 矢量/UI 设计、6 代码编辑/IDE、7 系统工具、8 综合硬核应用：PDF/视频播放器/截图录屏/3D 与 CAD 查看器/聊天/逆向调试）去重后的 30 项底层能力，严格按**覆盖类别数**从高到低排序（对齐 2026-12-21 `DECISIONS.md` 按需模块化原则）。
- **Lunivect 基线**：`origin/main`（`7d6cf749f`）。全部表述为原创归纳。
- **架构定案**：2026-12-21 Claude 定案（PR #379 审查意见与 `DECISIONS.md`）。新公共 API 一律先写 RFC，新依赖一律先写 ADR（附体积与性能代价）；新 RFC/ADR 的起草排在 Opus 三份 RFC（#380）、`RFC-0029` 定稿与第四批修复之后。
- **状态取值**（由 `tools/checks/check_repo.py` `check_parity_tables` 自动校验）：
  - `implemented`：`依据` 栏引用真实存在于 `include/lunivect/` 的公共符号；
  - `planned`：`依据` 栏引用真实存在于 `TASKS.md` 的任务编号或已有 RFC 路径；
  - `n/a`：`备注` 栏写明不纳入理由（含 1.x / 应用层范围）；
  - `gap`：尚未完成或待细化的缺口。

---

## 1. 30 项底层能力对齐总表（按覆盖类别数排序）

| 排名 | 能力 | 归属 | 覆盖类别数 | 状态 | 依据 | 备注 |
| :---: | :--- | :--- | :---: | :--- | :--- | :--- |
| 1 | GPU 抽象、2D/3D 混合渲染、高刷新率同步与像素对齐 | 框架核心 | 8 / 8 | implemented | `LnvGpuDevice`, `LnvRender2D`, `LnvRender3D`, `LnvApp` | 已覆盖 D3D11/D3D12/Vulkan/Metal/GLES3；管线持久化缓存见 Opus 工作包 M |
| 2 | 高精度文字整形（复杂脚本）、字体回退与 GPU 字形图集 | 框架核心 | 8 / 8 | implemented | `LnvTextEngine`, `LnvFontCollection`, `LnvTextLayout` | 已基于 HarfBuzz/FreeType/SheenBidi；文字装饰增强见 `RFC-0029`；COLRv1 彩色 emoji 核查见 `T5-REF-13` |
| 3 | 全平台原生 IME、Unicode 断行/BiDi（RTL）与区域化格式 | 框架核心 | 8 / 8 | implemented | `LnvTextInputConfig`, `lnv_locale_text_direction`, `lnv_platform_preferred_locales` | Android/iOS 收尾见 `T7-AND-01` / `T7-IOS-01`；NFC/NFD 规范化不进 1.0；ICU 区域化数字日期归 1.x |
| 4 | 低延迟指针/键盘管线、快捷键/手势路由与高回报率采样合并 | 框架核心 | 8 / 8 | implemented | `LnvPlatformRawInputCaps`, `lnv_ui_shortcut_text`, `LnvUiEvent` | 触控手势与精确滚动见 `T7-TOUCH-01`；运行时改键 `LnvKeymap` 见 `T5-WB-01` |
| 5 | 虚拟化列表/树/表格/大视口底座（变高行与 64 位偏移） | 框架核心 | 8 / 8 | implemented | `LNV_WIDGET_LIST_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_TABLE_VIEW`, `LnvFileView` | 百万行表格已落地；虚拟化网格与 64 位偏移 Hex/反汇编由软件自己写 |
| 6 | 多窗口、多标签、停靠面板与跨屏独立 DPI/刷新率 | 框架核心 | 8 / 8 | implemented | `LnvPlatformWindow`, `LNV_WIDGET_TAB_VIEW`, `LNV_WIDGET_DOCK_SPACE`, `LnvDisplayInfoEx` | 已覆盖虚拟桌面坐标与混合 DPI 浮窗；Wayland `wp_fractional_scale_v1` 核查见 `T5-REF-13` |
| 7 | 多格式与延迟渲染剪贴板、拖放、原生文件框、文件监听与系统主题 | 框架核心 | 8 / 8 | planned | `T5-PAR-01`, `T5-REF-01`, `docs/rfc/0040-drag-and-drop.md` | 1.0 核心：目录枚举/文件元信息（`Core` fs）、文件监听（`Platform`）、控件级拖放与延迟提供的剪贴板（`RFC-0040`，Accepted；窗口内的拖放已实现，其余未开始） |
| 8 | 优先级分层作业系统、异步 I/O 与毫秒级任务取消 | 框架核心 | 8 / 8 | planned | `T5-REF-02` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：在 `LnvJobPool` 基础上补优先级抢占与可取消异步文件 I/O；需 RFC |
| 9 | 大文件流式/`mmap`、边界防护、安全解压与进程外隔离 | 框架核心 | 8 / 8 | planned | `T5-REF-03`, `T5-REF-11` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：启动工作进程、管道+共享内存 IPC 与崩溃检测（各系统沙箱 AppContainer/seccomp/sandbox-exec 放 1.x）；安全解压与 `LnvFileView` 外部截断防护见 `T5-REF-11`；需 RFC |
| 10 | 稳定 C ABI 扩展、沙箱脚本宿主（QuickJS-NG）与 UI 注入点 | 框架核心（C ABI）+ 可选 `Ext::Script` | 8 / 8 | planned | `T5-REF-04` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-23-base-only-scope.md`）。加载动态库并入 `T5-REF-03`，留在 1.0。原定：核心不放脚本 VM，提供稳定插件 C ABI 与 UI 注入点；可选 `Ext::Script`（默认关）先做 QuickJS-NG（MIT，配额+工作线程+权限桥），WAMR 放 1.x；需 RFC + ADR |
| 11 | OS 原生无障碍树桥接（UIA/NSAccessibility/AT-SPI2/移动端） | 框架核心 | 8 / 8 | planned | `T7-A11Y-01` | Windows UIA 已落地（`lnv_a11y_win32_create`）；macOS/iOS/Android/Linux 见 `T7-A11Y-01` |
| 12 | 结构共享/CoW 增量状态、撤销栈与崩溃恢复 | 框架核心（撤销）+ 应用层 | 6 / 8 | implemented | `LnvUndoStack`, `lnv_undo_stack_push`, `lnv_undo_stack_undo` | 通用撤销栈已落地；文档级 CoW 树与 WAL 崩溃恢复属领域/应用层（不进 1.0 核心，`T5-REF-05` 标 `n/a`） |
| 13 | ICC 色彩管理、广色域（P3/Rec.2020）、HDR 交换链与 3D LUT | 框架核心 | 5 / 8 | implemented | `lnv_window_color_auto`, `lnv_image_color_info`, `lnv_paint_wide` | `RFC-0055`（`T6-REF-01`）：Windows 上已做（scRGB、10 位 PQ，跟着屏幕变）；Metal、Android、Wayland 的窗口归大段二；三维表是 `LNV_FILTER_COLOR_LUT`；CMYK 软打样 1.x |
| 14 | GPU 矢量路径渲染、背景模糊、复杂蒙版与布尔几何 | 框架核心 + 可选 `Ext` | 5 / 8 | implemented | `lnv_path_boolean`, `lnv_canvas_draw_backdrop`, `lnv_canvas_draw_drawing` | 路径运算 `T6-FX-02`；背景模糊 `T6-FX-05`、`Control.backdropFilter`；滤镜和蒙版 `T6-FX-03`；SVG 是 `RFC-0056`（运行时读取的 `Ext::Svg` 默认关） |
| 15 | Compute Shader 通用处理与内部 Render Graph | 框架核心 | 5 / 8 | planned | `T6-REF-02` | 临时纹理复用和互不相等的通道合着画已经实现（`docs/decisions/2026-12-31-passes-together.md`）。1.0 核心：`Render2D`/`Render3D` **内部**实现瞬态纹理复用与通道切分（不对外公开 API）；公开 Render Graph API 与跨队列异步计算放 1.x |
| 16 | 专业手写笔管线（压感/倾斜/旋转/悬停、预测点与低延迟墨迹） | 框架核心 | 4 / 8 | planned | `T7-REF-01` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：四平台 + Wayland `tablet-v2`，扩展 `RFC-0018`/`RFC-0025`；加低延迟墨迹模式（Android 前缓冲 + `MotionPredictor` 及各平台对应方案）；需 RFC |
| 17 | 超大画布分块（Tiled）稀疏纹理、局部脏区与多级金字塔 | 框架核心 | 4 / 8 | planned | `T6-REF-03` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：`Render2D` 提供“分块图像”原语（按需解码上传、多级金字塔、驻留管理），供图片编辑/PDF/地图/CFG 图使用；需 RFC |
| 18 | 矢量 PDF/SVG 导出、字体子集化与原生系统打印 | 框架核心（打印）+ 可选 `Ext::Pdf` | 4 / 8 | planned | `T5-PAR-06`, `T5-PAR-09` | 1.0 之后（`docs/decisions/2026-12-25-optional-modules-after-1.0.md`）：系统打印对话框/分页放 `Platform`；矢量 PDF 写出（Tagged PDF / PDF/UA 结构树，`hb-subset` 子集化）放可选 `Ext::Pdf`（候选 `libHaru` Zlib，写 ADR）；PDF 阅读渲染等有项目需要时再做，放可选 `Ext::PdfView`（ADR 对比 PDFium 与系统渲染器）；SVG 导出放 1.x |
| 19 | 时间线、多轨道波形与有向节点/CFG 图精密控件 | 可选 `Ext` | 4 / 8 | planned | `T5-EXT-01`, `T5-EXT-02` | 不进 1.0，由软件自己写（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：`RFC-0023` Rev6 已定案（`TimelineView`/`Waveform`/`NodeEditor`） |
| 20 | 实时协同编辑（CRDT/OT）与网络长连接引擎 | 可选 `Ext::Net` / 应用层 | 4 / 8 | planned | `T7-PAR-01` | 1.0 之后（`docs/decisions/2026-12-25-optional-modules-after-1.0.md`），可选 `Ext::Net`（默认关）：HTTP(S)/WebSocket 客户端、TCP/UDP、代理（走系统协议栈 WinHTTP/NSURLSession/Android/动态 libcurl，不内置 TLS），需 RFC+ADR；CRDT/协同编辑不进 1.0（`T5-REF-06` 标 `n/a`） |
| 21 | 原生窗口句柄嵌入、全局热键与系统托盘 | 框架核心 | 4 / 8 | planned | `T5-REF-07` | 1.0 核心：补齐全局热键、托盘图标点击事件与原生子窗口嵌入宿主封装（音频插件 UI 复用）；需 RFC |
| 22 | 硬解/硬编与 GPU 零拷贝纹理互操作 | 框架核心 + 可选 `Ext`（Media） | 3 / 8 | implemented | `LnvGpuYuvFrame`, `lnv_canvas_draw_yuv`, `lnv_gpu_texture_import_d3d11_plane` | 已有 MF×D3D11/VT×Metal/AMediaCodec×Vulkan 硬解；缺硬编封装、VA-API/DMA-BUF 与 Windows MF×Vulkan 互操作（`TD-022`）；音画同步预算见 §3 |
| 23 | 硬实时音频线程、无锁环形缓冲与低延迟音频后端 | 框架核心（Audio） | 3 / 8 | implemented | `LnvAudioEngine`, `LnvAudioOutput`, `LNV_AUDIO_MODE_BITPERFECT`, `LnvSpscRing` | Linux 原生 PipeWire 见 `TD-018`；ASIO SDK（2025-10 起 GPL-3.0/专有）不内置，Windows 低延迟走 WASAPI 独占和 `IAudioClient3`；Apple Audio Workgroup（`os_workgroup_join`）见 `T5-REF-14` |
| 24 | 专业外设协议（MIDI 1.0/2.0、MPE、OSC、调色台/3D 鼠标 HID） | 可选 `Ext::Midi` | 3 / 8 | planned | `T7-REF-02` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-23-base-only-scope.md`）。可选 `Ext::Midi`（默认关）：MIDI 1.0 I/O，系统支持时加 MIDI 2.0/UMP（Windows MIDI Services/CoreMIDI/ALSA seq/Android MIDI）；OSC 与其他 HID 放 1.x（手柄 SDL3 已有）；需 RFC |
| 25 | 深度 OS 接口（Shell 图标/缩略图/右键菜单/提权/进程计数/零拷贝录屏） | 可选 `Ext::System` / `Ext::Capture` | 2 / 8 | planned | `T5-REF-08`, `T7-PAR-02` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-23-base-only-scope.md`）。可选 `Ext::System`（默认关）：进程列表与性能计数器、外壳图标/缩略图、调系统右键菜单、提权辅助（向资源管理器提供我方扩展放 1.x）；录屏/采集归可选 `Ext::Capture`（默认关，低优）；需 RFC |
| 26 | 伪终端（ConPTY/Unix PTY）与 VT 终端状态机仿真 | 可选 `Ext` | 2 / 8 | planned | `T5-EXT-01` | 不进 1.0，由软件自己写（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）。原定：`Terminal` 归 `Lunivect::Ext`（`RFC-0023` Rev6）；滚动回滚重排属控件/应用层 |
| 27 | 3D PBR 场景渲染、Reversed-Z 与 GPU 精准拾取 | 框架核心（Render3D/Scene3D）+ 可选 `Ext` | 2 / 8 | implemented | `LnvRender3D`, `LnvScene3D`, `lnv_model_import_fs` | 核心已合入主线；GLES3 Reversed-Z `EXT_clip_control` 能力位与 Adreno 650 核查见 `T5-REF-13`；`Viewport3D` 和两项基准已做（`T6-VAL-01`） |
| 28 | 音画同步主时钟与 GOP 帧精确 Seek 引擎 | 框架核心（Audio/Media）+ 应用层 | 2 / 8 | implemented | `LnvAudioPosition`, `lnv_audio_position_at`, `LnvMediaPlayer` | 音画同步预算采用 ITU-R BT.1359 口径（可察觉：音频超前 45 ms / 滞后 125 ms；制作链路 ≤ 半帧）；复杂多解码器 GOP 预热缓存属应用层 |
| 29 | 音频插件宿主（CLAP/VST3/AU/LV2）与进程外崩溃隔离 | 可选 `Ext::PluginHost` | 2 / 8 | planned | `T5-REF-09` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-23-base-only-scope.md`）。可选 `Ext::PluginHost`（默认关）：CLAP（MIT）与 VST3（**3.8 起 MIT**，见 §2）优先，macOS 加 AU，跑在 #9 辅助进程、UI 用 #21 子窗嵌入；需延迟补偿、子进程扫描缓存、无无障碍树兜底滑块；Wayland 仅 subsurface（跟踪 `clap-wayland-experiment`）；LV2 放 1.x；需 RFC + ADR |
| 30 | 富文本分页、浮动图文绕排、脚注与数学公式专业排版引擎 | 可选 `Ext::Document` | 2 / 8 | planned | `T5-PAR-05`, `T5-REF-10` | 1.0 之后（`docs/decisions/2026-12-25-optional-modules-after-1.0.md`），可选 `Ext::Document`（默认关）：可编辑富文本模型；分页排版（表格、浮动图文绕排、脚注，`T5-REF-10`）等有项目需要时再做；数学公式放 1.x；需 RFC |

---

## 2. 可选插件/脚本宿主方案与第三方许可证记录（排名 #10 及相关依赖）

> 按 2026-12-21 `DECISIONS.md` 原则：框架核心零脚本 VM 代价；1.0 可选 `Ext::Script` 优先 **QuickJS-NG**，WAMR 放 1.x（选型落盘前仍须写 ADR 并实测体积与性能）。以下“典型体积量级”仅为参考估算，非本机实测。

| 候选引擎 | 官方仓库 / 页面 | 许可证 | MIT 兼容性 | 典型体积量级（参考） | 优点 / 风险 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **QuickJS-NG**（1.0 优先） | `quickjs-ng/quickjs` | MIT | 兼容 | ~200–500 KiB | 纯 C、贴近 JS 生态（Opus 插件体系）；带内存/指令配额、工作线程运行与权限桥 |
| **WAMR**（1.x） | `bytecodealliance/wasm-micro-runtime` | Apache-2.0（含 LLVM 例外） | 兼容 | 解释器 ~85 KiB / AOT ~50–60 KiB | 多语言插件（Rust/C/Zig/TS→Wasm）、强内存隔离、纯 C 体积小 |
| **Wasm3** | `wasm3/wasm3` | MIT | 兼容 | ~60–100 KiB | 极小纯 C 解释器；需核实上游维护活跃度 |
| **Wasmtime** | `bytecodealliance/wasmtime` | Apache-2.0（with LLVM exception） | 兼容 | ~15–30+ MiB（含 Cranelift JIT） | 性能强但依赖 Rust 且体积过大，与轻量原则冲突 |
| **Lua 5.4** | `lua.org`（PUC-Rio） | MIT | 兼容 | ~150–300 KiB | 纯 C、极轻、宏生态成熟；沙箱需禁用危险标准库并限配额 |

### 相关参考库与协议许可证记录（均未入库）

- **`VST3 SDK`**：自 **3.8 版（2025-10-20）起改为 MIT**（GPLv3 与 Steinberg 专有许可选项已取消，见 Steinberg 官方 [VST3 License](https://steinbergmedia.github.io/vst3_dev_portal/pages/VST+3+Licensing/VST3+License)）；“VST”名称与标识商标规则仍适用。
- **`ASIO SDK`**：2025-10 起改为 **GPL-3.0 或专有双许可**；MIT 的 Lunivect **不内置 ASIO**（应用可自行接入或走独立桥接进程），Windows 低延迟走 WASAPI 独占和 `IAudioClient3`。
- **`resvg` / `usvg`**：自 **0.45.0 起改为 MIT OR Apache-2.0**（0.44.0 及更早为 MPL-2.0；维护方移交 Linebender）。
- **`Clipper2`**：BSL-1.0；原仓库 `AngusJohnson/Clipper2` 已于 2026-10-28 归档（只读）并筹备移交维护者，路径运算优先自研。
- **`libass` / `FriBidi`**：`libass` 默认依赖 `FriBidi`（LGPL），静态链接会带来 LGPL 义务。
- **`libHaru`**：Zlib，纯 C，`Ext::Pdf` 候选库（需写 ADR）。
- **`Expat`**：MIT，纯 C，`Ext::Svg` XML 解析候选（不用 `libxml2`，其长期维护者已于 2025-09 宣布卸任并声明不再维护不可信输入安全问题；`Ext::Svg` 采用自研小解析器或 Expat，需写 ADR）。
- **`PDFium`**：BSD-3-Clause（注意避免 MuPDF 的 AGPL-3.0 或 Poppler 的 GPL-2.0+）。
- **`tree-sitter`**：MIT（纯 C 增量语法树）。
- **`libvterm`**：MIT（纯 C VT 终端状态机）。
- **`y-crdt`（Yrs）**：MIT（Rust 编写；CRDT 不进 1.0）。

---

## 3. Deep Research 补充设计输入与 1.x / 应用层边界

### 3.1 Core / 平台 / 跨模块 1.0 设计输入

| 主题 | 归属 / 目标 | 关键要求 |
| :--- | :--- | :--- |
| 安全解压与路径工具 | `Core` / `Platform`（`T5-REF-11`，不进 1.0） | 限定目标目录、默认拒绝外部符号链接、先校验后原子打开防 TOCTOU（对应 7-Zip `CVE-2025-11001`、WinRAR `CVE-2025-8088`） |
| `LnvFileView` 外部截断防护 | `Core` | 核查文件被外部截断时的保护（POSIX `SIGBUS`、Windows `EXCEPTION_IN_PAGE_ERROR`）。已查：头文件写明只映射应用自己的文件，框架没有映射用户文件的地方 |
| Unicode 规范化（NFC/NFD） | 不进 1.0，有软件要用时再做 | 文件名比较与搜索共用，按构建开关裁剪 |
| 文本工具（中间省略与自然排序） | `Core` / `Text`（1.0，中间省略 `T5-REF-12`，自然排序 `T5-PAR-01`） | 路径中间省略截断模式、自然数字排序（文件管理器与曲库共用） |
| Wayland `wp_fractional_scale_v1` | `Platform`（1.0，`T5-REF-13`） | 核对当前内置 SDL3 3.4.22 是否已处理 |
| 彩色 emoji（COLRv1） | `Text`（1.0，`T5-REF-13`） | 核对 `Text` 现有字形管线支持状态 |
| Render3D GLES3 Reversed-Z | `Render3D` / `GPU`（1.0，`T5-REF-13`） | 依赖 `EXT_clip_control`，无则退回标准深度；新增能力位并在 Adreno 650 实机核验 |
| Apple Audio Workgroup | `Audio`（不进 1.0，`T5-REF-14`） | macOS/iOS 音频工作线程调用 `os_workgroup_join`，避免调度至能效核导致爆音（同步在 `RFC-0031` 注明） |
| 色彩管理 RFC 输入 | `T6-RFC-04`（1.0） | 纳入 Wayland `color-management-v1`、Windows scRGB `1.0 = 80 nits`、FP16 scRGB 与 10-bit PQ 交换链取舍与 `> 1.0` 发光语义、同画布可切换线性光/sRGB 混合 |
| 渲染线程 RFC 输入 | `T6-RFC-05`（1.0） | 纳入显式帧调度原语（DXGI 可等待交换链、`CAMetalDisplayLink`、`wp_presentation`）。已量，1.0 不做渲染线程（`RFC-0057`） |
| 音画同步预算 | `Media`（1.0 性能预算） | 采用 ITU-R BT.1359 口径：可察觉阈值音频超前 45 ms / 滞后 125 ms；制作链路要求 `<=` 半帧 |
| `Ext::Capture` HDR 与遮罩窗 | `Ext::Capture`（1.0 低优） | HDR 截屏以 FP16 scRGB 捕获后按 BT.2390 色调映射至 SDR；Wayland 贴图/遮罩窗依赖 `wlr-layer-shell` |
| `Ext::Pdf` 无障碍 | `Ext::Pdf`（1.0 之后，可选） | 导出 Tagged PDF / PDF/UA 结构树 |

### 3.2 明确放 1.x 或领域/应用层的能力

- **1.x**：LCD 亚像素抗锯齿（需要双源混合）、各系统沙箱（AppContainer/seccomp/sandbox-exec）、CMYK 软打样、公开 Render Graph API 与异步计算、WAMR 脚本宿主、SVG 导出、OSC 与非手柄 HID、LV2 插件、向系统资源管理器提供我方右键菜单/缩略图扩展、数学公式排版。
- **领域库或应用层（不进框架）**：OpenFX 宿主、VFR→CFR 转换、EBU R128 响度测量、丢帧时码、文件操作撤销日志、终端回滚重排、崩溃安全录屏容器、PDF 增量保存、CRDT/协同编辑（如 `y-crdt`）。
