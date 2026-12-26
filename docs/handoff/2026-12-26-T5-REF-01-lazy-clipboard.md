# 交接：T5-REF-01 第 1 个 PR 和第 5 个 PR 的前一半 · Windows 的剪贴板和拖入（RFC-0040 §6、§7）

- **日期**：2026-12-26
- **分支**：`claude/T5-REF-01-lazy-clipboard`（从 `main` 的 `45e74f3a6` 开）
- **状态**：in progress（等审查和 CI）
- **作者**：Claude

## 现在的样子

- **复制时只登记类型，有人粘贴才生成**：`lnv_platform_clipboard_set_offer`。Windows 上是真的延迟，别的系统当场全部生成，用法一样。
- **不卡界面地读剪贴板**：`lnv_platform_clipboard_read_async`。Windows 上由另一个线程读，别的系统在下一次取事件时读。
- **能和浏览器、Office、资源管理器交换 HTML 和文件**（Windows）：剪贴板、拖出、拖入都行，KI-185 已修。没有和这些程序真的试过，见“没测的”。
- **别的程序拖来的东西进得了控件**（Windows）：调用过 `lnv_app_enable_drag_drop` 的程序，控件写 `dropTypes` 就能收，走同一个 `onDrop`。
- 没有做：把拖动交给系统、拖动期间出帧、优化的移动。它们等真实桌面上的测量（RFC §16.2）。

| 文件（`src/platform/`） | 内容 |
|---|---|
| `clip_formats.c` | `HTML Format`、`DROPFILES`、位图头的读写和检查。只处理字节，各系统都编译，两个 fuzz 目标跑的就是它 |
| `win32_formats.c` | Windows 格式和 MIME 类型的对照表。剪贴板、拖出、拖入共用，以前是两份 |
| `clipboard_win32.c` | 读写剪贴板，改用那张表 |
| `clipboard_offer.c` | 四个新函数里各系统相同的部分，当场生成，读的登记 |
| `clipboard_offer_win32.c` | `WM_RENDERFORMAT`、`flush`、读的线程 |
| `drop_in.c`、`drop_in_win32.c` | `lnv_platform_set_drop_handler`，每个窗口一个 `IDropTarget`，代替 SDL 的 |
| `win32_ole.c` | 拖出和拖入共用的几个 COM 小函数 |

`src/app/app.c` 的 `lnv_app_on_drop_` 把拖入交给对应窗口的界面，浮动窗口也算在内。

## 会影响现有程序的

都写进了 `CHANGELOG.md`。前三条只在 Windows 上。

1. **`text/html` 在剪贴板和拖出里改用 `HTML Format`**，不再用 `"text/html"` 这个名字登记。从浏览器、资源管理器复制之后，`lnv_platform_clipboard_list_formats` 会列出 `text/html`、`text/uri-list`。
2. **调用过 `lnv_app_enable_drag_drop` 的程序不再收到 `LNV_EVENT_DROP_*`**。带上 `LNV_APP_DRAG_DROP_OLD_EVENTS` 就仍然有，但只在松开时来，途中没有位置事件。没有调用的程序照旧。
3. 从资源管理器拖文件进来只能“复制”或“链接”，不能“移动”：应用收到的只是路径，答“移动”对方会马上删掉原件。
4. **文字控件粘贴时**，`get_clipboard_text` 运行期间不能改界面（`LNV_ERR_PRECONDITION`）。以前可以，但控件那时正做到一半。

## 需要知道的

- **等剪贴板时要继续回答别的程序。** 占着剪贴板的程序可能正在等我们生成内容，只睡眠就会互相等。`lnv_win32_clip_wait_` 等的时候放行别的线程发来的消息。
- **`OpenClipboard(NULL)` 不可靠**：两个都不带窗口的程序不会互相挡住，后来的会抢走。写测试时发现读的线程就会这样，现在它有自己的消息窗口。
- **读的线程不碰平台**：状态是引用计数的，销毁平台时不等它。对方不回答时它要卡 30 秒。
- **`provide`、拖入的处理函数里关窗口会推迟到下一次取事件**（`in_system_call`），因为可能正嵌在那个窗口的系统调用里。
- **`release` 比 RFC 原来写的早**：全部类型都生成过就调用，不等别人复制新的东西。RFC 已补。
- 没有用到的程序不带这些代码：公开函数把函数指针装进 `LnvPlatform`，别处只判断指针。`check_drag_zero_link.py` 会检查。

## 顺便发现、没有修的

| 编号 | 内容 |
|---|---|
| KI-2160 | 资源管理器的半透明拖动图像在我们的窗口上看不到（以前也是） |
| KI-2161 | 在事件处理函数里直接调用 `lnv_platform_start_drag` 时，本程序自己的控件不收。等第 5 个 PR 的后一半 |

## 测试

剪贴板和拖入的用例都在**测试自己建的窗口站**里跑，和用户的剪贴板、桌面隔开；父进程在前后各查一次真实剪贴板的序号，变了就算失败。“别的程序”是测试再起的一个进程。拖入直接调用 `IDropTarget` 的四个方法，不移动鼠标。

| 用例 | 看什么 |
|---|---|
| `platform.host.clip_html_*`、`clip_files_*`、`clip_bitmaps`、`clip_formats_without_memory` 共 10 个 | HTML、文件列表、位图头：正常的、说谎的、在任何地方断掉的、没有内存、来回转换 |
| `platform.host.offer_*` 7 个，`read_async*` 3 个，`drop_handler*` 2 个 | 当场生成、失败的类型、上限、没有内存、别的线程、没有剪贴板的后端、在 `provide` 和 `release` 里做不该做的事 |
| `conformance.platform.clipboard_offers_win32` | 第二个进程来粘贴；失败、空内容、一个 0 字节、四种位图头、生成途中剪贴板被抢走、`flush`、退出后内容还在、退出时正好有人等着、有人占着 |
| `conformance.platform.clipboard_reads_win32` | 对方要 700 ms 才给、永远不给、占着一会儿、取消（正在读的、排队的、读完还没说的）、同时 8 个、超过 64 MiB、读着时销毁平台 |
| `conformance.platform.clipboard_drops_win32` | 类型、动作、位置；15 种说谎的内容；取内容途中又来一次拖动；松开时关窗口；没有内存 |
| `conformance.platform.clipboard_files_and_html_win32` | 和系统格式互相转换 |
| `conformance.app.drop_from_other_programs` | 控件、旧事件、浮动窗口、处理函数里关窗口 |
| `ui.pro.paste_what_is_made_now` | 粘贴时界面只读 |

普通用户的程序不能给窗口站起名，系统按登录会话取名，所以**同时跑两份测试会用到同一个剪贴板**。测试程序现在用一把跨进程的锁排队。

**界面线程的停顿**（RFC §15 要求不超过 16 ms）：对方要 700 ms 才给内容，期间取一次事件最长 0.16～0.98 ms，`lnv_platform_clipboard_read_async` 本身 0.07～0.15 ms（11 次运行）。

| 配置（并入 `main` 的 `b0fea5756` 之后） | 结果 |
|---|---|
| Windows Debug、Release | `ui.` 1110 个，`transfer.` 5 个，`platform.host.` 65 个，`platform.date_style.`、`collate.`、`hotkeys.`，隔离窗口站里的剪贴板 7 个、拖出 1 个，`conformance.app.` 拖入 2 个：0 个失败 |
| Linux Clang，ASan+UBSan+泄漏检查 | `ui.` 1110 个，`layout.` 85 个，`transfer.` 5 个，`platform.host.` 68 个，`core` 各组：0 个失败；虚拟显示上的 5 个 `conformance.app.*`（没有开泄漏检查）：0 个失败 |
| Linux GCC 发布配置，不带目标名的完整构建 | `ui.` 1110 个，`layout.` 85 个，`platform.host.`：0 个失败；`check_drag_zero_link.py` 对 `hello-ui`、`layout-demo` 通过 |
| 其他 | Windows 不带目标名的完整构建（没有例子和基准）；GCC、Clang 的单文件版本；clang-cl 和 NDK clang 查改过的文件；`check_repo.py`、ABI、已知问题、用例登记的检查 |

编写时本机 Windows 上有 5 个 `core` 用例失败（`settings.through_links`、`files.windows_special`、`files_ops.link_forms`、`files_ops.write_links`、`pak.write_file_fails`）。用同一个 `lnv_unit_tests.exe` 在普通终端里跑，5 个都通过：是当时那个运行环境不许跟随目录联接，不是代码的错。

上面的结果是在 `6b3eae7dc` 上得到的。之后只改了 `CF_HDROP` 路径检查的一个条件（见下一段），又在它上面重新编译全部，跑了平台的用例、单文件版本和模糊测试。

**模糊测试找到一个漏洞，已修**：`CF_HDROP` 里的 `\\./PhysicalDrive0` 能通过检查。Windows 把那里的 `/` 当 `\`，它就是设备路径 `\\.\PhysicalDrive0`，别的程序可以借此让应用打开设备。现在 `\\.` 和 `\\?` 开头的一律不收，用例和语料都加了。修好以后两个目标各跑 5 分钟，620 万和 290 万次，没有错误。

**故意改坏**：从新代码里取了约 1390 处，每处改坏一点再跑相应的用例。格式解析和公共部分全部试了（Linux，ASan），Windows 部分随机抽了 195 处，在隔离的窗口站里跑。第一遍漏掉的都看过，据此补了用例，删掉 4 行用不上的代码。还有 181 处用例发现不了：改了也等价的（多数）、正好等于 64 MiB 的边界、线程或窗口开不出来时、只漏内存而用例看不到的地方。

第一次跑 Windows 部分时三个进程同时跑，用到了同一个剪贴板，结果作废重跑，上面的锁就是这样来的。

## 代价

**第 1 个 PR 和第 5 个 PR 前一半的实测**（2026-12-26，并入 #500 之前，x64、MSVC Release，整个程序的大小）：

| | 预算 | 实测 |
|---|---|---|
| 没有用到的程序（`hello-ui`），和 `main` 比 | 0.5 KB | **少 3.7 KB**：剪贴板和拖出的两份格式表合成了一份。新的函数一个也没有链接进来 |
| 只用 `set_data`、`get_data` 的程序，和 `main` 比 | — | 多 5.8 KB：多了 HTML 和文件列表的转换（约 9 KB），减去上一行省下的 |
| 在只用 `set_text` 的程序里加 `set_offer` 和 `flush` | 4 KB（连同下一行） | 18.3 KB：本身 6.6，转换约 9，`set_data` 那条路 2 |
| 加 `read_async` | | 15.8 KB：本身 5.3，转换约 9 |
| 加 `lnv_platform_set_drop_handler` | 7 KB | 15.6 KB：本身 5.8，转换约 9 |
| 三样都加到已经用 `set_data` 的程序里 | 11 KB | 19.8 KB：剪贴板 11.7，拖入 5.8，其余是线程和小处 |
| `player-demo`（已经接收拖入的文件），和 `main` 比 | — | 多 17.2 KB |

拖入在预算以内，剪贴板的 11.7 KB 是预算的约三倍，转换没有算进预算。多出来的主要是各种失败时怎么办（一种类型失败、超过上限、途中被抢走、取消、退出时有人在等）和读的线程那一套登记。转换只有一份，剪贴板、拖出、拖入共用。

## 没测的

- **真实的桌面**：2026-12-26 负责人用一个示例程序试过，“都正常”：从资源管理器和浏览器拖进来、粘贴文件和网页，复制带格式的文字到 Word。没有试过别的 Office 程序。
- Android、iOS；X11 和 Wayland 上只跑了宿主后端的用例。macOS 在 `5104fc81e` 上跑过：Debug 270 项、Release 281 项各失败 1 项，是新用例 `ui.pro.paste_what_is_made_now` 写死了 Ctrl+V，已改成各系统自己的键；`a0784be46` 上重跑，Debug 270 项、Release 281 项全部通过。
- 触摸、笔拖入。远程桌面、Win+V 历史记录会不会马上来要全部格式。
- `conformance.app.dock_space_floating_window_lifecycle` 在本机 Windows 上没有跑成：隔离的窗口站里没有桌面合成，出帧要等满 1 秒。在 Linux 上过了，Windows 上要看 CI。

## 审查和之后的修改

独立审查（没有参与编写的子代理）核对到 `5104fc81e`：没有发现崩溃、内存错误、丢数据或死锁。它用随机的假拖动跑了 20 500 轮，剪贴板随机操作约 6 万步，同时有两个程序捣乱。

必须改的三处，已改：

- 对方不回答时，读剪贴板的界面线程最多停 60 秒，头文件说是 30 秒：第一个格式超时以后又去要下一个。现在超时就停，返回 `LNV_ERR_TIMEOUT`（以前常常是 `LNV_ERR_IO`）。用例要等 30 秒，没有写，只用探针验证。
- 别的程序正开着剪贴板时，`lnv_platform_clipboard_has_format` 对 PNG、HTML、文件列表回答“没有”。现在不打开剪贴板就能查。
- `set_data` 里的文件列表超过 65 536 个时整个调用失败。现在只是没有 `CF_HDROP`，其余照常写入。

建议里改了的：

- 别的程序正在逐个读我们的内容时再复制，不再报 `LNV_ERR_BUSY`：它每拿到一样，等待就重新计时，但只在头 1 秒里。
- `CF_HDROP` 里的 `\\主机\pipe`、`\\主机\mailslot`、附加流（`a.txt:x`）和文件名里不能有的字符不收；从别的程序来的列表也一样。`C:\CON` 这类老设备名没有拦。
- 内容没有取到时，对来源一律回答“没有做”，免得它按“移动”删掉原来的。
- 等着关闭的窗口不再收到拖动；`lnv_app_destroy` 在 `provide`、`release`、读的回调里被调用时和别的回调里一样拒绝。

复核（`c5244001e`）又查出两处，已改：重新计时原来没有上限，读得慢的程序能让退出停 10 秒，反复要同一个格式的程序能让我们一直停着；`\\;LanmanRedirector\主机\pipe` 和 `\\主机\IPC$` 能绕过管道的检查。另外，窗口在对方生成内容的途中被关掉时，不再收到松开的消息。

没有改的：`lnv_platform_clipboard_flush` 里某个类型内存不足时仍返回 `LNV_OK`，那个类型没有了，日志里有一行；头文件写的就是这样。
