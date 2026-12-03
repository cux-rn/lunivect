# RFC-0001: GPU 设备丢失后恢复；D3D11 纹理导入

- 状态：Accepted（2026-12-03）
- 作者：Claude
- 审查者：负责人按 2026-12-01 的长期决定采纳架构师方案（DECISIONS.md）；非作者技术复核待 T0-REVIEW
- 关联任务 / ADR：T1-GPU-02；RHI §7、§9；07-memory-and-lifetime §4；05-context-and-embedding §4.2

## 动机

- RHI §7 和 07-memory §4 定下了设备丢失后的流程：停止提交 → 释放原生对象 → 重建设备 → 按描述重建资源。
- Phase 1 只实现了检测：设备进入丢失状态后不能再用，应用只能销毁全部对象、从头再来。这在驱动更新、TDR、远程桌面切换显卡时都会发生，产品定位（01-product-positioning）要求“设备丢失后自动恢复，不崩溃”。
- 嵌入模式（05-context §4.2）需要宿主通知丢失、换上新设备后再恢复。
- D3D11 还缺 Vulkan 已有的宿主纹理导入（`lnv_gpu_texture_import_vulkan`）。

## 详细设计

### 恢复后的保证

- **句柄不变**：缓冲、纹理、采样器、着色器、管线的句柄和交换链指针在恢复后继续有效，不需要重新创建。
- **对象按创建时的描述重建**：采样器、着色器、管线、交换链完全恢复。为此公共层保存着色器字节码的副本（管线也引用它，所以“建完管线就销毁着色器”的用法不受影响）。
- **缓冲和纹理的内容不保证**：恢复后内容未定义，由所有者重新上传。所有者通过 `lnv_gpu_device_generation` 发现恢复发生过。默认不保留 CPU 副本（07-memory §4：大纹理不留副本）。
- **导入的对象不能重建**：宿主纹理属于旧设备。恢复前必须先销毁它们，否则返回 `LNV_ERR_PRECONDITION`；嵌入宿主在新设备上重新导入。
- **帧编号继续递增**；丢失前已结束的帧都视为完成。

### 新增声明（`lunivect/gpu.h`）

```c
/** Times the device was recovered (starts at 0). Buffer and texture contents are undefined after
 *  a recovery: their owners re-upload when this changes. @thread any-thread (read only) */
LNV_API uint64_t lnv_gpu_device_generation(const LnvGpuDevice *device);

/** Put the device into the lost state on purpose, as a driver reset would, to test recovery code.
 *  @return LNV_OK, LNV_ERR_PRECONDITION (a frame is open), LNV_ERR_WRONG_THREAD. */
LNV_API LnvResult lnv_gpu_device_simulate_loss(LnvGpuDevice *device);

/** Recover a lost device that Lunivect created (lnv_gpu_device_create): release every native
 *  object, create a new device with the original description, recreate every live object.
 *  @return LNV_OK; LNV_ERR_PRECONDITION (not lost, a frame is open, imported textures still alive);
 *          LNV_ERR_UNSUPPORTED (an imported device: use lnv_gpu_device_lost and the backend's
 *          restore function); LNV_ERR_NOT_IMPLEMENTED (the backend cannot recover yet);
 *          LNV_ERR_DEVICE_LOST or LNV_ERR_UNSUPPORTED from the new device (try again later; the
 *          device stays lost and nothing is leaked). */
LNV_API LnvResult lnv_gpu_device_recover(LnvGpuDevice *device);

/** Embedded mode: the host reports that its device is lost. Lunivect releases every native object
 *  and its references to the host device at once, so the host can tear the old device down. */
LNV_API LnvResult lnv_gpu_device_lost(LnvGpuDevice *device);
```

### 新增声明（`lunivect/gpu_d3d11.h`）

```c
/** Embedded mode: after lnv_gpu_device_lost, adopt the host's new device and recreate every live
 *  object on it. Same rules as lnv_gpu_device_recover. */
LNV_API LnvResult lnv_gpu_device_restore_d3d11(LnvGpuDevice *device, const LnvGpuD3D11Import *import);

typedef struct LnvGpuD3D11TextureImport {
    uint32_t size;
    struct ID3D11Texture2D *texture;   /* borrowed; AddRef'd while imported */
    LnvGpuTextureUsage usage;          /* subset of what its bind flags allow */
    const char *debug_name;
} LnvGpuD3D11TextureImport;

/** Wrap a host texture (2D, one sample, a format Lunivect knows) as a Lunivect texture. */
LNV_API LnvResult lnv_gpu_texture_import_d3d11(LnvGpuDevice *device, const LnvGpuD3D11TextureImport *import,
                                               LnvGpuTexture *out_texture);
```

### 后端 SPI（`lunivect/backend/gpu.h`）

在 `LnvGpuBackendInterface` 末尾追加一组可选成员，都为 NULL 表示该后端不能恢复：

```c
/* Release the lost device itself; every object's native has been destroyed already. */
void (*device_release)(void *self);
/* Create a new device (import == NULL) or adopt the host's (`import`, the backend's import
 * struct). Frames <= `completed` count as completed on the new device. */
LnvResult (*device_recreate)(void *self, const void *import, uint64_t completed);
```

### 各后端

- **D3D11**：实现。新建设备沿用原描述的标志（调试层、WARP、低功耗）。
- **Vulkan**：Phase 2（RHI §9），`device_recreate` 为 NULL，`lnv_gpu_device_recover` 返回 `LNV_ERR_NOT_IMPLEMENTED`。
- **测试后端**：实现，用来验证公共层的重建逻辑。

## 兼容性

- 只增不改；公共函数都是新增的。
- `LnvGpuBackendInterface` 变大，树外后端要按新头文件重新编译（公共层已经要求 `size >= sizeof`）。GPU 模块是 Experimental，0.x 允许。

## 备选方案

1. **恢复时由所有者回调重建**（07-memory §4 提到的方式之一）：灵活，但 Phase 1 没有所有者（Render2D 在 Phase 2）。`generation` 计数器已能让所有者在下一帧发现并重新上传，回调可以以后再加。
2. **为每个缓冲和纹理保留 CPU 副本**：恢复后内容完整，但内存翻倍，且无法覆盖 GPU 写入（渲染目标、拷贝目标）。以后可以作为按资源选择的标志加入。
3. **恢复时让句柄失效**：实现最简单，但每个使用者都要处理“所有句柄突然失效”，违背“用户状态不丢失”的目标。

## 测试计划

- **公共层**（测试后端）：模拟丢失 → 操作返回 `LNV_ERR_DEVICE_LOST` → 恢复 → 句柄仍有效、每个对象按描述重建一次、调试名重新设置、`generation` 加一、帧编号继续、延迟销毁队列清空、导入纹理未销毁时拒绝恢复、新设备创建失败时设备保持丢失且不泄漏。
- **D3D11 独立设备**（WARP，CI）：渲染 → 模拟丢失 → 恢复 → 重新上传 → 像素正确；调试层零消息。
- **D3D11 嵌入、真实移除**（WARP，CI）：测试扮演宿主，用 D3D11On12 建在 D3D12 WARP 设备上，`ID3D12Device5::RemoveDevice` 真实移除设备 → Lunivect 报告丢失 → 宿主 `lnv_gpu_device_lost`、建新设备、`lnv_gpu_device_restore_d3d11` → 重新渲染并核对像素。
- **D3D11 纹理导入**：宿主纹理作为渲染目标和采样源的像素测试。

## 未决问题

- Vulkan 的恢复（Phase 2）。
- 是否提供“保留内容”的资源标志（备选 2），等 Render2D 的需求再定。
