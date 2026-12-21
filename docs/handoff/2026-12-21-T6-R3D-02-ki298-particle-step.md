# 交接：T6-R3D-02 — 修复 KI-298（GPU 计算粒子同帧 `burst()+step()` 与 CPU 语义统一）

- **日期**：2026-12-21
- **任务**：`T6-R3D-02`（落实 `#353` 审查要求：`KI-298`）
- **分支**：`neon/T6-R3D-02-ki298-particle-step`
- **状态**：`in progress`（`d3d11`、`d3d12`、`vulkan`、`gles3` 已在本机/WSL 验证；`metal` 参考图已从本 PR macOS CI run `50712525294` 制品替换，待 macOS 复跑 CI 转绿）

## 改动摘要

1. **着色器修复（`src/render3d/shaders/r3d_post_part.hlsl`）**
   - `cs_particle_step`：把 `dt > 0.0` 积分逻辑移到 `if (spawn_count > 0u && dist < spawn_count) ... else ...` 之外，使同帧 `burst()` 后调用 `step(dt)` 的新生成粒子也在同一 dispatch 中积分 `dt` 秒，与 CPU 回退路径语义一致；`dt == 0.0` 时新粒子仍停留在原点、年龄为 `0`。
2. **着色器重生成（`src/render3d/shaders/generated/r3d_post_part.h`）**
   - 使用 `tools/shaderc/toolchain.json` 锁定的 `dxc-1.9.2609` 与 `spirv-cross-vulkan-sdk-1.4.363.0` 运行 `tools/shaderc/shaderc.py` 重生成，diff 确认仅 `cs_particle_step`（DXBC/DXIL/SPIR-V/MSL）发生变动。
3. **回归测试（`tests/render3d/test_render3d.c`）**
   - 新增 `render3d.particles_same_frame_burst_step_parity`：使用确定性参数（`initial_velocity_min == initial_velocity_max`、`lifetime_min == lifetime_max`、非零重力）对所有支持 `gpu_particles_compute` 的后端分别运行 `prefer_gpu_compute = true` 与 `false` 的同帧 `burst(8)+step(0.45f)`，断言两条路径均向右位移且逐像素差 `<= 2/255`。
4. **Golden 参考图刷新**
   - 更新 `tests/golden/ref/{d3d11,d3d12,vulkan}/r3d_adv_bloom_fxaa_particles.png`：修复前 `d3d11`/`d3d12` 各相差 `1981 px`（最大 `223/255`），`vulkan`（WSL `Lunivect-CI` lavapipe）相差 `1982 px`（最大 `223/255`），刷新后三者均 `0 px > 2/255`（最大 `0/255`）；`gles3` 保持不变并复测 `0 px > 2/255`。
   - `tests/golden/ref/metal/r3d_adv_bloom_fxaa_particles.png` 已从本 PR 的 macOS CI run `50712525294`（job `156486027285`，`golden-macos-clang-debug` 制品，修复前相差 `1984 px`，最大 `223/255`，SHA-256 `3d4b58d28117b2e7fa07d2e4ae8a97b189d627814511a26b59aedc4ff4315342`）替换。
5. **已知问题记录（`docs/known-issues/KI-298.md`）**
   - 状态更新为 `fixed`，同时如实备注 CPU 顺序 RNG 与 GPU 按槽位哈希 RNG 序列仍独立。

## 验证结果（实测）

- `win-msvc-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.` **19/19 通过**（含 `particles_same_frame_burst_step_parity`，D3D11/D3D12 均 `max_diff <= 2/255`）；`golden.d3d11.r3d_adv_bloom_fxaa_particles` `0 px`、`golden.d3d12.r3d_adv_bloom_fxaa_particles` `0 px`、`golden.d3d11.r3d_pbr_matrix` `0 px`；`lnv_all_cpp_unity` 编译通过。
- `win-clang-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`lnv_render3d_tests`、`lnv_golden_tests`、`lnv_all_cpp_unity` 零警告零错误；`render3d.particles_same_frame_burst_step_parity` 通过。
- WSL `Lunivect-CI` `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.` 全套通过；`golden.vulkan.r3d_adv_bloom_fxaa_particles` 更新后 `0 px > 2/255`（最大 `0/255`）；`golden.vulkan.r3d_pbr_matrix` `0 px > 2/255`（最大 `1/255`）；`golden.gles3.r3d_adv_bloom_fxaa_particles` `0 px > 2/255`（最大 `0/255`）。
- WSL `Lunivect-CI` `linux-clang-asan`（ASan + UBSan + LSan，`LD_PRELOAD=libvulkan_lvp.so`）：`render3d.particles_same_frame_burst_step_parity` 通过，零报错零泄漏。

## 未测试范围

- **macOS Metal**：未在本机编译/运行；`tests/golden/ref/metal/r3d_adv_bloom_fxaa_particles.png` 已由本 PR macOS CI run `50712525294` 制品替换，待本轮 CI 复跑确认。
