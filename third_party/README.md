# third_party

Lunivect 构建所用的上游源码，**不做任何修改**。

- `third_party/<dir>/`：一个依赖一个目录，只放清单 `files` 里声明的上游文件，字节与上游提交完全相同（`.gitattributes` 对这些目录关闭了行尾转换）。
- `MANIFEST.json`：名称、版本、上游地址、标签与提交、SPDX 许可、许可文件、使用的模块、文件范围、`tree_sha256`。
- 本目录顶层的其他文件是 Lunivect 自己的（MIT），清单的 `own_files` 逐个列出：
  - `CMakeLists.txt`：构建这些依赖；
  - `vma_impl.cpp`：编译 VMA 的实现部分；
  - `volk_impl.cpp` 与 `lnv_volk.h`：把 volk 放进 C++ 的 `namespace volk` 编译，避免它的全局 `vk*` 符号与宿主程序链接的 Vulkan 加载器同名冲突；Lunivect 只通过 volk 的函数表调用 Vulkan。

## 规则

- 不修改上游文件。确实需要补丁时放 `third_party/patches/`，在 `MANIFEST.json` 的 `patches` 字段登记（`file`/`dep`/`target`/`sha256`/`reason`/`altered_source_notice`），构建时由 `tools/deps/apply_patch.py` 应用到构建目录副本，绝不改写 `third_party/<dir>/`。
  - 当前补丁：`patches/sdl3-disable-dynapi.patch`（`SDL3/src/dynapi/SDL_dynapi.h`），静态链接 SDL3 时关闭 `SDL_DYNAMIC_API`（在 Windows Release `minimal-window` 上较 `all-safe` 额外节省 `506,368 B` / `494.5 KiB`，较 `base` 累计节省 `555,008 B` / `542.0 KiB`），并按 zlib 许可第 2 条在改动处注明为 Lunivect 修改版本。
- 更新或新增依赖：单独 PR。先改清单里的 `tag`/`commit`/`files`，再运行
  `python tools/deps/deps.py import <name>`，并在 PR 里附上游变更摘要与安全公告检查（构建文档 §1.2）。
- CI 运行 `python tools/deps/deps.py verify`：任何依赖文件被改动、增删，补丁未登记/哈希不符/无法干净应用，或本目录出现未登记的内容，都会失败。
- `THIRD_PARTY_NOTICES.txt`（仓库根目录）由 `python tools/deps/deps.py notices --out THIRD_PARTY_NOTICES.txt` 生成，CI 比对。
- 第三方代码编译时使用与项目相同的语言标准和 sanitizer，但不开项目的警告（`lnv_apply_third_party_defaults`）。
