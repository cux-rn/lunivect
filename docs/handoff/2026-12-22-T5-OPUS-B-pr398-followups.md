# 2026-12-22 — PR #398 第 6–11 条后续项（`T5-OPUS-B`）

- **分支**：`neon/T5-OPUS-B-pr398-followups`（基于 `origin/main` `54203d146`）
- **状态**：`in progress`（待 CI 验证）

## 逐项对照（PR #398 `issuecomment-7937850395` 第 6–11 条）

- **第 6 条（`Seeked` 与时长变化 `Metadata` 信号测试）**：`tests/conformance/platform/test_platform_sdl3.c` 用 `fork` + `execlp("dbus-monitor", ...)`（零 shell、零 `popen`）监听：超过 1 Hz 节流窗口后发送平滑外推时间线确认 `member=Seeked` 为 0 次；将时长从 `90 s` 改为 `120 s` 确认收到包含 `Metadata` 与 `120000000` 的 `PropertiesChanged`；再跳转至 `50 s` 确认收到 `member=Seeked`。
- **第 7 条（Windows SMTC 读回测试强制开关）**：新增 `LNV_TEST_REQUIRE_SMTC=1` 开关；开启时若未取得当前进程会话则 `LNV_REQUIRE` 失败，不再静默跳过。
- **第 8 条（无 `track_id` 时不反复递增 `auto_N`）**：`LnvMprisRec_` 新增 `using_auto_track`；连续更新无 `track_id` 的元数据（如封面晚到）保留同一个 `auto_N` 路径，仅在清空或切换自显式 `track_id` 后重新递增。`test_platform_sdl3.c` 新增两次无 `track_id` 更新比对路径相同的断言。
- **第 9 条（`Seek` 参数类型错误与 `KI-1109` 补充）**：`media_controls_linux.c` 在 `Seek` 参数缺失或非 `int64` 时返回 `org.freedesktop.DBus.Error.InvalidArgs`（已加 `Seek string:bad` 断言）；`docs/known-issues/KI-1109.md` 补充“总线接受连接但从不应答时待办任务队列无上限”。
- **第 10 条（Windows `HRESULT` 错误传播与死代码清理）**：`media_controls_win32.c` 的 `lnv_win32_push_timeline_` 与 `set_state` / `set_shuffle_repeat` / `set_metadata` / `set_timeline` 检查全部 `HRESULT`，失败时经 `lnv_platform_fail_` 返回 `LNV_ERR_IO`；删除只写不读的 `st->app_id`；删除空函数 `lnv_linux_media_controls_shutdown_platform_`（及 `platform_internal.h` 声明）。
- **第 11 条（`ci.yml` 注释位置与导入表空结果报错）**：`.github/workflows/ci.yml` 将 `System media controls MPRIS2 under dbus-run-session` 步骤移到 `# Platform conformance` 注释之前；`tools/checks/check_media_controls_imports.py` 在解析到 `0` 个 DLL 或 `0` 个符号时向 `stderr` 报错并返回退出码 `1`。
