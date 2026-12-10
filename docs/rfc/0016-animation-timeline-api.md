# RFC-0016: Animation 时间线（Storyboard）公共 API（扩展 RFC-0010）

- 状态：Proposed
- 作者：Neon
- 审查者：待审（Claude）
- 关联任务 / ADR：`T4-RFC-01`、`T4-ANIM-02`、`T4-VAL-02`、`T4-VAL-03`；前置规范 `docs/rfc/0010-animation-api.md`；统一时间与动画设计 `docs/multimedia/01-time-and-clocks.md`；线程模型 `docs/architecture/08-threading.md`；帧调度 `docs/architecture/09-frame-scheduling.md`；内存与生命周期 `docs/architecture/07-memory-and-lifetime.md`；C API 规范 `docs/api/01-c-api-conventions.md`；音频内容时钟 `docs/rfc/0012-audio-api.md`

---

## 动机

`RFC-0010`（`T2-ANIM-01`）确立了 `Lunivect::Animation` 的单属性动画原语（缓动曲线、解析弹簧、关键帧轨道、多时钟 `LnvAnimDriver` 与 `LnvAnim` 句柄），并明确将 **Storyboard（嵌套子时间线、多轨道编排、时间线标记事件）** 留给 Phase 4 增量扩展。

Phase 4 的两个端到端验证载体对时间线编排提出具体需求：
1. **Opus 迁移（`T4-VAL-03`）**：歌词/封面/背景演出 Storyboard 需以音频内容时钟 `C(t_present)`（`LnvAudioPosition` + `generation`）精确驱动多目标多属性轨道与节拍/分镜标记（Marker），支持暂停冻结、0.25×–4.0× 变速与任意位置 Seek 无错乱复位；
2. **Lunivect Rhythm（`T4-VAL-02`）与复杂 UI 过场**：多阶段串行/并行嵌套动效（如入场 → 停留 → 脉冲循环 → 退场）、同模板多实例复用（同一份只读 Storyboard 资产绑定到不同 UI 节点/精灵），且必须满足**稳态零堆分配**与 `ON_DEMAND` 帧调度精确休眠。

本 RFC 在 `include/lunivect/animation.h` 上以纯增量方式扩展 Storyboard 公共 API，严格保持以下既有红线：
- **模块依赖不变**：`Lunivect::Animation` 仍然只依赖 `Lunivect::Core`，绝不引入对 Audio、Media、UI、Render2D 或 Platform 的依赖；
- **不自读系统时钟**：Animation 内部绝不调用 `lnv_time_now_ns()`，全部推进由调用方显式传入 `(time_ns, generation)`；
- **完全向后兼容**：不改动 `RFC-0010` 已有任何结构体布局、函数签名或行为语义。

---

## 范围

| 部分 | 本 RFC | 说明 |
|---|---|---|
| `LnvStoryboardBuilder`（可变构建器）与 `LnvStoryboard`（不可变引用计数资产） | 完整定义 | 支持串行/并行嵌套分组、偏移、最小持续时长、循环、反向/往返、填充模式、局部速率、多目标属性轨道与标记事件 |
| `LnvTimeline`（`LnvAnimDriver` 内的实例化播放句柄） | 完整定义 | 播放/暂停/恢复/取消/完成/Seek/变速/外部时钟同步、状态查询、双阶段轨道回调与有序标记事件回调 |
| 资产级无状态采样 `lnv_storyboard_sample_track` | 完整定义 | 供离线导出、Studio 时间轴预览与确定性测试使用 |
| `LnvAnimDriver` 帧调度与时钟联动 | 完整定义 | 复用 `step_clock` / `is_active` / `next_deadline_ns`，新增 `lnv_anim_driver_timeline_count` |
| 句柄标签登记（`07-memory-and-lifetime.md §1`） | 完整定义 | 在 Animation 既有分段 `0x70–0x7F` 内分配 `LNV_HANDLE_TAG_TIMELINE = 0x72u` |
| 弹簧轨道（`LNV_ANIM_SPRING`）纳入 Storyboard | 不在本 RFC | 弹簧无确定有限时长，不利于串行编排与任意时间反向擦洗；交互式弹性动画继续使用 `RFC-0010` 的 `LnvAnim` |
| `.lnvl` 声明式 Storyboard 语法 / 可视化时间轴编辑器 UI | 不在本 RFC | 留待后续 Layout 扩展与 Studio 工具 |

---

## 详细设计

### 一、对象类别、句柄标签与线程模型

#### 1.1 对象与所有权

| 对象 | 类别 | 表示 | 所有权与生命周期 |
|---|---|---|---|
| `LnvStoryboardBuilder` | 系统对象（可变构建器） | 不透明指针 `LnvStoryboardBuilder *` | `lnv_storyboard_builder_create` / `lnv_storyboard_builder_destroy`；向 `LnvContext` 登记子对象计数；单调用方独占，不可引用计数 |
| `LnvStoryboard` | 共享只读资源（不可变资产） | 不透明指针 `LnvStoryboard *` | 由 `lnv_storyboard_builder_build` 创建（初始引用计数 = 1），通过原子引用计数 `lnv_storyboard_retain` / `lnv_storyboard_release` 管理；向 `LnvContext` 登记子对象计数；须在 `lnv_context_destroy` 前全部释放 |
| `LnvTimeline` | 实体对象（播放实例） | 生成式句柄 `typedef struct LnvTimeline { uint64_t id; } LnvTimeline;` | 由 `LnvAnimDriver` 内部独立的 `LnvHandleTable` 管理，构造时 retain 关联的 `LnvStoryboard`，销毁/自动回收时 release；失效句柄返回 `LNV_ERR_STALE_HANDLE`；`{0}` 永无效 |

句柄类型标签遵循 `docs/architecture/07-memory-and-lifetime.md §1`（Animation 分段 `0x70–0x7F`，`0x71u` 已分配给 `LNV_HANDLE_TAG_ANIM`）：

```c
#define LNV_HANDLE_TAG_TIMELINE 0x72u

typedef struct LnvStoryboardBuilder LnvStoryboardBuilder;
typedef struct LnvStoryboard LnvStoryboard;
typedef struct LnvTimeline {
    uint64_t id;
} LnvTimeline;

LNV_INLINE bool lnv_timeline_is_valid(LnvTimeline tl) { return tl.id != 0u; }
```

#### 1.2 线程模型（`docs/architecture/08-threading.md`）

| 接口类别 | 线程规则 | 说明 |
|---|---|---|
| `LnvStoryboardBuilder` 创建、添加分组/轨道/标记、构建与销毁 | `[any-thread]`（单实例外部同步；跨属主线程使用时要求 `ctx` 分配器线程安全） | 不绑定 UI 线程，允许在后台加载线程解析/构建 Storyboard 资产再交付给属主线程。`LnvContext` 子对象计数为原子操作，默认系统分配器线程安全；若宿主向 `LnvContext` 传入自定义 `LnvAllocator`，按 `include/lunivect/core/alloc.h` 约定，跨线程使用时该分配器必须线程安全 |
| `LnvStoryboard` 引用计数与全部只读查询（`retain`/`release`/`duration_ns`/`group_count`/`track_count`/`marker_count`/`marker_info`/`sample_track`） | `[any-thread]`（末次 `release` 若跨属主线程，同样要求 `ctx` 分配器线程安全） | 构建完成后完全不可变；原子引用计数，纯只读采样零堆分配、无锁 |
| `LnvTimeline` 创建、销毁、控制、查询、同步与 `LnvAnimDriver` 推进 | `[owner-thread]` | 与 `LnvAnim` 一致，归属 `driver` 对应的 `ctx` 属主线程；Debug 构建违规返回 `LNV_ERR_WRONG_THREAD` |
| `on_track_update` / `on_marker` / `on_complete` / `on_cancel` 回调 | `[owner-thread]` | 在 `step_clock` / `sync_clock` / `seek` / `cancel` / `finish` 内于属主线程同步触发。回调内**允许**创建、暂停、恢复、Seek、取消、变速或销毁自身或其他 `LnvTimeline`/`LnvAnim`；**禁止**重入 `lnv_anim_driver_step_clock`、`lnv_anim_driver_step`、`lnv_timeline_sync_clock` 或 `lnv_anim_driver_destroy`（返回 `LNV_ERR_PRECONDITION` 并在 Debug 断言） |
| 实时音频线程 | **禁止调用本模块任何状态接口** | 音频线程仅发布位置快照（`LnvAudioPosition` / `LnvClockMap`），主线程于帧起点推算 `C(t_present)` 后喂给驱动器 |

---

### 二、资源硬上限与常量

所有上限均为构建期强制校验，超限返回 `LNV_ERR_LIMIT_EXCEEDED`（防止畸形脚本或外部数据引发深度递归、栈溢出或 OOM）：

```c
#define LNV_TIMELINE_GROUP_ROOT           0u
#define LNV_TIMELINE_DURATION_INFINITE    INT64_MAX

#define LNV_TIMELINE_MAX_DEPTH            16u     /* root is depth 0; max nested group depth */
#define LNV_TIMELINE_MAX_GROUPS           256u    /* total groups including root */
#define LNV_TIMELINE_MAX_TRACKS           4096u   /* total property tracks per storyboard */
#define LNV_TIMELINE_MAX_MARKERS          4096u   /* total markers per storyboard */
#define LNV_TIMELINE_MAX_TOTAL_KEYFRAMES  65536u  /* sum of keyframes across all tracks */
#define LNV_TIMELINE_MAX_MARKER_NAME_LEN  128u    /* max UTF-8 byte length (excluding NUL) */
#define LNV_TIMELINE_MAX_TARGET_BINDINGS  4096u   /* max target_ids entries on lnv_timeline_create */
#define LNV_TIMELINE_MAX_MARKERS_PER_STEP 256u    /* hard cap per timeline per single step/seek */
```

---

### 三、构建器与不可变资产 API

#### 3.1 分组与编排描述

```c
typedef uint32_t LnvTimelineGroupKind;
#define LNV_TIMELINE_GROUP_PARALLEL 0u  /* All direct children start at parent t=0 + child.offset_ns */
#define LNV_TIMELINE_GROUP_SERIAL   1u  /* Direct child i starts at child[i-1].end_ns + child[i].offset_ns */

typedef struct LnvStoryboardBuilderDesc {
    uint32_t size;                     /* = sizeof(LnvStoryboardBuilderDesc) */
    LnvTimelineGroupKind root_kind;    /* default LNV_TIMELINE_GROUP_PARALLEL (0) */
    int64_t root_min_duration_ns;      /* >= 0; guarantees minimum single-iteration span of root */
    uint32_t root_repeat_count;        /* 0 = once; N = N+1 iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection root_direction;   /* LNV_ANIM_DIR_* */
    LnvAnimFillMode root_fill_mode;    /* LNV_ANIM_FILL_* (default LNV_ANIM_FILL_NONE) */
    float root_speed;                  /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvStoryboardBuilderDesc;

typedef struct LnvTimelineGroupDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineGroupDesc) */
    uint32_t parent_group;             /* parent group ID (LNV_TIMELINE_GROUP_ROOT = 0) */
    LnvTimelineGroupKind kind;         /* PARALLEL or SERIAL */
    int64_t offset_ns;                 /* >= 0; delay relative to scheduled start in parent */
    int64_t min_duration_ns;           /* >= 0; minimum single-iteration intrinsic duration */
    uint32_t repeat_count;             /* 0 = once; N = N+1 iterations; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;        /* LNV_ANIM_DIR_* */
    LnvAnimFillMode fill_mode;         /* LNV_ANIM_FILL_* */
    float speed;                       /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvTimelineGroupDesc;
```

#### 3.2 轨道与标记描述

```c
typedef struct LnvTimelineTrackDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineTrackDesc) */
    uint32_t parent_group;             /* parent group ID (LNV_TIMELINE_GROUP_ROOT = 0) */

    /* Logical target binding: resolved at LnvTimeline instantiation via target_ids[target_slot] */
    uint32_t target_slot;              /* opaque logical slot index (e.g. 0 = bg, 1 = title) */
    uint32_t prop_id;                  /* opaque caller property tag (e.g. LnvPropId) */

    /* Value source: either (keyframes != NULL && keyframe_count >= 2) OR (from -> to).
     * Springs are not supported inside Storyboard tracks. */
    LnvAnimValue from;
    LnvAnimValue to;
    const LnvKeyframe *keyframes;      /* copied into builder; caller may free immediately */
    uint32_t keyframe_count;           /* 0 (use from->to) or 2..LNV_ANIM_MAX_KEYFRAMES */
    LnvAnimColorSpace color_space;     /* LNV_ANIM_COLOR_* (default OKLAB = 0) */

    /* Local timing within parent_group */
    int64_t offset_ns;                 /* >= 0; delay relative to scheduled start in parent */
    int64_t duration_ns;               /* >= 0; single-iteration duration (0 snaps immediately) */
    LnvEasing easing;                  /* used for from->to; ignored when keyframes are provided */
    uint32_t repeat_count;             /* 0 = once; N = N+1; LNV_ANIM_REPEAT_INFINITE */
    LnvAnimDirection direction;        /* LNV_ANIM_DIR_* */
    LnvAnimFillMode fill_mode;         /* LNV_ANIM_FILL_* */
    float speed;                       /* 0.0f -> 1.0f; must be finite and > 0 */
    uint32_t flags;                    /* reserved; must be 0 */
} LnvTimelineTrackDesc;

typedef struct LnvTimelineMarkerDesc {
    uint32_t size;                     /* = sizeof(LnvTimelineMarkerDesc) */
    uint32_t parent_group;             /* group whose single-iteration local time this marker sits on */
    int64_t time_ns;                   /* >= 0; position within parent_group's single iteration */
    uint32_t marker_id;                /* opaque caller numeric ID */
    const char *name;                  /* optional UTF-8 name (<= 128 bytes); copied on add; NULL -> "" */
    uint64_t payload;                  /* opaque caller payload (e.g. lyric/cue index) */
} LnvTimelineMarkerDesc;
```

#### 3.3 构建器与只读资产函数

```c
/**
 * Create a mutable storyboard builder associated with `ctx`.
 * @param desc NULL = default root group (PARALLEL, repeat_count=0, NORMAL, FILL_NONE, speed=1.0).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_builder`; destroy with lnv_storyboard_builder_destroy before lnv_context_destroy.
 * @thread any-thread (single-caller per instance; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API LnvResult lnv_storyboard_builder_create(LnvContext *ctx,
                                                const LnvStoryboardBuilderDesc *desc,
                                                LnvStoryboardBuilder **out_builder);

/**
 * Destroy a storyboard builder (accepts NULL). Does not affect any LnvStoryboard already built.
 * @return None.
 * @ownership Releases `builder`.
 * @thread any-thread (single-caller per instance; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API void lnv_storyboard_builder_destroy(LnvStoryboardBuilder *builder);

/**
 * Add a nested child group under `desc->parent_group`. Insertion order among sibling groups and
 * tracks determines SERIAL execution order and deterministic track dispatch order.
 * @param out_group_id Required; receives the assigned group ID (>= 1).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (depth/group cap), or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Does not retain `desc`.
 * @thread any-thread (single-caller per instance; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API LnvResult lnv_storyboard_builder_add_group(LnvStoryboardBuilder *builder,
                                                   const LnvTimelineGroupDesc *desc,
                                                   uint32_t *out_group_id);

/**
 * Add a property animation track under `desc->parent_group`.
 * Validates easing/keyframes/value types/timing immediately.
 * @param out_track_index Optional; receives the 0-based track index in the built storyboard.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies `desc->keyframes`; does not retain caller pointers.
 * @thread any-thread (single-caller per instance; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API LnvResult lnv_storyboard_builder_add_track(LnvStoryboardBuilder *builder,
                                                   const LnvTimelineTrackDesc *desc,
                                                   uint32_t *out_track_index);

/**
 * Add a timeline marker attached to `desc->parent_group` at local single-iteration time `desc->time_ns`.
 * @param out_marker_index Optional; receives the 0-based marker registration index.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8 or negative time), LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies `desc->name`; does not retain caller pointers.
 * @thread any-thread (single-caller per instance; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API LnvResult lnv_storyboard_builder_add_marker(LnvStoryboardBuilder *builder,
                                                    const LnvTimelineMarkerDesc *desc,
                                                    uint32_t *out_marker_index);

/**
 * Validate the full hierarchy, compute flattened group/track/marker schedules with overflow checks,
 * and compile an immutable reference-counted LnvStoryboard asset.
 * May be called multiple times or followed by lnv_storyboard_builder_destroy; builder remains usable.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (e.g. non-last infinite child in SERIAL, repeating/reversing
 *         an infinite group, infinite repeat on 0-duration node), LNV_ERR_LIMIT_EXCEEDED (duration overflow),
 *         or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns one reference to `*out_storyboard`; release with lnv_storyboard_release before lnv_context_destroy.
 * @thread any-thread (single-caller per builder; requires thread-safe ctx allocator if used off owner-thread)
 */
LNV_API LnvResult lnv_storyboard_builder_build(LnvStoryboardBuilder *builder,
                                               LnvStoryboard **out_storyboard);

/** Increment atomic reference count of `sb` (NULL is a no-op). @thread any-thread */
LNV_API void lnv_storyboard_retain(LnvStoryboard *sb);

/**
 * Decrement atomic reference count of `sb` and free at zero (NULL is a no-op).
 * @thread any-thread (requires thread-safe ctx allocator if final release occurs off owner-thread)
 */
LNV_API void lnv_storyboard_release(LnvStoryboard *sb);

/** Total active duration of root group in ns, or LNV_TIMELINE_DURATION_INFINITE (0 if `sb == NULL`). @thread any-thread */
LNV_API int64_t lnv_storyboard_duration_ns(const LnvStoryboard *sb);

/** Single-iteration intrinsic duration of root group in ns, or LNV_TIMELINE_DURATION_INFINITE (0 if NULL). @thread any-thread */
LNV_API int64_t lnv_storyboard_iteration_duration_ns(const LnvStoryboard *sb);

/** Return number of groups (including root), tracks, or markers (0 if NULL). @thread any-thread */
LNV_API uint32_t lnv_storyboard_group_count(const LnvStoryboard *sb);
LNV_API uint32_t lnv_storyboard_track_count(const LnvStoryboard *sb);
LNV_API uint32_t lnv_storyboard_marker_count(const LnvStoryboard *sb);

typedef struct LnvTimelineMarkerInfo {
    uint32_t marker_index;
    uint32_t parent_group;
    int64_t time_ns;                   /* local single-iteration time within parent_group */
    uint32_t marker_id;
    const char *name;                  /* borrowed from LnvStoryboard; valid while sb is alive */
    uint64_t payload;
} LnvTimelineMarkerInfo;

/** Query metadata of marker `marker_index` (< lnv_storyboard_marker_count). @thread any-thread */
LNV_API LnvResult lnv_storyboard_marker_info(const LnvStoryboard *sb, uint32_t marker_index,
                                             LnvTimelineMarkerInfo *out_info);

typedef uint32_t LnvTimelineTrackPhase;
#define LNV_TIMELINE_TRACK_INACTIVE       0u /* Outside active window and not held by fill_mode */
#define LNV_TIMELINE_TRACK_ACTIVE         1u /* Inside active window (including boundary t=0/D) */
#define LNV_TIMELINE_TRACK_FILL_BACKWARDS 2u /* Before active window, holding initial value */
#define LNV_TIMELINE_TRACK_FILL_FORWARDS  3u /* After active window, holding final value */

/**
 * Stateless pure evaluation of track `track_index` at root-local time `time_ns` (>= 0).
 * Zero heap allocations; suitable for offline export, Studio scrub preview, and determinism tests.
 * When `*out_phase == LNV_TIMELINE_TRACK_INACTIVE`, `*out_value` is zero-initialized.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Pure read-only query.
 * @thread any-thread
 */
LNV_API LnvResult lnv_storyboard_sample_track(const LnvStoryboard *sb, uint32_t track_index,
                                              int64_t time_ns, LnvTimelineTrackPhase *out_phase,
                                              LnvAnimValue *out_value);
```

---

### 四、层次时间数学模型（唯一无歧义语义）

为保证 60 / 144 / 240 Hz 与任意 Seek 路径求值位一致，定义每个节点 $X$（分组或轨道）的确定性时间规则：

1. **子节点排布起始时刻 $s_i$**（在父分组单轮局部时间轴内）：
   - 父分组为 `LNV_TIMELINE_GROUP_PARALLEL`：$s_i = \text{offset\_ns}_i$。
   - 父分组为 `LNV_TIMELINE_GROUP_SERIAL`：按加入父分组的顺序（分组与轨道混排统一计序）：
     - $s_0 = \text{offset\_ns}_0$；
     - $s_i = e_{i-1} + \text{offset\_ns}_i$，其中 $e_{i-1} = s_{i-1} + T_{i-1}$ 为前一个同级节点在父时间轴上的结束时刻；
     - 若非最后一个同级节点具有无限总时长（$T_{i-1} = \infty$），`lnv_storyboard_builder_build` 拒绝并返回 `LNV_ERR_INVALID_ARGUMENT`。
2. **单轮固有持续时长 $D_{\text{iter}}$**：
   - 轨道：$D_{\text{iter}} = \text{track.duration\_ns} \ge 0$（必为有限值）。
   - 分组：
     - 若包含任一无限总时长子节点：$D_{\text{iter}} = \text{LNV\_TIMELINE\_DURATION\_INFINITE}$；
     - 否则：$D_{\text{iter}} = \max(\text{min\_duration\_ns},\ \max_i e_i,\ \max_m \text{marker}_m.\text{time\_ns})$（无子节点且无标记时等于 `min_duration_ns`，默认为 `0`）。
3. **总有效持续时长 $T$（投射到父时间轴）**：
   - 若 $D_{\text{iter}} = \infty$：强制要求 `repeat_count == 0` 且 `direction == LNV_ANIM_DIR_NORMAL`（否则 `build` 返回 `LNV_ERR_INVALID_ARGUMENT`），且 $T = \infty$。
   - 若 $D_{\text{iter}}$ 有限：
     - 单轮父轴时长 $D_{\text{parent}} = \operatorname{llround}((double)D_{\text{iter}} / (double)\text{speed})$（溢出检查阈值 `INT64_MAX / 2`，超限返回 `LNV_ERR_LIMIT_EXCEEDED`）；
     - 若 `repeat_count == LNV_ANIM_REPEAT_INFINITE`：强制要求 $D_{\text{iter}} > 0$（否则 `build` 返回 `LNV_ERR_INVALID_ARGUMENT`），且 $T = \infty$；
     - 否则：$T = D_{\text{parent}} \times (\text{repeat\_count} + 1)$（带溢出检查，超限返回 `LNV_ERR_LIMIT_EXCEEDED`）。
4. **父时间 $t_p$ 向节点局部时间 $(t_{\text{local}}, \text{phase})$ 的递归映射**：
   - 令 $\tau = t_p - s_i$：
   - **$\tau < 0$（窗口前）**：若 `fill_mode` 为 `BACKWARDS` 或 `BOTH`，则 `phase = FILL_BACKWARDS`，取首轮起点（首轮正向取 `0`，反向取 $D_{\text{iter}}$）；否则 `phase = INACTIVE`（子树整体跳过）。
   - **$T$ 有限且 $\tau \ge T$（窗口后，含 $D_{\text{iter}} = 0$ 且 $\tau \ge 0$）**：若 `fill_mode` 为 `FORWARDS` 或 `BOTH`，则 `phase = FILL_FORWARDS`，取末轮终点（末轮正向取 $D_{\text{iter}}$，反向取 `0`）；否则 `phase = INACTIVE`（子树整体跳过）。
   - **$0 \le \tau < T$（有效窗口内）**：`phase = ACTIVE`；令局部累计时间 $u = \tau \cdot \text{speed}$（当 `speed == 1.0f` 时保持精确 `int64_t` 运算，避免小时级时间轴的 `double` 尾数抖动）：
     - 若 $D_{\text{iter}} = \infty$：$\text{iter} = 0,\ t_{\text{local}} = u$；
     - 若 $D_{\text{iter}} > 0$：计算 $\text{iter}_{\text{raw}} = \lfloor u / D_{\text{iter}} \rfloor$。由于 $D_{\text{parent}}$ 经过 `llround` 取整而 $u = \tau \cdot \text{speed}$ 使用浮点乘法，当 $\tau$ 紧贴窗口末端 $T$（例如 $T - 1\,\text{ns}$）时，$\text{iter}_{\text{raw}}$ 可能越界为 $\text{repeat\_count} + 1$。因此对有限 `repeat_count` 必须执行**末端钳位**：
       - 若 $\text{iter}_{\text{raw}} > \text{repeat\_count}$：钳位 $\text{iter} = \text{repeat\_count}$、$\text{rem} = D_{\text{iter}}$；
       - 否则：$\text{iter} = \text{iter}_{\text{raw}}$、$\text{rem} = u - \text{iter} \cdot D_{\text{iter}} \in [0, D_{\text{iter}})$；
       - 按 `direction` 与 $\text{iter} \bmod 2$ 决定本轮正反向：正向 $t_{\text{local}} = \text{rem}$（越界钳位时取 $D_{\text{iter}}$），反向 $t_{\text{local}} = D_{\text{iter}} - \text{rem}$（越界钳位时取 $0$）。
   - 嵌套组合规则：
     - 若祖先分组处于 `INACTIVE`，其所有后代轨道均为 `INACTIVE`；
     - 若祖先分组处于 `FILL_BACKWARDS` / `FILL_FORWARDS`，则以该冻结边界时刻继续向后代求值，后代轨道对外上报的 `phase` 为 `FILL_BACKWARDS` / `FILL_FORWARDS`（除非后代自身在该边界时刻为 `INACTIVE`）。

---

### 五、`LnvTimeline` 实例控制、时钟联动与回调 API

#### 5.1 回调结构与实例化描述

```c
typedef struct LnvTimelineTrackEvent {
    LnvTimeline timeline;
    uint32_t track_index;        /* 0-based index in storyboard */
    uint32_t target_slot;        /* logical slot from LnvTimelineTrackDesc */
    uint64_t target_id;          /* target_ids[target_slot] if in range, else default_target_id */
    uint32_t prop_id;            /* opaque property tag from LnvTimelineTrackDesc */
    LnvTimelineTrackPhase phase; /* ACTIVE / FILL_BACKWARDS / FILL_FORWARDS / INACTIVE */
    LnvAnimValue value;          /* valid unless phase == LNV_TIMELINE_TRACK_INACTIVE */
} LnvTimelineTrackEvent;

typedef uint32_t LnvTimelineMarkerFlags;
#define LNV_TIMELINE_MARKER_REVERSE   0x1u /* Triggered during a reversed iteration of parent_group */
#define LNV_TIMELINE_MARKER_TRUNCATED 0x2u /* Per-step 256 cap exceeded; newest 256 kept, set on first event */
#define LNV_TIMELINE_MARKER_COALESCED 0x4u /* Intermediate complete cycles of a repeating group were skipped */

typedef struct LnvTimelineMarkerEvent {
    LnvTimeline timeline;
    uint32_t marker_index;       /* 0-based registration index in storyboard */
    uint32_t parent_group;       /* group owning this marker */
    uint32_t marker_id;          /* caller numeric ID */
    const char *name;            /* borrowed from LnvStoryboard; valid during callback */
    uint64_t payload;            /* caller payload */
    int64_t occurrence_time_ns;  /* root-timeline time at which this occurrence took place */
    uint32_t iteration;          /* 0-based iteration index of parent_group */
    LnvTimelineMarkerFlags flags;/* LNV_TIMELINE_MARKER_* */
    uint32_t dropped_count;      /* set on first delivered event when COALESCED and/or TRUNCATED occurred */
} LnvTimelineMarkerEvent;

typedef struct LnvTimelineStateEvent {
    LnvTimeline timeline;
    LnvAnimState state;          /* FINISHED or CANCELLED */
    int64_t local_time_ns;       /* current root-timeline elapsed time */
} LnvTimelineStateEvent;

typedef void (*LnvTimelineTrackFn)(const LnvTimelineTrackEvent *ev, void *user);
typedef void (*LnvTimelineMarkerFn)(const LnvTimelineMarkerEvent *ev, void *user);
typedef void (*LnvTimelineStateFn)(const LnvTimelineStateEvent *ev, void *user);

/* Additional LnvTimelineDesc::flags bit (non-overlapping with LNV_ANIM_* 0x1..0x10) */
#define LNV_TIMELINE_EXTERNAL_SYNC 0x20u /* Driven exclusively by lnv_timeline_sync_clock; excluded from step_clock / is_active / next_deadline_ns */

typedef struct LnvTimelineDesc {
    uint32_t size;                    /* = sizeof(LnvTimelineDesc) */
    LnvAnimClock clock;               /* default LNV_ANIM_CLOCK_UI (0); ignored when LNV_TIMELINE_EXTERNAL_SYNC is set */
    uint32_t flags;                   /* LNV_ANIM_ESSENTIAL | AUTO_DESTROY | START_PAUSED | ABSOLUTE_CLOCK | LNV_TIMELINE_EXTERNAL_SYNC */

    int64_t delay_ns;                 /* >= 0; instance-level initial delay before root t=0 */
    int64_t start_time_ns;            /* used only when LNV_ANIM_ABSOLUTE_CLOCK is set */
    float speed;                      /* 0.0f -> 1.0f; instance-level playback rate (> 0, finite) */

    /* Target binding table: maps track.target_slot -> target_id (copied on create).
     * When target_slot >= target_id_count (or target_ids == NULL), target_id falls back to default_target_id. */
    const uint64_t *target_ids;
    uint32_t target_id_count;         /* <= LNV_TIMELINE_MAX_TARGET_BINDINGS */
    uint64_t default_target_id;

    LnvTimelineTrackFn on_track_update; /* called when a track's phase or sampled value changes */
    LnvTimelineMarkerFn on_marker;      /* called in strict chronological order for crossed markers */
    LnvTimelineStateFn on_complete;     /* called once on transition to FINISHED */
    LnvTimelineStateFn on_cancel;       /* called once on transition to CANCELLED */
    void *user;                         /* borrowed until timeline is destroyed/cancelled/auto-destroyed */
} LnvTimelineDesc;

typedef uint32_t LnvTimelineSeekMode;
#define LNV_TIMELINE_SEEK_SUPPRESS_MARKERS    0u /* default: jump without firing skipped markers */
#define LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS 1u /* forward seek fires markers in (old_t, new_t] */
```

> 注：`LnvTimelineDesc::flags` 禁止传入 `LNV_ANIM_SPRING`（传入返回 `LNV_ERR_INVALID_ARGUMENT`）；未知标志位返回 `LNV_ERR_INVALID_ARGUMENT`。

#### 5.2 实例生命周期、控制与外部时钟同步函数

```c
/**
 * Instantiate an immutable LnvStoryboard on `driver`. Retains `sb` until the timeline is destroyed.
 * Starts immediately (RUNNING or DELAYED) unless LNV_ANIM_START_PAUSED is set.
 * Pre-allocates per-track diff state so steady-state stepping performs zero heap allocations.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Retains `sb`; caller owns `*out_tl` unless LNV_ANIM_AUTO_DESTROY is set.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_timeline_create(LnvAnimDriver *driver, LnvStoryboard *sb,
                                      const LnvTimelineDesc *desc, LnvTimeline *out_tl);

/**
 * Destroy a timeline handle immediately (without firing on_cancel) and release its LnvStoryboard ref.
 * Safe to call from inside any driver callback (slot reclamation deferred until step returns).
 * Accepts invalid or stale handles.
 * @thread owner-thread
 */
LNV_API void lnv_timeline_destroy(LnvAnimDriver *driver, LnvTimeline tl);

/** Start or restart from root local time 0 (resets marker cursor so markers at t=0 fire). @thread owner-thread */
LNV_API LnvResult lnv_timeline_play(LnvAnimDriver *driver, LnvTimeline tl);
/** Pause a RUNNING/DELAYED timeline, preserving exact local time and marker cursor. @thread owner-thread */
LNV_API LnvResult lnv_timeline_pause(LnvAnimDriver *driver, LnvTimeline tl);
/** Resume a PAUSED timeline seamlessly from the bound clock's current time. @thread owner-thread */
LNV_API LnvResult lnv_timeline_resume(LnvAnimDriver *driver, LnvTimeline tl);
/** Transition to CANCELLED, fire on_cancel once (and auto-destroy if AUTO_DESTROY). @thread owner-thread */
LNV_API LnvResult lnv_timeline_cancel(LnvAnimDriver *driver, LnvTimeline tl);
/**
 * Jump a finite-duration timeline to its end, deliver final track phases/values, suppress intermediate
 * markers, fire on_complete once, and transition to FINISHED.
 * Returns LNV_ERR_PRECONDITION if the storyboard has infinite duration.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_timeline_finish(LnvAnimDriver *driver, LnvTimeline tl);

/**
 * Seek root local time to `local_time_ns` (>= 0). Synchronously evaluates all tracks (delivering
 * INACTIVE clears first, then ACTIVE/FILL updates) and handles markers according to `seek_mode`.
 * For backward seeks (`local_time_ns < prev_time_ns`), markers are never fired regardless of `seek_mode`,
 * and the marker cursor moves cleanly to `local_time_ns`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_timeline_seek(LnvAnimDriver *driver, LnvTimeline tl, int64_t local_time_ns,
                                    LnvTimelineSeekMode seek_mode);

/**
 * Change instance-level playback speed (> 0, finite) without discontinuous jump in local time.
 * - Relative timelines preserve current local elapsed time and continue advancing at `new_speed`.
 * - LNV_ANIM_ABSOLUTE_CLOCK timelines define scaled elapsed time as
 *     `t_elapsed = (clock_time_ns - start_time_ns) * speed` (with `t_root = t_elapsed - delay_ns`).
 *   If at least one clock sample `t_now` has been observed, `start_time_ns` is re-anchored to
 *     `start_time_ns' = t_now - llround(((double)(t_now - start_time_ns) * (double)old_speed) / (double)new_speed)`
 *   so `t_elapsed` stays continuous at `t_now`; subsequent `generation` jumps evaluate against this
 *   re-anchored `start_time_ns'` and `new_speed`. If no clock sample has been observed yet, `speed`
 *   updates directly without altering `start_time_ns`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_timeline_set_speed(LnvAnimDriver *driver, LnvTimeline tl, float speed);

/**
 * Drive a single LNV_TIMELINE_EXTERNAL_SYNC timeline directly from an external clock observation
 * `(time_ns, generation)` — e.g. `lnv_audio_position_at(&pos, t_present)` and `pos.generation` —
 * without advancing other timelines on `driver` and without Animation reading any OS/audio clock.
 * - Returns LNV_ERR_PRECONDITION if `tl` was not created with LNV_TIMELINE_EXTERNAL_SYNC, or if
 *   called reentrantly from inside a driver callback.
 * - Timelines with LNV_TIMELINE_EXTERNAL_SYNC never participate in `lnv_anim_driver_step_clock`,
 *   `lnv_anim_driver_is_active`, or `lnv_anim_driver_next_deadline_ns` (the external-clock caller
 *   owns frame scheduling).
 * - Follows the exact same monotonic-within-generation and discontinuity-on-generation-change rules
 *   as `lnv_anim_driver_step_clock` (ABSOLUTE_CLOCK jumps cleanly and suppresses skipped markers).
 * @return LNV_OK, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_timeline_sync_clock(LnvAnimDriver *driver, LnvTimeline tl, int64_t time_ns,
                                          uint32_t generation);

/** Query current state (returns LNV_ANIM_STATE_INVALID for invalid/stale handles). @thread owner-thread */
LNV_API LnvAnimState lnv_timeline_state(const LnvAnimDriver *driver, LnvTimeline tl);
/** Query current root-local elapsed time in ns (0 for invalid/stale handles). @thread owner-thread */
LNV_API int64_t lnv_timeline_time_ns(const LnvAnimDriver *driver, LnvTimeline tl);
/** Return active/live timeline count in `driver` (0 if NULL). @thread owner-thread */
LNV_API uint32_t lnv_anim_driver_timeline_count(const LnvAnimDriver *driver);
```

---

### 六、核心行为契约

#### 6.1 双阶段轨道投递与同目标确定性仲裁

单个 `step_clock` / `sync_clock` / `seek` 对每条 `LnvTimeline` 执行确定性三阶段投递；**同目标仲裁一律以实例化后解析出的 `(target_id, prop_id)` 为键**（而非资产内的 `(target_slot, prop_id)`，因为不同 `target_slot` 可能在 `target_ids[]` 或 `default_target_id` 中映射到同一 `target_id`）：
1. **阶段 1（轨道退出清理）**：对本步从 `ACTIVE` / `FILL_*` 转为 `INACTIVE` 的轨道，按 `track_index` 升序调用 `on_track_update`（`phase = LNV_TIMELINE_TRACK_INACTIVE`），**前提是同一 `LnvTimeline` 实例中没有其他轨道在本步正以 `ACTIVE` / `FILL_*` 驱动相同的解析后 `(target_id, prop_id)`**（避免串行衔接或跨槽映射到同一目标的轨道在切换瞬间产生闪烁或误清）；
2. **阶段 2（轨道值更新）**：对本步处于 `ACTIVE` / `FILL_*` 且阶段或采样值相对上次投递发生变化的轨道，按 `track_index` 升序调用 `on_track_update`。多条轨道同时覆盖同一解析后 `(target_id, prop_id)` 时，较大的 `track_index` 后写生效（确定性后写胜出）；
3. **阶段 3（标记与终态回调）**：按严格时间序投递本步跨越的标记事件 `on_marker`，随后若本步进入 `FINISHED` 则投递一次 `on_complete`（若置 `LNV_ANIM_AUTO_DESTROY`，在本步结束时延迟回收句柄并释放 `LnvStoryboard` 引用）。

**重入中止规则**：在阶段 1–3 的任一回调中，若用户对该同一 `LnvTimeline` 调用了 `cancel`、`finish`、`destroy`、`play` 或 `seek`，驱动器立即中止本步剩余的排队回调（`seek` 自身已同步投递新位置结果），绝不投递过时事件。

#### 6.2 标记事件精确触发契约（正常推进、循环合并、反向、最新 256 截断、Seek 与 `generation` 跳变）

1. **区间划分（不漏不重）**：
   - 首次进入有效窗口（从 `IDLE` / `DELAYED` 首次推进到根局部时刻 $t_0 \ge 0$）：触发所有发生时刻落在**闭区间** $[0, t_0]$ 内的标记（确保 `time_ns == 0` 的起始标记必定触发）；
   - 后续同 `generation` 正常推进（$t_{\text{prev}} \to t_{\text{curr}},\ t_{\text{curr}} > t_{\text{prev}}$）：触发所有发生时刻落在**半开区间** $(t_{\text{prev}}, t_{\text{curr}}]$ 内的标记；
   - $t_{\text{curr}} == t_{\text{prev}}$（如媒体暂停或时钟未前进）不重复触发任何标记。
2. **嵌套反向/往返、跨周期合并（`COALESCED`）与最新 256 截断（`TRUNCATED`）**：
   - 对于处在反向轮次（`REVERSE` 或 `ALTERNATE` 的反向轮）且单轮时长为 $D$ 的分组，其局部时刻 $t_m \in [0, D]$ 的标记在该轮次内的实际发生偏移为 $D - t_m$，投射到根时间轴后置 `LNV_TIMELINE_MARKER_REVERSE`；
   - **周期合并（`LNV_TIMELINE_MARKER_COALESCED`）**：若单步在某个重复分组内的跨度超过 1 个完整周期（$u_{\text{end}} - u_{\text{start}} > D_{\text{iter}}$），驱动器跳过所有中间完整周期，**仅收集并触发最终落入的那一轮次内的标记**；所有被跳过轮次中未触发的标记发生次数计入本步 `dropped_count`，并在该分组发出的标记与本步首条投递标记上置 `LNV_TIMELINE_MARKER_COALESCED`；
   - **最新 256 截断（`LNV_TIMELINE_MARKER_TRUNCATED`）**：经周期合并后，所有平行分组命中的标记汇入固定 256 槽暂存缓冲（零堆分配）。若总数仍超过 `LNV_TIMELINE_MAX_MARKERS_PER_STEP = 256`，则丢弃较旧的条目、**保留时间上最新的 256 条**（按 `(occurrence_time_ns, marker_index)` 比较），被丢弃的条数累加至 `dropped_count`；
   - 最终将保留的标记按 `(occurrence_time_ns 升序, marker_index 升序)` 严格有序投递；若本步发生过周期合并或 256 截断，在**第一条**投递的标记事件上设置 `dropped_count`（总省略条数）以及对应的 `LNV_TIMELINE_MARKER_COALESCED` / `LNV_TIMELINE_MARKER_TRUNCATED` 标志。
3. **Seek 与 `generation` 不连续跳变**：
   - `lnv_timeline_seek(..., LNV_TIMELINE_SEEK_SUPPRESS_MARKERS)`：立即按新位置重算全部轨道，将标记游标置为 `local_time_ns`（含），**不触发**被跳过的标记；
   - `lnv_timeline_seek(..., LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS)`：仅在前向 Seek（`new_t > old_t`）时触发 `(old_t, new_t]` 内标记（同样受上述周期合并与最新 256 截断规则约束）；后向 Seek（`new_t <= old_t`）永不逆向触发历史标记，仅重置游标到 `new_t`；
   - `step_clock` / `sync_clock` 收到 `generation != last_generation`：
     - 带 `LNV_ANIM_ABSOLUTE_CLOCK` 的时间线：按当前有效的 `start_time_ns`（若调用过 `lnv_timeline_set_speed` 则为重锚后的 `start_time_ns'`）与 `speed` 计算新位置 `(time_ns - start_time_ns) * speed - delay_ns`，等价执行 `SUPPRESS_MARKERS` 跳转（`< 0` 时回到 `DELAYED` 并按 `fill_mode` 处理），不误触发历史标记，恢复播放后从新游标起精确触发后续标记；
     - 相对时间线（无 `ABSOLUTE_CLOCK`）：与 `RFC-0010` 一致平滑重锚（`anchor += time_ns - last_time_ns`），不跳变、不误触发标记。

#### 6.3 减少动画偏好（`reduced_motion`）与帧调度联动

1. **减少动画偏好**：
   - 带 `LNV_ANIM_ESSENTIAL` 的时间线不受影响，正常推进；
   - 不带 `LNV_ANIM_ESSENTIAL` 的**有限时长**时间线在下一步推进时等效时长为 0，直接跳转至终态投递终值，**将当前游标至终态之间所有剩余未触发的标记按时间顺序全部触发（受 §6.2 周期合并与最新 256 截断规则约束）**，随后触发一次 `on_complete`（确保无障碍设置只改变视觉过渡，不破坏依赖标记的业务逻辑）；
   - 不带 `LNV_ANIM_ESSENTIAL` 的**无限时长**时间线在 `reduced_motion == true` 时冻结在初始采样点（`t = 0`），不计入 `lnv_anim_driver_is_active`。
2. **帧调度（`09-frame-scheduling.md`）**：
   - 带 `LNV_TIMELINE_EXTERNAL_SYNC` 的时间线一律不计入 `lnv_anim_driver_is_active` 与 `lnv_anim_driver_next_deadline_ns`（由驱动其外部时钟的调用方自行管理帧调度）；
   - 其余绑定到时钟槽的 `LnvTimeline`：`lnv_anim_driver_is_active(driver, clock)` 在该时钟槽存在至少一条 `RUNNING` 的 `LnvAnim` 或非 `EXTERNAL_SYNC` 的 `LnvTimeline` 时返回 `true`（`DELAYED` / `PAUSED` / `FINISHED` 均不算活跃）；
   - `lnv_anim_driver_next_deadline_ns(driver, clock)` 同时纳入 `LnvAnim` 与非 `EXTERNAL_SYNC` 的 `LnvTimeline` 的延迟唤醒截止时刻，确保纯延迟 Storyboard 在 `ON_DEMAND` 模式下零空转休眠。

#### 6.4 稳态零堆分配契约

- `lnv_timeline_create` 时一次性预分配实例槽、目标绑定数组拷贝、每轨道状态数组（`prev_phase` + `prev_value`）以及**按解析后 `(target_id, prop_id)` 预计算好的同目标仲裁分组表与活跃位图**；
- 驱动器内部维护可复用的暂存缓冲（步进句柄列表、延迟销毁列表、256 槽最新标记环形/排序缓冲）；
- 稳态推进（`step_clock`、`sync_clock`、`seek`、循环回绕与合并、标记投递、状态切换与 `AUTO_DESTROY` 延迟回收）**严格 0 次堆分配**。

---

### 七、与 Audio / Media / UI 的协作示例（零模块耦合）

```c
/* Opus / Rhythm: drive an audio-synced Storyboard from LnvAudioPosition (caller-side glue) */
LnvAudioPosition pos;
if (lnv_audio_stream_position(stream, &pos) == LNV_OK) {
    if (pos.state == LNV_AUDIO_STREAM_PLAYING || pos.state == LNV_AUDIO_STREAM_DRAINING) {
        int64_t content_ns = lnv_audio_position_at(&pos, frame_t_present_ns);
        lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_CONTENT, content_ns, pos.generation);
        /* Or for an independent LNV_TIMELINE_EXTERNAL_SYNC storyboard:
         * lnv_timeline_sync_clock(driver, tl, content_ns, pos.generation); */
    }
}
```

- 暂停音频 → 调用方不再递增 `content_ns`（且不将 `CONTENT` 槽计入活跃）→ 窗口进入 `ON_DEMAND` 休眠，Storyboard 冻结在当前内容时刻；
- 拖动进度条 Seek → `pos.generation` 递增且 `content_ns` 跳变 → `ABSOLUTE_CLOCK` Storyboard 自动重算全部轨道、清除离场轨道、无历史标记误触发；
- 0.5×–2.0× 变速播放 → `content_ns` 按 `pos.playback_rate` 推进 → Storyboard 与标记自然同速。

---

## 兼容性

- **纯增量扩展 `include/lunivect/animation.h`**：不改动 `RFC-0010` 已有任何类型、宏、枚举值或函数签名，现有 `LnvAnim` 调用方源码与 ABI 100% 兼容。
- **模块依赖边不变**：`tools/checks/modules.json` 中 `Animation` 仍仅依赖 `Core`。
- **句柄表登记**：接受后在 `docs/architecture/07-memory-and-lifetime.md §1` 登记 `LNV_HANDLE_TAG_TIMELINE = 0x72u`，实施 `T4-ANIM-02` 时同步导出符号至 `shared.exports`。

---

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 将 Storyboard 建成可变对象并直接就地播放（无 Builder / 不可变资产分离） | 无法在多 UI 节点/多精灵间零拷贝共享同一动画模板，也不能安全地在后台线程解析演出脚本；违反 `07-memory-and-lifetime.md §2.3`“共享只读资源用不可变引用计数”的规则 |
| 轨道直接把 `LnvNode` / `uint64_t target_id` 写死在资产里 | 资产与单个 UI 节点绑定死，无法复用；拆分为资产内 `target_slot` + 实例期可选 `target_ids[]` 映射兼顾复用与零堆闭包 |
| 允许 `LNV_ANIM_SPRING` 作为 Storyboard 轨道 | 弹簧无确定有限时长，与 `SERIAL` 串联编排、反向/往返播放及任意位置无状态擦洗冲突；交互式弹簧继续走 `LnvAnim` 更清晰 |
| `Animation` 直接依赖 `Audio` 读取 `LnvAudioPosition` | 违反 `04-modules.md §1` 单向依赖与“Animation 不读时钟”架构铁律，导致纯 GUI/离线测试被迫链接 Audio |
| 对每个子轨道在驱动器里拆成独立 `LnvAnim` | 多层嵌套分组的局部速率、往返、串行偏移、协同 Seek 与跨分组统一时间序标记回调难以保持原子一致与双阶段无闪烁清理 |

---

## 测试计划（供 `T4-ANIM-02` 实施）

1. **嵌套编排、时间数学与末端 ±1 ns 边界**：3 层嵌套 `SERIAL` / `PARALLEL` 组合（含 `offset_ns`、`min_duration_ns`、`repeat_count`、`REVERSE`/`ALTERNATE`/`ALTERNATE_REVERSE`、分组局部非整倍 `speed` 如 `0.3×`/`0.5×`/`1.7×`/`2.0×`、`FILL_*`），与独立参考求值器及 `lnv_storyboard_sample_track` 比对误差 `< 1e-5`；专门覆盖每个分组/轨道活跃窗口末端 **±1 ns**（`start - 1`、`start`、`start + 1`、`end - 1`、`end`、`end + 1`）的边界钳位测试，验证正向/反向轮次末端不越界跳回。
2. **跨刷新率一致性**：同一 3 层 Storyboard 分别按 60 Hz、144 Hz、240 Hz 推进至同一时刻，所有轨道采样值差 `< 1e-5`，触发的标记序列完全一致（不漏不重）。
3. **1 000 次随机 Seek、`ABSOLUTE_CLOCK` 变速重锚与跨槽同目标仲裁**：构造带 20 条轨道与 50 个嵌套标记的 `LNV_ANIM_CLOCK_CONTENT` + `ABSOLUTE_CLOCK` Storyboard，随机执行 1 000 次前/后 Seek 与 `generation+1` 跳变，验证：
   - 每次跳变后所有活跃轨道值与 `lnv_storyboard_sample_track` 精确一致；
   - 离场 `FILL_NONE` 轨道收到一次 `INACTIVE` 清理；不同 `target_slot` 经 `target_ids[]` 映射到**同一解析后 `(target_id, prop_id)`** 的串行/重叠轨道无误清、无闪烁且按 `track_index` 后写胜出；
   - `ABSOLUTE_CLOCK` 中途调用 `lnv_timeline_set_speed` 无值跳变，且随后 `generation+1` 跳变按重锚后的 `start_time_ns'` 精确求值；
   - `SUPPRESS_MARKERS` 与 `generation` 跳变绝不误触发历史标记；恢复单调推进后后续标记精确触发。
4. **标记顺序、反向、跨周期合并与最新 256 截断**：验证平行分组跨步命中按 `(occurrence_time_ns, marker_index)` 严格有序；验证反向轮次标记在 $D - t_m$ 触发并带 `LNV_TIMELINE_MARKER_REVERSE`；验证高频循环单步跨越 100 轮时跳过中间完整周期、仅触发最后一轮标记并置 `LNV_TIMELINE_MARKER_COALESCED` + 精确 `dropped_count`；验证单步合并后仍超 256 条时保留**最新的 256 条**按升序投递，且在**第一条**上设置 `LNV_TIMELINE_MARKER_TRUNCATED` 与 `dropped_count`。
5. **稳态零堆分配**：预热后用 `LnvTrackingAllocator` 连续推进 **10 000 帧**（覆盖多轨道求值、跨槽同目标仲裁、循环合并、最新 256 标记截断、Seek 与 `AUTO_DESTROY` 句柄槽复用），断言推进期间 `alloc_count` 增量为 **0**，全部销毁后 `live_bytes == 0` 且 `lnv_context_live_objects == 0`。
6. **重入、`EXTERNAL_SYNC`、减少动画、帧调度与安全边界**：
   - 回调内 `cancel`/`seek`/`destroy`/`create` 无 UAF，且中止同时间线后续过时回调；回调内重入 `step_clock`/`sync_clock` 返回 `LNV_ERR_PRECONDITION`；
   - `LNV_TIMELINE_EXTERNAL_SYNC` 时间线不响应任何 `step_clock`、不计入 `is_active`/`next_deadline_ns`、仅接受 `lnv_timeline_sync_clock`；非 `EXTERNAL_SYNC` 时间线调 `sync_clock` 返回 `LNV_ERR_PRECONDITION`；
   - `reduced_motion = true` 时非 `ESSENTIAL` 有限时间线直达终态前按时间序触发全部剩余标记（受 `COALESCED`/最新 256 规则约束）再 `on_complete`；`ESSENTIAL` 正常推进；无限非必要时间线冻结在 `t = 0` 且 `is_active == false`；
   - `is_active` 与 `next_deadline_ns` 与 `DELAYED` / `PAUSED` / `EXTERNAL_SYNC` 行为一致；
   - 构建器硬上限（深度 > 16、分组 > 256、轨道 > 4096、标记 > 4096、名称 > 128 B、非末尾无限子节点在 `SERIAL`、无限分组重复/反向、0 时长无限重复、时长溢出）全部返回预期错误码；
   - 跨线程构建 + 属主线程播放 + 多线程并发 `retain`/`release`/`sample_track` 通过 TSan；
   - C17 / C++17 双编译（`cpp.headers`）与 `shared.exports` 通过。

---

## 审查定案记录（2026-12-10，Claude，待复审转 Accepted）

1. **OQ-1（单步跨越多轮循环的标记上限策略）**：采用 **B + A 组合，截断时保留最新 256 条**。单步跨过某重复分组 1 个完整周期以上时跳过中间完整周期、仅触发最后一轮标记并置 `LNV_TIMELINE_MARKER_COALESCED`；合并后仍超过 256 条时用固定 256 槽零分配缓冲保留时间上最新的 256 条按升序投递，在第一条事件上设置 `LNV_TIMELINE_MARKER_TRUNCATED`（及/或 `COALESCED`）与总 `dropped_count`。
2. **OQ-2（`reduced_motion` 下非 `ESSENTIAL` 有限时间线的标记策略）**：采用 **方案 B**。直达终态时剩余未触发标记按时间顺序全部触发（受 OQ-1 合并与最新 256 约束）后再 `on_complete`，确保无障碍设置只影响视觉而不改变依赖标记的业务逻辑。
3. **OQ-3（单时间线外部时钟接口 `lnv_timeline_sync_clock`）**：采用 **方案 A + 显式标志 `LNV_TIMELINE_EXTERNAL_SYNC`**。仅带该标志的时间线接受 `sync_clock` 且不参与任何 `step_clock` / `is_active` / `next_deadline_ns`，杜绝与 `step_clock(MANUAL)` 双重推进冲突。
4. **规范缺口补齐**：补齐窗口末端迭代下标钳位及 ±1 ns 边界测试、按解析后 `(target_id, prop_id)` 预计算同目标仲裁、`ABSOLUTE_CLOCK` 下 `lnv_timeline_set_speed` 重锚公式与后续 `generation` 跳变语义，以及 `LnvStoryboardBuilder`/`LnvStoryboard` 跨线程使用对线程安全 `LnvAllocator` 的前提声明。
