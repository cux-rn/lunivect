# Handoff: T4-MED-03 / #152 / #154 / #157 / #158 非阻塞跟进与 KI-057 修复

- **日期**：2026-12-10
- **分支**：`neon/T4-MED-03-nonblocking-followups`（基于 `#158`）
- **状态**：`implemented (Windows 本机验证通过，待 CI 全平台验证)`

## 变更清单

1. **#154 非阻塞（视频 8K UHD 像素上限对齐）**：
   - `src/media/media_video_demux.c`（`lnv_vid_validate_dims_`）与 `src/media/media_video_dav1d.c` 统一在打开阶段强制单边 `≤ 8192` 且总像素 `≤ 8192 × 4320 = 35,389,440`（支持横屏 `8192×4320` 与竖屏 `4320×8192`，拒绝 `8192×8192` 返回 `LNV_ERR_LIMIT_EXCEEDED`）；
   - 更新 `include/lunivect/media.h`（重新生成 `docs/api/reference/media.md`）与 `docs/rfc/0019-media-video-player-and-subtitles.md` §3.2 明确说明；
   - `tests/media/test_media_video.c` 新增 `8192×8192` 拒绝、`8192×4320` 与 `4320×8192` 放行断言。
2. **#157 非阻塞（字幕查询复杂度注释）**：
   - `src/media/media_subtitle.c` 与 `include/lunivect/media.h` 将 `O(log N + K)` 注释修正为“一般情况 `O(log N + K)`，当开头存在跨查询时刻的超长字幕时最坏 `O(N)`”。
3. **#158 非阻塞 1 & 2（`VideoView` 缩放矩形提取与 `fit=none` 文档）**：
   - `src/ui/widgets/widget_video_view.c` 将目标矩形计算抽出为内部可测函数 `lnv_wvv_compute_fit_rect_`（声明于 `src/ui/ui_internal.h`）；
   - `tests/ui/widgets/test_video_view.c` 新增 `ui.video_view.fit_rect_math`，覆盖 5 种缩放模式（`contain`/`cover`/`fill`/`none`/`scaleDown`）× 横/竖两种比例与小图不放大对照（14 组精确数值断言）；
   - `metadata/widgets/VideoView.json`、`docs/api/widgets/VideoView.md` 与 `docs/rfc/0019-media-video-player-and-subtitles.md` §6.1 写明 `fit=none` 时 1 个视频像素按 1 DIP 居中显示。
4. **#152 非阻塞（`LnvWidgetCallbacks` 指定初始化器推荐）**：
   - `include/lunivect/ui.h`（同步至 `docs/api/reference/ui.md`）与 `tools/metagen/skill_rules.md`（同步至 `SKILL.md`）补充推荐使用 C99 指定初始化器初始化 `LnvWidgetCallbacks` 的说明。
5. **`KI-057`（`T4-VAL-02` 暴露的 Game2D 音效池缺陷）**：
   - `src/game2d/g2d_sfx.c`（`lnv_g2d_sfx_play`）在写入一次性 SFX PCM 后补充 `lnv_audio_stream_mark_eos`，使播完的声部干净进入 `LNV_AUDIO_STREAM_ENDED` 而不再持续上报 `LNV_AUDIO_EVENT_UNDERRUN`；
   - `tests/game2d/test_game2d.c`（`game2d.sfx_pool`）补充先复现（修复前失败：`underrun_events = 3/5`）后通过的 0 欠载与声部复用回归测试，并在 `KNOWN_ISSUES.md` 登记 `KI-057` 为已解决。
