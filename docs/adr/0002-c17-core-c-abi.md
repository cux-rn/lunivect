# ADR-0002: 自有代码使用 C17 并提供 C ABI；后端与依赖可用其他语言

- 状态：Accepted（任务书原则 §06-4/5/6 的落地）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书要求核心优先 C17、对外 C ABI；补充要求要求像 Dear ImGui 一样源码集成；而 HarfBuzz、VMA 是 C++，Metal 需要 Objective-C。

## 决策
1. Lunivect 自有代码（`src/` 中除平台/图形后端外）使用 C17，且必须能作为 C++17 编译（合并发行版要求，CI 双编译）。
2. 公共 API 只使用 C 类型，遵守 `docs/api/01-c-api-conventions.md`。
3. 后端可使用 C++17（D3D12、VMA 封装）或 Objective-C（Metal、macOS/iOS 平台）；D3D11/Vulkan 后端优先用 C。
4. 第三方依赖按其原语言编译。
5. 禁止 VLA、编译器专有扩展作为必要条件。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| C++ 内核 + C 包装（路线 E） | 违反原则；宿主需要匹配的 C++ 运行时；见架构路线文档 |
| C99 | 缺少 `_Alignas`、`_Static_assert`、`<stdatomic.h>` 等 |
| C23 | MSVC 支持不足（2026 年仍需 PoC 核验） |

## 后果
- 启用完整文本系统时宿主需要 C++ 编译器（如实写入文档，需求审查 R-08）。
- 部分便利（RAII、模板）缺失，以 Arena、句柄与严格的所有权规范弥补。

## 验证
PoC-1：MSVC/clang/gcc 的 C17 与 C++17 双编译；确定 MSVC 最低版本。
