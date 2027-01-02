# 12. macOS 分发：Mac App Store 与公证（Notarization）

> 本文所有外部规则均在 **2027-01-02** 核对对应官方页面，每条规则后注明出处与核对日期。官方页面未说明的细则均写“没有查到”。
> 工程里生成 `.app` 束、`Info.plist`、图标与权限文件的方法，1.0 会带 `lnv_add_app`。

macOS 应用有两条官方分发路径：**Mac App Store**（强制启用 App Sandbox 并通过 App Review）与**商店外自行分发**（使用 Developer ID 签名、启用 Hardened Runtime 并完成 Apple 公证，以通过 Gatekeeper 检查）（[Distributing macOS apps](https://developer.apple.com/macos/distribution/)，核对日期：2027-01-02）。Lunivect 在 macOS 上最低支持 **macOS 12.0**，图形后端为 Metal。

---

## 12.1 账户与费用

- **Apple Developer Program**：无论走 Mac App Store 还是 Developer ID 公证，都需要加入 Apple Developer Program，年费 **99 美元**（[Enroll in the Apple Developer Program](https://developer.apple.com/programs/enroll/)，核对日期：2027-01-02）。
- **个人（Individual）**：需要开启双重认证（2FA）的 Apple Account，并达到所在地区法定成年年龄（同上，核对日期：2027-01-02）。
- **组织（Organization）**：须为能与 Apple 签订协议的合法实体（不接受 DBA、别名或分支机构）；除政府机构外必须具备 **9 位 D-U-N-S 编号**、关联到组织域名的工作邮箱与可公开访问的官方网站（同上，核对日期：2027-01-02）。

---

## 12.2 商店外分发：Developer ID 与公证（Notarization）

### 必备前提与文件

公证不是人工 App Review，而是 Apple 的自动化恶意软件扫描服务；公证通过后，Gatekeeper 会根据在线或装订（stapled）的票据放行软件（[Notarizing macOS software before distribution](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)，核对日期：2027-01-02）。从 macOS 10.15 起，2019 年 6 月 1 日之后构建并商店外分发的软件必须完成公证才能默认运行（同上，核对日期：2027-01-02）。

签名与提交必须同时满足以下条件（同上，核对日期：2027-01-02）：

1. **证书**：使用 **Developer ID Application**（或安装包用 Developer ID Installer）证书签名，不能用 Mac Distribution、Apple Developer、本地开发或 ad-hoc 证书。
2. **启用 Hardened Runtime**：所有可执行目标必须启用 Hardened Runtime（`codesign --options runtime`）。共享库、框架和进程内插件继承宿主可执行文件的权限，不能独立声明 entitlements（[Hardened Runtime](https://developer.apple.com/documentation/security/hardened-runtime)，核对日期：2027-01-02）。
3. **安全时间戳**：签名必须带安全时间戳（`codesign --timestamp`，Xcode 导出流程默认包含）。
4. **禁止调试权限**：不得包含值为 `true` 的 `com.apple.security.get-task-allow`。
5. **合法 entitlements XML**：如有权限文件，须为格式正确的 ASCII 编码 XML；未启用的布尔项默认即 `false`，签名时只应写入值为 `true` 的项（[Hardened Runtime](https://developer.apple.com/documentation/security/hardened-runtime)，核对日期：2027-01-02）。

### 命令行公证与装订步骤

Apple 公证服务已于 2023 年 11 月 1 日起停止接受 `altool` 及 Xcode 13 及更早版本的上传，命令行必须使用 `xcrun notarytool`（[Customizing the notarization workflow](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow)，核对日期：2027-01-02）：

1. **保存凭据到钥匙串**（App Store Connect 账号开启 2FA，需使用 App 专用密码）：
   ```sh
   xcrun notarytool store-credentials "notarytool-profile"
   ```
2. **提交并等待结果**（支持 `.zip`、`.dmg`、`.pkg`；通常在 1 小时内完成）：
   ```sh
   xcrun notarytool submit MyApp.zip --keychain-profile "notarytool-profile" --wait
   ```
3. **下载审查日志**（即便成功也建议查看其中的警告）：
   ```sh
   xcrun notarytool log <submission-id> --keychain-profile "notarytool-profile" notary_log.json
   ```
4. **装订票据（Stapling）**：让离线设备也能验证通过。**不能**直接对 `.zip` 装订，应先对 `.app` / `.dmg` / `.pkg` 装订，再重新打分发压缩包（同上，核对日期：2027-01-02）：
   ```sh
   xcrun stapler staple "MyApp.app"
   ```

应用束与图标的生成方式 1.0 会带 `lnv_add_app`。

---

## 12.3 Mac App Store

### 额外硬性要求

通过 Mac App Store 分发除常规 App Review Guidelines 外，必须遵守以下 macOS 专属条款：

- **强制启用 App Sandbox**：在目标上启用 App Sandbox（`com.apple.security.app-sandbox = true`），所有受保护资源访问都必须通过对应 entitlement 申请（[App Sandbox](https://developer.apple.com/documentation/security/app-sandbox)；[App Review Guidelines §2.4.5(i)](https://developer.apple.com/app-store/review/guidelines/)，核对日期：2027-01-02）。关于 App Sandbox 文件访问子文档中各项用户自选文件 entitlement 键名的精确列表，本次核对中该 DocC 子页面返回 404，具体键名细节**没有查到**，请在 Xcode 的 Capabilities 面板勾选对应项或直接查阅 Xcode 内置文档。
- **单一自包含应用束**：必须用 Xcode 提供的工具打包并提交，禁止第三方安装程序，不得向共享位置安装代码或资源，所有语言本地化须打包在同一应用束中（[App Review Guidelines §2.4.5(ii)、(ix)](https://developer.apple.com/app-store/review/guidelines/)，核对日期：2027-01-02）。
- **不得去除隔离扩展属性前就上传**：自 **2025 年 2 月 18 日**起，上传到 TestFlight 和 Mac App Store 的 macOS 应用束内**任何文件都不得携带 `com.apple.quarantine` 扩展属性**，提交前需确保清除（[Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)，核对日期：2027-01-02）。
- **禁止自更新、提权与自启动**：
  - 只能通过 Mac App Store 分发更新，不允许内置自更新机制（§2.4.5(vii)）。
  - 不得请求 root 提权或使用 `setuid`（§2.4.5(v)）。
  - 不得未经用户同意在开机/登录时自启、退出后留存后台进程，或自动往 Dock / 桌面添加图标（§2.4.5(iii)）。
  - 不得在启动时弹出许可密钥输入界面或自建防拷贝机制（§2.4.5(vi)）。
  - 不得下载独立应用、内核扩展或额外可执行代码来改变审核时看到的功能（§2.4.5(iv)）。
- **商店页面必填项**：App Store Connect 里的隐私政策链接、App 隐私详情（Privacy Nutrition Label）和年龄分级问卷（自 2026 年 1 月 31 日起已更新为新问卷）均为提交必填项（[Submitting to the App Store](https://developer.apple.com/app-store/submitting/)；[Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)，核对日期：2027-01-02）。

---

## 12.4 Lunivect 程序要注意的事项

- **隐私清单（`PrivacyInfo.xcprivacy`）**：
  - Apple 文档写明：`PrivacyInfo.xcprivacy` 中的**数据收集声明适用于所有平台**（含 macOS），而 Required Reason API 声明的要求范围列明为 iOS、iPadOS、tvOS、visionOS 和 watchOS（[Privacy manifest files](https://developer.apple.com/documentation/bundleresources/privacy-manifest-files)，核对日期：2027-01-02）。
  - Lunivect 自身不跟踪用户、不联网、不收集数据；若你的 macOS 程序收集任何用户数据或集成第三方 SDK，须在应用的 `PrivacyInfo.xcprivacy` 与 App Store Connect 隐私详情中如实声明。
- **权限与沙盒（Mac App Store）**：
  - **文件对话框**：Lunivect 的 `lnv_platform_show_file_dialog` 在 macOS 上走系统原生 `NSOpenPanel` / `NSSavePanel`，符合沙盒通过系统选择器授权文件的模型；需要在沙盒 entitlements 中开启对应的用户自选文件读写能力。
  - **音频与设备**：Lunivect 通过 CoreAudio 播放声音；普通音频输出不需要麦克风权限，只有应用自己录音时才需声明音频输入 entitlement 并在 `Info.plist` 中写明 `NSMicrophoneUsageDescription`。
  - **全局热键**：`lnv_platform_hotkeys_set` 在 macOS 上使用 Carbon `RegisterEventHotKey`（不需要输入监控权限）；在 Mac App Store 沙盒下是否受限，请在实际签名并开启 App Sandbox 后实测验证（官方文档未单独说明该 API 的沙盒行为，**没有查到**）。
  - **网络**：Lunivect 本身不发起网络请求；若你的业务代码联网，Mac App Store 沙盒需勾选 Outgoing Connections（Client）。
- **输入法（IME）**：Lunivect 桌面端通过 SDL3 接入 Cocoa `NSTextInputClient`，聚焦输入框时自动向系统上报候选框位置，中文/日文/韩文组合输入与按键长按选音标均可工作，不需要额外权限。
- **后台音频与系统媒体控制**：macOS 桌面程序在窗口最小化或切到后台时默认可继续通过 CoreAudio 播放音频，不需要 iOS 的 `UIBackgroundModes`。通过 `lunivect/media_controls.h` 接入的 `MPNowPlayingInfoCenter` / `MPRemoteCommandCenter` 会在控制中心与键盘媒体键生效。
- **图形与最低系统版本**：Lunivect macOS 构建预设（`macos-clang-release`）设定的最低系统版本为 **macOS 12.0**，使用 Metal 渲染，不包含已弃用的 OpenGL / Java 运行时依赖，符合 §2.4.5(viii) 要求。
- **打包第三方声明**：分发包内应附带 `LICENSE` 与 `THIRD_PARTY_NOTICES.txt`；若使用动态库分发，确认 `.dylib` 与主程序使用同一 Developer ID 证书签名并启用 Hardened Runtime，以便公证扫描通过。

---

## 12.5 常见拒绝 / 公证失败原因

| 渠道 | 常见原因 | 对应规定 | 核对出处与日期 |
|---|---|---|---|
| 公证 | 未使用 Developer ID 证书、漏开 Hardened Runtime、漏加安全时间戳或残留 `com.apple.security.get-task-allow = true` | 公证必备条件 | [Notarizing macOS software](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)（2027-01-02） |
| 公证 | 仍调用已停用的 `altool`，或直接对 `.zip` 运行 `stapler` | 须改用 `notarytool`；应先对 `.app`/`.dmg`/`.pkg` 装订再打包 | [Customizing the notarization workflow](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow)（2027-01-02） |
| Mac App Store | 未启用 App Sandbox，或直接读写容器外未授权路径 | §2.4.5(i) | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| Mac App Store | 应用束内残留 `com.apple.quarantine` 扩展属性 | 2025-02-18 起拒绝上传 | [Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)（2027-01-02） |
| Mac App Store | 内置自更新检查/下载器、启动弹窗要激活码，或使用私有 API | §2.4.5(iv)、(vi)、(vii)、§2.5.1 | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| Mac App Store | 缺少隐私政策链接、未完成新年龄分级问卷、应用不完整或审核崩溃 | §2.1、§2.3.6、§5.1.1 | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)；[Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)（2027-01-02） |
