# 参考应用能力对齐总表（`docs/status/parity/reference-apps.md`）

- **对照范围**：8 类专业软件（1 视频剪辑、2 编曲/DAW、3 办公、4 位图绘画、5 矢量/UI 设计、6 代码编辑/IDE、7 系统工具、8 综合硬核应用：PDF/视频播放器/截图录屏/3D 与 CAD 查看器/聊天/逆向调试）去重后的 30 项底层能力，严格按**覆盖类别数**从高到低排序（对齐 2026-12-21 `DECISIONS.md` 按需模块化原则）。
- **Lunivect 基线**：`origin/main`（`7d6cf749f`）。全部表述为原创归纳。
- **状态取值**（由 `tools/checks/check_repo.py` `check_parity_tables` 自动校验）：
  - `implemented`：`依据` 栏引用真实存在于 `include/lunivect/` 的公共符号；
  - `planned`：`依据` 栏引用真实存在于 `TASKS.md` 的任务编号或已有 RFC 路径；
  - `n/a`：`备注` 栏写明不纳入理由；
  - `gap`：尚未进入既有计划或仅有部分实现的缺口，已按覆盖类别数排序登记至 `TASKS.md`（范围未定项标注“待 Claude 定”）。

---

## 1. 30 项底层能力对齐总表（按覆盖类别数排序）

| 排名 | 能力 | 归属 | 覆盖类别数 | 状态 | 依据 | 备注 |
| :---: | :--- | :--- | :---: | :--- | :--- | :--- |
| 1 | GPU 抽象、2D/3D 混合渲染、高刷新率同步与像素对齐 | 框架核心 | 8 / 8 | implemented | `LnvGpuDevice`, `LnvRender2D`, `LnvRender3D`, `LnvApp` | 已覆盖 D3D11/D3D12/Vulkan/Metal/GLES3；管线持久化缓存另见 Opus 工作包 M |
| 2 | 高精度文字整形（复杂脚本）、字体回退与 GPU 字形图集 | 框架核心 | 8 / 8 | implemented | `LnvTextEngine`, `LnvFontCollection`, `LnvTextLayout` | 已基于 HarfBuzz/FreeType/SheenBidi；文字装饰增强见 `RFC-0029` Draft |
| 3 | 全平台原生 IME、Unicode 断行/BiDi（RTL）与区域化格式 | 框架核心 | 8 / 8 | implemented | `LnvTextInputConfig`, `lnv_locale_text_direction`, `lnv_platform_preferred_locales` | Android/iOS 收尾见 `T7-AND-01` / `T7-IOS-01`；ICU 区域化数字日期格式化归 1.x |
| 4 | 低延迟指针/键盘管线、快捷键/手势路由与高回报率采样合并 | 框架核心 | 8 / 8 | implemented | `LnvPlatformRawInputCaps`, `lnv_ui_shortcut_text`, `LnvUiEvent` | 触控手势与精确滚动见 `T7-TOUCH-01`；运行时改键 `LnvKeymap` 见 `T5-WB-01` |
| 5 | 虚拟化列表/树/表格/大视口底座（变高行与 64 位偏移） | 框架核心 | 8 / 8 | implemented | `LNV_WIDGET_LIST_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_TABLE_VIEW`, `LnvFileView` | 百万行表格已落地；虚拟化网格与 64 位偏移 Hex/反汇编见 `T5-EXT-02` |
| 6 | 多窗口、多标签、停靠面板与跨屏独立 DPI/刷新率 | 框架核心 | 8 / 8 | implemented | `LnvPlatformWindow`, `LNV_WIDGET_TAB_VIEW`, `LNV_WIDGET_DOCK_SPACE`, `LnvDisplayInfoEx` | 已覆盖虚拟桌面坐标与混合 DPI 浮窗 |
| 7 | 多格式与延迟渲染剪贴板、拖放、原生文件框、文件监听与系统主题 | 框架核心 | 8 / 8 | gap | `T5-PAR-01`, `T5-REF-01` | 剪贴板快照/对外拖放/文件框/系统主题已实现；缺跨平台文件监听、控件级拖放目标与延迟渲染剪贴板 |
| 8 | 优先级分层作业系统、异步 I/O 与毫秒级任务取消 | 框架核心 | 8 / 8 | gap | `T5-REF-02` | 已有基础 `LnvJobPool`；缺优先级抢占与可取消异步文件 I/O 封装（待 Claude 定） |
| 9 | 大文件流式/`mmap`、边界防护与进程外/沙箱解析隔离 | 框架核心 + 可选 `Ext` | 8 / 8 | gap | `T5-REF-03` | 已有 `LnvFileView` 与全量 fuzz 门禁；缺通用进程外解析隔离框架（待 Claude 定） |
| 10 | 稳定 C ABI 扩展、沙箱脚本宿主（Wasm/Lua/QuickJS）与 UI 注入点 | 框架核心（C ABI）+ 可选 `Ext`（脚本宿主） | 8 / 8 | gap | `T5-REF-04` | 核心坚决不放脚本 VM；可选 `Ext` 脚本宿主方案对比见 §2（待 Claude 定） |
| 11 | OS 原生无障碍树桥接（UIA/NSAccessibility/AT-SPI2/移动端） | 框架核心 | 8 / 8 | planned | `T7-A11Y-01` | Windows UIA 已落地（`lnv_a11y_win32_create`）；macOS/iOS/Android/Linux 见 `T7-A11Y-01` |
| 12 | 结构共享/CoW 增量状态、撤销栈与崩溃恢复 | 框架核心（撤销）+ 应用层 | 6 / 8 | implemented | `LnvUndoStack`, `lnv_undo_stack_push`, `lnv_undo_stack_undo` | 通用撤销栈已落地；文档级 CoW 持久化树与 WAL 自动恢复属领域/应用层，按需评估 `T5-REF-05` |
| 13 | ICC 色彩管理、广色域（P3/Rec.2020）、HDR 交换链与 3D LUT | 框架核心 + 可选 `Ext` | 5 / 8 | gap | `T6-REF-01` | 已有 `hdr_output`；Oklab/OKLCH 与 3D LUT 见 `T6-PAR-01` / `T6-PAR-03`；端到端 ICC/P3/CMYK 归 1.x |
| 14 | GPU 矢量路径渲染、背景模糊、复杂蒙版与布尔几何 | 框架核心 + 可选 `Ext` | 5 / 8 | gap | `T6-PAR-01`, `T6-PAR-03`, `T6-PAR-04` | 主体由 `RFC-0029` Draft 覆盖（待审定） |
| 15 | Compute Shader 通用处理与离屏 Render Graph | 框架核心 | 5 / 8 | gap | `T6-REF-02` | 已有 `LnvGpuComputePipeline`；缺自动瞬态纹理复用与跨队列异步计算 Render Graph（待 Claude 定） |
| 16 | 专业手写笔管线（压感/倾斜/旋转/悬停与高频预测点） | 框架核心 | 4 / 8 | gap | `T7-REF-01` | 现有仅基础指针与触摸；缺跨平台手写笔压感/倾斜/预测点事件字段（待 Claude 定） |
| 17 | 超大画布分块（Tiled）稀疏纹理、局部脏区与多级金字塔 | 框架核心 + 可选 `Ext` | 4 / 8 | gap | `T6-REF-03` | 涉及 Render2D mipmap 生成/三线性采样及分块纹理分页（待 Claude 定） |
| 18 | 矢量 PDF/SVG 导出、字体子集化与原生系统打印 | 框架核心（打印）+ 可选 `Ext`（PDF/SVG） | 4 / 8 | gap | `T5-PAR-06`, `T5-PAR-09`, `T6-PAR-11` | 待 Claude 定（PDF/打印归 1.x 候选） |
| 19 | 时间线、多轨道波形与有向节点/CFG 图精密控件 | 可选 `Ext` | 4 / 8 | planned | `T5-EXT-01`, `T5-EXT-02` | `RFC-0023` Rev6 已定案（`TimelineView`/`Waveform`/`NodeEditor`） |
| 20 | 实时协同编辑（CRDT/OT）与网络长连接引擎 | 可选 `Ext` / 应用层 | 4 / 8 | gap | `T7-PAR-01`, `T5-REF-06` | 主库零网络依赖；可选 CRDT/网络模块待 Claude 定 |
| 21 | 原生窗口句柄嵌入、全局热键与系统托盘 | 框架核心 | 4 / 8 | gap | `T5-REF-07` | 已有 `lnv_platform_window_native_surface` 与 `LnvPlatformTray`；缺全局热键、托盘图标点击事件与子窗嵌入宿主封装 |
| 22 | 硬解/硬编与 GPU 零拷贝纹理互操作 | 框架核心 + 可选 `Ext`（Media） | 3 / 8 | implemented | `LnvGpuYuvFrame`, `lnv_canvas_draw_yuv`, `lnv_gpu_texture_import_d3d11_plane` | 已有 MF×D3D11/VT×Metal/AMediaCodec×Vulkan 硬解；缺硬编封装、VA-API/DMA-BUF 与 Windows MF×Vulkan 互操作（`TD-022`） |
| 23 | 硬实时音频线程、无锁环形缓冲与低延迟音频后端 | 框架核心（Audio） | 3 / 8 | implemented | `LnvAudioEngine`, `LnvAudioOutput`, `LNV_AUDIO_MODE_BITPERFECT`, `LnvSpscRing` | Linux 原生 PipeWire 见 `TD-018`；Windows ASIO 未纳入 |
| 24 | 专业外设协议（MIDI 1.0/2.0、MPE、OSC、调色台/3D 鼠标 HID） | 可选 `Ext` / 应用层 | 3 / 8 | gap | `T7-REF-02` | 是否做独立可选外设扩展模块：待 Claude 定 |
| 25 | 深度 OS 接口（Shell 扩展/缩略图/提权/进程计数/零拷贝录屏） | 可选平台扩展 / 应用层 | 2 / 8 | gap | `T5-REF-08` | 仅系统工具与录屏需要；是否做独立可选模块：待 Claude 定 |
| 26 | 伪终端（ConPTY/Unix PTY）与 VT 终端状态机仿真 | 可选 `Ext` | 2 / 8 | planned | `T5-EXT-01` | `Terminal` 归 `Lunivect::Ext`（`RFC-0023` Rev6） |
| 27 | 3D PBR 场景渲染、Reversed-Z 与 GPU 精准拾取 | 框架核心（Render3D/Scene3D）+ 可选 `Ext` | 2 / 8 | implemented | `LnvRender3D`, `LnvScene3D`, `lnv_model_import_fs` | 核心已合入主线；`Viewport3D` 与基准收尾见 `T6-VAL-01` |
| 28 | 音画同步主时钟与 GOP 帧精确 Seek 引擎 | 框架核心（Audio/Media）+ 应用层 | 2 / 8 | implemented | `LnvAudioPosition`, `lnv_audio_position_at`, `LnvMediaPlayer` | 复杂剪辑多解码器 GOP 预热缓存属领域/应用层 |
| 29 | 音频插件宿主（CLAP/VST3/AU/LV2）与进程外崩溃隔离 | 可选 `Ext` / 应用层 | 2 / 8 | gap | `T5-REF-09` | 需独立模块与沙箱设计（VST3 SDK 为 GPL-3.0 / 专有双许可，避免默认引入）；待 Claude 定 |
| 30 | 富文本分页、浮动图文绕排、脚注与数学公式专业排版引擎 | 可选 `Ext` / 应用层 | 2 / 8 | gap | `T5-PAR-05`, `T5-REF-10` | 办公字处理与高级 PDF 编辑专属；是否做可选模块：待 Claude 定 |

---

## 2. 可选插件/脚本宿主方案对比（排名 #10，核心不放，可选 `Ext` 模块待 Claude 定）

> 按 2026-12-21 `DECISIONS.md` 原则：框架核心零脚本 VM 代价；以下许可证于 2026-12-21 核对自各项目官方仓库/页面，体积为典型精简静态/解释器量级估算（非本机实测，选型前须在参考机实测并写 ADR）。

| 候选引擎 | 官方仓库 / 页面 | 核验许可证 | MIT 兼容性 | 典型体积量级（参考） | 优点 / 风险 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **WAMR**（WebAssembly Micro Runtime） | `bytecodealliance/wasm-micro-runtime` | Apache-2.0（部分源文件附 LLVM 例外） | ✅ 兼容 | 解释器 ~85 KiB / AOT 运行时 ~50–60 KiB | 多语言插件（Rust/C/Zig/TS→Wasm）、强内存隔离、纯 C 体积小 |
| **Wasm3** | `wasm3/wasm3` | MIT | ✅ 兼容 | ~60–100 KiB | 极小纯 C 解释器；需核实上游维护活跃度 |
| **Wasmtime** | `bytecodealliance/wasmtime` | Apache-2.0（with LLVM exception） | ✅ 兼容 | ~15–30+ MiB（含 Cranelift JIT） | 性能强但依赖 Rust 且体积过大，与轻量原则冲突 |
| **Lua 5.4** | `lua.org`（PUC-Rio） | MIT | ✅ 兼容 | ~150–300 KiB | 纯 C、极轻、游戏/编辑器配置与宏生态成熟；沙箱需禁用危险标准库并限内存/指令 |
| **QuickJS-NG** | `quickjs-ng/quickjs` | MIT（字符表部分为 Unicode-3.0） | ✅ 兼容 | ~200–500 KiB | 纯 C、贴近现代 JS 生态（类似 Obsidian/Figma 插件）；需注意线程隔离与配额限制 |

### 其他常用参考库许可证核验记录（2026-12-21 核对，均未入库）

- `tree-sitter/tree-sitter`：MIT（增量语法树，纯 C）
- `libvterm`（Paul Evans）：MIT（VT 终端状态机，纯 C）
- `PDFium`（Google）：BSD-3-Clause（注意不含 MuPDF 的 AGPL-3.0 或 Poppler 的 GPL-2.0+）
- `AngusJohnson/Clipper2`：Boost Software License 1.0（BSL-1.0）
- `y-crdt/y-crdt`：MIT（Rust 编写，带 C 绑定）
- `VST3 SDK`：GPL-3.0 / Steinberg 专有协议（不可默认并入纯 MIT 仓库）
