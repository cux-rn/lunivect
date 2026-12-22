# 2026-12-22 · T5-PLAT-scan-fixes（52-platform-new 核实问题修复）

- 分支：`neon/T5-PLAT-scan-fixes`（基于 `origin/main` `efc7e681b`，仅推分支，不开 PR）
- 依据：`.claude/d70c1b1d/gemini/verify/52-platform-new.md`（跳过 #8/#11/#13 及误报 #2/#6/#7/#14/#17）
- 状态：`implemented (partially verified on Windows + WSL Linux Clang-18 ASan/UBSan; live dbus-send & macOS untested)`

## 逐项提交与验证

| 提交 | 组 | 条目 | 验证 |
| :--- | :--- | :--- | :--- |
| `b215001e2` | A + 顺带 | **#4**（Linux/macOS 客户端套接字改 `O_NONBLOCK`、`EAGAIN`/`EWOULDBLOCK`/`EINTR` 重试 `poll`）、**#1**（`attach_platform` 接新句柄前解绑旧句柄）、`lnv_platform_destroy` 拒绝在 `in_live` 实时缩放回调内销毁 | Windows Clang 21：`platform.host.single_instance_and_open_files` 修复前 `got_open == 1u (0 vs 1)` 失败、修复后通过；`platform.host.destroy_in_live_resize` 通过。WSL Linux Clang-18 ASan/UBSan/LSan：`#4=PASS`（5 连接塞满 `listen(4)` 后返回 `LNV_ERR_TIMEOUT` 无挂起） |
| `655a7477b` | B | **#3**（SMTC `TryChangePlaybackPositionAsync` 大于 `INT64_MAX/100` 饱和至 `INT64_MAX`）、**#10**（封面编码/缩略图流失败后照常更新文字并返回对应错误）、**#12**（`get_DisplayUpdater`/`put_IsEnabled`/`add_ButtonPressed`/handler 分配失败清理并返回错误，`OOM` 经 `lnv_platform_fail_`） | Windows Clang 21：`conformance.platform.media_controls` 修复前 #3 `-100 vs INT64_MAX` 失败、#10 `0 vs -2` 失败；修复后 `2 tests, 0 failed` |
| `4ae4c1b9c` | D | **#9**（`SetLayeredWindowAttributes` 失败时若原先无 `WS_EX_LAYERED` 则恢复原 `GWL_EXSTYLE`） | Windows Clang 21 冒烟测试 `conformance.platform.set_opacity_rollback` 通过（注：本机 Win11 下 `SetParent(hwnd, HWND_MESSAGE)` 会令 `SetWindowLongPtrW` 本身不置位 `WS_EX_LAYERED`，故未能复现置位后回滚分支，靠防御性代码与审查保证） |
| 本提交 | C | **#15**（无 `SET_SHUFFLE`/`SET_REPEAT` 能力时 `Properties.Set` 回复 `PropertyReadOnly`）、**#16**（`SetPosition` 缺参/类型错误回复 `InvalidArgs`，保留错曲目/越界静默忽略）、**#5**（`LnvMprisIter_` 检查所有容器打开/追加/关闭返回值，可选加载 `dbus_message_iter_abandon_container_if_open`，失败时放弃已开容器且不发送；`Get`/`GetAll` 返回 `NoMemory`） | WSL Linux Clang-18 ASan/UBSan/LSan：`dbus_linux_internal.c` 与 `media_controls_linux.c` 零警告零错误；独立运行 `#5`：`30/30 open_container failure sites balanced & aborted cleanly`；`#15`/`#16` 的 `conformance.platform.media_controls` `dbus-send` 实测待 Linux CI 验证 |

## 未测试范围

- macOS 未测试（#4 非阻塞套接字行为需 macOS CI 验证）。
- Linux `conformance.platform.media_controls`（真实 `dbus-daemon` + `dbus-send` 的 #15/#16 断言）未在本机运行，待 Linux CI。
- #12 无无需改代码的注入点，按核实结论未单独加故障开关，仅代码审查 + 正常路径回归通过。
