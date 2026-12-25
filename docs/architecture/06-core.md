# 06 · Core 基础设施

> 状态：Phase 0 草案 · 2026-12-01
> 原则：不重复实现标准库已经做好的事；只在标准库缺失、不可移植或不满足实时/嵌入要求时自行提供。

## 1. 标准库 vs Lunivect 分工

| 能力 | 来源 | 理由 |
|---|---|---|
| 定长整数、`bool`、`size_t`、`alignof` | C17 标准 `<stdint.h> <stdbool.h> <stddef.h> <stdalign.h>` | — |
| `memcpy/memset/memmove/strlen` | 标准库 | 编译器内建优化 |
| 数学函数 `sinf/sqrtf/...` | `<math.h>` | — |
| 原子操作 | **Lunivect 封装**（`lunivect/core/atomic.h`）：GCC/Clang（含 clang-cl）用 `__atomic` 内建，MSVC 用 `Interlocked*` + `__iso_volatile_*`（与 MSVC STL 同法） | `<stdatomic.h>` 不能在 C++17 中使用（合并发行版要双编译），且 MSVC 的 C11 atomics 较新 |
| 线程、互斥、条件变量 | **Lunivect 封装**（Win32 SRWLOCK/CONDITION_VARIABLE、pthreads） | `<threads.h>` 在 MSVC 与 Apple 平台支持不完整/缺失 |
| 堆分配 | **`LnvAllocator`**（默认包装 `malloc`） | 宿主可注入；统计与泄漏检测 |
| 格式化输出 | `snprintf` 用于诊断；**日志用结构化字段**，热路径不格式化 | 实时线程不得调用 |
| 文件 IO | **Lunivect 封装**（UTF-8 路径 → Win32 宽字符 API） | `fopen` 在 Windows 不接受 UTF-8 路径（除非启用 UTF-8 代码页清单） |
| 字符串 | **`LnvStr`（UTF-8 视图）+ `LnvStrBuf`** | C 标准字符串无长度、无 UTF-8 语义 |
| 容器 | **自有最小集**（见 §3） | C 标准库无容器 |
| 时钟 | **自有**（QPC / `mach_continuous_time` / `clock_gettime(CLOCK_MONOTONIC)`） | `timespec_get` 不保证单调 |
| 排序 | `qsort` 可用于非热点；热点用自有内省排序 | `qsort` 无法内联比较函数 |

## 2. 基础类型与错误处理

```c
typedef int32_t LnvResult;          /* 0 = LNV_OK；负数为错误；正数保留给"成功但有附加信息" */
#define LNV_OK                     0
#define LNV_ERR_INVALID_ARGUMENT  -1
#define LNV_ERR_OUT_OF_MEMORY     -2
#define LNV_ERR_NOT_FOUND         -3
#define LNV_ERR_UNSUPPORTED       -4   /* 平台/设备不支持 */
#define LNV_ERR_NOT_IMPLEMENTED   -5   /* 尚未实现：必须同时登记在功能矩阵中 */
#define LNV_ERR_STALE_HANDLE      -6   /* 句柄已失效（对象已销毁） */
#define LNV_ERR_WRONG_THREAD      -7
#define LNV_ERR_PRECONDITION      -8
#define LNV_ERR_LIMIT_EXCEEDED    -9   /* 资源上限（尺寸、数量、深度） */
#define LNV_ERR_PARSE            -10
#define LNV_ERR_IO               -11
#define LNV_ERR_DEVICE_LOST      -12
#define LNV_ERR_TIMEOUT          -13
#define LNV_ERR_BUSY             -14
#define LNV_ERR_OVERFLOW         -15
#define LNV_ERR_ACCESS_DENIED    -16
#define LNV_ERR_ALREADY_EXISTS   -17
#define LNV_ERR_INVALID_DATA     -18
#define LNV_ERR_CANCELLED        -19
#define LNV_ERR_NO_SPACE         -20   /* 磁盘或配额满：用户自己能解决，所以不并入 LNV_ERR_IO */
/* 完整权威定义见 include/lunivect/core/base.h 的 LNV_RESULT_LIST */
/* 各模块错误码区段：Core -1..-99, GPU -100..-199, Text -200.. 等 */

LNV_API const char *lnv_result_name(LnvResult r);                  /* "LNV_ERR_STALE_HANDLE" */
LNV_API const char *lnv_context_last_error(const LnvContext *ctx); /* 本线程最后一次错误的详细说明 */
```

规则：

1. 所有可能失败的函数返回 `LnvResult`，产出通过 `out_` 参数返回；失败时 `out_` 参数被置为空/零值。
2. 不可能失败的函数（纯计算、getter）直接返回值。
3. 不使用 `errno`、`setjmp/longjmp` 作为错误机制。
4. 断言分三级：`LNV_ASSERT`（Debug 检查内部不变量）、`LNV_VERIFY_ARG`（公共 API 参数检查，**Release 中保留**，返回 `LNV_ERR_INVALID_ARGUMENT`）、`LNV_PANIC`（不可恢复，调用宿主可配置的 panic 回调后终止）。
5. OOM：所有分配失败都向上返回 `LNV_ERR_OUT_OF_MEMORY`，对象保持一致状态；**实时音频线程与帧内热路径不分配**，因此不存在"渲染一半 OOM"。

## 3. 内存与容器

| 组件 | 用途 | 约束 |
|---|---|---|
| `LnvAllocator` | `alloc(size, align, user)` / `realloc` / `free` + 调试标签 | 必须处理任意对齐（≥16 默认） |
| `LnvArena` | 帧内临时数据、解析器节点 | 线性分配，整体重置；支持标记/回滚；可链式扩容 |
| `LnvPool` | 固定大小对象（UI 节点、GPU 句柄槽） | 空闲链表；与句柄表配合 |
| `LnvSlotMap` | 生成式句柄（index + generation）→ 对象 | 失效句柄可检测，见 07 文档 |
| `LnvVec` | 动态数组（类型擦除 + 宏辅助） | 显式容量；增长因子 1.5 |
| `LnvHashMap` | 开放寻址（Robin Hood）哈希表 | 键为 u64 或字符串视图 |
| `LnvRing` | 单生产者单消费者无锁环形缓冲 | 音频与跨线程命令队列 |
| `LnvMpscQueue` | 多生产者单消费者队列 | UI 消息投递 |
| `LnvStrIntern` | 字符串驻留（属性名、样式类名） | 每 Context 一份 |

不提供：链表（用索引数组）、红黑树（需要时用排序数组 + 二分）、通用 `std::function` 式闭包（C 中用函数指针 + `void *user`）。

## 4. 字符串

- 内部一律 UTF-8；`LnvStr { const char *ptr; size_t len; }` 不要求 NUL 结尾。
- 公共 API 接受 `const char *`（NUL 结尾）与 `LnvStr` 两种形式（`_n` 后缀函数接受长度）。
- 无效 UTF-8 输入：在 API 边界检测，按 WHATWG 规则替换为 U+FFFD 或返回 `LNV_ERR_INVALID_ARGUMENT`（每个 API 明确选择）。
- 字素簇、断行等 Unicode 语义在 Text 模块，Core 只做编码层。

## 5. 数学

- `LnvVec2/3/4`、`LnvMat3`（2D 仿射）、`LnvMat4`、`LnvQuat`、`LnvRect`（x,y,w,h，float）、`LnvColor`（线性 float RGBA）与 `LnvColor8`（sRGB 8 位）。
- 约定：右手坐标；矩阵**列主序**存储，列向量（`v' = M * v`）；2D UI 坐标原点左上、y 向下、单位为**逻辑像素（DIP）**。GPU 后端负责 NDC 与纹理坐标的平台差异（见 RHI 文档 §6）。
- SIMD：标量实现为基准；SSE2/NEON 实现可选（`LNV_HAS_SSE2`、`LNV_HAS_NEON`），测试要求与标量结果在容差内一致。
  - **实现（T1-CORE-04，2026-12-03）**：`lnv_mat4_mul`、`lnv_mat4_transform` 有 SSE2 与 NEON 版本。两者分别是 x64 与 arm64 的基线指令集，所以编译时选择，不做运行时分派。
  - 标量版本保留在 `src/core/math_internal.h`，供测试在同一程序里比较。
  - 容差：四个乘积之和与双精度参考相差不超过 8ε·Σ|项|。SIMD 的乘加顺序与标量相同，但编译器可能把标量代码合并成 FMA（arm64 上的 clang 默认这样做），最后一位因此可能不同。
  - 其余函数（逆矩阵、四元数等）调用不频繁，保持标量。等基准显示需要时再加。

## 6. 日志与诊断

- 结构化日志：`{level, module, code, message, file, line, thread_id, timestamp_ns}`。
- 热路径日志写入每线程无锁环形缓冲，由非实时线程刷出；音频线程只能写入预分配的事件码，不能格式化字符串。
- 诊断计数器：`lnv_diag_counter_add(ctx, LNV_COUNTER_DRAW_CALLS, n)`，Inspect 模块与基准工具读取。
  **实现（2026-12-02，`lunivect/core/diag.h`）**：计数器按名称注册（`lnv_diag_counter_register(ctx, "gpu.draw_calls", kind, &id)`，同名返回同一 id），不用 Core 中的固定枚举，这样 Core 不需要知道其他模块有哪些计数器。各模块在初始化时注册一次，之后的 add/set 是一次 relaxed 原子操作（实时安全）。每个 Context 上限 128 个计数器。
- 实时线程事件环（`LnvLogRing`，`lunivect/core/log.h`）：每个实时线程一个 SPSC 环，事件定长（代码 + 3 个整数 + 时间戳），环满时计入溢出计数，下次刷出时报告。由非实时线程把事件格式化后写入日志接收器。
- 对象调试名：所有 GPU 资源与 UI 节点可设置调试名，传递给 D3D `SetPrivateData` / Vulkan `vkSetDebugUtilsObjectNameEXT` / Metal `label`。

### 日期

`lunivect/core/date.h`（`RFC-0041` §3）：公历 1–9999 年的日期和时间，加减日子和月份、星期、ISO 周数，ISO 8601 的读和写，按一种写法排成文字。全部是纯计算，只有 `lnv_date_time_now` 问系统；没有时区。一种语言怎样写日期是 `LnvDateStyle`，Core 里只有英文加 ISO 次序的那一份，系统的由 `lnv_platform_date_style` 给。

## 7. 文件系统与资源

- `LnvFileSystem` 接口：`open_read/read/file_size/close`，可选 `map/unmap`、`seek`；路径为 UTF-8、`/` 分隔。它只读一个已知名字的文件，没有文件信息和列目录：资源包和 `res://` 里有什么，打包时就知道。
- 磁盘上的文件信息和列目录是单独的函数，不经过 `LnvFileSystem`：`lnv_fs_stat`、`lnv_dir_open` 等。新建、改名、删除、复制和保存也在这里；保存（`lnv_fs_write_all`）先写临时文件再一步换上去，设置存储用的是同一份代码（`lunivect/core/files.h`，`RFC-0039` §4）。
- URL 的拆分、编解码、`file:` 与本地路径互转在 `lunivect/core/url.h`，文件类型在 `lunivect/core/mime.h`（`RFC-0039` §6、§7）。两者都只算，不联网、不碰磁盘。
- **路径转成系统的形式**只有一份代码：`src/core/os_path.c`。Windows 上放不进 260 个字符的路径加 `\\?\` 前缀，不靠清单和注册表。
- 资源 URI：`res://`（应用资源包或资源目录）、`file://`（原生路径，需显式授权）、`mem://`（内存注册）。
- **路径安全**：`res://` 下的路径规范化后不得逃逸根目录（拒绝 `..` 越界、绝对路径、Windows 盘符、设备名如 `CON`、NT 路径前缀 `\\?\`）。见安全文档。
- **资源名区分大小写**：在所有平台上都区分大小写（实现于 2026-12-02）。Windows 上目录文件系统打开文件后比对磁盘上的最终路径，大小写不同、8.3 短名、经根内链接解析的请求都按"找不到"处理。这样在 NTFS 上能打开、在 Linux/Android 上找不到的资源在开发机上就会暴露。macOS 尚未实现。
- **内存映射**：`LnvFileSystem` 的 `map/unmap` 为可选成员，原生与目录文件系统都已实现。`lnv_fs_view_open` 在支持时映射文件，否则读入堆内存。只对应用自己控制的文件使用映射：文件被其他进程截断时，访问映射会触发硬件异常。

## 8. 线程原语与任务调度

- `LnvThread`、`LnvMutex`、`LnvCondVar`、`LnvSemaphore`、`LnvOnce`、线程本地存储、线程命名、优先级提示（`LNV_THREAD_PRIORITY_AUDIO` 映射到 MMCSS "Pro Audio" / `THREAD_TIME_CONSTRAINT_POLICY` / `SCHED_FIFO`（若有权限）/ Android AAudio 自管理）。
- 任务调度：`LnvJobExecutor` 接口（`submit(fn, user, priority)`、`wait`）。默认实现：固定数量工作线程 + 每线程本地队列 + 窃取。宿主可完全替换。**UI/Render2D 帧路径不依赖任务系统也能工作**（单线程模式）。
- **实现（2026-12-02，`lunivect/core/job.h`）**：
  - 任务记录 `LnvJob` 放在调用方存储中，执行器经侵入式链接排队：提交不分配内存，也不会因队列满而失败；记录只需保持有效到任务函数开始。
  - 完成跟踪用 `LnvJobGroup` 计数，不使用逐任务句柄。等待方可通过执行器的 `help` 代跑排队任务，因此嵌套等待不会死锁。
  - 执行器是一张函数表 `{submit(jobs, count), help, concurrency}`。宿主接入自己的任务系统时，只需在其任务里调用 `lnv_job_run(job)`。
  - 内置两种执行器：工作线程池 `LnvJobPool`（数量默认 `min(物理核 − 1, 4)`）与内联执行器（在提交线程上同步执行）。
  - `LnvContext` 的选择顺序：宿主提供的执行器优先；其次在设置 `LNV_CONTEXT_JOB_THREADS` 时自建线程池；否则用内联执行器（嵌入模式默认不创建线程）。
  - 与上段设计的差异：线程池目前是"一把锁 + 按优先级的 FIFO"，没有每线程队列和窃取（TECH_DEBT TD-005），接口不受影响。

## 9. 时钟

- `lnv_time_now_ns()`：系统单调时钟（纳秒，int64）。
- `LnvClockMap`：两条时间轴之间的线性映射 `t_b = a + r·t_a`，支持带漂移修正的在线拟合与"限速修正"（slew），供音频/媒体/显示时钟使用。详见 `docs/multimedia/01-time-and-clocks.md`。

## 10. 版本信息

```c
#define LNV_VERSION_MAJOR 0
#define LNV_VERSION_MINOR 1
#define LNV_VERSION_PATCH 0
LNV_API uint32_t    lnv_version(void);          /* (major<<22)|(minor<<12)|patch，运行时值 */
LNV_API const char *lnv_build_info(void);       /* 编译器、配置、启用模块、后端、提交哈希 */
LNV_API const char *lnv_third_party_notices(void); /* 已链接第三方组件的许可声明（自动生成） */
```

应用启动时可比较 `LNV_VERSION_*`（编译期）与 `lnv_version()`（运行期），动态链接时检测不兼容。
