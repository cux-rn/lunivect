# 交接记录 · 2026-12-20 · T5-PLAT-01 Locale 方向 helper

- **任务**：`T5-PLAT-01` 独立切片；仅实现 `lnv_locale_text_direction`，不实现系统 Locale 查询、变化事件或 App 自动 RTL。
- **分支 / PR**：`gpt/T5-PLAT-01-locale-direction` / Ready-for-review PR #312（fork `MCPsDE/lunivect`，目标 `cux-rn/lunivect:main`）。
- **状态**：`implemented (untested on CI)`。
- **规则**：按 owner 对 PR #312 的审查定案，实现 Unicode 16.0 Bidi_Class `R`/`AL` 全部脚本加 `Aran`，语言方向清单不变；`ar-Aran` / `ur-Aran` 为 RTL，裸 `Aran` 为 LTR；输入上限 255 个 ASCII 字符，非法/超长回退 LTR。规则依据与 37 项脚本列表已同步到 RFC-0026 §6.1。
- **改动**：新增 helper、Platform 声明与源码接线；host 表驱动测试；`locale_tag` libFuzzer harness 与 21 个非空 corpus seed；RFC-0026 §6.1 与 owner review 定案记入 `DECISIONS.md`；注册 CMake/CI/G-07 campaign；更新 C++ amalgamation unity source；生成 API reference、Schema、`SKILL.md`、`llms-full.txt`；功能矩阵增加仅 helper 的状态行。
- **本机验证**（均为本机执行，不是 CI）：
  - 完整 `platform.host`：18/18 PASS（GCC 手工构建；命令没有经过 CMake preset）。
  - `locale_tag` corpus replay：21/21 inputs replayed。
  - Unicode 16 RTL scripts smoke：PASS，覆盖 37 个脚本及 `ar-Aran`、`ur-Aran`、裸 `Aran`。
  - GCC C17 严格告警语法检查、G++ C++17 helper/header 语法检查：PASS。
  - `python tools/fuzz/test_run_campaign.py`：6/6 PASS。
  - `python tools/checks/check_abi.py --check`：PASS（716 Stable functions、1017 Stable constants；新 helper 为 experimental）。
  - API reference 与 `tools/metagen` 生成器运行成功；`check_repo.py` 对生成物、API Schema、fuzz source/corpus/CI 闭合检查通过，但完整命令仍因本机缺少锁定的 DXC / SPIRV-Cross 在 9 个既有 shader generator 检查失败。
  - 手工尝试 `tests/cpp/all_unity.cpp` 的 MinGW C++17 语法构建时，卡在 MinGW D3D11 头文件缺少既有 `D3D11_FILTER_REDUCTION_TYPE_*` 符号；新 `locale.c` 单独以 C++17 严格编译通过。正式 all-unity GCC `-pedantic` 检查仍需 Linux CI 证明。
- **需维护者启动的 fork CI**：PR #312 是 fork PR，当前 maintainer 尚未启动检查（`gh pr checks` 无记录）；owner 已请维护者启动。不要标记 `done (CI)`，直到 fork CI 真实全绿并由维护者完成最终审阅。
- **未实现/未测**：无系统 Locale OS 查询、无 Locale 变化事件、无 `LnvApp` RTL 自动联动；本机未运行 CMake/CTest preset、libFuzzer 60 秒 smoke、ASan/UBSan 或多平台 CI。

## 共享文件协调

- PR #319（owner 的 MIME clipboard slice）已于 2026-12-20 合并；PR #312 先后重基到包含 #319、#321、#322 的 main。
- PR #312 与 owner host tests 的合并冲突通过保留 main 全部 host tests、仅追加 Locale tests 解决。
- owner review 要求的 RFC-0026 / DECISIONS、`platform.h`、host tests、fuzz CMake/CI/campaign 和生成物均在 PR #312 同一分支同步。
- 不改 `TASKS.md` 或 Phase 5–7 taskbook 状态；owner 要求这些状态由独立汇总 PR 刷新。
