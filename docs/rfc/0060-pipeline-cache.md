# RFC-0060：把编好的管线存成文件

- 状态：Accepted（2027-01-01，架构师同意设计、不给开关；做完了，`gpu.h`、`src/app/pipelines.c`）
- 任务：`T7-AND-01`（来自任务 10 的审查：“第二次起还在 30 毫秒以上，就写一份草稿”）
- 模块：`Lunivect::Gpu`（两个函数、一个能力位），`Lunivect::App`（只在 Android 上存文件）
- 依赖：`RFC-0033` §6（以前拆出来时留下的六点，本文逐条照顾，见 §8）、`RFC-0001`、`docs/api/01-c-api-conventions.md`

## 1. 为什么

Vulkan 的管线要由驱动把着色器编成这块显卡的指令。Adreno 750（Android 16）上，**每次启动第一条管线要 70 到 76 毫秒**：装好以后连开四次都一样，重装再开四次也一样，所以驱动没有替我们存。这段时间窗口是空的。

别的地方不是这样：

| 系统 | 谁在存 | 要不要做 |
|---|---|---|
| Android，Vulkan | 没有人（上面量的） | **做** |
| Android，GLES 3 | 没有管线这种东西（Adreno 650 上一条也不建）；着色器程序第一次用到时编，要多久没有量过 | 不做 |
| iOS、macOS，Metal | 系统存着，重装也不丢：编 5 个着色器用 2 到 7 毫秒（`KI-2270`）。只有装好以后第一次慢，存文件救不了第一次；那个由编译时做成 `.metallib` 解决（`TD-014`） | 不做 |
| Windows，D3D11 | 默认的后端；没有存和取管线的接口 | 做不了 |
| Windows，D3D12 | 系统可以替程序存在磁盘上（`D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE`，“stores compiled shaders on disk to accelerate future runs”）。没有量过第一条管线在这里要多久 | 不做，先量 |
| Linux，Vulkan | 没有量过 | 函数能用，`App` 不存 |

所以接口给所有系统，**只有 Vulkan 实现，只有 Android 上的 `App` 自动用**。

## 2. 量到的

检查程序（Release），Adreno 750，Android 16，2027-01-01，做好以后量的。没有缓存和用上缓存各开 10 次，一次一次交替；缓存都是上一个进程写、这一个进程读；电池 23.8 到 24.1 度。中位数，括号里是最小和最大。

| | 没有缓存 | 用上缓存 |
|---|---:|---:|
| 第一条管线，也是第一帧用到的全部 | 76.0 ms（74.9 到 91.2） | 0.4 ms（0.4 到 0.5） |
| 第一帧显示出来，从 `main` 算起 | 209 ms（184 到 229） | 137 ms（124 到 146） |
| 存文件（退到后台时，有新管线才存） | 13 ms（8 到 31） | 不存 |
| 文件 | 42 846 字节 | 同一个 |

**第一帧早 72 毫秒**。决定做以前用一小段临时代码量过整轮自检（每页都走一遍，15 条管线）：

| | 没有缓存 | 用上缓存 |
|---|---:|---:|
| 前 8 条一共 | 179.9 ms | 2.4 ms |
| 其中最慢的，第一条以外 | 39.2 ms | 0.44 ms |
| 从文件读进来、交给驱动 | — | 0.10 ms（43 KB）、0.16 到 0.25 ms（122 KB） |
| 取出来一次 | — | 0.02 ms |

第一条以外的也要紧：它们在用的时候才建，39 毫秒在 120 Hz 的屏幕上是漏四帧。缓存里没有的管线还是要编，第一条照旧要付驱动加载编译器的时间。

`am start -W` 报的启动时间两边一样（154 到 181 ms、160 到 170 ms）：它量到系统画出窗口为止，不等我们的第一帧。

## 3. `Gpu` 的接口

```c
/* A device can give what its driver has made of the pipelines, and take it back at the next start. */
#define LNV_GPU_FEAT_PIPELINE_CACHE (1ULL << 16)

#define LNV_GPU_PIPELINE_CACHE_MAX (8u * 1024u * 1024u)

/**
 * What the driver has made of the pipelines of this device so far, to give to lnv_gpu_device_pipeline_cache_load at the next
 * start. Only this device with this driver can use it, and only the same version of Lunivect.
 * @param buf     can be NULL when `cap` is 0: then only `*out_len` is set.
 * @param out_len the bytes that are needed, also when `cap` is too small; at most LNV_GPU_PIPELINE_CACHE_MAX. It can grow
 *                between two calls while other pipelines are made.
 * @thread owner thread of the device
 * @ownership Copies into `buf`.
 * @return LNV_OK; LNV_ERR_LIMIT_EXCEEDED (`cap` is too small; nothing usable is in `buf`); LNV_ERR_UNSUPPORTED (no
 *         LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_gpu_device_pipeline_cache_save(LnvGpuDevice *device, void *buf, size_t cap, size_t *out_len);

/**
 * Give the device what lnv_gpu_device_pipeline_cache_save has written in an earlier run. Call it before the first pipeline.
 * Every failure leaves the device as it was: it makes its pipelines from the start, as without this call.
 * `data` is checked before the driver sees any of it: length, checksum, device and driver. That finds a damaged or an old
 * file. It does not find one that somebody has made on purpose: keep it where only the program can write.
 * @thread owner thread of the device
 * @ownership Copies `data`.
 * @return LNV_OK; LNV_ERR_INVALID_DATA (damaged, too long, or no such data); LNV_ERR_UNSUPPORTED (made by another device,
 *         driver or version of Lunivect, or no LNV_GPU_FEAT_PIPELINE_CACHE); LNV_ERR_PRECONDITION (the device has made a
 *         pipeline already); LNV_ERR_DEVICE_LOST; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_gpu_device_pipeline_cache_load(LnvGpuDevice *device, const void *data, size_t size);
```

没有结构、没有要释放的东西、没有回调。`imported` 的设备（程序自己给的 `VkDevice`）也能用，缓存是我们自己建的一个。

设备丢失以后重建时，后端把手里的数据取不出来，从空的开始；不重读文件。

## 4. 数据的样子

小端，前面 64 字节是我们的头，后面是驱动给的，一个字节不改：

| 偏移 | 长 | 内容 |
|---:|---:|---|
| 0 | 4 | `LNPC` |
| 4 | 4 | 格式版本，1 |
| 8 | 4 | 后端（`LnvGpuBackend`） |
| 12 | 4 | `vendorID` |
| 16 | 4 | `deviceID` |
| 20 | 4 | `driverVersion`，驱动给的原数 |
| 24 | 16 | `pipelineCacheUUID` |
| 40 | 4 | `LNV_VERSION` |
| 44 | 4 | 指针的长度，4 或 8：同一台设备上 32 位和 64 位的程序不能混用 |
| 48 | 8 | 后面数据的长度 |
| 56 | 4 | 后面数据的 CRC-32C |
| 60 | 4 | 前 60 字节的 CRC-32C |

读进来依次查，一条不对就停，驱动什么也看不到：

1. 长度在 `64 + 32` 和 8 MiB 之间；魔数；头的 CRC。
2. 格式版本（不一样返回 `LNV_ERR_UNSUPPORTED`）；后面的长度**正好**等于 `size - 64`（用溢出检查函数算）；数据的 CRC。
3. 后端、厂商、设备、驱动版本、UUID、指针长度、`LNV_VERSION` 和现在的一样。不一样返回 `LNV_ERR_UNSUPPORTED`，那是更新了系统或程序，不是坏了。
4. 驱动自己的头（Vulkan 的 32 字节：长度、`VK_PIPELINE_CACHE_HEADER_VERSION_ONE`、厂商、设备、UUID）再对一遍。

为什么要自己查：Vulkan 只管“不兼容就当空的”，**数据必须是以前 `vkGetPipelineCacheData` 给的**，写坏的文件交进去是未定义行为，不是一个错误码。

CRC 用 `core` 里已有的 `lnv_crc32c`。

超过 8 MiB：给 `vkGetPipelineCacheData` 的缓冲区就是上限，它返回 `VK_INCOMPLETE`，写出来的部分仍然能用（规范：“Any data written to pData is valid and can be provided as the pInitialData”）。

## 5. `App` 在 Android 上做的

只有后端是 Vulkan、有这个能力位时。文件是 `getCacheDir()` 下的 `lunivect/pipelines.bin`：别的程序读不到也写不了，空间不够时系统会删，删了等于没有。

**开始**（建好设备、第一条管线以前）：

1. `pipelines.trying` 在不在？在，说明上次用了缓存以后没有画出第一帧：把两个文件都删掉，这次不用。
2. 读 `pipelines.bin`，最多 8 MiB。没有就完了。
3. 写 `pipelines.trying`（空的；写不了就不用缓存，不然下次不知道出过事），再 `lnv_gpu_device_pipeline_cache_load`。返回错误就删掉两个文件，写一条 `INFO`，接着走。
4. 第一帧交出去以后删 `pipelines.trying`。

第 1 步是为了坏的缓存让驱动直接崩：最多崩一次，下次就不用它了。用户在第一帧以前自己划掉程序也会留下标记，代价只是多编一次。

**存**（`LNV_EVENT_WILL_ENTER_BACKGROUND`，在等显卡空下来以后、告诉系统“好了”以前）：Android 上程序不一定会走到 `lnv_app_destroy`，这里是最后一个靠得住的时候。

1. 从上次读或者存以后没有建过管线，就什么也不做。`App` 从 `lnv_gpu_device_pipeline_cache_save(device, NULL, 0, &len)` 看长度变了没有。
2. 取出来，`lnv_fs_write_all` 写（先写旁边再换名字，写到一半断电旧的还在）。

不开线程：存一次 8 到 31 毫秒（等它真的写到盘上），只在有新管线时，那时画面已经不在了。写到一半程序就没了会留下 `pipelines.bin.tmp.*`，下次存的时候删掉。

**没有开关**。程序不用知道有它；不想要的可以自己建设备。桌面和 iOS 的 `App` 里没有这段代码。

## 6. 不做什么

- 不预先建还没用到的管线（“预热”），那是另一件事。
- 不把缓存放进安装包：换一个驱动版本就不能用。
- 不做 `VK_EXT_graphics_pipeline_library`、`VK_KHR_pipeline_binary`。
- 不加密、不签名。能改这个文件的人已经能改程序自己的数据。
- Metal、D3D12 不做，原因在 §1。以后要做时接口不用变：D3D12 的 `CreatePipelineLibrary` 要求数据一直有效，所以 `load` 说的是“复制”；Metal 的 `MTLBinaryArchive` 只能从文件读，后端要先写到临时文件。

## 7. 怎么做，怎么测

1. `Gpu`：数据的头和检查写成和显卡无关的 C（`src/gpu/common/pipeline_cache.c`），桌面上测。
2. Vulkan 后端：`vkCreatePipelineCache`，三处建管线时用它。
3. `App`：Android 上的读和存。

用例：

- `gpu.common.pipeline_cache`、`gpu.common.pipeline_cache_of_vulkan`：每个字段改一个数、每个长度截短一个字节，都返回该返回的错误，驱动的函数一次也没有被叫（替身）。
- `fuzz_pipeline_cache`：任意字节，不崩、不越界。
- `gpu.vulkan.pipeline_cache`：存、换一个设备、放进去、画出来的像素和没有缓存时一样；软件 Vulkan 上也跑。
- `app.pipeline_cache.*`（文件系统用临时文件夹，设备用替身）：标记还在时删掉两个文件；没有新管线时不写；写失败不影响进后台；文件是 8 MiB 加一个字节时不读。
- 真机：§2 的表。

体积（Release，arm64）：机器码 4.1 KB（目标 4 KB：`App` 1.9、检查和两个函数 1.8、Vulkan 0.4），连同出错的说明和展开表 5.5 KB。Windows 的 `hello-ui.exe`、`hello-quad.exe` 各多 512 字节（Vulkan 后端的三个函数）；iOS 的程序里没有它。

## 8. `RFC-0033` §6 的六点

| 那里说的 | 这里 |
|---|---|
| Metal 的 `MTLBinaryArchive` 只能从 URL 读写 | 不做 Metal；接口不挡着以后做（§6） |
| D3D12 的数据要一直有效 | `load` 复制（§3） |
| Android 不会执行 `lnv_app_destroy` | 进后台时存（§5） |
| 坏缓存可能让驱动崩 | 标记文件（§5） |
| 用 CRC-32C，不用 SHA-256 | §4 |
| 接口照 `(void *buf, size_t cap, size_t *out_len)` | §3 |

## 出处

- Vulkan：[`VkPipelineCacheCreateInfo`](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineCacheCreateInfo.html)、[`vkGetPipelineCacheData`](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPipelineCacheData.html)
- D3D12：[`D3D12_SHADER_CACHE_SUPPORT_FLAGS`](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_shader_cache_support_flags)、[`CreatePipelineLibrary`](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device1-createpipelinelibrary)
- Android：[应用自己的文件夹](https://developer.android.com/training/data-storage/app-specific)（“Other apps cannot access files stored within internal storage”，“Android may delete these cache files to recover space”）
