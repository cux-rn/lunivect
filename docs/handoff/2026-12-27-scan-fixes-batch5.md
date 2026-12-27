# 2026-12-27 · 第 5 批音频与视频审查问题修复（`neon/scan-fixes-2`）

- 分支：`neon/scan-fixes-2`（从 `origin/main` `c6e5b591a` 分出，仅改动 `include/lunivect/media.h`、`src/audio/`、`src/media/`、`tests/audio/`、`tests/media/`、`docs/api/reference/media.md`、`docs/known-issues/KI-1243..1256.md`、`CHANGELOG.md`）。
- 范围：音频与视频审查的 12 条确认问题 + 1 条偶发测试问题（`KI-1243`–`KI-1255`）及 2 条待确认项（含新登记 `KI-1256`）。

## 已完成项（全部严格先红后绿，每项独立提交）

| KI | 提交 | 摘要与用例 |
| :--- | :--- | :--- |
| `KI-1254` | `cc7dcc531` | 更新 `include/lunivect/media.h` 中 `lnv_media_audio_feeder_stats` 注释（写明短暂获取喂料互斥锁，禁止在实时线程调用）及 `src/media/audio_feeder.c` 过时注释；重新生成 `docs/api/reference/media.md`；`check_abi.py --check` 通过。 |
| `KI-1253` | `c0292cb7c` | `src/media/media_internal.h` 的 `lnv_media_frames_to_ns_` 改为 `lnv_media_mul_div_u64_` 饱和至 `INT64_MAX`；`media_player.c` 复用该实现，`audio_feeder.c` 同步防溢出。用例 `media.feeder.seek_large_frame_saturates`（改前 7 项失败，改后通过）。 |
| `KI-1252` | `510e9b005` | `src/media/media_video_demux.c` 在 `mdhd.duration == 0` 时改用 `lnv_vid_time_(stbl.shown_end_ns)`，并对 `mdhd`/`elst` 时长统一用 `lnv_vid_time_` 夹紧到 `LNV_MEDIA_TIME_LIMIT_NS`。用例 `media.video.mp4_duration_bframes_and_limit`（改前 2 项失败，改后通过）。 |
| `KI-1245` | `742e1a438` | `src/media/media_video_demux.c` 非视频轨（`soun` 等）仅解析 `stts`（仍保留上限与边界检查），不再套用视频 524,288 样本上限；核对 `media_source.c`/`media_metadata.c`/`media_dec_platform.c` 均已支持 64 位 `mdhd` v1 至 24h@384kHz。用例 `media.video.mp4_long_audio_track`（约 3.14h AAC、AV1+3.14h AAC、AV1+23.5h AAC；改前 3 项失败，改后通过）。 |
| `KI-1255` | `551f4fbcf` | `tests/media/test_media_player_transport.c` 的 `media.player.queue_with_errors` 情形 5 去掉固定 50 ms 休眠，改为等待 `q.mem[1].reached >= 44 + 2048*4`（最长 5 s）。注入每读 100 ms 延迟复现：旧实现失败（2 项），新实现通过（1.46 s）。 |
| `KI-1243` | `58044cd4f` | `src/media/media_player.c` `mp_feed_error_locked_` 在下一首已写入部分帧后出错时立即对 `l->stream` 调用 `lnv_audio_stream_mark_eos`（`p->line` 与 `p->other` 均生效），置 `l->eos = true` 与 `MP_AUDIO_DRAINING`；核对 `clear_next`/`audio_restart`/`seek` 取回并替换路径。用例 `media.player.queue_next_error_with_dsp_flushes`（改前情形 0/1 共 6 项失败，改后 4/4 情形通过）。 |
| `KI-1248` | `7e64cdcc0` | `src/media/media_player.c` `mp_place_next_locked_` 将反算后的 `fd.overlap_ns` 夹紧至 `LNV_MP_MAX_OVERLAP_NS`。用例 `media.player.queue_max_overlap_at_fractional_rate`（0.7x 与 1.3x；改前 2 项失败，改后通过）。 |
| `KI-1250` | `0ab335b6f` | `src/media/media_player.c` `mp_other_service_owner_` 在 `o->feed == NULL` 废弃流分支清除 `o->placed = false` 并在 `stop` 后置 `o->cmd = LNV_AUDIO_STREAM_STOPPED`；核对全文件 `placed`/`leaving` 其余路径无遗漏。用例 `media.player.leaving_other_stream_not_replayed`（改前 5 项失败，4 次虚假 `UNDERRUN`；改后通过）。 |
| `KI-1251` | `0acc3a6ee` | `src/media/media_player.c` `lnv_media_player_queue_next` 立即就绪时记录 `ready_ns`，`mp_check_end_locked_` 无音频解码器时用 `soonest_ns` 夹紧 `end_ns` 使晚排或晚定位后的下一首从 0 开始。用例 `media.player.late_queue_overlap_without_output_starts_at_zero`（改前 4 项失败，改后通过）。 |
| `KI-1244` | `720e2538d` | `src/media/media_player.c` `lnv_media_player_acquire_frame` 在 `chosen == NULL` 与环槽饱和复用路径均刷新 `pres_ring[current_slot].last_used_frame = lnv_gpu_current_frame(player->gpu)`。用例 `media.player.pres_ring_reuse_updates_last_used_frame`（含同帧双取与在途 `trim_memory`；改前 `LNV_ERR_STALE_HANDLE` 失败，改后通过）。 |
| `KI-1249` | `1462c8451` | `src/media/media_player.c` `on_device_restored` 在打开/跳转/启动线程任一步失败时调用 `mp_restore_rollback_owner_` 清理 `video_dec`/队列并保持 `DEVICE_LOST`（在持 `mtx` 下先启动工作线程再改状态发事件）；`DEVICE_LOST` 期间 `select_video_track` 仅记录选轨并推迟到恢复时打开。用例 `media.player.device_lost_rollback_and_track_select`（改前 125 项失败，改后 3 子情形全通过）。 |
| `KI-1247` | `85e975d3e` | `src/media/media_player.c` D3D11 NV12/P010 中间纹理尺寸向上取偶并按 `HRESULT` 翻译错误码（`pf.yuv` 保持真实奇数尺寸，Render2D UV 裁剪不绘制填充行列）；`src/media/media_video_mf.c` `CopySubresourceRegion` 拷贝框对齐偶数。用例 `media.mf.odd_dimensions_d3d11_zero_copy`（127×71、128×71、127×72；改前 6 项失败误报 `-2`，改后像素级匹配 0 误差）。 |
| `KI-1246` | `6012b1933` | `src/audio/audio_internal.h` 新增 `LnvAudioStreamRt_::rt_eos_pos`，`src/audio/audio_mixer.c` 在 `lnv_rt_render_stream_` 开头无锁无分配加载一次 `eos_write_pos` 供整块 `lnv_rt_follow_at_`、draining 判断与 `lnv_rt_peek_stream_f32_` 复用。用例 `audio.follow.eos_snapshot_consistent`（在 `follow_at` 与 `pull` 之间注入 `mark_eos`；改前 3 项失败，改后通过且 `lnv_audio_rt_probe` 零分配通过）。 |

## 待确认项结论

1. **待确认 #1（重采样器 EOS + `follow` 接缝）**：新增 `audio.follow.resampler_eos_short_lengths`（提交 `fe9adfbef`）离线遍历 `44100 → 48000` 与 `48000 → 44100` 各 `N = 1..500` 帧（共 1,000 组）：实测 `bad = 0, max_err = 0`，0 欠载，无 1 帧以上缝隙，无需修改 `audio_mixer.c`。
2. **待确认 #2（Windows `FreeLibrary(mfplat.dll)` 与 `BeginRead` 竞态）**：用双线程在 `BeginRead` 调用 `MFInvokeCallback` 前注入 300 ms 延迟并在窗口内销毁唯一解码器实测，`win_mf_destroy_` 确实在 `BeginRead` 完成前返回（随后 `MFInvokeCallback` 返回 `MF_E_SHUTDOWN` `0xC00D3E85`），但 Windows 11 在 `MFStartup(MFSTARTUP_LITE) → MFShutdown → FreeLibrary(mfplat.dll)` 后仍将 `mfplat.dll` 驻留于进程地址空间（独立空进程亦复验如此），未能复现卸载崩溃。已登记 `docs/known-issues/KI-1256.md`（状态 `open`，写明未证明，提交 `98dba4aee`）。

## 验证结果

- **Windows Debug**：
  - `lnv_audio_tests`（除 `audio.core.real_backend_smoke` 外的全部套件）：75/75 通过（63 + 12）。
  - `lnv_audio_rt_probe`：通过（`2000 callbacks, 137 seams, 0 allocs, 0 frees, 0 new/delete, 0 logs`）。
  - `lnv_media_tests`：`media.decode.`/`feeder.`/`metadata.`/`platform.`/`subtitle.`/`video.`/`golden.d3d11` 92/92 通过（`media.golden.vulkan` 因本机 Windows 无 lavapipe 软件 Vulkan ICD 失败，已在 Linux lavapipe 实测通过）；`media.player.` 195/195 通过；`media.mf.` 46/46 通过。
- **Linux Clang ASan+UBSan+LSan**（`linux-clang-asan`，`LSAN_OPTIONS` 加载 `tests/sanitizers/lsan.supp`，`LD_PRELOAD=libvulkan_lvp.so`）：
  - `lnv_audio_tests`（不含 `real_backend_smoke`）：75/75 通过，0 泄漏。
  - `lnv_audio_rt_probe`：通过。
  - `lnv_media_tests`：`media.decode..video` + `media.golden.vulkan`（0 像素偏差）+ `media.subtitle.` 89/89 通过；`media.player.` 195/195 通过，0 泄漏。
- **Linux GCC Release**（`linux-gcc-release`）：
  - `lnv_audio_tests`：75/75 通过；`lnv_audio_rt_probe`：通过；`lnv_media_tests`：89/89 + 195/195 通过。
- **静态与单文件合并检查**：
  - `check_registered_tests.py` 通过；`check_abi.py --check` 通过（719 函数）；`known_issues.py check --no-table` 通过（615 条目）；`check_repo.py` 通过。
  - `gccamal.sh`：`gcc rc=0`；`clangamal.sh`：`render2d` 与 `full` 的 C17 / C++17 均 `rc=0`。
  - `gccsyn.sh`（4 个非 Windows 源文件）通过；Windows `clang-cl`（`-Wpedantic -Wshadow -Wconversion -Wcast-qual -Wformat=2 -Wundef -Wnull-dereference -Werror`）检查全部改动 `.c` 文件无新增警告。
- **未测平台**：macOS、Android、iOS 未运行；未运行 `audio.core.real_backend_smoke` 与 `media_controls`。
