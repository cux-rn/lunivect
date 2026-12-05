# RFC-0009: GPU 帧查询（`lnv_gpu_current_frame`、`lnv_gpu_completed_frame`）

- 状态：Accepted（2026-12-05），随本 RFC 一起实现
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；Claude 自己的 PR 豁免非作者审查（DECISIONS.md 2026-12-02、12-03）
- 关联任务 / ADR：T2-R2D-01（PR #50 审查，KI-040）；RFC-0001（设备丢失）；07-memory-and-lifetime §3（延迟销毁）

## 动机

GPU 层内部知道当前打开的是第几帧、GPU 完成到了第几帧，并据此延迟释放对象（07-memory §3）。但这两个数只通过 `lnv_gpu_begin_frame` 的输出参数交给调用方。

GPU 之上的模块自己也管理 GPU 会读的内存，需要同样的信息：
- Render2D 的图集：销毁的图片空出的位置；
- 以后 Text 的字形缓存、Game2D 的实例缓冲。

这些模块不调用 `begin_frame`（那是 App 或宿主的事），所以拿不到这两个数。

PR #50 只好根据 `lnv_gpu_frame_alloc` 返回的缓冲和偏移来推测"进入了新的一帧"。同一帧里上传环换块时，这个推测会多计一次，于是图集空间可能在 GPU 还在读的时候就被复用（KI-040）。

## 详细设计

```c
/**
 * Number of the open frame (between lnv_gpu_begin_frame and lnv_gpu_end_frame), or 0 outside frames.
 * A module that reuses memory the GPU reads (an atlas, a ring) records this frame with each use and
 * reuses the memory once lnv_gpu_completed_frame has reached it (RFC-0009).
 * @return The frame number, or 0 outside frames, for NULL, or off the owner thread.
 * @thread owner thread
 */
LNV_API uint64_t lnv_gpu_current_frame(const LnvGpuDevice *device);

/**
 * Highest frame known to have finished on the GPU: every frame <= it has completed. Polls the
 * backend (devices Lunivect created) or returns what the host reported with lnv_gpu_frame_completed
 * (imported devices); never waits. After a device loss, every ended frame counts as completed.
 * @return The frame number; 0 for NULL or off the owner thread (that is, "nothing known complete").
 * @thread owner thread
 */
LNV_API uint64_t lnv_gpu_completed_frame(LnvGpuDevice *device);
```

**用法**（Render2D 图集，KI-040 的修复）：
- 每次绘制图片时，记下 `last_used = lnv_gpu_current_frame(device)`；
- 销毁后，等 `lnv_gpu_completed_frame(device) >= last_used` 时才回收它的空间；
- `lnv_render2d_begin` 用 `lnv_gpu_current_frame(device) != 0` 判断是否有打开的帧，不再靠 `frame_alloc` 探针。

**语义**：
- 两个函数都只读状态，不分配，不改变帧状态。`completed_frame` 会轮询后端（与 `begin_frame` 内部用的是同一个函数），所以不是 `const`。
- **不在属主线程时返回 0**：`current_frame` 返回 0 表示"不在帧内"；`completed_frame` 返回 0 表示"没有任何帧确定完成"。这是保守的结果，误用只会推迟复用，不会出错。
- 设备丢失后，GPU 上不会再运行任何东西，所以返回最后结束的帧（与内部的延迟销毁一致）。恢复后继续按新设备计数。

## 兼容性

纯新增两个函数，不改变已有的声明和 ABI。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 给 `LnvGpuFrameInfo` 加字段，再加一个 `lnv_gpu_frame_info(device, &info)` | `LnvGpuFrameInfo` 没有 `size` 字段，加字段会改变 `begin_frame` 输出的布局；两个返回值的纯查询更简单 |
| 让 Render2D 的调用方每帧把 `LnvGpuFrameInfo` 传进来 | 把 GPU 的内部簿记推给所有调用方，嵌入的宿主也要多一步，容易漏 |
| 给 GPU 层加一个通用的"帧完成后回调" | 回调里能做什么、在哪个线程执行都要另外规定；查询加上调用方自己的延迟队列就够用 |

## 测试计划

`gpu.frames.frame_queries`（测试后端，确定性）：
- NULL 时两者都返回 0；帧外 `current_frame` 为 0，帧内为当前帧号；
- 后端报告完成：GPU 没做完时 `completed_frame` 不前进；在帧内也能看到新完成的帧；不等待；
- 宿主报告完成：GPU 做完但宿主没报告时不前进，报告后前进；
- 设备丢失后，返回最后结束的帧。

Render2D 的回归测试（一帧里多次 begin、上传量超过一块环形缓冲、销毁再重建图片）随 T2-R2D-01 PR 3 加入。
