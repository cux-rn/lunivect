# Opus 迁移收尾验证说明（T4-VAL-03）

> 对应任务：`T4-VAL-03`（`docs/tasks/phase4-taskbook.md`、`docs/validation/01-reference-apps.md` §3）  
> 依赖架构决策：`DECISIONS.md` R-18（Opus 外部仓库位置与实际迁移时机由负责人决定；框架侧验证以仓库内 `apps/player-demo/` 为载体）

## 1. 架构边界与交付物

- **严格零 `Media → Animation` 依赖**：背景视频（`LnvMediaPlayer` + `VideoView`）与 Storyboard（`LnvStoryboard` + `LnvTimeline`）的同步编排位于应用层 `apps/player-demo/player_bg.{h,c}`，不新增任何模块间依赖边。
- **只读 osu! 曲目/元数据/Storyboard 导入器**（`apps/player-demo/osu_importer.{h,c}`）：
  - 支持 `.osu`（`[General]`、`[Metadata]`、`[Events]` 背景图/视频/Break/内联 Storyboard、`[TimingPoints]` BPM、`[HitObjects]` 时长）与同目录 `.osb` 独立 Storyboard 叠加；
  - 严格只读（扫描与解析不创建/不修改目标目录内任何文件），对文件大小（4 MiB）、行数（65,536）、目录深度（2 层）、命令数与时间戳设硬上限，并对全部相对资源路径执行 `lnv_osu_sanitize_rel_path`（拒绝 `..`、绝对路径 `/` / `\`、盘符 `C:`、控制字符与非法 UTF-8）；
  - 仓库不分发任何受版权保护的 osu! 素材；配备 `tests/fuzz/fuzz_osu_parser.c` 及合成种子语料（`tests/fuzz/corpus/osu_parser/`）接入 CI 60 s libFuzzer 冒烟。
- **背景视频与 Storyboard 音频内容时钟联动**（`apps/player-demo/player_bg.{h,c}`）：
  - 通过 `lnv_media_player_sync_video_view`（`include/lunivect/media_ui.h`）驱动 `VideoView` 与 `LnvMediaPlayer`；
  - 通过 `LNV_TIMELINE_EXTERNAL_SYNC | LNV_ANIM_ABSOLUTE_CLOCK` 与 `lnv_timeline_sync_clock(driver, tl, content_ns, generation)` 由音频内容时钟驱动 `LnvStoryboard`，Seek 时随 `generation + 1` 确定性复位且不误触发未来标记。

## 2. 自动化验收项（CI）

| 验证项 | 测试目标 | 覆盖内容 |
|---|---|---|
| 背景视频与音频时钟同步 | `app.player_demo.opus_bg_storyboard_osu` | 加载合成 AV1 视频并接入 `VideoView` + `LnvMediaPlayer`，验证播放及 Seek 后视频呈现同步残差 ≤ 1 帧（≤ 34 ms） |
| Storyboard 联动与 Seek 复位 | `app.player_demo.opus_bg_storyboard_osu` | 由 `.osu` + `.osb` 编译 `LnvStoryboard`，校验 `F`/`M`/`S` 插值与 Break 标记，向前/向后 Seek（`generation + 1`）精确复位且无陈旧标记 |
| 合成 osu! 目录只读导入 | `app.player_demo.opus_bg_storyboard_osu` | 临时合成 `Songs/` 目录（正常谱面 + `.osb` + 路径穿越攻击样本），验证元数据/BPM/视频/Storyboard 解析正确、穿越路径全部拒绝、原文件字节与 `mtime` 未被改动 |
| 畸形输入模糊测试 | `fuzz.osu_parser.replay` / CI `Fuzz smoke` | `fuzz_osu_parser` 覆盖路径清洗、`.osu`/`.osb` 解析与 `LnvStoryboardBuilder` 编译全链路（60 s ASan+UBSan libFuzzer） |
| 短时长稳压测 | `app.player_demo.endurance_short` | 在 `LnvTrackingAllocator` 监控下连续执行 10,000 帧离线音频 + Storyboard 同步 + 定期 Seek 与 UI 刷新，断言音频欠载 = 0、活跃对象与活跃字节无增长、退出零泄漏 |

## 3. 人工 / 实机验收项（`manual`，待负责人）

以下项目无法在 CI 自动化覆盖，按任务书要求明确标注为 `manual`：

1. **72 小时真实连续播放长稳**（`01-reference-apps.md` §3）：物理设备连续播放 72 小时，核实音频欠载 = 0、进程工作集（Working Set）与句柄数无持续增长。
2. **外部 Opus 仓库迁移与最终体验验收**（`DECISIONS.md` R-18）：待负责人确定外部 Opus 仓库位置与迁移计划后另立任务执行。
