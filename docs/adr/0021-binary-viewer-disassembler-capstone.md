# ADR-0021: Binary Viewer 反汇编库依赖选型（Capstone 5.0.9）、架构裁剪与隔离边界

- 状态：**Accepted（2026-12-15，Claude，PR #266；OQ-1–OQ-3 均采用方案 A）**
- 日期：2026-12-15
- 提出：Neon
- 审查者：Claude（首席架构师）
- 2026-12-26：反汇编控件和二进制查看器不进 1.0（`docs/decisions/2026-12-26-software-features-out-of-1.0.md`），所以不引入 Capstone；真要做时这份选型仍然有效。
- 关联任务 / ADR / RFC：`T5-ADR-01`、`T5-EXT-02`、`T5-VAL-01`、`RFC-0023`（PR #221/#255，`DisassemblyView` 与 `LnvDisasmProvider`）、`ADR-0007`（无全局状态）、`ADR-0016`（线程局部分配器钩子范式）、`docs/validation/01-reference-apps.md` §4、`docs/architecture/04-modules.md`、`docs/architecture/14-dependencies.md`、`docs/tasks/phase5-7-taskbook.md`（§2 第 5 项、§4.1）

---

## 1. 背景与前提

按 `docs/validation/01-reference-apps.md` §4 与 `docs/tasks/phase5-7-taskbook.md` §4.1（`T5-VAL-01`），Phase 5 官方验证应用 `apps/binary-viewer` 需要通过 `DisassemblyView`（`RFC-0023` §3.3）展示 **x86-64 与 ARM64（AArch64）** 机器码反汇编，支持语法高亮、控制流跳转目标提取（`LNV_DISASM_FLAG_BRANCH` / `CALL` / `HAS_BRANCH_TARGET`）与交叉引用导航。

`RFC-0023` §1.2 与 §3.3 已将 `DisassemblyView` 控件本身通过只读回调接口 `LnvDisasmProvider` 与具体反汇编引擎彻底解耦。按 `AGENTS.md` §2 第 7 条与 `docs/architecture/14-dependencies.md` §2 第 1 条，在 `T5-EXT-02` / `T5-VAL-01` 引入第三方反汇编库之前，本 ADR 完成选型、许可证与来源核验、架构裁剪、分配器与符号隔离、不可信输入硬上限及 fuzz 方案定案。

---

## 2. 决策 1：选定 Capstone `5.0.9`（稳定版，BSD-3-Clause AND NCSA）

### 2.1 候选对比

| 候选库 | 语言 / 集成方式 | 许可证（SPDX） | 目标架构覆盖 | 传递依赖 | 裁剪后体积量级（估算） | 结论 |
|---|---|---|---|---|---|---|
| **Capstone `5.0.9`**（稳定版，2026-05-28 发布） | 纯 C（CMake 静态库） | **`BSD-3-Clause AND NCSA`**（`LICENSE.TXT` + `LICENSE_LLVM.TXT`） | **x86/x86-64 + ARM64**（及可选其他 15 种） | **0** | 仅编入 x86 + ARM64 估计 ~1.0–1.5 MiB（待入库实测） | **采纳** |
| Capstone `6.0.0-Alpha11` | 纯 C | `BSD-3-Clause AND NCSA` | x86/ARM64 等 | 0 | 同上 | 否决（Alpha 预发布版，表结构与 API 尚未稳定） |
| **Zydis `v4.1.1`**（2025-02-16 发布） | 纯 C | `MIT` | **仅 x86 / x86-64（无 ARM64）** | Zycore（自带） | ~300–500 KiB | 否决（缺少 ARM64，需维护两套反汇编引擎与适配器） |
| **LLVM MC**（`libLLVM*`） | C++17 | `Apache-2.0 WITH LLVM-exception` | 全架构 | 庞大 LLVM 基础库 | 10+ MiB | 否决（严重违背 `14-dependencies.md` 轻量化与构建时间约束） |
| 全自研 x86-64 + ARM64 反汇编器 | C17 | MIT | x86-64 + ARM64 | 0 | ~300–600 KiB | 否决（x86-64 REX/VEX/EVEX 与 AArch64 指令表工程量巨大，非框架核心竞争力） |

### 2.2 `docs/architecture/14-dependencies.md` 全部 12 列核验（核验日期：2026-12-15）

| 依赖 | 核验版本（日期） | 许可证（SPDX） | 用途 / 模块 | 必须？ | 平台 | 再分发义务 | 静态链接 | 体积量级 | 主要安全风险 | 替代方案 | 未来自研？ |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **Capstone**（`capstone-engine/capstone`） | **`5.0.9`**（2026-05-28 发布，附注标签 `5.0.9` `841cee33c3c630cf7d321a64f47aefe7b0b8da99` → 提交 `022575848782a4801fd150fdbc927effcbca0864`） | **`BSD-3-Clause AND NCSA`**（根目录 `LICENSE.TXT` 为 COSEINC BSD-3-Clause；`LICENSE_LLVM.TXT` 为 University of Illinois/NCSA 许可，均与 MIT 兼容） | x86/x86-64 与 ARM64 机器码反汇编 / 严格隔离的可选适配器目标 `Lunivect::Ext::DisasmCapstone`（见 §3） | **否**（默认 `OFF`，仅 `LNV_ENABLE_DISASM_CAPSTONE=ON` 或构建 `apps/binary-viewer` 时编入） | 全部桌面与移动（Win / Linux / macOS / Android / iOS） | 同时保留 `LICENSE.TXT`（BSD-3-Clause）与 `LICENSE_LLVM.TXT`（NCSA）声明（接入 `MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt`） | ✓（静态编译进隔离适配器目标，隐藏符号零导出，`liblunivect` 绝不包含任何 `cs_*` 符号） | 仅 x86 + ARM64 估计 ~1.0–1.5 MiB（x64 Release，入库时实测替换） | 不可信二进制字节流解码越界/OOB（强制 `cs_disasm_iter` 有界窗口 + 硬上限 + `fuzz_disasm_capstone`） | Zydis（仅 x86）+ 独立 ARM64 解码器 | 否 |

官方出处（2026-12-15 经 GitHub API 实测核验）：
- 仓库与发行：<https://github.com/capstone-engine/capstone>、<https://github.com/capstone-engine/capstone/releases/tag/5.0.9>；
- 锁定提交：`022575848782a4801fd150fdbc927effcbca0864`（标签对象 `841cee33c3c630cf7d321a64f47aefe7b0b8da99`）；
- 许可证全文：<https://github.com/capstone-engine/capstone/blob/5.0.9/LICENSE.TXT>（BSD-3-Clause）与 <https://github.com/capstone-engine/capstone/blob/5.0.9/LICENSE_LLVM.TXT>（NCSA）。

*(注：本 PR 不修改 `docs/architecture/14-dependencies.md` 以避免与待合 PR 冲突；该行将在实际入库 Capstone 源码的 `T5-EXT-02` PR 中随 `third_party/MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt` 一并登记并补录实测体积。)*

---

## 3. 决策 2：严格隔离、零核心侵入与 CMake 架构裁剪

1. **绝不进入核心或通用扩展库**：
   - `Lunivect::Core`、`Lunivect::UI` 与 `Lunivect::Ext`（含 `DisassemblyView` 控件本身）**严禁**包含或链接 Capstone；
   - Capstone 仅链接到独立可选适配器目标 **`Lunivect::Ext::DisasmCapstone`**（或仅限 `apps/binary-viewer` 私有目标，见 §6 **OQ-1**），受 CMake 选项 `LNV_ENABLE_DISASM_CAPSTONE` 控制且**默认 `OFF`**（仅当显式开启或构建 `apps/binary-viewer` 时启用）；
   - 关闭 `LNV_ENABLE_DISASM_CAPSTONE=OFF` 时配置零链接正反证守卫；任何共享库构建均由 `shared.exports` 守卫保证 **0 个 `cs_*` 符号泄露**（GCC/Clang `-fvisibility=hidden`，MSVC 不导符号）。
2. **严格架构与构建裁剪（基于 Capstone 5.0.9 `CMakeLists.txt` 实核选项）**：
   - `CAPSTONE_ARCHITECTURE_DEFAULT=OFF`（关闭全部默认 17 种架构）；
   - `CAPSTONE_X86_SUPPORT=ON`、`CAPSTONE_ARM64_SUPPORT=ON`（仅编译 x86/x86-64 与 ARM64 两种架构，其余 15 种架构源码不参与编译）；
   - `CAPSTONE_BUILD_SHARED=OFF`、`CAPSTONE_BUILD_TESTS=OFF`、`CAPSTONE_BUILD_CSTOOL=OFF`、`CAPSTONE_BUILD_CSTEST=OFF`、`CAPSTONE_INSTALL=OFF`、`CAPSTONE_DEBUG=OFF`；
   - `CAPSTONE_BUILD_DIET=OFF`（必须关闭 Diet 模式，否则操作数字符串与 `cs_detail` 分支/寄存器组元数据会被裁掉，无法支持 `DisassemblyView` 语法高亮与 `branch_target` 交叉引用提取）；
   - `CAPSTONE_USE_DEFAULT_ALLOC=OFF`（禁用默认 libc `malloc`/`free`，强制走 §4 的托管分配器钩子，杜绝绕过 `LnvAllocator`）。

---

## 4. 决策 3：分配器托管与无全局状态合规（实核 `cs.c` 行为）

实核 Capstone 5.0.9 `cs.c` 源码发现：`cs_option(0, CS_OPT_MEM, &opt_mem)` 会写入 5 个**进程级静态函数指针**（`cs_mem_malloc` / `cs_mem_calloc` / `cs_mem_realloc` / `cs_mem_free` / `cs_vsnprintf`），既无 `user` 上下文指针，也不在 `cs_mem_free(ptr)` 回传分配字节数。

为同时满足 `ADR-0007`（多 `LnvContext` 互不干扰）与 `07-memory-and-lifetime.md`（`LnvAllocator` 精确配对与稳态零分配），采用以下双层机制（对齐 `ADR-0016` SpeexDSP 范式）：

1. **进程一次性静态挂钩 + 线程局部当前分配器 + 大小/分配器前缀头**：
   - 编译 Capstone 时固定 `CAPSTONE_USE_DEFAULT_ALLOC=OFF`，避免任何路径静默退回 libc `malloc`；
   - 在适配器内部通过一次性初始化（`LnvOnce`）注册只读不变的静态桥接回调组 `cs_opt_mem`（注册后永不再改写全局变量，无并发写竞争）；
   - 每次调用可能触发分配的 Capstone 入口（仅限会话打开 `cs_open`、`cs_option`、`cs_malloc` 与关闭 `cs_free`、`cs_close`）前，将当前会话所属 `LnvContext` 的 `const LnvAllocator *` 压入线程局部栈槽（使用 `include/lunivect/config.h` 定义的 `LNV_THREAD_LOCAL`）并在出口恢复；**桥接回调在当前线程未压入分配器（例如误调了未包装的 Capstone 入口）时必须返回 `NULL`，调试构建下断言，绝不退回 libc `malloc`**；
   - 分配块前置 **32 字节（16 字节对齐）头部**，记录 `{ const LnvAllocator *alloc; size_t user_size; uint64_t magic; }`；释放与 `realloc` 时从块头取出原 `alloc` 与原大小，保证即使对象跨线程释放也永远归还给原 `LnvAllocator` 且字节数精确匹配，满足 `LnvTrackingAllocator` 零泄漏断言；
2. **稳态零分配迭代解码（`cs_disasm_iter`）**：
   - 禁止调用会一次性为整段代码堆分配指令数组的 `cs_disasm()`；
   - 会话创建时仅通过 `cs_malloc(handle)` 预分配 **1 个 `cs_insn`**（开启 `CS_OPT_DETAIL = CS_OPT_ON` 以提取 `branch_target` 立即数与 `CS_GRP_JUMP`/`CS_GRP_CALL`），此后滚动视口与分页反汇编全程复用该单槽调用 `cs_disasm_iter(handle, &code, &size, &addr, insn)`，稳态反汇编 **0 次堆分配**。

---

## 5. 决策 4：不可信二进制输入安全硬上限与 Fuzz 方案

可执行文件与原始机器码属于不可信外部输入（`AGENTS.md` §4）：

1. **硬上限**：
   - 单次窗口/页解码输入字节上限 **`64 KiB`**（默认按可视行窗口解码 `4 KiB`–`16 KiB`），单次调用最多输出 **`4,096` 条指令**；
   - 单条指令原始字节长度硬夹取 `<= 16 B`（严格对齐 `LnvDisasmLine::raw_bytes[16]`；若异常指令超过 16 B 则截断拷贝并记 `raw_len = 16`，绝不栈溢出）；
   - `mnemonic` / `operands` 格式化输出写入适配器预分配有界临时缓冲（单行上限 `512 B`，超长安全截断并保证 NUL 结尾与有效 UTF-8）；
   - 遇到非法指令字节时启用受控步进回退（x86 跳过 1 字节输出 `.byte 0xXX`，ARM64 按 4 字节对齐跳过输出 `.word 0xXXXXXXXX`），确保任意畸形字节流总能严格前进且单调终止，绝不死循环。
2. **Fuzz 门禁目标（`tests/fuzz/fuzz_disasm_capstone.c`）**：
   - 在 `T5-EXT-02` 入库 Capstone 并实现适配器时同步交付 `fuzz_disasm_capstone.c` 与非空语料目录 `tests/fuzz/corpus/disasm_capstone/`（含合法 x86-64 / ARM64 指令序列、前缀泛滥 15 字节指令、非法/截断字节序列、大地址回绕 `UINT64_MAX - 3`）；
   - 首字节选择架构模式（x86-32 / x86-64 Intel / x86-64 AT&T / ARM64），其余字节经 `LnvDisasmProvider` 窗口接口在 ASan + UBSan 下解码，每轮断言 `LnvTrackingAllocator` `live_bytes == 0` 且指令数/字节推进单调有界；
   - 纳入 `check_repo.py` fuzz 守卫、`.github/workflows/ci.yml` 60 s 冒烟与 `fuzz-extended.yml`（随 `TR-SEC-01` 达成 G-07 饱和）。

---

## 6. 架构决策定案（已定案，Claude，2026-12-15，PR #266）

1. **OQ-1（已定案，Claude，2026-12-15：采用方案 A）**：
   - 提供独立可选 CMake 目标 **`Lunivect::Ext::DisasmCapstone`**（`src/ext/disasm_capstone/`、`include/lunivect/ext/disasm_capstone.h`，`modules.json` 键 `ext_disasm_capstone` 依赖 `ext`，受 `LNV_ENABLE_DISASM_CAPSTONE` 控制且**默认 `OFF`**，构建 `apps/binary-viewer` 时自动开启），供 `apps/binary-viewer` 及需要内置反汇编器的用户应用直接复用，同时对普通 UI/3D 用户保持 100% 零链接；
   - **前置规范要求**：`include/lunivect/ext/disasm_capstone.h` 属新增公共头文件，其公共 API 签名须在 `T5-EXT-02` 动手之前补写进 `RFC-0023` §3（`DisassemblyView` 数据源适配器节）并经审查后方可实现。
   - *(已否决方案 B：仅作为 `apps/binary-viewer` 私有实现。)*
2. **OQ-2（已定案，Claude，2026-12-15：采用方案 A）**：
   - 默认保留 `CAPSTONE_X86_ATT_DISABLE=OFF`，允许 `apps/binary-viewer` 与调用方在 Intel（默认）与 AT&T 语法间切换；若 `T5-EXT-02` 实测体积增量超过 150 KiB 再评估是否默认裁剪。
   - *(已否决方案 B：编译期直接关闭 AT&T 语法。)*
3. **OQ-3（已定案，Claude，2026-12-15：采用方案 A）**：
   - 仅入库 Capstone `5.0.9` 构建 x86 + AArch64 所需的最小源码子集（保留 `LICENSE.TXT` 与 `LICENSE_LLVM.TXT` 两份许可文件，剔除其余 15 种架构目录、语言绑定与测试），并在 `third_party/MANIFEST.json` 记下上游提交 `022575848782a4801fd150fdbc927effcbca0864` 与逐文件 SHA-256。
   - *(已否决方案 B：整包入库全部 17 种架构源码。)*

---

## 7. 后果与风险

- **正面**：纯 C、零传递依赖、许可证清晰兼容 MIT（`BSD-3-Clause AND NCSA`）、一套引擎同时满足 x86-64 与 ARM64 反汇编与交叉引用提取；严格隔离且默认关闭确保核心与普通应用零体积/零符号负担；`cs_disasm_iter` + 托管分配器钩子保证稳态零分配与多 `LnvContext` 安全。
- **风险与缓解**：
  - Capstone 历史上偶有特定架构指令解码器越界 CVE → 通过仅编入 x86 + ARM64（关闭 15 种冷门架构）、窗口硬上限、`fuzz_disasm_capstone` 接入 G-07 长时 fuzz 及上游 CVE 7 日响应机制缓解；
  - `cs_option(0, CS_OPT_MEM, ...)` 属进程全局钩子 → 若宿主进程自身也同时链接了另一份独立 Capstone，因本库隐藏全部 `cs_*` 符号（静态编译隐藏可见性）而互不冲突，绝不覆盖宿主自身的 Capstone 符号。
