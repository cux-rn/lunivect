# 2026-12-23 T5-QA：在 macOS 上完整跑一次（第 1 次）

负责人 2026-12-23 的决定：macOS 不挡合并，每周一次，大进度之后手动跑一次，查出的问题先修再做新功能。这是 `#431`–`#444` 这一批之后的那一次。

## 跑了什么

| 运行 | 内容 | 结果 |
|---|---|---|
| 51260746792 | `main`（`9696e588e`）+ `#443` + `#444`，Release | 212 项里 4 项失败，见下；Debug 没有分到机器 |
| 51265165384 | 加上本 PR 的修复（`6f7fe8e6c`），Release、Debug、MSL 编译 | 全部通过 |

`6f7fe8e6c` 之后只改了一条只在 Windows 上编译的测试（函数改名）。

## 查出并修好的

- `golden.metal`、`shared.golden.metal`：缺 9 张 Metal 参考图（命令面板 3 张、工具栏和状态栏 4 张、封面墙 2 张）。图取自 CI 的产物，逐张看过；与 D3D11 的参考图每个通道最多差 3 级。
- `media.decode.m4a_blank_at_the_start`：`KI-372`。剪辑过的 M4A 现在由我们自己去掉开头和结尾，与 Windows 一样；`media.decode.m4a_seek_is_exact` 和 `m4a_edit_list_range` 的解码部分现在也在 macOS 上跑。
- `media.decode.m4a_seek_with_a_failing_read`、`media.video.and_audio_at_once`：测试的假设不适用于 macOS，原因写在 `KI-372`。

## 没有测

- 真机：触控板、输入法、系统菜单、声音输出、真实显卡（CI 是虚拟机）。
- iOS；HE-AAC；多条声音轨道的 MP4 在 macOS 上选哪一条（现在只让系统看到我们选的那条，但没有测试文件）。
- `#440`（文件监视）还没有合入，它自己的 macOS CI 单独跑。
