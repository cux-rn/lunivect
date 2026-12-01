# AI 01 · AI Native 开发体系

> 状态：Phase 0 草案 · 2026-12-01
> 目标：让 AI 编程助手像生成 Web 应用一样容易地生成**正确的** Lunivect 原生应用，并能自己编译、运行、观察、验证。约束：不为了"AI 好写"而牺牲 API 正确性。

## 1. 两类 AI 用户，两套文件

| 读者 | 文件 | 时间 |
|---|---|---|
| **开发 Lunivect 本身的 AI**（Neon/Gemini、GPT/Codex、Claude） | 根目录 `AGENTS.md`、`CONTRIBUTING.md`、`HANDOFF.md`、任务书 | **现在**（Phase 0 已建立 `AGENTS.md`） |
| **使用 Lunivect 开发应用的 AI** | `SKILL.md`、`llms.txt`、`llms-full.txt`、`schemas/`、应用模板中的 `AGENTS.md` 片段 | Phase 2 起，**全部由元数据生成**；在 API 存在之前不手写这些文件（否则就是描述不存在功能的文档） |

## 2. 单一真相来源

```
metadata/                     ← 人工维护（控件、属性、事件、主题令牌、命令、错误码）
include/lunivect/*.h          ← 人工维护（函数、类型；带结构化注释，见 API 文档 §2.4）
        │
        ▼ tools/metagen（CI 中运行，生成物入库并校验一致）
schemas/widgets.schema.json  properties.schema.json  events.schema.json  layout.schema.json  api.schema.json
docs/api/reference/*.md       Studio 控件面板/属性面板数据      LSP 补全数据
SKILL.md（规则部分人工 + 参考部分生成）   llms.txt（索引）   llms-full.txt（完整参考）
```

| Schema | 内容 |
|---|---|
| `api.schema.json` | 所有公共函数：签名、参数、返回码、线程标注、所有权、稳定性、since |
| `widgets.schema.json` | 控件：属性、事件、内容模型、状态、语义角色、示例 |
| `properties.schema.json` | 属性类型系统：单位、枚举、取值范围 |
| `events.schema.json` | 事件与参数结构、路由方式 |
| `layout.schema.json` | `.lnvl` 的 JSON 等价表示（供不擅长 Lua 语法的工具生成后转换） |

## 3. `SKILL.md` 的结构（Phase 2 产出）

1. **何时使用 Lunivect**：原生桌面/移动应用、工具、多媒体、游戏 UI。明确写出：**不要**改用 HTML/CSS/JS、Electron、WebView 实现界面；遇到不熟悉的控件先查 `llms-full.txt`，而不是换技术栈。
2. 最小可运行工程（`lunivect new` 输出）及构建运行命令。
3. 布局语法要点 + 10 个常见界面模式（表单、列表-详情、设置页、工具栏+停靠面板、对话框…）的 `.lnvl` 样例。
4. C API 惯用法：错误处理、所有权、线程。
5. 常见错误与诊断代码对照表（由诊断元数据生成）。
6. 验证闭环（§4）：每次修改后必须执行的命令。

## 4. 生成 → 编译 → 运行 → 观察 → 验证 闭环

| 步骤 | 命令/接口 | 输出 |
|---|---|---|
| 静态检查 | `lunivect layoutc --check ui/` | 机器可读诊断（JSON，含修复建议） |
| 构建 | `lunivect build --json` | 编译错误结构化输出 |
| 运行并连接 | `lunivect run --inspect` | 启动应用并开启本地 Inspect 通道（仅开发构建，见威胁模型 T12） |
| 获取控件树 | `lunivect inspect tree [--bounds]` | JSON：节点类型、id、属性、布局矩形、可见性、语义 |
| 截图 | `lunivect inspect screenshot [--node <id>] -o x.png` | 离屏回读 PNG（与屏幕像素一致） |
| 交互 | `lunivect inspect click <id>` / `type <id> "text"` / `key Ctrl+S` / `scroll <id> 0 -300` | 通过合法的事件注入（与用户输入同一路径，经过命中测试与焦点规则），不直接改属性 |
| 布局检查 | `lunivect inspect lint` | 溢出（内容被裁剪）、重叠、零尺寸、对比度不足、缺少可访问名称、触控目标过小 |
| 状态断言 | `lunivect inspect assert <id> enabled=true text="Saved"` | 退出码 + 差异 |
| 性能 | `lunivect inspect perf --seconds 10` | 帧时间分布、批次、内存（基准规范格式） |
| UI 测试 | `tests/ui/*.lnvtest`（脚本：步骤 + 断言） | JUnit XML |

"合法的应用内交互"边界：Inspect 只能注入用户本来就能做的输入，不能绕过禁用状态、不能调用未暴露的内部函数。

## 5. AI 评测集（Phase 3 建立）

- 30 个任务（从"做一个带表单的设置窗口"到"给播放器加频谱"），每个任务有自动验收脚本（Inspect 断言 + 截图对比 + lint 零错误）。
- 在不提供额外上下文、只给 `SKILL.md` 与 `llms.txt` 的条件下，用多个 AI 助手执行，记录一次通过率与常见错误，反馈到文档与诊断信息改进。
- 评测结果按基准规范要求生成报告，不手工汇总。

## 6. 面向 AI 的 API 设计约束（同时也是对人类友好的约束）

1. 一件事只有一种主要写法（例如只有一个创建窗口的函数，而不是三个重载式变体）。
2. 名称完整拼写，不用缩写（`lnv_node_set_background_color` 而不是 `lnv_nd_bgc`）。
3. 错误信息可操作：说明哪个参数、为什么、怎么改；诊断带代码，可在文档中检索。
4. 默认值安全：零初始化结构即可工作。
5. 布局 DSL 中拼错属性名是**编译错误**而不是静默忽略。
