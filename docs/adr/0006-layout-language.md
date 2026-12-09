# ADR-0006: Layout 语言为 Lua 表构造器严格子集，不嵌入 VM；扩展名改为 `.lnvl`

- 状态：**Accepted**（扩展名 2026-12-01 负责人；语法部分 2026-12-09 Claude，随 `RFC-0015` 与 `specs/layout.ebnf` v1.0 `Normative` 定稿）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §16 要求继承 AndLua Table 式布局、易于机器解析、不强制 Lua VM、不执行不可信代码；暂定扩展名 `.lvl` 需评估。

## 决策
1. 语法为 Lua 表构造器的严格子集（`specs/layout.ebnf`）：节点 `{ Type; field = value; {child}; }`，值只有字面量、节点、值表与固定内建形式（`bind res theme tr cmd param style`）；枚举值写成字符串；不允许任意函数调用与运算符（表达式只在 `bind` 字符串内，独立受限语言）。
2. 任何文档前加 `return` 即为合法 Lua 表达式（CI 用 Lua 校验，运行时不依赖 Lua）。
3. 解析器生成无损 CST，供 Studio 最小文本修改。
4. 扩展名：文本 `.lnvl`，二进制 `.lnvlb`（替代 `.lvl`，理由：与游戏关卡文件冲突）。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| 嵌入 Lua 执行布局（AndLua 原方式） | 执行不可信代码；强制 VM；不可静态检查 |
| JSON/YAML/XML | 冗长或缩进敏感，不继承 AndLua 体验；JSON 等价形式作为机器接口另行提供（`layout.schema.json`） |
| 自创全新语法（类 QML/Slint） | 学习成本、工具从零开始；放弃 Lua 生态的高亮/格式化工具 |
| 保留 `.lvl` | 与关卡文件冲突 |

## 后果
- 枚举写成字符串略显冗长，换来无歧义的 LL(2) 文法。
- 需要维护表达式子语言（有界字节码）。

## 验证
PoC-L（往返无损、增量一致、fuzz、Lua 兼容性）；扩展名冲突检索（BRAND.md §9）。
