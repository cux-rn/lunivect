2026-12-23 · 负责人：macOS 检查不再挡合并，大进度之后再跑

- **原因**：GitHub 的 macOS 机器经常几个小时分不到。2026-12-22 晚上两小时里排了二十多个 macOS 任务，只有 3 个分到机器，审查通过的 PR 全部卡住。
- **做法**：macOS 的任务从 `ci.yml` 移到 `macos.yml`，每周在 `main` 上自动跑一次；每个大进度之后、发布之前手动运行。`shaders-macos.yml` 并入同一个文件。
- **改到 macOS 代码的 PR**（`.m` 文件、Metal、Core Text、Cocoa、Core Audio、MSL 生成器）：在分支上手动运行一次 `macos.yml`，但不等结果：合并工具忽略它的运行和检查。其他平台覆盖不到这些代码。
- **失败怎么办**：修复排在下一个新功能之前。没有经过 macOS 运行的功能，状态写 `implemented (untested on macOS)`。
- **真机**：负责人可以借到一台 Mac mini，用于发布前的真机验收（手感、输入法、真实显卡）。仓库是公开的，不把它注册成自托管 runner：外部 PR 可以在上面运行任意代码。
