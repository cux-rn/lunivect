# 3. UI 控件、主题与无障碍

`Lunivect::UI` 是基于 C17 的保留模式 UI 引擎：节点树使用生成式句柄（`LnvNode`），属性按 8 层来源求值，布局采用两遍 `measure` / `arrange`，并内置三套主题和分成四组登记的内置控件。

完整接口见 [UI API 参考](../api/reference/ui.md) 与 [控件参考目录](../api/widgets/README.md)；完整示例见 [`examples/hello-ui/main.c`](../../examples/hello-ui/main.c) 与 [`apps/gallery/`](../../apps/gallery/)。

## 3.1 初始化 UI 与注册内置控件

在 `Lunivect::App` 中，设置 `wd.ui = true` 即可自动为窗口创建 `LnvUi *`（通过 `lnv_window_ui(win)` 获取）；嵌入式场景则手动调用 `lnv_ui_create`。

```c
LnvUi *ui = lnv_window_ui(win);
LnvResult r = lnv_ui_register_builtin_widgets(
    ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
if (r != LNV_OK) { /* handle error */ }
```

四个位掩码，按需要写：没写的那几组不会链接进程序（发布版；组要直接写在调用里，不要从变量传进来）。想更小，就逐个写 `lnv_ui_register_widget_button(ui)` 这样的，每个控件都有一个。C 和 C++ 以外的语言没有这个宏，用 `lnv_ui_register_layout_widgets(ui)`、`lnv_ui_register_basic_widgets(ui)`、`lnv_ui_register_extended_widgets(ui)`、`lnv_ui_register_pro_widgets(ui)`，一组一个函数。
- `LNV_WIDGETS_LAYOUT`：布局，如 `Row`、`Grid`、`ScrollView`
- `LNV_WIDGETS_BASIC`：基础，如 `Text`、`Button`、`TextField`
- `LNV_WIDGETS_EXTENDED`：`ListView`、`SplitView`、`Menu`、`Dialog`、`TabView` 等
- `LNV_WIDGETS_PRO`：`TextArea`、`ComboBox`、`TreeView`、`TableView`、`DockSpace`、`ToolBar`、`MenuBar` 等，头文件是 `lunivect/ui_pro.h` 和 `lunivect/ui_workbench.h`

每一组有哪些，以及不属于任何一组、要单独登记的（`Calendar`、`ColorPicker`、`FontPicker`……），见 [控件参考目录](../api/widgets/README.md) 开头的表和 “Registered by” 一列。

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

### 阴影、滤镜与毛玻璃

三个属性，默认都是空的，不设就不花钱：

| 属性 | 用在 | 作用 |
| :--- | :--- | :--- |
| `boxShadow` | 所有控件 | 最多 8 层朝外或朝内的阴影，第一层在最上面 |
| `backdropFilter` | 所有控件 | 对控件背后已经画好的内容做滤镜，`background` 半透明地盖在上面 |
| `filter` | 所有节点 | 把整个子树先画成一张图，再做滤镜（模糊、去色、描边、投影……），`opacity` 也作用在这张图上 |

内置主题带五级阴影 `shadow.1`～`shadow.5`（卡片、悬停的卡片、菜单和提示、命令面板和 Toast、对话框）和毛玻璃配方 `material.acrylic`；高对比度主题里它们是空的。菜单、下拉列表、提示、命令面板、Toast、对话框默认就有阴影。

#### 菜单改成毛玻璃

毛玻璃要把背后再画一遍，所以默认不开。在自己的主题里覆盖两个令牌，菜单、下拉列表、提示和命令面板就都变成毛玻璃，不用逐个控件设置：

```lnvl
--! lnvl 1
{ Theme;
    name = "Glass";
    base = "dark";
    tokens = {
        ["material.popup"] = {
            { type = "blur", sigma = 20 },
            { type = "saturate", amount = 1.25 },
            { type = "noise", amount = 0.02 },
        },
        ["color.surface.menu"] = "#1E2430A0",
    };
}
```

- 背景必须半透明，否则玻璃画了也看不见。
- 用户在系统里打开“减少透明效果”时（Windows、macOS），`Lunivect::App` 会让所有 `backdropFilter` 退成不透明的底；自己管理 `LnvUi` 时调用 `lnv_ui_set_reduced_transparency`。应用一定要保留玻璃的话，建好窗口以后和收到 `LNV_EVENT_SYSTEM_PREFS_CHANGED` 时把它设回 `false`。
- 毛玻璃只看得到同一张画布上、在它之前画的内容。父节点有 `filter` 时，只看得到父节点里面的。
- `filter` 一层套一层最多 6 层，再深的不生效，内容照画，并记一次警告日志。应用自己在画布上开的图层、一层套一层的圆角裁剪也占层数。

#### 发光的文字和按钮

`filter` 里的 `bloom` 让控件发出自己颜色的光。光会伸出控件的边框，加在背后的内容上：

```lnvl
--! lnvl 1
{ Column;
    { Text;
        text = "ON AIR";
        foreground = "#FF5AAA";
        filter = { { type = "bloom", radius = 16, intensity = 2.5 } };
    };
    { ProgressBar; -- 只适合深色主题，原因见下
        value = 60;
        filter = { { type = "bloom", radius = 8, intensity = 3, tint = "#78AAFF" } };
    };
}
```

| 键 | 默认 | 作用 |
| :--- | :--- | :--- |
| `radius` | 必填 | 光大约能看到多远（DIP） |
| `intensity` | 1 | 光的多少。1 是和图像本身一样多，散开后通常很淡；明显的效果用 2～4 |
| `threshold` | 0 | 0..1，只有更亮的部分发光；0 是全部 |
| `softKnee` | 0.5 | 0..1，光在阈值附近出现得多平缓 |
| `tint` | 白色 | 乘在光的颜色上；白色表示用图像自己的颜色 |

- 光只会让东西变亮，所以在白色或很浅的背景上几乎看不见。浅色界面里想要彩色的光晕，用 `boxShadow` 或 `dropShadow` 加一个彩色。
- 控件里浅色的部分也会发光：浅色主题里，进度条的空槽、浅灰的边框会连同背景一起变白，看不清轮廓。`threshold` 只看亮度，分不出颜色，去不掉它们。浅色界面用带颜色的 `boxShadow`；一定要用 `bloom` 时，只加在有颜色的那个子节点上，不要加在整个控件上。
- 颜色矩阵、调色表、噪点要写在 `bloom` 前面，写在后面会去掉图像外面的光。
- 两个 `bloom` 之间可以过渡；从没有滤镜过渡过来时，光从 0 开始变亮。
- 要让光亮起来或熄灭，改 `intensity`。`radius` 也能连续变化，但它从 0 到 2 像素这一小段里，光就从没有变到全部。

C 里用 `lnv_filter_bloom`，画布的图层滤镜（`LnvCanvasLayer::filters`）也是它：

```c
LnvNode play = lnv_ui_find(ui, lnv_ui_root(ui), "play");
LnvFilterOp glow = lnv_filter_bloom(20.0f, 2.0f);
glow.u.bloom.threshold = 0.6f; /* 只有亮的部分发光 */
LnvValue filter = lnv_value_filters(&glow, 1u);
(void)lnv_node_animate_to(ui, play, LNV_PROP_FILTER, &filter, 200 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_EASE_OUT), NULL);
```

#### 悬停时抬起的卡片

两级阴影加一段过渡。朝外的阴影画在边框盒外面，不受自己的 `clip` 影响，但会被祖先裁掉，所以滚动区里的卡片四周要留出空隙：

```lnvl
--! lnvl 1
{ Theme;
    name = "Cards";
    base = "light";
    rules = {
        ["Panel.card"] = { boxShadow = theme "shadow.1" },
        ["Panel.card:hover"] = {
            boxShadow = theme "shadow.2",
            transition = { duration = 120, easing = "easeOut" },
        },
    };
}
```

阴影一层对一层地过渡，层数不同时多出来的那层淡入或淡出。滤镜要两边的种类和顺序相同才能过渡，否则直接换；一边是空的时候从“没有效果”开始。C 里同样可以：

```c
LnvNode card = lnv_ui_find(ui, lnv_ui_root(ui), "card");
LnvUiShadow lift = { { 0.0f, 6.0f }, 18.0f, 0.0f, { 0u, 0u, 0u, 60u }, 0u };
LnvValue v = lnv_value_shadows(&lift, 1u);
(void)lnv_node_set(ui, card, LNV_PROP_BOX_SHADOW, &v); /* 数组会被复制 */
```

## 3.3 命令、快捷键与弹出层

- 通过 `lnv_ui_command_create` 注册命名命令与快捷键，通过 `lnv_ui_find_command(ui, "window.close", scope, &cmd)` 按作用域链查找（`Lunivect::App` 自动注册 `window.minimize` / `window.maximize` / `window.close`）；
- `Menu`、`Dialog`、`Tooltip` 均走统一的弹出层系统，自动从锚点（无锚点时从根节点）继承主题、字体与 RTL 方向；`LNV_POPUP_BELOW` 与 `LNV_POPUP_ABOVE` 统一对齐锚点的起始边（LTR 对齐左边，RTL 对齐右边）；
- 命令有作用范围（`LnvCommandDesc.scope`）：焦点在那个节点里面时才生效。窗口自己的命令（Delete 删除选中的文件、F2 改名）把 `scope` 设成窗口内容的最外层，打开对话框以后它们就不响应了，不会隔着对话框删掉文件；
- 短消息用 `Toast`：把它放在窗口内容的最上面一层，`width`、`height` 都是 `"fill"`，`placement` 选一个角，用 `lnv_toast_host_push` 发消息。只有消息所在的地方接鼠标，别处都到底下的控件；
- 在布局里绑定的值，下一次 `lnv_ui_update` 才到控件。要“显示一块东西，马上把焦点放进去”时，直接改节点的 `LNV_PROP_VISIBILITY` 或 `LNV_PROP_ENABLED`，再调用 `lnv_node_focus`；只改绑定的值，这时节点还是看不见的，`lnv_node_focus` 返回 `LNV_ERR_PRECONDITION`。

## 3.4 大列表虚拟化（`ListView`）

对于成千上万行的数据（例如曲库或日志），通过 `LnvListModel` 回调向 `ListView` 提供行数、键、测量与绑定逻辑：
- 只实例化当前视口及缓冲区内的可见行并循环复用，支持百万行等高/变高滚动，稳态零节点泄漏；
- 行的根节点总是占满整行，要靠一边就在里面放一层 `Row` 或 `Stack`；
- 封面墙、缩略图这类网格也用 `ListView`，委托和模型不变，加几个属性即可：`minTileExtent: 160` 让每行放下尽可能多的、不窄于 160 的格子，剩余宽度平分；`crossGap` 是列间距，`gap` 是行间距；`tileAspect: 1` 加 `itemExtent: 40` 表示正方形封面下面再留 40 给两行文字。`tileAspect` 和 `itemExtent` 至少给一个，位置就能直接算出来，一百万项和一千项一样快；都不给时，行高取该行最高的一项。`minTileExtent` 为 0 时是普通列表，`crossGap` 和 `tileAspect` 不起作用。左右键移动一项，上下键移动一行；改变窗口宽度时，视口开头的那一项留在原处；
- 列表上面浮着半透明的工具栏或播放栏时，用 `contentInsets` 留出它们的高度：内容仍从它们后面滚过，滚到两端时第一行和最后一行不被挡住，键盘和滚动条也避开它们。`ScrollView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea` 同样有这个属性；
- 希望超出视口的内容在两端平滑淡出时，设 `edgeFade`（单位 DIP，默认 0，可绑定、可动画、可写进样式和主题）：每边渐隐宽度为 `min(edgeFade, 该方向剩余可滚距离)`，滚到头或拉过头的那一边自动不淡，背景、边框、焦点框、滚动条与 `TableView` 表头保持原样；宽度全为 0 时不增加图层。`ScrollView`、`ListView`、`TreeView`、`TableView`、`TextArea`、`ScrollArea` 及其派生类都支持；
- 详见 [`docs/api/widgets/ListView.md`](../api/widgets/ListView.md)。

从头到尾的例子是 [`examples/photo-folder`](../../examples/photo-folder/photos.c)：看一个文件夹里的图片。界面写在 `photo-folder.lnvl`，缩略图在别的线程里读和缩小，按名字（中文按拼音）或日期排，改名能撤销，别的程序改了文件夹会自己更新，窗口大小和排序记得住。看本机照片时把 `LnvImageProviderDesc.max_source_bytes` 设大：默认只收 16 MiB 的文件。自己拿像素去建 `LnvRender2DImage` 时，`output_alpha` 要写 `LNV_IMAGE_ALPHA_STRAIGHT`。

## 3.5 自己画：Canvas 和自己的控件

- **只要画一个图**：`Canvas` 控件加 `lnv_ui_canvas_set_draw`。绘制函数里只画，不能调用会改界面的函数（返回 `LNV_ERR_PRECONDITION`）。
- **自己的控件**（十六进制查看器、终端、时间轴、节点图）：见 [怎么自己做控件](07-custom-widgets.md)。从最小的 60 行开始，一直到滚动、选择、读屏、主题、布局语言和测试。

## 3.6 让看不见的人也能用（读屏软件）

用 `LnvApp` 的程序不用接任何东西：Windows 上的“讲述人”、NVDA（UI Automation），iOS 和 macOS 上的 VoiceOver，Android 上的 TalkBack，都能读窗口里的内置控件，念名字、是什么、现在的值，也能按、能调、能翻页。Android 的切换控制、语音控制用的是同一份。没有人用读屏时，这三个系统上每帧不多花一点时间。Linux 还没有。macOS 的只在自动检查里跑过，没有人开着 VoiceOver 听过。做到哪一步看[特性矩阵](../status/feature-matrix.md)。

内置控件会自己说“按钮”“已选中”“第 3 项，共 20 项”。**它们不知道的只有一件事：没有文字的东西叫什么。** 写界面时要管的是下面几样：

| 什么时候 | 写什么 | 不写会怎样 |
|---|---|---|
| 只有图标的按钮 | `accessibleName = "删除"` | 只念“按钮” |
| 滑杆、开关、进度条、输入框 | `accessibleName`，和旁边那行字一样；输入框有 `placeholder` 时可以不写 | 念“50%”，不知道是什么的 50% |
| 图片 | 有意思的写 `accessibleName`；只是好看的什么都不写，读屏会跳过 | 有意思的那张没有人知道 |
| 一节的标题 | `accessibleHeading = 2`（1 到 6，整页的标题是 1） | 读屏的人常常从标题跳到标题，没有标题只能从头听到尾 |
| 自己会变的一行字（“已保存”“3 个错误”） | `accessibleLiveRegion = "polite"`，变了就念 | 变了，但是没有人告诉他们 |
| 按了以后画面别处才有变化 | `lnv_ui_semantic_announce` 说一句 | 按了好像没有反应 |
| 一样的内容出现两遍，或者只是装饰 | `accessibleHidden = "subtree"` | 念两遍 |
| 名字说不完的 | `accessibleDescription`，念在最后，能关掉 | — |
| 自己拿按钮拼的页签、筛选条，选中的那个只是颜色不同 | 用 `TabView`、`RadioButton`；一定要用 `Button` 时，换页的时候 `lnv_node_set_state(ui, button, LNV_STATE_SELECTED, on)` | 每个都念成一样的按钮，听不出现在在哪一页 |
| 表格 | 不用管：表头排在行的前面，能排序的列可以按，按它排着时念“升序”“降序”（`LNV_UI_STR_SORTED_UP`、`_DOWN`） | — |
| 界面不是英文的 | `lnv_ui_set_string_overrides`，把内置控件自己说的话换掉，比如 `LNV_UI_STR_TAB_POSITION` 是 `"{0} of {1}"`；输入框菜单里的“剪切”“粘贴”也在里面 | 中文界面里念出“24 of 100” |

```lnvl
--! lnvl 1
{ Column; gap = 12; padding = 16;
    { Text; text = "声音"; fontSize = 20; accessibleHeading = 2; };
    { Row; gap = 12;
        { Text; text = "音量"; };
        { Slider; id = "volume"; width = 200; accessibleName = "音量"; };
    };
    { Button; variant = "ghost"; width = 44; height = 44; accessibleName = "静音"; { Icon; iconName = "x" } };
    { Text; id = "state"; accessibleLiveRegion = "polite"; };
};
```

做完一件事、画面上看得出来而听不出来时，说一句。`LNV_LIVE_POLITE` 等正在念的念完，`LNV_LIVE_ASSERTIVE` 打断它，只留给出错：

```c
static void say_deleted(LnvUi *ui, LnvNode list, unsigned count)
{
    char text[64];
    if (snprintf(text, sizeof(text), "%u items deleted", count) < 0) return;
    (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(list), LNV_LIVE_POLITE, text);
}
```

- **能点的盒子**（`onClick` 写在 `Box`、`Row` 上）念成按钮，名字是里面的文字。里面只有图标时，把 `accessibleName` 写在盒子上。调试构建里，能点而没有名字的会在日志里写一行，说是哪个类、哪个 `id`。
- 从对话框、菜单出来以后，光标回到原来的地方；列表滚到哪里、删掉的那一行由谁接替，也都管了。
- 密码框只给圆点，内容不给读屏软件。
- 自己写的控件要说出里面有什么，见 [怎么自己做控件](07-custom-widgets.md) 的 7.11。
- 不想让读屏看见整个窗口（比如只画一个准星的覆盖层），建窗口时加 `LNV_PLATFORM_WINDOW_NO_A11Y`。

**自己听一遍，五分钟。** 没有别的办法能知道听起来顺不顺：Windows 按 `Ctrl+Win+Enter` 打开讲述人；iPhone 在“设置 → 辅助功能 → 旁白”；Mac 按 `Cmd+F5`；Android 在“设置 → 无障碍 → TalkBack”（小米有的版本在“更多设置 → 无障碍 → 视觉”，找不到就在设置里搜）。然后闭着眼睛，把界面上最常做的那件事做一遍。

手势记四个就够做完：

| | iPhone、iPad（旁白） | Android（TalkBack） |
|---|---|---|
| 下一个、上一个 | 一根手指右划、左划 | 一样 |
| 按 | 点两下 | 点两下 |
| 调滑杆 | 一根手指上划、下划 | 一样；TalkBack 12.1 和更早的按音量键 |
| 翻一页 | 三根手指上划 | 两根手指上划 |

听的时候记三种毛病：**没有念**的（少了名字）、**念两遍**的（文字和控件各说一次，把其中一个设成 `accessibleHidden`）、**念得不对**的（说是按钮其实不能按，或者说完不知道现在是开是关）。关掉时回到同一个设置，停在开关上点两下。

## 3.7 拖放

把一个控件拖到另一个上。默认是关的，先打开一次；不打开的程序里没有这部分代码：

```c
LnvApp *app = (LnvApp *)my_window_ctx;
(void)lnv_app_enable_drag_drop(app, 0u); /* 所有窗口，包括以后创建的；不用 App 时用 lnv_ui_enable_drag_drop */
```

要写三件事：来源在 `onDragPrepare` 里说拖的是什么，目标用 `dropTypes` 说收什么，目标在 `onDrop` 里把它加进自己的数据。允许“移动”时，来源再加一个 `onDragFinish`。

```c
static void on_song_drag(LnvUi *ui, LnvUiEvent *event, void *user) /* onDragPrepare */
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default(); /* 复制和移动都允许 */
    d.local_type = "app/song";                    /* 自己起的名字，目标的 dropTypes 里写同一个 */
    d.local = user;                               /* 对象本身，不转成文字；要活到 onDragFinish */
    d.text = (const char *)user;                  /* 给只收文字的目标；这里的对象就是歌名 */
    (void)lnv_ui_start_drag(ui, event->current, &d);
}

static void on_playlist_drop(LnvUi *ui, LnvUiEvent *event, void *user) /* onDrop */
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    void **playlist_slot = (void **)user;
    if (a->result != LNV_OK || a->local == NULL) {
        (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL); /* 没有收下：来源不会删掉原来的 */
        return;
    }
    *playlist_slot = a->local; /* 目标只管加 */
}

static void on_song_drag_finish(LnvUi *ui, LnvUiEvent *event, void *user) /* onDragFinish，每次拖动恰好一次 */
{
    const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)event->args;
    LNV_UNUSED(user);
    if (a->remove_source) lnv_node_destroy(ui, event->current); /* 来源只管删，而且只看这一个标志 */
}
```

```c
static char song[] = "Seven Hills"; /* 应用自己的数据 */
static void *playlist = NULL;
LnvNode card = lnv_ui_find(ui, lnv_ui_root(ui), "song");
LnvNode list = lnv_ui_find(ui, lnv_ui_root(ui), "playlist");
(void)lnv_node_on(ui, card, LNV_UI_EVENT_DRAG_PREPARE, 0u, on_song_drag, song, NULL);
(void)lnv_node_on(ui, card, LNV_UI_EVENT_DRAG_FINISH, 0u, on_song_drag_finish, NULL, NULL);
(void)lnv_node_set_string(ui, list, LNV_PROP_DROP_TYPES, "app/song, text/plain"); /* 靠前的优先 */
(void)lnv_node_on(ui, list, LNV_UI_EVENT_DROP, 0u, on_playlist_drop, &playlist, NULL);
```

`.lnvl` 里目标也可以直接写：

```lnvl
--! lnvl 1
{ Panel; id = "playlist";
    dropTypes = "app/song, text/plain";
    dropActions = { "copy" };
    onDrop = "on_playlist_drop";
}
```

- **不用自己做的**：预览（来源的样子跟着鼠标走）、个数角标、目标的高亮、靠近滚动区边缘时滚动、Esc 取消、触摸时长按才拿起。
- **动作**：默认是移动。Windows 和 Linux 上按住 Ctrl 是复制，Shift 是移动，两个一起是链接；macOS 上是 Option、Command、Control。目标的 `dropActions` 和来源的 `allowed` 都允许的才会出现。
- **要按位置决定收不收**，写 `onDragOver`，在里面调用 `lnv_ui_drop_accept`；拒绝之后会继续问外层的容器。松开之前只知道类型，不知道内容。
- **放不进自己里面**：目标在被拖的卡片（或被拖的行）里面时不会被问，外层的照常。放回卡片本身可以收到，原来的不会被删。
- **列表里的行**：行的控件会被回收再用，所以用列表本身当来源，要删哪一项记在 `local` 里。
- **文件没有全收下时**（`skipped` 不为 0，例如有的不在本机），“移动”会按“复制”回答，来源留着全部原件。确定没收到的那些不要紧，就在 `onDrop` 里调用 `lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_MOVE, NULL)`，来源才会删。
- **`onDrop` 里不要等用户**。先记下内容，返回之后再弹对话框。
- **自定义控件**如果自己要用拖动手势，在 `onDragPrepare` 里设 `event->handled = true`，外面的卡片就不会被拖走。在内置的滑块、分隔条、文本框里按住拖动，本来就不会拖走外面的卡片（按住选中的文字是拖文字，见下面的“拖文字”）。
- **自己的预览**：把一个不在树里的节点交给 `LnvUiDragDesc::preview`。
- **样子**可以在主题里改：状态 `:dropTarget`（正要放上去的目标）和 `:dragged`（被拖走的来源），令牌 `drag.lineColor`、`drag.lineWidth`、`drag.sourceOpacity`。

### 播放列表换位置

`ListView`（含网格）和 `TableView` 设 `canReorder = true`，用户就能拖动行来换位置；同样要先调用一次 `lnv_app_enable_drag_drop`。列表自己拖起选中的行、画插入线、滚动、处理键盘和读屏，最后只给应用一个 `onDrop`：

```lnvl
--! lnvl 1
{ ListView; id = "queue";
    selectionMode = "multiple";
    canReorder = true;
    dropTypes = "app/track, text/uri-list";   -- 从别处拖进来的；只换位置就不用写
    onDrop = "on_queue_drop";
}
```

**框架不改应用的数据**，行在你自己的数组里，由 `onDrop` 移动。`lnv_list_move_items` 替你换算下标，每移动一段就通知列表一次，选择和滚动位置都会跟着走：

```c
typedef struct Queue { /* 应用自己的播放队列，列表的模型读的就是它 */
    uint32_t tracks[256];
    uint32_t count;
    LnvListModelChangedFn changed; /* 列表在模型的 subscribe 里交来的 */
    void *changed_user;
} Queue;

static void on_queue_drop(LnvUi *ui, LnvUiEvent *event, void *user) /* onDrop */
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    Queue *q = (Queue *)user;
    uint32_t at = a->place.where == LNV_DROP_BEFORE ? a->place.index : q->count; /* 放在第几行前面 */
    if (a->items->ui == ui && a->items->list.id == event->current.id) { /* 换位置：鼠标、手指、键盘、菜单、读屏都到这里 */
        (void)lnv_list_move_items(q->tracks, sizeof(q->tracks[0]), q->count, a->items->ranges, a->items->range_count,
                                  at, q->changed, q->changed_user, NULL);
        return;
    }
    /* 别处拖来的：插进 `at`，通知列表 LNV_LIST_CHANGE_INSERT。这里还没有写，所以不收。 */
    (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);
}
```

不能拖的用户也要能换位置，所以给“上移”“下移”按钮或菜单项写一行，走的是同一个 `onDrop`：

```c
LnvNode queue = lnv_ui_find(ui, lnv_ui_root(ui), "queue");
(void)lnv_ui_move_selected(ui, queue, -1); /* 选中的行上移一行；1 是下移 */
```

- **键盘**：Alt+↑、Alt+↓；网格和横向列表另有 Alt+←、Alt+→。选中的行不相连时，第一次先合拢。
- **自己的行没有类型**：`type` 是 `""`，`data` 是 `NULL`，要移动哪些行看 `items->ranges`。只有“移动”，按住 Ctrl 也不是复制。
- **放回原处**不会来 `onDrop`。没有写 `onDrop` 时什么也不会动。
- `dropPlaces`：默认 `before`（行与行之间）；`on` 是放到某一行上（`place.where` 为 `LNV_DROP_ON`）；`both` 时一行的中间一半算“上面”。
- **只显示一部分行时**（搜索、筛选）下标对不上原来的数据，把 `canReorder` 绑定成假最简单，见 `apps/player-demo`。
- 拖动途中可以加行、删行、移动行，拖着的行和插入位置会跟着走。发 `LNV_LIST_CHANGE_RESET` 时，模型要有 `item_key` 和 `index_of_key`，否则拖动会取消。

### 树和标签页换位置

`TreeView` 和 `TabView` 也用 `canReorder = true` 和同一个 `onDrop`：

```lnvl
--! lnvl 1
{ Row;
    { TreeView; id = "layers"; canReorder = true; onDrop = "on_layer_drop"; };
    { TabView; id = "documents"; canReorder = true; onDrop = "on_tab_drop"; };
}
```

树给的是节点的编号，和模型的 `child_id` 用的一样。节点连同全部下级一起走，不会让你把它放进它自己里面：

```c
typedef struct Layers Layers; /* 应用自己的图层，树的模型读的就是它 */
/* 把 ids 依次放到 parent 的第 index 个孩子前面，并通知 REMOVE 和 INSERT，或者 RESET。index 按移动之前的次序数，超出个数就是最后。
 * 那个孩子自己也可能在 ids 里（选中几项时）：先往后找到第一个不在 ids 里的，再动手。 */
void layers_move(Layers *layers, const uint64_t *ids, uint32_t count, uint64_t parent, uint32_t index);

static void on_layer_drop(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    if (a->items->ui != ui || a->items->list.id != event->current.id || a->place.where == LNV_DROP_CONTROL) return;
    if (a->place.where == LNV_DROP_ON) layers_move((Layers *)user, a->items->ids, a->items->count, a->place.key, UINT32_MAX); /* 放进它，排在最后 */
    else layers_move((Layers *)user, a->items->ids, a->items->count, a->place.parent, a->place.index);
}
```

标签页的页就是子节点，移动它就行；看的还是原来那一页，焦点和滚动位置都不变：

```c
static LnvNode page_at(LnvUi *ui, LnvNode tabs, uint32_t index)
{
    LnvNode page = lnv_node_first_child(ui, tabs);
    while (page.id != 0u && index-- > 0u) page = lnv_node_next_sibling(ui, page);
    return page; /* {0}：没有这一页，就是放到最后 */
}

static void on_tab_drop(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    (void)user;
    if (a->items->ui != ui || a->items->list.id != event->current.id || a->place.where != LNV_DROP_BEFORE) return;
    (void)lnv_node_insert_before(ui, event->current, page_at(ui, event->current, a->items->ranges[0].first),
                                 page_at(ui, event->current, a->place.index));
}
```

- **树的键盘**：Alt+↑、Alt+↓ 在同一个上级里移动，Alt+→ 放进上一项，Alt+← 放到上级后面。**标签页**用 Alt+←、Alt+→，竖的标签条用 Alt+↑、Alt+↓。
- 树默认 `dropPlaces = "both"`，可以放进一项。只换次序、不许改层级时，在 `onDragOver` 里比较 `place.parent`，不合适就 `lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL)`。
- 拖着东西停在收起的节点或另一个标签上 0.7 秒，节点会展开，标签会切过去。
- `TabView` 的 `selectedIndex` 是应用要的那一页；如果那一页被设成 `TabView.disabled = true`，界面会临时显示最近的能用的页，`selectedIndex` 不变也不发 `onTabChange`，重新启用后自然回到那一页。
- **文档标签（未保存、固定与 MRU `Ctrl+Tab`）**：`TabView` 的页面子节点支持附加属性 `TabView.dirty`（未保存圆点，有关闭钮时悬停/聚焦/按下切为 `×`，不可关闭或固定时紧跟标题并占排版宽度）与 `TabView.pinned`（固定在标签条起始端，LTR 靠左、RTL 靠右，显示不可点击的图钉图标，抑制关闭钮/中键/`Ctrl+W`/`Delete` 且不吃掉按键；子节点的下标不因固定而改变，拖动换位置限于固定组或普通组内部）；`DockSpace` 在 `LnvDockPanelDesc` 末尾提供 `pinned`/`dirty` 并提供 `lnv_dock_space_set_panel_{pinned,dirty}` / `is_panel_{pinned,dirty}`，布局 JSON 在每组 `"tabs"` 上可选保存 `"pinned"`（不保存 `dirty`）。无障碍描述自动拼入内置文案 `LNV_UI_STR_TAB_PINNED` / `LNV_UI_STR_TAB_MODIFIED`（可通过 `lnv_ui_set_string_overrides` 覆写）。`tabSwitchMode`（`linear` / `mru`）控制 `Ctrl+Tab` / `Ctrl+Shift+Tab`：`TabView` 默认 `linear`，`DockSpace` 默认 `mru`；`mru` 模式下按住 `Ctrl` 只移动高亮、150 ms 后显示最多 12 行的切换弹层，松开 `Ctrl` 提交、`Esc`/失焦取消。高亮变了，读屏软件念出标题和内置文案 `LNV_UI_STR_TAB_POSITION`（`"{0} of {1}"`）。

### 拖文字

打开拖放以后，`TextField` 和 `TextArea`（还有可编辑的组合框）不用写代码就能拖文字（自己程序里在所有系统上都可以；接收别的程序拖入与拖到别的程序支持 Windows、macOS、Linux X11 和 Linux Wayland）：

- **拖出来**：按住选中的文字拖走。同一个框里和自己程序的别的框之间是移动，按住 Ctrl（macOS 是 Option）是复制。拖到别的程序总是复制，原来的不动。按下后没有拖就松开，和平常一样取消选择。
- **拖进来**：插入符跟着鼠标走，松手插在那里，规则和粘贴一样（`maxLength`、单行框去掉换行）。每个框各记一步撤销。有一部分放不下时，原来的文字留着，不会丢。
- **只读框**只能复制出去；**密码框**和禁用的框既不能拖出也不能拖进。
- 不想要就写 `textDrag = false`。

要换成自己的做法，在框上写 `onDrop`：先问你，你设了 `event->handled = true` 就不再插入。比如一个网址框，拖来的文字要替换全部内容而不是插进中间：

```c
static void on_address_drop(LnvUi *ui, LnvUiEvent *event, void *user) /* TextField 的 onDrop */
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    LNV_UNUSED(user);
    if (a->result != LNV_OK || a->data_size == 0u) return;
    (void)lnv_node_set_string_n(ui, event->current, LNV_PROP_TEXT, (const char *)a->data, a->data_size);
    event->handled = true; /* 不设的话，框会照常再插入一次 */
}
```

- 自己的拖动（`lnv_ui_start_drag`）带了 `text`，放到文字框上时插入那段文字，而且总是复制：`remove_source` 是假，歌还在列表里。
- 框要收别的类型，照常写 `dropTypes`。写了 `text/plain` 又有 `onDrop`，文字就完全归你处理，框不再画插入符。
- `SpinBox` 和 `DateTimePicker` 不能拖文字。

### 从别的程序拖进来

**目前支持 Windows、macOS、Linux X11 和 Linux Wayland。** 打开了 `lnv_app_enable_drag_drop`，`dropTypes` 里写了的类型就能从资源管理器、访达、文件管理器、浏览器拖进来，走的是同一个 `onDrop`；不要的一律拒绝，光标如实显示。

```c
static void on_files_drop(LnvUi *ui, LnvUiEvent *event, void *user) /* onDrop，dropTypes = "text/uri-list" */
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)event->args;
    uint32_t i;
    LNV_UNUSED(user);
    if (a->result != LNV_OK || a->file_count == 0u) {
        (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);
        return;
    }
    for (i = 0u; i < a->file_count; ++i) printf("%s\n", a->files[i]); /* 绝对路径；只在这个函数里有效 */
}
```

- **`a->external` 为真时内容来自别的程序，不可信。** 平台查过长度、编码和路径的写法，没有查文件在不在、内容对不对。
- 默认是“复制”。Windows 上按住 Shift 时 `a->action` 是 `LNV_DRAG_ACTION_MOVE`：文件由你自己搬走（现在或以后），对方不会删；你什么也不做，文件就留在原处。Linux X11 与 Wayland 上外部文件拖入只允许 `COPY` 和 `LINK`（屏蔽 `MOVE`，避免文件管理器在收到 `XdndFinished` / `finish` 后删掉源文件）。只想导入就写 `dropActions = { "copy" }`。
- 内容在松开鼠标时才取；Windows 上对方慢的话界面会跟着等，Linux X11（`XdndSelection`/INCR）与 Wayland（非阻塞 `wl_data_offer` 管道）走异步拉取不卡界面。
- 旧的 `LNV_EVENT_DROP_*` 不再来了。还要它们，就用 `lnv_app_enable_drag_drop(app, LNV_APP_DRAG_DROP_OLD_EVENTS)`：没有控件要的文件和文字照旧用事件通知。
- 其他系统上控件收不到别的程序拖来的东西，旧事件照旧。

### 拖到别的窗口和别的程序

**目前支持 Windows、macOS、Linux X11 和 Linux Wayland。** 打开了 `lnv_app_enable_drag_drop` 就有，不用另写：鼠标离开窗口，拖动就交给系统；回到自己的任何一个窗口，控件收到的还是 `local` 那个对象。用触摸和笔，或者在其他系统上，拖动留在窗口里。

给别的程序的是 `text`、`files`，或者用到时才生成的 `offer`：

```c
static LnvResult provide_song(void *user, const char *type, LnvStrBuf *out)
{
    /* 有程序来要才调用，可能一次也不来。这时不能改界面。 */
    if (strcmp(type, "text/plain") == 0) return lnv_strbuf_append(out, lnv_str_from_cstr((const char *)user));
    if (strcmp(type, "text/html") == 0) return lnv_strbuf_append(out, lnv_str_from_cstr("<b>Seven Hills</b>"));
    return LNV_ERR_NOT_FOUND;
}

static void on_song_drag_out(LnvUi *ui, LnvUiEvent *event, void *user) /* onDragPrepare */
{
    static const char *const types[] = { "text/html", "text/plain" }; /* 靠前的优先 */
    LnvDataOffer offer = lnv_data_offer_default();
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    offer.types = types;
    offer.type_count = 2u;
    offer.provide = provide_song;
    offer.user = user; /* 要活到 offer.release；这里是一直在的数据，所以不用写 release */
    d.offer = &offer;
    d.local_type = "app/song";
    d.local = user;
    (void)lnv_ui_start_drag(ui, event->current, &d);
}
```

- **`onDragFinish` 照旧恰好来一次**，`a->external` 为真表示别的程序收下了。要不要删原来的，还是只看 `a->remove_source`：别的程序默认只能复制，所以一首歌拖到记事本，歌还在。
- **`allowed` 里的“移动”只管自己的窗口。** 别的程序也可以把它搬走时，加 `d.flags = LNV_UI_DRAG_MOVE_OUT`：文字编辑器里选中的文字、文件管理器里的文件，用户本来就这么期待。加了以后，资源管理器在同一个盘里会直接搬走文件（`remove_source` 是假，没有东西要你删），写字板会把文字“移动”过去（`remove_source` 是真，由你删）。拿不准就不加。只允许“移动”又没有这个标志的，别的程序什么也得不到。
- **没人收下时**：按了 Esc 是 `a->cancelled`；在没人要的地方松了手，`a->action` 是 `LNV_DRAG_ACTION_NONE`，`a->cancelled` 是假。松在自己所有窗口之外时 `a->outside` 为真，`a->position` 是松开的位置（以来源所在的窗口为准；Wayland 上坐标未知为 `NaN`），可以在那里开一个新窗口。
- **文件要现造的**（解压、下载附件）写 `offer.make_files`：`provide` 只给出文件名，文件可以还不存在；真的放下时才调用 `make_files`，返回时文件必须都在。不要在 `provide` 里造：鼠标经过资源管理器它就会来要文件名，那时造就卡住了。文件所在的文件夹要先建好：macOS 上访达不收还不存在的文件，所以拖动期间那里会有同名的空文件，调用 `make_files` 之前就没有了。
- 只在窗口里有意义的东西，加 `LNV_UI_DRAG_STAY_INSIDE`，就不会交给系统。
- 拖动期间系统占着界面线程，界面照常出帧。关掉来源所在的窗口，或者调用 `lnv_app_quit`，拖动就取消。
- 鼠标下是盖在上面的别的窗口时，下面那个看不见的控件不会收到东西，拖动留在窗口里（`LNV_UI_DRAG_STAY_INSIDE`、触摸）时也一样。
- 别的程序正在拖东西时 Windows 不让第二个拖动开始：你的拖动先留在窗口里，过一会儿自动再试。
- 预览图不超过 256×256 像素；鼠标一按下就冲出窗口时可能还没画好，那次就没有图。
- 不经过控件、自己直接拖文件出去，用 `lnv_platform_start_drag`。它在 Windows 上、以及 macOS 上带 `offer` 或 `session` 时要等拖完才返回，**不要在控件的事件处理函数里调用**：那时自己的窗口收不了；Linux X11 与 Wayland 上总是异步返回，拖动期间照常出帧。

要能拖到别的组、拖出去变成窗口，用 `DockSpace`（§3.13）。

## 3.8 日期和时间

先调用一次 `lnv_app_set_date_language`，日期才会按用户的习惯写。不调用就是英文月份加 `2026-12-25` 这种次序：

```c
LnvApp *app = (LnvApp *)my_window_ctx;
(void)lnv_app_set_date_language(app, NULL);   /* 用户的区域设置；界面语言由用户在程序里选时，传那个语言，例如 "de-DE" */
(void)lnv_ui_register_widget_date_time_picker(ui); /* 连同 Calendar；不在 LNV_WIDGETS_* 任何一组里 */
```

- `DateTimePicker` 是一个框，按段编辑，点开是日历。`parts` 决定要日期、时间还是两样都要。
- `Calendar` 是一直摊开的月历。

值是 ISO 8601 的文本，和显示的写法无关，可以直接存进文件或绑定到模型：

```lnvl
--! lnvl 1
{ Column; gap = 8;
    { DateTimePicker; parts = "dateTime"; dateTime = bind { "reminder", mode = "twoway" };
        minDateTime = "2026-01-01"; allowEmpty = true; onValueCommitted = "on_reminder"; };
    { Calendar; id = "days"; date = "2026-12-25"; showWeekNumbers = true; };
}
```

在 C 里也可以直接拿数字：

```c
static void on_reminder(LnvUi *ui, LnvUiEvent *event, void *user) /* onValueCommitted：用户改完了，只来一次 */
{
    LnvDateTime *reminder = (LnvDateTime *)user;
    bool has_value = false;
    LnvDateTime at;
    if (lnv_date_time_picker_get_value(ui, event->current, &at, &has_value) == LNV_OK && has_value) *reminder = at;
}

static LnvCalendarDayFlags day_flags(void *user, LnvDate date) /* 每翻一页问 42 天；这里只能读，不能改界面 */
{
    const LnvDate *first_free = (const LnvDate *)user;
    if (lnv_date_days_between(*first_free, date) < 0) return LNV_CALENDAR_DAY_DISABLED;
    return lnv_date_weekday(date) == LNV_WEEKDAY_MONDAY ? LNV_CALENDAR_DAY_MARKED : 0u; /* 数字下面一个点 */
}
```

```c
static LnvDateTime reminder;
static LnvDate first_free = {2026, 12u, 7u};
LnvNode at = lnv_ui_find(ui, lnv_ui_root(ui), "at");
LnvNode days = lnv_ui_find(ui, lnv_ui_root(ui), "days");
(void)lnv_node_on(ui, at, LNV_UI_EVENT_VALUE_COMMITTED, 0u, on_reminder, &reminder, NULL);
(void)lnv_calendar_set_day_flags(ui, days, day_flags, &first_free); /* DateTimePicker 也可以，用在它的日历上 */
(void)lnv_calendar_days_changed(ui, days);                          /* 数据变了，再问一遍 */
```

- **两个事件**：`onChange` 每改一次来一次，`onValueCommitted` 在用户改完时来一次，适合存盘和记一步撤销。程序自己设值时两个都不来。
- **没有打完的内容不会进属性**：`dateTime` 里永远是完整、合法、在 `minDateTime`–`maxDateTime` 之间的值，或者是空的。程序可以设范围以外的值，用户不改就保持原样。
- **选一段日期**：没有单独的控件。用一个 `Calendar`，在 `onChange` 里记下第一天和最后一天，由上面那个函数返回 `LNV_CALENDAR_DAY_RANGE_START`、`IN_RANGE`、`RANGE_END`。
- **自己排日期文字**用 `lnv_date_time_format`；加减日子、月份、算星期和周数的函数都在 `lunivect/core/date.h`，不带任何界面。
- 不用 App 时，用 `lnv_platform_date_style` 取得写法，交给 `lnv_ui_set_date_style`。也可以自己写一份 `LnvDateStyle`。
- 只有公历，没有时区。

## 3.9 颜色和字体

三个控件都不在 `LNV_WIDGETS_*` 任何一组里，用到哪个就注册哪个：

```c
(void)lnv_ui_register_widget_color_well(ui);  /* 连同 ColorPicker */
(void)lnv_ui_register_widget_font_picker(ui);
```

- `ColorWell` 是一个颜色按钮，点开是面板；`ColorPicker` 就是那个面板，一直摊开。
- `FontPicker` 列出电脑上的字体，每一行用自己的字体写，可以打字筛选。

```lnvl
--! lnvl 1
{ Column; gap = 8;
    { ColorWell; id = "fill"; color = bind { "fill", mode = "twoway" }; showAlpha = true; onValueCommitted = "on_style"; };
    { FontPicker; id = "font"; family = bind { "font", mode = "twoway" }; placeholder = "Font"; onValueCommitted = "on_style"; };
}
```

```c
static const LnvColor8 recent[3] = {{239u, 68u, 68u, 255u}, {59u, 130u, 246u, 255u}, {0u, 0u, 0u, 128u}};
LnvNode fill = lnv_ui_find(ui, lnv_ui_root(ui), "fill");
(void)lnv_color_picker_set_swatches(ui, fill, recent, 3u); /* 面板下面的一排颜色，最多 64 个；ColorPicker 也可以 */
```

- **两个事件**：`onChange` 每改一次来一次（拖动时连续来，适合实时预览），`onValueCommitted` 改完时来一次，适合存盘和记一步撤销。按 Esc 时回到打开以前的颜色，只来 `onChange`。程序自己设值时两个都不来。
- **`showAlpha`** 默认是假：用户改不了不透明度，`color` 原来的不透明度保持不变。
- **`family` 存的是不随语言变的名字**：列表里写“微软雅黑”，存下来的是 `Microsoft YaHei`，文件拿到别的电脑上也对。这台电脑没有的字体照样显示，也不会被改掉。
- 把它用在 `fontFamily` 上时要加引号，因为 `fontFamily` 是一个列表：`"\"Microsoft YaHei\", sans-serif"`。
- **自己列字体**用 `lnv_font_family_list_create`（`lunivect/text.h`），不带任何界面。要显示很多种字体时，给它们单独开字体集合（`LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS`），用完释放，内存就还回去；放在界面自己的集合里会一直留着。
- 应用自己带的字体（`LnvUiDesc.fonts` 里的）排在同一个列表里，和电脑上的字体一样能选。

## 3.10 剪贴板：粘贴时才生成内容

**`user` 里放复制那一刻的内容**（或者能还原它的版本号），不要指向正在编辑的数据：粘贴可能在几分钟以后，那时文档已经改了。

内容小、已经做好时，用 `lnv_platform_clipboard_set_text` 或 `lnv_platform_clipboard_set_data` 就够了。生成要花时间，或者一次给好几种格式时，只登记类型，有人粘贴哪一种再生成哪一种：

```c
static LnvResult provide_note(void *user, const char *type, LnvStrBuf *out)
{
    const char *note = (const char *)user; /* 复制时另存的一份 */
    LnvResult r;
    if (strcmp(type, "text/html") != 0) return lnv_strbuf_append_cstr(out, note);
    r = lnv_strbuf_append_cstr(out, "<p>");
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(out, note); /* 真的程序在这里还要转义 < 和 & */
    return r == LNV_OK ? lnv_strbuf_append_cstr(out, "</p>") : r;
}

static void release_note(void *user) /* 恰好一次：没有人会再来要了 */
{
    free(user);
}

static LnvResult copy_note(LnvPlatform *platform, const char *text)
{
    static const char *const types[] = {"text/html", "text/plain"}; /* 最好的在前面 */
    LnvDataOffer offer = lnv_data_offer_default();
    const size_t size = strlen(text) + 1u;
    char *copy = (char *)malloc(size);
    LnvResult r;
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(copy, text, size);
    offer.types = types;
    offer.type_count = 2u;
    offer.provide = provide_note;
    offer.release = release_note;
    offer.user = copy;
    r = lnv_platform_clipboard_set_offer(platform, &offer);
    if (r != LNV_OK) release_note(copy); /* 没有成功，数据还是你的 */
    return r;
}

static void on_pasted(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    LNV_UNUSED(user);
    if (result == LNV_OK) printf("%s: %.*s\n", type, (int)size, size > 0u ? (const char *)data : "");
}
```

```c
LnvPlatform *platform = lnv_app_platform((LnvApp *)my_window_ctx);
(void)copy_note(platform, "Seven Hills");
(void)lnv_platform_clipboard_read_async(platform, "text/*", on_pasted, NULL, NULL); /* 以后某次取事件时回答，恰好一次 */
```

- **`provide` 在界面线程上跑**，这时别的程序在等（Windows 上最多 30 秒）。要算几秒的内容，复制时就交给工作线程先算。里面不能用剪贴板、不能取事件、不能销毁平台，也不要改界面。
- **`provide` 失败**时对方什么也得不到，剪贴板不变，下次还会来问。
- **退出后内容还在**：`lnv_platform_destroy` 会先把没有生成的都生成好（Windows 写入系统剪贴板；Linux X11 在有 `CLIPBOARD_MANAGER` 时通过 `SAVE_TARGETS` 交接，最多等约 1 秒；没有剪贴板管理器时退出后内容会消失；Linux Wayland 协议没有持久化机制，退出后内容会消失，除非桌面自带管理器提前读走）。用别的办法结束进程之前，先调用 `lnv_platform_clipboard_flush`（X11 无管理器和 Wayland 上返回 `LNV_ERR_UNSUPPORTED`）。
- **真的等到粘贴才生成，目前支持 Windows、macOS、Linux X11 和 Linux Wayland。** macOS 上文件例外：系统复制时就要知道文件在哪里，`make_files` 当场调用。Wayland 上写剪贴板需要窗口有焦点和最近的输入序号，没有焦点或被合成器拒绝时返回 `LNV_ERR_PRECONDITION`。其他系统上 `lnv_platform_clipboard_set_offer` 当场全部生成，用法一样。Android 上还没有剪贴板，返回 `LNV_ERR_UNSUPPORTED`。
- **`lnv_platform_clipboard_read_async` 不卡界面**：对方生成得慢、iOS 正在问用户“允许粘贴吗”时照常出帧。目前 Windows、Linux X11（5 秒空闲超时且绝不抢夺剪贴板所有权，支持 64 MiB 内 INCR 分段）、Linux Wayland（非阻塞管道、5 秒空闲 / 30 秒总超时、64 MiB 上限）和 iOS 这样，其他系统在回答你的那次取事件里读，可能要等（macOS 上系统不让别的线程读）。
- Windows 和 macOS 上 `text/html`、`text/uri-list` 会和系统自己的网页格式、文件列表互相转换，所以能和浏览器、办公软件、资源管理器、访达互相复制粘贴。

## 3.10 触摸和手势

**滚动不用写代码**。手指在 `ScrollView`、`ListView`（含网格、横向）、`TreeView`、`TableView`、`PropertyGrid`、`TextArea` 和长菜单里拖动就会滚动，松手继续滑行，到头弹回。鼠标和笔的行为不变。

- **轻点才算点击**。外面有能滚动的容器时，按下的手指先等着：松手前没有移动才发按下、松开和点击；用来滚动了，控件什么也不会收到。按下态马上显示。
- **小按钮容易点中**：小于 48 × 48 DIP 的控件，手指落在旁边也算，条件是手指下面没有别的控件。
- **长按 500 ms** 发 `onLongPress`；能拖放的卡片这时才拿起；文本框选中一个词。长按之前移动就是滚动。
- **滑块、分隔条**沿自己的方向跟着手指，另一个方向归外面的滚动容器。
- `scrollX = "none"` 或 `scrollY = "none"` 的方向不接受拖动，留给外层；内容比视口小的容器也一样。
- **Android 和 iOS 上默认用宽松的密度**（`LNV_DENSITY_COMFORTABLE`）。自己传 `theme_options` 时，密度按你写的来。

### 双指缩放图片

`onPinch`、`onRotate`、`onSwipe` 和别的事件一样用。桌面触控板的捏合也发 `onPinch`（macOS、Linux；Windows 上还没有）。

把处理函数放在图片外面的框上：框不变形，`center` 就一直是同一套坐标。

```c
typedef struct PhotoView { /* 应用自己的状态 */
    LnvNode image;
    float scale, x, y;
    LnvVec2 center; /* 两根手指的中点，上一次的 */
} PhotoView;

static void on_photo_pinch(LnvUi *ui, LnvUiEvent *event, void *user) /* onPinch */
{
    const LnvPinchEventArgs *a = (const LnvPinchEventArgs *)event->args;
    PhotoView *v = (PhotoView *)user;
    float by;
    if (a->phase == LNV_GESTURE_BEGIN) v->center = a->center;
    by = v->scale * a->scale; /* `scale` 是和上一次相比，`total_scale` 是和开始时相比 */
    by = (by < 1.0f ? 1.0f : by > 8.0f ? 8.0f : by) / v->scale;
    v->x = a->center.x - (v->center.x - v->x) * by; /* 手指下面的那一点一直在手指下面 */
    v->y = a->center.y - (v->center.y - v->y) * by;
    v->scale *= by;
    v->center = a->center;
    (void)lnv_node_set_float(ui, v->image, LNV_PROP_TRANSLATE_X, v->x);
    (void)lnv_node_set_float(ui, v->image, LNV_PROP_TRANSLATE_Y, v->y);
    (void)lnv_node_set_float(ui, v->image, LNV_PROP_SCALE, v->scale);
}
```

```lnvl
--! lnvl 1
{ Panel; id = "frame"; clip = true; onPinch = "on_photo_pinch";
    { Image; id = "photo"; transformOrigin = { 0.0, 0.0 }; };
}
```

- **阶段**：`BEGIN`、若干次 `UPDATE`，最后是 `END` 或 `CANCEL`（系统收走了手指、窗口失去焦点）。`BEGIN` 时 `scale` 是 1。
- **在滚动容器里也能用**：一根手指滚动，第二根落下就改成缩放；没有人写 `onPinch` 或 `onRotate` 时，第二根手指不影响滚动。
- `rotation_rad` 以逆时针为正；`lnv_mat3_rotate` 在向下为正的坐标里以顺时针为正，所以转图片要减去它。
- **轻扫**（`onSwipe`）只在这次拖动没有被别的东西用掉时才有：横向轻扫写在只能纵向滚动的页面上没有问题。

### 手机上的键盘

`TextField` 获得焦点时键盘自己出来，光标被挡住时页面自己让开。两个框之间切换，键盘不收起再弹出。要写的只有想要哪一种键盘：

```lnvl
--! lnvl 1
{ Column; gap = 12; width = "fill";
    { TextField; id = "mail"; width = "fill"; placeholder = "邮箱"; keyboard = "email"; enterKey = "next"; };
    { TextField; id = "code"; width = "fill"; placeholder = "验证码"; keyboard = "number"; };
    { TextField; id = "secret"; width = "fill"; placeholder = "密码"; password = true; enterKey = "done"; };
    { TextArea; id = "note"; width = "fill"; minLines = 3; autocorrect = false; };
}
```

- **`keyboard`**：`text`、`email`、`url`、`number`、`decimal`、`search`。它只决定键盘的样子，粘贴和硬件键盘仍能放进任何字，所以内容照样要检查。`number` 是只有数字的键盘，iOS 上它没有回车键；要回车就同时写 `enterKey`。
- **`enterKey`**：回车键上写什么。`next` 去下一个控件，`done` 收起键盘，`search`、`send`、`go` 只发 `onSubmit`。`onSubmit` 总是先发；在里面设 `event->handled = true`，就不再去下一个或收起。
- **`autocorrect = false`**：不更正单词，句首不变大写，引号不变弯。用户名、代码、编号这类框要写。`password` 的框总是没有，系统也只看到星号。
- 硬件键盘在所有系统上一样：方向键、Tab、Command 或 Control 的快捷键都是 `onKeyDown`；正在选字时按键归输入法。

### 跟着系统的文字大小

手机的“设置”里能调文字大小。`Lunivect::App` 会读它，把界面里所有的字一起放大或缩小（iOS 和 Android；桌面系统没有这个设置），应用不用写代码。要在自己的设置页里给一个选项，就关掉自动的，自己定：

```c
LnvAppDesc ad = lnv_app_desc_default();
LnvUi *ui = lnv_window_ui((LnvWindow *)my_window_ctx);
ad.prefs_flags |= LNV_APP_PREFS_NO_AUTO_FONT_SCALE; /* 建应用之前 */
(void)lnv_ui_set_font_scale(ui, 1.25f);             /* 所有的 fontSize 乘 1.25；0.5 到 3 */
```

- 倍率乘在用到 `fontSize` 的地方，属性本身不变：读回来仍是你写的数。
- **高度交给内容。** 写死的 `height` 不跟着变，字放大以后会被切掉；要一个最小的高度用 `minHeight`，长的内容放进 `ScrollView`。

### 自己处理手指

- **要留住一次拖动**，在 `onDragStart` 里设 `event->handled = true`，外面就不滚动，后面照常收到 `onDragMove` 和 `onDragEnd`。
- **画布一类从按下就开始画的控件**：写了 `onPointerDown` 的节点和自定义控件类不用等，按下马上收到。以 `ScrollArea` 为基类的除外：它自己就能滚动，手指按下先压着不发，要一按就能拖的地方用 `touch_drag` 说（[怎么自己做控件](07-custom-widgets.md) 7.8）。手指移动后外面要滚动时，它会收到 `onPointerCancel`；不想被打断就在按下时调用 `lnv_node_capture_pointer`。
- **自定义控件类**在 `event` 里收到 `LNV_UI_EVENT_PINCH` 或 `LNV_UI_EVENT_ROTATE` 的 `BEGIN` 时返回 `true`，就接管这两根手指，不用另外订阅。

## 3.11 文字：省略位置、两端对齐、装饰线与选中

`Text` 控件提供与底层排版一致的省略、对齐和装饰属性，也支持选中复制（`RFC-0045`）：

- **省略位置**：`textOverflow` 支持 `clip`、`ellipsis`、`ellipsisStart`、`ellipsisMiddle`（C 枚举复用 `LNV_TEXT_OVERFLOW_*`）。长文件名与路径常用 `ellipsisMiddle` 配 `maxLines = 1`。
- **两端对齐**：`Text` 与 `RichText` 均支持 `textAlign = "justify"`（`LNV_TEXT_ALIGN_JUSTIFY`），只拉开自动换行的非末行；控件框宽度变化时自动按最终宽度重新排版。
- **装饰线**：`Text` 支持 `textDecoration`（`underline`、`strikethrough`、`overline`，对应 `LNV_TEXT_*` 标志）、`textDecorationStyle`（`solid`、`dotted`、`thick`、`wavy`、`dashed`、`double`，对应 `LNV_TEXT_DECORATION_*`）与 `textDecorationColor`（默认透明，用文字前景色；仅改颜色只重画不重排）。
- **选中与复制**：给 `Text` 设 `selectable = true` 后，支持鼠标拖选、双击选词、三击选段、`Shift` 加点击/方向键/`Home`/`End` 延长选区、`Ctrl/Cmd+A` 全选、`Ctrl/Cmd+C` 复制、`onSelectionChange` 事件以及读屏软件的文本范围查询；与 `RichText` 共用同一套交互逻辑，且不进入 `Tab` 焦点顺序。窗口失去激活或打开右键菜单时选区保留，焦点移到同窗其他控件或文字内容改变时清除。
- **放进按钮或列表行时**：若内层 `Text` 设了 `selectable = true`，指针按下会由 `Text` 接管，外层按钮或列表行不会被点击或选中。
- **编程读写与复制选区**：自定义右键菜单里的“复制”可直接调用 `lnv_ui_text_get_selection`、`lnv_ui_text_set_selection`（`{ 0u, UINT32_MAX }` 表示全选）与 `lnv_ui_text_copy_selection`，对 `Text` 和 `RichText` 均适用。

```lnvl
--! lnvl 1
{ Column; gap = 8;
    { Text;
        text = "projects/assets/textures/hero_albedo_4k.png";
        maxLines = 1;
        textOverflow = "ellipsisMiddle";
        selectable = true;
    };
    { Text;
        text = "Spell check warning";
        textDecoration = { "underline" };
        textDecorationStyle = "wavy";
        textDecorationColor = "#DC3030";
    };
    { Text;
        text = "两端对齐会自动拉开非末行的词间空格与汉字间距，最后一行保持起点对齐。";
        textAlign = "justify";
        selectable = true;
    };
}
```

```c
LnvNode label;
LnvValue deco;
LnvTextRange sel;
if (lnv_node_create(ui, LNV_WIDGET_TEXT, &label) == LNV_OK) {
    (void)lnv_node_set_string(ui, label, LNV_PROP_TEXT, "build/output/release/app_v1.0.0.zip");
    (void)lnv_node_set_enum(ui, label, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE);
    (void)lnv_node_set_int(ui, label, LNV_PROP_MAX_LINES, 1);
    (void)lnv_node_set_bool(ui, label, LNV_PROP_SELECTABLE, true);
    deco = lnv_value_flags(LNV_TEXT_UNDERLINE);
    (void)lnv_node_set(ui, label, LNV_PROP_TEXT_DECORATION, &deco);
    (void)lnv_node_set_enum(ui, label, LNV_PROP_TEXT_DECORATION_STYLE, LNV_TEXT_DECORATION_WAVY);
    (void)lnv_node_set_color(ui, label, LNV_PROP_TEXT_DECORATION_COLOR, lnv_color8(220u, 48u, 48u, 255u));
    /* 全选并复制，例如响应自定义右键菜单 */
    sel.start_byte = 0u;
    sel.end_byte = UINT32_MAX;
    if (lnv_ui_text_set_selection(ui, label, sel) == LNV_OK &&
        lnv_ui_text_get_selection(ui, label, &sel) == LNV_OK &&
        sel.start_byte < sel.end_byte) {
        (void)lnv_ui_text_copy_selection(ui, label);
    }
}
```

## 3.12 动画：入场、退场、移动与共享元素

框架内置了声明式的入场、退场、位置移动和同名共享元素飞行（`RFC-0046`）。**必须显式调用一次 `lnv_ui_enable_motion(ui)` 才会生效**；不调用时，相关属性照常校验保存但不触发任何动画，**动效引擎代码也不会链接进最终程序，不占体积也没有每帧开销**。若设置了动效属性却忘了调用 `lnv_ui_enable_motion`，首次 `update` 会记录一条警告日志。

| 属性（`Control`） | 说明 |
| :--- | :--- |
| `enterMotion` | 入场组合标志：`fade`、`up`、`down`、`left`、`right`、`scale`、`appear`（`appear` 表示即使父节点在同一帧刚出现也播入场）。方向为移动方向，`left`/`right` 不随 RTL 翻转 |
| `exitMotion` | 退场组合标志：同上（`appear` 允许但无效果）。作用于 `lnv_node_destroy`（含 `when` 变假、`Repeat` 删行）、`visibility` 隐藏/折叠、弹出层关闭以及 `TabView`/`DockSpace` 切走的页；句柄、焦点、事件与绑定在销毁返回时即已断开，只保留画面淡出 |
| `moveMotion` | 排版后的位置或尺寸改变时用弹簧平滑滑过去，中途改目标保持速度连续（不含视口缩放与滚动平移） |
| `motionId` | 共享元素标识：同一视口、同一次 `update` 里一个同名节点消失、另一个出现时，新节点画在视口最上层从旧位置连同内容飞到新位置（如封面飞入详情页、标签选中下划线滑动） |
| `motionDuration` / `motionDistance` / `motionScale` / `motionBounce` | 入场/退场时长或移动弹簧响应时间（默认 `0ms`：入场 250 ms、退场 150 ms、移动 350 ms）、方向行程（默认 16 DIP）、缩放比例（默认 0.92）、弹簧回弹（`0..1`，默认 0 不过冲） |
| `motionStagger` | 写在**父节点**上：同一帧出现的第 *n* 个子节点晚 `n * motionStagger` 开始（最多 20 份） |

- **减少动画（`LnvSystemPrefs.reduced_motion`）**：开启后，入场与退场仅保留 `fade`（时长上限 150 ms），纯位移/缩放、`moveMotion` 和 `motionId` 共享元素飞行直接落到终点；样式规则里的 `transition` 保留颜色、画刷与 `opacity` 过渡，其余属性立即到位。`ProgressBar` 和 `StatusBar` 里不知道进度的那一截不再来回跑，留在中间慢慢变淡变浓（2 秒一轮），看得出还在进行。
- **截图与测试**：调用 `lnv_ui_finish_motion(ui)` 可立刻把全部进行中的入场、退场、移动和共享元素动画推到终点。
- **命中与布局**：命中测试和焦点始终按最终布局位置计算，不受动画中间帧位置影响。`ListView`/`TreeView`/`TableView` 回收行节点的增删移动画留待后续批次。

```lnvl
--! lnvl 1
{ Column; motionStagger = 40;
    { Repeat; items = bind "tasks"; key = "id";
        { Row;
            enterMotion = { "fade", "up" };
            exitMotion = { "fade" };
            moveMotion = true;
            { Text; text = bind "item.title"; };
        };
    };
}
```

```c
LnvNode list_box, card;
LnvValue flags, dur;
if (lnv_ui_enable_motion(ui) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_COLUMN, &list_box) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_PANEL, &card) == LNV_OK) {
    /* 写在父节点上：同一帧出现的子节点依次错开 40 ms */
    memset(&dur, 0, sizeof(dur));
    dur.type = LNV_VALUE_DURATION;
    dur.u.duration_ns = 40 * LNV_NS_PER_MS;
    (void)lnv_node_set(ui, list_box, LNV_PROP_MOTION_STAGGER, &dur);

    /* Flags 位顺序与元数据一致：0=fade, 1=up, 2=down, 3=left, 4=right, 5=scale, 6=appear */
    flags = lnv_value_flags(0x01u | 0x02u); /* fade | up */
    (void)lnv_node_set(ui, card, LNV_PROP_ENTER_MOTION, &flags);
    flags = lnv_value_flags(0x01u); /* fade */
    (void)lnv_node_set(ui, card, LNV_PROP_EXIT_MOTION, &flags);
    (void)lnv_node_set_bool(ui, card, LNV_PROP_MOVE_MOTION, true);
    (void)lnv_node_set_string(ui, card, LNV_PROP_MOTION_ID, "hero-card");
    (void)lnv_node_set_float(ui, card, LNV_PROP_MOTION_DISTANCE, 20.0f);
    (void)lnv_node_set_float(ui, card, LNV_PROP_MOTION_SCALE, 0.94f);
    (void)lnv_node_set_float(ui, card, LNV_PROP_MOTION_BOUNCE, 0.2f);
    (void)lnv_node_append(ui, list_box, card);
    /* 截图或确定性测试前立刻结束所有进行中的动效 */
    lnv_ui_finish_motion(ui);
}
```

### 移动、转、放大，不重新排版

每个节点都有 `translateX`、`translateY`（DIP）、`rotate`（度，顺时针）、`scale`（倍数），都是数，能绑定、能写进样式、能动画。它们只改画在哪里，旁边的东西不动，也不重新排版，所以每帧变也便宜；点击和读屏跟着画面走。

```lnvl
--! lnvl 1
{ Theme;
    name = "Cards";
    base = "light";
    rules = {
        ["Panel.card"] = { translateY = 0, scale = 1, transition = { duration = 160, easing = "easeOut" } },
        ["Panel.card:hover"] = { translateY = -4, scale = 1.02, transition = { duration = 120, easing = "easeOut" } },
    };
}
```

```c
static void spin(LnvUi *ui, LnvNode icon) /* 转一圈半：rotate 是数，不会像矩阵那样抄近路 */
{
    const LnvValue turned = lnv_value_float(540.0f);
    (void)lnv_node_animate_to(ui, icon, LNV_PROP_ROTATE, &turned, 600 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_STANDARD), NULL);
    (void)lnv_node_set(ui, icon, LNV_PROP_ROTATE, &turned); /* 放完以后留在那里；要写在后面，写在前面就不动了 */
}
```

- 次序固定：先平移，再旋转，再缩放，最里面是 `transform`，都绕 `transformOrigin`（默认正中）。要斜切、两个方向不同的缩放，才用 `transform`。
- 从右到左的界面里 `translateX` 也是正数向右。
- 要改变占的地方，用 `width`、`margin` 和 `moveMotion`。

## 3.13 工作台：`DockSpace`、菜单栏、工具栏与状态栏

桌面工作台控件（`LNV_WIDGETS_PRO`，头文件 `lunivect/ui_pro.h` 与 `lunivect/ui_workbench.h`）的常用约定（`RFC-0028` §8.5）：

- **`DockSpace` 面板标题与图标**：
  - 初始图标填在 `LnvDockPanelDesc::icon_name`（先用 `lnv_ui_icon_register` 注册；未注册的名字不画图但仍保留图标位；标签窄到放不下图标加 24 DIP 文字时自动隐藏图标；`Ctrl+Tab` MRU 弹层也会显示该图标）。
  - 运行时可随时调用 `lnv_dock_space_set_panel_title`（例如文件另存后改名；传 `NULL` 或 `""` 清除自定义标题并回退显示 `panel_id`，浮动窗口通过可选的 `LnvUiHostServices::set_floating_window_title` 同步更新标题，标题不写入布局 JSON）、`lnv_dock_space_panel_title`（未设自定义标题时写出空串、长度 0）与 `lnv_dock_space_set_panel_icon`。
- **用鼠标拖标签不用写代码**：沿标签栏拖是换位置；拖到一组的内容上，中间出现左、右、上、下、中五个标记，四条边上还有整个窗口的，强调色盖住的就是放下以后面板占的地方；拖出窗口松开成为浮动窗，从浮动窗拖标签能停回来。手指长按开始，`Esc` 取消。
  - 布局变了发 `onLayoutChange`，在里面用 `lnv_dock_space_save_layout` 存下来，下次启动 `lnv_dock_space_load_layout` 读回。拖动中途不发，放回原处也不发。
  - 不想让面板出去：整个控件写 `allowFloating="false"`，或者给那个面板 `LnvDockPanelDesc::floatable = false`。
  - 浮动窗要有宿主才开得出来：`LnvApp` 已经接好；自己接窗口系统时填 `LnvUiHostServices` 的 `create_floating_window`、`destroy_floating_window`。
  - Linux 的 Wayland 不告诉程序窗口在哪里，所以那里能拖出来，不能从一个窗口拖到另一个，用菜单或键盘停回来。
- **三个描述符默认值函数**：构造数组项时不要直接 `memset` 清零，统一使用头文件里的内联助手：
  - `lnv_menu_model_item_default()`（`LnvMenuModelItem`）
  - `lnv_tool_bar_item_desc_default()`（`LnvToolBarItemDesc`）
  - `lnv_status_section_desc_default()`（`LnvStatusSectionDesc`——特别注意：`visible` 默认为 `true`，如果直接清零忘了设 `visible = true`，整段状态栏分区会看不见）
- **`onTabCloseRequested` 和 `onPanelClose` 是一回事**：`TabView` 的 `onTabCloseRequested`（`LNV_UI_EVENT_TAB_CLOSE_REQUESTED`）与 `DockSpace` 的 `onPanelClose`（`LNV_UI_EVENT_PANEL_CLOSE`）语义完全相同——两者都在用户点击关闭钮、中键或按关闭快捷键时发出请求，**控件不会自动删掉页或面板**，由应用在回调里确认未保存内容后再决定是否销毁页或调用 `lnv_dock_space_remove_panel`。因已有代码在使用，两个事件名都保留。
- **菜单助记键与内置翻译文案**：`Menu` 与 `MenuBar` 均支持标题中用 `&` 标出的助记键（唯一匹配直接触发，重复匹配在候选间循环；无助记键的项按首字母导航），下划线仅在由键盘打开菜单时绘制。要显示 `&` 本身就写 `&&`；后面是空格的 `&` 不用改，`Save & Exit` 照原样显示。**文件名、歌名这类不是自己写的文字放进 `MenuItem` 之前，把每个 `&` 换成 `&&`**，否则 `R&D` 会显示成 `RD`。`ToolBar` 与 `CommandPalette` 的提示文本已纳入内置表（`LNV_UI_STR_TOOLBAR_MORE`、`LNV_UI_STR_PALETTE_PROMPT`、`LNV_UI_STR_PALETTE_EMPTY`、`LNV_UI_STR_PALETTE_COUNT`、`LNV_UI_STR_PALETTE_SEARCH`），可通过 `lnv_ui_set_string_overrides` 覆写。

```c
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

LnvNode dock, content, tb, sb;
LnvDockPanelDesc pd;
LnvMenuModelItem file_items[1], top_menus[1];
LnvMenuModel *menu = NULL;
LnvToolBarItemDesc tb_items[1];
LnvStatusSectionDesc sb_secs[1];
char title_buf[128];
size_t title_len = 0u;

/* 1. DockSpace：面板图标、运行时修改与查询标题 */
if (lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_PANEL, &content) == LNV_OK) {
    pd = lnv_dock_panel_desc_default();
    pd.panel_id = "doc-1";
    pd.title_utf8 = "untitled.txt";
    pd.icon_name = "file";
    pd.content = content;
    if (lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f) == LNV_OK) {
        (void)lnv_dock_space_set_panel_title(ui, dock, "doc-1", "notes.md");
        (void)lnv_dock_space_set_panel_icon(ui, dock, "doc-1", "edit");
        if (lnv_dock_space_panel_title(ui, dock, "doc-1", title_buf, sizeof(title_buf), &title_len) == LNV_OK) {
            LNV_UNUSED(title_buf);
            LNV_UNUSED(title_len);
        }
    }
}

/* 2. 三个默认值助手（尤其是 StatusBar 的 visible = true） */
file_items[0] = lnv_menu_model_item_default();
file_items[0].kind = LNV_MENU_MODEL_COMMAND;
file_items[0].command_name = "file.save";

top_menus[0] = lnv_menu_model_item_default();
top_menus[0].kind = LNV_MENU_MODEL_SUBMENU;
top_menus[0].label_utf8 = "&File";
top_menus[0].children = file_items;
top_menus[0].child_count = 1u;
if (lnv_menu_model_create(ctx, top_menus, 1u, &menu) == LNV_OK) {
    lnv_menu_model_destroy(menu);
}

if (lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK) {
    tb_items[0] = lnv_tool_bar_item_desc_default();
    tb_items[0].command_name = "file.save";
    (void)lnv_tool_bar_set_items(ui, tb, tb_items, 1u);
}

if (lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK) {
    sb_secs[0] = lnv_status_section_desc_default(); /* visible 默认为 true */
    sb_secs[0].section_id = "encoding";
    sb_secs[0].text_utf8 = "UTF-8";
    sb_secs[0].align = LNV_STATUS_ALIGN_END;
    (void)lnv_status_bar_set_sections(ui, sb, sb_secs, 1u);
}
```

## 3.14 动图（`AnimatedImage`）与按封面配色

实验性接口（`RFC-0049`）提供按需链接的 GIF / WebP 解码器、逐帧合成的 `LnvImageAnimation`、主色/强调色提取，以及独立的 `AnimatedImage` 控件（需单独调用 `lnv_ui_register_widget_animated_image` 登记，未调用时不占体积）。

### 放一张会动的图

通过纯头文件桥接 `lunivect/image_ui.h`，把 `LnvImageAnimation` 直接交给 `AnimatedImage`，控件负责逐帧定时、脏区域上传、减少动画停首帧、设备丢失恢复以及销毁动画对象：

```c
#include "lunivect/image.h"
#include "lunivect/image_ui.h"

const uint8_t *file_bytes = NULL;
size_t file_size = 0u;
const LnvImageCodec *codecs[2];
LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
LnvImageAnimation *anim = NULL;
LnvNode img = {0u};

codecs[0] = lnv_image_codec_gif();
codecs[1] = lnv_image_codec_webp();
ad.codecs = codecs;
ad.codec_count = 2u;

(void)lnv_ui_register_widget_animated_image(ui);
if (file_bytes != NULL &&
    lnv_image_animation_create(ctx, file_bytes, file_size, &ad, &anim) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &img) == LNV_OK &&
    lnv_animated_image_set(ui, img, anim) == LNV_OK) {
    anim = NULL; /* 现在归控件，换图片或节点销毁时由它销毁 */
}
lnv_image_animation_destroy(anim); /* 没交出去的自己销毁；NULL 也可以 */
```

- **`file_bytes` 要留到动画销毁以后**：帧是一边放一边解的，文件的内容没有复制。交给控件以后，就是留到换图片或者节点销毁。

- 时间从第一次画出来时开始算。隐藏、滚出去、窗口不画的时候停住，再看见时接着放。
- `playing` 关掉就停在这一帧，`playbackSpeed` 是 0.1–10。只播有限次的图放完后发 `onFinish`，停在最后一帧。
- 系统设了减少动画时停在第一帧；应用把 `playing` 从 `false` 改成 `true`（用户点了播放）就照常放。
- 帧也可以自己给（精灵图、自己画的）：填 `LnvUiFrames` 交给 `lnv_animated_image_set_frames`。`next` 给出的像素在它给下一帧之前要一直留着，控件不另存一份；`user` 用来认出是不是同一个来源，两个来源的 `user` 不能一样。

### 按封面给界面配色

`lnv_image_main_colors` 和 `lnv_image_accent_color` 不依赖任何解码器，可直接从解码好的不预乘 RGBA8 封面图中挑出符合 3:1 对比度的强调色，交给内置主题：

```c
const uint8_t *cover_rgba = NULL;
uint32_t cover_w = 0u, cover_h = 0u;
LnvImageColor palette[6];
uint32_t count = 0u;
LnvColor8 bg = lnv_color8(24u, 26u, 32u, 255u);
LnvColor8 accent = lnv_color8(59u, 130u, 246u, 255u);

if (cover_rgba != NULL &&
    lnv_image_main_colors(cover_rgba, cover_w, cover_h, cover_w * 4u, palette, 6u, &count) == LNV_OK) {
    LnvBuiltinThemeOptions opt = lnv_builtin_theme_options_default();
    LnvTheme *theme = NULL;
    if (lnv_image_accent_color(palette, count, bg, &accent)) {
        opt.accent = accent;
    }
    if (lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, &opt, &theme) == LNV_OK) {
        (void)lnv_ui_set_theme(ui, theme);
        lnv_theme_release(theme);
    }
}
```

## 3.15 吸顶（`sticky` 与 `ListView.header_of`）

实验性接口（`RFC-0050`）提供两套吸顶办法：普通滚动页里的 `sticky` / `stickyOffset`，以及虚拟化长列表里的 `LnvListViewDelegate.header_of`。

### 设置页的分组标题（`ScrollView`）

把每一组包在一个 `Column` 里，标题写 `sticky = "top"`（用 `stickyOffset` 可以离上边远一点）。标题停在上边，这一组滚完时跟着走；底部的操作条写 `sticky = "bottom"`。旁边的导航栏也一样：放在 `Row` 里，写 `vAlign = "start"` 和 `sticky = "top"`。

```c
LnvNode sv = {0u}, page = {0u}, section = {0u}, title = {0u};
if (lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_COLUMN, &page) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_COLUMN, &section) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK) {
    (void)lnv_node_set_enum(ui, title, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP);
    (void)lnv_node_set_float(ui, title, LNV_PROP_STICKY_OFFSET, 0.0f);
    (void)lnv_node_append(ui, section, title);
    (void)lnv_node_append(ui, page, section);
    (void)lnv_node_append(ui, sv, page);
}
```

- **标题要有自己的 `background`**：内容从它底下滚过去，没有背景会透出来。
- 只看离它最近的那个滚动控件，而且那要是一个能竖着滚的 `ScrollView`。中间隔着 `ListView`、`ScrollArea`、只能横着滚的 `ScrollView` 时没有效果。
- 停住时画在兄弟的上面，点击也先问它；`zIndex` 不同的还是按 `zIndex`。用 Tab 和方向键移动焦点时，页面会滚到焦点看得见的地方，并且躲开停住的标题和底栏。

### 联系人列表的分组标题（`ListView`）

长列表里分组标题就是模型中的普通一行（通过 `view_type` 与联系人行区分）。在 `LnvListViewDelegate` 里填上 `header_of`，返回 `index` 所属分组标题的行号（标题本身返回自己，不属于任何分组返回 `LNV_LIST_NO_INDEX`）：

```c
static uint32_t contact_header_of(const LnvListModel *model, uint32_t index, void *user)
{
    const uint32_t *group_starts = (const uint32_t *)user; /* 每组标题所在行号（升序） */
    (void)model;
    if (group_starts == NULL) return LNV_LIST_NO_INDEX;
    /* 示例：按分组起点二分或直接返回所在组标题行号（<= index） */
    return index >= group_starts[1] ? group_starts[1] : group_starts[0];
}
```

```c
LnvNode contacts = {0u};
if (lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &contacts) == LNV_OK) {
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    del.header_of = contact_header_of;
    /* 再填 create_item / bind_item / user 后交给 lnv_list_view_set_delegate */
    (void)del;
}
```

- 标题那一行同样要有背景。
- 停住的就是那一行自己的节点，选中、焦点和里面的状态都在；下一组的标题上来时把它顶走，不会重叠。
- `header_of` 每次更新只问十几行，但要快：分组很多时先把每组开头的行号存成数组，用二分查找。
- 仅用于单列竖排 `ListView`；横向列表和网格模式（`minTileExtent > 0`）不会调用 `header_of`。

## 3.16 粒子（`LnvParticles` 与 `ParticleView`）

实验性接口（`RFC-0051`）把粒子池（`render2d_particles.h`）和独立控件 `ParticleView` 分开：不用时不链接，不增加体积；需要时可挂在 `ParticleView` 里自动走时间，也可在自己写的控件里直接推进和绘制。

### 撒彩纸

`ParticleView` 默认 `hitTestVisible = false`（盖在按钮上方不挡点击），读屏跳过。用 `lnv_particle_style_confetti()` 配好彩纸池，需要庆祝时调 `lnv_particle_view_burst`：

```c
LnvParticleStyle ps = lnv_particle_style_confetti();
LnvParticles *confetti = NULL;
LnvNode pv = {0u};

(void)lnv_ui_register_widget_particle_view(ui);
if (lnv_particles_create(ctx, 256u, 1u, &ps, &confetti) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK &&
    lnv_particle_view_set(ui, pv, confetti, true) == LNV_OK) {
    confetti = NULL; /* 交由控件在换池或销毁时自动释放 */
    (void)lnv_particle_view_burst(ui, pv, lnv_vec2(160.0f, 120.0f), 80u);
}
lnv_particles_destroy(confetti); /* 未交出时自行释放；NULL 安全 */
```

- 粒子都消失以后，`ParticleView` 不再要帧（不耗电），发一次 `onFinish`。有 `rate` 的（雪）一直在出生，不会结束，也不发。
- 系统设了“减少动画”时不画，下一次更新就发 `onFinish`，等着它的流程不会卡住。飞到一半才设的也一样。所以别在 `onFinish` 里马上再放一次：那时会一帧接一帧地发；要一直有的用 `rate`。
- 控件淡出时，自己的粒子（`take` 是 `true`）跟着淡出。应用的粒子，还有用应用的图片画的，控件一销毁就不再画：销毁控件以后可以马上销毁它们。

### 背景里飘雪

把 `area` 铺满整个窗口（一片雪只落两百来个 DIP，在半空淡入、淡出），先推进几秒，让第一帧就到处都有雪，再交给放在底层的 `ParticleView`：

```c
LnvParticleStyle snow_style = lnv_particle_style_snow();
LnvParticles *snow = NULL;
LnvNode bg_pv = {0u};

snow_style.area = lnv_rect(0.0f, -60.0f, 800.0f, 600.0f);
if (lnv_particles_create(ctx, 512u, 42u, &snow_style, &snow) == LNV_OK &&
    lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &bg_pv) == LNV_OK) {
    lnv_particles_advance(snow, 6000000000LL); /* 预推进 6 秒 */
    if (lnv_particle_view_set(ui, bg_pv, snow, true) == LNV_OK) {
        snow = NULL;
    }
}
lnv_particles_destroy(snow);
```

### 一句话变成另一句

用 `lnv_particle_homes_from_text`（`render2d_text.h`）把两段排好的文字采样成目标点；先后传给 `lnv_particles_set_homes`，原有的粒子飞向新的字，颜色和大小一起变过去，个数取两者中大的，不会突然多出来或者消失。`gravity`、`turbulence` 不是 0，或者用 `RECT`、`IMAGE` 又设了 `spin`、`tumble` 时，它们到了也停不下来，会一直要帧：

```c
LnvTextEngine *te = NULL;
LnvTextLayout *first_layout = NULL;
LnvTextLayout *second_layout = NULL;
LnvParticleStyle morph_style = lnv_particle_style_default();
LnvParticles *morph = NULL;
LnvParticleHome homes[1024];
uint32_t hcount = 0u;

morph_style.size_min = 3.0f;
morph_style.size_max = 3.0f;
morph_style.home_time = 0.6f;
if (te != NULL && first_layout != NULL && second_layout != NULL &&
    lnv_particles_create(ctx, 1024u, 7u, &morph_style, &morph) == LNV_OK) {
    if (lnv_particle_homes_from_text(te, first_layout, lnv_vec2(0.0f, 0.0f), 3.0f, homes, 1024u, &hcount) == LNV_OK) {
        (void)lnv_particles_set_homes(morph, homes, hcount);
    }
    if (lnv_particle_homes_from_text(te, second_layout, lnv_vec2(0.0f, 0.0f), 3.0f, homes, 1024u, &hcount) == LNV_OK) {
        (void)lnv_particles_set_homes(morph, homes, hcount);
    }
    lnv_particles_destroy(morph);
}
```

### 在自己写的控件里直接用 `LnvParticles`

不经过 `ParticleView` 时，在自己的控件的 `LNV_UI_EVENT_TIMER` 里推进粒子并定下一次，在 `draw` 里以控件左上角为原点画。撒的时候调 `my_spark_start`，第一次定时从那里开始：

```c
typedef struct MySparkState {
    LnvParticles *pool;
    int64_t last_ns;
} MySparkState;

static bool my_spark_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    MySparkState *st = (MySparkState *)self->state;
    if (ev->type != LNV_UI_EVENT_TIMER || ev->args == NULL) return false;
    if (((const LnvTimerEventArgs *)ev->args)->id != 1u) return false;
    if (st->pool != NULL && !lnv_particles_at_rest(st->pool)) {
        int64_t now = lnv_ui_time_ns(self->ui);
        int64_t dt = st->last_ns > 0 ? (now - st->last_ns) : 0;
        if (dt > 100000000LL) dt = 100000000LL;
        st->last_ns = now;
        lnv_particles_advance(st->pool, dt);
        lnv_node_invalidate_render(self->ui, self->node);
        if (!lnv_particles_at_rest(st->pool)) {
            (void)lnv_widget_set_timer(self, 1u, now + 16000000LL);
        }
    }
    return true;
}

static void my_spark_start(const LnvWidgetSelf *self, LnvVec2 at)
{
    MySparkState *st = (MySparkState *)self->state;
    if (st->pool == NULL || lnv_particles_burst(st->pool, at, 40u) == 0u) return;
    st->last_ns = lnv_ui_time_ns(self->ui);
    (void)lnv_widget_set_timer(self, 1u, st->last_ns);
}

static void my_spark_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const MySparkState *st = (const MySparkState *)self->state;
    if (st->pool != NULL) {
        lnv_particles_draw(st->pool, canvas, lnv_vec2(bounds.x, bounds.y));
    }
}
```

## 3.17 倾斜和翻面的卡片、倒影（`TiltView` 与 `MirrorView`）

实验性接口（`RFC-0053`）。两个控件都单独登记，不登记就不在程序里。

![封面流、倒影和翻到一半的卡片](images/ui-tilt.png)

### 随鼠标倾斜的卡片

把卡片放进 `TiltView`，写 `pointerTilt`（度）。鼠标移到上面时朝它倾斜，离开后慢慢回正；回正以后不再要帧。触摸和“减少动画”时没有它。

```c
LnvNode tilt = {0u}, card = {0u}; /* card：已有的卡片 */
(void)lnv_ui_register_widget_tilt_view(ui);
if (lnv_node_create(ui, LNV_WIDGET_TILT_VIEW, &tilt) == LNV_OK) {
    (void)lnv_node_set_float(ui, tilt, LNV_PROP_POINTER_TILT, 10.0f);
    (void)lnv_node_append(ui, tilt, card);
}
```

### 翻过来看背面

第二个孩子是背面，翻过去时不是左右反的。大小取两面中大的；第三个起的孩子不显示，也不算大小。

```c
LnvNode flip = {0u}, front = {0u}, back = {0u}; /* front、back：已有的两面 */
LnvValue half = lnv_value_float(180.0f);
if (lnv_node_create(ui, LNV_WIDGET_TILT_VIEW, &flip) == LNV_OK) {
    (void)lnv_node_append(ui, flip, front);
    (void)lnv_node_append(ui, flip, back);
    /* 0.45 秒转到背面。先开始动画，再写它停下以后的值；转回来一样，目标是 0 */
    (void)lnv_node_animate_to(ui, flip, LNV_PROP_ROTATE_Y, &half, 450000000LL, lnv_easing_preset(LNV_EASE_EASE_IN_OUT), NULL);
    (void)lnv_node_set_float(ui, flip, LNV_PROP_ROTATE_Y, 180.0f);
}
```

- 看不见的那一面不画、不能点、不能用 Tab 走到，读屏也不念。焦点原来在正面里的，翻过去时移到背面第一个能聚焦的控件；背面没有的话焦点清掉。
- 歪着的按钮照样点得准：点击、悬停、拖动落在看得见的位置上。菜单、下拉框和输入法的窗口也跟着看得见的位置走。
- `rotateX`、`rotateY` 是度，`perspective` 是眼睛离多远（DIP），小的更夸张，0 是没有透视。都是 0 度时和普通容器画得一样，字不会变软。
- 几张卡片的前后由 `zIndex` 定，不会互相穿插。
- 卡片歪过去以后空出来的地方，仍然点到 `TiltView` 自己，和别的容器一样。卡片叠着、要点得到后面那张的，写 `lnv_node_set_bool(ui, tilt, LNV_PROP_HIT_TEST_VISIBLE, false)`；里面的按钮照样能点。
- 换面不播 `enterMotion` 和 `exitMotion`。

封面流就是一排 `TiltView`：中间的 0 度，左边的 `rotateY` 是负的，右边的是正的；选中的换了，就用上面的办法把几张卡片的 `rotateY` 一起转过去。

### 倒影和缩略图

`MirrorView` 把另一个控件再画一遍，内容变了它也跟着变，不占显存。不能点，读屏不念。

```c
LnvNode mirror = {0u}, cover = {0u}; /* cover：高 150 的封面 */
LnvFilterOp fade = lnv_filter_fade(lnv_vec2(0.0f, 60.0f), lnv_vec2(0.0f, 150.0f)); /* 上边透明，下边不透明 */
LnvValue v;
(void)lnv_ui_register_widget_mirror_view(ui);
if (lnv_node_create(ui, LNV_WIDGET_MIRROR_VIEW, &mirror) == LNV_OK) {
    (void)lnv_mirror_view_set_source(ui, mirror, cover);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_scale(1.0f, -1.0f); /* 上下翻，绕中心 */
    (void)lnv_node_set(ui, mirror, LNV_PROP_TRANSFORM, &v);
    v = lnv_value_filters(&fade, 1u);            /* 滤镜在翻以前，所以这里靠近封面的是下边 */
    (void)lnv_node_set(ui, mirror, LNV_PROP_FILTER, &v);
}
```

- 在 `.lnvl` 里只能写控件和它的大小，照着谁要在 C 里用 `lnv_mirror_view_set_source` 设：模板里没有“另一个控件”这种值。
- 自己不写大小时和源一样大；写了就按 `fit` 缩放，任何大小都清楚。
- 代价是把那个控件再画一遍：整个窗口的缩略图不要放十几个。
- 源自己的位置、`transform`、`opacity` 和正在走的动画不算，里面的都算。
- 放在自己的源里时要写大小，不写就是 0 × 0。画里的画只画两层。
- 源藏起来、从界面里拿出来、被销毁、在别的窗口里时什么也不画。

## 3.18 液态玻璃（`GlassView`）

实验性接口（`RFC-0054`）。单独登记，不登记就不在程序里。

![玻璃卡片、连在一起的按钮、更透的按钮和放大镜](images/ui-glass.png)

`GlassView` 是一块玻璃：背后的画面模糊以后透出来，边上像透镜一样弯，有高光和影子。里面放什么都行，排法和 `Stack` 一样。

玻璃给**浮在内容上面的那一层**用：工具条、播放按钮、浮动的卡片。不要给列表的每一行，也不要一层玻璃叠一层。

### 一块玻璃

```c
LnvNode card = {0u}, text = {0u}; /* text：已有的内容 */
LnvValue round;
(void)lnv_ui_register_widget_glass_view(ui);
if (lnv_node_create(ui, LNV_WIDGET_GLASS_VIEW, &card) == LNV_OK) {
    memset(&round, 0, sizeof(round));
    round.type = LNV_VALUE_CORNER_RADII;
    round.u.radii = lnv_corner_radii(24.0f);
    (void)lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &round);
    (void)lnv_node_append(ui, card, text);
}
```

- **上面的字总是看得清**：背后太亮或者太暗的地方，玻璃自己变浓一点，直到和 `foreground` 的对比度够 4.5；本来就够的地方不动。所以要把文字的颜色写在 `GlassView` 上（或者用主题的），写在里面的文字上它不知道。
- **颜色**：不写时按文字的颜色选半透明的黑或白。`background` 写一个半透明的纯色就是有色玻璃；整个程序换一种，在主题里写令牌 `color.glass.regular` 和 `color.glass.clear`。
- **弯多少、多亮**：`lnv_glass_view_set_glass` 交一份 `LnvCanvasGlass`，从 `lnv_canvas_glass_default()` 开始改。小的玻璃自动薄一些，斜面不超过短边的四分之一。
- **影子**跟着玻璃走，会伸出控件的框，所以放在 `ScrollView` 里或者开了 `clip` 的容器边上时会被裁掉。

### 连在一起的按钮

把几块 `GlassView` 放进一个开了 `glassGroup` 的 `GlassView`。它自己不是玻璃，只负责把里面的一次画完；离得比 `glassMerge`（DIP）近的两块像水滴一样连起来。它没有排法，里面放一个 `Row`：

```lnvl
--! lnvl 1
{ GlassView;
    glassGroup = true;
    glassMerge = 16;
    { Row;
        gap = 6;
        { GlassView; cornerRadius = 22;
            { Button; variant = "ghost"; width = 44; height = 44; cornerRadius = 22; accessibleName = "Back"; { Icon; iconName = "chevron-left" } };
        };
        { GlassView; cornerRadius = 22;
            { Button; variant = "ghost"; width = 44; height = 44; cornerRadius = 22; accessibleName = "Add"; { Icon; iconName = "plus" } };
        };
    };
}
```

- 几层容器都行，不一定是直接的孩子。块与块之间的空处点得到后面的东西；中间的 `Row` 自己会挡住点击，要点得穿就给它写 `hitTestVisible = false`。
- 玻璃跟着孩子走：位置动画、`transform` 的缩放都跟着，连着的地方也跟着变。`glassMerge` 可以动画，从 0 开始就是慢慢流到一起。
- **能连的**是颜色、文字颜色、`glassStyle`、滤镜和 `lnv_glass_view_set_glass` 的数都一样的。不一样的分开画，靠得再近也不连。所以组里的按钮悬停时不要改 `background`，改里面按钮的底色，或者改大小。
- 转了角度的、半透明的、在 `ScrollView` 或者 `TiltView` 里面的、自己有 `filter` 的，各画各的，不连。正在渐显和渐隐的也是，播完就连上。
- 一次最多连 8 块，更多的每 8 块一组。

按下时变大、松手变回来，在主题里写过渡。按下里面的按钮时，外面的 `GlassView` 也是按下的状态：

```lnvl
--! lnvl 1
{ Theme;
    name = "Keys";
    base = "light";
    rules = {
        ["GlassView.key"] = {
            scale = 1,
            transition = { duration = 160, easing = "easeOut" },
        },
        ["GlassView.key:pressed"] = {
            scale = 1.12,
            transition = { duration = 90, easing = "easeOut" },
        },
    };
}
```

### 更透的、跟着鼠标的

- `glassStyle = "clear"`：少模糊、少着色，给照片和视频上面的按钮用，背后的画面还认得出来。对比度只保证到 3，够图标和大字，不够小字。
- `glassPointerLight = true`：鼠标在上面时，边上的高光朝着它转，离开后慢慢转回去；停下来以后不要帧。写在组上时整组一起转。触摸和“减少动画”时没有它。

### 和 `backdropFilter` 的关系

`backdropFilter` 只是把背后的画面过一遍滤镜，是平的毛玻璃，任何控件都有；`GlassView` 多了边上的折射、高光、影子、连在一起和自动看得清。给 `GlassView` 写 `backdropFilter`，就完全照写的来，**不再保证看得清**；要的话自己在最后加一个 `lnv_effect_legible`（[2.7](02-render2d-and-text.md)）。整个程序换一种模糊，在主题里写令牌 `material.glass`，后面的看得清还在。

### 代价

每一块（或每一组）要把背后画过的东西再画一遍、模糊一次。1920 × 1080 的页面，RTX 4070 Laptop，D3D11：一条 800 宽的工具条多 0.03 毫秒，20 块 240 × 160 的多 0.3 毫秒，CPU 上多 0.5 毫秒。没有显卡的机器上一条工具条要 5 毫秒，20 块要 27 毫秒。

一组按它的外框算：把散在整个窗口里的 20 块放进一个组，比分开画还贵一倍多。连不到一起的不要放进同一组。自己量用 `bench-ui-glass`。

### 减少透明

用户在系统里打开“减少透明效果”、主题是高对比度，或者程序编译时关掉了滤镜时，每一块变成不透明的 `color.surface`，加 1 DIP 的边框，不连，不用另外处理。

## 3.19 窗口材质

窗口的底可以交给系统画：主窗口带一点桌面壁纸的颜色，临时的面板能看到后面模糊的东西。用 `LnvApp` 时写一行：

```c
static LnvResult open_main_window(LnvApp *app, LnvWindow **out)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    wd.ui = true;
    wd.material = LNV_WINDOW_MATERIAL_MAIN;
    return lnv_window_create(app, &wd, out);
}
```

| 写什么 | 给什么窗口 | Windows 11 上是 | macOS 上是 |
|---|---|---|---|
| `LNV_WINDOW_MATERIAL_MAIN` | 主窗口 | 云母（Mica） | 窗口底的毛玻璃，很淡 |
| `LNV_WINDOW_MATERIAL_TABBED` | 标题栏里有标签页的 | 颜色重一点的云母（Mica Alt） | 标题栏的毛玻璃 |
| `LNV_WINDOW_MATERIAL_TRANSIENT` | 打开一会儿就关的面板 | 亚克力（Acrylic） | macOS 26 是液态玻璃，以前是弹出面板的毛玻璃 |

- 要 Windows 11 22H2（22621）以后，用 D3D11 或 D3D12；或者 macOS。别的系统和 Vulkan 上是普通窗口，**不算错误**；`lnv_window_material(window)` 说真正在用哪一种。
- 界面照常写，只是根控件不画主题的底色。你给根控件写了 `background`，就照画。上面放面板时用半透明的颜色，材质能透出来：深色主题用白色、不透明度 6% 左右，浅色主题用白色、60% 左右。
- 深浅跟着主题的 `window.background`，不跟着系统；标题栏一起跟着变。换成高对比度主题时，窗口变成不透明的底，换回来又有。
- 换一种：`lnv_window_set_material`，下一帧生效。创建时没有写材质的窗口以后不能加，返回 `LNV_ERR_PRECONDITION`。
- 自己画标题栏（`LNV_PLATFORM_WINDOW_CUSTOM_CHROME`）也行，圆角和阴影由系统画。
- 用户关掉透明效果、省电、窗口不在前面时，系统自己换成纯色，不用处理。
- 自己写 `callbacks.frame` 时，有材质就用全透明清屏，没有就用不透明的颜色：先问 `lnv_window_material`。
- 停靠布局里拖出去的浮动窗口是普通窗口。

不用 `LnvApp` 时有三件事：窗口带 `LNV_PLATFORM_WINDOW_TRANSPARENT`，交换链写 `LNV_GPU_ALPHA_PREMULTIPLIED`，再调用 `lnv_platform_window_set_material`；有 `LnvUi` 的话还要 `lnv_ui_set_window_ground(ui, true)`。能用哪几种看 `LnvPlatformCapsEx.window_materials`。

例子：[`examples/material-demo/main.c`](../../examples/material-demo/main.c)，四个窗口放在一起比。

### 不抢焦点的小窗口

歌词条、录音的小面板、取色器：用户点它的时候，前面那个程序还应该在前面，还能接着打字。

```c
static LnvResult open_lyrics(LnvApp *app, LnvWindow **out)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    wd.ui = true;
    wd.width = 480;
    wd.height = 96;
    wd.flags |= LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP | LNV_PLATFORM_WINDOW_BORDERLESS;
    return lnv_window_create(app, &wd, out);
}
```

- 按钮、滑块、悬停、滚轮照常；**键盘不来**，里面放了文字框也一样。真的要打字时调用 `lnv_platform_window_raise(lnv_app_platform(app), lnv_window_platform(w), NULL)`，用户点了别处键盘就还给别处，再要就再调一次。
- Windows、macOS 支持；别的系统上带这个标志创建会返回 `LNV_ERR_UNSUPPORTED`，先看 `LnvPlatformCapsEx.window_no_activate`。
- macOS 上它能显示在别的程序的全屏上面。

## 3.20 颜色：广色域和 HDR

实验性接口（`RFC-0055`）。普通的颜色叫 sRGB，`lnv_color8` 和 `"#RRGGBB"` 写的都是它。很多屏幕能显示更艳的颜色（Display P3），开了 HDR 还能比白更亮。什么都不写时，程序的窗口、颜色和图片都和以前一样。

| 我想要 | 写什么 | 普通屏幕上 |
|---|---|---|
| 手机、相机拍的照片颜色对 | 解码时 `color = lnv_image_color_srgb()` | 对 |
| 照片、界面用上屏幕有的全部颜色 | 窗口 `color = lnv_window_color_auto()`，图片 `lnv_image_color_wide()` | 和上一行一样 |
| 一个比 sRGB 更艳的强调色 | `lnv_value_color_wide(lnv_color_p3(…))` | 最接近的 sRGB 颜色 |
| HDR 视频 | 什么都不用写 | 亮的地方压下来，不发灰 |
| 自己画比白亮的高光 | `lnv_paint_wide(lnv_color_light(…))` | 白 |

拿不准就给窗口写 `lnv_window_color_auto()`：它自己看屏幕，换屏幕、开关 HDR 时跟着变，屏幕是普通的就是普通窗口，不多花什么。

### 只想让照片颜色对

iPhone 和很多相机的照片是 Display P3 或者 Adobe RGB 的，文件里带着说明。不看说明，颜色会发灰、发闷。解码时加一行：

```c
#include "lunivect/image.h"

static LnvResult load_photo(LnvContext *ctx, const void *file, size_t size, LnvImage *out)
{
    /* `file`：整个文件的内容。用完 lnv_image_free。 */
    LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    d.color = lnv_image_color_srgb();
    return lnv_image_decode(ctx, file, size, &d, out);
}
```

转换以后就是普通的 sRGB 像素，后面怎么用都不变，窗口也不用改。`LnvImageProviderDesc.color` 和 `LnvImageAnimationDesc.color` 是同一回事。

认得的说明：带矩阵的和灰度的 ICC 配置文件，PNG 的 `cICP`、`gAMA`、`cHRM`、`sRGB`。没有说明的就是 sRGB。只有查找表的 ICC（多半是打印机的）和坏的说明不管，按 sRGB 显示。想知道一个文件里有什么，用 `lnv_image_color_info`。

### 用上屏幕的全部颜色

窗口写一行：

```c
#include "lunivect/app.h"

static LnvResult open_window(LnvApp *app, LnvWindow **out)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    wd.title = "Photos";
    wd.ui = true;
    wd.color = lnv_window_color_auto();
    return lnv_window_create(app, &wd, out);
}
```

界面不用改：普通的颜色在这样的窗口里和原来一模一样。图片要留住 sRGB 之外的颜色，解码时换一个函数，建图时按它给的格式：

```c
#include "lunivect/image.h"
#include "lunivect/render2d.h"

static LnvResult make_photo(LnvContext *ctx, LnvRender2D *r2d, const void *file, size_t size, LnvRender2DImage *out)
{
    /* 给 Image 控件或者 lnv_canvas_draw_image。用完 lnv_render2d_image_destroy。 */
    LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    LnvRender2DImageDesc id;
    LnvWideImage im = lnv_wide_image_init();
    LnvResult r;
    d.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    r = lnv_image_decode_wide(ctx, file, size, &d, &im);
    if (r != LNV_OK) return r;
    memset(&id, 0, sizeof(id));
    id.size = (uint32_t)sizeof(id);
    id.width = im.width;
    id.height = im.height;
    id.format = im.format == LNV_IMAGE_PIXELS_RGBA16F ? LNV_RENDER2D_IMAGE_RGBA16F : LNV_RENDER2D_IMAGE_RGBA8;
    id.pixels = im.pixels;
    id.row_pitch = im.stride;
    if (im.max_light > 1.0f) r = lnv_render2d_image_create_hdr(r2d, &id, im.max_light, out);   /* 有比白亮的地方 */
    else r = lnv_render2d_image_create(r2d, &id, out);
    lnv_wide_image_free(&im);
    return r;
}
```

只有真的超出 sRGB 的图片才变成每像素 8 字节的浮点，别的仍是 4 字节。用图片提供者时写 `LnvImageProviderDesc.color = lnv_image_color_wide()`，取到的 `LnvImageReadyView.format` 说是哪一种，`lnv_image_provider_max_light` 说有多亮。

### 更艳的强调色

颜色和画笔的属性、主题的令牌都收 `lnv_value_color_wide`：

```c
#include "lunivect/core/color_ops.h"
#include "lunivect/ui.h"

static LnvResult orange_theme(LnvContext *ctx, LnvTheme *light, LnvTheme **out)
{
    /* 在浅色主题上换一个橙色的强调色。用完 lnv_theme_release。 */
    LnvThemeToken accent;
    LnvThemeDesc td;
    accent.name = "color.accent";
    accent.value = lnv_value_color_wide(lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.base = light;
    td.tokens = &accent;
    td.token_count = 1u;
    return lnv_theme_create(ctx, &td, out);
}
```

布局文件里照 CSS 的写法，凡是写 `"#RRGGBB"` 的地方都行：

```lnvl
--! lnvl 1
{ Column;
    gap = 8;
    { Panel; background = "color(display-p3 1 0.45 0.1)"; height = 40 };
    { Panel; background = "oklch(0.72 0.19 45 / 0.5)"; height = 40 };
}
```

- `lnv_color_p3` 的数和图片软件、CSS 里 P3 的数一样，0 到 1。`lnv_oklch_to_linear` 按明度、鲜艳程度、色相写，换色相时看上去一样亮。
- 底色、边框、`Text` 的字是这个颜色；开关、滑块、进度条这些控件里面画的、阴影和滤镜的颜色，是最接近的 sRGB。两种挨在一起，在广色域屏幕上能看出一点差别；要完全一样，两处都用 sRGB 的颜色。
- 布局里 `bind` 的表达式把颜色当字符串传，只传得出最接近的 sRGB；在 C 里用 `lnv_node_bind` 绑的是完整的。
- 从普通颜色过渡到这种颜色，和平常一样写 `transition`。

### 自己画高光

在 `Canvas` 或自己的控件里，亮度写成白的几倍：

```c
#include "lunivect/core/color_ops.h"
#include "lunivect/render2d.h"

static void draw_spark(LnvCanvas *canvas, LnvVec2 at, float radius) /* 中间是白的 4 倍亮，往外变成透明的橙色 */
{
    LnvColor white = lnv_color8_to_linear(lnv_color8(255u, 255u, 255u, 255u));
    LnvWideStop stops[2];
    LnvPaint p = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    p.kind = LNV_PAINT_RADIAL_GRADIENT;
    p.p0 = at;
    p.radius = radius;
    stops[0] = lnv_wide_stop(0.0f, lnv_color_light(white, 4.0f));
    stops[1] = lnv_wide_stop(1.0f, lnv_color_p3(1.0f, 0.45f, 0.1f, 0.0f));
    p = lnv_paint_wide_stops(p, stops, 2u);
    lnv_canvas_fill_ellipse(canvas, lnv_rect(at.x - radius, at.y - radius, 2.0f * radius, 2.0f * radius), &p);
}
```

- 一种颜色用 `lnv_paint_wide(color)`。凡是收 `LnvPaint` 的地方都行，包括文字的填充。
- 屏幕能到几倍，看它最亮多少、系统里把白设成多亮：最亮 1000 尼特、白是 200 尼特的能到 5 倍。更亮的颜色整体变暗到屏幕能到的亮度，色相不变，不用自己判断。
- `auto` 的窗口在画面里有比白亮的东西时才向系统要亮度，没有了过 2 秒还回去。界面的白不会跟着变亮。
- 高光要小。整片画成几倍亮，看的人会不舒服，屏幕也会自己压暗。

### 自己写 `callbacks.frame`

有 `color` 的窗口，`LnvAppFrame.target` 可能是一张浮点的中间纹理。把三个数传下去：

```c
#include "lunivect/app.h"

static bool on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    (void)user;
    rt = lnv_render2d_target_default();
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(16u, 18u, 24u, 255u);
    rt.content_scale = fr->scale;
    rt.time_ns = fr->present_time_ns;
    rt.encoding = fr->encoding;       /* 这三行；忘了的话画面明显偏暗 */
    rt.white_nits = fr->white_nits;
    rt.headroom = fr->headroom;
    if (lnv_render2d_begin(lnv_app_render2d(app), &rt, &canvas) != LNV_OK) return false;
    /* 画 */
    (void)lnv_render2d_end(lnv_app_render2d(app), canvas, fr->cmd);
    return false;
}
```

`Render3D` 传 `LnvR3dTarget.encoding`。自己建管线的，每帧看 `fr->format`：屏幕换了它会变。

### 窗口现在用的是什么

```c
#include "lunivect/app.h"

#include <stdio.h>

static void say_color(const LnvWindow *window)
{
    LnvWindowColorState s = lnv_window_color_state_init();
    if (lnv_window_color_state(window, &s) != LNV_OK) return;
    printf("%s, %.2f times white\n", s.active == LNV_DISPLAY_COLOR_HDR ? "HDR" : s.active == LNV_DISPLAY_COLOR_WIDE ? "wide" : "sRGB",
           (double)s.headroom);
}
```

运行时换一种用 `lnv_window_set_color`，`NULL` 是普通窗口。

### 代价和限制

- 现在只有 Windows 有（D3D11、D3D12、Vulkan）。别的系统上是普通窗口，**不算错误**，图片的 `lnv_image_color_srgb()` 哪里都有。
- 屏幕是普通的时候不多花显存和时间。广色域和 HDR 时，1920 × 1080 的窗口多 17 到 41 MB 显存，每帧多一遍全屏的转换。
- Windows 上要屏幕开着 HDR，或者开着“自动管理应用的颜色”（Windows 11 22H2 以后，部分屏幕有），系统才让程序用更多的颜色。只在屏幕的菜单里调成广色域、系统里没开的，仍然和以前一样偏艳。
- Android 上广色域从 8 起，HDR 从 15 起而且要用 Vulkan；GLES3 的设备只有广色域。
- 比白亮的图片用 `Image` 或 `lnv_canvas_draw_image` 画，会映射到屏幕的亮度；九宫格、图案、网格和粒子里只截断。
- 两块都超出 sRGB 的颜色紧挨着时，抗锯齿的边缘会略微暗一点。
- 不做：CMYK，Ultra HDR 照片的增益图（显示普通的那一层），杜比视界和 HDR10+ 的动态信息（按静态的放）。

例子：[`examples/color-demo/main.c`](../../examples/color-demo/main.c)，四种设置来回切换；画廊的 `Wide Color` 一页。

## 3.21 SVG 图标和插图

实验性接口（`RFC-0056`）。`.svg` 变成一份小的绘制数据，画的时候走普通的画布：放到多大都清楚，不生成位图，不占显存，屏幕换了缩放也不用重做。

| 我有 | 怎么做 | 程序里多了什么 |
|---|---|---|
| 一个文件夹的图标 | 编译时由 `lnv_add_svg` 编进程序 | 每个图标 0.2 到 0.6 KB，加约 19 KB 的绘制代码 |
| 一张插图 | 同样编进程序，交给 `Image` | 同上。图里有拉伸的径向渐变、蒙版、虚线时，各再加约 97、90、215 KB 的着色器（三个 GPU 后端合计） |
| 用户运行时打开的文件 | `lnv_svg_load`，要链接 `Lunivect::Ext::Svg` | 一共约 530 KB：上面这些全部，加读取代码 |

能编进程序的就编进程序：画不了的地方在编译时就知道，用户不会碰到。

### 一个文件夹的图标

`CMakeLists.txt` 里，写在 `add_executable` 后面：

```cmake
file(GLOB icons CONFIGURE_DEPENDS icons/*.svg)
lnv_add_svg(my-app HEADER icons.h PREFIX app_icon_ FILES ${icons})
```

文件夹里加了、改了、删了文件，下次编译时自己跟上。`icons.h` 里每个文件一个函数，名字跟着文件走：`arrow-left.svg` 是 `app_icon_arrow_left`。另有一个宏 `APP_ICON_LIST`，把它们全列出来，注册时不用一个个写：

```c
#include "icons.h"
#include "lunivect/drawing.h"
#include "lunivect/ui_workbench.h"

static LnvResult add_icons(LnvContext *ctx, LnvUi *ui)
{
    static const struct {
        const char *name;                                  /* the name of the file without ".svg" */
        LnvResult (*make)(LnvContext *ctx, LnvDrawing **out_drawing);
    } icons[] = {
#define ICON_ROW(name, make) {name, make},
        APP_ICON_LIST(ICON_ROW)
#undef ICON_ROW
    };
    LnvResult r = LNV_OK;
    size_t i;
    for (i = 0; r == LNV_OK && i < LNV_ARRAY_COUNT(icons); ++i) {
        LnvDrawing *drawing = NULL;
        r = icons[i].make(ctx, &drawing);
        if (r == LNV_OK) r = lnv_ui_icon_register_drawing(ui, icons[i].name, drawing, 0u);
        lnv_drawing_release(drawing);                      /* the UI keeps its own reference */
    }
    return r;
}
```

建好界面后叫一次。以后凡是写图标名字的地方都能用：`Icon`、`MenuItem`、`TabView`、停靠面板。名字和内置图标一样时，用你的。

```lnvl
--! lnvl 1
{ Row; gap = 8;
    { Icon; iconName = "arrow-left"; iconSize = 20 };
    { Button; accessibleName = "Delete"; { Icon; iconName = "trash"; iconSize = 16 } };
}
```

**颜色**：SVG 里写 `currentColor` 的地方跟着文字的颜色走，悬停、按下、禁用、换主题都不用管；写死的颜色不变，所以一个图标可以有一处是固定的橙色。Lucide、Feather、Tabler 这类图标本来就写着 `currentColor`。图标是黑色的（Material、Fluent 等），给 `lnv_add_svg` 加一句 `CURRENT black`，黑色就换成 `currentColor`；整套都只有一种颜色时，也可以注册时传 `LNV_ICON_FLAG_RECOLOR`。

**编译停下来了**：有 Lunivect 画不了的东西时，编译会停，并说明文件、行号和是什么：

```text
icons/badge.svg:3: error: text: text is not drawn; turn it into outlines in the drawing program (Inkscape: Path > Object to Path)
```

照它说的改文件。如果画出来少了这一处也没关系，加 `ALLOW text`。只想看看一批文件行不行，用命令行：`svgc check icons/a.svg icons/b.svg`。

不用 CMake 的工程自己运行 `svgc build icons/a.svg icons/b.svg -o icons.c --header icons.h --prefix app_icon_`，把两个文件加进工程。给 Android、iOS 编译时，`svgc` 要能在你这台电脑上运行，用 `-DLNV_SVGC=<svgc 的路径>` 告诉 CMake。

### 一张插图

同样编进程序，然后变成一张图片：

```cmake
lnv_add_svg(my-app HEADER pictures.h PREFIX app_picture_ FILES art/landscape.svg)
```

```c
#include "lunivect/drawing.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include "pictures.h"

static LnvResult add_picture(LnvContext *ctx, LnvRender2D *r2d, LnvUi *ui, LnvNode parent, LnvRender2DImage *out_image)
{
    /* `*out_image`: the caller destroys it with lnv_render2d_image_destroy, after the UI. */
    LnvNode image = {0u};
    LnvDrawing *drawing = NULL;
    LnvValue source;
    LnvResult r = app_picture_landscape(ctx, &drawing);
    if (r == LNV_OK) r = lnv_render2d_image_from_drawing(r2d, drawing, out_image);
    lnv_drawing_release(drawing);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_IMAGE, &image);
    if (r != LNV_OK) return r;
    memset(&source, 0, sizeof(source));
    source.type = LNV_VALUE_IMAGE;
    source.u.image = *out_image;
    r = lnv_node_set(ui, image, LNV_PROP_SOURCE, &source);
    if (r == LNV_OK) r = lnv_node_set_length(ui, image, LNV_PROP_WIDTH, lnv_length_dp(480.0f));
    if (r == LNV_OK) r = lnv_node_set_string(ui, image, LNV_PROP_ACCESSIBLE_NAME, "Mountains at a lake");
    if (r == LNV_OK) r = lnv_node_append(ui, parent, image);
    return r;
}
```

`Image` 的 `fit`、圆角、透明度都照常用。`lnv_canvas_draw_image` 也收它。插图里写了 `currentColor` 时，在 `Image` 里是这个控件的前景色，在 `lnv_canvas_draw_image` 里是黑色。

自己写的控件里不必绕图片这一圈，直接画，颜色也由你给：

```c
#include "lunivect/drawing.h"

static void draw_badge(LnvCanvas *canvas, const LnvDrawing *badge, LnvRect where, LnvColor8 text_color)
{
    LnvDrawingDrawDesc d = lnv_drawing_draw_desc_default();
    d.current = text_color;
    lnv_canvas_draw_drawing(canvas, badge, where, &d);
}
```

### 用户给的文件

运行时读 SVG 的代码默认不编。自己编 Lunivect 时配置加 `-DLNV_ENABLE_SVG=ON`；用装好的包时写 `find_package(Lunivect REQUIRED COMPONENTS App ExtSvg)`。程序链接 `Lunivect::Ext::Svg`：

```c
#include "lunivect/ext/svg.h"

static LnvResult open_svg(LnvContext *ctx, const void *file, size_t size, LnvDrawing **out_drawing, LnvStrBuf *out_said)
{
    /* `out_said`: what to tell the user; empty if the whole file is drawn. */
    static const char *const left[] = {
        "text", "filters", "pictures inside of it", "links to other files", "animation", "scripts",
        "patterns", "markers", "some styles", "some gradients", "blend modes", "broken data",
    };
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    uint32_t i;
    LnvResult r;
    desc.data = file;
    desc.data_size = size;
    r = lnv_svg_load(ctx, &desc, out_drawing, &report);
    lnv_strbuf_clear(out_said);
    if (r != LNV_OK) {
        (void)lnv_strbuf_append_cstr(out_said, r == LNV_ERR_LIMIT_EXCEEDED ? "This file is too large." : "This is not an SVG file that can be read.");
        if (report.line != 0u) (void)lnv_strbuf_appendf(out_said, " Line %u: %s", (unsigned)report.line, report.message);
        return r;
    }
    for (i = 0; i < (uint32_t)LNV_ARRAY_COUNT(left); ++i) {
        if ((report.left_out & (1u << i)) != 0u) (void)lnv_strbuf_appendf(out_said, "Not drawn: %s (line %u)\n", left[i], (unsigned)report.lines[i]);
    }
    return LNV_OK;
}
```

读得了但有画不了的地方时仍然是 `LNV_OK`，图里其余的都在，`report` 说少了什么。想要“少一处也不行”，给 `desc.flags` 写 `LNV_SVG_STRICT`。得到的 `LnvDrawing` 和上面两条路里的一样用。

文件来自别人也可以放心打开：不联网，不读别的文件，不运行脚本，不展开 XML 实体；大小、元素数、点数都有上限（`LnvSvgLimits`，默认文件 4 MB、65536 个元素、262144 个点），再怎么写的文件也会很快读完或者报错。大文件放在工作线程上读，`lnv_svg_load` 哪个线程都行。上限管的是读，画还是要画的：几万个点的图每一帧都要花时间，故意卷成螺旋的能让窗口卡住几秒。给来路不明的文件用时，把 `desc.limits.max_points` 调小，比如 65536：量过的 4900 张插图里，最大的一张是 38700 个点。

### 画得了什么，画不了什么

| 画 | 不画，会告诉你 |
|---|---|
| 路径、矩形、圆、椭圆、线、折线、多边形 | 文字：在绘图软件里转成轮廓 |
| 填充、描边、虚线、`paint-order` | 滤镜（模糊、阴影） |
| 线性和径向渐变，最多 16 段颜色 | 渐变里偏在一边的焦点：按居中画 |
| `g`、`use`、`symbol`、嵌套的 `svg`、`viewBox` | `pattern`、`marker`、`mix-blend-mode` |
| 裁剪、蒙版、透明度 | 嵌进去的位图、外部引用 |
| `style` 属性、`<style>` 里的类、id、元素选择器，`currentColor` | 动画、脚本、`@media`、没有写后备值的 `var()` |

压缩过的 `.svgz` 和不是 UTF-8 的文件不读。

### 图标怎样才清楚，要花多少

- 2 像素粗的线在 16、24 像素的图标里要对准像素：图标按原来的大小（24 画在 24 上）或整数倍画最锐利，16 像素画 24 的图标，线是 1.33 像素，边缘自然会柔和一点。这和浏览器一样。
- 图标画在小数位置时，左上角会对到最近的像素，不会因此发虚。
- 不用担心一屏有多少个图标：第一帧每个约 0.03 毫秒 CPU，以后大小和位置（整像素的移动不算）不变的，200 个一共不到 0.5 毫秒，和内置图标一样。大小一直在变的图标，每一帧都算第一帧。
- 想知道一张图要哪些着色器，用 `svgc info 图.svg`：`needs strokes` 就是有虚线，常常改成实线或者画成轮廓就省掉了。
- 半透明的前景色是逐个形状乘的：图标自己有两处重叠时，重叠的地方深一点。要整个图标一起变淡，用节点的 `opacity`。
- 100 KB 的插图第一帧约 1 毫秒，不变时每帧约 0.3 毫秒；几万个点的地图、等高线第一帧会到几十毫秒，而且太大，留不到下一帧，这种图先导出成位图再用。

例子：[`examples/svg-demo/main.c`](../../examples/svg-demo/main.c)，把文件拖进窗口看它画成什么样、少了什么；画廊的 `SVG` 一页，它的图标在源码仓库（repository）的 `apps/gallery/svg/`。

下一步：[4. Layout 声明式布局与工具链](04-layout-workflow.md)。

## 3.22 三维画面（`Viewport3D`）

实验性接口（`RFC-0024` §5）。在 `Lunivect::Ext::Viewport3D` 里，单独登记；不用它的程序里没有它，也没有 3D 的那几个模块。

![一个亮着的场景，和叠在界面里的半透明的同一个场景](images/ui-viewport3d.png)

`Viewport3D` 把一个 `Scene3D` 的场景放进界面：像别的控件一样排、裁圆角、变透明，上面能盖按钮。场景变了它自己重画，**不变就不画**，也不要帧。看物体的转动、平移、远近它都做好了。

### 放一个模型

```cmake
target_link_libraries(my_app PRIVATE Lunivect::App Lunivect::Ext::Viewport3D Lunivect::Ext::ModelImport)
```

```c
#include "lunivect/app.h"
#include "lunivect/ext/model_import.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/ui_widgets.h"

typedef struct Model3D {
    LnvRender3D *r3d;
    LnvScene3D *scene;
    LnvS3dAsset asset;
} Model3D;

static LnvResult model3d_show(LnvApp *app, LnvUi *ui, LnvNode parent, const LnvFileSystem *files, Model3D *m)
{
    LnvModelImportOptions how = lnv_model_import_options_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode root = {0u}; /* no node */
    LnvS3dNode lamp = {0u};
    LnvNode view = {0u};
    LnvResult r = lnv_ui_register_widget_viewport3d(ui);
    if (r == LNV_OK) r = lnv_r3d_create(lnv_app_device(app), NULL, &m->r3d);
    if (r == LNV_OK) r = lnv_s3d_create(m->r3d, NULL, &m->scene);
    how.retain_mesh_cpu_copy = true; /* survives a reset of the graphics card */
    if (r == LNV_OK) r = lnv_model_import_fs(m->scene, files, "models/chair.glb", &how, &m->asset, NULL);
    sun.direction = lnv_vec3(-0.45f, -0.8f, -0.4f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    if (r == LNV_OK) r = lnv_s3d_node_create(m->scene, root, "sun", &lamp);
    if (r == LNV_OK) r = lnv_s3d_node_set_light(m->scene, lamp, &sun);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_VIEWPORT3D, &view);
    if (r == LNV_OK) r = lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_dp(360.0f));
    if (r == LNV_OK) r = lnv_node_set_string(ui, view, LNV_PROP_ACCESSIBLE_NAME, "Chair");
    if (r == LNV_OK) r = lnv_node_append(ui, parent, view);
    if (r == LNV_OK) r = lnv_viewport3d_bind(ui, view, m->scene, root); /* no node: the view has a camera of its own */
    return r;
}

/* Before the app is destroyed. The window may be there still. */
static void model3d_end(Model3D *m)
{
    lnv_s3d_destroy(m->scene);
    lnv_r3d_destroy(m->r3d);
}
```

- **给它大小**。它和图片不一样，自己没有大小：写 `height`，或者放在会拉伸的容器里。
- **给它灯**。没有灯时只有很弱的环境光，东西几乎是黑的。一个平行光就够看；金属要好看，再在 `lnv_viewport3d_set_config` 里给一个环境（`lnv_r3d_env_create_procedural_sky` 最省事）。
- 第一次有东西时，它自己退到能看全的地方，从右上方看。换了模型要再看全，调 `lnv_viewport3d_fit_bounds`。
- 用户拖进来的文件：文件系统用 `lnv_dir_file_system_create` 限在模型自己的文件夹里，这样 `.gltf` 旁边的 `.bin` 和贴图读得到，别处的读不到。整个例子在 `examples/model-viewer`：拖文件、换背景、播放动画、出错时说什么。

放在布局文件里也一样，场景还是用 `lnv_viewport3d_bind` 交给它：

```lnvl
--! lnvl 1
{ Stack; height = 360;
    { Viewport3D; id = "chair"; cornerRadius = 16; background = "#1C1F26"; accessibleName = "Chair" };
    { Button; text = "Buy"; hAlign = "end"; vAlign = "end"; margin = 12 };
}
```

`Viewport3D` 里面不能放孩子，要叠东西就像上面那样放进 `Stack`。没写 `background` 时后面的界面透出来。

### 用户能做什么

| | `controller = "orbit"`（默认） | `"panZoom"` |
|---|---|---|
| 左键拖，一根手指拖 | 绕着看的地方转 | 平移 |
| 右键、中键、Shift+左键拖 | 平移 | 平移 |
| 滚轮、触摸板、两根手指 | 远近，对着中间 | 远近，指着的地方不动 |
| 方向键 | 转（按住 Shift 是平移） | 平移 |
| `+` `-` | 远近 | 远近 |
| 双击、`Home` | 回到开始的样子 | 回到开始的样子 |

- `"none"`：什么都不做，一根手指归外面的滚动。镜头自己移动的游戏用这个，每次用 `lnv_viewport3d_set_camera` 交镜头。
- 松手以后会滑一小段；用户打开“减少动画”时没有，键盘和滚轮也一步到位。
- **右键菜单**：右键没有拖动就松开时，来的是 `LNV_UI_EVENT_CLICK`，`LnvClickEventArgs.button` 是 `LNV_BUTTON_RIGHT`。在那里开菜单；按下时就开的话，用户没法用右键平移。
- 触屏上它在 `ScrollView` 里时，一根手指在它上面归它。它占满整屏宽时，旁边留一条能滚的地方，或者用 `"none"`，点开再转。
- 读屏软件念 `accessibleName`，再说可以用方向键转。没有名字的三维画面，看不见的人不知道是什么。

### 什么时候会重画

节点、材质、灯、网格变了，镜头动了，大小变了，有动画在播。这些它自己都知道，**不用调什么**。只有两样要 `lnv_viewport3d_invalidate`：`lnv_viewport3d_set_render_hook` 里自己画的东西，和直接写进贴图里的新内容。

动画用界面的时钟播，它就负责一步步往前走，看不见时停，回来接着；不要再自己调 `lnv_s3d_update`：

```c
#include "lunivect/scene3d.h"

static void model3d_play(LnvScene3D *scene, LnvS3dAsset asset)
{
    LnvS3dClipPlayDesc how = lnv_s3d_clip_play_desc_init();
    LnvS3dClip clip;
    how.clock = LNV_ANIM_CLOCK_UI;
    how.loop = true;
    if (lnv_s3d_asset_clip_at(scene, asset, 0u, &clip) == LNV_OK) (void)lnv_s3d_clip_play(scene, clip, &how);
}
```

自己另有时钟的（跟着声音走、能暂停的游戏）照旧用别的时钟和 `lnv_s3d_update`，画面一样会跟着变。`renderMode = "continuous"` 是每帧都画，一般用不着。

### 点到了什么

`lnv_viewport3d_get_camera` 给出现在这张画面的镜头。用它把鼠标的位置变成一条射线，或者把一个三维的点变成界面里的位置，给它挂一个标签：

```c
#include "lunivect/ext/viewport3d.h"
#include "lunivect/ui_widgets.h"

#include <math.h>

static bool model3d_ray(LnvUi *ui, LnvNode view, LnvVec2 at, LnvVec3 *out_from, LnvVec3 *out_way)
{
    LnvR3dCamera c;
    const LnvRect box = lnv_node_bounds(ui, view);
    LnvVec3 d;
    float tall;
    int i;
    if (!(box.h > 0.0f) || lnv_viewport3d_get_camera(ui, view, &c) != LNV_OK) return false;
    tall = tanf(c.fov_y_rad * 0.5f);
    d = lnv_vec3((2.0f * at.x / box.w - 1.0f) * tall * c.aspect, (1.0f - 2.0f * at.y / box.h) * tall, -1.0f);
    for (i = 0; i < 3; ++i) { /* `view` turns and moves; its transpose turns back */
        const float *m = &c.view.m[i * 4];
        const float way = m[0] * d.x + m[1] * d.y + m[2] * d.z, from = -(m[0] * c.view.m[12] + m[1] * c.view.m[13] + m[2] * c.view.m[14]);
        if (i == 0) { out_way->x = way; out_from->x = from; }
        else if (i == 1) { out_way->y = way; out_from->y = from; }
        else { out_way->z = way; out_from->z = from; }
    }
    return true;
}
```

`at` 是控件里的位置，事件的 `position` 就是；控件有内边距或边框时先减掉。这是有透视的镜头的写法。求射线和三角形的交点要自己写。

### 代价和限制

- 画面先画在一张和控件一样大的图里（`msaaSamples` 4 时另有几张四倍的，同样大小的几个视图合用）。两秒没有重画，那几张大的就放掉，只留画好的这张，再动时重建。滚出视野、标签页没选中、折叠起来两秒以后放掉，窗口最小化时马上放掉；回来重画一次。
- 边缘默认每像素取 4 个样本；`msaaSamples = 1` 省显存，8 更细，机器做不到时自动降。
- 一个场景可以同时给几个 `Viewport3D`，各有各的镜头。场景先没了也行，画面就空了。
- 灯照得再亮也压到屏幕的白以内；HDR 窗口里没有更亮的三维高光。
- 显卡重置后它自己再画；场景里的网格要带 `LNV_R3D_MESH_RETAIN_CPU_COPY` 才回得来，贴图和环境要应用自己再建（`examples/model-viewer` 的 `on_event`）。

## 3.23 动画状态机：播放按钮、下拉刷新

实验性接口（`RFC-0058`，`lunivect/ui_machine.h`）。

一样东西有几种样子、换的时候好几处一起动、而且随时会被打断，就用它：播放按钮（暂停、播放、载入中、出错）、下拉刷新、点赞、提交按钮。写下**每个状态的样子、什么时候换、怎么动**，其余框架管：从正显示着的样子接着动，中途改主意不闪、不跳，速度接得上；该等的等，等完了自己走下一步。

只是鼠标移上去变个颜色，用样式里的 `:hover` 和 `transition`（3.2）；出现和消失用入场、退场，只动一次的用 `lnv_node_animate_to`（3.12）。

### 一个播放按钮

程序里先叫一次 `lnv_layout_enable_machines(ui)`，要在载入布局之前（只读编译好的 `.lnvlb` 的程序叫 `lnv_layout_enable_machines_binary(ui)`，小 125 KB）。然后在布局里任何节点上写 `machine`：

```lnvl
--! lnvl 1
{ Button; id = "play"; width = 48; height = 48; padding = 0; accessibleName = "Play or pause"; onClick = "togglePlay";
    { Stack; width = 24; height = 24;
        { Icon; id = "go"; iconName = "app.play"; iconSize = 24; opacity = 0; scale = 0.6; };
        { Icon; id = "pause"; iconName = "app.pause"; iconSize = 24; opacity = 0; scale = 0.6; };
    };
    machine = {
        states = {
            paused  = { ["go.opacity"] = 1; ["go.scale"] = 1; };
            playing = { ["pause.opacity"] = 1; ["pause.scale"] = 1; };
        };
        transitions = {
            { to = "playing"; when = bind "player.playing"; };
            { to = "paused"; };
        };
        timing = { duration = 160; easing = "easeOut"; };
    };
}
```

- 节点上写的是**平时的样子**，这里两个图标都看不见。状态里只写和平时不同的：`["go.opacity"] = 1` 是“`id` 叫 `go` 的那个，`opacity` 是 1”。`id` 在这个节点里面找；节点自己写 `["self.background"]`。
- 第一个状态就是开始时的，要别的写 `initial = "playing"`。
- `transitions` 从上往下看，第一条成立的就走。`{ to = "paused"; }` 没有条件，意思是“都不是就回到这里”。
- 应用只管数据：把模型里的 `player.playing` 改成真，图标就换。没有别的代码。
- 图标 `app.play`、`app.pause` 是应用自己登记的（3.21）。

刚显示出来时直接就是那个样子，不动；列表的行换了内容也一样，滚动时不会一路闪过去。

### 载入慢才转圈，出错抖一下

再加两个状态，数据换成一个字符串：

```lnvl
--! lnvl 1
{ Button; id = "play"; width = 48; height = 48; padding = 0; accessibleName = "Play or pause"; onClick = "togglePlay";
    { Stack; width = 24; height = 24;
        { Icon; id = "go"; iconName = "app.play"; iconSize = 24; opacity = 0; scale = 0.6; };
        { Icon; id = "pause"; iconName = "app.pause"; iconSize = 24; opacity = 0; scale = 0.6; };
        { Icon; id = "wrong"; iconName = "warning"; iconSize = 24; opacity = 0; };
        { Icon; id = "ring"; iconName = "app.ring"; iconSize = 24; opacity = 0; };
    };
    machine = {
        initial = "paused";
        states = {
            paused  = { ["go.opacity"] = 1; ["go.scale"] = 1; };
            playing = { ["pause.opacity"] = 1; ["pause.scale"] = 1; };
            loading = { ["ring.opacity"] = 1;
                        play = { { ["ring.rotate"] = { 0, 360 }; duration = 900; easing = "linear"; loop = true; essential = true; }; }; };
            failed  = { ["wrong.opacity"] = 1;
                        play = { { ["wrong.translateX"] = { 0, -6, 6, -4, 4, 0 }; duration = 400; }; }; };
        };
        transitions = {
            { to = "failed"; when = bind "player.status == 'failed'"; };
            { to = "loading"; when = bind "player.status == 'loading'"; };
            { to = "playing"; when = bind "player.status == 'playing'"; };
            { to = "paused"; };
        };
        timing = { duration = 160; easing = "easeOut"; ["ring.opacity"] = { delay = 150; }; };
    };
}
```

- `play` 是进状态时放的一段关键帧：几个值平均分（要自己定时刻，写 `{ { at = 0; value = 0 }; { at = 0.3; value = -6 }; { at = 1; value = 0 } }`），放一次；`times = 3` 放三次，`loop = true` 一直放。转圈要的是 `linear`，不然每圈都会顿一下。
- 给一个属性单独写时间：`["ring.opacity"] = { delay = 150; }`，没写的（时长、缓动）照外面的。载入在 150 毫秒以内完成，圈根本不会出现。
- **跟着数据走的，每条只写 `to`**，不写 `from`：现在是什么数据就是什么样子，从哪里来都对，漏不掉。

### 跟着手指：下拉刷新

“松手以后去哪”要看松手前在哪，这种才写 `from`。跟着手指的那个属性，值是绑定：在这个状态里它直接跟着，不加动画；松手离开这个状态时，从那一刻的位置、带着那一刻的速度接着走。

```lnvl
--! lnvl 1
{ Stack; id = "pull"; height = 240; clip = true;
    { Icon; id = "arrow"; iconName = "chevron-down"; iconSize = 24; hAlign = "center"; vAlign = "start"; margin = { 0, 16, 0, 0 }; opacity = 0; };
    { Icon; id = "ring"; iconName = "app.ring"; iconSize = 24; hAlign = "center"; vAlign = "start"; margin = { 0, 16, 0, 0 }; opacity = 0; };
    { Column; id = "list"; width = "fill"; height = "fill"; background = theme "color.surface";
        { Text; text = "Pull me down"; };
    };
    machine = {
        initial = "rest";
        states = {
            rest    = {};
            pulling = { ["list.translateY"] = bind "pull.distance"; ["arrow.opacity"] = 1; };
            armed   = { ["list.translateY"] = bind "pull.distance"; ["arrow.opacity"] = 1; ["arrow.rotate"] = 180; };
            busy    = { ["list.translateY"] = 56; ["ring.opacity"] = 1; onEnter = "refresh";
                        play = { { ["ring.rotate"] = { 0, 360 }; duration = 900; easing = "linear"; loop = true; essential = true; }; }; };
        };
        transitions = {
            { from = { "rest", "pulling" }; to = "armed"; when = bind "pull.held and pull.distance > 64"; };
            { from = { "rest", "armed" }; to = "pulling"; when = bind "pull.held and pull.distance <= 64"; };
            { from = "armed"; to = "busy"; when = bind "not pull.held"; };
            { from = "pulling"; to = "rest"; when = bind "not pull.held"; };
            { from = "busy"; to = "rest"; on = "refreshed"; };
        };
        timing = { duration = 200; ["list.translateY"] = { spring = { ratio = 0.9; stiffness = 320; }; }; };
    };
}
```

应用把手指的位置写进模型，刷新完了说一声 `lnv_node_machine_fire(ui, node, "refreshed")`：

```c
#include "lunivect/ui.h"
#include "lunivect/ui_machine.h"

typedef struct Pull {
    LnvStore *store;
    LnvNode node;      /* the Stack with the machine */
    float from_y;
    bool held;
} Pull;

static void pull_say(Pull *p, const char *path, LnvValue v) { (void)lnv_store_set(p->store, path, &v); }

/* lnv_node_on(ui, node, LNV_UI_EVENT_POINTER_DOWN, 0u, on_pull, &pull, NULL), and the same for _MOVE, _UP and _CANCEL */
static void on_pull(LnvUi *ui, LnvUiEvent *e, void *user)
{
    Pull *p = (Pull *)user;
    const float y = e->input != NULL ? e->input->u.pointer.y : 0.0f;
    if (e->type == LNV_UI_EVENT_POINTER_DOWN && e->input != NULL && lnv_node_capture_pointer(ui, p->node, e->input->u.pointer.pointer_id) == LNV_OK) {
        p->held = true;
        p->from_y = y;
    } else if (e->type == LNV_UI_EVENT_POINTER_UP || e->type == LNV_UI_EVENT_POINTER_CANCEL) {
        p->held = false;
    }
    pull_say(p, "pull.held", lnv_value_bool(p->held));
    if (p->held) pull_say(p, "pull.distance", lnv_value_float(y > p->from_y ? 0.6f * (y - p->from_y) : 0.0f));
}
```

- `onEnter = "refresh"` 叫 `lnv_ui_register_handler` 登记的处理函数，和 `onClick` 一样；也有 `onLeave`，也能写 `cmd "app.refresh"`。
- `on = "refreshed"` 等的就是那一声：发生了一下，不是一直成立的事。没有转换要它就当没说过。
- 弹簧 `ratio` 是 1 时不来回晃，越小越晃；`stiffness` 越大越快。跟手的东西松手以后用弹簧，曲线接不住速度。

### 换的条件和时间

一条转换里写了的条件要**都**成立：

| 写法 | 什么时候成立 |
|---|---|
| `when = bind "…"` | 表达式为真。也可以是 `param "x"` |
| `on = "名字"` | 应用叫了 `lnv_node_machine_fire(ui, node, "名字")` |
| `is = ":pressed"` | 节点自己正被按着；`:hover`、`:focused`、`:disabled` 等等，和样式里一样，连着写是都要 |
| `after = 600` | 在这个状态里待满 600 毫秒 |
| `after = "played"` | 这个状态的关键帧放完了 |

时间写在 `timing` 里是全部转换的；写在一条转换里只管那一条；`["id.属性"] = { … }` 只管一个属性。什么都没写是 200 毫秒、`standard`。例子：抖完以后自己回去是 `{ from = "failed"; to = "idle"; after = "played"; }`。

写错了编译时就说：没有这个状态、没有这个 `id`、永远轮不到的转换、走不到的状态、两个状态机抢同一个属性。会动的是 `width`、`height` 这种每帧都要重新排版的，也会提醒一句：换成 `scale`、`translateX`、`translateY`、`rotate`，或者用 `moveMotion`。编辑器里能补全状态名和 `id.属性`，能从 `to` 跳到状态。

### 写在 C 里

不用布局文件时，描述是一份常量，可以给任意多个节点用。不写 `transitions`，由应用说去哪个状态，也很常见。这里的按钮里面有两个图标，名字是 `go` 和 `pause`，平时的 `opacity` 都是 0：

```c
#include "lunivect/ui.h"
#include "lunivect/ui_machine.h"

static LnvResult play_machine(LnvContext *ctx, LnvMachine **out)
{
    const LnvValue one = lnv_value_float(1.0f);
    const LnvMachineSetter paused[] = {{"go", "opacity", one, NULL}, {"go", "scale", one, NULL}};
    const LnvMachineSetter playing[] = {{"pause", "opacity", one, NULL}, {"pause", "scale", one, NULL}};
    const LnvMachineState states[] = {{"paused", paused, 2u, NULL, 0u}, {"playing", playing, 2u, NULL, 0u}};
    LnvMachineDesc d = lnv_machine_desc_default();
    d.states = states;
    d.state_count = 2u;
    d.timing = lnv_machine_timing(160 * LNV_NS_PER_MS, LNV_EASE_EASE_OUT);
    return lnv_machine_create(ctx, &d, out);
}

static LnvResult play_use(LnvUi *ui, LnvNode button, LnvMachine *machine, bool playing)
{
    LnvResult r = lnv_node_set_machine(ui, button, machine); /* once; it is where it begins at once */
    if (r == LNV_OK) r = lnv_node_machine_go(ui, button, playing ? "playing" : "paused"); /* whenever it has changed */
    return r;
}
```

条件、输入、关键帧在 C 里也都有，完整的下拉刷新见 `RFC-0058` §8.2。换状态时节点收到 `LNV_UI_EVENT_MACHINE_CHANGED`，参数里有从哪里到哪里。

### 和别的一起用

- **谁说了算**：`lnv_node_animate` 的动画 ＞ 状态机 ＞ 样式的过渡 ＞ 应用设的值和绑定 ＞ 样式。状态里没有写的属性，状态机不碰。
- 一个节点的一个属性只能归一个状态机。用户自己会改的（`Slider.value`、输入框的 `text`、`checked`）状态里不能写，写了用户就改不动了。
- **减少动画**：颜色、画刷、不透明度照常变，最多 150 毫秒；别的直接到终点，关键帧不放。你写的延迟和 `after` 照等。不用自己判断。只有一样要你写明：说明“正在进行”的小图标（转圈）在 `play` 的那一项里写 `essential = true`，它就照放，不然停住的圆环看着像卡死了。抖动、弹一下这些装饰不要写。
- 条件互相矛盾、来回换个不停时，一次更新最多走 8 步，然后停在那里，日志里写是哪两个状态。
- 看不见的不花时间：节点藏起来，或者窗口最小化时，状态照走，值直接到位。
- 换主题以后，布局里的 `theme "…"` 要重新应用布局（`lnv_layout_apply_patch`）才更新，状态里的也一样。状态会留着。

### 不动，或者动得不对

`lnv_inspect_snapshot` 带上 `LNV_INSPECT_SNAP_PROPERTIES`，有状态机的节点后面会写着它在哪个状态、待了多久、怎么来的、哪些属性还在动、输入现在是什么：

```text
machine: busy, for 208 ms, from armed by condition; moving: list.translateY, ring.opacity, ring.rotate; inputs: #0 pull.distance=71, #1 to armed [pull.held]=false, #2 to pulling [pull.held]=false, #3 to busy [pull.held]=true
```

布局里的输入按出现的次序编号：`#0 pull.distance` 是一个绑定现在的值；`#1 to armed [pull.held]` 是去 `armed` 的那条 `when` 现在成不成立，方括号里是它看的第一个路径。写在 C 里的就是你给的名字。带上 `LNV_INSPECT_SNAP_JSON` 是一个 `machine` 对象，工具好读。

- 载入布局时报 `LNVL3015`，或者 `.lnvlb` 返回 `LNV_ERR_PRECONDITION`：忘了在载入之前叫 `lnv_layout_enable_machines(ui)`。有几个 `LnvUi` 就各叫一次，漏了的那个在 `lnv_layout_instantiate` 时报。
- 一直停在 `initial`：看 `inputs`，多半是模型里的路径和绑定写的不一样。
- 直接跳过去、不动：这一段的时长是 0，或者开着减少动画，或者节点还没有显示过。

代价：没有打开的程序不带它的代码。C 里用多 37 KB；布局里用，只读 `.lnvlb` 多 54 KB，读文本多 87 KB。一千个同时在动的状态机，每帧约 0.6 毫秒。

## 3.24 用户的图片（`LnvImageProvider`）

程序自己的图标和封面，启动时解码一次就行。用户的图片不一样：有几千张，在磁盘或网上，滚动时要马上出来。图片提供者在别的线程读和解码，缩到要的大小，最近用过的留在内存里，
滚出去的可以取消。完整的程序在 `examples/photo-folder/`，这里是最短的一份：

```c
#include "lunivect/core/url.h"
#include "lunivect/image_provider.h"
#include "lunivect/ui.h"

typedef struct Cover {
    LnvNode node;          /* an Image */
    LnvRender2DImage image;
    LnvImageReqId request; /* 0: nothing on its way */
} Cover;

typedef struct Covers {
    LnvUi *ui;
    LnvRender2D *render2d;
    LnvImageProvider *provider;
    Cover *items;
    uint32_t count;
} Covers;

static void cover_arrived(Covers *cs, Cover *c, const LnvImageReadyView *ready)
{
    LnvRender2DImageDesc id = lnv_render2d_image_desc_default();
    if (c != NULL) c->request = 0u;
    if (ready->status != LNV_IMAGE_STATUS_READY) return; /* FAILED: `error` says why. There is nothing to release */
    id.width = ready->width;
    id.height = ready->height;
    id.pixels = ready->rgba_pixels;
    if (c != NULL && lnv_render2d_image_create(cs->render2d, &id, &c->image) == LNV_OK) {
        const LnvValue v = lnv_value_image(c->image);
        (void)lnv_node_set(cs->ui, c->node, LNV_PROP_SOURCE, &v);
    }
    lnv_image_provider_release(cs->provider, ready->req_id);
}

static void covers_take(LnvUi *ui, void *user)
{
    Covers *cs = (Covers *)user;
    LnvImageReadyView ready = lnv_image_ready_view_init();
    (void)ui;
    while (lnv_image_provider_poll_ready(cs->provider, &ready)) {
        uint32_t i = 0u;
        while (i < cs->count && cs->items[i].request != ready.req_id) ++i;
        cover_arrived(cs, i < cs->count ? &cs->items[i] : NULL, &ready);
    }
}

/* On another thread: the rest is done on that of the UI, and the window draws a frame. */
static void covers_ready(void *user) { (void)lnv_ui_post(((Covers *)user)->ui, covers_take, user); }

/* `cs` with `ui`, `render2d` and `items`; it stays where it is until lnv_image_provider_destroy. */
static LnvResult covers_open(LnvContext *ctx, Covers *cs)
{
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvResult r;
    pd.on_ready = covers_ready;
    pd.on_ready_user = cs;
    pd.output_alpha = LNV_IMAGE_ALPHA_STRAIGHT;   /* what lnv_render2d_image_create wants */
    pd.max_source_bytes = 64u * 1024u * 1024u;    /* photographs of a camera; without it 16 MiB */
    r = lnv_image_provider_create(ctx, &pd, &cs->provider);
    if (r != LNV_OK) return r;
    sd.scheme = "file";
    sd.fetch = lnv_image_fetch_local_file;        /* any file of this computer: the user has chosen them */
    return lnv_image_provider_register_scheme(cs->provider, &sd);
}

/* `path`: a whole path, from a dialog, a folder or something that was dropped. `pixels`: how large it will be on the screen. */
static LnvResult cover_ask(Covers *cs, Cover *c, const char *path, uint32_t pixels)
{
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageReadyView now = lnv_image_ready_view_init();
    LnvStrBuf address;
    LnvResult r;
    lnv_strbuf_init(&address, NULL);
    r = lnv_url_from_file_path(lnv_str_from_cstr(path), &address);
    rd.uri = lnv_strbuf_cstr(&address);
    rd.target_width = rd.target_height = pixels;
    rd.fit_mode = 1u; /* a square from the middle */
    if (r == LNV_OK) r = lnv_image_provider_request(cs->provider, &rd, &c->request, &now);
    if (r == LNV_OK && now.status != LNV_IMAGE_STATUS_PENDING) cover_arrived(cs, c, &now); /* it was still there */
    lnv_strbuf_destroy(&address);
    return r;
}
```

- **不要的时候**：还没到的 `lnv_image_provider_cancel(provider, c->request)`；已经在屏幕上的先把节点的 `LNV_PROP_SOURCE` 换成空的图，再 `lnv_render2d_image_destroy`。
- **上限**：默认只收 16 MiB 的文件（`max_source_bytes`），解码后合计也有上限（`max_decode_bytes`）。相机的照片常常超过，超过的得到 `LNV_ERR_LIMIT_EXCEEDED`。
- **谁能写地址**：`lnv_image_fetch_local_file` 读得了这台电脑上的任何文件，只在文件是用户自己选的时候登记它。地址来自网页、歌单或别人给的文件时，用 `lnv_image_fetch_file`，
  把 `user` 设成 `lnv_dir_file_system_create` 打开的那个文件夹，地址就出不了它。
- 网上的图自己写一个 `LnvImageSchemeFetchFn`，登记成 `https`；它在别的线程里运行，要不时看一眼 `cancel_flag`。
