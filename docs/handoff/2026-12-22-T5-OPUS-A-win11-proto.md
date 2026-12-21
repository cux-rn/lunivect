# 2026-12-22 · `T5-OPUS-A`：RFC-0030 Windows 11 原型门禁报告

- **分支**：`neon/T5-OPUS-A-win11-proto-report`
- **依据**：`RFC-0030` §4.2 / §5 / §6 `OQ-1`–`OQ-2`（PR `#380`，Accepted）
- **范围**：纯文档 PR（回写原型实测记录与受控测试窗口截图），不修改公共头文件或构建代码。
- **状态**：Windows 11 `10.0.26300` 原型验证通过；**未在 Windows 10 22H2 上测试**。

## 改动内容

1. 在 `docs/rfc/0030-overlay-window-and-transparent-swapchain.md` 新增 §7 Windows 原型门禁实测记录：
   - 记录 SDL3 `3.4.22` 包装自建 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE` `HWND`、`ShowWindow(SW_SHOWNOACTIVATE)` 不抢焦点、硬件 D3D11 + DirectComposition `DXGI_ALPHA_MODE_PREMULTIPLIED` 交换链、`WS_EX_LAYERED | WS_EX_TRANSPARENT`（不调 `SetLayeredWindowAttributes`）跨子进程点击穿透开启/关闭恢复、DComp 视觉不透明度 `1.0` / `0.45` 以及 `ResizeBuffers` 结果；
   - 记录 `T6-FX-09` 实现约束：Windows SDK `<dcomp.h>` 为 C++ 专用头，DComp 辅助层须拆为独立 `.cpp` 文件。
2. 新增受控窗口截图 `docs/rfc/assets/rfc0030-win11-proto.png`（1132×320；仅含自有不透明棋盘格背景窗、子进程目标窗与叠加窗，不含桌面/任务栏/其他应用）。

## 验证与诚实边界

- 本机实测 OS：`Windows 11`（`10.0.26300`），硬件 D3D11，SDL3 `3.4.22`。
- 截图前后经 `WindowFromPoint` 校验四角及中心均属于测试自有进程 PID。
- **未测试**：Windows 10 22H2、实时拖拽闪烁、多屏异倍 DPI 跨屏切换、Linux/macOS/移动平台。
- 文档检查：`python tools/checks/check_repo.py` 核对 markdown 链接与 LF 行尾。
