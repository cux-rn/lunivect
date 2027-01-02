# 2027-01-02 · 解析器自审、发布流程、上架指南（TR-SEC-01、TR-DIST-01 的一部分）

代码和指南由 Neon 写，Claude（架构师）审查。分支 `neon/release`，PR 的分支是 `claude/release-flow`（合上了 main）。

## 做了什么

- **解析器自审**（`docs/security/02-parser-self-audit.md`）：每个读不可信输入的地方一行，写着上限、对应的随机数据测试。补了三个测试目标：
  浮点数解析、系统日期格式、D-Bus 的回复和来电；一共 68 个。`tools/checks/check_repo.py` 的规则 10 保证五处名单（文件、语料、CMake、CI、长时间活动）一致。
- **发布流程**（`.github/workflows/release.yml`）：只能手动启动，默认是试跑：编出全部发布文件、每个包解开来试用一遍、三个桌面系统各编两次比对，
  算出 `SHA256SUMS.txt`，不建标签、不发布。只有 `publish` 打开并且给了已有的标签时才建草稿发布和来源证明；
  开头先核对标签指向的就是这次的提交、标签和 `CMakeLists.txt` 的版本一致（`tools/sdk/check_release_tag.py`）。
- **上架指南** 12 到 16：Windows、macOS、Linux、Android、iOS，要求都注明出处和核对日期。

## 没有做完的

- 长时间随机数据测试（G-07）还在跑：每个目标至少一小时，到不再有新的覆盖为止。结果由 `tools/fuzz/run_campaign.py` 出报告，全部跑完以后更新自审表第 4 节。
  TR-SEC-01 到那时才算完成。
- 发布流程的 `publish` 那一半没有真的跑过（要有正式的标签）。试跑过两次完整的，全部成功。
- 指南里写着“1.0 会带 `lnv_add_app`”：它在任务 14 的分支里，合并时把这几处改成链接。

## 给下一位

- 加一个读外部数据的地方，就加一个随机数据测试目标和自审表里的一行，不然规则 10 会报错。
- `release.yml` 的权限是逐个任务给的，默认是空的；加任务时不要在顶上加权限。
