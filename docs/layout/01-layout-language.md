# Layout 01 · Lunivect Layout 语言（`.lnvl`）正式草案

> 状态：Phase 0 草案 v0.1 · 2026-12-01 · 对应决策：ADR-0006（Proposed）
> 规范性文法单独存放于 [`specs/layout.ebnf`](../../specs/layout.ebnf)；本文是说明与语义。**语法未冻结**，Phase 3 冻结 v1。

## 1. 设计原则

1. **语法是 Lua 表构造器的严格子集**：继承 AndLua 的直观写法；任何 `.lnvl` 文件前加 `return` 即为合法 Lua 表达式——现有 Lua 编辑器可高亮，AndLua 用户零学习成本。
2. **不嵌入 Lua VM，不执行任何代码**：Lunivect 有自己的解析器；只允许字面量、节点、值表和一组固定的内建形式（`bind`、`res`、`theme`…）。
3. **机器易读易写**：无缩进敏感、无运算符优先级（表达式只出现在绑定字符串内）、无宏。
4. **每个属性都可被静态检查**：类型、属性名、事件名、枚举值都来自控件元数据。
5. **对编辑器友好**：无损 CST（保留注释、空白、分隔符风格）使 Studio 可以只修改必要的字节。

### 扩展名

原定 `.lvl` 与大量游戏关卡文件扩展名冲突（Lunivect 也面向游戏开发），建议改为 **`.lnvl`**（文本）与 **`.lnvlb`**（二进制）。冲突检索未执行；最终由负责人在 ADR-0006 中确认。

## 2. 示例

```lua
--! lnvl 1
{
    Window;
    id = "main";
    title = tr "app.title";
    width = 1280;
    height = 720;
    uses = { "res://ui/components.lnvl", "res://ui/styles.lnvl" };

    {
        Column;
        padding = 24;
        gap = 12;

        {
            Text;
            text = "Hello Lunivect";
            fontSize = 28;
        };

        {
            Button;
            id = "start";
            text = "Start";
            width = "fill";
            class = "primary";
            enabled = bind "session.canStart";
            onClick = "handleStart";          -- 宿主注册的处理器名，不是代码
        };

        {
            Repeat;
            items = bind "recentProjects";
            key = "path";
            { ProjectRow; title = bind "item.name"; subtitle = bind "item.path" };
        };

        {
            Text;
            when = bind "recentProjects.count == 0";   -- 结构性条件：为假时节点不存在
            text = tr "home.empty";
            foreground = theme "color.textMuted";
        };
    };
};
```

任务书中的原始示例无需修改即可被本文法接受（其根节点末尾的 `;` 被允许）。

## 3. 词法

| 记号 | 规则 |
|---|---|
| 编码 | UTF-8（可带 BOM，解析器忽略；格式化器不写 BOM）；非法 UTF-8 为错误 |
| 空白 | 空格、制表符、`\r`、`\n`（行号统计按 `\n`，`\r\n` 视为一个换行） |
| 注释 | `-- 行注释`；`--[[ 块注释 ]]`、`--[==[ … ]==]`（Lua 长括号） |
| 版本指令 | 首行 `--! lnvl <major>`（对 Lua 而言是注释）；缺省视为当前主版本并给出提示 |
| 名称 | `[A-Za-z_][A-Za-z0-9_]*`，排除 Lua 关键字与内建名（§5.4） |
| 字符串 | Lua 短字符串（`"…"`、`'…'`，转义 `\n \t \\ \" \' \xHH \ddd \u{XXXX} \z`）与长括号字符串 `[[…]]`、`[=[…]=]` |
| 数字 | Lua 数值：十进制整数/小数/指数，十六进制 `0x…`（含十六进制小数）；超出 `double` 有限范围为错误 |
| 标点 | `{ } [ ] ( ) = , ; .` |

## 4. 文法（摘要；规范版见 `specs/layout.ebnf`）

```ebnf
document     = [ "return" ] , node , [ ";" ] ;
node         = "{" , type_name , [ sep , [ elements ] ] , "}" ;
elements     = element , { sep , element } , [ sep ] ;
element      = field | node ;
field        = name , "=" , value
             | "[" , string , "]" , "=" , value ;
value        = literal | node | value_table | intrinsic ;
literal      = string | number | "true" | "false" | "nil" ;
value_table  = "{" , [ items ] , "}" ;            (* 首项不能是裸名称：据此与 node 区分 *)
items        = item , { sep , item } , [ sep ] ;
item         = field | value ;
intrinsic    = intrinsic_name , ( string | value_table | "(" , [ value , { "," , value } ] , ")" ) ;
intrinsic_name = "bind" | "res" | "theme" | "tr" | "cmd" | "param" | "style" ;
type_name    = name , { "." , name } ;            (* 控件和组件的名字都不带点 *)
sep          = "," | ";" ;
```

**节点与值表的区分**（LL(2)）：`{` 之后若是名称，且其后紧跟 `;`、`,`、`}` 或 `.` → 节点；若紧跟 `=` → 值表中的字段；若名称是内建名且紧跟字符串/`{`/`(` → 值表中的内建调用。裸名称**只**能出现在节点类型位置——枚举值一律写成字符串（`align = "center"`），从而消除歧义。

## 5. 语义

### 5.1 节点

- 第一项是类型名，解析为：控件 → 组件（`Component`）→ 错误。
- 内置控件直接可用。应用自己用 C 写的控件要先告诉解析它的一方：运行时加载时给 `LnvLayoutLoadDesc.schema`，`layoutc` 和 `lnvl-ls` 用 `--widgets widgets.json`，否则报 `LNVL3001`。两样都由应用导出，见[怎么自己做控件](../guides/07-custom-widgets.md)。
- 字段：属性（元数据中声明）、事件（`on` 前缀，元数据中声明）、通用字段（`id`、`class`、`when`、`style`）。
- 位置项（无名节点）：子节点。控件元数据声明内容模型：`none`（不接受子节点）、`single`、`multiple`、`slots`。
- 具名插槽：属性值是节点，例如 `header = { Text; text = "Title" }`（元数据声明 `slot` 类型的属性）。

### 5.2 值与类型

| 布局写法 | 目标类型 | 说明 |
|---|---|---|
| `12` | Length（dp）/ float / int | 按属性类型解释 |
| `"50%"`、`"fill"`、`"wrap"`、`"2*"`、`"1.5em"`、`"3px"` | Length | 单位见 UI 文档 §5.1 |
| `{ 8, 12 }` / `{ 8, 12, 8, 12 }` / `{ left = 8, top = 4 }` | Thickness | 2 值=水平/垂直，4 值=左上右下（左/右在 RTL 下镜像为 start/end） |
| `"#RRGGBB"`、`"#RRGGBBAA"` | Color | sRGB |
| `"color(display-p3 1 0.45 0.1)"`、`"oklch(0.72 0.19 45)"`，末尾可以加 ` / 0.5`（不透明度） | Color | 可以超出 sRGB（RFC-0055 §4.6）。只收数字，不收百分号、`deg` 和 `none`。普通窗口里显示最接近的 sRGB 颜色；阴影、滤镜里和经过 `bind` 传的也是最接近的 |
| `"center"` | Enum | 必须是元数据中的值 |
| `res "res://img/logo.png"` | ImageRef / FontRef / 资源 | 只允许 `res://` |
| `theme "color.accent"` | 任意 | 主题令牌引用，类型由令牌定义检查；内置主题的令牌和用途见[令牌表](../api/theme-tokens.md) |
| `tr "home.empty"` | String | 本地化键 |
| `cmd "app.save"` | CommandRef | 命令 ID |
| `bind …` | 与属性同类型 | 见 §6 |
| `nil` | — | 等价于不写该属性（用于覆盖继承/样式时显式恢复默认） |

### 5.3 作用域与名称

| 名称 | 作用域 |
|---|---|
| `id` | 文件或组件实例内唯一；外部通过 `lnv_ui_find(ui, "main/start")` 以路径访问（组件实例形成路径段） |
| 绑定路径根 | 窗口的数据上下文（`LnvModel`）；`DataContext` 字段可把子树的根改为某个子路径 |
| `item` / `index` | `Repeat` 与列表项模板内 |
| `param.<name>` | 组件内部 |
| 主题令牌 | 当前主题作用域 |

### 5.4 保留字

Lua 关键字（`and break do else elseif end false for function goto if in local nil not or repeat return then true until while`）与内建名（`bind res theme tr cmd param style`）不能作为类型名或属性名。

### 5.5 内建结构节点

| 节点 | 作用 |
|---|---|
| `Repeat` | `items = bind …`、`key = "字段名"`（稳定键，热重载与 diff 用）、唯一子节点为模板。适合 < 1000 项；更大列表 Layout 编译器提示改用 `ListView` |
| `Component` | 定义可复用组件：`name`、`params = { title = "String", count = "Int32" }`、唯一子节点为模板；参数最多 64 个；调用处传参支持常量、单向/双向/一次性 `bind`、外层 `param` 与 `tr(...)`（RFC-0044） |
| `StyleSheet` | `rules = { ["Button.primary:hover"] = { background = theme "color.accentHover" } }` |
| `Theme` | `name`、`base`、`tokens = { ["color.accent"] = "#7C3AED", ["radius.sm"] = 6 }` |
| `machine = { … }` | 任意节点的动画状态机（`RFC-0058`）：`states` 里是每个状态下哪些属性是什么（`["id.属性"] = 值`），`transitions` 是什么时候换，`timing` 是怎么动。写法见[指南 3.23](../guides/03-ui-and-themes.md#323-动画状态机播放按钮下拉刷新)，字段和诊断见 `RFC-0058` §7.3、§7.4 |
| `when = …` | 任意节点的结构性条件：支持布尔常量、`bind "..."` 或 `param "x"`（按参数真假判断，缺省/无值时为假）；为假时节点及其子树不实例化（区别于 `visibility = "hidden"`，它只是看不见，还占着位置） |

#### 组件参数绑定（RFC-0044）

调用组件时，参数不仅能传常量，也能传 `bind`（单向、`twoway`、`onetime`）、外层 `param "x"` 或带绑定的 `tr(...)`，模板里所有可写 `param "x"` 或 `bind "... param.x ..."` 的位置（控件属性、表达式、条件 `when`、`tr` 实参、内联 `style = style { ...; [":hover"] = { ... }; }`、再传给子组件）都会随模型自动更新：

```lua
--! lnvl 1
{ Library;
  { Component; name = "FormField";
    params = { label = "String", value = "String", error = { type = "String", default = "" } };
    { Column;
      { Text; text = param "label"; };
      { TextField; text = param "value"; };
      { Text; when = bind "param.error ~= ''"; text = param "error"; };
    };
  };
}

-- 调用处：
{ FormField;
  label = "Email";
  value = bind { "form.email", mode = "twoway" };
  error = bind "form.emailError";
}
```

- **取值顺序（RFC-0044 §2.2）**：依次尝试 ① 模型绑定求值（在参数边界按声明类型转换）→ ② 调用处绑定的 `fallback`（在调用处作用域求值）→ ③ 参数声明的 `default` → ④ 仍无值时按缺失处理（属性保持旧值、`when` 为假、表达式里为 `null`）；求值或类型转换失败时通过 `on_eval_error` 报告参数名后再走回退。
- **双向绑定规则（`twoway`）**：调用处传 `mode = "twoway"` 时必须是静态模型路径（不允许表达式，`.lnvlb` 加载也会校验）。模板里**直接写 `text = param "value"`**（或沿多层组件同样直接转交 `val = param "value"`）时，输入框修改会写回原模型路径；若写成 `bind "param.value"` 或传给非双向表达式/只读属性，则只单向读取不写回。组件模板内完全没有写回点却用 `twoway` 传参时，语义分析发出 `LNVL6007` 警告。
- **`onetime` 与 `Repeat`**：`mode = "onetime"` 仅在建组件时求值一次，后续模型变化不更新，`when` 隐藏后重建时会重算，换语言时仅当当初走了 `fallback` 的 `tr(...)` 会重取；在 `Repeat` 里传 `bind "item.name"` 时始终绑定调用处那一行的 `item`/`index`，与模板内部自己的 `Repeat` 互不混淆，带 `key` 的行换序时原地复用并同步更新前缀。

文件的根节点类型决定文件种类：`Window`/控件 → 界面；`Component` → 组件库（可多个，根为 `Library`）；`StyleSheet`；`Theme`。

### 5.6 事件绑定

- `onClick = "handleStart"`：宿主在 C 中注册 `lnv_ui_register_handler(ui, "handleStart", fn, user)`；编译期可提供处理器清单进行检查。
- `onClick = cmd "app.start"`：调用命令（推荐，菜单/快捷键/按钮共用）。
- **不允许**内联代码。

## 6. 绑定与表达式

```lua
text    = bind "user.name";                                   -- 路径，单向
value   = bind { "player.volume", mode = "twoway" };           -- 双向
visibility = bind "if(tracks.count > 0 and not settings.compact, 'visible', 'collapsed')";    -- 表达式
text    = bind "fmt('{0} / {1}', time(position), time(duration))";
```

表达式语言（字符串内，独立解析）：

| 支持 | 不支持 |
|---|---|
| 字面量、路径（`a.b[3].c`）、`+ - * / %`、比较、`and or not`、字符串连接 `..`、`if(cond, a, b)`、白名单纯函数：`fmt len upper lower trim clamp min max round floor ceil time bytes` | 赋值、循环、递归、用户自定义函数、任何 IO、反射 |

安全与资源边界：

- 编译为有界字节码（栈机），每次求值步数上限 10 000、栈深 64、字符串结果 ≤ 64 KB（见内存文档 §6）；超限时属性保持旧值并报告诊断。
- 求值无副作用；只读模型数据；时间、随机数等非确定函数不提供。
- 依赖跟踪：编译期提取表达式读取的路径，模型变更只触发相关绑定重算。

## 7. 诊断

| 字段 | 说明 |
|---|---|
| 代码 | `LNVL1xxx` 词法、`2xxx` 语法、`3xxx` 语义（类型/名称）、`4xxx` 绑定、`5xxx` 资源、`6xxx` 规范检查（lint） |
| 严重性 | error / warning / info / hint |
| 范围 | 字节偏移 + 行列（LSP 中协商 UTF-8 或 UTF-16 位置编码） |
| 修复建议 | 例如未知属性 `foregroud` → 建议 `foreground`（编辑距离） |

示例：

```
main.lnvl:14:13: error[LNVL3002]: 'Button' has no property 'foregroud'
  hint: did you mean 'foreground'?
```

**错误恢复**：解析器在 `}`、`;`、`,` 处同步，产生带错误节点的 CST，后续部分仍可分析；Studio 保留最后一次有效预览。

## 8. 编译期检查（`layoutc` 与 LSP 共用）

1. 类型/属性/事件/枚举存在且类型匹配；单位合法。
2. `id` 唯一；`Repeat` 有 `key` 时键字段存在（若提供模型 Schema）。
3. 绑定路径校验：可选模型 Schema（`model = "res://schemas/app_model.json"`），无 Schema 时只做语法检查。
4. 资源存在（`res://` 解析到资源目录）。
5. 规范检查：`Image` 缺少可访问名称、`Button` 无文本无图标无 `accessibleName`、`fill` 子节点放在 `wrap` 容器中、`Repeat` 项数可能很大、未使用的组件/样式。
6. 兼容性：使用了比声明版本更新的属性 → 错误；使用已弃用属性 → 警告 + 替代建议。

## 9. 版本兼容

- 版本指令中的主版本决定解析规则与可用内建形式；运行时支持当前主版本与前一主版本。
- 控件属性的新增不提升语言版本（由元数据 `since` 字段控制）；属性改名/删除走弃用流程（至少一个次版本的警告期）。
- `layoutc --migrate` 自动迁移已知的弃用写法，基于 CST 只改动必要字节。

## 10. 热重载

1. 文件监视（开发构建）→ 重新解析 → 语义检查。
2. 有错误：保留当前界面，叠加错误提示层（可关闭），不应用任何更改。
3. 无错误：按**稳定键**对比新旧 AST：`id` > 组件实例路径 > `Repeat` 项 key > (类型, 同类型兄弟序号)。
4. 应用补丁：

| 情况 | 处理 |
|---|---|
| 节点匹配、类型相同 | 保留实例与运行时状态（焦点、滚动位置、输入框内容与光标、展开状态、正在播放的动画），只更新变化的属性 |
| 节点匹配、类型改变 | 销毁重建，状态丢弃 |
| 新增节点 | 创建 |
| 删除节点 | 销毁（焦点转移到最近的可聚焦祖先） |
| 样式/主题变化 | 重新解析样式，触发受影响节点重绘/重排 |
| 绑定变化 | 重新建立绑定并立即求值 |

数据模型不受热重载影响（数据不在控件里）。热重载协议也用于 Studio 的实时预览。

## 11. 二进制布局（`.lnvlb`）

- 结构：文件头（魔数 `LNVL`、格式版本、语言主版本、**元数据哈希**、标志、各段偏移与长度）→ 字符串表 → 类型/属性 ID 表（按名称绑定，运行时映射，避免 ID 漂移）→ 节点表 → 值池 → 表达式字节码 → 资源引用表 → 校验和（完整性，非安全签名）。
- 加载器把文件当作**不可信输入**：所有偏移与长度做边界检查，计数受资源上限约束，未知段跳过，元数据哈希不匹配时按名称重新绑定并报告不兼容属性。
- 详细格式规范：Phase 3 任务 `T3-LAYOUT-05` 产出 `specs/lnvlb-format.md`。

## 12. 生成 C 代码（可选）

`layoutc main.lnvl --emit c` 生成：

```c
/* 生成文件，请勿手工修改。源：res://ui/main.lnvl  元数据哈希：… */
LnvResult lnv_layout_build_main(LnvUi *ui, LnvNode parent, LnvNode *out_root);
```

函数体只调用公共 API 创建节点、设置属性、注册绑定（绑定表达式以字节码数组嵌入，与运行时解释的语义完全一致）。生成代码不依赖 Layout 模块的解析器。

## 13. 安全边界（摘要，完整见威胁模型）

- 解析与实例化不执行代码、不访问网络、不读取 `res://` 之外的文件。
- `uses` 只能引用 `res://` 内的文件，循环引用检测，引用深度 ≤ 16。
- 主题块池硬上限（防止特制 `.lnvlb` 内存放大）：单个主题块最多 65 536 个令牌、65 536 条样式规则、262 144 个属性 setter、262 144 个渐变色标、262 144 条网格轨道；超限时 `lnv_layout_doc_create_theme`（及实例化内嵌主题）返回 `LNV_ERR_LIMIT_EXCEEDED`。
- 所有资源上限见内存文档 §6。
- 解析器、二进制加载器、表达式编译器各有 fuzz 目标。

## 14. 开放问题（Phase 3 冻结前解决）

| 编号 | 问题 | 结论（`RFC-0015`） |
|---|---|---|
| LQ-1 | 扩展名最终确认（ADR-0006） | 已确定为 `.lnvl` / `.lnvlb`（`ADR-0006`） |
| LQ-2 | `bind` 的路径语法是否支持集合过滤（如 `tracks[?liked]`） | **不纳入 v1**，过滤由模型层提供（`RFC-0015` §十 OQ-4） |
| LQ-3 | 本地化键的复数/性别规则（ICU MessageFormat 子集？） | **不纳入 v1**，不内嵌 ICU 复数引擎，由宿主 `resolve_tr` 回调处理（`RFC-0015` §2.4 / §十 OQ-4） |
| LQ-4 | 动画/Storyboard 是否在 `.lnvl` 中声明，还是独立文件 | **`Storyboard` 不纳入 v1**（留 Phase 4+）；v1 仅保留 `StyleSheet` 中的属性 `transition`（`RFC-0015` §十 OQ-4） |
| LQ-5 | 组件参数是否支持默认值与插槽 | **纳入 v1**：支持组件参数默认值（`default`）与默认/具名 `{ Slot; }` 插槽（`RFC-0015` §2.6 / §十 OQ-4） |
