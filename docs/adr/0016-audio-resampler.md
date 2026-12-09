# ADR-0016: Audio 模块高质量重采样器选型（SpeexDSP 实测曲线与零分配探针）

- 状态：**Accepted**（2026-12-09，Claude）
- 日期：2026-12-09
- 提出：Neon（T3-ADR-04，Phase 3 Audio 准备）
- 关联：`RFC-0012` §3.4（Accepted，Audio 重采样质量目标与 ADR 约束）、`ADR-0013`（Accepted，miniaudio 仅设备层）、`ADR-0014`（Accepted，Audio DSP）、`docs/multimedia/02-audio.md`、`docs/architecture/14-dependencies.md`

---

## 背景

`ADR-0013` 选定 `miniaudio 0.11.26` 作为低层设备后端，但 `miniaudio 0.11` 内置重采样器仅提供线性插值（下方实测显示 44.1 → 48 kHz 在 0.90 × Nyquist 处滚降达 **−6.23 dB**、镜像衰减仅 **−8.75 dB**，96 → 48 kHz 阻带混叠抑制为 **0.00 dB**），无法满足 Hi-Fi 播放器在 `STANDARD` / `CREATIVE` 模式下的重采样音质要求。

`RFC-0012` §3.4 定下三项硬性指标：
1. **通带纹波**（44.1 → 48 kHz 与 96 → 48 kHz，`0` 至 `0.90 × Nyquist`）：**≤ ±0.05 dB**；
2. **阻带衰减**（镜像与带外混叠抑制）：**≥ 100 dB**；
3. **实时线程安全**：`process()` 期间 **0 堆分配、0 锁**，可精确查询固有延迟并计入 `LnvAudioPosition::dsp_latency_ns`；关闭 `LNV_ENABLE_AUDIO=OFF` 时零编译、零链接。

按 `AGENTS.md` §2 第 7 条，新增任何第三方运行时依赖前必须先通过本 ADR 实测对比并由 Claude 审定。

---

## 候选方案对比

| 方案 | 依赖 / 来源 | 许可（SPDX） | 近期维护 | 预计静态体积（x64 Release） | 语言与集成方式 | 优缺点摘要 |
|---|---|---|---|---|---|---|
| **方案 A（采纳）：`SpeexDSP 1.2.1` 重采样器** | Xiph 官方 `speexdsp-1.2.1.tar.gz`（仅取 7 文件：`resample.c`、`speex_resampler.h`、`arch.h`、`os_support.h`、`resample_sse.h`、`resample_neon.h`、`COPYING`） | `BSD-3-Clause` | 官方发布 `1.2.1`（上游持续维护） | **实测 11.0 KiB**（SSE/SSE2） / **12.0 KiB**（标量） | 纯 C17 兼容单 TU 包裹，走 `os_support.h` 的 `OVERRIDE_SPEEX_*` 宏挂接 `LnvAllocator`，`EXPORT static` 零符号导出；自带 SSE/SSE2 与 NEON 路径 | 体积最小、纯 C、实测 Q8 通带纹波 `0.0002 dB` / 阻带 `≥ 105.7 dB` / RT **0 分配** / ~1.0% CPU；原生提供 `get_input_latency` / `get_output_latency` |
| **方案 B：`libsamplerate 0.2.2`** | `libsndfile/libsamplerate` | `BSD-2-Clause` | 最近发布 `2021-09-05`（低频维护） | **约 +1.4–2.0 MiB**（`SRC_SINC_BEST_QUALITY` 静态大系数表） | 纯 C，支持多质量档 | 质量极高，但高质量静态表 `.rdata` 超过 1.4 MiB，单重采样器即吃掉整库体积预算的很大比例，不适合嵌入式/轻量桌面定位 |
| **方案 C：`r8brain-free-src`** | `avaneev/r8brain-free-src` | `MIT` | 持续维护 | 约 +70–100 KiB + C++ 运行时 | C++11 头文件库，双精度 FFT 分段卷积 | 极高音频精度，但引入 C++ 模板实例化与 FFT 内部缓冲管理，较难精确挂接 `LnvAllocator` 且对小块低延迟（256 帧）延迟偏高 |
| **方案 D：自研 Kaiser 窗多相 sinc FIR** | 无第三方依赖（`src/audio/` 自研 C17） | `MIT`（本仓） | 内部维护 | 约 +6–12 KiB | 纯 C17 | 零外部依赖，但需自行编写与验证全套分数倍多相三次插值表、边界对齐及 SSE/NEON SIMD 路径以达到同等低 CPU 与 > 105 dB 阻带 |

---

## `SpeexDSP 1.2.1` 实测结果

### 1. 测试环境、复现程序与原始输出
- **测量程序**：[`tools/bench/bench_speex_resampler.c`](../../tools/bench/bench_speex_resampler.c)（采用真实 `os_support.h` `OVERRIDE_SPEEX_*` 路径 + 16 字节大小前缀头 + 线程局部统计器守卫）；
- **原始输出与复现步骤**：[`reports/2026-12-09-adr0016-speexdsp/measurement_output.txt`](../../reports/2026-12-09-adr0016-speexdsp/measurement_output.txt) 与 [`reports/2026-12-09-adr0016-speexdsp/README.md`](../../reports/2026-12-09-adr0016-speexdsp/README.md)；
- **官方下载源**：`https://downloads.xiph.org/releases/speex/speexdsp-1.2.1.tar.gz`（922,584 字节）；
- **官方校验值核对**：与 `https://downloads.xiph.org/releases/speex/SHA256SUMS.txt` 逐位一致——`8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`（本 PR 不入库 SpeexDSP 源码，留待 `T3-DEP-01` 经 `tools/deps/deps.py` 入库）；
- **编译环境**：Windows 11 x64，MSVC 19.44（`/O2 /MD /DFLOATING_POINT /DUSE_SSE /DUSE_SSE2`，未定义 `OUTSIDE_SPEEX`）；
- **测量方法**：单频正弦扫频（1.0 s 信号，稳态段 8192 点 Hann 窗精确 DFT 测幅值与镜像/混叠频率分量）+ 挂钩 `speex_alloc`/`speex_realloc`/`speex_free` 实时零分配探针（44.1 → 48 kHz 立体声，1,000 次 × 256 帧 `speex_resampler_process_interleaved_float`，销毁后断言 `live_bytes == 0`）。

### 2. 编译体积实测（`dumpbin /SUMMARY`）

| 编译配置 | `.text$mn` | `.rdata` | 合计代码 + 只读数据 |
|---|---:|---:|---:|
| `resample.c`（`USE_SSE` + `USE_SSE2`） | `0x2443`（9,283 B） | `0x7C3`（1,987 B） | **11,270 B（11.0 KiB）** |
| `resample.c`（纯标量） | `0x286C`（10,348 B） | `0x7C3`（1,987 B） | **12,335 B（12.0 KiB）** |

### 3. 实测通带频率响应曲线（44.1 → 48 kHz 上采样，dB）

数据来源：[`reports/2026-12-09-adr0016-speexdsp/measurement_output.txt`](../../reports/2026-12-09-adr0016-speexdsp/measurement_output.txt)。

| 归一化频率（× 22,050 Hz） | 频率（Hz） | 线性基线 | SpeexDSP Q6 | **SpeexDSP Q8（默认）** | SpeexDSP Q9 | SpeexDSP Q10 |
|---|---:|---:|---:|---:|---:|---:|
| `0.02` | 441 | −0.0029 | −0.0000 | **−0.0000** | −0.0000 | −0.0000 |
| `0.10` | 2,205 | −0.0715 | −0.0000 | **−0.0000** | −0.0000 | −0.0000 |
| `0.25` | 5,512 | −0.4488 | −0.0000 | **−0.0000** | −0.0000 | −0.0000 |
| `0.50` | 11,025 | −1.8241 | −0.0000 | **−0.0000** | −0.0000 | −0.0000 |
| `0.70` | 15,435 | −3.6533 | −0.0000 | **−0.0001** | −0.0000 | −0.0000 |
| `0.80` | 17,640 | −4.8400 | −0.0001 | **−0.0001** | −0.0000 | −0.0000 |
| `0.85` | 18,742 | −5.5079 | −0.0001 | **−0.0001** | −0.0000 | −0.0000 |
| `0.88` | 19,404 | −5.9343 | −0.0005 | **−0.0001** | −0.0000 | −0.0000 |
| **`0.90`（目标边界）** | **19,845** | **−6.2295** | **−0.1011** | **−0.0002** | **−0.0000** | **−0.0000** |
| `0.92` | 20,286 | −6.5336 | −1.0648 | **−0.0002** | −0.0000 | −0.0000 |
| `0.94` | 20,727 | −6.8469 | −4.5379 | **−0.4658** | −0.0400 | −0.0000 |
| `0.95` | 20,948 | −7.0071 | −7.8099 | **−2.0982** | −0.4964 | −0.0049 |
| **`[0..0.90]` 通带峰峰值纹波** | — | 6.2266 dB | 0.1011 dB（不达标） | **0.0002 dB（达标）** | < 0.0001 dB（达标） | < 0.0001 dB（达标） |

上采样镜像抑制（`44.1 → 48 kHz`，镜像落于 `[23.15, 23.81] kHz`，数据来源同上）：

| 输入频率 → 镜像频率 | 线性基线 | SpeexDSP Q6 | **SpeexDSP Q8** | SpeexDSP Q9 | SpeexDSP Q10 |
|---|---:|---:|---:|---:|---:|
| `20,286 Hz → 23,814 Hz` | −9.32 dB | −108.67 dB | **−113.48 dB** | −124.21 dB | −131.62 dB |
| `20,727 Hz → 23,373 Hz` | −8.93 dB | −120.50 dB | **−119.96 dB** | −122.90 dB | −125.60 dB |
| `20,948 Hz → 23,152 Hz` | −8.75 dB | −102.32 dB | **−112.35 dB** | −125.25 dB | −131.58 dB |

### 4. 实测通带与阻带混叠抑制曲线（96 → 48 kHz 下采样，dB）

数据来源：[`reports/2026-12-09-adr0016-speexdsp/measurement_output.txt`](../../reports/2026-12-09-adr0016-speexdsp/measurement_output.txt)。

- **通带 `[0..0.90 × 24 kHz]` 峰峰值纹波**：Q6 `0.2077 dB`（不达标）；**Q8 `< 0.0001 dB`（`0.92 × Nyq` = 22,080 Hz 仅 `−0.0001 dB`，达标）**；Q9 `< 0.0001 dB`；Q10 `< 0.0001 dB`（`0.95 × Nyq` 仅 `−0.0048 dB`）。
- **阻带混叠抑制（输入带外高频 `> 24 kHz` → 折返进 `[0..24 kHz]` 的能量）**：

| 带外输入 → 折返混叠频率 | 线性基线 | SpeexDSP Q6 | **SpeexDSP Q8（默认）** | SpeexDSP Q9 | SpeexDSP Q10 |
|---|---:|---:|---:|---:|---:|
| `24,500 Hz → 23,500 Hz` | 0.00 dB | −101.10 dB | **−105.70 dB** | −129.98 dB | −126.96 dB |
| `25,000 Hz → 23,000 Hz` | 0.00 dB | −105.05 dB | **−106.60 dB** | −120.15 dB | −125.45 dB |
| `26,000 Hz → 22,000 Hz` | 0.00 dB | −103.53 dB | **−130.61 dB** | −128.46 dB | −137.04 dB |
| `28,000 Hz → 20,000 Hz` | 0.00 dB | −111.19 dB | **−108.97 dB** | −138.49 dB | −130.93 dB |
| `32,000 Hz → 16,000 Hz` | 0.00 dB | −120.16 dB | **−112.18 dB** | −146.49 dB | −142.09 dB |
| `40,000 Hz → 8,000 Hz` | 0.00 dB | −124.16 dB | **−112.00 dB** | −137.52 dB | −127.41 dB |
| `44,000 Hz → 4,000 Hz` | 0.00 dB | −112.16 dB | **−117.02 dB** | −132.67 dB | −134.48 dB |
| **阻带最坏混叠（`≥ 25 kHz`）** | 0.00 dB | −103.53 dB | **−106.60 dB（达标）** | −120.15 dB（达标） | −125.45 dB（达标） |

### 5. 实时零分配探针与 CPU / 内存开销实测

数据来源：[`reports/2026-12-09-adr0016-speexdsp/measurement_output.txt`](../../reports/2026-12-09-adr0016-speexdsp/measurement_output.txt)（44.1 → 48 kHz 立体声，连续 1,000 块 × 256 输入帧，共输出 278,639 帧，经 `os_support.h` `OVERRIDE_SPEEX_*` 全部挂钩拦截计数并核验销毁后 `live_bytes == 0`）：

| 质量档 | 初始化分配次数 / 字节 | **`process()` 期间 alloc / realloc / free** | 销毁后残留字节 | 固有延迟（输入 / 输出帧） | 单块平均 CPU 耗时（256 帧） | 占 5.33 ms 实时周期 |
|---|---:|---|---:|---:|---:|---:|
| Q6 | 6 / 8,368 B | **0 / 0 / 0** | 0 B | 48 / 52 帧（1.08 ms） | 32.79 µs | 0.61% |
| **Q8（默认）** | **6 / 12,976 B** | **0 / 0 / 0** | **0 B** | **80 / 87 帧（1.81 ms）** | **55.39 µs** | **1.04%** |
| Q9 | 6 / 27,568 B | **0 / 0 / 0** | 0 B | 96 / 104 帧（2.17 ms） | 127.47 µs | 2.39% |
| Q10 | 6 / 36,272 B | **0 / 0 / 0** | 0 B | 128 / 139 帧（2.90 ms） | 169.37 µs | 3.18% |

源码核查确认：`resample.c` 仅在 `init_frac`、`set_rate_frac` 与 `set_quality` 中调用 `update_filter()` 分配滤波表；只要在非实时线程完成初始化并固定采样率/质量，`speex_resampler_process_float` 与 `speex_resampler_process_interleaved_float` **在任何代码路径上均绝不分配内存、绝不加锁**。

---

## 决定与强制工程约束（Accepted，2026-12-09，Claude）

采纳 **方案 A（`SpeexDSP 1.2.1` 重采样器，默认质量档 `Q=8`）**，执行以下 5 条强制工程约束：

1. **最小 7 文件集入库与官方发布包哈希锁定**：通过 `tools/deps/deps.py` 仅入库 7 个文件（`libspeexdsp/resample.c`、`include/speex/speex_resampler.h`、`libspeexdsp/arch.h`、`libspeexdsp/os_support.h`、`libspeexdsp/resample_sse.h`、`libspeexdsp/resample_neon.h`、`COPYING`），**严格锁定官方 `speexdsp-1.2.1.tar.gz` 发布包**（SHA-256 `8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`），登记 `third_party/MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt`（`BSD-3-Clause`）。
2. **零补丁兼容性（`aarch64` NEON）**：`SpeexDSP 1.2.1` 的 `resample_neon.h` 缺少 `#include <stdint.h>`；在唯一内部包裹 TU（`src/audio/resampler_speex.c`）中先 `#include <stdint.h>` 再 `#include "resample.c"`，**不对上游文件打任何补丁**即可在 Android arm64 / macOS arm64 编译通过。
3. **经 `os_support.h` 挂接 `LnvAllocator`（源码实核）与符号隔离**：
   - **禁止定义 `OUTSIDE_SPEEX`**：核对 `libspeexdsp/resample.c:64–79` 实证，定义 `OUTSIDE_SPEEX` 时 `resample.c` 会自行定义调用 `calloc`/`realloc`/`free` 的静态函数，完全绕过 `OVERRIDE_SPEEX_*` 宏。因此必须**不定义 `OUTSIDE_SPEEX`**，让 `resample.c` 走 `#else` 分支包含已入库的 `os_support.h`；
   - **覆盖全部钩子宏**：在 `#include "resample.c"` 之前定义 `OVERRIDE_SPEEX_ALLOC`、`OVERRIDE_SPEEX_ALLOC_SCRATCH`、`OVERRIDE_SPEEX_REALLOC`、`OVERRIDE_SPEEX_FREE`、`OVERRIDE_SPEEX_FREE_SCRATCH`、`OVERRIDE_SPEEX_FATAL`、`OVERRIDE_SPEEX_WARNING`、`OVERRIDE_SPEEX_WARNING_INT` 及对应静态实现（同时杜绝 `os_support.h` 中默认的 `fprintf`/`exit(1)`）；
   - **16 字节对齐大小前缀头**：因 `speex_free(void *ptr)` 不带大小参数而 `lnv_free(alloc, ptr, size, align)` 需要精确大小与对齐，每次分配在载荷前附加 16 字节头 `struct { size_t total_size; size_t align; }`（`align = 16`，满足 SSE2/NEON 对齐要求），对 `sizeof(hdr) + (size_t)size` 做溢出检查；`speex_alloc` 按 `os_support.h` 契约清零载荷字节；`speex_realloc` 与 `speex_free` 向前偏移 16 字节读回 `total_size`/`align` 传给 `lnv_realloc`/`lnv_free`；
   - **线程局部“当前分配器”规则**：因 SpeexDSP 分配钩子无 `user` 参数，包裹 TU 维护文件作用域线程局部指针 `const LnvAllocator *g_lnv_spx_tls_alloc`（默认 `NULL`）；仅在属主线程调用 `speex_resampler_init`、`set_rate_frac`、`set_quality`、`destroy` 的最外层短暂设为当前 `LnvContext` 的 `LnvAllocator *` 并在返回前恢复为旧值（通常 `NULL`）；在 **Debug 下于每次钩子进入时断言当前线程不是音频实时线程且 `g_lnv_spx_tls_alloc != NULL`**（`process()` 期间不设置该指针，任何意外分配在 Debug 下立即触发断言、在 Release 下返回 `NULL` 安全失败）；
   - **零符号导出**：以 `EXPORT static` 编译进唯一内部 TU `src/audio/resampler_speex.c`，**零 `speex_*` 符号导出**，受 `LNV_ENABLE_AUDIO` 门控。
4. **默认档位与延迟补偿**：`STANDARD` / `CREATIVE` 默认使用 **`Q=8`**（实测 0.0002 dB 纹波、≥ 105.7 dB 阻带、~1.0% CPU、13 KiB 内存/流；`Q=6` 纹波 0.10–0.21 dB 不达标故不采用）；通过 `speex_resampler_get_input_latency` / `speex_resampler_get_output_latency` 实时上报固有延迟计入 `LnvAudioPosition::dsp_latency_ns`。
5. **CI 自动化回归测试**：在 `T3-AUD-01` 单测中复现上述 44.1 → 48 kHz / 96 → 48 kHz 通带纹波（≤ ±0.05 dB）、阻带衰减（≥ 100 dB）断言，并将其纳入离线引擎实时零分配探针（`process()` 0 分配、0 锁）。

---

## 后果与风险

- **体积增量**：仅在 `LNV_ENABLE_AUDIO=ON` 时增加约 **+11.0 KiB**（x64 Release SSE2），对关闭 Audio 的应用零影响；
- **状态内存**：每条需要重采样的立体声流在 Q8 下约 13 KiB（含 6 × 16 B 大小前缀头约 +96 B；最多 64 条流全重采样仍 < 0.85 MiB）；
- **平台 SIMD**：x86-64 启用 `USE_SSE` + `USE_SSE2`，ARM64 启用 `USE_NEON`，其余架构回退纯 C 标量路径（12.0 KiB）；上述测量仅在 Windows x64 MSVC 下完成，Linux / macOS / Android arm64 的实测数值将在 `T3-DEP-01` / `T3-AUD-01` 接入 CI 后验证。
