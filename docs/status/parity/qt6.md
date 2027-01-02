# Qt 6 能力对齐总表（`docs/status/parity/qt6.md`）

- **对照基线**：Qt 6 官方模块清单（[Qt 6 All Modules](https://doc.qt.io/qt-6/qtmodules.html)：Qt Essentials 与 Qt Add-Ons），按模块拆解；核心模块进一步下钻到关键类与 QML 类型。
- **Lunivect 基线**：`origin/main`（`7d6cf749f`）。所有表述均为原创归纳，未抄录 Qt 文档原文。
- **架构定案**：2026-12-21 Claude 定案（PR #379 审查意见与 `DECISIONS.md`）：核心只放应用自己做不了的底层能力，领域功能做成可选 `Ext` 模块或可选构建开关（关掉就不进二进制）；按“被多少类软件需要”排序，同档里 Opus 迁移阻塞项优先；新公共 API 先写 RFC，新依赖先写 ADR（附体积与性能代价）。
- **状态取值**（由 `tools/checks/check_repo.py` 自动校验）：
  - `implemented`：`依据` 栏必须引用真实存在于 `include/lunivect/` 的公共符号；
  - `planned`：`依据` 栏必须引用真实存在于 `TASKS.md` 的任务编号（或仓库内已有 RFC 文档路径）；
  - `n/a`：`备注` 栏必须写明不纳入原因（如违反 `AGENTS.md` §2 第 11 条、非 UI/渲染框架职责或归 1.x/应用层）；
  - `gap`：尚未进入 `main` 既有任务队列且未定案的缺口（当前均已定案清零）。

---

## 1. Qt Essentials 模块总览

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| Qt Core | 基础类型、内存/容器、线程/同步、文件、日志、撤销、事件与属性系统 | implemented | `LnvContext`, `LnvAllocator`, `LnvVec`, `LnvHashMapU64`, `LnvThread`, `LnvUndoStack` | 核心子系统已覆盖；JSON、正则、URL、MIME 与文件见下方细表 |
| Qt D-Bus | Linux D-Bus 进程间通信封装 | n/a | — | 跨平台 UI 框架不内置 Linux 专属公共 IPC 协议层（平台内部共用一条异步 D-Bus 线程见 `RFC-0031`） |
| Qt GUI | 窗口、显示、事件、输入法、剪贴板、拖放、字体排版与 2D/3D 图形抽象 | implemented | `LnvPlatform`, `LnvRender2D`, `LnvTextEngine`, `LnvGpuDevice`, `LnvImage` | 窗口/剪贴板/拖放/DPI/排版已具骨架；桌面与移动端细项见 §3 与 §7 |
| Qt Network | HTTP/HTTPS、TCP/UDP、TLS、代理与下载 | planned | `T7-PAR-01` | 1.0 之后，可选 `Ext::Net`（默认关）：走系统协议栈（WinHTTP/NSURLSession/Android/动态 libcurl），不内置 TLS；需 RFC+ADR |
| Qt Qml | 声明式语言解析、编译、表达式绑定与运行时 | implemented | `LnvLayoutDoc`, `LnvLayoutInstance`, `lnv_layout_apply_patch` | 对应 `.lnvl` / `.lnvlb` 布局与字节码绑定运行时（`RFC-0015`） |
| Qt Qml Core | 声明式层面的基础设置、标准路径与工具类型 | implemented | `LnvSettings` | 设置存储 `LnvSettings`（`T5-WB-05`，`RFC-0028`） |
| Qt Qml Models | 声明式列表/表格/树数据模型 | implemented | `LnvListModel`, `LnvTreeModel`, `LnvPropertySource` | 支持百万行虚拟化与后台排序 |
| Qt Qml WorkerScript | 声明式后台脚本线程 | n/a | — | 核心不内置脚本虚拟机（`RFC-0028` §0.3）；后台计算使用 `LnvJobPool`（可选 `Ext::Script` 见 `T5-REF-04`，不进 1.0） |
| Qt Quick | 硬件加速 2D 场景图、图元、动画、粒子与效果 | implemented | `LnvCanvas`, `LnvAnimDriver`, `LnvStoryboard` | 特效、背景模糊、2D 粒子与 3D 图层见 §5（`RFC-0029` 已 Accepted） |
| Qt Quick Controls | 跨平台控件集合（按钮、输入、列表、菜单、弹窗、停靠等） | implemented | `LNV_WIDGET_BUTTON`, `LNV_WIDGET_TEXT_AREA`, `LNV_WIDGET_COMBO_BOX`, `LNV_WIDGET_DOCK_SPACE` | 31+ 内置控件；缺工具栏/菜单栏/状态栏等（见 `T5-WB-*`） |
| Qt Quick Dialogs | 原生文件/颜色/字体/消息对话框 | implemented | `lnv_platform_show_file_dialog`, `LNV_WIDGET_DIALOG` | 原生文件框已接入；颜色/字体选择器 1.0 见 `T5-PAR-08` |
| Qt Quick Layouts | 流式、网格、栈与锚定布局 | implemented | `LNV_WIDGET_ROW`, `LNV_WIDGET_COLUMN`, `LNV_WIDGET_GRID`, `LNV_WIDGET_STACK`, `LNV_WIDGET_DOCK` | `ScrollView` 里的吸顶是 `sticky`、`stickyOffset`（`RFC-0050`） |
| Qt Quick Test | 声明式 UI 自动化测试框架 | implemented | `lnv_ui_semantic_action_ex`, `lnv_layout_apply_patch` | 以 C 单元测试、语义树驱动与五后端 Golden 替代 |
| Qt Test | 单元测试与基准测试框架 | implemented | `LnvTrackingAllocator`, `LnvDiagCounter` | 仓库自建单测、ASan/UBSan/TSan 与基准工具链 |
| Qt Widgets | 经典桌面重型控件与工作台体系（主窗口、表格、树、属性面板、停靠等） | implemented | `LNV_WIDGET_TABLE_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_PROPERTY_GRID`, `LNV_WIDGET_DOCK_SPACE` | 菜单栏/工具栏/状态栏/命令面板等细项见 §4 |

---

## 2. Qt Core 关键类下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QObject` / 信号槽 / 属性 | 对象标识、事件监听、属性读写与绑定 | implemented | `LnvNode`, `lnv_node_on`, `lnv_node_set`, `lnv_node_bind` | 基于生成式句柄与显式订阅令牌，避免隐式反射开销 |
| `QAbstractItemModel` / `QSortFilterProxyModel` | 列表、树与表格模型及排序代理 | implemented | `LnvListModel`, `LnvTreeModel`, `LnvTableSortCmpFn` | 表格后台排序已实现；通用过滤代理可按需在应用层组合 |
| `QVector` / `QHash` / `QQueue` | 通用动态数组、哈希表与无锁队列 | implemented | `LnvVec`, `LnvHashMapU64`, `LnvSpscRing`, `LnvMpmcQueue` | 显式分配器与溢出检查 |
| `QString` / `QStringBuilder` / `QByteArray` | UTF-8 字符串视图、可变缓冲与驻留表 | implemented | `LnvStr`, `LnvStrBuf`, `LnvStrIntern` | 统一 UTF-8，无 UTF-16 隐式转换 |
| `QThread` / `QMutex` / `QWaitCondition` / `QThreadPool` | 线程、锁、条件变量、信号量与任务池 | implemented | `LnvThread`, `LnvMutex`, `LnvCondVar`, `LnvSemaphore`, `LnvJobPool` | 另有 `LnvAtomicU32` / `LnvAtomicU64`；优先级抢占与异步 I/O（`T5-REF-02`）不进 1.0 |
| `QFile` / `QDir` / `QResource` | 文件读写、内存映射与只读资源包 | implemented | `LnvFileSystem`, `lnv_dir_file_system_create`, `LnvPak`, `lnv_fs_view_open` | 目录枚举和元信息见下一行。新建文件夹、改名、删除、复制、删除整个文件夹已实现（`lnv_fs_make_dir`、`lnv_fs_rename`、`lnv_fs_remove`、`lnv_fs_copy_file`、`lnv_fs_remove_tree`，`RFC-0039` §4.5–§4.7）。Windows 上不限 260 个字符 |
| `QSaveFile` / `QStorageInfo` | 不会弄坏原文件的保存；磁盘空间 | implemented | `lnv_fs_write_all`、`lnv_fs_disk_space` | 一次给出全部内容；边写边存的大文件归 `T5-REF-02`，不进 1.0。磁盘的名称、文件系统类型、有哪些卷不提供 |
| `QDirIterator` / `QFileInfo` / `QFileSystemWatcher` | 目录枚举、元信息查询与文件变化监听 | implemented | `lnv_dir_open`、`lnv_fs_stat`、`LnvFsWatch` | 种类、大小、修改时间、隐藏、只读、链接、是否同一文件；递归和过滤由应用在循环里做（`RFC-0039` §4.4、§11）。路径的各部分、拼接、化简和相对路径已实现（`lnv_file_path_*`，对应 `QFileInfo::fileName`、`suffix`、`QDir::filePath`、`cleanPath`、`relativeFilePath`、`toNativeSeparators`）；文件监听已实现（`LnvFsWatch`，`RFC-0035`） |
| `QStandardPaths` / `QFile::moveToTrash` | 常用文件夹与回收站 | implemented | `lnv_folder_path`, `lnv_move_to_trash` | 12 个文件夹，返回一个路径，不列出全部候选；移到回收站不返回新位置；Flatpak、Snap 里返回不支持（`KI-2056`）；未在 macOS、iOS 上测试 |
| `QCollator` | 按语言排序与自然数字排序 | implemented | `lnv_collator_compare`、`lnv_collator_sort`、`lnv_str_cmp_natural` | 用系统的排序函数，数字默认按大小；给次序和名次，不公开排序键；没有“忽略大小写”“忽略标点”（那是查找用的）。Linux 上没有装的语言按码位和数字排；未在 macOS、iOS、Android 上测试（`RFC-0042` §7） |
| `QSettings` | 分层持久化应用配置 | implemented | `lnv_settings_create`, `LnvSettings` | 三层设置、原子写入（`T5-WB-05`，`RFC-0028`） |
| `QRegularExpression` | 正则表达式匹配与替换 | planned | `T5-PAR-02` | 1.0 之后，可选 `Ext::Regex`（默认关）：线性时间引擎防灾难性回溯，先写 ADR 比较自研与现成库；`CodeEditor` 正则查找仍按 `RFC-0023` Rev6 放 1.x |
| `QJsonDocument` / `QJsonObject` | 公共 JSON 解析与序列化 API | implemented | `lnv_json_parse`, `lnv_json_find`, `LnvJsonWriter` | 读成只读的树（行列号、注释与结尾逗号可选、64 位整数不丢位），流式写出；没有可以就地修改的树，改文件用 `lnv_json_write_value` 边抄边改（`RFC-0039` §3） |
| `QCborValue` / `QXmlStreamReader` | CBOR 与流式 XML 解析 | n/a | — | 1.0 使用 `.lnvlb` 与 JSON，非必要不引入额外序列化格式（`Ext::Svg` 自带内部 XML 解析或 Expat） |
| `QUrl` / `QUrlQuery` | URL 解析、相对地址、编码与本地路径互转 | implemented | `lnv_url_parse`, `lnv_url_resolve`, `lnv_url_next_param`, `lnv_url_to_file_path` | RFC 3986，结果是指向原文的片段。不做 Punycode：非 ASCII 主机名原样保留并置标志；没有能逐项修改的 URL 对象，`RFC-0039` §6 |
| `QMimeDatabase` / `QMimeType` | 文件类型识别 | implemented | `lnv_mime_from_name`, `lnv_mime_from_data`, `lnv_mime_detect` | 自带 76 个扩展名和文件头，结果不随机器而变；不读系统登记，没有给人看的类型名称和图标名，`RFC-0039` §7 |
| `QTimer` / `QElapsedTimer` | 单调时钟、帧定时与延迟回调 | implemented | `lnv_time_now_ns`, `LnvClockMap`, `LnvAnimDriver` | 支持 `next_deadline_ns` 驱动休眠 |
| `QLocale` / `QTranslator` | 首选语言列表、文字方向与国际化查表 | implemented | `lnv_locale_text_direction`, `LnvLayoutResolveHooks`, `lnv_layout_instance_retranslate` | 运行时切换语言见 `RFC-0038` §3；多平台首选语言 BCP-47 正在 `T7-AND-01` / `KI-297` 收口 |
| `QUndoStack` / `QUndoCommand` | 文档级撤销/重做与命令合并 | implemented | `LnvUndoStack`, `lnv_undo_stack_push`, `lnv_undo_stack_undo` | `core/undo.h` 已落地，支持分组原子回滚 |
| `QLoggingCategory` / 诊断计数器 | 分级日志、环形缓冲与性能计数器 | implemented | `LnvLogSink`, `LnvLogRing`, `LnvDiagCounter` | 无锁环形日志与快照导出 |
| `QPluginLoader` / `QProcess` | 动态插件加载与外部子进程启动 | planned | `T5-REF-03`, `T5-REF-04` | 不进 1.0，有项目需要时再做（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`；`T5-REF-04` 见 `docs/decisions/2026-12-23-base-only-scope.md`） |

---

## 3. Qt GUI 关键类下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QGuiApplication` / `QScreen` / `QWindow` | 应用循环、多屏信息、混合 DPI 与多窗口 | implemented | `LnvApp`, `LnvPlatform`, `LnvDisplayInfoEx`, `LnvPlatformWindow` | 含浮窗与多视口路由 |
| `QPlatformIntegration`（移动端） | Android `GameActivity` 与 iOS `UIKit` 平台后端 | planned | `T7-AND-01`, `T7-IOS-01` | Android 骨架/IME/字体已合入主线，其余审定与 iOS 开发中 |
| `QClipboard` / `QMimeData` / `QDrag` | 多格式剪贴板、图片剪贴板与拖到别的程序 | implemented | `lnv_platform_clipboard_set_data`, `lnv_platform_clipboard_set_image_rgba8`, `lnv_platform_clipboard_set_offer`, `lnv_platform_clipboard_read_async`, `LnvDragDesc` | 覆盖 Win32 / macOS / Linux；窗口内的控件级拖放（`QDrag`、`dropEvent`、QML `DropArea`）：`lnv_ui_start_drag`、`dropTypes`、`onDrop`，Windows、macOS、Linux X11 与 Linux Wayland 也收别的程序拖来的；粘贴时才生成（`QMimeData::retrieveData`）和不等待地读支持 Windows、Linux X11（含 `INCR` 与 `SAVE_TARGETS`）、Linux Wayland（非阻塞管道，`flush` 返回 `LNV_ERR_UNSUPPORTED`）及 iOS 异步读，macOS 当场生成；控件拖到自己的别的窗口和别的程序（`QDrag::exec`）支持 Windows、macOS、Linux X11 与 Linux Wayland，其他系统上留在窗口里，见 `T5-REF-01`（`RFC-0040`） |
| `QInputMethod` | 跨窗 IME 组合、候选框定位与退格语义 | implemented | `LnvTextInputConfig`, `LnvTextEditingEventData`, `lnv_platform_window_set_text_input` | 含快速切窗 A→B→A 归属保护 |
| `QAccessible` | 跨平台屏幕阅读器与语义树 | planned | `T7-A11Y-01` | Windows UIA 已落地（`lnv_a11y_win32_create`）；macOS/iOS/Android 待 `T7-A11Y-01` |
| `QStyleHints` | 深浅色、高对比度、减少动画与强调色 | implemented | `LnvSystemPrefs`, `LNV_SYS_PREF_REDUCED_MOTION_KNOWN` | 缺少减少透明效果位（见 `T6-PAR-04` / `RFC-0029`） |
| `QPainter` | 2D 填色、描边、渐变、圆角、阴影、裁剪与图层 | implemented | `LnvCanvas`, `lnv_canvas_fill_rounded_rect`, `lnv_canvas_draw_box_shadow`, `lnv_canvas_push_layer` | 特效/混合/模糊见 §5 |
| `QPainterPath` / `QPainterPathStroker` | 矢量路径数据、布尔运算、偏移与描边转轮廓 | implemented | `lnv_path_boolean`, `lnv_path_offset`, `lnv_path_stroke_to_outline` | `T6-FX-02`（`RFC-0029` §2.3），自己写的 |
| `QBrush`（纹理图案填充） | 将图像作为平铺与可变换填充画刷 | implemented | `lnv_canvas_fill_shape`、`LnvCanvasPaint`（`LNV_PAINT_PATTERN`、`transform`、`tile_x`/`tile_y`）、`lnv_canvas_draw_mesh_gradient` | 另有菱形渐变、网格渐变和抖动；没有 mipmap，缩小一半以上会有锯齿 |
| `QPen`（虚线 / 修剪 / 四边独立） | 虚线偏移、路径修剪与梯度描边 | implemented | `lnv_canvas_stroke_shape`、`LnvCanvasStroke`、`lnv_canvas_draw_border` | 圆弧、直线、折线和路径只能居中描边，内外侧先用 `lnv_path_stroke_to_outline`；没有箭头等端点装饰；控件还没有四边边框的属性 |
| `QColorSpace` / 感知色彩空间 | ICC 色彩管理、Display P3/Rec.2020、Oklab/OKLCH 与 HDR | implemented | `lnv_image_color_info`, `lnv_window_color_auto` | Oklab/OKLCH 是 `T6-FX-01`；ICC（矩阵和灰度的）、Display P3、HDR 是 `RFC-0055`（`T6-REF-01`），Windows 的窗口已做，Metal/Android/Wayland 的窗口归大段二；查找表的 ICC 不做，CMYK 软打样 1.x |
| `QImage` / `QImageReader`（静态） | PNG/JPEG 头探测、解码与预乘转换 | implemented | `LnvImage`, `lnv_image_info`, `lnv_image_decode`, `lnv_image_premultiply_rgba8` | APNG 仅解首帧；WebP/TIFF/BMP/ICO/TGA 与动图见 `T6-PAR-06` |
| `QMovie`（GIF / APNG / 动画 WebP） | 多帧动图增量解码与播放 | implemented | `lnv_image_animation_create` | GIF、APNG、WebP，控件 `AnimatedImage`（`T6-FX-11`，`RFC-0049`）；用到才链接 |
| `QFont` / `QFontDatabase` / `QTextLayout` | 系统字体匹配、回退、HarfBuzz 排版、双向文本与装饰 | implemented | `LnvTextEngine`, `LnvFontCollection`, `LnvTextLayout`, `lnv_text_glyph_outline`, `LNV_PROP_LETTER_SPACING`, `LNV_PROP_FONT_FEATURES`, `LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE`, `LNV_TEXT_ALIGN_JUSTIFY`, `LNV_TEXT_DECORATION_WAVY`, `lnv_canvas_draw_text_decorations`, `lnv_ui_text_copy_selection` | 控件的字距、OpenType 特性和自动缩字号见 `RFC-0038`；开头/中间省略、两端对齐、上划线与波浪/虚线/双线装饰及 `Text`/`RichText` 选中复制已实现（`T5-REF-12`、`RFC-0045`，`implemented (untested on macOS, Android, iOS)`）；描边字、渐变字与逐字形动画（`T6-FX-07` 其余部分）尚未实现 |
| `QTextDocument`（富文本编辑） | 可编辑富文本段落、分页排版与格式模型 | planned | `T5-PAR-05`, `T5-REF-10` | 1.0 之后，可选 `Ext::Document`（默认关）：可编辑的段落与格式；分页排版（`T5-REF-10`）等有项目需要时再做；需 RFC |
| `QRhi` / 后端抽象 | D3D11/D3D12/Vulkan/Metal/GLES3 统一渲染接口 | implemented | `LnvGpuDevice`, `LnvGpuCommandBuffer`, `LnvGpuPipeline`, `LnvGpuComputePipeline` | GLES3 嵌入接口 `gpu_gles3.h` 已合入；`examples/embed-gles3` 待 `T7-GPU-01` |
| `QSystemTrayIcon` | 系统托盘图标与通知菜单 | implemented | `LnvPlatformTray`, `LnvTrayEventData` | 桌面三平台接口已具；点击事件等 SDL 3.6.0，见 `RFC-0042` §4。全局热键 Qt 没有，我们有 `lnv_platform_hotkeys_set`（Wayland 还没有做） |
| `QTouchEvent` / `QGesture` / `QScroller` | 多点触控，捏合、旋转、轻扫手势，触摸滚动与惯性 | implemented | `LNV_UI_EVENT_PINCH`, `LNV_UI_EVENT_ROTATE`, `LNV_UI_EVENT_SWIPE`, `LnvPinchEventArgs` | 滚动控件不用写代码（`T7-TOUCH-01`，`RFC-0025` §8）；没有在真机上试过。桌面触控板只有捏合，在 macOS、Wayland、X11 上，Windows 没有；没有 `QTapAndHoldGesture` 那样可调的时长，也不能注册自己的手势识别器 |
| `QPrinter` / `QPdfWriter` | 系统打印对话框、分页打印与矢量 PDF 输出 | planned | `T5-PAR-06` | 1.0 之后：系统打印对话框/分页放 `Platform`；矢量 PDF 写出（Tagged PDF / PDF/UA，`hb-subset`）放可选 `Ext::Pdf`（候选 `libHaru` Zlib，写 ADR）；SVG 导出放 1.x |

---

## 4. Qt Widgets 与工作台控件下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| `QWidget` / `QFrame` / `QLabel` | 节点基类、容器面板、静态文字与图标 | implemented | `LNV_WIDGET_NODE`, `LNV_WIDGET_PANEL`, `LNV_WIDGET_TEXT`, `LNV_WIDGET_ICON`, `LNV_WIDGET_IMAGE` | 全部带语义角色与属性绑定；`Text` 支持开头/中间省略、两端对齐、装饰线与 `selectable` 选中复制（`RFC-0045`，`untested on macOS, Android, iOS`） |
| `QPushButton` / `QCheckBox` / `QRadioButton` / `QSwitch` | 按钮、复选、单选与拨动开关 | implemented | `LNV_WIDGET_BUTTON`, `LNV_WIDGET_CHECK_BOX`, `LNV_WIDGET_RADIO_BUTTON`, `LNV_WIDGET_SWITCH` | 含键盘/指针/命令关联 |
| `QLineEdit` / `QTextEdit` / `QPlainTextEdit` | 单行输入与多行文本编辑（支持撤销与换行） | implemented | `LNV_WIDGET_TEXT_FIELD`, `LNV_WIDGET_TEXT_AREA` | 代码高亮和行号槽由软件自己写 |
| `QComboBox` / `QSpinBox` / `QSlider` / `QProgressBar` | 下拉选择、数字步进框、滑块与进度条 | implemented | `LNV_WIDGET_COMBO_BOX`, `LNV_WIDGET_SPIN_BOX`, `LNV_WIDGET_SLIDER`, `LNV_WIDGET_PROGRESS_BAR` | `ComboBox` 支持筛选与编辑 |
| `QTextBrowser` | 只读富文本展示与链接点击 | implemented | `LNV_WIDGET_RICH_TEXT`, `lnv_rich_text_set_link_callback` | 链接暴露 `LNV_ROLE_LINK` 虚拟子项 |
| `QListView` / `QTreeView` / `QTableView` | 虚拟化列表、十万节点树与百万行表格 | implemented | `LNV_WIDGET_LIST_VIEW`, `LNV_WIDGET_TREE_VIEW`, `LNV_WIDGET_TABLE_VIEW` | 支持异步排序与多选；列表、表格和树可以拖动、按 Alt+方向键换位置（`canReorder`，RFC-0040 §5），树里还能放进一项 |
| `QAbstractScrollArea` | 自己画内容的滚动控件的基类 | implemented | `lnv_ui_register_widget_scroll_area`, `lnv_scroll_area_set_content`, `lnv_scroll_area_reveal`, `lnv_scroll_area_follow_pointer`, `lnv_scroll_area_reveal_row`, `lnv_scroll_row_at` | 位置是 `double`（Qt 的滚动条是 `int`，约 21 亿封顶）；带平滑滚动、触摸惯性和回弹、读屏（`T5-UI-11`，`RFC-0043`）；内容是等高的行时，哪几行看得见、换字号不跳走、读屏的行都由核心做（`T5-UI-14`） |
| `QGlyphRun`、`QStaticText`，自己画终端和代码 | 等宽字体按格子画，每段自己的颜色和粗斜体，中文占两格，字体里没有的字由后备字体画；没有连字 | implemented | `lnv_glyph_grid_draw`, `lnv_text_cell_width`, `lnv_widget_make_text` | Qt 没有现成的格子，应用自己缓存字形；没有调用就不进程序（`T5-UI-14`，`RFC-0043` §17.6） |
| `QWidget` 的派生类：`updateGeometry`、`QBasicTimer`、`QPalette`、`QFontMetrics`、`QAccessibleEvent` | 应用自己写的控件要用的东西：重新布局、定时器、主题颜色、字体、读屏通知 | implemented | `lnv_node_invalidate_layout`, `lnv_widget_set_timer`, `lnv_node_theme_token`, `lnv_node_text_style`, `lnv_node_semantics_changed`, `LNV_PROP_ACCESSIBLE_HIDDEN` | 类自己带的默认样式规则（`default_rules`）跟着主题、深浅色和高对比度变（`T5-UI-11`，`RFC-0043`） |
| `qmlRegisterType`、`*.qmltypes`、`qmllint` | 声明式布局里用应用自己写的控件，工具也认识它们 | implemented | `lnv_layout_schema_create`, `lnv_layout_schema_write_json`, `LnvLayoutLoadDesc` | 登记一次 C 类就够，导出的文件给 `layoutc`、`lnvl-ls` 的 `--widgets`（`T5-UI-12`，`RFC-0043` §9） |
| “Custom Widgets” 教程、`QtTest`（`QTest::mouseClick`、`QWidget::grab`） | 照着写出一个完整控件的指南，没有窗口也能测试 | implemented | `lnv_ui_register_widget`, `lnv_ui_push_event` | `docs/guides/07-custom-widgets.md`、`examples/custom-widget/`、`examples/widget-test-host/`；宿主是两个文件，拷进应用用，不在库里；用软件渲染，查泄漏，比较两张图，打印读屏软件看到的树（`T5-UI-13`，`RFC-0043` §12） |
| `QPropertyBrowser`（属性编辑面板） | 分类折叠属性表与内联编辑器 | implemented | `LNV_WIDGET_PROPERTY_GRID`, `LnvPropertySource` | 含悬停全文与描述区 |
| `QScrollArea` / `QSplitter` / `QTabWidget` | 滚动容器、分隔视图与选项卡 | implemented | `LNV_WIDGET_SCROLL_VIEW`, `LNV_WIDGET_SPLIT_VIEW`, `LNV_WIDGET_TAB_VIEW` | 标签可以拖动、按 Alt+方向键换位置（`canReorder`，`QTabBar::movable`，RFC-0040 §5）；支持未保存圆点（`TabView.dirty`）、固定分组与禁关闭（`TabView.pinned`）及共用 MRU `Ctrl+Tab` 切换弹层（`tabSwitchMode`，`T5-WB-06`，RFC-0028 §8；未在 macOS/Android/iOS 测试） |
| `QDockWidget` / 停靠布局系统 | 多面板停靠、拆分、浮动窗与布局 JSON 持久化 | implemented | `LNV_WIDGET_DOCK_SPACE`, `lnv_dock_space_float_panel`, `lnv_dock_space_save_layout`, `lnv_dock_space_set_panel_pinned`, `lnv_dock_space_set_panel_dirty`, `lnv_dock_space_set_panel_title`, `lnv_dock_space_panel_title`, `lnv_dock_space_set_panel_icon` | 支持跨屏 DPI、原子回滚、面板固定/未保存标记、运行时标题与图标更新（`RFC-0028` §8.5，`untested on macOS, Android, iOS`）、布局 JSON `"pinned"` 持久化与默认 MRU `Ctrl+Tab` 跨浮窗切换（`T5-WB-06`） |
| `QDialog` / `QMenu` / `QToolTip` / Toast | 模态对话框、弹出/右键菜单、提示与轻通知 | implemented | `LNV_WIDGET_DIALOG`, `LNV_WIDGET_MENU`, `LNV_WIDGET_MENU_ITEM`, `LNV_WIDGET_TOOLTIP`, `LNV_WIDGET_TOAST` | — |
| `QMenuBar` / `QToolBar` / `QStatusBar` / `QAction` | 工作台菜单栏、工具栏、状态栏与统一命令源 | implemented | `LNV_WIDGET_MENU_BAR`, `LNV_WIDGET_TOOL_BAR`, `LNV_WIDGET_STATUS_BAR`, `LnvMenuModel`, `lnv_menu_model_item_default`, `lnv_tool_bar_item_desc_default`, `lnv_status_section_desc_default` | `RFC-0028` 已实现（`T5-WB-01`–`03` 及 §8.5 默认值助手）；macOS 自动桥接 `NSMenu`（§8.5 助手与读屏软件 `untested on macOS, Android, iOS`） |
| `QShortcut` / 命令面板 | 可配置多键位、两段连按与模糊命令面板 | implemented | `lnv_command_palette_open` | 两段连按的键位和 `CommandPalette`（`T5-WB-01`、`T5-WB-04`，`RFC-0028`） |
| `QCalendarWidget` / `QDateTimeEdit` | 日历与日期时间选择器 | implemented | `LNV_WIDGET_CALENDAR`, `LNV_WIDGET_DATE_TIME_PICKER`, `lnv_app_set_date_language`, `lnv_date_time_format` | 自己的控件，不用系统对话框（`RFC-0041`）；按语言的写法；只有公历，没有时区。未在 macOS、iOS 上测试 |
| `QColorDialog` / `QFontDialog` / `QFontComboBox` | 可视化颜色与字体选择 | implemented | `LNV_WIDGET_COLOR_PICKER`, `LNV_WIDGET_COLOR_WELL`, `LNV_WIDGET_FONT_PICKER`, `lnv_font_family_list_create` | 自己的控件，不用系统对话框（`RFC-0041`）：放进自己的 `Dialog` 就是对话框；屏幕取色和 CMYK 没有；`FontPicker` 只选字族，字号和粗细用别的控件。未在 macOS、iOS 上测试 |
| `QWizard` / `QMdiArea` | 多步向导与传统文档内多子窗 | n/a | — | 现代工作台采用 `DockSpace` + `TabView`，不引入 MDI 子窗套娃 |
| 专业扩展控件（`CodeEditor` / `Terminal` / `TimelineView` / `Waveform` / `Hex` / `Disasm` / `NodeEditor`） | 超越 Qt 内置的专业开发者/逆向控件 | planned | `T5-EXT-01`, `T5-EXT-02` | 不进 1.0，由软件用 `RFC-0043` 自己写（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`） |

---

## 5. Qt Quick Effects、Graphical Effects 与动效下钻

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| 基础补间、弹簧与时间轴编排 | 缓动、阻尼弹簧、关键帧与串并行时间轴 | implemented | `LnvEasing`, `LnvSpringParams`, `LnvTimeline`, `LnvStoryboard` | 含 `steps` 缓动与 `retarget` |
| `MultiEffect`（图层模糊/阴影/发光/颜色矩阵/蒙版） | 高斯/Kawase 模糊、内外阴影、发光、4×5 矩阵、亮度蒙版与色调 | implemented | `lnv_effect_luminance_to_alpha`, `lnv_effect_bevel` | `T6-FX-03`、`T6-FX-10a`：`LnvCanvasLayer::filters`；控件上是 `Node.filter`、`Control.boxShadow`，可以动画；大范围辉光是 `LNV_FILTER_BLOOM`（`T6-FX-04a`）；亮度蒙版见指南 02 §2.7 |
| 背景滤镜与玻璃材质 | 延迟切分背景模糊、毛玻璃、液态玻璃与原生窗口材质 | implemented | `lnv_canvas_draw_backdrop`, `lnv_canvas_draw_glass`, `lnv_glass_view_set_glass` | `T6-FX-05`、`T6-FX-10a`、`RFC-0054`；控件上是 `Control.backdropFilter` 和 `GlassView`；原生窗口材质只有 Windows（`T6-FX-09`） |
| `Bloom` / 辉光与内置效果库 | 选择性/阈值辉光、暗角、色差、像素化、波浪、故障风、扫描线等 | implemented | `lnv_effect_vignette`, `lnv_effect_glitch`, `lnv_effect_pixelate` | 二十种内置效果和自己写的滤镜（`RFC-0052`，`T6-FX-04b`） |
| `Blend` / 完整混合模式与 Porter-Duff | 全部 W3C/Photoshop 混合与合成模式 | implemented | `lnv_canvas_push_blend_layer`（36 种） | 只在图层上，控件没有混合属性；没有 Photoshop 的 `Dissolve` |
| `Qt Quick Particles` | 2D UI 粒子发射、力场、图片/文字 alpha 发射与精灵动画 | implemented | `lnv_particles_create` | `RFC-0051`，控件 `ParticleView`；不登记不链接 |
| `PathAnimation` / `SmoothedAnimation` / `Animator` | 沿路径运动、限速追踪、FLIP、退场保留、共享元素与渲染线程动画 | implemented | `lnv_ui_enable_motion`, `lnv_node_set_machine`, `lnv_path_measure_sample` | 入场、退场保留、弹簧移动、共享元素（`RFC-0046`）、行动画（`RFC-0047`）、吸顶（`RFC-0050`）、状态机里跟着输入走和接住速度的弹簧（`RFC-0058`）；沿路径运动没有单独的属性，按弧长取点再写 `translateX`、`translateY`；渲染线程动画量过，1.0 不做（`RFC-0057`） |
| `Qt Quick Effect Maker` | 可视化节点图效果编辑器工具 | n/a | — | 推迟至 1.x（`RFC-0029` OQ-6 #48 定案，Studio 可选工具 `T6-PAR-07`） |

---

## 6. Qt Add-Ons 全模块对照

| Qt 6 模块/类 | 定位说明 | 状态 | 依据 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| Qt Active Qt | Windows ActiveX / COM 控件互操作 | n/a | — | 遗留 Windows 专有生态，非跨平台 1.0 目标 |
| Qt Bluetooth | 低功耗/经典蓝牙通信 | n/a | — | 物联网外设层，不在 UI/渲染框架职责内 |
| Qt Concurrent | 并行 `map`/`filter`/`reduce` 与线程池 | implemented | `LnvJobPool`, `lnv_job_parallel_for`, `lnv_job_group_wait` | 已由 Core 任务池覆盖 |
| Qt CoAP / MQTT / OPC UA | 物联网与工业通信协议栈 | n/a | — | 领域专属网络协议，应用层按需选库 |
| Qt Data Visualization / Qt Graphs | 2D/3D 图表与数据可视化 | planned | `T6-PAR-08` | 1.0 之后，可选 `Ext::Charts`（默认关）：2D 图表（折线/柱状/面积/散点/实时滚动曲线）；3D 图表放 1.x；需 RFC |
| Qt GRPC / Qt Protobuf | RPC 与 Protocol Buffers 序列化 | n/a | — | 分布式服务通信协议，不属 UI 框架 |
| Qt Help | QCH 离线帮助浏览器与索引 | n/a | — | 应用层文档工具，可用 `RichText` / `Markdown` 视图构建 |
| Qt HTTP Server | 嵌入式 HTTP 服务端 | n/a | — | 服务端组件，非客户端框架目标 |
| Qt Image Formats | 扩展静态图格式（WebP/TIFF/BMP/ICO/TGA/HEIF/AVIF） | planned | `T6-PAR-06` | 1.0：WebP 解码；TIFF/BMP/ICO/TGA 可选；HEIF/AVIF 优先走系统解码器（WIC/ImageIO/Android），不内置大依赖 |
| Qt Lottie Animation | Bodymovin/Lottie 矢量动画播放 | planned | `T6-PAR-09` | `RFC-0029` 已 Accepted（§9.4，1.0 之后，可选 `Ext::Lottie`，默认关） |
| Qt Multimedia | 音视频播放、解码、混音、DSP、字幕与设备枚举 | implemented | `LnvAudioEngine`, `LnvAudioDsp`, `LnvMediaPlayer`, `LNV_WIDGET_VIDEO_VIEW` | 含 `EQ`/限幅器/波形；采集录屏归 `Ext::Capture` |
| Qt Multimedia（摄像头采集/录制） | `QCamera` / `QMediaCaptureSession` 音视频录制与录屏 | planned | `T7-PAR-02` | 不进 1.0，有项目需要时再做；可选 `Ext::Capture`：摄像头/麦克风与录屏（WGC/ScreenCaptureKit/PipeWire portal）；需 RFC |
| Qt Network Auth | OAuth2 鉴权客户端 | n/a | — | 应用层认证流程，不内置网络栈 |
| Qt PDF | PDF 文档解析与页面渲染 | planned | `T5-PAR-09` | 不进 1.0，有项目需要时再做；可选 `Ext::PdfView`：先写 ADR 对比 PDFium（BSD-3，体积大）与系统渲染器（Windows.Data.Pdf/PDFKit/Android PdfRenderer），并说明 Linux 兜底 |
| Qt Positioning | GPS 与地理定位 | n/a | — | 移动设备定位服务，按需由应用/插件接平台 API |
| Qt Sensors | 加速度计/陀螺仪等传感器 | planned | `T7-PAR-03` | 不进 1.0，有项目需要时再做；移动端加速度计、陀螺仪（供视差与全息效果使用）；需 RFC |
| Qt Quick 3D | PBR 材质、阴影、IBL、蒙皮、变形目标、后处理、粒子与 glTF 导入 | implemented | `LnvRender3D`, `LnvScene3D`, `lnv_model_import_gltf_memory` | 嵌进界面是 `Viewport3D`（`T6-VAL-01`） |
| Qt Remote Objects | 跨进程对象状态同步 | n/a | — | 应用架构层协议，非 UI 框架 |
| Qt Scxml / Qt State Machine | 通用层次动画状态机 | implemented | `lnv_node_set_machine` | `RFC-0058`（`T6-PAR-10`）：管动画的状态机，不是通用的层次状态图（没有子状态和并行区）；布局文件里是 `machine` |
| Qt SerialPort / Qt SerialBus | 串口与 CAN/Modbus 工业总线 | n/a | — | 嵌入式/工控通信库，非 UI 框架 |
| Qt ShaderTools | 离线/跨后端着色器编译与反射（HLSL→SPIR-V/DXIL/MSL/GLSL） | implemented | `LnvGpuShaderDesc`, `LnvRender2DShader` | 由 `tools/shaderc/shaderc.py` 承担，CI 校验生成物 |
| Qt SQL | SQLite/PostgreSQL 等数据库抽象 | n/a | — | 数据持久化层，应用层直接选用 SQLite 等轻量库 |
| Qt Svg | 静态 SVG 解析与矢量绘制 | implemented | `lnv_svg_load`, `lnv_canvas_draw_drawing` | `RFC-0056`（`T6-PAR-11`）：离线 `svgc` 或运行时的 `Ext::Svg`（默认关）；没有文字、滤镜和动画 |
| Qt Tools / LinguistTools | 元数据生成、布局编译器、API 参考与国际化工具链 | implemented | `LnvLayoutLoadDesc`, `lnv_ui_register_builtin_widgets` | 对应 `tools/metagen/`、`layoutc`、`tools/docs/` |
| Qt Virtual Keyboard | 内嵌软键盘控件（非系统 IME） | n/a | — | 桌面/移动依赖系统原生 IME，不自研内置软键盘 |
| Qt Wayland Compositor | 编写 Wayland 合成器服务端 | n/a | — | Lunivect 是客户端应用框架，非合成器 |
| Qt WebChannel | C++ 与 JS/HTML 双向桥接 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt WebEngine | 内嵌 Chromium 浏览器引擎 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt WebSockets | WebSocket 客户端与服务端 | planned | `T7-PAR-01` | 1.0 之后，可选 `Ext::Net`（客户端，默认关；与 HTTP 同一 RFC+ADR） |
| Qt WebView | 系统原生 WebView 嵌入 | n/a | — | 违反 `AGENTS.md` §2 第 11 条（禁用 Web 技术界面） |
| Qt 5 Compatibility | 迁移兼容与旧版 Graphical Effects | planned | `T6-PAR-03` | 图形效果对齐见 `RFC-0029` §3（不做 Qt 5 旧 API 兼容） |

---

## 7. 定案汇总与补齐路线（已同步至 `TASKS.md` 与 `DECISIONS.md`）

### A. 1.0 框架核心（仅放应用自己做不了的底层能力）

1. `T5-PAR-01` / `T5-REF-01`：目录枚举与文件元信息（`Core`，`RFC-0039`，已实现）、文件操作（同上）、文件监听（`Platform`，`RFC-0035`，已实现）、控件级拖放与延迟提供的剪贴板（`RFC-0040`，窗口内的拖放已实现；Windows、macOS、Linux X11 与 Linux Wayland 上的剪贴板、拖入及跨窗/拖到别的程序均已实现）。
2. `T5-PAR-03`：公开 JSON 读写 API（`RFC-0039`，已实现）。
3. `T5-PAR-04`：URL 解析（RFC 3986）与 MIME 类型识别（`RFC-0039`）。
4. `T5-REF-07`、`T5-PAR-10`（`RFC-0042`）：全局热键（Windows、X11、macOS 已实现；Wayland 不进 1.0）、托盘点击事件（不进 1.0）、按语言排序（已实现）。
5. `T6-REF-01` / `T6-RFC-04`：色彩管理 1.0（`RFC-0055`；Windows 已实现，其余系统的窗口归大段二）。
6. `T6-PAR-01`–`T6-PAR-06`、`T6-PAR-10`：已实现（`implemented (untested on macOS, Android, iOS)`），窗口材质在 macOS、Linux 上除外。
7. `T6-REF-02`：`Render2D`/`Render3D` **内部** Render Graph（不对外公开 API）。
8. `T5-PAR-07`、`T5-PAR-08`：日期和时间、颜色与字体的选择（`RFC-0041`，自己的控件，已实现）。
9. `T5-REF-12`、`T5-REF-13`：开头/中间省略、两端对齐、装饰线扩展与可选择 `Text`（`T5-REF-12`，`RFC-0045`，`implemented (untested on macOS, Android, iOS)`）；Wayland `wp_fractional_scale_v1` & COLRv1 & GLES3 `EXT_clip_control` 核查（`T5-REF-13`）。NFC/NFD 规范化和 Apple Audio Workgroup（`T5-REF-14`）不进 1.0。

### B. 1.0 可选 `Ext` 模块（默认关闭，关掉不进二进制）

1. `Ext::Svg`（`T6-PAR-11`，独立 RFC + XML 解析 ADR）

### C. 不进 1.0（1.x 或应用层）

- **只有少数软件用到，或本来就是应用自己的事，有项目需要时再做**（负责人 2026-12-23 决定，`docs/decisions/2026-12-23-base-only-scope.md`）：PDF 阅读 `T5-PAR-09`、摄像头与录屏 `T7-PAR-02`、传感器 `T7-PAR-03`、插件接口与脚本 `T5-REF-04`、MIDI `T7-REF-02`、进程与外壳信息 `T5-REF-08`、音频插件宿主 `T5-REF-09`、文档分页排版 `T5-REF-10`。
- **1.0 之后再做的可选模块**（负责人 2026-12-25 决定，`docs/decisions/2026-12-25-optional-modules-after-1.0.md`）：正则 `T5-PAR-02`（ADR）、可编辑富文本 `T5-PAR-05`（RFC）、打印和写出 PDF `T5-PAR-06`（RFC/ADR）、图表 `T6-PAR-08`（RFC）、Lottie `T6-PAR-09`（`RFC-0029`）、网络 `T7-PAR-01`（RFC + ADR）。
- **该由软件自己做，或有项目需要时再做**（负责人 2026-12-26 决定，`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）：专业控件 `T5-EXT-01`、`T5-EXT-02`、二进制查看器 `T5-VAL-01`、辅助进程和动态库 `T5-REF-03`、优先级作业系统和异步文件读写 `T5-REF-02`、安全解压 `T5-REF-11`、外部音频引擎验证 `T5-OPUS-U`、专业手写笔 `T7-REF-01`、超大画布 `T6-REF-03`。
- **1.x**：Rive、任意 SVG 路径变形、可视化效果编辑器（`T6-PAR-07`）、CMYK 软打样、SVG 导出、OSC 与非手柄 HID、LV2、各系统沙箱、公开 Render Graph API 与异步计算、WAMR 脚本宿主、3D 图表、数学公式排版、向资源管理器提供我方扩展、`CodeEditor` 正则查找、LCD 亚像素抗锯齿。
- **不纳入/应用层**：CRDT/协同编辑（`T5-REF-06`）、CoW 增量文档树与 WAL 恢复（`T5-REF-05`）。
