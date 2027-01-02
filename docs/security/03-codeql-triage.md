# Security 03 · GitHub Code Scanning（CodeQL 与 OpenSSF Scorecard）存量警告分类（TR-SEC-02）

> 核查日期：2027-01-03 · 任务：`TR-SEC-02`（`main` 分支存量 Code Scanning 告警逐条核查与分类）
> 核查基线：`main`（`9d5474357`），共 **218 条**未关闭告警（CodeQL **212 条**，OpenSSF Scorecard **6 条**）。
> 说明：本文仅做实核分类与可达性记录，**未在 GitHub 上关闭（dismiss）任何告警**，待负责人复核后统一决定是否关闭。所有源码位置与结论均对照实际代码核实。

---

## 1. 总览统计

| 归属区域 | 告警数 | 属实缺陷 | 误报 / 设计如此 / 不可达 | 备注 |
|---|---:|---:|---:|---|
| `src/`（产品源码） | 6 | 0 | 6 | 逐条实核见 §2.1 |
| `apps/`（示例应用） | 2 | 0 | 2 | 标准 `fopen(..., "wb")` 受 `umask` 约束，见 §2.2 |
| `tools/`（命令行工具） | 10 | 0 | 10 | CLI 显式接受 `argv` 文件路径与 `fopen`，见 §2.3 |
| `tests/`（测试代码） | 6 | 0 | 6 | 测试临时文件写入/清理与 CLI UCD 参数，见 §2.4 |
| `benchmarks/`（基准程序） | 19 | 0 | 19 | CLI 基准输入/输出路径与 `fopen`，见 §2.5 |
| `examples/`（示例目录） | 0 | 0 | 0 | 0 条告警 |
| `build/`（构建临时与单文件合并产物） | 29 | 0 | 29 | CMake `TryCompile` 探测与 `amalgamation` 重复报告，见 §2.6 |
| OpenSSF Scorecard（仓库治理与漏洞扫描） | 6 | 0（代码不可达） | 6 | 含 `CVE-2026-137078` / `CVE-2026-137079` 实核，见 §3 |
| `third_party/`（10 个内嵌第三方库） | 140 | 0（均无可达风险） | 140 | 按库与规则归类并核实不可信输入可达性，见 §4 |
| **合计** | **218** | **0** | **218** | 全部告警均已核查并归档 |

---

## 2. 自有代码与构建产物逐条分类（72 条）

### 2.1 `src/`（6 条）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#124` | `cpp/incorrect-allocation-error-handling` | `src/audio/dsp/dsp_stretch.cpp:96` | 误报（必须保留） | `new (mem) LnvAudioStretchInst_()` 使用 placement `new`（本身不抛出 `std::bad_alloc`），但该行同时执行 `LnvAudioStretchInst_()` 构造函数，内部构造第三方模板 `signalsmith::stretch::SignalsmithStretch<float>(long)`（其声明未标 `noexcept`）。按 ADR-0014 条件 1，C++ 异常严禁跨越 `extern "C"` 边界，因此 `try/catch` 保护的是对象构造而非 placement 分配，不可删除。 |
| `#141` | `cpp/path-injection` | `src/core/thread.c:553` | 误报 | 读取内核伪文件 `/proc/self/cgroup` 取得 cgroup v2 相对路径，在 `lnv_cpu_parse_proc_self_cgroup_()` 中已经 `lnv_cpu_cgroup_path_safe_()`（`thread.c:771–785`）严格校验：必须以 `/` 开头、拒绝控制字符（`< 0x20` / `0x7F`）、拒绝任意 `..` 路径段；随后仅以只读方式打开 `/sys/fs/cgroup<rel>/cpu.max` 读取 CPU 配额。 |
| `#142` | `cpp/path-injection` | `src/core/thread.c:572` | 误报 | 同 `#141`，为 cgroup v1 相对路径经 `lnv_cpu_cgroup_path_safe_()` 校验后只读打开 `/sys/fs/cgroup/cpu[,cpuacct]<rel>/cpu.cfs_quota_us`。 |
| `#143` | `cpp/path-injection` | `src/core/thread.c:573` | 误报 | 同 `#141`，对应只读打开 `/sys/fs/cgroup/cpu[,cpuacct]<rel>/cpu.cfs_period_us`。 |
| `#579` | `cpp/system-data-exposure` | `src/platform/single_instance.c:1999` | 误报（设计如此） | 辅助进程按 RFC-0023 读取同会话环境变量 `DESKTOP_STARTUP_ID`，经仅限当前用户访问（目录权限 `0700`、核对 `fstat` UID）的本机 `AF_UNIX` 套接字发给主实例，用于 X11 激活前置窗口；数据不离开本机或当前用户会话。 |
| `#580` | `cpp/system-data-exposure` | `src/platform/single_instance.c:1999` | 误报（设计如此） | 同 `#579`，对应 Wayland 的 `XDG_ACTIVATION_TOKEN` 环境变量，仅通过同 UID 私密 `AF_UNIX` 套接字转发给主实例以激活窗口。 |

### 2.2 `apps/`（2 条）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#227` | `cpp/world-writable-file-creation` | `apps/rhythm/rhythm_core.c:793` | 误报 | 使用标准 C `fopen(path, "wb")` 保存本地节奏游戏谱面文件。POSIX 下 `fopen` 使用 `0666 & ~umask`（常规桌面环境为 `0644`），非 SUID 程序亦非敏感凭据文件。 |
| `#226` | `cpp/world-writable-file-creation` | `apps/rhythm/rhythm_core.c:1157` | 误报 | 同 `#227`，保存本地延迟校准 JSON 文件（`fopen(path, "wb")`），受进程 `umask` 约束。 |

### 2.3 `tools/`（10 条）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#160`, `#161`, `#162` | `cpp/path-injection` | `tools/ai-eval/eval_harness.c:384, 414, 472` | 误报 | 本地评测命令行工具，按设计打开调用方在 `argv` 中显式传入的输入/基线文件路径。 |
| `#163`–`#168` | `cpp/path-injection` | `tools/layoutc/layoutc_main.c:479, 484, 504, 551, 629, 655` | 误报 | 离线布局编译器 `layoutc`，按设计读写调用方通过 `argv` 指定的 `.lnvl`、schema JSON 与输出 `.lnvlb` 文件路径。 |
| `#245` | `cpp/world-writable-file-creation` | `tools/layoutc/layoutc_main.c:48` | 误报 | `write_file_all_()` 使用标准 C `fopen(path, "wb")` 写出编译产物，权限由进程 `umask` 决定，非凭据文件。 |

### 2.4 `tests/`（6 条）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#238` | `cpp/world-writable-file-creation` | `tests/apps/test_player_demo.c:422` | 误报 | 单元测试辅助函数 `pd_write_text_file_()` 调用 `fopen(path, "wb")` 生成测试用临时 `.osu`/`.osb` 文件。 |
| `#1` | `cpp/toctou-race-condition` | `tests/apps/test_player_demo.c:715` | 误报 | 单元测试结束时在私有临时目录内调用 `remove(osu1_path)` 清理本测试刚创建的合成文件，无安全边界跨越。 |
| `#240`, `#241` | `cpp/world-writable-file-creation` | `tests/game2d/test_game2d.c:902, 906` | 误报 | 单元测试使用 `fopen(..., "wb")` 写入测试夹具 `lnv_g2d_test_raw.bin` 与 `lnv_g2d_test_1x1.png`。 |
| `#158`, `#159` | `cpp/path-injection` | `tests/text/test_unicode_breaks.c:225, 228` | 误报 | 命令行 UCD 校验工具，按设计读取 `--grapheme` 与 `--linebreak` 命令行参数指定的 Unicode 官方测试数据文件。 |

### 2.5 `benchmarks/`（19 条）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#125`–`#133`（9 条） | `cpp/path-injection` | `bench_audio_dsp.c:226`、`bench_g2d_rhythm.c:224`、`bench_layout_parse.c:200`、`bench_lsp_inc.c:212`、`bench_media_video.c:109,128,183`、`bench_list_1m.c:395`、`bench_gallery_ui.c:587` | 误报 | 本地基准命令行程序，按设计打开调用方在 `argv` 中指定的媒体测试素材与 JSON 报告输出路径。 |
| `#221`–`#225`, `#228`–`#232`（10 条） | `cpp/world-writable-file-creation` | 同上 7 处输出路径，另加 `benchmarks/render2d/bench_render2d.c:481, 537, 619` | 误报 | 本地基准程序通过标准 C `fopen(path, "w"/"wb")` 写出性能报告或测试数据，权限受进程 `umask` 约束。 |

### 2.6 `build/`（29 条，均为构建期临时/合并生成文件）

| 告警号 | 规则 | 位置 | 结论 | 理由 |
|---:|---|---|---|---|
| `#950`, `#951`, `#952` | `cpp/uninitialized-local` | `build/linux-gcc-release/CMakeFiles/CMakeScratch/TryCompile-RHispx/src.c:5, 8` | 误报 | CMake 配置阶段生成的编译器特性探测临时源码，不属于项目源码也不进入任何产物。 |
| `#134`–`#136`, `#138`–`#140`（6 条） | `cpp/path-injection` | `build/.../amalgamation/out*/lunivect.c:12089, 12108, 12109` | 误报（重复） | 单文件合并产物中复制的 `src/core/thread.c:553, 572, 573`，同 `#141`–`#143`。 |
| `#535` | `cpp/path-injection` | `build/.../amalgamation/out-full/.../lunivect.c:39982`（对应 `src/platform/single_instance.c:1640`） | 误报 | `lnv_si_posix_paths_()` 读取 `getenv("XDG_RUNTIME_DIR")` 后先经 `lnv_si_posix_is_safe_xdg_()`（`single_instance.c:1623–1638`，要求绝对路径、禁止控制字符与 `..`），随后在 `lnv_si_posix_ensure_dir_()` 中以 `O_RDONLY \| O_DIRECTORY \| O_NOFOLLOW` 打开，并经 `fstat` 核对 `st_uid == geteuid()` 与 `fchmod(dfd, 0700)`，防符号链接与 TOCTOU；不合格时退回 `/tmp/lnv-<uid>`。 |
| `#577`, `#578` | `cpp/system-data-exposure` | `build/.../amalgamation/out-full/.../lunivect.c:40297` | 误报（重复） | 单文件合并产物中复制的 `src/platform/single_instance.c:1999`，同 `#579`–`#580`。 |
| `#18`–`#34`（17 条） | `cpp/integer-multiplication-cast-to-long` | `build/.../amalgamation/out-full/.../third_party/{miniaudio/miniaudio.h, speexdsp/libspeexdsp/resample.c}` | 误报（重复） | 单文件合并测试目录复制的 `miniaudio`（16 条）与 `speexdsp`（1 条），同 §4 对应条目。 |

---

## 3. OpenSSF Scorecard 告警（6 条）

| 告警号 | 规则 | 结论 | 说明 |
|---:|---|---|---|
| `#253` | `BranchProtectionID` | 仓库治理项 | `main` 分支保护规则设置，由负责人在 GitHub 仓库设置中决定。 |
| `#254` | `DependencyUpdateToolID` | 仓库治理项 | 未配置 Dependabot / Renovate（依赖按 `third_party/MANIFEST.json` 人工锁定并经审核升级）。 |
| `#257` | `CodeReviewID` | 仓库治理项 | 个人单账户仓库合并流程导致 Scorecard 无法识别 GitHub PR Approve（见 `AGENTS.md` §3 第 5 条，采用评论审查）。 |
| `#258` | `MaintainedID` | 仓库治理项 | 仓库创建不足 90 天的固定提示。 |
| `#259` | `CIIBestPracticesID` | 仓库治理项 | 尚未登记 OpenSSF Best Practices 徽章（low）。 |
| **`#256`** | **`VulnerabilitiesID`** | **影响已核实：在 Lunivect 中不可达** | 检出内嵌 `third_party/vorbis`（1.3.7）的两条 OSV 漏洞：**`CVE-2026-137078`** 与 **`CVE-2026-137079`**，逐一核查如下：<br>1. **`CVE-2026-137078`**：`vorbisfile.c:1857` `ov_time_tell()` 在跳转失败使 `vf->pcm_offset == -1` 后发生堆越界读（`vf->vi[-1].rate`）。全仓扫描确认 Lunivect **从未调用 `ov_time_tell()`**。<br>2. **`CVE-2026-137079`**：`vorbisfile.c:2226` `_ov_getlap()` 在连续两次 crosslap 跳转时发生栈缓冲区溢出；该函数仅由 `ov_crosslap` 及 `ov_*_seek_lap` 系列函数调用（`vorbisfile.c:2315, 2398, 2480`）。全仓扫描确认 `src/media/media_dec_xiph.c` 仅调用 `ov_open_callbacks`、`ov_info`、`ov_streams`、`ov_pcm_total`、`ov_read_float`、`ov_pcm_seek`、`ov_pcm_seek_page`、`ov_pcm_tell`、`ov_clear`，**从未调用任何 `*_lap` 或 `ov_crosslap` 函数**。<br>结论：两条漏洞在 Lunivect 中均不可由不可信输入触发；待上游 `libvorbis` 发布修复版本后同步升级内嵌版本即可消除 Scorecard 告警。 |

---

## 4. `third_party/` 告警按库与规则归类及不可信输入可达性分析（140 条）

按规则禁止修改 `third_party/` 源码；本节重点核查**外部不可信输入（文件、剪贴板、拖放、网络/IPC）能否到达对应位置**，以及是否存在需要我方挡住的边界问题。

| 内嵌库 | 规则 | 告警数（告警号） | 不可信输入是否可达 | 分析与风险结论 |
|---|---|---:|---|---|
| `dr_libs` | `cpp/uncontrolled-allocation-size` | 3（`#169`–`#171`） | **不可达** | 位于 `dr_flac.h:7185, 7217, 7307`（`DRFLAC_METADATA_BLOCK_TYPE_PICTURE` 解析封面），整段由 `if (onMeta)` 守卫（`dr_flac.h:7152`）。`src/media/media_dec_drlibs.c` 仅调用 `drflac_open()`，向内部传 `onMeta = NULL`（`dr_flac.h:9571`），完全跳过该路径。FLAC 封面由我方 `src/media/media_metadata.c` 解析并有 16 MiB 上限及 `media_meta_flac` 模糊测试保护。 |
| `dr_libs` | `cpp/suspicious-pointer-scaling` | 30（`#172`–`#201`） | 可达（FLAC 解码） | `dr_flac.h` 中 SSE2 SIMD 解码循环将 `int32_t *` 样本缓冲转为 `const __m128i *` 做 16 字节步进；属于有意 SIMD 优化，`media_flac` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `SDL3` | `cpp/integer-multiplication-cast-to-long` | 21（`#60`–`#67`, `#70`–`#82`） | **不可达** | 其中 9 条在 `SDL_audiocvt.c`（4）、`SDL_audioqueue.c`（3）、`SDL_camera.c`（1）、`SDL_render.c`（1），`third_party/CMakeLists.txt:75` 已显式关闭 `SDL_AUDIO`/`SDL_CAMERA`/`SDL_RENDER`；其余 8 条在 `SDL_stretch.c`/`SDL_surface.c`/`stb_image.h`/`miniz.h`（Lunivect 不用 SDL 解码或缩放外部图片，图像解码全走 Wuffs）；最后 4 条在 `SDL_waylandwindow.c`（3，应用自设窗口图标尺寸）与 `SDL_x11toolkit.c`（1，SDL 消息框，未使用）。均不接触不可信外部输入。 |
| `SDL3` | `cpp/toctou-race-condition` | 1（`#2`） | **不可达** | `SDL_dbus.c:525` 为 `SDL_OpenURL` 在 Linux 桌面门户打开本地路径前的 `stat()` + `open(O_RDONLY \| O_CLOEXEC)` 检查，仅由应用主动请求打开 URL 时触发，非不可信文件解析路径。 |
| `miniaudio` | `cpp/integer-multiplication-cast-to-long` | 16（`#35`–`#50`） | **不可达** | `miniaudio.h` 音频设备输出裁剪与环形缓冲字节计算（`frameCount * channels`、`subbufferSizeInFrames * bpf`）。声道数（`<= 8`）、采样率（`<= 384 kHz`）与缓冲帧数均由我方音频引擎严格校验并限定为小常数，不可由外部输入放大至溢出。 |
| `opus` | `cpp/integer-multiplication-cast-to-long` | 16（`#92`–`#107`） | 部分可达（仅 3 条） | **13 条不可达**：位于编码器（`celt_encoder.c`、`burg_modified_FLP.c`、`residual_energy_FLP.c`、`opus_projection_encoder.c`）及投影解码器（`opus_projection_decoder.c`、`mapping_matrix.c`），Lunivect 仅使用 `opus_multistream_decoder_*`。<br>**3 条可达**（Ogg Opus 解码）：`celt/quant_bands.c:380` 与 `celt/vq.c:274` 是 `float` 乘积转 `double` 传给 `floor()`（无整数溢出）；`silk/CNG.c:115` 为 `(nb_subfr - 1) * subfr_length * sizeof(opus_int32)`，其中 `nb_subfr <= 4`、`subfr_length <= 80`，最大 960 字节，不可能溢出。经 `media_ogg_opus` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `vorbis` | `cpp/integer-multiplication-cast-to-long` | 13（`#108`–`#120`） | 部分可达（仅 3 条） | **10 条不可达**：位于编码器（`envelope.c:258`、`psy.c` 9 处）。<br>**3 条可达**（Ogg Vorbis 解码）：`floor0.c:125, 135` 与 `lsp.c:259` 均为 `float` 算术结果隐式提升为 `double` 传入 `toBARK`/`floor`/`cos`，并非整数乘法溢出。经 `media_ogg_vorbis` ASan+UBSan 模糊测试 0 崩溃。 |
| `signalsmith-linear` | `cpp/suspicious-pointer-scaling` | 12（`#202`–`#213`） | **不可达** | `fft.h` 将 `std::complex<float> *` 转为 `float *` 做实部/虚部步进（C++11 `[complex.numbers]` 保证标准数组布局兼容），且仅处理内部已解码浮点音频块，尺寸由我方上界固定。 |
| `signalsmith-linear` | `cpp/integer-multiplication-cast-to-long` | 1（`#55`） | **不可达** | `stft.h:688` 为 `float * float` 累加进 `double`，仅在配置内部窗函数时运行。 |
| `signalsmith-stretch` | `cpp/integer-multiplication-cast-to-long` | 3（`#52`–`#54`） | **不可达** | `signalsmith-stretch.h:81, 87, 93` 在 `configure()` 中按 `bands * channels`、`outputLatency() * channels` 分配缓冲，我方 `dsp_stretch.cpp` 已限定 `channels <= 8`、`sample_rate <= 384 kHz`，乘积远小于 `INT_MAX`。 |
| `dav1d` | `cpp/integer-multiplication-cast-to-long` | 7（`#83`–`#89`） | 可达（AV1 视频） | `cdef_apply_tmpl.c:138–140`、`lr_apply_tmpl.c:48`、`recon_tmpl.c:1078, 1101, 1106` 为行/块偏移计算。Lunivect 在解封装层硬限制视频尺寸 `<= 8192×4320`，此时 `sby <= 68`、`stride <= 16384`、`ow4 <= 32`、`h_mul <= 4`，所有乘积均远低于 32 位有符号上界。经 `media_video_container` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `dav1d` | `cpp/world-writable-file-creation` | 1（`#244`） | **不可达** | `include/common/dump.h:40` 为上游未启用的调试转储内联函数，Lunivect 构建中从未调用。 |
| `freetype` | `cpp/integer-multiplication-cast-to-long` | 2（`#90`–`#91`） | 可达（字体文件） | `sfobjs.c:753` 与 `ttgxvar.c:2826` 为可变字体 `fvar` 轴/命名实例表偏移与结构体大小计算；FreeType 已在 `sfnt_init_face` 中依据表长度校验 `num_axes`/`num_instances` 上界（`ttgxvar.c:2806` 明确注释不会发生 32 位溢出）。经 `font` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `freetype` | `cpp/suspicious-pointer-scaling` | 5（`#214`–`#218`） | 可达（字体文件） | `ttgxvar.c:4322–4323` 与 `ttinterp.c:6346–6348` 为 FreeType 有意将 `FT_Vector *`（`struct { FT_Pos x, y; }`）偏移 1 个 `FT_Pos` 从而复用 `.x` 路径处理 `.y` 坐标。经 `font` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `speexdsp` | `cpp/integer-multiplication-cast-to-long` | 5（`#51`, `#56`–`#59`） | **不可达** | `resample.c:412–415` 为 `float * float` 转 `double`（非整数溢出）；`resample.c:715` 为内部重采样滤波器长度乘过采样率（`filt_len <= 256`、`oversample <= 32`，由我方质量档位固定）。 |
| `harfbuzz` | `cpp/integer-multiplication-cast-to-long` | 3（`#121`–`#123`） | 部分可达（仅 1 条） | **2 条不可达**：`hb-open-type.hh:1337` 与 `hb-ot-layout-common.hh:4117` 位于字体子集化/序列化路径（`TRACE_SERIALIZE`），Lunivect 从未调用 HarfBuzz 子集化器。<br>**1 条可达**（可变字体）：`hb-ot-layout-common.hh:3128` 为 `(wordCount() + regionIndices.len) * (longWords() ? 2 : 1)`，两项均为 16 位无符号数（最大 `65535`），乘积最大 `262140`，不可能溢出 32 位 `unsigned int`。经 `font` 与 `text_layout` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |
| `harfbuzz` | `cpp/suspicious-pointer-scaling` | 1（`#219`） | 可达（字体排版） | `hb-machinery.hh:161` 为 HarfBuzz 惰性加载器 `hb_data_wrapper_t` 有意的零开销指针回退偏移（带 `static_assert(WheresData > 0)` 校验）。经 `font` 与 `text_layout` 1 小时 ASan+UBSan 模糊测试 0 崩溃。 |

---

## 5. 结论与后续建议

1. **自有代码 0 处属实缺陷**：全部 43 条自有代码告警（`src/` 6、`apps/` 2、`tools/` 10、`tests/` 6、`benchmarks/` 19）与 29 条构建产物告警均为误报、设计如此的 CLI/本地 IPC 行为或单文件合并重复报告。
2. **第三方告警 0 处可达安全隐患**：`dr_flac` 封面分配、SDL3 禁用子系统与 `libvorbis` 两条 OSV CVE（`CVE-2026-137078`、`CVE-2026-137079`）在 Lunivect 中均不可达；其余进入解析路径的告警均为 `float` 提升 `double`、有意 SIMD/结构体指针步进或已受上界约束的计算，且全部经过对应 1 小时 ASan+UBSan 模糊测试验证 0 崩溃。
3. **待负责人决定事项**：
   - 是否在 GitHub Code Scanning 中将 §2 的误报/测试/工具告警与 `build/` 构建产物告警批量标记为 `false positive` / `won't fix`（或在 CodeQL 配置中排除 `build/` 与 `third_party/` 以消除噪音）。
   - 待上游 `libvorbis` 发布修复 `CVE-2026-137078` / `CVE-2026-137079` 的版本后升级 `third_party/vorbis`，以消除 Scorecard `#256`。
