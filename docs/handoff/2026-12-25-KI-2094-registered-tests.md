# 交接：KI-2094 · 漏登记的测试

- **日期**：2026-12-25
- **分支**：`claude/KI-2094-registered-tests`，叠在 `claude/KI-batch-widgets-2`（#476）上
- **状态**：in progress（等 CI）
- **作者**：Claude

## 现在的样子

- 78 个用例登记到了 CTest，以前 CI 从来没有跑过它们，清单在 `docs/known-issues/KI-2094.md`。
- 新的一项 `tests.registered`：有用例没有任何一项会跑就失败，并列出名字。约 5 秒，不需要显示器和显卡。
- 新加一组用例时，仍要在 `tests/CMakeLists.txt` 里写 `add_test`；忘了写，这一项会提醒。

## 测试

| | 结果 |
|---|---|
| 检查脚本自己的测试 | `tools/checks/test_check_registered_tests.py`，6 个通过 |
| 旧的登记 | Windows 上报出 72 个，退出码 1；Linux 的 CI 上又报出 5 个 GLES3 的和 1 个动态库版的 |
| Windows 发布配置（动态库） | 检查启动测试程序时要带上 CTest 里给它的 `PATH`，否则找不到 `lunivect.dll`；已处理，在 `lnv_golden_shared_tests` 上跑过 |
| Windows，MSVC Debug | 新登记的 6 项和 `tests.registered` 通过；`app.single_instance` 没有在 Windows 上跑 |
| Linux，Clang ASan+UBSan+LSan | `ui.scroll`、`ui.widgets.tiles`、`ui.invariants`、`app.single_instance`、两个示例程序的 `input_files`、GLES3 的 5 个通过 |

没有测：macOS，以及上面写明的；其余以 CI 为准。

## 顺带登记的

- `KI-2095`：双击、读屏选择、`lnv_list_view_set_selection` 正好遇上应用改模型时会落到另一行。等列表拖动换位置合并后再改。
- `KI-364`：系统解码器跳转后卡住，在 Windows Server 2025 上也见到了。
