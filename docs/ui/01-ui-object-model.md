# UI 01 · UI 对象模型

> 状态：Phase 0 草案 · 2026-12-01
> 模式：**保留模式为主**；Canvas 控件提供即时绘制。首版只维护一套 GUI 核心。

## 1. 核心对象

| 对象 | 表示 | 说明 |
|---|---|---|
| `LnvUi` | 系统对象 | 一棵 UI 树的根与其运行环境（主题、资源、焦点、动画、事件队列）。每个顶层窗口/嵌入表面一个 |
| `LnvNode` | 句柄 | 树中的一个控件实例 |
| `LnvWidgetClass` | 注册表项 | 控件类型：元数据 + 回调表（measure/arrange/draw/event/semantics/state） |
| `LnvTheme` | 不可变对象 | 设计令牌 + 样式表；可在多个 `LnvUi` 间共享 |
| `LnvStore` | 系统对象 | 可观察的数据存储（应用模型的标准实现，可替换为自定义 `LnvModel` 接口） |
| `LnvCommand` | 句柄 | 命令（ID、显示名、快捷键、可用状态、处理器），菜单/工具栏/快捷键共用 |

## 2. 一棵树，多个视图

不维护多棵独立的树。每个节点同时承载：

| 视图 | 数据 | 更新触发 |
|---|---|---|
| 逻辑树 | 父子关系、类型、ID、属性 | API/布局加载 |
| 布局数据 | 测量缓存、最终矩形、滚动偏移 | 测量/排列脏标记 |
| 渲染数据 | 子树显示列表缓存 | 渲染脏标记 |
| 语义数据 | 角色、名称、状态、动作 | 语义脏标记 |
| 设计时数据（仅 Studio/Inspect 启用） | 源位置（CST 节点 ID）、元数据引用 | 布局加载 |

节点存储于 `LnvPool`，热路径字段（父、首子、兄弟、标志、矩形）采用结构体数组布局以便遍历。

## 3. 属性系统

### 3.1 类型

`bool, int32, float, Length(值+单位), Color, String, Enum, Flags, Thickness(四边), CornerRadii, Size, Point, Transform2D, ImageRef, FontRef, Brush(纯色/渐变/图片), Duration, Easing, NodeRef, CommandRef, Binding`

### 3.2 值来源与优先级（高 → 低）

1. 动画当前值
2. 本地值（API 设置或布局文件中的字面量）
3. 绑定值（数据绑定写入的值，与本地值同级，后写者生效；布局中一个属性只能二选一）
4. 样式：状态规则（`:hover`、`:pressed`、`:focused`、`:disabled`、`:checked`、`:selected`、`:invalid`）
5. 样式：类规则（`.primary`）
6. 样式：类型规则（`Button`）
7. 继承值（仅可继承属性：字体、文字颜色、方向、语言）
8. 元数据默认值

### 3.3 变更传播

每个属性在元数据中声明影响：`AFFECTS_MEASURE | AFFECTS_ARRANGE | AFFECTS_RENDER | AFFECTS_SEMANTICS | INHERITS`。设置属性只置脏标记，不立即重算；同一帧多次设置合并为一次布局。

### 3.4 存储

热属性（布局相关）使用固定槽；其余为每节点稀疏数组 `(prop_id, value)`，查找用小数组线性扫描（典型 < 16 项）。字符串值驻留或引用计数。

## 4. 样式与主题

- **主题** = 设计令牌集合：颜色、间距、圆角、字号阶梯、阴影、时长、**密度**。
- **样式表**规则：`类型 [.类]* [:状态]*`。1.0 **不支持**后代/子代组合选择器——刻意简化，避免 CSS 级联复杂度与性能陷阱。需要局部覆盖时用"主题作用域"（子树绑定另一主题或令牌覆盖）。
- **密度**：`compact / regular / comfortable` 三档，影响控件高度、内边距、字号。**默认主题按桌面工具密度设计**（regular 档控件高 28 px、compact 24 px，PoC 后微调），而不是移动端 48 dp 触控尺寸；移动平台默认 comfortable。
- 内置主题：`Lunivect Default Light/Dark`、`High Contrast`（跟随系统高对比度设置）。强调色可配置，默认**非品牌色**（品牌规范 §4.4）。
- 状态过渡：样式中声明 `transition`（属性 → 时长、缓动），由 Animation 模块驱动。

## 5. 布局引擎

### 5.1 单位

| 单位 | 含义 |
|---|---|
| `dp`（默认，数字字面量） | 逻辑像素（DIP），× 内容缩放 = 物理像素 |
| `px` | 物理像素（少用：像素级精确绘制） |
| `%` | 相对父容器可用空间 |
| `em` | 相对当前字号 |
| `fill` | 占满剩余空间（等价权重 1） |
| `wrap` / `auto` | 按内容 |
| `weight(n)` / `"2*"` | 按权重分配剩余空间 |

### 5.2 两遍算法

1. **测量**（自下而上）：父给子约束 `{min_w, max_w, min_h, max_h}`，子返回期望尺寸；按 `(约束)` 缓存，约束不变且子树未脏时直接返回。
2. **排列**（自上而下）：父给子最终矩形。
3. **取整**：最终矩形在物理像素空间取整（保证 1 px 边框清晰、相邻控件无缝隙）。
4. **RTL 镜像**：方向为 RTL 时 Row、Dock、Grid 列顺序自动镜像（可用 `mirror = false` 关闭，例如媒体播放控制）。

### 5.3 容器

| 容器 | 规则 |
|---|---|
| `Row` / `Column` | 主轴：固定/内容/fill/权重；`gap`、`padding`、主轴对齐（start/center/end/space-between）、交叉轴对齐（stretch/start/center/end/baseline）；可选 `wrap` |
| `Grid` | 行列定义：固定、`auto`、`*` 权重；跨行列；共享尺寸组（对齐多个 Grid 的列） |
| `Stack` | 叠放，按对齐方式定位 |
| `Absolute` | 子节点 `x/y`（可锚定到四边） |
| `Dock` | `dock = left/top/right/bottom/fill`，按声明顺序 |
| `ScrollView` | 内容测量时主轴无限；视口裁剪；滚动条（悬浮/经典按主题） |
| `SplitView` | 2+ 窗格，分隔条拖动，最小尺寸，折叠 |
| `DockSpace`（高级） | 可停靠面板、标签组、浮动窗口、布局序列化 |

## 6. 事件系统

- **路由**：隧道阶段（根→目标，`preview` 处理器）→ 目标 → 冒泡阶段（目标→根）；任一处理器可标记 `handled` 终止冒泡。
- **命中测试**：按 z 序逆序遍历，考虑变换、裁剪、`hit_test_visible`、`pointer_passthrough`；可选形状回调（非矩形控件）。命中测试结果每次指针移动缓存，用于 hover 状态。
- **指针捕获**：按下时自动捕获到按下的控件，释放/取消时解除；`lnv_node_capture_pointer` 显式捕获。
- **焦点**：焦点作用域（对话框、弹出层）、Tab 顺序（文档顺序 + `tabIndex`）、方向键导航组（工具栏、列表、网格）、焦点可见性（仅键盘导航时显示焦点环）。
- **命令与快捷键**：快捷键绑定在 `LnvCommand` 上，按焦点链向上查找可用命令；菜单显示快捷键文字按平台约定（Ctrl / ⌘）。
- **手势**：点击、双击、长按、拖动（带阈值）、滚动、缩放（触控板/触屏）作为高级事件由基础指针事件识别。

## 7. 数据绑定

- 应用数据在模型中，不在控件中。`LnvModel` 接口：`get(path) / set(path, value) / subscribe(path, cb)`；框架提供 `LnvStore` 作为标准实现。
- 绑定模式：单向（模型→视图，默认）、双向（输入控件的值属性）、一次性。
- 绑定表达式语言受限、无副作用、有资源上限（见 Layout 文档 §6）。
- **列表**：`LnvListSource` 接口——`count()`、`item(i)`、`item_key(i)`（稳定键）、变更通知（插入/删除/移动/更新的区间）。控件从不复制整份数据。
- 更新批处理：模型变更通知在帧内合并，下一帧统一应用到视图。

## 8. 控件元数据（单一真相来源）

位置：`metadata/widgets/<Name>.json`（JSON，按 `metadata.schema.json` 校验）。由 `tools/metagen` 生成：C 注册表与属性 ID 头文件、API 文档、`schemas/*.schema.json`、Studio 控件面板与属性面板数据、LSP 补全数据、`llms-full.txt` 中的控件章节。

```json
{
  "name": "Button",
  "since": "0.2",
  "stability": "experimental",
  "category": "basic",
  "summary": "Clickable control that invokes a command or raises a click event.",
  "base": "Control",
  "content": "single",
  "properties": [
    { "name": "text", "type": "String", "default": "", "affects": ["measure", "semantics"], "bindable": true,
      "doc": "Label text. Supports mnemonic prefix '&'." },
    { "name": "icon", "type": "ImageRef", "default": null, "affects": ["measure"] },
    { "name": "variant", "type": "Enum", "values": ["default", "primary", "subtle", "danger"], "default": "default",
      "affects": ["render"] },
    { "name": "command", "type": "CommandRef", "default": null }
  ],
  "events": [ { "name": "onClick", "args": "LnvClickEvent", "routing": "bubble" } ],
  "states": ["hover", "pressed", "focused", "disabled"],
  "semantics": { "role": "button", "name_from": "text" },
  "studio": { "icon": "widget-button", "palette_group": "Basic", "default_size": ["wrap", "wrap"] },
  "examples": ["examples/widgets/button.lnvl"]
}
```

规则：元数据中没有的属性，Layout 编译器拒绝、Studio 不显示、文档不出现——三者永远一致。

## 9. 虚拟化

- ListView / TreeView / TableView 只实例化可见项 + 前后缓冲（默认各 1 屏）。
- **可变行高**：未测量项用估计高度；已测量高度存入 **Fenwick 树（树状数组）**，偏移↔索引转换 O(log n)。100 万行时内存约 8 MB（每行一个 float + 树结构），满足百万级目标。
- 项回收：按项模板类型复用节点，只重新绑定数据。
- 滚动锚定：可见区域上方插入/删除项时保持可见内容不跳动。
- TreeView 的展开状态以"扁平化可见行"表示（虚拟化同 ListView）；TableView 列虚拟化可选。

## 10. 弹出层与多窗口

- 桌面 Standalone：菜单、下拉、工具提示使用**独立的原生弹出窗口**（可超出主窗口边界）。
- Embedded / 移动端：弹出层在同一表面的覆盖层中渲染（无法创建原生窗口）。
- 两种实现共享同一弹出层 API，由宿主能力决定。

## 11. 无障碍

- 每个节点可提供语义：角色、名称、描述、值（含范围）、状态（选中/展开/禁用/只读/必填/无效）、动作（点击、展开、滚动、设置值）、关系（标签对应、控制对象）、实时区域。
- 语义树由 UI 树派生（纯布局容器自动忽略），增量更新，事件（焦点变化、值变化、结构变化）推送到平台桥。
- 平台桥：Windows UI Automation（1.0 前）；其余平台见需求审查 R-15。
- 验收：Windows 讲述人（Narrator）与 NVDA 能遍历 Gallery 全部控件、读出名称/角色/状态、通过键盘完成全部操作。

## 12. 自定义控件

```c
static const LnvWidgetCallbacks my_meter_cb = {
    .measure = my_meter_measure, .arrange = NULL /* 无子节点 */, .draw = my_meter_draw,
    .event = my_meter_event, .semantics = my_meter_semantics,
};
LnvResult r = lnv_ui_register_widget(ui, &(LnvWidgetClassDesc){
    .size = sizeof(LnvWidgetClassDesc),
    .name = "MyMeter",
    .metadata_json = my_meter_metadata,  /* 与内置控件同一格式，Studio/编译器可识别 */
    .callbacks = &my_meter_cb,
    .instance_size = sizeof(MyMeterState),
});
```

复合组件（由已有控件组合）优先用 Layout 的 `Component` 定义，不需要 C 代码。

## 13. 控件交付分期

| 阶段 | 控件 |
|---|---|
| Phase 2 | Window、Panel、Text、Image、Icon、Button、CheckBox、RadioButton、Switch、Slider、ProgressBar、TextField、ScrollView、Row/Column/Grid/Stack/Absolute/Dock、Canvas、Tooltip |
| Phase 3 | TextArea、ComboBox、ListView、TreeView、TabView、Menu/ContextMenu、Dialog、Toast、SplitView、PropertyGrid、DockSpace（基础）、CodeEditor（基础，扩展） |
| Phase 4–5 | TableView、DockSpace（完整）、HexView、TerminalView、DisassemblyView、MemoryView、GraphView、NodeEditor、Timeline、WaveformView、SpectrumView、VideoView |
| Phase 6 | Viewport3D |
