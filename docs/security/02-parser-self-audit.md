# Security 02 · 不可信输入解析器自审清单与 Fuzz 盘点（TR-SEC-01 / T4S-SEC-01）

> 更新日期：2027-01-02 · 任务：`TR-SEC-01`（全仓不可信输入解析器自审、68 目标名录同步守卫与 Linux ASan+UBSan 长时间 G-07 Fuzz 活动）
> 依据：`docs/security/01-threat-model.md`、`docs/release/1.0-checklist.md`（G-07）、`AGENTS.md`（§2、§4）
> 说明：本文供 1.0 发布核验与安全审计作为输入。所有条目均对照仓库源码、检查脚本与机器产出报告实核，零估算或手写数据。

---

## 1. 全局代码卫生核查（2027-01-02 实核全仓 `src/`、`tools/`、`apps/`）

对全仓全部 `.c` 实现文件扫描（排除 `third_party/`）：

- **不安全 C 标准库字符串/格式化函数**：`src/` 与 `apps/` 中 `strcpy`、`strcat`、`sprintf`、`vsprintf`、`gets`、`scanf`、`sscanf`、`atoi`、`atol`、`atof` 全部为 **0 处**；`tools/` 仅 1 处（`tools/layoutc/layoutc_main.c:607` 对本地 CLI `--indent` 参数调用 `atoi` 后立刻钳位检查 `1..16`，不接触外部不可信文档内容）。
- **Locale 相关浮点解析**：核心与全部解析器统一使用 `lnv_parse_f64` / `lnv_format_f64`（C-locale 无关，内含 Clinger 15 位快速路径与 C-locale `strtod` 后备）；`strtod` 仅保留在 `src/core/text.c`（`lnv_parse_f64` 内部实现）与测试框架 `tools/ai-eval/eval_harness.c`（不进发布库）。
- **分配尺寸溢出检查**：核心容器、图片、字体、`.lnvpak`、`.lnvlb`、Media 解封装、SVG、3D 模型导入、剪贴板与 IPC 解码均通过 `lnv_mul_overflow_size` / `lnv_add_overflow_size` 或 `lnv_alloc_array` 计算尺寸，所有分配检查 `NULL` 并向上返回 `LNV_ERR_OUT_OF_MEMORY`。
- **路径穿越与 Windows 保留设备名**：`src/core/fs.c`（`lnv_path_normalize`）与 `apps/player-demo/osu_importer.c` 均拒绝绝对路径、驱动器号、`..`、控制字符（`< 0x20` 与 `0x7F`）、尾随 `.`/空格及 Windows 保留设备名（含 `CONIN$`、`CONOUT$`、`COM0`–`9`、`LPT0`–`9`、`COM¹`–`³`、`LPT¹`–`³`）。
- **名录同步守卫（`tools/checks/check_repo.py` 规则 10）**：强制 `tests/fuzz/fuzz_*.c`、`tests/fuzz/corpus/<target>/`、`tests/CMakeLists.txt`（`LNV_FUZZ_TARGETS`）、`.github/workflows/ci.yml`、`tools/fuzz/run_campaign.py`（`TARGETS`）与 `.github/workflows/fuzz-extended.yml` 保持 1:1 严格一致，并拒绝工作流中与实际目标数不一致的硬编码数字。

---

## 2. 不可信输入解析器逐项审计表（68 个 Fuzz 目标 + 边界辅助）

| 模块 / 解析器 | 源码文件 | 威胁 ID | 硬上限与边界守卫 | 对应 Fuzz 目标 | 当前种子数（实核） | 审计结论 |
|---|---|---|---|---|---:|---|
| Core UTF-8 / UTF-16 编解码与校验 | `src/core/text.c` | T1, T13 | 单遍无分配，拒绝过长编码、代理区 `U+D800..U+DFFF` 与 `> U+10FFFF` | `utf8` | 142 | 通过 |
| Core C-locale 浮点解析与格式化 | `src/core/text.c` | T1, T13 | 记号长度上限 511 字节，拒绝 NaN/Inf，17 位往返精确保号（含 `-0.0`） | `parse_f64` | 10 | 本次补齐目标 |
| Core 沙箱路径规范化与 `LnvDirFileSystem` | `src/core/fs.c` | T3, T8 | `LNV_PATH_MAX_BYTES`（4096），段级校验，Windows 设备名与符号链接防逃逸 | `path` | 255 | 通过 |
| Core OS 文件路径处理与自然排序 | `src/core/file_path.c`, `src/core/text_natural.c` | T3, T13 | Windows / POSIX 双规则边界、UTF-8 校验、无溢出数字段比较 | `file_path` | 14 | 通过 |
| Core URL 解析与 `file:` 编解码 | `src/core/url.c` | T3, T13 | 严格百分号解码、NUL 拒绝、Windows/POSIX 路径转换上限 | `url` | 11 | 通过 |
| Core MIME 类型解析与匹配 | `src/core/mime.c` | T1, T13 | RFC 6838 token 字符集与参数长度上限 | `mime` | 25 | 通过 |
| Core ISO 日期时间解析与格式化 | `src/core/date.c` | T1, T13 | 严格日历有效性、模式校验、`LNV_DATE_STR_MAX_BYTES_` 缓冲上限 | `date_text` | 21 | 通过 |
| Core `.lnvpak` 资源包解析 | `src/core/pak.c` | T8 | `LNV_PAK_MAX_ENTRIES`（100k）、256 MiB 内存、4 GiB 文件、流式 CRC32C、ASCII 大小写冲突拒绝 | `lnvpak` | 96 | 通过 |
| Core `text/uri-list` 拖放/剪贴板文件列表 | `src/core/transfer.c` | T3, T13 | 路径数与总字节上限、仅接受绝对路径、拒绝 NUL 与非法 UTF-8 | `drop_uri_list` | 5 | 通过 |
| Core 2D 路径布尔/偏移/测量 | `src/core/path_ops.c` | T5, T17 | 顶点数/细分上限、非有限坐标拒绝 | `path_ops` | 3 | 通过 |
| Core JSON 读写与版本化配置 | `src/core/json_read.c`, `json_write.c`, `settings.c` | T1, T13 | 嵌套深度/字节上限、严格 UTF-8 与代理对校验、模式类型校验 | `json_read`, `json_write`, `settings_json` | 11 / 10 / 4 | 通过 |
| Image PNG / JPEG 解码（Wuffs） | `src/image/image.c` | T5 | 内存安全 Wuffs 解码器 + 像素宽高与字节数溢出上限 | `image_png`, `image_jpeg` | 433 / 827 | 通过 |
| Image GIF / WebP / APNG 静帧与逐帧解码 | `src/image/codec_gif.c`, `codec_webp.c`, `image_anim.c`, `image.c` | T5 | 像素/字节溢出上限；`ANMF` 矩形先核对再解码；不按声称帧数预分配；工作内存清零 | `image_gif`, `image_webp`, `image_apng` | 9 / 11 / 4 | 通过 |
| Image 色彩块（cICP/iCCP/gAMA/cHRM）与 ICC 解析 | `src/image/image_color.c`, `src/image/icc.c` | T5 | ICC 标签数/偏移/LUT 维度上限、有限 HDR 亮度（`< 500000 nits`）、非有限半浮点拒绝 | `image_color`, `icc` | 12 / 22 | 通过 |
| Platform 剪贴板 BMP/DIB 解码 | `src/platform/clipboard_bmp.c` | T5, T13 | 宽高/步幅/调色板溢出守卫与位掩码校验 | `clipboard_bmp` | 11 | 通过 |
| Platform 剪贴板 `HTML Format` 与 `DROPFILES`/`HDROP` | `src/platform/clip_formats.c`, `win32_formats.c` | T3, T13 | 头部偏移边界校验、UTF-16/UTF-8 清洗、DIB 头预检 | `clip_html`, `drop_hdrop` | 8 / 11 | 通过 |
| Platform X11 XDND 与 X11/Wayland 共享传输状态机 | `src/platform/transfer_unix.c` | T11, T13 | 类型列表 `LNV_TRANSFER_MAX_TYPES`、INCR/管道接收上限 64 MiB、5 s 空闲 / 30 s 总超时、UTF-8/Latin-1 清洗、外部文件禁 MOVE | `xdnd_messages` | 4 | 通过 |
| Platform BCP-47 / POSIX 语言标签与列表 | `src/platform/locale.c` | T13 | 单标签 `LNV_LOCALE_TAG_MAX_LEN`、列表上限 64 项 / 4 KiB | `locale_tag` | 16 | 通过 |
| Platform 系统日期格式转换（Windows/CLDR/strftime） | `src/platform/date_style.c` | T13 | 单串上限 `LNV_DATE_STR_MAX_BYTES_`、UTF-8/UTF-16 合法性校验、仅接受通过模式检查的结果 | `date_style` | 8 | 本次补齐目标 |
| Platform Linux D-Bus 回复与 MPRIS2 来电（Portal Settings / MPRIS2 / Trash / FileTransfer） | `src/platform/system_prefs_linux.c`, `media_controls_linux.c`, `trash_linux.c`, `drag_out_wayland.c` | T11, T13 | Settings 变体解包深度 ≤ 4、sRGB `[0,1]` 有限值校验；MPRIS2 参数类型校验、倍速 `[0.25, 4.0]`、int64 钳位、入站队列 ≤ 64；FileTransfer 1 s 总限时、≤ 256 项且仅绝对路径 | `dbus_reply` | 8 | 本次补齐目标 |
| Platform 单实例本地 IPC 帧解码 | `src/platform/single_instance.c` | T11, T13 | `argc <= 64`、单参/`cwd <= 4096`、`token <= 256`、禁内嵌 NUL、强制 UTF-8 | `single_instance_ipc` | 2 | 通过 |
| Platform 文件监视事件队列 | `src/platform/fs_watch.c`, `fs_watch_win32.c`, `fs_watch_linux.c` | T3, T17 | 队列容量上限 + 满载合并与 `OVERFLOW` 退路 | `fs_watch_queue` | 33 | 通过 |
| Platform Linux `user-dirs.dirs` 解析 | `src/platform/folders.c` | T3, T13 | 严格引号闭合、`$HOME` 前缀与绝对路径检查、不越界读 | `user_dirs` | 11 | 通过 |
| Platform 排序器文本预处理与数字拼写 | `src/platform/collate.c` | T13 | `LNV_COLLATE_MAX_BYTES` 码点边界截断、无孤立代理项、`LNV_COLLATE_SPELLED_MAX_` 上限 | `collate` | 18 | 通过 |
| GPU 管线缓存头与校验（驱动加载前） | `src/gpu/common/pipeline_cache.c` | T8 | 魔数/版本/设备 UUID/CRC32C 严格校验，坏文件绝不交驱动 | `pipeline_cache` | 5 | 通过 |
| Render2D 2D 矢量路径三角化 | `src/render2d/path.c` | T5, T17 | 顶点数/曲线细分上限、非有限坐标拒绝、索引缓冲溢出检查 | `r2d_path` | 889 | 通过 |
| Render2D `.cube` LUT 色彩查找表 | `src/render2d/cube_lut.c` | T5 | 维度/域值/行数上限、有限浮点校验 | `cube_lut` | 3 | 通过 |
| Render2D 粒子“家”路径/像素采样 | `src/render2d/particles.c` | T5, T17 | 点数/步幅/宽高边界守卫 | `particle_homes` | 2 | 通过 |
| Render2D `LNVD` 二进制图形与 SVG 编译器 | `src/render2d/drawing.c`, `src/ext/svg/*.c` | T5, T17 | 节点数/嵌套深度/路径命令/渐变停靠点与栈深上限 | `drawing`, `svg` | 12 / 21 | 通过 |
| Text 字体解析与彩色字形（FreeType / HarfBuzz / COLRv1） | `src/text/font_match.c`, `raster.c`, `color_font.c`, `color_glyph.c` | T6 | 文件大小与 `LNV_TEXT_MAX_COLOR_*` 深度/裁剪/停靠点/位图尺寸上限 | `font` | 907 | 通过；`lnv_freetype` 保留 `TD-016` 单项豁免（§3） |
| Text 排版与断行（HarfBuzz / SheenBidi / libunibreak） | `src/text/layout.c`, `boundaries.c` | T6, T13 | `LNV_TEXT_MAX_LAYOUT_BYTES`（16 MiB）、run/style 边界校验 | `text_layout` | 3,167 | 通过；`lnv_sheenbidi` 保留 `TD-015` 宏（§3） |
| Text Android `/system/etc/fonts.xml` 解析 | `src/text/platform_android.c` | T6 | 家族/字体数上限、文件名防路径穿越校验 | `android_fonts_xml` | 35 | 通过 |
| UI `TextField` / `TextArea` 编辑与粘贴 | `src/ui/widgets/widget_text_field.c`, `widget_text_area.c` | T13 | 非法 UTF-8 清洗为 U+FFFD、码点边界截断、撤销栈回滚 | `text_field`, `text_area` | 3,829 / 3 | 通过 |
| UI 工作台布局 / 快捷键 JSON / 动画状态机 | `src/ui/widgets/widget_dock_space.c`, `ui_keymap.c`, `ui_machine.c` | T1, T13 | 节点/状态/转移/JSON 深度与大小上限、加载后树不变式核验 | `dock_layout`, `keymap_json`, `machine` | 16 / 4 / 48 | 通过 |
| UI 拖放类型匹配与重入事件 | `src/ui/ui_drop.c` | T13 | MIME 通配模式上限、回调重入销毁/取消守卫 | `drop_types`, `ui_drop_input` | 5 / 16 | 通过 |
| Layout `.lnvl` 词法/语法/增量语义/绑定 VM/`.lnvlb` | `src/layout/{syntax,sema,binary}/*.c` | T1, T2, T4 | 递归深度 ≤ 256、文件 ≤ 8 MiB、增量 vs 全量差分核对、绑定路径 ≤ 16 段/256 B、`.lnvlb` CRC32C 与 DAG 环检测 | `layout_syntax`, `layout_sema_inc`, `layout_bind`, `layout_binary` | 1,623 / 2,091 / 1,869 / 969 | 通过 |
| Layout 控件元数据 JSON 与 LSP JSON-RPC | `tools/layoutc/widgets_json.c`, `tools/lnvl-ls/lnvl_json.c`, `lnvl_ls_server.c` | T1, T11 | `Content-Length` 与 JSON 嵌套深度上限、`int64_t` 精确 id、UTF-8/UTF-16 越界钳位 | `widgets_json`, `lnvl_lsp` | 12 / 3,132 | 通过 |
| Media 音频解码（WAV / FLAC / MP3 / Ogg Opus / Vorbis / Win MF） | `src/media/media_dec_drlibs.c`, `media_dec_xiph.c`, `media_dec_platform.c` | T7 | 帧数/采样率/声道数/页大小上限、OOM/短读清理、Win MF 回调异步防重入（`KI-066`） | `media_wav`, `media_flac`, `media_mp3`, `media_ogg_opus`, `media_ogg_vorbis` | 1,361 / 2,731 / 838 / 878 / 1,037 | 通过；`lnv_ogg` 保留 `KI-052` 单项豁免（§3） |
| Media 元数据（ID3v2 / FLAC / Ogg / MP4） | `src/media/media_metadata.c` | T7 | 标签大小、封面 ≤ 16 MiB、atom 递归深度上限 | `media_meta_id3`, `media_meta_flac`, `media_meta_ogg`, `media_meta_mp4` | 1,232 / 3,044 / 1,027 / 1,118 | 通过 |
| Media 视频解封装（IVF / MP4 `av01`）与字幕（SRT / WebVTT） | `src/media/media_video_demux.c`, `media_subtitle.c` | T7 | 像素 ≤ 8192×4320、帧/采样表边界、dav1d ≤ 4 线程；字幕条目/字节/span 上限与 UTF-8 清洗 | `media_video_container`, `media_subtitle` | 3,918 / 1,280 | 通过 |
| Ext 3D 模型导入（glTF 2.0 / GLB / OBJ） | `src/ext/model_import/mi_gltf.c`, `mi_obj.c`, `mi_common.c` | T3, T5, T17 | 顶点/索引/缓冲/材质上限、相对资源路径沙箱校验 | `gltf`, `obj` | 12 / 5 | 通过 |
| Apps Rhythm 谱面与 Player Demo osu! 导入 | `apps/rhythm/rhythm_core.c`, `apps/player-demo/osu_importer.c` | T1, T3, T13, T17 | 谱面 ≤ 1 小时与事件上限；只读解析、文件大小上限与 Windows 设备名过滤 | `rhythm_chart`, `osu_parser` | 356 / 1,520 | 通过 |
| 其余有界只读辅助（不直接暴露公网/文件格式） | `src/core/thread.c`（cgroup 配额）, `src/platform/activation_x11.c`（`_TIME<u32>`）, `src/image/main_colors.c`（已解码像素聚类） | T17 | 4 KiB 栈缓冲与 `u64` 溢出检查；32 位无符号溢出拒绝无分配；128×128 采样、4096 栈格、0 堆分配 | 单元测试覆盖 | — | 通过 |

---

## 3. 第三方依赖 Sanitizer 豁免复核（2027-01-02）

逐一对照 `third_party/CMakeLists.txt` 实核，豁免清单与 2026-12-13 相比无新增：

| 登记号 | 依赖与锁定版本 | 豁免配置 | 2027-01-02 实核结论 |
|---|---|---|---|
| `TD-015` | `SheenBidi 3.0.0` | `SB_CONFIG_DISABLE_SCRATCH_MEMORY` | **维持保留**：关闭全局无锁暂存栈以消除 TSan 数据竞争 |
| `TD-016` | `FreeType 2.15.0` | `-fno-sanitize=pointer-overflow`（仅 `lnv_freetype`） | **维持保留**：`ftgloadr.c` 存在未加守卫的指针算术；ASan 与其余 UBSan 检查全部开启 |
| `KI-052` | `libogg 1.3.6` | `-fno-sanitize=pointer-overflow`（仅 `lnv_ogg`） | **维持保留**：`framing.c` 首次缓冲填充前存在 `NULL + 0` 指针算术；ASan 与其余 UBSan 检查全部开启 |

仓库自有全部 `src/`、`tools/`、`apps/` 与 `tests/` 源码保持 **0 处 Sanitizer 豁免**。

---

## 4. 长时间 Fuzz 活动状态（G-07）

- **当前 CI 冒烟覆盖**：全部 **68 个** libFuzzer 目标（`tests/CMakeLists.txt` `LNV_FUZZ_TARGETS`，由 `check_repo.py` 规则 10 强制与 `ci.yml`、`run_campaign.py`、`fuzz-extended.yml` 保持 1:1 同步）均在每个 PR 的 `Fuzz smoke (60 s per target)` 中以 Linux Clang ASan+UBSan 运行。
- **历史基线（2026-12-13，27 目标 Windows ASan 300 s）**：见 [`reports/2026-12-13-g07-fuzz-campaign.md`](../../reports/2026-12-13-g07-fuzz-campaign.md)（修复 `KI-066`）。
- **TR-SEC-01 68 目标 Linux Clang ASan+UBSan G-07 活动（2027-01-02）**：进行中（`fuzz-extended.yml`，`max-parallel: 6`，单目标 ≥ 3600 s 直到最后 25% 新增覆盖 ≤ 1.0%，`-merge=1` 最小化语料入库并限制单目标 ≤ 256 KiB、总计 ≤ 6 MiB；活动完成后更新本节与机器生成合并报告）。
