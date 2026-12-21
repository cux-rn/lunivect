# 交接：T6-R3D-02 — 修复 KI-298（GPU 计算粒子与 CPU 路径同帧顺序语义及随机数统一）

- **日期**：2026-12-21
- **任务**：`T6-R3D-02`（`KI-298`，含 `#358` 审查 `issuecomment-7899668473` 修订）
- **分支**：`neon/T6-R3D-02-ki298-particle-step`
- **状态**：`in progress`（`d3d11`、`d3d12`、`vulkan`、`gles3` 已在本机/WSL 验证通过；`metal` 参考图来自 macOS CI run `50712525294`，待推送后 CI 复跑确认）

## 改动摘要

1. **按批次记录 `dt_after`（`src/render3d/r3d_internal.h`、`src/render3d/r3d_post_particles.c`）**
   - `LnvR3dParticleSystem_` 增加 `spawn_batches[LNV_R3D_PART_MAX_SPAWN_BATCHES]`（`8` 组 `{ count, dt_after }`）与 `spawn_batch_count`。
   - `r3d_part_record_spawn_gpu_` 在末组 `dt_after == 0` 时合并计数，否则新开一组；超过 8 组（同帧 `step()` 超过 7 次）时合并最早两组并取较大 `dt_after`。
   - `lnv_r3d_particles_step` 在 GPU 路径先给已有各组 `dt_after` 加上 `dt_sec`，再记录 `emit_rate` 新批次（`dt_after = 0`）。
   - `LnvR3dPartStepUbo_` 扩展 `pbatch_end[8]`、`pbatch_dt[8]` 与 `pstep2.y = spawn_batch_count`；`dispatch_pending_` 仅在 `pending_spawn > 0u` 时推进 `rng_state`。
2. **统一 CPU/GPU 随机数（`src/render3d/r3d_post_particles.c`）**
   - `r3d_part_spawn_cpu_` 改用与 `cs_particle_step` 完全相同的按槽位整数哈希 `r3d_hash_u32_(slot ^ (seed * 1664525u + 1013904223u))`，并由 `cpu_spawn_seeded` 保证每帧仅推进一次 `rng_state`（在 `lnv_r3d_particles_record_draws_` 中复位）。
3. **着色器与生成物（`src/render3d/shaders/r3d_post_part.hlsl`、`generated/r3d_post_part.h`）**
   - `cs_particle_step` 展开查找 `dist` 所属批次以选择 `dt_step`，老粒子继续积分 `pstep0.x`；使用锁定工具链 `dxc-1.9.2609` 与 `spirv-cross-vulkan-sdk-1.4.363.0` 重生成 `r3d_post_part.h`。
4. **RFC-0024 补充（`docs/rfc/0024-render3d-scene3d-and-viewport3d-api.md`）**
   - 写明 8 批上限、同帧超过 7 次 `step()` 时的近似行为、共享按槽位哈希 RNG，以及 `gravity != 0` 且同帧多次 `step()` 时合并单次半隐式欧拉积分与 CPU 分步积分的 `g·dt1·dt2` 量级差异（`gravity = -0.3`、`dt1 = 0.25`、`dt2 = 0.20` 实测 `max_diff = 59/255`）。
5. **回归测试（`tests/render3d/test_render3d.c`）**
   - 保留 `render3d.particles_same_frame_burst_step_parity`；
   - 新增：
     - `render3d.particles_step_then_burst_origin_parity`
     - `render3d.particles_emit_rate_three_frames_parity`
     - `render3d.particles_interleaved_burst_step_parity`（零重力以隔离各批次 `dt_after` 语义）
     - `render3d.particles_random_velocity_parity`（随机初速度且覆盖超过 8 批的合并路径）
6. **Golden 参考图与跨后端像素差**
   - `tests/golden/ref/d3d11/r3d_adv_bloom_fxaa_particles.png`：`fae15b06a55adcbf5dac9289e3357983f08dbe977e37aa43ecabf6645c9c852c`（复测 `0 px` / `max 0/255`）
   - `tests/golden/ref/d3d12/r3d_adv_bloom_fxaa_particles.png`：`fae15b06a55adcbf5dac9289e3357983f08dbe977e37aa43ecabf6645c9c852c`（复测 `0 px` / `max 0/255`）
   - `tests/golden/ref/vulkan/r3d_adv_bloom_fxaa_particles.png`：`4e7a8483a2fe5e7a06cdb0824f03d3e959505346dea8d1706a1409fc4c602a9d`（复测 `0 px` / `max 0/255`）
   - `tests/golden/ref/metal/r3d_adv_bloom_fxaa_particles.png`：`3d4b58d28117b2e7fa07d2e4ae8a97b189d627814511a26b59aedc4ff4315342`（来自 macOS CI run `50712525294`、job `156486027285` 的 `golden-macos-clang-debug` 制品，120223 B）
   - `tests/golden/ref/gles3/r3d_adv_bloom_fxaa_particles.png`：`52f0e1ea4c232ee013d822a3dfa6a34386414c664b17f09baecd623f4a77c821`（更新前与新输出相差 `1351 px`、最大 `95/255`）
   - **`gles3` 与 `vulkan` 对比**：`diff > 2/255 = 0 px`，`max_diff = 1/255`，`rgb_mae = 0.0001`。

## 验证结果（实测）

- `win-msvc-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.` **23/23 通过**，`golden.d3d11.r3d_adv_bloom_fxaa_particles` 与 `golden.d3d12.r3d_adv_bloom_fxaa_particles` 均 `0 px` / `max 0/255`。
- `win-clang-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.particles_` **6/6 通过**，`lnv_all_cpp_unity` 编译通过。
- WSL `Lunivect-CI` `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.` **23/23 通过**，`golden.vulkan.r3d_adv_bloom_fxaa_particles` `0 px` / `max 0/255`；`golden.gles3.r3d_adv_bloom_fxaa_particles` 新输出与 `vulkan` 相比 `diff > 2/255 = 0 px`、`max_diff = 1/255`、`rgb_mae = 0.0001`（已更新 `gles3` 参考图）。
- WSL `Lunivect-CI` `linux-clang-asan`（ASan + UBSan + LSan）：`render3d.particles_` **6/6 通过**，零报错零泄漏。

## 未测试范围

- **macOS Metal**：未在本机运行；`tests/golden/ref/metal/r3d_adv_bloom_fxaa_particles.png` 保持 run `50712525294` 制品，待推送本修订后由 CI 核对（若本次改动触发差异，下轮再按新制品刷新）。
