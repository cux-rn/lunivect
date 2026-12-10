# Validation 02 · Lunivect Rhythm（T4-VAL-02）验证规格与结果

> 状态：implemented (automated CI verified; hardware/live play items marked `manual`) · 2026-12-10
> 对应任务：`T4-VAL-02`（`docs/tasks/phase4-taskbook.md`、`docs/multimedia/04-game2d-and-rhythm.md` §2–§5）

## 1. 应用范围与原创性声明

`apps/rhythm/`（库 `lunivect_rhythm_core` + 可执行文件 `lunivect-rhythm`）是完全原创的 4K 下落式节奏游戏验证应用，不复刻任何现有音游的界面与资源，不携带任何第三方或外部版权音视频文件：

- **时间解耦（`04-game2d-and-rhythm.md` §2）**：
  - 歌曲时间完全由 `LnvAudioPosition`（音频内容时钟）决定，绝不按帧数累加；
  - 音符 Y 坐标严格按 `y = judge_line_y - (note_time - song_time(t_present) - visual_offset) * scroll_speed` 计算；
  - 判定偏差严格按 `delta = (song_time(input_timestamp) - input_offset) - note_time` 计算，优先消费 `RFC-0018` Raw Input 独立线程的操作系统单调时间戳（无 Raw Input 平台回退到 `LnvEvent::timestamp_ns`）；
  - 长按音符（`RHYTHM_NOTE_HOLD`）按下与释放独立判定，释放判定窗口独立配置。
- **3 首原创程序合成曲目 + 原创音效**：
  1. `Pulse Meridian`（128 BPM，Beginner，55 音符，含单键与长按）
  2. `Prism Cadence`（150 → 175 BPM 曲中变速，Intermediate，121 音符，含双押与长按）
  3. `Hypervector 240`（180 BPM，Advanced，256 音符，含高密度 16 分交互与双长按）
  - 全部背景音乐（48 kHz 立体声 F32 鼓/贝斯/主旋律合成）与打击音效（Tap / Hold Release / Miss，经 `LnvG2dSfxPool` 零分配触发）均由代码确定性合成。
- **延迟校准与最小谱面编辑器**：
  - 30 次敲击中位数音频/视觉延迟校准流程，结果按 `(audio_device_id, display_id)` 组合持久化（切换设备对时查不到记录，提示重新校准）；
  - 最小谱面编辑器支持时间轴单键/长按增删改、BPM 变化点增删改、从光标位置试听、`.lnvchart` 保存与加载（带严格尺寸/边界/NUL 检查）。

## 2. 自动化验收项（CI）

| 验收项 | 测试用例 | 目标 | 实测结果（本机 `win-clang-debug` / `win-msvc-asan`） | 状态 |
|---|---|---|---|---|
| 60/144/240 Hz 同一歌曲时间音符位置一致性 | `app.rhythm.refresh_rate_position_invariance` | 最大误差 `< 1 px` | `0.001953 px`（含 150→175 BPM 曲中变速） | automated |
| 注入确定性 OS 时间戳离线判定精度（含 42 ms 模拟主线程卡顿） | `app.rhythm.offline_timestamp_judgment_p99` | 离线计算 `P99 < 2 ms`、长按头尾独立判定 | `mean = 0.229 ms`、`P99 = 0.442 ms`、`hold_heads = hold_tails = 16`、`miss = 0` | automated |
| 3 首原创曲目全曲 Autoplay 与音频欠载 | `app.rhythm.autoplay_and_zero_underruns` | 3 首 100% 精度、`underruns = 0` | 3/3 曲目 `100.00%`、`underruns = 0` | automated |
| 30 次中位数校准、设备对持久化与谱面编辑器 CRUD 往返 | `app.rhythm.calibration_and_editor_roundtrip` | 往返一致、畸形输入拒绝 | 通过 | automated |
| 桌面可执行文件离线烟雾测试与零对象泄漏 | `app.rhythm.smoke` | 退出码 0、`live_objects == 0` | `--offline --autoplay --frames 5 --software` 退出码 0 | automated |
| 三后端离屏 Golden（演奏与编辑器两场景） | `app.rhythm.golden.{d3d11,vulkan,metal}` | `rhythm_play_100`、`rhythm_editor_100` 逐后端校验 | D3D11 本机 0/255 差异；Vulkan / Metal 参考图取自 CI 产物 | automated (CI) |

## 3. 人工 / 硬件验收项（`manual`）

以下项目需要真实高刷显示器、真实音频硬件或外部传感器，CI 不覆盖，标为 `manual`（待负责人实机验收）：

| 验收项 | 目标（`04-game2d-and-rhythm.md` §5） | 状态 |
|---|---|---|
| 240 Hz 实机 5 分钟高密度谱面帧时间 | P99 ≤ 4.17 ms，1% Low ≥ 228 FPS，掉帧率 < 0.1% | `manual`（`blocked (待负责人实机验收)`） |
| 连续游玩 1 小时稳定性 | 零音频欠载、零崩溃 | `manual`（`blocked (待负责人实机验收)`） |
| 真实延迟校准与外测输入-判定误差 | 听节拍/看闪烁校准体验；可选光电传感器 + 麦克风外测扣除校准值 P99 < 2 ms | `manual`（`blocked (待负责人实机验收)`） |
| 输入到显示总延迟（Present-to-photon） | 实机测量并报告（仅报告不考核） | `manual`（`blocked (待负责人实机验收)`） |

## 4. 验证过程中暴露的框架缺陷

- **`KI-057`（`src/game2d/g2d_sfx.c`）**：`lnv_g2d_sfx_play` 在写入一次性 SFX 缓冲后未调用 `lnv_audio_stream_mark_eos`，导致播放完毕的 SFX 声部不会进入 `LNV_AUDIO_STREAM_ENDED` 而持续向 `on_event` 上报 `LNV_AUDIO_EVENT_UNDERRUN`（且后续播放无法复用已结束的空闲声部）。已在独立修复 PR 中登记并修复。
