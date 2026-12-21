# Qt 6 能力对齐总表（`docs/status/parity/qt6.md`）

- **对照基线**：Qt 6 官方模块清单（[Qt 6 All Modules](https://doc.qt.io/qt-6/qtmodules.html)：Qt Essentials 与 Qt Add-Ons），按模块拆解；核心模块进一步下钻到关键类与 QML 类型。
- **Lunivect 基线**：`origin/main`（`7d6cf749f`）。所有表述均为原创归纳，未抄录 Qt 文档原文。
- **状态取值**（由 `tools/checks/check_repo.py` 自动校验）：
  - `implemented`：`依据` 栏必须引用真实存在于 `include/lunivect/` 的公共符号；
  - `planned`：`依据` 栏必须引用真实存在于 `TASKS.md` 的任务编号（或仓库内已有 RFC 文档路径）；
  - `n/a`：`备注` 栏必须写明不纳入原因（如违反 `AGENTS.md` §2 第 11 条、非 UI/渲染框架职责等）；
  - `gap`：尚未进入 `main` 既有任务队列的缺口，已在文末汇总并补充至 `TASKS.md`（不确定的项标注“待 Claude 定”）。

---

## 1. Qt Essentials 模块总览

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| Qt Core | 基础类型、内存/容器、线程/同步、文件、日志、撤销、事件与属性系统 | implemented | `LnvContext`, `LnvAllocator`, `LnvVec`, `LnvHashMapU64`, `LnvThread`, `LnvUndoStack` | 核心子系统已覆盖；正则/XML/网络/数据库等见下方细表与 Add-Ons |
| Qt D-Bus | Linux D-Bus 进程间通信封装 | n/a | — | 跨平台 UI 框架不内置 Linux 专属 IPC 协议层（需要时由应用层或平台适配按需直调） |
| Qt GUI | 窗口、显示、事件、输入法、剪贴板、拖放、字体排版与 2D/3D 图形抽象 | implemented | `LnvPlatform`, `LnvRender2D`, `LnvTextEngine`, `LnvGpuDevice`, `LnvImage` | 窗口/剪贴板/拖放/DPI/排版已具骨架；桌面与移动端细项见 §3 与 §7 |
| Qt Network | HTTP/HTTPS、TCP/UDP、TLS、代理与下载 | gap | `T7-PAR-01` | 主库零网络依赖，是否纳入 1.x 可选模块：待 Claude 定 |
| Qt Qml | 声明式语言解析、编译、表达式绑定与运行时 | implemented | `LnvLayoutDoc`, `LnvLayoutInstance`, `lnv_layout_apply_patch` | 对应 `.lnvl` / `.lnvlb` 布局与字节码绑定运行时（`RFC-0015`） |
| Qt Qml Core | 声明式层面的基础设置、标准路径与工具类型 | planned | `T5-WB-05` | 声明式设置存储由 `RFC-0028` `LnvSettings` 覆盖 |
| Qt Qml Models | 声明式列表/表格/树数据模型 | implemented | `LnvListModel`, `LnvTreeModel`, `LnvPropertySource` | 支持百万行虚拟化与后台排序 |
| Qt Qml WorkerScript | 声明式后台脚本线程 | n/a | — | 1.0 不内置脚本虚拟机（`RFC-0028` §0.3）；后台计算使用 `LnvJobPool` |
| Qt Quick | 硬件加速 2D 场景图、图元、动画、粒子与效果 | implemented | `LnvCanvas`, `LnvAnimDriver`, `LnvStoryboard` | 特效、背景模糊、2D 粒子与 3D 图层缺口见 §5 |
| Qt Quick Controls | 跨平台控件集合（按钮、输入、列表、菜单、弹窗、停靠等） | implemented | `LNV_WIDGET_BUTTON`, `LNV_WIDGET_TEXT_AREA`, `LNV_WIDGET_COMBO_BOX`, `LNV_WIDGET_DOCK_SPACE` | 31+ 内置控件；缺工具栏/菜单栏/状态栏等（见 `T5-WB-*`） |
| Qt Quick Dialogs | 原生文件/颜色/字体/消息对话框 | implemented | `lnv_platform_show_file_dialog`, `LNV_WIDGET_DIALOG` | 原生文件框已接入；颜色/字体选择器见 §4 |
| Qt Quick Layouts | 流式、网格、栈与锚定布局 | implemented | `LNV_WIDGET_ROW`, `LNV_WIDGET_COLUMN`, `LNV_WIDGET_GRID`, `LNV_WIDGET_STACK`, `LNV_WIDGET_DOCK` | 欠缺 `sticky` 吸顶定位（见 §5） |
| Qt Quick Test | 声明式 UI 自动化测试框架 | implemented | `lnv_ui_semantic_action_ex`, `lnv_layout_apply_patch` | 以 C 单元测试、语义树驱动与五后端 Golden 替代 |
| Qt Test | 单元测试与基准测试框架 | implemented | `LnvTrackingAllocator`, `LnvDiagCounter` | 仓库自建单测、ASan/UBSan/TSan 与基准工具链 |
| Qt Widgets | 经典桌面重型控件与工作台体系（主窗口、表格、树、属性面板、停靠等） | implemented | `LNV_WIDGET_TABLE_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_PROPERTY_GRID`, `LNV_WIDGET_DOCK_SPACE` | 菜单栏/工具栏/状态栏/命令面板/MDI 等细项见 §4 |

---

## 2. Qt Core 关键类下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QObject` / 信号槽 / 属性 | 对象标识、事件监听、属性读写与绑定 | implemented | `LnvNode`, `lnv_node_on`, `lnv_node_set`, `lnv_node_bind` | 基于生成式句柄与显式订阅令牌，避免隐式反射开销 |
| `QAbstractItemModel` / `QSortFilterProxyModel` | 列表、树与表格模型及排序代理 | implemented | `LnvListModel`, `LnvTreeModel`, `LnvTableSortCmpFn` | 表格后台排序已实现；通用过滤代理可按需在应用层组合 |
| `QVector` / `QHash` / `QQueue` | 通用动态数组、哈希表与无锁队列 | implemented | `LnvVec`, `LnvHashMapU64`, `LnvSpscRing`, `LnvMpmcQueue` | 显式分配器与溢出检查 |
| `QString` / `QStringBuilder` / `QByteArray` | UTF-8 字符串视图、可变缓冲与驻留表 | implemented | `LnvStr`, `LnvStrBuf`, `LnvStrIntern` | 统一 UTF-8，无 UTF-16 隐式转换 |
| `QThread` / `QMutex` / `QWaitCondition` / `QThreadPool` | 线程、锁、条件变量、信号量与任务池 | implemented | `LnvThread`, `LnvMutex`, `LnvCondVar`, `LnvSemaphore`, `LnvJobPool` | 另有 `LnvAtomicU32` / `LnvAtomicU64` |
| `QFile` / `QDir` / `QResource` | 文件读写、内存映射与只读资源包 | implemented | `LnvFileSystem`, `LnvDirFileSystem`, `LnvPak`, `lnv_fs_view_open` | 缺跨平台目录枚举与 `stat`（见 `T5-PAR-01`） |
| `QDirIterator` / `QFileInfo` / `QFileSystemWatcher` | 目录枚举、元信息查询与文件变化监听 | gap | `T5-PAR-01` | 1.x 基础文件系统增强（`core/fs.h` 已标注无目录枚举）；待 Claude 定 |
| `QSettings` | 分层持久化应用配置 | planned | `T5-WB-05` | `RFC-0028` 已定案三层原子写入 `LnvSettings` |
| `QRegularExpression` | 正则表达式匹配与替换 | gap | `T5-PAR-02` | 文本编辑器/搜索常用；是否纳入 `Lunivect::Core` 或 `Ext`：待 Claude 定 |
| `QJsonDocument` / `QJsonObject` | 公共 JSON 解析与序列化 API | gap | `T5-PAR-03` | Core 内部已有 `core_json_internal`（PR #305）；是否公开导出：待 Claude 定 |
| `QCborValue` / `QXmlStreamReader` | CBOR 与流式 XML 解析 | n/a | — | 1.0 使用 `.lnvlb` 与 JSON，非必要不引入额外序列化格式 |
| `QUrl` / `QMimeType` | URL 解析与 MIME 类型识别 | gap | `T5-PAR-04` | 仅在 `res://` 规范化与剪贴板 MIME 局部实现，无通用解析 API；待 Claude 定 |
| `QTimer` / `QElapsedTimer` | 单调时钟、帧定时与延迟回调 | implemented | `lnv_time_now_ns`, `LnvClockMap`, `LnvAnimDriver` | 支持 `next_deadline_ns` 驱动休眠 |
| `QLocale` / `QTranslator` | 首选语言列表、文字方向与国际化查表 | implemented | `lnv_locale_text_direction`, `LnvLayoutResolveHooks` | 多平台首选语言 BCP-47 正在 `T7-AND-01` / `KI-297` 收口 |
| `QUndoStack` / `QUndoCommand` | 文档级撤销/重做与命令合并 | implemented | `LnvUndoStack`, `lnv_undo_stack_push`, `lnv_undo_stack_undo` | `core/undo.h` 已落地，支持分组原子回滚 |
| `QLoggingCategory` / 诊断计数器 | 分级日志、环形缓冲与性能计数器 | implemented | `LnvLogSink`, `LnvLogRing`, `LnvDiagCounter` | 无锁环形日志与快照导出 |
| `QPluginLoader` / `QProcess` | 动态插件加载与外部子进程启动 | n/a | — | 插件系统推迟至 1.1（`RFC-0028` §0.3）；子进程管理属系统工具层 |

---

## 3. Qt GUI 关键类下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QGuiApplication` / `QScreen` / `QWindow` | 应用循环、多屏信息、混合 DPI 与多窗口 | implemented | `LnvApp`, `LnvPlatform`, `LnvDisplayInfoEx`, `LnvPlatformWindow` | 含浮窗与多视口路由 |
| `QPlatformIntegration`（移动端） | Android `GameActivity` 与 iOS `UIKit` 平台后端 | planned | `T7-AND-01`, `T7-IOS-01` | Android 骨架/IME/字体已合入主线，其余审定与 iOS 开发中 |
| `QClipboard` / `QMimeData` / `QDrag` | 多格式剪贴板、图片剪贴板与外部拖放 | implemented | `lnv_platform_clipboard_set_data`, `lnv_platform_clipboard_set_image_rgba8`, `LnvDragDesc` | 覆盖 Win32 / macOS / Linux |
| `QInputMethod` | 跨窗 IME 组合、候选框定位与退格语义 | implemented | `LnvTextInputConfig`, `LnvTextEditingEventData`, `lnv_platform_window_set_text_input` | 含快速切窗 A→B→A 归属保护 |
| `QAccessible` | 跨平台屏幕阅读器与语义树 | planned | `T7-A11Y-01` | Windows UIA 已落地（`lnv_a11y_win32_create`）；macOS/iOS/Android 待 `T7-A11Y-01` |
| `QStyleHints` | 深浅色、高对比度、减少动画与强调色 | implemented | `LnvSystemPrefs`, `LNV_SYS_PREF_REDUCED_MOTION_KNOWN` | 缺少减少透明效果位（见 `T6-PAR-04` / `RFC-0029` Draft） |
| `QPainter` | 2D 填色、描边、渐变、圆角、阴影、裁剪与图层 | implemented | `LnvCanvas`, `lnv_canvas_fill_rounded_rect`, `lnv_canvas_draw_box_shadow`, `lnv_canvas_push_layer` | 特效/混合/模糊缺口见 §5 |
| `QPainterPath` / `QPainterPathStroker` | 矢量路径数据、布尔运算、偏移与描边转轮廓 | gap | `T6-PAR-01` | 现有 `LnvPathData` / `lnv_path_validate` 仅校验；缺运算（`RFC-0029` Draft §2.3 覆盖） |
| `QBrush`（纹理图案填充） | 将图像作为平铺与可变换填充画刷 | gap | `T6-PAR-02` | 现有 `LnvPaint` 仅纯色与线性/径向/圆锥渐变（`RFC-0029` Draft §5.3 覆盖） |
| `QPen`（虚线 / 修剪 / 四边独立） | 虚线偏移、路径修剪与梯度描边 | gap | `T6-PAR-02` | 现有 `LnvStroke` 支持端点/拐角/对齐（`RFC-0029` Draft §5.2 覆盖） |
| `QColorSpace` / 感知色彩空间 | Oklab/OKLCH 混色、P3 广色域与 HDR UI 颜色 | gap | `T6-PAR-01` | 现有仅 sRGB/linear（`RFC-0029` Draft §2.2 覆盖 Oklab/OKLCH；P3 归 1.1） |
| `QImage` / `QImageReader`（静态） | PNG/JPEG 头探测、解码与预乘转换 | implemented | `LnvImage`, `lnv_image_info`, `lnv_image_decode`, `lnv_image_premultiply_rgba8` | APNG 仅解首帧；GIF/动画 WebP 见 `T6-PAR-06` |
| `QMovie`（GIF / APNG / 动画 WebP） | 多帧动图增量解码与播放 | gap | `T6-PAR-06` | 对应 `RFC-0029` Draft §9.2 |
| `QFont` / `QFontDatabase` / `QTextLayout` | 系统字体匹配、回退、HarfBuzz 排版、双向文本与装饰 | implemented | `LnvTextEngine`, `LnvFontCollection`, `LnvTextLayout`, `lnv_text_glyph_outline` | 缺波浪/虚线/双线/上划线与逐字形动画（`RFC-0029` Draft §5.5 覆盖） |
| `QTextDocument`（富文本编辑） | 可编辑富文本段落与格式模型 | gap | `T5-PAR-05` | 现有只读 `LNV_WIDGET_RICH_TEXT`；可编辑富文本是否纳入 1.x：待 Claude 定 |
| `QRhi` / 后端抽象 | D3D11/D3D12/Vulkan/Metal/GLES3 统一渲染接口 | implemented | `LnvGpuDevice`, `LnvGpuCommandBuffer`, `LnvGpuPipeline`, `LnvGpuComputePipeline` | GLES3 嵌入接口 `gpu_gles3.h` 已合入；`examples/embed-gles3` 待 `T7-GPU-01` |
| `QSystemTrayIcon` | 系统托盘图标与通知菜单 | implemented | `LnvPlatformTray`, `LnvTrayEventData` | 桌面三平台接口已具 |
| `QTouchEvent` / 高级手势 | 多点触控与 Pinch/Rotate/Swipe 手势 | planned | `T7-TOUCH-01` | 手势识别与惯性滚动按 `RFC-0025` 待实施 |
| `QPrinter` / `QPdfWriter` | 系统打印预览与 PDF 输出 | gap | `T5-PAR-06` | 1.0 范围外；是否纳入 1.x：待 Claude 定 |

---

## 4. Qt Widgets 与工作台控件下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QWidget` / `QFrame` / `QLabel` | 节点基类、容器面板、静态文字与图标 | implemented | `LNV_WIDGET_NODE`, `LNV_WIDGET_PANEL`, `LNV_WIDGET_TEXT`, `LNV_WIDGET_ICON`, `LNV_WIDGET_IMAGE` | 全部带语义角色与属性绑定 |
| `QPushButton` / `QCheckBox` / `QRadioButton` / `QSwitch` | 按钮、复选、单选与拨动开关 | implemented | `LNV_WIDGET_BUTTON`, `LNV_WIDGET_CHECK_BOX`, `LNV_WIDGET_RADIO_BUTTON`, `LNV_WIDGET_SWITCH` | 含键盘/指针/命令关联 |
| `QLineEdit` / `QTextEdit` / `QPlainTextEdit` | 单行输入与多行文本编辑（支持撤销与换行） | implemented | `LNV_WIDGET_TEXT_FIELD`, `LNV_WIDGET_TEXT_AREA` | 代码高亮/行号槽见 `T5-EXT-01`（`CodeEditor`） |
| `QComboBox` / `QSpinBox` / `QSlider` / `QProgressBar` | 下拉选择、数字步进框、滑块与进度条 | implemented | `LNV_WIDGET_COMBO_BOX`, `LNV_WIDGET_SPIN_BOX`, `LNV_WIDGET_SLIDER`, `LNV_WIDGET_PROGRESS_BAR` | `ComboBox` 支持筛选与编辑 |
| `QTextBrowser` | 只读富文本展示与链接点击 | implemented | `LNV_WIDGET_RICH_TEXT`, `lnv_rich_text_set_link_callback` | 链接暴露 `LNV_ROLE_LINK` 虚拟子项 |
| `QListView` / `QTreeView` / `QTableView` | 虚拟化列表、十万节点树与百万行表格 | implemented | `LNV_WIDGET_LIST_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_TABLE_VIEW` | 支持异步排序与多选 |
| `QPropertyBrowser`（属性编辑面板） | 分类折叠属性表与内联编辑器 | implemented | `LNV_WIDGET_PROPERTY_GRID`, `LnvPropertySource` | 含悬停全文与描述区 |
| `QScrollArea` / `QSplitter` / `QTabWidget` | 滚动容器、分隔视图与选项卡 | implemented | `LNV_WIDGET_SCROLL_VIEW`, `LNV_WIDGET_SPLIT_VIEW`, `LNV_WIDGET_TAB_VIEW` | 未保存标记/固定/MRU 见 `T5-WB-06` |
| `QDockWidget` / 停靠布局系统 | 多面板停靠、拆分、浮动窗与布局 JSON 持久化 | implemented | `LNV_WIDGET_DOCK_SPACE`, `lnv_dock_space_float_panel`, `lnv_dock_space_save_layout` | 支持跨屏 DPI 与原子回滚 |
| `QDialog` / `QMenu` / `QToolTip` / Toast | 模态对话框、弹出/右键菜单、提示与轻通知 | implemented | `LNV_WIDGET_DIALOG`, `LNV_WIDGET_MENU`, `LNV_WIDGET_MENU_ITEM`, `LNV_WIDGET_TOOLTIP`, `LNV_WIDGET_TOAST` | — |
| `QMenuBar` / `QToolBar` / `QStatusBar` / `QAction` | 工作台菜单栏、工具栏、状态栏与统一命令源 | planned | `T5-WB-01`, `T5-WB-02`, `T5-WB-03` | `RFC-0028` 已定案；macOS 自动桥接 `NSMenu` |
| `QShortcut` / 命令面板 | 可配置多键位、两段连按与模糊命令面板 | planned | `T5-WB-04` | `RFC-0028` 已定案 `LnvKeymap` 与 `CommandPalette` |
| `QCalendarWidget` / `QDateTimeEdit` | 日历与日期时间选择器 | gap | `T5-PAR-07` | 常见业务表单控件；是否纳入 1.x：待 Claude 定 |
| `QColorDialog` / `QFontDialog` | 可视化颜色与字体选择对话框 | gap | `T5-PAR-08` | 创意/设计工具常用；是否纳入 1.x：待 Claude 定 |
| `QWizard` / `QMdiArea` | 多步向导与传统文档内多子窗 | n/a | — | 现代工作台采用 `DockSpace` + `TabView`，不引入 MDI 子窗套娃 |
| 专业扩展控件（`CodeEditor` / `Terminal` / `Timeline` / `Waveform` / `Hex` / `Disasm` / `NodeEditor`） | 超越 Qt 内置的专业开发者/逆向控件 | planned | `T5-EXT-01`, `T5-EXT-02` | `RFC-0023` Rev6 已定案 |

---

## 5. Qt Quick Effects、Graphical Effects 与动效下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| 基础补间、弹簧与时间轴编排 | 缓动、阻尼弹簧、关键帧与串并行时间轴 | implemented | `LnvEasing`, `LnvSpringParams`, `LnvTimeline`, `LnvStoryboard` | 含 `steps` 缓动与 `retarget` |
| `MultiEffect`（图层模糊/阴影/发光/颜色矩阵/蒙版） | 高斯/Kawase 模糊、内外阴影、发光、4×5 矩阵、亮度蒙版与色调 | gap | `T6-PAR-03` | 对应 `RFC-0029` Draft §3.1–3.3（含 3D LUT/置换/方向与渐进模糊） |
| 背景滤镜与玻璃材质 | 延迟切分背景模糊、毛玻璃、液态玻璃与原生窗口材质 | gap | `T6-PAR-04` | 对应 `RFC-0029` Draft §4 与 §7（含透明交换链与减少透明偏好） |
| `Bloom` / 辉光与内置效果库 | 选择性/阈值辉光、暗角、色差、像素化、波浪、故障风、扫描线等 | gap | `T6-PAR-03` | 对应 `RFC-0029` Draft §3.4 与 §3.6 |
| `Blend` / 完整混合模式与 Porter-Duff | 全部 W3C/Photoshop 混合与合成模式 | gap | `T6-PAR-02` | 对应 `RFC-0029` Draft §5.1 |
| `Qt Quick Particles` | 2D UI 粒子发射、力场、图片/文字 alpha 发射与精灵动画 | gap | `T6-PAR-05` | 对应 `RFC-0029` Draft §6.2 |
| `PathAnimation` / `SmoothedAnimation` / `Animator` | 沿路径运动、限速追踪、FLIP、退场保留、共享元素与渲染线程动画 | gap | `T6-PAR-05` | 对应 `RFC-0029` Draft §8（渲染线程动画见 OQ-6） |
| `Qt Quick Effect Maker` | 可视化节点图效果编辑器工具 | gap | `T6-PAR-07` | Studio 工具，倾向 1.x；待 Claude 定（`RFC-0029` Draft OQ-6） |

---

## 6. Qt Add-Ons 全模块对照

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| Qt Active Qt | Windows ActiveX / COM 控件互操作 | n/a | — | 遗留 Windows 专有生态，非跨平台 1.0 目标 |
| Qt Bluetooth | 低功耗/经典蓝牙通信 | n/a | — | 物联网外设层，不在 UI/渲染框架职责内 |
| Qt Concurrent | 并行 `map`/`filter`/`reduce` 与线程池 | implemented | `LnvJobPool`, `lnv_job_parallel_for`, `lnv_job_group_wait` | 已由 Core 任务池覆盖 |
| Qt CoAP / MQTT / OPC UA | 物联网与工业通信协议栈 | n/a | — | 领域专属网络协议，应用层按需选库 |
| Qt Data Visualization / Qt Graphs | 2D/3D 图表与数据可视化 | gap | `T6-PAR-08` | 数据分析/监控工具常用；是否纳入 1.x 扩展模块：待 Claude 定 |
| Qt GRPC / Qt Protobuf | RPC 与 Protocol Buffers 序列化 | n/a | — | 分布式服务通信协议，不属 UI 框架 |
| Qt Help | QCH 离线帮助浏览器与索引 | n/a | — | 应用层文档工具，可用 `RichText` / `Markdown` 视图构建 |
| Qt HTTP Server | 嵌入式 HTTP 服务端 | n/a | — | 服务端组件，非客户端框架目标 |
| Qt Image Formats | 扩展静态图格式（WebP/TIFF/HEIF/TGA 等） | gap | `T6-PAR-06` | 当前仅 PNG/JPEG（见 `LnvImageFormat`）；扩展格式待定 |
| Qt Lottie Animation | Bodymovin/Lottie 矢量动画播放 | gap | `T6-PAR-09` | 对应 `RFC-0029` Draft §9.4（1.0 自研 C17 子集 `Lunivect::Ext::Lottie`） |
| Qt Multimedia | 音视频播放、解码、混音、DSP、字幕与设备枚举 | implemented | `LnvAudioEngine`, `LnvAudioDsp`, `LnvMediaPlayer`, `LNV_WIDGET_VIDEO_VIEW` | 含 `EQ`/限幅器/波形/BPM；摄像头采集与录制暂未做（见下） |
| Qt Multimedia（摄像头采集/录制） | `QCamera` / `QMediaCaptureSession` 音视频录制 | gap | `T7-PAR-02` | 当前仅播放与解码；是否纳入 1.x：待 Claude 定 |
| Qt Network Auth | OAuth2 鉴权客户端 | n/a | — | 应用层认证流程，不内置网络栈 |
| Qt PDF | PDF 文档解析与页面渲染 | gap | `T5-PAR-09` | 办公/阅读器常见；可作 1.x 可选扩展，待 Claude 定 |
| Qt Positioning | GPS 与地理定位 | n/a | — | 移动设备定位服务，按需由应用/插件接平台 API |
| Qt Sensors | 加速度计/陀螺仪等传感器 | gap | `T7-PAR-03` | 移动端视差/全息箔效应可选输入；待 Claude 定 |
| Qt Quick 3D | PBR 材质、阴影、IBL、蒙皮、变形目标、后处理、粒子与 glTF 导入 | implemented | `LnvRender3D`, `LnvScene3D`, `lnv_model_import_gltf_memory` | 3D 嵌入 UI 控件与基准待 `T6-VAL-01`（及 `RFC-0029` §6.1） |
| Qt Remote Objects | 跨进程对象状态同步 | n/a | — | 应用架构层协议，非 UI 框架 |
| Qt Scxml / Qt State Machine | SCXML 状态图与通用层次状态机 | gap | `T6-PAR-10` | 对应 `RFC-0029` Draft OQ-5 #70（与 Rive 动画一起评估，1.x）；待 Claude 定 |
| Qt SerialPort / Qt SerialBus | 串口与 CAN/Modbus 工业总线 | n/a | — | 嵌入式/工控通信库，非 UI 框架 |
| Qt ShaderTools | 离线/跨后端着色器编译与反射（HLSL→SPIR-V/DXIL/MSL/GLSL） | implemented | `LnvGpuShaderDesc`, `LnvRender2DShader` | 由 `tools/shaderc/shaderc.py` 承担，CI 校验生成物 |
| Qt SQL | SQLite/PostgreSQL 等数据库抽象 | n/a | — | 数据持久化层，应用层直接选用 SQLite 等轻量库 |
| Qt Svg | 静态 SVG 解析与矢量绘制 | gap | `T6-PAR-11` | 对应 `RFC-0029` Draft §9.5（`Lunivect::Ext::Svg`，建议另开独立 RFC） |
| Qt Tools / LinguistTools | 元数据生成、布局编译器、API 参考与国际化工具链 | implemented | `LnvLayoutLoadDesc`, `lnv_ui_register_builtin_widgets` | 对应 `tools/metagen/`、`layoutc`、`tools/docs/` |
| Qt Virtual Keyboard | 内嵌软键盘控件（非系统 IME） | n/a | — | 桌面/移动依赖系统原生 IME，不自研内置软键盘 |
| Qt Wayland Compositor | 编写 Wayland 合成器服务端 | n/a | — | Lunivect 是客户端应用框架，非合成器 |
| Qt WebChannel | C++ 与 JS/HTML 双向桥接 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt WebEngine | 内嵌 Chromium 浏览器引擎 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt WebSockets | WebSocket 客户端与服务端 | gap | `T7-PAR-01` | 依赖网络模块（若纳入）；待 Claude 定 |
| Qt WebView | 系统原生 WebView 嵌入 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt 5 Compatibility | 迁移兼容与旧版 Graphical Effects | gap | `T6-PAR-03` | 图形效果对齐见 `RFC-0029` Draft §3（不做 Qt 5 旧 API 兼容） |

---

## 7. `gap` 汇总与补齐路线（已同步至 `TASKS.md`）

### A. 1.0 主线已规划（待 `RFC-0029` 审定合入后并入 `T6-FX-*`）

1. `T6-PAR-01`：路径运算（布尔/偏移/描边转路径/弧长）与 Oklab/OKLCH 色彩空间（`RFC-0029` Draft §2.2–2.3）。
2. `T6-PAR-02`：完整 Porter-Duff/混合模式、虚线/修剪/渐变描边与网格/菱形/图案填充（`RFC-0029` Draft §5.1–5.3）。
3. `T6-PAR-03`：图层滤镜链、内外阴影/发光缓存、颜色矩阵/色调/3D LUT、辉光 Bloom、内置效果库与文字效果/装饰（`RFC-0029` Draft §3、§5.5）。
4. `T6-PAR-04`：背景滤镜、液态玻璃、透明交换链、平台窗口材质与减少透明效果（`RFC-0029` Draft §4、§7）。
5. `T6-PAR-05`：2D 粒子、3D 图层透视、吸顶、FLIP/退场保留/共享元素/路径运动与减少动画修订（`RFC-0029` Draft §6、§8）。
6. `T6-PAR-06`：动图增量解码（GIF/APNG/动画 WebP）与扩展静态图像格式（`RFC-0029` Draft §9.2）。
7. `T6-PAR-09`：`Lunivect::Ext::Lottie` 纯 C17 子集与 `fuzz_lottie`（`RFC-0029` Draft §9.4）。
8. `T6-PAR-11`：`Lunivect::Ext::Svg` 静态 SVG 子集导入与 `fuzz_svg`（`RFC-0029` Draft §9.5，需独立 RFC）。

### B. 范围待定（已标注“待 Claude 定”）

1. `T5-PAR-01`：Core 目录枚举 / `stat` / 文件监听。
2. `T5-PAR-02`：正则表达式库（`Core` 或 `Ext`）。
3. `T5-PAR-03`：公开 JSON 解析/序列化公共 API（当前仅 Core 内部）。
4. `T5-PAR-04`：通用 URL 解析与 MIME 工具 API。
5. `T5-PAR-05`：可编辑富文本 `TextDocument` 模型。
6. `T5-PAR-06`：打印与 PDF 导出。
7. `T5-PAR-07`：日历与日期时间选择控件。
8. `T5-PAR-08`：颜色与字体选择对话框。
9. `T5-PAR-09`：PDF 文档阅读/渲染扩展。
10. `T6-PAR-07`：Studio 可视化效果编辑器（`RFC-0029` Draft OQ-6）。
11. `T6-PAR-08`：2D/3D 图表与数据可视化扩展模块。
12. `T6-PAR-10`：通用动画状态机（`RFC-0029` Draft OQ-5 #70）。
13. `T7-PAR-01`：可选网络 / WebSockets 模块。
14. `T7-PAR-02`：摄像头与音视频采集录制。
15. `T7-PAR-03`：移动端陀螺仪/传感器输入接口。
