# Layout 02 · 解析与编译管线（Lexer / Parser / CST / AST / 输出）

> 状态：Phase 0 草案 · 2026-12-01
> 位置：`src/layout/syntax/`（只依赖 Core）。使用者：运行时加载器、`layoutc`、`lnvl-ls`（LSP）、Studio。**四者共用同一份代码**。

## 1. 管线

```
源文本（UTF-8 字节）
  → Lexer：记号流（含 trivia：空白、注释、BOM）
  → Parser：无损 CST（错误恢复）
  → AST 视图：类型化访问层（CST 之上的零拷贝包装，不是第二棵树）
  → 语义分析：符号解析（类型/属性/事件 ← 元数据）、作用域、类型检查、绑定表达式编译、资源解析
  → 语义模型（每文档一份）
  → 输出：运行时实例化 | .lnvlb 二进制 | C 代码 | LSP 结果 | Studio 文档模型
```

## 2. Lexer

- 手写，单遍，按字节扫描；记号含 `kind`、`字节偏移`、`长度`；不复制文本。
- trivia 作为独立记号保留（CST 需要）；运行时快速路径可跳过 trivia 的 CST 构建（`LNV_LAYOUT_PARSE_FAST`，用于发布构建加载文本布局时）。
- **增量**：编辑时从受影响行之前最近的"安全点"（不在字符串/长注释内的行首）重新词法分析，直到记号流与旧流重新对齐。

## 3. Parser

- 手写递归下降（文法为 LL(2)，见语言文档 §4）。
- 错误恢复：同步记号集合 `{ "}" ";" "," }`；缺失的 `}` 用隐式关闭节点表示并报告；产生 `ERROR` CST 节点包裹无法解析的记号，后续分析跳过错误子树。
- 嵌套深度上限 256（防栈溢出；不可信输入）。
- 增量：以节点为粒度复用未变子树（编辑区域外的绿色节点直接复用）。

## 4. CST（无损具体语法树）

采用"绿树/红树"两层结构（Roslyn、rust-analyzer 使用的成熟方案）：

| 层 | 内容 | 特性 |
|---|---|---|
| 绿节点 | `kind`、文本长度、子节点（节点或记号），**不含绝对位置与父指针** | 不可变、可在版本间共享、可哈希去重 |
| 红节点 | 绿节点 + 父指针 + 绝对偏移 | 按需构建的轻量游标 |

性质：

- **往返无损**：`print(parse(text)) == text`，逐字节相同（fuzz 性质测试）。
- **节点身份**：Studio 编辑会话中，每个绿节点版本迁移时由增量解析器维护"旧节点 → 新节点"映射，形成会话内稳定的 `CstNodeId`。
- 内存：绿节点由每文档 Arena 分配，版本释放时整体回收（Studio 保留撤销所需的旧版本根）。

## 5. AST

AST 是 CST 上的类型化视图，不复制数据：

```c
typedef struct LnvlNodeView     { const LnvlCst *cst; uint32_t index; } LnvlNodeView;
LnvlStr       lnvl_node_type_name(LnvlNodeView n);
uint32_t      lnvl_node_field_count(LnvlNodeView n);
LnvlFieldView lnvl_node_field(LnvlNodeView n, uint32_t i);
uint32_t      lnvl_node_child_count(LnvlNodeView n);
LnvlNodeView  lnvl_node_child(LnvlNodeView n, uint32_t i);
LnvlValueView lnvl_field_value(LnvlFieldView f);
LnvlRange     lnvl_range(LnvlAnyView v);         /* 用于诊断与编辑定位 */
```

（`lnvl_` 前缀为 Layout syntax 子库内部/工具 API，公共运行时 API 仍为 `lnv_layout_*`。）

## 6. 语义模型

- 符号表：每个节点 → 控件类型元数据；每个字段 → 属性/事件/通用字段描述；`id` → 节点；组件定义 → 参数表。
- 类型检查与单位解析（语言文档 §5.2）。
- 绑定：表达式字符串 → 子解析器 → 表达式 AST → 类型推断（依据模型 Schema，可选）→ 字节码。
- 资源：`res://` 路径解析为资源条目（存在性检查在 `layoutc`/Studio 中执行；运行时加载失败时控件显示错误占位并报告）。
- 诊断收集：所有阶段的诊断统一结构，按范围排序。

## 7. 输出

| 输出 | 消费者 | 说明 |
|---|---|---|
| 实例化 | 运行时 | 语义模型 → `lnv_ui_*` 调用；同一实例化器也用于热重载补丁 |
| `.lnvlb` | 发布构建 | 见语言文档 §11 |
| C 代码 | 极致精简构建 | 见语言文档 §12 |
| LSP | VS Code 等编辑器 | 诊断、补全（来自元数据）、悬停文档、跳转到定义（组件/样式/`id`）、重命名（`id`、组件）、格式化、语义高亮、颜色装饰 |
| Studio 文档模型 | Studio | 见 `docs/studio/01-document-model.md` |

## 8. 格式化器

- 规范样式：4 空格缩进、`;` 分隔、类型名独占首行、属性按"元数据声明顺序"可选排序（默认关闭——不重排用户代码）。
- 格式化基于 CST，只改动 trivia，**从不改变注释内容与位置关系**。
- Studio 插入新代码时使用"局部格式化"：推断周围代码的缩进与分隔符风格，新插入的文本与邻近代码一致。

## 9. 性能目标（初步，PoC-L 验证）

| 操作 | 目标 |
|---|---|
| 解析 + 语义分析 1 万行 `.lnvl` | ≤ 20 ms（单线程，Release） |
| 单字符编辑后的增量重解析 + 诊断 | ≤ 2 ms |
| `.lnvlb` 加载 + 实例化 1000 节点界面 | ≤ 5 ms |

## 10. 测试

- 语法测试集：正例/反例各 ≥ 300（Phase 3），每个诊断代码至少一个用例。
- 性质测试（fuzz）：①往返无损；②增量解析结果 == 全量解析结果；③任何输入不崩溃、不超时（每输入 ≤ 1 s）、内存受限。
- 与 Lua 兼容性测试：语料中所有合法文档加 `return` 后能被 Lua 5.4/5.5 `load` 成功（仅在 CI 中用 Lua 做校验，Lunivect 运行时不依赖 Lua）。
