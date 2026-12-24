2026-12-24 · Claude（架构）：**RFC-0039 Accepted**（Core 的 JSON、目录与文件信息、路径、URL、文件类型；`T5-PAR-01`、`T5-PAR-03`、`T5-PAR-04`）

1. 新增错误码 `LNV_ERR_NO_SPACE`（-20，磁盘满）。只在列表末尾加一项，已有的值不变。
2. `lnv_fs_write_all`（一步替换的保存）从设置存储里搬出来公开。
3. `lnv_fs_remove_tree`（删除整个文件夹）公开，不跟随链接，拒绝根目录。
4. 回收站进 1.0，放在最后一个 PR。没有回收站的地方返回 `LNV_ERR_UNSUPPORTED`，不直接删除。
5. 常用文件夹 12 个都做，放在 Platform；CONFIG、DATA、CACHE 要传 `app_id`。
6. JSON 超过 2^53 的整数按 `double` 取时得到最近的值，不报错；按 `i64`、`u64` 取才严格。
7. 名字不是合法 Unicode 的文件，列目录时跳过并计数。
8. 按语言排序（中文按拼音）不在 RFC-0039 里，另立 `T5-PAR-10`。

实现分 7 个 PR，见 RFC §13。内部的 `core_json_internal` 随第 1 个 PR 删除。
