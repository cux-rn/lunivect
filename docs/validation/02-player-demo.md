# Validation 02 · `apps/player-demo`（Phase 3 播放器验证应用与基准，T3-VAL-01）

> 状态：`implemented (CI 自动化 + R1 本机基准；硬件回采与盲听待负责人验收)` · 2026-12-09
> 定位：在独立项目 Opus 仓库迁移启动前（`DECISIONS.md` R-18），本仓库内端到端验证 Phase 3 完整垂直技术栈的参考播放器载体。

## 1. 覆盖的 Phase 3 垂直技术栈

| 层 | 验证组件 | 实现位置 |
|---|---|---|
| Layout v1（RFC-0015） | 主界面 `.lnvl` 描述 + 构建期 `layoutc build` 编译 `.lnvlb` 双路径加载、反应式 `bind` 表达式与命名事件处理器 | `apps/player-demo/ui/player.lnvl` |
| UI 扩展控件（RFC-0014） | `SplitView` 主工作区、虚拟化 20,000 首曲库 `ListView`（`LnvListModel`）、`TextField` 即时检索、`Canvas` 波形/频谱自绘 | `apps/player-demo/player_core.c` |
| Media 音频（RFC-0013） | 内存 WAV 合成曲目经 `LnvMediaSource` → `LnvMediaAudioDecoder` → `LnvMediaAudioFeeder` 异步/手动供流与 Seek | `apps/player-demo/player_core.c` |
| Audio 核心与 DSP（RFC-0012） | 10 段级联双二阶 EQ、前视限幅器、Signalsmith Stretch 独立变速（0.5×–2.0×）/变调（±12 半音）、2048 点 Hann FFT 频谱抽头、`LnvAudioWaveformBuilder` 峰值金字塔、`BITPERFECT` 整数直通切换与 `LnvAudioChainInfo` 信号链透明性展示 | `apps/player-demo/player_core.c` |

## 2. 自动化验收项（CI 覆盖）

1. **`app.player_demo.functional`**：
   - `.lnvl` 文本与 `.lnvlb` 二进制双路径加载；
   - 20,000 首合成曲库虚拟化渲染（已实例化行 < 120）；
   - 即时搜索（`"Nocturne"` / `"96k"` / `"Opus"` / `""`）在 Release 下响应 ≤ 50 ms；
   - 真实 Media 解码 → Audio 离线渲染 → 波形峰值金字塔非零峰值、FFT 频谱峰值 > -45 dBFS、内容时钟推进与 50% Seek；
   - `STANDARD`（EQ + Stretch 1.25×/+2 st，`dsp_active=true, is_bitperfect=false`）与 `BITPERFECT`（S16 整数直通，`is_bitperfect=true, dsp_active=false, is_resampled=false`）切换与零泄漏。
2. **`app.player_demo.golden.{d3d11,vulkan,metal}`**：
   - 各后端使用自身软件/CI 渲染器生成参考图（`d3d11` 用 WARP、`vulkan` 用 CI lavapipe、`metal` 用 macOS CI Metal）：`player_demo_standard_100`（深色主题、20,000 曲库单行省略显示、实时波形与 FFT 频谱、`STANDARD + DSP` 信号链条）与 `player_demo_bitperfect_100`（`BITPERFECT` 整数直通 + `"Nocturne"` 检索过滤）。
3. **`app.player_demo.smoke`**：
   - `lunivect-player-demo --offline --frames 5 --software` 真实窗口启动与退出冒烟。
4. **Phase 3 基准套件（`T3-BENCH-03`，接入 `tools/bench/bench.py`）**：
   - `bench.list_1m`（`B-LIST-1M`）：100 万行固定/可变行高 `ListView` 滚动帧时、堆内存与稳态零分配；
   - `bench.layout_parse`（`B-LAYOUT-PARSE`）：1 万行 `.lnvl` 解析+语义分析（≤ 20 ms 目标）与 1,000 节点 `.lnvlb` 加载+实例化（≤ 5 ms 目标）；
   - `bench.audio_dsp`（`B-AUDIO-DSP`）：离线 10 段 EQ + Signalsmith Stretch（1.25×/+2 st）+ 前视限幅器 + 2048 点 Hann FFT 回调 CPU 占比与实时回调中 0 次 `LnvAllocator` 分配断言（全局 `operator new`/`delete` 零分配由 `audio.rt_probe` 覆盖）。

### R1 开发机 Release 实测摘要（`reports/2026-12-09-phase3-nvidia-geforce-rtx-4070-laptop-gpu-3f69e22eff4c.md` 与 KI-053 修复复测 `reports/2026-12-10-phase3-nvidia-geforce-rtx-4070-laptop-gpu-c21ae49595f3.md`）

| 套件 | 关键指标 | 实测 P50 / 值 | P95 | 目标 / 状态 |
|---|---|---|---|---|
| `B-LIST-1M` (fixed) | `frame_ms` / `steady_state_heap_allocs` / `live_heap_mib` | **0.019 ms** / **0** / **0.23 MiB** | 0.024 ms | 达标（≤ 16.6 ms，零分配） |
| `B-LIST-1M` (variable) | `frame_ms` / `steady_state_heap_allocs` / `live_heap_mib` | **0.015 ms** / **0** / **7.85 MiB** | 0.017 ms | 达标（≤ 16.6 ms，零分配） |
| `B-LAYOUT-PARSE` | `lnvlb_instantiate_1000_nodes_ms` | **1.664 ms** | 1.733 ms | 达标（≤ 5 ms） |
| `B-LAYOUT-PARSE` | `parse_sema_10k_lines_ms`（6,250 控件 / 1,250 唯一串） | **16.873 ms**（修复前 57.365 ms） | 17.911 ms | 达标（≤ 20 ms，**KI-053 已解决**） |
| `B-AUDIO-DSP` | `callback_cpu_pct` / `callback_block_us` / `fft_read_us` / `rt_callback_heap_allocs` | **0.341%** / **36.4 µs** / **14.2 µs** / **0** | 3.700% | 达标（实时回调中 0 次 `LnvAllocator` 分配） |

## 3. 人工 / 硬件验收清单（待负责人）

- [ ] **Hi-Fi `BITPERFECT` 硬件回采**：在真实 USB DAC / SPDIF 回环下验证 16/24-bit、44.1/48/96 kHz 逐样本一致，UI 信号链条正确显示独占直通状态；
- [ ] **变速变调盲听**：使用 `lunivect-player-demo` 拖动 Speed（0.5×–2.0×）与 Pitch（±12 半音）滑块，验证无明显爆音/金属伪影；
- [ ] **20,000 曲库交互体验**：拖动 `ListView` 滚动条与 `SplitView` 分隔条、键入检索关键字，验证无感知卡顿与错位；
- [ ] **Opus 独立仓库迁移决策（`DECISIONS.md` R-18）**：确认 Opus 仓库位置与迁移启动时机后另立迁移任务。
