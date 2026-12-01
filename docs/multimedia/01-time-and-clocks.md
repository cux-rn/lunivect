# Multimedia 01 · 统一时间模型与动画系统

> 状态：Phase 0 草案 · 2026-12-01
> 核心论点：**"所有模块读同一个时钟"并不能自动同步**。音频设备有自己的晶振，显示器有自己的刷新节拍，媒体有自己的时间戳。正确做法是定义时钟域，并显式维护它们之间的映射。

## 1. 时钟域

| 时钟 | 符号 | 来源 | 单位 | 性质 |
|---|---|---|---|---|
| 主机单调时钟 | **H** | QPC / `mach_continuous_time` / `CLOCK_MONOTONIC` | ns | **参考时间轴**，所有映射都以 H 为目标 |
| 音频设备时钟 | A | 设备已播放（或将要播放到 DAC）的样本帧位置 | 帧 | 由声卡晶振驱动，相对 H 有 ppm 级漂移；设备切换/重启时不连续 |
| 内容时钟 | C | 当前播放内容内的位置（歌曲 2:31.250） | ns | 由 A 推导：受播放速率、Seek、暂停影响 |
| 媒体时间戳 | P | 视频/音频帧的 PTS | 媒体时基 | 静态标签，映射到 C |
| 显示时钟 | D | VSync / 呈现时间戳 | H 中的时刻 | 每个显示器一个；刷新率可变（VRR） |
| 模拟时钟 | S | 游戏固定步长累加 | 步数 × 步长 | 由 H 驱动，可暂停/变速 |

## 2. 映射：`LnvClockMap`

每个非参考时钟维护到 H 的线性映射（定义于 Core）：

```
t_H ≈ anchor_H + (t_X − anchor_X) / rate
```

```c
typedef struct LnvClockMap {
    int64_t anchor_h_ns;   /* 锚点：参考时钟时间 */
    double  anchor_x;      /* 锚点：本时钟读数 */
    double  rate;          /* 本时钟每 ns 的单位数（音频：采样率/1e9 × 漂移修正） */
    double  residual_ns;   /* 最近拟合残差（质量指标） */
    uint32_t generation;   /* 不连续事件（Seek、设备切换）时递增 */
} LnvClockMap;

LNV_API void    lnv_clock_map_observe(LnvClockMap *m, int64_t h_ns, double x);   /* 加入一次 (H, X) 观测 */
LNV_API int64_t lnv_clock_map_to_h(const LnvClockMap *m, double x);
LNV_API double  lnv_clock_map_from_h(const LnvClockMap *m, int64_t h_ns);
LNV_API void    lnv_clock_map_reset(LnvClockMap *m, int64_t h_ns, double x, double nominal_rate); /* 不连续 */
```

### 2.1 观测来源（音频时钟 A → H）

| 平台 | 观测 | 说明 |
|---|---|---|
| Windows WASAPI | `IAudioClock::GetPosition(&pos, &qpc_pos)` | 同时返回设备位置与读取该位置时的 QPC（100 ns 单位）——天然的 (H, A) 对 |
| macOS Core Audio | 渲染回调的 `AudioTimeStamp`（`mSampleTime` + `mHostTime`） | 每个回调一对 |
| Android AAudio | `AAudioStream_getTimestamp(CLOCK_MONOTONIC, &frame, &ns)` | API 26+ |
| Linux ALSA/PipeWire | ALSA `snd_pcm_status` 高精度时间戳 / PipeWire 时钟信息 | 后端相关，PoC-A 核验 |

miniaudio 若未暴露上述信息，Audio 后端层直接调用平台 API 获取（这是选择"后端层可局部自研"的原因之一）。

### 2.2 拟合与修正

- 对最近 N 个观测（默认 2 秒窗口）做**稳健线性回归**（剔除离群点，如回调抖动），得到 `rate` 与 `anchor`。
- **限速修正（slew）**：新拟合结果与当前映射差异 < 阈值（默认 2 ms）时，不跳变，而是在 500 ms 内平滑过渡（速率调整上限 ±0.5%），避免画面上音符"跳一下"。
- 差异 > 阈值或发生不连续事件（Seek、设备切换、欠载导致的位置跳变）：`reset` 并递增 `generation`；订阅者据此重置自己的插值状态。
- 质量指标 `residual_ns` 暴露给诊断与基准报告。

## 3. 内容时钟与播放控制

```
C(t_H) = C_anchor + (A(t_H) − A_anchor) / sample_rate × 1e9 × playback_rate − output_latency_compensation
```

| 操作 | 处理 |
|---|---|
| 播放 | 设备开始输出第一帧时建立锚点（以设备报告为准，不以调用 `play()` 的时刻为准） |
| 暂停 | 冻结 C；音频淡出 5–10 ms 防爆音（BitPerfect 模式下例外：直接停止，见音频文档） |
| 恢复 | 以设备实际恢复输出的时刻重建锚点 |
| Seek | `reset` 映射，`generation+1`；视频等待新位置的首个可显示帧 |
| 变速（0.5×–2.0×） | 内容时钟速率 = `playback_rate`；变速变调处理的固有延迟计入 `output_latency_compensation` |
| 设备切换 | 新设备启动后以其报告重建映射；C 连续（从切换前的位置继续） |

## 4. 音画同步策略

- 默认**音频为主时钟**：视频帧选择以 C 为准，显示器节拍决定何时呈现：对每一帧渲染，取预测呈现时刻 `t_present`（帧调度文档 §4）→ `C(t_present)` → 选择 PTS 最接近且不晚于该值的视频帧。
- 视频落后：丢帧（从不让音频等视频）；视频超前：重复当前帧。
- 无音轨的视频：以 H 驱动内容时钟（`rate = playback_rate`）。
- 同步误差度量：`|PTS(显示帧) − C(t_present)|`，每帧记录，基准中报告 P50/P95/P99。目标 P99 ≤ 1 个刷新周期 + 5 ms（PoC 验证）。参考：ITU-R BT.1359 给出的可察觉阈值为声音超前约 45 ms、滞后约 125 ms，Lunivect 的目标远小于该阈值。

## 5. 显示时钟与 UI 动画

- UI 动画、过渡、滚动惯性：采样时刻 = `t_present`（H 中），不使用"上一帧 + 16.67 ms"。
- 不同刷新率的多个窗口各自用自己的 `t_present` 采样同一动画，因此 60 Hz 与 144 Hz 显示器上的动画在时间上一致。

## 6. 模拟时钟（游戏）

- 固定步长 `dt`（默认 1/120 s）累加器；每帧最多执行 `max_steps`（默认 8）步，超出则丢弃积压并记录"模拟落后"事件（防止死亡螺旋）。
- 渲染插值因子 `alpha = accumulator / dt`，以 `t_present` 计算。
- 暂停/慢动作：模拟时钟速率可设为 0 或 0.25 等，与 H 解耦。

## 7. 动画系统（Animation 模块）

### 7.1 组成

| 组件 | 内容 |
|---|---|
| 缓动 | 线性、三次贝塞尔（CSS `cubic-bezier` 等价）、预设（ease-in/out/in-out，标准/强调）、**弹簧**（质量-刚度-阻尼，按时间解析求解而不是按帧积分）、阶跃 |
| 关键帧轨道 | 类型化值：float、Vec2/3/4、Color（在**线性 sRGB 或 OKLab** 中插值，可选，默认 OKLab 以避免中间色发灰）、Transform2D（分解为平移/旋转/缩放后插值）、离散值（枚举、字符串，阶跃） |
| 时间线 / Storyboard | 轨道集合 + 嵌套子时间线（偏移、缩放、重复、往返）；时间线事件（在 t 时刻触发回调，回调延迟到 UI 线程执行） |
| 驱动 | `LnvAnimTimeSource`：`UI`（`t_present`）、`CONTENT(媒体播放器)`、`SIMULATION(游戏)`、`MANUAL`（Studio 擦洗、测试） |

### 7.2 时间源的意义

一个与音乐同步的 Storyboard（如 Opus 播放器的可视化、音游的背景演出）把时间源设为媒体播放器的**内容时钟**：暂停音乐 → 动画暂停；Seek → 动画跳到对应位置；变速 → 动画同步变速。这是统一时间模型在应用层的体现。

### 7.3 API 草案

```c
LnvAnimation a;
lnv_anim_create(ctx, &(LnvAnimDesc){ .size = sizeof(LnvAnimDesc),
    .target = { .node = button, .prop = LNV_PROP_OPACITY },
    .from = lnv_value_f32(0.0f), .to = lnv_value_f32(1.0f),
    .duration_ns = 180000000, .easing = LNV_EASE_STANDARD,
    .time_source = LNV_ANIM_TIME_UI }, &a);
lnv_anim_play(a);
/* 时间轴控制 */
lnv_anim_seek(a, 90000000); lnv_anim_set_speed(a, 0.5); lnv_anim_pause(a);
```

### 7.4 规则

- 动画只写入属性的"动画层"值（UI 文档 §3.2 优先级 1），结束后可选择保持或移除。
- 系统"减少动画"偏好开启时，非必要动画（过渡、装饰）时长变为 0，功能性动画（进度、加载）保留。
- 动画活跃时帧调度进入 `ANIMATING`；全部结束后回到按需渲染（静止 CPU 接近零）。

## 8. 验收

| 测试 | 标准 |
|---|---|
| 时钟映射单元测试 | 模拟 ±100 ppm 漂移 + 回调抖动（σ = 1 ms），拟合误差 P99 < 0.5 ms，修正无跳变 |
| 设备切换 | 播放中切换输出设备，内容时钟连续（误差 < 20 ms），generation 正确递增 |
| 音画同步 | Media 基准：60/144/240 Hz 下同步误差分布报告 |
| 动画一致性 | 两个不同刷新率窗口中同一动画在同一 H 时刻的值误差 < 1% |
| 音游 | 见 Game2D 文档的延迟与判定测试 |
