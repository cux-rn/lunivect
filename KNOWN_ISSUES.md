# 已知问题

> 记录所有已知的缺陷、限制与未核验事项，无论由谁引入。格式：ID · 描述 · 影响范围 · 状态 · 登记日期。

| ID | 描述 | 影响 | 状态 | 登记 |
|---|---|---|---|---|
| KI-001 | 名称 "Lunivect"、前缀 `lnv_`、扩展名 `.lnvl` 未做商标/注册表/冲突核验 | 公开发布 | open（BRAND.md §9） | 2026-12-01 |
| KI-002 | 依赖矩阵中部分版本/许可未核验：Wuffs、dav1d、SQLite 版本号，GameActivity 版本与许可，PFFFT 许可原文 | 依赖选型 | 大部分已解决（2026-12-03，T1-DEP-01）：Wuffs、SQLite、GameActivity、PFFFT 已核对，见 14-dependencies。剩余：dav1d 只核对了 GitHub 镜像（1.5.5），源站 code.videolan.org 本机网络连不上；Wuffs 的"MIT 与 Apache-2.0"是二选一还是同时适用，入库时再确认 | 2026-12-01 |
| KI-003 | 所有性能数字均为目标或数量级估计，无实测 | 性能预算可信度 | open（PoC-5、T1-BENCH-01） | 2026-12-01 |
| KI-004 | SDL3 自定义标题栏能否支持 Windows 11 贴靠布局浮出菜单未核实 | 平台层选择 | open（PoC-3） | 2026-12-01 |
| KI-005 | GitHub 托管 macOS runner 的 Metal/GPU 可用性未核实 | macOS CI | 部分核实（2026-12-03）：`macos-latest`（Xcode 26.6）自带 Metal 编译器，可以编译 MSL；在 GPU 上运行未核实。另外 macOS arm64 runner 容量紧张：PR #6 的一次任务 15 分钟内没有分到机器被取消，重跑排队约 18 分钟 | 2026-12-01 |
| KI-006 | `favicon.svg` 依赖 `prefers-color-scheme`，部分浏览器（如 Safari）对 SVG favicon 支持有限 | 网站图标 | 设计上由 `favicon.ico` 兜底（BRAND.md §6.6），导出任务未实现 | 2026-12-01 |
| KI-007 | 字标使用 SVG 描边构建，个别仅支持填充路径的工具需"描边转路径"派生文件 | 品牌资产 | open（T1-BRAND-01 可一并生成轮廓版） | 2026-12-01 |
| KI-008 | `LnvDirFileSystem` 只做词法层面的根目录约束：根目录内的符号链接/联接点可以指向根外。需要 `openat2(RESOLVE_BENEATH)`（Linux）或逐级 `FILE_FLAG_OPEN_REPARSE_POINT` 检查（Windows） | 不可信资源目录 | Windows 已缓解（2026-12-02）：打开后比对最终路径，经根内链接解析的请求被拒绝。POSIX 仍 open | 2026-12-01 |
| KI-009 | Windows 上 `lnv_sleep_ns` 精度为 `Sleep()` 的毫秒级（实际受系统定时器分辨率影响，可能 ~15.6 ms）；高精度等待需等待计时器（Phase 1 帧调度任务处理） | 帧调度 | open | 2026-12-01 |
| KI-010 | Core 在 Windows ARM64（MSVC）、macOS 上尚未编译或运行验证；Android arm64 的测试不在 CI 中运行（托管 runner 没有设备） | 跨平台 | open（CI 运行测试的只有 Windows x64 与 Linux x64）。Android 部分缓解（2026-12-03，T1-AND-01）：CI 用 NDK r30 交叉编译，并在主机上运行 `shared.exports`；设备测试在开发机上用 `ctest --preset android-arm64-*` 运行。小米 14 Pro（SM8650、Adreno 750、Android 16）上 Release 24/24、Debug 22/22 通过。要进 CI 需要自托管设备 runner | 2026-12-01（2026-12-03 更新） |
| KI-011 | `lnv_cpu_info` 在 Linux 上以亲和性掩码计逻辑核，不考虑 cgroup CPU 配额；容器限额小于可见核数时，默认工作线程数可能偏多 | 容器内运行 | open | 2026-12-02 |
| KI-012 | Windows 上 `LnvDirFileSystem` 的严格文件名检查依赖 `GetFinalPathNameByHandleW(FILE_NAME_NORMALIZED)`；不支持它的文件系统（部分网络盘/虚拟盘驱动）上每次打开都返回 `LNV_ERR_IO` | 资源放在特殊卷上 | open（未在网络盘上测试） | 2026-12-02 |
| KI-014 | GPU 非索引绘制的顶点越界检查按 `(first + count) × stride` 计算，比 WebGPU 的规则（最后一个元素只需覆盖到最后一个属性的末尾）略严：末尾不足一个 stride 的顶点缓冲会被拒绝 | 紧凑的顶点数据 | open（若有真实需求，管线记录属性末端后放宽） | 2026-12-02 |
| KI-015 | 索引绘制不检查索引值是否落在顶点缓冲内（需要读取索引数据）；越界访问依赖后端的健壮缓冲访问：D3D11 返回 0，Vulkan 必须启用 `robustBufferAccess`（T1-GPU-03 的要求） | 不可信的网格数据 | open | 2026-12-02 |
| KI-016 | D3D11 测试只有在装了调试层（Windows 可选功能"图形工具"）时才检查"零警告零错误"；CI 的 Windows 镜像是否装有未核实，没有时该检查不运行（测试本身照常运行） | D3D11 验收 | open（本机已装，测试在 WARP 与 RTX 4070 上均零警告） | 2026-12-02 |
| KI-017 | D3D11 按语义匹配顶点属性：location L 必须对应 HLSL 语义 `TEXCOORD<L>`；这条约定在着色器工具（T1-GPU-04）出现之前只写在文档里，没有工具检查 | 手写 HLSL | 已解决（2026-12-02）：`tools/shaderc` 从输入签名检查并拒绝其他语义；不经过 shaderc 手写字节码的情况仍只能靠文档 | 2026-12-02 |
| KI-018 | Golden 参考图由 WARP 渲染。D3D11 硬件与 WARP 的结果目前只在一台 NVIDIA RTX 4070 Laptop 上比较过（7 个场景均在阈值内）；其他厂商的 GPU 未比较 | 硬件差异 | open | 2026-12-02 |
| KI-019 | shaderc 生成的着色器只经过编译器或验证器检查，没有在 Vulkan 驱动或 Metal 设备上运行过（Vulkan 后端 GPU-03、Metal 后端都未实现） | Vulkan、Metal 后端 | 部分解决（2026-12-03）：SPIR-V 由 spirv-val 校验通过；随 PR #8（GPU-03）在 Vulkan 驱动上运行：CI 的 lavapipe（Linux、Windows），本机 RTX 4070，验证层零消息。MSL 由 macOS CI（`shaders-macos.yml`，Xcode 26.6、Metal 32023.883）编译通过，在 Metal 设备上运行随 Metal 后端 | 2026-12-02 |
| KI-020 | shaderc 依赖 DXC 给阶段变量起的调试名（`in.var.<语义>`/`out.var.<语义>`）来识别语义。版本锁定在 1.9.2609；升级 DXC 时如果命名变了，shaderc 会报"unexpected SPIR-V stage variable"而不是生成错误结果 | 升级 DXC | open（升级时改用 `-fspv-reflect` 的 UserSemantic 修饰） | 2026-12-02 |
| KI-021 | Vulkan 后端未测试的路径：Android 的 surface 与交换链（T1-AND-01 只跑了离屏渲染，没有窗口）；Xlib 与 Wayland 交换链已在 CI 上通过（PR #15：Xvfb 与 weston headless，lavapipe 各呈现 3 帧），但没有在真实显卡驱动上测试；Vulkan 1.1/1.2 设备走 `VK_KHR_dynamic_rendering` 的路径（测试设备都是 1.3 以上）；`MAILBOX`/`IMMEDIATE` 在 surface 不支持时退回 FIFO，Win32 测试只走了 lavapipe 与 NVIDIA 各自支持的模式 | Linux 窗口、Android、旧设备 | open（PLAT-01 与 Android 真机时补测） | 2026-12-03 |
| KI-022 | Windows CI 的 Vulkan 环境：GitHub 托管 runner 有 Vulkan 加载器（1.3.300），但没有驱动；CI 步骤以管理员身份运行，加载器在提权进程里忽略 `VK_DRIVER_FILES` 等变量 | Windows CI 的 Vulkan 覆盖 | 已解决（2026-12-03）：CI 把 lavapipe 注册到 `HKLM\SOFTWARE\Khronos\Vulkan\Drivers`，Windows 四个任务都运行 Vulkan 测试与 Golden（不开验证层：runner 上没有）。完全没有加载器的机器可用 `LNV_TEST_VK_OPTIONAL=1` 显式跳过 | 2026-12-03 |
| KI-023 | MuMu 模拟器（x86_64，arm64 代码经 native bridge `libnb.so` 转译）不能用来测试 arm64 构建，结果只能作参考：①转译后的 arm64 进程里 pthread 互斥锁不互斥；②Vulkan 加载器枚举不到物理设备 | Android 模拟器上的测试 | open（模拟器的问题，不是 Lunivect 的；arm64 验收只认真机）。证据（2026-12-03，MuMu Android 12，NDK r30）：①一个与 Lunivect 无关的探针程序，8 个线程各做 200 万次加法：C11 `atomic_fetch_add` 每次都正确，用 `pthread_mutex_lock` 保护的计数器每次都少 55–129 次，outline atomics 与纯 LL/SC 两种编译都一样；同一程序在小米 14 Pro 上 6/6 正确。因此任务池的 `job.pool_million` 在 MuMu 上会卡住，或等待返回时组还没完成；同一测试在真机上连跑 40 次全部通过。②`gpu.vulkan`、`golden.vulkan`、`cpp.headers` 报“the loader reports no physical device”。其余 Core 测试在 MuMu 上通过。以后若要在 x86_64 模拟器上跑，需要 x86_64 构建（未做） | 2026-12-03 |
| KI-024 | 安装后的静态 `Lunivect::Platform` 不带 SDL3：构建树里它用 `$<BUILD_INTERFACE:SDL3::SDL3-static>` 链接 SDL，导出集里没有 SDL 目标，安装后的使用者要自己链接同版本的 SDL3（3.4.22） | 用安装包静态链接 Platform 的用户 | open：动态库 `liblunivect`/`lunivect.dll` 已经包含 SDL，不受影响。解决办法二选一：把 SDL3 以 `SDL3::SDL3-static` 一并安装进导出集，或在 `LunivectConfig.cmake` 里 `find_dependency(SDL3)`。合并发行版与 SDK 任务（T1-AMAL-01、Phase 8）时定 | 2026-12-03 |
| KI-025 | 平台层的交互式功能只做了自动化可测的部分：文件对话框只测了参数校验（结果要用户操作）；输入法组合事件只经 `SDL_PushEvent` 注入测试，真实输入法（Windows TSF、IBus、Fcitx）的候选窗位置与重新转换未测；Wayland 的剪贴板未测：CI 的 weston headless 没有 seat，而 Wayland 的剪贴板属于 seat 的数据设备，`SDL_SetClipboardText` 在那里失败，所以该步骤设 `LNV_TEST_PLATFORM_NO_CLIPBOARD=1` 跳过（X11 与 Windows 测了往返） | 文件对话框、输入法 | open：真实输入法是 PoC-3 的核心测试项（交接）；文件对话框在 App 示例中人工验收 | 2026-12-03 |
| KI-026 | App 与 Platform 的实时调整尺寸（Windows 拖动边框时的模态循环）只用注入的 SDL 事件测试（`conformance.platform.live_resize`、`conformance.app.live_resize`）：真实鼠标拖动、拖到另一 DPI 的显示器、macOS 的实时调整都没有自动测试；多个窗口时每个窗口串行等待自己的 VSync（09 §7） | 拖动窗口时的内容跟随、多窗口帧率 | open：Phase 1 DoD 的负责人体验验收（`hello-quad --windows 2`）；多窗口影响由 PoC-6 测量 | 2026-12-03 |
| KI-027 | App 的预测呈现时间（`LnvAppFrame::present_time_ns`）是帧开始时刻加主显示器（第 0 个）的刷新周期，不用平台计时，窗口在其他刷新率的显示器上时偏差最多一个周期；帧统计不含 GPU 时间与实际呈现时间 | 动画采样精度、基准中的延迟数据 | open：09 §4 的平台来源与 RHI 时间戳查询（Phase 2） | 2026-12-03 |
| KI-028 | Wuffs 会接受一些 libjpeg-turbo 拒绝的畸形 JPEG，并"成功"返回没有写入像素的图像（fuzz 发现，`tests/image/data/unwritten_pixels.jpg`，Pillow 无法识别该文件）。Lunivect 先把像素填成不透明黑（PNG 为透明黑），所以结果确定、不泄露旧内存，但这类文件得到的是黑图而不是错误 | 畸形文件的报错一致性 | open：可接受（安全且确定）；若要与 libjpeg-turbo 一样报错，需向上游报告或在 Image 中检测"无扫描数据" | 2026-12-03 |
| KI-013 | `LNV_THREAD_PRIORITY_AUDIO`（Windows）注册的 MMCSS 任务只在同一线程改回其他优先级时撤销；线程直接退出时是否由系统回收未核实 | 反复创建音频线程 | open（Audio 模块实现时确认） | 2026-12-02 |
