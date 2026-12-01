# 功能状态矩阵

> 更新：2026-12-01 · 规则：只使用 `not started` / `in progress` / `implemented (untested on X)` / `done (CI)` / `not planned (1.0)`。
> Phase 1 起由 `T1-DOC-01` 的脚本与代码中的 `LNV_ERR_NOT_IMPLEMENTED` 自动核对。

更新：2026-12-01（Core 地基，分支 `claude/t1-core-foundation`）。"本机"= Windows 11 x64：MSVC 19.44 Debug/Release/ASan、clang-cl 21；Linux/macOS 结果以 CI 为准。

| 模块 | 功能 | 状态 | 计划阶段 |
|---|---|---|---|
| Core | 基础类型、`LnvResult`、断言/panic、版本信息 | done（本机测试；CI 待首跑） | 1 |
| Core | 原子操作（GCC/Clang 内建 + MSVC Interlocked） | done（本机 x64；ARM64 未测试） | 1 |
| Core | 分配器接口、默认分配器、跟踪分配器（泄漏报告、故障注入） | done（本机测试） | 1 |
| Core | Arena、Pool、生成式句柄表 | done（本机测试） | 1 |
| Core | Vec、HashMap(u64)、SPSC 环、MPMC 有界队列 | done（本机测试，含多线程压力） | 1 |
| Core | 字符串视图/缓冲、UTF-8/UTF-16、哈希、字符串驻留 | done（本机测试 + fuzz 语料回放） | 1 |
| Core | 数学（向量/矩阵/四元数/矩形/颜色、sRGB） | done（本机测试）；SIMD 版本 not started | 1 |
| Core | 结构化日志（接收器、级别过滤） | implemented；每线程无锁环形缓冲 not started | 1 |
| Core | 线程、互斥、条件变量、once | done（本机测试；macOS 未测试） | 1 |
| Core | 默认任务执行器 `LnvJobExecutor` | not started | 1 |
| Core | 单调时钟、`LnvClockMap`（稳健拟合、预热、限速修正） | done（本机测试，模拟漂移 + 抖动） | 1 |
| Core | 路径规范化、原生/目录文件系统、`lnv_fs_read_all` | done（本机测试 + fuzz 语料回放）；内存映射 not started | 1 |
| Core | `LnvContext`（注入、线程归属、每线程错误、泄漏报告） | done（本机测试） | 1 |
| Core | 输入事件结构 `LnvEvent`、`LnvNativeSurface` | not started（随 Platform/GPU 定义） | 1 |
| Image | PNG/JPEG 解码 | not started | 1 |
| Platform | SDL3 后端、host 后端 | not started | 1 |
| Platform | Android（GameActivity） | not started | 2（PoC）/ 7 |
| Platform | Win32 原生后端 | not started（视 PoC-3） | 1–3 |
| GPU | D3D11、Vulkan | not started | 1 |
| GPU | Metal | not started | 2 |
| GPU | D3D12 | not started（待定） | 6 |
| Render2D | 全部 | not started | 2 |
| Text | 全部 | not started | 2 |
| Text | 竖排、断字、Ruby、SVG-in-OT | not planned (1.0) | — |
| UI | 核心与基础控件 | not started | 2 |
| UI | 高级控件（Studio 所需） | not started | 3 |
| UI | 无障碍（Windows UIA） | not started | 4 |
| Layout | 语言、编译器、LSP、二进制、热重载 | not started | 3 |
| App | 全部 | not started | 1 |
| Animation | 基础 / 时间线 | not started | 2 / 4 |
| Audio | 全部 | not started | 4 |
| Media | 全部 | not started | 5 |
| Game2D | 全部 | not started | 4 |
| Render3D / Scene3D | 全部 | not started | 6 |
| Inspect | 全部 | not started | 3 |
| Studio | MVP | not started | 3 |
| 工具 | lunivect CLI、layoutc、shaderc、amalgamate、metagen | not started | 1–3 |
| 工具 | 仓库守卫检查 `tools/checks/check_repo.py` | done（编码/行尾、越界 include、poc 隔离、公共头不含 OS 头、TODO 编号、SPDX）；依赖图无环检查 not started | 1 |
| 构建 | CMake + 预设、安装导出、C++17 双编译检查、CI 工作流 | implemented（CI 待首跑） | 1 |
| 绑定 | C++/Rust/Zig/Python/Lua | not started | 8 |
