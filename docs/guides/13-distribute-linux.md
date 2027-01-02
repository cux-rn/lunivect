# 13. Linux 分发：Flathub 与 AppImage

> 本文所有外部规则均在 **2027-01-02** 核对对应官方页面，每条规则后注明出处与核对日期。官方页面未说明的细则均写“没有查到”。
> 工程里生成 `.desktop`、图标与 AppStream 元数据的方法，1.0 会带 `lnv_add_app`。

Linux 桌面跨发行版分发主要走两条路：**Flathub（Flatpak 沙盒应用商店）** 与 **AppImage（单文件免安装可执行镜像）**。Lunivect 在 Linux 上支持 Wayland 与 X11，渲染使用 Vulkan / OpenGL ES 3.0，音频通过 PulseAudio / PipeWire（PulseAudio 兼容套接字），并已直接对接多项 XDG Desktop Portal。

---

## 13.1 Flathub（Flatpak）

### 账户与提交流程

- **所需账户**：仅需一个 GitHub 账号，不收费。首次上架（或改名）通过向 `flathub/flathub` 仓库的 **`new-pr` 分支**（切勿提向 `master` 分支）发起 Pull Request 完成，PR 标题格式为 `Add <App-ID>`；上架后的版本更新不再走 `flathub/flathub` 的 `new-pr` 流程（[Submission](https://docs.flathub.org/docs/for-app-authors/submission)，核对日期：2027-01-02）。
- **权限独立审核**：Flathub 会通过 `flathub/permissions` 检查单独审核沙盒权限；只要 PR 涉及权限变更，必须在 PR 描述里解释为什么需要每一项权限，权限批准由审核员在 Flathub 网站完成（[Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)，核对日期：2027-01-02）。

### 需要的文件与核心规则

元数据与图标的生成方式 1.0 会带 `lnv_add_app`。Flathub 提交要求齐备以下文件并通过两类检查：

1. **反向域名应用 ID（App ID）**：至少 3 段、最多 6 段，不能超过 255 字符，段首不能是数字，不能以小写 `.desktop` 结尾；使用 GitHub/GitLab 托管域名时须为 4 段且首段为 `io`（Codeberg 为 `page`），域名对应网址须可达，且清单文件名必须与 App ID 完全一致（[Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)，核对日期：2027-01-02）。
2. **Flatpak 清单（`<id>.yml` / `<id>.json`）**：
   - 必须基于**未到生命周期终点（非 EOL）**的 Runtime（如 `org.freedesktop.Platform` 当前受支持版本），且承诺在可预见的未来维护并升级 Runtime（[Requirements](https://docs.flathub.org/docs/for-app-authors/requirements)，核对日期：2027-01-02）。
   - 只接受图形化桌面应用（纯命令行工具一般不收），不能捆绑到单一发行版或桌面环境，且不得要求过多侵入式沙盒权限（同上，核对日期：2027-01-02）。
3. **AppStream MetaInfo 文件（`/app/share/metainfo/<id>.metainfo.xml`）**：
   - 根元素 `<component type="desktop-application">`，必须包含 `<metadata_license>`（如 `CC0-1.0` 或 `FSFAP`）、有效 SPDX 表达式的 `<project_license>`（闭源软件使用 `LicenseRef-proprietary=<协议网址>`）、`<name>`、`<summary>`、唯一的 `<developer id="..."><name>...</name></developer>`、内容分级（OARS）、`<launchable>`、发布记录 `<releases>` 与至少一张英文截图（[MetaInfo guidelines](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines)；[Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)；[Quality guidelines](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines/quality-guidelines)，核对日期：2027-01-02）。
   - 图标应为 SVG 或不少于 256×256 的正方形 PNG（[Quality guidelines](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines/quality-guidelines)，核对日期：2027-01-02）。
4. **本地构建与 lint 自检**：`appstreamcli validate` 的 **Error 和 Warning 在 Flathub 都视为致命错误**（[MetaInfo guidelines](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines)；[Submission](https://docs.flathub.org/docs/for-app-authors/submission)，核对日期：2027-01-02）：
   ```sh
   flatpak run --command=flathub-build org.flatpak.Builder --install <id>.yml
   flatpak run --command=flatpak-builder-lint org.flatpak.Builder manifest <id>.yml
   flatpak run --command=flatpak-builder-lint org.flatpak.Builder repo repo
   flatpak run --command=flatpak-builder-lint org.flatpak.Builder appstream <id>.metainfo.xml
   ```

### Lunivect 程序要注意的事项（权限、Portal、IME、音频）

- **最小权限 `finish-args`**：
  - 图形与窗口：Lunivect 原生支持 Wayland 且可回退 X11，按 Flatpak 官方规范应声明 `--socket=wayland` + `--socket=fallback-x11`（不要单独写 `--socket=x11`），加上 `--share=ipc`（X11 共享内存）与 `--device=dri`（Vulkan / OpenGL ES 硬件渲染）（[Sandbox Permissions](https://docs.flatpak.org/en/latest/sandbox-permissions.html)，核对日期：2027-01-02）。
  - 声音：需要音频输出的应用声明 `--socket=pulseaudio`（Flatpak 沙盒默认阻止宿主 PulseAudio，声明后可同时支持 PulseAudio 与 PipeWire 的 PulseAudio 兼容层；不需要声音的程序可以不加）（同上，核对日期：2027-01-02）。
  - 网络：Lunivect 框架本身不联网；只有应用自身联网时才加 `--share=network`。
  - 文件系统：**优先使用 Portal，不要申请 `--filesystem=host` 或 `--filesystem=home`**。Flathub 明确规定，只要生态内已有合适的 XDG Portal，就必须使用 Portal 而不是直接开沙盒权限（[Requirements](https://docs.flathub.org/docs/for-app-authors/requirements)；[Sandbox Permissions](https://docs.flatpak.org/en/latest/sandbox-permissions.html)，核对日期：2027-01-02）。
- **Lunivect 已内置的 XDG Portal 与 D-Bus 集成（无需额外 `--talk-name`）**：
  - Flatpak 默认会话总线策略已经放行 `org.freedesktop.portal.*`、`org.freedesktop.DBus`、`$FLATPAK_ID`（及其子名称）以及 MPRIS 名称 `org.mpris.MediaPlayer2.$FLATPAK_ID`（[Sandbox Permissions](https://docs.flatpak.org/en/latest/sandbox-permissions.html)，核对日期：2027-01-02）。
  - Lunivect 直接调用 `org.freedesktop.portal.Settings`（深浅色/高对比度/减少动画）、`org.freedesktop.portal.Trash`（回收站）、`org.freedesktop.portal.FileTransfer`（跨沙盒拖放文件），并通过 SDL3 对话框与打开链接调用 `FileChooser` / `OpenURI` Portal，均在默认策略允许范围内。
  - **后台音频与 MPRIS**：播放类程序用 `lunivect/media_controls.h` 发布 MPRIS 控制时，Lunivect 注册的总线名为 `org.mpris.MediaPlayer2.<app_id>.instance<pid>_<seq>`。在 Flatpak 中请确保 `LnvAppDesc.app_id` 与 `$FLATPAK_ID` 一致，这样不需要额外声明 `--own-name` 就能在系统锁屏/媒体栏显示曲目与按钮（[Sandbox Permissions](https://docs.flatpak.org/en/latest/sandbox-permissions.html)，核对日期：2027-01-02）。Linux 桌面端音频在窗口最小化或切到后台时默认可继续播放，无移动端后台播放限制。
- **输入法（IME）**：Lunivect 桌面端通过 SDL3 接入 Wayland `text-input-v3` 及 IBus / Fcitx。关于 Flatpak 沙盒下给第三方应用接入 IBus / Fcitx 是否还需要特定 `--talk-name` 或环境变量的统一官方规定，在本次核对的 Flatpak 沙盒权限页面中**没有查到**（该页仅提及输入法应用本身可能需要 `--socket=inherit-wayland-socket`）；提交前请在 GNOME（Wayland + IBus）与 KDE（Wayland + Fcitx5）的 Flatpak 沙盒内实测中文输入与候选窗定位。
- **全局热键**：Lunivect 的 Linux 全局热键仅实现于 X11（`hotkeys_x11.c`），Wayland 会话下不可用；不要为了热键而放弃 `--socket=wayland`。

### Flathub 常见拒绝原因

| 常见原因 | 对应规定 | 核对出处与日期 |
|---|---|---|
| 申请了宽泛的 `--filesystem=host`/`home` 等静态权限，未改用 XDG Portal | 存在可用 Portal 时强制使用 Portal；权限由 Flathub 单独审查 | [Requirements](https://docs.flathub.org/docs/for-app-authors/requirements)；[Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)（2027-01-02） |
| 使用已 EOL 的 Runtime，或把 PR 提到了 `master` 分支而非 `new-pr` | 非 EOL Runtime 要求；新应用必须提向 `new-pr` | [Requirements](https://docs.flathub.org/docs/for-app-authors/requirements)；[Submission](https://docs.flathub.org/docs/for-app-authors/submission)（2027-01-02） |
| MetaInfo 存在任何 `appstreamcli` Warning/Error（缺 OARS 分级、缺 `<releases>`、无有效 SPDX 许可、截图未镜像等） | `appstream-failed-validation` 永不豁免 | [MetaInfo guidelines](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines)；[Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)（2027-01-02） |
| App ID 格式不合规（少于 3 段、以数字开头、未验证域名所有权、文件名不匹配） | `appid-*` 系列 lint 错误，除极少数防爬虫场景外不豁免 | [Flatpak builder lint](https://docs.flathub.org/docs/for-app-authors/linter)（2027-01-02） |
| 仅对 Web 视图套壳、纯命令行工具、强绑定特定桌面环境，或使用第三方模拟器包装非原生程序 | Flathub 收录范围限制 | [Requirements](https://docs.flathub.org/docs/for-app-authors/requirements)（2027-01-02） |

---

## 13.2 AppImage

### 账户与分发特点

- **无需应用商店账户或审核**：AppImage 是由开发者自行托管分发的单文件镜像，由“运行时（runtime）”与“SquashFS 文件系统镜像（type 2）”两部分组成；用户赋予可执行权限后直接运行，运行时通过 FUSE 挂载镜像并执行入口 `AppRun`（[Architecture](https://docs.appimage.org/reference/architecture.html)，核对日期：2027-01-02）。

### 需要的文件（AppDir 结构）

最小 `AppDir` 目录结构如下（[Manual packaging](https://docs.appimage.org/packaging-guide/manual.html)，核对日期：2027-01-02）；生成 `.desktop` 与图标的方法 1.0 会带 `lnv_add_app`：

```
MyApp.AppDir/
  AppRun              入口脚本或可执行文件，配置环境变量后启动主程序
  myapp.desktop       符合 FreeDesktop Desktop Entry 规范，须通过 desktop-file-validate
  myapp.png           应用图标
  usr/bin/myapp       主可执行文件
  usr/lib/...         程序自带的非系统基础共享库（静态链接 Lunivect 时可省略）
```

然后用 `appimagetool MyApp.AppDir` 生成 `.AppImage`（同上，核对日期：2027-01-02）。

### Lunivect 程序打包 AppImage 的注意事项

- **不要硬编码 `/usr` 路径**：AppImage 挂载在随机临时目录，程序必须可重定位（`strings usr/bin/myapp | grep /usr` 检查）（[Manual packaging](https://docs.appimage.org/packaging-guide/manual.html)，核对日期：2027-01-02）。Lunivect 的资源查找应以可执行文件所在目录或 `lnv_folder_path` 为基准，随包附带 `LICENSE` 与 `THIRD_PARTY_NOTICES.txt`。
- **glibc 与基础库兼容**：Lunivect Linux 构建链接系统的 glibc 与图形/音频系统库（如 `libX11`、`libwayland-client`、`libdbus-1` 等通过动态加载或系统库提供）；为了在较老发行版上运行，应在目标支持的**最老发行版**（或对应老 glibc 容器）中编译 AppImage，且不要把 `libc.so.6`、显卡驱动（`libGL`/`libvulkan`/`libEGL`）打进 `usr/lib/`。关于 AppImage 官方推荐排除的完整基础库清单（excludelist），本次核对未打开对应仓库文件，具体清单**没有查到**。
- **FUSE 2 依赖与回退**：标准 type 2 AppImage 运行时依赖 FUSE 2.x（例如 Ubuntu 24.04 需要 `libfuse2t64`，较早的 Ubuntu/Debian 需要 `libfuse2` 且加载 `fuse` 内核模块）；在没有 FUSE 的环境（如部分容器）中，用户仍可通过 `--appimage-extract` 解包后运行（[Troubleshooting FUSE](https://docs.appimage.org/user-guide/troubleshooting/fuse.html)，核对日期：2027-01-02）。
- **桌面集成**：AppImage 本身不自动往系统菜单写文件，依赖 `AppDir` 根目录的 `.desktop` 文件配合外部集成工具或用户手动注册（[Desktop integration](https://docs.appimage.org/reference/desktop-integration.html)，核对日期：2027-01-02）。
- **IME 与后台音频**：AppImage 不在沙盒内运行，直接继承用户会话的 Wayland / X11、IBus / Fcitx 输入法及 PulseAudio / PipeWire 音频环境；只要不打包冲突的系统底层库即可正常工作。
