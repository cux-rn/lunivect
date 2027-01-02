# 15. iOS / iPadOS 分发：App Store

> 本文所有外部规则均在 **2027-01-02** 核对对应官方页面，每条规则后注明出处与核对日期。官方页面未说明的细则均写“没有查到”。
> 工程搭建、Swift 包接入、后台音频与隐私清单配置见[第 8 章](08-ios.md)和[第 9 章](09-ios-app.md)；生成 `Info.plist`、图标与打包配置的方法 1.0 会带 `lnv_add_app`。

---

## 15.1 账户、费用与测试渠道

- **Apple Developer Program**：上架 App Store 与使用 TestFlight 均需要加入 Apple Developer Program，年费 **99 美元**；个人账号需要开启双重认证（2FA）的 Apple Account 且达到法定成年年龄，组织账号需要合法实体身份、**9 位 D-U-N-S 编号**（政府机构除外）、组织域名邮箱与公开网站（[Enroll in the Apple Developer Program](https://developer.apple.com/programs/enroll/)，核对日期：2027-01-02）。
- **TestFlight 内测与公测**：
  - 最多可同时分发 100 个构建版本，单个测试者最多在 30 台设备上测试。
  - **内部测试**：最多 100 名团队成员（Account Holder / Admin / App Manager / Developer / Marketing），无需经过 Beta 审核即可自动推送。
  - **外部测试**：最多 10,000 名外部测试者（邮箱或公开链接邀请），**首个构建须通过 Beta App Review** 并填写 Beta 应用描述与审核信息（[TestFlight](https://developer.apple.com/testflight/)，核对日期：2027-01-02）。

---

## 15.2 SDK 版本与 App Store Connect 必备文件

生成 `Info.plist`、应用图标与打包配置的方法 1.0 会带 `lnv_add_app`。提交到 App Store Connect 前需满足：

1. **Xcode 与 iOS SDK 最低要求**：
   - 自 **2026 年 4 月 28 日**起，上传到 App Store Connect 的构建必须使用 **Xcode 26 及以上版本**与 **iOS / iPadOS 26 SDK** 构建；自 **2026 年 9 月 9 日**起，最低部署目标（Deployment Target）须为 **iOS 13 或更高**（[Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)，核对日期：2027-01-02）。
   - 自 **2027 年 4 月**起，上传的 iOS / iPadOS 应用必须使用 **Xcode 27 与 iOS & iPadOS 27 SDK 及以上**构建，且最低部署目标须为 **iOS 15 或更高**（[Submitting to the App Store](https://developer.apple.com/app-store/submitting/)，核对日期：2027-01-02）。Lunivect iOS 的最低部署目标本来就是 **iOS 15.0**。
2. **App Store Connect 产品页与合规表单**：
   - 必须提供**隐私政策链接**（商店元数据中和应用内部容易找到的位置均须提供）（[App Review Guidelines §5.1.1(i)](https://developer.apple.com/app-store/review/guidelines/)，核对日期：2027-01-02）。
   - 必须填写 **App 隐私详情（Privacy Nutrition Label）**（涵盖你自己的代码和所有第三方 SDK）以及更新后的**年龄分级问卷**（2026 年 1 月 31 日起未完成新问卷会阻断提交）（[Submitting to the App Store](https://developer.apple.com/app-store/submitting/)；[Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)，核对日期：2027-01-02）。
   - 若支持无障碍功能（Lunivect 内置控件已支持 VoiceOver 与动态字体大小，见 [8.10](08-ios.md)、[8.12](08-ios.md)），可在 App Store Connect 中勾选 **Accessibility Nutrition Label**（[Submitting to the App Store](https://developer.apple.com/app-store/submitting/)，核对日期：2027-01-02）。
   - 若应用需要登录，必须在审核备注中提供可用的演示账号，且后端服务在审核期间保持可用（[App Review Guidelines §2.1](https://developer.apple.com/app-store/review/guidelines/)，核对日期：2027-01-02）。
3. **归档签名与上传**：通过 Xcode Archive（使用 Apple Distribution 证书与 App Store 发布配置文件）上传至 App Store Connect。

---

## 15.3 Lunivect 程序要注意的事项

- **隐私清单（`PrivacyInfo.xcprivacy`）**：
  - Apple 要求所有 iOS / iPadOS 应用及其集成的第三方 SDK 通过名为 `PrivacyInfo.xcprivacy` 的属性列表，声明收集的数据类型以及所使用的 **Required Reason API** 及批准理由；必须加入目标的 Resources 才能被 Xcode 汇总进隐私报告（[Privacy manifest files](https://developer.apple.com/documentation/bundleresources/privacy-manifest-files)；[Describing use of required reason API](https://developer.apple.com/documentation/bundleresources/describing-use-of-required-reason-api)，核对日期：2027-01-02）。
  - **Lunivect 的 Swift 包已经自带各模块的 `PrivacyInfo.xcprivacy`**（`Lunivect` 声明文件时间戳 `C617.1` / `0A2A.1`；`LunivectAudio` 声明系统启动时间 `35F9.1`；`LunivectMedia` 声明文件时间戳 `0A2A.1`；均声明不跟踪、不收集数据），使用 Swift 包接入时自动随包打入应用（详见 [9.9](09-ios-app.md)）。
  - **调用 `lnv_fs_disk_space` 时必须自己补写**：磁盘剩余空间的用途取决于你的业务，所以 Lunivect 不替你声明。若程序调用了 `lnv_fs_disk_space`，必须在应用自己的 `PrivacyInfo.xcprivacy` 中添加 `NSPrivacyAccessedAPICategoryDiskSpace` 及理由 `E174.1`（写入前检查空间）或 `85F4.1`（向用户展示空间）；未调用则因死代码裁剪不会编入二进制，无需声明（详见 [9.9](09-ios-app.md)）。
  - **不用 Swift 包而直接拖 `.xcframework` 时**，必须把 `Sources/` 下对应模块的 `PrivacyInfo.xcprivacy` 合并进应用的隐私清单（见 [9.10](09-ios-app.md)）。
  - **提交前自动核对**：运行仓库校验脚本并检查 Xcode Organizer 的 **Generate Privacy Report**：
    ```sh
    python3 tools/ios/privacy.py $(find "$APP" -name PrivacyInfo.xcprivacy | sed 's/^/--manifest /') "$APP/$EXEC"
    ```
- **后台音频（`UIBackgroundModes: audio`）**：
  - Apple 审核指南 §2.5.4 明确规定：后台服务**只能用于其预期用途**（如音频播放、VoIP、定位等）（[App Review Guidelines §2.5.4](https://developer.apple.com/app-store/review/guidelines/)；[UIBackgroundModes](https://developer.apple.com/documentation/bundleresources/information-property-list/uibackgroundmodes)，核对日期：2027-01-02）。
  - 只有真正提供锁屏/后台音视频播放的应用，才在 `Info.plist` 中声明 `UIBackgroundModes = [audio]` 并将音频会话设为 `LNV_AUDIO_SESSION_PLAYBACK`（见 [8.11](08-ios.md)、[9.8](09-ios-app.md)）。**非音频播放应用切勿声明该键**，否则会被拒审。
- **权限说明字符串（Purpose Strings）**：
  - 权限遵循最小化原则，只在核心功能需要时请求，且 `Info.plist` 中的用途说明必须清晰完整；优先使用系统自带的选择器（[App Review Guidelines §5.1.1(ii)、(iii)](https://developer.apple.com/app-store/review/guidelines/)，核对日期：2027-01-02）。
  - Lunivect 打开/保存文件走系统文件选择器（支持“文件”App 和 iCloud 文稿，满足 §2.5.15），不需要额外照片/存储权限；只有使用 `LNV_AUDIO_SESSION_RECORD` 或麦克风时才需要 `NSMicrophoneUsageDescription`（缺少该键时系统会直接中止进程，见 [8.11](08-ios.md)）。
- **剪贴板提示**：iOS 在程序读取来自其他应用的剪贴板内容时会弹出“允许粘贴”系统提示；只在用户明确点击“粘贴”时读取，不要在启动或切回前台时主动读剪贴板（详见 [8.7](08-ios.md)）。
- **输入法（IME）**：Lunivect 在 iOS 上通过 `UIKeyInput` / `UITextInput`（`ios_keyboard.m`）接入系统软键盘、中文/日文/韩文组合输入与 VoiceOver 逐字朗读，不需要额外权限。
- **`Info.plist` 必备显示与生命周期键**：必须包含 `UILaunchScreen`（缺省会导致画面居中四周黑边）、`UIApplicationSceneManifest`、`UIDeviceFamily`（同时支持 iPad 时填 `1` 和 `2`，并声明四方向支持以兼容 iPad 分屏）、`CADisableMinimumFrameDurationOnPhone`（120 Hz ProMotion）、`UIApplicationSupportsIndirectInputEvents`（iPad 鼠标/触控板）（详见 [8.4](08-ios.md)）。
- **IPv6 与第三方声明**：联网应用须在纯 IPv6 网络下正常工作（§2.5.5）；同时保留包内的 `LICENSE` 与 `THIRD_PARTY_NOTICES.txt`。
- **iOS 应用默认上架 Apple Silicon Mac / Vision Pro**：App Store Connect 默认会将兼容的 iOS / iPadOS 应用自动发布到 Apple Silicon Mac 与 Apple Vision Pro 商店；如果应用只面向手机/平板，记得在 App Store Connect 的可用性设置里手动关闭（[Submitting to the App Store](https://developer.apple.com/app-store/submitting/)，核对日期：2027-01-02）。

---

## 15.4 常见拒绝原因

| 常见原因 | 对应条款 | 核对出处与日期 |
|---|---|---|
| 崩溃、占位文案、失效链接、缺少可用演示账号或缺少必需 `Info.plist` 键导致显示异常 | §2.1（App Completeness） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 截图不是实际运行界面、元数据或年龄分级与实际不符、提及竞品平台名称/图标 | §2.3（Accurate Metadata） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 声明 `UIBackgroundModes: audio` 却没有真实持续音频播放功能 | §2.5.4（Multitasking） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 使用私有 API、动态下载可执行代码、未适配纯 IPv6 网络，或支持选文件却不支持“文件”App / iCloud 文稿 | §2.5.1、§2.5.2、§2.5.5、§2.5.15 | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 解锁数字功能未走 Apple 内购（IAP），或使用了不符合规则的外部支付引导 | §3.1.1（In-App Purchase） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 功能过于单薄（仅网页套壳或缺少实质交互价值） | §4.2（Minimum Functionality） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 缺少应用内或商店页隐私政策链接、未填 Privacy Nutrition Label、权限用途说明含糊，或漏写 `PrivacyInfo.xcprivacy` 的 Required Reason API 声明（如调用 `lnv_fs_disk_space` 未声明 `DiskSpace`） | §5.1.1；Privacy manifest files | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)；[Privacy manifest files](https://developer.apple.com/documentation/bundleresources/privacy-manifest-files)（2027-01-02） |
| 集成第三方社交登录却未提供满足最小隐私要求的等效登录方式（如 Sign in with Apple） | §4.8（Login Services） | [App Review Guidelines](https://developer.apple.com/app-store/review/guidelines/)（2027-01-02） |
| 使用过旧的 Xcode / iOS SDK 构建，或未完成新年龄分级问卷 | Upcoming Requirements / Submitting | [Upcoming Requirements](https://developer.apple.com/support/upcoming-requirements/)；[Submitting](https://developer.apple.com/app-store/submitting/)（2027-01-02） |
