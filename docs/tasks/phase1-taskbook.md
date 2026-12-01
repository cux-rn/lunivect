# Neon 任务书 · Phase 0b（PoC）与 Phase 1（Foundation）

> 版本：v0.1 · 2026-12-01 · 签发：Claude（首席架构师）· 执行：Neon（Gemini，主要开发）· 复核：GPT/Codex
> **更新（2026-12-01）**：负责人决定由 Claude 先实现 Core 地基。T1-INFRA-01、T1-INFRA-02（部分）、T1-CORE-01…09（任务执行器除外）由 Claude 完成，状态见 `TASKS.md`；Neon 从 Phase 0b PoC 与 Phase 1 其余任务继续。
> 使用方式：按编号领取任务，开始前在 `TASKS.md` 中把状态改为 `in-progress (Neon)`；完成后附 CI 链接与验收清单勾选。**验收标准中的每一条都必须可由 CI 或脚本复现**，人工验收项单独标注。

## 0. 通用规则（每个任务都适用）

1. 先读：`AGENTS.md`、`docs/architecture/04-modules.md`、`07-memory-and-lifetime.md`、`docs/api/01-c-api-conventions.md`，以及任务列出的输入文档。
2. 只修改任务"范围"列出的目录；需要越界修改时先在任务中记录理由，公共头文件变更需 RFC。
3. 未实现的公共函数返回 `LNV_ERR_NOT_IMPLEMENTED` 并登记在 `docs/status/feature-matrix.md`；禁止空函数返回成功。
4. 每个任务附带测试；测试结果以 CI 输出为准，不在 PR 描述中粘贴手工结果代替 CI。
5. 新依赖、新模块依赖边：先写 ADR。
6. 完成时更新 `HANDOFF.md`（做了什么、怎么验证的、遗留问题）。

尺寸估计：S ≈ 1–3 天、M ≈ 1–2 周、L ≈ 2–4 周（单人全职估计，仅用于排序）。

---

## Phase 0b · 关键 PoC（全部位于 `poc/`，不是正式实现）

| ID | 任务 | 规格 | 依赖 | 尺寸 |
|---|---|---|---|---|
| T0-POC-1 | 工具链基线 | `docs/poc/01-poc-plan.md` PoC-1 | — | S |
| T0-POC-2 | 图形后端对比 + 着色器工具链 | PoC-2 | T0-POC-1 | L |
| T0-POC-3 | SDL3 vs Win32 平台对照 | PoC-3 | T0-POC-1 | M |
| T0-POC-4 | 嵌入状态契约 | PoC-4 | T0-POC-2（D3D11 部分） | M |
| T0-POC-5 | 体积与内存基线 | PoC-5 | T0-POC-1 | S |
| T0-POC-T1 | 文本栈集成 | PoC-T1 | T0-POC-1 | L |
| T0-POC-L | 布局解析器原型 | PoC-L | T0-POC-1 | M |

可并行：T0-POC-3、T0-POC-5、T0-POC-T1、T0-POC-L 互不依赖。每个 PoC 结束时提交 `docs/poc/results/<id>.md`，由 Claude 更新对应 ADR。

---

## Phase 1 · Foundation

### 基础设施

#### T1-INFRA-01 仓库与构建骨架
- **范围**：根目录配置、`cmake/`、`CMakeLists.txt`、`CMakePresets.json`、`.github/workflows/`（或所选 CI）、`.gitattributes`、`.editorconfig`、`.clang-format`、`.clang-tidy`
- **交付**：模块开关与依赖校验（配置阶段报错）；预设 `win-msvc-debug/release`、`win-clangcl-asan`、`linux-gcc-release`、`linux-clang-asan`、`linux-clang-tsan`、`android-arm64-release`；`.gitattributes` 强制 LF（`.bat/.cmd` 为 CRLF）
- **验收**：①空模块骨架在全部预设下配置+构建成功；②打开 `LNV_ENABLE_UI` 关闭 `LNV_ENABLE_TEXT` 时配置失败并给出可读错误；③CI 在 Windows 与 Linux 上运行
- **依赖**：T0-POC-1 · **尺寸**：M

#### T1-INFRA-02 架构守卫检查
- **范围**：`tools/checks/`
- **交付**：①模块越界 include 检查；②模块依赖图无环检查（读取 CMake 目标依赖）；③`TODO/FIXME` 必须带任务编号；④生成物一致性检查框架（着色器、Schema 共用）；⑤`src/` 不得引用 `poc/`
- **验收**：每个检查各有一个"故意违规"的测试用例，CI 中检查能拦截
- **依赖**：T1-INFRA-01 · **尺寸**：S

#### T1-DEP-01 第三方依赖入库与清单
- **范围**：`third_party/`、`tools/deps/`
- **交付**：`MANIFEST.json`（字段见构建文档 §1.2）；入库 SDL3 3.4.x、volk、VMA、FreeType、HarfBuzz、SheenBidi、libunibreak（按核验版本或更新的补丁版本）；校验脚本；补齐依赖矩阵中"未核验"项（Wuffs、dav1d、SQLite 版本，GameActivity 版本与许可，PFFFT 许可原文），更新 `docs/architecture/14-dependencies.md`
- **验收**：校验脚本在 CI 中验证每个依赖目录哈希；修改任一依赖文件后 CI 失败；`THIRD_PARTY_NOTICES.txt` 可由清单生成
- **依赖**：T1-INFRA-01 · **尺寸**：M

### Core

| ID | 任务 | 交付 | 验收（摘要） | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T1-CORE-01 | 基础类型与错误 | `core.h` 基础类型、`LnvResult` 与错误码表、`lnv_result_name`、断言三级、版本与构建信息 | 错误码表由单一定义生成名称；Release 中 `LNV_VERIFY_ARG` 生效的测试 | INFRA-01 | S |
| T1-CORE-02 | 分配器与句柄 | `LnvAllocator`、计数/泄漏检测分配器、Arena（标记/回滚）、Pool、SlotMap（index+generation+type tag） | 失效句柄返回 `LNV_ERR_STALE_HANDLE`；Arena 与 Pool 的 ASan 测试；泄漏报告列出标签 | CORE-01 | M |
| T1-CORE-03 | 容器与字符串 | Vec、HashMap（Robin Hood）、SPSC Ring、MPSC 队列、`LnvStr`/`LnvStrBuf`、UTF-8 校验与解码（WHATWG 替换规则）、字符串驻留 | UTF-8 测试覆盖全部非法序列类别；SPSC/MPSC 在 TSan 下压力测试；`fuzz_utf8` 目标 | CORE-02 | M |
| T1-CORE-04 | 数学 | 向量/矩阵/四元数/矩形/颜色、sRGB↔线性 | 与参考实现（双精度）误差测试；SSE2/NEON 版本与标量一致 | CORE-01 | S |
| T1-CORE-05 | 日志与诊断 | 结构化日志、接收器、每线程环形缓冲、诊断计数器、对象调试名 | 多线程日志无丢失（除明确的溢出计数）；热路径无格式化 | CORE-03 | S |
| T1-CORE-06 | 线程与任务 | 线程/互斥/条件变量/信号量/once/TLS、原子封装（含 MSVC 回退）、线程命名与优先级提示、默认任务执行器 | TSan 零报告；执行器 100 万小任务压测；宿主执行器替换测试 | CORE-03 | M |
| T1-CORE-07 | 时钟 | 单调时钟、`LnvClockMap`（稳健回归 + 限速修正 + reset/generation） | 时钟文档 §8 第一行测试（模拟漂移与抖动） | CORE-04 | S |
| T1-CORE-08 | 文件系统 | `LnvFileSystem` 接口、原生实现（UTF-8→宽字符）、`res://` 解析、路径规范化与逃逸检测、内存映射 | `fuzz_path_normalize`；Windows 设备名/盘符/`\\?\`/`..` 越界全部被拒；大小写不匹配检测 | CORE-03 | M |
| T1-CORE-09 | Context | `LnvContext` 创建/销毁、描述结构默认值、每线程最后错误、线程归属检查、子对象泄漏报告 | 两个 Context 并存测试（`ctx_multi`）；错线程调用返回 `LNV_ERR_WRONG_THREAD` | CORE-02,05,06 | S |

### Image

#### T1-IMG-01 图片解码模块
- **交付**：PNG/JPEG 解码（库由 PoC-I 或本任务内的对比决定，需 ADR），尺寸预检、像素上限、溢出检查、预乘 alpha 转换、`fuzz_image_png/jpeg`
- **验收**：fuzz 冒烟零崩溃；超限图片返回 `LNV_ERR_LIMIT_EXCEEDED`；测试集解码结果与参考解码器逐像素一致
- **依赖**：CORE-02,08 · **尺寸**：M

### Platform

#### T1-PLAT-01 平台 SPI 与 SDL3 后端
- **输入**：`docs/architecture/10-platform.md`、PoC-3 结果
- **交付**：后端 SPI；SDL3 后端：窗口（创建/销毁/显示/尺寸/全屏/DPI/内容缩放）、`LnvEvent` 转换（保留时间戳并声明来源）、文本输入与组合事件、剪贴板文本、文件拖放、光标、文件对话框；`host` 后端（事件由宿主推送）；`lnv_window_native_surface`
- **不在范围**：托盘、通知、自定义标题栏（Phase 2–3）
- **验收**：T1-PLAT-02 一致性测试全部通过；Windows 与 Linux（X11 + Wayland）运行
- **依赖**：CORE-09、DEP-01 · **尺寸**：L

#### T1-PLAT-02 平台一致性测试
- **交付**：`tests/conformance/platform/`：窗口创建销毁 1000 次无泄漏、DPI 查询、事件序列（脚本注入）、剪贴板往返
- **依赖**：PLAT-01 · **尺寸**：S

### GPU（RHI）

#### T1-GPU-01 RHI 公共层
- **输入**：`docs/rendering/01-rhi.md`、PoC-2 结果
- **交付**：`gpu.h` 公共 API（Phase 1 子集，RHI 文档 §9）；公共层：句柄表、描述校验、帧环形上传缓冲、延迟销毁队列、帧编号与完成跟踪、能力查询结构、调试名
- **验收**：描述校验单元测试（非法组合全部被拒并给出明确错误）；延迟销毁在模拟帧完成序列下正确
- **依赖**：CORE-09 · **尺寸**：M

#### T1-GPU-02 D3D11 后端
- **交付**：设备创建与导入、DXGI Flip 交换链 + 等待对象 + 可选 tearing、缓冲/纹理/采样器/着色器（DXBC）/管线/渲染通道、上传、回读、调试名、设备丢失检测与恢复
- **验收**：Golden 测试通过（WARP）；D3D11 调试层零错误；`embed_d3d11_state` 状态比较零差异；10 万帧临时纹理创建/销毁无显存增长；强制设备移除后恢复（工具与方法写入测试说明）
- **依赖**：GPU-01、GPU-04 · **尺寸**：L

#### T1-GPU-03 Vulkan 后端
- **交付**：volk + VMA；实例/设备创建与导入；交换链（FIFO/MAILBOX，present_wait 可用时使用）；动态渲染；每帧描述符池；子资源状态跟踪与批量屏障；上传与回读；调试名
- **验收**：Golden 测试通过（lavapipe）；验证层（含同步验证）零报错；`embed_vulkan` 通过；Windows（NVIDIA）与 Linux 均运行
- **依赖**：GPU-01、GPU-04 · **尺寸**：L

#### T1-GPU-04 着色器工具 `shaderc`
- **交付**：`tools/shaderc`：HLSL → DXBC（FXC，仅 Windows）/ SPIR-V（DXC）/ MSL（SPIRV-Cross，Phase 2 才使用但现在生成并编译检查）；SPIR-V 反射生成绑定布局 C 结构；生成头文件入库；CI 重新生成比对
- **验收**：修改着色器源而不更新生成物时 CI 失败；三种输出均可被对应编译器/验证器接受
- **依赖**：DEP-01 · **尺寸**：M

#### T1-GPU-05 Golden 测试框架
- **交付**：离屏渲染 → 回读 → 与参考图比较（阈值规则见跨平台文档 §6）→ 差异图输出；参考图按后端存储；更新参考图的流程脚本
- **依赖**：GPU-02 或 GPU-03 任一 · **尺寸**：S

### App 与示例

#### T1-APP-01 App 模块最小版
- **交付**：`lnv_app_create/destroy/run/poll/quit`、窗口与交换链绑定、帧调度器（`ON_DEMAND`/`CONTINUOUS`，帧调度文档 §2 循环）、尺寸调整（含 Windows 模态调整循环内渲染）、设备丢失自动恢复、帧统计环形缓冲与 CSV 导出
- **示例**：`examples/hello-quad`（Windows D3D11、Linux Vulkan），`examples/embed-d3d11`、`examples/embed-vulkan`（不链接 Platform/App）
- **验收**：静止时 CPU 与唤醒次数达到 B-IDLE 预算（ETW 测量）；拖动尺寸时内容实时跟随；两个窗口同时运行
- **依赖**：PLAT-01、GPU-02、GPU-03 · **尺寸**：M

### 基准、发行与平台

| ID | 任务 | 交付 | 验收 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T1-BENCH-01 | 基准框架 | 报告 JSON Schema、环境自动采集、PresentMon 集成脚本、B-SIZE/B-START/B-MEM/B-IDLE 针对 hello-quad 与基线程序 | 生成的报告符合 Schema；无法采集项标"未测量" | APP-01 | M |
| T1-AMAL-01 | 合并发行版生成器 | `tools/amalgamate`（`render2d` 配置档先行，Phase 1 实际为 Core+GPU），可复现生成，C17/C++17 编译测试 | 两次生成字节一致；合并版通过与源码树相同的 Core/GPU 测试 | CORE-*, GPU-01 | M |
| T1-AND-01 | Android 无头构建 | NDK r30 工具链文件；Core+GPU(Vulkan) 的 `.a`/`.so`；无头 ELF 离屏渲染 Golden 场景并写 PNG | 在 arm64 真机上运行，输出与 lavapipe 参考在阈值内；模拟器结果仅参考 | GPU-03 | M |
| T1-BRAND-01 | 图标导出 | `tools/brand`：从 `assets/branding` 生成 ICO/PNG 集/iconset/Android mipmap；小尺寸使用 small 几何；校验尺寸与哈希 | 产物尺寸集合符合 BRAND.md §6；CI 生成 | INFRA-01 | S |
| T1-DOC-01 | 功能矩阵与 API 参考骨架 | `docs/status/feature-matrix.md` 自动更新脚本（扫描 `LNV_ERR_NOT_IMPLEMENTED` 与登记表一致性）；头文件注释 → API 参考 Markdown | 未登记的 `NOT_IMPLEMENTED` 函数导致 CI 失败 | CORE-01 | S |

---

## Phase 1 完成定义（DoD）

- [ ] 上表全部任务验收通过，CI（Windows + Linux + Android 构建）全绿。
- [ ] `hello-quad` 在 Windows（D3D11、Vulkan）与 Linux（Vulkan）运行；`embed-d3d11`、`embed-vulkan` 示例通过状态契约测试。
- [ ] ASan/UBSan/TSan 全测试零报告；所有已建立的 fuzz 目标冒烟通过。
- [ ] 基准报告：R1 + 至少一台非 NVIDIA 设备的 B-SIZE/B-START/B-MEM/B-IDLE（若无非 NVIDIA 设备，DoD 标注例外并由负责人确认）。
- [ ] `docs/status/feature-matrix.md` 与代码一致；`HANDOFF.md` 更新；`KNOWN_ISSUES.md` 如实列出已知问题。
- [ ] 负责人体验验收：运行示例，确认窗口行为（DPI、尺寸调整、多窗口）无明显问题。

## Phase 1 明确不做

Render2D（除测试所需的最小绘制外）、Text、UI、Layout、Audio、Metal 后端、D3D12 后端、托盘/通知/自定义标题栏、Studio。
