# Lunivect 品牌规范（Brand Guidelines）

> 状态：**Phase 0 草案 v0.1**（2026-12-01）。名称 "Lunivect" 为暂定正式品牌，**商标、GitHub 组织名、域名、包名均未核验**（见 §9）。
> 本文件是品牌的唯一权威来源；仓库根目录 `BRAND.md` 只是指针。

---

## 1. 品牌核心

| 项 | 内容 |
|---|---|
| 名称 | Lunivect（Lunar + Universe + Vector） |
| 定位（EN） | Cross-platform Native Graphics & Multimedia Framework |
| 定位（中） | 跨平台原生图形与多媒体开发框架 |
| 主宣传语 | **Build native. Create freely.** |
| 辅助宣传语 | Build native apps, not websites in windows. |
| 核心价值 | Native · Lightweight · Precision · Performance · Multimedia · Extensibility · Freedom |

语气（Voice）：工程化、克制、可验证。不说"最快""零开销"之类无法证明的话；性能宣传必须引用 `docs/performance/` 中的实测报告编号。

---

## 2. 标志（Symbol）

### 2.1 构成与含义

标志由两部分组成，均为纯平面几何，无渐变、无描边、无阴影：

| 部分 | 几何定义（110×110 网格） | 颜色 | 含义 |
|---|---|---|---|
| 月弧主体 | 圆心 (64,56)、半径 47 的大弧，从 (65,9) 逆时针经左侧到 (101,85)；内轮廓折线 (101,85)→(49,85)→(77,40)→(37,55)→(65,9) | Lunar `#D3DFEF` | 月球弧面；内轮廓的折线构成一支斜向右上的"向量杆" |
| 向量箭头 | 三角形 (77,40)、(103,9)、(94,53)，与向量杆尖端共点 | Vector `#7E9EC7` | 方向、数学向量、图形学 |

整体读法："一轮月弧中射出的一支向量"。标志外接框为 x 17–103、y 9–103（86×94），在 110 网格中略偏右，用于抵消左侧月弧的视觉重量——**主标志保留原始 viewBox，不做几何居中**。

### 2.2 资产清单

所有文件位于 `assets/branding/`，均为手写的标准 SVG 1.1 路径，可被任何矢量工具编辑。

| 文件 | 用途 | 颜色 | 说明 |
|---|---|---|---|
| `logo.svg` | **主标志**，透明底 | Lunar + Vector | 默认用于深色背景。几何即批准稿，改动需品牌 ADR |
| `logo-dark.svg` | 深色自包含版 | Obsidian 底板 + Lunar + Vector | 背景未知时使用（头像、社交卡片、封面）。底板圆角 24/110 |
| `logo-light.svg` | 浅色背景版，透明底 | Dark Ink + **Vector Deep** | Vector 在浅底上对比度仅 2.51:1，故使用加深色（见 §4.2） |
| `logo-monochrome.svg` | 单色版 | `currentColor` | 内联 SVG 继承 CSS 颜色；作为 `<img>` 时呈黑色。用于印刷、雕刻、macOS 模板图标、托盘图标 |
| `logo-small.svg` | 小尺寸专用（16–47 px） | Lunar + Vector | 见 §2.3 |
| `favicon.svg` | 网站图标 | 随 `prefers-color-scheme` 切换 | 小尺寸几何；浅色方案用 Dark Ink/Vector Deep，深色方案用 Lunar/Vector |
| `wordmark.svg` | 字标，深色背景 | Lunar，i 点为 Vector | 自绘几何字形，见 §3 |
| `wordmark-light.svg` | 字标，浅色背景 | Dark Ink，i 点为 Vector Deep | （新增，原清单未列出，浅色场景必需） |
| `lockup-horizontal.svg` | 横向组合，深色背景 | — | 标志 + 字标 |
| `lockup-horizontal-light.svg` | 横向组合，浅色背景 | — | （新增） |
| `lockup-vertical.svg` | 纵向组合，深色背景 | — | 标志在上，字标居中在下 |
| `lockup-vertical-light.svg` | 纵向组合，浅色背景 | — | （新增） |
| `studio-icon.svg` | Lunivect Studio 应用图标母版（1024 网格） | Obsidian 底板 + 标志 + Vector 选框 | 分层：`#background`、`#foreground`（`#selection`、`#symbol`） |

### 2.3 小尺寸版（logo-small）的调整及验证

在 16/24/32 px 用无头 Edge 实际光栅化并放大检查（2026-12-01），主标志在 16 px 时箭头只剩约 2 px 细条、缺口顶点糊成一团。`logo-small.svg` 做了以下调整，**未改变构图**：

1. viewBox 收紧为 `10 6 100 100`，标志占用更多像素；
2. 月弧底边从 y=85 移到 **y=81**——在 16、24、32 px 下都正好落在整像素行上（(81−6)/100×{16,24,32} = 12, 18, 24），底边清晰；
3. 缺口顶点从 (37,55) 移到 (35,57)，16 px 下缺口不被填死；
4. 向量箭头放大约 36%（顶点 (106,6)、(98,56)），16 px 下仍可辨认。

使用规则：显示尺寸 **< 48 px** 用 `logo-small.svg`（或其浅色/单色重着色），**≥ 48 px** 用主标志。

### 2.4 安全区与最小尺寸

- 安全区 X = 标志高度的 1/4（110 网格中为 24 单位）。标志四周至少留 X，组合件以组合件外框计算。
- 最小尺寸：

| 资产 | 数字媒体最小 | 印刷最小 |
|---|---|---|
| 标志（小尺寸版） | 16 px | 5 mm |
| 标志（主版） | 48 px | 12 mm |
| 横向组合 | 高 24 px | 高 8 mm |
| 纵向组合 | 高 64 px | 高 20 mm |

### 2.5 禁止事项

- 拉伸、倾斜、旋转、镜像；改变标志与字标的相对比例或间距。
- 添加渐变、描边、外发光、投影、伪金属/玻璃/塑料质感、3D 挤出。
- 在复杂照片或低对比度背景上直接放置透明底标志（改用 `logo-dark.svg`）。
- 在浅色背景上使用 Lunar 主体（Lunar 对 Light Surface 仅 1.22:1）。
- 用任何字体重新"打出"字标；用 AI 生成图像替代矢量标志。
- 只取箭头或只取月弧单独作为标志使用。

---

## 3. 字标（Wordmark）

- 全小写 `lunivect`，**由几何图元直接绘制，不依赖任何字体文件**，因此不存在字体授权问题。
- 网格：升部 0、x 高 10–34、基线 34；笔画宽 5；碗形中心线半径 9.5；`v` 为实心多边形，底部尖点落在基线上（呼应"向量"）。
- 光学字距：`v` 两侧比直笔画间距收紧 1–1.5 单位。
- `i` 的点为 5×5 方块并使用强调色。**曾试过三角形点，渲染后像重音符 "í"，已放弃**。
- 字标母版使用 SVG 描边（`stroke`）构建，主流浏览器、Inkscape、Figma、Illustrator 均可正确渲染。纯填充轮廓派生版已随仓库提供（`wordmark-filled.svg` 与 `wordmark-light-filled.svg`，零 `stroke` 属性，几何与母版一致并通过 resvg 0.50.0 渲染核对，见 `KI-007`）；母版仍保留为 `wordmark.svg` 与 `wordmark-light.svg`。

组合规则（已写入组合件文件）：

| 组合 | 字标缩放 | 对齐 | 间距 |
|---|---|---|---|
| 横向 | 1.25 | 字标 x 高带中心 = 标志外框中心 (y=56) | 标志右缘到字标 24 单位 |
| 纵向 | 1.1 | 字标水平中心 = 标志外框中心 (x=60) | 标志底缘到字标顶 20 单位 |

---

## 4. 色彩

### 4.1 品牌色（已确定）

| 名称 | HEX | 用途 |
|---|---|---|
| Obsidian | `#131820` | 深色品牌背景 |
| Lunar | `#D3DFEF` | 标志主体、深色背景上的主要文字 |
| Vector | `#7E9EC7` | 标志强调色、品牌辅助色（深色背景） |
| Slate | `#A0AEC0` | 深色背景上的次级文字 |
| Light Surface | `#F2F4F8` | 浅色背景 |
| Dark Ink | `#263346` | 浅色模式主体 |

### 4.2 派生色（本次提议，待负责人确认）

实测对比度后发现两处原配色在浅色背景上不可用，提议增加两个派生色，**仅用于浅色背景**：

| 名称 | HEX | 用途 | 理由 |
|---|---|---|---|
| Vector Deep | `#5A7DAE` | 浅色背景上的标志强调色 | Vector 对 Light Surface 仅 2.51:1，低于 WCAG 非文本 3:1；Vector Deep 为 3.83:1，且与 Dark Ink 保持 3.03:1 的区分 |
| Slate Deep | `#5B6B80` | 浅色背景上的次级文字 | Slate 对 Light Surface 仅 2.05:1；Slate Deep 为 4.94:1，满足正文 4.5:1 |

### 4.3 对比度实测（WCAG 2.x 相对亮度公式，脚本计算）

| 前景 / 背景 | 对比度 | 结论 |
|---|---|---|
| Lunar / Obsidian | 13.20:1 | 正文可用 |
| Vector / Obsidian | 6.45:1 | 正文可用 |
| Slate / Obsidian | 7.90:1 | 正文可用 |
| Dark Ink / Light Surface | 11.60:1 | 正文可用 |
| Vector / Light Surface | 2.51:1 | **不可用**（图形与文字均不达标） |
| Slate / Light Surface | 2.05:1 | **不可用** |
| Vector Deep / Light Surface | 3.83:1 | 图形、大字号可用 |
| Slate Deep / Light Surface | 4.94:1 | 正文可用 |
| Lunar / Light Surface | 1.22:1 | **禁止** |

标准来源：WCAG 2.2 §1.4.3、§1.4.11 <https://www.w3.org/TR/WCAG22/>

### 4.4 品牌视觉与框架主题相互独立（硬性规则）

- Lunivect 框架内置控件主题（`Lunivect Default Light/Dark`）使用**中性灰阶 + 可配置强调色**，默认强调色**不是**品牌色。
- 使用 Lunivect 开发的应用不需要、也不被要求显示 Lunivect 品牌或使用品牌色。"Built with Lunivect" 徽章为可选。
- Studio 作为官方产品遵循品牌，但仅在标题区、选中态、品牌位使用 Vector；高密度面板以中性色为主（见 `docs/studio/02-ui-interaction-design.md`）。

---

## 5. 字体

标志与字标**不依赖字体**。以下字体用于文档、网站、Studio 界面与宣传物料，均为 SIL Open Font License 1.1（允许随开源与商业软件再分发；不得单独出售字体本身；修改版若涉及保留字体名需改名）：

| 用途 | 字体 | 许可 | 来源（已核验许可文件） |
|---|---|---|---|
| 拉丁文界面/文档 | Inter（v4.1） | OFL-1.1 | <https://github.com/rsms/inter/blob/master/LICENSE.txt> |
| 中日韩 | Noto Sans CJK / Noto Sans SC | OFL-1.1 | <https://github.com/notofonts/noto-cjk/blob/main/Sans/LICENSE> |
| 等宽/代码 | JetBrains Mono（v2.304） | OFL-1.1 | <https://github.com/JetBrains/JetBrainsMono/blob/master/OFL.txt> |

规则：

- **框架运行时默认不捆绑任何字体**，优先使用系统字体（Windows: Segoe UI / Microsoft YaHei UI；macOS: SF / PingFang；Android: Roboto / Noto）。捆绑 CJK 字体会让包体增加约 10–20 MB 量级，与"3 MB 级基础程序"目标冲突（见 `docs/architecture/00-requirements-review.md`）。
- Studio 可以捆绑 Inter + JetBrains Mono（体积小）；CJK 依赖系统字体回退。
- 子集化：OFL FAQ 将子集化视为修改，若字体声明了保留字体名（RFN），子集化后需改名。捆绑前逐一检查 RFN。参见 <https://openfontlicense.org/ofl-faq/>。

---

## 6. 应用图标导出规范

母版：框架标志用 `logo.svg`/`logo-small.svg`；Studio 用 `studio-icon.svg`。导出物不入库，由 CI 生成并校验尺寸与哈希。

**导出工具（T1-BRAND-01，已实现）**：`tools/brand/export.py`，光栅化用 resvg CLI **0.50.0**（linebender/resvg，Apache-2.0 或 MIT，构建期工具、不随产品分发；下载包按发布页的 SHA-256 核对）。
- 产出：Windows `.ico`（§6.1 全部尺寸）、macOS `.iconset`（§6.2，满版 Obsidian 方形底）、Android mipmap 与商店 512 图（§6.4）、Linux hicolor 位图与 scalable SVG（§6.5）、Web `favicon.ico`/`favicon.svg`/`apple-touch-icon.png`（§6.6）。
- 校验：每个文件的尺寸符合本节；文件集合完整；SHA-256 与 `tools/brand/icons.sha256` 一致（换母版或 resvg 版本后用 `--write-hashes` 更新）。CI 的 Windows win-msvc-release 任务用 Windows 版 resvg 生成并上传为制品 `icons`（哈希就是用 Windows 版生成的；0.50.0 的 Linux 发布包需要 glibc 2.43，CI 的 Ubuntu 24.04 跑不了）。
- 尚未做：macOS 26 的分层 `.icon`（Icon Composer）、Android 自适应图标的前景/背景/单色图层与 VectorDrawable、MSIX 的 `scale-*`/`targetsize-*` 资源；Linux 文件名是占位，app-id 待域名核验（§6.5）。

**小尺寸规则**：≤ 32 px 的位图一律从 `logo-small.svg` 几何生成；Studio 图标在 < 48 px 时去掉 `#selection` 图层，只保留底板 + 标志。

### 6.1 Windows（.ico）

- 必含尺寸：16、20、24、32、40、48、64、256（微软建议最少 16/24/32/48/256，额外加入 20/40/64 覆盖 125%/150%/200% 缩放）。
- 256 px 层使用 PNG 压缩，其余为 32 位 BMP（含 alpha）。
- MSIX 打包时按 `scale-100/125/150/200/400` 与 `targetsize-*` 限定符提供资源。
- 来源：<https://learn.microsoft.com/en-us/windows/apps/design/style/iconography/app-icon-construction>

### 6.2 macOS

- macOS 26 起系统使用 Icon Composer 生成的分层图标（`.icon`，Liquid Glass 效果，外观变体：default / dark / clear / tinted）。母版需拆为背景层（Obsidian 纯色）与前景层（标志、选框），**前景层用大块简单形状**——系统只对大而简单的元素施加玻璃效果。
- 为旧系统保留 `.icns`：iconset 包含 16/32/128/256/512 的 @1x 与 @2x（最大 1024），用 `iconutil -c icns` 生成。
- 不自行绘制圆角与阴影：Apple 平台的形状遮罩由系统施加，导出时用**满版方形**背景。
- 来源：<https://developer.apple.com/design/human-interface-guidelines/app-icons>（布局尺寸 1024×1024，分层）

### 6.3 iOS / iPadOS

- 单一 1024×1024 母版，经 Icon Composer 分层；提供 default / dark / tinted 外观。不含透明度、不含圆角。
- 来源同 6.2。

### 6.4 Android

- 自适应图标：前景、背景（及可选单色）图层均为 **108×108 dp**；标志须落在中心 **66×66 dp 安全区**内（四边各 18 dp 留给遮罩与视觉效果），标志本身不小于 48×48 dp。
- 提供单色（monochrome）图层以支持主题化图标；注意 Android 16 QPR2 起系统会为未提供单色层的应用自动主题化，但效果不可控，仍应提供。
- 优先用 VectorDrawable（由 SVG 转换，转换后人工检查弧线命令）；旧版 mipmap 位图：mdpi 48、hdpi 72、xhdpi 96、xxhdpi 144、xxxhdpi 192 px。
- Google Play 商店图标 512×512 PNG。
- 来源：<https://developer.android.com/develop/ui/views/launch/icon_design_adaptive>

### 6.5 Linux

- 遵循 freedesktop Icon Theme 规范：`share/icons/hicolor/scalable/apps/<app-id>.svg`，并提供 `hicolor/{16,22,24,32,48,64,128,256,512}x…/apps/<app-id>.png`。
- `<app-id>` 使用反向域名（例如 `<domain>.Lunivect.Studio`）。**域名未核验前不得确定 app-id**。
- 来源：<https://specifications.freedesktop.org/icon-theme-spec/latest/>

### 6.6 Web

- `favicon.svg`（主）+ `favicon.ico`（16/32/48，Obsidian 满版底，兼容不识别 `prefers-color-scheme` 的浏览器并在浅/深标签页均保持 13.20:1 对比度，见 `KI-006`）+ `apple-touch-icon.png`（180×180，Obsidian 满版底）。三者均由 `tools/brand/export.py` 导出并随 `tools/brand/icons.sha256` 校验。

---

## 7. 使用场景速查

| 场景 | 使用 |
|---|---|
| GitHub README（自动适配明暗） | `<picture>` 中 `lockup-horizontal.svg`（dark）/ `lockup-horizontal-light.svg`（light） |
| 文档站顶栏 | 横向组合，高 24–32 px |
| 社交头像 | `logo-dark.svg` |
| 应用内"关于"页 | 纵向组合 |
| 托盘/菜单栏模板图标 | `logo-monochrome.svg`（小尺寸时用 small 几何的单色版，导出任务生成） |

---

## 8. 资产授权

- 本目录内所有 SVG 由 Lunivect 项目原创绘制，不含第三方字体、图片或 AI 生成位图。
- 资产随项目许可证发布（项目许可证暂定 MIT，待依赖审计后确定，见 ADR-0009）。
- **商标与代码许可是两回事**：MIT 授予代码使用权，不授予商标使用权。正式发布前需制定商标使用政策（`TRADEMARK.md`），允许"Built with Lunivect"等描述性使用，限制让人误以为是官方发行版的使用。

---

## 9. 名称可用性核验清单

2026-12-04 负责人同意把名称提交给外部搜索服务后，由 Claude 核查。结论：没有发现冲突，可以公开仓库。当时商标数据库没有查成，2026-12-14 由负责人人工检索补齐。

- [x] 商标检索（2026-12-14，负责人人工检索；检索范围：中国 CNIPA 第 9 类与第 42 类、美国 USPTO、欧盟 EUIPO、WIPO Global Brand Database）：负责人报告的最接近结果是 GitHub 项目 `lovach/Lunavect`：2026-09-12 创建，MIT 许可，是监控 AI 编程代理的 macOS 菜单栏应用，约 50 星，与本项目无关。两者只差一个字母，但产品类别不同：一个是终端用户应用，一个是 C 语言 UI 框架。负责人决定保留名称（`DECISIONS.md` 2026-12-14）。以后注册商标或商业推广前要复查，重点看 `Lunavect` 是否申请了第 9 类或第 42 类商标。2026-12-04 的网络搜索也注意到了这个项目。
- [x] GitHub 用户/组织名 `lunivect`：未被占用（API 返回 404）；名为 lunivect 的仓库只有本仓库。
- [x] 域名：`lunivect.com` / `.org` / `.dev` / `.io` 在 RDAP 中都查不到注册记录（.io 的 RDAP 覆盖不确定，以注册商查询为准）。
- [x] 包名：crates.io、PyPI、npm、Homebrew（formula 与 cask）、vcpkg、Conan Center、AUR 都没有 `lunivect`。
- [x] C 前缀 `lnv_` / `Lnv`：网络搜索没有发现使用该前缀的开源 C 库。
- [x] 扩展名 `.lnvl`：网络搜索没有发现已有的文件关联（相近的 `.lvl`、`.lnv`、`.nlv` 是其他格式）。

上面打勾的项只代表 2026-12-04 的检索没有发现冲突，不是法律意见；在注册商标前，商标数据库的正式检索不能省。

---

## 10. 变更记录

| 日期 | 版本 | 变更 |
|---|---|---|
| 2026-12-01 | 0.1 | 初稿：13 个 SVG 资产、派生色提议、导出规范 |
| 2026-12-04 | 0.2 | §9 名称核查结果（商标数据库未查成） |
| 2027-01-03 | 0.3 | 补充纯填充字标派生文件 `wordmark-filled.svg`/`wordmark-light-filled.svg`（KI-007），`web/favicon.ico` 改用 Obsidian 满版底以兼顾浅/深标签页（KI-006） |
