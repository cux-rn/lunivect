# 2026-12-24 · KI-2053：Android 上不再调用 `openat2`

分支 `claude/KI-2053-openat2`，从 `origin/main` 开。

## 做了什么

`lnv_dir_file_system_create` 打开文件时，Android 上只走逐级 `openat(..., O_NOFOLLOW)`，不再先试 `openat2`。原因和查到的资料写在 `docs/known-issues/KI-2053.md`：应用进程的允许名单里从来没有 `openat2`，一调用就被 `SIGSYS` 结束。Linux、macOS、Windows 不变。

## 测试

新用例两个：

- `fs.dir_without_openat2`：子进程里装一个只拦 `openat2` 的过滤器，再跑全部目录用例。Linux 上让它返回 `ENOSYS` 和 `EPERM`，也就是强制走后备；Android 上发 `SIGSYS`。
- `fs.dir_symlink_swapped`：一边读文件，一边把它所在的文件夹和指向根外的链接对调；`openat2` 和后备两条路都跑。

结果：

- 手机（Android 16，arm64，内核 6.1），用 NDK r30 直接编译单元测试放到 `/data/local/tmp` 跑 `fs.` 组：旧代码 `fs.dir_without_openat2` 失败，新代码 11 个用例全过，连跑 3 次。
- Linux：ASan + UBSan、TSan，`fs.` 组 12 个用例全过。
- 改坏 6 处都被发现：中间一级跟随链接、最后一级跟随链接、`EPERM` 不走后备、`ENOSYS` 不走后备、`openat2` 允许根内链接；打开时去掉 `O_NONBLOCK` 会卡住，靠超时发现。

没有测：真正的应用进程（手机上的测试由 `adb shell` 启动，沙箱的过滤器是用例自己装的）、其他 Android 版本。

## 留意

- `renameat2` 在 Android 8.0 起的名单里就有，`copy_file_range` 也有。`RFC-0039` §4.5 担心前者会被拦，做到第 3 个 PR 时可以改掉那句话。
- 直接发系统调用的地方，除了这里只有 `thread.c` 的 `gettid`，在名单里。
