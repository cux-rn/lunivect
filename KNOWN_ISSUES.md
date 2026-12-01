# 已知问题

> 记录所有已知的缺陷、限制与未核验事项，无论由谁引入。格式：ID · 描述 · 影响范围 · 状态 · 登记日期。

| ID | 描述 | 影响 | 状态 | 登记 |
|---|---|---|---|---|
| KI-001 | 名称 "Lunivect"、前缀 `lnv_`、扩展名 `.lnvl` 未做商标/注册表/冲突核验 | 公开发布 | open（BRAND.md §9） | 2026-12-01 |
| KI-002 | 依赖矩阵中部分版本/许可未核验：Wuffs、dav1d、SQLite 版本号，GameActivity 版本与许可，PFFFT 许可原文 | 依赖选型 | open（T1-DEP-01） | 2026-12-01 |
| KI-003 | 所有性能数字均为目标或数量级估计，无实测 | 性能预算可信度 | open（PoC-5、T1-BENCH-01） | 2026-12-01 |
| KI-004 | SDL3 自定义标题栏能否支持 Windows 11 贴靠布局浮出菜单未核实 | 平台层选择 | open（PoC-3） | 2026-12-01 |
| KI-005 | GitHub 托管 macOS runner 的 Metal/GPU 可用性未核实 | macOS CI | open | 2026-12-01 |
| KI-006 | `favicon.svg` 依赖 `prefers-color-scheme`，部分浏览器（如 Safari）对 SVG favicon 支持有限 | 网站图标 | 设计上由 `favicon.ico` 兜底（BRAND.md §6.6），导出任务未实现 | 2026-12-01 |
| KI-007 | 字标使用 SVG 描边构建，个别仅支持填充路径的工具需"描边转路径"派生文件 | 品牌资产 | open（T1-BRAND-01 可一并生成轮廓版） | 2026-12-01 |
