# ADR-0017: Phase 4 工具链（LSP JSON-RPC）、字幕、资源包（`.lnvpak`）与 Game2D 可选扩展依赖选型

- 状态：Accepted（2026-12-10，Claude）
- 日期：2026-12-10
- 作者：Neon
- 审查者：Claude
- 关联任务与设计文档：`T4-ADR-02`、`T4-LSP-01`、`T4-MED-03`、`T4-G2D-01`、`T4-RFC-05`；`docs/tasks/phase4-taskbook.md` §3.2；`docs/layout/02-compiler-pipeline.md` §7；`docs/multimedia/03-media.md` §7；`docs/multimedia/04-game2d-and-rhythm.md` §1；`docs/architecture/04-modules.md`；`docs/architecture/01-budget.md`

---

## 1. 背景与待决问题

Phase 4 引入四个涉及潜在第三方依赖边界的子领域，需在 `T4-LSP-01`（`lnvl-ls`）、`T4-MED-03`（字幕与 `VideoView`）与 `T4-RFC-05`/`T4-G2D-01`（Game2D 与 `.lnvpak`）开工前统一敲定依赖策略，守住“核心零重依赖、运行时不放 JSON 解析器、严禁 GPL/AGPL 及隐藏 LGPL 静态传染、最小二进制体积与全部不可信输入可 fuzz”四条红线：

1. **决策 1（`lnvl-ls` 的 JSON-RPC 2.0 传输与 JSON 解析）**：在 `tools/lnvl-ls/` 中自研受限 C17 RFC 8259 JSON 解析/生成器，还是入库轻量 MIT C 库（`yyjson` / `cJSON`）？
2. **决策 2（字幕解析边界）**：Phase 4 内置仅自研受限 SRT + WebVTT 解析器，并将 ASS/SSA 完整特效渲染（`libass`）明确划为 Phase 5+ 可选扩展，还是在 Phase 4 引入 `libass` / 自研 ASS 全量解析？
3. **决策 3（`.lnvpak` 资源包压缩与校验）**：Phase 4 `.lnvpak` v1 仅采用无压缩存储 + Castagnoli CRC32C（由 `RFC-0020` 在 Core 新增公共函数 `lnv_crc32c` 并从 Layout 迁入实现，头部预留压缩枚举位），还是在 Phase 4 引入 `lz4` / `zstd` 压缩依赖？
4. **决策 4（Game2D 可选 2D 物理扩展 `Box2D v3`）**：Phase 4 `Lunivect::Game2D` 仅内置轻量确定性碰撞（AABB/圆/凸多边形 SAT + 均匀网格），仅预留物理扩展位而不入库 `Box2D v3`，还是 Phase 4 直接入库？

所有候选库的上游版本、许可证与维护状态均于 2026-12-10 通过 GitHub 官方仓库 API 实地核验，未将任何候选源码入库。

---

## 2. 决策 1：`lnvl-ls`（LSP）的 JSON-RPC 2.0 传输与 JSON 解析

### 2.1 约束与需求

- `tools/lnvl-ls/` 是独立开发期工具可执行文件，直接链接 `Lunivect::LayoutSyntax`（只依赖 `Lunivect::Core`，零图形/平台依赖）；
- **运行时库（`liblunivect` / `Lunivect::Core`/`UI`/`Layout`）绝不包含任何 JSON 解析器**（延续 `T2-META-01` 约定）；
- 需处理 LSP 3.17 子集的 stdio `Content-Length: <N>\r\n\r\n<UTF-8 JSON>` 帧、JSON-RPC 2.0 请求/通知/响应/错误对象、UTF-16 代理对转义（`\uD83D\uDE00` 等，LSP 位置计算与字符串编辑高频出现），以及畸形输入对抗（`fuzz_lnvl_lsp` 必须覆盖帧层与 JSON 解析层）；
- 10k 行文档增量编辑诊断目标 ≤ 20 ms（本机 Release 报告，见 `T4-BENCH-04`），JSON 单条增量编辑报文通常仅数百字节至数 KB，解析耗时 < 0.05 ms，非性能瓶颈。

### 2.2 候选评估

| 方案 | 候选 / 版本（2026-12-10 核验） | 许可证 | 活跃度 | 源码规模 / 估算体积 | 优缺点 |
|---|---|---|---|---|---|
| **1A（推荐）** | **自研受限 C17 RFC 8259 JSON DOM + JSON-RPC 2.0 帧层**（仅位于 `tools/lnvl-ls/`） | MIT（本仓自研） | 与本仓同步 | 约 700–900 行 C17（~+15 KiB Release，仅工具可执行体，核心库 +0 B） | 零新增第三方依赖；直接接入 `LnvAllocator` + Arena；天然内置严格硬上限（帧 `Content-Length ≤ 16 MiB`、嵌套深度 `≤ 64`、对象键/数组项总数上限、合法 UTF-8 与 UTF-16 代理对严格校验）；无外部 CVE 追踪成本；与 `tools/layoutc/` 既有轻量 JSON 思路一致。缺点：需自行维护 ~800 行解析/转义代码并配全套正反单测与 fuzz |
| 1B | `ibireme/yyjson` `0.13.0`（2026-09-08 发布，2026-11-19 推送） | MIT | 高 | `yyjson.c` 433 KiB + `yyjson.h` 334 KiB（共 767 KiB 源码，工具体约 +120–160 KiB） | 性能极高、RFC 8259 完整、支持自定义分配器。缺点：为仅处理几 KB LSP 报文的开发工具引入 767 KiB 外部源码属于明显过重配置；且易诱使后续运行时代码误引用 |
| 1C | `DaveGamble/cJSON` `v1.7.19`（2025-09-09 发布，2026-09-16 推送） | MIT | 低（仅安全补丁） | 约 80 KiB 源码 | 体积小。缺点：历史安全漏洞密集（栈递归深度、整数/浮点边界）；分配器钩子为进程全局 `cJSON_InitHooks`（违反 `ADR-0007` 零全局状态）；维护不活跃 |

### 2.3 建议方案（1A）

- 采用 **方案 1A**：在 `tools/lnvl-ls/` 内自研受限 C17 RFC 8259 JSON + JSON-RPC 2.0 帧解析/生成器，**不向 `third_party/` 新增 JSON 依赖**；
- **协议编码与 `id` 精确解析要求（审定补充）**：
  - **LSP 3.17 `positionEncoding` 协商**：客户端在 `initialize` 能力中声明支持 `utf-8` 时优先协商 `utf-8`；不支持时退回 `utf-16`，由 `lnvl-ls` 负责行内字节偏移与 UTF-16 代码单元换算（UTF-16 代理对计 2 个单位），在 `T4-LSP-01` 中必须配备含 emoji（4 字节 UTF-8 / 2 个 UTF-16 代码单元）的行列换算单测；
  - **JSON-RPC `id` 精确解析**：JSON-RPC 2.0 的 `id` 可以是整数或字符串；整数 `id` 必须按 `int64_t` 精确解析与回写，严禁经由 `double` 转换导致精度丢失；
- 强制安全硬上限（超限返回 JSON-RPC `-32600` / `-32700` 错误或跳过损坏帧，绝不崩溃/OOM）：
  - 单帧 `Content-Length` 上限：`16 MiB`（与 `RFC-0015` 源码上限一致）；
  - HTTP 风格帧头总字节数上限：`4 KiB`（每行 ≤ 512 B、头行数 ≤ 32）；
  - JSON 最大嵌套深度：`64`；
  - 单条报文最大 JSON 节点（值/键）数：`262,144`；
  - 严格校验 UTF-8 与 `\uXXXX` UTF-16 代理对（孤立高/低代理项返回解析错误，不产生非法 UTF-8）；
  - 全量路径纳入 `tests/fuzz/fuzz_lnvl_lsp.c`（CI 60 s 冒烟 + 语料回放）。
- 若 Phase 5+ 工具链出现需要解析数十 MB JSON 资产（如大型 Tiled `.tmj` / glTF）的场景且实测自研成为瓶颈，再另立 ADR 评估为 `tools/` 单独引入 `yyjson`。

---

## 3. 决策 2：字幕解析边界（SRT / WebVTT vs ASS / `libass`）

### 3.1 候选评估

| 方案 | 候选 / 版本（2026-12-10 核验） | 许可证 | 传递依赖 | 优缺点 |
|---|---|---|---|---|
| **2A（推荐）** | **Phase 4 在 `Lunivect::Media` 内自研受限 C17 SRT + WebVTT 解析器**；ASS/SSA 特效与 `libass` 留作 Phase 5+ 可选扩展 | MIT（本仓自研） | 无（渲染侧仅由调用方/UI 复用既有 `Text` + `Render2D`，Media 不依赖 Text/UI） | 零第三方依赖、零许可证传染风险；纯 C17 接入 `LnvAllocator` 与 `LNV_ENABLE_MEDIA=OFF` 零链接守卫；白名单样式标签（`<b>`/`<i>`/`<u>` + 颜色）安全边界清晰，天然可配 `fuzz_media_subtitle`；完全满足 Phase 4 `T4-MED-03` 与 `VideoView` 需求 |
| 2B | `libass/libass` `0.17.5`（2026-06-24 发布，2026-12-08 推送） | ISC（自身） | 强依赖 FreeType、HarfBuzz、**FriBidi（LGPL-2.1）**（及可选 Fontconfig/CoreText/DirectWrite） | 业界最全 ASS/SSA 特效渲染器。缺点：**FriBidi 为 LGPL-2.1**，无法静态入库而不触发 LGPL 分发义务；与本仓已有 SheenBidi（Apache-2.0）重复且需改造适配层；需独立位图合成通道，超出 Phase 4 背景视频/播放器字幕范围 |
| 2C | Phase 4 内置完整 ASS/SSA 解析与特效引擎 | MIT（自研） | 无 | ASS/SSA 包含 `\pos`/`\move`/`\clip`/`\t`/`\k` 卡拉 OK 与矢量绘图命令，完整语义庞大且极易成为无底洞；若未来需要仅可在 Phase 5+ 单独做基础纯文本子集或动态加载 `libass` 扩展 |

### 3.2 建议方案（2A）

- 采用 **方案 2A**：Phase 4 `Lunivect::Media` 仅内置自研纯 C17 **SRT + WebVTT** 字幕解析器，**不入库 `libass`**，也不在 Phase 4 内置 ASS/SSA 解析；
- **模块职责硬边界（在 `RFC-0019` 中写死）**：字幕文本解析与时间轴数据结构归属 `Lunivect::Media`，文本排版与渲染严格归属调用方（如 `VideoView` 经 `Text` + `Render2D`），`Lunivect::Media` **永不依赖 `Text` 或 `UI`**；
- 不可信输入硬上限（在 `RFC-0019` 中正式定稿，此处确立原则）：
  - 单字幕文件/缓冲上限：`4 MiB`；
  - 单条 cue 文本上限：`4 KiB`（UTF-8 清洗，非法序列替换为 `U+FFFD`）；
  - 总 cue 条数上限：`65,536`；
  - 样式标签严格白名单：`<b>`/`<i>`/`<u>` 与有限颜色标签（`<font color=...>` / WebVTT 颜色类），其余 HTML/脚本/未知标签与 WebVTT `STYLE`/`NOTE` 注释块安全忽略，绝不透传可执行/原始标记；
  - 配套 `tests/fuzz/fuzz_media_subtitle.c`（CI 60 s 冒烟）；
- 完整 ASS/SSA 渲染留作 Phase 5+ 可选动态扩展（动态加载系统/外置 `libass` 共享库以遵守 LGPL-2.1 边界，或在 `TECH_DEBT.md` 登记后续评估）。

---

## 4. 决策 3：`.lnvpak` 资源包压缩与校验边界

### 4.1 约束与背景

`T4-RFC-05` 将制定独立格式规范 `specs/lnvpak-format.md`（参照 `specs/lnvlb-format.md`），为 `T4-G2D-01`（Game2D）和 `T4-VAL-02`（Lunivect Rhythm）提供单文件只读资源打包与 `LnvFileSystem` 挂载能力。

### 4.2 候选评估

| 方案 | 候选 / 版本（2026-12-10 核验） | 许可证 | 源码/体积增量 | 优缺点 |
|---|---|---|---|---|
| **3A（推荐）** | **`.lnvpak` v1 仅内置 `NONE`（无压缩直存）+ Castagnoli CRC32C（由 `RFC-0020` 在 Core 新增 `lnv_crc32c` 公共函数并迁入实现）**；文件头与条目表保留 `compression` 枚举字段（预留 `1 = LZ4`、`2 = ZSTD`） | MIT（零新依赖） | +0 B 第三方代码 | Phase 4 资源包内的主要资产（PNG/WebP/JPEG 图片、Opus/Vorbis/FLAC/MP3 音频、AV1/H.264 视频）均已采用高压缩率编码，二次压缩收益几乎为零且反而增加解压内存与 CPU 开销；布局已由紧凑二进制 `.lnvlb` 存储；无压缩支持零拷贝区间切片与直接流式随机 Seek（音视频 `LnvMediaSource` 无需整包解压入内存）；格式头预留字段确保未来无破坏升级 |
| 3B | `lz4/lz4` `v1.11.1`（2026-11-10 发布，2026-12-09 推送） | BSD-2-Clause（库代码；CLI 为 GPL-2.0，不可入库 CLI） | 仅库 `lz4.c`/`lz4.h` 约 +30–40 KiB | 解压极快（GB/s 级），适合未来 Phase 5+ 3D 未压缩顶点/网格/关卡数据；但 Phase 4 实际资产大多已压缩，此时入库缺乏收益且引入额外解压缓冲与解压缩炸弹防线测试工作 |
| 3C | `facebook/zstd`（`meta/zstd`）`v1.6.0`（2026-11-23 发布，2026-12-09 推送） | BSD-3-Clause / GPL-2.0 双许可（按 BSD-3-Clause 使用） | 仅解压器约 +90–140 KiB | 压缩率更高，同样更适合 Phase 5+ 3D 大型未压缩资产，Phase 4 过重 |

### 4.3 建议方案（3A）

- 采用 **方案 3A**：Phase 4 `.lnvpak` v1 **零新增压缩依赖**，仅支持 `compression = 0 (NONE)` 与 Castagnoli CRC32C 校验（校验头与索引表，及可选条目校验）；
- **Castagnoli CRC32C 归属 Core（避免 Game2D 依赖 Layout）**：当前仓库的 Castagnoli CRC32C 仅存在于 Layout 模块内部（`lnvl_crc32c`，`src/layout/binary/lnvl_binary.h:28`），而 `Lunivect::Game2D` 不得依赖 `Layout`。由 **`RFC-0020` 新增 Core 公共函数 `LNV_API uint32_t lnv_crc32c(const void *data, size_t len)`**（随 `RFC-0020` 审定），将实现迁入 `src/core/`，Layout 中的 `lnvl_crc32c` 改为转发或替换为 `lnv_crc32c`，并保留 `.lnvlb` 的既有 CRC32C 测试向量作为回归测试；
- 规范 `specs/lnvpak-format.md`（由 `RFC-0020` 定稿）明确：
  - 版本号、魔数、逐字段小端编码（禁止结构体 `memcpy`）；
  - 预留 `compression` 字段（v1 遇到非 `0` 返回 `LNV_ERR_UNSUPPORTED`）；
  - 不可信输入硬上限（条目数上限、路径总长/单路径长度上限、禁止 `..`/绝对路径/重复路径、偏移与区间溢出/越界校验，配 `fuzz_lnvpak`）。
- 未来 Phase 5+（3D 网格/大块未压缩数据）若有实测包体收益，再通过独立 ADR 启用 `compression = 1 (LZ4)` 或 `2 (ZSTD)`。

---

## 5. 决策 4：Game2D 可选 2D 物理扩展边界（`Box2D v3`）

### 5.1 候选评估

| 方案 | 候选 / 版本（2026-12-10 核验） | 许可证 | 活跃度 | 估算体积增量 | 优缺点 |
|---|---|---|---|---|---|
| **4A（推荐）** | **Phase 4 `Lunivect::Game2D` 仅内置轻量确定性几何碰撞（AABB/圆/凸多边形 SAT + 均匀网格查询）；不默认入库 `Box2D v3`**，仅在模块架构中预留独立可选物理扩展层位置 | MIT（本仓自研） | 与本仓同步 | +0 B 第三方依赖 | 完全满足 `T4-G2D-01` 与 `T4-VAL-02`（Lunivect Rhythm 4K 音游）及多数 2D 菜单/动作/弹幕/棋牌/视觉小说需求；保持 `Lunivect::Game2D` 轻量与零 SIMD/多线程物理求解器复杂性；避免给不需要刚体物理的应用增加构建时间与包体 |
| 4B | `erincatto/box2d` `v3.2.0`（2026-10-19 发布，2026-12-08 推送） | MIT | 高（纯 C17） | 约 +220–350 KiB Release | 现代纯 C17 刚体物理引擎，许可证清晰且支持多线程任务回调（可对接 `LnvJobExecutor`）。缺点：Phase 4 无任何验证应用依赖刚体物理，提前入库既违背“先证明需要再引入依赖”，又增加维护与跨平台测试负担 |

### 5.2 建议方案（4A）

- 采用 **方案 4A**：Phase 4 **不入库 `Box2D v3`**；`Lunivect::Game2D` 内置纯 C17 确定性 2D 几何碰撞与均匀网格空间查询（具体 API 归 `RFC-0020`）；
- 架构上预留未来可选扩展开关（如 `LNV_GAME2D_PHYSICS=OFF`，默认关闭，启用时作为独立可选子目标包装 `Box2D v3` MIT，绝不进入默认 GUI / `Game2D` 核心二进制），实际有 2D 物理需求时再立独立 ADR 与入库 PR。

---

## 6. 对模块依赖、体积预算与零链接的影响

按上述全部推荐方案（1A + 2A + 3A + 4A）：
- **新增运行时第三方依赖**：**0 个**（Phase 4 唯一新增运行时第三方依赖仍只有 `ADR-0008` 审定的 `dav1d 1.5.5`）；
- **新增开发期工具第三方依赖**：**0 个**；
- **`tools/checks/modules.json` 新增边（随 `RFC-0020` 审定补充，2026-12-10）**：
  - **Game2D → Image（可选，`"optional": ["audio", "image"]`）**：与既有 `text` 模块的 `"optional": ["image"]` 完全对称。理由：`LnvG2dAssets` 需要在后台工作线程中直接从 `LnvFileSystem` / `.lnvpak` 异步解码 PNG/JPEG 纹理并在属主线程上传为 `LnvRender2DImage`；同时保持编译期可选，关闭 `LNV_ENABLE_IMAGE=OFF` 时 `Game2D` 仍可独立编译且不链接 `Lunivect::Image`；
  - `LnvPak` 与 `LnvPakBuilder` 归入 `Lunivect::Core`（`include/lunivect/core/pak.h`，仅依赖 Core 自有的 `LnvFileSystem` 与 `lnv_crc32c`，不增加任何模块边，使纯 UI 应用也可挂载 `.lnvpak` 而无需链接 `Game2D`）；`Game2D` 不依赖 `Layout`；`tools/lnvl-ls/` 仅依赖 `Lunivect::LayoutSyntax` → `Lunivect::Core`；
- **二进制体积预算（`01-budget.md`）**：新增第三方依赖体积为 **0 字节**（Core 新增自研 `lnv_crc32c` 与精简 `.lnvpak` 只读/打包实现，无外部依赖）；
- **安全性与模糊测试**：新增三处自研解析器（`lnvl-ls` JSON-RPC 帧与 JSON、Media SRT/WebVTT 字幕、Core `.lnvpak` 读取器）全部强制配置硬上限与独立 libFuzzer 目标（`fuzz_lnvl_lsp`、`fuzz_media_subtitle`、`fuzz_lnvpak`）。

---

## 7. 审定决议（2026-12-10，Claude）

1. **OQ-1（`lnvl-ls` JSON）**：采纳 **方案 1A**（`tools/lnvl-ls/` 自研受限 C17 RFC 8259 JSON + JSON-RPC 2.0，零新增第三方依赖）。补充要求：LSP 3.17 协商 `positionEncoding`（优先 `utf-8`，不支持则退回 `utf-16` 并由 `lnvl-ls` 换算代理对，`T4-LSP-01` 补含 emoji 的行列换算测试）；JSON-RPC 整数 `id` 按 `int64_t` 精确解析，不经 `double`。
2. **OQ-2（字幕边界）**：采纳 **方案 2A**（Phase 4 仅内置自研受限 SRT + WebVTT，ASS/SSA 与 `libass` 留作 Phase 5+ 可选扩展）。在 `RFC-0019` 中写死边界：解析归 Media、排版绘制归调用方（`VideoView`），Media 不依赖 Text / UI。
3. **OQ-3（`.lnvpak` 压缩与 CRC32C）**：采纳 **方案 3A**（`.lnvpak` v1 仅 `NONE` 无压缩，预留压缩枚举字段，Phase 4 零新增压缩依赖）。更正 CRC32C 归属：当前仅存在于 Layout 的 `lnvl_crc32c`，由 `RFC-0020` 新增 Core 公共函数 `lnv_crc32c(const void *data, size_t len)` 迁入 `src/core/`，`.lnvlb` 既有测试向量保留为回归，确保 Game2D 不依赖 Layout。
4. **OQ-4（`Box2D v3` 物理扩展）**：采纳 **方案 4A**（Phase 4 不入库 `Box2D v3`，仅内置确定性几何碰撞并预留未来独立可选扩展位）。
