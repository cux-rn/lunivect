# 07 · 内存、所有权与资源生命周期规范

> 状态：Phase 0 草案 · 2026-12-01 · 强制规范（所有模块必须遵守）

## 1. 两类对象

| 类别 | 表示 | 例子 | 理由 |
|---|---|---|---|
| **系统对象**（少、长寿、重） | 不透明指针 `LnvXxx *` | `LnvContext`、`LnvApp`、`LnvWindow`、`LnvGpuDevice`、`LnvUi`、`LnvRender2D`、`LnvAudioEngine` | 数量少，调用方必然显式管理 |
| **实体对象**（多、短寿、可被多处引用） | 生成式句柄 `typedef struct { uint64_t id; } LnvXxx;` | UI 节点 `LnvNode`、`LnvGpuBuffer`、`LnvGpuTexture`、`LnvImage`、`LnvFont`、`LnvSound`、`LnvSprite` | 失效句柄可检测（防 UAF），可安全序列化/比较，便于绑定语言 |

句柄编码：`[32 位 槽索引 | 24 位 代数 | 8 位 类型标签]`。每次 API 调用校验类型标签与代数，失败返回 `LNV_ERR_STALE_HANDLE`（Debug 额外记录创建/销毁调用栈）。零值 `{0}` 永远是无效句柄。

类型标签按模块分段，避免不同模块的句柄被误认（2026-12-02 起）：Core 0x01–0x1F（保留）、GPU 0x20–0x2F（`LNV_HANDLE_TAG_GPU_* = 0x21u..0x26u`，含 `LNV_HANDLE_TAG_GPU_COMPUTE_PIPELINE = 0x26u`，见 `gpu.h` / RFC-0022）、Render2D 0x30–0x37（`LNV_HANDLE_TAG_RENDER2D_*`，见 `render2d.h`）、UI 0x38–0x3F（`LNV_HANDLE_TAG_UI_*`，RFC-0011；2026-12-08 从原来的 0x30–0x3F 拆分）、Text 0x40–0x4F、Image 0x50–0x5F、Audio 0x60–0x67（`LNV_HANDLE_TAG_AUDIO_*`，RFC-0012；2026-12-09 从原来的 0x60–0x6F 拆分）、Media 0x68–0x6F（预留给 RFC-0013/0019）、Animation 0x70–0x7F（`LNV_HANDLE_TAG_ANIM = 0x71u` 见 RFC-0010，`LNV_HANDLE_TAG_TIMELINE = 0x72u` 见 RFC-0016）、Game2D 0x80–0x8F（`LNV_HANDLE_TAG_G2D_* = 0x81u..0x87u`，见 RFC-0020）、Render3D 0x90–0x9F（`LNV_HANDLE_TAG_R3D_* = 0x91u..0x95u`，见 RFC-0024）、Scene3D 0xA0–0xAF（`LNV_HANDLE_TAG_S3D_* = 0xA1u..0xA4u`，见 RFC-0024）、其余模块按需在本表登记。

## 2. 所有权规则

1. **谁创建谁销毁**：`lnv_x_create` ↔ `lnv_x_destroy` 成对出现；`destroy` 接受无效句柄/NULL 并静默返回（与 `free(NULL)` 一致）。
2. **父子所有权**：UI 节点属于其父节点；销毁父节点递归销毁子树；从树上分离（`lnv_node_detach`）后由调用方负责销毁或重新挂接。
3. **共享只读资源用引用计数**：`LnvImage`、`LnvFontFace`、`LnvGlyphAtlasPage` 等不可变资源可被多处使用，提供 `retain/release`；可变对象**不**使用引用计数。
4. **借用不转移所有权**：函数参数默认是借用；需要保存引用的函数在文档中写明"保存引用（retain）"或"复制"。
5. **字符串参数一律复制**，调用返回后调用方可立即释放。
6. **返回的指针**（如 `lnv_node_get_text`）有效期写入文档，通常为"直到下一次修改该对象或本帧结束"。
7. **回调中的 user 指针**由注册方保证在注销前有效；注销函数返回后保证不再回调（即使在其他线程，注销会等待正在执行的回调结束——实时音频回调例外，见音频文档）。

## 3. 生命周期状态机（实体对象）

```
           create
  (none) ─────────► Alive ──destroy──► PendingDestroy ──GPU/引用全部完成──► Freed (槽回收，代数+1)
                      │                     │
                      └── 句柄可用            └── 句柄立即失效（API 返回 STALE），底层资源延迟释放
```

用户视角：`destroy` 之后句柄立刻失效。实现视角：底层资源可能仍被 GPU 或渲染线程使用，进入延迟回收队列。

## 4. GPU 资源生命周期

- **帧编号**：设备维护单调递增的 `submit_frame` 与 `completed_frame`（通过 fence/timeline semaphore/`MTLCommandBuffer` 完成回调获得）。
- **延迟销毁**：`lnv_gpu_*_destroy` 把底层对象放入 `retire_queue[submit_frame]`；当 `completed_frame >= 该帧` 时真正释放。
- **多帧并行**：默认 2 帧在途（可配 1–3）。每帧的上传缓冲/常量环形缓冲按帧分区，只在该帧完成后复用。
- **上传**：小块数据走每帧线性"暂存环"；大纹理走独立暂存缓冲 + 拷贝命令，完成后归还。暂存环不够时换成放得下那一帧的，连续 30 次用不到四分之一再换回小的。
- **借用资源**（Embedded 导入）：标记 `LNV_GPU_RESOURCE_BORROWED`，延迟销毁只释放包装，不释放原生对象。
- **设备丢失**：每个 GPU 资源保留重建描述（`desc` + 初始数据来源：CPU 副本 / 可重新加载的 URI / 由所有者回调重建）。默认**不保留**大纹理 CPU 副本；改为在重建时回调所有者（Render2D 图集可从字形缓存重新光栅化，图片可从 URI 重新解码）。无法重建的资源被标记为失效，并向应用发送 `LNV_EVENT_GPU_RESOURCES_LOST` 事件。
  - **Phase 1 实现（RFC-0001）**：
    - GPU 层按描述重建对象本身，句柄不变。
    - 内容一律由所有者重建：所有者在 `lnv_gpu_device_generation` 变化后重新上传。没有回调，也没有 CPU 副本。
    - 无法重建的只有导入的宿主纹理：恢复前必须由宿主销毁，否则恢复返回 `LNV_ERR_PRECONDITION`。
    - 事件（`LNV_EVENT_GPU_*`）随 Platform/App 加入。

## 5. 分配策略

| 场景 | 策略 |
|---|---|
| 帧内临时（显示列表、布局临时数组、文本排版中间结果） | 每帧 Arena，帧末整体重置 |
| UI 节点 | `LnvPool` + `LnvSlotMap` |
| 解析器（Layout、图片头、字体表） | 每次解析一个 Arena，结束后整体释放；所有大小受上限约束 |
| 实时音频 | **禁止分配**；所有缓冲在设备启动/图重建时（非实时线程）预分配 |
| 长期资源 | 宿主分配器 |

稳态目标：交互稳定后（无新控件、无新文本），每帧堆分配次数为 0。测试 `alloc_steady_state` 用计数分配器验证。

## 6. 资源上限（默认值，可在 Context 创建时调整）

| 限制 | 默认 | 超限行为 |
|---|---|---|
| 单张图片解码像素数 | 16384 × 16384 且总像素 ≤ 2.7×10⁸ | `LNV_ERR_LIMIT_EXCEEDED` |
| 单张纹理边长 | 设备上限与 16384 取小 | 同上 |
| 布局文件大小 / 嵌套深度 / 节点数 | 8 MB / 256 / 200 000 | 解析失败，带诊断 |
| 布局主题块池上限（令牌 / 规则 / setter / 渐变色标 / 网格轨道） | 65 536 / 65 536 / 262 144 / 262 144 / 262 144 | `LNV_ERR_LIMIT_EXCEEDED` |
| 绑定表达式长度 / AST 节点数 / 求值步数 | 4 KB / 512 / 10 000 每次求值 | 求值失败，属性保持旧值并报告 |
| 字体文件大小 | 64 MB | 拒绝加载 |
| 字形图集总内存 | 64 MB（按 LRU 淘汰） | 淘汰最久未用页 |
| 单个资源包解压后大小 / 压缩比 | 1 GB / 1:100 | 拒绝（防解压炸弹） |

## 7. 并发与数据竞争

- 线程归属规则见 `08-threading.md`。
- 跨线程共享的只读对象必须在发布前完全构建，发布使用 release 语义原子操作，读取方使用 acquire。
- 引用计数使用原子操作；`release` 到 0 的对象在其所属线程的延迟队列中析构（避免在任意线程析构持有线程归属资源的对象）。
- CI 中 TSan（Linux/macOS）运行全部多线程测试。

## 8. 检测工具

| 工具 | 何时 | 覆盖 |
|---|---|---|
| 计数/泄漏检测分配器 | Debug 默认开启 | Context 销毁时报告未释放分配及标签 |
| 句柄校验 | 始终 | 失效句柄、类型错配 |
| ASan + UBSan | CI 每次提交 | 越界、UAF、整数溢出（`-fsanitize=integer` 的有符号溢出部分） |
| TSan | CI 每次提交（Linux） | 数据竞争 |
| D3D 调试层 / Vulkan 验证层 / Metal API Validation | CI GPU 测试 | 资源状态、同步 |
| Fuzzing（libFuzzer） | CI 冒烟 + 夜间长跑 | 所有不可信输入解析器 |

## 9. 不承诺的事

C 不提供内存安全保证，上述规则降低而不是消除风险。任何文档、宣传不得声称 Lunivect "内存安全"。
