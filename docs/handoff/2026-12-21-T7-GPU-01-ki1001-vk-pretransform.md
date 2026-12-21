# 交接：KI-1001 修复（Android Vulkan 横屏 `preTransform`）与关闭 KI-1000

- **日期**：2026-12-21
- **分支**：`neon/T7-GPU-01-ki1001-vk-pretransform`（基线 `origin/main` `a16cece20`）
- **依据**：`docs/known-issues/KI-1001.md`（将在 `#362` 合并后关闭）、`docs/known-issues/KI-1000.md`（本分支标记为 `fixed`）

## 改动范围

1. `src/gpu/vulkan/vulkan.c`：
   - 新增 `lnv_vk_choose_transform_and_extent_`（及测试钩子 `lnv_vk_choose_transform_and_extent_for_test_`，非 `LNV_API`，无 ABI 变更）：当 `sc.supportedTransforms` 包含 `VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR` 时优先选用 `IDENTITY`（由 SurfaceFlinger/HWC 硬件旋转，避免应用未预旋转导致的画面 90° 旋转/错位）；当 `currentTransform` 为 90°/270° 且 `currentExtent` 仍呈旋转后物理比例、同时逻辑宽高在 `[minImageExtent, maxImageExtent]` 内时交换宽高以匹配逻辑窗口。
   - `LnvVkSwapchain_` 记录 `pre_transform`、`surface_transform`、`surface_extent`，新增 `lnv_vk_handle_suboptimal_`：在刻意使用 `IDENTITY` 覆盖旋转表面时，`VK_SUBOPTIMAL_KHR`（Android 上每帧均可能返回）仅在底层 `currentTransform` 或 `currentExtent` 真正变化时才触发交换链重建，避免每帧 `vkDeviceWaitIdle` + 重建。
2. `tests/gpu/test_vulkan.c`：
   - 新增 `gpu.vulkan.pretransform_and_extent` 单测，覆盖桌面 `IDENTITY`、Android `ROTATE_90` 交换宽高、`min/max` 受限不越界、不支持 `IDENTITY` 回退 `currentTransform` 与 Wayland `UINT32_MAX` 夹紧。
3. `docs/known-issues/KI-1000.md`：状态更新为 `fixed（PR #364，已合并）`。

## 验证结果

- **Android 16 手机（API 36，Adreno 750，Vulkan）真机实测**（离线 Debug APK，已卸载并删除临时 APK，未改系统设置，截图与探针日志已核验，临时 `__android_log_print` 已移除）：
  - 横屏启动：`req=2274x1080 cur=2274x1080 min=1x1 max=4096x4096 curT=0x2 supT=0x1ff -> preT=0x1 ext=2274x1080`，**4,020 帧**稳定运行（每 60 帧约 0.50 s，约 120 FPS），交换链仅构建 **1 次**（零每帧重建）；截屏确认画面正向、无旋转、无斜向错位。
  - 点击应用内方向按钮切至竖屏（`ori=1`）：`req=1080x2400 cur=1080x2400 min=1x1 max=4096x4096 curT=0x1 supT=0x1ff -> preT=0x1 ext=1080x2400`，运行 360 帧（累计仅构建 **2 次**交换链）；截屏确认画面正向清晰。
- `win-msvc-debug` & `win-clang-debug`（LLVM 21.1.0）：`gpu.vulkan.pretransform_and_extent` **1/1 通过**、`lnv_all_cpp_unity` 编译通过。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`gpu.vulkan.pretransform_and_extent` **1/1 通过**、`lnv_all_cpp_unity` 编译通过。

## 备注

- `docs/known-issues/KI-1001.md` 由尚未合并的 PR #362 新增，避免并发冲突本分支不修改该文件，待 #362 合入后另行关闭。
- 未在 Mali / PowerVR GPU 或 Android 16 以外机型上验证。
