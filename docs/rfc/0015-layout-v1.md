# RFC-0015: Layout v1 文法冻结、绑定字节码、`.lnvlb` 二进制格式、加载器与热重载 API

- 状态：**Accepted（2026-12-09，Claude）**
- 作者：Neon
- 审查者：Claude（首席架构师，依据 `DECISIONS.md` 2026-12-04 授权）
- 关联任务 / ADR：`T3-RFC-04`、`T3-LAY-01`、`T3-LAY-02`、`T3-LAY-03`、`T3-VAL-01`（`apps/player-demo`）、`T3-AI-02`；`ADR-0006`（Layout 语言，扩展名已 Accepted，语法部分待随本 RFC 定稿）；`RFC-0011`（UI 核心 API）；`RFC-0014`（Phase 3 控件）；`docs/layout/01-layout-language.md`、`docs/layout/02-compiler-pipeline.md`、`specs/layout.ebnf`、`docs/architecture/04-modules.md`、`docs/architecture/07-memory-and-lifetime.md` §6

---

## 动机

Phase 2 完成了 UI 核心（`RFC-0011`）与 24 个基础控件，Phase 3 完成了 `ListView`/`SplitView`/`Menu`/`Dialog`/`TabView`（`RFC-0014`）。目前界面全部通过手写 C API 构建；为了满足 Phase 3 的 `apps/player-demo` 界面声明、`SKILL.md` v1 与 30 任务 AI 评测集，以及后续 Studio/LSP 共用同一份无损 CST 解析器，本 RFC 需要冻结 Layout v1 的完整规范与公共 C API：

1. **冻结 `.lnvl` v1 文法（`specs/layout.ebnf` → `Normative`）**，修补现有草案中的细节缺口（数字负号、附加属性写法、顶层根种类、20 种 `LnvValueType` 字面量映射），确保任何合法 `.lnvl` 前加 `return ` 均为合法 Lua 5.4/5.5 表构造器表达式，且 Lunivect 运行时零 Lua 依赖、不执行任意用户代码（`ADR-0006`）；
2. **冻结绑定表达式子语言与有界栈机字节码**，对齐 `07-memory-and-lifetime.md` §6 的硬上限（4 KiB 源长、512 AST 节点、10 000 步、栈深 64、字符串 64 KiB），并明确 `Repeat` 与现有 `LnvModel`（`RFC-0011` §9）的衔接协议；
3. **定义 `.lnvlb` 二进制布局格式**，把输入当作不可信字节流做全量边界校验、按名称重绑定防 ID 漂移、支持 `LnvFileView` 零拷贝校验与 libFuzzer；
4. **增补 `include/lunivect/ui.h` 两处公共接口**：扩展 `lnv_ui_find` 支持组件路径（并新增 `lnv_node_name`），以及新增 `lnv_ui_register_handler` / `lnv_ui_unregister_handler`；
5. **定义 `include/lunivect/layout.h` 运行时加载器与差量热重载 API**，以及 `layoutc` CLI 参数与 JSON 诊断格式（`LNVL1xxx`–`6xxx`）。

全部新 C API 标 `@stability experimental`。

---

## 范围

| 部分 | 本 RFC（Phase 3） | 延后（Phase 4+） |
|---|---|---|
| `.lnvl` v1 词法/语法冻结（`specs/layout.ebnf` `Normative`）、绿/红无损 CST、增量解析与格式化器 | 完整定义 | — |
| 语义分析、全部 20 种 `LnvValueType` 映射、`Repeat`/`Component`/`StyleSheet`/`Theme`/`when` | 完整定义 | — |
| 绑定表达式子语言、14 个白名单纯函数、有界字节码虚拟机 | 完整定义 | — |
| `.lnvlb` v1 二进制格式规范（`specs/lnvlb-format.md` 在 `T3-LAY-02` 同步产出） | 完整定义 | — |
| `include/lunivect/ui.h` 增补：`lnv_ui_find` 路径查找、`lnv_node_name`、`lnv_ui_register_handler`/`unregister_handler` | 完整定义 | — |
| `include/lunivect/layout.h`：`LnvLayoutDoc`、`LnvLayoutInstance`、`lnv_layout_load_text/binary/uri`、`lnv_layout_instantiate`、`lnv_layout_apply_patch`（热重载） | 完整定义 | — |
| `layoutc` CLI（`check`/`build`/`fmt`）与 JSON 诊断格式（`LNVL1xxx`–`6xxx`） | 完整定义 | — |
| `schemas/layout.schema.json`（由 `tools/metagen` 生成） | 完整定义 | — |
| `layoutc --emit c`（C 代码生成）与 `layoutc --migrate` | 不在 Phase 3 实现（仅预留子命令名） | Phase 4 |
| `lnvl-ls`（LSP 服务器）与 Studio 可视化双向编辑 | 仅保证 CST / 增量解析 / 诊断结构满足其需求 | Phase 5 |
| `.lnvl` 内 `Storyboard` 动画声明、集合过滤表达式（`tracks[?liked]`）、内置 ICU 复数引擎 | 不纳入 v1（见 §十未决问题） | 按需另立 RFC |

---

## 详细设计

### 一、模块分层、CMake 目标与零图形编译隔离

依据 `docs/architecture/04-modules.md` §1/§3 与 `tools/checks/modules.json`：

- `layout` 模块拆为**无图形依赖的前端/编译器层**与**依赖 UI 的运行时层**：
  1. `src/layout/syntax/`（词法、语法、无损绿/红 CST、AST 视图、格式化器、诊断结构）——只依赖 `Lunivect::Core`；
  2. `src/layout/sema/`（语义分析、绑定表达式解析与字节码编译、Core-only 元数据表）——只依赖 `Lunivect::Core` 与 `syntax`；
  3. `src/layout/binary/`（`.lnvlb` 编码器与不可信输入解码/校验器）——只依赖 `Lunivect::Core` 与 `syntax`/`sema`；
  4. `src/layout/runtime/`（`LnvLayoutDoc`、`LnvLayoutInstance`、字节码求值器、差量热重载）——依赖 `Lunivect::UI` 与前三者。
- **零图形依赖元数据表**：`src/ui/generated/widget_tables.c` 依赖 `ui.h`（进而依赖 `Render2D`/`Text`/`Animation`），不适合直接链入 `layoutc`。本 RFC 规定 `tools/metagen/metagen.py` 额外生成一份只包含 `lunivect/core/base.h` 的纯数据描述文件 `src/layout/sema/generated/layout_schema_tables.c`（包含全部内置控件名/基类/内容模型、属性名/类型枚举值/标志/枚举值表/范围、事件名、内置主题令牌名/类型，以及 64 位 `LNV_LAYOUT_METADATA_HASH`），同时记录于 `tools/checks/generated.json` 由 `check_repo.py` 第 8 项校验同步。
- **CMake 目标与开关**：
  - `LNV_ENABLE_LAYOUT`（默认随 `LNV_ENABLE_UI` 开启；开启 `LNV_ENABLE_LAYOUT` 而关闭 `LNV_ENABLE_UI` 在 CMake 配置期报错，`04-modules.md` §5）；
  - `Lunivect::LayoutSyntax`（静态库：`syntax/` + `sema/` + `binary/`，仅链 `Lunivect::Core`，供 `tools/layoutc`、未来 `lnvl-ls`、Studio 与 `Lunivect::Layout` 共用）；
  - `Lunivect::Layout`（链接 `Lunivect::LayoutSyntax` + `Lunivect::UI`）；
  - `tools/checks/modules.json` 中 `layout.subdirs` 从 `{ "syntax": ["core"] }` 细化为 `{ "syntax": ["core"], "sema": ["core"], "binary": ["core"] }`（这是对既有 `layout -> ui` 依赖的**子目录收窄**，不新增模块依赖边）。

---

### 二、`.lnvl` v1 文法冻结（`specs/layout.ebnf` → `Normative`）

在 `specs/layout.ebnf` v0.1 草案基础上修复以下 4 处细节后冻结为 **v1 Normative**：

#### 2.1 对现有 `specs/layout.ebnf` 的 4 项修订

1. **数字字面量支持前导负号**：`literal = string | [ "-" ] , number | "true" | "false" | "nil" ;`。原因：边距、偏移、滑块 `min = -12` 等常见布局值需要负数；仅允许紧接 `number`（中间允许空白/注释，与 Lua 一致）的一元 `"-"`，仍不引入通用运算符与优先级。
2. **空白规则括号修正与 BOM 规则**：`ws = ( " " | "\t" ) , { " " | "\t" } ;`（原稿缺少括号导致 EBNF 结合歧义）；UTF-8 BOM（`0xEF 0xBB 0xBF`）仅允许出现在文档字节偏移 `0` 作为前导 trivia，其他位置视为非法字节错误（`LNVL1001`）。
3. **版本指令位置与宽容度**：`version_pragma = "--!" , ws , "lnvl" , ws , digit , { digit } , [ ws ] , ( newline | eof ) ;` 仅允许作为文件首行（可位于 BOM 之后）；缺省时默认按 v1 解析并给出 `info` 级别提示 `LNVL6001`；未知主版本（如 `--! lnvl 2`）报错误 `LNVL1009`。
4. **附加属性与非标识符键**：Lua 表构造器语法不允许 `Grid.row = 1`，因此在 `.lnvl` v1 中附加属性统一写作 **`["Grid.row"] = 1`**（`field = "[" , string , "]" , "=" , value`）。这保证任何合法 `.lnvl` 前加 `return ` 后 100% 通过 Lua 5.4/5.5 `load()` 校验。若解析器遇到 `ident . ident = ...` 形式，产生专门语法错误 `LNVL2008` 并给出修复建议：`use ["Grid.row"] = ... for attached properties`。

#### 2.2 冻结后的 v1 规范文法（摘要；完整版同步入 `specs/layout.ebnf`）

```ebnf
document       = [ bom ] , [ version_pragma ] , [ "return" ] , node , [ ";" ] ;
version_pragma = "--!" , ws , "lnvl" , ws , digit , { digit } , [ ws ] , ( newline | eof ) ;

node           = "{" , type_name , [ sep , [ elements ] ] , "}" ;
elements       = element , { sep , element } , [ sep ] ;
element        = field | node ;
type_name      = name , { "." , name } ;

field          = name , "=" , value
               | "[" , string , "]" , "=" , value ;
value          = literal | node | value_table | intrinsic ;
literal        = string | [ "-" ] , number | "true" | "false" | "nil" ;

value_table    = "{" , [ items ] , "}" ;
items          = item , { sep , item } , [ sep ] ;
item           = field | value ;

intrinsic      = intrinsic_name , ( string | value_table | "(" , [ value , { "," , value } ] , ")" ) ;
intrinsic_name = "bind" | "res" | "theme" | "tr" | "cmd" | "param" | "style" ;
sep            = "," | ";" ;
```

**LL(2) 歧义消除规则（与 Lua 表构造器严格兼容）**：在 `{` 之后：
- `name` 后紧跟 `;` / `,` / `}` / `.` → `node`；
- `name` 后紧跟 `=` → `value_table`（字段项）；
- `intrinsic_name` 后紧跟 `string` / `{` / `(` → `value_table`（内建项）；
- 其余（`literal`、`[`、`{`、`}`）→ `value_table`。

#### 2.3 顶层文档种类与 `uses` 规则

根节点类型名决定文档种类（`LnvLayoutDocKind`）：

| `LnvLayoutDocKind` | 根 `type_name` | 允许内容 |
|---|---|---|
| `LNV_LAYOUT_DOC_UI` | `Window` 或任意已注册 UI 控件/已导入组件 | 界面树；仅根节点可含 `uses = { "res://..." }`、`model = "res://..."`（仅编译期 Schema 提示） |
| `LNV_LAYOUT_DOC_LIBRARY` | `Library` | `uses` 及多个 `Component`、`StyleSheet`、`Theme` 子节点 |
| `LNV_LAYOUT_DOC_COMPONENT` | `Component` | 单个可复用组件定义 |
| `LNV_LAYOUT_DOC_STYLE_SHEET` | `StyleSheet` | 样式规则集合 |
| `LNV_LAYOUT_DOC_THEME` | `Theme` | 主题令牌与规则集合 |

- `uses` 中每一项必须是合法 `res://` URI（经 `lnv_res_uri_to_path` 规范化，禁止路径逃逸），最大递归导入深度 **16**，检测到环报 `LNVL5002`。
- **`.lnvlb` 静态链接与自包含规则**：`layoutc build` 编译 `.lnvl` 为 `.lnvlb` 时，在编译期通过 `--res-root` 递归展开全部 `uses` 引入的 `Component`、`StyleSheet` 与 `Theme`，合并链接进同一个**自包含的 `.lnvlb`**（`COMP`/`STYL` 节内含全部传递依赖的定义，不再在运行时解析 `uses`）。因此 `lnv_layout_load_binary` 不访问文件系统，忽略 `desc->fs`；仅 `lnv_layout_load_text`（当含 `uses` 时）与 `lnv_layout_load_uri` 使用 `desc->fs`。

#### 2.4 七个冻结内建形式（`intrinsic_name`）

| 内建名 | 允许形态 | 语义与类型 |
|---|---|---|
| `bind` | `bind "expr"` 或 `bind { "expr", mode = "oneway"\|"twoway"\|"onetime", fallback = <val> }` | 数据绑定（见 §三）；`mode` 缺省为 `"oneway"` |
| `res` | `res "res://path"` | 资源 URI 引用（仅 `res://`）；用于 `Image.source`、`uses` 等 |
| `theme` | `theme "token.name"` | 引用当前有效主题中的命名令牌；编译期按内置令牌表校验类型，运行期通过 `lnv_theme_token` 实时求值并在主题切换时自动更新 |
| `tr` | `tr "msg.key"` 或 `tr("msg.key", arg0, ...)` | 本地化文本；运行期调 `LnvLayoutResolveHooks::resolve_tr`（无回调时回退原键字符串）。`arg0, ...` 可以是静态字面量，也**允许是 `bind "..."` 表达式**（编译为依赖对应绑定路径的响应式求值节点，任一参数变更时重新调用 `resolve_tr` 更新属性；位置键 `"msg.key"` 必须为静态字符串字面量） |
| `cmd` | `cmd "window.close"` | 按名解析 `LnvCommand`（通过 `lnv_ui_find_command(ui, name, node)`，支持 `Button.command`、`MenuItem.command` 及事件字段 `onClick = cmd "..."`） |
| `param` | `param "title"` | 仅在 `Component` 模板内合法；引用组件声明的参数值 |
| `style` | `style { ... }` | 内联样式覆盖表（用于节点 `style` 字段或 `StyleSheet` 规则值表，可含 `transition = { duration = 150, easing = "easeOut" }`） |

#### 2.5 `.lnvl` 字面量到 20 种 `LnvValueType` 的规范映射

对照 `include/lunivect/ui.h` 现有的全部 20 种 `LnvValueType`：

| `LnvValueType` | 合法 `.lnvl` 写法 | 说明 |
|---|---|---|
| `BOOL` | `true` / `false` | 严格布尔，不做 0/1 隐式转换 |
| `INT32` | 整数 `0`, `-12`, `0x10` | 必须无小数部且在 `[INT32_MIN, INT32_MAX]` 且满足属性 `min/max` |
| `FLOAT` | 数值 `1`, `0.5`, `-1.25` | 有限数（拒绝 `NaN`/`Inf`），校验 `min/max` |
| `LENGTH` | 数值 `24`（dp）；字符串 `"24dp"`, `"2px"`, `"50%"`, `"1.5em"`, `"fill"`, `"2*"`, `"wrap"`, `"auto"` | `"wrap"` 与 `"auto"` 均映射到 `LNV_UNIT_AUTO`；`"fill"` 映射到 `LNV_UNIT_FILL(1.0f)` |
| `COLOR` | `"#RRGGBB"`, `"#RRGGBBAA"`, `"#RGB"`, `"#RGBA"` 或 `{ r, g, b [, a] }`（0–255 整数） | sRGB 非预乘（`LnvColor8`） |
| `STRING` | 任意短/长字符串或 `tr ...` | 合法 UTF-8，长度 ≤ 64 KiB（`LNV_LAYOUT_MAX_STRING_BYTES`） |
| `ENUM` | 字符串（精确匹配属性元数据 `value_names`） | 未知枚举值报 `LNVL3005` 并附编辑距离建议 |
| `FLAGS` | 单个枚举名字符串，或字符串列表 `{ "flagA", "flagB" }`，或 `{}`（0） | 按位 OR 组合 |
| `THICKNESS` | 单数 `8`（四边相等）；2 元 `{ h, v }`；4 元 `{ l, t, r, b }`；具名 `{ left=..., top=..., right=..., bottom=... }`（缺省为 0） | 单位 DIP |
| `CORNER_RADII` | 单数 `8`（四角相等）；4 元 `{ tl, tr, br, bl }`；具名 `{ topLeft=..., topRight=..., bottomRight=..., bottomLeft=... }` | 单位 DIP，非负 |
| `SIZE` / `POINT` | 2 元 `{ x, y }` 或具名 `{ width=..., height=... }` / `{ x=..., y=... }` | 单位 DIP |
| `TRANSFORM` | `{ translate = { x, y }, scale = { sx, sy }, rotate = deg }` 或 6 元仿射数组 `{ a, b, c, d, tx, ty }` | 合成 `LnvMat3` |
| `IMAGE` | `res "res://..."` 或 `nil` | 运行期经 `resolve_image` 回调获取 `LnvRender2DImage` |
| `BRUSH` | 颜色写法（纯色画刷），或 `{ type = "linear", from = { x0, y0 }, to = { x1, y1 }, stops = { { 0, "#..." }, { 1, "#..." } }, spread = "pad"\|"repeat"\|"reflect" }`，或 `type = "radial"`（`center`, `radius`, `stops`） | 渐变坐标为节点单位盒 `0..1`（对齐 `RFC-0011` §4.1），停止点 2–64 个 |
| `DURATION` | 数值（毫秒，如 `150` → 150 ms）或字符串 `"150ms"` / `"0.15s"` | 非负，转为 `int64_t` 纳秒 |
| `EASING` | 预设名字符串（`"linear"`, `"easeIn"`, `"easeOut"`, `"easeInOut"`, `"standard"`, ...）或 `{ cubicBezier = { x1, y1, x2, y2 } }` 或 `{ steps = n, jump = "end"\|"start"\|"both"\|"none" }` | 对齐 `include/lunivect/animation.h` `LnvEasing` |
| `NODE` | 内嵌子节点 `{ Menu; ... }` 或 `nil` | 具名插槽属性（如 `MenuItem.submenu`）；节点由所属实例管理生命周期 |
| `COMMAND` | `cmd "name"` 或 `nil` | 运行期查找 `LnvCommand` |
| `TRACKS` | 轨道列表 `{ "200", "1*", "auto", { size = "1*", min = 120, max = 480, group = "colA" } }` | 对齐 `LnvGridTrack`（最多 256 条轨道） |
| `SHADOWS` | `{ { y = 4, blur = 12, color = "#00000066" }, { ..., inset = true } }`，`{}` = 没有 | 最多 8 层，第一层在最上面；键见 RFC-0029 §6.4.6（2026-12-24 补） |
| `FILTERS` | `{ { type = "blur", sigma = 20 }, { type = "saturate", amount = 1.3 } }`，`{}` = 没有 | 最多 16 步，按顺序执行；键见 RFC-0029 §6.4.6（2026-12-24 补） |
| 任意可清除属性 | `nil` | 不设置本地值（热重载时调用 `lnv_node_clear` 恢复下层优先级） |

#### 2.6 通用节点字段、结构节点与事件字段

每个普通 UI 节点除元数据声明的属性/事件外，支持以下通用字段：

- `id = "start"`：非空 UTF-8，禁止包含 `'/'` 与空白；在当前文档或当前组件模板内必须唯一（重复报 `LNVL3006`）；实例化时调用 `lnv_node_set_name(ui, node, id)`；
- `class = "primary"` 或 `class = { "primary", "compact" }`：映射为 `lnv_node_add_class`（最多 32 个类，对齐 UI 限制）；
- `when = <bool | bind>`：结构性条件。为 `false` 时该节点及其子树**不实例化**（从 `true` 变 `false` 时销毁节点子树；再变 `true` 时重建并重新绑定）；
- `dataContext = "player.currentTrack"`：将子树内所有相对绑定路径加上前缀 `"player.currentTrack."`（静态路径字符串，嵌套可累加）；
- `style = style { ... }`：为该节点附加局部样式覆盖或局部 `Theme` 覆盖；
- **事件字段**（元数据中声明的 `on*`，如 `onClick`、`onChange`）：
  - `onClick = "handleStart"`：绑定到宿主注册的命名处理器（§五 `lnv_ui_register_handler`）；
  - `onClick = cmd "app.start"`：触发时调用 `lnv_ui_find_command` + `lnv_ui_command_execute`（对支持 `command` 属性的控件同时建议直接用 `command = cmd "..."` 以自动联动禁用态与快捷键提示，给出 lint hint `LNVL6005`）；
  - 禁止内联代码或表达式。

**内建结构节点**：

1. **`Repeat` 与 `RFC-0011` §9 路径文法修订**：
   - 字段：`items = bind "recentProjects"`（必须为纯静态路径 `bind`）、`key = "id"`（可选稳定键子字段名，用于差量更新与热重载）、唯一子节点作为项模板。
   - **正式修订 `RFC-0011` §9 路径文法与 `LnvStore` 通知协议**（已同步标注于 `docs/rfc/0011-ui-core-api.md` §9 及修订记录，并在 `T3-LAY-03` 落地测试）：
     - **规范路径文法**：`path = ident , { "." , ident | "[" , index , "]" }`，其中 `index` 为 `"0"` 或不以 `"0"` 开头的十进制非负整数且 `<= INT32_MAX`（拒绝前导零如 `[01]`、负数、空白或超 `INT32_MAX`）。每个 `[i]` 算作 1 个段，与点分标识符共同计入最多 **16 段**上限，路径总长度仍 **≤ 256 字节**；
     - **`LnvStore` 校验与前缀通知**：放宽 `LnvStore` 路径校验以接受上述 `[index]` 段（向后兼容全部现有 Phase 2 调用）；前缀匹配同时以 `.` 与 `[` 为段边界——订阅 `"tracks"` 的监听者会收到 `"tracks"`、`"tracks.count"` 与 `"tracks[3].name"` 的通知，但**不会**收到 `"tracks2"` 的通知；
     - **集合变更通知协议（`LnvModel` 实现者与 `LnvStore` 共同遵守）**：
       1. 集合发生增删或重排时，应用/模型更新元素与 `.count` 后向 `"<items_path>"` 发出变更通知；`Repeat` 订阅 `"<items_path>"`（及 `"<items_path>.count"`），收到后重新读取 `"<items_path>.count"`（`LNV_VALUE_INT32`，合法范围 `0..4096`，超 `4096` 截断并记诊断提示改用 `ListView`）与各行键 `"<items_path>[<i>].<key>"` 执行差量 diff；
       2. 仅单行某字段变更时，应用/模型向该字段完整路径（如 `"tracks[3].name"`）发出通知，仅触发对应行绑定更新而无需全量 diff；
     - 项模板内 `index` 为当前 `int32` 下标（`0..count-1`），`item` 指向路径前缀 `"<items_path>[<i>]"`，因此 `item.name` 在运行期解析为 `LnvModel::get("<items_path>[<i>].name")`；
     - 超过 1 000 项的动态列表应使用 `ListView` + `LnvListModel`（`RFC-0014`），`layoutc` 在可静态识别的大列表上给出 lint 警告 `LNVL6004`。
2. **`Component`**：
   - 字段：`name = "TrackRow"`（PascalCase，不能与内置控件重名）、`params = { title = "String", duration = { type = "Float", default = 0 } }`、唯一子节点作为模板；模板内在字段位置可用 `param "title"` 引用参数，在绑定表达式内可用 **`param.title`**（编译为 `OP_LOAD_PARAM`）参与求值，并用 `{ Slot; }`（默认插槽）或 `{ Slot; name = "footer"; }`（具名插槽）承接调用方传入的子节点；调用方直接子节点通过 `slot = "footer"` 指定目标具名插槽，未指定者落入默认插槽。组件可把自身的 `{ Slot; }`（含具名）作为子节点转交给内层组件，任意层数均保持最外层调用方作用域。`Slot` 不能作为 `Component` 模板根节点，也不能直接作为 `Repeat` 的项模板子节点（须包裹在容器控件内，否则编译期报 `LNVL3007`）。调用方的子节点找不到对应的插槽时（名字不存在、没有默认插槽、模板里一个插槽都没有）也报 `LNVL3007`，不会悄悄丢掉；转交的具名 `Slot` 在内层没有同名插槽时落入内层的默认插槽。`Slot` 自己不能写 `slot`：它进入同名的插槽，要换名字就包一层容器，由容器写 `slot`。一个组件的插槽名最多 64 种。
   - 组件实例化时，其根节点以调用方指定的 `id`（若提供）命名，组件内部后代的 `id` 形成 `id` 路径层级（如 `"header/playBtn"`），外部通过 `lnv_ui_find(ui, root, "header/playBtn")` 定位。
   - 禁止直接或间接递归引用自身（编译期循环检测报 `LNVL3009`）。
3. **`StyleSheet` & `Theme`**：
   - `StyleSheet`：`rules = { ["Button.primary:hover"] = { background = theme "color.accentHover", transition = { duration = 120, easing = "easeOut" } } }`；选择器语法与 `RFC-0011` §8 一一对应：`[WidgetName][.styleClass][:state1[:state2...]]`（`hover`/`pressed`/`focused`/`focusVisible`/`disabled`/`checked`/`selected`/`invalid`）；
   - `Theme`：`name = "AppDark"`、`base = "dark"`（`"light"` / `"dark"` / `"high_contrast"` / `nil`）、`tokens = { ["color.accent"] = "#3b82f6", ... }`、`rules = { ... }`；可直接通过 `lnv_layout_doc_create_theme` 生成不可变 `LnvTheme *`。

---

### 三、绑定表达式子语言与有界字节码虚拟机

#### 3.1 表达式文法（仅在 `bind` 字符串内解析）

```ebnf
expr        = or_expr ;
or_expr     = and_expr , { "or" , and_expr } ;
and_expr    = cmp_expr , { "and" , cmp_expr } ;
cmp_expr    = cat_expr , [ ( "==" | "~=" | "<" | "<=" | ">" | ">=" ) , cat_expr ] ;
cat_expr    = add_expr , { ".." , add_expr } ;
add_expr    = mul_expr , { ( "+" | "-" ) , mul_expr } ;
mul_expr    = unary_expr , { ( "*" | "/" | "%" ) , unary_expr } ;
unary_expr  = ( "not" | "-" ) , unary_expr | postfix ;
postfix     = primary , { "." , ident | "[" , expr , "]" } ;
primary     = "true" | "false" | "nil" | number | string
            | "param" , "." , ident
            | ident , "(" , [ expr , { "," , expr } ] , ")"
            | ident
            | "(" , expr , ")" ;
```

- **外层解码与表达式字符串字面量**：绑定表达式解析器的输入是外层 `.lnvl` 字符串字面量**完成转义解码之后**的 UTF-8 文本。表达式内部同时支持单引号 `'...'` 与双引号 `"..."` 字符串字面量，二者转义规则与外层 `.lnvl` 完全一致（例如 `bind "fmt('{0} / {1}', item.title, item.artist)"` 合法）。
- **保留标识符列表**：`true`、`false`、`nil`、`and`、`or`、`not`、`item`、`index`、`param`。
  - `item` 与 `index` 仅在 `Repeat` 项模板内合法（在外部引用报编译错误 `LNVL4001`）；
  - `param.<ident>` 仅在 `Component` 模板内合法且 `<ident>` 必须为该组件已声明参数（否则报 `LNVL4001`），编译为 `OP_LOAD_PARAM`；单独出现未跟 `.ident` 的 `param` 报语法错误 `LNVL4001`。
- **双向绑定约束**：`mode = "twoway"` 时，表达式**必须**是符合 §2.6 路径文法的纯静态路径（`ident { "." ident | "[" index "]" }`），禁止运算符、函数调用、`param.*` 或动态下标（违者编译期报 `LNVL4003`）。

#### 3.2 求值类型与白名单纯函数（14 个）

栈槽类型：`LNV_BVAL_NULL`、`LNV_BVAL_BOOL`、`LNV_BVAL_INT64`、`LNV_BVAL_DOUBLE`、`LNV_BVAL_STRING`（UTF-8，≤ 64 KiB）。

- **数值算术与溢出规则（唯一确定）**：`INT64` 与 `INT64` 的 `+`、`-`、`*`、`%` 与一元 `-`（`INT64_MIN`）一律做溢出检查，**溢出即报求值错误**（不隐式转 `DOUBLE`，禁止 C 有符号溢出 UB）：属性保持旧值（若有 `fallback` 则回退至 `fallback`），并调用 `on_eval_error`。`/` 始终产生 `DOUBLE`；除数为 `0`（含浮点 `0.0`）或结果产生 `NaN`/`Inf` 均报求值错误。
- **逻辑真值**：与 Lua 语义一致——仅 `nil` 与 `false` 为假，其余（含 `0`、`""`）为真；`and` / `or` 短路求值。
- **14 个白名单函数**（全部确定性、无 IO、无全局状态、与 OS locale 无关）：
  1. `if(cond, then_expr, else_expr)`：短路分支（只求值命中的一支，编译为条件跳转）；
  2. `fmt(pattern, a0, ...)`：位置格式化（`{0}`..`{15}`，`{{`/`}}` 转义，最多 16 参，输出 ≤ 64 KiB），**严格与 locale 无关**：
     - `NULL` → `""`；`BOOL` → `"true"` / `"false"`；`STRING` → 原样插入；
     - `INT64` → 十进制整数（不加千分位，如 `-42` → `"-42"`）；
     - `DOUBLE` → 固定 C locale **`%.14g`** 格式（小数点固定为 `.`，无尾随零，指数固定使用 `e+NN`/`e-NN` 且 2 位指数不补多余零）：例 `0.5` → `"0.5"`、`1.0` → `"1"`、`1e21` → `"1e+21"`（`NaN`/`Inf` 报求值错误）；
  3. `len(s)`：仅接受 `STRING`，返回 UTF-8 码点数（`INT64`）；非字符串参数报求值错误（集合元素个数请直接写 `bind "tracks.count"`，不设双重语义）；
  4. `upper(s)` / 5. `lower(s)`：v1 为 ASCII 大小写转换（明确文档化，不在 Layout 内嵌完整 Unicode 大小写折叠表）；
  6. `trim(s)`：去除首尾 ASCII 空白（` `, `\t`, `\r`, `\n`）；
  7. `clamp(x, lo, hi)` / 8. `min(a, b)` / 9. `max(a, b)`：数值比较；
  10. `round(x)` / 11. `floor(x)` / 12. `ceil(x)`：**均返回 `INT64`**；结果超出 `[INT64_MIN, INT64_MAX]` 或输入为 `NaN`/`Inf` 时报求值错误。`round(x)` 为**四舍五入、0.5 远离零**（即 C 标准 `llround` 语义：`round(0.5) == 1`、`round(-0.5) == -1`）；
  13. `time(seconds)`：将非负秒数（向零取整）格式化为 `"m:ss"`（< 1 小时）或 `"h:mm:ss"`（≥ 1 小时），负值钳位 0；
  14. `bytes(n)`：按 IEC 二进制单位格式化（`B`、`KiB`、`MiB`、`GiB`、`TiB`，与 locale 无关，非 B 单位固定保留 1 位小数）。

#### 3.3 字节码指令集与安全上限

- 紧凑字节码（每指令 1 字节 opcode + 固定 0/2/4 字节小端操作数，加载期一次性验证跳转目标与常量索引合法性，运行期无越界可能）：
  - `OP_PUSH_NULL (0x01)`, `OP_PUSH_BOOL (0x02)`, `OP_PUSH_I64 (0x03)`, `OP_PUSH_F64 (0x04)`, `OP_PUSH_STR (0x05)`
  - `OP_LOAD_PATH (0x10)`（按静态路径表索引从 `LnvModel` 读取，含 `dataContext`/`Repeat` 前缀）
  - `OP_LOAD_INDEX (0x11)`（`Repeat` 当前行号）
  - `OP_LOAD_PARAM (0x12)`（组件参数槽）
  - `OP_INDEX_GET (0x13)`（带 2 字节小端 `u16` 静态后缀字符串常量索引，无后缀时为空串 `""`；弹出动态下标 `i` 与静态路径基址 `P`，拼成 `P[i]S` 并查询模型；v1 仅支持静态路径基址且单条路径最多一个动态下标）
  - `OP_ADD (0x20)`, `OP_SUB (0x21)`, `OP_MUL (0x22)`, `OP_DIV (0x23)`, `OP_MOD (0x24)`, `OP_NEG (0x25)`, `OP_CONCAT (0x26)`
  - `OP_EQ (0x30)`, `OP_NE (0x31)`, `OP_LT (0x32)`, `OP_LE (0x33)`, `OP_GT (0x34)`, `OP_GE (0x35)`, `OP_NOT (0x36)`
  - `OP_JMP (0x40)`, `OP_JMP_IF_FALSE (0x41)`, `OP_JMP_IF_TRUE (0x42)`（支持 `if`/`and`/`or` 短路）
  - `OP_CALL (0x50)`（1 字节内置函数 ID + 1 字节实参个数）
  - `OP_RET (0xFF)`
- **硬上限（对齐 `07-memory-and-lifetime.md` §6）**：
  - 表达式源文本 ≤ `4 096 B`（`LNV_LAYOUT_MAX_EXPR_BYTES`）；
  - 表达式 AST 节点 ≤ `512`（`LNV_LAYOUT_MAX_EXPR_AST`）；
  - 字节码指令 ≤ `2 048` 字节，静态依赖路径 ≤ `64` 条/表达式；
  - 单次求值：步数 ≤ `10 000`（`LNV_LAYOUT_MAX_VM_STEPS`）、操作数栈深 ≤ `64`（`LNV_LAYOUT_MAX_VM_STACK`）、单字符串结果 ≤ `65 536 B`（`LNV_LAYOUT_MAX_STRING_BYTES`）；
  - 求值失败（超限/除零/类型不兼容）：**属性保持旧值**（若有 `fallback` 则回退至 `fallback`），不修改节点状态，通知 `on_eval_error`（每个绑定在同一错误码下节流，不刷屏）。
- **稳态零分配**：绑定虚拟机使用实例化时预分配的固定栈（64 槽）与每 `LnvLayoutInstance` 复用的暂存 `LnvStrBuf`；数值/布尔/枚举绑定在稳态求值期间 **0 堆分配**。

---

### 四、`.lnvlb` 二进制格式规范（v1）

所有多字节整数均为 **Little-Endian**，所有偏移从文件字节 0 计算，节起始偏移必须 4 字节对齐。**解码器必须逐字段按小端字节序解析，严禁将输入缓冲直接 `memcpy` 或强转为 C 结构体**（避免对齐/填充/字节序差异与未定义行为）。详细二进制布局表将在 `T3-LAY-02` 同步写入 `specs/lnvlb-format.md`。

#### 4.1 文件头（64 字节）

```c
typedef struct LnvlbHeader_ {
    uint8_t  magic[4];         /* 'L','N','V','L' (0x4C, 0x4E, 0x56, 0x4C) */
    uint16_t format_version;   /* 1 */
    uint16_t lang_major;       /* 1 */
    uint32_t flags;            /* bit0: HAS_DEBUG; bit1: HAS_THEME; others reserved (must be 0) */
    uint32_t total_size;       /* must equal input byte length; <= 8 MiB */
    uint64_t metadata_hash;    /* 64-bit hash of the widget/prop/event schema that was used at compile time (RFC-0043 §9.5) */
    uint32_t crc32c;           /* CRC32C of entire file [0..total_size) with bytes [24..28) zeroed */
    uint16_t doc_kind;         /* LnvLayoutDocKind */
    uint16_t section_count;    /* <= 32 */
    uint32_t reserved[8];      /* must be 0 */
} LnvlbHeader_;                /* 64 bytes */
```

#### 4.2 节目录与标准节

紧随文件头为 `section_count` 个 16 字节节项：

```c
typedef struct LnvlbSectionEntry_ {
    uint8_t  fourcc[4];        /* ASCII tag */
    uint32_t flags;            /* bit0: REQUIRED (loader rejects unknown required sections) */
    uint32_t offset;           /* 4-byte aligned, within [header+table, total_size] */
    uint32_t size;             /* offset + size <= total_size, no overlap between sections */
} LnvlbSectionEntry_;          /* 16 bytes */
```

| FourCC | 必需 | 内容 |
|---|---|---|
| `STRT` | 是 | UTF-8 字符串池（每个字符串以 `\0` 结尾，加载期整池校验 UTF-8 与结尾 NUL） |
| `SYMT` | 是 | 符号表：本文件引用的控件名、属性名、事件名、主题令牌名（字符串池索引 + 期望 `LnvValueType`）。**按名绑定**，即使运行时控件/属性 ID 新增或调整，也能在加载/实例化时按名重映射到当前 `LnvUi` 注册表 |
| `VALP` | 是 | 常量值池（固定头部 + 类型化载荷，支持全部 20 种 `LnvValueType`）。**`ENUM` 与 `FLAGS` 不存数字下标/位掩码，而按值名存字符串池索引**（`ENUM` 存 1 个 `uint32_t` 字符串池索引；`FLAGS` 存 `uint32_t count` + `uint32_t name_str_idx[count]`），防止控件元数据插入新枚举值导致静默错位 |
| `BCOD` | 否 | 绑定字节码程序表（依赖路径列表 + 常量索引 + 字节码切片 + 模式 + 可选 `fallback` 值索引） |
| `NODE` | 否* | 扁平前序节点表（节点类别：普通控件 / `Repeat` / `Slot` / 组件实例化；`sym_widget`、`id_str`、`class` 区间、属性区间、事件区间、绑定区间、`when_bcod`、`data_context_str`、父/子计数） |
| `COMP` | 否 | 组件定义表（名称、参数表含类型与默认值、模板节点区间） |
| `STYL` | 否 | `StyleSheet` 与 `Theme` 定义（基主题名、令牌表、选择器规则与 setter/transition 表） |
| `RESR` | 否 | `res://` 资源引用清单（供打包器/预加载器扫描，加载期校验规范化路径） |
| `DBUG` | 否 | 可选调试映射：源文件路径与每个节点/属性对应的字节偏移及行列号（发布可用 `layoutc build --strip-debug` 剥离） |

（\* `LNV_LAYOUT_DOC_UI` 与 `COMPONENT` 必需 `NODE`；`STYLE_SHEET`/`THEME` 必需 `STYL`。）

#### 4.3 不可信输入校验与版本/元数据兼容规则

- 严格校验：文件长度 `[64, 8 MiB]`、魔数、`format_version == 1`、`lang_major == 1`、`total_size == input_len`、保留字段为 0、CRC32C 匹配、节表无越界/无重叠、所有字符串/符号/值/节点索引在界内、节点树无环且深度 ≤ 256、节点总数 ≤ 200 000、字节码跳转目标与栈深静态验证（验证器确保执行不会栈下溢或栈上溢超 64）。
- 任一结构校验失败返回 `LNV_ERR_INVALID_DATA`（超资源上限返回 `LNV_ERR_LIMIT_EXCEEDED`；不支持的新版本或未知 `REQUIRED` 节返回 `LNV_ERR_UNSUPPORTED`），绝不崩溃或越界读取。
- **`metadata_hash` 不匹配与 `ENUM`/`FLAGS` 按名重映射**：`metadata_hash` 不匹配时不直接拒载，而是按 `SYMT` 名称在 `lnv_layout_instantiate` 时逐项查询 `lnv_ui_find_widget`/`lnv_ui_find_property`/`lnv_ui_find_event` 并核对 `LnvValueType`；同时 `VALP` 中所有 `ENUM`/`FLAGS` 常量在实例化时一律按值名对照当前属性的 `value_names` 重映射为运行时下标/位掩码（无论 `metadata_hash` 是否变化）。属性缺失、类型变化或枚举/标志值名找不到时，均按同一规则处理：产出诊断并跳过该属性（若控件本身不存在则返回 `LNV_ERR_NOT_FOUND`）。热重载（`lnv_layout_apply_patch`）时被跳过的属性保持节点现有的值，不清成默认；以后的文档不再写这个属性时才清除（KI-1314）。

---

### 五、UI 公共 API 增补（`include/lunivect/ui.h`）

对应 `docs/tasks/phase3-taskbook.md` §3.2 要求，在 `include/lunivect/ui.h` 增补/修订以下接口（均标 `@stability experimental`）：

#### 5.1 路径查找：`lnv_ui_find`（扩展现有函数）与 `lnv_node_name`

`include/lunivect/ui.h`（RFC-0011 §3）已有：

```c
LNV_API LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name);
LNV_API LnvNode   lnv_ui_find(const LnvUi *ui, LnvNode scope, const char *path);
```

本 RFC 扩展其语义并新增读取接口（**不破坏任何现有调用方**）：

```c
/**
 * Return the lookup name set on `node` via lnv_node_set_name (RFC-0015 §5.1).
 * @return Borrowed NUL-terminated UTF-8 string valid until the next mutating call or lnv_ui_update,
 *         or NULL if unnamed/invalid/wrong thread.
 * @ownership Borrowed pointer owned by `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API const char *lnv_node_name(const LnvUi *ui, LnvNode node);
```

- **`lnv_node_set_name` 约束补充（OQ-1 定稿）**：`name` 不得包含 `'/'` 字符（否则返回 `LNV_ERR_INVALID_ARGUMENT`）；传 `""` 维持现有行为（与 `NULL` 一样表示清除名称，见 `src/ui/ui_tree.c:1103`）。
- **`lnv_ui_find(ui, scope, path)` 路径规则**：
  - `scope` 为 `{0}` 时从 `lnv_ui_root(ui)` 开始搜索；
  - `path` 不含 `'/'` 时：与 RFC-0011 §3 完全一致——在 `scope` 子树（含 `scope` 自身）按文档前序返回第一个 `name == path` 的节点；
  - `path` 含 `'/'` 时：按 `'/'` 切分为段 `seg_0 / seg_1 / ... / seg_k`（最多 64 段；若存在空段如 `"/a"`、`"a/"`、`"a//b"` 则立即返回 `{0}`）。第 0 段在 `scope` 子树（含 `scope` 自身）按文档前序找第一个匹配节点 `n_0`；随后每段 `seg_j` 在 `n_{j-1}` 的**严格后代**中按文档前序找第一个匹配节点 `n_j`。任一段找不到返回 `{0}`。
  - 例：组件实例根节点 `id = "player"`，其内部按钮 `id = "playBtn"`，调用 `lnv_ui_find(ui, (LnvNode){0}, "player/playBtn")` 精准命中该按钮，不受其他子树同名 `"playBtn"` 干扰。

#### 5.2 命名事件处理器：`lnv_ui_register_handler` / `lnv_ui_unregister_handler`

```c
/**
 * Register a named UI event handler on `ui` for declarative layouts (RFC-0015 §5.2).
 * Layouts referencing `onClick = "<name>"` dispatch indirectly through this table, so
 * unregistering a handler immediately prevents further calls without dangling function pointers.
 * @param name Non-empty valid UTF-8 identifier (<= 128 bytes, no NUL).
 * @param fn   Handler callback (must be non-NULL).
 * @param user Borrowed caller context passed to `fn`; must remain valid until unregistered or `ui` destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS (name already registered),
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies `name`; borrows `user`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_register_handler(LnvUi *ui, const char *name,
                                          LnvUiHandlerFn fn, void *user);

/**
 * Unregister a named UI event handler previously added with lnv_ui_register_handler (RFC-0015 §5.2).
 * No-op if `name` is not registered or `ui` is NULL. Safe to call from inside a handler callback;
 * guaranteed no further callbacks to the removed handler after return.
 * @return None.
 * @ownership Releases the internal registration entry.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_ui_unregister_handler(LnvUi *ui, const char *name);
```

- **间接表与延迟解析**：Layout 实例化 `onClick = "handleStart"` 时，在目标节点上通过 `lnv_node_on` 挂载一个轻量转发器，事件触发时按驻留名称 ID 在 `ui` 的命名处理器哈希表中 O(1) 查找并调用当前注册的 `(fn, user)`。
  - 好处 1：允许应用在 `lnv_layout_instantiate` 之前**或之后**注册处理器；
  - 好处 2：调用 `lnv_ui_unregister_handler` 后，旧 `user` 指针可立即释放，后续即使事件再次触发也不会悬空调用（跳过并记 Debug 级日志）；
  - 好处 3：热重载替换节点树无需重新注册宿主处理器。
- 命名处理器上限：`LNV_UI_MAX_HANDLERS = 4096u`（超过返回 `LNV_ERR_LIMIT_EXCEEDED`）。

---

### 六、Layout 运行时公共 C API（`include/lunivect/layout.h`）

#### 6.1 常量、对象与诊断结构

```c
#define LNV_LAYOUT_MAX_FILE_BYTES   (8u << 20)   /* 8 MiB (07-memory §6) */
#define LNV_LAYOUT_MAX_DEPTH        256u
#define LNV_LAYOUT_MAX_NODES        200000u
#define LNV_LAYOUT_MAX_USES_DEPTH   16u
#define LNV_LAYOUT_MAX_EXPR_BYTES   4096u
#define LNV_LAYOUT_MAX_EXPR_AST     512u
#define LNV_LAYOUT_MAX_VM_STEPS     10000u
#define LNV_LAYOUT_MAX_VM_STACK     64u
#define LNV_LAYOUT_MAX_STRING_BYTES 65536u
#define LNV_LAYOUT_MAX_REPEAT_ITEMS 4096u

typedef struct LnvLayoutDoc      LnvLayoutDoc;      /* immutable; ref-counted [any-thread] */
typedef struct LnvLayoutInstance LnvLayoutInstance; /* bound to one LnvUi [owner-thread] */
typedef struct LnvLayoutDiagList LnvLayoutDiagList; /* owned diagnostic list [any-thread read] */

typedef uint32_t LnvLayoutDocKind;
#define LNV_LAYOUT_DOC_UI          0u
#define LNV_LAYOUT_DOC_LIBRARY     1u
#define LNV_LAYOUT_DOC_COMPONENT   2u
#define LNV_LAYOUT_DOC_STYLE_SHEET 3u
#define LNV_LAYOUT_DOC_THEME       4u

typedef uint32_t LnvLayoutSeverity;
#define LNV_LAYOUT_DIAG_ERROR   0u
#define LNV_LAYOUT_DIAG_WARNING 1u
#define LNV_LAYOUT_DIAG_INFO    2u
#define LNV_LAYOUT_DIAG_HINT    3u

typedef struct LnvLayoutDiag {
    const char *code;          /* e.g. "LNVL3002" */
    LnvLayoutSeverity severity;
    const char *file;          /* source URI or "<memory>" */
    uint32_t byte_offset;
    uint32_t byte_length;
    uint32_t line;             /* 1-based */
    uint32_t column;           /* 1-based UTF-8 byte column */
    const char *message;
    const char *hint;          /* NULL if none */
} LnvLayoutDiag;
```

诊断列表查询（`[any-thread]` 只读，通过 `lnv_layout_diag_list_destroy` 释放）；`LnvLayoutDiag` 中的 `code`、`file`、`message`、`hint` 指针均借用自 `list`，在 `lnv_layout_diag_list_destroy(list)` 之前保持有效：

```c
LNV_API uint32_t lnv_layout_diag_count(const LnvLayoutDiagList *list);
LNV_API LnvResult lnv_layout_diag_get(const LnvLayoutDiagList *list, uint32_t index,
                                      LnvLayoutDiag *out_diag);
LNV_API void lnv_layout_diag_list_destroy(LnvLayoutDiagList *list);
```

#### 6.2 加载文档（`[any-thread]`，不可变可跨窗口复用）

```c
#define LNV_LAYOUT_LOAD_FAST_NO_TRIVIA 0x1u /* text only: skip trivia retention when CST not needed */
#define LNV_LAYOUT_LOAD_KEEP_CST       0x2u /* text only: keep lossless CST for tooling/formatting */

typedef struct LnvLayoutLoadDesc {
    uint32_t size;
    const char *source_name;         /* diagnostic label, e.g. "res://ui/main.lnvl"; NULL = "<memory>" */
    const LnvFileSystem *fs;         /* load_text (uses) / load_uri only; IGNORED by load_binary (self-contained .lnvlb) */
    uint32_t flags;                  /* LNV_LAYOUT_LOAD_* */
} LnvLayoutLoadDesc;

LNV_API LnvResult lnv_layout_load_text(LnvContext *ctx, const char *utf8, size_t len,
                                       const LnvLayoutLoadDesc *desc,
                                       LnvLayoutDoc **out_doc,
                                       LnvLayoutDiagList **out_diags);

LNV_API LnvResult lnv_layout_load_binary(LnvContext *ctx, const void *bytes, size_t len,
                                         const LnvLayoutLoadDesc *desc,
                                         LnvLayoutDoc **out_doc,
                                         LnvLayoutDiagList **out_diags);

LNV_API LnvResult lnv_layout_load_uri(LnvContext *ctx, const char *res_uri,
                                      const LnvLayoutLoadDesc *desc,
                                      LnvLayoutDoc **out_doc,
                                      LnvLayoutDiagList **out_diags);

LNV_API void lnv_layout_doc_retain(LnvLayoutDoc *doc);
LNV_API void lnv_layout_doc_release(LnvLayoutDoc *doc);
LNV_API LnvLayoutDocKind lnv_layout_doc_kind(const LnvLayoutDoc *doc);
LNV_API LnvResult lnv_layout_doc_create_theme(LnvLayoutDoc *doc, LnvTheme *base_override,
                                              LnvTheme **out_theme);
```

- **线程与 `desc->fs` 规则**：`lnv_layout_load_text/binary/uri` 标记 `[any-thread]`，其中 `desc->fs` 的回调在**调用线程**上同步执行；同一 `LnvFileSystem` 实例能否跨线程共用遵循 `include/lunivect/core/fs.h` 的约定。`lnv_layout_load_binary` 因为 `.lnvlb` 已在编译期静态链接全部 `uses`（自包含），**忽略 `desc->fs`**。
- **失败与诊断**：当文档存在语法或语义错误时，`lnv_layout_load_*` 返回 `LNV_ERR_PARSE`（或 `LNV_ERR_INVALID_DATA` / `LNV_ERR_LIMIT_EXCEEDED`），`*out_doc` 置 `NULL`，若 `out_diags != NULL` 则**仍然**输出完整诊断列表供调用方或开发叠加层展示；即使加载成功，若存在 warning/info，`*out_diags` 也会携带它们（无诊断时可写 `NULL` 或空列表，调用方统一用 `lnv_layout_diag_list_destroy` 释放）。
- **`lnv_layout_load_uri`**：用 `lnv_res_uri_to_path` 规范化 `res_uri`，经 `desc->fs`（必须非 `NULL`）读入全文件（上限 8 MiB），若前 4 字节为 `"LNVL"` 走 `load_binary`，否则走 `load_text`。

#### 6.3 实例化、绑定求值与差量热重载（`[owner-thread]`）

```c
typedef struct LnvLayoutResolveHooks {
    uint32_t size;
    void *user;
    /* Optional: resolve `res://...` to a borrowed LnvRender2DImage (app owns image lifetime). */
    LnvResult (*resolve_image)(void *user, const char *res_uri, LnvRender2DImage *out_image);
    /* Optional: localize `key` into `out_utf8`. Returning LNV_ERR_NOT_FOUND falls back to `key`. */
    LnvResult (*resolve_tr)(void *user, const char *key, const LnvValue *args, uint32_t arg_count,
                            LnvStrBuf *out_utf8);
} LnvLayoutResolveHooks;

typedef void (*LnvLayoutEvalErrorFn)(void *user, LnvNode node, LnvPropId prop,
                                     LnvResult error, const char *message);

typedef struct LnvLayoutInstantiateDesc {
    uint32_t size;
    LnvNode parent;                      /* {0} = lnv_ui_root(ui); else existing container node */
    LnvModel *model;                     /* borrowed; NULL = bindings keep fallback/default */
    const LnvLayoutResolveHooks *hooks;  /* copied struct; hooks->user borrowed */
    LnvLayoutEvalErrorFn on_eval_error;  /* optional runtime binding error notification */
    void *user;                          /* borrowed for on_eval_error */
} LnvLayoutInstantiateDesc;

typedef struct LnvLayoutPatchStats {
    uint32_t nodes_preserved;
    uint32_t nodes_created;
    uint32_t nodes_destroyed;
    uint32_t properties_updated;
} LnvLayoutPatchStats;

LNV_API LnvResult lnv_layout_instantiate(LnvUi *ui, LnvLayoutDoc *doc,
                                         const LnvLayoutInstantiateDesc *desc,
                                         LnvLayoutInstance **out_instance);

LNV_API void lnv_layout_instance_destroy(LnvLayoutInstance *inst);
LNV_API LnvNode lnv_layout_instance_root(const LnvLayoutInstance *inst);
LNV_API LnvResult lnv_layout_instance_set_model(LnvLayoutInstance *inst, LnvModel *model);

LNV_API LnvResult lnv_layout_apply_patch(LnvLayoutInstance *inst, LnvLayoutDoc *new_doc,
                                         LnvLayoutPatchStats *out_stats);
```

- **所有权与生命周期**：
  - `LnvLayoutInstance` 持有对 `doc` 的一次 `retain` 引用，以及指向其创建的全部 UI 节点、事件订阅、模型订阅的内部表；
  - 必须在 `lnv_ui_destroy(ui)` 之前调用 `lnv_layout_instance_destroy(inst)`（`inst` 销毁时自动取消所有 `LnvModel` 订阅并调用 `lnv_node_destroy(ui, root)` 清理其创建的子树，避免 UAF）；
  - `lnv_layout_instantiate` 若中途 OOM 或创建失败，必须原子回滚已创建的节点与订阅，不留半截树。
- **差量热重载（`lnv_layout_apply_patch`）语义**：
  1. `new_doc` 必须为 `LNV_LAYOUT_DOC_UI`（否则返回 `LNV_ERR_INVALID_ARGUMENT`，旧树完全不动）；
  2. 节点稳定键匹配优先级：`id` > 组件实例路径 > `Repeat` 项 `key` > `(控件类型名, 同类型兄弟出现序号)`；
  3. 匹配且控件类相同：**原地保留 `LnvNode`**（焦点、`ScrollView`/`ListView` 滚动位置、`TextField` 文本/光标/撤销栈、展开与选中状态、正在播放的属性动画全部自动保留），仅对增/改属性调用 `lnv_node_set`，对删去的旧属性调用 `lnv_node_clear`，对变化的绑定重新订阅并立即求值；
  4. 匹配但控件类改变：销毁旧节点子树并在相同兄弟位置插入新节点；
  5. 新增/删除节点：仅增删变化子树；删除节点含焦点时，按 `RFC-0011` §7.3 由 UI 将焦点安全移至最近可聚焦祖先或清空；
  6. 仅样式/主题变更：重建实例局部 `LnvTheme` 并调用 `lnv_node_set_theme`，触发最小范围重新协调；
  7. **补丁失败后的契约（如中途 OOM，须在 `T3-LAY-03` 配 OOM 注入测试验证）**：
     - 失败后返回 `LNV_ERR_OUT_OF_MEMORY`（或对应错误码）并记错误日志，不要求将已生效的节点或属性完全退回旧状态，但 **`inst` 仍然有效**（可继续渲染、交互、换语言、再次打补丁或正常销毁）；
     - 绝不遗留半初始化绑定槽位（绑定失败、`ui_bind_sub` 为 0 的槽位绝不挂入节点链表）或悬空模型/事件订阅；
     - 节点查找名称与内容保持一致（类与局部主题准备失败时不会提前改名），且此后调用 `lnv_layout_instance_retranslate` 不会产生虚假错误；
     - 再次调用 `lnv_layout_apply_patch`（无论传入同一份 `new_doc` 还是更新的文档）都能可靠收敛到目标状态；
     - **文档引用保活防 UAF**：实例持有的 `LnvLayoutDoc` 引用集合必须覆盖树上仍在使用的全部字节码与字符串（部分应用失败时同时保留对旧文档与新文档的 `retain` 引用，直至下一次成功的 `apply_patch` 替换全部引用或 `lnv_layout_instance_destroy` 统一释放），确保调用方在 `apply_patch` 返回后立刻 `release(new_doc)` 绝不触发 UAF。

#### 6.4 公共 API 契约汇总表（`@thread` / `@ownership` / `@return`）

| 函数 | `@thread` | `@ownership` | `@return` |
|---|---|---|---|
| `lnv_node_name` | `owner-thread` | 借用指针（有效至下次修改/`update`） | `const char *` 或 `NULL` |
| `lnv_ui_find` | `owner-thread` | 借用句柄 | `LnvNode` 或 `{0}` |
| `lnv_ui_register_handler` | `owner-thread` | 拷贝 `name`，借用 `user` | `OK`, `INVALID_ARGUMENT`, `ALREADY_EXISTS`, `LIMIT_EXCEEDED`, `OUT_OF_MEMORY`, `WRONG_THREAD` |
| `lnv_ui_unregister_handler` | `owner-thread` | 释放注册项 | `void` |
| `lnv_layout_load_text/binary/uri` | `any-thread` | 调用方获 `*out_doc`（1 引用）与 `*out_diags` | `OK`, `INVALID_ARGUMENT`, `PARSE`, `INVALID_DATA`, `NOT_FOUND`, `ACCESS_DENIED`, `LIMIT_EXCEEDED`, `UNSUPPORTED`, `IO`, `OUT_OF_MEMORY` |
| `lnv_layout_doc_retain/release` | `any-thread` | 原子增减引用计数（`NULL` 无操作） | `void` |
| `lnv_layout_doc_kind` | `any-thread` | 纯查询 | `LnvLayoutDocKind` |
| `lnv_layout_doc_create_theme` | `any-thread` | 调用方获 `*out_theme`（1 引用） | `OK`, `INVALID_ARGUMENT`, `PRECONDITION`, `LIMIT_EXCEEDED`, `OUT_OF_MEMORY` |
| `lnv_layout_diag_count/get/destroy` | `any-thread` | 只读查询 / 释放诊断列表 | `uint32_t` / `LnvResult` / `void` |
| `lnv_layout_instantiate` | `owner-thread` | 持有 `doc` 1 引用；借用 `ui`/`model`/`hooks->user` | `OK`, `INVALID_ARGUMENT`, `STALE_HANDLE`, `NOT_FOUND`, `PRECONDITION`, `LIMIT_EXCEEDED`, `OUT_OF_MEMORY`, `WRONG_THREAD` |
| `lnv_layout_instance_destroy` | `owner-thread` | 释放实例、取消订阅、销毁创建的子树 | `void` |
| `lnv_layout_instance_root` | `owner-thread` | 借用句柄 | `LnvNode` 或 `{0}` |
| `lnv_layout_instance_set_model` | `owner-thread` | 借用新 `model`（替换并重绑） | `OK`, `INVALID_ARGUMENT`, `OUT_OF_MEMORY`, `WRONG_THREAD` |
| `lnv_layout_apply_patch` | `owner-thread` | 切换持有 `new_doc` 1 引用并释放旧 `doc` | `OK`, `INVALID_ARGUMENT`, `NOT_FOUND`, `PRECONDITION`, `LIMIT_EXCEEDED`, `OUT_OF_MEMORY`, `WRONG_THREAD` |

---

### 七、`layoutc` CLI 参数与 JSON 诊断格式

`tools/layoutc/` 仅链接 `Lunivect::LayoutSyntax`（`Lunivect::Core`），可在无图形环境毫秒级运行。

#### 7.1 CLI 命令

| 命令 | 参数 | 退出码 |
|---|---|---|
| `layoutc check <files...>` | `[--res-root DIR]` `[--widgets FILE]...` `[--handlers FILE]` `[--model-schema FILE]` `[--format text\|json]` `[--warnings-as-errors]` `[--no-lint]` | `0` 无错误；`1` 有诊断错误（或开启 `--warnings-as-errors` 时有警告）；`2` CLI/IO 错误 |
| `layoutc build <input.lnvl> -o <out.lnvlb>` | `[--res-root DIR]` `[--widgets FILE]...` `[--strip-debug]` `[--format text\|json]` | 同上 |
| `layoutc fmt <files...>` | `[--check \| --write]` `[--indent 4]` | `0` 格式已规范/写回成功；`1` `--check` 检测到差异或存在语法错误；`2` CLI/IO 错误 |
| `layoutc --version` | — | `0`（输出版本号与 `metadata_hash`） |

- `--widgets FILE`：应用自己写的控件，可以写多次；文件由 `lnv_layout_schema_write_json` 导出，格式见 `RFC-0043` §9.4（`T5-UI-12`）。文件有错时返回 `2`。
- `--handlers FILE` 与 `--model-schema FILE` 文件格式：`--handlers` 为 UTF-8 JSON 字符串数组（如 `["handleStart", "handleStop"]`）；`--model-schema` 为 UTF-8 JSON 对象（键为点分/数组路径模板，值为 `LnvValueType` 名，如 `{ "tracks.count": "INT32", "tracks[].name": "STRING" }`），完整 Schema 与校验细节由 `T3-LAY-02` 的 `specs/` 文档定义。

#### 7.2 诊断码分段（`LNVL1xxx`–`6xxx`）

| 段 | 类别 | 代表码 |
|---|---|---|
| `LNVL1xxx` | 词法与编码 | `1001` 非法 UTF-8/BOM 位置、`1002` 未闭合字符串/长括号、`1003` 非法转义、`1004` 数值溢出/格式错误、`1005` 未知字符、`1009` 不支持的语言主版本 |
| `LNVL2xxx` | 语法与结构 | `2001` 意外记号、`2002` 缺少 `}`、`2003` 嵌套深度超 256、`2004` 文件/节点超上限、`2005` 保留字误用、`2008` 附加属性未用 `["A.b"]` 写法 |
| `LNVL3xxx` | 语义与类型 | `3001` 未知控件/组件、`3002` 未知属性（带编辑距离建议）、`3003` 属性类型/单位不匹配、`3004` 数值越界、`3005` 未知枚举值（带建议）、`3006` 重复 `id`、`3007` 内容模型违规（如 `Text` 含子节点）、`3008` 未知事件、`3009` 组件循环引用、`3010` `id` 含非法字符 `'/'` |
| `LNVL4xxx` | 绑定与表达式 | `4001` 绑定表达式语法错、`4002` 未知白名单函数/实参数错、`4003` `twoway` 使用非常量路径、`4004` 表达式长度/AST/字节码超限、`4005` 绑定路径不匹配模型 Schema（仅提供 `--model-schema` 时） |
| `LNVL5xxx` | 资源与导入 | `5001` 非法 `res://` URI 或路径逃逸、`5002` `uses` 循环引用或深度超 16、`5003` 资源文件不存在（仅提供 `--res-root` 时）、`5004` 未知主题令牌 |
| `LNVL6xxx` | 规范检查（Lint） | `6001` 缺省版本指令（info）、`6002` 控件缺少可访问名称（`Image` / 无字 `Button`）、`6003` `wrap` 容器内使用 `fill` 子项、`6004` `Repeat` 疑似大列表建议改用 `ListView`、`6005` 按钮事件用 `cmd` 建议直接设 `command` 属性、`6006` 已弃用属性 |

#### 7.3 JSON 诊断格式（`--format json`，输出至 `stdout`）

```json
{
  "schema_version": 1,
  "metadata_hash": "0x0123456789abcdef",
  "ok": false,
  "diagnostics": [
    {
      "code": "LNVL3002",
      "severity": "error",
      "file": "res://ui/main.lnvl",
      "span": {
        "offset": 182,
        "length": 6,
        "start_line": 14,
        "start_col": 5,
        "end_line": 14,
        "end_col": 11
      },
      "message": "'Button' has no property 'colour'",
      "hint": "did you mean 'color'?",
      "fix": {
        "offset": 182,
        "length": 6,
        "replacement": "color"
      }
    }
  ]
}
```

---

### 八、`schemas/layout.schema.json`

`tools/metagen/metagen.py` 在 `T3-LAY-02` 中补齐 `schemas/layout.schema.json` 生成并登记进 `tools/checks/generated.json`：

- 描述 `.lnvl` 的等价 JSON 表示（`$schema` Draft 2020-12），按 `metadata/widgets/*.json` 自动枚举每个控件允许的属性、类型、枚举值、附加属性、事件名与内容模型；
- 供外部 AI 管线、编辑器校验与 `T3-AI-02` 评测框架使用；运行时绝不加载或解析 JSON。

---

### 九、测试、Fuzz、基准与三阶段实施拆分

| 阶段 | 任务 ID | 核心交付与自动化验收 |
|---|---|---|
| 1 | `T3-LAY-01` | 冻结 `specs/layout.ebnf`（`Normative`）与 `ADR-0006`（转 `Accepted`）；实现 `src/layout/syntax/`（Lexer、LL(2) Parser、错误恢复、绿/红 CST、增量解析、AST 视图、格式化器）；正/反例各 ≥ 300 条覆盖全部 `LNVL1xxx`/`2xxx`；性质测试（`print(parse(s)) == s` 逐字节无损、单字符增量 == 全量）；CI 以 Lua 5.4/5.5 校验全部正例加 `return ` 可 `load`（注：Lua `load()` 对字符串不自动跳过 UTF-8 BOM，CI 测试脚本在拼接 `return ` 前先剥离首部 3 字节 BOM）；`fuzz_layout_syntax` 60 s 冒烟；`check_repo.py` 确认 `syntax/` 仅依赖 Core |
| 2 | `T3-LAY-02` | `metagen` 生成 `layout_schema_tables.c` 与 `schemas/layout.schema.json`；实现 `src/layout/sema/`（语义、绑定子解析器、字节码编译器）、`src/layout/binary/`（`.lnvlb` 逐字段小端编码/解码器、全文件 CRC32C、`ENUM`/`FLAGS` 按值名编码、`uses` 静态链接自包含与 `specs/lnvlb-format.md`）与 `tools/layoutc/`（`check`/`build`/`fmt`）；每个 `LNVL3xxx`–`6xxx` 诊断码至少 1 条正/反例；`fuzz_layout_bind` 60 s 冒烟；`B-LAYOUT-PARSE` 基准验证 1 万行 `.lnvl` Release 单线程解析+语义 ≤ 20 ms |
| 3 | `T3-LAY-03` | `ui.h` 增补（`lnv_ui_find` 路径查找、`lnv_node_name`、`lnv_node_set_name` 拒绝 `'/'`、`lnv_ui_register_handler`/`unregister_handler`）与 `LnvStore` 数组下标路径及 `[` 段边界前缀通知测试；实现 `include/lunivect/layout.h` 与 `src/layout/runtime/`（加载器、字节码求值器、`Repeat`/`when`/`Component`/`Theme`、差量热重载）；新增 `examples/layout-demo/`；验收：`.lnvl` 与 `.lnvlb` 实例化同界面产生**逐像素一致**的离屏 Golden、热重载保留焦点/滚动位置/文本框内容与光标、`lnv_layout_apply_patch` OOM 注入失败契约与文档引用保活零泄漏/零 UAF、稳态数值绑定求值 0 堆分配、`.lnvlb` 加载+实例化 1 000 节点 ≤ 5 ms、`fuzz_layout_binary` 60 s 冒烟 |

---

### 十、未决问题决定（2026-12-09，Claude 审定，已记入 `DECISIONS.md`）

| 编号 | 问题 | 定稿决定 |
|---|---|---|
| OQ-1 | `lnv_ui_find` 路径查找接口形式 | **方案 A**：保留 3 参数签名并扩展 `'/'` 分段查找，新增 `lnv_node_name`；`lnv_node_set_name` 新增拒绝 `'/'`，`""` 维持与 `NULL` 相同（清除名称）。 |
| OQ-2 | `lnv_ui_register_handler` 重名时的行为 | **方案 A**：重名返回 `LNV_ERR_ALREADY_EXISTS`。 |
| OQ-3 | `Repeat` 与 `LnvModel` 集合协议 | **方案 A + 路径修订**：沿用路径协议并正式修订 `RFC-0011` §9 路径文法（支持 `[index]`，`.` 与 `[` 均为段边界）及集合变更通知协议（见 §2.6）。 |
| OQ-4 | `docs/layout/01-layout-language.md` §14 LQ-2～LQ-5 v1 边界 | **同意裁剪**：集合过滤、ICU 复数、`Storyboard` 不进 v1；组件参数默认值与 `{ Slot; }` 插槽进 v1（已同步写入 `01-layout-language.md` §14）。 |
| OQ-5 | `ADR-0006` 语法部分与 `specs/layout.ebnf` 冻结时机 | **方案 A**：`specs/layout.ebnf` 标 `Normative` 与 `ADR-0006` 转 `Accepted` 放在 `T3-LAY-01` PR 中随 Lua 5.4/5.5 兼容测试一并提交。 |
