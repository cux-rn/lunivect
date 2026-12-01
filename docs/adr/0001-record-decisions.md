# ADR-0001: 用 ADR 与 RFC 记录决策，仓库文档是唯一事实来源

- 状态：Accepted（流程性决策，Phase 0 生效）
- 日期：2026-12-01
- 提出：Claude

## 背景
项目由多个 AI 与人类协同开发。任何只存在于某个 AI 聊天上下文中的决定都会丢失（任务书 §01、§30）。

## 决策
1. 架构决策写成 ADR（`docs/adr/NNNN-*.md`，模板 0000），状态流转：Proposed → Accepted/Rejected → Superseded。
2. 影响公共 API/ABI、文件格式、模块依赖边、新增运行时依赖的变更，先写 RFC（`docs/rfc/`），通过后实现。
3. `DECISIONS.md` 是 ADR 索引与负责人决定记录。
4. 只有负责人能把影响产品方向的 ADR 设为 Accepted；技术细节类 ADR 可由首席架构师 + 一位复核者 Accepted。
5. ADR 一经 Accepted 不修改正文，改变决定时写新 ADR 并标注 Superseded。

## 后果
决策可追溯、可交接；代价是写文档的时间，可接受。

## 验证
新加入的 AI 只读仓库即可回答"为什么选 X 而不是 Y"。
