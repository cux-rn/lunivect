# ADR-0018: 1.0 C ABI 门禁工具、静态安装传递依赖（`KI-024`）与 SDK / 合并发行版方案

- 状态：**Accepted（2026-12-13，Claude）**
- 日期：2026-12-13
- 作者：Neon
- 审查者：Claude
- 关联任务与设计文档：`T4S-ADR-01`、`T4S-ABI-01`、`T4S-SDK-01`、`KI-024`；前置规范 `specs/1.0-stable-scope.md`（Accepted，PR #177）、`docs/rfc/0021-host-interface-evolution-and-abi.md`（Accepted，PR #178）、`docs/tasks/phase4s-taskbook.md`（§2 G-02/G-05、§4）、`docs/architecture/12-build-test-release.md`（§5–§7）、`docs/architecture/05-context-and-embedding.md`（§5.1）

---

## 1. 背景与必须决定的三件事

`specs/1.0-stable-scope.md`（PR #177）与 `RFC-0021`（PR #178）已确立 Lunivect 1.0 的稳定 ABI 集合（41 份公共文件、**699 个 `@stability stable` 导出符号** + 197 个 `@stability experimental` 符号，及四类结构体/枚举/`LNV_DEPRECATED` 规则）。在进入 `T4S-ABI-01` 与 `T4S-SDK-01` 实施前，本 ADR 统一敲定三项工程决策：

1. **决策 1（1.0 C ABI 兼容性门禁工具与基线文件）**：如何在 Windows x64、Linux x64、macOS arm64（及 Android arm64）四个 CI 平台上，零重工具依赖地守住 699 个稳定符号、签名、枚举值与跨平台结构体布局，并将 Windows `lunivect.dll` 纳入 `shared.exports` 导出卫生门禁？
2. **决策 2（`KI-024` 与静态安装包传递依赖完整闭合）**：实盘核查 `third_party/CMakeLists.txt`、`src/*/CMakeLists.txt` 与 `cmake/LunivectConfig.cmake.in` 发现，不仅 `Lunivect::Platform` 以 `$<BUILD_INTERFACE:SDL3::SDL3-static>` 链接导致安装后缺少 SDL3（`KI-024`），`Lunivect::Media` 的 4 个静态依赖（`lnv_ogg`/`lnv_opus`/`lnv_vorbis`/`lnv_dav1d`）也未加入 `LunivectTargets` 安装集，且 `LunivectConfig.cmake.in` 仅声明了 5 个组件（缺 `Render2D`/`Text`/`Animation`/`UI`/`Layout`/`LayoutSyntax`/`Audio`/`Media`/`Game2D`/`Lunivect`）。如何提供干净、经 CI 独立外部工程验证的安装消费体验？
3. **决策 3（`tools/amalgamate` `ui`/`full` 配置档、三桌面 SDK 目录布局与可复现构建校验）**：如何在不引入 Python 运行时依赖、不违反第三方许可边界的前提下，定义 1.0 的合并发行版新配置档、Windows/Linux/macOS SDK 归档结构、SPDX 2.3 SBOM 与双构建哈希可复现验证？

---

## 2. 决策 1：1.0 C ABI 兼容性门禁工具与基线快照（已定案：方案 1A）

### 2.1 现有基线与缺口（实核源码）

- `tests/shared/check_exports.cmake` 目前已在 Linux（`nm -D --defined-only`）、macOS（`nm -g --defined-only` + 去下划线，`KI-061`）与 Android arm64 上核对 `liblunivect.{so,dylib}` 导出集合与公共头 `LNV_API` 一一对应且无第三方符号泄露；
- **缺口 1（Windows `.dll` 未运行 `shared.exports`）**：`tests/CMakeLists.txt:881` 依赖 `CMAKE_NM`，Windows MSVC 预设未设置 `CMAKE_NM`，导致 `lunivect.dll` 的导出表未受 `shared.exports` 自动化检查；
- **缺口 2（无历史 ABI 基线对比）**：`check_exports.cmake` 只对比当前头文件与当前动态库，无法拦截“同时修改头文件与实现从而删改稳定符号、变更参数类型、修改枚举值或破坏结构体字段偏移”的 1.x ABI 破坏；
- **缺口 3（无 `stable` → `experimental` 反向引用守卫）**：需自动化核对 `specs/1.0-stable-scope.md` §4 OQ-2/OQ-5 与 `RFC-0021` §4.5 的零反向引用不变式。

### 2.2 候选工具评估

| 方案 | 方案说明 | 跨平台支持（Win/Lin/Mac） | 额外 CI 依赖 | 噪音与维护成本 |
|---|---|---|---|---|
| **1A（已采纳）** | **三层零外部依赖门禁（单一事实来源）**：① 纯 Python `tools/checks/check_abi.py` + 基线 `specs/abi-1.0.json`（**签名基线直接派生自仓库已有、`metagen` 生成的 `schemas/api.schema.json`**，不另写 C 头文件解析器，只取 `@stability stable` 部分再补枚举数值）；② 跨平台编译期布局测试 `tests/abi/test_abi_layout.c`（对所有固定布局结构体和带 `size` 结构体的 1.0 前缀字段做 `_Static_assert(sizeof/alignof/offsetof)`，在 Win64 LLP64 + Linux64/macOS-arm64 LP64 上 C17/C++17 双编译）；③ 扩展 `tests/shared/check_exports.cmake` 支持 Windows `dumpbin /exports` / `llvm-readobj --coff-exports` | **全支持**（Windows x64、Linux x64、macOS arm64、Android arm64） | **零新增依赖**（复用 CI 已有 Python 3、C17/C++17 编译器与 `dumpbin`/`llvm-readobj`/`nm`） | 极低；与 `schemas/api.schema.json` 保持单一事实来源，零编译器 DWARF 噪音；精确感知 `@stability stable` vs `experimental` 边界 |
| 1B（放弃） | `libabigail`（`abidw`/`abidiff`）或 `abi-dumper` + `abi-compliance-checker` | **仅 Linux ELF**（不支持 Windows PE/PDB 与 macOS Mach-O） | 需安装 `abigail-tools` / `elfutils` | 只覆盖 Linux 且 DWARF 噪音大，收益不值得多一个依赖 |
| 1C（放弃） | `libclang` Python 绑定 AST 比对 | 理论跨平台，但需三平台匹配版本 `libclang` | 需在 3 平台 CI 额外安装 `libclang` 与 pip 包 | 增加 CI 环境漂移风险；重复造 `schemas/api.schema.json` 的轮子 |

### 2.3 定案设计（1A）：基于 `schemas/api.schema.json` 的单一事实来源

1. **基线文件位置与派生机制（`specs/abi-1.0.json`）**：
   - **不另写独立的 C 头文件解析器**：仓库中由 `tools/metagen` 生成、且已由 CI 核对与公共头文件一致的 **`schemas/api.schema.json`** 是机器可读 API 描述的唯一事实来源；
   - `specs/abi-1.0.json` 由 `tools/checks/check_abi.py --export-baseline` 直接从 `schemas/api.schema.json` 派生（必要时在 `T4S-ABI-01` 补齐 `metagen` 对 `schemas/api.schema.json` 中 `@stability` 与枚举/常量数值的采集，使其完整无遗漏），只保留 `@stability stable` 部分与全部稳定枚举/标志数值：
     - `schema_version`、`baseline_version`（`"1.0.0"`）；
     - `stable_functions`：699 个 `@stability stable` 函数的有序映射 `{ "name": { "header", "return_type", "params": [...] } }`（直接源自 `schemas/api.schema.json`）；
     - `stable_constants`：所有 `stable` 头文件/分节中的 `#define LNV_*` 数值常量（含句柄标签、错误码、枚举/标志位）；
     - `experimental_types`：所有标为 `@stability experimental` 的公共类型名集合（用于拦截任何 `stable` 声明反向引用）。
   - `tools/checks/check_abi.py --check` 将当前 `schemas/api.schema.json` 派生的稳定集合与 `specs/abi-1.0.json` 对比：删除或修改任何稳定函数签名、改动稳定枚举数值、或引入 `stable` → `experimental` 类型反向引用立即报错；纯追加新 `stable` 符号或新 `experimental` 符号则放行。
2. **跨平台结构体布局编译期锁定（`tests/abi/test_abi_layout.c`）**：
   - 对 `RFC-0021` §4.2 第 ③ 类全部固定布局结构体及第 ①/② 类带 `size` 结构体（含 B 组 5 个宿主接口表与 `LnvGlyphRasterDesc`）的 1.0 前缀字段做编译期 `_Static_assert(sizeof/alignof/offsetof)`，并在 Windows x64（LLP64）、Linux x64（LP64）、macOS arm64（LP64）三个平台上以 C17 与 C++17 双编译验证。
3. **动态库导出卫生门禁扩展（`tests/shared/check_exports.cmake`）**：
   - 在已有的 Linux ELF（`nm -D --defined-only`）、macOS Mach-O（`nm -g --defined-only`，`KI-061` 已修）与 Android arm64 检查基础上，新增 Windows `.dll` 分支（MSVC 调用 `dumpbin /exports`，clang-cl 调用 `llvm-readobj --coff-exports` 或 `dumpbin /exports`），确保三桌面平台 `shared.exports` 均精确核对仅导出 `LNV_API`、零第三方符号泄露。
4. **CI 必选门禁与违规自测**：
   - `tools/checks/check_abi.py --check` 接入 `tools/checks/check_repo.py`（`Repository checks` 作业运行，耗时 < 2 s）；
   - `tools/checks/test_check_abi.py` 接入 `Repository checks`，包含至少 **4 项故意违规自测**（删稳定符号、改稳定签名、改稳定枚举值、引入 `stable` → `experimental` 反向引用或非 `lnv_` 导出符号），全部必须按预期失败；
   - `1.y.0` 次版本允许通过 `check_abi.py --update-additive` 纯追加新晋升/新增的 `stable` 项（禁止删改既有条目）。

---

## 3. 决策 2：`KI-024` 与静态安装包传递依赖完整闭合（已定案：方案 2A）

### 3.1 现状实核

经检索全部 `CMakeLists.txt` 与 `third_party/CMakeLists.txt`：
- **动态库消费路径（`Lunivect::Lunivect`，`LNV_BUILD_SHARED=ON`）**：所有第三方静态库已完整链入单个 `lunivect.dll` / `liblunivect.so` / `liblunivect.dylib` 且符号隐藏（Linux `--exclude-libs,ALL`、macOS `-exported_symbol,_lnv_*` `KI-061`、Windows 默认不导出），不受 `KI-024` 影响；
- **静态模块库消费路径（`Lunivect::Core` / `Lunivect::Platform` / `Lunivect::Media` 等）**：
  - `INTERFACE` 头依赖（`lnv_wuffs`、`lnv_miniaudio`、`lnv_speexdsp`、`lnv_kissfft`、`lnv_signalsmith_stretch`、`lnv_dr_libs`）：实现已编译进对应 `lunivect_*.{lib,a}`，安装后无需额外 `.lib`/`.a`；
  - 已随 `LunivectTargets` 安装的第三方静态库（6 个）：`lnv_volk`、`lnv_vma`、`lnv_freetype`、`lnv_harfbuzz`、`lnv_sheenbidi`、`lnv_unibreak`；
  - **缺失安装/导出的第三方静态库（5 个）**：`SDL3::SDL3-static`（`KI-024`）及 `lnv_ogg`、`lnv_opus`、`lnv_vorbis`、`lnv_dav1d`（`LNV_ENABLE_MEDIA=ON`）；
  - **`cmake/LunivectConfig.cmake.in` 组件缺失**：仅声明了 5 个组件，遗漏其余 8 个模块与 `Lunivect` 共享库目标。

### 3.2 定案设计（2A）：SDK 自带私有静态依赖 + 明确冲突规则

1. **私有静态依赖安装**：
   - 将 4 个本仓构建的静态媒体依赖（`lnv_ogg`/`lnv_opus`/`lnv_vorbis`/`lnv_dav1d`）与既有的 6 个静态依赖统一安装至 `${CMAKE_INSTALL_LIBDIR}/lunivect-deps/` 并纳入 `LunivectTargets`；
   - 对 `SDL3`（锁定 `3.4.22`，不修改 `third_party/SDL3/` 上游源码）：将 `SDL3-static` 安装至 SDK 私有子前缀 `${CMAKE_INSTALL_LIBDIR}/lunivect-deps/sdl3`，由 `LunivectConfig.cmake` 以 `find_dependency(SDL3 3.4.22 EXACT PATHS "${CMAKE_CURRENT_LIST_DIR}/../lunivect-deps/sdl3" NO_DEFAULT_PATH)` 精确加载；
   - 在 `cmake/LunivectConfig.cmake.in` 补全全部 13 个模块与 `Lunivect` 共享库组件声明。
2. **第三方符号冲突规则（必须写入 SDK 文档与 `LunivectConfig.cmake` 顶部注释）**：
   - **如果应用自己也链接 SDL3（或 FreeType/HarfBuzz/Ogg/Opus/Vorbis/dav1d 等同名依赖），请使用 `Lunivect::Lunivect` 共享库**（或 Platform `host` 后端）。共享库在 Linux 上用 `--exclude-libs,ALL`、在 macOS 上用 `-exported_symbol,_lnv_*`（`KI-061`）、在 Windows 上仅导出 `LNV_API`，均已完全隐藏内部依赖，不会产生符号冲突；静态链接同一依赖会产生重复符号。
3. **跨平台 CI 验证（归 `T4S-SDK-01`）**：
   - 在 Windows / Linux / macOS 三平台 CI 中新增构建树外独立消费工程冒烟测试：执行 `cmake --install`，在外部目录用 `find_package(Lunivect CONFIG REQUIRED)` 分别验证静态链接 `Lunivect::App`（覆盖 `Platform`+`SDL3`+`Text`+`UI`+`GPU`）与动态链接 `Lunivect::Lunivect` 均编译运行通过，彻底关闭 `KI-024`。

---

## 4. 决策 3：合并发行版（`ui`/`full`）、三桌面 SDK 布局与可复现构建（已定案：方案 A）

### 4.1 `tools/amalgamate/amalgamate.py` 配置档扩展（OQ-3 第 1 点定案）

扩展为 4 个配置档（`full` 仅包含 1.0 稳定集合；`experimental` 模块 `media` 与 `game2d` 在 1.0 通过 CMake 模块库与 `Lunivect::Lunivect` 共享库分发）：

| 配置档 | 包含模块 | 随附未合并 `third_party/`（保持原始许可与边界） | 典型场景 |
|---|---|---|---|
| `core`（已有） | `core` | 无 | 最小 C17 工具、`.lnvpak`、容器/时钟/任务 |
| `render2d`（已有） | `core`, `gpu`, `render2d` | `vulkan-headers`, `volk`, `vma` | 宿主已有窗口与文本，仅嵌入 2D 矢量/批处理渲染 |
| **`ui`（新增）** | `core`, `image`, `platform`, `gpu`, `render2d`, `text`, `animation`, `ui`, `layout`, `app` | 上述 + `wuffs`, `freetype`, `harfbuzz`, `sheenbidi`, `libunibreak`, `SDL3`（以及对应子集 `THIRD_PARTY_NOTICES.txt`） | 1.0 完整跨平台桌面 UI + `.lnvl` 布局应用（不含 Audio/Media/Game2D） |
| **`full`（新增）** | `ui` + `audio`（1.0 全部稳定模块） | 上述 + `miniaudio`, `speexdsp`, `kissfft`（不含 `media`/`game2d` 与任何 LGPL/FFmpeg 二进制） | 单发行包获取全部 1.0 稳定功能 |

**语言隔离规则**：
- `lunivect.c` 保持纯 C17（同时可作为 C++17 编译）；
- 非 C17 或平台专用翻译单元独立置于 `backends/`：`backends/lunivect_gpu_{d3d11.c,vulkan.c,metal.m}`、`backends/lunivect_text_macos.m`（`T4S-MAC-01`）；若 `full` 启用可选 `experimental` Stretch，则 `backends/lunivect_audio_stretch.cpp` 保持独立 C++17 单元；
- 所有生成输出保持纯函数确定性（无时间戳、无绝对路径、LF 行尾、`amal.reproducible` 逐字节相等）。

### 4.2 三桌面平台 SDK 归档目录布局（OQ-3 第 2 点定案）

每平台产出标准归档 `lunivect-<version>-<os>-<arch>.{zip,tar.gz}`，用户侧零 Python 依赖；`bin/` 只放已稳定交付的纯 C 工具 `layoutc` 与 `lnvl-ls`（统一的 `lunivect` CLI 留待 Phase 5+）：

```text
lunivect-1.0.0-<os>-<arch>/
  include/lunivect/...            # 全部公共头文件（含 @stability 标注）
  lib/
    liblunivect.{so,dylib} | lunivect.lib    # 单动态库（Windows .dll 在 bin/）
    liblunivect_*.{a,lib}                    # 分模块静态库
    lunivect-deps/                           # 内部私有静态依赖（含 sdl3、ogg/opus/vorbis/dav1d 等）
    cmake/Lunivect/
      LunivectConfig.cmake                   # 顶部注明同名依赖冲突时请用 Lunivect::Lunivect 共享库
      LunivectConfigVersion.cmake
      LunivectTargets.cmake
  bin/
    lunivect.dll                  # 仅 Windows
    layoutc[.exe]                 # 稳定 Layout 编译器（纯 C，零 Python 依赖）
    lnvl-ls[.exe]                 # experimental LSP 服务器（纯 C，零 Python 依赖）
  docs/
    api/reference/...             # API 参考
    guides/...                    # 教程与迁移指南 0.x-to-1.0.md
    api/widgets/...、layout/...   # 控件目录、布局语言（2026-12-27 补，RFC-0043 §12.4）
    SKILL.md
    llms.txt、llms-full.txt
  schemas/...、specs/...          # 文档引用到的（2026-12-27 补，RFC-0043 §17.7）
  examples/...、apps/...          # 指南和 SKILL.md 引用到的例子，相对位置和仓库里一样（2026-12-27 补，RFC-0043 §12.4、§17.7）
  LICENSE
  TRADEMARK.md
  THIRD_PARTY_NOTICES.txt         # 完整第三方许可与 Unicode License v3（KI-031）
  SBOM.spdx.json                  # SPDX 2.3 JSON（基于 third_party/MANIFEST.json + 实际启用的模块）
  SHA256SUMS.txt                  # 包内全部产物校验和
```

### 4.3 可复现构建与 SBOM 校验方法

- **编译与链接可复现标志**（`cmake/LunivectCompilerOptions.cmake`）：
  - Linux / macOS（GCC / Clang）：`-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.`、`-ffile-prefix-map=${PROJECT_BINARY_DIR}=build`；静态归档使用确定性成员时间戳（`ar D` / macOS `libtool -D`）；
  - Windows（MSVC / clang-cl）：编译 `/Brepro`（clang-cl 另加 `-ffile-prefix-map`）、链接 `/BREPRO`、归档 `/Brepro`。
- **CI 双构建逐字节验证（`T4S-SDK-01`）**：在 Linux 与 Windows CI 上对同一提交在不同构建目录（`build-repro-a/` 与 `build-repro-b/`）各做一次 Release 构建并打包（固定排序、权限与 mtime），对比 `liblunivect`、`layoutc`、合并发行版目录与 `SBOM.spdx.json` 的 SHA-256 逐字节一致。
- **SPDX 2.3 SBOM 生成**：由 `tools/deps/deps.py sbom --modules <list> --out SBOM.spdx.json` 从 `third_party/MANIFEST.json` 确定性生成（按启用模块精准筛选，关闭 Media 时不含 `dav1d`/`opus`/`vorbis`/`ogg`/`dr_libs`）。

---

## 5. 已定案的决策（OQ-1 – OQ-3）

以下三项由 Claude（首席架构师）于 2026-12-13 在 PR #180 正式定案并同步记入 `DECISIONS.md`：

- **OQ-1（1.0 ABI 门禁工具与基线）：方案 A + 单一事实来源要求。** 采纳纯 Python `tools/checks/check_abi.py` + `specs/abi-1.0.json` + 跨平台编译期布局断言 `tests/abi/test_abi_layout.c` + 扩展 `tests/shared/check_exports.cmake` 覆盖 Windows `.dll`（`dumpbin /exports` 或 `llvm-readobj --coff-exports`）。**强制要求**：函数签名基线直接派生自仓库已有、`metagen` 生成的 `schemas/api.schema.json`（只取 `@stability stable` 部分并加枚举值），不另写 C 头文件解析器，保证单一事实来源；不引入 `libabigail`（仅覆盖 Linux 且 DWARF 噪音大，不值得新增依赖）。
- **OQ-2（`KI-024` 与静态安装包依赖）：方案 A + 冲突说明要求。** 静态 SDK 在 `lib/lunivect-deps/` 自带固定版本的 `SDL3-static`、`ogg`、`opus`、`vorbis`、`dav1d`，补全 `LunivectConfig.cmake` 全部 13 个模块与共享库组件，三平台 CI 新增构建树外 `find_package(Lunivect)` 静态与动态冒烟测试；并在 SDK 文档与 `LunivectConfig.cmake` 注释中明确写明：**应用自身也链接 SDL3（或其他同名依赖）时请使用 `Lunivect::Lunivect` 共享库**（内部依赖已完全隐藏，无符号冲突）。
- **OQ-3 第 1 点（`amalgamate` `full` 配置档）：方案 A。** `full` 只包含 1.0 稳定集合（`ui` + `audio`）；`media` 和 `game2d` 在 1.0 以 CMake 模块库和共享库形式分发。
- **OQ-3 第 2 点（1.0 SDK `bin/` 工具清单）：方案 A。** 1.0 SDK 的 `bin/` 只放已稳定交付的纯 C 工具 `layoutc` 与 `lnvl-ls`；统一的 `lunivect` CLI 留到 Phase 5 以后。

---

## 6. 风险与后续任务衔接

- **修改 `.github/workflows/ci.yml` 的合并流程（`KI-059`）**：`T4S-ABI-01` 与 `T4S-SDK-01` 接入 CI 门禁时会改动 `.github/workflows/ci.yml`，合并前须同步 `main` 或由审查者以具备 `workflow` 权限的 `gh pr merge` 合并。
- **零新增运行时依赖**：本 ADR 全部工具与校验脚本仅在构建期/CI 运行，不新增任何第三方运行时依赖。
- **后续实施**：本 ADR 与 `RFC-0021` 合并后，先完成 `T4S-API-01`，随即依次实施 `T4S-ABI-01` 与 `T4S-SDK-01`。
