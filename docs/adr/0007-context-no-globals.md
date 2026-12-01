# ADR-0007: 显式 Context，无可变全局状态；Standalone 与 Embedded 共用全部上层代码

- 状态：Accepted
- 日期：2026-12-01
- 提出：Claude

## 背景
补充要求 §5–8：Embedded 模式不得接管宿主窗口/循环/线程/设备；支持多个独立 Context；避免全局单例。

## 决策
1. 所有状态挂在 `LnvContext` 及其子对象上；进程级只允许只读常量表与宿主显式初始化的平台单例。
2. 宿主可注入分配器、日志、任务执行器、文件系统、时间源；Lunivect 在 Embedded 模式下不创建线程（除非宿主提供执行器或显式允许）。
3. GPU 与 UI 模块不依赖 Platform；Standalone 的胶水集中在 `App` 模块。
4. 借用的宿主资源永不由 Lunivect 销毁（`docs/architecture/05-context-and-embedding.md` §3）。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| 全局上下文 + "当前上下文"切换（ImGui 式 `SetCurrentContext`） | 多线程与多插件场景易出错；隐式状态对 AI 与人都不友好 |

## 后果
每个 API 都多一个上下文/对象参数；换来可嵌入、可测试、可多实例。

## 验证
`ctx_multi`、`embed_d3d11_state`、`embed_vulkan`、配置组合测试（`tests/configs/`）。
