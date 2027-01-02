# 11. Windows 分发：Microsoft Store 与 winget

> 本文所有外部规则均在 **2027-01-02** 核对对应官方页面，每条规则后注明出处与核对日期。官方页面未说明的细则均写“没有查到”。
> 工程里生成应用清单、图标与安装包元数据的方法，1.0 会带 `lnv_add_app`。

Windows 上最常见的两条正式分发渠道是 **Microsoft Store**（MSIX 或传统 MSI/EXE）和 **Windows Package Manager（winget）社区仓库**。Lunivect 桌面程序在 Windows 上支持 x64 与 ARM64，图形后端为 D3D11（默认）、D3D12 与 Vulkan，全部第三方组件均为宽松许可（完整列表在发行包里的 `THIRD_PARTY_NOTICES.txt`，不含 GPL/LGPL 代码）。

---

## 11.1 Microsoft Store

### 账户与注册

- **账户类型与费用**：Partner Center 提供个人账户（Individual）与公司账户（Company）两种类型；通过官方新入口 `storedeveloper.microsoft.com` 首次注册时，两种账户均**无注册费**。个人账户注册完成后**不能**直接转为公司账户，需要另建公司账户（[Steps to open a developer account](https://learn.microsoft.com/en-us/windows/apps/publish/partner-center/open-a-developer-account)，核对日期：2027-01-02）。
- **谁必须用公司账户**：组织、企业或以商业/职业身份发布应用的个人，以及主功能需要用户提供金融账户信息（银行卡、信用卡、税号、加密货币私钥或交易所凭据等）或应用/发布者名称会让合理消费者误认为企业实体的应用，必须使用公司账户（[Microsoft Store Policies §10.8.3、§10.14](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。
- **身份核验**：
  - 个人账户必须使用个人 Microsoft Account（MSA，不支持 Entra ID），并提交政府签发的有效身份证件与实时自拍（[Steps to open a developer account](https://learn.microsoft.com/en-us/windows/apps/publish/partner-center/open-a-developer-account)，核对日期：2027-01-02）。
  - 公司账户可用个人 MSA 或 Microsoft Entra ID 工作账号，须通过 9 位 D-U-N-S 编号（推荐，可自动核验）或官方工商注册/税务文件核验，并提供与公司域名一致的工作邮箱；人工核验通常需要 2–5 个工作日（同上，核对日期：2027-01-02）。

### 需要的文件与两种打包方式

Microsoft Store 接受两种打包方式，生成清单与图标资源的方法 1.0 会带 `lnv_add_app`：

1. **MSIX / MSIXBundle / MSIXUpload（官方推荐）**：
   - 支持 `.msix`、`.msixbundle`、`.msixupload`（以及 `.appx`/`.appxbundle`/`.appxupload`）；单包或单 bundle 上限 **25 GB**，块映射哈希必须用 SHA2-256（[App package requirements for MSIX app](https://learn.microsoft.com/en-us/windows/apps/publish/publish-your-app/msix/app-package-requirements)，核对日期：2027-01-02）。
   - 版本号为四段整数，**第四段必须留为 `0`**（保留给商店使用），第一段不能为 `0`，各段范围为 `0..65535`（同上，核对日期：2027-01-02）。
   - **代码签名**：提交给 Microsoft Store 的 MSIX/AppX **不需要**自购受信任 CA 证书；通过认证后，商店会用微软证书重新签名并提供 CDN 托管。若脱离商店做侧载或企业分发，仍需使用自己的代码签名证书（同上，核对日期：2027-01-02）。
   - `.msixupload` 可包含 `.appxsym`（压缩后的公共 `.pdb` 符号），供 Partner Center 收集崩溃分析（同上，核对日期：2027-01-02）。
   - **本地预检**：提交前用 Windows SDK 自带的 **Windows App Certification Kit（WACK）** 在交互用户会话中本地验证，也支持命令行 `appcert.exe reset` + `appcert.exe test -appxpackagepath <包路径> -reportoutputpath <报告>`（[Windows App Certification Kit](https://learn.microsoft.com/en-us/windows/uwp/debug-test-perf/windows-app-certification-kit)，核对日期：2027-01-02）。
2. **传统 Win32 安装程序（MSI / EXE）**：
   - 仅限**非游戏**且仅面向 PC 设备；在 Partner Center 提供一个指向独立离线安装包（`.msi` 或 `.exe`）的 **HTTPS 版本化直链**，不能是运行时再下载主体的在线安装器（web stub）（[Microsoft Store Policies §10.2.9](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)；[App package requirements for MSI/EXE app](https://learn.microsoft.com/en-us/windows/apps/publish/publish-your-app/msi/app-package-requirements)，核对日期：2027-01-02）。
   - **必须自行签名**：商店**不会**重签 MSI/EXE；安装包本身及其包含的所有 PE 文件（`.exe`/`.dll`）都必须使用链接到 Microsoft Trusted Root Program 内 CA 的有效代码签名证书进行 Authenticode 签名（[Microsoft Store Policies §10.2.9](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。
   - 必须支持**静默安装**（不弹出安装界面，允许 UAC 提示）；同一版本链接提交后不得替换文件，更新时提交新的版本化 URL（同上，核对日期：2027-01-02）。

所有提交都必须填写 **IARC 年龄分级问卷**（[Microsoft Store Policies §11.11.1](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。

### Lunivect 程序要注意的事项

- **隐私政策必填**：微软政策 §10.5.1 明确规定，“天生能够访问个人信息的产物类型必须始终提供隐私政策，包括但不限于 **Desktop Bridge（打包桌面应用）和 Win32 产品**”（[Microsoft Store Policies §10.5.1](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。即使你的 Lunivect 程序不收集任何用户数据、完全不联网，也必须在 Partner Center 填入可访问的隐私政策链接并如实说明“不收集任何个人数据”。
- **能力声明（Capabilities）**：打包为桌面桥（MSIX / full-trust）的原生程序在中等完整性级别下运行，与 AppContainer 中的 UWP 应用所需声明的能力不同；只声明程序真实用到的能力，不得越权或绕过系统权限检查（[App capability declarations](https://learn.microsoft.com/en-us/windows/uwp/packaging/app-capability-declarations)；[Microsoft Store Policies §10.6](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。关于受限能力（如 `runFullTrust`）审批流程的具体表单细则，本次核对未打开其子页面，具体条目**没有查到**，提交前请直接查阅上述页面的 Restricted capabilities 链接。
- **输入法（IME）**：Lunivect 桌面端通过 SDL3 接入 Windows 输入法，输入框获得焦点时自动调用 `SDL_StartTextInput` 与 `SDL_SetTextInputArea` 汇报候选框位置；不需要额外清单权限。在 MSIX 环境下建议实测中文/日文/韩文输入法及高 DPI（150% / 200%）下的候选窗定位。
- **后台音频与系统媒体控制**：Lunivect 在 Windows 上通过 WASAPI 输出音频，通过 `ISystemMediaTransportControls`（SMTC）响应系统音量浮层与锁屏媒体键。桌面 Win32 / full-trust 打包应用后台播放音频不需要 UWP 专属的 `backgroundMediaPlayback` 能力声明。
- **文件与卸载清理**：如果使用传统 MSI/EXE，必须支持在“设置 → 应用”里干净卸载（[Microsoft Store Policies §10.2.7](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。应用配置与缓存通过 `lnv_folder_path` 写入标准用户目录，不要把可写文件写进安装目录（`Program Files` 或只读的 MSIX 包目录）。
- **第三方声明**：随包分发 `THIRD_PARTY_NOTICES.txt` 与 `LICENSE`。
- **架构与硬件兼容**：同时构建 x64 与 ARM64 时，优先打进同一个 `.msixbundle`；程序在不支持的硬件上启动失败时应给出清晰说明，不能静默崩溃（[Microsoft Store Policies §10.4.1、§10.4.2](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)，核对日期：2027-01-02）。

### 常见拒绝原因

| 常见原因 | 对应规定 | 核对出处与日期 |
|---|---|---|
| Desktop Bridge / Win32 应用未填隐私政策链接 | §10.5.1：此类应用强制要求提供隐私政策 URL | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)（2027-01-02） |
| MSI/EXE 未签名、内含未签名 DLL、非静默安装或使用在线下载器 | §10.2.9：要求离线独立包、全 PE 签名、静默安装、不可变版本化 HTTPS URL | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)（2027-01-02） |
| 依赖未声明的外部运行时/驱动或未说明的登录测试账号 | §10.2.4、§10.3.1：须在描述开头声明外部依赖，在认证备注提供可登录演示账号 | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)（2027-01-02） |
| 声明了与功能无关的能力，或未通过 WACK 检测 | §10.6 及 MSIX 要求：须先通过 WACK 检验并仅声明必要能力 | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)；[WACK](https://learn.microsoft.com/en-us/windows/uwp/debug-test-perf/windows-app-certification-kit)（2027-01-02） |
| 应使用公司账户却用个人账户（如涉及金融信息或以公司名义发布） | §10.8.3、§10.14 | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)（2027-01-02） |
| 搜索词超过 7 个、含价格或竞品名称，或元数据未按声明语言本地化 | §10.1.3、§10.7 | [Microsoft Store Policies](https://learn.microsoft.com/en-us/windows/apps/publish/store-policies)（2027-01-02） |

---

## 11.2 winget（Windows Package Manager 社区仓库）

### 账户与提交流程

- **所需账户**：仅需一个 GitHub 账号；向 `microsoft/winget-pkgs` 仓库提 Pull Request，首次提交需要签署 Microsoft Contributor License Agreement（CLA），不收费（[Manifest Validation §01](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
- **常用生成工具**：可用 `winget install wingetcreate` 安装 WinGetCreate，执行 `wingetcreate new` 交互生成多文件清单并自动提 PR，或在本地先用 `winget validate --manifest <目录>` 与 `winget install --manifest <目录>` 自检（[Create your package manifest](https://learn.microsoft.com/en-us/windows/package-manager/package/manifest)；[Manifest Validation §02、§08](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。安装包本身的生成方法 1.0 会带 `lnv_add_app`。

### 需要的文件与核心规则

- **必须用多文件 YAML 清单**：社区仓库**禁止**使用单文件清单（`ManifestType: singleton`）。每个版本至少包含 3 个文件，按首字母分区放在 `manifests/<首字母>/<Publisher>/<Package>/<Version>/` 下（[Community Repository Policies](https://github.com/microsoft/winget-pkgs/blob/master/doc/Policies.md)；[Create your package manifest](https://learn.microsoft.com/en-us/windows/package-manager/package/manifest)，核对日期：2027-01-02）：
  1. `<Publisher>.<Package>.yaml`（`ManifestType: version`）
  2. `<Publisher>.<Package>.locale.<DefaultLocale>.yaml`（`ManifestType: defaultLocale`，含许可证、主页、简介等）
  3. `<Publisher>.<Package>.installer.yaml`（`ManifestType: installer`，含各架构的 `InstallerUrl` 与 `InstallerSha256`）
  4. 可选的额外语言文件 `<Publisher>.<Package>.locale.<Locale>.yaml`（`ManifestType: locale`）。
- **一个 PR 只改一个包的一个版本**，且不能混入非清单文件（[Manifest Validation §01](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
- **支持的安装程序类型**：`msix`、`appx`、`msi`、`.exe` 安装器（含 `inno`、`nullsoft`、`wix`、`burn`、`portable` 等），以及包含上述安装器的 `.zip`；**明文禁止**使用 `.bat`、`.ps1` 等脚本作为安装器（[Community Repository Policies](https://github.com/microsoft/winget-pkgs/blob/master/doc/Policies.md)；[Manifest Validation §08](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
- **静默安装与权限声明**：默认安装方式是“带进度条的静默安装”，全程不得需要人工点击；若安装器需要写入 `Program Files` 或 `HKLM` 等需要管理员权限的位置，必须在清单中声明 `ElevationRequirement: elevationRequired`，否则自动化检验以普通非提权用户运行时会失败（[Community Repository Policies](https://github.com/microsoft/winget-pkgs/blob/master/doc/Policies.md)；[Manifest Validation §08](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
- **官方直链与版本化 URL**：`InstallerUrl` 必须使用 HTTPS、来自发布者官方网站可追踪到的官方源（如发布者的官网或官方 GitHub Releases），不能使用短链接、第三方镜像站或内容会变动的“固定 latest 链接”（vanity URL），否则会触发哈希不匹配或域名校验失败（[Community Repository Policies](https://github.com/microsoft/winget-pkgs/blob/master/doc/Policies.md)；[Manifest Validation §03、§04](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
- **目录与注册表匹配**：`PackageName`、`Publisher` 及 `AppsAndFeaturesEntries` 里的 `DisplayVersion` 应与安装后写入“添加或删除程序”（ARP）注册表的项一致，否则会导致目录版本区间冲突或 `winget upgrade` 识别异常（[Create your package manifest](https://learn.microsoft.com/en-us/windows/package-manager/package/manifest)；[Manifest Validation §06](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。

### 常见拒绝 / 检验失败原因（10 步自动校验）

`microsoft/winget-pkgs` 的 GitHub App 会按顺序跑 10 步校验，任一步失败都会阻断合并（[Manifest Validation](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）：

1. **使用 `singleton` 清单、路径大小写与 `PackageIdentifier` 不一致或漏写 `$schema` 头**（第 2 步 `Manifest-Validation-Error`）。
2. **使用非 HTTPS、短链接、第三方镜像或会变动的 latest URL**（第 3、4、7 步 `Validation-Domain` / `Error-Hash-Mismatch`）。
3. **杀毒扫描或 PUA（潜在不受欢迎程序）命中**：一旦被任何扫描引擎判为 PUA，无论程序是否合法都**不予收录**；误报需先向 Microsoft Defender（`https://www.microsoft.com/wdsi/filesubmission`）提交申诉，解除后再让审核员重新运行校验（[Community Repository Policies](https://github.com/microsoft/winget-pkgs/blob/master/doc/Policies.md)；[Manifest Validation §07](https://github.com/microsoft/winget-pkgs/blob/master/doc/Validation.md)，核对日期：2027-01-02）。
4. **未正确填写 `InstallerType` / 静默参数 / `ElevationRequirement`**，导致测试沙箱里卡在安装弹窗或 UAC，或漏声明 VC++ 运行时依赖（第 8 步 Installation Validation）。
5. **`DisplayVersion` 与历史版本的区间重叠**（第 6 步 `Manifest-AppsAndFeaturesVersion-Error`）。
6. **未签 CLA**（PR 被打 `Needs-CLA` 标签，无法合并）。
