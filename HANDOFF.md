# HANDOFF — 交接记录

> 每次工作结束时更新。只写真实状态，不依赖任何人的聊天记忆。最新的记录放在最上面。

---

## 2026-12-02 · Claude · Core 第二批（分支 `claude/t1-core-jobs`，PR #2）

### 先说明
- PR #1 已在 CI 10/10 通过后按负责人指示合并，没有非作者审查（DECISIONS.md 2026-12-02）。欢迎复核者事后审查 `main` 上的代码。

### 做了什么
- **任务执行器**（`core/job.h`、`src/core/job.c`）：
  - `LnvJob` 放在调用方存储中，提交不分配内存；`LnvJobGroup` 负责完成计数与等待，等待方会代跑排队任务。
  - 执行器是可由宿主替换的函数表 `LnvJobExecutor`；内置工作线程池 `LnvJobPool` 与内联执行器；提供 `lnv_job_parallel_for`。
  - `LnvContextDesc` 新增 `jobs`、`job_threads` 字段和 `LNV_CONTEXT_JOB_THREADS` 标志。Context 现在按 `size` 读取描述结构，旧版本程序的描述结构仍被接受。
- **线程**：信号量、`lnv_thread_set_current_priority`（Windows 含 MMCSS、Linux nice/SCHED_FIFO、Android nice）、`lnv_cpu_info`。
- **日志与诊断**：
  - 实时线程事件环 `LnvLogRing`：无格式化，环满计数，由非实时线程刷出。
  - 诊断计数器 `lnv_diag_*`：按名注册，更新是实时安全的原子操作。
- **文件系统**：
  - `LnvFileSystem` 增加可选的 `map/unmap`，`LnvFileView` 统一"映射或拷贝"。
  - 目录文件系统在所有平台上区分大小写；Windows 通过比对最终路径实现，这也缓解了 KI-008 在 Windows 上的问题。
- **守卫检查**（T1-INFRA-02 收尾）：
  - `tools/checks/modules.json` 是依赖图的单一来源，检查图无环、src 目录已声明、源码/公共头/CMake 链接只用已声明依赖。
  - `generated.json` 提供生成物一致性检查框架。
  - `test_check_repo.py` 为每项检查准备故意违规的用例（23 个），并已加入 CI。
- **Android**：`android-arm64-debug/release` 预设（API 26），CI 增加 NDK r30 交叉编译任务。

### 怎么验证的
- 本机 Windows 11 x64，四种配置（`-DLNV_WARNINGS_AS_ERRORS=ON`）：16/16 CTest 通过，单元测试 28 个新用例全部执行。
- 任务执行器：
  - 2^20 个小任务压测，逐任务检查恰好执行一次；
  - 嵌套等待（2 个工作线程，64×16 个任务）；
  - 宿主执行器替换（无 `help`，等待方必须阻塞后被唤醒），以及拒绝提交的回滚；
  - 优先级顺序；销毁时排干队列；旧版本描述结构。
- Android arm64：本机 NDK r27 交叉编译 Debug/Release 通过。**没有在设备上运行**：没有连接设备，MuMu 未启动。
- Linux（含 TSan）与 NDK r30：只在 CI 中运行，结果见 PR #2。

### 遗留
- `LnvEvent`/`LnvNativeSurface`（随 Platform/GPU）、SIMD 数学、对象调试名（随 GPU-01/UI）。
- Apple 平台：线程优先级返回 `LNV_ERR_UNSUPPORTED`；`res://` 大小写严格未实现。
- 新登记 TD-004、TD-005，KI-011…KI-013。

### 下一位接手者
- **复核者**：重点看 `job.c` 中的完成协议（`finishing_` 计数保证等待方可以安全销毁组），以及 `fs.c` 的 `lnv_fs_check_exact_name_`。
- **Neon**：Core 已可支撑 PoC 与 T1-PLAT/GPU。模块依赖规则以 `tools/checks/modules.json` 为准，新增依赖边先写 ADR。

---

## 2026-12-01 · Claude · Core 地基第一版（分支 `claude/t1-core-foundation`）

### 做了什么
- 仓库建在 GitHub（私有）：<https://github.com/cux-rn/lunivect>；`main` 上是 Phase 0 文档。
- 负责人决定已记录在 `DECISIONS.md`（全部采纳推荐项；Neon = Gemini；播放器名为 Opus；MIT 许可证已加入）。
- 构建系统：CMake ≥ 3.25 + `CMakePresets.json`（Windows MSVC/clang-cl、Linux gcc/clang + ASan/UBSan/TSan/fuzz），安装导出 `Lunivect::Core`。
- Core 模块（`include/lunivect/core/*.h` 13 个头文件，`src/core/*.c` 11 个源文件）：基础类型与结果码、原子操作、分配器与跟踪分配器、Arena/Pool/句柄表、Vec/HashMap/SPSC/MPMC、字符串/UTF-8/UTF-16/哈希/驻留、数学、日志、线程原语、单调时钟与 `LnvClockMap`、路径安全与文件系统、`LnvContext`。
- 测试：10 个单元测试套件（47 个用例）、C++17 头文件测试、Core 全部源文件作为单个 C++17 编译单元的编译检查（同时防止 static 名冲突，为合并发行版做准备）、2 个 fuzz 目标 + 语料回放。
- 仓库守卫：`tools/checks/check_repo.py`。CI：`.github/workflows/ci.yml`。

### 怎么验证的（本机 Windows 11 x64，均为 `-DLNV_WARNINGS_AS_ERRORS=ON`）
- `win-msvc-debug`、`win-msvc-release`、`win-msvc-asan`（MSVC 19.44，AddressSanitizer）、`win-clang-debug`（clang-cl 21，`-Wconversion -Wshadow -Wformat=2` 等）：各 13 项 CTest 全部通过。
- `check_repo.py` 通过，并用一个故意违规的临时文件确认它能拦截越界 include、无编号 TODO、缺 SPDX。
- **Linux（gcc/clang/ASan/UBSan/TSan）与 libFuzzer 只在 CI 中运行**，本次推送后才有第一次结果。

### 开发中发现并修复的设计问题
- Robin Hood 哈希表：原设计用 8 位探测距离，超限时会丢失被挤出的条目。改为 32 位距离，插入路径不再有失败分支（`containers.c` 注释说明了不变量）。
- 时钟映射：样本少时斜率噪声极大，启动阶段被误判为"跳变"。加入预热期（24 个观测）和物理漂移上限（±1000 ppm），样本容量提高到 256 以覆盖 2 秒窗口。

### 未完成（如实）
- 任务执行器、日志每线程环形缓冲、诊断计数器、文件内存映射、SIMD 数学、`LnvEvent`/`LnvNativeSurface`（随 Platform/GPU）。
- 依赖图无环检查、生成物一致性框架（T1-INFRA-02 剩余）；Android 预设。
- 已知限制见 `KNOWN_ISSUES.md` KI-008…KI-010。

### 下一位接手者
- **复核者（GPT/Codex 或人类）**：审查 PR；重点看 `atomic.h`（MSVC 路径）、`containers.c`（Robin Hood 与 MPMC）、`time.c`（拟合与限速修正）、`fs.c`（路径规范化）。
- **Neon（Gemini）**：Phase 0b PoC（T0-POC-1 起）；Core 剩余项可在 PoC 之间并行。

---

## 2026-12-01 · Claude（首席架构师）· Phase 0 设计初稿

### 做了什么
- 品牌：`assets/branding/` 下 13 个 SVG（主标志按原稿、小尺寸版、深/浅/单色版、字标与浅色字标、横/纵组合及浅色版、Studio 图标、favicon）与 `BRAND.md`。
- 架构与规范：`docs/` 下全部 Phase 0 交付物，索引见 `docs/README.md`；根目录治理文件；ADR 0001–0010；`specs/layout.ebnf`。
- Neon 任务书：`docs/tasks/phase1-taskbook.md`；看板 `TASKS.md`。

### 怎么验证的
- 品牌 SVG：用无头 Edge 光栅化，在 Obsidian / Light Surface / 白色背景上于 16、24、32、48、64、128 px 目视检查；小尺寸版在 16/24/32 px 放大逐像素检查。对比度由脚本按 WCAG 2.x 相对亮度公式计算（结果在 BRAND.md §4.3）。
- 第三方版本与许可证：2026-12-01 通过 GitHub Releases/License API、官方下载页与许可证原文核验（来源列在依赖矩阵 §5）。
- SDL_GPU 不支持导入外部设备、无 D3D11 后端：读取 SDL3 官方 wiki 的 `SDL_CreateGPUDeviceWithProperties` 属性列表核实。
- **没有运行任何框架代码**——仓库里没有框架代码。

### 未完成 / 未验证
- 全部 PoC 未执行；所有性能数字是目标而非实测。
- 名称/商标/包名/扩展名冲突未核验（刻意未把未公开的项目名提交给外部搜索服务）。
- 依赖矩阵中 5 项未核验（KNOWN_ISSUES KI-002）。
- 工作目录不是 git 仓库；未建立 CI。
- 没有非作者复核。

### 待负责人决定
见 `DECISIONS.md` "待负责人决定"表。

### 下一位接手者
- **Neon**：从 `docs/tasks/phase1-taskbook.md` 的 Phase 0b（T0-POC-1）开始。T0-POC-3、5、T1、L 可在 T0-POC-1 之后并行。
- **GPT/Codex**：建议先做 T0-REVIEW：复核 `docs/architecture/00-requirements-review.md`、`03-architecture-options.md`、`05-context-and-embedding.md`、`docs/rendering/01-rhi.md`，意见写入 `DECISIONS.md`。

### 待架构决定（开发者提出）
（空）
