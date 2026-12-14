# Gemini 审查结果逐条核实记录（2026-12-14，`T5-QA-01`）

> 规则（`T5-QA-01`）：
> - 本文件记录对 Gemini 审查报告（`06`–`17`）的逐条人工/实测核实结论，原始输出不入库；
> - 结论仅使用：`确认` / `误报` / `已知 KI` / `重复`；
> - 每条给出具体 `文件:行号` 证据；误报须写明理由；确认的中危及以上问题须配复现失败测试、修复并登记 `KI-*`；
> - 严重程度以核实后为准。

---

## 批次 0：GitHub Actions 与自动合并（来源：`16-ci.md`，归口 PR `#220` / `T5-SEC-01`）

| 编号 | 核实结论 | 核实级别 | 证据（`文件:行号`） | 处理与测试 / KI |
|---|---|---|---|---|
| `16-ci` 1.1 | 确认 | 低 | `.github/workflows/merge-on-green.yml:21-25,34-36`（原顶层声明写权限，且 `jobs.merge.if` 未前置拦截 fork PR 与失败的 `workflow_run`） | 已在 PR `#220` 修复：顶层收紧为 `permissions: {}`，权限下沉至 `jobs.merge`；`jobs.merge.if` 前置过滤同仓库 PR 与 `workflow_run.conclusion == 'success'`。 |
| `16-ci` 1.2 | 确认 | 低 | `.github/workflows/ci.yml`（6 处）、`fuzz-extended.yml`（3 处）、`shaders-macos.yml`（1 处）的 `actions/checkout` 未显式设置 `persist-credentials: false` | 已在 PR `#220` 修复：全仓库 6 个工作流的全部 `actions/checkout` 均显式设置 `persist-credentials: false`，顶层 `permissions` 全部收紧为 `{}` 并下沉至 job 级。 |
| `16-ci` 4.1 | 确认 | 中（写权限工作流）/ 低（只读工作流） | `.github/workflows/merge-on-green.yml:39`、`ci.yml`（13 处）、`fuzz-extended.yml`（8 处）、`shaders-macos.yml:34` 使用可变主版本标签（`@v6`/`@v7`） | 已在 PR `#220` 修复并计入 `KI-074`：全仓库 6 个工作流全部 29 处 `uses:` 均固定为经 GitHub API 核验的完整 40 位提交 SHA（`checkout` `v7.0.1`、`cache` `v6.1.0`、`upload-artifact` `v7.0.2`、`download-artifact` `v7.0.0`、`codeql-action` `v4.39.6`、`scorecard-action` `v2.6.0`）。 |
| `16-ci` 6.1 | 确认 | 高 | `tools/ci/merge_on_green.py:100-115`（`skip_reason` 仅检查标签存在，打标后新推送/强推提交会被自动合并） | 已登记 `KI-074` 并在 PR `#220` 修复：① `.github/workflows/merge-on-green.yml` 新增 `pull_request_target: [synchronize]` 触发的 `unlabel-on-push` 作业（不检出任何代码、仅持 `pull-requests: write`、限同仓库 PR），新推送立即移除 `merge-on-green` 标签（堵住“先本地提交、后打标、再推送”的漏洞）；② `merge_on_green.py` 保留 `label_freshness_error()` 时间线校验作为第二道防线并注明局限；③ 补齐 `LabelFreshness` + `test_synchronize_unlabels_even_when_commit_predates_label` 回归单测。 |
| `16-ci` 6.2 | 确认 | 高 | `.github/workflows/merge-on-green.yml:18-19,21-25`（`pull_request: [labeled]` 在同仓库 PR 上以写权限运行 PR 分支版本的工作流文件） | 已登记 `KI-074` 并在 PR `#220` 修复：改为 `pull_request_target: [labeled]`（始终执行默认分支版本工作流），严格过滤同仓库 PR，且仅检出 `default_branch` + `persist-credentials: false`，绝不检出 PR 代码（保留 `KI-036` 说明：公开库若限制 `pull_request_target` 则仍由 `workflow_run` 驱动合并）。 |
| `16-ci` 6.3 | 确认 | 中 | `tools/ci/merge_on_green.py:45,77-83`（`REQUIRED_WORKFLOWS = ("CI",)` 未包含条件触发的 `Shaders (macOS)`） | 已登记 `KI-074` 并在 PR `#220` 修复：新增 `requires_shaders_workflow()` 拉取 `pulls/{number}/files`，变更命中 `**/shaders/**`、`tools/shaderc/**` 或 `.github/workflows/shaders-macos.yml` 时强制要求 `.github/workflows/shaders-macos.yml` 成功完成；同步将 `CodeQL` 加入 `merge-on-green.yml` 的 `workflow_run.workflows` 防止等待漏唤醒；先写 3 个失败单测再修复并通过。 |
| `16-ci` 6.4 | 确认 | 中 | `tools/ci/merge_on_green.py:44-46,56-65,77-97`（按显示名 `name` 匹配工作流和自忽略、未验 `event == "pull_request"`、必需工作流放行 `skipped`/`neutral`、自忽略 Check Run 未验 `app == "github-actions"`） | 已登记 `KI-074` 并在 PR `#220` 修复：`RUN_FIELDS` 增 `event`、`CHECK_FIELDS` 增 `app: .app.slug`；必需工作流按精确 `path` + `event == "pull_request"` + `conclusion == "success"` 校验；自忽略改按 `path == ".github/workflows/merge-on-green.yml"` 与 `app == "github-actions"`；先写 4 个失败单测再修复并通过。 |

---

## 批次 B1：Text 模块（来源：`09-text.md`，归口 `T5-QA-01` 批次 B1）

| 编号 | 核实结论 | 核实级别 | 证据（`文件:行号`） | 处理与测试 / KI |
|---|---|---|---|---|
| `09-text` #1 | 确认 | 高 | `src/text/text_engine.c:686-687`、`src/text/font_match.c:514,526,551`（`max_entries * 2u` 32 位回绕且 `bcap` 封顶 `1u<<24`，致 `fb_node_cap >= fb_bucket_cap` 满载死循环） | 已登记 `KI-076` 并修复：`max_entries` 钳制至 `[16, 1u<<18]`，64 位计算保证 `bcap >= 2 * max_entries`；先写失败测试 `text.qa01_fallback_cache_oom_and_clamp`（`fallback_cache_entries = 0x80000000u` + 24 个回退字形）验证通过。 |
| `09-text` #2 | 确认 | 高 | `src/text/text_engine.c:694-702,877-883`（`fb_nodes`/`fb_buckets` 部分 OOM 时 `fb_node_cap`/`fb_bucket_cap` 仍为 0，销毁路径以 `size == 0` 调 `lnv_free`，复现直接触发 `src/core/alloc.c:181` 跟踪分配器 panic） | 已登记 `KI-076` 并修复：任一分配失败即以确切 `nbytes`/`bbytes` 释放另一指针并置 `NULL`；`text.qa01_fallback_cache_oom_and_clamp` 注入全点 OOM + 严格尺寸核对分配器验证通过。 |
| `09-text` #3 | 确认 | 高 | `src/text/color_glyph.c:140-153,786-800,1791-1811`（无 `ClipBox` 4 层 `PaintTransform(1000,1000)` 致 `float->int32_t` UB，非 UBSan 下静默返回 `LNV_OK` 空图；`cg_affine_invert` 未检 `isfinite(det)`） | 已登记 `KI-076` 并修复：`cg_affine_invert` 校验 `isfinite(det)`/`inv_det`/输出、`cg_bbox_include_outline` 拦截非有限与 `>1e8` 坐标、`ClipBox` 与 `bb` 均先经 `double` 校验 `[INT32_MIN, INT32_MAX]` 与 `CG_MAX_CANVAS_DIM`；新增合成字体 `lnv_build_synth_colrv1_overflow_ttf` 与失败测试 `text.qa01_colrv1_bbox_overflow` 验证通过。 |
| `09-text` #4 | 确认 | 中 | `src/text/text_engine.c:715-742`、`src/text/font_match.c:479-481,563-577`（释放集合后未紧凑 `fb_node_used` 且残留已清节点 `prev`/`next`，导致缓存退化） | 已登记 `KI-076` 并修复：`engine_purge_fallback_for_collection` 原地紧凑存活节点、同步缩减 `fb_node_used`、重置尾部 `prev`/`next` 为 `UINT32_MAX`，`fb_cache_put` 同步防御；`text.qa01_fallback_cache_oom_and_clamp` 复现并验证通过。 |
| `09-text` #5 | 确认 | 中 | `src/text/layout.c:1933-1952,2016-2028`（四数组分配完毕才赋值 `layout->total_glyphs`，前序 OOM 复现泄漏 12 块堆内存） | 已登记 `KI-076` 并修复：在四数组 `lnv_alloc` 前赋值 `layout->total_glyphs = b.glyph_count`；`text.qa01_layout_oom_and_float_validation` 逐点注入 OOM 验证零泄漏。 |
| `09-text` #6 | 确认 | 中 | `src/text/layout.c:881-893`、`src/text/text_engine.c:568-575`、`src/text/font_match.c:75-78`（`variations[j].value = NaN/Inf` 未拦截；`stretch = 1e10f` 在 `css_stretch_dist` 触发 `float->uint32_t` 溢出 UB） | 已登记 `KI-076` 并修复：`ly_validate_desc` 拒绝非有限变体值、`lnv_text_face_create_` 防御跳过非有限值、`css_stretch_dist` 校验 `isfinite` 并钳制 `d <= 10000.0f`；`text.qa01_layout_oom_and_float_validation` 复现并验证通过。 |
| `09-text` #7 | 确认 | 中 | `src/text/layout.c:796-801,1632-1666,1711-1725`（`.notdef` 扫描、行尾空格裁剪、SheenBidi run × items 均线性扫全段，12,000 次交替 LTR/RTL 呈 $O(N^2)$） | 已登记 `KI-076` 并修复：三处（含省略号截断起点）全部改为二分查找；`text.qa01_layout_and_caret_linear_scaling` 覆盖 24,000 个交替 LTR/RTL run 校验结果精确且线性耗时。 |
| `09-text` #8 | 确认 | 中 | `src/text/caret.c:183-189,610-617`、`src/text/boundaries.c:48-68`（`ct_build_line_boxes` 逐簇调用 `lnv_text_next_grapheme`、`MOVE_WORD` 逐槽调用 `prev_word`/`next_word`，每次对整段 `malloc` + 重算） | 已登记 `KI-076` 并修复：`ct_build_line_boxes` 按行范围一次性计算 `set_graphemebreaks_utf8`，`lnv_text_layout_move` 在按词移动时一次性计算 `set_wordbreaks_utf8` 并 $O(1)$ 查表；`text.qa01_layout_and_caret_linear_scaling` 覆盖 32 KiB 单行 `hit_test` 与 `MOVE_WORD_RIGHT/LEFT`。 |
| `09-text` #9 | 确认（症状修正） | 低 | `src/text/raster.c:490-504`（注：实测 `third_party/freetype/src/base/ftobjs.c:3575-3578` 对 `< 1*64` 静默钳制至 1 pt 而非报 `LNV_ERR_INVALID_DATA`，但导致 `ctx.scale = size / load_size` 在 `size = 0.005f` 时产出放大 200 倍的错误轮廓） | 已修复：`load_size` 同步下限钳制 `>= 1.0f`，使 `ctx.scale` 精确缩放至请求字号；`text.qa01_tiny_outline_and_collection_thread` 断言 `0.005f` 轮廓坐标 `< 0.02f` 复现并验证通过。 |
| `09-text` #10 | 确认 | 低 | `src/text/text_engine.c:1019-1022`、`include/lunivect/text.h:89-93`（跨线程调 `lnv_font_collection_create` 返回 `LNV_ERR_PRECONDITION` 且头文件 `@return` 未列出，与同模块其余接口返回 `LNV_ERR_WRONG_THREAD` 不一致） | 已修复：统一返回 `LNV_ERR_WRONG_THREAD` 并更新 `text.h` `@return` 及 `docs/api/reference/text.md`；`text.qa01_tiny_outline_and_collection_thread` 复现并验证通过。 |
