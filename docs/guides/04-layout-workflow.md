# 4. Layout 声明式布局与工具链

`Lunivect::Layout` 允许用纯声明式 `.lnvl` 文件（严格 Lua 5.4 子集，可被标准 Lua 语法解析）描述界面树、组件、主题、条件显示、列表重复与数据绑定，并在开发期热重载或在发布期预编译为 `.lnvlb` 二进制。

完整规范见 [RFC-0015](../rfc/0015-layout-v1.md)、[`specs/layout.ebnf`](../../specs/layout.ebnf) 与 [Layout API 参考](../api/reference/layout.md)；可编译示例见 [`examples/layout-demo/`](../../examples/layout-demo/)。

## 4.1 `.lnvl` 基础写法

`.lnvl` 的每个节点是一张表：第一项是控件类型名，后面是属性和子节点，项与项之间用 `;`（或 `,`）分隔。文件以版本指令 `--! lnvl 1` 开头，整个文件就是一个根节点（文法见 [`specs/layout.ebnf`](../../specs/layout.ebnf)）：

```lnvl
--! lnvl 1
-- ui/hello.lnvl
{ Column;
    id = "root";
    width = "100%";
    height = "100%";
    padding = 16;
    gap = 12;
    { Text;
        id = "title";
        text = bind "app.title";
        fontSize = 20;
    };
    { Row;
        gap = 8;
        { Button;
            text = "Increment";
            onClick = "on_inc";
        };
        { Text;
            text = bind "fmt('Count: {0}', count)";
        };
    };
    { Grid;
        columns = { "1*", "1*" };
        columnGap = 8;
        { Panel;
            ["Grid.row"] = 0;
            ["Grid.column"] = 0;
            { Text;
                text = "Left";
            };
        };
        { Panel;
            ["Grid.row"] = 0;
            ["Grid.column"] = 1;
            { Text;
                text = "Right";
            };
        };
    };
}
```

核心要点：
- **长度**：裸数字是 dp（`16` = `16dp`）；百分比、像素和关键字必须写成字符串：`"100%"`、`"16px"`、`"auto"`、`"fill"`。百分比相对父容器的内框（先减去自己的外边距），不减去兄弟节点；要占满剩下的空间写 `"fill"`；
- **事件处理器**直接写处理器名字符串（`onClick = "on_inc"`），C 侧用 `lnv_ui_register_handler` 按同一名字注册；事件发生时按名字查找，没有注册的名字不调用任何函数；
- **绑定**用 `bind "表达式"`（或 `bind { "表达式", mode = "twoway" }`），表达式写在字符串里，例如 `bind "fmt('Count: {0}', count)"`；
- **带点的附加属性必须使用方括号引号语法**：`["Grid.row"] = 0`、`["Dock.side"] = "left"`、`["SplitView.size"] = 260`、`["TabView.title"] = "General"`；
- **组件与条件/重复**：组件写在 `{ Library; ... }` 中，形如 `{ Component; name = "SectionCard"; params = { ... }; { 模板根节点 }; }`，用 `{ Slot; }` 或 `{ Slot; name = "footer"; }` 接收调用方子节点（调用方子节点用 `slot = "footer"` 指向具名插槽，外层组件也可直接把 `{ Slot; }` 转交给内层组件；`Slot` 不能作为模板根或 `Repeat` 的直接项模板，需包在容器控件内）；主题写作 `{ Theme; name = "custom"; base = "dark"; tokens = { ... }; }`（`tokens` 中不可写 `nil`，可引用同主题写在前面的令牌，无 `base` 时不可引用内置令牌）；条件显示写作 `when = bind "flag"` 或 `when = param "show"`；重复写作 `{ Repeat; items = bind "tracks"; key = "id"; { 行模板 }; }`，行模板中用 `item`、`index` 引用当前行（带 `key` 的行换序时原地复用，保留焦点与输入状态）；
- **组件参数绑定（RFC-0044）**：调用组件时参数可传 `bind`（单向、`twoway`、`onetime`）、外层 `param` 或带绑定的 `tr(...)`，模板里属性、表达式、`when`、`tr` 实参、内联 `style`（含 `[":hover"]` 等状态子规则）与嵌套子组件参数都会随模型联动更新。取值严格按 **模型值 → 调用处 `fallback` → 参数 `default` → 缺失** 的顺序，双向绑定（`mode = "twoway"`）须为静态路径且仅在模板内直接写 `prop = param "x"`（或直接逐层转交）时写回模型；模板内无写回点却传 `twoway` 时报 `LNVL6007` 警告：

```lnvl
--! lnvl 1
{ Library;
    { Component;
        name = "FormField";
        params = {
            label = "String";
            value = "String";
            error = { type = "String", default = "" };
        };
        { Column;
            gap = 4;
            { Text; text = param "label"; };
            { TextField; text = param "value"; };
            { Text; when = bind "param.error ~= ''"; text = param "error"; };
        };
    };
}
-- 调用处：{ FormField; label = "Email"; value = bind { "form.email", mode = "twoway" }; error = bind "form.emailError"; }
```
- **动态下标限制（v1）**：每条模型路径最多包含一个动态下标（如 `tracks[index].title`），总路径段数上限 16 段；
- **数值格式**：浮点数解析与 `fmt` 格式化严格采用与 locale 无关的 `"C"` 规则（小数点始终为 `.`）。

更多完整写法见 [`SKILL.md`](../../SKILL.md) §3 的 10 个 `.lnvl` 模式；每个文件都可以先用 `layoutc check` 校验（§4.3）。

## 4.2 在 C 代码中加载、绑定与差量热重载

`res://` URI 通过加载描述里的文件系统解析：`lnv_layout_load_uri` 要求 `ld.fs` 非空（否则返回 `LNV_ERR_INVALID_ARGUMENT`）。下面用 `lnv_dir_file_system_create` 把 `res://` 映射到 `ui/` 目录，`res://hello.lnvl` 即 `ui/hello.lnvl`：

```c
#include "lunivect/layout.h"

LnvFileSystem *res_fs = NULL;
LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
LnvStore *store = NULL;
LnvLayoutDoc *doc = NULL;
LnvLayoutInstance *inst = NULL;
LnvLayoutDiagList *diags = NULL;
LnvResult r;

r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
if (r != LNV_OK) goto fail;
r = lnv_dir_file_system_create(NULL, "ui", &res_fs);
if (r != LNV_OK) goto fail;
r = lnv_store_create(ctx, NULL, &store);
if (r != LNV_OK) goto fail;

r = lnv_store_set_string(store, "app.title", "Lunivect Demo");
if (r != LNV_OK) goto fail;
r = lnv_store_set_int(store, "count", 0);
if (r != LNV_OK) goto fail;

/* onClick = "on_inc" calls the handler registered under that name when the event fires. */
r = lnv_ui_register_handler(ui, "on_inc", my_on_inc, store);
if (r != LNV_OK) goto fail;

ld.fs = res_fs;
r = lnv_layout_load_uri(ctx, "res://hello.lnvl", &ld, &doc, &diags);
if (r != LNV_OK) goto fail;

id.model = lnv_store_model(store);
r = lnv_layout_instantiate(ui, doc, &id, &inst);
if (r != LNV_OK) goto fail;

/* ... run frames (lnv_ui_begin_frame / lnv_ui_update / lnv_ui_draw) ... */

fail:
if (r != LNV_OK) {
    uint32_t i;
    fprintf(stderr, "hello: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
    for (i = 0; i < lnv_layout_diag_count(diags); ++i) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, i, &d) == LNV_OK)
            fprintf(stderr, "%s:%u:%u: %s: %s\n", d.file, d.line, d.column, d.code, d.message);
    }
}
/* Teardown: the instance before the UI, the store after the instance that reads it. */
lnv_layout_instance_destroy(inst);
lnv_layout_doc_release(doc);
lnv_layout_diag_list_destroy(diags);
lnv_dir_file_system_destroy(res_fs);
lnv_store_destroy(store);
```

- 绑定的值不是马上就到控件：`lnv_store_set_…` 以后，下一次 `lnv_ui_update` 才到。所以“把输入框显示出来，再把焦点给它”用绑定做不到，那时它还藏着，`lnv_node_focus` 会失败。
  这样的两步直接改节点：`lnv_node_set_enum(ui, node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE)`，再给焦点。
- 生产环境可将 `layoutc build` 生成的 `.lnvlb` 通过 `lnv_layout_load_binary` 加载，跳过文本词法/语法分析（实测 1000 节点仅约 1.6 ms，且与 `.lnvl` 渲染逐像素一致）；
- 开发期在文件变化时重新加载 `new_doc` 并调用 `lnv_layout_apply_patch(inst, new_doc, ...)` 进行**差量热重载**：相同 `id` 的 `TextField` 文本/光标、`ScrollView` 滚动位置与当前焦点会自动保留；带 `key` 的 `Repeat` 在项模板未变化时也会按 `key` 原地修补并保留焦点与未提交输入（模板变化或无 `key` 时重建）。

## 4.3 `layoutc` 命令行工具

构建目标 `layoutc`（仅依赖 `Lunivect::Core`，零图形依赖）提供三个子命令：

```sh
layoutc check ui/main.lnvl                     # 静态语法/类型/属性/绑定字节码校验
layoutc build ui/main.lnvl -o out/main.lnvlb   # 编译为二进制 .lnvlb
layoutc fmt --check ui/main.lnvl               # 无损格式化校验（去掉 --check 原地格式化）
```

布局里有应用自己写的控件时，`check` 和 `build` 都加上 `--widgets ui/widgets.json`（可以写多次）。这个文件由 `lnv_layout_schema_write_json` 从登记好的控件类导出；运行时加载文本则把 `lnv_layout_schema_create` 的结果放进 `LnvLayoutLoadDesc.schema`，见 [怎么自己做控件](07-custom-widgets.md) 的 7.13。

## 4.4 `lnvl-ls` 语言服务器（LSP）

构建目标 `lnvl-ls`（`tools/lnvl-ls/`，同样仅依赖 `Lunivect::Core`）通过标准输入输出提供 JSON-RPC 2.0 LSP 服务：
- 支持 `utf-8` / `utf-16` 位置编码协商、增量同步（万行文档单字符编辑 P95 ≈ 4.1 ms）、实时诊断与 QuickFix、文档格式化、控件/属性/枚举补全、悬停文档、跳转定义、符号重命名、语义高亮与颜色装饰器。
- 在支持自定义 LSP 的编辑器（VS Code / Neovim / Helix / Zed）中将 `.lnvl` 关联至 `lnvl-ls` 可执行文件即可启用。
- 应用自己写的控件：启动参数加 `--widgets ui/widgets.json`，补全、悬停和检查就都认识。文件有错时编辑器里会提示一次，其余照常。

下一步：[5. Audio 音频播放与时钟同步](05-audio-and-clocks.md)。
