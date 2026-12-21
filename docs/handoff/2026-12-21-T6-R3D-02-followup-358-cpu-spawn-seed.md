# 交接：#358 遗留跟进（粒子 `cpu_spawn_seeded` 复位时机与 GPU 派发对齐）

- **日期**：2026-12-21
- **分支**：`neon/T6-R3D-02-followup-358-cpu-spawn-seed`（基线 `origin/main` `a16cece20`）
- **依据**：PR #358 审查遗留项（第 033 轮通知）

## 改动范围

1. `src/render3d/r3d_post_particles.c`：
   - 将 `ps->cpu_spawn_seeded = false;` 从绘制循环移至 `lnv_r3d_particles_dispatch_pending_`（与 GPU 粒子计算派发及 `rng_state` 推进处同一位置），确保连续跳过绘制多帧后再绘制时，CPU 与 GPU 均在派发边界复位并按一致批次推进随机种子。
2. `tests/render3d/test_render3d.c`：
   - 新增 `render3d.particles_skip_draw_two_frames_parity`，验证连续两帧 `burst+step` 跳过绘制、第 3 帧绘制及第 4 帧继续 `burst+step+draw` 时 CPU/GPU 像素差均 `<= 2/255`。

## 验证结果

- `win-msvc-debug` & `win-clang-debug`（LLVM 21.1.0）：`render3d.particles_` **7/7 通过**（含 `render3d.particles_skip_draw_two_frames_parity`）、`lnv_all_cpp_unity` 编译通过。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`render3d.particles_` **7/7 通过**（含 `render3d.particles_skip_draw_two_frames_parity`）、`lnv_all_cpp_unity` 编译通过。
