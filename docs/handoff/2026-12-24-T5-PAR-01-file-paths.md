# 交接：T5-PAR-01 · 路径字符串与自然排序（RFC-0039 §5，第 2 个 PR）

- **日期**：2026-12-24
- **分支**：`claude/T5-PAR-01-file-paths`，从 `origin/main` 开，不依赖 JSON（`T5-PAR-03`）
- **状态**：in progress（代码、测试与文档写完，待审查和 CI）
- **作者**：Claude

## 现在的样子

- **`include/lunivect/core/file_path.h`**、`src/core/file_path.c`：`lnv_file_path_name/extension/stem/parent/is_absolute`、`append`、`normalize`、`relative`、`to_native`。只算字符串，不碰磁盘。取各部分不分配内存；`normalize`、`relative` 各分配一次。
- **`lnv_str_cmp_natural`**（`text.h`，`src/core/text_natural.c`）：`track 2` 在 `track 10` 前面。
- 两种规则在每个系统上都测：测试把 `file_path.c` 按 Windows 和其他系统的规则各编一次，函数换个名字（`tests/unit/file_path_rules.h`）。库里只有当前系统的那种。
- 现有代码没有改用它。拖放、文件监视、设置存储里各有一小段处理 Windows 路径的代码，归第 3 个 PR（长路径）一起迁移。

## 定下来的边界

RFC 没有说清的 Windows 形式，按“不会悄悄指到别处”定，完整的表在 RFC §5.1，每一行都有测试：

- `\\?\C:\a`、`\\?\UNC\server\share` 当作 `C:/a`、`//server/share`，但去掉前缀会变成别的文件的拒绝（名字以点或空格结尾，`..` 越过根）；`\\.\`、`\\?\Volume{…}`、`\??\`、`//server/pipe/…` 是设备，不是文件路径。
- `//server/share` 是根，没有上一级。`//server`、`//server//share` 不算文件路径，拒绝。后一种 Windows 能打开，但再接 `/../b` 会离开共享（实测）。
- `C:a`、`C:` 和名字里的 `:` 一律拒绝，所以 `./C:/a` 不会化简成 `C:/a`。

## 需要知道的

- `normalize` 只看文字。`..` 前面那一段是链接时，结果可能和系统找到的不是同一个地方。
- `append` 允许 `..`，也不检查保留名。来自文件或网络的名字先过 `lnv_path_normalize`。
- 相对路径比较名字时区分大小写，所以在 Windows 上可能绕一段，但能走到；`from` 里有链接时走不到。
- 去掉 `\\?\` 前缀以后，超过 260 个字符的路径暂时打不开（实测：286 字节带前缀能打开，化简后不能）。长路径是下一个 PR。
- `normalize`、`relative` 的输入不能是 `out` 的一部分，写错了返回 `LNV_ERR_INVALID_ARGUMENT`，调试版会打印原因。
- 中文名字按码位排，不按拼音；按语言排序是 `T5-PAR-10`。

## 测试

新套件 `file_path`，10 组，Windows 上多一组：

- 每种形式的例子；结果另与一份只求简单的参照实现对照：两种规则各跑 15 种片段拼成的全部短路径（6.5 万个），加 10 万对随机路径。
- `normalize` 做两次与一次相同；上一级加名字等于原路径；沿相对路径走回去等于原路径。
- Windows 上普通的绝对路径与 `GetFullPathNameW` 的结果对照，2 万个。`//server//share` 的问题就是这样发现的。
- 自然排序的参照把每个数字补成 40 位再逐字节比；反对称、传递各 20 万组。

| | 结果 |
|---|---|
| Windows，MSVC Debug | 通过，合并版也通过 |
| Linux，Clang ASan+UBSan | 通过，合并版也通过；GCC 发布配置通过 |
| Android 16 真机，arm64 | 通过 |
| fuzz `file_path`，ASan+UBSan | 10 分钟，2739 万次，没有问题 |
| 审查后改动的部分 | Windows 通过；fuzz 200 秒，794 万次，没有问题；改坏 14 处，全部被发现；8 种开头各 30 万个短路径，与 `GetFullPathNameW` 没有差别 |
| 逐处改坏 | 155 处，全部被发现 |

前两轮改坏有 22 处没有发现：补了用例，或者说明那一行是多余的，删掉了；3 处改了以后结果相同，不计在内。

**独立审查**（没有参与编写的子代理）：没有前缀的路径、内存、排序没有找到错误（96 万个短文字接到 5 个根上与系统对照，25 亿对短名字核对排序，514 万次内存检查）。必须改的两条已改：带 `\\?\` 前缀的路径不总等于去掉前缀的，现在会变成别的文件的一律拒绝；头文件说相对路径“一定对”，有链接时不成立。按建议把 `//server/pipe/…` 算作设备，补了 `Z:` 等边界和输入重叠的用例。

没有测：macOS、iOS、32 位系统、Windows 10。

## 体积（x64，MSVC Release，链接后的代码加只读数据）

全部用上 4.7 KB，预算 3 KB：Windows 的各种路径形式占 1.3 KB（审查后加的占 0.2 KB），参数检查占 0.3 KB。不用它的两个程序（一个什么也不用，一个用字符串缓冲），用有和没有这两个源文件的库各链接一次，符号和地址完全相同。

## 留意

- 指南的小节是 1.7：JSON 的 PR（#471）加了 1.6。先合并这个的话，中间会暂时缺一个号。
- `tests/cpp/core_unity.cpp` 没有包括 `path_ops.c`，不是这次造成的，没有改；合并版的 C++ 编译包括它。
