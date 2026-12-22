# 交接：T5-PERF-06（Linux 按节裁剪、macOS `-dead_strip` 与 Android NDK r30 评估）

- **日期**：2026-12-22
- **分支**：`neon/T5-PERF-06-gc-sections`（基于 `origin/main` `788e4b704`；本地提交，待 PR 名额）
- **状态**：`in progress`（本地 Linux 三配置实测完成，待开 PR 与 macOS/Linux/TSan CI 验证）

## 1. 改动范围

- `CMakeLists.txt`：新增 `option(LNV_DEAD_STRIP ... ON)`，在 `add_subdirectory(third_party)` 之前调用 `lnv_configure_section_gc()`，保证 **`src/**` 与全部 `third_party/**`**（SDL3、HarfBuzz、FreeType、SheenBidi、libunibreak、Wuffs、dav1d、opus、vorbis、ogg、miniaudio、speexdsp、kissfft、cgltf、volk、VMA、d3d12ma、agdk）统一继承按节编译参数。
- `cmake/LunivectCompilerOptions.cmake`：新增 `lnv_configure_section_gc()`（非 Debug 构建生效）：
  - Linux / ELF（非 Android）：编译加 `-ffunction-sections -fdata-sections`，链接加 `-Wl,--gc-sections`。
  - macOS / iOS（`APPLE`）：Mach-O 原生支持 subsections-via-symbols，链接加 `-Wl,-dead_strip`。
  - Android（NDK r30）：无需重复添加（已核对本地 `30.0.16248370` 的 `build/cmake/flags.cmake:29-30,88-89` 与 `android-legacy.toolchain.cmake:463-464,518-520`，Release / RelWithDebInfo / MinSizeRel 默认已启用 `-fdata-sections -ffunction-sections` 与 `-Wl,--gc-sections`）。
  - Windows（MSVC）：Release 默认已启用 `/Gy` + `/OPT:REF,ICF`。
- `docs/architecture/12-build-test-release.md` §1.1：登记 `LNV_DEAD_STRIP` 并新增“静态库消费者如何获得裁剪收益”说明（Linux / macOS / Android / Windows）。

## 2. 构造函数与自定义段核对结论

- **`src/**`**：检索 `__attribute__.*(constructor|destructor|section|used|retain)`、`#pragma (section|init_seg)`、`.init_array`/`.fini_array`、`__declspec(allocate)`，结果 **0 处命中**，无须额外 `KEEP` 或 `retain`。
- **`third_party/**`**：仅 SDL3 含标记 `used` 的 `.note.dlopen` 元数据（且当前 `SDL_DLOPEN_NOTES=OFF`）；无自定义构造函数/析构函数。

## 3. WSL Ubuntu 24.04 Linux Release 三配置实测（基于 `origin/main` `788e4b704`，未叠加 #403）

由 `.agy/3d0cb9b0/r60_perf06_measure.sh` 在 `Lunivect-CI` 实测（`strip --strip-unneeded`）：

| 配置 | 关闭（未 strip） | 开启（未 strip） | 差值（未 strip） | 关闭（strip 后） | 开启（strip 后） | 差值（strip 后） |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `minimal-window` | `4,084,552 B` | `3,690,752 B` | **`-393,800 B` (`-9.64%`)** | `3,539,200 B` | `3,284,544 B` | **`-254,656 B` (`-7.20%`)** |
| `typical-ui` | `9,008,904 B` | `8,150,896 B` | **`-858,008 B` (`-9.52%`)** | `8,126,736 B` | `7,458,416 B` | **`-668,320 B` (`-8.22%`)** |
| `full-features` | `12,041,512 B` | `11,044,760 B` | **`-996,752 B` (`-8.28%`)** | `11,023,792 B` | `10,232,592 B` | **`-791,200 B` (`-7.18%`)** |

## 4. 与 PR #404 `ld_map_size_breakdown.py` v2 交叉核对

- `on-min`：`raw=3,690,752 B`、`stripped=3,284,544 B`、`sec={text:2401594, rdata:572427, data:99996, bss:24745, other:199190}`、零对账误差。
- `on-full`：`raw=11,044,760 B`、`stripped=10,232,592 B`、`Built-in Shaders = 637,066 B`（`glsl:394678, spirv:240088, other:2300`）、`ModelImport = 132,382 B`、零对账误差。
- `LNV_DEAD_STRIP=ON` 生成的 `build.ninja` 核验：`ffunction-sections` 命中 `388` 处、`fdata-sections` 命中 `388` 处、`gc-sections` 命中 `3` 处；确认 `SDL3-static.dir/src/SDL.c.o` 与 `src/core/base.c.o` 均带 `-ffunction-sections -fdata-sections`，`LINK_FLAGS` 带 `-Wl,--gc-sections`。

## 5. 未测量与待验证项

- **macOS (`-Wl,-dead_strip`)**：未在 macOS 上测量（待 CI 验证与采样）。
- **Android (NDK r30)**：已核对工具链脚本默认启用；未在本机交叉重测体积差。
- **Linux `linux-clang-tsan`（`RelWithDebInfo`）**：待开 PR 后由 CI 验证与 `--gc-sections` 兼容性。
- **叠加 `#403`（`LNV_SDL3_DYNAMIC_API=OFF`）**：未在本次矩阵重复运行（Claude 此前在 `#403` 上实测最小窗口 strip 后 `2,991,440 B -> 2,537,344 B`）。
