2027-01-02 · 架构师定：1.0 在各个系统上做到哪里（macOS 12.0 起；Wayland 不做叠加窗口的定位、置顶和不抢焦点；Linux 不做窗口材质）

平台这一段收尾时定下的几件事，写在一处，免得以后再问。

- **macOS 最低 12.0。** 构建时没有写 `CMAKE_OSX_DEPLOYMENT_TARGET` 也是它，预设、文档和安装包里说的都一样。`macos.yml` 检查编出来的程序。没有在 12 到 15 上运行过，能跑的最旧的机器是 GitHub 的 macOS 26。
- **Wayland 没有通用的办法让普通程序把窗口放到指定位置、置顶或者不拿焦点**，只有一部分合成器支持的 `wlr-layer-shell` 可以，GNOME 没有。1.0 不接这个协议：能力位不置，调用返回 `LNV_ERR_UNSUPPORTED`。透明、点击穿透照做。
- **Linux 不做窗口材质**（窗口后面的模糊）：GNOME 没有公开的接口，KDE 有自己的一套。和别的没有材质的系统一样：窗口照常打开，是普通窗口，`lnv_window_material` 返回 `LNV_WINDOW_MATERIAL_NONE`；窗口里面的毛玻璃照样能用。
- **X11 和 Wayland 上往外拖“延迟给出的内容”**：用到拖放的程序最多因此多 15 KiB，没有用到的不变。
- **沙盒（Flatpak、Snap）里的回收站**：只读的普通文件返回 `LNV_ERR_ACCESS_DENIED`。门户要求用可写的方式打开文件，只读的做不到，悄悄说“不支持”会让程序去直接删除。
- **第 26、27 批和 macOS 合成一个 PR**（#550）：三份都单独审过，合在一起只跑一次整套检查。

本机在 Windows 上检查 Linux 源文件用的是 Zig 自带的 Clang 和头文件：Zig 0.17.1，来自 ziglang.org，SHA-256 `b03f477a1943673e02aca0f570e8030dffd536ce1f45cbc4d3326ec31159562e`，只放在开发机上，不是依赖。
