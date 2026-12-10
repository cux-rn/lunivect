# 任务书 · Phase 4（Animation 时间线、Windows UIA 无障碍、LSP、背景视频、Game2D、Lunivect Rhythm 与 Opus 迁移完成）

> 版本：v1.0 **已审定（2026-12-10，Claude）** · 起草：Neon · 审定：Claude（首席架构师；负责人 2026-12-04 授权决定开发方向）· 执行：Neon · 审查：Claude 或 GPT/Codex（AGENTS.md §3）
> 输入：`ROADMAP.md` 的 Phase 4 条目与 Phase 4 DoD、`DECISIONS.md`、`docs/rfc/0010-animation-api.md`、`docs/ui/01-ui-object-model.md` §11、`docs/layout/02-compiler-pipeline.md` §7、`docs/multimedia/01-time-and-clocks.md`、`03-media.md`、`04-game2d-and-rhythm.md`、`docs/validation/01-reference-apps.md` §1–§3、`docs/poc/01-poc-plan.md`（PoC-8、PoC-9）、`docs/adr/0004-platform-sdl3-then-native.md`（决策 7）、`docs/adr/0008-media-backends.md`。
> 使用方式与 Phase 1–3 任务书相同：审定后同步任务表至 `TASKS.md`，按编号领取，开始前将状态改为 `in progress (<名字>, 日期)`；完成后附 PR 与验收清单。**验收标准中的每一条都必须可由 CI 或脚本复现**，人工/硬件验收项单独标注。**所有 RFC 在状态转为 `Accepted` 之前不写实现代码；所有新增运行时依赖在 ADR 获批之前不入库；本任务书不预设或决定任何公共 API 签名。**

---

## 0. 方向与取舍

Phase 4 在 Phase 3（Audio、Media 音频、扩展控件、Layout v1）基础上，补齐**时间线动画、无障碍、编辑器语言服务、背景视频、2D 游戏与高刷音游链路**，并完成 **Lunivect Rhythm** 与 **Opus 迁移** 两项端到端验证：

1. **先 PoC / ADR / RFC，后代码**：
   - 高精输入时间戳（`PoC-8`）与硬件视频零拷贝（`PoC-9`）先以最小验证确立平台 API 实测事实，再敲定 `ADR-0008` 及对应 RFC；
   - 涉及公共 API 的 5 份规范（`RFC-0016`–`0020`）均只在本任务书列出“必须决定的事”，待逐份审查转为 `Accepted` 后才编写实现代码。
2. **严守模块隔离与零链接红线**：
   - `Media`（含新增视频路径）与 `Game2D` 保持严格可选模块：关闭 `LNV_ENABLE_MEDIA` 时，GUI 应用二进制不得链接任何视频框架/解码库符号；关闭 `LNV_ENABLE_GAME2D` 时零 Game2D 符号链接；
   - `Game2D` 不拥有独立 GPU 管线，全部 2D 渲染经 `Render2D` 提交（`04-game2d-and-rhythm.md` §1）；
   - `lnvl-ls`（LSP）直接复用 `Lunivect::LayoutSyntax`（`src/layout/syntax/` + `src/layout/sema/`），零图形依赖、零运行时 Lua，不维护第二套解析器（`02-compiler-pipeline.md` §1）。
3. **音游时间解耦强制规则（`04-game2d-and-rhythm.md` §2）**：
   - 严禁用“每帧固定移动 N 像素”驱动下落音符；歌曲时间来源于音频内容时钟 `C`，音符位置按预测呈现时刻 `t_present` 计算，判定按保留操作系统原始时间戳的输入边沿计算；
   - 按 `ADR-0004` 决策 7，精确时间戳采用独立 Raw Input / HID 线程（先经 `PoC-8` 验证），Phase 4 桌面窗口仍继续使用 SDL3 后端。
4. **Windows 无障碍先打通真实屏幕阅读器闭环**：
   - Phase 4 聚焦 Windows UI Automation（UIA）平台桥，覆盖 Gallery 全部已有控件（含 Phase 2 基础控件与 Phase 3 扩展控件），修复 Phase 3 遗留的语义树缺口（如 `KI-050` `SplitView` 分隔条语义节点、`TabView` 逐页签语义暴露）；macOS NSAccessibility / Linux AT-SPI 留后续阶段（需求审查 R-15）。
5. **Opus 迁移依赖负责人决策（`DECISIONS.md` R-18）**：
   - Opus 为负责人的独立项目，其仓库位置、迁移方式与启动时机仍由负责人决定；在负责人确定外部仓库迁移方案前，框架侧的“背景视频同步 + Storyboard 联动 + osu! 只读解析边界”先在本仓库 `apps/player-demo` 与对应单元测试中闭环验证。
6. **Phase 4S（1.0 稳定化，R-01）已决定插入**（负责人 2026-12-10 决定，见 `DECISIONS.md`）：
   - Phase 4 完成后进入 Phase 4S，在 Phase 4S 中冻结 1.0 范围模块的 API/ABI、补齐文档与 SDK、做安全审计；1.0 在 Phase 4S 结束时发布，Phase 5 及以后顺延。
   - Phase 4 内的接口仍保持 `@stability experimental`，不在 Phase 4 内提前冻结 ABI；哪些模块进入 1.0 稳定范围，由 Phase 4S 任务书逐项确定。
7. **并发约束**：同一时间活跃开发的模块不超过 3 个；等待审查的 PR 最多 3 个（AGENTS.md §3 第 7 条）。

---

## 1. 通用规则

Phase 1 任务书 §0、Phase 2 任务书 §1、Phase 3 任务书 §1 的 1–14 条全部适用，另加：

15. **GPU 设备丢失与零拷贝视频帧恢复**：使用 D3D11/Vulkan/Metal 零拷贝视频解码帧的路径必须响应 `LNV_EVENT_GPU_DEVICE_LOST` / `_RESTORED`：设备丢失时播放器安全暂停并释放 GPU 句柄，恢复后重建解码器并从当前位置精确 Seek 续播（`03-media.md` §9），无悬挂 GPU 句柄或 UAF。
16. **不可信媒体/协议/资源包输入必配 fuzz 与硬上限**：视频容器/字幕解析器（SRT/WebVTT，白名单标签）、LSP JSON-RPC 帧与消息解析器、`.lnvpak` 资源包解析器及 osu! 谱面只读解析器均须设严格尺寸/深度/条目上限，并配 libFuzzer 目标接入 CI 60 s 冒烟。
17. **UIA COM 与线程契约**：Windows UIA Provider 须正确处理 COM 引用计数、MTA/STA 跨线程查询与窗口销毁时的 `UiaReturnRawElementProvider` / `UiaDisconnectProvider` 清理，严禁持有悬空 `LnvUi*` 或阻塞 UI 属主线程，须在 ASan 下通过生命周期与并发查询压力测试。
18. **Lunivect Rhythm 版权与原创约束（`04-game2d-and-rhythm.md` §5）**：玩法、视觉、音效、谱面及内置曲目必须 100% 原创或使用可核验的明确许可素材，严禁复刻任何现有音游界面或分发第三方版权资源；osu! 谱面导入仅作为“只读导入用户本机目录”功能提供。

尺寸估计：S ≈ 1–3 天、M ≈ 1–2 周、L ≈ 2–4 周（仅用于排序）。

---

## 2. 执行顺序与依赖图

```
Phase 4 准备（PoC + ADR + RFC，每批活跃模块 ≤ 3）：
  T4-RFC-01 (RFC-0016 Animation 时间线) ─────────────────────────> T4-ANIM-02 ───────────────────────────────────┐
  T4-RFC-02 (RFC-0017 无障碍 UIA 增补)  ─────────────────────────> T4-A11Y-01                                    │
  T4-ADR-02 (ADR-0017 LSP/Game2D 依赖)  ──┬──────────────────────> T4-LSP-01                                     │
                                          │                                                                      │
  T4-POC-02 (PoC-9 视频零拷贝) ──> T4-ADR-01 (ADR-0008 转 Accepted)                                              │
                                          └──> T4-RFC-04 (RFC-0019 Media 视频) ──> T4-MED-02 ──┬─> T4-MED-03 ────┼─> T4-VAL-03
                                                                                               └─> T4-MED-04 ────┘   (Opus 迁移收尾)
  T4-POC-01 (PoC-8 Raw Input/音游链路) ─> T4-RFC-03 (RFC-0018 精确时间戳) ──┬─> T4-PLAT-04 ──────────────────┐
                                                                            └───────────┐                    │
  T4-ADR-02 ────────────────────────────> T4-RFC-05 (RFC-0020 Game2D + .lnvpak 规范) ───┴─> T4-G2D-01 ───────┴─> T4-VAL-02 (Lunivect Rhythm)
                                                                                                             └─> T4-BENCH-04
```

建议批次（每批严格 ≤ 3 个活跃模块）：

| 批次 | Neon（主要执行） | Claude（架构与审查） | 负责人 |
|---|---|---|---|
| 0（验证与规范） | `T4-POC-01`（PoC-8）与 `T4-POC-02`（PoC-9，含 Windows Server runner MF 编解码实测）；随后按依赖起草 `T4-ADR-01`（修订 ADR-0008）、`T4-ADR-02`（ADR-0017）及 `RFC-0016`–`0020`（含 `specs/lnvpak-format.md`） | 逐份审定任务书、PoC 结论、ADR 与 RFC（决定依赖与公共 API） | 确认 Opus 仓库/迁移方案、Phase 3 遗留硬件/体验验收、确认 R-01（Phase 4S）是否插入 |
| 1 | `T4-ANIM-02`（Animation 时间线/Storyboard）；`T4-A11Y-01`（Windows UIA，PR 1 先验证 CI 客户端测试可行性）；`T4-LSP-01`（`lnvl-ls` LSP） | 审查 | — |
| 2 | `T4-MED-02`（Windows MF + D3D11 零拷贝 + 软解回退 + `LnvMediaPlayer` + 设备丢失恢复）；`T4-PLAT-04`（独立 Raw Input/HID 精确时间戳）；`T4-G2D-01`（Game2D 核心，只依赖 `RFC-0018`/`RFC-0020`，可与 `PLAT-04` 并行） | 审查 | Windows 讲述人 / NVDA 对 Gallery 全部控件的真实操作验收 |
| 3 | `T4-MED-03`（SRT/WebVTT 字幕 + `VideoView` 控件）；`T4-MED-04`（macOS / Android / Linux 视频路径） | 审查 | 1080p60/4K60 硬件视频播放观感与色彩对照 |
| 4 | `T4-VAL-02`（Lunivect Rhythm 原创 4K 音游与谱面编辑器）；`T4-BENCH-04`（Phase 4 基准套件，含 LSP 20 ms 本机 Release 报告） | 审查 | Rhythm 240 Hz 可玩性、校准与延迟实机验收 |
| 5 | `T4-VAL-03`（Opus 迁移完成：背景视频、Storyboard 联动、osu! 本机目录只读导入、72 小时长稳；或依负责人决定在外部 Opus 仓库实施） | 审查；核对 Phase 4 DoD | Opus 迁移最终验收与 72 小时长稳实机确认 |

---

## 3. 前置 PoC、ADR 与 RFC（均在审定转 `Accepted` 后才进入实现）

### 3.1 前置 PoC（验证平台事实，不改公共 API）

| ID | 编号 | 内容 | 验证目标与退出标准 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T4-POC-01 | PoC-8 | 精确输入时间戳与音游时间链路（`docs/poc/01-poc-plan.md`、`ADR-0004` 决策 7） | 在 Windows 上对比独立 Raw Input / HID 线程时间戳与主线程事件时间戳（含主线程人为卡顿 30–50 ms 场景），实测输入时间戳 → 音频内容时钟映射抖动与 240 Hz 渲染帧时间稳定性，产出 `docs/poc/results/poc-8.md` | — | S |
| T4-POC-02 | PoC-9 | Media Foundation + D3D11 NV12 零拷贝硬解（`docs/poc/01-poc-plan.md`、`03-media.md` §2/§6） | 在 Windows 本机与 GitHub Windows Server CI runner 上分别实测 MF Source Reader 可用编解码器范围及 `IMFDXGIDeviceManager`（D3D11）零拷贝输出 NV12 纹理 → 双 SRV（R8 + R8G8）→ YUV→RGB 着色器渲染，记录首帧时间、设备丢失恢复行为与软件回退路径，产出 `docs/poc/results/poc-9.md` | — | S |

### 3.2 ADR 草稿（依赖与架构决策）

| ID | 编号 | 内容 | 必须决定的事 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T4-ADR-01 | ADR-0008（修订转 Accepted） | Media 视频后端与可选动态 FFmpeg 边界 | 基于 `PoC-9` 实测结果定案：1) **各平台软解回退与 Linux 基线**：Windows MF、macOS VideoToolbox、Android MediaCodec 均自带软解，但 Linux 仅有可选动态加载 LGPL FFmpeg（`LNV_MEDIA_FFMPEG`），必须决定是否内置一个免专利费软件解码器（例如 `dav1d`，BSD-2，AV1）及对应解封装器（WebM 或 MP4 子集），还是明确规定 Linux 无 FFmpeg 时视频不可用并在能力查询中返回 `UNSUPPORTED`；2) **CI 测试视频方案**：确定测试视频的编码与容器格式，保证所有 CI runner（Windows Server / Linux / macOS）不额外安装软件、不碰专利编解码器即可解码并通过打开→首帧、1000 次精确 Seek 与色彩矩阵 Golden（Windows Server runner 的 MF 覆盖由 `PoC-9` 实测）；3) **跨图形 API 零拷贝矩阵**：明确列出哪些“解码 API × RHI 后端”组合走零拷贝及各自互操作机制（例如 MF D3D11 × D3D11、MF D3D11 × Windows Vulkan 外部内存/共享句柄、VideoToolbox × Metal `CVMetalTextureCache`、Android `AHardwareBuffer` × Vulkan），其余组合一律回退至 CPU 拷贝上传；4) 专利边界与 `LNV_ENABLE_MEDIA=OFF` 零链接守卫 | T4-POC-02 | S |
| T4-ADR-02 | ADR-0017 | LSP JSON-RPC 传输、字幕/资源包与 Game2D 可选扩展依赖选型 | 评估 `lnvl-ls` 的 JSON-RPC 解析（自研受限 C17 JSON 解析器 vs MIT 轻量库，确保 `tools/` 零重依赖且可 fuzz）、Game2D 可选 2D 物理扩展（`04-game2d-and-rhythm.md` §1 提及的 Box2D v3 MIT 候选——明确 Phase 4 是否仅预留扩展位而不默认入库）、以及 ASS/SSA 字幕边界（Phase 4 内置仅 SRT/WebVTT，libass 留作可选扩展） | — | S |

### 3.3 RFC 草稿（公共 API，从 0016 编号，每份一个 PR）

> **强制规则**：下表只列出每份 RFC 必须决定的公共 API 边界与问题，**不在本任务书中提前决定任何函数名、结构体字段或枚举值**。

| ID | 编号 | 内容 | 必须决定的事 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T4-RFC-01 | RFC-0016 | Animation 时间线（Storyboard）公共 API（扩展 `RFC-0010`） | 不可变/构建器式 Storyboard 对象与嵌套子时间线（并行/串行/偏移/循环/反向）；多轨道编排与标记事件（Marker）触发契约（含 Seek/变速跳过与 `generation` 重置语义）；与音频内容时钟（`LnvAudioPosition` / `LnvClockMap`）的外部驱动接口（保持 Animation 不直接读系统时钟的原则）；句柄标签（若需新增）与稳态零分配契约 | — | M |
| T4-RFC-02 | RFC-0017 | 无障碍平台桥与语义树增补（扩展 `RFC-0011` §11） | 语义树对“虚拟子语义节点”的表达能力（解决 `KI-050` `SplitView` 分隔条 `LNV_ROLE_SPLITTER` 与 `TabView` 逐页签节点、`ListView` 集合大小/位置信息）；语义增量变更事件（焦点、值、状态、结构、实时区域）的订阅/推送 SPI；App/Platform 与 UIA 桥的挂载与窗口销毁生命周期契约；嵌入式宿主禁用或接管无障碍桥的开关 | — | M |
| T4-RFC-03 | RFC-0018 | 精确输入时间戳与 Raw Input 通道（扩展 `RFC-0002`） | 按 `ADR-0004` 决策 7 与 `PoC-8` 结果定义高频/低延迟键盘（及可选手柄）输入通道的开启/关闭方式、时间戳域保证（单调时钟域对齐与回退语义）、主线程忙时事件缓冲上限与溢出策略、以及无 Raw Input 平台（Linux/macOS/Host）的降级与能力查询字段 | T4-POC-01 | S |
| T4-RFC-04 | RFC-0019 | Media 视频解码、`LnvMediaPlayer`、字幕与 `VideoView` 公共 API（扩展 `RFC-0013`） | 视频轨道描述与能力查询（`codec`/分辨率/位深/硬解支持）；`LnvMediaVideoFrame` 与 GPU 零拷贝纹理导入（**`gpu.h` / `render2d.h` 增补严格以 `ADR-0008` 定下的“解码 API × RHI 后端”零拷贝矩阵为准**）；`LnvMediaPlayer`（音画主从同步、快速/精确/拖动预览 Seek、0.25×–4.0× 速率、轨道切换、设备丢失恢复事件）；SRT/WebVTT 字幕轨数据接口；`VideoView` 控件元数据与归属集合；句柄标签分配与关闭 Media 零链接保证 | T4-ADR-01 | L |
| T4-RFC-05 | RFC-0020 | Game2D 核心模块公共 API 与 `specs/lnvpak-format.md` | `Lunivect::Game2D` 模块边界（`modules.json` 依赖边，只依赖 Core/Image/Render2D/UI 及可选 Audio）；固定步长游戏循环与插值接口；保留 OS 时间戳的输入状态与动作映射表；Sprite/图集/帧动画与批处理提交；Scene/层视差/Camera2D（含世界↔屏幕转换与震动）；TileMap 与 CPU 粒子发射器；2D 碰撞形状（AABB/圆/凸多边形 SAT）与均匀网格查询；异步资源管理与**独立格式规范 `specs/lnvpak-format.md`**（参照 `specs/lnvlb-format.md` 定义版本号、逐字段小端布局、尺寸/条目硬上限与校验和） | T4-ADR-02, T4-RFC-03 | L |

每个 ADR / RFC 转为 `Accepted` 后均在 `DECISIONS.md` 记一行。

---

## 4. 任务清单

### Animation 时间线（设计：`docs/rfc/0010-animation-api.md`、`RFC-0016`）

#### T4-ANIM-02 Animation 时间线（Storyboard 多轨道编排与标记事件）
- **范围**：`include/lunivect/animation.h`、`src/animation/`、`tests/animation/`、`docs/status/feature-matrix.md`
- **交付**：
  - 按已接受的 `RFC-0016` 在 `Lunivect::Animation` 实现 Storyboard、嵌套子时间线（串行/并行/延迟偏移/循环与往返）、多目标属性轨道编排与时间线标记事件（Marker）；
  - 支持由外部内容时钟（如 `LnvAudioPosition`）单调或跳跃驱动（Seek 后按 `RFC-0016` 精确重算全部活跃轨道状态，不重复触发历史标记或按契约触发）；
  - 保持稳态播放零堆分配、`LnvAnimDriver` 活跃状态查询正确联动 `ON_DEMAND` 帧调度。
- **验收**：
  - 自动化（CI）：嵌套 3 层 Storyboard、循环/反向、变速（0.5×/2.0×）、1000 次随机 Seek 与标记事件精确触发单测；稳态推进 10 000 帧计数分配器验证 0 堆分配；ASan/UBSan/TSan 全绿；C17/C++17 双编译与 `shared.exports` 通过。
- **不在范围**：可视化时间轴编辑器 UI（留 Studio / 独立工具）。
- **依赖**：T4-RFC-01 · **尺寸**：M

---

### 无障碍（设计：`docs/ui/01-ui-object-model.md` §11、`RFC-0017`）

#### T4-A11Y-01 Windows 无障碍桥（UI Automation Provider）与语义树完善
- **范围**：`include/lunivect/ui.h`、`include/lunivect/platform.h`、`include/lunivect/app.h`、`src/ui/`、`src/platform/`（`WM_GETOBJECT` 挂钩）、`src/app/`（Windows UIA 桥）、`apps/gallery/`、`tests/ui/`、`tests/conformance/`、`docs/status/feature-matrix.md`
- **交付**：
  - 按已接受的 `RFC-0017` 补齐 UI 语义树能力：支持虚拟子语义节点以解决 `KI-050`（`SplitView` 分隔条 `LNV_ROLE_SPLITTER`）与 `TabView` 逐页签语义节点、`ListView` 集合大小/索引元数据；实现语义增量事件队列（焦点、值、状态、结构变化与实时区域）；
  - 实现 Windows UI Automation（UIA）Provider 桥（`IRawElementProviderSimple`/`Fragment`/`FragmentRoot` 及常用 Control Pattern：`Invoke`/`Toggle`/`Value`/`RangeValue`/`Selection`/`SelectionItem`/`Scroll`/`ExpandCollapse`/`Text` 子集），挂载至 `App`/窗口的 `WM_GETOBJECT` 路径；
  - 补齐 `apps/gallery/` 全部已有控件的可访问名称、角色与键盘可达性。
- **验收**：
  - **PR 1 先行验证（CI 可行性分支）**：首个 PR 仅交付最小 UIA Provider 与一条在 GitHub Windows CI 上运行的 `IUIAutomation` 客户端测试；若 Windows runner 允许 UIA 客户端遍历真实窗口，后续 PR 延续客户端遍历覆盖全部控件（Name/ControlType/State 及 Invoke/Toggle/RangeValue/Selection 模式）；若 runner 桌面/会话限制导致客户端测试无法运行，则切换为**进程内直接调用 Provider COM 接口**完成自动化测试（并在 `KNOWN_ISSUES.md` 记明 runner 限制），其余真机行为由人工验收覆盖；
  - 自动化（CI）：窗口打开/关闭 100 次与动态增删节点下 COM 引用计数归零且 ASan 零泄漏/零 UAF；
  - 人工验收（标注 `manual`）：负责人使用 Windows 讲述人（Narrator）与 NVDA 完整遍历并键盘操作 Gallery 全部控件（Phase 4 DoD）。
- **不在范围**：macOS NSAccessibility、Linux AT-SPI、Android AccessibilityNodeInfo（留 1.x / Phase 7，需求审查 R-15）。
- **依赖**：T4-RFC-02 · **尺寸**：L

---

### Layout 工具链（设计：`docs/layout/02-compiler-pipeline.md` §7）

#### T4-LSP-01 Layout v1 语言服务器 `lnvl-ls`（LSP）
- **范围**：`tools/lnvl-ls/`、`src/layout/syntax/`、`src/layout/sema/`、`tests/layout/`、`tests/fuzz/`、`docs/status/feature-matrix.md`
- **交付**：
  - 新增零图形依赖的独立可执行文件 `tools/lnvl-ls/`（stdio JSON-RPC 2.0，按 `ADR-0017`），直接复用 `Lunivect::LayoutSyntax` 增量解析器与语义分析器；
  - 实现 `02-compiler-pipeline.md` §7 要求的全部 LSP 能力：
    - 实时增量诊断（`LNVL1xxx`–`6xxx`，带 Quick Fix / 编辑距离建议）；
    - 自动补全（来自元数据表的控件、属性、附着属性、枚举值、主题令牌与当前文档组件/参数）；
    - 悬停文档（属性类型/默认值/说明与绑定函数文档）；
    - 跳转到定义（`Component`、`uses` 文件、`id` 与主题令牌）与跨引用重命名（`id`、组件名）；
    - 基于无损 CST 的文档格式化（保留注释与局部风格）、语义高亮（`semanticTokens`）与颜色装饰（`documentColor`）；
  - `fuzz_lnvl_lsp` 覆盖畸形 JSON-RPC 帧与任意编辑序列。
- **验收**：
  - 自动化（CI）：LSP 端到端协议测试套件（启动真实 `lnvl-ls` 子进程，通过 stdio 收发 `initialize`/`didOpen`/`didChange` 增量编辑/`completion`/`hover`/`definition`/`rename`/`formatting`/`semanticTokens`/`documentColor`/`shutdown`），覆盖所有核心能力与错误恢复；仅在非 sanitizer 的 Release 预设设宽松防明显退化上限（如 1 万行增量编辑 ≤ 200 ms，不作为 CI 墙钟性能卡点）；`fuzz_lnvl_lsp` 60 s 冒烟通过且 ASan 零泄漏；
  - 性能目标：1 万行文档增量单字符编辑诊断 ≤ 20 ms 移至 `T4-BENCH-04` 本机 Release 基准报告核验。
- **不在范围**：VS Code 扩展商店上架（仓库内仅可附最小开发期语法/客户端配置说明，上架由负责人决定）。
- **依赖**：T4-ADR-02 · **尺寸**：L

---

### 精确输入时间戳（设计：`docs/adr/0004-platform-sdl3-then-native.md` 决策 7、`docs/multimedia/04-game2d-and-rhythm.md` §2）

#### T4-PLAT-04 独立 Raw Input / HID 精确输入时间戳后端
- **范围**：`include/lunivect/platform.h`、`src/platform/`、`tests/conformance/platform/`、`docs/status/feature-matrix.md`
- **交付**：
  - 按 `PoC-8` 与已接受的 `RFC-0018`，在 Windows 平台实现独立高优先级 Raw Input / HID 采集线程，通过 SPSC 无锁环将带原生单调时钟时间戳的按键边沿送入主循环/输入状态，不受主线程渲染卡顿影响；
  - 在 Linux/macOS/Host 上提供符合 `RFC-0018` 的能力查询与时间戳保留回退路径。
- **验收**：
  - 自动化（CI）：一致性测试验证开启精确通道后的事件顺序、单调性、队列满安全策略、反复开关 100 次无线程/句柄泄漏（ASan/TSan 通过）；Windows 测试在主线程人为阻塞 40 ms 期间注入事件，验证原始时间戳不受主线程延迟污染；
  - 人工/硬件项（标注 `manual`）：实机高频键盘（1000 Hz 轮询率）抖动测量与 PoC-8/Rhythm 外部光电+麦克风延迟对照。
- **依赖**：T4-POC-01, T4-RFC-03 · **尺寸**：M

---

### Media 视频部分（设计：`docs/multimedia/03-media.md`、`ADR-0008`、`RFC-0019`）

#### T4-MED-02 Windows 视频解码（MF + D3D11 零拷贝/软解回退）与 `LnvMediaPlayer` 核心
- **范围**：`include/lunivect/media.h`、`include/lunivect/gpu.h`（仅限 RFC-0019 按 ADR-0008 零拷贝矩阵批准的增补）、`include/lunivect/render2d.h`（仅限 RFC-0019 批准的增补）、`src/media/`、`src/gpu/`、`src/render2d/`、`tests/media/`、`tests/fuzz/`、`docs/status/feature-matrix.md`
- **交付**：
  - 按 `ADR-0008`（Accepted）与 `RFC-0019` 实现 Windows 视频解码后端（Media Foundation Source Reader + D3D11 零拷贝 NV12/P010，其余 RHI 组合按 ADR-0008 矩阵走互操作或 CPU 拷贝上传，硬解失败自动回退软解并上报原因）；
  - 视频色彩管线（BT.601/BT.709/BT.2020 矩阵、有限/全范围、SDR 着色器 YUV→RGB 转换与线性化）及 GPU 设备丢失暂停/恢复重建；
  - `LnvMediaPlayer` 核心：读取/解码独立线程与背压队列（默认 2 s / 64 MB 压缩包上限、4 帧视频环）、以音频内容时钟为主的音画同步、快速/精确/拖动预览 Seek（`generation+1`）、0.25×–4.0× 速率控制与轨道切换；
  - `fuzz_media_video_container` 与 Windows `LNV_ENABLE_MEDIA=OFF` 零链接守卫。
- **验收**：
  - 自动化（CI）：使用 `ADR-0008` 定案的免专利测试视频验证 Windows 路径打开→首帧输出、精确 Seek 随机 1000 次 PTS 误差 ≤ 1 帧、色彩矩阵（BT.601 vs BT.709）离屏 Golden 像素校验、模拟 GPU 设备丢失后恢复续播、`LNV_ENABLE_MEDIA=OFF` 零链接符号检查；`fuzz_media_video_container` 60 s 冒烟通过；
  - 人工/硬件项（标注 `manual`）：本地 1080p60 H.264 硬解 1 小时连续播放（同步误差 P99、零丢帧、首帧 ≤ 150 ms）与 4K60 HEVC 10-bit 色彩对照（硬件支持设备）。
- **不在范围**：视频编码/导出、HDR10 交换链直通与色调映射（Phase 6+）、Storyboard 联动（归 `T4-VAL-03`，播放器不依赖 Animation）。
- **依赖**：T4-ADR-01, T4-RFC-04 · **尺寸**：M

#### T4-MED-03 字幕解析（SRT/WebVTT）与 `VideoView` 控件
- **范围**：`metadata/widgets/`、`include/lunivect/ui_widgets.h`、`src/media/`、`src/ui/`、`apps/gallery/`、`tests/media/`、`tests/ui/`、`tests/fuzz/`、`docs/status/feature-matrix.md`
- **交付**：
  - 内置 SRT / WebVTT 不可信字幕解析器（严格尺寸/条目上限、标签白名单 `<b><i><u>` + 颜色，忽略其余标签），经 `Text` 模块排版并在 `Render2D` 中按音频内容时钟叠加绘制；
  - `VideoView` 控件（挂载 `LnvMediaPlayer` 视频帧，参与 UI 布局、裁剪、圆角与缩放模式）；更新 `metadata/widgets/`、`ids.json`（只追加）并经 `metagen.py` 重生成表/Schema/文档；
  - `fuzz_media_subtitle` 覆盖任意畸形 SRT/WebVTT 输入。
- **验收**：
  - 自动化（CI）：SRT/WebVTT 解析（含 RTL/CJK/恶意未闭合标签）与内容时钟时间区间切换单测、`VideoView` 布局/圆角裁剪三后端离屏 Golden（使用合成视频帧或 ADR-0008 测试视频）、`metagen.py` 与 `check_repo.py` 全绿、`fuzz_media_subtitle` 60 s 冒烟通过。
- **不在范围**：完整 ASS/SSA 卡拉 OK 特效（可选 libass 扩展留后）。
- **依赖**：T4-MED-02 · **尺寸**：S

#### T4-MED-04 macOS、Android 与 Linux 视频解码路径
- **范围**：`src/media/`、`src/gpu/`、`tests/media/`、`tools/checks/check_media_zero_link.py`、`docs/status/feature-matrix.md`
- **交付**：
  - macOS（AVFoundation + VideoToolbox + `CVMetalTextureCache` 零拷贝及软解回退）、Android（`AMediaExtractor` + `AMediaCodec` + `AHardwareBuffer` 按 ADR-0008 矩阵导入 Vulkan 或回退）与 Linux（按 `ADR-0008` 定案路径：内置免专利软件解码器基线或可选动态加载 LGPL FFmpeg `LNV_MEDIA_FFMPEG` 及能力查询）；
  - 三桌面（Windows/Linux/macOS）`LNV_ENABLE_MEDIA=OFF` 零链接守卫与 `MEDIA=ON` 反证检查全覆盖。
- **验收**：
  - 自动化（CI）：在 Linux 与 macOS CI 上按 `ADR-0008` 定案的测试视频跑通打开→首帧、精确 Seek 与色彩矩阵 Golden（若 `ADR-0008` 规定 Linux 无 FFmpeg 时返回 `UNSUPPORTED`，则断言能力查询与错误码，并在启用 FFmpeg 的测试配置上验证解码）；Android 交叉编译与 `shared.exports` 通过；三桌面 `LNV_ENABLE_MEDIA=OFF` 零链接检查全绿；
  - 人工/硬件项（标注 `manual`）：Android 真机与 macOS 真机硬件解码验证。
- **依赖**：T4-MED-02 · **尺寸**：M

---

### Game2D 与验证应用（设计：`docs/multimedia/04-game2d-and-rhythm.md`、`docs/validation/01-reference-apps.md` §2–§3）

#### T4-G2D-01 Game2D 核心模块
- **范围**：`specs/lnvpak-format.md`、`include/lunivect/game2d.h`、`src/game2d/`、`tools/checks/modules.json`、`tests/game2d/`、`tests/fuzz/`、`docs/status/feature-matrix.md`
- **交付**：
  - 按 `RFC-0020` 与 `specs/lnvpak-format.md` 实现独立可选模块 `Lunivect::Game2D`（全部渲染经 `Render2D` 提交，不建独立 GPU 管线）：
    - 固定步长模拟循环 + 插值因子 `alpha`（接入 `CONTINUOUS` 帧调度）；
    - 输入状态与动作映射（直接消费 `LnvEvent` / `RFC-0018` 已有的时间戳字段，Raw Input 精度提升对 Game2D 透明）；
    - Sprite / 图集 / 九宫格 / 帧动画与批处理绘制；
    - Scene、视差层与 Camera2D（位置、缩放、旋转、跟随、震动、世界↔屏幕坐标互转）；
    - TileMap（多层静态实例缓冲 + 视锥剔除）与 CPU 粒子发射器；
    - 2D 碰撞（AABB、圆、凸多边形 SAT）、均匀网格宽相位与点/射线/形状重叠查询；
    - 异步资源加载、引用计数按场景卸载与符合 `specs/lnvpak-format.md`（版本、尺寸/条目硬上限、校验和）的 `.lnvpak` 资源包加载器。
- **验收**：
  - 自动化（CI）：固定步长跨刷新率（60/144/240 Hz）确定性单测、输入边沿时间戳保留测试、Camera2D 坐标往返与视锥剔除测试、SAT 碰撞（含边界切触与退化多边形）测试、Sprite/TileMap/粒子离屏多后端 Golden（D3D11/Vulkan/Metal）、稳态游戏帧零堆分配测试、`LNV_ENABLE_GAME2D=OFF` 零链接检查、`fuzz_lnvpak` 60 s 冒烟通过。
- **不在范围**：GPU 粒子（Phase 6 评估）、内置物理引擎（Box2D v3 作为可选扩展留后）。
- **依赖**：T4-ADR-02, T4-RFC-05, T4-RFC-03（不依赖 `T4-PLAT-04`，可并行开工） · **尺寸**：L

#### T4-VAL-02 Lunivect Rhythm 原创 4K 下落式音游验证应用
- **范围**：`apps/rhythm/`、`tests/apps/`、`docs/validation/`
- **交付**：
  - 原创 4K 下落式音游（`apps/rhythm/`）：严格按 `04-game2d-and-rhythm.md` §2–§5 实现音频内容时钟驱动音符下落、OS 时间戳判定（含长按音符按下/释放独立判定）、可配置判定窗口、自动演奏（Autoplay）统计模式、音频/视觉延迟校准流程（按“音频设备 + 显示器”组合保存校准值）；
  - 内置 ≥ 3 首版权清晰（程序合成或明确原创许可）可玩曲目与原创极简视觉/音效资产；
  - 最小谱面编辑器（时间轴放置/删改单键与长按音符、BPM 变化点、试听与保存）。
- **验收**：
  - 自动化（CI）：离线/自动演奏模式下验证 60/144/240 Hz 同一歌曲时间音符位置误差 `< 1 px`、**对注入的确定性时间戳离线计算**判定时间误差 P99 `< 2 ms`（与 CI 墙钟无关）、音频欠载 = 0、谱面编辑器增删改往返与三后端离屏 Golden / 冒烟通过、退出零对象泄漏；
  - 人工/硬件项（标注 `manual`）：240 Hz 实机 5 分钟高密度谱面（P99 ≤ 4.17 ms、1% Low ≥ 228 FPS、掉帧率 < 0.1%）、连续游玩 1 小时零欠载零崩溃、真实延迟校准体验（可选光电传感器 + 麦克风外测）。
- **依赖**：T4-G2D-01, T4-ANIM-02, T4-PLAT-04 · **尺寸**：L

#### T4-VAL-03 Opus 迁移收尾（背景视频、Storyboard、osu! 只读导入与 72h 长稳）
- **范围**：`apps/player-demo/`（仓库内验证载体）及/或外部 Opus 仓库（待负责人决定）、`tests/apps/`、`docs/validation/`
- **交付**：
  - 在仓库内 `apps/player-demo/` 补齐背景视频同步播放（`VideoView` + `LnvMediaPlayer`）、内容时钟驱动的 Storyboard 背景联动（`T4-ANIM-02`，由应用层编排，不引入 Media → Animation 依赖）、只读 osu! 曲目/元数据目录解析器（不修改原目录、不分发任何素材、带严格尺寸/路径穿越上限与 `fuzz_osu_parser`）及自动化长稳压测模式；
  - 若负责人确定 Opus 外部仓库位置与迁移方案（`DECISIONS.md` R-18），同步完成外部 Opus 迁移闭环并把迁移中暴露的框架缺口逐项回流为 Lunivect 任务。
- **验收**：
  - 自动化（CI）：背景视频与音频内容时钟同步误差断言、Storyboard 随 Seek `generation+1` 正确复位、合成 osu! 目录只读导入与畸形输入 `fuzz_osu_parser` 60 s 冒烟通过、短时长稳压测（离线/模拟数万帧）工作集与对象计数零增长；
  - 人工/硬件项（标注 `manual`）：72 小时真实连续播放零欠载、工作集无增长（`01-reference-apps.md` §3）及负责人对 Opus 最终迁移结果的体验验收。
- **依赖**：T4-MED-02, T4-MED-03, T4-MED-04, T4-ANIM-02, T4-A11Y-01（以及负责人对 Opus 仓库位置的决定） · **尺寸**：M

#### T4-BENCH-04 Phase 4 性能与长稳基准套件
- **范围**：`benchmarks/`、`tools/bench/`、`reports/`
- **交付**：
  - 扩展 `tools/bench/bench.py` 新增 Phase 4 基准套件（符合 `schemas/benchmark-report.schema.json`，继续严格匿名化个人进程与虚拟显示适配器）：
    - `B-LSP-INC`：1 万行 `.lnvl` 增量单字符编辑诊断延迟（本机 Release 报告考核目标 ≤ 20 ms）；
    - `B-G2D-RHYTHM`：240 Hz 模拟高密度音游帧时间 P50/P99/1% Low 与稳态堆分配计数；
    - `B-MEDIA-VIDEO`：本地免版税测试视频首帧时间、精确 Seek 延迟与音画同步误差统计。
- **验收**：
  - 自动化（CI）：新增基准程序作为烟雾测试接入 CTest（不设紧墙钟阈值），`test_bench.py` 补齐 Schema 校验单测；产出本机实测报告入库 `reports/`（未覆盖硬件/平台明确标 `not tested`）。
- **依赖**：T4-LSP-01, T4-MED-02, T4-VAL-02 · **尺寸**：S

---

## 5. 需要负责人的事与待定事项

1. **R-01（Phase 4 之后是否插入 Phase 4S 1.0 稳定化）**：**已决定插入**（负责人 2026-12-10）。Phase 4S 任务书在 Phase 4 主要开发任务完成后起草，由 Claude 审定。
2. **Opus 仓库位置与迁移方式（`DECISIONS.md` R-18）**：决定何时以及如何在外部 Opus 仓库启动迁移（当前处于 `blocked (待负责人决定)`）；在决定前，框架侧验证在 `apps/player-demo/` 中完成。
3. **Phase 3 遗留人工/硬件验收项**：
   - `BITPERFECT` 硬件回采（SPDIF/USB 环回）；
   - 0.5×–2.0× 变速与 ±12 半音变调盲听评估；
   - `apps/player-demo` 核心播放路径体验验收；
   - Phase 2 遗留：Gallery 30 分钟体验验收与 R2 参考设备性能核对（RK-04）。
4. **Phase 4 人工/硬件验收项**：
   - Windows 讲述人（Narrator）与 NVDA 对 Gallery 全部控件的实际交互验收；
   - 1080p60 / 4K60 硬件视频解码 1 小时实机播放与色彩核对；
   - Lunivect Rhythm 240 Hz 实机可玩性、1 小时连续游玩与可选外部光电/麦克风延迟测量；
   - Opus 72 小时连续播放长稳实机验收；
   - 可选：AI 评测集（`T3-AI-02`）外部付费多模型清单与额度决定。
5. **第三方依赖下载与法律边界**：4 GB 以下且许可清晰（MIT/BSD/Apache-2.0/Zlib）的依赖按 `AGENTS.md` §3 第 7 条可由开发直接从官方源拉取并核对 SHA-256；涉及 4 GB 以上下载、专利/法律边界（如可选动态 FFmpeg 配置文档边界）或商店发布仍须负责人确认。

其余技术决策与 ADR/RFC 定稿由 Claude 负责并记入 `DECISIONS.md`（2026-12-04 授权）。

---

## 6. Phase 4 完成定义（DoD，对齐 `ROADMAP.md`）

- [ ] **Animation 时间线**：Storyboard 多轨道编排、嵌套子时间线、标记事件与内容时钟驱动完成，稳态零堆分配，CI 全绿；
- [ ] **Windows 无障碍（UIA）**：Windows UIA 自动化测试在 CI 通过，且 Gallery 全部控件可被讲述人（Narrator）/ NVDA 遍历与键盘操作（人工验收）；
- [ ] **Layout v1 LSP**：`lnvl-ls` 实现诊断、补全、悬停、跳转定义、重命名、格式化、语义高亮与颜色装饰，本机 Release 基准（`B-LSP-INC`）增量诊断 ≤ 20 ms，fuzz 60 s 通过；
- [ ] **背景视频（Media 视频）**：平台硬解与软解回退、GPU 零拷贝纹理与色彩矩阵、`LnvMediaPlayer` 音画同步与精确 Seek（≤ 1 帧）、SRT/WebVTT 字幕与 `VideoView` 完成，关闭 Media 零链接验证通过，fuzz 60 s 通过；
- [ ] **Game2D 与 Lunivect Rhythm**：`docs/multimedia/04-game2d-and-rhythm.md` §5 全部验收项达标；Lunivect Rhythm 可玩（≥ 3 首版权清晰曲目 + 最小谱面编辑器 + 校准流程）并通过 CI 与实机验收；
- [ ] **Opus 迁移完成**：`docs/validation/01-reference-apps.md` §3 全部验收项达标（含背景视频、Storyboard、osu! 只读导入、72 小时长稳）；
- [ ] **CI 全绿**：Windows 4 预设、Linux 4 预设（含 ASan/TSan/X11/Wayland）、macOS Metal、Android 交叉编译、libFuzzer 60 s 冒烟与 Repository checks 全绿。
