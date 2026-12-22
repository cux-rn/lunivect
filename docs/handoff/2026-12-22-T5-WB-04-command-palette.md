# 2026-12-22 · T5-WB-04 `CommandPalette`（RFC-0028 §5）

- 分支：`neon/T5-WB-04-command-palette`（基于 `neon/T5-WB-03-toolbar-statusbar` `6b9566deb`，仅推分支，不开 PR）
- 状态：`in progress`

## RFC-0028 §5 要求清单与测试映射

| 编号 | 要求（RFC-0028 §5 / §11） | 实现要点 | 对应测试（完成后填入） |
| :--- | :--- | :--- | :--- |
| CP-01 | `lnv_command_palette_open` 捕获打开前焦点 `previous_focus` 并以顶部居中可轻关弹层打开于目标视口 | `LNV_POPUP_LIGHT_DISMISS \| LNV_POPUP_MODAL`（或自定义居中计算），记录 `previous_focus` | 待填 |
| CP-02 | 打开期间内置命令提供方一律按 `previous_focus` 作用域链解析可用命令与启用态 | 按 `previous_focus` → 祖先 → `{0}` 收集命令，局部作用域覆盖全局 | 待填 |
| CP-03 | 执行选中命令前先关闭弹层并归还焦点至 `previous_focus`，再派发命令；禁用项显示变暗且回车忽略 | 关闭 → 恢复焦点 → `lnv_ui_command_execute` | 待填 |
| CP-04 | `lnv_command_palette_close` 关闭弹层、取消活跃 `LnvPaletteQuery` 并归还 `previous_focus`（含 Esc 与外部点击关闭） | `lnv_uipop` 关闭回调同步触发取消与焦点归还 | 待填 |
| CP-05 | 确定性线性扫描 $O(n+m)$ 模糊匹配：同时匹配 `label`、`name`、`category` | 无正则回溯，纯 ASCII/UTF-8 线性扫描 | 待填 |
| CP-06 | 排序规则：`label` 命中严格排在仅 `name`/`category` 命中之前；同类内连续 > 词首边界（空格、`.`、`_`、`/`、驼峰）> 靠前位置 > 较短候选 > 注册顺序稳定 | 明确分数 + tie-break 结构比较函数 | 待填 |
| CP-07 | 返回最多 `LNV_PALETTE_MAX_HIGHLIGHT_SPANS = 32u` 组 UTF-8 字节高亮区间并真实绘制高亮 | `label` 高亮区间按字节区间切分或背景高亮绘制 | 待填 |
| CP-08 | `LnvPaletteQuery *` 引用计数异步取消令牌（`retain`/`release`/`is_cancelled`/`text`/`max_results` 均 `@thread any-thread`） | 原子引用计数 + 原子取消标志 + 不可变查询副本；零裸 `epoch`/原子指针暴露 | 待填 |
| CP-09 | `query()` 切换/关闭/移除提供方/销毁面板或 `LnvUi` 时旧令牌标 cancelled 并释放面板引用，工作线程安全零 UAF | 后台线程持有引用仍可安全读 `is_cancelled`/`text`/`max_results` | 待填 |
| CP-10 | `lnv_command_palette_submit_results` 仅 owner-thread，已取消/跨面板/已移除提供方干净丢弃（`LNV_OK`, `*out_accepted = false`），深拷贝且校验上限/flags/reserved | 限 200 项、高亮 ≤ 32、文本 ≤ 512B、flags/reserved == 0 | 待填 |
| CP-11 | 自定义提供方：`add_provider`/`remove_provider`（限 16、前缀 ≤ 16B 唯一、拒绝重复前缀） | 前缀匹配并剥离前缀后传入 `LnvPaletteQuery`；可覆盖占位提示 | 待填 |
| CP-12 | 键盘操作：`Up`/`Down`/`Home`/`End`/`PageUp`/`PageDown` 移动选中并滚动跟随，`Return` 执行，`Escape` 关闭并归还焦点 | 截获子 `TextField` 导航键，输入法组合中不误抢键 | 待填 |
| CP-13 | 无障碍：角色 `LNV_ROLE_DIALOG`，`accessibleName`，打开及结果数量变化时礼貌播报 | `lnv_uisem_announce_` / `metadata/widgets/CommandPalette.json` | 待填 |
| CP-14 | 空结果状态真实绘制（加载字体快照与像素断言） | 绘制居中空状态文案（如 `"No matching commands"`） | 待填 |
| CP-15 | 10,000 条命令性能与长列表渲染（结果截断 ≤ 200 项，记录单次按键匹配耗时） | 基准测试输出实测中位耗时（ms） | 待填 |
| CP-16 | 可见 UI 快照/像素断言（加载合成多脚本 TTF，100%/200% Dark/Light，验证搜索框、结果行、高亮、快捷键、空结果像素非空） | 软件后端离屏渲染 + PNG/PPM 检查 | 待填 |
