# 任务书 · Phase 5–7 与 Phase R（专业控件、3D 与 D3D12、移动端与 OpenGL ES 3.0 后端、1.0 正式发布）

> 版本：v0.2（2026-12-14；v0.1 经 Claude 审定于 PR #217 合并，v0.2 经 `T5-PLAN-02` 纳入 `17-gaps.md` 全部 27 项查漏核对）· 起草：Neon · 审定：Claude（首席架构师）· 执行：Neon · 审查：Claude 或 GPT/Codex（`AGENTS.md` §3）
> 输入：`ROADMAP.md` 与 `DECISIONS.md`（2026-12-14 负责人两条决定：① 1.0 范围扩大至 Phase 5–7 经 Phase R 统一发布、取消 3 MB 体积目标；② 法律终审完成、版权人改 `cux-rn`、商标检索完成保留 "Lunivect"、安全审查改用免费工具组合）、`docs/tasks/phase4s-taskbook.md`、`docs/rendering/03-renderer3d-scene3d.md`、`docs/rendering/04-backend-fit-d3d12-gles3.md`（`T4S-GPU-01`，PR #216 及 B-01–B-10 定案）、`docs/ui/01-ui-object-model.md`、`docs/validation/01-reference-apps.md`、`docs/architecture/00-requirements-review.md`（R-12、R-13、R-15、R-22）、`docs/architecture/04-modules.md`、`docs/architecture/10-platform.md`、`docs/architecture/11-cross-platform.md`、`docs/architecture/14-dependencies.md`、`docs/performance/01-budget.md`、`docs/release/1.0-checklist.md`。
> 使用方式与 Phase 1–4S 任务书相同：审定后同步状态至 `TASKS.md`，按编号领取，开始前改为 `in progress (<名字>, 日期)`；完成后附 PR、验收结果与独立交接文件 `docs/handoff/<YYYY-MM-DD>-<task-id>.md`。**所有前置 RFC/ADR 在状态转为 `Accepted` 之前不得写破坏性或公共 API 代码；本任务书不提前预设任何未审定的公共 API 签名或枚举值。**

> **范围后来又改了**（任务表 `TASKS.md` 为准）：`docs/decisions/2026-12-23-base-only-scope.md`、`docs/decisions/2026-12-25-optional-modules-after-1.0.md`、`docs/decisions/2026-12-26-software-features-out-of-1.0.md`。`T5-EXT-01`、`T5-EXT-02`、`T5-VAL-01`、`T5-SEC-02` 等不进 1.0，下文里它们作为依赖和门禁的地方不再算数。

---

## 0. 方向与取舍

按负责人 2026-12-14 决定（`DECISIONS.md`、`ROADMAP.md`），Lunivect 1.0 的范围由原 Phase 4S 扩大至 **Phase 5（专业控件与 Binary Viewer）+ Phase 6（GPU 扩展、D3D12、Render3D/Scene3D/Viewport3D 与 Model Viewer）+ Phase 7（OpenGL ES 3.0 / 桌面 GL 3.3 后端、Android/iOS 完整适配、Windows ARM64 与低端设备兼容性）**，并在全部完成后由新增的 **Phase R** 统一完成 1.0 冻结、安全审计、应用打包与上架支持、负责人实机验收与 `v1.0.0` 正式发布：

1. **保留 Phase 4S 成果，不重复返工**：
   - Phase 4S 已合入的稳定化工作（`T4S-SPEC-01`、`RFC-0021`、`ADR-0018`、`T4S-API-01`、`T4S-ABI-01`、`T4S-PLAT-01`、`T4S-LIC-01` 技术合规、`T4S-MAC-01/02`、`T4S-SDK-01`、`T4S-DOC-01`、`T4S-TEST-01`、`T4S-PERF-01` 及 `T4S-REL-01` 准备工具）全部保留；
   - 既有模块的 ABI 门禁继续以 `specs/abi-1.0.json` 为基线运行；1.0 发布前若因 3D/GLES 3.0 适配需要修改已冻结接口，必须先经 RFC 审定并在同一 PR 同步更新 ABI 基线与迁移指南；
   - G-07 第二轮（5 个目标长时 fuzz）照常在 Phase 4S 收尾归档；原 `T4S-REL-01`、`T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01` 迁至 **Phase R**（重编号为 `TR-REL-01`、`TR-SEC-02`、`TR-BRAND-01`、`TR-VAL-01`），待新模块就绪后对 1.0 全部范围一次性执行审计与实机验收。
2. **三段并行节奏（活跃模块 ≤ 3，待审 PR ≤ 3）**：
   - **第一优先（关键路径）**：`T4S-GPU-01`（PR #216）定案 → `T6-RFC-01`（GPU 扩展 RFC）与 `T6-ADR-01`（D3D12 后端 ADR）→ `T6-GPU-01`（RHI 扩展）与 `T6-GPU-02`（D3D12 后端）；
   - **可并行主线**：Phase 5（专业控件与 Binary Viewer）属 UI/Extension 层，不依赖 3D，可与 Phase 6 GPU/3D 主线并行推进；
   - **紧随主线**：Phase 7 的 OpenGL ES 3.0 / 桌面 GL 3.3 后端在 `T6-RFC-01` 定案后立项开工；Android/iOS 平台层与 Windows ARM64 在 `T7-RFC-01` 定案后推进；
   - **统一收口**：Phase 5–7 各自达成独立 DoD 后进入 Phase R 发布 `v1.0.0`。
3. **1.0 之外的明确边界（留 Phase 8 / 独立项目）**：
   - 多语言绑定（C++/Rust/Zig/Python/Lua）、网页平台（WebGL 2 / WebGPU）与可视化设计器 **Lunivect Studio**（独立项目）仍在 1.0 之外。
4. **体积策略调整（2026-12-14 决定）**：
   - 取消原任务书 §25 的“≤ 3 MB”产品体积目标；`B-SIZE` 保留为按构建配置的回归上限（防止意外体积膨胀），有意新增功能/默认后端时在同一 PR 更新上限并注明原因；每个图形后端保持独立 CMake 编译开关。
5. **独立开发者分发与上架减负**：
   - 在 Phase R 新增 **`TR-DIST-01`（应用打包、上架指南与来源证明）**，提供带官方核验出处的四平台商店上架指南、可自测的跨平台打包工具，以及基于 GitHub Artifact Attestations 的 Lunivect 自身发布制品来源证明（不依赖付费代码签名证书）。

---

## 1. 通用规则

延续 Phase 1–4S 全部 1–22 条通用规则，并明确以下补充：

23. **新后端与新解析器准入硬门槛**：
    - 每个新图形后端（D3D12、OpenGL ES 3.0 / 桌面 GL 3.3）必须通过既有全部通用 `gpu.*`、Render2D Golden 与 Phase 6 新增 3D Golden（差异在阈值内），并明确写清托管 CI 与本机/真机覆盖边界（§5）；
    - 每个新增不可信输入解析器（`DockSpace` 布局序列化、`cgltf` glTF 2.0、OBJ、二进制视图/反汇编封装等）必须在合入时同步提供硬上限、边界检查、libFuzzer 目标与非空语料目录，纳入 `.github/workflows/ci.yml` 60 s 冒烟并在 Phase R 达成 G-07 长时 fuzz 标准；
    - 每个新增可选模块（`Render3D`、`Scene3D`、`Ext::*`）与图形后端（`LNV_GPU_D3D12`、`LNV_GPU_GLES3`）必须保持编译期开关，关闭时不得引入链接依赖（沿用零链接守卫 + 反证检查）。
24. **状态标注与诚实汇报**：沿用 `AGENTS.md` §6 的五类状态词（`not started` / `in progress` / `implemented (untested on X)` / `done (CI)` / `blocked (原因)`）；涉及外部商店/规范文档的每条规则必须附官方出处 URL 与核对日期，无法核实的显式标注“未核实”。
25. **不降低阶段 DoD**：Phase 5（0.5）、Phase 6（0.6）、Phase 7（0.7）与 Phase R（1.0）各自独立验收 DoD；硬件/真机缺口需负责人书面确认例外并记入 `DECISIONS.md`。

尺寸估计：S ≈ 1–3 天、M ≈ 1–2 周、L ≈ 2–4 周（仅用于排序）。

---

## 2. 先行文档清单（动工前必须通过的 RFC / ADR，按推荐顺序）

> **强制规则**：下表按依赖排好起草与审定顺序。每份文档只列出**必须决定的事**，不提前预设具体公共 API 签名；未转为 `Accepted` 前不得合入对应实现代码。

| 序号 | 任务 ID | 文档编号（拟） | 标题 | 必须决定的事 | 依赖 | 尺寸 | 状态 |
|---:|---|---|---|---|---|---|---|
| 0 | `T4S-GPU-01` | `docs/rendering/04-backend-fit-d3d12-gles3.md` | GPU API 后端适配审查（D3D12 / GLES 3.0） | 识别 `gpu.h` 1.0 冻结前对 D3D12 与 GLES 3.0 的全部阻塞项（B-01 至 B-07）及澄清/待实测项（B-08 至 B-10）；B-01 至 B-10 定案已写入 PR #216 评论 | — | S | `done (CI)`（PR #216） |
| 1 | `T6-RFC-01` | `RFC-0022` | GPU 扩展与 1.0 冻结前适配修订 | 以 `T4S-GPU-01`（B-01 至 B-10 定案）为输入：① 落地 B-01–B-09（`@thread any-thread` `lnv_gpu_device_format_features`、设备首选交换链格式与 `lnv_gpu_swapchain_format`、`*_COUNT` 移入内部头且暂不预留 GLES3 枚举、独立混合/槽位上限/`base_vertex` 能力位、内置着色器 UBO/采样器清单核对，以及 **B-07 方案 C**：`LnvGpuCaps` 改为以 `size` 字段开头并补齐 `features`、`max_uniform_block_size`、`max_uniform_blocks_per_stage`、`max_sampled_textures_per_stage`、`max_anisotropy`）；② 落地 **B-10**：先在 D3D11/Vulkan/Metal 实测 `SV_VertexID`/`SV_InstanceID` 非零偏移语义，再核对 DXC 1.9.2609 与 SPIRV-Cross 参数对齐并写入 `draw` 注释；③ 新增 3D 所需 RHI 能力：深度/模板格式与附件（含反向 Z 语义）、MSAA（采样数与 resolve 附件）、立方体贴图（`CUBE`/`CUBE_ARRAY`）、`2D_ARRAY` 渲染目标（供 CSM 阴影）、计算着色器/管线/dispatch、`STORAGE` 缓冲/纹理与 `INDIRECT` 绘制缓冲；④ 明确全部能力在 GLES 3.0 缺失时的能力位与错误返回；⑤ 明确测试计划与 `specs/abi-1.0.json` 更新方式 | `T4S-GPU-01`（定案） | M | `done (CI)`（PR #218，定为 Accepted） |
| 2 | `T6-ADR-01` | `ADR-0019` | D3D12 后端选型、D3D11/D3D12 选择规则与嵌入契约（R-13） | ① 明确 Windows 上 `LNV_GPU_BACKEND_AUTO` 与 D3D11/D3D12 选择规则（D3D11 默认用于 UI/嵌入，D3D12 用于 3D/计算或显式请求，及 WARP/特性级别回退）；② 决定显存分配采用 `D3D12 Memory Allocator`（MIT，回答 `14-dependencies.md` 全列）还是自研子分配器；③ 确定屏障基线（传统 `ResourceBarrier` vs 可选 Enhanced Barriers）、描述符堆（含 Sampler 2048 上限去重）与根签名推导策略；④ `tools/shaderc` 增加 DXC DXIL（SM 6.0+）输出方案；⑤ 制定 `gpu_d3d12.h` 嵌入宿主状态契约（R-13：命令列表交接、描述符堆共享切片 vs 宿主自恢复、外部纹理与 NV12/P010 平面状态交接） | `T4S-GPU-01`、`T6-RFC-01` | S | `done (CI)`（PR #219，定为 Accepted） |
| 3 | `T7-ADR-01` | `ADR-0020` | OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端 | ① 确定 GLES 3.0 与桌面 GL 3.3 共用实现的代码边界、加载器策略与不支持版本拒绝规则（macOS 禁用 GL）；② 确定 Android 上 Vulkan 不可靠驱动回退至 GLES 3.0 的选择/黑名单策略；③ 确定 `tools/shaderc` 经 SPIRV-Cross 生成 GLSL ES 300 / GLSL 330 core 的离线产物格式、合并图像采样器命名映射与默认帧缓冲/FBO 二态 Y 翻转策略；④ 逐项列出缺少的功能（计算、间接绘制、深度 `[0,1]`、部分格式/浮点渲染目标、独立混合、`base_vertex`、各向异性、时间戳）分别通过哪些能力位报告，严禁伪装支持；⑤ 制定 `gpu_gles3.h` 嵌入宿主 GL 状态保存/恢复契约 | `T4S-GPU-01`、`T6-RFC-01` | S | `not started` |
| 4 | `T5-RFC-01` | `RFC-0023` | Phase 5 专业控件公共 API、元数据与 UIA 富文本补齐 | ① 划分内置控件扩展与 `Lunivect::Ext::<Name>` 模块边界（`TextArea`、`ComboBox`、`Toast`、`TreeView`、`TableView`、`PropertyGrid`、`DockSpace`、`CodeEditor`、`HexView`、`DisassemblyView`、`MemoryView`、`GraphView`、`NodeEditor`、`Timeline`、`WaveformView`、`SpectrumView`）；② 定义树/表虚拟化模型（支持后台线程列排序）、大文件只读分块数据源（4 GB 内存映射）、图/节点数据模型及 `DockSpace` 布局序列化格式（含解析器尺寸上限与 fuzz 契约）；③ 明确 Phase 5 UIA 富文本补齐范围（关闭 `#156` 遗留 `Line`/`Paragraph`/`GetBoundingRectangles`/`RangeFromPoint`） | — | M | `done (CI)`（PR #221，定为 Accepted） |
| 5 | `T5-ADR-01` | `ADR-0021` | Binary Viewer 反汇编库依赖选型 | 评估 `Capstone`（BSD-3-Clause）等轻量反汇编库（回答 `14-dependencies.md` 全列），确认静态链接、严格隔离在 `apps/binary-viewer` 或独立扩展目标（不进入核心/UI 运行时）、x86-64/ARM64 目标裁剪与不可信二进制输入安全上限 | `T5-RFC-01` | S | `not started` |
| 6 | `T6-ADR-02` | `ADR-0022` | 3D 模型导入依赖选型（`cgltf` 与 OBJ） | 评估 `cgltf`（MIT，见 `04-modules.md` 与 `14-dependencies.md`）作为 glTF 2.0 解析器，回答 `14-dependencies.md` 全部列；明确导入器归属可选扩展 `Lunivect::Ext::GltfImport`（不强耦合进 `Render3D` 核心）；规定 OBJ 轻量解析器范围；制定节点数、顶点数、纹理尺寸、外部 URI 路径穿越拒载等安全硬上限与 `fuzz_gltf`/`fuzz_obj` 目标方案 | — | S | `not started` |
| 7 | `T6-RFC-02` | `RFC-0024` | Render3D、Scene3D 与 Viewport3D 公共 API | 定义 `Lunivect::Render3D`（网格、材质/PBR 金属度-粗糙度、相机、光源、IBL、CSM 阴影、骨骼蒙皮/变形目标、HDR 色调映射与后处理、3D 实例化/粒子、3D 自定义着色器）、`Lunivect::Scene3D`（句柄池节点树、层次变换、Animation 驱动骨骼/属性、glTF/OBJ 实例化）、`Lunivect::Ext::Viewport3D`（离屏 HDR 合成与 `direct` 模式、轨道/第一人称/平移缩放相机控制器）的公共 API、线程/生命周期模型与错误返回 | `T6-RFC-01`、`T6-ADR-02` | M | `not started` |
| 8 | `T7-RFC-01` | `RFC-0025` | 移动端平台层（Android / iOS）、手势与非 Windows 无障碍 API | 定义 Android（`GameActivity`、`GameTextInput` IME、多点触控与高级手势、安全区 insets、软键盘高度与输入类型提示、屏幕方向与触觉反馈、生命周期事件 `WILL_ENTER_BACKGROUND`/`SURFACE_DESTROYED`/`LOW_MEMORY`、`platform_android.h`、`AFontMatcher`/NDK ICU4C 断行、TalkBack 桥接）与 iOS（`UIKit` 宿主、`CAMetalLayer`、触控/手势、IME/软键盘、安全区、生命周期、`AVAudioSession`、`platform_ios.h`、`PrivacyInfo.xcprivacy`、VoiceOver 桥接）以及 macOS `NSAccessibility` 桥接契约、移动端弹出层覆盖模式与默认舒适密度策略 | — | M | `not started` |
| 9 | `T5-RFC-02` | `RFC-0026` | 桌面平台集成补齐与运行时检查器公共 API（`17-gaps.md` 归口） | 定义 `T5-PLAT-01` 与 `T5-DEV-01` 所需公共 API：① 多窗口管理元数据（位置读写、最小/最大尺寸、窗口图标、置顶、父子/模态所有权）；② 多格式剪贴板（通用 MIME 字节读写与图片便捷封装）；③ 对外 OS 级拖放（文本/文件与跨原生窗口载荷）；④ 可选系统托盘（封装 SDL3 `SDL_CreateTray`）；⑤ 系统偏好自动跟随（高对比度、强调色、减少动画）与系统 Locale/默认文字方向查询；⑥ 运行时 UI 检查器 / Debug Overlay（`Lunivect::Inspect`，可编译期裁剪零链接） | `T5-PLAN-02` | S | `done (CI)`（PR #308，Accepted；2026-12-20 §7 勘误补 4 角色） |
| 10 | `T5-RFC-03` | `RFC-0028` | 桌面工作台基础设施公共 API（对标 IDA / Qt 6） | 定义 1.0 桌面工作台 8 项横切设施的完整 C API、所有权/线程/错误码/上限/测试计划与分 PR 实现拆分：① `LnvCommandDesc` 尾扩展（含 `shortcut_second`、图标/勾选/单选组/分类）、枚举/监听与 `lnv_ui_icon_register`；② 声明式 `LnvMenuModel`、窗口内 `MenuBar` 与 macOS `LnvApp` 自动转 `NSMenu`；③ `ToolBar`（溢出/模式）与 `StatusBar`（分区/进度/按分区播报）；④ 每命令多键位、两段连按、AltGr/IME 抑制与 `fuzz_keymap_json`；⑤ 模糊匹配 + 引用计数取消令牌 `CommandPalette`；⑥ 文档级 `LnvUndoStack` 及与输入控件自带撤销的关系；⑦ 三层版本化原子写盘设置存储 `LnvSettings`（高版本只读/坏文件保留/多开合并/符号链接保留 + `fuzz_settings_json`）；⑧ `TabView`/`DockSpace` 脏标记、固定与 MRU `Ctrl+Tab`（不含动态插件与脚本语言，留 1.1） | `T5-RFC-02`、`T5-UI-06` | M | `done (CI)`（PR #321，Accepted） |
| 11 | `TR-ADR-01` | `ADR-0023` | 1.0 最终稳定范围扩展与应用打包工具定案 | ① 修订 `specs/1.0-stable-scope.md`，逐模块定案 Phase 5–7 新模块（及原 Phase 4 `experimental` 模块中拟转正项）的 1.0 `@stability` 分级；② 定案应用打包工具 `tools/pack/`（或 `lunivect pack`）五平台打包输出形态与自动合规律（`THIRD_PARTY_NOTICES.txt` + LGPL 静态链接拦截）；③ 定案 Lunivect 自身发布制品使用 GitHub Artifact Attestations | Phase 5–7 核心设计定型 | S | `not started` |

---

## 3. 执行顺序、依赖图与批次建议

```
【关键路径 A：GPU 扩展 + D3D12 + 3D（Phase 6）】
T4S-GPU-01 (#216) ──> T6-RFC-01 (RFC-0022) ──┬──> T6-ADR-01 (D3D12) ──> T6-DEP-01 (cgltf/D3D12MA)
                                             │                                    │
                                             ├──> T6-GPU-01 (RHI+3后端扩展) ──┬──> T6-GPU-02 (D3D12后端) ──┐
                                             │                               │                             ├──> T6-R3D-01 ──> T6-R3D-02 ──┐
                                             │                               └──> T6-ADR-02 + T6-RFC-02 ───┴──> T6-S3D-01 ────────────────┴──> T6-VAL-01
                                             │
【关键路径 B：GLES 3.0 + 移动端 + 非 Windows 无障碍 + 触控手势 + Win ARM64（Phase 7）】
                                             └──> T7-ADR-01 (GLES3/GL3.3) ──> T7-GPU-01 (GLES3/GL3.3后端) ──┐
T7-RFC-01 (移动/手势/无障碍 RFC) ──┬──> T7-TOUCH-01 (多点触控手势与惯性滚动) ──────────────────────────────────┼──┐
                                  ├──> T7-AND-01 (Android完整适配 + Prefab AAR) ──────────────────────────────┼──┼──> T7-A11Y-01 (macOS/iOS/Android 无障碍桥)
                                  ├──> T7-IOS-01 (iOS完整适配 + XCFramework/SPM + PrivacyInfo) ───────────────┼──┤
                                  └──> T7-WIN-01 (Windows ARM64) ─────────────────────────────────────────────┴──┴──> T7-COMPAT-01 (低端设备兼容 + soak)

【并行路径 C：安全扫描与静态分析 + 桌面平台/检查器 + 专业控件与 Binary Viewer（Phase 5）】
T5-PLAN-01 ──┬──> T5-PLAN-02 (17-gaps.md 查漏归口) ──> T5-RFC-02 (RFC-0026) ──┬──> T5-PLAT-01 (多窗口/MIME剪贴板/对外拖放/系统偏好)
             │                                                                └──> T5-DEV-01 (运行时 Debug Overlay / Inspect)
             ├──> T5-SEC-01 (CodeQL + Scorecard) ──> T5-SEC-02 (OSV + clang-tidy + MSVC /analyze + .clang-format + DCO)
             ├──> T5-QA-01 (Gemini 分批缺陷核实与修复)
             └──> T5-RFC-01 ──┬──> T5-UI-05 (TextArea/ComboBox/Toast/SpinBox/只读RichText + 右键菜单 + UIA富文本) ──┐
                              ├──> T5-UI-06 (TreeView/TableView/PropertyGrid) ──────────────────────────────────────┼──> T5-UI-07 (DockSpace) ──┐
                              ├──> T5-EXT-01 (CodeEditor/Terminal/Timeline/音视) ───────────────────────────────────┤                           ├──> T5-VAL-01 (Binary Viewer)
                              └──> T5-ADR-01 (反汇编依赖) ──> T5-EXT-02 (Hex/Disasm/Graph/Node) ────────────────────┘

【统一发布阶段（Phase R，等待 Phase 5–7 全部达成 DoD）】
Phase 5 + 6 + 7 ──> TR-ADR-01 ──┬──> TR-ABI-01 (全量冻结/ABI/多平台SDK) ──> TR-DOC-01 (全量文档) ──┐
                                ├──> TR-SEC-01 (全目标 G-07 长时Fuzz) ────> TR-SEC-02 (免费安全闭环) ┼──> TR-REL-01 (1.0 RC与正式发布)
                                ├──> TR-BRAND-01 (品牌资产/app-id/新依赖声明) ───────────────────────┤
                                ├──> TR-DIST-01 (上架指南/打包工具/Attestations) ──────────────────┤
                                └──> TR-VAL-01 (负责人全量实机/硬件验收) ──────────────────────────┘
```

建议批次（严格遵守：活跃模块 ≤ 3，待审 PR ≤ 3）：

| 批次 | Neon（主要执行） | Claude（架构与审查） | 负责人 |
|---|---|---|---|
| 0（任务书、安全扫描与 GPU/控件先行规范） | `T5-PLAN-01`（本任务书）；起草 `T6-RFC-01`（RFC-0022）、`T6-ADR-01`、`T5-RFC-01`；接入 **`T5-SEC-01`（CodeQL + OpenSSF Scorecard）**；同步归档 G-07 第二轮 5 目标 fuzz 结果 | 审定 `#216`、本任务书、`RFC-0022`、`ADR-0019`、`RFC-0023`；手动合并 `T5-SEC-01` 工作流 PR | 规划 §5.3 B 必选真机（M1-Low 低端 Android 二手机）及云真机备选 |
| 1（GPU 扩展 + D3D12 + Phase 5 基础） | `T6-GPU-01`（RHI 扩展 + 既有三后端）、`T6-ADR-02` + `T6-DEP-01`、`T5-UI-05`（TextArea/ComboBox/Toast + UIA 富文本）、`T7-ADR-01`（GLES3 ADR）；如 `T5-SEC-01` 在批次 0 未合则在本批收尾并按 KI 清理告警 | 审查；核对 ABI 基线增量更新、`ADR-0020`、`ADR-0022` | 推进低端 Android 真机筹备（及可选 R2 借测） |
| 2（D3D12 + GLES 3.0 + Phase 5 虚拟化/Dock） | `T6-GPU-02`（D3D12 后端）、`T7-GPU-01`（GLES 3.0 / GL 3.3 后端）、`T5-UI-06` + `T5-UI-07`（TreeView/TableView/PropertyGrid/DockSpace）、`T6-RFC-02`（Render3D/Scene3D RFC） | 审查；核对 D3D12/GLES3 Golden 与 R-13 嵌入契约、审定 `RFC-0024` | 核对 Windows 硬件上 D3D12 与 D3D11/Vulkan Golden |
| 3（Render3D + Phase 5 扩展控件 + 移动端 RFC） | `T6-R3D-01`（3D 核心 + PBR + 阴影）、`T5-ADR-01` + `T5-EXT-01` + `T5-EXT-02`、`T7-RFC-01`（移动端平台 RFC） | 审查；审定 `ADR-0021`、`RFC-0025` | 选定反向域名 `app-id`（用于 `TR-BRAND-01`） |
| 4（Render3D 进阶 + Scene3D + Binary Viewer + 移动端） | `T6-R3D-02` + `T6-S3D-01`、`T5-VAL-01`（Binary Viewer）、`T7-AND-01`（Android 完整适配） | 审查；核对 `fuzz_gltf`/`fuzz_obj`、Binary Viewer 大文件指标 | 体验验收 Binary Viewer；协助 Android 真机联调 |
| 5（Model Viewer + iOS + Win ARM64 + 低端兼容） | `T6-VAL-01`（Viewport3D + Model Viewer + 3D 基准）、`T7-IOS-01`（iOS 适配）、`T7-WIN-01`（Win ARM64）、`T7-COMPAT-01`（低端设备兼容矩阵） | 审查；核对 3D 预算实测校准（修订 `01-budget.md` §5 草案数字） | 配合完成低端 Android/桌面/Model Viewer 实机测试 |
| 6（Phase R：1.0 冻结、安全闭环、上架打包与发布） | `TR-ADR-01` → `TR-ABI-01`、`TR-DOC-01`、`TR-SEC-01`、`TR-SEC-02`、`TR-DIST-01`、`TR-BRAND-01` → `TR-REL-01` | 终审 1.0 全量 ABI、免费安全闭环、上架指南出处核验与发布门槛 | 确认 `SECURITY.md` 漏洞报告渠道与新依赖声明；执行 `TR-VAL-01` 全量实机验收（或签硬件例外）；最终签字发布 `v1.0.0` |

---

## 4. 任务清单

### 4.1 Phase 5：专业控件、UIA 富文本补齐与 Binary Viewer（目标版本 `0.5`）

#### T5-PLAN-01 起草并审定 Phase 5–7 与 Phase R 任务书
- **范围**：`docs/tasks/phase5-7-taskbook.md`、`docs/performance/01-budget.md`、`TASKS.md`、`PROJECT_STATUS.md`、`docs/handoff/2026-12-14-T5-PLAN-01.md`
- **依赖**：`PR #215`（`DECISIONS.md`、`ROADMAP.md` 范围扩大定案）
- **动工前必须通过的 RFC/ADR**：`PR #215`（`DECISIONS.md` 2026-12-14 决定）
- **交付**：本任务书、`01-budget.md` 3D 性能预算草案、同步更新的 `TASKS.md` 与 `PROJECT_STATUS.md`。
- **DoD**：经 Claude 审查通过并合并至 `main`，`check_repo.py` 全绿。
- **测试要求**：自动化（CI）：`tools/checks/check_repo.py`（UTF-8/LF/链接检查）全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：S · **状态**：`done (CI)`（PR #217）

#### T5-PLAN-02 纳入 `17-gaps.md` 全部 27 项查漏条目并逐项归口
- **范围**：`docs/tasks/phase5-7-taskbook.md`、`TASKS.md`、`docs/handoff/2026-12-14-T5-PLAN-02.md`
- **依赖**：`T5-PLAN-01`
- **动工前必须通过的 RFC/ADR**：无（纯规划文档修订）
- **交付**：逐条核对 `17-gaps.md`（27 项）与扩大后 1.0 任务书的差异，给出明确归口表（§8），并在 Phase 5 / Phase 7 / Phase R 中补入 1.0 必做缺口任务（`T5-SEC-02`、`T5-RFC-02`、`T5-PLAT-01`、`T5-DEV-01`、`T7-TOUCH-01`、`T7-A11Y-01`）及既有任务补充交付项（Prefab AAR、`XCFramework`/SPM、`pkg-config`、iOS `PrivacyInfo.xcprivacy`、`CONTRIBUTING.md` DCO、`.clang-format`、`SUPPORT.md`、`tests/soak/`），对延后 1.x 条目逐一写明理由。
- **DoD**：27 项逐条落地可查，`check_repo.py` 全绿，经 Claude 审查合并。
- **测试要求**：自动化（CI）：`tools/checks/check_repo.py` 全绿。
- **需负责人亲自做的部分**：无（`CONTRIBUTING.md` DCO 措辞与 `SUPPORT.md` 维护周期在对应实现 PR 中请负责人确认）。
- **尺寸**：S · **状态**：`in progress`（Neon, 2026-12-14）

#### T5-QA-01 Gemini 按模块缺陷审查逐批核实与修复
- **范围**：按批次覆盖工具脚本（`tools/`）、核心与平台（`src/core/`、`src/platform/`）、渲染/文本（`src/gpu/`、`src/render2d/`、`src/text/`）、UI/Layout/Audio/Media/Game2D（`src/ui/`、`src/layout/`、`src/audio/`、`src/media/`、`src/game2d/`）、`KNOWN_ISSUES.md`、`docs/security/2026-12-14-gemini-review-triage.md`
- **依赖**：`T5-PLAN-01`
- **动工前必须通过的 RFC/ADR**：无（每批仅修复实现缺陷；如涉及公共 API 变更则先立 RFC）
- **交付**：按批次对 Gemini 分模块审查报告逐条核实（真问题 / 误报 / 已有保护），所有确认问题先写失败回归测试再修复，中/高危项登记 `KNOWN_ISSUES.md` 并归档逐条核实表至 `docs/security/2026-12-14-gemini-review-triage.md`（批次 A：`15-tools.md` 全部 18 项，PR `#224`）。
- **DoD**：全部批次核实完毕、全部确认中高危问题修复并带回归单测过 CI。
- **测试要求**：每项修复均配先复现后验证的单元/集成回归测试，全平台 CI + ASan/UBSan/TSan 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`in progress`（Neon, 2026-12-14；批次 A PR #224 待审查）

#### T5-SEC-01 早期接入 GitHub CodeQL 与 OpenSSF Scorecard（批次 0–1）
- **范围**：`.github/workflows/codeql.yml`（新增）、`.github/workflows/scorecard.yml`（新增）、`KNOWN_ISSUES.md`、`docs/security/`
- **依赖**：`T5-PLAN-01`（依据 `DECISIONS.md` 2026-12-14 安全审查决定，不拖到 Phase R）
- **动工前必须通过的 RFC/ADR**：无（`DECISIONS.md` 2026-12-14 已定案）
- **交付**：在公开仓库启用免费的 **GitHub CodeQL**（C/C++ 与 Python 代码安全扫描，覆盖 PR 与定时扫描）与 **OpenSSF Scorecard**（供应链与仓库安全评估，最小权限只读配置）；首轮扫描产生的高/中危告警全部登记为 `KI-*` 并逐项修复或写明误报依据（工作流文件 PR 经 CI 全绿后由 Claude 手动合并）。
- **DoD**：CodeQL 与 OpenSSF Scorecard 两个工作流在默认分支稳定绿灯运行并输出 SARIF/评估结果；首轮发现的真实高危告警全部建单或修复。
- **测试要求**：自动化（CI）：两个工作流在 PR 与定时触发下均绿灯通过；每项由扫描发现并修复的真实缺陷均配先复现后验证的单元测试。
- **需负责人亲自做的部分**：无（仅当需要开启仓库级别 GitHub Code Scanning / Security Advisories 设置时由负责人点选开启）。
- **尺寸**：S · **状态**：`in progress`（PR #220 审查通过，待 CI 合并）

#### T5-SEC-02 静态分析（`clang-tidy` / MSVC `/analyze`）、OSV 依赖漏洞扫描、`.clang-format` 与 `CONTRIBUTING.md` DCO（`17-gaps.md` #19/#26/#27）
- **范围**：`.github/workflows/ci.yml`（或独立 `.github/workflows/static-analysis.yml` 与 `.github/workflows/osv.yml`）、`.clang-tidy`（新增）、`.clang-format`（新增）、`CONTRIBUTING.md`、`KNOWN_ISSUES.md`、`docs/security/`
- **依赖**：`T5-SEC-01`、`T5-PLAN-02`
- **动工前必须通过的 RFC/ADR**：无（落实 `docs/security/01-threat-model.md:70-73` 与 `CONTRIBUTING.md:36`）
- **交付**：
  1. **OSV 依赖漏洞扫描**：接入官方 `google/osv-scanner-action`（固定完整 SHA、最小只读权限），基于 `third_party/MANIFEST.json` / SPDX SBOM 执行 PR 与夜间定时漏洞扫描；
  2. **`clang-tidy` 与 `.clang-format`**：新增根目录 `.clang-tidy`（覆盖安全/未定义行为/内存/并发核心检查组）与 `.clang-format`（与 `CONTRIBUTING.md` 既有 C17 风格一致，不批量重排旧代码），在 Linux CI 接入 `clang-tidy` 增量/核心目标检查；
  3. **MSVC `/analyze`**：在 Windows CI 新增独立静态分析作业启用 `/analyze`，首轮真实高危告警全部登记 `KI-*` 并逐项修复或注明误报依据；
  4. **`CONTRIBUTING.md` 贡献者许可条款（DCO）**：补充 Developer Certificate of Origin（`Signed-off-by`）及“向本仓库提交贡献即同意按 MIT 许可授权”条款（措辞提交负责人确认）。
- **DoD**：OSV-Scanner、`clang-tidy`、MSVC `/analyze` 均在 CI 稳定绿灯，首轮真实高危告警全部建单或修复，`.clang-format` 与 `CONTRIBUTING.md` DCO 入库。
- **测试要求**：自动化（CI）：全部扫描/静态分析工作流绿灯，修复的真实缺陷均配回归测试；工作流 PR 经 CI 全绿后由 Claude 手动合并。
- **需负责人亲自做的部分**：确认 `CONTRIBUTING.md` 中的 DCO / MIT 入站授权条款措辞。
- **尺寸**：S · **状态**：`not started`

#### T5-RFC-02 桌面平台集成补齐与运行时检查器公共 API（`RFC-0026`，`17-gaps.md` #5/#6/#7/#8/#12/#14/#17）
- **范围**：`docs/rfc/0026-...md`、`DECISIONS.md`
- **依赖**：`T5-PLAN-02`
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `RFC-0026`）
- **交付**：详见 §2 第 9 项，审定多窗口管理元数据、多格式剪贴板（MIME/图片）、对外系统拖放、可选系统托盘、系统偏好自动跟随（高对比度/强调色/减少动画）、系统 Locale/默认方向查询，以及运行时检查器 `Lunivect::Inspect`（含 `LNV_ENABLE_INSPECT` 裁剪边界）的公共 API 与 `@stability` 分级。
- **DoD**：`RFC-0026` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无（OQ-1=B 负责人拍板，OQ-2/3/4=A 由 GPT/Codex 审定）。
- **尺寸**：S · **状态**：`done (CI)`（PR #308，`RFC-0026` Accepted）

#### T5-RFC-03 桌面工作台基础设施公共 API（`RFC-0028`）
- **范围**：`docs/rfc/0028-desktop-workbench-infrastructure.md`、`docs/rfc/0026-desktop-integration-and-inspect.md`（§7 4 角色勘误）、`DECISIONS.md`、`TASKS.md`、`docs/tasks/phase5-7-taskbook.md`
- **依赖**：`T5-RFC-02`、`T5-UI-06`
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `RFC-0028` Draft 并落地 Claude 定案的 `RFC-0026` §7 勘误）
- **交付**：详见 §2 第 10 项与 `docs/rfc/0028-desktop-workbench-infrastructure.md`（覆盖命令源扩展、`LnvMenuModel`/`MenuBar`/macOS 自动桥接、`ToolBar`/`StatusBar`、两段连按键位与 `fuzz_keymap_json`、`CommandPalette` 模糊匹配与异步 `epoch`、`LnvUndoStack` 与输入控件撤销关系、`LnvSettings` 三层原子写盘/坏文件保留与 `fuzz_settings_json`、`TabView`/`DockSpace` 脏/固定/MRU `Ctrl+Tab`，不含动态插件与脚本语言），配套 6 块按 PR 拆分实现计划与 4 项开放问题。
- **DoD**：`RFC-0028` 经架构审定转 `Accepted` 并记入 `DECISIONS.md`，`check_repo.py` 全绿。
- **测试要求**：文档检查 `check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`done (CI)`（PR #321，2026-12-20 Claude 审定为 Accepted）

#### T5-PLAT-01 桌面平台集成补齐（多窗口元数据、macOS 全局 `NSMenu`、多格式剪贴板、对外拖放、托盘、系统偏好与 Locale）
- **范围**：`include/lunivect/platform.h`、`src/platform/`、`src/app/`、`tests/platform/`、`tests/app/`、`docs/status/feature-matrix.md`、`docs/known-issues/`
- **依赖**：`T5-RFC-02`
- **动工前必须通过的 RFC/ADR**：`RFC-0026`
- **交付**：
  1. **多窗口管理元数据与 macOS 原生全局菜单栏（`17-gaps.md` #8，依 2026-12-19 负责人决定纳入 1.0）**：实现窗口位置读写（`get/set_position`）、最小/最大尺寸约束（`set_min_size`/`set_max_size`）、窗口图标（`set_icon`）、置顶（always-on-top）、父子/模态所有权（`LnvPlatformWindowDesc` 尾部向后兼容追加 `parent` 与最小/最大尺寸）与混合 DPI 虚拟桌面坐标换算；实现 macOS 原生全局 `NSMenu` 声明式桥接（`lnv_platform_set_app_menu` / `set_item_state` / `app_menu_epoch`、`LNV_EVENT_APP_MENU_ACTIVATED`，非 macOS 诚实降级 `LNV_ERR_UNSUPPORTED`）；多窗口独立渲染线程（`KI-026`）留 1.x；
  2. **多格式剪贴板（`17-gaps.md` #5）**：基于 SDL3 `SDL_SetClipboardData`/`SDL_GetClipboardData` 提供通用 MIME 字节读写与完整 BMP（`image/bmp`）RGBA8 便捷封装（配 `fuzz_clipboard_bmp`，不新增 `platform -> image` 边），并对外部不可信剪贴板数据设尺寸上限与边界检查；
  3. **对外 OS 级拖放（`17-gaps.md` #6）**：实现从应用发起系统级文本/文件/自定义 MIME 拖放（与 `T5-UI-07` `DockSpace` 进程内跨窗拖放严划界），按 `RFC-0026` §4 保证异步读取锁内复制与 `window_id = 0` 完成事件；
  4. **可选系统托盘（`17-gaps.md` #7）**：按 `RFC-0026` 封装 SDL3 `SDL_CreateTray` 提供托盘图标与声明式原子菜单；系统原生通知明确延后 1.x；
  5. **系统偏好跟随与 Locale（`17-gaps.md` #12/#14/#16）**：实现 OS 高对比度、系统强调色、减少动画、系统 BCP-47 Locale 与默认文字方向（LTR/RTL，对齐 `text.h` 0/1/2 及脚本子标签优先）查询与变更事件，并在 `App` 中自动联动 `LNV_BUILTIN_THEME_HIGH_CONTRAST` 与 `lnv_anim_driver_set_reduced_motion`。
- **DoD**：三桌面 CI 上全部新增平台能力（含无头/模拟测试后端与真实 Win32/Linux/macOS Cocoa `NSMenu` 路径）单测与 ASan/UBSan/TSan 全绿，ABI 门禁增量通过；macOS CI 自动化测试与真机交互验收状态分开如实标注。
- **测试要求**：`tests/platform/` 与 `tests/app/` 覆盖窗口位置/约束/父子模态/混合 DPI/跨窗 IME、macOS 原生全局菜单栏（跨平台 `host` + macOS CI Cocoa `NSMenu` 探针，含切换/重复快捷键/0 窗口/窗口销毁/单次分派）、多格式 MIME 剪贴板往返与 `fuzz_clipboard_bmp`、对外拖放并发与取消竞态、高对比度/减少动画联动与脚本优先 Locale→RTL 推导。
- **需负责人亲自做的部分**：跨显示器拖拽浮动窗口、系统托盘、多格式剪贴板外部互通与 macOS 真机全局菜单栏交互体验验收（并入 `TR-VAL-01`；若无 Mac 真机则按 §5.3 B 诚实标注“仅通过 macOS CI 自动化验证，未在 macOS 真机交互验收”）。
- **尺寸**：M · **状态**：`not started`

#### T5-DEV-01 运行时 UI 检查器与调试叠加层（`Lunivect::Inspect`，`17-gaps.md` #17）
- **范围**：`include/lunivect/inspect.h`（新增）、`src/inspect/`（新增）、`src/app/`、`tests/inspect/`、`apps/gallery/`、`CMakeLists.txt`、`tools/checks/modules.json`、`docs/status/feature-matrix.md`
- **依赖**：`T5-RFC-02`
- **动工前必须通过的 RFC/ADR**：`RFC-0026`
- **交付**：实现可选调试模块 `Lunivect::Inspect`（`LNV_ENABLE_INSPECT` 编译开关，默认开发期可启用，关闭时零链接、零体积与零运行时开销）：① 实时布局盒/外边距/内边距/裁剪区/脏区与焦点链高亮叠加层；② 实时 FPS / 帧时间分布 / 活跃节点数 / 内存计数器叠加层；③ 控件树与已计算样式属性只读快照导出（JSON，同时支撑 `docs/ai/01-ai-native.md` 自动验收闭环）；④ Gallery 接入一键开关快捷键演示。完整 `lunivect new/doctor` 统一 CLI 留待 1.x。
- **DoD**：`LNV_ENABLE_INSPECT=ON` 下检查器快照、高亮叠加层与三后端 Golden 通过；`LNV_ENABLE_INSPECT=OFF` 零链接守卫正反证通过；开启检查器不篡改业务布局结果。
- **测试要求**：`tests/inspect/` 单元测试（快照 JSON 结构、脏区/布局盒几何、不修改 UI 状态）、零链接正反证测试、ASan/UBSan 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### T5-RFC-01 专业控件与 UIA 富文本补齐公共 API（`RFC-0023`）
- **范围**：`docs/rfc/0023-...md`、`DECISIONS.md`
- **依赖**：`T5-PLAN-01`
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `RFC-0023`）
- **交付**：审定 §2 第 4 项所列全部专业控件的模块划分、模型接口、布局序列化契约与 UIA 富文本补齐范围。
- **DoD**：`RFC-0023` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：文档检查 `check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`done (CI)`（PR #221，定为 Accepted；状态行随 `T5-UI-05` 首个提交更新）

#### T5-ADR-01 Binary Viewer 反汇编库依赖选型（`ADR-0021`）
- **范围**：`docs/adr/0021-...md`、`docs/architecture/14-dependencies.md`、`DECISIONS.md`
- **依赖**：`T5-RFC-01`
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `ADR-0021`）
- **交付**：反汇编库（如 Capstone）的许可证、静态裁剪、模块隔离与不可信解码安全上限评估。
- **DoD**：`ADR-0021` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：文档检查 `check_repo.py` 全绿；下载与许可原文核对 SHA-256。
- **需负责人亲自做的部分**：仅当拟引入依赖涉及非标准许可或需 > 4 GB 下载时（常规 BSD/MIT 依赖按 `AGENTS.md` §3 第 7 条直接核验）。
- **尺寸**：S · **状态**：`not started`

#### T5-UI-05 多行编辑、下拉框、轻提示与 UIA 富文本补齐
- **范围**：`include/lunivect/ui.h`、`include/lunivect/ui_widgets.h`、`metadata/widgets/`、`src/ui/`、`src/app/a11y_win32.c`、`tests/ui/`、`tests/app/`、`tests/fuzz/`、`apps/gallery/`、`docs/status/feature-matrix.md`
- **依赖**：`T5-RFC-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`
- **交付**：实现 `TextArea`（多行编辑、软换行、选区、撤销/重做、IME 组合与大文本虚拟行）、`ComboBox`（键盘筛选与弹出列表）、`Toast`（定时自动消失与无障碍 live region）；同步补齐 `17-gaps.md` 归入本任务的常规表单与编辑缺口：① `TextField` / `TextArea` 内置右键上下文菜单（剪切/复制/粘贴/全选，#13）；② 数值微调框 `SpinBox` 与只读 `RichText`（内联多样式 span + 可点击超链接，#1/#2，所需公共签名以 `RFC-0023` 增量修订先过审）；③ 内置 UI 字符串覆写表（消除右键菜单/对话框/无障碍默认英文硬编码，#14）；④ 全控件（含 `TextField`/`TabView`/`SplitView`/方向图标）RTL 镜像 Golden 回归（#16）；补齐 `src/app/a11y_win32.c` 中 `#156` 遗留的 UIA `ITextRangeProvider` 富文本能力（`Line`/`Paragraph` 单位、`GetBoundingRectangles`、`RangeFromPoint`）；接入 `metagen` 元数据与 Gallery 演示页。
- **DoD**：三控件功能、状态样式、UIA 客户端自动化与多后端 Golden 全绿；`TextArea` 编辑状态机配 libFuzzer 目标并通过 60 s CI 冒烟。
- **测试要求**：单元 + 键盘/IME 注入测试 + Windows CI `IUIAutomation` 客户端测试（覆盖 `Line`/`Paragraph`/`GetBoundingRectangles`/`RangeFromPoint`）+ 三后端 Golden + `fuzz_text_area`（纳入 `ci.yml`）+ ASan/UBSan。
- **需负责人亲自做的部分**：真机中/日/韩 IME 多行输入与 Narrator/NVDA 听读验证（并入 `TR-VAL-01`）。
- **尺寸**：M · **状态**：`not started`

#### T5-UI-06 虚拟化数据控件（`TreeView`、`TableView`、`PropertyGrid`）
- **范围**：`include/lunivect/ui.h`、`include/lunivect/ui_widgets.h`、`metadata/widgets/`、`src/ui/`、`tests/ui/`、`benchmarks/`、`apps/gallery/`、`docs/status/feature-matrix.md`
- **依赖**：`T5-UI-05`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`
- **交付**：实现 `TreeView`（扁平化可见行虚拟化、展开/折叠、键盘方向导航与多选）、`TableView`（百万行虚拟化、列宽调整/排序/固定表头、**列排序在工作线程执行不阻塞 UI**）、`PropertyGrid`（基于元数据/属性描述符自动生成编辑器行，支持分组与搜索过滤）；接入 `metagen` 与 Gallery。
- **DoD**：100 万行 `TableView` 滚动稳态零增长且后台排序期间 UI 帧不阻塞；`TreeView` 10 万节点展开/折叠无卡顿；全部控件具备无障碍语义与跨后端 Golden。
- **测试要求**：百万行虚拟化与内存零增长单测、并发后台排序 TSan 测试、键盘导航与 UIA 语义单测、三后端 Golden。
- **需负责人亲自做的部分**：Gallery 交互体验（并入 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T5-UI-07 工作区停靠系统（`DockSpace`）
- **范围**：`include/lunivect/ui.h`、`include/lunivect/ui_widgets.h`、`metadata/widgets/`、`src/ui/`、`src/app/`、`tests/ui/`、`tests/fuzz/`、`apps/gallery/`
- **依赖**：`T5-UI-06`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`
- **交付**：实现完整 `DockSpace`（停靠引导、标签组拆分/合并、拖拽分离为浮动窗口、拖回合并、最小尺寸与比例保持、布局 JSON/二进制序列化与反序列化，严格边界检查）；在 `App` 侧接入多窗口拖拽协调。
- **DoD**：多面板拆分/合组/浮动/序列化往返全部通过；布局反序列化器配有硬上限与 `fuzz_dock_layout` 目标并通过 CI 冒烟。
- **测试要求**：单元 + 指针拖拽状态机测试 + 序列化往返与畸形输入测试 + `fuzz_dock_layout`（纳入 `ci.yml`）+ 三后端 Golden。
- **需负责人亲自做的部分**：跨显示器拖拽浮动窗口真机交互体验（并入 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`in progress (Neon, 2026-12-19；Step 1 PR #307、Step 2 PR #309 已合入；Step 3 Part 1 单 LnvUi 多视口基础 PR 进行中)`

#### T5-UI-08 默认主题与专业控件视觉升级
- **范围**：`metadata/themes/`、`src/ui/generated/builtin_themes.c`、`src/ui/widgets/`、`tests/golden/`、`tests/ui/`、`apps/gallery/`、`docs/known-issues/KI-400.md`
- **依赖**：`T5-UI-06`（可在等待 `RFC-0023 Rev4` 审定期间启动）
- **动工前必须通过的 RFC/ADR**：无（严格限定为内部主题、布局细节与矢量绘制升级，不新增/破坏任何公共 API 或 ABI，不引入 Web 技术）
- **交付**（分三批 PR 推进）：
  - **Part 1（矢量图标统一与 `KI-400`）**：修复 `TableView`、`PropertyGrid` 的 chevron 名称不匹配（`KI-400`）与 `color.surfaceAlt` 令牌误查；为 `TreeView` 补内置矢量展开/折叠箭头与点击热区、`SpinBox` 补内置上下步进矢量箭头，将 `ComboBox` / `Menu` 手画折线统一至 `lnv_w_draw_icon_`，并清理 `tests/golden/golden_ui.c` 中 `TreeView` 示例的 ASCII 文本占位；先补 Light/Dark × LTR/RTL 像素方向回归。
  - **Part 2（Dark/Light 现代桌面 IDE 主题体系）**：重新打磨默认 Dark/Light 主题的表面层级阶梯、强调色、边框与高光描边、圆角、字体层级、留白间距、选中/悬停/禁用态与键盘焦点环，兼顾高对比度与 WCAG 对比度。
  - **Part 3（专业控件细节打磨与 Gallery 展示）**：逐个打磨 `TreeView`、`TableView`、`PropertyGrid`、`SpinBox`、`TextArea`、`ComboBox`、`Toast`、`TabView`、`SplitView` 与 `Menu`，兼顾高信息密度、RTL、高对比度与无障碍，并在 `apps/gallery/` 提供实际展示页与修改前后对照图。
- **DoD**：Part 1–3 全部合并，Gallery 实际展示页齐备，覆盖 100% / 125% / 150% / 200% DPI、Dark/Light 与 D3D11 / D3D12 / Vulkan / Metal 四后端 Golden，每张 Golden 差异逐张人工复核，禁止批量盲目接受基线，ABI 门禁零变更通过。
- **测试要求**：像素方向回归（Light/Dark × LTR/RTL）、`lnv_ui_tests`、四后端多 DPI + Dark/Light Golden（Metal 基线取自 macOS CI 制品）、ASan/UBSan 全绿。
- **需负责人亲自做的部分**：Gallery 视觉与审美体验最终确认（并入 `TR-VAL-01`）。
- **尺寸**：M · **状态**：`in progress (Neon, 2026-12-20；Part 1 PR #306、Part 2 PR #310 已合入；Part 3 专业控件视觉打磨与 Gallery Pro Widgets 展示页待审，Metal 基线待 macOS CI 产出)`

#### T5-EXT-01 专业工具扩展控件第一批（`CodeEditor`、`TerminalView`、`Timeline`、`WaveformView`、`SpectrumView`）
- **范围**：`include/lunivect/ext/`（或按 `RFC-0023` 路径）、`src/ext/`、`metadata/widgets/`、`tests/ext/`、`apps/gallery/`、`CMakeLists.txt`
- **依赖**：`T5-UI-05`、`T5-UI-06`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`
- **交付**：以可选扩展库 `Lunivect::Ext::*` 交付 `CodeEditor`（行号、语法高亮接口、代码折叠、10 万行虚拟化编辑）、`TerminalView`（VT/ANSI 子集屏幕缓冲渲染与选区复制，输入解析器配 fuzz）、`Timeline`（多轨道关键帧/区间缩放拖拽控件，可对接 `Animation` 时间线）、`WaveformView` 与 `SpectrumView`（将 `player-demo` 中的波形/频谱渲染沉淀为可复用扩展控件）；配置 `LNV_ENABLE_EXT=OFF` 零链接守卫。
- **DoD**：五项扩展控件独立编译、零反向污染核心库、元数据与 Gallery 演示页齐备、`TerminalView` 转义序列解析器配 fuzz 目标。
- **测试要求**：各控件单元与性能单测、`fuzz_terminal_vt`（纳入 `ci.yml`）、零链接正反证测试、三后端 Golden。
- **需负责人亲自做的部分**：Gallery 体验（并入 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T5-EXT-02 逆向与图视图扩展控件（`HexView`、`MemoryView`、`DisassemblyView`、`GraphView`、`NodeEditor`）
- **范围**：`include/lunivect/ext/`、`src/ext/`、`third_party/`（按 `ADR-0021` 入库反汇编库）、`metadata/widgets/`、`tests/ext/`、`apps/gallery/`、`CMakeLists.txt`
- **依赖**：`T5-ADR-01`、`T5-UI-06`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`、`ADR-0021`
- **交付**：实现 `HexView`（支持 64 位偏移与 4 GB 只读内存映射数据源、按页虚拟化、任意跳转 ≤ 16 ms、十六进制+ASCII 双栏同步选区）、`MemoryView`（结构化内存列与差异高亮）、`DisassemblyView`（虚拟化指令行、语法高亮、交叉引用跳转，底层解码解耦自反汇编库）、`GraphView`（有向基本块控制流图、正交/贝塞尔边路由、视口裁剪与 LOD，1000 基本块 60 Hz 流畅平移缩放）、`NodeEditor`（可拖拽连线节点图）；按 `ADR-0021` 入库反汇编依赖并更新 `MANIFEST.json` / `THIRD_PARTY_NOTICES.txt`。
- **DoD**：全部五项控件功能与虚拟化指标达标；4 GB 稀疏/映射文件跳转延迟与 1000 块 CFG 帧时间由基准实测达标；依赖严格隔离不进入 `Lunivect::UI`。
- **测试要求**：4 GB 稀疏文件映射随机跳转单测、1000 基本块图布局与渲染帧时间测试、交叉引用与连线交互单测、零链接正反证测试、三后端 Golden。
- **需负责人亲自做的部分**：无（应用级体验归 `T5-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T5-VAL-01 验证应用 `apps/binary-viewer` 与 Phase 5 基准套件
- **范围**：`apps/binary-viewer/`、`tests/apps/`、`benchmarks/`、`reports/`、`docs/validation/`、`apps/gallery/`
- **依赖**：`T5-UI-07`、`T5-EXT-01`、`T5-EXT-02`
- **动工前必须通过的 RFC/ADR**：`RFC-0023`、`ADR-0021`
- **交付**：实现官方验证应用 `apps/binary-viewer`（对齐 `docs/validation/01-reference-apps.md` §4：打开 4 GB 映射文件、`HexView` 任意跳转 ≤ 16 ms、100 万行函数/符号 `TableView` 后台排序不阻塞 UI、x86-64/ARM64 反汇编视图含语法高亮与交叉引用跳转、1000 基本块 `GraphView` 控制流图 60 Hz 流畅、`DockSpace` 多面板布局保存/恢复与多窗口）；新增 ELF/PE 只读头部解析（若含解析器须配 fuzz 目标）；补齐 Phase 5 基准套件与本机 Release 匿名化报告入库。
- **DoD**：`01-reference-apps.md` §4 全部自动化指标在 CI/本机实测达标，Gallery 覆盖全部 Phase 5 控件演示页。
- **测试要求**：集成测试（合成大文件/百万符号表/1000 块图/布局保存恢复）、若含二进制头解析器则配 `fuzz_binview_header`（纳入 `ci.yml`）、ASan/UBSan/TSan 全绿。
- **需负责人亲自做的部分**：负责人实机交互体验验收 `apps/binary-viewer`（含 4 GB 真实文件与多窗口停靠，并入 `TR-VAL-01`）。
- **尺寸**：M · **状态**：`not started`

---

### 4.2 Phase 6：GPU 扩展、D3D12 后端、Render3D、Scene3D、Viewport3D 与 Model Viewer（目标版本 `0.6`）

#### T6-RFC-01 GPU 扩展与 1.0 冻结前适配修订（`RFC-0022`）
- **范围**：`docs/rfc/0022-...md`、`DECISIONS.md`
- **依赖**：`T4S-GPU-01`（PR #216 定案）
- **动工前必须通过的 RFC/ADR**：`T4S-GPU-01` 审查定案
- **交付**：详见 §2 第 1 项。
- **DoD**：`RFC-0022` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无（由 Claude 审定）。
- **尺寸**：M · **状态**：`done (CI)`（PR #218，定为 Accepted；状态行与 `DECISIONS.md` 随 `T6-GPU-01` 首个提交更新）

#### T6-ADR-01 D3D12 后端选型、选择规则与嵌入契约（`ADR-0019`）
- **范围**：`docs/adr/0019-...md`、`DECISIONS.md`
- **依赖**：`T4S-GPU-01`、`T6-RFC-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`
- **交付**：详见 §2 第 2 项。
- **DoD**：`ADR-0019` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：S · **状态**：`done (CI)`（PR #219，定为 Accepted）

#### T6-ADR-02 3D 模型导入依赖选型（`ADR-0022`）
- **范围**：`docs/adr/0022-...md`、`docs/architecture/14-dependencies.md`、`DECISIONS.md`
- **依赖**：—
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `ADR-0022`）
- **交付**：详见 §2 第 6 项。
- **DoD**：`ADR-0022` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：S · **状态**：`not started`

#### T6-RFC-02 Render3D、Scene3D 与 Viewport3D 公共 API（`RFC-0024`）
- **范围**：`docs/rfc/0024-...md`、`DECISIONS.md`
- **依赖**：`T6-RFC-01`、`T6-ADR-02`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`、`ADR-0022`
- **交付**：详见 §2 第 7 项。
- **DoD**：`RFC-0024` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### T6-DEP-01 3D 第三方依赖入库（`cgltf` 及可选 `D3D12MA`）
- **范围**：`third_party/`、`third_party/MANIFEST.json`、`THIRD_PARTY_NOTICES.txt`、`tools/deps/`、`docs/architecture/14-dependencies.md`
- **依赖**：`T6-ADR-01`、`T6-ADR-02`
- **动工前必须通过的 RFC/ADR**：`ADR-0019`、`ADR-0022`
- **交付**：从官方源获取并核对 SHA-256 入库 `cgltf`（MIT）及（若 `ADR-0019` 采纳）`D3D12 Memory Allocator`（MIT）；更新 `MANIFEST.json`、`THIRD_PARTY_NOTICES.txt` 与隐藏符号配置，保证 `shared.exports` 零泄露。
- **DoD**：`deps.py verify`/`notices`、`shared.exports` 与全平台 CI 全绿。
- **测试要求**：自动化（CI）：`deps.py` 校验、C17/C++17 编译与 `shared.exports`。
- **需负责人亲自做的部分**：无（< 4 GB 官方源下载按 `AGENTS.md` §3 第 7 条直接核验哈希并记录）。
- **尺寸**：S · **状态**：`not started`

#### T6-GPU-01 RHI 公共层与既有三后端落地 `RFC-0022`
- **范围**：`include/lunivect/gpu.h`、`include/lunivect/backend/gpu.h`、`include/lunivect/core/native.h`、`src/gpu/common/`、`src/gpu/d3d11/`、`src/gpu/vulkan/`、`src/gpu/metal/`、`tools/shaderc/`、`tests/gpu/`、`tests/abi/`、`specs/abi-1.0.json`、`docs/status/feature-matrix.md`、`docs/migration/0.x-to-1.0.md`
- **依赖**：`T6-RFC-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`
- **交付**：
  - 落地 `T4S-GPU-01` 审定的全部 1.0 冻结前适配改动（B-01 至 B-10，含 B-07 方案 C 的 `LnvGpuCaps` `size` 字段与新字段，以及 B-10 的 `SV_VertexID`/`SV_InstanceID` 跨后端实测与 `shaderc` 对齐），并同步刷新 `specs/abi-1.0.json`、`tests/abi/test_abi_layout.c` 与 `docs/migration/0.x-to-1.0.md`；
  - 在公共层与 D3D11 / Vulkan / Metal 三后端实现深度/模板（含反向 Z）、MSAA + resolve、立方体贴图、`2D_ARRAY` 渲染目标、计算管线/着色器/dispatch、`STORAGE` 缓冲/纹理与 `INDIRECT` 绘制缓冲；
  - 扩展 `tools/shaderc/shaderc.py` 支持计算着色器、UAV/storage 资源与 DXIL/GLSL 准备框架。
- **DoD**：D3D11/Vulkan/Metal 三后端通过全部既有测试与新增深度/MSAA/立方体贴图/计算/间接绘制一致性测试与 Golden；验证层/调试层零错误零警告；`check_abi.py` 全绿。
- **测试要求**：`gpu.<backend>.*` 新增测试套（深度测试、反向 Z、MSAA 解析、Cube 采样、`2D_ARRAY` 渲染目标、Compute 写入+图形读取屏障、Indirect 绘制）、三后端 Golden、`test_shaderc.py`、ASan/UBSan。
- **需负责人亲自做的部分**：无（硬件对比随 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T6-GPU-02 D3D12 后端实现与嵌入宿主契约
- **范围**：`include/lunivect/gpu_d3d12.h`（新增）、`src/gpu/d3d12/`（新增）、`src/gpu/CMakeLists.txt`、`tools/shaderc/`、`examples/embed-d3d12/`（新增）、`tests/gpu/`、`tests/golden/`、`specs/perf-thresholds-1.0.json`、`.github/workflows/ci.yml`、`docs/status/feature-matrix.md`
- **依赖**：`T6-ADR-01`、`T6-DEP-01`、`T6-GPU-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`、`ADR-0019`
- **交付**：
  - 实现 `LNV_GPU_D3D12` 编译开关与完整 D3D12 后端（DXIL SM 6.0 着色器加载、每 subresource 自动状态跟踪与批处理屏障、CBV/SRV/UAV 环形描述符堆与全局去重 Sampler 堆、根签名缓存、`UPLOAD`/`READBACK` 堆与 CBV 256 B 对齐、Flip Model + Waitable Object + Tearing 交换链、时间戳查询、`GetDeviceRemovedReason` 设备丢失与 `ID3D12Device5::RemoveDevice` 真实移除恢复、NV12/P010 平面零拷贝导入）；
  - 实现 `include/lunivect/gpu_d3d12.h` 嵌入接口（对齐 R-13 与 `ADR-0019`）与 `examples/embed-d3d12`；
  - 在 `tools/shaderc/shaderc.py` 启用 DXIL 输出（并按 `LNV_GPU_D3D12` 开关裁剪内置着色器字节码）；如默认编入引发 `B-SIZE` 增长，在同一 PR 更新上限并注明原因。
- **DoD**：D3D12 在 Windows CI WARP 与本机硬件上通过全部 `gpu.d3d12.*`、Render2D Golden、3D GPU 扩展测试、嵌入状态契约测试与设备丢失恢复测试，D3D12 调试层 + GPU-Based Validation（按需）零错误零警告；关闭 `LNV_GPU_D3D12=OFF` 时零链接 D3D12。
- **测试要求**：Windows CI（WARP）跑通全部 `gpu.d3d12.*`、`golden`（与 D3D11/Vulkan 参考图最大差 ≤ 阈值）、`embed_d3d12`、`device_removed`；本机 RTX 4070 跑硬件回归并记录至交接文件。
- **需负责人亲自做的部分**：非 NVIDIA（R2 Intel/AMD）硬件 D3D12 实测对比（并入 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T6-R3D-01 Render3D 核心（6a–6c：网格、相机、PBR、光照、IBL、CSM 阴影）
- **范围**：`include/lunivect/render3d.h`（新增）、`src/render3d/`（新增）、`src/render3d/shaders/`、`tools/shaderc/`、`tests/render3d/`、`tests/golden/`、`CMakeLists.txt`、`tools/checks/modules.json`
- **依赖**：`T6-RFC-02`、`T6-GPU-01`、`T6-GPU-02`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`、`RFC-0024`
- **交付**：实现 `Lunivect::Render3D`（`LNV_ENABLE_RENDER3D` 开关，严格仅依赖 `GPU`）：网格、透视/正交相机、反向 Z 深度测试、MSAA、GPU 实例化、前向渲染（支持向 Forward+ 扩展）、glTF 2.0 金属度-粗糙度 PBR 材质、方向光/点光/聚光、IBL 预过滤环境图与 BRDF LUT、方向光级联阴影贴图（CSM）+ PCF、线性 HDR（`RGBA16_FLOAT`）与色调映射；完成 D3D11 / D3D12 / Vulkan / Metal 四后端离屏 Golden。
- **DoD**：四后端 3D 核心 Golden（无光照网格、PBR 金属度/粗糙度矩阵、多光源、CSM 阴影、透明/混合、MSAA）像素差异在阈值内；`LNV_ENABLE_RENDER3D=OFF` 零链接守卫正反证通过；稳态帧 CPU 零堆分配。
- **测试要求**：`tests/render3d/` 单元测试 + 四后端 3D Golden（Win D3D11/D3D12 WARP + Win/Linux Vulkan lavapipe + macOS Metal）+ ASan/UBSan + 零链接守卫。
- **需负责人亲自做的部分**：无（Model Viewer 目视归 `T6-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T6-R3D-02 Render3D 进阶（6d–6f：骨骼蒙皮、变形目标、后处理、3D 粒子、自定义着色器）
- **范围**：`include/lunivect/render3d.h`、`include/lunivect/shaders/render3d_custom.hlsli`（新增）、`src/render3d/`、`tests/render3d/`、`tests/golden/`
- **依赖**：`T6-R3D-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0024`
- **交付**：实现 GPU 骨骼蒙皮与变形目标（morph targets）、后处理管线（FXAA/SMAA、泛光 Bloom、色彩分级）、GPU 实例化 3D 粒子、以及与 Render2D 同构的 3D 自定义着色器契约与 `shaderc.py` 支持。
- **DoD**：蒙皮、变形目标、后处理、粒子与自定义着色器四后端 Golden 与单测全绿；无显存泄漏与验证层消息。
- **测试要求**：单元 + 四后端 Golden + 10 万帧临时资源无增长测试 + ASan/UBSan。
- **需负责人亲自做的部分**：无。
- **尺寸**：L · **状态**：`not started`

#### T6-S3D-01 Scene3D 与 3D 模型导入（glTF 2.0 / OBJ + Fuzz）
- **范围**：`include/lunivect/scene3d.h`（新增）、`include/lunivect/ext/gltf_import.h`（新增）、`src/scene3d/`（新增）、`src/ext/gltf_import/`（新增）、`tests/scene3d/`、`tests/fuzz/fuzz_gltf.c`、`tests/fuzz/fuzz_obj.c`、`tests/fuzz/corpus/`、`.github/workflows/ci.yml`、`CMakeLists.txt`
- **依赖**：`T6-DEP-01`、`T6-R3D-02`
- **动工前必须通过的 RFC/ADR**：`ADR-0022`、`RFC-0024`
- **交付**：实现 `Lunivect::Scene3D`（句柄池节点树、局部 TRS 与脏标记批量世界变换、相机/光源/网格/骨架组件、Animation 驱动骨骼/变形/变换动画）；实现可选导入扩展 `Lunivect::Ext::GltfImport`（基于 `cgltf` 解析 `.gltf`/`.glb` 及轻量 OBJ 解析器，强制硬上限、防 URI 路径穿越、防整数溢出）；新增 `fuzz_gltf` 与 `fuzz_obj` 两个 libFuzzer 目标并纳入 `ci.yml` 与 `fuzz-extended.yml`；配置 `LNV_ENABLE_SCENE3D=OFF` 零链接守卫。
- **DoD**：场景树/动画/glTF 2.0 + OBJ 导入单测全绿；`fuzz_gltf` 与 `fuzz_obj` 在 CI 60 s ASan+UBSan 冒烟零崩溃；恶意畸形模型/路径穿越回归单测通过。
- **测试要求**：单元 + 恶意模型/越界索引/循环节点/路径穿越安全回归测试 + `fuzz_gltf`/`fuzz_obj` + 零链接正反证 + ASan/UBSan。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### T6-VAL-01 `Viewport3D`、验证应用 `apps/model-viewer` 与 Phase 6 3D 性能基准
- **范围**：`include/lunivect/ext/viewport3d.h`（新增）、`src/ext/viewport3d/`、`metadata/widgets/`、`apps/model-viewer/`（新增）、`benchmarks/`、`tools/bench/`、`reports/`、`docs/performance/01-budget.md`、`docs/validation/`
- **依赖**：`T6-S3D-01`、`T5-UI-07`（DockSpace 内嵌验收；基础离屏合成可在 `T5-UI-07` 前启动）
- **动工前必须通过的 RFC/ADR**：`RFC-0024`
- **交付**：
  - 实现 `Viewport3D` 扩展控件（离屏 HDR 渲染→色调映射→Render2D 合成，支持裁剪/圆角/透明度/尺寸变化 1 帧滞后防抖、轨道/第一人称/平移缩放三种相机控制器、后期可选 `direct` 模式）；
  - 实现 `apps/model-viewer`（加载许可清晰的 Khronos glTF 示例模型子集，嵌入 DockSpace 面板支持拖拽缩放无闪烁与 UI 帧时间隔离）；
  - 新增两项 3D 性能基准：**`B-R3D-MODEL`**（50 万三角形、100 实例化、1 级联阴影方向光，对齐 `03-renderer3d-scene3d.md` §6）与 **`B-R3D-VOXEL`**（合成方块世界场景，对齐 `docs/performance/01-budget.md` §5 草案）；产出本机 Release 匿名化实测报告并校准 `01-budget.md` §5 草案数字。
- **DoD**：`apps/model-viewer` 在 CI 离屏冒烟与四后端 Golden 通过；`B-R3D-MODEL` 与 `B-R3D-VOXEL` 纳入 `bench.py` 且自测通过；DockSpace 内拖拽缩放无闪烁、3D 渲染不阻塞 UI。
- **测试要求**：`Viewport3D` 交互/尺寸防抖/多视口共享测试、`model-viewer` 冒烟与四后端 Golden、基准报告 Schema 校验。
- **需负责人亲自做的部分**：① Khronos glTF 示例模型集与参考查看器人工目视对比；② R1 与 R2 设备上实测 `B-R3D-MODEL` 与 `B-R3D-VOXEL` 并审批预算定稿（并入 `TR-VAL-01`）。
- **尺寸**：M · **状态**：`not started`

---

### 4.3 Phase 7：OpenGL ES 3.0 / GL 3.3 后端、Android/iOS 完整适配、Windows ARM64 与低端兼容（目标版本 `0.7`）

#### T7-ADR-01 OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用后端选型（`ADR-0020`）
- **范围**：`docs/adr/0020-...md`、`DECISIONS.md`
- **依赖**：`T4S-GPU-01`、`T6-RFC-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`
- **交付**：详见 §2 第 3 项。
- **DoD**：`ADR-0020` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：S · **状态**：`not started`

#### T7-RFC-01 移动端平台层与原生扩展 API（`RFC-0025`）
- **范围**：`docs/rfc/0025-...md`、`DECISIONS.md`
- **依赖**：—
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `RFC-0025`）
- **交付**：详见 §2 第 8 项。
- **DoD**：`RFC-0025` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### T7-GPU-01 OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用后端实现
- **范围**：`include/lunivect/gpu_gles3.h`（新增）、`src/gpu/gles3/`（新增）、`src/gpu/CMakeLists.txt`、`tools/shaderc/`、`examples/embed-gles3/`（新增）、`tests/gpu/`、`tests/golden/`、`.github/workflows/ci.yml`、`docs/status/feature-matrix.md`
- **依赖**：`T7-ADR-01`、`T6-GPU-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0022`、`ADR-0020`
- **交付**：
  - 实现 `LNV_GPU_GLES3` 编译开关与 GLES 3.0 / 桌面 GL 3.3 共用后端（按 `ADR-0020` 实现 EGL/WGL/GLX 上下文管理、命令流回放状态镜像、`first_instance` 顶点属性偏移模拟、默认帧缓冲/FBO 二态 Y 翻转、PBO 异步回读与非 `RGBA8` 解包、`glFenceSync` 帧完成追踪、`EGL_CONTEXT_LOST`/`GL_KHR_robustness` 设备丢失恢复、缺失能力严格通过能力位上报与 `LNV_ERR_UNSUPPORTED` 拒载）；
  - 扩展 `tools/shaderc/shaderc.py`（SPIRV-Cross）输出 GLSL ES 300 / GLSL 330 core 及合并采样器反射映射；
  - 实现 `include/lunivect/gpu_gles3.h` 嵌入接口（状态保存/恢复 + 宿主纹理/FBO 导入 + Android `EGLImage`/`GL_TEXTURE_EXTERNAL_OES` 视频导入）与 `examples/embed-gles3`；
  - 适配 Render2D（如 16 KiB UBO 下限兼容策略）与 Render3D（GLES 3.0 可用子集：无计算/间接绘制、常规 Z 降级或 `EXT_clip_control` 反向 Z、核心渲染格式）。
- **DoD**：Linux CI（Mesa llvmpipe EGL headless）跑通全部 `gpu.gles3.*`、Render2D Golden 与 Render3D GLES3 子集 Golden；嵌入状态保存/恢复单测逐项比对通过；关闭 `LNV_GPU_GLES3=OFF` 时零链接 GL/EGL。
- **测试要求**：Linux CI（Mesa llvmpipe）全量 `gpu.gles3.*` + Render2D/Render3D Golden + 能力缺失拒载测试（`base_vertex`、独立混合、不支持格式、计算着色器）+ `embed_gles3` 状态守恒测试 + Android 交叉编译。
- **需负责人亲自做的部分**：Android 真机（含低端 Mali/Adreno）验证 GLES 3.0 渲染与 Vulkan 自动回退（归 `T7-COMPAT-01` / `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T7-TOUCH-01 多点触控手势与 `ScrollView`/`ListView` 触控惯性滚动（`17-gaps.md` #10）
- **范围**：`include/lunivect/ui.h`、`src/ui/ui_events.c`、`src/ui/ui_layout.c`、`src/ui/widgets/widget_list_view.c`、`src/ext/viewport3d/`、`tests/ui/`、`docs/status/feature-matrix.md`
- **依赖**：`T7-RFC-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0025`
- **交付**：
  1. 在 UI 事件管线实现多点触控高级手势识别器：**双指缩放（Pinch）**、**双指旋转（Rotate）**、**轻扫（Swipe）**，统一承接 Android/iOS 触屏与桌面精密触控板输入，并接入 `Viewport3D` 双指轨道/缩放交互；
  2. 为 `ScrollView` 与 `ListView` 实现触摸直接拖拽滚动、速度采样与**惯性滑行（kinetic/momentum scrolling）**及边界阻尼回弹（遵循 `reduced_motion` 偏好且保持稳态零分配）。
- **DoD**：手势识别器与惯性滚动物理曲线在确定性注入时间戳单测下全部通过，`ListView` 触摸滑行保持零堆分配增长，ASan/UBSan 全绿。
- **测试要求**：合成多点触控事件序列单测（Pinch/Rotate/Swipe、取消与中断、惯性衰减与速度上限、`ListView` 虚拟化触摸滑行零分配测试）。
- **需负责人亲自做的部分**：Android 真机触摸滑行与缩放手感验收（并入 `TR-VAL-01`）。
- **尺寸**：M · **状态**：`not started`

#### T7-AND-01 Android 完整平台适配（GameActivity、IME、字体、音频、媒体、Prefab AAR）
- **范围**：`include/lunivect/platform_android.h`（新增）、`src/platform/android/`、`src/text/platform_android.c`、`src/audio/`、`src/media/`、`third_party/`（按需入库 `GameActivity` Apache-2.0，依 `14-dependencies.md` 核验）、`android/`（Gradle / Prefab AAR 工程模板）、`tests/`、`.github/workflows/ci.yml`、`KNOWN_ISSUES.md`、`docs/status/feature-matrix.md`
- **依赖**：`T7-RFC-01`、`T7-GPU-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0025`、`ADR-0020`
- **交付**：
  - 实现基于 `GameActivity` 的 Android Platform 后端（窗口、高 DPI、`GameTextInput` IME、**软键盘弹出高度与输入类型提示**、**屏幕方向控制与触觉反馈**、多点触控与手势、安全区 insets、生命周期 `WILL_ENTER_BACKGROUND`/`SURFACE_DESTROYED`/`LOW_MEMORY`、覆盖层弹出窗与舒适密度默认主题）；
  - 实现 Android `AFontMatcher`（API 29+，API 26–28 回退 `/system/etc/fonts.xml`）系统字体发现与 NDK ICU4C SA 脚本断行（关闭 `KI-048` 与 `KI-034` 的 Android 部分）；
  - 核验 AAudio（OpenSL ES 兜底）音频路径与 `AMediaCodec` 在 Vulkan（`AHardwareBuffer`）及 GLES 3.0（`EGLImage` + `GL_TEXTURE_EXTERNAL_OES`）双图形路径上的视频解码；接入 Vulkan 不可靠驱动回退 GLES 3.0 策略；
  - 输出可直接被 Gradle CMake 消费的 **Android Prefab AAR** 包结构与打包脚本（`17-gaps.md` #18）；完善 Android CI（NDK r30 arm64-v8a 全模块编译、`shared.exports`、Prefab AAR 结构与 Gradle 模板校验）。
- **DoD**：Android arm64-v8a 全模块（含 Render3D/Scene3D/GLES3/Platform）在 CI 交叉编译、`shared.exports` 与 Prefab AAR 结构校验全绿；可脱离宿主模拟器直接构建演示 APK 并在真机运行 Gallery 与 3D 场景。
- **测试要求**：CI（NDK r30 arm64-v8a 编译 + `shared.exports` + host/logic 路径单测 + Prefab AAR / Android 模板校验）；真机跑 Gallery、中/英文输入法、软键盘避让、10 次前后台/旋转切换、Vulkan 与 GLES 3.0 切换、音频与视频硬解。
- **需负责人亲自做的部分**：Android 真机（见 §5.3 设备清单）实测输入法、生命周期、音视频与 Vulkan/GLES3 双路径（并入 `T7-COMPAT-01` / `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T7-IOS-01 iOS 完整平台适配（UIKit、Metal、文本、音频、媒体、XCFramework/SPM 与 `PrivacyInfo.xcprivacy`）
- **范围**：`include/lunivect/platform_ios.h`（新增）、`src/platform/ios/`、`src/gpu/metal/`、`src/text/`、`src/audio/`、`src/media/`、`cmake/`（iOS toolchain / XCFramework / `Package.swift` / `PrivacyInfo.xcprivacy`）、`.github/workflows/ci.yml`、`docs/status/feature-matrix.md`
- **依赖**：`T7-RFC-01`、`T6-GPU-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0025`
- **交付**：
  - 实现 iOS `UIKit` Platform 后端（`UIView` + `CAMetalLayer`、触控/手势、`UITextInput` IME 与**软键盘高度/输入类型提示**、**屏幕方向控制与触觉反馈**、安全区 insets、`UIApplication` 前后台与内存告警生命周期、覆盖层弹出窗）；
  - 适配 Metal 后端 iOS 差异（`MTLStorageModeShared`/Private 内存模型、无独立显存、帧率/ProMotion 适配）、复用 `Core Text` + `CFStringTokenizer`、`AVAudioSession` + Core Audio 与 `AVFoundation`/`VideoToolbox` 零拷贝；
  - 交付 **`PrivacyInfo.xcprivacy`**（按 Apple App Store 隐私清单规范逐项核对 Lunivect 与内置依赖调用的 Required Reason API：文件时间戳、系统启动时间、磁盘空间等并随 XCFramework 一起打包，`17-gaps.md` #27），并交付 **iOS `XCFramework` + SwiftPM `Package.swift`**（`17-gaps.md` #18）；
  - 在 macOS CI 上新增 iOS arm64 交叉编译（静态库 + XCFramework + `PrivacyInfo.xcprivacy` 校验 + `Package.swift` 清单校验）、iOS Simulator 冒烟测试，以及**可安装的演示程序与真机测试程序（测试结果写入文件供导出，不依赖 Xcode 调试）**。
- **DoD**：macOS CI 上 iOS arm64 交叉编译、XCFramework + `PrivacyInfo.xcprivacy` + `Package.swift` 校验、可安装演示/测试包产物与 Simulator 核心/文本/布局冒烟通过，`shared.exports` 无系统符号泄露；文档诚实标注 `implemented (untested on iOS hardware)` 直至真机验证完成（完成真机验证后移除该标注）。
- **测试要求**：macOS CI（iOS arm64 编译 + XCFramework/PrivacyInfo/SPM 校验 + 可安装演示与结果导出测试包 + iOS Simulator 单元测试）；真机验证 Metal 渲染、IME、安全区、旋转、前后台与音视频。
- **需负责人亲自做的部分**：负责人已确认具备 **iPhone 15 Pro Max** 和 **iPad Pro 2024** 可用于真机测试，**但没有 Mac**；因此 macOS CI 须产出可安装的演示程序和真机测试程序，测试结果写进文件供导出，不依赖 Xcode 调试。真机验证完成后，iOS 不再标注 `untested on iOS hardware`。
- **尺寸**：L · **状态**：`not started`

#### T7-A11Y-01 非 Windows 平台无障碍桥接（macOS `NSAccessibility`、iOS `VoiceOver`、Android `TalkBack`，`17-gaps.md` #11）
- **范围**：`include/lunivect/app.h`、`src/app/a11y_macos.m`（新增）、`src/app/a11y_ios.m`（新增）、`src/app/a11y_android.c`（新增）、`tests/app/`、`docs/status/feature-matrix.md`
- **依赖**：`T7-RFC-01`、`T7-AND-01`、`T7-IOS-01`
- **动工前必须通过的 RFC/ADR**：`RFC-0025`（及既有 `RFC-0017` 语义树契约）
- **交付**：复用既有平台无关语义树与增量事件队列，补齐 1.0 全部非 Windows 移动与 Tier 1 桌面平台的原生无障碍桥：
  1. **macOS `NSAccessibility`**（Tier 1 平台必需）：实现角色/名称/值/状态/边界映射、动作回调（`performPress` 等）、焦点与值变更通知（`NSAccessibilityPostNotification`），并在 macOS CI 上通过 `NSAccessibilityElement` 协议单元测试；
  2. **Android `AccessibilityNodeProvider`（TalkBack）**：通过 JNI 桥接节点树、角色、内容描述、动作与虚拟子节点聚焦事件，在 Android CI 交叉编译并通过宿主侧节点映射单测；
  3. **iOS `UIAccessibility`（VoiceOver）**：实现 `UIAccessibilityElement` / `UIAccessibilityContainer` 桥接，在 macOS CI iOS Simulator 跑节点映射与动态通知单测；
  4. **明确范围边界**：**Linux `AT-SPI2` 延后至 1.1**（需 D-Bus/AT-SPI 运行时依赖评估与无头 CI 守护进程，避免在 1.0 引入不稳定外部守护进程依赖；在 `feature-matrix.md` 与 1.0 Release Notes 中诚实标注）。
- **DoD**：macOS CI 上 `NSAccessibility` 单测与增量事件测试全绿；iOS Simulator `UIAccessibility` 单测与 Android JNI 交叉编译全绿；`feature-matrix.md` 诚实标注各平台实测范围。
- **测试要求**：macOS CI `NSAccessibility` 自动化单测 + iOS Simulator `UIAccessibility` 单测 + Android 宿主侧 JNI 语义映射单测与交叉编译；VoiceOver / TalkBack 真机朗读并入 `TR-VAL-01`。
- **需负责人亲自做的部分**：VoiceOver（macOS/iOS，若具备设备）与 TalkBack（Android）真机听读核验（并入 `TR-VAL-01`）。
- **尺寸**：L · **状态**：`not started`

#### T7-WIN-01 Windows ARM64 适配与 CI 接入
- **范围**：`CMakePresets.json`、`src/core/math.c`（NEON 路径核对）、`src/platform/`、`src/gpu/`、`tools/sdk/package_sdk.py`、`.github/workflows/ci.yml`、`docs/status/feature-matrix.md`
- **依赖**：`T6-GPU-02`
- **动工前必须通过的 RFC/ADR**：无（遵循既有平台/GPU 规范；如第三方依赖需 ARM64 编译修复在同 PR 记录）
- **交付**：打通 Windows ARM64（MSVC ARM64）全模块构建、NEON 数学路径实测、全量单元测试、D3D11/D3D12 WARP Golden、`shared.exports`、外部 `find_package` 安装消费测试与 Windows ARM64 SDK 打包；接入 `.github/workflows/ci.yml`（核实 GitHub 托管 `windows-11-arm` runner 可用性；若可用则直接跑原生全量测试，否则先以交叉编译 + 导出检查接入并记录于 `KNOWN_ISSUES.md`）。
- **DoD**：Windows ARM64 CI 全绿，SDK 归档通过可复现构建校验，NEON 数学单测与 Golden 全部通过。
- **测试要求**：CI 原生 ARM64 全量测试（或交叉编译 + 导出校验，取决于托管 runner 实测能力）+ SDK 消费冒烟。
- **需负责人亲自做的部分**：若无托管 ARM64 runner 或需验证 Snapdragon X 硬件 GPU，需负责人提供 Windows ARM64 真机验证（见 §5.3）。
- **尺寸**：M · **状态**：`not started`

#### T7-COMPAT-01 低端设备兼容性测试、长稳测试（`tests/soak/`）与报告归档
- **范围**：`tests/compat/`（新增自动化兼容探针脚本）、`tests/soak/`（新增内存/句柄/显存长稳测试套，含短时 CI 冒烟与手动 8–24 h 档位，`17-gaps.md` #25）、`reports/`、`KNOWN_ISSUES.md`、`docs/status/feature-matrix.md`
- **依赖**：`T7-GPU-01`、`T7-AND-01`、`T7-IOS-01`、`T7-WIN-01`、`T6-VAL-01`
- **动工前必须通过的 RFC/ADR**：`ADR-0020`、`RFC-0025`
- **交付**：建立一键化兼容性探针（自动采集设备/驱动/GL 扩展/Vulkan 能力/关键 Golden 像素差异/方块世界与 Gallery 60 s 帧时间与内存峰值/10 次前后台恢复测试）；新增 `tests/soak/` 长稳测试（覆盖 UI 反复开关/列表滚动/3D 帧循环/音视频启停的计数分配器与句柄池零泄漏验证，提供 CI 短时冒烟与本机/真机 8–24 h 档位）；按 §5.3 定义的低端设备清单执行测试并归档匿名化报告至 `reports/`；发现的驱动怪癖全部修复或登记入 `KNOWN_ISSUES.md`。
- **DoD**：探针工具与 `tests/soak/` 冒烟通过 CI 自测；§5.3 设备清单中已到位设备全部达标并归档报告，暂缺设备由负责人书面确认例外。
- **测试要求**：探针脚本在 CI 软件渲染环境（WARP/lavapipe/llvmpipe）全量自测通过 + `tests/soak/` 短时 CI 冒烟（ASan/UBSan）+ 真机运行归档。
- **需负责人亲自做的部分**：按 §5.3 清单准备低端桌面/Android/iOS/Windows ARM64 真机并执行兼容探针与体验核查。
- **尺寸**：M · **状态**：`not started`

---

### 4.4 Phase R：1.0 全面稳定化、安全审计、应用打包与上架、实机验收与正式发布（目标版本 `1.0.0`）

> 说明：原 Phase 4S 中尚未发布的 **`T4S-REL-01`、`T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01`** 已迁入本阶段并扩展至 1.0 全范围（含 Phase 5–7），同时新增 **`TR-DIST-01`** 解决独立开发者应用打包与商店上架痛点。

#### TR-ADR-01 1.0 最终稳定范围扩展与应用打包工具定案（`ADR-0023`）
- **范围**：`docs/adr/0023-...md`、`specs/1.0-stable-scope.md`、`DECISIONS.md`
- **依赖**：Phase 5–7 主要开发任务完成
- **动工前必须通过的 RFC/ADR**：无（本任务产出 `ADR-0023` 与更新后的 `specs/1.0-stable-scope.md`）
- **交付**：详见 §2 第 9 项。
- **DoD**：`ADR-0023` 与新版 `specs/1.0-stable-scope.md` 转 `Accepted` 并记入 `DECISIONS.md`。
- **测试要求**：`check_repo.py` 全绿。
- **需负责人亲自做的部分**：最终确认 Phase 5–7 各模块 `stable`/`experimental` 边界。
- **尺寸**：S · **状态**：`not started`

#### TR-ABI-01 全范围 API 冻结、ABI 基线刷新、CI 矩阵补齐与全平台 SDK / `pkg-config` / 合并发行版
- **范围**：`include/lunivect/`、`schemas/api.schema.json`、`specs/abi-1.0.json`、`tests/abi/`、`cmake/`（`.pc.in`）、`tools/sdk/`、`tools/amalgamate/`、`.github/workflows/ci.yml`
- **依赖**：`TR-ADR-01`、`T5-VAL-01`、`T6-VAL-01`、`T7-COMPAT-01`
- **动工前必须通过的 RFC/ADR**：`ADR-0023`
- **交付**：按更新后的 `specs/1.0-stable-scope.md` 完成全部 Phase 5–7 新增稳定头文件的 `@stability` 标注与 C17/C++17 审查；刷新 `specs/abi-1.0.json` 与 `test_abi_layout.c`；按 `17-gaps.md` #18/#23 补齐：① 安装期生成 **`pkg-config`（`.pc`）** 文件并在 Linux/macOS CI 做外部 `pkg-config --cflags --libs` 消费冒烟；② 扩展 SDK 打包与可复现构建覆盖 Windows x64/ARM64、Linux x64、macOS arm64、**Android Prefab AAR**、**iOS `XCFramework` + SwiftPM `Package.swift`**，并补齐 **macOS Release CI 作业**与 **Linux/macOS 编译产物可复现性校验**；③ 更新合并发行版配置档；④ 补充定时/手动非墙钟性能/分配回归工作流（正式墙钟门槛仍以 `TR-VAL-01` 参考机为准）。
- **DoD**：`check_abi.py --check`、全部平台 `shared.exports`、外部 `find_package` 与 `pkg-config` 消费测试、Prefab AAR / XCFramework+SPM 校验与三桌面可复现构建校验在 CI 全绿。
- **测试要求**：全平台 CI 构建（含 macOS Release）+ ABI 门禁 + 违规自测 + 外部 `find_package`/`pkg-config` 消费冒烟 + 三桌面双次构建可复现 SHA-256 比对。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### TR-DOC-01 1.0 全量文档刷新（API 参考、教程、排障手册、`SUPPORT.md`、`SKILL.md`、迁移指南）
- **范围**：`docs/api/reference/`、`docs/guides/`、`docs/migration/0.x-to-1.0.md`、`SUPPORT.md`（新增）、`SKILL.md`、`llms.txt`、`llms-full.txt`、`docs/status/feature-matrix.md`、`tools/metagen/`
- **依赖**：`TR-ABI-01`
- **动工前必须通过的 RFC/ADR**：`ADR-0023`
- **交付**：全量刷新所有模块 API 参考；补齐专业控件、多窗口与自定义控件、D3D12/GLES 3.0 嵌入、Render3D/Scene3D/Viewport3D、Android/iOS 移动端开发教程与**排障手册**（`17-gaps.md` #19，全部示例代码纳入 CI C17/C++17 编译校验）；新增 **`SUPPORT.md`** 定稿 1.0 维护周期、安全补丁窗口与最低 OS/编译器淘汰通知期（`17-gaps.md` #22）；更新 `SKILL.md`/`llms.txt`/`llms-full.txt` 与 AI 评测集；完成 `0.x-to-1.0.md` 与 `feature-matrix.md` 全量收敛。
- **DoD**：`check_repo.py`（含文档 API 标识符校验与 Markdown 链接校验）及教程编译检查全绿，`SUPPORT.md` 经负责人确认。
- **测试要求**：自动化（CI）：生成物一致性检查、文档 API 标识符校验、全部教程 C17/C++17 编译测试。
- **需负责人亲自做的部分**：确认 `SUPPORT.md` 中的 1.0.x 支持周期与最低 OS/工具链淘汰通知期。
- **尺寸**：M · **状态**：`not started`

#### TR-SEC-01 全范围解析器加固与全量 G-07 长时 Fuzz 门禁
- **范围**：`docs/security/02-parser-self-audit.md`、`tests/fuzz/`、`tools/fuzz/`、`.github/workflows/fuzz-extended.yml`、`reports/`、`KNOWN_ISSUES.md`
- **依赖**：`T5-VAL-01`、`T6-S3D-01`、`T7-AND-01`
- **动工前必须通过的 RFC/ADR**：无（延续已审定的 G-07 四项标准）
- **交付**：将 Phase 5–7 新增的全部不可信输入解析器（`text_area`、`dock_layout`、`terminal_vt`、`gltf`、`obj` 等）纳入安全自审清单；在 Linux Clang ASan+UBSan 上对仓库**全部** libFuzzer 目标（原 27 目标 + 新增目标）完成满足 G-07 四项标准（≥ 1 h、最后 25% 新增覆盖 ≤ 1%、`-merge=1` 语料 ≤ 2 MiB/目标、`run_campaign.py` 报告判定 `PASS`）的长时间 fuzz 活动并归档。
- **DoD**：全部 fuzz 目标报告判定 `PASS`，零未修复崩溃/ASan/UBSan，最小化语料全部入库。
- **测试要求**：CI 60 s 冒烟全绿 + `fuzz-extended.yml` 全目标长时报告入库 `reports/`。
- **需负责人亲自做的部分**：无。
- **尺寸**：M · **状态**：`not started`

#### TR-SEC-02 1.0 免费安全工具组合闭环与高危问题清零（原 `T4S-SEC-02` 移入；按 `DECISIONS.md` 2026-12-14 定案）
- **范围**：全仓库安全相关模块、`SECURITY.md`（已于 PR `#222` 生效）、`.github/workflows/codeql.yml`、`.github/workflows/scorecard.yml`、`.github/workflows/osv.yml`、`docs/security/03-security-audit.md`（闭环记录）、`KNOWN_ISSUES.md`
- **依赖**：`T5-SEC-01`、`T5-SEC-02`、`T5-QA-01`、`TR-SEC-01`
- **动工前必须通过的 RFC/ADR**：无（`DECISIONS.md` 2026-12-14 已定案，不再要求付费第三方安全审计）
- **交付**：按 `DECISIONS.md` 2026-12-14 定案完成 1.0 安全门槛闭环并实现高危问题清零：
  1. 汇总并确认 **G-07 全目标长时 fuzz**（含 Phase 5–7 新增解析器）全部判定 `PASS`、**CI ASan/UBSan/TSan** 零未修复缺陷；
  2. 复核自 `T5-SEC-01` / `T5-SEC-02` 启用的 **GitHub CodeQL**（C/C++ 与 Python）、**OpenSSF Scorecard**、**OSV-Scanner**、**`clang-tidy`** 与 **MSVC `/analyze`**，清零全部高危告警并落实可行的仓库供应链加固项；
  3. 复核已于 PR `#222` 发布的根目录 **`SECURITY.md`**（私密漏洞报告渠道与支持版本范围，确保与 `SUPPORT.md` 对齐）；
  4. 收口 **`T5-QA-01` Gemini 按模块反复审查**产出的全部缺陷单（每条成立问题均有先复现后验证的失败回归测试与 KI 闭环记录，无法复现的写明原因关闭）；
  5. 在 `docs/security/03-security-audit.md` 归档完整扫描、fuzz、审查与闭环记录；注明 **OSS-Fuzz / OSTIF** 等免费第三方审计项目留待 1.0 发布并有真实用户后申请，不作为 1.0 发布门槛。
- **DoD**：全部安全门禁（G-07、Sanitizer、CodeQL、OpenSSF Scorecard、Gemini 审查闭环）高危问题清零，每项修复均配回归测试通过 CI，`SECURITY.md` 与闭环文档入库。
- **测试要求**：全部安全缺陷回归单测在 ASan/UBSan/TSan CI 全绿；CodeQL 与 OpenSSF Scorecard 工作流全绿且零未处置高危告警。
- **需负责人亲自做的部分**：确认 `SECURITY.md` 中公布的漏洞报告渠道（如 GitHub Private Vulnerability Reporting）与联系信息。
- **尺寸**：M · **状态**：`not started`

#### TR-BRAND-01 品牌资产收尾、反向域名 `app-id` 与新增依赖声明核验（原 `T4S-BRAND-01` 移入；`KI-001` 与法律终审已于 2026-12-14 完成）
- **范围**：`THIRD_PARTY_NOTICES.txt`、`third_party/MANIFEST.json`、`assets/branding/`、`tools/brand/`、`tools/deps/`、`KNOWN_ISSUES.md`、`DECISIONS.md`
- **依赖**：`T6-DEP-01`、`T5-EXT-02`、`T7-AND-01`
- **动工前必须通过的 RFC/ADR**：无
- **交付**：`KI-001`（商标检索，保留 "Lunivect"）、`LICENSE` 版权人改 `cux-rn` 及既有文档法律终审已于 2026-12-14 完成（`DECISIONS.md`、`BRAND.md` §9）。本任务仅收尾剩余项：① 关闭 `KI-006`/`KI-007`（轮廓版字标与品牌资源导出校验）；② 确定并登记反向域名 `app-id`（供打包工具与平台清单使用）；③ 核验并刷新 Phase 5–7 新增依赖（`cgltf`、`D3D12MA`、`Capstone`、`GameActivity` 等）后的 `THIRD_PARTY_NOTICES.txt` 与 SPDX SBOM（版权人保持 `cux-rn`）。
- **DoD**：`deps.py verify`/`notices`/`sbom` 与 `tools/brand/export.py` 校验全绿，`KI-006`/`KI-007` 关闭，`app-id` 记入 `DECISIONS.md`。
- **测试要求**：CI 依赖哈希、SPDX 头、SBOM 与品牌导出校验全绿。
- **需负责人亲自做的部分**：选定反向域名 `app-id`（并在新增外部依赖引入新许可条款时复核）。
- **尺寸**：S · **状态**：`not started`

#### TR-DIST-01 应用打包工具、多平台上架指南与发布制品来源证明（新增）
- **范围**：`docs/guides/packaging-and-stores.md`（新增）、`tools/pack/`（新增，含自动化自测）、`.github/workflows/release.yml`（新增或扩展）、`docs/release/1.0-checklist.md`、`CMakeLists.txt`
- **依赖**：`TR-ADR-01`、`TR-ABI-01`、`T7-AND-01`、`T7-IOS-01`、`T7-WIN-01`
- **动工前必须通过的 RFC/ADR**：`ADR-0023`
- **交付**：
  1. **四平台应用上架指南（`docs/guides/packaging-and-stores.md`）**：面向使用 Lunivect 的独立开发者，系统梳理各平台分发与商店要求，**每条规则必须附官方出处 URL 并写明核对日期，查不到官方出处的显式写“未核实”**：
     - **Windows**：代码签名（EV/OV 与微软 Azure Trusted Signing）、Windows SmartScreen 声誉建立机制、MSIX（Microsoft Store / 侧载）与传统安装包（WiX / Inno Setup / 便携 ZIP）对比与常见雷区；
     - **macOS**：Apple Developer ID 代码签名、Hardened Runtime、`xcrun notarytool` 公证与 `stapler` 装订、Gatekeeper 校验、Mac App Store 沙盒要求；
     - **Android**：AAB（Android App Bundle）与 Play App Signing、Google Play 常见合规要求（targetSdkVersion、64 位要求、数据安全表单）、国内主流安卓应用商店常见上架要求（软件著作权登记、工信部 APP ICP 备案、隐私政策弹窗与权限最小化、64 位 ABI 要求）；
     - **iOS**：Apple Developer Program、App Store Connect 提审、Signing / Provisioning Profile、隐私清单（`PrivacyInfo.xcprivacy`）与 TestFlight 分发。
  2. **跨平台应用打包工具（`tools/pack/`，可作为 `lunivect pack` 入口）**：将基于 Lunivect 构建的应用目录一键打包为各平台可分发包并内置合规守卫：
     - **自动合规**：自动收集并生成 `THIRD_PARTY_NOTICES.txt` 与 SPDX SBOM，检测到静态链接 LGPL 组件时直接报错拒打（落实 `14-dependencies.md` §4）；
     - **Windows**：便携 `.zip`、MSIX 布局目录 + `AppxManifest.xml` 模板生成（可选调 `makeappx`）、安装包清单模板；
     - **macOS**：标准 `.app` Bundle（`Info.plist`、`PkgInfo`、图标与动态库 `@executable_path` RPATH 修复）与 `.dmg` 打包脚本；
     - **Linux**：规范化 `.tar.gz` 与 AppDir（`.desktop`、图标、`AppRun`）；
     - **Android**：Gradle + AAB 打包工程脚手架（接入 `GameActivity` 与 `arm64-v8a` `.so`）；
     - **iOS**：Xcode / XCFramework 应用打包脚手架与 `PrivacyInfo.xcprivacy` 模板。
  3. **Lunivect 自身发布制品来源证明（GitHub Artifact Attestations）**：
     - 在 `.github/workflows/release.yml` 为 Lunivect 自身全部发布制品（多平台 SDK、合并发行版、`SHA256SUMS.txt`）生成 **GitHub Artifact Attestations**（`actions/attest-build-provenance`），无需购买付费代码签名证书；
     - 在发布说明与检查单中提供 `gh attestation verify` 校验命令示例。
- **DoD**：上架指南每条外部规则均经核验带官方 URL 与核对日期（无出处者标“未核实”），通过 `check_repo.py` 与链接核验；打包工具在三桌面 CI 全量跑通自测（含 LGPL 静态链接拦截反证测试与各平台包结构校验）；Artifact Attestations 工作流通过 dry-run / RC 实测验证。
- **测试要求**：`tools/pack/test_pack.py` 自动化测试（Windows/Linux/macOS 三平台打包产物结构、清单字段、LGPL 拦截反证、可复现哈希校验）、上架指南全量外部 URL HTTP 200 校验、RC 发布工作流验证 `gh attestation verify`。
- **需负责人亲自做的部分**：无（仅当未来负责人自愿在真实商店试提审示例应用时另行反馈）。
- **尺寸**：M · **状态**：`not started`

#### TR-VAL-01 负责人全量实机与硬件验收（原 `T4S-VAL-01` 移入并扩面至 Phase 5–7）
- **范围**：`apps/gallery/`、`apps/player-demo/`、`apps/rhythm/`、`apps/binary-viewer/`、`apps/model-viewer/`、外部 Opus 仓库（依 R-18）、`reports/`、`DECISIONS.md`、`KNOWN_ISSUES.md`
- **依赖**：`T5-VAL-01`、`T6-VAL-01`、`T7-COMPAT-01`（其中不依赖后续阶段的项目可提前分批执行）
- **动工前必须通过的 RFC/ADR**：无
- **交付**：逐项完成并书面归档全量实机/硬件验收（共 15 项）：
  - 原 Phase 2–4 遗留 **10 项**（见 `docs/release/1.0-checklist.md` §4：Gallery 30 分钟含中/日/韩 IME、R2 性能与干净参考机启动、BITPERFECT 回环、变速变调听感、`player-demo` 体验、Narrator/NVDA 听读、1 小时视频硬解、Rhythm 240 Hz 与 1000 Hz 抖动、Opus 72 小时长稳与外部迁移、Android/macOS 真机视频硬解与 Metal 核对）；
  - 新增 Phase 5–7 **5 项**：
    11. **Binary Viewer 实机体验**（4 GB 真实文件跳转、100 万行排序、x86-64/ARM64 反汇编、1000 块 CFG 与 DockSpace 跨屏多窗）；
    12. **Model Viewer 视觉与 3D 性能验收**（Khronos glTF 示例模型目视对照 + R1/R2 实测 `B-R3D-MODEL` 与 `B-R3D-VOXEL` 校准预算）；
    13. **D3D12 硬件验证**（Windows R1/R2 真机上 D3D12 与 D3D11/Vulkan Golden 对比与嵌入式 D3D12 宿主验证）；
    14. **低端与 Android 真机兼容性验收**（§5.3 清单中的 R3 低端桌面 + M1/M1-Low Android 真机验证 GLES 3.0 后端、Vulkan 回退、IME 与生命周期）；
    15. **iOS 与 Windows ARM64 真机验证**（iOS 真机 Metal/IME/生命周期；Windows ARM64 如无真机由负责人书面登记例外）。
- **DoD**：15 项全部由负责人完成书面记录（暂缺硬件项书面确认例外记入 `DECISIONS.md`），回流的阻塞缺陷全部修复并通过 CI。
- **测试要求**：人工/硬件验收（`manual`）；回流缺陷均配自动化回归测试。
- **需负责人亲自做的部分**：全部 15 项均需负责人亲自执行或签字确认例外。
- **尺寸**：L · **状态**：`blocked (待 Phase 5–7 完成并由负责人执行实机与硬件验收)`

#### TR-REL-01 1.0 RC 冻结、全门禁复核与 `v1.0.0` 正式发布（原 `T4S-REL-01` 移入并扩面）
- **范围**：`CMakeLists.txt`、`include/lunivect/core/base.h`、`CHANGELOG.md`、`tools/release/check_release.py`、`docs/release/1.0-checklist.md`、`.github/workflows/release.yml`、`DECISIONS.md`、`TASKS.md`、`PROJECT_STATUS.md`、`HANDOFF.md`
- **依赖**：`TR-ABI-01`、`TR-DOC-01`、`TR-SEC-02`、`TR-BRAND-01`、`TR-DIST-01`、`TR-VAL-01`
- **动工前必须通过的 RFC/ADR**：`ADR-0023`
- **交付**：扩展 `tools/release/check_release.py` 与 `docs/release/1.0-checklist.md` 纳入 Phase 5–7 新门槛（3D/移动端/上架指南/Artifact Attestations/免费安全工具组合闭环）；打出 `v1.0.0-rc1` 验证全平台 CI、可复现构建与 `gh attestation verify`；经负责人最终签字后更新版本号为 `1.0.0`、刷新 `CHANGELOG.md`、发布 `v1.0.0` Tag 与公开 Release 制品并完成发布后抽检。
- **DoD**：全部发布门槛机查项为 `通过`、全部人工签字项由负责人签字、RC 与正式发布 CI 及 Artifact Attestations 100% 绿灯。
- **测试要求**：`check_release.py` 全通过、全平台 CI 全绿、公开 Release 下载复核 `SHA256SUMS.txt` + `gh attestation verify` + 外部 `find_package(Lunivect 1.0.0 EXACT REQUIRED)` 开箱验真。
- **需负责人亲自做的部分**：最终发布签字与授权打 Tag / 公开 Release。
- **尺寸**：S · **状态**：`not started`

---

## 5. 测试矩阵与低端设备兼容性标准

### 5.1 图形后端 Golden 与 CI 覆盖矩阵

每个新图形后端（D3D12、OpenGL ES 3.0 / 桌面 GL 3.3）必须跑通既有 2D/UI/Text/YUV Golden 与 Phase 6 新增 3D Golden（参考图分后端存储于 `tests/golden/ref/<backend>/`，跨后端像素差异在阈值内，超出阈值视为缺陷而非盲目更新参考图）：

| 图形后端 | 托管 CI 可跑范围（每次 PR 必跑） | 仅本机 / 真机可跑范围（不可由托管 CI 替代） |
|---|---|---|
| **D3D11**（已有） | Windows x64 CI（WARP）：`gpu.d3d11.*`、全部 2D/Text/UI/YUV/3D Golden、`embed-d3d11`、设备移除恢复 | R1/R2 真实显卡硬件对比（`KI-018`）、1 小时 MF 硬解、240 Hz 实机呈现 |
| **Vulkan**（已有） | Linux x64 CI（Mesa lavapipe + 验证层含同步验证）与 Windows x64 CI（lavapipe）：`gpu.vulkan.*`、全部 2D/3D Golden、`embed-vulkan` | 真实显卡驱动交换链（`KI-021`）、Vulkan 1.1/1.2 `VK_KHR_dynamic_rendering` 老驱动、Android Adreno/Mali Vulkan 真机 |
| **Metal**（已有） | macOS arm64 CI（`Apple Paravirtual device` + `MTL_DEBUG_LAYER=1`）：`gpu.metal.*`、全部 2D/3D Golden、`embed-metal` | Apple Silicon Mac 真机渲染、GPU 计时（`KI-038`）、`MTL_SHADER_VALIDATION=1`（`KI-039`）、iOS 真机 Metal |
| **D3D12**（Phase 6 新增） | Windows x64 CI（WARP + 调试层，及可选 ARM64 runner）：`gpu.d3d12.*`、全部 2D/Text/UI/YUV/3D Golden、`embed-d3d12`、`RemoveDevice` 设备丢失恢复 | R1（NVIDIA）/ R2（Intel/AMD）真实显卡 D3D12 驱动行为、Enhanced Barriers 硬件路径、GPU-Based Validation 高压回归、视频 NV12/P010 硬解零拷贝 |
| **OpenGL ES 3.0 / 桌面 GL 3.3**（Phase 7 新增） | Linux x64 CI（Mesa llvmpipe EGL headless）：`gpu.gles3.*`（含桌面 GL 3.3 与 GLES 3.0 两条路径）、Render2D Golden、Render3D GLES 3.0 子集 Golden、`embed-gles3` 状态守恒、缺失能力位拒载单测；可选 Windows CI ANGLE（SwiftShader） | Android 真机（Adreno / Mali / PowerVR）GLES 3.0 驱动怪癖（着色器精度、UBO 16 KiB 边界、`glReadPixels` 格式约束、`EGL_CONTEXT_LOST`、`EGLImage` 视频零拷贝）、R3 低端桌面 Intel UHD 核显 GL 3.3 |

### 5.2 1.0 平台支持分级（Phase 7 确定）

| 平台 | 1.0 目标分级 | CI 门禁内容 |
|---|---|---|
| **Windows x64** | **Tier 1** | MSVC Debug/Release/ASan + clang-cl，D3D11/D3D12/Vulkan 全量测试 + Golden + `shared.exports` + 外部安装消费 + SDK 打包 |
| **Linux x64** | **Tier 1** | GCC Release + Clang Debug（X11/Wayland）+ ASan+UBSan + TSan，Vulkan + GLES 3.0/GL 3.3 全量测试 + Golden + `shared.exports` + 外部安装消费 + SDK 打包 + 全量 libFuzzer |
| **macOS arm64** | **Tier 1** | Clang Debug/Release，Metal + Core Text + APFS 冷缓存 + Golden + `shared.exports` + 外部安装消费 + SDK 打包 |
| **Windows ARM64** | **Tier 2**（若 GitHub `windows-11-arm` 托管 runner 稳定跑通全量测试则升 **Tier 1**） | ARM64 构建 + NEON 数学与核心测试 + D3D11/D3D12 WARP Golden + `shared.exports` + SDK 打包 |
| **Android arm64-v8a** | **Tier 2** | NDK r30 全模块交叉编译 + `shared.exports` + AAR/Gradle 模板校验（真机测试不在托管 CI，由 `T7-COMPAT-01` / `TR-VAL-01` 覆盖） |
| **iOS arm64** | **Tier 2** | macOS CI 上 iOS arm64 全模块交叉编译 + XCFramework 打包 + iOS Simulator 核心冒烟（真机测试不在托管 CI，由 `T7-COMPAT-01` / `TR-VAL-01` 覆盖） |

### 5.3 低端设备兼容性测试清单与量化验收指标（`T7-COMPAT-01`）

#### A. 目标设备档位与验收指标

| 档位 | 代表硬件与系统要求 | 测试图形后端 | 必须通过的量化验收指标（草案；3D 指标与 `01-budget.md` §5 对齐） |
|---|---|---|---|
| **R2 主流核显（桌面基准考核）** | Intel Iris Xe 或 AMD Radeon 780M，16 GB RAM，Win 11 / Linux Mesa | D3D11、D3D12、Vulkan、桌面 GL 3.3 | ① 2D/UI 达成 `01-budget.md` §2 全部 R2 预算；② 方块世界 1080p 帧时间 P99 ≤ 16.67 ms（60 fps）；③ Model Viewer 1080p/1440p 无闪烁；④ 关键 Golden 与软件参考图零异常 |
| **R3 低端桌面** | Intel UHD 6xx 级核显（或同级老核显），8 GB RAM，Win 10 1809+ / Linux Mesa | D3D11、D3D12（若驱动支持）、桌面 GL 3.3 | ① 启动不崩溃、无黑屏/上下颠倒/花屏；② Gallery 1080p 交互 P99 ≤ 16.67 ms（60 fps），空闲内存增量 ≤ 15 MB；③ 方块世界 720p（中画质）P99 ≤ 33.3 ms（≥ 30 fps），显存 ≤ 256 MB；④ 连续运行 30 分钟零崩溃、内存无持续爬升 |
| **M1 Android 中端** | 骁龙 7 系或天玑同级（Adreno / Mali），6–8 GB RAM，Android 13+（API 33+） | Vulkan 1.1 + GLES 3.0 双路径 | ① Gallery 与方块世界 720p/1080p 稳定 ≥ 60 fps（P99 ≤ 16.67 ms），主内存 ≤ 256 MB 不触发 LMK；② Vulkan 与 GLES 3.0 渲染结果目视一致（无上下颠倒/色彩反转）；③ 10 次前后台切换 + 屏幕旋转（Surface 重建）零崩溃、零黑屏；④ 系统中文输入法组合/提交/退格正常；⑤ `AMediaCodec` 1080p 视频硬解流畅 |
| **M1-Low Android 低端 / 老驱动** | 入门 Mali-G52/G57 或 Adreno 610/619 级，4 GB RAM，Android 8.0–12（API 26–31） | **GLES 3.0（主测）** + Vulkan 不可靠驱动自动回退验证 | ① 启动与 Gallery 渲染无崩溃/无花屏；② 若 Vulkan 驱动不可靠或触发黑名单，能自动无缝回退至 GLES 3.0 且日志清晰记录原因；③ Gallery 720p 交互 ≥ 30 fps（P99 ≤ 33.3 ms），方块世界 720p 低视距 ≥ 30 fps，内存不触发 OOM/LMK；④ 10 次前后台切换与低内存回调（`LOW_MEMORY`）后正常恢复；⑤ 缺扩展（无 `norm16`/无浮点 RT/无 `base_vertex`）时能力位诚实上报且无 GL 错误 |
| **M2-iOS 移动端代表** | iPhone（A13/A14 及以上，iOS 15+）或同级 iPad | Metal | ① Gallery 与 3D 场景 60 fps 流畅；② 安全区 insets（刘海/灵动岛/底部指示条）布局正确；③ 系统中文/英文输入法、旋转、10 次前后台切换零崩溃；④ `AVAudioSession` 播放与来电/切后台中断恢复正常 |
| **W-ARM Windows ARM64（可选真机）** | Snapdragon X 或同级 ARM64 Windows 11 笔记本 | D3D11、D3D12 | ① 原生 ARM64 运行 Gallery 与 Model Viewer 零崩溃；② NEON 数学与 Golden 与 x64 一致（若无真机则以托管 ARM64 CI 为准并在 `DECISIONS.md` 记为例外） |

#### B. 需要负责人准备的真机设备清单（按必要程度分级）

除负责人现有 **R1 开发机**（i7-14650HX + RTX 4070 Laptop，Windows 11）与此前用于 PoC-7 的 **小米 14 Pro**（骁龙 8 Gen 3 / Adreno 750，Android 16，属高端 Android 机）外，考虑到负责人是个人开发者，按**最少购置/借测原则**将真机设备分为三档：

1. **必选（仅 1 台）**：
   - **M1-Low 低端 / 旧系统 Android 真机（二手机即可）**：Android 8–12（API 26–31）、入门 Mali（如 Mali-G52/G57）或入门 Adreno（如 Adreno 610/619）、4 GB RAM。**原因**：OpenGL ES 3.0 兼容兜底与老驱动回退是 Phase 7 的核心目的，现有高端小米 14 Pro 无法替代，且只能在真机上验证。
2. **建议（无设备则按规则 25 签例外）**：
   - **R2 主流核显 PC**：Intel Iris Xe 或 AMD Radeon 780M，16 GB RAM（对应已有风险 `RK-04`，用于 2D/3D 桌面预算核心考核与非 NVIDIA D3D11/D3D12/Vulkan 驱动对比；没有则按规则 25 签例外）；
   - **R3 低端核显 PC**：Intel UHD 6xx 级老核显 + 8 GB RAM（验证低端桌面 GL 3.3 与 720p 兜底；没有则按规则 25 签例外）。
3. **可选（无设备则按 Tier 2 发布并在 Release Notes 明示范围）**：
   - **iOS 真机（iOS 15+ iPhone/iPad）、Apple Silicon Mac 与 Apple 开发者账号**：如无真机与 Mac，**iOS 按 Tier 2 发布，仅以 macOS CI 上的 iOS Simulator 测试覆盖，并在 Release Notes 显式写明“未在 iOS 真机测试”**；Apple Silicon Mac（`RK-09`/`KI-038`/`KI-039`）同样为可选；
   - **Windows ARM64 真机**：以托管 ARM64 CI 为准；无真机时在 Release Notes 注明“仅在托管 CI 验证，未在 ARM64 硬件 GPU 实测”。

#### C. 云真机服务免费额度调研（借设备的低成本替代方案，核对日期：2026-12-14）

| 服务 | 免费额度（官方核验） | 覆盖与适用场景 | 官方出处（2026-12-14 核对） |
|---|---|---|---|
| **Firebase Test Lab**（Spark / Blaze 免费档） | **Spark（无需信用卡）**：每日 **5 次真机测试** + **10 次虚拟设备测试**；**Blaze 免费档**：每日 **30 分钟真机** + **60 分钟虚拟设备**（超出后 $5/设备小时、$1/设备小时） | 支持 Android 与 iOS 自动化测试（Instrumentation / Robo / XCTest / Game Loop），适合跑 `T7-COMPAT-01` 兼容探针与多机型崩溃回归；具体在库低端 Android（API 26–31）机型清单需开通控制台后实查（**未核实**） | <https://firebase.google.com/pricing>、<https://firebase.google.com/docs/test-lab> |
| **Firebase Android Device Streaming** | 每项目每月 **30 分钟免费**（超出后 $0.15/分钟） | 通过 Android Studio 远程交互操作真实 Android 机型，适合临时排查特定机型渲染/IME 问题；可用低端机型范围需开通后实查（**未核实**） | <https://firebase.google.com/pricing> |
| **AWS Device Farm** | 新账号一次性免费试用 **1,000 设备分钟**（超出后 $0.17/设备分钟；需绑定 AWS 账号） | 支持 Android 与 iOS 真机自动化测试与远程交互会话，可作为阶段性集中验收替代；具体低端老机型在库清单需登录控制台实查（**未核实**） | <https://aws.amazon.com/device-farm/pricing/> |
| **BrowserStack Open Source** | 面向符合资格的开源项目提供申请制免费额度 | 官方页面涵盖真机测试服务；是否对本项目批准 App Live / App Automate 真机额度及低端 Android/iOS 机型范围需提交申请后确认（**未核实**） | <https://www.browserstack.com/open-source> |

*(注：任何在 Phase R 截止前未落实的“建议/可选”硬件设备，须按规则 21/25 在 `DECISIONS.md` 与 1.0 Release Notes 中诚实标注未测范围或签署例外，严禁伪造或跳过标注。)*

---

## 6. 需要负责人亲自操作、决定与准备的事项汇总

| 类别 | 编号 / 对应任务 | 具体事项 |
|---|---|---|
| **关键决策** | `TR-ADR-01` | 审定扩大后的 1.0 稳定模块最终边界（含 Phase 5–7 新模块与原 `experimental` 模块去留） |
| **关键决策** | `TR-VAL-01` / R-18 | 决定外部 Opus 仓库位置与迁移时机，及 `01-budget.md` §5 3D 性能预算从草案转正式定稿 |
| **规则与政策** | `T5-SEC-02` / `TR-DOC-01` | 确认 `CONTRIBUTING.md` 中的 DCO（`Signed-off-by`）/ MIT 入站授权条款措辞；确认 `SUPPORT.md` 中的 1.0.x 支持周期与最低 OS/编译器淘汰通知期 |
| **品牌与渠道** | `TR-BRAND-01` / `TR-SEC-02` | 选定反向域名 `app-id`（用于打包工具与清单）；复核已于 PR `#222` 发布的 `SECURITY.md` 私密漏洞报告渠道（商标检索 `KI-001` 与既有法律终审已于 2026-12-14 完成，不再重复） |
| **硬件筹备** | `T7-COMPAT-01` / `TR-VAL-01` | **必选仅 1 台**：M1-Low 低端 Android 二手真机（或结合云真机补充）；R2/R3 PC 为“建议”、iOS 真机/Mac/Win ARM64 为“可选”（缺失按规则 25 签例外并在 Release Notes 明示） |
| **实机验收与签字** | `TR-VAL-01` / `TR-REL-01` | 执行（或签字确认例外）全部 15 项实机/硬件验收清单（含非 Windows 无障碍朗读与触控手势手感）；审阅 `check_release.py` 报告与 `CHANGELOG.md`，授权打出 `v1.0.0` Tag 与公开 Release |

---

## 7. 分阶段完成定义（DoD）

### Phase 5 DoD（`0.5`）
- [ ] `T5-SEC-01`（GitHub CodeQL 与 OpenSSF Scorecard）与 `T5-SEC-02`（OSV-Scanner、`clang-tidy`、MSVC `/analyze`、`.clang-format`、`CONTRIBUTING.md` DCO）在默认分支稳定运行，首轮真实高危告警全部登记 KI 并清零；
- [ ] `RFC-0023`、`RFC-0026` 与 `ADR-0021` 均为 `Accepted`；
- [ ] `T5-PLAT-01`（多窗口元数据、多格式 MIME/图片剪贴板、对外系统拖放、可选托盘、高对比度/强调色/减少动画自动跟随与系统 Locale/RTL 推导）与 `T5-DEV-01`（`Lunivect::Inspect` 运行时检查器，关闭零链接）交付并通过三桌面 CI；
- [ ] 专业控件清单（`TextArea`、`ComboBox`、`Toast`、`SpinBox`、只读 `RichText`、`TextField`/`TextArea` 右键菜单、内置字符串覆写表、全控件 RTL Golden、`TreeView`、`TableView`、`PropertyGrid`、`DockSpace`、`CodeEditor`、`TerminalView`、`Timeline`、`WaveformView`、`SpectrumView`、`HexView`、`MemoryView`、`DisassemblyView`、`GraphView`、`NodeEditor`）全部交付、有元数据与 Gallery 演示页、跨后端 Golden 通过；
- [ ] Windows UIA 富文本补齐（关闭 `#156` 遗留）通过 Windows CI `IUIAutomation` 客户端测试；
- [ ] 新增解析器（`text_area`、`dock_layout`、`terminal_vt` 等）均配 libFuzzer 目标并通过 CI 冒烟；
- [ ] `apps/binary-viewer` 达成 `01-reference-apps.md` §4 全部自动化指标（4 GB 映射跳转 ≤ 16 ms、100 万行后台排序不阻塞 UI、反汇编与交叉引用、1000 块 CFG 60 Hz、DockSpace 多窗保存恢复）。

### Phase 6 DoD（`0.6`）
- [ ] `RFC-0022`、`ADR-0019`、`ADR-0022`、`RFC-0024` 均为 `Accepted`；
- [ ] `T4S-GPU-01` 全部定案项（B-01–B-10，含 B-07 方案 C 的 `LnvGpuCaps::size` 与 B-10 跨后端实测对齐）落地并刷新 ABI 基线；GPU 扩展（深度/模板、反向 Z、MSAA、Cube、`2D_ARRAY` 渲染目标、计算、间接绘制）在 D3D11/D3D12/Vulkan/Metal 四后端通过一致性测试；
- [ ] D3D12 后端完成（含 DXIL 工具链、自动屏障、Flip Model、设备丢失恢复、R-13 嵌入契约 `gpu_d3d12.h` 与视频零拷贝），CI WARP 与本机硬件测试及四后端 Golden 通过，关闭开关时零链接；
- [ ] `Render3D`（6a–6f）、`Scene3D`、`Lunivect::Ext::GltfImport`（`cgltf` + OBJ，含 `fuzz_gltf`/`fuzz_obj` CI 冒烟通过）与 `Viewport3D` 全部交付，关闭开关时零链接；
- [ ] `apps/model-viewer` 与 3D 基准（`B-R3D-MODEL`、`B-R3D-VOXEL`）跑通，`01-budget.md` §5 3D 性能预算完成实测校准。

### Phase 7 DoD（`0.7`）
- [ ] `ADR-0020` 与 `RFC-0025` 均为 `Accepted`；
- [ ] OpenGL ES 3.0 / 桌面 GL 3.3 共用后端交付（含 `shaderc` GLSL ES 300 / GLSL 330 输出、能力位诚实上报、`gpu_gles3.h` 嵌入契约），Linux CI（Mesa llvmpipe）全量测试与 2D/3D 子集 Golden 通过，关闭开关时零链接；
- [ ] 多点触控手势（Pinch/Rotate/Swipe）与 `ScrollView`/`ListView` 触摸拖拽惯性滚动（`T7-TOUCH-01`）交付并通过单测与零分配检查；
- [ ] Android 完整平台适配（`GameActivity`、IME、软键盘高度/类型、方向/触觉、多点触控、安全区、生命周期、`AFontMatcher`/ICU4C 断行、AAudio、`AMediaCodec` Vulkan/GLES 双路径与驱动回退、**Prefab AAR**）CI 交叉编译与 `shared.exports` 全绿；
- [ ] iOS 完整平台适配（`UIKit`、Metal、IME、软键盘高度/类型、方向/触觉、安全区、生命周期、`AVAudioSession`/`VideoToolbox`、**`PrivacyInfo.xcprivacy`**、**`XCFramework` + SwiftPM `Package.swift`**）在 macOS CI 交叉编译与 Simulator 冒烟通过（若无真机按 Tier 2 在 Release Notes 明示）；
- [ ] 非 Windows 平台无障碍桥接（`T7-A11Y-01`：macOS `NSAccessibility`、iOS `VoiceOver`、Android `TalkBack`）在 CI 通过自动化单测与交叉编译（Linux `AT-SPI2` 延后 1.1 并明示）；
- [ ] Windows ARM64 构建、NEON 路径、测试与 SDK 打包在 CI 通过；
- [ ] 低端设备兼容性探针与 `tests/soak/` 长稳冒烟通过 CI 自测，并在必选 M1-Low 低端 Android 真机完成验证与报告归档（其余建议/可选硬件未到位时签署例外或按范围明示）。

### Phase R（`1.0.0` 发布）DoD（对齐 `ROADMAP.md`）
- [ ] 1.0 扩大后全部稳定模块标注 `@stability stable`，`specs/abi-1.0.json` 与 CI ABI 门禁全绿，全平台 SDK（Win x64/ARM64、Linux x64、macOS arm64 含 Release CI、Android Prefab AAR、iOS `XCFramework`/SPM）、`pkg-config`（`.pc`）与合并发行版通过外部消费与三桌面可复现构建校验；
- [ ] 全量 fuzz 目标（原 27 目标 + Phase 5–7 新增目标）满足 G-07 四项标准，合并报告判定 `PASS`；
- [ ] 免费安全工具组合（G-07 长时 fuzz + Sanitizer + CodeQL + OpenSSF Scorecard + OSV-Scanner + `clang-tidy` + MSVC `/analyze` + `SECURITY.md` + `T5-QA-01` Gemini 审查闭环）完成且高危问题清零；
- [ ] 全量 `THIRD_PARTY_NOTICES.txt`/SBOM（含 Phase 5–7 新依赖，版权人 `cux-rn`）、品牌资产收尾（`KI-006`/`KI-007`）、`CONTRIBUTING.md` DCO 与反向域名 `app-id` 完成（既有法律终审与 `KI-001` 已于 2026-12-14 完成）；
- [ ] 四平台应用上架指南（全部规则带核验日期与官方出处，含 iOS `PrivacyInfo.xcprivacy`）、跨平台打包工具（含自测与 LGPL 拦截）与 Lunivect 发布制品 GitHub Artifact Attestations 全部交付验真；
- [ ] 全量文档（API 参考、教程、排障手册、`SUPPORT.md`、`SKILL.md`/`llms.txt`/`llms-full.txt`、迁移指南、`feature-matrix.md`）齐备且 CI 编译/链接/标识符校验全绿；
- [ ] 负责人完成 15 项实机/硬件验收（或签署明示例外）并最终签字，`v1.0.0` 正式发布。

---

## 8. 查漏核对与任务归口（`17-gaps.md` 全量 27 项，`T5-PLAN-02`）

> 外部查漏报告 `17-gaps.md` 基于 1.0 扩大范围前的 Phase 4S 快照撰写。下表逐条核对全部 27 项在扩大后任务书中的处置状态：**已覆盖**、**已补入既有任务**、**新增 1.0 任务**或**延后 1.0 之后（附理由）**，确保无遗漏、无悬空。

| # | `17-gaps.md` 条目 | 归口处置 | 对应任务 / 阶段 | 说明与延后理由 |
|---:|---|---|---|---|
| 1 | 常用基础表单控件（`ComboBox`/`TextArea`/`Toast`/`SpinBox`/`DatePicker`/`ColorPicker`） | **部分已覆盖 + 补充 + 部分延后** | `T5-UI-05`（1.0）；`DatePicker`/`ColorPicker`（1.x） | `TextArea`/`ComboBox`/`Toast` 已由 `RFC-0023` 与 `T5-UI-05` 覆盖；`SpinBox` 补入 `T5-UI-05`（附 `RFC-0023` 增量修订）；`DatePicker` 依赖本地化日期格式、`ColorPicker` 为非阻塞复合控件，留 1.x |
| 2 | 富文本展示与编辑（`RichText`） | **拆分为 1.0 补入 + 1.x 延后** | `T5-UI-05`（只读 `RichText`）；1.x（富文本编辑） | 只读 `RichText`（内联样式 span + 可点击链接）补入 `T5-UI-05`；可编辑富文本复杂度高，1.0 以 `TextArea`/`CodeEditor` 满足编辑需求，编辑态富文本留 1.x |
| 3 | 数据可视化 / 图表控件 | **延后 1.x** | 1.x（独立扩展 `Lunivect::Ext::Charts`） | 1.0 已有 `Canvas` 与音视频专用 `WaveformView`/`SpectrumView`；通用图表样式分化大，放 1.x 独立扩展避免膨胀核心库 |
| 4 | 3D、D3D12 与 OpenGL ES 3 RHI 前置能力与规范 | **已覆盖** | `T4S-GPU-01`（#216）、`RFC-0022`（#218）、`ADR-0019`（#219）、`T6-*`、`T7-ADR-01`、`T7-GPU-01`、`TR-ADR-01` | 全部 RHI 前置阻塞与 3D/D3D12/GLES3 路线已立项并进入实现；1.0 最终 `stable`/`experimental` 边界由 `TR-ADR-01` 裁定 |
| 5 | **多格式剪贴板（图片、HTML、文件列表、自定义 MIME）** | **新增 1.0 任务** | `T5-RFC-02` → `T5-PLAT-01` | 基于 SDL3 `SDL_SetClipboardData`/`SDL_GetClipboardData` 提供通用 MIME 字节与图片便捷接口，设输入尺寸上限 |
| 6 | **对外系统级拖放（Outgoing Drag & Drop）** | **新增 1.0 任务** | `T5-RFC-02` → `T5-PLAT-01` | 支持发起 OS 级文本/文件与跨原生窗口拖放，与 `T5-UI-07` `DockSpace` 跨窗拖放协作 |
| 7 | 系统托盘（Tray）与系统原生通知 | **拆分为 1.0 补入 + 1.x 延后** | `T5-PLAT-01`（可选托盘）；1.x（原生通知） | 托盘可直接封装 SDL3 `SDL_CreateTray`；系统原生通知强耦合各平台权限与打包身份，留 1.x |
| 8 | **多窗口管理元数据、跨屏行为与 macOS 原生菜单栏** | **新增 1.0 任务（含 macOS `NSMenu`）+ 独立渲染线程延后** | `T5-RFC-02` → `T5-PLAT-01`；1.x（独立渲染线程） | 窗口位置、最小/最大尺寸、窗口图标、置顶、父子/模态所有权、混合 DPI 与 **macOS 原生全局 `NSMenu`**（依 2026-12-19 负责人 OQ-1 方案 B 决定）均在 1.0 `T5-PLAT-01` 交付（macOS CI 自动化与真机交互验收分开标注）；多窗口独立渲染线程（`KI-026`）留 1.x 防破坏现有单线程渲染不变量 |
| 9 | 移动端平台后端与移动特有集成（Android/iOS、安全区、软键盘、方向、触觉、`AFontMatcher`） | **已覆盖并补细项** | `T7-RFC-01`、`T7-AND-01`、`T7-IOS-01` | 原任务书已覆盖 `GameActivity`/`UIKit`/安全区/IME/`AFontMatcher`；本 PR 显式补充软键盘弹出高度与输入类型提示、屏幕方向控制与触觉反馈 |
| 10 | **多点触控高级手势与触控惯性滚动** | **新增 1.0 任务** | `T7-RFC-01` → `T7-TOUCH-01` | 补齐 Pinch/Rotate/Swipe 手势识别（接入 `Viewport3D`）与 `ScrollView`/`ListView` 触摸拖拽+惯性滑行/回弹，满足移动端与精密触控板基线 |
| 11 | **非 Windows 平台无障碍桥接（macOS / iOS / Android / Linux）** | **新增 1.0 任务 + Linux 延后** | `T7-RFC-01` → `T7-A11Y-01`（macOS/iOS/Android）；1.1（Linux `AT-SPI2`） | macOS `NSAccessibility`（Tier 1 必需）、iOS `VoiceOver`、Android `TalkBack` 在 1.0 交付并配 CI 自动化单测；Linux `AT-SPI2` 需 D-Bus 外部守护进程与无头 CI 评估，延后 1.1 并在 Release Notes 诚实说明 |
| 12 | 系统偏好自动跟随（高对比度、强调色、减少动画） | **新增 1.0 任务** | `T5-RFC-02` → `T5-PLAT-01` | UI 与 Animation 承接接口已就绪，由 `T5-PLAT-01` 补齐 OS 查询与变更事件并在 `App` 自动联动 |
| 13 | `TextField` 内置右键上下文菜单、IME Reconversion 与真实 IME 验收 | **拆分为 1.0 补入 + 已覆盖 + 1.x 延后** | `T5-UI-05`（右键菜单）；`TR-VAL-01`（真实 IME）；1.x（Reconversion） | `TextField`/`TextArea` 右键菜单补入 `T5-UI-05`；多平台真实 IME 验收已在 `TR-VAL-01`；Reconversion 依赖平台私有输入法协议细节，延后 1.x |
| 14 | 内置字符串本地化与翻译资源机制 | **拆分为 1.0 补入 + 1.x 延后** | `T5-PLAT-01`（OS Locale 查询）+ `T5-UI-05`（内置字符串覆写表）；1.x（`.ftl`/`.po` 与复数） | 1.0 解决系统 Locale 查询与内置 UI/无障碍文案硬编码覆写；完整翻译格式与 ICU 复数引擎沿用 `RFC-0015` OQ-4 决定留 1.x |
| 15 | 本地化日期、时间、数字与货币格式化 | **延后 1.x** | 1.x（轻量 OS 桥接扩展） | 避免将庞大 ICU 区域数据引入 `Lunivect::Core`，1.0 保持 C-locale `lnv_parse_f64`/`lnv_format_f64` |
| 16 | RTL 自动方向推导与全控件 RTL Golden | **补入 1.0 任务** | `T5-PLAT-01`（系统默认方向）+ `T5-UI-05`（全控件 RTL Golden） | 补齐系统默认文字方向推导及 `TextField`/`TabView`/`SplitView`/方向图标的独立 RTL Golden 回归 |
| 17 | **运行时 UI 调试工具（`Lunivect::Inspect`）与统一 CLI（`lunivect`）** | **拆分为新增 1.0 任务 + 1.x 延后** | `T5-RFC-02` → `T5-DEV-01`（`Inspect`）；`TR-DIST-01`（`pack`）；1.x（统一 CLI） | 1.0 交付可编译期裁剪零链接的 `Lunivect::Inspect` 叠加层与快照；`lunivect new/doctor` 统一脚手架 CLI 留 1.x |
| 18 | **包管理与移动端分发格式（`pkg-config`、Prefab AAR、XCFramework/SPM、vcpkg/Conan、`LNV_DEPS_PROVIDER`）** | **补入 1.0 任务 + 发布后跟进** | `T7-AND-01`（Prefab AAR）、`T7-IOS-01`（`XCFramework`/SPM）、`TR-ABI-01`（`pkg-config` `.pc`）；1.0.x（vcpkg/Conan）；1.x（`LNV_DEPS_PROVIDER`） | `.pc`、Prefab AAR、`XCFramework` + `Package.swift` 在 1.0 必交并过 CI 消费验真；vcpkg/Conan 官方源提交须依赖已发布的 `v1.0.0` Tag 与归档哈希，紧随 1.0.x 提交；`LNV_DEPS_PROVIDER` 留 1.x |
| 19 | 扩展范围文档/示例缺口与 `.clang-format` | **补入 1.0 任务** | `T5-SEC-02`（`.clang-format`）+ `TR-DOC-01`（教程、示例与排障手册） | `.clang-format` 在 Phase 5 早期入库；新模块教程、最小示例与排障手册在 `TR-DOC-01` 全部过 CI 编译检查 |
| 20 | `SECURITY.md` 占位缺漏洞报告渠道 | **已关闭** | PR `#222`（已合入 `main`）；`TR-SEC-02` 复核 | `SECURITY.md` 已正式发布 GitHub Private Vulnerability Reporting 渠道，不再阻塞 |
| 21 | 二进制/制品签名、macOS 公证与自动化 `release.yml` | **已覆盖（不强制付费证书）** | `TR-DIST-01` + `TR-REL-01` | 1.0 交付 `release.yml` 与免费 GitHub Artifact Attestations（`gh attestation verify`）及四平台上架指南；付费 Authenticode/Apple Developer ID 证书不作为个人开发者 1.0 门槛，在 Release Notes 明示 |
| 22 | 长期支持（LTS）与版本维护周期策略 | **补入 1.0 任务** | `TR-DOC-01` / `TR-REL-01`（新增 `SUPPORT.md`） | 1.0 发布前定稿 `SUPPORT.md`（1.0.x 维护窗口、安全补丁回移规则与最低 OS/编译器淘汰通知期）并请负责人确认 |
| 23 | CI 平台与构型覆盖缺口（macOS Release、Linux/macOS 可复现、iOS、D3D12、GLES3、Win ARM64、Linux arm64） | **部分已覆盖 + 补入 1.0 任务 + 可选延后** | `T6-GPU-02`、`T7-GPU-01`、`T7-IOS-01`、`T7-WIN-01`、`TR-ABI-01`（补 macOS Release 与 Linux/macOS 可复现）；1.1（Linux arm64 可选） | D3D12/GLES3/iOS/Win ARM64 已在各对应任务入 CI；`TR-ABI-01` 显式补齐 macOS Release 与三桌面可复现校验；Linux arm64 视免费 runner 可用性留 1.0 可选或 1.1 |
| 24 | 真机与多厂商 GPU 硬件覆盖不足 | **已覆盖（分级与例外机制）** | §5.3 + `T7-COMPAT-01` + `TR-VAL-01` | 按个人开发者现实条件维持 §5.3 B 三档分级（必选仅 1 台 M1-Low Android，R2/R3 建议，iOS/Mac/Win ARM64 可选），暂缺硬件签书面例外并在 Release Notes 诚实标注 |
| 25 | 自动化性能回归与长稳测试（`tests/soak/`） | **补入 1.0 任务** | `T7-COMPAT-01`（`tests/soak/`）+ `TR-ABI-01`（定时非墙钟回归工作流） | 新增 `tests/soak/`（CI 短时冒烟 + 8–24 h 手动长稳）；因托管 CI 墙钟易抖动，定时工作流侧重零分配/零泄漏断言，墙钟性能门槛以 `TR-VAL-01` 参考机为准 |
| 26 | **静态分析与依赖漏洞自动扫描（CodeQL、Scorecard、OSV、`clang-tidy`、MSVC `/analyze`）** | **部分已覆盖 + 新增 1.0 任务** | `T5-SEC-01`（PR `#220`，CodeQL + Scorecard）+ **`T5-SEC-02`**（OSV-Scanner + `clang-tidy` + MSVC `/analyze`） | 在 `#220` 基础上由 `T5-SEC-02` 补齐 `docs/security/01-threat-model.md` 承诺的全部三项静态/依赖扫描门禁 |
| 27 | **外部法律/合规阻塞项 + `CONTRIBUTING.md` DCO + iOS `PrivacyInfo.xcprivacy`** | **已有阻塞已闭环 + 补入 1.0 任务** | PR `#215`（商标/法律终审已完成）；**`T5-SEC-02`**（`CONTRIBUTING.md` DCO）；**`T7-IOS-01` + `TR-DIST-01`**（iOS `PrivacyInfo.xcprivacy`） | `KI-001` 与既有法律终审已于 2026-12-14 闭环；`CONTRIBUTING.md` DCO/MIT 入站授权条款归 `T5-SEC-02`（请负责人确认措辞）；iOS `PrivacyInfo.xcprivacy`（含 Required Reason API 实查清单）随 `T7-IOS-01` XCFramework 与 `TR-DIST-01` 打包模板一并交付 |
