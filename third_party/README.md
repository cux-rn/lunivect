# third_party

Lunivect 构建所用的上游源码，**不做任何修改**。

- `third_party/<dir>/`：一个依赖一个目录，只放清单 `files` 里声明的上游文件，字节与上游提交完全相同（`.gitattributes` 对这些目录关闭了行尾转换）。
- `MANIFEST.json`：名称、版本、上游地址、标签与提交、SPDX 许可、许可文件、使用的模块、文件范围、`tree_sha256`。
- 本目录顶层的其他文件是 Lunivect 自己的（MIT），清单的 `own_files` 逐个列出：
  - `CMakeLists.txt`：构建这些依赖；
  - `vma_impl.cpp`：编译 VMA 的实现部分；
  - `volk_impl.cpp` 与 `lnv_volk.h`：把 volk 放进 C++ 的 `namespace volk` 编译，避免它的全局 `vk*` 符号与宿主程序链接的 Vulkan 加载器同名冲突；Lunivect 只通过 volk 的函数表调用 Vulkan。

## 规则

- 不修改上游文件。确实需要补丁时放 `third_party/patches/`，逐个写明理由，并先更新本说明与校验脚本。
- 更新或新增依赖：单独 PR。先改清单里的 `tag`/`commit`/`files`，再运行
  `python tools/deps/deps.py import <name>`，并在 PR 里附上游变更摘要与安全公告检查（构建文档 §1.2）。
- CI 运行 `python tools/deps/deps.py verify`：任何依赖文件被改动、增删，或本目录出现未登记的内容，都会失败。
- `THIRD_PARTY_NOTICES.txt`（仓库根目录）由 `python tools/deps/deps.py notices --out THIRD_PARTY_NOTICES.txt` 生成，CI 比对。
- 第三方代码编译时使用与项目相同的语言标准和 sanitizer，但不开项目的警告（`lnv_apply_third_party_defaults`）。
