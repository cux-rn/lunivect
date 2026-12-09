# 任务书 · Phase 3（Opus 路线：Audio、Media 音频、Opus 控件、Layout v1、AI 评测集）

> 版本：v0.1 **草稿（待 Claude 审定）** · 2026-12-09 · 起草：Neon · 审定：Claude（首席架构师；负责人 2026-12-04 授权决定开发方向）· 执行：Neon · 审查：Claude 或 GPT/Codex（AGENTS.md §3）
> 输入：`ROADMAP.md` 的 Phase 3 与其 DoD、`DECISIONS.md`（2026-12-06 Opus 路线调整）、`docs/multimedia/01-time-and-clocks.md`、`02-audio.md`、`03-media.md`、`docs/ui/01-ui-object-model.md`、`docs/layout/01-layout-language.md`、`02-compiler-pipeline.md`、`specs/layout.ebnf`、`docs/ai/01-ai-native.md`、`docs/validation/01-reference-apps.md` §3、`docs/architecture/14-dependencies.md`。
> 使用方式与 Phase 1/2 任务书相同：审定后同步任务表至 `TASKS.md`，按编号领取，开始前将状态改为 `in progress (<名字>, 日期)`；完成后附 PR 与验收清单。**验收标准中的每一条都必须可由 CI 或脚本复现**，人工验收项单独标注。**所有 RFC 在状态转为 `Accepted` 之前不写实现代码；所有新增运行时依赖在 ADR 获批之前不入库。**

---

## 0. 方向与取舍

Phase 3 围绕 **Opus 播放器迁移首期** 与 **Layout v1 冻结** 两条主线展开（`ROADMAP.md`、`DECISIONS.md` 2026-12-06）：

1. **先 ADR 与 RFC，后代码**：Audio 输出/解码/变速变调/FFT 引入新第三方库，必须先提交 ADR（候选对比、SPDX 许可、体积、平台覆盖、推荐意见）由 Claude 决定；四份公共 API 规范（RFC-0012～0015）须逐份审查转 `Accepted` 后才动工。
2. **严守实时音频安全红线（AGENTS.md §2 第 9 条，`02-audio.md` §4）**：音频设备回调线程内严禁堆分配/释放、加锁等待、IO、日志格式化与无界循环；所有非实时↔实时通信走 SPSC 无锁环与 epoch 延迟回收；配静态/运行时断言测试验证零违规。
3. **信号链透明性优先于功能堆砌**：`BITPERFECT` 模式走整数直通，不支持的采样率/位深/独占失败必须显式报错不静默降级，绝不把 float32 混音路径宣传为 32-bit bit-perfect（`02-audio.md` §3）。
4. **Media 保持严格可选模块**：Phase 3 只交付 Media 的**音频解码与元数据解析**（视频硬解与 `VideoView` 留 Phase 4）；关闭 `LNV_ENABLE_MEDIA` 时，Gallery 等应用不得链接任何解码库或平台媒体框架。
5. **UI 控件只做 Opus 所需五类**：`ListView`（虚拟化）、`Menu`/`ContextMenu`、`Dialog`、`TabView`、`SplitView`；原 Studio 专属的 `TreeView`、`PropertyGrid`、`DockSpace`、`CodeEditor` 留在 Phase 5（`ROADMAP.md` 2026-12-06）。
6. **Layout v1 单份解析器复用**：`src/layout/syntax/` 只依赖 Core，运行时加载器、`layoutc`、未来的 LSP 与 Studio 共用同一份无损绿/红 CST 解析器；不嵌入 Lua VM，不执行任何用户代码（`ADR-0006`）。
7. **并发约束**：同一时间活跃开发的模块不超过 3 个；等待审查的 PR 最多 3 个（AGENTS.md §3 第 7 条）。

---

## 1. 通用规则

Phase 1 任务书 §0 与 Phase 2 任务书 §1 的 1–10 条全部适用，另加：

11. **音频实时线程检查**：音频后端测试必须同时在虚拟/离线回调模式下挂接分配器/锁探针，证明音频回调期间零堆分配、零互斥锁、零日志格式化。
12. **不可信多媒体与布局输入必配 fuzz**：音频解码器、音频容器/标签/封面元数据解析器、`.lnvl` 词法/语法/增量解析器、`.lnvlb` 二进制加载器与绑定字节码求值器均须配 libFuzzer 目标并接入 CI 60 s 冒烟。
13. **禁用 Copyleft 运行时依赖**：GPL/AGPL 依赖（如 Rubber Band、aubio）严禁进入运行时；LGPL 依赖仅允许在可选动态链接后端出现（`14-dependencies.md` §2）。
14. **文档先行与状态真实标注**：硬件相关验收项（BITPERFECT 回采、音频硬件回环延迟、变速变调盲听、R2 实机基准）单独标注为人工/硬件项，CI 覆盖可自动化的协议/数值/模糊/零分配断言。

尺寸估计：S ≈ 1–3 天、M ≈ 1–2 周、L ≈ 2–4 周（仅用于排序）。

---

## 2. 执行顺序与依赖图

```
Phase 3 准备（ADR + RFC，可与 Phase 2 已知问题清理交替推进）：
  T3-ADR-01 (Audio 输出/解码) ──┬─> T3-RFC-01 (RFC-0012 Audio API) ──> T3-DEP-01 ─> T3-AUD-01 ─> T3-AUD-02 ──┐
  T3-ADR-02 (变速变调/FFT)    ──┘                                                      │                     │
  T3-ADR-03 (Media 音频/标签) ────> T3-RFC-02 (RFC-0013 Media 音频)  ─────────────────>┴─> T3-MED-01 ────────┼─> T3-VAL-01
                                    T3-RFC-03 (RFC-0014 Phase 3 控件) ──────────────────> T3-UI-03 ─> T3-UI-04┤   (Opus 首期
  ADR-0006 转 Accepted ───────────> T3-RFC-04 (RFC-0015 Layout v1)   ──> T3-LAY-01 ─> T3-LAY-02 ─> T3-LAY-03 ─┴─>  & 基准)
                                                                                                         └──────> T3-AI-02
```

建议批次（每批严格 ≤ 3 个活跃模块；**准备阶段顺序**：先写 `ADR-0013` 以定 Audio API 形状，不依赖音频的 `RFC-0014`（控件）可与 `ADR-0014`、`ADR-0015` 交替起草）：

| 批次 | Neon（主要执行） | Claude（架构与审查） | 负责人 |
|---|---|---|---|
| 0（准备） | `phase3-taskbook.md` → `ADR-0013` → `RFC-0014` / `ADR-0014` / `ADR-0015` 交替 → `RFC-0012` / `RFC-0013` / `RFC-0015` | 逐份审定任务书、ADR、RFC（决定依赖与公共 API） | 确认 Opus 仓库与迁移方式、AI 多模型评测预算 |
| 1 | `T3-DEP-01`（依赖入库与许可核验）；`T3-LAY-01`（Layout 词法/语法/绿红 CST） | 审查；将 `ADR-0006` 转 Accepted | — |
| 2 | `T3-AUD-01`（Audio 引擎/设备/时钟/4 模式与 BITPERFECT）；`T3-UI-03`（`ListView` 虚拟化 + `SplitView`） | 审查 | — |
| 3 | `T3-AUD-02`（DSP 混音图/EQ/限幅/变速变调/FFT/波形/BPM）；`T3-LAY-02`（语义/绑定字节码/`layoutc`/`.lnvlb`） | 审查 | — |
| 4 | `T3-MED-01`（Media 音频解码与元数据）；`T3-UI-04`（`Menu`/`Dialog`/`TabView` + Gallery 页）；`T3-LAY-03`（加载器 + 热重载） | 审查 | — |
| 5 | `T3-AI-02`（`SKILL.md` v1 + 30 任务 AI 评测集，首轮用现有工具）；`T3-VAL-01`（`apps/player-demo` 验收 + `T3-BENCH-03`） | 审查；核对 Phase 3 DoD | BITPERFECT 硬件回采、变速变调盲听、`player-demo` 体验验收与 Opus 迁移启动决定 |

---

## 3. 前置 ADR 与 RFC（均以 `Proposed` 起草，逐份 PR 审定）

### 3.1 ADR 草稿（依赖与架构决策）

| ID | 编号 | 内容 | 必须决定的事 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T3-ADR-01 | ADR-0013 | Audio 设备后端与基础解码选型 | 对比 miniaudio（Unlicense/MIT-0）与直接写各平台原生后端（WASAPI/Core Audio/PipeWire·ALSA/AAudio）的独占模式控制力、时钟时间戳、体积与维护成本；确认 WAV/FLAC/MP3 内置解码方案（miniaudio/dr_libs）及模块裁剪开关 | — | S |
| T3-ADR-02 | ADR-0014 | 变速变调、FFT 与扩展音频解码选型 | 变速变调候选对比：Signalsmith Stretch（MIT）vs 自研（排除 GPL Rubber Band、静态不适用 LGPL SoundTouch）；FFT 候选对比：PFFFT（UCAR BSD-like）vs KISS FFT（BSD-3）vs pocketfft（BSD-3）；Ogg Vorbis / Opus / ALAC 解码候选（libopus BSD-3、libvorbis/stb_vorbis、平台解码器） | T3-ADR-01 | S |
| T3-ADR-03 | ADR-0015 | Media 音频解封装与元数据解析方案 | 对照 `ADR-0008`（Media 后端）：明确 Phase 3 音频部分如何分层（内置只读标签解析 ID3v2/FLAC/VorbisComment/MP4 atoms + 平台音频解码 / 可选动态 FFmpeg 边界），确保关闭 Media 零链接且无专利格式默认分发风险 | T3-ADR-01 | S |

> 注：Layout 语言决策已有 `ADR-0006`（Proposed，`.lnvl`/`.lnvlb` 扩展名与 Lua 表子集），随 `T3-RFC-04` 同步修订并转 `Accepted`，不另开重复 ADR。

### 3.2 RFC 草稿（公共 API，从 0012 编号，每份一个 PR）

| ID | 编号 | 内容 | 必须决定的事 | 依赖 | 尺寸 |
|---|---|---|---|---|---|
| T3-RFC-01 | RFC-0012 | Audio 公共 API | `LnvAudioEngine` / `LnvAudioOutput` / `LnvAudioStream`（句柄标签分配进 `07-memory`）；4 种播放模式（`BITPERFECT`/`STANDARD`/`LOW_LATENCY`/`CREATIVE`）与格式协商/错误码；`LnvAudioChainInfo` 信号链透明性结构；内容时钟 `LnvAudioPosition`（`generation` + 延迟补偿）；DSP 节点图（增益/EQ/限幅/变速变调）、分析抽头（FFT 频谱）、离线波形金字塔与 BPM 检测 API；实时线程安全契约 | T3-ADR-01, T3-ADR-02 | M |
| T3-RFC-02 | RFC-0013 | Media 音频解码与元数据公共 API | `LnvMediaSource`（文件/内存/自定义读回调）、音频轨道描述 `LnvMediaAudioTrack`、标准化元数据 `LnvMediaMetadata`（标题/艺人/专辑/曲目号/ReplayGain/内嵌封面字节与尺寸上限）、精确/快速 Seek、`LnvMediaAudioDecoder` 与 `LnvAudioStream` 的推流/拉流桥接；与 Phase 4 视频扩展的前向 ABI 预留 | T3-RFC-01, T3-ADR-03 | S |
| T3-RFC-03 | RFC-0014 | Phase 3 UI 控件（Opus 增补） | 虚拟化数据模型 `LnvListModel`（行计数/变高估算/按索引绑定与回收池接口）；`ListView`、`Menu`/`ContextMenu`（含子菜单/分隔线/命令与快捷键绑定/锚点弹出）、`Dialog`（模态焦点陷阱/遮罩/标准按钮结果）、`TabView`（标签栏/键盘切页/关闭按钮）、`SplitView`（2+ 窗格/分隔条拖动/最小最大约束/折叠）；新增控件元数据与 `LNV_WIDGETS_OPUS` 集合 | — | M |
| T3-RFC-04 | RFC-0015 | Layout v1 文法冻结、`.lnvlb` 与加载器 API | 冻结 `specs/layout.ebnf` v1（标记 `Normative`）；绑定表达式子语言与字节码指令集/求值上限（10 000 步、栈深 64、64 KiB 字符串）；`.lnvlb` 二进制格式头/节表/校验/向前兼容规则；`lnv_layout_load_text` / `lnv_layout_load_binary` / `lnv_layout_instantiate` / `lnv_layout_apply_patch`（热重载）公共 C API；**新增 UI 公共 API `lnv_ui_find`（按路径查 `id`）与 `lnv_ui_register_handler`（注册布局事件处理器）的签名、所有权与生命周期**；`layoutc` CLI 参数与 JSON 诊断格式（`LNVL1xxx`–`6xxx`） | T3-RFC-03（控件元数据对齐） | M |

每个 RFC `Accepted` 后在 `DECISIONS.md` 记一行。

---

## 4. 任务清单

### Audio（设计：`docs/multimedia/01-time-and-clocks.md`、`02-audio.md`）

#### T3-DEP-01 Audio 第三方依赖入库与合规验证
- **范围**：`third_party/`、`third_party/MANIFEST.json`、`THIRD_PARTY_NOTICES.txt`、`tools/deps/`
- **交付**：按已获批的 `ADR-0013` / `ADR-0014`，通过 `tools/deps/deps.py` 从官方上游锁定提交与 SHA-256 入库所需最小文件集（例如 miniaudio、Signalsmith Stretch、FFT 库及获批扩展解码器）；更新 `MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt`；确保关闭 `LNV_ENABLE_AUDIO` 时完全不编译也不链接上述库。
- **验收**：`deps.py verify` 与 `check_repo.py` 全绿；Windows/Linux/macOS/Android 构建通过且关闭 `LNV_ENABLE_AUDIO` 时二进制无音频库符号；实测静态体积增量写入 `docs/architecture/14-dependencies.md`。
- **依赖**：T3-ADR-01, T3-ADR-02 · **尺寸**：S

#### T3-AUD-01 Audio 核心引擎、设备管理、内容时钟与 4 种播放模式
- **范围**：`include/lunivect/audio.h`、`include/lunivect/backend/audio.h`、`src/audio/`、`tests/audio/`、`docs/status/feature-matrix.md`
- **交付**：
  - `LnvAudioEngine`、`LnvAudioOutput`、`LnvAudioStream`（生成式句柄，按 RFC-0012）及 SPSC 命令环/状态环、epoch 延迟回收；
  - 设备枚举、默认设备热切换（`STANDARD`）、设备断开策略（暂停/切默认设备）、独占被拒明确报错不静默降级；
  - 4 种播放模式（`BITPERFECT` 整数直通、`STANDARD`、`LOW_LATENCY`、`CREATIVE`）与 `LnvAudioChainInfo` 透明性报告；
  - 内容时钟 `LnvAudioPosition`（采样位置 ↔ 单调时钟映射、`generation`、输出延迟上报）与离线/虚拟测试后端（无声卡 CI 可测）。
- **验收**：
  - 自动化（CI）：离线测试后端验证 16/24-bit 整数直通逐样本 bit-exact 一致；音频回调线程挂接计数分配器与锁探针验证零堆分配、零加锁、零日志格式化；模拟设备热插拔/断开重建 100 次零崩溃/零死锁/零泄漏（ASan/TSan 通过）；欠载计数与静音填充正确；
  - 人工/硬件项（标注 `manual`）：Windows/macOS 实机 WASAPI/Core Audio 独占 `BITPERFECT` 回采逐样本一致、真实 USB/蓝牙插拔验证。
- **不在范围**：空间音频/3D 声场、音频录制/麦克风采集（Phase 6+）。
- **依赖**：T3-RFC-01, T3-DEP-01 · **尺寸**：L

#### T3-AUD-02 Audio DSP 混音图、变速变调、频谱与波形分析
- **范围**：`src/audio/dsp/`、`src/audio/analysis/`、`tests/audio/`、`benchmarks/audio/`
- **交付**：
  - 扁平预编译混音图（非实时线程编译、原子指针交换、epoch 回收）；
  - 可选质量档带限重采样、5 ms 斜坡平滑音量、双二阶 10 段图示/参数 EQ、前视限幅器；
  - 独立变速变调节点（0.5×–2.0× 速率、±12 半音音高，固有延迟上报给内容时钟，实时安全预分配缓冲）；
  - 频谱分析抽头（无锁环 → 工作线程 FFT，Hann/Blackman-Harris 512–16384，对数轴/A 计权/平滑）、文件级峰值金字塔波形预计算（256 样本/桶起）与自研 BPM 检测。
- **验收**：
  - 自动化（CI）：正弦波/脉冲测试验证 EQ 频响、限幅器峰值不超 0 dBFS、音量平滑无突变；变速 0.5×/1.0×/2.0× 下离线内容时钟与实际输出样本误差 < 10 ms；混音图热替换 1000 次音频回调零分配零竞态（TSan 通过）；FFT 峰值频率 bin 精确匹配合成正弦波；波形金字塔 min/max 包络精确且与逐样本扫描一致；
  - 人工/硬件项：0.5×–2.0× 独立变速与 ±12 半音变调盲听评估（由负责人完成）。
- **依赖**：T3-AUD-01 · **尺寸**：L

---

### Media 音频部分（设计：`docs/multimedia/03-media.md`、`ADR-0008`）

#### T3-MED-01 Media 音频源、解封装/解码与元数据解析
- **范围**：`include/lunivect/media.h`、`src/media/`、`tests/media/`、`tests/fuzz/`、`docs/status/feature-matrix.md`
- **交付**：
  - `LnvMediaSource`（文件/内存/自定义流）与音频轨道枚举、解封装及解码（WAV/FLAC/MP3 及 ADR-0014/0015 获批的 Ogg Vorbis/Opus/平台 AAC·ALAC 路径）；
  - 元数据解析器（ID3v2.3/2.4、FLAC Vorbis Comment + PICTURE、Ogg Vorbis/Opus 标签、MP4/M4A 音频原子），含严格尺寸/文本长度/封面图片字节上限；
  - 精确 Seek（`generation+1`）与向 `LnvAudioStream` 供流的解码线程背压管线；
  - 严格编译隔离：关闭 `LNV_ENABLE_MEDIA` 时零媒体符号链接。
- **验收**：
  - 自动化（CI）：对合成及许可清晰测试音频（WAV/FLAC/MP3/Ogg/Opus）完成解码 PCM 校验、元数据字段提取（含 UTF-8/CJK 标签与封面提取）、随机 1000 次精确 Seek 对齐精度验证；关闭 `LNV_ENABLE_MEDIA` 的 Gallery/App 构建经符号检查不含媒体依赖；
  - Fuzz（CI 60 s 冒烟）：`fuzz_media_metadata` 与 `fuzz_media_audio_decode` 覆盖任意畸形头/截断包/超大尺寸声明，零崩溃、零 OOM、单输入 ≤ 1 s。
- **不在范围**：视频解码、GPU 零拷贝视频帧、`VideoView`、字幕渲染（留 Phase 4）。
- **依赖**：T3-RFC-02, T3-AUD-01 · **尺寸**：M

---

### UI（Opus 控件，设计：`docs/ui/01-ui-object-model.md`、`RFC-0014`）

#### T3-UI-03 虚拟化列表 `ListView` 与 `SplitView`
- **范围**：`metadata/widgets/`、`include/lunivect/ui.h`、`include/lunivect/ui_widgets.h`、`src/ui/`、`apps/gallery/`、`tests/ui/`、`benchmarks/ui/`
- **交付**：
  - `LnvListModel` 与 `ListView` 控件：仅实例化可见区 + 前后缓冲区（默认各 1 屏）项节点并池化复用，支持等高与变高估算修正、键盘上下/PageUp/PageDown/Home/End 导航、单选与多选、滚轮与滚动条惯性同步；
  - `SplitView` 控件：2+ 水平/垂直窗格、可拖动分隔条（鼠标悬停光标切换 + 键盘微调）、各窗格最小/最大尺寸约束与折叠状态；
  - 更新 `metadata/widgets/`、`ids.json`（只追加）并经 `metagen.py` 重生成表/Schema/文档；Gallery 新增对应演示页与跨后端 Golden。
- **验收**：
  - 自动化（CI）：100 万行虚拟列表（等高与变高）滚动/跳转测试——存活 UI 节点数保持 O(可见行数)、稳态滚动零堆分配、增量内存 ≤ 30 MB（`01-budget.md`）；`SplitView` 拖动/约束/折叠单测与跨三后端 Golden（D3D11/Vulkan/Metal）通过；`metagen.py` 与 `check_repo.py` 全绿。
- **依赖**：T3-RFC-03 · **尺寸**：M

#### T3-UI-04 `Menu`/`ContextMenu`、`Dialog` 与 `TabView`
- **范围**：`metadata/widgets/`、`include/lunivect/ui_widgets.h`、`src/ui/`、`apps/gallery/`、`tests/ui/`、`tests/golden/`
- **交付**：
  - `Menu` / `ContextMenu`：弹出层承载、级联子菜单、分隔线、勾选/禁用项、命令（`LnvCommand`）与快捷键提示显示、键盘方向键/Esc/回车导航与外部点击关闭；
  - `Dialog`：模态/非模态弹出、背景遮罩、焦点陷阱（Tab 环绕不逸出对话框，关闭后还原原焦点）、Esc 取消与默认确认按钮；
  - `TabView`：标签栏、选中指示、键盘左右/Ctrl+Tab 切换、可选可关闭标签与溢出滚动；
  - 更新元数据与内置三套主题（Light/Dark/High Contrast）样式规则；Gallery 新增对应演示页与三后端 Golden。
- **验收**：
  - 自动化（CI）：菜单级联打开/快捷键触发/Esc 逐级关闭测试；模态 Dialog 拦截背景点击与焦点环绕测试；TabView 切页/增删页与稳态切换零堆分配测试；Gallery 新增页在 D3D11/Vulkan/Metal 三后端 Golden 通过。
- **依赖**：T3-RFC-03 · **尺寸**：M

---

### Layout v1（设计：`docs/layout/01-layout-language.md`、`02-compiler-pipeline.md`、`specs/layout.ebnf`）

#### T3-LAY-01 Layout v1 词法/语法解析、无损绿红 CST 与格式化器
- **范围**：`specs/layout.ebnf`、`src/layout/syntax/`、`tests/layout/`、`tests/fuzz/`
- **交付**：
  - 冻结 `specs/layout.ebnf` v1（标记 `Normative`）；
  - 手写单遍 UTF-8 Lexer（保留 trivia、安全点增量词法）与 LL(2) 递归下降 Parser（错误恢复、`ERROR` CST 节点、256 层嵌套上限）；
  - 绿树/红树无损 CST、零拷贝 AST 视图（`LnvlNodeView` 等）与保留注释/局部风格的 CST 格式化器；
  - 仅依赖 Core（`check_repo.py` 模块边界校验）。
- **验收**：
  - 自动化（CI）：正例/反例语法测试集各 ≥ 300 条，覆盖所有 `LNVL1xxx`/`2xxx` 诊断码；性质测试验证 `print(parse(text)) == text` 逐字节无损、单字符增量解析 == 全量解析；CI 中以 Lua 5.4/5.5 校验全部合法正例加 `return` 后可被 `load` 解析（运行时零 Lua 依赖）；
  - Fuzz（CI 60 s 冒烟）：`fuzz_layout_syntax` 覆盖词法、解析、增量编辑与格式化，零崩溃、零超时。
- **依赖**：T3-RFC-04 · **尺寸**：L

#### T3-LAY-02 语义分析、绑定字节码、`layoutc` 与 `.lnvlb` 二进制格式
- **范围**：`src/layout/sema/`、`src/layout/binary/`、`tools/layoutc/`、`schemas/layout.schema.json`、`tests/layout/`、`tests/fuzz/`
- **交付**：
  - 语义分析：对接 `metadata/` 生成的控件/属性/事件表（不引入运行时 JSON 解析器），完成类型与单位校验、未知属性编辑距离修复建议、`Repeat`/`Component`/`StyleSheet`/`Theme`/`when` 语义模型与 `LNVL3xxx`–`6xxx` 诊断；
  - 绑定表达式子解析器与有界栈机字节码编译器（依赖路径提取、白名单纯函数、步数 10 000 / 栈深 64 / 字符串 64 KiB 上限）；
  - `.lnvlb` 二进制格式规范文档、序列化器与 `layoutc` CLI（`--check` JSON 诊断、编译 `.lnvl` → `.lnvlb`、格式化 `--fmt`）；
  - `tools/metagen` 补齐 `schemas/layout.schema.json`。
- **验收**：
  - 自动化（CI）：每个 `LNVL3xxx`–`6xxx` 诊断码至少 1 条正/反例测试；`layoutc --check` 输出合法 JSON 诊断含字节偏移/行列/修复建议；1 万行 `.lnvl` 单线程 Release 解析+语义分析 ≤ 20 ms（`02-compiler-pipeline.md` §9）；`fuzz_layout_bind` 60 s 冒烟通过。
- **依赖**：T3-LAY-01 · **尺寸**：L

#### T3-LAY-03 Layout 运行时加载器、热重载与绑定求值器
- **范围**：`include/lunivect/layout.h`、`src/layout/runtime/`、`examples/`、`tests/layout/`、`tests/fuzz/`
- **交付**：
  - 运行时加载器：从 `.lnvl` 文本或 `.lnvlb` 二进制实例化 `LnvUi` 节点树、挂载 `LnvBinding` 字节码求值器、按路径 `lnv_ui_find(ui, "main/start")` 解析 `id`、注册事件处理器 `lnv_ui_register_handler`；
  - 差量热重载（`lnv_layout_apply_patch`）：比对新旧语义树、按 `id`/`key` 保留节点与交互状态（如滚动位置、输入焦点）、只增删改变化子树；
  - 示例 `examples/layout-demo/` 展示 `.lnvl` 与 `.lnvlb` 双路径加载及热重载。
- **验收**：
  - 自动化（CI）：`.lnvl` 与 `.lnvlb` 实例化同一界面产生逐像素一致的离屏 Golden；热重载改属性/增删子节点时保留未变文本框内容与焦点且零泄漏；`.lnvlb` 加载+实例化 1000 节点 ≤ 5 ms（`02-compiler-pipeline.md` §9）；字节码步数/栈深/字符串超限时安全保持旧值并报诊断；
  - Fuzz（CI 60 s 冒烟）：`fuzz_layout_binary`（畸形 `.lnvlb` 字节流）零崩溃、零越界、内存受限。
- **依赖**：T3-LAY-02, T3-UI-03, T3-UI-04 · **尺寸**：M

---

### AI 评测集与 Opus 首期验证（设计：`docs/ai/01-ai-native.md` §5、`docs/validation/01-reference-apps.md` §3）

#### T3-AI-02 `SKILL.md` v1 更新与 30 任务 AI 评测集
- **范围**：`tools/metagen/`、`SKILL.md`、`llms.txt`、`llms-full.txt`、`tools/ai-eval/`、`reports/`
- **交付**：
  - 更新 `tools/metagen/skill_rules.md` 与生成器：补齐 Layout v1 `.lnvl` 语法要点、10 个常见 `.lnvl` 界面模式、Phase 3 控件与 Audio/Media 摘要、`layoutc --check` 验证闭环；
  - 建立 30 个标准化 AI 编程评测任务（覆盖表单、设置页、主从列表、对话框、Tab/Split 工作区、`.lnvl` 组件与绑定、音频播放与频谱可视化等），每项配自动验收脚本（`layoutc --check` 零错 + CMake 编译 + 离屏渲染/状态断言 + 布局越界/零尺寸检查）；
  - 评测运行器（输出符合规范的 JSON/Markdown 报告，不手工汇总）；**首轮仅使用现有工具（Claude Code、agy）执行，不产生额外 API 费用**（无额外上下文，仅提供 `SKILL.md` 与 `llms.txt`）；后续多模型扩展的模型清单与额度由负责人决定。
- **验收**：
  - 自动化（CI）：评测框架自测（对参考解 30/30 全过，对故意违规解可靠拦截）；`SKILL.md` 内全部 C 与 `.lnvl` 示例在 CI 通过编译与 `layoutc --check`；
  - 首轮基于现有工具（Claude Code、agy）的实测报告入库（真实跑出，不伪造数字）。
- **依赖**：T3-LAY-03, T3-AUD-02 · **尺寸**：M

#### T3-VAL-01 仓库内播放器验证应用 `apps/player-demo` 与 Phase 3 性能基准（`T3-BENCH-03`）
- **范围**：`apps/player-demo/`、`benchmarks/`、`tools/bench/`、`reports/`、`docs/validation/`
- **交付**：
  - 在本仓库新增 `apps/player-demo/`（Opus 独立仓库之外的框架验证载体）：使用合成 2 万首曲库（虚拟化 `ListView` + 即时搜索过滤）、播放/暂停/Seek/音量控制、波形峰值金字塔、实时 FFT 频谱可视化、`BITPERFECT`/变速变调切换与信号链透明性显示，并以 `.lnvl`/`.lnvlb` 描述主界面；
  - 新增 Phase 3 基准套件并接入 `tools/bench/bench.py`（符合 `schemas/benchmark-report.schema.json`）：
    - `B-LIST-1M`：100 万行 `ListView` 滚动与内存增量；
    - `B-LAYOUT-PARSE`：1 万行 `.lnvl` 解析与 `.lnvlb` 1000 节点实例化耗时；
    - `B-AUDIO-DSP`：离线 10 段 EQ + 变速变调 + FFT 回调 CPU 占比与零分配核验；
  - 注：Opus 为负责人的独立项目（`DECISIONS.md` R-18），Opus 实际迁移任务待负责人决定仓库位置与迁移方式后另立任务。
- **验收**：
  - 自动化（CI）：`apps/player-demo` 离屏冒烟与 Golden 测试通过（含 2 万首合成曲库加载与过滤响应 ≤ 50 ms）；所有新增基准程序作为单元/冒烟测试通过，报告通过 `benchmark-report.schema.json` 校验且无个人程序名（AGENTS.md §7）；
  - 人工/硬件项：`apps/player-demo` 核心播放路径（Hi-Fi、变速变调、2 万首合成曲库、波形频谱）由负责人实机验收。
- **依赖**：T3-AUD-02, T3-MED-01, T3-UI-04, T3-LAY-03 · **尺寸**：M

---

## 5. 需要负责人的事

1. **Opus 仓库位置与迁移方式（`DECISIONS.md` R-18）**：Opus 是负责人的独立项目，其仓库位置、分支策略与实际迁移启动时机由负责人决定（决定后另立迁移任务；本阶段框架验收先以本仓库 `apps/player-demo` 完成）。
2. **AI 多模型评测范围与费用预算**：`T3-AI-02` 需评测哪些外部模型与 API 额度由负责人决定；首轮先用已有工具（Claude Code、agy）执行，不产生额外费用。
3. **第三方依赖下载与许可确认**：若 `ADR-0013` / `ADR-0014` 涉及新引入运行时库（全部预计远小于 4 GB，按 `AGENTS.md` §3 第 7 条可由开发直接从官方源拉取并核对 SHA-256；仅在涉及专利/法律边界或 > 4 GB 时需负责人决策）。
4. **BITPERFECT 硬件回采验收**：使用 SPDIF / USB 硬件回环验证 16/24-bit、44.1/48/96 kHz 逐样本一致（`02-audio.md` §10）。
5. **音频硬件回环延迟与变速变调盲听**：验证 0.5×–2.0× 变速与 ±12 半音变调音质及低延迟输出实测（`02-audio.md` §8、`01-reference-apps.md` §3）。
6. **`apps/player-demo` 核心播放路径体验验收** 与 **Phase 2 遗留人工项**（Gallery 30 分钟交互体验验收、R2 参考设备性能核对）。

其余技术决策与 RFC/ADR 定稿由 Claude 负责并记入 `DECISIONS.md`（2026-12-04 授权）。

---

## 6. Phase 3 完成定义（DoD，对齐 `ROADMAP.md`）

- [ ] `docs/multimedia/02-audio.md` §10 全部验收项通过（含实时安全零违规、100 次设备插拔、变速时钟误差 < 10 ms、硬件 BITPERFECT 回采）；
- [ ] Media 音频解码与元数据解析完成且 libFuzzer 60 s 冒烟通过，关闭 `LNV_ENABLE_MEDIA` 零链接验证通过；
- [ ] Phase 3 五类 Opus 控件（`ListView`、`Menu`/`ContextMenu`、`Dialog`、`TabView`、`SplitView`）完成并各有 Gallery 页面与跨三后端 Golden，100 万行虚拟列表达标；
- [ ] Opus 核心播放路径跑在 Lunivect 上：`docs/validation/01-reference-apps.md` §3 中的 Hi-Fi、变速变调、2 万首曲库（导入 ≤ 2 min、搜索 ≤ 50 ms）、波形与频谱四项达标；
- [ ] `.lnvl` v1 文法冻结（`specs/layout.ebnf` 标记 `Normative`）；`layoutc`、`.lnvlb` 规范与运行时加载器完成且 fuzz 通过；热重载可用；
- [ ] AI 评测集（30 任务）建立并给出首轮实测报告；
- [ ] 全部 CI（Windows 4 预设、Linux 4 预设含 X11/Wayland/ASan/TSan、macOS Metal、Android、libFuzzer、Repository checks）全绿。
