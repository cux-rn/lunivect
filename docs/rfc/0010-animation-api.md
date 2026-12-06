# RFC-0010: Animation 公共 API（缓动、解析弹簧、关键帧轨道与多时钟动画驱动器）

- 状态：Accepted
- 作者：Neon
- 审查者：Claude（2026-12-06 审定）
- 关联任务 / ADR：T2-RFC-04、T2-ANIM-01；统一时间与动画设计 `docs/multimedia/01-time-and-clocks.md`；线程模型 `docs/architecture/08-threading.md`；帧调度 `docs/architecture/09-frame-scheduling.md`；内存与生命周期 `docs/architecture/07-memory-and-lifetime.md`；产品定位 `docs/architecture/01-product-positioning.md` §3 第 3 条；C API 规范 `docs/api/01-c-api-conventions.md`；RFC-0009（GPU 帧查询）

## 动机

Phase 2 的 UI 核心（`T2-UI-01`）需要用 Animation 驱动属性过渡与状态动画，后续的 Opus 音乐播放器（Phase 3–4）和 Game2D / Rhythm（Phase 4）也需要把可视化与演出严格绑定到音频内容时钟或游戏模拟时钟。在进入 `T2-ANIM-01` 之前，需要确定 `include/lunivect/animation.h` 的公共 C API，并把以下架构约束落为精确契约：

1. **严格模块边界**（`04-modules.md §1`）：`Lunivect::Animation` 只依赖 `Lunivect::Core`，不依赖 UI、Render2D、GPU、Platform、App 或 Audio；
2. **不自读时钟**：模块内部绝不调用 `lnv_time_now_ns()`，所有推进均由调用方显式传入采样时刻与时钟代数，保证测试确定性、多刷新率窗口一致性与音频内容时钟联动；
3. **显式时钟域与帧号界线**（`01-product-positioning.md §3.3`、`01-time-and-clocks.md`、RFC-0009）：厘清动画时间轴与显示时钟 `D`、内容时钟 `C`、模拟时钟 `S`、手动擦洗以及 GPU 帧号的关系；
4. **稳态零堆分配与 C17/C++17 兼容**：动画推进热路径不分配堆内存，供 UI/Game2D 以零每动画闭包分配的方式消费。

## 范围

| 部分 | 任务 | 本 RFC |
|---|---|---|
| 缓动函数（预设、CSS 三次贝塞尔、阶跃）、解析弹簧 | T2-ANIM-01 | 完整定义 |
| 类型化动画值（`float`/向量/颜色/`LnvTransform2D`/离散整型）、颜色插值（OKLab / sRGB / 线性 sRGB，均预乘插值） | T2-ANIM-01 | 完整定义 |
| 关键帧轨道验证与无状态求值 | T2-ANIM-01 | 完整定义 |
| 多时钟属性动画驱动器（`LnvAnimDriver`、`LnvAnim` 句柄）、播放/暂停/跳转/变速/重设目标、完成与取消回调、减少动画偏好、帧调度活跃查询 | T2-ANIM-01 | 完整定义 |
| Storyboard（嵌套子时间线、多轨道编排、时间线标记事件） | Phase 4（Animation 时间线） | 不在 T2-ANIM-01；后续独立 RFC 扩展 |
| `.lnvl` 声明式动画与 UI 样式 `transition` 绑定 | Phase 3–4（UI / Layout） | 由 UI/Layout 消费本 RFC 接口，不在本模块 |

## 详细设计

### 一、线程模型与时钟域关系

#### 1.1 线程归属（`docs/architecture/08-threading.md`）

| 接口类别 | 线程规则 | 说明 |
|---|---|---|
| 无状态数学/求值函数（`lnv_ease_*`、`lnv_spring_*`、`lnv_anim_value_lerp`、`lnv_transform2d_*`、`lnv_anim_track_validate/sample`） | `[any-thread]` | 纯函数，无全局可变状态、零堆分配、不加锁 |
| `LnvAnimDriver` 创建/销毁、推进与全部 `LnvAnim` 控制/查询函数 | `[owner-thread]` | 属于 `ctx` 所在线程（Standalone 为主线程/UI 线程；Embedded 为宿主调用线程）。Debug 构建检查线程 ID，违规返回 `LNV_ERR_WRONG_THREAD` |
| `on_update` / `on_complete` / `on_cancel` 回调 | `[owner-thread]` | 在 `lnv_anim_driver_step_clock` / `seek` / `cancel` / `finish` 内于属主线程同步触发。回调内**允许**创建、暂停、恢复、重设目标、取消或销毁其他乃至当前动画（槽位回收延迟至本轮调用结束，符合 `01-c-api-conventions.md §2.3`）；**禁止**调用 `lnv_anim_driver_destroy` 以及对同一驱动器的 `lnv_anim_driver_step_clock` / `lnv_anim_driver_step`（重入推进）。违规时返回 `LNV_ERR_PRECONDITION`（`void` 接口如 `destroy` 在 Release 下静默忽略）并在 Debug 构建断言 |
| 实时音频线程 | **禁止调用驱动器** | 音频线程只向 Core `LnvClockMap` / SPSC 状态环发布位置观测，由主线程读取并折算 `C(t_present)` 后喂给 `LnvAnimDriver` |

#### 1.2 动画时钟与显示时钟、内容时钟及 GPU 帧号的关系

按 `01-product-positioning.md §3.3` 与 `01-time-and-clocks.md`，Lunivect 的各时钟域通过主机单调时钟 **H**（`lnv_time_now_ns()`，单位 ns）建立显式映射。`LnvAnimDriver` 维护 4 个标准时钟槽（`LnvAnimClock`），每个动画在创建时绑定其中一个时钟槽；驱动器本身**不持有也不读取任何 OS/音频/GPU 时钟**，而是由宿主/App/UI 在每帧把目标时钟域的采样时刻推进进来：

```mermaid
flowchart LR
  H["主机单调时钟 H (Core lnv_time_now_ns)"]
  D["显示时钟 D: t_present (App/FrameScheduler)"]
  A["音频设备时钟 A (Audio)"]
  CM["LnvClockMap (Core)"]
  C["内容时钟 C(t_present), generation (Media/Audio)"]
  S["模拟时钟 S / 手动时间 M (Game2D/Studio/Tests)"]
  DRV["LnvAnimDriver::step_clock(clock, time_ns, generation)"]
  GPU["GPU 帧号 (RFC-0009: current_frame / completed_frame)"]

  H --> D
  A --> CM
  H --> CM
  CM --> C
  D -->|"UI 时钟槽"| DRV
  C -->|"CONTENT 时钟槽"| DRV
  S -->|"SIMULATION / MANUAL 槽"| DRV
  GPU -. "仅管 GPU 内存回收，绝不驱动动画时间" .-> DRV
```

| 时钟槽（`LnvAnimClock`） | 调用方传入的 `time_ns` 来源 | `generation` 语义 | 典型场景 |
|---|---|---|---|
| `LNV_ANIM_CLOCK_UI`（0，默认） | **显示时钟 D**：帧调度预测呈现时刻 `t_present`（处于 H 域，ns，`09-frame-scheduling.md §4`） | 正常恒为 0；窗口切换显示器/时钟重置时可递增 | UI 过渡、悬停、滚动惯性、控件微动效。**每个窗口持有一个独立的 `LnvAnimDriver`**，UI 节点的动画进入其所在窗口的驱动器，各窗口按自身 `t_present` 与帧调度独立推进；多窗口混合刷新率（如 60 Hz 与 144 Hz）各自按自身 `t_present` 采样，丢帧直接按新 `t_present` 采样，不补帧、不按 `dt = 16.67 ms` 累加 |
| `LNV_ANIM_CLOCK_CONTENT`（1） | **内容时钟 C**：由 `LnvClockMap` 把本帧显示时刻 `t_present` 映射为音频/媒体内容位置 `C(t_present)`（ns，`01-time-and-clocks.md §3`） | 直接透传 `LnvClockMap::generation`（Seek、切歌、设备跳变时递增） | Opus 音乐播放器可视化、歌词平滑滚动、音游背景演出。暂停音乐时 `C(t_present)` 停止推进 → 动画自然冻结；变速播放（0.5×–2.0×）时 `C` 按 `playback_rate` 前进 → 动画同步变速；Seek 导致 `generation` 递增 → 定时/关键帧动画直接定位到新内容位置，弹簧动画按新锚点无伪冲量重同步 |
| `LNV_ANIM_CLOCK_SIMULATION`（2） | **模拟时钟 S**：Game2D 固定步长累加器 + 渲染插值 `alpha * dt` 对应的模拟时刻（ns，`01-time-and-clocks.md §6`） | 关卡重置/读档时递增 | 游戏精灵、相机震动、慢动作/暂停与 UI 独立 |
| `LNV_ANIM_CLOCK_MANUAL`（3） | 调用方显式指定的时间值（ns） | 任意跳转/反向擦洗时可递增或配合 `lnv_anim_seek` | 确定性单元测试、Studio 时间轴擦洗、离线逐帧导出 |

**与 RFC-0009（`lnv_gpu_current_frame` / `lnv_gpu_completed_frame`）的明确界线**：
- GPU 帧号是"已提交给 GPU 的渲染帧序号"，用于管理 GPU 正在读取的内存何时可以安全复用（图集、上传环、延迟销毁）。
- **动画绝不能用 GPU 帧号或帧数差来推进**：在按需渲染（`ON_DEMAND`）下帧号可以长时间不递增；高刷/低刷或丢帧时相邻帧号的时间跨度不恒定；多窗口或离屏渲染时一帧周期内可能有多次 GPU 帧。驱动器只认 `time_ns`（与 `generation`）。

**锚定语义（首帧起跳点）**：
- 每个时钟槽记录最近一次 `step_clock` 传入的 `(last_time_ns, last_generation)`，且支持在尚未调用过 `step_clock` 前创建动画。
- 动画在 `RUNNING` / `DELAYED` 态开始播放时，若对应时钟槽已有 `last_time_ns`，则以 `start_time_ns = last_time_ns` 为锚点；若尚未收到过该时钟槽的任何 `step_clock`，则以**下一次**该时钟槽的 `step_clock(time_ns)` 作为 `t = 0` 锚点（保证首帧精确处于起点，不因创建时机与首帧之间的间隔跳变）。
- 对于 `LNV_ANIM_CLOCK_CONTENT`，同时支持**绝对内容时间模式**（`LNV_ANIM_ABSOLUTE_CLOCK`）：`start_time_ns` 直接由 `desc->start_time_ns` 指定（如歌曲 01:12.500 开始的演出），Seek 前后均可按 `time_ns - start_time_ns` 精确求值。

---

### 二、对象类别、句柄与头文件

```c
/* include/lunivect/animation.h — depends on Lunivect::Core only. */
#ifndef LUNIVECT_ANIMATION_H
#define LUNIVECT_ANIMATION_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN
```

| 对象 | 类别 | 表示 | 生命周期 |
|---|---|---|---|
| `LnvAnimDriver` | 系统对象 | 不透明指针 `LnvAnimDriver *` | `lnv_anim_driver_create` / `lnv_anim_driver_destroy`；向 `LnvContext` 登记子对象计数 |
| `LnvAnim` | 实体对象 | 生成式句柄 `typedef struct LnvAnim { uint64_t id; } LnvAnim;` | 由 `LnvAnimDriver` 内部 `LnvHandleTable` 管理；失效句柄返回 `LNV_ERR_STALE_HANDLE`；`{0}` 永无效 |

句柄类型标签遵循 `07-memory-and-lifetime.md §1` 分段规则：为 Animation 预留 `0x70–0x7F`，定义：

```c
#define LNV_HANDLE_TAG_ANIM 0x71u

typedef struct LnvAnimDriver LnvAnimDriver;
typedef struct LnvAnim { uint64_t id; } LnvAnim;

LNV_INLINE bool lnv_anim_is_valid(LnvAnim a) { return a.id != 0u; }
```

---

### 三、缓动函数与解析弹簧

```c
typedef uint32_t LnvEaseKind;
#define LNV_EASE_LINEAR       0u  /* f(t) = t */
#define LNV_EASE_EASE         1u  /* CSS ease:        cubic-bezier(0.25, 0.10, 0.25, 1.00) */
#define LNV_EASE_EASE_IN      2u  /* CSS ease-in:     cubic-bezier(0.42, 0.00, 1.00, 1.00) */
#define LNV_EASE_EASE_OUT     3u  /* CSS ease-out:    cubic-bezier(0.00, 0.00, 0.58, 1.00) */
#define LNV_EASE_EASE_IN_OUT  4u  /* CSS ease-in-out: cubic-bezier(0.42, 0.00, 0.58, 1.00) */
#define LNV_EASE_STANDARD     5u  /* UI standard:     cubic-bezier(0.20, 0.00, 0.00, 1.00) */
#define LNV_EASE_EMPHASIZED   6u  /* UI emphasized:   cubic-bezier(0.05, 0.70, 0.10, 1.00) */
#define LNV_EASE_DECELERATE   7u  /* Enter / arrive:  cubic-bezier(0.00, 0.00, 0.20, 1.00) */
#define LNV_EASE_ACCELERATE   8u  /* Exit / dismiss:  cubic-bezier(0.30, 0.00, 1.00, 1.00) */
#define LNV_EASE_CUBIC_BEZIER 9u  /* Custom (x1, y1, x2, y2); x1, x2 must lie in [0, 1] */
#define LNV_EASE_STEPS       10u  /* CSS steps(count, step_pos); count >= 1 */

typedef uint32_t LnvStepPosition;
#define LNV_STEP_JUMP_END   0u  /* default; holds start value until first step */
#define LNV_STEP_JUMP_START 1u  /* jumps immediately at t > 0 */
#define LNV_STEP_JUMP_NONE  2u  /* requires step_count >= 2 */
#define LNV_STEP_JUMP_BOTH  3u

typedef struct LnvEasing {
    LnvEaseKind kind;
    float x1, y1, x2, y2;         /* used when kind == LNV_EASE_CUBIC_BEZIER */
    uint32_t step_count;          /* used when kind == LNV_EASE_STEPS (>= 1) */
    LnvStepPosition step_pos;     /* used when kind == LNV_EASE_STEPS */
} LnvEasing;

LNV_INLINE LnvEasing lnv_easing_preset(LnvEaseKind kind)
{
    LnvEasing e;
    e.kind = kind; e.x1 = 0.0f; e.y1 = 0.0f; e.x2 = 0.0f; e.y2 = 0.0f;
    e.step_count = 0u; e.step_pos = LNV_STEP_JUMP_END;
    return e;
}

LNV_INLINE LnvEasing lnv_easing_cubic_bezier(float x1, float y1, float x2, float y2)
{
    LnvEasing e;
    e.kind = LNV_EASE_CUBIC_BEZIER;
    e.x1 = x1; e.y1 = y1; e.x2 = x2; e.y2 = y2;
    e.step_count = 0u; e.step_pos = LNV_STEP_JUMP_END;
    return e;
}

LNV_INLINE LnvEasing lnv_easing_steps(uint32_t count, LnvStepPosition pos)
{
    LnvEasing e;
    e.kind = LNV_EASE_STEPS;
    e.x1 = 0.0f; e.y1 = 0.0f; e.x2 = 0.0f; e.y2 = 0.0f;
    e.step_count = count; e.step_pos = pos;
    return e;
}

/**
 * Validate an easing descriptor (known kind, finite control points, x1/x2 in [0,1], valid steps).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread
 */
LNV_API LnvResult lnv_ease_validate(const LnvEasing *easing);

/**
 * Evaluate an easing curve at normalized time `t`. `t` is clamped to [0, 1] (NaN -> 0).
 * Output may overshoot [0, 1] for cubic-bezier with y1/y2 outside [0, 1].
 * Invalid `easing` falls back to linear in Release and asserts in Debug.
 * @thread any-thread
 */
LNV_API float lnv_ease_eval(const LnvEasing *easing, float t);
```

**三次贝塞尔求解精度**：内部用 `double` 做 8 步 Newton-Raphson 迭代，斜率过小或越界时自动退回二分法，直到 `|x(u) - t| <= 1e-7`，确保 `lnv_ease_eval` 与双精度参考实现最大误差 `< 1e-6`。

#### 解析弹簧（`LnvSpringParams`）

弹簧按物理微分方程 $m \ddot{x} + c \dot{x} + k (x - x_{\text{target}}) = 0$ 做**时间闭式解析求解**（不按帧欧拉积分，故 60 Hz 与 240 Hz 轨迹完全一致，且可直接求任意时刻 $t \ge 0$ 的值与速度）：

```c
typedef struct LnvSpringParams {
    float mass;          /* > 0; 0 -> default 1.0 */
    float stiffness;     /* > 0; 0 -> default 180.0 (N/m) */
    float damping;       /* > 0; 0 -> critical damping 2 * sqrt(stiffness * mass) */
    float rest_delta;    /* displacement threshold for settled; <= 0 -> default 1e-3f */
    float rest_velocity; /* velocity threshold (units/s) for settled; <= 0 -> default 1e-3f */
} LnvSpringParams;

typedef struct LnvSpringSample {
    float value;
    float velocity;      /* units per second */
    bool settled;        /* true when |value - target| <= rest_delta && |velocity| <= rest_velocity */
} LnvSpringSample;

/**
 * Build spring parameters from damping ratio `zeta` (> 0; <1 underdamped, 1 critical, >1 overdamped)
 * and `stiffness` (> 0) with mass = 1.0.
 */
LNV_API LnvSpringParams lnv_spring_from_ratio(float damping_ratio, float stiffness);

/** @return LNV_OK or LNV_ERR_INVALID_ARGUMENT (non-finite, negative mass/stiffness/damping). @thread any-thread */
LNV_API LnvResult lnv_spring_validate(const LnvSpringParams *params);

/**
 * Analytically evaluate a 1D spring at elapsed time `t_sec` (>= 0) starting from `(from, velocity0)`
 * toward `target`. Handles underdamped, critically damped, and overdamped regimes in double precision.
 * When `settled` is true, `out->value` is snapped to `target` and `out->velocity` to 0.
 * @thread any-thread
 */
LNV_API void lnv_spring_eval(const LnvSpringParams *params, float from, float target, float velocity0,
                             double t_sec, LnvSpringSample *out);
```

对于多分量值（`VEC2`/`VEC3`/`VEC4`/`COLOR`/`TRANSFORM_2D`），驱动器按各标量通道独立保存瞬时速度并以同一 `LnvSpringParams` 解析求解；所有通道均 `settled == true` 时弹簧动画才进入 `LNV_ANIM_STATE_FINISHED`。

- **颜色弹簧的求解空间**：当弹簧作用于 `LNV_ANIM_VALUE_COLOR` 时，4 个标量通道在所选 `color_space` 的**预乘坐标**里各自独立求解（`LNV_ANIM_COLOR_OKLAB` 下为 `(L·a, a_ok·a, b_ok·a, a)`，`LNV_ANIM_COLOR_SRGB` 下为预乘 sRGB 编码分量与 `a`，`LNV_ANIM_COLOR_LINEAR_SRGB` 下为预乘线性 RGBA），`settled` 收敛判断也在同一预乘坐标里执行；输出时再反解回非预乘线性 `LnvColor`。
- **弹簧与 `speed` / `duration_ns` / `easing` / `keyframes`**：`LNV_ANIM_SPRING` 下 `speed` 缩放弹簧看到的经过时间 `t_sec`；`duration_ns` 与 `easing` 被忽略；若同时设置了 `keyframes != NULL`（或 `keyframe_count != 0`），`lnv_anim_create` 返回 `LNV_ERR_INVALID_ARGUMENT`。

---

### 四、类型化值、2D 变换与颜色插值

```c
typedef uint32_t LnvAnimValueType;
#define LNV_ANIM_VALUE_FLOAT        0u
#define LNV_ANIM_VALUE_VEC2         1u
#define LNV_ANIM_VALUE_VEC3         2u
#define LNV_ANIM_VALUE_VEC4         3u
#define LNV_ANIM_VALUE_COLOR        4u  /* LnvColor (linear RGBA floats, straight alpha) */
#define LNV_ANIM_VALUE_TRANSFORM_2D 5u  /* decomposed LnvTransform2D */
#define LNV_ANIM_VALUE_DISCRETE_I32 6u  /* enum / bool / index; step interpolation only */

typedef uint32_t LnvAnimColorSpace;
#define LNV_ANIM_COLOR_OKLAB        0u  /* default; perceptual OKLab L/a/b + alpha (01-time-and-clocks §7.1) */
#define LNV_ANIM_COLOR_SRGB         1u  /* sRGB-encoded space, matching Render2D gradients (RFC-0007) & CSS */
#define LNV_ANIM_COLOR_LINEAR_SRGB  2u  /* linear sRGB RGBA */

/**
 * Decomposed 2D affine transform: T(translate) * R(rotation_rad) * SkewX(skew_x) * S(scale).
 * Interpolating decomposed fields avoids matrix-lerp shear and 180-degree scale collapse.
 */
typedef struct LnvTransform2D {
    LnvVec2 translate;
    float rotation_rad;
    LnvVec2 scale;
    float skew_x;
} LnvTransform2D;

LNV_INLINE LnvTransform2D lnv_transform2d_identity(void)
{
    LnvTransform2D tr;
    tr.translate = lnv_vec2(0.0f, 0.0f);
    tr.rotation_rad = 0.0f;
    tr.scale = lnv_vec2(1.0f, 1.0f);
    tr.skew_x = 0.0f;
    return tr;
}

/** Compose a decomposed 2D transform into Core's column-major LnvMat3. @thread any-thread */
LNV_API LnvMat3 lnv_transform2d_to_mat3(LnvTransform2D tr);

typedef struct LnvAnimValue {
    LnvAnimValueType type;
    union {
        float f32;
        LnvVec2 vec2;
        LnvVec3 vec3;
        LnvVec4 vec4;
        LnvColor color;
        LnvTransform2D transform2d;
        int32_t i32;
    } v;
} LnvAnimValue;

LNV_INLINE LnvAnimValue lnv_anim_value_f32(float x)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_FLOAT; a.v.f32 = x; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec2(LnvVec2 v)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_VEC2; a.v.vec2 = v; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec3(LnvVec3 v)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_VEC3; a.v.vec3 = v; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_vec4(LnvVec4 v)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_VEC4; a.v.vec4 = v; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_color(LnvColor linear_rgba)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_COLOR; a.v.color = linear_rgba; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_color8(LnvColor8 srgb)
{
    return lnv_anim_value_color(lnv_color8_to_linear(srgb));
}
LNV_INLINE LnvAnimValue lnv_anim_value_transform2d(LnvTransform2D tr)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_TRANSFORM_2D; a.v.transform2d = tr; return a;
}
LNV_INLINE LnvAnimValue lnv_anim_value_i32(int32_t v)
{
    LnvAnimValue a; a.type = LNV_ANIM_VALUE_DISCRETE_I32; a.v.i32 = v; return a;
}

/**
 * Interpolate between two values of the same type at factor `t` (may be outside [0, 1] for
 * overshooting cubic-bezier or spring curves).
 * - COLOR: interpolated in `color_space` (OKLab, sRGB-encoded, or linear sRGB) using premultiplied-alpha
 *   coordinates in all three spaces to prevent dark fringes when interpolating to/from transparent;
 *   result is converted back to straight linear RGBA (`LnvColor`).
 * - DISCRETE_I32: returns `a` for t < 0.5f and `b` for t >= 0.5f (t >= 1.0f always returns `b`).
 * - Type mismatch: returns `a` and asserts in Debug.
 * @thread any-thread
 */
LNV_API LnvAnimValue lnv_anim_value_lerp(const LnvAnimValue *a, const LnvAnimValue *b, float t,
                                         LnvAnimColorSpace color_space);
```

---

### 五、关键帧轨道

```c
#define LNV_ANIM_MAX_KEYFRAMES 1024u

typedef struct LnvKeyframe {
    float time_norm;       /* normalized position in [0.0, 1.0]; strictly/monotonically non-decreasing */
    LnvAnimValue value;    /* all keyframes in a track must share the same value.type */
    LnvEasing easing;      /* easing applied to the segment [this keyframe -> next keyframe] */
} LnvKeyframe;

typedef struct LnvAnimTrack {
    const LnvKeyframe *keyframes; /* borrowed; must remain valid during validate/sample */
    uint32_t keyframe_count;      /* 2 .. LNV_ANIM_MAX_KEYFRAMES */
    LnvAnimColorSpace color_space;
} LnvAnimTrack;

/**
 * Validate a keyframe track:
 * - count in [2, LNV_ANIM_MAX_KEYFRAMES], keyframes != NULL;
 * - all `time_norm` finite, in [0, 1], non-decreasing, first == 0.0f, last == 1.0f;
 * - all keyframe values share the same valid `LnvAnimValueType` and finite numeric components;
 * - every segment easing passes `lnv_ease_validate`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (> LNV_ANIM_MAX_KEYFRAMES).
 * @thread any-thread
 */
LNV_API LnvResult lnv_anim_track_validate(const LnvAnimTrack *track);

/**
 * Sample a validated track at normalized time `t_norm` (clamped to [0, 1]).
 * Uses binary search over `keyframes` (O(log N), zero heap allocation).
 * For duplicate timestamps (step discontinuities), evaluates at the right-most keyframe for t >= k.time_norm.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread
 */
LNV_API LnvResult lnv_anim_track_sample(const LnvAnimTrack *track, float t_norm, LnvAnimValue *out_value);
```

---

### 六、属性动画驱动器（`LnvAnimDriver`）

```c
typedef uint32_t LnvAnimClock;
#define LNV_ANIM_CLOCK_UI         0u  /* Display clock D (t_present in H ns) */
#define LNV_ANIM_CLOCK_CONTENT    1u  /* Audio/Media content clock C(t_present) in ns */
#define LNV_ANIM_CLOCK_SIMULATION 2u  /* Fixed-step game simulation clock S in ns */
#define LNV_ANIM_CLOCK_MANUAL     3u  /* Explicit manual/scrubbing clock in ns */
#define LNV_ANIM_CLOCK_COUNT      4u

typedef uint32_t LnvAnimState;
#define LNV_ANIM_STATE_IDLE      0u  /* Created with START_PAUSED, never stepped */
#define LNV_ANIM_STATE_DELAYED   1u  /* Waiting for delay_ns to elapse */
#define LNV_ANIM_STATE_RUNNING   2u  /* Actively advancing */
#define LNV_ANIM_STATE_PAUSED    3u  /* Frozen at current local time */
#define LNV_ANIM_STATE_FINISHED  4u  /* Reached end (or spring settled) */
#define LNV_ANIM_STATE_CANCELLED 5u  /* Cancelled explicitly via lnv_anim_cancel */
#define LNV_ANIM_STATE_INVALID   6u  /* Invalid or stale handle (returned by lnv_anim_state) */

typedef uint32_t LnvAnimDirection;
#define LNV_ANIM_DIR_NORMAL            0u
#define LNV_ANIM_DIR_REVERSE           1u
#define LNV_ANIM_DIR_ALTERNATE         2u
#define LNV_ANIM_DIR_ALTERNATE_REVERSE 3u

typedef uint32_t LnvAnimFillMode;
#define LNV_ANIM_FILL_NONE      0u  /* Outside active window, does not hold boundary value */
#define LNV_ANIM_FILL_FORWARDS  1u  /* Holds final value after FINISHED until destroyed */
#define LNV_ANIM_FILL_BACKWARDS 2u  /* Emits initial value during DELAYED */
#define LNV_ANIM_FILL_BOTH      3u

#define LNV_ANIM_REPEAT_INFINITE UINT32_MAX

/* Animation creation flags */
#define LNV_ANIM_ESSENTIAL       0x1u  /* Preserved under reduced motion (progress/spinner) */
#define LNV_ANIM_AUTO_DESTROY    0x2u  /* Recycle handle automatically after FINISHED/CANCELLED callback */
#define LNV_ANIM_START_PAUSED    0x4u  /* Start in IDLE/PAUSED until lnv_anim_play/resume */
#define LNV_ANIM_SPRING          0x8u  /* Use desc->spring analytical solver instead of duration/easing */
#define LNV_ANIM_ABSOLUTE_CLOCK 0x10u  /* Anchor at desc->start_time_ns on the bound clock (e.g. CONTENT) */

typedef struct LnvAnimCallbackInfo {
    LnvAnim anim;
    uint64_t target_id;   /* opaque to Animation (e.g. LnvNode.id in UI); avoids per-anim heap closure */
    uint32_t prop_id;     /* opaque to Animation (e.g. LnvPropId in UI) */
    LnvAnimState state;
    LnvAnimValue value;   /* current sampled value (valid on update & finish) */
} LnvAnimCallbackInfo;

typedef void (*LnvAnimCallbackFn)(const LnvAnimCallbackInfo *info, void *user);

typedef struct LnvAnimDriverDesc {
    uint32_t size;             /* = sizeof(LnvAnimDriverDesc) */
    uint32_t initial_capacity; /* pre-allocated handle slots; 0 = 64 */
    uint32_t flags;            /* reserved; must be 0 */
} LnvAnimDriverDesc;

/**
 * Create an animation driver belonging to `ctx`'s owner thread.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns the driver; destroy with lnv_anim_driver_destroy before lnv_context_destroy.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_driver_create(LnvContext *ctx, const LnvAnimDriverDesc *desc,
                                         LnvAnimDriver **out_driver);

/** Destroy driver and all remaining animations (does NOT invoke callbacks during destroy). Accepts NULL. @thread owner-thread */
LNV_API void lnv_anim_driver_destroy(LnvAnimDriver *driver);

/**
 * Toggle system "reduced motion" preference (01-time-and-clocks.md §7.4).
 * When true, non-essential animations (without LNV_ANIM_ESSENTIAL) treat effective delay and
 * duration as 0 and complete on the next step, still delivering their final value and FINISHED callback.
 * @thread owner-thread
 */
LNV_API void lnv_anim_driver_set_reduced_motion(LnvAnimDriver *driver, bool reduced);
LNV_API bool lnv_anim_driver_reduced_motion(const LnvAnimDriver *driver);

typedef struct LnvAnimDesc {
    uint32_t size;                  /* = sizeof(LnvAnimDesc) */
    LnvAnimClock clock;             /* default LNV_ANIM_CLOCK_UI (0) */
    uint32_t flags;                 /* LNV_ANIM_* */

    /* Value source: either (keyframes != NULL && keyframe_count >= 2) OR (from -> to).
     * When LNV_ANIM_SPRING is set, uses `from`, `to`, `initial_velocity`, and `spring` (keyframes must be NULL). */
    LnvAnimValue from;
    LnvAnimValue to;
    const LnvKeyframe *keyframes;   /* copied into driver on create; caller may free immediately */
    uint32_t keyframe_count;
    LnvAnimColorSpace color_space;

    /* Timing (for non-spring animations) */
    int64_t delay_ns;               /* >= 0 */
    int64_t duration_ns;            /* >= 0; 0 snaps immediately to end on first active step */
    int64_t start_time_ns;          /* used only when LNV_ANIM_ABSOLUTE_CLOCK is set */
    LnvEasing easing;               /* used for from->to (ignored when keyframes or spring are used) */
    uint32_t repeat_count;          /* 0 = play once; N = N+1 total iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;                    /* 0.0f -> default 1.0f; must be > 0 */

    /* Analytical spring (used when LNV_ANIM_SPRING is set) */
    LnvSpringParams spring;
    float initial_velocity[6];      /* scalar/vec/color/transform component initial velocities (units/s) */

    /* Decoupled delivery */
    uint64_t target_id;             /* opaque caller tag (e.g. LnvNode.id) */
    uint32_t prop_id;               /* opaque caller tag (e.g. LnvPropId) */
    LnvAnimCallbackFn on_update;    /* called when sampled value changes (or on first active step) */
    LnvAnimCallbackFn on_complete;  /* called once on transition to FINISHED */
    LnvAnimCallbackFn on_cancel;    /* called once on transition to CANCELLED */
    void *user;                     /* borrowed until anim is destroyed/cancelled/auto-destroyed */
} LnvAnimDesc;

/**
 * Create an animation in `driver`. By default starts immediately (RUNNING or DELAYED) unless
 * LNV_ANIM_START_PAUSED is set.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns the handle unless LNV_ANIM_AUTO_DESTROY is set; destroy with lnv_anim_destroy.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_create(LnvAnimDriver *driver, const LnvAnimDesc *desc, LnvAnim *out_anim);

/**
 * Destroy an animation handle immediately (without firing on_cancel). Accepts invalid/stale handles.
 * Safe to call from inside a driver callback (slot reclamation is deferred until step returns).
 * @thread owner-thread
 */
LNV_API void lnv_anim_destroy(LnvAnimDriver *driver, LnvAnim anim);

/** Start or restart from local time 0. @thread owner-thread */
LNV_API LnvResult lnv_anim_play(LnvAnimDriver *driver, LnvAnim anim);
/** Pause a RUNNING/DELAYED animation, preserving local progress and spring velocity. @thread owner-thread */
LNV_API LnvResult lnv_anim_pause(LnvAnimDriver *driver, LnvAnim anim);
/** Resume a PAUSED animation seamlessly from the current clock time. @thread owner-thread */
LNV_API LnvResult lnv_anim_resume(LnvAnimDriver *driver, LnvAnim anim);
/** Cancel an active/paused animation: transitions to CANCELLED and fires on_cancel (and recycles if AUTO_DESTROY). @thread owner-thread */
LNV_API LnvResult lnv_anim_cancel(LnvAnimDriver *driver, LnvAnim anim);
/** Jump to final value, fire on_update + on_complete, and transition to FINISHED. @thread owner-thread */
LNV_API LnvResult lnv_anim_finish(LnvAnimDriver *driver, LnvAnim anim);
/** Seek local elapsed time (in ns, >= 0); updates sampled value and synchronously invokes on_update. @thread owner-thread */
LNV_API LnvResult lnv_anim_seek(LnvAnimDriver *driver, LnvAnim anim, int64_t local_time_ns);
/** Change playback speed multiplier (> 0) without discontinuous jump in current value. @thread owner-thread */
LNV_API LnvResult lnv_anim_set_speed(LnvAnimDriver *driver, LnvAnim anim, float speed);

/**
 * Retarget a running/paused/finished from->to or spring animation to `new_to` (same value type):
 * - Spring: preserves exact instantaneous `(value, velocity)` and resets t = 0 toward `new_to`.
 * - Timed from->to: sets `from = current_value`, `to = new_to`, resets local time to 0; if
 *   `new_duration_ns > 0` updates duration, else keeps existing duration.
 * Keyframe-track animations return LNV_ERR_UNSUPPORTED.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_retarget(LnvAnimDriver *driver, LnvAnim anim, const LnvAnimValue *new_to,
                                    int64_t new_duration_ns);

/** Query current state (returns LNV_ANIM_STATE_INVALID for invalid or stale handles). @thread owner-thread */
LNV_API LnvAnimState lnv_anim_state(const LnvAnimDriver *driver, LnvAnim anim);
LNV_API LnvResult lnv_anim_get_value(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value);
/** Normalized progress in [0, 1] of the current iteration (0 for invalid handles). @thread owner-thread */
LNV_API float lnv_anim_progress(const LnvAnimDriver *driver, LnvAnim anim);

/**
 * Advance all animations bound to `clock` to `time_ns` (with clock discontinuity `generation`).
 * - Monotonic within a generation: if `time_ns < last_time_ns` while `generation == last_generation`,
 *   clamped to `last_time_ns` (guards against minor clock jitter without stepping backwards).
 * - Discontinuity (`generation != last_generation`):
 *   * ABSOLUTE_CLOCK animations re-evaluate directly at `time_ns - start_time_ns`.
 *   * Relative animations re-anchor smoothly (`anchor += time_ns - last_time_ns`) so a display/audio
 *     clock reset does not cause UI transitions to jump unexpectedly; content-synced animations use
 *     LNV_ANIM_ABSOLUTE_CLOCK to track seeks directly.
 * - Zero heap allocations in steady state.
 * - Calling this function reentrantly from inside a callback on the same driver returns
 *   LNV_ERR_PRECONDITION and asserts in Debug builds.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_anim_driver_step_clock(LnvAnimDriver *driver, LnvAnimClock clock, int64_t time_ns,
                                             uint32_t generation);

/** Convenience wrapper: lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_UI, ui_time_ns, 0u). @thread owner-thread */
LNV_API LnvResult lnv_anim_driver_step(LnvAnimDriver *driver, int64_t ui_time_ns);

/**
 * Scheduling helpers for App / UI / Embedded hosts (09-frame-scheduling.md §1–§2):
 * - `lnv_anim_driver_is_active`: true iff at least one animation bound to `clock` is RUNNING
 *   (DELAYED does NOT count as active; invalid `clock` returns false). Querying per clock lets
 *   hosts ignore CONTENT animations while media playback is paused (preserving B-IDLE zero wakeups).
 * - `lnv_anim_driver_next_deadline_ns`: earliest future `time_ns` on `clock` when a DELAYED animation
 *   will become RUNNING (or INT64_MAX if none; if a RUNNING animation exists on `clock`, returns
 *   `last_time_ns`). Allows ON_DEMAND hosts to sleep cleanly until a delayed animation starts.
 * @thread owner-thread
 */
LNV_API bool lnv_anim_driver_is_active(const LnvAnimDriver *driver, LnvAnimClock clock);
LNV_API int64_t lnv_anim_driver_next_deadline_ns(const LnvAnimDriver *driver, LnvAnimClock clock);
LNV_API uint32_t lnv_anim_driver_count(const LnvAnimDriver *driver);

LNV_EXTERN_C_END
#endif /* LUNIVECT_ANIMATION_H */
```

#### 细化规则

1. **描述结构前向兼容（`01-c-api-conventions.md §2.1`）**：`lnv_anim_driver_create` 与 `lnv_anim_create` 用 `LNV_DESC_HAS(desc, Type, <last_v1_field>)` 校验 `desc->size`，接受更大的结构版本，过小返回 `LNV_ERR_INVALID_ARGUMENT`。
2. **无效/过期句柄查询语义**：`lnv_anim_state` 对无效或过期句柄返回 `LNV_ANIM_STATE_INVALID`（与存活但未启动的 `LNV_ANIM_STATE_IDLE` 明确区分），在 Debug 中不崩溃；返回 `LnvResult` 的接口（如 `lnv_anim_get_value`、`lnv_anim_play`、`lnv_anim_seek` 等）对过期句柄返回 `LNV_ERR_STALE_HANDLE`。
3. **颜色空间转换与预乘**：三种颜色空间一律采用**预乘 alpha 插值**，插值后再除回非预乘（`a <= 1e-6f` 时 RGB 归零），避免"透明黑 → 亮色"出现暗边，最终转回非预乘线性 `LnvColor`：
   - `LNV_ANIM_COLOR_OKLAB`（默认 `0`）：线性 sRGB → Björn Ottosson OKLab `(L, a_ok, b_ok)`，按预乘坐标 `(L·a, a_ok·a, b_ok·a, a)` 插值 → 反解并转回线性 sRGB，避免互补色过渡发灰（`01-time-and-clocks.md §7.1`）；
   - `LNV_ANIM_COLOR_SRGB`（`1`）：线性 sRGB → sRGB 编码分量，按预乘 sRGB 编码空间插值 → 反解并转回线性 sRGB，与 Render2D 渐变（RFC-0007）及 CSS 旧式颜色过渡一致；
   - `LNV_ANIM_COLOR_LINEAR_SRGB`（`2`）：直接在预乘线性 RGBA 空间插值 → 除回非预乘线性 RGBA。
4. **稳态零堆分配**：
   - `LnvAnimDriver` 内部 `LnvHandleTable` 复用槽位；关键帧数据存入驱动器内可复用空闲分块池（`LnvAnimKeyframePool`），常规 `from -> to` 与弹簧动画不占用关键帧槽；
   - `lnv_anim_driver_step_clock` 遍历固定槽表并写入栈上/预留的待释放队列，**稳态推进严格 0 次堆分配**（即使触发回调与 `AUTO_DESTROY` 也不分配）。

---

### 七、与 UI / App / Media 的协作方式（非本模块代码，仅说明对接）

- **UI（Phase 2 `T2-UI-01`）**：**每个窗口持有一个 `LnvAnimDriver *`**（由该窗口对应的 `LnvUi` 管理），节点的动画统一进入其所在窗口的驱动器。为节点属性开启动画时，设置 `target_id = node.id`、`prop_id = prop`、`on_update = ui_anim_apply_cb`、`user = ui`——无需为每条动画额外堆分配绑定结构；`ui_anim_apply_cb` 将值写入该节点属性的"动画层"（优先级 1，UI §3.2）并标脏；`on_complete` 在 `fill_mode == NONE` 时移除动画层值。
- **App / Embedded（`09-frame-scheduling.md`）**：
  - 每帧预测呈现时刻 `t_present` 到达后，先 `lnv_anim_driver_step(driver, t_present)`，再布局与录制；
  - 帧末按时钟分别查询活跃性：以 `lnv_anim_driver_is_active(driver, LNV_ANIM_CLOCK_UI)` 判断 UI 动画是否需要进入 `ANIMATING`；`DELAYED` 动画不计入活跃，宿主据此保持 `ON_DEMAND`，用 `lnv_anim_driver_next_deadline_ns(driver, LNV_ANIM_CLOCK_UI)` 计算事件循环睡眠超时，直到延迟到期再唤醒（满足 B-IDLE 静止零唤醒）。
- **Opus / Media（Phase 3–4）**：仅在媒体处于**播放态**时，每帧取 `C(t_present) = (int64_t)lnv_clock_map_from_h(&media_map, t_present)` 与 `media_map.generation`，调用 `lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_CONTENT, c_ns, media_map.generation)`，并将 `lnv_anim_driver_is_active(driver, LNV_ANIM_CLOCK_CONTENT)` 纳入窗口活跃判断；媒体暂停时内容时钟停住，宿主不再将 `CONTENT` 槽计为活跃，避免按刷新率空转。

---

## 兼容性

- 全新模块 `Lunivect::Animation`（`include/lunivect/animation.h`、CMake 开关 `LNV_ENABLE_ANIMATION`，默认 ON），不修改已有 Core / GPU / Render2D / Text / Platform / App 头文件与 ABI。
- 已在 `docs/architecture/07-memory-and-lifetime.md §1` 登记 `0x70–0x7F` 为 Animation 句柄分段；实施 `T2-ANIM-01` 时接入 `include/lunivect.h`、`LNV_BUILD_SHARED` 与 `shared.exports`。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 让 `LnvAnimDriver` 直接持有 `const LnvClockMap *` 并在内部调用 `lnv_time_now_ns()` | 违反任务书"Animation 不读时钟"的硬要求；会破坏多窗口各自按 `t_present` 采样的确定性，也会让单元测试不得不依赖真实时间或注入假时钟接口 |
| `LnvAnimCallbackFn` 只传 `void *user`，不带 `target_id` / `prop_id` | UI 每启动一个属性过渡就必须堆分配一个 `{LnvUi*, LnvNode, LnvPropId}` 闭包，违背稳态零堆分配目标 |
| 弹簧用固定步长（如 120 Hz）数值积分 | 多刷新率下存在相位/截断误差，且 `seek` / `retarget` 无法 O(1) 解析定位；1D 线性阻尼弹簧闭式解仅需几十行 `double` 数学运算且精确无漂移 |
| 直接对 `LnvMat3` 做矩阵元素线性插值 | 旋转 90°/180° 时出现严重缩放塌陷与剪切畸变；显式提供分解后的 `LnvTransform2D` 并提供 `lnv_transform2d_to_mat3` 语义清晰且无歧义 |
| Phase 2 同时加入完整 Storyboard 嵌套时间线 | `ROADMAP.md` 与 `phase2-taskbook.md` 明确将时间线排在 Phase 4，`T2-ANIM-01` 尺寸为 S；先冻结核心原语，Phase 4 再在 `LnvAnimDriver` 上增量扩展 Storyboard |

## 测试计划（供 `T2-ANIM-01` 实施）

1. **缓动与双精度参考比对**：对全部预设与 20+ 组自定义 `cubic-bezier`（含超调 `y < 0` / `y > 1`、陡峭端点 `x1=0, x2=0`）在 1 001 个采样点上与独立双精度参考实现比对，最大误差 `< 1e-6`；验证全部 `LnvStepPosition`。
2. **解析弹簧正确性与重设目标**：覆盖欠阻尼（$\zeta = 0.5$）、临界阻尼（$\zeta = 1.0$）、过阻尼（$\zeta = 2.0$），与高密 RK4 数值参考（`dt = 1e-5 s`）比对最大误差 `< 1e-4`；验证 `lnv_anim_retarget` 在中途改目标时位置与一阶导数（速度）连续无跳变；验证最终收敛到 `settled == true` 且精确等于 `target`。
3. **颜色与变换插值**：验证 `OKLAB`（默认）、`SRGB` 与 `LINEAR_SRGB` 三种空间的端点精确还原、半透明预乘无暗边、OKLab 中点亮度一致性、sRGB 空间与 Render2D 渐变插值一致，以及颜色弹簧在所选预乘空间内的收敛；验证 `LnvTransform2D` 旋转/缩放插值与 `lnv_transform2d_to_mat3` 矩阵结果。
4. **多刷新率一致性与确定性**：同一动画分别以 60 Hz 步进序列和 144 Hz 步进序列推进到相同 `H` 时刻，值误差 `< 1e-5`（远优于 `01-time-and-clocks.md §8` 的 `< 1%`）；两次运行完全相同时间序列结果位一致。
5. **多时钟、按时钟活跃查询与 Seek**：验证 `LNV_ANIM_CLOCK_CONTENT` + `LNV_ANIM_ABSOLUTE_CLOCK` 在冻结 `time_ns`（暂停）、2× 速率、以及 `generation` 递增并跳变 `time_ns`（Seek）时的精确行为；验证 `lnv_anim_driver_is_active(driver, clock)` 按时钟隔离且 `DELAYED` 不返回活跃；验证 `lnv_anim_seek` 同步触发 `on_update`。
6. **稳态零堆分配**：预热后用 `LnvTrackingAllocator` 连续 1 000 帧推进 64 条活跃动画（含完成、重播与 `AUTO_DESTROY` 槽复用），断言 `alloc_count` 增量为 **0** 且销毁后 `live_bytes == 0`。
7. **生命周期、减少动画与安全边界**：重入回调中 `cancel`/`destroy`/`create` 不崩溃无 UAF，且回调内重入 `step_clock` 返回 `LNV_ERR_PRECONDITION`；无效或过期句柄的 `lnv_anim_state` 返回 `LNV_ANIM_STATE_INVALID`，`lnv_anim_get_value` 返回 `LNV_ERR_STALE_HANDLE`；`reduced_motion = true` 时非 `ESSENTIAL` 动画一步直达终值并触发 `on_complete`，`ESSENTIAL` 动画正常推进；跨线程调用返回 `LNV_ERR_WRONG_THREAD`；`desc->size` 前向/过小版本校验；`LNV_ANIM_SPRING` 同时提供关键帧被拒；非法参数与 `keyframe_count > 1024` 拒绝。
8. **双语言编译与导出**：C17/C++17 头文件编译测试（`cpp.headers`）与 `shared.exports`。

## 审定决议（2026-12-06，Claude）

1. **颜色插值默认空间**：采用 `LNV_ANIM_COLOR_OKLAB = 0u`（依据 `docs/multimedia/01-time-and-clocks.md §7.1`），新增 `LNV_ANIM_COLOR_SRGB = 1u`（sRGB 编码空间，与 Render2D 渐变及 CSS 一致）与 `LNV_ANIM_COLOR_LINEAR_SRGB = 2u`，三种均按预乘 alpha 插值。
2. **句柄类型标签段**：为 Animation 登记 `0x70–0x7F`（`LNV_HANDLE_TAG_ANIM = 0x71u`），写入 `docs/architecture/07-memory-and-lifetime.md §1`。
3. **弹簧参数规则**：`LNV_ANIM_SPRING` 接受 `speed` 缩放经过时间，忽略 `duration_ns` 与 `easing`，同时提供关键帧返回 `LNV_ERR_INVALID_ARGUMENT`。
4. **按时钟活跃查询与多窗口模型**：`lnv_anim_driver_is_active` 按 `LnvAnimClock` 区分（`DELAYED` 不算活跃），每个窗口独立持有一个 `LnvAnimDriver`。
