# 3. UI 控件、主题与无障碍

`Lunivect::UI` 是基于 C17 的保留模式 UI 引擎：节点树使用生成式句柄（`LnvNode`），属性按 8 层来源求值，布局采用两遍 `measure` / `arrange`，并内置三套主题与 29 种内置控件（布局、基础、扩展三组）。

完整接口见 [UI API 参考](../api/reference/ui.md) 与 [控件参考目录](../api/widgets/README.md)；完整示例见 [`examples/hello-ui/main.c`](../../examples/hello-ui/main.c) 与 [`apps/gallery/`](../../apps/gallery/)。

## 3.1 初始化 UI 与注册内置控件

在 `Lunivect::App` 中，设置 `wd.ui = true` 即可自动为窗口创建 `LnvUi *`（通过 `lnv_window_ui(win)` 获取）；嵌入式场景则手动调用 `lnv_ui_create`。

```c
LnvUi *ui = lnv_window_ui(win);
LnvResult r = lnv_ui_register_builtin_widgets(
    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
if (r != LNV_OK) { /* handle error */ }
```

三个位掩码覆盖 29 种内置控件（以 `lnv_ui_register_builtin_widgets` 的实现为准）：
- **布局类（`LNV_WIDGETS_LAYOUT`，7 种）**：`Row`、`Column`、`Grid`、`Stack`、`Absolute`、`Dock`、`ScrollView`
- **基础类（`LNV_WIDGETS_BASIC`，14 种）**：`Panel`、`Window`、`Text`、`Icon`、`Button`、`Image`、`Canvas`、`CheckBox`、`RadioButton`、`Switch`、`ProgressBar`、`Slider`、`Tooltip`、`TextField`
- **扩展类（`LNV_WIDGETS_EXTENDED`，8 种）**：`ListView`、`SplitView`、`Menu`、`MenuItem`、`MenuSeparator`、`Dialog`、`TabView`、`VideoView`

## 3.2 主题、密度与样式类

内置三套主题（`LNV_BUILTIN_THEME_LIGHT`、`LNV_BUILTIN_THEME_DARK`、`LNV_BUILTIN_THEME_HIGH_CONTRAST`）与三种密度（`COMPACT`、`REGULAR`、`COMFORTABLE`），可在根节点或任意子树动态切换：

```c
LnvBuiltinThemeOptions opts = lnv_builtin_theme_options_default();
LnvTheme *theme = NULL;
opts.density = LNV_DENSITY_REGULAR;
if (lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, &opts, &theme) == LNV_OK) {
    (void)lnv_ui_set_theme(ui, theme);
    lnv_theme_release(theme); /* ui 已持有引用 */
}
```

- 样式值通过共享解析缓存挂载到节点，悬停（hover）/ 按下（pressed）仅切换指针，稳态零堆分配；
- 附加属性（如 `LNV_PROP_GRID_ROW`、`LNV_PROP_DOCK_SIDE`）可在节点挂入父树前或挂入后任意顺序设置。

## 3.3 命令、快捷键与弹出层

- 通过 `lnv_ui_command_create` 注册命名命令与快捷键，通过 `lnv_ui_find_command(ui, "window.close", scope, &cmd)` 按作用域链查找（`Lunivect::App` 自动注册 `window.minimize` / `window.maximize` / `window.close`）；
- `Menu`、`Dialog`、`Tooltip` 均走统一的弹出层系统，自动从锚点（无锚点时从根节点）继承主题、字体与 RTL 方向。

## 3.4 大列表虚拟化（`ListView`）

对于成千上万行的数据（例如曲库或日志），通过 `LnvListModel` 回调向 `ListView` 提供行数、键、测量与绑定逻辑：
- 只实例化当前视口及缓冲区内的可见行并循环复用，支持百万行等高/变高滚动，稳态零节点泄漏；
- 封面墙、缩略图这类网格也用 `ListView`，委托和模型不变，加几个属性即可：`minTileExtent: 160` 让每行放下尽可能多的、不窄于 160 的格子，剩余宽度平分；`crossGap` 是列间距，`gap` 是行间距；`tileAspect: 1` 加 `itemExtent: 40` 表示正方形封面下面再留 40 给两行文字。`tileAspect` 和 `itemExtent` 至少给一个，位置就能直接算出来，一百万项和一千项一样快；都不给时，行高取该行最高的一项。`minTileExtent` 为 0 时是普通列表，`crossGap` 和 `tileAspect` 不起作用。左右键移动一项，上下键移动一行；改变窗口宽度时，视口开头的那一项留在原处；
- 列表上面浮着半透明的工具栏或播放栏时，用 `contentInsets` 留出它们的高度：内容仍从它们后面滚过，滚到两端时第一行和最后一行不被挡住，键盘和滚动条也避开它们。`ScrollView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea` 同样有这个属性；
- 详见 [`docs/api/widgets/ListView.md`](../api/widgets/ListView.md)。

## 3.5 注册自定义控件与 Canvas 回调

1. **自绘区域（`Canvas`）**：通过 `lnv_ui_canvas_set_draw` 绑定绘制回调；回调内**严格只读**，不得调用会修改节点树/属性的 UI API（否则返回 `LNV_ERR_PRECONDITION`）。
2. **自定义控件类（`lnv_ui_register_widget`）**：
   **请务必使用 C99 指定初始化器构造 `LnvWidgetCallbacks`**（C++17 可先零初始化再逐字段赋值），避免位置初始化器在 1.x 新增可选尾部回调时错位：

   ```c
   LnvWidgetCallbacks cbs = {
       .size = (uint32_t)sizeof(LnvWidgetCallbacks),
       .measure = my_widget_measure,
       .draw = my_widget_draw,
   };
   (void)cbs; /* 传给 LnvWidgetClassDesc::callbacks */
   ```

## 3.6 无障碍（Windows UI Automation）

在 Windows 上，`Lunivect::App` 自动将 UI 语义树桥接到 UI Automation（支持 11 项控件模式、`SplitView`/`TabView` 虚拟子节点、`ListView` 集合位置、`TextField` 文本范围与密码保护、150% DPI 屏幕坐标换算），应用只需为自定义/图标控件设置清晰的 `LNV_PROP_ACCESSIBLE_NAME`（及自定义控件类回调中的 `LnvSemanticInfo` / `LnvSemanticRole`）即可。

下一步：[4. Layout 声明式布局与工具链](04-layout-workflow.md)。
