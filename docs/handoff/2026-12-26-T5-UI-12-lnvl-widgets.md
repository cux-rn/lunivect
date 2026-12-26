# 交接：T5-UI-12 · `.lnvl` 认识应用自己写的控件（RFC-0043 §9）

- **日期**：2026-12-26
- **分支**：`claude/T5-UI-12-lnvl-widgets`（从 `main` 的 `e15fee4e9` 开，已并入 #511、#506、#509）
- **状态**：implemented (untested on macOS、Android、iOS)；审查过一次，查出的已改（见“审查以后改的”）
- **作者**：Claude

## 现在的样子

布局里用应用自己写的控件，和用内置的一样检查：属性、事件、取值、范围、子节点。

- **运行时**：登记完控件以后调一次 `lnv_layout_schema_create(ui, &schema)`，放进 `LnvLayoutLoadDesc.schema`。它是一份拷贝，后台线程加载时界面线程可以接着登记新的类。文档自己留一个引用。
- **命令行和编辑器**：`lnv_layout_schema_write_json` 把同一张表写成文件，`layoutc check`、`layoutc build` 和 `lnvl-ls` 用 `--widgets ui/widgets.json` 读，可以写多次。文件提交到应用的仓库；应用的测试再导出一次来比，写法见用例 `layout.runtime.widgets.committed_file`。
- **没有用到就不进程序**：`hello-ui.exe` 大小不变。

| 文件 | 内容 |
|---|---|
| `src/layout/sema/lnvl_schema_app.c` | 合并的表：内置的抄一份，后面接上应用的；散列；哪些名字布局里写不出来 |
| `src/layout/sema/lnvl_schema_json.c` | 写 JSON |
| `src/layout/runtime/layout_schema.c` | 从 `LnvUi` 收集 |
| `src/ui/ui_class_list.h` | 界面那边的遍历函数，只有这一件事；登记进了 `check_repo.py` 允许的内部头 |
| `tools/lnvl-widgets/` | 读 `--widgets` 的文件，两个工具共用 |

## 需要知道的

- **只按名字查属性时先查应用的**（`lnvl_schema_find_prop_any`）。应用的类可以有一个属性和内置控件的同名、类型却不同，只要那个控件没有登记；通配的样式规则和样式里的枚举名都靠它。
- **范围存的是十进制最短的数**：`0.1f` 存成 `0.1`。不这样，布局里写 `0.1` 会报超出范围，导出再读回散列也不同。
- **表变了散列就变**，`lnvl-ls` 的增量缓存靠它区分。`.lnvlb` 里的散列加载时仍然不检查。
- **编译好的布局通常不需要 `schema`**：属性和取值按名字问 `LnvUi`，节点上的 `style` 也是。例外是编译好的主题和样式表，规则里设了应用的 `Enum`、`Flags` 属性：没有表就按内置控件的同名属性查，查不到会跳过那一条，**查到了可能是另一个值**。这时日志里每个文档说一次，提示传 `LnvLayoutLoadDesc.schema`。
- **释放表的函数记在表里**，只有调用了 `schema_create` 的程序才带着它。
- **`--widgets` 的文件是不可信输入**：有一处错就整个文件不要（先记下位置，出错退回去）。

## 和 RFC 不同的地方

都写进了 RFC 开头的“PR 3 实现时定”和 §9，由主开发者审定：

- `NodeRef` 的属性不是“不进表”，而是带着标志留在表里，这样能说“只能在 C 里设”，而不是“没有这个属性”。
- 写不出来的名字各在日志里说一行；基类被并掉时属性和事件归派生类。
- 文件里多出来的键是错误；`format` 大于 1 单独报；一个文件可以只有一个控件。
- `lnvl-ls` 碰到坏文件，标准错误和 `window/showMessage` 各说一次，然后接着工作。

## 审查以后改的

- 不是 `Enum`、`Flags` 的属性也可以登记 `value_names`，导出后 `--widgets` 不收整个文件：现在只给这两种类型带取值名。
- `Int32` 的范围按 `LnvUi` 比的那个 `float` 存，检查时也拿 `(float)` 以后的值去比。原来取的是十进制最短的数，`INT32_MAX` 会变成 `2147483600`。
- 应用声明的可继承属性可以写在任何控件上（RFC §9.5 第 12 条），错误提示和编辑器的补全、悬停都认识。
- 节点上的 `style` 里的取值名问 `LnvUi`；主题和样式表没有 `schema` 时在日志里说一次。原来会悄悄按内置的同名属性取值。
- `model`、`uses`、`transition` 创建表时各说一行。`model`、`uses` 写在组件的根节点上以前就不报错也不生效，日志里也写明了。
- 事件没有登记时，`lnv_context_last_error` 说是哪个事件。
- 错误文字里的控制字符换成 `?`：`--widgets` 的，和 `layoutc` 的文本输出（取值名也来自那些文件）。JSON 输出和发给编辑器的诊断仍然是原文，加了转义。

## 体积

x64、MSVC 发布版、静态链接（起点 `e15fee4e9`）：

| | 字节 |
|---|---|
| `hello-ui.exe` | 4 966 400，**不变** |
| `layout-demo.exe`（读 `.lnvl`，没有自己的控件） | 3 362 304 → 3 363 840，**+1 536**，估的是 0.3 KB |
| 再调用 `lnv_layout_schema_create` | +10 240，估的是 2 KB |
| 再调用 `lnv_layout_schema_write_json` | +5 632，估的是 1.5 KB；其中 2 892 是 Core 的 JSON 写出 |
| `layoutc.exe`、`lnvl-ls.exe` | 281 088 → 314 880、333 824 → 360 448 |

三项都超了估计，每一块和原因在 RFC §13。

## 测试

| 用例 | 内容 |
|---|---|
| `layout.runtime.widgets.*`（21 条） | 有和没有 `schema`；每种写错的提示逐字核对；一个有 21 种类型属性的控件，用布局建出来的和用 C 建出来的逐项相同（值、绑定、事件、命令、样式类、主题规则）；`Theme` 文档里的规则；导出、读回、再导出逐字节相同，编译成 `.lnvlb` 再加载；旧大小的 `LnvLayoutLoadDesc`；`ScrollArea` 和八个开放的类各派生一个；内部子节点不算内容，换布局时也不动；写不出来的名字和日志的每一行；65535 个属性；类没有登记；每一次分配失败；后台线程加载时界面线程登记 200 个类；应用照抄的那条测试；`Int32` 的边界和 `LnvUi` 逐个比；可继承的属性写在别的控件上；`.lnvlb` 不带 `schema` 时的值和日志 |
| `layout.sema.widgets_json.*`（9 条） | 70 多种写坏的文件，核对文件、行号和文字，而且表和读之前一样；空的文件就是内置表；metagen 的文件；几个文件；每一处不同都让散列不同；上限；每一次分配失败；编辑器的缓存换表 |
| `layout.lsp.widgets_of_the_application`、`layout.lsp.wrong_widgets` | 检查、补全、悬停；坏文件只说一次，接着工作 |
| `test_layoutc.py`、`test_lnvl_ls.py` | `--widgets` 的真程序；`metadata/widgets` 全部改名后作为应用的控件读一遍 |
| `fuzz_widgets_json`（新）、`fuzz_layout_sema_inc`（加了应用的控件，中途换表） | 见下 |
| `check_drag_zero_link.py` | `hello-ui`、`layout-demo` 里没有造 `schema` 和读写 JSON 的函数 |

跑过的（本机，2026-12-26）。审查以后、并入 #509 以后：

| 配置 | 结果 |
|---|---|
| Windows Debug（静态），完整编译 | `ui.` 1225、`ui.derived` 282、`layout.` 160、`platform.host.` 66、`golden.d3d11.ui_` 和 `golden.d3d12.ui_` 各 67、两个 Python 脚本，0 失败 |
| Linux Clang，ASan+UBSan+LSan | `ui.` 1225、`layout.` 160、两个脚本，0 失败 |
| Linux GCC 发布配置，完整编译 | `ui.` 1225、`layout.` 160、`platform.host.` 69、`golden.vulkan.ui_` 和 `golden.gles3.ui_` 各 67，0 失败 |
| 单文件版（GCC、Clang，C 和 C++），clang-cl，NDK 的语法检查 | 都没有错误 |
| 模糊测试（libFuzzer，ASan+UBSan） | `widgets_json` 162 万次、`layout_binary` 77 万次、`lnvl_lsp` 4.2 万次，没有崩溃 |
| Windows Release（静态），完整编译 | 并入 #509 以前跑过 `layout.` 160 和两个脚本，0 失败；体积也是那时量的 |

审查以前（都在并入 #511 以后）：

| 配置 | 结果 |
|---|---|
| Windows Debug（静态）、Release（静态）、Release（动态库），完整编译 | `layout.` 154（动态库的是 153，最后一条用例是后来加的）和两个 Python 脚本；Debug、动态库的 `ui.` 1218；动态库的还有 `ui.derived` 282、`platform.host.` 65、`golden.d3d11.ui_` 和 `golden.d3d12.ui_` 各 67；0 失败 |
| Linux GCC 发布配置，完整编译 | `ui.` 1218、`layout.` 154、`platform.host.` 68、`golden.vulkan.ui_` 和 `golden.gles3.ui_` 各 67，0 失败 |
| Linux Clang，ASan+UBSan+LSan | `ui.` 全部分组、`layout.` 154、两个脚本，0 失败 |
| Linux Clang，TSan | `layout.runtime.widgets.*` 三遍，没有报告 |
| 单文件版（GCC、Clang，C 和 C++），clang-cl，NDK 的语法检查 | 都没有警告 |
| `player-demo` 的两张图（D3D11），和 `d847d80f9` 比 | 逐字节相同。Vulkan 的在这台 Windows 上跑不了（没有软件设备），`main` 也一样 |
| 仓库里 204 个 `.lnvl`，用 `d847d80f9` 和现在的 `layoutc` 各检查、编译一遍 | `.lnvlb`、错误和 JSON 全部相同 |
| 模糊测试（libFuzzer，ASan+UBSan） | `widgets_json` 890 万次、`lnvl_lsp` 23 万次、`layout_sema_inc` 4.9 万次，没有崩溃；读文件的代码最后整理过一次，之后 `widgets_json` 又跑了 240 万次，也没有。先前一轮找到一处：给 `CommandRef` 写了 `values` 没有报错，已改，输入放进了种子 |

**故意改坏**：新代码里能改的 880 处各改坏一处，50 处编不过，99 处测试没发现。补了用例以后再跑这 99 处，剩下 45 处，逐个看过：

- 12 处只是预留多少内存，22 处是清零或清掉马上会写、或者调用者已经清过的字段；
- 1 处（合并基类时比较事件名）又补了用例，已经发现；
- `layoutc` 退出前不释放表，只有 LeakSanitizer 能发现，试过，确实发现；
- 其余 9 处是走不到的防护、改完结果一样的分支，和不关文件、不调 `va_end`。

审查以后改的代码里又改坏 124 处，9 处编不过，18 处没发现。删了一段走不到的，补了用例，剩 5 处：3 处在样式令牌的 `Flags` 里（只换了行，检查器不会给令牌这种类型），1 处是防止基类成环的计数，1 处是 `va_end`。

## 留给 T5-UI-13 的指南

写进指南的“应用自己的测试导出一次来比”那一节：

- **`widgets.json` 要在 `.gitattributes` 里写 `widgets.json text eol=lf`**（路径按自己的仓库写）。测试按字节比，导出的是 LF；Windows 上 `core.autocrlf` 会把签出的文件换成 CRLF，测试就一直失败，重新导出再提交也没有用。（这条是由 git 的规则推出来的，没有在一个应用的仓库里试。）
- **重新导出以后要重启 `lnvl-ls`**：它只在启动时读 `--widgets`。编辑器里一般是“重新启动语言服务器”的命令。
- 可继承的属性写在哪个控件上都可以（RFC-0043 §9.5 第 12 条），`model`、`uses`、`transition` 不要用来起属性的名字（第 8 条）。

## 还没有做、没有测

- 没有在 macOS、Android、iOS 上测试。
- `KI-2176`（open）：内置的 `MenuItem.submenu` 写在布局里，检查通过，运行时整个文档建不出来。这次只登记，没有修；子菜单归谁所有 RFC-0015 没写。
- `KI-2177`（open，以前就有）：双向绑定而模型里的值类型不对、样式里的 `1e39`、样式里空的 `Tracks`，检查通过，运行时整个文档建不出来。
- 指南、例子和盲测（§12、§14.3）是 `T5-UI-13`。
