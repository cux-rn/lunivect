# AGENTS.md — 给参与开发 Lunivect 的 AI（及人类）的强制规范

> 适用于：Claude（架构师的对话和开发的对话）、Neon（Gemini 模型，2027-01-01 起恢复，先修登记过的问题，见 `docs/decisions/2027-01-01-neon-bug-round.md`）、负责人请来的审查者（其他 AI 或人），及任何新加入的 AI。
> 分工：一个一直续着的开发对话写，架构师的对话派任务、审查、跑全套检查、开 PR（`docs/decisions/2026-12-29-big-local-steps.md`）；Neon 在不重叠的文件上同时写，也由架构师审。
> 本文件是**开发 Lunivect 本身**的规范。使用 Lunivect 开发应用的 AI 请看 `SKILL.md`（Phase 2 起提供）。
> 不要依赖任何聊天记忆。仓库中的文档是唯一事实来源。

## 1. 开工前必读（按顺序）

1. `HANDOFF.md` 与 `docs/handoff/` 最新条目 —— 当前真实进度、上一位开发者留下的问题
2. `PROJECT_STATUS.md`、`TASKS.md` —— 你要做的任务及其依赖
3. `ARCHITECTURE.md` 与任务中列出的设计文档
4. `docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md` —— 横切规范
5. `docs/known-issues/`（或 `python tools/known_issues.py list --open`；根目录 `KNOWN_ISSUES.md` 为定期生成的快照）、`TECH_DEBT.md` —— 避免重复踩坑

## 2. 绝对禁止

1. **伪实现**：空函数返回成功、用 mock/stub/硬编码结果冒充功能、`TODO` 代替实现。未完成就返回 `LNV_ERR_NOT_IMPLEMENTED` 并登记到 `docs/status/feature-matrix.md`。
2. **伪造或粘贴测试结果、性能数据**。测试与基准结果只能来自 CI 或基准工具生成的文件。
3. **隐藏已知错误**。发现的问题必须登记到 `docs/known-issues/KI-<NNN>.md`（即使不是你造成的；不要直接修改根目录的 `KNOWN_ISSUES.md` 快照）。编号分段：Claude `300–399`（已用完）与 `2000–2999`，Neon `1200–1999`，其他参与者 `400–999`；`120–299` 与 `1000–1199` 是 Neon 以前用过的，不再新增（`DECISIONS.md` 2026-12-15、2026-12-21，`docs/decisions/2026-12-24-claude-issue-numbers.md`）。已有编号的 KI 不得改写成别的问题，新问题一律用新编号。
4. **覆盖他人未提交的修改**、在他人领取的任务范围内改代码。发现冲突时停下来，在 `HANDOFF.md` 留言。
5. **无理由大规模重构**、顺手改格式、改无关文件。
6. **擅自改变架构决策**：与 ADR 冲突的实现必须先写新 ADR/RFC。
7. 新增运行时依赖或模块依赖边而不写 ADR。
8. 引入 GPL/AGPL 代码；复制来源不明的代码；从 `poc/` 复制代码到 `src/`。
9. 在实时音频路径中分配内存、加锁、IO、格式化日志。
10. 为了让 AI 更容易生成代码而牺牲 API 正确性（例如省略错误返回）。
11. 用 Web 技术（HTML/CSS/JS/WebView）实现 Lunivect 的任何界面，包括 Studio 与预览。

## 3. 工作流程

1. 领取任务：在 `TASKS.md` 中把状态改为 `in-progress (<你的名字>)`，写开始日期。
2. 在独立分支上工作：`<agent>/<task-id>-<short-name>`，例如 `neon/T1-CORE-02-allocators`。
3. 只修改任务"范围"中的目录。
4. 提交信息：`<task-id>: <祈使句摘要>`，正文写"为什么"。一个提交做一件事。
5. 合并前：CI 全绿 + 至少一位**非作者**审查者批准。公共头文件变更需引用已通过的 RFC。
   - macOS 不在 PR 的检查里：每周跑一次，大进度之后和发布前手动跑，查出的问题先修再做新功能（`docs/decisions/2026-12-23-macos-not-on-pull-requests.md`）。
   - 审查者：负责人请来的 AI 或人；负责人本人；开发对话写的由架构师审查，架构师自己写的由没有参与编写的子代理审查。审查意见逐条核实后再改，误报写明理由。
   - 本机的 `gh` 登录的是负责人的账户；用同一账户开的 PR，GitHub 的"Approve"不可用（不能批准自己的 PR），所以审查结论一律写成 PR 评论：第一行是 `审查（<审查者>）：通过` 或 `审查（<审查者>）：需要修改`，后面逐条列出问题（`文件:行`）。
   - 审查通过后由**审查者**给 PR 打 `merge-on-green` 标签，`.github/workflows/merge-on-green.yml` 在全部检查通过后合并（DECISIONS.md 2026-12-03）。标签代表负责人同意：**作者不给自己的 PR 打标签**。例外：Claude 自己的 PR，负责人豁免了非作者审查（DECISIONS.md 2026-12-02、2026-12-03）。
   - 打标签后作者又推送了提交：工作流只核对 CI，不核对审查，所以审查者要看过新提交；来不及看就先去掉标签。
   - 仓库是公开的：来自 fork 的 PR 工作流不会自动合并（fork 的作者不需要写权限就能再推送），由审查者看过最终提交后手动合并（DECISIONS.md 2026-12-04）。
6. 完成后：更新 `TASKS.md`（状态行 / done + PR 链接）、新增独立交接文件 `docs/handoff/<YYYY-MM-DD>-<task-id>.md`（各 PR **不再修改 `HANDOFF.md`**，避免并发 PR 在 `HANDOFF.md` 顶部互相冲突；`HANDOFF.md` 顶部的"当前状态"每轮结束时由一个单独的小 PR 汇总更新，标题如 `handoff: YYYY-MM-DD 汇总`），如需记录新决定则新增 `docs/decisions/<YYYY-MM-DD>-<task-id>-<short-name>.md`（自 2026-12-23 起**不再向根目录 `DECISIONS.md` 追加条目**，首行格式 `<YYYY-MM-DD> · <谁>：<决定>`），必要时增改 `docs/known-issues/KI-<NNN>.md`（不直接改根目录 `KNOWN_ISSUES.md`，由每轮 `handoff: YYYY-MM-DD 汇总` PR 运行 `python tools/known_issues.py render` 重新生成总表快照；编号分段：Neon `1200–1999`（`120–299`、`1000–1199` 不再新增）、Claude `300–399`（已用完）与 `2000–2999`、其他参与者 `400–999`）、更新 `TECH_DEBT.md`/`feature-matrix.md`。
7. 持续工作（负责人决定，DECISIONS.md 2026-12-06）：
   - 大功能在本地一次做完再开 PR：一大段是一个分支、一个 PR。段内每个功能做完时在本机编译、跑相关的测试、提交并推送（只当备份）；段末审查一次、全套检查跑一次（`docs/decisions/2026-12-29-big-local-steps.md`）。小的修复仍可以单独开 PR。
   - 提交 PR 后不等审查，按 `TASKS.md` 的"任务队列"接着做下一项。
   - 下一项依赖还没合并的 PR 时，从那个 PR 的分支开新分支，PR 的目标分支也设成它；前一个合并后，合并脚本会把目标改回 main。
   - 等待审查的 PR 最多 6 个（负责人 2026-12-20 决定，见 `DECISIONS.md`；原上限 3 个）。到了 6 个再停下来等审查，或者做不依赖这些代码的文档、测试工作。
   - 审查意见只写在 PR 评论里，每开始新的一项之前先用 `gh pr view <N> --comments` 查自己未合并的 PR 是否有新意见，有就先改完再往下做；已经审查通过的分支不再推送。标着"放到下一个 PR"的项目记下来，在下一个 PR 里处理。
   - 开发对话不开子代理。架构师可以为互不相关的项目开子代理并行，每个子代理用单独的 worktree，不得同时改同一批文件。子代理没有之前的对话，所以：
     - 派出前把任务写全：改哪些目录、按 RFC 的哪几节、做完的标准、已知的坑，并让它先读本文件 §2–§6 和相关的 KI；
     - 它先写会失败的测试再改代码，写完故意改坏几处确认测试能发现，每做完一步就推送到自己的分支；
     - 规格有漏洞时它写下来问，不自己定；
     - 主开发者通读全部改动，另派没有参与编写的子代理审查，再开 PR。
   - 只在这几种情况停下来问：需要的公共 API 不在已接受的 RFC 里；RFC 与现实冲突；需要下载 4 GB 以上的文件；需要负责人亲自操作（真机、输入法、体验验收）。
   - 4 GB 以下的下载直接做，不用问（负责人决定，DECISIONS.md 2026-12-09）：只从官方源或其官方镜像下载；下载后核对官方公布的 SHA-256，核对不上就换源，不能用；在 `docs/handoff/<YYYY-MM-DD>-<task-id>.md`（或汇总的 `HANDOFF.md`）里记下文件、来源和哈希。这一条只放开"下载"本身，新增运行时依赖仍按 §2 第 7 条先写 ADR。
   - 给负责人的汇报每个 PR 只写一句：PR 号、CI 结果、需要谁决定什么。细节写在 PR 描述和对应的 `docs/handoff/` 交接文件里。

## 4. 代码规范（摘要；细则见 `CONTRIBUTING.md`）

- C17，必须同时能作为 C++17 编译；禁止 VLA；不依赖编译器扩展。
- 命名：`lnv_`/`Lnv`/`LNV_` 前缀；见 API 约定文档。
- 每个可能失败的函数返回 `LnvResult`；分配失败必须向上传递。
- 实体对象用生成式句柄；系统对象用不透明指针；所有权写在声明注释里。
- 分配大小必须用溢出检查辅助函数计算；禁止 `strcpy/sprintf/strcat/gets`。
- 公共函数头注释使用 API 约定文档 §2.4 的格式（`@thread`、`@ownership`、`@return` 必填）。
- 源码 UTF-8 无 BOM、LF 行尾；代码注释用英文，设计文档可用中文。
- 不可信输入（文件、剪贴板、IPC）一律有尺寸上限与边界检查，并配 fuzz 目标。

## 5. 测试要求

- 新功能必须带单元测试；渲染功能必须带 Golden 测试；解析器必须带 fuzz 目标。
- 修复 Bug 必须先写能复现的失败测试。
- 不允许为了让 CI 变绿而跳过/删除测试；必要的跳过需带任务编号与原因。

## 6. 真实状态标注

在文档、PR、`HANDOFF.md` 中描述状态时只能使用：`not started` / `in progress` / `implemented (untested on X)` / `done (CI)` / `blocked (原因)`。不使用"基本完成""应该可以"之类表述。没有测过的平台写"未在 X 上测试"。

## 7. 本机开发环境注意事项（Windows 开发机）

- 仓库内文本文件统一 LF；Windows 下请用编辑工具而不是 shell 重定向修改已有文件，避免行尾被改写。
- 构建工具版本以 `docs/architecture/12-build-test-release.md` 与 CMake 预设为准；NDK 统一使用 r30。
- 仓库公开：提交的作者邮箱用 GitHub 的匿名地址 `104885233+cux-rn@users.noreply.github.com`（本机仓库的 `git config --local user.email` 已设好；另建克隆时也要设）。基准报告、日志与文档里不要写进个人信息（本机用户名、个人程序名、个人路径）。

## 8. 遇到不确定时

- 设计文档没有覆盖的问题：在 `HANDOFF.md` 的"待架构决定"中提出，附你的建议与备选方案；不要自行做出影响公共 API 的选择。
- 设计文档与现实冲突（例如某平台 API 行为不同）：先写测试证明，再提出修订。
