# PoC-T1 · 文本栈集成验证（T2-POC-T1）

> **本目录代码不得被 `src/` 引用或复制。**（见 `docs/architecture/13-repo-layout.md` §3，`tools/checks/check_repo.py` 第 3 项强制检查。）
> 状态：`implemented (untested on Linux, macOS, Android)`（最终报告见 `docs/poc/results/poc-t1.md`）。

## 1. 验证的问题

按 `docs/poc/01-poc-plan.md`（PoC-T1）与 `docs/tasks/phase2-taskbook.md`（T2-POC-T1），基于已入库的 4 个文本库（FreeType 2.15.0、HarfBuzz 15.2.0、SheenBidi 3.0.0、libunibreak 8.0.1）搭建 9 阶段最小排版器，回答 8 个问题以支撑 ADR-0005 决策与 T2-RFC-02（Text 公共 API）：

1. 多脚本排版正确性（`docs/text/01-text-system.md` §9 的 12 类脚本 × 3 段 + 汉字统一 + `.notdef`）与 DirectWrite 原生渲染对比；
2. UAX #14（`LineBreakTest.txt`）与 UAX #29（`GraphemeBreakTest.txt`、`WordBreakTest.txt`）官方 Unicode 17.0.0 测试通过率；
3. Release 下的分阶段排版耗时、整形缓存命中率、字体回退缓存收益与首次光栅化时间尖峰；
4. HarfBuzz 内置 OpenType（`hb-ot`）与 FreeType 胶水（`hb-ft`）的一致性、性能与体积对比；
5. HarfBuzz 精简配置（`HB_LEAN`、`HB_MINI`、`HB_NO_*`、`/O1`）对链接体积与功能的影响；
6. 四个库与 DirectWrite 的线程安全性源码依据及多线程并发排版实测；
7. UTF-8 字节偏移、字素簇边界、HarfBuzz cluster level 选择与连字内部光标位置计算；
8. ADR-0005 选型结论与修订建议。

## 2. 方法与目录内容

- `poc_unicode.c`：纯 C17，直接调用 `lnv_unibreak` 运行 Unicode 17.0.0 官方辅助测试集（UTF-8 与 UTF-32 双重核对）。
- `corpus.h`：41 段测试语料（12 类脚本 × 3 段 + 4 语种汉字统一对照 + 1 段 `.notdef` 缺字测试）。
- `dwrite_fallback.h/.cpp`、`png_writer.h`：通过 `IDWriteFontFallback::MapCharacters` 做系统字体回退，并用 DirectWrite + Direct2D（灰度抗锯齿）生成原生对照渲染 PNG。
- `text_pipeline.h/.cpp`：完整 9 阶段管线（段落切分 → SheenBidi 双向 → `SBScriptLocator` UAX #24 脚本分段 → DirectWrite 回退 → HarfBuzz 整形 → libunibreak 断行 → SheenBidi 行内重排 → FreeType R8 图集光栅化 → RGBA8 合成）。
- `main.cpp`：命令行驱动，支持 `--mode=render|perf|hb-funcs|thread|clusters`。
- `hb_config_probe.c`、`measure_hb_configs.py`：使用 MSVC `cl.exe` + `lld-link /LLDMAP` 编译 10 组 HarfBuzz 配置，按库统计精确链接体积并运行功能探测。

## 3. 实验环境

- **操作系统**：Windows 11（10.0.26300，x64）
- **CPU / 内存**：Intel Core i7-14650HX（16 核 / 24 线程），64 GiB RAM
- **编译器 / 链接器**：MSVC 19.44.35222.0（Visual Studio 2022），LLVM `lld-link` 21.1.0，CMake + Ninja
- **构建配置**：
  - 性能、正确性、体积测量：`win-msvc-release`（`/O2 /DNDEBUG`，`-DLNV_BUILD_POC=ON -DLNV_WARNINGS_AS_ERRORS=ON`）；HarfBuzz 精简对比另测 `/O1`
  - 并发内存安全辅助验证：`win-msvc-asan`（AddressSanitizer）

### 使用的系统字体（运行时直接读取 `C:\Windows\Fonts`，不入库）

| 字体族 | 文件（Face Index） | 版本（SFNT Name ID 5） | 用途 |
|---|---|---|---|
| Segoe UI | `SEGOEUI.TTF` (#0) | Version 5.72 | 基础字体（Latin/Cyrillic/Greek/Arabic/Hebrew） |
| Microsoft YaHei UI | `MSYH.TTC` (#1) | Version 6.31 | 简体中文（`zh-Hans`） |
| Microsoft JhengHei UI | `MSJH.TTC` (#1) | Version 6.15 | 繁体中文（`zh-Hant`） |
| Yu Gothic UI | `YUGOTHM.TTC` (#1) | Version 1.95 | 日文（`ja`） |
| Malgun Gothic | `MALGUN.TTF` (#0) | Version 6.69 | 韩文（`ko`） |
| Nirmala UI | `NIRMALA.TTC` (#0) | Version 1.46 | 天城文（`hi-IN`） |
| Leelawadee UI | `LEELAWUI.TTF` (#0) | Version 6.00 | 泰文（`th-TH`） |
| Segoe UI Emoji | `SEGUIEMJ.TTF` (#0) | Version 1.70 | Emoji（单色轮廓） |
| Segoe UI Historic | `SEGUIHIS.TTF` (#0) | Version 1.09 | 古代脚本回退（U+12000） |

额外用于特征/连字探测的系统字体：`SegUIVar.ttf`（可变字体）、`cambria.ttc` (#1，Cambria Math 数学表）、`Calibri`、`Consolas`、`Arial`、`Times New Roman`、`Georgia`、`Tahoma`。

### 下载的外部测试数据（存放于 `out/neon/unicode-17.0.0/`，不入库）

Unicode 17.0.0 未发布独立 `SHA256SUMS` 文件；以下为下载后实测字节数与 SHA-256（与 `libunibreak 8.0.1` 内置 17.0.0 数据表版本严格一致）：

| 文件 | 来源 URL | 字节数 | SHA-256 |
|---|---|---:|---|
| `LineBreakTest.txt` | `https://www.unicode.org/Public/17.0.0/ucd/auxiliary/LineBreakTest.txt` | 3 166 819 | `e69884e0dde6a8724873f885d68c52dc14518abf9ae4ca9e2283b8773db3b752` |
| `GraphemeBreakTest.txt` | `https://www.unicode.org/Public/17.0.0/ucd/auxiliary/GraphemeBreakTest.txt` | 126 570 | `e2d134d2c52919bace503ebb6a551c1855fe1a1faec18478c78fff254a1793ec` |
| `WordBreakTest.txt` | `https://www.unicode.org/Public/17.0.0/ucd/auxiliary/WordBreakTest.txt` | 322 136 | `1de23a75f37904abc7d206239ee8d34f8fdf0fb4ab32a7174dfbabbde25419b2` |

## 4. 复现步骤

```powershell
# 1. 配置并构建 PoC（Release，不影响默认构建）
cmake --preset win-msvc-release -DLNV_WARNINGS_AS_ERRORS=ON -DLNV_BUILD_POC=ON
cmake --build --preset win-msvc-release --target poc_t1_unicode poc_t1_text

# 2. 运行全部实验
build\win-msvc-release\poc\t1-text\poc_t1_text.exe --mode=render --out=out\neon\poc-t1-run\render
build\win-msvc-release\poc\t1-text\poc_t1_unicode.exe out\neon\unicode-17.0.0\LineBreakTest.txt out\neon\unicode-17.0.0\GraphemeBreakTest.txt out\neon\unicode-17.0.0\WordBreakTest.txt out\neon\poc-t1-run\unicode_conformance.json
build\win-msvc-release\poc\t1-text\poc_t1_unicode.exe --lang=xx-strict out\neon\unicode-17.0.0\LineBreakTest.txt out\neon\unicode-17.0.0\GraphemeBreakTest.txt out\neon\unicode-17.0.0\WordBreakTest.txt out\neon\poc-t1-run\unicode_conformance_strict.json
build\win-msvc-release\poc\t1-text\poc_t1_text.exe --mode=perf --out=out\neon\poc-t1-run
build\win-msvc-release\poc\t1-text\poc_t1_text.exe --mode=hb-funcs --out=out\neon\poc-t1-run
build\win-msvc-release\poc\t1-text\poc_t1_text.exe --mode=clusters --out=out\neon\poc-t1-run
build\win-msvc-release\poc\t1-text\poc_t1_text.exe --mode=thread --threads=8 --rounds=250 --out=out\neon\poc-t1-run

# 3. HarfBuzz 精简配置体积与功能矩阵（需在 MSVC x64 + LLVM lld-link 环境下运行）
python poc\t1-text\measure_hb_configs.py --repo . --build-dir build\win-msvc-release --out-dir out\neon\poc-t1-run
```

## 5. 原始数据文件

- `poc/t1-text/data/render_summary.json`：41 段排版度量、行数与字体版本明细
- `poc/t1-text/data/unicode_conformance.json`、`unicode_conformance_strict.json`：UAX #14 / UAX #29 默认与 `xx-strict` 通过率及失败明细
- `poc/t1-text/data/perf_stages.csv`、`perf_summary.json`：分阶段耗时、回退/整形缓存与首次光栅化尖峰
- `poc/t1-text/data/hb_funcs_comparison.json`：`hb-ot` vs `hb-ft` 逐字形比对与耗时
- `poc/t1-text/data/hb_configs_size_and_features.csv`、`hb_configs_size_and_features.json`：HarfBuzz 10 组精简配置体积与功能表
- `poc/t1-text/data/thread_test.json`、`thread_test_asan.json`：Release 与 ASan 8 线程并发校验结果
- `poc/t1-text/data/cluster_mapping.json`：Cluster level 0/1/2 实测与 `GDEF LigCaretList` 覆盖探测
- `docs/poc/results/poc-t1-images/cmp_*.png`：14 组多脚本与 DirectWrite 并排对比截图

## 6. 结论摘要

ADR-0005 选型（FreeType + HarfBuzz + SheenBidi + libunibreak + 平台字体回退）**成立**，建议转为 Accepted 并补充 5 项设计约束（详见 `docs/poc/results/poc-t1.md` §8）。
