# 14. Android 分发：Google Play

> 本文所有外部规则均在 **2027-01-02** 核对对应官方页面，每条规则后注明出处与核对日期。官方页面未说明的细则均写“没有查到”。
> 工程搭建、AAR 接入、后台音乐服务与权限示例见[第 10 章](10-android-app.md)；生成应用清单与图标资源的方法 1.0 会带 `lnv_add_app`。

---

## 14.1 账户、费用与身份核验

- **注册费与年龄**：Google Play Console 开发者账户一次性注册费 **25 美元**，注册人须年满 18 周岁，需提供有效政府身份证件与本人名下信用卡/借记卡完成身份核验（信息无效时费用不退）（[Get started with Play Console](https://support.google.com/googleplay/android-developer/answer/6112435?hl=en)，核对日期：2027-01-02）。
- **个人账户（Personal）**：
  - 须提交法定姓名、法定地址、联系邮箱/电话与公开开发者邮箱（用一次性验证码核验），并在欧洲经济区、英国等要求地区声明交易者身份（Trader status）；若变现，商店页会展示完整地址（[Required information to create a Play Console developer account](https://support.google.com/googleplay/android-developer/answer/13628312?hl=en)，核对日期：2027-01-02）。
  - **真机核验**：发布前必须使用 Play Console 手机端 App 验证对一台 Android 设备的访问权限（[Get started with Play Console](https://support.google.com/googleplay/android-developer/answer/6112435?hl=en)，核对日期：2027-01-02）。
  - **12 人 × 14 天封闭测试（2023 年 11 月 13 日后新建的个人账户强制要求）**：应用开放至正式版（Production）前，必须在封闭测试轨道至少有 **12 名测试者连续加入满 14 天**，达标后填写测试与上线准备度问卷申请正式版权限，审核通常不超过 7 天（[App testing requirements for new personal developer accounts](https://support.google.com/googleplay/android-developer/answer/14151465?hl=en)，核对日期：2027-01-02）。
- **组织账户（Organization）**：
  - 除政府机构外必须提供免费的 **9 位 D-U-N-S 编号**（通过 Dun & Bradstreet 申请最长可能需要 30 天），Google 付款资料中的法定名称与地址必须与 Dun & Bradstreet 记录完全一致，并提供组织网站、官方企业电话与非个人域名的组织联系邮箱/公开开发者邮箱（[Required information to create a Play Console developer account](https://support.google.com/googleplay/android-developer/answer/13628312?hl=en)，核对日期：2027-01-02）。

---

## 14.2 需要的文件与技术门槛

生成清单、图标与签名配置的方法 1.0 会带 `lnv_add_app`。上架 Google Play 必须满足以下技术与合规要求：

1. **Android App Bundle（`.aab`）格式**：
   - 自 2021 年 8 月起新应用必须以 `.aab` 发布（自 2023 年 6 月起 TV 应用亦同）；不支持旧版 `.obb` 扩展文件，单次下载的压缩 APK 总大小上限为 **4 GB**（[About Android App Bundles](https://developer.android.com/guide/app-bundle)，核对日期：2027-01-02）。
2. **Play App Signing**：
   - 必须启用 Play App Signing：本地用 **Upload key** 签名 `.aab` 上传，Google Play 用托管的 **App signing key** 签发分发给用户的优化 APK。若对接 OAuth、地图等校验签名的第三方服务，必须登记 Google Play 托管的 **App signing key** 指纹而不是本地上传密钥（[Use Play App Signing](https://support.google.com/googleplay/android-developer/answer/9842756?hl=en)，核对日期：2027-01-02）。
3. **目标 API 级别（Target API level）**：
   - 自 **2026 年 8 月 31 日**起，所有新应用与应用更新必须以 **Android 16（API 36）或更高版本**为目标（Wear OS、Automotive OS 须 API 35+，Android TV / XR 须 API 34+）；存量应用须以 **Android 15（API 35）或更高版本**为目标才能在更高系统版本的新设备上被搜到（[Meet Google Play's target API level requirement](https://developer.android.com/google/play/requirements/target-sdk)，核对日期：2027-01-02）。
4. **16 KB 内存页大小支持（含原生代码强制要求）**：
   - 面向 Android 15（API 35）及更高版本的所有应用在 64 位设备上都必须支持 **16 KB 内存页**；自 **2027 年 2 月 1 日**起，不支持 16 KB 内存页的应用更新将**无法发布**（[Support 16 KB page sizes](https://developer.android.com/guide/practices/page-sizes)，核对日期：2027-01-02）。
   - 包含任何 NDK 原生库（`.so`）的应用必须保证所有 64 位 ELF 共享库按 16 KB 对齐（同上，核对日期：2027-01-02）。
5. **数据安全表单（Data safety）与隐私政策**：
   - 凡是发布到封闭测试、开放测试或正式版的应用（仅内部测试轨道除外）都必须填写 Play Console 的 **Data safety 表单**并提供**隐私政策链接**；即便应用不收集任何用户数据，也必须提交该表单并附上说明“不收集数据”的隐私政策，同时需核查集成的第三方 SDK 行为（[Provide information for Google Play's Data safety section](https://support.google.com/googleplay/android-developer/answer/10787469?hl=en)，核对日期：2027-01-02）。
6. **目标受众与家庭政策（如面向儿童）**：
   - 发布前必须在 Play Console 填写目标年龄组与 IARC 内容分级问卷；只要目标受众包含儿童，就必须遵守 Google Play Families 政策（仅限经认证的广告 SDK、禁止个性化广告、不得采集 AAID/IMEI 等设备标识，混合受众须有中性年龄筛选界面）（[Google Play Families Policies](https://support.google.com/googleplay/android-developer/answer/9893335?hl=en)，核对日期：2027-01-02）。

---

## 14.3 Lunivect 程序要注意的事项

- **16 KB 页对齐检查**：Lunivect 官方 AAR 里的 `liblunivect.so` 已按 16 KB 对齐；你自己的原生 `.so` 必须在链接参数里加上 `-Wl,-z,max-page-size=16384`，并在上传前用仓库脚本校验整个 `.aab` 或 `.apk`（见 [10.9](10-android-app.md)）：
  ```sh
  python tools/android/check_16k_alignment.py app/build/outputs/bundle/release/app-release.aab
  ```
- **目标 API 同步**：[第 10 章](10-android-app.md)的示例工程用于本地演示，上架 Google Play 时请把 `compileSdk` 与 `targetSdk` 提升至当前政策要求的 **API 36**（[Target API level requirement](https://developer.android.com/google/play/requirements/target-sdk)，核对日期：2027-01-02）；Lunivect 的 `minSdk` 为 **26**（Android 8.0）。
- **权限声明最小化**：Lunivect 的 AAR 清单默认**不包含任何 `<uses-permission>`**（仅含一个 `android:exported="false"` 的 `LnvClipProvider` 用于剪贴板图片）。需要震动、联网、麦克风等权限时再在应用自己的 `AndroidManifest.xml` 中按需声明（详见 [10.7](10-android-app.md)）。
- **后台音频与前台服务（FGS）声明**：
  - 只有在应用需要**锁屏或切后台后继续播放音视频**时，才在 `AndroidManifest.xml` 中注册 `LnvMediaPlaybackService`、`android.permission.FOREGROUND_SERVICE` 与 `android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK`（详见 [10.6](10-android-app.md)）。
  - 面向 Android 14+ 的应用一旦声明了任何前台服务类型，就必须在 Play Console 的 **App content** 页面提交**前台服务声明**，填写功能说明、选择预设用途并附上**演示视频链接**。对于 `mediaPlayback`，视频必须展示**用户主动触发**音频/视频播放；打开应用自动响起的背景音乐或游戏配乐**不符合**该权限资格（[Foreground service types](https://developer.android.com/develop/background-work/services/fgs/service-types)；[Understanding foreground service requirements](https://support.google.com/googleplay/android-developer/answer/13392821?hl=en)，核对日期：2027-01-02）。
  - **不播后台声音的程序切勿复制 10.6 节的服务和权限声明**，否则审核必然要求补交演示视频并拒审。
- **输入法（IME）与配置变更**：Lunivect 在 Android 上通过 AGDK `GameTextInput` 驱动系统软键盘与输入法组合编辑。`AndroidManifest.xml` 里主 Activity 的 `android:configChanges` 必须保留 `keyboard|keyboardHidden|orientation|screenSize|screenLayout|smallestScreenSize|uiMode`（见 [10.2](10-android-app.md)），否则旋转屏幕或切深浅色时会重建 Activity 导致正在输入的文字丢失。
- **代码混淆（R8 / `minifyEnabled true`）**：使用官方 AAR 时，AAR 自带 `proguard.txt` 保留规则（保留 `org.lunivect.**`、`com.google.androidgamesdk.**` 与 WindowInsets 相关类）；若直接编源码，必须手动加入 [10.10](10-android-app.md) 列出的 `-keep` 规则，否则发布包启动即崩溃。
- **隐私清单与第三方声明**：Lunivect 本身不收集或上传任何用户数据、不含广告或统计 SDK；请在包内随附 `LICENSE` 与 `THIRD_PARTY_NOTICES.txt`（AAR 已内置 `META-INF/THIRD_PARTY_NOTICES.txt`）。

---

## 14.4 常见拒绝原因

Google Play 帮助中心本次核对的通用拒审条目重定向到了 Families 政策页，完整的官方拒审原因总表**没有查到**；以下各项均直接对应上文已核对的强制政策：

| 常见原因 | 对应规定 | 核对出处与日期 |
|---|---|---|
| 原生 `.so` 未按 16 KB 内存页对齐 | 2027-02-01 起面向 API 35+ 的 64 位更新若不支持 16 KB 页将被阻止发布 | [Support 16 KB page sizes](https://developer.android.com/guide/practices/page-sizes)（2027-01-02） |
| `targetSdk` 低于当前要求（API 36） | 2026-08-31 起新应用和更新须 target API 36+ | [Target API level requirement](https://developer.android.com/google/play/requirements/target-sdk)（2027-01-02） |
| 声明了 `FOREGROUND_SERVICE_MEDIA_PLAYBACK` 却无真实用户触发的后台播放场景，或漏交演示视频 | Android 14+ 须在 Play Console 提交 FGS 声明与用户触发播放的演示视频 | [Foreground service requirements](https://support.google.com/googleplay/android-developer/answer/13392821?hl=en)（2027-01-02） |
| 未填 Data safety 表单、未附隐私政策，或声明与实际权限/第三方 SDK 行为不符 | 所有非内部测试轨道应用必填 Data safety 与隐私政策 | [Data safety section](https://support.google.com/googleplay/android-developer/answer/10787469?hl=en)（2027-01-02） |
| 新建个人账户未完成“12 名测试者连续 14 天封闭测试”即申请发布 | 2023-11-13 后新建个人账户强制要求 | [App testing requirements](https://support.google.com/googleplay/android-developer/answer/14151465?hl=en)（2027-01-02） |
| 面向儿童或混合受众却未遵守 Families 政策（如使用未认证广告 SDK、采集设备标识或目标年龄段填写失实） | Families Policy Requirements | [Google Play Families Policies](https://support.google.com/googleplay/android-developer/answer/9893335?hl=en)（2027-01-02） |
| 发布包用调试签名或漏加 R8 `-keep` 规则导致启动崩溃 | 须使用正式签名上传 `.aab`，发布包须在真机测试通过 | [Use Play App Signing](https://support.google.com/googleplay/android-developer/answer/9842756?hl=en)；[10.9–10.10](10-android-app.md)（2027-01-02） |
