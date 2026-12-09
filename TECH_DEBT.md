# 技术债

> 格式：ID · 描述 · 产生原因 · 影响 · 偿还计划 · 登记日期。没有代码时，这里记录"设计层面的已知妥协"。

| ID | 描述 | 原因 | 影响 | 偿还计划 | 登记 |
|---|---|---|---|---|---|
| TD-001 | D3D11 的 DXBC 着色器只能在 Windows 上由 FXC 生成，生成物需入库 | D3D11 只接受 DXBC | 非 Windows 开发者无法修改内置着色器后重新生成 D3D11 版本 | 若 D3D12 成为主后端或出现可靠的跨平台 DXBC 编译方案，再评估 | 2026-12-01 |
| TD-002 | Phase 1–2 单线程渲染 | 简化与平台主线程要求 | 多窗口混合刷新率可能互相拖慢 | PoC-6 后决定是否引入渲染线程 | 2026-12-01 |
| TD-003 | 样式表不支持后代/子代选择器 | 控制级联复杂度 | 某些主题定制需要主题作用域变通 | 1.x 视用户反馈评估 | 2026-12-01 |
| TD-004 | 由宿主实现的接口表（`LnvAllocator`、`LnvFileSystem`、`LnvLogSink`、`LnvJobExecutor`）没有 `size`/版本字段；本次给 `LnvFileSystem` 追加 `map/unmap` 只在 ABI 冻结前安全 | 0.1 实验阶段，热路径结构保持最小 | 1.0 之后追加成员会让旧宿主的结构被越界读取 | ABI 冻结（构建文档 §5）前统一决定：加 `size` 字段，或改为"按版本号查询函数表" | 2026-12-02 |
| TD-006 | `LNV_API` 只有一个导出宏：Core 与 GPU 同时构建为动态库时，GPU 会把 Core 的声明当成"导出"而非"导入"。目前 `LNV_BUILD_SHARED` 与 GPU 同开时配置阶段直接报错 | 第一版只有 Core 模块 | 不能以多 DLL 形式分发 | 合并发行版任务（T1-AMAL-01）前：每模块一个导出宏（`LNV_CORE_API`、`LNV_GPU_API`…），或整体构建为单个动态库。**已偿还（2026-12-03，T1-AND-01）**：采用单个动态库 `Lunivect::Lunivect`。模块库始终是静态库；`LNV_BUILD_SHARED` 另外构建 `liblunivect.so` / `lunivect.dll`，只导出 `LNV_API` 函数，由 `shared.exports` 测试核对。若以后要按模块分发多个动态库，仍需每模块一个导出宏 | 2026-12-02 |
| TD-007 | GPU 录制校验在每次 draw 重新查找管线布局中每个绑定对象的句柄（最多 64 次查表） | 先保证"销毁后仍在使用"一定被拦截 | 绘制调用很多时的 CPU 开销（未测量） | T1-BENCH-01 后视数据改为"绑定时记录代数、draw 时只比对代数"，或只在 Debug 构建逐 draw 检查 | 2026-12-02 |
| TD-008 | D3D11 的上传内存被当作顶点/索引或 uniform 绑定时，会把这一帧已写入的整段（含纹理上传数据）复制进对应的 GPU 副本 | 用一块上传内存服务所有用途，实现简单 | 同一帧既有大纹理上传又有动态几何时多一次复制（未测量） | 基准显示有影响时，按用途分环（几何/uniform/纹理） | 2026-12-02 |
| TD-009 | D3D11 `wait_frame` 轮询 event query（先让出 CPU，再 `Sleep(1)`） | D3D11.0 没有可等待的 fence；`ID3D11Fence` 需要 D3D11.4 | 等待时有最多约 1 ms 的额外延迟 | 帧调度任务（T1-APP-01）中评估 `ID3D11Fence::SetEventOnCompletion` | 2026-12-02 |
| TD-010 | Vulkan 屏障一律从 `ALL_COMMANDS`/`MEMORY_WRITE` 开始等待，每个渲染通道前和每批拷贝前各一次 | 先保证正确（同步验证零消息），代码简单 | GPU 上前后工作串行得比必要的多，2D 下影响应很小（未测量） | T1-BENCH-01 显示有影响时，按资源记录上一次访问的阶段和类型，只等待真正相关的部分 | 2026-12-03 |
| TD-011 | Vulkan 每次 execute 单独提交一个命令缓冲、交换链重建前 `vkDeviceWaitIdle`；Metal 每次 `swapchain_present` 单独提交一个只做 `presentDrawable:` 的命令缓冲（比在帧末最后一个命令缓冲上直接 present 多一次提交） | 实现简单；呈现必须排在渲染提交之后 | 提交多时有额外开销；Vulkan 窗口调整尺寸时卡顿一帧（未测量） | 帧调度任务（T1-APP-01）时评估合并提交、用 `VK_EXT_swapchain_maintenance1` 免等待重建；Metal 呈现合并提交留到 T2-BENCH-02 测量后再决定 | 2026-12-03 |
| TD-005 | 工作线程池使用一把锁保护的按优先级 FIFO，未实现设计文档中的每线程本地队列 + 工作窃取（06-core §8） | 先保证正确性；侵入式链表让提交不分配、不会满 | 线程多、任务极细时锁竞争（未测量：基准框架尚不存在） | T1-BENCH-01 有基准后，若锁竞争显著再实现窃取；接口不变 | 2026-12-02 |
| TD-012 | 独立 Vulkan 设备在开启 GPU 计时时，`timing_end_frame` 为写入帧结束时间戳（索引 1）单独分配命令缓冲并多做一次 `vkQueueSubmit` | 复用 `timing_end_frame` 独立 SPI 钩子，保持公共层与 `end_frame` 边界简单 | 开启计时的稳态帧每帧多一次队列提交（未测量） | T2-BENCH-02 或合并 Vulkan 队列提交（TD-011）时，将结束时间戳写入并入 `end_frame` 带 fence 的提交 | 2026-12-04 |
| TD-013 | Metal 后端每次 draw 重新设置全部绑定（uniform buffer、texture、sampler），没有状态缓存 | 先保持执行路径简单，避免跨渲染通道或嵌入模式的状态缓存错位 | 大量 draw call 时的 CPU 编码开销（未测量） | T2-BENCH-02 测量后再决定是否增加每通道绑定状态缓存 | 2026-12-05 |
| TD-014 | Metal 后端着色器在运行时经 `newLibraryWithSource:` 编译 MSL 2.1 源码，未使用离线预编译 `.metallib` | 跨平台构建机器不一定装有 Xcode Metal 工具链，运行时源码编译最易保持三平台一致 | 首次创建管线/着色器时的启动耗时（未测量） | T2-BENCH-02 测量后再决定是否为内置着色器预编译 `.metallib`（保留 MSL 回退） | 2026-12-05 |
| TD-015 | `third_party/CMakeLists.txt` 对 `lnv_sheenbidi` 定义 `SB_CONFIG_DISABLE_SCRATCH_MEMORY` 关掉了 SheenBidi 3.0 的全局暂存栈 | 上游 SheenBidi 3.0 `SBAllocator.c:109`（`DetachBuffer`/`RecycleBuffer`）的全局无锁栈存在对 `buffer->next` 的非原子并发读写，被 `linux-clang-tsan` 检出数据竞争；仓库原则不直接修改入库上游源码 | 每次双向分析多一次堆分配（未测量） | 升级 SheenBidi 版本时重新在 `linux-clang-tsan` 下核查上游是否已修复，若已修复即去掉该宏（向上游报告前须先征得负责人同意） | 2026-12-06 |
| TD-016 | `third_party/CMakeLists.txt` 在开启 `undefined` sanitizer 时仅对 `lnv_freetype` 加 `-fno-sanitize=pointer-overflow` | 上游 FreeType 2.13.3 `ftgloadr.c:156-160` 对 `base.extra_points` 执行 `NULL + 0`（遗漏同文件 149–151 行的 `FT_OFFSET` 守卫），被 `fuzz_font` 触发 Clang UBSan `pointer-overflow`；不直接修改入库上游源码 | `lnv_freetype` 内部关闭指针溢出 UBSan（ASan 与其余 UBSan 检查及本仓库全部源码不受影响） | 升级 FreeType 版本时去掉该选项并用 `fuzz_font` 重新验证，确认上游已补 `FT_OFFSET` 后移除（向上游报告前须先征得负责人同意） | 2026-12-06 |
| TD-017 | `include/lunivect/shaders/render2d_custom.hlsli` 从 `src/render2d/shaders/render2d.hlsl` 复制了 SDF/R8 裁剪与目标色域编码函数 | PR #62 为保持自定义片段着色器单头文件自包含而复制了两段裁剪与颜色编码代码；当前由 `r2d_v2` Golden 的 (2,3)/(3,3) 格交叉核对两份实现一致 | 两份代码需手动同步，后续改动裁剪或颜色编码时存在漂移风险 | 抽取共享 `.hlsli` 片段让 `src/render2d/shaders/render2d.hlsl` 与 `include/lunivect/shaders/render2d_custom.hlsli` 共用同一份裁剪与编码实现 | 2026-12-06 |
| TD-019 | `Text` 模块每次重新设置文本都会新建不可变 `LnvTextLayout`，`ListView` 复用带文字项行并调用 `bind_item` 换字时仍会发生堆分配 | Phase 2 `RFC-0008` 将 `LnvTextLayout` 设计为不可变一次性对象以简化并发排版 | `ListView` 仅自身虚拟化机制零分配，带文字行滚动时每次绑定产生短生命周期分配（来回滚动 1 万行活跃字节不增长） | 后续在 Text 模块引入可复用排版缓冲/对象池（或可重置布局句柄）后，收紧 `RFC-0014` 带文字行的稳态零分配测试 | 2026-12-09 |
| TD-020 | Audio 模块 FFT 当前采用纯标量 C 的 `KISS FFT 131.2.0`，未采用 SSE/NEON SIMD 的 `PFFFT` | `ADR-0014`：当前 FFT 仅在工作线程做频谱（60 Hz 下占单核 0.038%）与离线 BPM，优先控制依赖体积（+8.0 KiB、4 文件、标准 BSD-3-Clause）与 `LnvAllocator` 挂接 | 未来若在音频线程增加实时卷积混响或多通道 STFT，标量 FFT 算力余量不如 SIMD（6.38 vs 1.25 µs/2048 点） | 后续确实引入音频线程实时卷积或高通道 STFT 时再评估切换至 `PFFFT`（保留内部 FFT 抽象接口不变） | 2026-12-09 |
