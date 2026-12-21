# 交接：T5-PLAT-01 — 修复 `outgoing_dnd_native_contract` X11 GTK3 竞态与补充 `TD-027`

- **日期**：2026-12-21
- **分支**：`neon/T5-PLAT-01-fix-dnd-flake`（基线 `origin/main` `24e69b530`）
- **状态**：`done (local WSL 50/50 PASS; CI pending)`

## 改动范围

1. **修复不稳定测试 `conformance.platform.outgoing_dnd_native_contract`（登记并关闭 `KI-1002`）**：
   - `tests/conformance/platform/test_platform_sdl3.c`：
     - `tst_gtk_child_main_` 移除盲等 250 ms，改为动态加载 `XInternAtom` / `XGetWindowProperty` / `XFree`，在 5,000 ms 内轮询 GTK3 窗口直至 `map_state == 2`（`IsViewable`）且 `XdndAware` X11 属性已发布后才通过管道向父进程发送就绪信息（超时返回退出码 `6`）；
     - 父进程读管道使用 `poll(..., 7000)` 防止子进程异常挂起；
     - `src` 映射等待、`POINTER_DOWN`、`POINTER_MOVE` 以及释放/收包完成各阶段超时统一放宽至 `5,000 ms`（不使用失败重试掩盖）。
   - `docs/known-issues/KI-1002.md`：登记 PR `#368` run `50743030744` 的偶发失败与修复记录。
2. **补充 PR `#368` 审查留项**：
   - `TECH_DEBT.md`：新增 `TD-027`，说明 Android 旋转 Vulkan 表面选用 `IDENTITY` `preTransform` 时由系统合成器做旋转会带来额外的 GPU 与功耗开销（注：`TD-026` 已由 PR `#362` 占用）。

## 验证结果

- WSL `Lunivect-CI`（`linux-gcc-release`，`-DLNV_WARNINGS_AS_ERRORS=ON`，`SDL_VIDEO_DRIVER=x11 xvfb-run -a -s "-screen 0 1280x720x24"`）：
  - `conformance.platform.outgoing_dnd_native_contract` 连续执行 **50 次，50/50 全部通过**（`pass=50 fail=0`）。
