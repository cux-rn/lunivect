# KI-030 热启动耗时分解分析（T2-BENCH-02 子项）

> 日期：2026-12-07 · Neon（只测量，不做优化；下一步由架构师/负责人决定）。
> 机器生成的原始报告与数据（经 `schemas/benchmark-report.schema.json` 校验通过）：
> - `reports/2026-12-07-startup-nvidia-geforce-rtx-4070-laptop-gpu-cf50681907fb.md`
> - `reports/2026-12-07-startup-nvidia-geforce-rtx-4070-laptop-gpu-cf50681907fb.json`
> - `reports/2026-12-07-startup-nvidia-geforce-rtx-4070-laptop-gpu-cf50681907fb/{hello-quad,baseline-d3d11}-start.csv`

---

## 1. 测试环境与范围声明

- **硬件与系统**：Intel Core i7-14650HX（16C/24T）、64 GiB RAM、NVIDIA GeForce RTX 4070 Laptop GPU（驱动 `32.0.16.2124`）、Windows 11 10.0.26300、高性能电源计划、接交流电；单激活显示模式 `2560×1600 @ 165 Hz`。
- **虚拟显示适配器（重要环境因素）**：本机 `Win32_VideoController` 装有 **4 个虚拟显示适配器**（`MuMuPlayer Virtual Display Adapter`、`GameViewer Virtual Display Adapter`、`Todesk Virtual Display Adapter`、`USB Mobile Monitor Virtual Display`）。
- **构建与运行配置**：`win-msvc-release`（MSVC 19.44 Release，`/O2 /Ob2 /DNDEBUG`，静态链接，未开 LTO，提交 `cf50681907fb`）；D3D11 硬件后端、FIFO、`640×480 DIP` 窗口；热启动各丢弃 3 次预热后连续实测 **30 次**（`python tools/bench/bench.py --build-dir build/win-msvc-release --out reports --suites start --start-runs 30`）。
- **未覆盖项（`not tested`）**：
  - **冷启动**：`not tested`（需每次重启后静置 2 分钟，见 `02-benchmark-spec.md §2.5`）；
  - **无虚拟显示适配器的干净机器**：`not tested`；
  - **非 NVIDIA 设备 / Linux / macOS / Vulkan 后端启动分解**：`not tested`。

---

## 2. 30 次热启动分阶段实测对比（单位：ms）

两程序均在 `main()` 入口第一时间用 `GetProcessTimes` + `GetSystemTimePreciseAsFileTime` 测出进程创建到 `main()` 耗时，随后用 `QueryPerformanceCounter`（`lnv_time_now_ns()`）打点各阶段。

| 阶段 | `hello-quad` P50 (P95) | 占比 | `baseline-d3d11` P50 (P95) | 占比 | 差值（P50） | 说明 |
|---|---:|---:|---:|---:|---:|---|
| 进程创建 → `main()`（`proc_to_main_ms`） | 16.020 (16.852) | 5.6% | 9.364 (11.299) | 3.6% | +6.656 | 进程创建、PE/DLL 映射与静态 CRT 初始化 |
| Platform 初始化（`platform_init_ms`） | 23.939 (37.822) | 8.4% | 0.000 (0.000) | 0.0% | +23.939 | `lnv_context_create` + SDL3 `SDL_Init(VIDEO\|EVENTS)` |
| GPU 设备创建（`gpu_device_ms`） | **217.119 (231.306)** | **76.4%** | **238.050 (243.239)** | **90.4%** | −20.931 | `lnv_gpu_device_create` / `D3D11CreateDevice` + DXGI QI |
| App 剩余初始化 + 管线（`app_setup_ms`） | 0.706 (0.824) | 0.2% | 0.000 (0.000) | 0.0% | +0.706 | 刷新率查询、着色器与管线创建 |
| 创建窗口（`window_create_ms`） | 16.221 (17.552) | 5.7% | 3.092 (3.619) | 1.2% | +13.129 | `hello-quad` 含 `ShowWindow`；基线在交换链后 `ShowWindow` |
| 创建交换链（`swapchain_create_ms`） | 5.735 (6.910) | 2.0% | 12.223 (14.514) | 4.6% | −6.488 | `CreateSwapChainForHwnd`（基线含 `ShowWindow`） |
| 首帧 `Present` 返回（`first_present_ms`） | 2.308 (2.663) | 0.8% | 0.829 (1.172) | 0.3% | +1.479 | 首帧录制、提交与首次 `Present` 返回 |
| **`main()` → 首帧 `Present`（纯 QPC）** | **268.195 (287.448)** | 94.4% | **254.339 (264.196)** | 96.5% | **+13.856** | 不含进程创建前阶段 |
| **进程内总计（`in_process_total_ms`）** | **284.122 (303.502)** | 100% | **263.445 (274.535)** | 100% | **+20.677** | 与外部 `bench.py` 计时差 < 1 ms |
| **外部基准总计（`warm_start_ms`）** | **284.844 (304.193)** | — | **264.347 (275.197)** | — | **+20.496** | `subprocess.Popen` → 首帧 stdout 标记 |

> 交叉核对：两程序的 `in_process_total_ms`（`GetProcessTimes` + QPC）与 `bench.py` 的 `warm_start_ms`（`subprocess.Popen` → 首帧 stdout）中位数差值仅 **0.72–0.90 ms**，说明进程内打点未漏掉任何隐藏阶段。

---

## 3. 核心结论

1. **热启动超 150 ms 预算的绝对大头是 `D3D11CreateDevice`（76%–90%），不是 Lunivect 框架**：
   - 不含任何 Lunivect/SDL3 代码的 `baseline-d3d11` 仅 `D3D11CreateDevice` + DXGI QI 一步中位数就耗时 **238.05 ms**（P95 243.24 ms）；
   - `hello-quad` 的 `lnv_gpu_device_create` 中位数为 **217.12 ms**（P95 231.31 ms）。
2. **Lunivect 框架热启动净增量实际很小（+20.5 ms 端到端，+13.9 ms 进程内 `main`→`Present`）**：
   - `hello-quad` 的 `platform_init_ms`（23.94 ms）看似多出 ~24 ms，但同时 `gpu_device_ms` 比基线少了 20.93 ms，原因在于 `SDL_Init(VIDEO)` 提前加载了部分系统显示/图形相关 DLL，把一次性加载开销从 `D3D11CreateDevice` 前移到了 `SDL_Init`；两者合计：`hello-quad` `241.06 ms` vs `baseline-d3d11` `238.05 ms`（净增仅 **+3.0 ms**）。
   - 真正属于框架/可执行文件本身的净增量分布清晰：
     - `proc_to_main_ms`：**+6.66 ms**（~1.7 MB 静态二进制与额外系统导入 DLL 映射，对比 14 KB 基线）；
     - `window_create_ms + swapchain_create_ms` 合计：**+6.64 ms**（21.96 ms vs 15.32 ms，SDL 建窗包装开销）；
     - `platform_init_ms + gpu_device_ms` 合计：**+3.01 ms**；
     - `app_setup_ms`：**+0.71 ms**（着色器/管线/刷新率）；
     - `first_present_ms`：**+1.48 ms**（RHI 首帧录制提交）。
3. **为何与 `2026-12-03` 报告（488.6 ms vs 374.5 ms）绝对值不同**：
   - 对比两份报告的 `Environment: display`：`2026-12-03` 测量时 `USB Mobile Monitor Virtual Display: 2560x1440 @ 60 Hz` 处于激活状态（双激活显示输出），且系统/驱动状态不同；本次仅主屏 `2560×1600 @ 165 Hz` 激活，两程序绝对耗时同步下降，但 `D3D11CreateDevice` 仍是 217–238 ms 的唯一主导项。

---

## 4. 下一步建议（供决策，本次未做任何优化）

1. **在无虚拟显示适配器的干净机器上复测（优先级最高）**：
   - 直接运行同一命令 `python tools/bench/bench.py --build-dir build/win-msvc-release --out reports --suites start --start-runs 30`，区分 217–238 ms 中有多少是 4 个虚拟显示适配器引起的 DXGI 枚举/初始化开销、多少是 NVIDIA 独显驱动固有开销。
2. **评估 `01-budget.md §2` 热启动预算口径**：
   - 在驱动单步 `D3D11CreateDevice` 已达 217–238 ms 的环境下，应用侧不可能将端到端热启动压到 ≤ 150 ms；建议将预算拆为：
     - **框架热启动增量**（`hello-quad` − `baseline-d3d11`，例如 ≤ 30–50 ms；当前实测 **+20.5 ms** 达标）；
     - **干净机器绝对值**（待无虚拟适配器机器实测后再定是否维持 150 ms）。
3. **如未来需要优化感知启动速度（可选，收益有上限）**：
   - 并行初始化：在 `lnv_app_create` 中将 `lnv_gpu_device_create` 与 `SDL_Init` / 窗口创建重叠，或在设备创建完成前先显示窗口（理论上最多隐藏 ~20–40 ms，无法突破驱动本身 217 ms 下限）；
   - 次要微调：开启 LTO / 延迟加载非启动必需 DLL 可略微压缩 `proc_to_main_ms` 的 +6.7 ms 增量，优先级低于上述两项。
