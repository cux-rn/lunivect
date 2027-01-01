# HANDOFF — 交接记录

> 每次工作结束时更新。只写真实状态，不依赖任何人的聊天记忆。最新的记录放在最上面。
> 自 2026-12-10 起（`#140`），各功能/文档 PR 的独立交接记录位于 `docs/handoff/<YYYY-MM-DD>-<task-id>.md`，本文件顶部按轮次汇总更新。

---

## 2027-01-01 · Claude · 汇总：安卓补齐，又修好 25 项登记过的问题（`#545`、`#546`）

> 只记录 `main`（PR #546 合入后，`68c50be9b`）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-31-android.md` 和 `docs/handoff/2027-01-01-KI-batch-24.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么

- **安卓**（`T7-AND-01`，`#546`）：声音焦点、锁屏播放控制、`content:` 文件、剪贴板、全屏、广色域和 HDR、硬解画面、输入法的几处缺陷、120 Hz 帧节拍、AAR 和指南、两台真机的自检程序。
- **TalkBack**（`T7-A11Y-01` 的 D 步）和四个系统的表头（KI-2265）。
- **内部渲染图**（`T6-REF-02`）：互不相等的通道合着画。Vulkan 管线存在文件里（RFC-0060，手机第一帧 209 → 137 毫秒）。
- **程序更小**：控件按组登记，少用的滤镜用到才带；`hello-ui` 4 616 192 → 4 079 104 字节。
- **第 24 批**（`#545`）：绘制 8 项、声音和影片 7 项、文件和系统 6 项、字体 1 项、界面 2 项等；审查时另登记并修了 KI-2401、KI-2402（“显卡丢了没有”的标记在线程之间没有同步，GitHub 的 TSan 查出来的）。

### 验收和测试

- `#546` 在 `2010650c4` 上：Linux 四种配置、Windows 四种配置、fuzz、macOS（run 53099544644）、iOS 模拟器和真机编译（run 53099549176）全部通过；两台安卓真机 264 组，失败的都是登记过的小差别和平板没有的 Vulkan 功能。
- **改平台层以后，单文件版要在安卓上 Debug 和 Release 各编一遍**：这一轮两次在 GitHub 上才发现少函数或者有没用到的函数，Release 里链接器会把它们丢掉。

### 没有测过的

- TalkBack 和旁白没有真人听过；单子在 `docs/validation/04-screen-readers.md`。
- 安卓上动画缩放、高对比度没有真机验证；未在 Android 14、15 上测试。
- 其余几项照旧：真的广色域和 HDR 屏（Windows）、集成显卡、讲述人和 NVDA、真的 Mac。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/macos` | 透明窗口和材质（`T6-FX-09`）、拖放和剪贴板（`RFC-0040` 第 8 步）、macOS 登记过的问题、给 Mac mini 的检查程序 | in progress（前两项写完，还没有审） |
| `neon/bugs-3` | 第 25 批：X11 的剪贴板和拖入（`RFC-0040` 第 6 步）、inotify、绘制、字体文件映射等 | in progress（Windows 上能做的写完了，Linux 的部分在等编译） |

第 25 批里有两处审查时决定不收：KI-2220 在处理器上算虚线的轮廓（一条 200 段的折线图从 0.08 毫秒变成 30 到 40 毫秒，程序大 58 KB），KI-2241 波浪下划线的缓存（855 行换 1.8 到 2.6 倍，没有到目标）。两条都保持 open。

### 接下来

1. **大段二**：macOS，然后 Linux、Windows ARM64。
2. **大段三**：登记过的问题（没关的 91 条）由 Neon 一批一批修，然后做发布的工作。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2027-01-01 · Claude · 汇总：28 项登记过的问题修好了，Neon 恢复写代码（`#543`）

> 只记录 `main`（PR #543 合入后，`88da4fc15`）的事实和未合入工作的真实状态。细节在 `docs/handoff/2027-01-01-KI-batch-23.md`，任务状态以 `TASKS.md` 的表格为准。

### 做法变了

- Neon（Gemini）从 2027-01-01 起又写代码：先修登记过的问题，一次一大批，和平台的工作不碰同一批文件，架构师审（`docs/decisions/2027-01-01-neon-bug-round.md`）。

### 合入了什么

- **界面**（18 项）：从右到左时的页签、弹出层和属性表；菜单的 `&` 助记键；滚动到指定位置；很多命令时切换焦点从 31 毫秒降到 0.07 毫秒。
- **布局和核心**（4 项）：热重载时带 `key` 的行就地修补，焦点和没提交的输入留着；绘制期间改动画不再丢。
- **声音和影片的解码**（6 项）：MP3、AAC、ALAC、Ogg Opus 的跳转和时长；分段 MP4 里有两条视频轨时放对选中的那条。
- **登记了 KI-2400**：MSVC 的 `/O2` 会编错一种循环。框架和示例的源码里没有找到会因此出错的；测试里有一处，换了写法。

### 验收和测试

- Linux 四种配置（含 ASan 和 TSan）、Windows 四种配置、Android 交叉编译、63 个模糊测试目标各 60 秒：都通过（PR 的检查）。
- 每一处源码修复都单独撤掉再跑过用例，用例都会失败；例外写在交接里。

### 没有测过的

- macOS、iOS、Android 真机上没有跑过这一批。参考图 `ui_reorder_tabs_rtl_contrast_100` 的 Metal 版是 Vulkan 画的，下次跑 macOS 时核对。
- 上两条汇总里写的其余几项照旧：真的广色域和 HDR 屏（Windows）、集成显卡、讲述人和 NVDA、真的 Mac、开着 VoiceOver 听。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/android` | 控件分组登记、120 Hz、互不相等的通道合着画（`T6-REF-02`）、程序更小、检查程序、音频焦点、锁屏上的播放控制、`content:` 文件、TalkBack；还差 AAR 包、指南和体积表 | in progress（前一半审过；到 `21da7b0d1` 在 Linux 四种配置上跑过，有一个编译错误，后来的提交改了，还没有再跑） |
| `neon/bugs-2` | 第 24 批：绘制、声音、字体、文件，25 项 | in progress（审过，有七处要改，`KI-2220` 撤掉了） |

### 接下来

1. **大段二的安卓**收尾，一个 PR；然后 macOS、Linux、Windows ARM64。
2. **大段三**：登记过的问题由 Neon 一批一批修（没关的 124 条），然后做发布的工作。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-31 · Claude · 汇总：iPhone 和 iPad 能用了，苹果平台的读屏、广色域和 HDR（`#541`）

> 只记录 `main`（PR #541 合入后，`9776c1494`）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-30-ios.md`、`docs/handoff/2026-12-30-android-typing.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么（一个 PR，大段二的第一块）

- **iOS**（`T7-IOS-01`）：窗口、Metal、触摸、打字、剪贴板、选文件、声音、视频、锁屏上的播放控制、跟着系统的字号；静态库 XCFramework 和 Swift 包，C、Swift 例子各一个，指南第 8、9 章。没有发布任何东西。
- **读屏**（`T7-A11Y-01`，`RFC-0059` 的 A、B、C 步）：iOS 和 macOS 的 VoiceOver。安卓的 TalkBack 是下一块。
- **广色域和 HDR 的窗口**（`RFC-0055` 的 Metal 部分）：macOS、iOS。
- **Android 打字**：丢字、丢内容的几处老问题（`KI-2258`、`KI-2259`、`KI-2261`、`KI-2290`）。
- **显卡时间**：Metal 和 OpenGL 也能量整帧的（`KI-038`）。

### 验收和测试

- iPad Pro M4（iPadOS 26.6.1）真机：检查程序由电脑启动，174 处都对；屏幕 120 Hz 时每秒 120 帧（原来只有 60，`KI-2271`），连续跑五分钟没有掉帧。没有人用手试过。
- iOS 模拟器：真机构建、全部测试、逐页检查、安装包四项通过（run 52891455944）。
- macOS：Debug、Release 和着色器编译通过（run 52886615028，`9f3446585`，之后只改了测试、指南一句和 iOS 打包脚本）。
- Android 真机：两台各 259 项，和 2026-12-30 比没有新的失败，文字效果差一行像素的那项不再失败。
- Linux 的四种配置、Windows 的四种配置都通过；63 个模糊测试目标各 90 秒，四个图片解码器在 `c4637ad31` 上各 15 分钟：没有属于我们的问题。

### 没有测过的

- 用手操作 iPad；iPhone 真机；来电、耳机、静音键；开着 VoiceOver 听；眼睛看“颜色”页的广色域和 HDR。
- 从网址下载 Swift 包（第一次发布时在空工程里试）。
- 真的 Mac：帧率和延迟、HDR 屏、VoiceOver（CI 的是虚拟机，不真的显示窗口）。
- 上一条汇总里写的其余几项照旧：真的广色域和 HDR 屏（Windows）、集成显卡、讲述人和 NVDA。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/android` | 控件分组登记（`KI-2276`，程序小约 500 KB）、从屏幕读刷新率并在动的时候要高刷新率（`KI-2275`）、画完等屏幕；接着是并排的滤镜合成一次（`T6-REF-02`）和三项体积 | in progress |

### 接下来

1. **大段二的安卓**（`T7-AND-01`）：检查程序、音频焦点、锁屏上的播放控制、`content:` 文件、保持亮屏、广色域、TalkBack、AAR 和指南；然后 macOS、Linux、Windows ARM64。
2. **大段三**：集中修登记过的问题，然后做发布的工作。
- **定了不做**：1.0 没有单独的渲染线程，在手机上又量了一遍，结论不变（`RFC-0057`）。

### 等负责人

- 在 iPad 上亲手试一遍检查程序。
- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-30 · Claude · 汇总：1.0 里看得见的东西做完，改成一个大段一个 PR（`#530`–`#539`）

> 只记录 `main`（PR #539 合入后，`c4637ad31`）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-28-*.md`、`docs/handoff/2026-12-29-big-visual.md`，任务状态以 `TASKS.md` 的表格为准。

### 做法变了

- 一个大段是一个分支、一个 PR：一个一直续着的开发对话写，架构师审（`docs/decisions/2026-12-29-big-local-steps.md`）。
- Neon（Gemini）的额度用完了，从 2026-12-29 起暂停。

### 合入了什么

| PR | 内容 |
|---|---|
| `#531` | 滚动控件的边缘渐隐 `edgeFade`（`T6-FX-06`） |
| `#532` | 组件的参数可以绑定数据（`T3-LAY-04`，`RFC-0044`） |
| `#533` | CodeQL 的时限放宽到 75 分钟 |
| `#534` | 文档标签：没保存的标记、固定、按最近使用切换（`T5-WB-06`） |
| `#535` | 文字在开头和中间省略、两端对齐、`Text` 可以选中复制（`T5-REF-12`）；控件的入场、退场、移动、共享元素动效（`RFC-0046`） |
| `#536` | 文字效果和控件 `EffectText`（`RFC-0048`）、列表和树的行动画（`RFC-0047`）、界面快照（`T5-DEV-01`） |
| `#537` | GIF、APNG、WebP 动图和从图片取色（`RFC-0049`）、吸顶（`RFC-0050`）、粒子（`RFC-0051`） |
| `#538` | 登记过的 19 处界面问题 |
| `#539` | 大段一：液态玻璃 `GlassView`、滤镜和倾斜的卡片（`RFC-0052`–`0054`），Windows 的窗口材质，色彩和 HDR（`RFC-0055`），SVG（`RFC-0056`），`Viewport3D`，动画状态机（`RFC-0058`） |

- **定了不做**：1.0 没有单独的渲染线程（`RFC-0057`）。能搬走的工作最多是 144 Hz 一帧的 8.5%。

### 验收和测试

- 负责人在 Windows 11 上看过窗口材质、3D 视图、状态机三个例子：都正常。提的一条意见改了：减少动画时，表示“正在进行”的转圈照样转。
- macOS：`c4637ad31` 上完整跑过（run 52697306850），Debug 364 项、Release 375 项全部通过，包括 Metal 的参考图。`TASKS.md` 和 `docs/status/feature-matrix.md` 里“没有在 macOS 上测过”的字样因此去掉了。
- Android 真机：手机 239/254，平板 222/254。没过的是差几级颜色、平板的 Vulkan 没有动态渲染，和 `KI-2255`。
- Linux 的四种配置（含 ASan 和 TSan）、63 个模糊测试目标各 2 分钟：没有属于我们的问题。

### 没有测过的

- 真的广色域屏和 HDR 屏，集成显卡，触摸屏，读屏软件（讲述人、NVDA）。
- 手机上 `Viewport3D` 的触摸，液态玻璃和滤镜在手机上的速度。
- macOS 硬件解码的 10 位输出；真的 Mac（CI 的是虚拟机）。
- 四个图片解码器在 `KI-2257` 之后的长时间模糊测试（各 15 分钟，排着）。
- 一条界面用例在 Windows 的 Release 里失败过一次，之后 19 遍都过，原因没有查出来。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/ios` | iOS：窗口、Metal、触摸、打字、键盘、剪贴板、文件、声音；锁屏上的播放控制正在写；读屏的设计 `RFC-0059` | in progress（到 `52dbbdf5d` 审过，有两处要改；第一个测试安装包已经给负责人，未在真机上测试） |
| `claude/android-ime` | 安卓上打字丢字、丢内容的三处老问题（`KI-2258`、`KI-2259`、`KI-2290`） | 写完，已并进 `claude/ios`，随它合入；平板上测过，手机上没有 |

### 接下来

1. **大段二，各个平台**：iOS 和读屏，然后 macOS、Linux、Android、Windows ARM64；内部渲染图（`T6-REF-02`）先在手机上量。
2. **大段三**：集中修登记过的问题（没关的 153 条），然后做发布的工作。

### 等负责人

- 在 iPhone、iPad 上装测试程序，把结果文件发回来（不急，下一个包会多几页）。
- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-28 · Claude · 汇总：描边和填充的新画法，内容缩放，文字拖放，Neon 回来后修了 130 处问题（`#514`、`#517`–`#529`）

> 只记录 `main`（PR #529 合入后）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-2[678]-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 分工变了

Neon（Gemini）从 2026-12-27 起重新参与，额度用完为止：它写，Claude 审（`docs/decisions/2026-12-27-neon-returns.md`，`#519`）。

### 合入了什么

- **画法**（`T6-FX-06` 的 Render2D 部分，`#517`）：虚线、修剪、任意画笔的描边，图案和菱形渐变，网格渐变，四边不同的边框，36 种混合模式，边缘渐隐。不用的程序不带进去。
- **一个命令画不了，只少那一个**（`#523`，`docs/decisions/2026-12-27-one-command-less.md`）：以前整个窗口空一帧。路径描边的宽度也对了，快约 4 倍；新函数 `lnv_canvas_stroke_curves` 画成批的曲线。
- **滚动控件的内容能平移和缩放**（`T5-UI-15`，`#520`）：第三次盲测（节点图）查出的缺口，指南加了节点图和时间轴的骨架。
- **文字框里选中的文字可以拖放**（`T5-REF-01` 第 9 个 PR，`#514`）。
- **测试程序遇到不认识的选项就退出**，不再当成“全部都跑”（`#518`）。
- **Neon 修的 130 处问题**，每一处都先有失败的用例，Claude 逐行审过：

| PR | 哪里 | 编号 |
|---|---|---|
| `#521` | 下拉框、数字框、日期时间框、字体选择器 | `KI-2114` 等 11 处老问题 |
| `#522` | 文件、设置、拖放、剪贴板、热键、回收站 | `KI-1202`–`1242` |
| `#524` | 视频和音频 | `KI-1243`–`1255` |
| `#525` | 界面核心：主题、读屏、动画、事件 | `KI-1257`–`1267` |
| `#526` | 自己写的控件、触摸、滚动 | `KI-1268`–`1279` |
| `#527` | 文件监视、菜单 | `KI-1280`–`1294` |
| `#528` | 选择器、下拉框、语言标签 | `KI-1295`–`1308` |
| `#529` | 布局文件的解析和运行时、原生菜单快捷键 | `KI-1309`–`1323`、`KI-1284` |

### 验收和测试

- 负责人 2026-12-27 用真鼠标试过文字拖放（自己的窗口之间、和记事本、Word、浏览器之间）：都正常。
- macOS：`#514`、`#517`、`#520`、`#524`、`#525`、`#526`、`#528`、`#529` 最后的提交在 CI 上完整跑过，全部通过（`#529`：Debug 294 项，Release 305 项）。`#521`、`#522` 当时各有用例失败，改好以后没有单独重跑；`#523`、`#527` 最后一次提交只改了用例，也没有单独重跑。这四个的内容都在 `#529` 那次运行里。

### 没有测过的

- 新的描边、填充、曲线在 Android 真机上（`style_*`、`style_curves_*`）；触摸屏、触控板、讲述人和 NVDA；这一轮的全部内容在 Android 和 iOS 上。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `neon/T3-LAY-04-component-binding` | 组件的参数可以绑定数据（`RFC-0044`） | in progress（写完，审查没有通过：布局运行时大了 40 KB。`RFC-0044` §3 已重写，运行时要重做） |
| `neon/T6-FX-06-edge-fade` | 滚动控件的 `edgeFade` 属性、`lnv_scroll_area_push_view`（`RFC-0029` §5.4） | in progress（Neon） |
| `claude/T5-WB-06-rfc` | 文档标签的细节（`RFC-0028` §8.4），只有设计，跟着实现一起合 | 实现 not started（排给 Neon） |

### 接下来

1. 上面两项。
2. 文档标签（`T5-WB-06`），文字在中间省略（`T5-REF-12`），把界面导出成文字（`T5-DEV-01`）。
3. 文字装饰和逐字动画（`T6-FX-07`）和其余视觉效果；`RFC-0040` 的 X11、Wayland、macOS；移动端（`T7-AND-01`、`T7-IOS-01`，最大的一块）。
4. 一批做完以后集中修登记的小问题。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-27 · Claude · 汇总：应用自己写控件做完，拖到别的程序，视频的两个严重错误（`#506`–`#515`）

> 只记录 `main`（PR #515 合入后）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-2[67]-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么

- **应用自己写控件，库和文档都写完了**（`RFC-0043`）：
  - 第 2 部分（`#510`）：控件能用生效的字体、主题令牌、剪贴板，有默认样式规则，能告诉读屏软件自己变了。
  - `.lnvl` 认识应用的控件（`#513`）：写错属性名时编译就报错；`lnvl-ls` 有补全。
  - 指南 `docs/guides/07-custom-widgets.md`、例子、测试宿主、令牌表，和第二次盲测查出的缺口（`#515`）：等高的行、等宽的格子、`ScrollArea` 自带样子。
- **把内容拖到别的程序去，Windows**（`#509`）：默认只许别的程序复制，`LNV_UI_DRAG_MOVE_OUT` 才许搬走。
- **视频**：
  - 跳转后偶尔永远卡住（`#506`，`KI-364`，见 `docs/handoff/2026-12-26-KI-364-seek-hang.md`）。
  - 显卡解码时，应用拿着的画面会被后面的盖掉，约一半画面内容是错的（`#512`，`KI-2170`）。
- **ARM 上很长的内容平滑滚动停不下来**（`#508`，`KI-2148`）。
- **删掉两样不该由框架做的**（`#511`，`docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`）：节拍检测、代码编辑器的文本存储。以后不再主动加没有界面的功能，要加先问负责人，除非框架自己要用。

### 盲测

- 第二次（2026-12-27，十六进制查看器，只给 SDK）：10 条全部做到，1092 行，写了 3 个探针程序。查出的缺口在 `#515` 补上，同一个控件改用新接口后是 817 行。
- 第三次换成节点图，正在做。

### 真机验收

- 负责人 2026-12-26 在真实的 Windows 桌面上试过 `#509` 的拖出：功能都正常。没有试到：文字搬到别的程序、同一个盘里移动文件、拖动中按 Esc、别的缩放比例、远程桌面。
- macOS：`#515` 最后的提交完整跑过，Debug 278 项全部通过；Release 289 项里 3 项失败：`size.drag_zero_link` 两项是检查工具的误报（修法在 `#514`），`platform.host` 一次偶发失败（`KI-2200`，老代码）。

### 没有测过的

- 触摸屏、触控板、讲述人和 NVDA；Android 和 iOS 上的这一轮全部内容。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/T5-REF-01-text-drag`（`#514`） | 文字框里选中的文字可以拖动 | in progress（写完，第三轮审查；合并前要负责人用真鼠标试） |
| `claude/T6-FX-06-strokes-fills` | 描边、填充、混合模式、渐隐边缘、四边边框 | in progress（主体写完，没审查） |

### 接下来

1. 上面两项，和第三次盲测查出的缺口。
2. 路径描边粗 1 像素（`KI-2190`），控件的 `edgeFade` 属性。
3. 文字装饰和逐字动画（`T6-FX-07`），其余视觉效果（`T6-FX-*`），文档标签（`T5-WB-06`）；`RFC-0040` 的 X11、Wayland、macOS；移动端（`T7-AND-01`、`T7-IOS-01`，最大的一块）。
4. 一批做完以后集中修登记的小问题。

### 等负责人

- 试文字拖放的小程序（审查通过后给）。
- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-26 · Claude · 汇总（第二轮）：触摸滚动，全局热键，和别的程序交换内容，应用自己写控件，1.0 的范围再收窄（`#496`–`#505`）

> 只记录 `main`（PR #505 合入后）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-2[56]-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么

- **1.0 的范围**（`#503`，`docs/decisions/2026-12-26-software-features-out-of-1.0.md`）：代码编辑器、终端、十六进制和反汇编、节点编辑器等专业控件，以及一批开发工具和系统功能，由软件自己做，共 11 项不进 1.0。框架要保证的是：一个没看过源码的 AI 只凭文档就能写出这样的控件（`RFC-0043`，用盲测检查，第一次 10 条做到 7 条）。
- **应用自己写控件**（`RFC-0043` 定案 `#501`，第 1 部分 `#505`）：能滚动的基类 `ScrollArea`，从有状态的内置控件派生不再读写错内存（`KI-318`、`KI-329`、`KI-2139`）。
- **触摸**（`T7-TOUCH-01`，`#500`）：滚动、惯性、回弹，捏合、旋转、滑动手势，小控件的触摸范围。没有在真机上试过。
- **和别的程序交换内容，Windows**（`RFC-0040` 第 1 个 PR 和第 5 个的前一半，`#502`）：按需生成的剪贴板、不等待的读取、网页和文件、接收拖放。
- **树和标签页里拖动换位置**（`RFC-0040` 第 4 个 PR，`#498`）。
- **全局热键**（Windows、X11、macOS）和**按语言排序**（`RFC-0042`，`#497`、`#499`）。托盘不给提示文字时崩溃也修了（`#497`，`KI-2126`）。
- **丢设置**（`#504`，`KI-2146`）：Windows 上两份程序同一瞬间保存时，原有的设置可能丢。

### 真机验收

- 负责人 2026-12-26 在真实的 Windows 桌面上试过 `#502` 的拖入、粘贴、复制到 Word，和 `#499` 的热键：都正常。
- 同一天用真鼠标量了 `DoDragDrop` 期间的表现，结果会写进 `RFC-0040` §16.2。
- macOS 完整跑过（`a0784be46`，也就是 `#502` 合入时的代码）：Debug 270 项、Release 281 项全部通过。`#505` 在审查之前的提交上跑过，只缺 3 张参考图，已补上。

### 做法的变化

- **测试任何时候都不调用真正的 `DoDragDrop`**：Windows 的拖放整个登录会话只能同时有一次，窗口站隔不开。一个改坏的测试因此让整台机器拖不动东西约 70 秒。

### 没有测过的

- 触摸屏、触控板、软键盘、讲述人和 NVDA；Android 和 iOS 上的这一轮全部内容（按语言排序在一台 Android 手机上试过）。
- `#503`–`#505` 合入之后的 `main` 没有在 macOS 上跑过。

### 正在做，还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/T5-REF-01-drag-to-system` | 把窗口里的内容拖到别的程序去（Windows） | in progress |
| `claude/T5-UI-11-part-2` | 自己写的控件用字体、主题令牌和默认样式，通知读屏软件 | in progress |
| `claude/KI-364-seek-hang` | 视频跳转后偶尔永远卡住（Windows） | in progress |

### 接下来

1. 上面三项；然后 `T5-UI-12`（`.lnvl` 认识应用的控件）、`T5-UI-13`（指南、例子、第二次盲测）。
2. `RFC-0040` 第 6～9 个 PR；文档标签（`T5-WB-06`）；视觉效果余下的部分（`T6-FX-*`）；移动端（`T7-AND-01`、`T7-IOS-01`，最大的一块）。
3. 一批做完之后修登记的小问题，先做 `KI-2086`、`KI-2109`。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-26 · Claude · 汇总：文件、网址和常用文件夹，窗口内拖放与列表换位置，日期、颜色和字体选择器，布局修正（`#473`–`#495`）

> 只记录 `main`（PR #495 合入后）的事实和未合入工作的真实状态。细节在 `docs/handoff/2026-12-2[45]-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么

- **Core 基础写完**（`RFC-0039` 的 7 个 PR）：文件信息、列目录、Windows 长路径（`#478`）；新建、改名、删除、安全保存、磁盘空间（`#479`）；复制文件、删除整个文件夹（`#482`）；URL 和文件类型（`#489`）；常用文件夹和回收站（`#491`）。
- **拖放**（`RFC-0040`）：窗口内的控件级拖放（`#473`）；`ListView`、`TableView` 拖动换位置，键盘、命令和读屏走同一条路（`#492`）。
- **选择器**（`RFC-0041`）：`Calendar`、`DateTimePicker`，日期按用户的语言写（`#494`）；`ColorPicker`、`ColorWell`、`FontPicker` 和列出字族（`#495`）。都用自己的控件，不用系统对话框，不注册就不进程序。
- **布局修正**：面板和按钮里的内容按 `hAlign`、`vAlign` 摆放（`#481`）；百分比大小（`#484`）；折行文字不再被截断，相邻节点不差像素（`#488`）。第二批 8 个控件和动画问题（`#476`）。
- **测试**：78 个从没在 CI 上跑过的测试登记上，并有检查防止再漏（`#483`）；两个测试不再假定机器够快（`#493`）。
- **macOS 完整跑过**（运行 51796858348，Debug 和 Release，代码等于 `main` 的 `32fa310b9` 减去两处测试代码）：只缺一张参考图，已补上。上一次汇总里“没有在 macOS 上跑过”的 `#471`、`#475`、`#474` 都包含在内，全部通过。

### 做法的变化

- **先成批做功能，再集中修错**（负责人 2026-12-25 同意）：相关的功能合成一个较大的 PR，只审一次、跑一次 CI；只有崩溃、内存错误、丢数据、安全问题和底层（布局、文字、绘制、文件）的错会打断功能开发，其余登记为 KI，等一批做完再修。
- **6 个可选模块挪到 1.0 之后**：正则、可编辑富文本、打印与 PDF 导出、图表、Lottie、网络请求（`docs/decisions/2026-12-25-optional-modules-after-1.0.md`，`#490`）。
- **目标分支不是 `main` 的 PR 不会自动跑 CodeQL**：推送后要手动 `gh workflow run codeql.yml --ref <分支>`，没有新告警才能合并。`#494`、`#495` 都是这样查出测试代码里的问题的。

### 没有测过的

- iOS：以上全部。Android：选择器和换位置只在一台手机上试过日期部分。
- 真实桌面上的拖动、触摸屏；讲述人和 NVDA 实际怎么念。

### 还没合入

| 分支 | 内容 | 状态 |
|---|---|---|
| `claude/T5-REF-01-tree-tabs` | `TreeView`、`TabView` 拖动换位置（`RFC-0040` 的第 4 个 PR） | in progress：代码和用例写完，作者在做最后的检查，还没有独立审查 |

### 接下来

1. `RFC-0040` 余下的 PR：1（Windows 延迟剪贴板）→ 5（Windows 拖入和系统拖动）→ 6 → 7 → 8 → 9。第 5 个要在真实桌面上测，先和负责人约时间。
2. 其他各种软件都用得到的：触摸手势（`T7-TOUCH-01`）、托盘点击和全局热键（`T5-REF-07`）、文档标签（`T5-WB-06`）、`CodeEditor`（`T5-EXT-01`）。
3. 一批做完之后修登记的小问题，先做 `KI-2086`（列表用旧行号问模型）和 `KI-2109`（树里留下已销毁的节点）。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-24 · Claude · 汇总：控件的阴影、滤镜、毛玻璃与辉光，播放队列写完，公开的 JSON 与文件路径，macOS 完整跑了两轮（`#451`–`#475`）

> 只记录 `main`（PR #474 合入后）的事实和未合入 PR 的真实状态。细节在 `docs/handoff/2026-12-24-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 合入了什么

- **视觉效果接到控件**（`RFC-0029`）：`boxShadow`、`filter`、`backdropFilter`、主题令牌、布局写法和“减少透明效果”（`#453`、`#458`）；辉光滤镜，控件、布局文件和动画都能用（`#466`）。Metal 参考图在 `#463`、`#472`。
- **文字**：字距、字体特性、自动缩小字号，切换语言不重建界面（`#454`，`RFC-0038`）。
- **播放队列**（`RFC-0036` 第 2、3 步）：无缝接下一首、片段、逐曲增益、A–B 循环（`#455`）；一条流精确接在另一条后面（`#460`）；不同格式无缝接上、自动接歌时交叉淡化（`#465`）。没有在真实声卡上测试。
- **Core 基础**（`RFC-0039` 定案，`#467`）：公开的 JSON 读写，设置、快捷键、停靠布局和 `lnvl-ls` 都改用它（`#471`）；路径的文字处理和自然排序（`#475`）。
- **控件级拖放与延迟提供的剪贴板**：`RFC-0040` 定案（`#470`），代码还没有合入。
- **修好的问题**：下拉框的绑定、选中项和 Esc（`#456`、`#457`、`#459`、`#461`）；样式和动画的第一帧（`#464`）；第一批 8 个控件、动画和布局问题（`#469`）；Android 上打开文件夹资源会被系统终止（`#468`，`KI-2053`）。
- **测试**：macOS 完整跑了两轮（`#472`、`#474`），查出的都是测试按睡眠次数计时、机器定时器慢造成的，改成按时钟或等到状态出现；`media.player` 不再空等 40 秒（`#462`）。
- **范围**：1.0 只做各种软件都需要的基础，8 个专用模块以后再做（`#452`）。

### 没有测过的

- `#471`、`#475` 和 `#474` 改过的两个播放用例没有在 macOS 上跑过，等下一次大进度后一起跑。
- 滤镜、毛玻璃和辉光没有在手机和平板上测速度。

### 还没合入

| PR | 内容 | 状态 |
|---|---|---|
| `#473` | 窗口内的控件级拖放（`RFC-0040` 的 PR 2） | in progress：独立审查要求修改 7 处，正在改 |
| `#476` | 第二批 8 个控件、动画和布局问题（`KI-2040`、`2042`–`2044`、`2046`–`2049`） | in progress：独立审查中 |
| 还没有 PR | 文件信息、列目录、新建、改名、删除、安全保存、长路径（`RFC-0039` 的 PR 3） | in progress |

### 接下来

1. 合入上表的内容；`RFC-0039` 的 PR 4–7、`RFC-0040` 的 PR 3 起按顺序做。
2. `KI-2059`（登记在 `#476` 里）：大小固定的 `Panel` 里 `hAlign`、`vAlign` 没有作用。
3. 然后是日期与颜色选择控件（`T5-PAR-07`、`T5-PAR-08`）、触摸手势（`T7-TOUCH-01`）、`CodeEditor`（`T5-EXT-01`）。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-23 · Claude · 汇总与正式交接：Neon 结束，Claude 独自开发；Opus 所需功能、视觉效果、工作台与全仓扫描修复合入（`#362`–`#450`）

> 只记录 `main`（PR #440、#450 合入后）的事实和未合入 PR 的真实状态。各 PR 的细节在 `docs/handoff/2026-12-2[1-3]-*.md`，任务状态以 `TASKS.md` 的表格为准。

### 分工和规则的变化

- **Neon（Gemini）到今天结束**，之后由 Claude 开发，负责人另请 AI 审查（`docs/decisions/2026-12-23-claude-solo-development.md`）。Neon 的分支都在本仓库的 `neon/*`。
- **macOS 不再挡合并**：每周跑一次，大进度之后和发布前手动跑 `gh workflow run macos.yml --ref main`，查出的问题先修再做新功能；没跑过的写 `implemented (untested on macOS)`（`docs/decisions/2026-12-23-macos-not-on-pull-requests.md`）。
- **只做各种软件都需要的基础资源、控件和效果**，不移植、不重写现有软件；8 个专用模块移出 1.0（`docs/decisions/2026-12-23-base-only-scope.md`）。
- 扫描后定下的行为规则：`docs/decisions/2026-12-23-T5-QA-scan5-rules.md`。

### 合入了什么

- **音乐播放器 Opus 需要的**
  - 播放：播完后切歌、循环、拖动、高解析文件、无缝接歌和解码的修正（`#436`），高负载时不断音（`#423`）。
  - 滚动：滚轮单位、弹簧平滑滚动、树/表格/长菜单的滚动修正（`#437`），所有可滚动控件共用一种滚动条（`#438`），内容边距 `contentInsets`（`#443`），`ListView` 网格（`#444`）（`RFC-0037`）。
  - 剪辑过的 MP4：画面和声音的时间、按显示顺序找关键帧、显卡丢失后恢复（`#439`，`KI-323`、`KI-324`）。
  - 播放队列第 1 步（`RFC-0036`，`#450`）：`BITPERFECT` 在 1 倍速出声，播放中换输出，`audio_bus`，`item_id`；速率回到 1 倍不再丢声音（`KI-328`）。
  - 文件监视（`RFC-0035`，`#440`）：Windows、Linux、macOS。已知限制见 `KI-371`、`KI-388`、`KI-390`、`KI-391`。
  - 格式：HE-AAC 按真实采样率放完整首（`#447`，`KI-365`，macOS 完整跑过一次，全部通过）；剪辑过的 M4A 在 macOS 上首尾正确（`#445`，`KI-372`）；每次只给一部分数据的读取器（网络流）不再截断 AAC、ALAC（`#449`，`KI-387`）。
  - 异步图片提供器（`#407`、`#410`，`RFC-0034`）；每窗口帧率上限与呈现回调（`#405`、`#413`、`#415`，`RFC-0033`）。
  - 透明叠加窗口的 Windows 部分（`#395`，`RFC-0030`）；系统媒体控制的 Windows、Linux 部分（`#398`、`#416`，`RFC-0031`）；单实例、打开文件、防休眠（`#383`，`RFC-0032`）。
- **视觉效果（`RFC-0029`，`#378`、`#382`）**：平滑圆角与 Oklab/HCT 色彩（`#386`）、路径运算（`#392`、`#397`）、图层滤镜两部分（`#406`、`#417`）、`.cube` 调色文件（`#419`）、毛玻璃（`#418`）、液态玻璃（`#425`）。
- **工作台（`RFC-0028`）**：命令扩展、图标与两段快捷键（`#421`、`#428`），工具栏与状态栏（`#429`），命令面板（`#430`），菜单模型、窗口内 `MenuBar` 与 macOS `NSMenu` 桥接（`#431`），三层设置存储（`#422`），撤销栈（`#372`）。
- **Windows 拖动缩放不再露黑边（`#402`）**：真实鼠标输入实测，黑帧从 98 降到 0。
- **体积与耗电**：最小示例 4.6 MB → 3.9 MB（`#420`），Linux/macOS 函数级裁剪（`#408`），SDL3 裁剪（`#403`），体积报告（`#384`、`#404`），Windows 空闲时不再占用 1 ms 计时器（`#411`）。
- **Android**：安全区与返回手势（`#362`）、语言与系统偏好（`#365`）、AAR 打包（`#366`）、退出与表面销毁修正（`#401`、`#409`）。
- **质量**：第 4 批扫描的修复（`#373`–`#375`、`#377`、`#381`、`#385`、`#388`、`#390`）、第 5 批扫描的平台部分（`#432`）、界面核心（`#441`，含 `KI-319` 滚动时保留行的绑定）、滤镜/路径/帧率/解码出错（`#442`）、随机界面事件测试（`#427`）、没有运行的测试不再算通过（`#433`）、CI 漏跑的检查（`#434`）、Gemini 抽查查实的问题（`#448`，`KI-380`–`KI-386`）。`#419`、`#421`、`#422`、`#425`、`#427`、`#428`、`#432`、`#434` 由 `#435` 一起合入。

### 还没合入

| PR 或分支 | 内容 | 状态 |
|---|---|---|
| `claude/T5-OPUS-P-queue2` | 播放队列第 2 步：同格式无缝下一首、片段、逐曲增益、A–B 循环 | 在写，还没有 PR |

### 接下来

1. 合入上表的内容。
2. Opus：`RFC-0036` 播放队列第 2、3 步，然后在 macOS 上完整跑一次；效果接到控件（`T6-FX-10`）、辉光（`T6-FX-04`）、文本属性（`T5-OPUS-N`）、外部音频引擎验证（`T5-OPUS-U`）。
3. 其余工作台与扩展控件、移动端、3D 验证，最后是统一 1.0 发布。

### 等负责人

- 用 `hello-quad --windows 2` 亲手拖动窗口，判断手感（`T5-PLAT-04`）。
- 选定审查用的 AI。

---

## 2026-12-21 · Claude · 汇总：桌面平台集成完成、GLES3 后端与 Android 平台层推进、Gemini 第 3 批修复合入（`#318`–`#372`）

> 本汇总只记录 `main`（`cd5a187fc`，PR #372）已合并事实与当前未合入 PR 的真实状态；各 PR 细节见 `docs/handoff/2026-12-20-*.md` 与 `docs/handoff/2026-12-21-*.md`。

### 当前状态（上一轮汇总截至 `#317`；此后 `#318`–`#372` 中合入 52 项 PR，含汇总 PR `#320`；`#362`、`#365`、`#366`、`#373` 未合入，`#312` 为外部 PR 未合入）

- **桌面平台集成 `T5-PLAT-01`（`done (CI)`）**：
  - 多格式 MIME 剪贴板（Part 3a `#319`）、BMP 图片剪贴板与 `fuzz_clipboard_bmp`（Part 3b `#328`）；
  - 首选语言列表、文字方向与应用级 RTL 镜像（Part 4a `#347`，`fuzz_locale_tag`）、Windows/macOS/iOS/Linux 原生 BCP-47 查询（`#348`，`KI-297` 对 Android 仍 open）；
  - 系统高对比度/减少动画/强调色查询与 `LnvApp` 自动跟随（Part 4b `#349`）、可选系统托盘（Part 5 `#350`）；
  - 对外 OS 级拖放：Win32 OLE（Part 6 `#351`，审查者用真实鼠标在 Windows 上拖到资源管理器、拖回、按 Esc 实测通过）与 macOS / X11 XDND v5 / Wayland（Part 6b `#357`，含开始拖动时发 `POINTER_CANCEL`；审查者在 Xvfb + GTK3 目标上用 XTest 实测通过）、X11 DnD 测试去抖（`#371`，`KI-1002`）；
  - macOS 原生全局应用菜单栏 `NSMenu`（Part 7 `#352`，macOS CI 通过）；
  - 未测试：macOS 真机（跨进程拖放、托盘、`NSMenu`）、sway/mutter 上的 Wayland、带 AppIndicator / XDG Desktop Portal 的真实 Linux 桌面；`KI-185` open。
- **GPU（`T7-GPU-01` `in progress`）**：
  - GLES 3.0 / GL 3.3 后端：地基与 `shaderc` GLSL 输出 `#326`、着色器/管线/交换链/恢复 `#327`、Wayland `compatible_surface`/状态缓存/Android `AUTO` 回退 `#334`、Render2D GLES3 Golden 与基准及桌面 `AUTO` 回退 `#343`、Render3D/Scene3D/UI GLES3 测试与 30 张 Mesa 参考图 `#353`（`golden.gles3` 55 项在 Mesa、NVIDIA GL 3.3 与两台 Adreno 真机均通过）；
  - `RFC-0027` 嵌入 API `include/lunivect/gpu_gles3.h`（`#369`；嵌入导入未在 Android 真机测试）；
  - 修复 `KI-1000`（X11 + `WAYLAND_DISPLAY` 共存时 GLES3 回退建窗失败，`#364`）与 `KI-1001`（Android Vulkan 旋转表面优先 `IDENTITY` `preTransform`，`#368`，记为 `TD-027`）；
  - Render3D GPU 计算粒子与 CPU 路径同帧语义统一（`#358`，`KI-298`）及派发边界种子复位（`#367`）；
  - 剩余：`examples/embed-gles3`、Android `EGLImage` 外部视频纹理导入；背景模糊无公共 API/RFC，未实现；`KI-296` open。
- **Android `T7-AND-01`（`in progress`）**：真机测试基线 `#325`；Part 1 `GameActivity` 骨架与 `examples/android-hello`（`#356`）、Part 2a IME 镜像/insets/方向/触觉（`#361`）、Part 4 系统字体发现与东南亚文字字典断行（API 31+，`#363`）已合入；Part 2b 安全区/IME 镜像同步/预测性返回（`#362`）、Part 3 首选语言/系统偏好/主题事件（`#365`）、Part 6 双 ABI Prefab v2 AAR（`#366`）为审查中的未合入 PR（`in progress`）。
- **UI 控件**：
  - `T5-UI-05`（`in progress`）：`TextArea` 与共用编辑核心 + `RFC-0023` Rev5（`#335`）、`ComboBox`/`Toast`（`#338`）、可输入/可筛选 `ComboBox`（`#344`）已合入；`KI-280`–`KI-282` 的状态文件尚未关闭；
  - `T5-UI-06`（`done (CI)`）：`TreeView`/`TableView`/`PropertyGrid`/`RichText`/`SpinBox` 补完与 PR H 修复（`#341`，`KI-283` fixed）；
  - `T5-UI-08-P5`（`done (CI)`）：默认外观再提一档（`#323`）与分隔线/边框物理像素对齐（`#345`）；
  - `T5-UI-07`（`in progress`）：`load_layout` 浮动窗恢复与虚拟桌面坐标（`#318`，`KI-403`）；剩指针拖出成窗、跨窗停靠与拖回、次级窗口 UIA。
- **规范与工作台**：`RFC-0028` 桌面工作台基础设施 Accepted（`#321`，含 `RFC-0026` §7 四个 macOS 菜单角色）；`RFC-0025` 移动端平台层 Accepted（`#324`）；`RFC-0023` Revision 6（`T5-EXT-01` 第一批扩展控件精确 C API，`Timeline` 更名 `TimelineView`）Accepted（`#370`）；`LnvUndoStack` 合入 Core（`#372`，`T5-WB-05` 部分，`LnvSettings` 待做）。
- **质量修复（`T5-QA-02` / `T6-QA-02`，Gemini 第 3 批）**：UI 内存安全与密码字段隐私（PR E `#329`）、Scene3D/Render3D（PR F `#330`）、`ModelImport`（PR A `#331`、PR B `#339`、未对齐读取与 fuzz 库插桩 `#342`）、D3D12（PR G `#332`）、平台与剪贴板（PR D `#333`）、DockSpace/多视口（PR C `#336`）、`KI-247` 与错误处理（PR J `#337`）、无障碍/UIA（PR I `#354`）、Layout 运行时 `when`/`Repeat` 同步重入（`#355`，`KI-299`）、UIA 探针等待泵消息（`#346`，`KI-289` open 观察中）、启动期回退探测日志降级（`#360`）、文档跟进（`#340`）。
- **文档与流程**：2026-12-20 汇总（`#320`）、README 同步（`#322`）、Neon 的 KI 编号区间扩展到 `1000–1999`（`#359`）。

### 接下来
1. **Gemini 第 4 批审查结果**：已完成逐条核实分诊，按模块修复；首个修复 PR `#373`（`44-layout` 13 项，`KI-1005`–`KI-1017`）待审，其余模块随后。
2. **`T5-EXT-01`**：按 `RFC-0023` Revision 6 实现 `CodeEditor`（依赖的 `LnvUndoStack` 已合入），随后 `TerminalView`/`TimelineView`/`WaveformView`/`SpectrumView`。
3. **`T7-AND-01` 剩余部分**：审查并合入 `#362`、`#365`、`#366`，接着做音频/媒体部分，并在两台测试机完成 `KI-297` 的 Android 验证。
4. **`T5-SEC-02`**：OSV-Scanner、`clang-tidy`、MSVC `/analyze`、`.clang-format` 与 DCO。
5. **文档**：关闭已由合并 PR 修复但状态文件仍为 open / in progress 的 KI（如 `KI-280`–`KI-282`），并持续同步 `feature-matrix.md` 与 `TASKS.md`。
6. 并行项：`T5-UI-07` 剩余切片、`T5-WB-01`–`06`、`T7-GPU-01` 剩余项（`examples/embed-gles3`、Android 外部视频纹理导入）、`T5-DEV-01`。

---

## 2026-12-20 · Neon · 汇总：Phase 5 规范/主题升级/DockSpace/桌面平台 14 项 PR 合入（截至 `#317`）、Claude 接回审查与 `KNOWN_ISSUES.md` 快照刷新

> 独立临时审查交接归档：`docs/handoff/2026-12-20-KI-402-review-handoff.md`；本汇总只记录 `main`（`714af5282`）已合并事实与当前待审队列真实状态。

### 当前 `main` 已合并里程碑（截至 `714af5282`，自 2026-12-16 汇总以来共合入 15 项 PR：`#302`–`#311`、`#313`–`#317`）

- **架构规范定案（`done (CI)`）**：
  - `RFC-0023` Revision 4（`#303` `9677b3d10`：`DockSpace` 完整公共 API 与契约）；
  - `RFC-0027`（`#304` `65a98d01c`：`gpu_gles3.h` GLES 3.0 / 桌面 GL 3.3 嵌入公共 API）；
  - `RFC-0026`（`#308` `74530fc80`：桌面平台集成与 `Lunivect::Inspect`；负责人裁定 `OQ-1 = B` macOS 原生全局 `NSMenu` 纳入 1.0，`OQ-2/3/4 = A`）。
- **`T5-UI-08` 默认主题与专业控件视觉升级全部完成（`done (CI)`，PR `#306`、`#310`、`#313`、`#317`）**：
  - 矢量图标清理与 `KI-400` 修复（`#306`）、Dark/Light/高对比度与交互态对比度达标（`#310`）、Gallery Pro Widgets 视觉与真实交互（`#313`）、125%/200% 多 DPI + RTL + Dark/Light 四后端真实 Golden 与完整可见性验收（`#317`）；
  - `#317` 首次 macOS CI 运行出现 `conformance.platform` / `conformance.app.idle_sleeps` 超时，同提交重跑通过，已登记 `KI-402`（`open`）持续跟踪。
- **`T5-UI-07` `DockSpace` 主体步进（`in progress`，PR `#305`、`#307`、`#309`、`#311`、`#315` 已合入）**：
  - 内部共享 JSON（`#305`）、布局树/生命周期/重入/键盘等价路径（`#307`）、布局 JSON 序列化原子回滚与 `fuzz_dock_layout`（`#309`）、单 `LnvUi` 多视口基础（`#311`）、`LnvApp` 原生浮窗宿主与独立交换链/关窗回停（`#315`）。
- **`T5-PLAT-01` 桌面平台集成首批（`in progress`，PR `#314`、`#316` 已合入）**：
  - Part 1 多窗口元数据、尺寸约束与混合 DPI 虚拟桌面坐标换算（`#314`）；
  - Part 2 跨窗 IME 会话过滤、异倍 DPI 候选框重算、Host 重入与焦点恢复（`#316`；真机中日韩真实输入法验收归 `TR-VAL-01`）。
- **其他收尾**：`T5-UI-06` 收尾汇总（`#302`）；本 PR 同步归档 `KI-402` 与 `2026-12-20-KI-402-review-handoff.md`，并经 `python tools/known_issues.py render` 重新生成 `KNOWN_ISSUES.md` 快照。

### 待复审 PR 与外部 PR（均未合入 `main`）
- **`#318`**（`T5-UI-07` Step 3 Part 3：`load_layout` 浮动窗恢复、`stage_commit_` 零失败预留槽位、浮动 `x`/`y` 统一虚拟桌面坐标与屏外拉回；已按 Claude 2026-12-20 复审定案修复并推送，携带 `KI-403` 修复）；
- **`#319`**（`T5-PLAT-01` Part 3a：通用多格式 MIME 剪贴板、Windows/macOS 原生立即写入、`text/plain` 校验、全量宿主回调寿命保护与私有窗口站隔离测试；已按 Claude 2026-12-20 复审定案修复并推送，携带 `KI-404` 修复与 `KI-185` 登记；macOS `clipboard_cocoa.m` 未在本机测试，待 macOS CI 验证）；
- **`#312`**（外部 fork Draft PR：Locale 方向切片；Neon 未触碰，由 Claude 统筹审查处理）。

### 接下来工作方向
1. 待 `#318`、`#319` 复审合并后，继续 `T5-UI-07`（跨窗指针拖拽撕裂/拖回与次级浮动 HWND UIA）与 `T5-PLAT-01`（Part 3b 图片 BMP 剪贴板与 `fuzz_clipboard_bmp`、对外拖放、托盘、系统偏好与 macOS `NSMenu`）。
2. 推进 `T5-DEV-01`（`Lunivect::Inspect`）、`T5-SEC-02`、`T5-EXT-01/02` 与 `T7-GPU-01`（GLES 3.0 / GL 3.3 后端）。

---

## 2026-12-16 · Neon · 汇总：`T5-UI-05` 专业控件首批、三后端 Golden 与 Windows UIA 富文本补齐完成

### 当前 `main` 已合并里程碑（截至 `ed18830c`，只记录已合并事实）

- **`T5-UI-05` 全部完成（`done (CI)`，PR `#290`、`#292`–`#297`）**：
  - `TextArea`（16 MiB 间隙缓冲、撤销栈与 `fuzz_text_area`）、`ComboBox`、`Toast`、`SpinBox`（双精度值域、增减虚拟子项与定点小数格式化）、只读 `RichText`（`LnvHashMapU64` 样式去重、65536 段测试与 `bench-rich-text`）、输入框右键菜单及内置文案覆写表（`LNV_UI_STR_*`）全部合入；
  - `ui_rich_text_100` 与 `ui_widgets_pro_100` 三后端 Golden（D3D11 / D3D12 / Vulkan / Metal）及 Windows 真实 `IUIAutomation` 客户端自动化全部通过；
  - Windows UIA `ITextRangeProvider` / `ITextProvider` 补齐 `TextUnit_Line` / `TextUnit_Paragraph`、`GetBoundingRectangles`、`RangeFromPoint` 及密码字段 4 条不变量，关闭 `#156` 遗留；本 PR 顺带修复 `GetBoundingRectangles` 在 `total > 256` 时改为堆分配重查避免截断。

### 接下来工作方向
1. 推进 `T5-UI-06`（`TreeView`、`TableView` 后台排序与 `PropertyGrid`，`RFC-0023`）。
2. 推进 `T5-UI-07`（`DockSpace`）及并行 `T7-GPU-01`（GLES 3.0 / GL 3.3 后端）。

---

## 2026-12-16 · Neon · 汇总：`T5-UI-05` 收尾与 `T5-UI-06`（TreeView / TableView / PropertyGrid）合入

### 当前 `main` 已合并里程碑（只记录已合并事实）

- **`T5-UI-05` 收尾（`done (CI)`，PR `#298`）**：完成 `TASKS.md`、`HANDOFF.md`、`KNOWN_ISSUES.md` 更新与 `GetBoundingRectangles` >256 堆重分配（附 300 矩形测试）。
- **`RFC-0023` Revision 3（PR `#301`）**：补齐 §2.4–§2.6 全部新增公共 API、类型、常量与属性/事件，`Rev3-OQ-1` 采用方案 A（`lnv_table_sort_index_async` 接受线程安全 `const LnvAllocator *allocator`）。
- **`T5-UI-06`（`done (CI)`，PR `#299`、`#300`）**：
  - `TreeView`（10 万节点增量展开/折叠、迭代式防环/最大深度守卫、池化行回收、键盘与语义支持）；
  - `TableView`（100 万行虚拟化、吸顶表头、列宽拖拽、非阻塞后台归并排序与 `sort_epoch` 取消、`index_of_key` 选区保留；TSan 并发测试通过）；
  - `PropertyGrid`（分组折叠、大小写无关 `filterText`、交互编辑与只读守卫、`lnv_property_source_from_ui_node` 反射适配器）；
  - 四后端离屏 Golden `ui_t5_06_100`（D3D11 / D3D12 / Vulkan / macOS CI Metal 参考图已归档）。

### 接下来工作方向
1. **`T5-UI-07`（`DockSpace`）**：先核对 RFC-0023 §2.7 公共 API 完整性（必要时先开 RFC 修订 PR），随后实现多面板拆分/合并/浮动窗、JSON 序列化原子回滚、`fuzz_dock_layout` 与三后端 Golden。
2. **并行 `T7-GPU-01`**：核对 `gpu_gles3.h` 公共 API 是否在已接受 RFC 内，随后按 `ADR-0020` 实现 GLES 3.0 / GL 3.3 后端。

---

## 2026-12-16 · Neon · 汇总：Phase 6 GPU/D3D12/Render3D/Scene3D/ModelImport 合入、`KNOWN_ISSUES` 逐条化与 `T5-QA-01` 完成

### 当前 `main` 已合并里程碑（截至 `e46c0993`，只记录已合并事实）

- **`T5-QA-01` 与 `KNOWN_ISSUES` 逐条文件化迁移（`done (CI)`）**：
  - `#248` 完成 `docs/known-issues/KI-<NNN>.md` 逐条迁移与 `tools/known_issues.py` 快照生成；
  - 完成剩余 UI、Media、GPU 等全部审查缺陷修复与复核（含 `#249`、`#253`、`#259`–`#262`、`#271` 等）。
- **Phase 6 3D 与 D3D12 主线合入（`done (CI)`，GLES 3.0 实测待 `T7-GPU-01`）**：
  - **先行规范与依赖**：`T6-ADR-02`（`ADR-0022` `#263`）、`T6-RFC-02`（`RFC-0024` `#265`）、`T7-ADR-01`（`ADR-0020` `#264`）、`T5-ADR-01`（`ADR-0021` `#266`）、`T6-DEP-01`（`cgltf` v1.15 + `D3D12MA` v3.3.1 `#267`）；
  - **RHI 扩展与 D3D12 后端**：`T6-GPU-01`（`#226`、`#268`–`#270`）与 `T6-GPU-02`（`#274`–`#277`；D3D12 未在 Windows ARM64 上测试）；
  - **Render3D（Phase 6a–6f）**：`T6-R3D-01`（`#278`–`#280`、`#283` macOS Metal 参考图更新）与 `T6-R3D-02`（`#281`、`#282`、`#284`）；
  - **Scene3D 与 ModelImport**：`T6-S3D-01` 第 1–3 部分（`#285`–`#287`；`KI-171` 于 #287 CI run `49644438605` 验证通过；`s3d_hierarchy_blend.png` Metal 参考图待 macOS CI 真实输出替换）。
- **本汇总 PR 跟进项**：
  - `s3d_node_effective_visible_` 合并进 `lnv_s3d_flush_transforms_` 拓扑遍历（O(节点数)）；
  - `ModelImport`：`JOINTS_0` 对照 `skin->joints_count` 越界校验（`LNV_ERR_INVALID_DATA`）与 `mi_cgltf_file_read_` 去除重复 URI 解码（允许合法 `%25` 文件名）；
  - `KI-171` 标注验证 run ID，刷新 `TASKS.md` Phase 6 状态行与 `KNOWN_ISSUES.md` 快照。

### 接下来工作方向
1. 获取 macOS CI 产出的真实 `s3d_hierarchy_blend.png` 并替换 `tests/golden/ref/metal/s3d_hierarchy_blend.png`（同时移除 `ci.yml` 临时上传步骤）。
2. 主线推进 `T5-UI-05` → `T5-UI-06` → `T5-UI-07`（专业控件与多视口，`RFC-0023`），随后衔接 `T6-VAL-01`。
3. 并行推进 `T7-GPU-01`（OpenGL ES 3.0 / 桌面 OpenGL 3.3 后端，`ADR-0020`），解锁 Render3D/Scene3D 的 GLES 实测。

---

## 2026-12-15 · Neon · 汇总：G-07 27/27 PASS、Phase 5–7 先行规范复核与 `T5-QA-01` 审计修复进展

### 当前 `main` 已合并里程碑（截至 `91e0b543`，只记录已合并事实）

- **Phase 4S 全部开发任务与 G-07 门禁达成（`done (CI)`）**：
  - **`T4S-SEC-01`（G-07 27/27 PASS）**：完成全部 3 轮 Linux ASan+UBSan 长时间 fuzz 与解析器缺陷修复（`#198` 第 1 轮 23 目标、`#200` `KI-068` COLRv1 像素预算、`#201` `KI-069`/`KI-070` MP4 修复、`#202` 日志与 RSS 归档、`#223` 第 2 轮 5 目标、**`#240` 第 3 轮 `media_meta_mp4` 饱和并合并 27/27 PASS 报告**）；
  - **`T4S-GPU-01`**：D3D12 与 OpenGL ES 3.0 后端适配审查报告 `docs/rendering/04-backend-fit-d3d12-gles3.md`（B-01–B-10 定案，**`#216`**）；
  - **其余 Phase 4S 收尾项**：`T4S-TEST-01`（`#207`）、`T4S-MAC-01` LastResort 过滤跟进（`#208`）、`T4S-PERF-01` 性能门槛 / 4.24 MiB 决定 / `/MAP` 模块分解 / 按后端裁剪着色器（`#209`–`#211`、`#213`）、`T4S-REL-01 (prep)` 发布检查脚本与 CHANGELOG 工具（`#214`）。
- **1.0 范围扩大与 Phase 5–7 / Phase R 规划、治理及先行规范（`done (CI)`）**：
  - **范围、治理与任务书**：`#215`（1.0 范围扩大至 Phase 5–7 + Phase R；完成法律终审、版权人改 `cux-rn`、`KI-001` 商标检索定案、`TR-SEC-02` 改免费工具组合）、`T5-PLAN-01`（`#217`）、`T5-PLAN-02` 纳入 `17-gaps.md` 全量 27 项（`#225`）、私密安全漏洞报告渠道 `SECURITY.md`（`#222`）；
  - **安全与 CI 基础设施**：`T5-SEC-01`（`#220` 接入 CodeQL C/C++ & Python 与 OpenSSF Scorecard 工作流，同步加固 `merge-on-green` 推送摘标签）、`#238`（`KI-118` 恢复 `pull_request` 触发）、`#245`（Fuzz 冒烟拆分 4 并行分片）、`#246`（`DECISIONS.md` 定案 `KNOWN_ISSUES` 迁移为 `docs/known-issues/KI-<NNN>.md` 每条独立文件）；
  - **先行 RFC / ADR 及其跨规范复核修订**：
    - `T6-RFC-01` / `T6-RFC-01b`：`RFC-0022`（`#218`，`#226` 同步 `Accepted` 状态行与 `DECISIONS.md`，**`#244`** 完成跨规范复核 10 项修订与 `Rev-OQ-1`–`3` 定案）；
    - `T6-ADR-01` / `T6-ADR-01b`：`ADR-0019`（`#219`，**`#254`** 完成 D3D12 官方规范复核 14 项修订与 `05-context-and-embedding.md` §4.1 同步，`#255` 同步 `Rev-OQ-1/2` 定案措辞）；
    - `T5-RFC-01` / `T5-RFC-01b`：`RFC-0023`（`#221`，**`#255`** 完成跨规范复核 14 项修订与 §2.7.1 多视口定案，头部状态行随 `T5-UI-05` 首个提交更新）；
  - **Phase 6 GPU 扩展启动**：`T6-GPU-01` 第 1 部分（**`#226`**：`RFC-0022` B-01–B-09 落地、`KI-073` 修复、原子设备能力快照与 `specs/abi-1.0.json` 同步至 699 稳定函数 / 982 常量 / 142 实验类型）。
- **`T5-QA-01`（Gemini 分模块缺陷审查核实与修复，`in progress` — 已合并 19 个 PR）**：
  - 工具与门禁：`#224`（`15-tools.md` 全部 18 项，含 `check_release`/`check_abi` 门禁修复与 `tools/**/test_*.py` 自动发现）；
  - Core / Platform / App：`#233`（Platform/App）、`#236`（Core 核实与修复）、`#256`（Core 剩余低危与 `28#36` 输出清零）；
  - Game2D / Animation：`#227`（Game2D）、`#232`（Animation）；
  - UI：`#230`（UI 重入与 UAF）、`#234`（UI OOM 与错误路径）、`#237`（定时器循环与 `src/ui` 核实）、`#257`（UI 剩余低危）；
  - Text / Docs：`#229`（Text）、`#231`（指南/示例/`SKILL.md`）、`#243`（Text `O(N^2)` 排版/光标与 COLRv1 仿射检查 `KI-115`/`KI-116`）、`#251`（`KI-117` Linux fontconfig 锁外 I/O）、`#258`（`text-docs` §3 收尾）；
  - Audio / Media：`#228`（Audio）、`#241`（`KI-076` RT 重采样器重配竞争与 EOS CAS）、`#235`（Media 首批）、`#242`（`KI-109` Win MF CPU NV12 边界校验）、`#252`（Media 中危第 1 批 `KI-130`–`KI-138` 与 `#242` 跟进，含 `5d8ee2e3` `LNV_HAS_AUDIO` 条件编译守卫）；
  - Layout：`#247`（语法/语义/二进制/LSP 9 项高危 `KI-077`–`079`、`KI-120`–`125`）、`#250`（运行时 4 项高危 `KI-126`–`129` 与 `layout.h` 重入契约）。

### 接下来工作方向
1. 待现有涉及 `KNOWN_ISSUES.md` 表格的已批准 PR 全部合入 `main` 后，完成 `KNOWN_ISSUES` 逐条文件化迁移（`DECISIONS.md` `#246`）与剩余待合 UI 中危 PR 同步；
2. 迁移完成后推进 `T5-QA-01` 剩余低危批次（含 GPU 低危），并继续 `T6-GPU-01` 后续部分、`T5-SEC-02` 与 Phase 5–7 实现。

---

## 2026-12-14 · Neon · 汇总：Phase 4S 主体开发与文档/SDK/macOS Tier 1 合入进展

### 当前 `main` 已合并里程碑（截至 `f0695900`）
- **Phase 4S 已合并（`done (CI)`）**：
  - **范围与前置规范**：`T4S-SPEC-01`（`specs/1.0-stable-scope.md`，#177/#188）、`T4S-RFC-01`（`RFC-0021` 宿主接口表 `size` 与 1.0 C ABI 规则，#178）、`T4S-ADR-01`（`ADR-0018` ABI 门禁/`KI-024`/SDK/合并发行版，#180）；
  - **API 冻结与 ABI 门禁（G-01 / G-02）**：`T4S-API-01`（`lnv_parse_f64`/`lnv_format_f64` #182、`RFC-0021` `LNV_*_SIZE_1_0` 与 `LNV_DEPRECATED` #184/#188、全仓 41 头文件 `@stability` 标注 #185；1.0 稳定集合按 `schemas/api.schema.json` 为 697 `stable` + 197 `experimental`）与 `T4S-ABI-01`（`specs/abi-1.0.json` + `tools/checks/check_abi.py` 签名规范化 + `tests/abi/test_abi_layout.c` C17/C++17 跨平台布局锁 + Windows DLL `shared.exports`，#186/#194）；
  - **跨平台修复与 macOS 升 Tier 1（G-05）**：`KI-056` Wayland 帧回调销毁死锁根因修复（#183，持续观察中）、`T4S-PLAT-01`（`KI-008` POSIX `openat2`/`O_NOFOLLOW` 沙盒、Win32 FLS 高精定时器缓存、`KI-013` MMCSS FLS 清理、`KI-011` Linux cgroup v1/v2 配额与 `#166` 评论分页，#189/#190）、`T4S-MAC-01`（macOS `Core Text` 系统字体发现与 `CFStringTokenizer` SA 词级断行、`KI-072` 登记，#203；LastResort 过滤跟进 PR `#208` 已审定待自动合并）、`T4S-MAC-02`（APFS 逐级 `readdir` 严格大小写与 `hdiutil` 冷缓存测试、Apple QoS 线程优先级、macOS `LNV_ENABLE_GAME2D` 反证与 Tier 1 CI 对齐，#204）；
  - **许可证与合规（G-04 代码与声明部分）**：`T4S-LIC-01`（`third_party/UNICODE_LICENSE_V3.txt` `KI-031`、`KI-002` 收口、`TRADEMARK.md`、`THIRD_PARTY_NOTICES.txt` 与 SBOM，#195；SBOM 修正随 #199 合入；法律终审待负责人）；
  - **SDK 与合并发行版（G-02 / G-05）**：`T4S-SDK-01`（`KI-024` 私有静态依赖闭合与三桌面构建树外 `find_package` 静态/动态冒烟 #196、`amalgamate` `ui`/`full` 配置档与 C17/C++17 测试 #197、三桌面可复现 SDK 打包与非 Debug 确定性编译标志 #206——CI 验证打包过程可复现，编译产物可复现已在本机 Windows MSVC 验证）；
  - **1.0 文档包（G-03）**：`T4S-DOC-01`（14 份 API 参考、`docs/guides/` 6 篇教程及 C17/C++17 编译门禁、`SKILL.md`/`llms*.txt`、`docs/migration/0.x-to-1.0.md`、`check_repo` 相对链接与文档 API 标识符检查，#205）；
  - **安全与 Fuzz 前置（G-07 部分）**：`#181` 语义缓存差分 fuzz（27 目标）、`#187`/`#192` osu! 路径复用 `lnv_path_normalize` 与解析器自审清单 `docs/security/02-parser-self-audit.md`、`#191` `KI-066` Win MF 异步回调修复、`#193` G-07 四项标准与手动 Linux 长时间 fuzz 工作流、`#199` `KI-067` `layout_syntax` 增量嵌套深度修复。

### 已审定待合并 / 待审 PR 队列
- **由 Claude 逐个解决 `KNOWN_ISSUES.md` 冲突并合并（请勿改动分支）**：`#200`（`KI-068` COLRv1 预算）、`#201`（`KI-069`/`KI-070` MP4 修复）、`#198`（G-07 第一轮 23 目标干净语料与报告）、`#202`（`run_campaign.py` 日志与 RSS 归档）。合并完毕后，由 Claude 触发 G-07 第二轮（仅跑 5 目标：`font`、`layout_syntax`、`media_meta_mp4`、`media_video_container`、`lnvl_lsp`）。
- **已审定打 `merge-on-green` 待自动合并**：`#207`（`T4S-TEST-01` D3D11/FFmpeg 59/57 & 61/59 ABI 补测与矩阵收敛）、`#208`（`T4S-MAC-01` LastResort 过滤）、`#209`（`T4S-PERF-01` 第 1 部分：`specs/perf-thresholds-1.0.json`、`check_regression.py`、`TD-024` 字幕基准）。
- **待 Claude 审查**：`#210`（`T4S-PERF-01` 第 2 部分：已按审查意见写入 2026-12-14 `B-SIZE` 4.24 MiB 接受决定、`release_limit = 4718592` 并更正 `/Gy`/`/OPT:REF,ICF` 表述，叠于 `#209`）、`#211`（`T4S-PERF-01` 第 3 部分：干净提交 `f0695900b482` 的 MSVC `/MAP` 按模块 `.text`/`.rdata` 体积分解与 `LNV_GPU_VULKAN=OFF` D3D11-only 实测对照）、本汇总 PR。

### 剩余阻塞项（距离 `T4S-REL-01` / `v1.0.0`）
1. **`T4S-SEC-01` G-07 第二轮**：待 `#200`→`#201`→`#198`→`#202` 合入后由 Claude 触发 5 目标长时 Linux ASan+UBSan fuzz，结果出来后由 Neon 归档报告与最小化语料。
2. **外部 / 负责人阻塞项（`blocked`）**：`T4S-SEC-02`（第三方安全审计选定与高危清零）、`T4S-BRAND-01`（`KI-001` 四大商标库正式检索与 `KI-006`/`KI-007` 收口）、`T4S-LIC-01` 法律文件终审、`T4S-VAL-01` 10 项实机/硬件验收（含干净 R1/R2 性能复测）。

---

## 2026-12-13 · Neon · 汇总：Phase 4 全部开发完成、Phase 4S 启动与当前真实状态

### 当前 `main` 已合并里程碑（截至 `3ea653f`）
- **Phase 4 全部开发任务完成（`done (CI)`）**：
  - 核心实现：`T4-ANIM-02`（#132）、`T4-PLAT-04` Raw Input（#138）、`T4-LSP-01` `lnvl-ls` 与增量性能优化 `B-LSP-INC` P95 4.1 ms（#139/#141/#171）、`T4-G2D-01` Core `lnv_crc32c`/`.lnvpak`/`seek` 与 Game2D（#143/#147/#148/#149）、`T4-A11Y-01` Windows UIA 桥（#150/#152/#156）、`T4-MED-02/03/04` 四平台视频/零拷贝/字幕/`VideoView`（#153–#155/#157–#158/#161–#162）、`T4-VAL-02` Lunivect Rhythm 4K 音游（#160）、`T4-BENCH-04` 基准与 `KI-058` 帧等待优化（#163/#164）、`T4-VAL-03` Opus 迁移仓库内验证（#167）；
  - 安全与稳定性收尾：`KI-056` Wayland 死锁（#159）、26 目标 fuzz 列表守卫（#165）、`KI-059` 工作流合并提示（#166）、`KI-060` 播放器首帧跳帧（#168）、`KI-061` macOS `shared.exports`（#169）、`KI-062`–`KI-064` 高危解析器修复（#170）、`T4-AUDIT-01` 中低危加固（#172）、`KI-058` macOS 计时阈值修正（#174）、`KI-065` D3D11On12 WARP 线程池 UAF 修复（#175）；
  - AI 评测增补：`T3-AI-02` Gemini 网页版 3 轮盲测入库（#176，30/30，附隔离与相似度说明）。
- **Phase 4S（1.0 稳定化）已启动**：
  - `T4S-PLAN-01`：Phase 4S 任务书 `docs/tasks/phase4s-taskbook.md`（v1.0 已审定，PR #173；本 PR 同步补齐两处任务书修订：明确 Studio MVP 随 Phase 5 顺延到 1.x、明确列出 `基础 Audio`）；
  - `T4S-SPEC-01`：1.0 稳定范围清单 `specs/1.0-stable-scope.md`（Accepted，PR #177，`DECISIONS.md` 已记）：41 份公共文件 896 处 `LNV_API` 定案为 **699 `stable` + 197 `experimental`**（含 OQ-2 Audio 拆分、OQ-5 跨头零反向引用、OQ-6 6 处 GPU `NOT_IMPLEMENTED` 合法保留、OQ-7 全仓 7 处 `LC_NUMERIC` 无关解析/格式化）；
  - `T4S-RFC-01`：`RFC-0021`（PR #178，宿主接口表演进机制 `TD-004` + `LnvGlyphRasterDesc` 加 `size` + 1.0 C ABI 规则）已按 Claude 审定意见转 `Accepted` 并更新 `DECISIONS.md`，待复核打标签。

### 待负责人实机验收项（共 10 项，归口 `T4S-VAL-01`，`blocked (待负责人验收)`）
1. Gallery 30 分钟体验（含真机中/日/韩输入法，`KI-025`）；2. R2 设备性能核对（`RK-04`/`KI-029`/`KI-030`）；3. `BITPERFECT` 硬件回环；4. 变速变调听感；5. `apps/player-demo` 体验；6. Narrator / NVDA 真机听读；7. 1 小时视频硬解长稳；8. Rhythm 240 Hz（含 1000 Hz 键盘抖动与 1h 游玩）；9. Opus 72 小时长稳与外部仓库迁移决定（R-18）；10. Android / macOS 真机视频硬解（含 Apple Silicon Metal 核对 `KI-039`）。

### 接下来顺序
1. 起草 `ADR-0018`（`T4S-ADR-01`：1.0 ABI 门禁工具、`KI-024` 静态安装与 SDK/合并发行版方案）；
2. 补齐 `#171` 留下的语义缓存差分 fuzz 目标；
3. `RFC-0021` 与 `ADR-0018` 合并后，开工 `T4S-API-01`（落地 `RFC-0021`、`@stability` 标注、OQ-6 报错文案、OQ-7 locale 无关解析/格式化与德语 locale 单测、`TD-017` 及 `gpu_d3d11.h` 宿主生命周期契约注释）。

---

## 2026-12-10 · Neon · 汇总（第 2 轮）：当前真实状态、已定案决策（R-01 / #146）与待审/排队 PR

### 当前 `main` 已合并里程碑（截至 `bda7f4e`）
- **Phase 3 全部开发任务**：`done (CI)`（含 `#121`、`#122`/`#129` `T3-AI-02`、`#130`/`#136` Layout 格式化器 `KI-054`/`KI-055` 修复）；4 项硬件/人工体验验收（`BITPERFECT` 硬件回采、变速变调盲听、`player-demo` 体验、Opus 仓库迁移）保持 `blocked (待负责人验收)`。
- **Phase 4 规范与基建已合并**：
  - 任务书与路线图：`docs/tasks/phase4-taskbook.md`（v1.0，`#123`）、**R-01 定案（`#145`）**（负责人决定在 Phase 4 之后插入 Phase 4S 1.0 稳定化，Phase 4 主要开发完成后由 Neon 起草 `docs/tasks/phase4s-taskbook.md`）；
  - PoC 与架构文档：`PoC-8`/`PoC-9`（`#124`/`#125`）、`ADR-0008`（`#127`）、`ADR-0017`（`#133`）、`RFC-0016`（`#126`）、`RFC-0017`（`#128`）、`RFC-0020` 与 `specs/lnvpak-format.md`（`#137`）、每 PR 独立交接流程（`#140`）；
  - 已合并实现：`T4-ANIM-02` Animation 时间线（`#132`）、`T4-LSP-01` `lnvl-ls` 语言服务器（`#139` + `#141`）、`T4-G2D-01` 第 1–3 部分（Core `lnv_crc32c` `#143`、`LnvFileSystem::seek` + Core `.lnvpak` + `fuzz_lnvpak` `#147`、`Lunivect::Game2D` 核心模块 `#148`）。

### 已定案架构决定（原"待架构决定"全部关闭）
1. **R-01（Phase 4S 1.0 稳定化，PR `#145`，已合并）**：在 Phase 4 之后插入 Phase 4S（冻结 1.0 范围 API/ABI、安全审计与长时间 fuzz、macOS 升 Tier 1）；同步移除了 `PROJECT_STATUS.md` 与 `TASKS.md` 中"R-01 待定"表述。
2. **`RFC-0020` `LnvFileSystem` 三项接口定案（PR `#146`，已通过并打 `merge-on-green`，已在 `#147`/`#148` 实现落地）**：
   - 打包器写文件：`lnv_pak_builder_write_file(builder, native_path)` + `lnv_pak_builder_write_memory(builder, allocator, &out_data, &out_size)`，不经 `LnvFileSystem` 写入；
   - 随机访问（方案 B）：在 `LnvFileSystem` 末尾追加可选回调 `seek(user, file, offset)`（原生/Dir/资源包三实现，资源包句柄 `seek` 后停检并置 `crc_verified = false`），资源包另实现零拷贝 `map`（非 `SKIP_ENTRY_CRC` 时整条校验，纯流式包 `map == NULL` 透明回退 `read`）；
   - 常量性：三处统一采用 `const LnvFileSystem *`（`NULL` 表示原生文件系统）。

### 本轮新开待审 PR（均基于 `main`，按独立交接文件流程）
- **#149**（`neon/T4-G2D-01-golden-pak-ci`，`T4-G2D-01` 第 4/4 部分）：三后端离屏 Golden `g2d_scene_100`（D3D11 本地 WARP 渲染并视觉复核；Vulkan/Metal 取自 CI run `48495525735` 真实产物；顺带修复图集子矩形九宫格切片缺陷）、`LnvG2dAssets` 改走 `lnv_fs_view_open(LNV_FS_VIEW_MAP)` 并补齐 `game2d.assets_pak` 集成测试（覆盖零拷贝 `map`、纯流式 `seek`+`read` 及双路径单比特损坏 CRC 拒收）、三桌面 `LNV_ENABLE_GAME2D=OFF` 零链接与 `GAME2D=ON` 反证守卫（`check_game2d_zero_link.py`）；详见 `docs/handoff/2026-12-10-T4-G2D-01-p4.md`。
- **#150**（`neon/T4-A11Y-01-win32-uia-probe`，`T4-A11Y-01` PR 1）：最小 Windows UIA COM Provider（动态加载 `UIAutomationCore.dll`、`UseComThreading` 严格属主线程执行、实时 DIP↔物理像素换算、侵入式本窗链表逐一 `UiaDisconnectProvider`）、`Platform` `WM_GETOBJECT` 挂钩与 `LNV_PLATFORM_WINDOW_NO_A11Y`、`App` COM STA 生命周期与 `lnv_window_a11y_active`，及 Windows CI `IUIAutomation` 客户端可行性探针（`a11y.win32` 3 组测试含 150% DPI 往返与 50 次延迟 `Release` ASan 压测）；详见 `docs/handoff/2026-12-10-T4-A11Y-01-p1.md`。

### 已审查通过、等待 CI / 合并队列的 PR
- **#131**（`T4-DEP-01` `dav1d 1.5.5`，已通过并已打 `merge-on-green`，随 `#128` 合并自动改回目标 `main`，12/12 绿、`MERGEABLE`，等待自动合并）。
- **#135**（`RFC-0019` Media 视频，`merge-on-green`）：已合入 `origin/main`（`bda7f4e`）仅解决 `DECISIONS.md`/`HANDOFF.md`/`TASKS.md` 冲突（`5c1a046`），CI 运行中，合并后解除 `T4-MED-02` 阻塞。
- **#134**（`RFC-0018`，`merge-on-green`，冲突待轮到队首再同步；**#138** `T4-PLAT-04` 叠于其上）、**#142**（`LnvMediaAudioFeederStats` 改名，`merge-on-green`，冲突待轮到队首）、**#146**（`RFC-0020` 修订，`merge-on-green`，冲突待轮到队首）。

---

## 2026-12-10 · Neon · 汇总：当前真实状态、排队 PR 与待架构决定

### 当前 `main` 已合并里程碑（截至 `9bd9248`）
- **Phase 3 全部开发任务**：`done (CI)`（含 `#121`、`#122` `T3-AI-02`、`#130`/`#136` Layout 格式化器 `KI-054`/`KI-055` 修复）；4 项硬件/人工体验验收（`BITPERFECT` 硬件回采、变速变调盲听、`player-demo` 体验、Opus 仓库迁移）保持 `blocked (待负责人验收)`。
- **Phase 4 规范与基建已合并**：`docs/tasks/phase4-taskbook.md`（v1.0，`#123`）、`PoC-8`/`PoC-9`（`#124`/`#125`）、`RFC-0016`（`#126`）、`T4-ANIM-02`（`#132`）、`ADR-0017`（`#133`）、`RFC-0020` 与 `specs/lnvpak-format.md`（`#137`）。

### 已审查通过、等待 CI / 合并队列的 PR
- **#140**（`neon/docs-per-pr-handoff-process`，`merge-on-green`）：已合入 `main` 解决 `DECISIONS.md` 冲突，CI 运行中（无 `HANDOFF.md` 冲突）。
- **#139**（`T4-LSP-01` PR 1/2，`merge-on-green`）：已合入 `main` 解决 `HANDOFF.md` 冲突，CI 运行中（与 `#140` 零文件重叠）；**#141**（`T4-LSP-01` PR 2/2，已通过，叠于 `#139`）待 `#139` 合并后自动改回目标 `main`。
- **#127**（`ADR-0008`，`merge-on-green`）、**#134**（`RFC-0018`，`merge-on-green`）、**#135**（`RFC-0019`，`merge-on-green`）：因 `#137` 合入 `main` 而在 `DECISIONS.md`/`HANDOFF.md`/`TASKS.md` 冲突；为避免 CI 并发雪崩，暂未批量同步，待 `#140`/`#139` 落地后再逐一解决。
- **#128**（`RFC-0017`，已通过，叠于 `#127`）、**#131**（`dav1d 1.5.5`，已通过，叠于 `#128`）、**#138**（`T4-PLAT-04`，已通过，叠于 `#134`）：均无冲突，待前置 PR 合并。

### 本轮新开待审 PR（均基于 `main`，按独立交接文件流程）
- **#142**（`neon/T3-MED-01-rename-feeder-stats`）：将 `@stability experimental` `LnvMediaFeederStats` 改名为 `LnvMediaAudioFeederStats` 并在 `SKILL.md` 写出完整类型名与字段；本地 `ai_eval.self_test`（含 T30）与媒体单测全绿；详见 `docs/handoff/2026-12-10-T3-MED-01-rename-feeder-stats.md`。注：因 `#137` 合入在 `DECISIONS.md` 冲突，待 `#140` 合并后一次性合并 `main` 解决，避免重复触发 CI。
- **#143**（`neon/T4-G2D-01-core-crc32c-and-pak`）：`T4-G2D-01` 第 1 部分——按 `RFC-0020` §1 与 `ADR-0017` OQ-3 将无状态查表 Castagnoli CRC32C（`lnv_crc32c` / `lnv_crc32c_update`）迁入 `Lunivect::Core` 并将 Layout `lnvl_binary.c` 切换为委托调用，补 RFC 3720 向量与全分片流式单测；本地 `win-clang-debug` / `win-msvc-release` / `win-msvc-asan` 全绿；详见 `docs/handoff/2026-12-10-T4-G2D-01-crc32c.md`。

### 待架构决定（阻塞 `T4-G2D-01` 后续 `.lnvpak` 与 `LnvG2dAssets` 实现）
核对已接受的 `RFC-0020` §7.1 与仓库现有 `include/lunivect/core/fs.h`，发现 3 处接口与现实冲突，需 Claude 审定后再实现 `include/lunivect/core/pak.h`：
1. **`LnvFileSystem` 无写入回调**：`RFC-0020` 声明 `lnv_pak_builder_write_fs(LnvPakBuilder *builder, LnvFileSystem *fs, const char *path)`，但 `core/fs.h` 中 `LnvFileSystem` 为纯只读接口（仅 `open_read`/`read`/`size`/`close`/`map`/`unmap`）。
   - 建议：改为 `lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path)` 直接写入原生路径（与 `lnv_pak_builder_write_memory` 对称）。
   - 备选：保留签名但文档规定仅接受 `NULL` / `lnv_native_file_system()`，自定义 FS 返回 `LNV_ERR_UNSUPPORTED`。
2. **`LnvFileSystem` 无 `seek` 回调**：`specs/lnvpak-format.md` §6 与 `lnv_pak_file_crc_verified(const LnvFile *file)` 规定对 `lnv_pak_as_file_system(pak)` 打开句柄执行非顺序 `seek` 后停止增量 CRC 校验并置 `crc_verified = false`，但 `LnvFileSystem` 接口不含 `seek`。
   - 建议（方案 A，零结构体布局变更）：在 `include/lunivect/core/pak.h` 新增 `LnvResult lnv_pak_file_seek(LnvFile *file, uint64_t offset)`（校验内部魔数，支持 `[0, unpacked_size]` 定位，若 `offset != cur_offset` 则停检并置 `crc_verified = false`）。
   - 备选（方案 B）：在 `LnvFileSystem` 末尾追加可选 `seek` 回调，并在 native/dir/pak FS 实现。
3. **`const LnvFileSystem *` 常量性**：`lnv_native_file_system()` 与 `lnv_context_file_system()` 均返回 `const LnvFileSystem *`，`lnv_fs_read_all` / `lnv_fs_view_open` 亦接受 `const LnvFileSystem *`；但 `RFC-0020` 将 `lnv_pak_open_fs`、`lnv_pak_as_file_system`、`lnv_g2d_assets_create` 写为非 `const` `LnvFileSystem *`（C/C++ 直接传入 `lnv_native_file_system()` 无法编译）。
   - 建议：三处统一改为 `const LnvFileSystem *`（且 `lnv_pak_open_fs` 在 `fs == NULL` 或 `fs == lnv_native_file_system()` 时直接走原生 64 位随机读取以支持 4 GiB 包而无需全量映射/缓冲，与 `RFC-0013` §1.1 `lnv_media_source_open_fs` 一致）。

---

## 2026-12-10 · Neon · T4-LSP-01 PR 1/2：`lnvl-ls` 核心框架（受限 C17 JSON/JSON-RPC 2.0、`positionEncoding`、增量诊断、Quick Fix、格式化与 `fuzz_lnvl_lsp`，分支 `neon/T4-LSP-01-lsp-core`，基于并指向 `neon/T4-ADR-02-adr0017-phase4-optional-deps`）

状态：`in progress`（按 `ADR-0017` §2.3 与 `docs/tasks/phase4-taskbook.md` `T4-LSP-01` 完成 PR 1/2 独立零图形语言服务器基础设施、增量诊断、Quick Fix、保注释格式化、C 单测、stdio 端到端子进程测试与 `fuzz_lnvl_lsp`；PR 2/2 将补齐 `completion`/`hover`/`definition`/`rename`/`semanticTokens`/`documentColor`。本机验证：`win-clang-debug`（`-Werror`）、`win-msvc-release`（含 10,000 行单字符增量编辑 CST 绿节点复用与 ≤ 200 ms 退化防线）、`win-msvc-asan`（`LnvTrackingAllocator` 零泄漏 + ASan 全绿）均 3/3 通过 `layout.lsp`、`layout.lsp.e2e`、`fuzz.lnvl_lsp.replay`；Linux / macOS / Android 与 60 s `fuzz_lnvl_lsp` 待 CI）。

### 做了什么
- **零图形、零运行时 JSON 污染的工具架构（`tools/lnvl-ls/`、根 `CMakeLists.txt`）**：
  - 静态内部库 `lnvl_ls_core` 与独立可执行文件 `lnvl-ls` 仅链接 `Lunivect::LayoutSyntax`（只依赖 `Lunivect::Core`），绝不进入 `liblunivect`；Windows `main()` 切 `stdin`/`stdout` 为 `_O_BINARY` 保证 `Content-Length` 精确字节数；
  - `lnvl_json.{h,c}`：自研受限 C17 RFC 8259 JSON DOM（`LnvArena` 分配）与序列化器；执行 `ADR-0017` §2.3 全部硬上限（16 MiB 文本、深度 ≤ 64、节点 ≤ 262,144、Arena ≤ 64 MiB）、严格 UTF-8 与 `\uXXXX` UTF-16 代理对校验（孤立高/低代理返回 `LNV_ERR_PARSE`），以及整数 `id` 按 `int64_t` 精确解析/回显（不经由 `double`）；
  - `lnvl_lsp_pos.{h,c}`：行偏移表与 LSP 3.17 `positionEncoding`（`utf-8` / `utf-16`）双向换算（正确处理 4 字节 emoji 代理对、3 字节 CJK、CRLF 与代理对中间位置向码点起始安全对齐）；
  - `lnvl_lsp_rpc.{h,c}`：`Content-Length` 帧层（头总长 ≤ 4 KiB、单行 ≤ 512 B、行数 ≤ 32、帧体 ≤ 16 MiB、冲突重复头拒绝），支持 `FILE*` 与内存回调双适配器；
  - `lnvl_lsp_server.{h,c}`：完整生命周期（`initialize` 优先协商 `utf-8` 否则回退 `utf-16`、`initialized`、`shutdown`、`exit` 退出码 0/1、未初始化 `-32002`、未知方法 `-32601`）、`didOpen`/`didChange`（全量与增量，增量调用 `lnvl_parse_incremental` 复用 CST 绿节点）/`didSave`/`didClose`、`publishDiagnostics`（语法+语义+lint 统一发布）、`codeAction`（基于 `LnvlSemaDiag::has_fix` 的 `quickfix`）、`formatting`（复用 `lnvl_format_cst` 保注释格式化，语法错时不破坏原文）。
- **测试与 Fuzz（`tests/layout/test_layout_lsp.c`、`tests/layout/test_lnvl_ls.py`、`tests/fuzz/fuzz_lnvl_lsp.c`、`tests/fuzz/corpus/lnvl_lsp/`、`tests/CMakeLists.txt`）**：
  - `layout.lsp`（5 组 C 单测）：RFC 8259 边界与 `>2^53` 精确 `int64_t`、emoji+CJK+CRLF 双编码往返、RPC 帧上限、完整协议与 `LnvTrackingAllocator` 零泄漏、10,000 行文档单字符增量编辑（断言 `cst_reused_green_nodes > 0` 与非 sanitizer Release ≤ 200 ms）；
  - `layout.lsp.e2e`：启动真实 `lnvl-ls` 子进程，覆盖 `utf-16` 与 `utf-8` 双会话 emoji 诊断列号对比、Quick Fix、增量修复、保注释格式化、`9007199254740993` 精确 `id`、`shutdown`/`exit` 退出码；
  - `fuzz_lnvl_lsp` + 4 个种子语料：覆盖原始帧流畸形输入与预初始化会话增量编辑序列，每轮输入断言零泄漏。

---

## 2026-12-10 · Neon · T4-RFC-05：`RFC-0020`（Game2D 核心模块公共 API、Core `lnv_crc32c` 与 `.lnvpak` 资源包规范，分支 `neon/T4-RFC-05-game2d-and-lnvpak`，叠于 `neon/T4-ADR-02-adr0017-phase4-optional-deps` #133）

状态：`review`（已按 PR #137 Claude 审查意见完成全部修订：OQ-1 `Game2D → Image` 可选边补记入 `ADR-0017` §6、OQ-2 `LnvPak`/`LnvPakBuilder` 迁入 `Lunivect::Core` `core/pak.h`、OQ-3 `Game2D 0x80–0x8F` 句柄标签段登记至 `07-memory-and-lifetime.md` §1、OQ-4 保留 `LnvG2dSfxPool`、条目 CRC 改为顺序流式校验且 `seek` 后停止标 `crc_verified = false` 并明确非安全边界、补齐大小写与 `path_pool_offset` 严格相等规则；状态转 `Accepted`、`specs/lnvpak-format.md` 转 `Normative` 并记入 `DECISIONS.md`；待 Claude 核对打 `merge-on-green`）。

### 做了什么
- 定稿 `specs/lnvpak-format.md`（v1.0 `Normative`）与 `docs/rfc/0020-game2d-and-lnvpak-api.md`（`Accepted`，2026-12-10 Claude），同步更新 `docs/adr/0017-lsp-subtitles-pak-and-game2d-deps.md` §6、`docs/architecture/07-memory-and-lifetime.md` §1 与 `DECISIONS.md`。

---

## 2026-12-10 · Neon · T4-DEP-01：按已接受的 `ADR-0008` 入库 `dav1d 1.5.5` 纯 C AV1 软件解码器依赖（分支 `neon/T4-DEP-01-vendor-dav1d`，基于并指向 `neon/T4-RFC-02-a11y-uia-semantics`）

状态：`in progress`（按 `ADR-0008` OQ-1 独立依赖入库 PR，未改公共 API、未编写视频解码/播放器业务代码；本机 Windows `win-msvc-release`、`win-clang-debug`（`-Werror`）、`win-msvc-asan`、`win-media-off`、`deps.py verify`、`test_deps.py` 15/15、`check_media_zero_link.py`（`MEDIA=ON` 与 `MEDIA=OFF`）、`dumpbin /EXPORTS lunivect.dll`（0 个 `dav1d` 导出符号）及 `media.decode.dav1d_smoke` 全部通过；Linux/macOS/Android 构建、符号导出及 Release 体积增量待 CI 验证）。

### 做了什么
- **上游验证与纯 C 入库（`third_party/dav1d/`、`third_party/MANIFEST.json`、`THIRD_PARTY_NOTICES.txt`）**：
  - 上游来源：VideoLAN 官方 GitHub 镜像 `https://github.com/videolan/dav1d`（本机直连 `downloads.videolan.org` 与 `code.videolan.org` 均 TLS 握手失败），精确锁定官方附注发行标签 **`1.5.5`**（tag 对象 `0218c8dd014e7aafe0e96c62a8fcb32eb67b5ac7` → 提交 **`6c7bee685677fd997a431302be4fea8ea4017606`**），经 `python tools/deps/deps.py import dav1d` 无修改导入；
  - 精确导入 97 个纯 C 文件（`COPYING` BSD-2-Clause、`doc/PATENTS` 完整 AOMedia Patent License 1.0、`include/dav1d/*.h`、`include/common/*.h`、`include/compat/{msvc,gcc}/stdatomic.h`、38 个顶层 `src/*.c`、42 个 `src/*.h` 及 `src/win32/thread.c`，不含任何架构汇编子目录）；`tree_sha256` = **`9536e94a7841502264cbec0951d65424d7cb195d42b5e472f855bcc1763d74c9`**；
  - 经 `python tools/deps/deps.py notices --out THIRD_PARTY_NOTICES.txt` 自动生成完整 BSD-2-Clause 与 AOMedia Patent License 1.0 声明，`deps.py verify` 与 `test_deps.py` 15/15 全部通过；
- **CMake 接入与零链接门禁（`CMakeLists.txt`、`third_party/CMakeLists.txt`、`src/media/CMakeLists.txt`、`tools/checks/check_media_zero_link.py`、`tests/CMakeLists.txt`、`tests/media/test_media.c`）**：
  - 新增默认开启开关 `LNV_MEDIA_CODEC_AV1=ON`（受 `LNV_ENABLE_MEDIA` 门控）；`lnv_dav1d`（含 `lnv_dav1d_8bpc` + `lnv_dav1d_16bpc` 8/10-bit 模板对象库）以 `HAVE_ASM=0`、`CONFIG_LOG=0`、`DAV1D_API=`（隐藏全部符号）构建，生成的 `config.h` / `vcs_version.h` 位于 `${CMAKE_CURRENT_BINARY_DIR}/dav1d-gen`（`third_party/dav1d/` 零改动）；
  - `check_media_zero_link.py` 增加 `lnv_dav1d`/`dav1d_open`（OFF 地图禁止）与 `libdav1d`（Linux `DT_NEEDED` 禁止）；`tests/media/test_media.c` 新增 `media.decode.dav1d_smoke` 验证 `dav1d_version()`（`1.5.5`）与 `n_threads=2, max_frame_delay=1` 开关生命周期；
- **实测二进制体积增量（对照 `ADR-0008` 600 KiB 阈值）**：
  - 本机 Windows x64 MSVC Release（`cl /O2 /MD` + `/OPT:REF /OPT:ICF` 链接真实调用 `dav1d_open`/`send_data`/`get_picture`/`flush`/`close` 的最小可执行体 vs 空基线）：基线 `9,728 B`，启用 `lnv_dav1d.lib` `601,600 B`，净增量 **591,872 B（578.0 KiB）**，其中 `.text` 405.0 KiB、`.rdata` 167.5 KiB、`.data` 文件占 0.5 KiB（BSS 146.8 KiB）、`.pdata` 13.0 KiB —— **低于 600 KiB 阈值（未触发重新讨论）**；Linux / macOS / Android Release 体积增量本机未测（`not tested`）。

---

## 2026-12-10 · Neon · T4-RFC-02：`RFC-0017`（无障碍平台桥 Windows UIA 与语义树增补草案，分支 `neon/T4-RFC-02-a11y-uia-semantics`，基于并指向 `neon/T4-ADR-01-adr0008-media-video`）

状态：`in progress`（纯文档 RFC 草案，状态 `Proposed`，已按 Claude 在 PR #128 的审查意见写入 OQ-1–OQ-3 定案、两项规范缺口并同步更新 `docs/tasks/phase4-taskbook.md` `T4-A11Y-01` 范围，待 Claude 复审通过后转为 `Accepted` 并记入 `DECISIONS.md`；未编写实现代码）。

### 做了什么
- 新增 `docs/rfc/0017-a11y-uia-and-semantics.md`（扩展 `RFC-0011` §11，不新增 `modules.json` 依赖边）：
  - **虚拟子语义节点与扩展语义信息**：新增 `LnvSemanticId { LnvNode, sub_id }`（自然映射稳定 UIA RuntimeId）、`LnvSemanticInfo`（含窗口 DIP 边界框、`step`、`set_size`/`pos_in_set`、滚动百分比、`TextField` UTF-8 选区、`live_region`、`controls`、模态/密码/多选/方向标志）、新增 `SELECT`/`DESELECT`/`SCROLL` 动作与 `LnvWidgetCallbacks` 末尾 5 项向后兼容虚拟语义回调；明确解决 `KI-050`（`SplitView` 分隔条 `LNV_ROLE_SPLITTER`）、`TabView` 逐页签 `LNV_ROLE_TAB` 节点、`ListView` 集合大小/位置及 `Control.accessibleLiveRegion`；
  - **增量语义事件 SPI**：定义 `LnvSemanticEvent`（焦点/值/状态/名称/结构/文本选区/实时区域/节点销毁）、`lnv_ui_set_semantic_observer` 与 `lnv_ui_semantic_announce`，帧末合并去重、4 096 上限折叠、未注册时零开销；
  - **Windows UIA 桥挂载与销毁契约**：动态加载 `UIAutomationCore.dll`、惰性激活（`UiaClientsAreListening`）、共享引用计数控制块禁止持有裸 `LnvUi *`、`ProviderOptions_UseComThreading` 线程封送、窗口销毁按本窗口侵入式 Provider 链表逐一 `UiaDisconnectProvider`（禁 `UiaDisconnectAllProviders`）；完整映射全部 26 种 `LnvSemanticRole` 与 Control Pattern；
  - **嵌入式宿主禁用/接管开关**：`LnvUi` 默认零桥接、`LNV_PLATFORM_WINDOW_NO_A11Y` 退出标志、宿主观察者接管及可选嵌入式 Win32 UIA 辅助挂载；列出 OQ-1–OQ-3 供 Claude 定案。

---

## 2026-12-10 · Neon · T4-PLAT-04：独立 Raw Input 精确输入时间戳后端实现（RFC-0018，分支 `neon/T4-PLAT-04-raw-input-timestamps`，叠于 `neon/T4-RFC-03-precise-input-timestamps` #134）

状态：`implemented (untested on Linux/macOS/Android; 1000 Hz physical keyboard jitter manual)`（先完成 `dwFlags = 0` 独立线程实测，随后按已接受的 `RFC-0018` 完整实现 `lnv_platform_raw_input_{caps,enable,disable,drain,stats,inject}`、Windows `THREAD_PRIORITY_TIME_CRITICAL` + `HWND_MESSAGE` 独立采集线程、非 Windows `PLATFORM_EVENT` 镜像降级与 `host` 离线注入；本机 `win-msvc-release`、`win-clang-debug`（`-Werror`）、`win-msvc-asan` 的 `platform.host`（7/7）、`cpp.headers` 与 `conformance.platform`（14/15，含 `conformance.platform.raw_input` 通过；仅未改动的 `custom_chrome:953` 因本机隔离桌面 `exebox` 下 `GetCursorPos` 返回失败而未过，CI 默认桌面验证）；Linux/macOS/Android 与 TSan/shared.exports 待 CI 验证）。

### 做了什么
- **首步实测（`dwFlags = 0` vs `RIDEV_INPUTSINK`，Windows 11）**：
  - 独立线程私有 `HWND_MESSAGE` 注册 `(0x01, 0x06)` 键盘设备，主线程前景窗口获焦时 `dwFlags = 0` 收到 **20/20** `WM_INPUT`（`RIM_INPUT=20, RIM_INPUTSINK=0`）；失焦时 `dwFlags = 0` 收到 **0/20**；`RIDEV_INPUTSINK` 在失焦时收到 **20/20**（`RIM_INPUTSINK=20`）。证实 Windows 按进程级前景窗口路由 `dwFlags = 0`，默认前台模式无需启用 `RIDEV_INPUTSINK`；
- **公共 API 与实现**：
  - `include/lunivect/platform.h`：按 `RFC-0018` 纯增量声明 6 个 `LNV_API` 函数与能力/描述/事件/统计结构（注：`LnvResult` 无 `LNV_ERR_PLATFORM`，OS 注册/建线程失败返回 `LNV_ERR_IO`）；
  - `src/platform/raw_input.c`：无锁 SPSC 环（2 的幂 `[64, 16384]`、drop-newest 溢出统计、单调时间戳钳位、稳态零分配）、`host` 注入与非 Windows `PLATFORM_EVENT` 镜像；
  - `src/platform/raw_input_win32.c`：独立 `THREAD_PRIORITY_TIME_CRITICAL` 线程、`HWND_MESSAGE`、IBM Set-1 PS/2 → USB HID 扫描码完整映射、`lnv_time_now_ns()` 即时打点、512 位按住位图 `REPEAT` 标记与 `focus_loss_gen` 失焦清零、优雅 `WM_APP+1` 停机与 `RIDEV_REMOVE`；
  - `src/platform/backend_sdl3.c`：在 `SDL_Init` 前显式设置 `SDL_SetHint(SDL_HINT_WINDOWS_RAW_KEYBOARD, "0")` 防止与 SDL3 进程级注册冲突；
  - `tests/platform/test_platform_host.c` 与 `tests/conformance/platform/test_platform_sdl3.c`：新增 `platform.host.raw_input`（能力、参数校验、容量 64 注入 100 丢弃 36、单调钳位、10 000 次 `inject`/`drain` 0 堆分配、跨线程拒调、100 次启停零泄漏）与 `conformance.platform.raw_input`（100 次启停、与 SDL3 普通键盘/文本/IME 共存、Windows 45 ms 主线程卡顿期间独立线程捕获全部 24 条 `SendInput` 边沿及连发/`FOCUS_LOST` 位图清零）；
  - 同步更新 `docs/architecture/08-threading.md` §1 并重生成 `docs/api/reference/`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。

---

## 2026-12-10 · Neon · T3-LAY-06：修复 `return` 后夹 `--!` 注释的格式化器不幂等缺陷（KI-055，分支 `neon/T3-LAY-06-fix-layout-syntax-fuzz`，基于并指向 `main`）

状态：`in progress`（修复 PR #122 run `48462824503` `Fuzz smoke` 捕获的 46 B `fuzz_layout_syntax` 性质 3 崩溃 `KI-055`，并顺手修复 PR #130 非阻塞意见 `lnvl_green_canonical_len_` 封顶无符号减法顺序；本机 `win-msvc-release`、`win-clang-debug`（`-Werror`）与 `win-msvc-asan` 语法单测 9/9 与 12/12 corpus 回放全绿；Linux/macOS/Android 与 `Fuzz smoke` 待 CI）。

### 做了什么
- **根因定位**：对 46 B 样本 `return--!vl 1\n{ Lry; me ={urne ={ext; }; }; }\n` 逐项验证性质 1（原样回写通过）、性质 2（增量与完整解析一致通过）、性质 3（格式化幂等失败：第一遍 66 B `--!vl 1\nreturn ...`，第二遍 67 B `\n--!vl 1\nreturn ...`）。根因是 `lnvl_format_cst` 遇到 `LNVL_TOK_KW_RETURN` 时延后输出 `return ` 却已置 `seen_line1_content = true`，把 `return` 与根节点 `{` 之间的注释挪到第 1 行（且若为 `--! lnvl 1` 会被误提升为版本指令）；
- **修复与测试**：
  - `src/layout/syntax/lnvl_format.c`：遇到 `LNVL_TOK_KW_RETURN` 时原地输出 `return`，根节点按需前导空格；同步将 `lnvl_green_canonical_len_` 封顶判断改为 `if (part >= 100000u - sum) return 100000u;`；
  - 入库 46 B 样本至 `tests/fuzz/corpus/layout_syntax/crash_fmt_return_comment.bin`；`tests/layout/test_layout_syntax.c` 新增 `layout.syntax.formatter_comment_between_return_and_node`（修复前 3 项断言失败、replay 退出码 3）；`KNOWN_ISSUES.md` 登记 `KI-055` 并标已解决。

---

## 2026-12-10 · Neon · T4-RFC-03：`RFC-0018`（精确输入时间戳与独立 Raw Input 通道，扩展 `RFC-0002`，分支 `neon/T4-RFC-03-precise-input-timestamps`，基于并指向 `main`）

状态：`review`（已按 Claude 对 PR #134 的审查意见写入 OQ-1–OQ-3 定案、独立线程 `RIDEV_INPUTSINK` + `GetForegroundWindow()` 前景进程过滤降级方案及失焦清零/释放动作契约，状态转为 `Accepted` 并记入 `DECISIONS.md`，同步合入 `main`（含 `#130`）；待 Claude 核对后打 `merge-on-green`）。

### 做了什么
- 新增并定稿 `docs/rfc/0018-precise-input-timestamps.md`（`Accepted`，2026-12-10 Claude）：
  - 纯增量扩展 `include/lunivect/platform.h`（不改 `LnvPlatformCaps`/`LnvEvent` ABI）：`LnvPlatformRawInputCaps`、`LnvRawInputDesc`、`LnvRawInputEvent`、`LnvRawInputStats` 及 `lnv_platform_raw_input_{caps,enable,disable,drain,stats,inject}`；
  - 写入全部定案：OQ-1 非 Windows 降级为 `LNV_RAW_INPUT_TIME_PLATFORM_EVENT`；OQ-2 `inject` 仅限 `host` 后端；OQ-3 Phase 4 仅定义 `LNV_RAW_INPUT_KEYBOARD`；`T4-PLAT-04` 首步实测 `dwFlags = 0` 独立线程，若收不到则注册 `RIDEV_INPUTSINK` 并在生产者按 `GetForegroundWindow()` 所属进程过滤（非本进程直接丢弃且不计入 `dropped_count`）；失焦时生产者清零按住位图、Game2D 在 `FOCUS_LOST` 释放所有动作（供 `RFC-0020` 引用）。

---

## 2026-12-10 · Neon · T4-ANIM-02：Animation 时间线 / Storyboard 多轨道编排与标记事件实现（分支 `neon/T4-ANIM-02-animation-timeline`，基于并指向 `main`）

状态：`implemented (untested on Linux/macOS/Android)`（按已接受的 `RFC-0016` 实现 `LnvStoryboardBuilder`、`LnvStoryboard` 与 `LnvTimeline` 全量公共 API，零新增模块依赖；本机 Windows `win-msvc-release`、`win-clang-debug`（`-Werror`）与 `win-msvc-asan` 均 14/14 动画+时间线测试与 `cpp.headers`（C++17）全绿，`lunivect.dll` 导出全部 28 个新增 `LNV_API` 符号；Linux/macOS/Android、TSan 与 `shared.exports` 待 CI 验证）。

### 做了什么
- **公共头文件与生成文档（`include/lunivect/animation.h`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`、`docs/api/reference/`）**：
  - 按 `RFC-0016` 纯增量声明 `LNV_HANDLE_TAG_TIMELINE = 0x72u`、硬上限宏、构建器/只读资产/`LnvTimeline` 描述结构与 28 个 `LNV_API` 函数，保持 `RFC-0010` 全部既有签名与 ABI 100% 兼容，并同步重生成 API 参考、Schema 与 AI 索引；
- **Storyboard 构建与无状态采样（`src/animation/anim_storyboard.c`）**：
  - `LnvStoryboardBuilder`（`[any-thread]`）强制校验深度/分组/轨道/标记/总关键帧/UTF-8 名称硬上限与非法组合（`SERIAL` 非末尾无限子节点、无限分组重复/反向、0 时长无限重复、整数时长溢出），自底向上编译扁平调度表与每分组单轮子树标记计数；
  - `LnvStoryboard`（原子引用计数 `LnvAtomicU32`，`[any-thread]` 无锁只读）实现精确层次时间映射（`speed == 1.0f` 走精确 `int64_t` 整数路径、有限重复窗口末端 ±1 ns 钳位防回绕）、`lnv_storyboard_sample_track` 无状态采样，以及带 $O(1)$ 跨周期合并（`COALESCED` + 精确 `dropped_count`）与 256 槽最小堆最新截断（`TRUNCATED`）的确定性零分配标记收集器；
- **`LnvTimeline` 实例、跨槽同目标仲裁与帧调度集成（`src/animation/anim_timeline.c`、`anim_driver.c`、`anim_internal.h`、`CMakeLists.txt`）**：
  - 独立 `LnvHandleTable`（`LNV_HANDLE_TAG_TIMELINE`）+ 2 的幂池化 `TimelineStateBlock_`（单时间线自有求值缓冲，兼顾跨时间线回调重入安全与 `AUTO_DESTROY` 稳态零堆分配槽复用）；
  - 创建期经可复用开放寻址哈希表按解析后 `(target_id, prop_id)` 预计算同目标等价类，实现无闪烁三阶段投递（阶段 1 `INACTIVE` 清理 → 阶段 2 升序更新/高下标胜出 → 阶段 3 严格有序标记与 `on_complete`），回调内 `cancel`/`finish`/`destroy`/`play`/`seek` 经 `mutation_seq` 立即中止过时回调；
  - 完整实现 `LNV_TIMELINE_EXTERNAL_SYNC` 隔离与 `lnv_timeline_sync_clock`、`ABSOLUTE_CLOCK` `set_speed` 重锚公式、`reduced_motion`（有限时间线触发全部剩余标记后完成；无限非必要冻结于 `t=0` 且 `is_active == false`），并接入 `is_active` / `next_deadline_ns`；
- **全量 6 组测试（`tests/animation/test_timeline.c`、`anim_main.c`、`tests/CMakeLists.txt`）**：
  - 完整覆盖 `RFC-0016` 测试计划全部 6 组（3 层嵌套+独立参考求值器+±1 ns 末端钳位、60/144/240 Hz 跨刷新率一致、1 000 次随机 Seek + `ABSOLUTE_CLOCK` 变速重锚 + 跨槽同目标仲裁、标记排序/反向/100 周期合并/400→最新 256 截断、10 000 帧含 `AUTO_DESTROY` 复用的稳态 0 堆分配、重入/`EXTERNAL_SYNC`/`reduced_motion`/全硬上限与跨线程构建 + 4 线程并发只读 TSan 用例）；
- **补充记录（PR #131 `dav1d 1.5.5` 来源核对）**：Claude 审查 PR #131 时在官方下载站 TLS 不可达情况下，逐文件比对了 GitHub `videolan/dav1d` 官方镜像 `1.5.5` 标签（提交 `6c7bee68…`）与 `third_party/dav1d/` 的 97 个 git blob 哈希，97/97 完全一致无修改；非 Windows 平台 Release 体积增量待 CI 产物出来后补记。

---

## 2026-12-10 · Neon · T4-RFC-04：`RFC-0019`（Media 视频解码、GPU 零拷贝、`LnvMediaPlayer`、字幕与 `VideoView` 公共 API 草案，分支 `neon/T4-RFC-04-media-video-player-subtitles`，基于并指向 `main`）

状态：`in progress`（已按 PR #135 Claude 审查意见写入全部 4 项 OQ 方案 A 决议、补齐 §1.4 Windows D3D11 多线程保护契约与 1000 帧调试层+ASan 并发压测、明确 >64 轨道截断及 `LnvMediaSourceInfo::tracks_truncated`，并将状态转为 `Accepted（2026-12-10，Claude）` 同步记入 `DECISIONS.md`；待 Claude 核对打 `merge-on-green`；未编写实现代码）。

### 做了什么
- 新增 `docs/rfc/0019-media-video-player-and-subtitles.md`（扩展 `RFC-0013`，零新增 `tools/checks/modules.json` 模块依赖边）：
  - **GPU / Render2D 最小增补**：`gpu.h` 新增 `LNV_GPU_FORMAT_R16_UNORM` / `RG16_UNORM` 及共享 POD 类型 `LnvYuvPixelLayout`/`LnvYuvColorSpace`/`LnvGpuYuvFrame`（供 `Media`/`Render2D`/`UI` 共用，不增依赖边）；按 `ADR-0008` 同 API 零拷贝矩阵在 `gpu_d3d11.h` 增补单切片 NV12/P010 平面导入 `lnv_gpu_texture_import_d3d11_plane`，在 `gpu_vulkan.h` 增补 Android `AHardwareBuffer` 平面导入 `lnv_gpu_texture_import_vulkan_ahb_plane`（Metal 复用现有 `lnv_gpu_texture_import_metal`；Windows MF × Vulkan 留 `TD-022`）；`render2d.h` 提议内置 YUV→RGB 一等原语 `lnv_canvas_draw_yuv`；
  - **Media 视频解码与能力查询**：新增视频/字幕编解码枚举、`LNV_MEDIA_LAYER_BUILTIN_DAV1D`、不可信输入硬上限、`lnv_media_video_caps`（Windows 结合 `ID3D11VideoDevice::GetVideoDecoderProfile` + MFT 存在性，不单看 `MFT_ENUM_FLAG_HARDWARE`）、视频/字幕轨道枚举、拉取式 `LnvMediaVideoDecoder` 与原子引用计数不可变 `LnvMediaVideoFrame`（无隐式 GPU→CPU 回读）；
  - **SRT / WebVTT 字幕解析（`ADR-0017` OQ-2）**：`LnvMediaSubtitleTrack` 仅在 `Lunivect::Media` 内负责不可信解析（4 MiB 文件 / 4 KiB 单条 / 65,536 条 / 64 样式段 / 深度 16 硬上限、白名单 `<b><i><u>` + 颜色）与 O(log N + K) 零分配时间查询，不依赖 `Text`/`UI`；
  - **`LnvMediaPlayer`**：音画主从同步（`[0.5×, 2.0×]` 音频 `STRETCH` 主时钟、范围外或 `BITPERFECT` 自动静音切单调主时钟、`> 2×` 解码滞后自动关键帧降级）、快/精/50 ms 节流拖动预览 Seek（`generation+1`）、`frames_in_flight + 1` GPU 呈现环稳态零分配取帧、GPU 设备丢失暂停/销毁导入纹理/恢复重建协议、内存裁剪与 `LNV_MEDIA_PLAYER_MANUAL` 确定性步进；
  - **`VideoView` 与零边桥接**：纯 `Render2D`+`Text` 驱动的 `VideoView` 控件元数据与 `lnv_video_view_set_frame` / `lnv_video_view_set_subtitle`（零 Media 依赖、失效句柄不污染 `LnvCanvas` 粘性错误、相同字幕零重排），及可选纯头文件内联助手 `include/lunivect/media_ui.h`；列出 OQ-1–OQ-4 供 Claude 审定。

---

## 2026-12-10 · Neon · T4-ADR-02：`ADR-0017`（LSP JSON-RPC、字幕、`.lnvpak` 压缩与 Game2D 可选扩展依赖选型，分支 `neon/T4-ADR-02-adr0017-phase4-optional-deps`，基于并指向 `main`）

状态：`review`（已按 Claude 对 PR #133 的审查意见更正 CRC32C 归属并补齐 `positionEncoding` 协商与 `int64_t` `id` 精确解析、状态转为 `Accepted` 并记入 `DECISIONS.md`，同步合入 `main`（含 `#130`）；待 Claude 核对后打 `merge-on-green`）。

### 做了什么
- 新增并定稿 `docs/adr/0017-lsp-subtitles-pak-and-game2d-deps.md`（`Accepted`，2026-12-10 Claude）：
  - **OQ-1（1A）**：`tools/lnvl-ls/` 自研受限 C17 RFC 8259 JSON + JSON-RPC 2.0（零新增依赖），支持 LSP 3.17 `positionEncoding` 协商（优先 `utf-8`，退回 `utf-16` 换算并配 emoji 测试）与整数 `id` 按 `int64_t` 精确解析；
  - **OQ-2（2A）**：Phase 4 Media 仅自研受限 SRT + WebVTT 解析（排版绘制归调用方 `VideoView`，Media 不依赖 Text/UI），ASS/SSA 与 `libass` 留作 Phase 5+ 可选扩展；
  - **OQ-3（3A）**：`.lnvpak` v1 仅 `NONE` 无压缩（预留压缩枚举），由 `RFC-0020` 新增 Core 公共函数 `lnv_crc32c` 并从 Layout 迁入实现（保留 `.lnvlb` 测试向量回归，避免 Game2D 依赖 Layout）；
  - **OQ-4（4A）**：Phase 4 不入库 `Box2D v3`，仅内置几何碰撞并预留未来独立可选扩展位。

---

## 2026-12-10 · Neon · T4-ADR-01：`ADR-0008` 修订稿（Media 视频后端、软解回退/Linux 基线、CI 测试视频与跨图形 API 零拷贝矩阵，分支 `neon/T4-ADR-01-adr0008-media-video`，基于并指向 `neon/T4-RFC-01-animation-timeline`）

状态：`review`（已写入 Claude 对 PR #127 全部定案：状态转为 `Accepted`、同步记入 `DECISIONS.md`、`TECH_DEBT.md`（`TD-021`/`TD-022`/`TD-023`）与 `docs/architecture/08-threading.md` §1；未入库任何第三方代码，待 Claude 核对后随叠加链打 `merge-on-green`）。

### 做了什么
- 基于 `PoC-9`（本机 Win11 RTX 4070 + WARP 与 GitHub Windows Server CI run `48448355719` 实测）修订 `docs/adr/0008-media-backends.md`：
  - **软解回退与 Linux 基线**：评估方案 A（内置 `videolan/dav1d 1.5.5` `BSD-2-Clause` + AOMedia Patent License 1.0，38 `.c` / 42 `.h` 纯 C `HAVE_ASM=0` 起步，预估 Release +300–550 KiB、受 `LNV_MEDIA_CODEC_AV1` 开关控制，加自研受限 IVF/MP4/WebM 解封装子集）vs 方案 B（不内置软解，Linux 无 FFmpeg 返回 `UNSUPPORTED`）vs `libvpx` / GStreamer；
  - **全平台 CI 测试视频方案**：结合 Windows Server CI 实测无 MF VP9/AV1/HEVC 的事实，明确三桌面免专利统一 AV1 样本 + Windows `IMFSinkWriter` / macOS `AVAssetWriter` 运行期现场合成 H.264 回归硬解零拷贝的双轨策略（零入库专利素材、零 runner 外部依赖）；
  - **跨图形 API 零拷贝矩阵**：明确 MF×D3D11（GPU 显存内 `CopySubresourceRegion` 至 1 切片中转 NV12/P010 纹理 + 双 SRV）、MF×Windows Vulkan（若实装必须作用于 1 切片中转纹理而非解码池数组，详见 OQ-2）、VideoToolbox×Metal（`CVMetalTextureCache`）、Android `AMediaCodec`×Vulkan（`AHardwareBuffer`，API 28+），其余一律统一回退至 CPU 上传；
  - 延续三桌面 `LNV_ENABLE_MEDIA=OFF` 零链接守卫与动态 LGPL FFmpeg 合规边界；列出 OQ-1–OQ-3 供 Claude 定案。

---

## 2026-12-10 · Neon · T3-LAY-05：修复 Layout v1 格式化器不幂等缺陷（KI-054，分支 `neon/T3-LAY-05-fix-formatter-idempotence`，基于并指向 `main`）

状态：`in progress`（修复 PR #122 `Fuzz smoke` 捕获的 `fuzz_layout_syntax` 性质 3 格式化器不幂等问题 `KI-054`；先入库 231 B 崩溃样本与最小化单测确认修复前双双失败，修复后本机 `win-msvc-release`、`win-clang-debug`（`-Werror`）与 `win-msvc-asan` 均 8/8 语法单测 + 11/11 corpus 回放全绿；Linux/macOS/Android 与 `Fuzz smoke` 待 CI）。

### 做了什么
- **回归样本与测试**：
  - 将 PR #122 run `48450595582` 崩溃输入入库为 `tests/fuzz/corpus/layout_syntax/crash_fmt_comment_eq.bin`；
  - `tests/layout/test_layout_syntax.c` 新增 `layout.syntax.formatter_comment_between_eq_and_value`（覆盖 `=` 与表/内建嵌套表/节点之间夹行注释、长注释、`=  --` 双空格检查及 60 字节单行阈值紧/松空白输入），修复前 10 项断言失败、replay `exit=3`。
- **修复 `src/layout/syntax/lnvl_format.c`**：
  - `lnvl_fmt_emit_table_` 改用 AST 不变量 `lnvl_green_is_complex_table_item_`（递归检测 `LNVL_CST_INTRINSIC` / `LNVL_CST_FIELD` 内的嵌套表、节点与注释）和去 trivia 规范长度 `lnvl_green_canonical_len_`，消除输入空白/缩进导致的第一遍与第二遍单行/多行翻转；
  - 新增 `lnvl_fmt_space_if_needed_`、`after_long_comment` 标记与惰性行首缩进，消除 `"=  --"` 双空格、长注释尾随空格与连续行注释缩进漂移；
- **登记 `KNOWN_ISSUES.md`**：新增 `KI-054` 并标为已解决。

---

## 2026-12-10 · Neon · T4-RFC-01：`RFC-0016`（Animation 时间线 / Storyboard 公共 API 草案，分支 `neon/T4-RFC-01-animation-timeline`，基于并指向 `neon/T4-POC-01-poc8-raw-input-timestamps`）

状态：`in progress`（纯文档 RFC 草案，状态 `Proposed`，已按 Claude 在 PR #126 审查意见的 OQ-1–OQ-3 定案与 3+1 项规范缺口完成修订，待 Claude 复审通过后转为 `Accepted` 并记入 `DECISIONS.md`；未编写实现代码）。

### 做了什么
- 新增并修订 `docs/rfc/0016-animation-timeline-api.md`（扩展 `RFC-0010`）：
  - 定义 `LnvStoryboardBuilder`（可变构建器，`[any-thread]` 单实例同步，跨属主线程要求线程安全 `LnvAllocator`）→ `LnvStoryboard`（不可变原子引用计数资产，`[any-thread]` 无锁只读与无状态采样 `lnv_storyboard_sample_track`）→ `LnvTimeline`（`LnvAnimDriver` 内生成式句柄，`LNV_HANDLE_TAG_TIMELINE = 0x72u`，`[owner-thread]`）；
  - 精确定义串行/并行嵌套分组、偏移、`min_duration_ns`、循环/反向/往返、`fill_mode`、局部速率、无限子节点约束、窗口末端迭代下标钳位（含 ±1 ns 边界测试）与按解析后 `(target_id, prop_id)` 预计算的双阶段无闪烁轨道仲裁；
  - 写入 OQ-1–OQ-3 定案与规范补齐：
    - OQ-1：单步跨循环超 1 周期时跳过中间完整周期、仅触发最后一轮并置 `LNV_TIMELINE_MARKER_COALESCED`，经合并仍超 256 条时保留时间上**最新**的 256 条并在首条事件置 `LNV_TIMELINE_MARKER_TRUNCATED` 与总 `dropped_count`；
    - OQ-2：`reduced_motion` 下非 `ESSENTIAL` 有限时间线直达终态前按时间序触发全部剩余标记（受 OQ-1 约束）再 `on_complete`；
    - OQ-3：新增 `LNV_TIMELINE_EXTERNAL_SYNC` 标志显式隔离 `lnv_timeline_sync_clock`（不参与 `step_clock` / `is_active` / `next_deadline_ns`）；
    - 补齐 `ABSOLUTE_CLOCK` 下 `lnv_timeline_set_speed` 的精确重锚公式与后续 `generation` 跳变语义。

---

## 2026-12-10 · Neon · T4-POC-01（PoC-8）：Windows 独立 Raw Input 线程精确时间戳与音游时间链路（分支 `neon/T4-POC-01-poc8-raw-input-timestamps`，基于并指向 `neon/T4-POC-02-poc9-mf-d3d11-video`）

状态：`in progress`（交付 `poc/8-raw-input/` 与 `docs/poc/results/poc-8.md`，仅在 `poc/` 下不进 `src/`；本机 Windows 11 `win-msvc-release` `/W4 /WX` 与 `win-clang-debug` `-Wpedantic -Werror` 编译通过并完成 `SendInput` 注入实测；真实 1000 Hz 硬件键盘抖动与光电/麦克风测量标为 `manual` 留待负责人）。

### 做了什么
- `poc/8-raw-input/poc8_raw_input.cpp`：实现 `THREAD_PRIORITY_TIME_CRITICAL` 独立 Raw Input 线程（`HWND_MESSAGE` + `RIDEV_INPUTSINK` + `QPC` + 2048 槽无锁 SPSC 环），与主线程前景窗口 `WM_KEYDOWN` 对比 `SendInput`（`VK_F20`，每场景 150 次）注入延迟，并叠加离线音频时钟映射判定仿真与 60/144/240 Hz 音符位置一致性校验；
- 实测结论（`poc/8-raw-input/data/local_win11.json`、`docs/poc/results/poc-8.md`）：
  - `smooth_240hz`：Raw Input 线程 P50 **0.259 ms** / P99 **1.239 ms** vs 主线程 P50 **3.003 ms** / P99 **5.208 ms**；
  - `stalled_30_50ms`（主线程每 3 帧卡顿 30–50 ms）：Raw Input 线程仍保持 P50 **0.198 ms** / P99 **1.326 ms**（0 丢弃、严格单调），主线程飙升至 P50 **14.990 ms** / P99 **49.020 ms** / Max **50.990 ms**；
  - 离线音频时钟判定误差 P99 **1.23–1.29 ms**（`< 2 ms`），60/144/240 Hz 音符位置误差 `0.000000 px`。

---

## 2026-12-10 · Neon · T4-POC-02（PoC-9）：Windows Media Foundation + D3D11 NV12 零拷贝硬解、软解回退与设备丢失恢复 + Phase 4 任务书生效同步（分支 `neon/T4-POC-02-poc9-mf-d3d11-video`，基于并指向 `neon/T4-PLAN-01-phase4-taskbook-and-p3-status`）

状态：`in progress`（按审定通过的 `docs/tasks/phase4-taskbook.md` 启动 Phase 4 批次 0：交付 `poc/9-media-video/` 与 `docs/poc/results/poc-9.md`，同步完成 Phase 4 任务书头部改 v1.0 已审定、`TASKS.md` 同步 Phase 4 任务表、`DECISIONS.md` 记一行及 PR #121 已合并状态更新；本机 Windows 11 RTX 4070 + WARP 全部实测通过并零告警编译，GitHub Windows Server CI runner 的 MF 编解码与 WARP 探测步骤已接入 `.github/workflows/ci.yml`，待 CI 实测日志）。

### 做了什么
- **PoC-9（`poc/9-media-video/`、`docs/poc/results/poc-9.md`、`CMakeLists.txt`、`.github/workflows/ci.yml`）**：
  - `poc9_mf_video.cpp`（不进入 `src/`）：① `MFTEnumEx` 枚举 H.264/HEVC/VP9/AV1/MJPEG/WMV3/MP4V 软/硬解码与编码 MFT；② 使用 MF 自带 `IMFSinkWriter` 现场合成 1280×720@60 fps 120 帧 BT.709 有限范围四色条 MP4（零外部素材）；③ D3D11 + `IMFDXGIDeviceManager` NV12 零拷贝解码 → GPU 显存内 `CopySubresourceRegion` 到 1 切片 `DXGI_FORMAT_NV12`（`D3D11_BIND_SHADER_RESOURCE`）→ R8/R8G8 双 SRV BT.709 片段着色器渲染与色差/Seek 校验；④ 禁用 DXVA 软解回退对照；⑤ D3D11On12 + `ID3D12Device5::RemoveDevice()` 真实 `DXGI_ERROR_DEVICE_REMOVED`（`0x887A0005`）检测与全链路重建续播；
  - 本机实测（Windows 11 + RTX 4070 + WARP，`poc/9-media-video/data/local_win11.json`）：
    - MF DXVA 解码池输出 `ArraySize=9, BindFlags=0x600`（RTX 4070）/ `ArraySize=1, BindFlags=0x400`（WARP），**均不含 `D3D11_BIND_SHADER_RESOURCE`**，证实必须 GPU 内 `CopySubresourceRegion` 至 1 切片复用 NV12 SRV 纹理；
    - RTX 4070 `hw_d3d11_mgr` 打开→首帧 P50 **5.05 ms**（P95 6.02 ms）、单帧 P50 **0.13 ms**、色差 ≤ 2/255、20 次 Seek 最大 PTS 误差 0.01 ms；软解回退 P50 **10.27 ms** / **0.38 ms**；WARP + D3D Manager **10.32 ms** / **0.21 ms**；D3D11On12 真实设备丢失恢复耗时 **48.63 ms** 且恢复后色差校验通过；
  - `.github/workflows/ci.yml` 在 `win-msvc-release` 增设 `PoC-9 Windows CI runner MF codec & WARP probe`（`--ci-probe`）打印 Windows Server runner 实际可用编解码器与 WARP 解码状态。
- **Phase 4 首个 PR 同步文档**：
  - `docs/tasks/phase4-taskbook.md` 头部改为 `v1.0 已审定（2026-12-10，Claude）`；`TASKS.md` 同步完整 Phase 4 20 项任务表并将 PR #121 标为已合并；`DECISIONS.md` 补记 Phase 4 任务书审定记录；`PROJECT_STATUS.md` 与 `docs/status/feature-matrix.md` 同步 PR #121 已合并事实（PR #122 仍标 `merge-on-green`）。

---

## 2026-12-10 · Neon · Phase 4 任务书草稿与 Phase 3 状态文档更新（分支 `neon/T4-PLAN-01-phase4-taskbook-and-p3-status`，基于并指向 `main`）

状态：`in progress`（纯文档 PR：按 `ROADMAP.md` 与 `phase3-taskbook.md` 格式起草 `docs/tasks/phase4-taskbook.md` 草稿待 Claude 审定，并同步更新 `TASKS.md`、`PROJECT_STATUS.md`、`docs/status/feature-matrix.md` 反映截至 PR #120 已合并至 `main` 的真实状态，所有需负责人验收项标为 `blocked (待负责人验收)`；PR #121 与 #122 当前处于 `merge-on-green` 待 CI 自动合并，未提前写成已合并）。

### 做了什么
- **新增 `docs/tasks/phase4-taskbook.md`（v0.1 草稿，待 Claude 审定；已按 PR #123 全部 5 条审查意见 + `.lnvpak` 规范修订）**：
  - 按 `phase3-taskbook.md` 结构覆盖 `ROADMAP.md` Phase 4 全部条目与 DoD：Animation 时间线（`T4-ANIM-02`）、Windows 无障碍 UIA（`T4-A11Y-01`，PR 1 先验证 Windows CI 上 `IUIAutomation` 客户端测试可行性，不通则切换进程内直接测 Provider）、Layout v1 LSP `lnvl-ls`（`T4-LSP-01`，20 ms 目标移至 `T4-BENCH-04` 本机 Release 报告、CI 仅留非 sanitizer Release 宽松防退化上限 ≤ 200 ms）、精确输入时间戳 Raw Input/HID（`T4-PLAT-04`）、Media 视频拆分为三任务（`T4-MED-02` Windows MF/D3D11 + `LnvMediaPlayer` 且去掉对 `ANIM-02` 依赖、`T4-MED-03` 字幕 + `VideoView`、`T4-MED-04` macOS/Android/Linux 路径）、Game2D（`T4-G2D-01`，仅依赖 `T4-RFC-03` 可与 `PLAT-04` 并行）、Lunivect Rhythm 原创 4K 音游（`T4-VAL-02`，CI P99 `< 2 ms` 明确为对注入时间戳离线计算）、Opus 迁移收尾（`T4-VAL-03`，承接 Storyboard 联动）与 Phase 4 基准套件（`T4-BENCH-04`）；
  - 列出前置 `PoC-8`/`PoC-9`（含 Windows Server CI runner MF 编解码实测）、ADR（修订 `ADR-0008` 转 Accepted，补齐软解回退与 Linux 无 FFmpeg 基线 / 全 runner 免专利 CI 测试视频 / 跨图形 API 零拷贝矩阵 + 新增 `ADR-0017`）与 5 份 RFC（`RFC-0016`–`0020`，含 `RFC-0020` 产出独立格式规范 `specs/lnvpak-format.md`），不在任务书中预设任何公共 API；
  - 明确将 `ROADMAP.md` 中“Phase 4 后是否插入 Phase 4S（1.0 稳定化）”的 R-01 标注为**待定**。
- **更新 Phase 3 状态文档**：
  - `TASKS.md`、`PROJECT_STATUS.md`、`docs/status/feature-matrix.md`：更新至 `main` 截至 PR #120 的已合并事实（`T3-LAY-02` #118、`T3-LAY-03` #119、`T3-VAL-01` #120、`T3-AUD-01/02` #114/#115、`T3-MED-01` #117、`T3-UI-03/04` #107/#110、`T3-LAY-01` #116），`BITPERFECT` 硬件回采、变速变调试听、`player-demo` 体验验收、Opus 迁移以及 Phase 2 遗留人工/硬件项均标为 `blocked (待负责人验收)`；保留 `feature-matrix.md` 末尾 `LNV_ERR_NOT_IMPLEMENTED` 登记表与代码严格一致。

---

## 2026-12-10 · Neon · T3-AI-02：`SKILL.md` v1、`llms.txt`/`llms-full.txt` 与 30 任务标准化 AI 评测集（分支 `neon/T3-AI-02-skill-v1-evals`，基于并指向 `neon/T3-VAL-01-player-demo-bench`）

状态：`in progress`（按 `docs/tasks/phase3-taskbook.md` T3-AI-02 与 PR #122 审查意见完成：`SKILL.md` v1、`llms.txt`/`llms-full.txt` 更新、CI 双校验（`doc.skill.examples` 7 份 C17 示例编译链接 + `doc.skill.lnvl` 10 份 `.lnvl` 模式 `layoutc check`）、30 任务标准化 AI 评测集 `tools/ai-eval/` 与 `ai_eval.self_test`（30/30 参考解 PASS 零告警零泄漏 + 6/6 故意负例精确拦截 + 新增单代码块覆盖率 `< 0.80` 门禁，实测最高 `0.793`）；已删除受子代理上下文污染的旧报告并改为在仓库外独立临时目录用全新独立 `agy.exe` 进程重跑首轮实测，生成解答已入库至 `reports/ai-eval/2026-12-10-agy-round1/`，在干净提交树 `d39c137` 上实测 **29/30（96.7%）**，报告见 `reports/2026-12-10-ai-eval-agy-round1.{json,md}`；Windows `win-clang-debug`（`-Werror`）、`win-msvc-asan`、`win-msvc-release` 与 `test_metagen.py` 全绿；Linux/macOS/Android 全矩阵待 CI；Claude Code 首轮由 Claude 另行安排，付费多模型评测 `not tested`）。

### 做了什么
- **`SKILL.md` v1、`llms.txt` 与 `llms-full.txt`（`tools/metagen/skill_rules.md`、`metagen.py`、`extract_skill_examples.py`、`test_metagen.py`、`tests/CMakeLists.txt`）**：
  - `SKILL.md` v1 升级至 Phase 3 覆盖范围：新增 Layout v1 `.lnvl` 语法要点（含附着属性方括号键 `["Grid.row"]`/`["Dock.side"]`/`["SplitView.size"]`/`["TabView.title"]` 与常用 Lint 规则）、**10 份可独立 `layoutc check` 的 `.lnvl` 界面模式**、**7 份完整 C17 示例**（补齐 `.lnvl` 加载+热重载与离线 Audio EQ/FFT 模式，严格零 `(void)lnv_` 忽略返回值）、Audio/Media/ListView C17 速查（含完整回调与析构签名）、Phase 3 验证回路及第 8 节 Layout v1 诊断码速查表（`LNVL1xxx`–`6xxx`）；
  - `extract_skill_examples.py` 扩展抽取 ```` ```lnvl ```` 代码块并支持 `--check-lnvl <layoutc>`；`tests/CMakeLists.txt` 接入 `doc.skill.lnvl`（10/10）与 `doc.skill.examples`（7/7）；`llms.txt`/`llms-full.txt` 补齐 `schemas/layout.schema.json`、`specs/layout.ebnf`、`specs/lnvlb-format.md`、`apps/player-demo/` 与 `examples/layout-demo/`；
- **30 任务标准化 AI 评测集、反重合/反污染门禁与无头校验器（`tools/ai-eval/`、`tests/CMakeLists.txt`）**：
  - 按 PR #122 审查意见重写与 `SKILL.md` 重合度过高的题目（`T01`、`T11`、`T12`、`T16`–`T19`、`T22`、`T25`–`T27`、`T29`、`T30` 及配套 `N01`–`N06`），确保每题组合 ≥ 2 项规则/控件/API；
  - `tools/ai-eval/run_eval.py`：新增 `SKILL.md` 单代码块覆盖率门禁（`--self-test` 断言全部 30 题全部交付物均 `< 0.80`，当前最高 `0.793`）、候选解与参考解规范化相似度污染检查（`>= 0.95` 标 `[SUSPECT]` 并计入摘要 `median_ref_similarity`/`max_ref_similarity`/`contamination_flagged_count`），以及失败明细相对路径清理（仅输出 `Txx/<file>:行:列`，不带本机工作区路径）；MSVC 与 Clang/GCC 均显式开启隐式声明与指针不兼容报错；
  - `tools/ai-eval/eval_harness.c`（`lnv_ai_eval_harness`）：无头实例化 `.lnvl`/`.lnvlb`、注入 `LnvStore`/命名处理器、1280×720 布局与零尺寸/越界 Lint、节点/控件/属性/热重载/离线 Audio 断言及 `lnv_context_live_objects(ctx) == 0` 零泄漏断言；
- **仓库外物理隔离首轮 `agy` 实测（`reports/ai-eval/2026-12-10-agy-round1/`、`reports/2026-12-10-ai-eval-agy-round1.{json,md}`）**：
  - 在仓库外独立临时目录（`%TEMP%\lunivect-ai-eval-clean-r1`，仅放 `SKILL.md`、`llms.txt` 与纯题面 `tasks_prompts.json`）启动全新独立 `agy.exe --print` 会话（非子代理、不带 `--conversation`、禁止编译器/`layoutc` 反馈）；将全部 38 份生成解答提交入库至 `reports/ai-eval/2026-12-10-agy-round1/` 后，在干净提交树 `d39c13719a8ac380b13b2269e284fb63f51432e4` 上运行 `run_eval.py`；
  - 实测结果：**29/30（96.7%）**（`T30/solution.c` 因 `SKILL.md` 未写出 `LnvMediaFeederStats` 结构体名而猜错为 `LnvMediaAudioFeederStats` 报 `c_compile` 失败，印证物理隔离未读取源码/参考解）；污染检查汇总 `median_ref_similarity = 0.9575`、`18` 题标 `[SUSPECT]`（因短 `.lnvl` 题面详细规定了全部 `id`/绑定/控件树导致自由度较低，而 `T01`/`T23`/`T26`/`T30` 等未规定布局参数与 C 实现均与参考解明显不同，全部候选解已入库供独立复核）。

---

## 2026-12-10 · Neon · Layout 编译器 / 基准 / Media 遗留项收尾（分支 `neon/T3-LAY-04-followup-ki053`，基于并指向 `neon/T3-VAL-01-player-demo-bench` #120）

状态：`in progress`（完成 #117/#118/#120 审查非阻塞遗留项及 **KI-053** 修复：因 KI-053、`bench_layout_parse.c`、`bench_audio_dsp.c` 引入于 #120，本分支基于 #120 开出，待 #118/#119/#120 依次合并后自动切回 `main`。本机 Windows `win-clang-debug`（`-Werror`）、`win-msvc-asan`、`win-msvc-release` 9/9 + `test_metagen.py` + `test_bench.py` 16/16 全绿；`bench.py` 复测 `parse_sema_10k_lines_ms` P50 **16.873 ms** / P95 **17.911 ms** / max **18.083 ms**（≤ 20 ms 达标，KI-053 已标为已解决）；Linux/macOS/Android 待 CI 验证）。

### 做了什么
- **KI-053（10k 行解析+语义 ≤ 20 ms 达标）**：实查 `sema_intern_` 已有开放寻址哈希表 `S->str_hash`，真正耗时来自 `lnvl_sema.c` 对红树子节点的 O(N²) `lnvl_node_child`/`lnvl_node_field` 重复扫描、2.25 万次简单整数 `strtod`、每节点/每绑定临时堆分配及 `bc_add_str_`/`sema_intern_sym_` 线性扫描；新增零拷贝红树视图 `lnvl_node_as_red`/`lnvl_red_as_node`/`lnvl_red_as_field`，为 `bc_add_str_` 与 `sema_intern_sym_` 改用开放寻址哈希表，加无转义字符串与 ≤15 位整数精确快路径及小栈缓冲，P50 由 57.365 ms 降至 **16.873 ms**（报告：`reports/2026-12-10-phase3-nvidia-geforce-rtx-4070-laptop-gpu-c21ae49595f3.{json,md}`），`KNOWN_ISSUES.md` 标为已解决；
- **`LNVL4004` 动态路径总段数校验**：`src/layout/sema/lnvl_bind.c` 在编译期合计 `base_segs + 1 + suf_cnt`（含 `dataContext` 前缀），超 16 段报 `LNVL4004`（`LNV_ERR_LIMIT_EXCEEDED`），补 16/17 段与 `dataContext` 拼接单测；
- **`.lnvlb` 三项结构校验**：`src/layout/binary/lnvl_binary.c` 补齐 `HAS_DEBUG` 与 `DBUG` 段一致性、根节点 `parent_idx == UINT32_MAX`、以及 `sum(child_count) == node_count - root_count`（加 `visited_child` 防重复），补 4 条损坏变异单测；
- **Schema `$ref` 去重**：`tools/metagen/metagen.py` 重构 `gen_layout_schema_json`，抽离 `CommonNodeFields`/`AttachedProps`/`Base_<Widget>`/`EventHandler`/`Val_<Type>` 并改用 `allOf` + `unevaluatedProperties: false`，`schemas/layout.schema.json` 从 546 KB / 26,360 行缩至 62.7 KB / 3,043 行（缩减 89%），`test_metagen.py` 补正反校验单测；
- **`bench_audio_dsp` 措辞与 `#117` AAC MFT 日志**：`benchmarks/audio/bench_audio_dsp.c`、`tools/bench/bench.py` 与 `docs/validation/02-player-demo.md` 统一注明“实时回调中 0 次 `LnvAllocator` 分配”；`tests/media/test_media.c` 在 Windows MF AAC MFT 跨线程测试运行或跳过时各打印一行明确日志。

---

## 2026-12-09 · Neon · T3-VAL-01：`apps/player-demo` 播放器验证应用与 Phase 3 性能基准套件（`T3-BENCH-03`，分支 `neon/T3-VAL-01-player-demo-bench`，基于并指向 `neon/T3-LAY-03-layout-runtime`）

状态：`in progress`（按 `docs/tasks/phase3-taskbook.md` T3-VAL-01 完成本仓库参考播放器 `apps/player-demo/`、三后端独立离屏 Golden、功能/冒烟测试与 Phase 3 基准套件 `B-LIST-1M`/`B-LAYOUT-PARSE`/`B-AUDIO-DSP` 接入 `tools/bench/bench.py` 并生成首份符合 Schema 且已匿名化的实测报告；本机 Windows `win-clang-debug`（`-Werror`）、`win-msvc-release`、`win-msvc-asan` 及 `test_bench.py` 16/16 全绿；三后端 Golden 参考图分别来自本机 D3D11 WARP、CI run `48433117171` `golden-linux-clang-debug`（lavapipe）与 CI run `48433117171` `golden-macos-clang-debug`（Metal），均已目视复核单行省略号显示正常，全矩阵待本轮推送后 CI 复核；硬件 `BITPERFECT` 回采、变速变调盲听与交互体验验收待负责人）。

### 做了什么
- **仓库内播放器验证应用（`apps/player-demo/`）**：
  - `apps/player-demo/ui/player.lnvl`：完整 Layout v1 `.lnvl` 界面（构建期由 `layoutc build` 编译生成 `player.lnvlb`），涵盖顶栏 20,000 首曲库即时检索、`SplitView` 工作区、虚拟化 `ListView`、波形峰值金字塔与 2048 点 Hann FFT 频谱双 `Canvas`、播放/Seek/音量/`BITPERFECT`/10 段 EQ/变速（0.5×–2.0×）/变调（±12 半音）控制栏与底部 `LnvAudioChainInfo` 信号链透明性展示条；
  - `apps/player-demo/player_core.{h,c}`（`lunivect_player_demo_core`）与 `main.c`（`lunivect-player-demo`）：确定性生成 20,000 首合成曲库（`LnvListModel` 虚拟化 + 大小写不敏感子串检索，本机 Debug 4.84 ms、Release ≤ 50 ms；列表行文本统一设 `LNV_PROP_MAX_LINES = 1` 与 `LNV_PROP_TEXT_OVERFLOW = LNV_TEXT_OVERFLOW_ELLIPSIS` 单行省略号显示）、内存合成 WAV 经真实 `LnvMediaSource` → `LnvMediaAudioDecoder` → `LnvMediaAudioFeeder` → `LnvAudioEngine`/`Output`/`Stream`（10 段 EQ + 前视限幅 + Signalsmith Stretch + 2048 点 FFT Tap + `LnvAudioWaveformBuilder`）、`BITPERFECT` 整数直通切换与失败诚实回退报告；支持 `--software`/`--offline`/`--binary`/`--bitperfect`/`--frames`/`--theme`；
  - `tests/apps/test_player_demo.c`：`app.player_demo.functional`（`.lnvl` 与 `.lnvlb` 双路径、20k 虚拟化、行单行省略属性校验、检索 ≤ 50 ms、波形/FFT/Seek/`STANDARD` vs `BITPERFECT` 信号链与零泄漏）、`app.player_demo.golden.{d3d11,vulkan,metal}`（输出目录统一为 `${CMAKE_BINARY_DIR}/golden-out`；`d3d11/` 由本机 WARP 生成，`vulkan/` 取自 CI run `48433117171` `golden-linux-clang-debug` lavapipe，`metal/` 取自 CI run `48433117171` `golden-macos-clang-debug` Metal，6 张图均已目视复核）及 `app.player_demo.smoke`。
- **Phase 3 性能基准套件（`benchmarks/`、`tools/bench/`、`reports/`、`docs/validation/02-player-demo.md`、`KNOWN_ISSUES.md`）**：
  - 新增 `benchmarks/layout/bench_layout_parse.c`（`bench.layout_parse` / `B-LAYOUT-PARSE`）与 `benchmarks/audio/bench_audio_dsp.c`（`bench.audio_dsp` / `B-AUDIO-DSP`，带计数分配器断言实时回调 0 堆分配），接入 `tools/bench/bench.py`（`--suites list1m,layoutparse,audiodsp`）并在 `tools/bench/test_bench.py` 补齐 Schema 校验单测；
  - 运行 `bench.py` 生成真实报告 `reports/2026-12-09-phase3-nvidia-geforce-rtx-4070-laptop-gpu-3f69e22eff4c.{json,md}`（已通过 Schema 校验、虚拟显示适配器已匿名化）：`B-LIST-1M` fixed P50 0.019 ms / variable P50 0.015 ms（0 分配）；`B-LAYOUT-PARSE` `.lnvlb` 1,000 节点实例化 P50 1.645 ms（达标），10,000 行 `.lnvl`（6,250 控件 / 1,250 唯一串）解析+语义 P50 57.365 ms（超 20 ms 目标，已诚实登记 **KI-053**）；`B-AUDIO-DSP` P50 0.427% CPU（45.6 µs）/ FFT 16.7 µs / **0 实时堆分配**。

---

## 2026-12-09 · Neon · T3-LAY-03：Layout v1 运行时加载器、绑定字节码求值器、差量热重载、`ui.h` 增补与 `examples/layout-demo/`（分支 `neon/T3-LAY-03-layout-runtime`，基于并指向 `neon/T3-LAY-02-layout-sema-compiler`）

状态：`in progress`（按已接受的 `RFC-0015` §3、§5、§6 实现 `ui.h` 路径查找/命名处理器增补、`LnvStore` `[index]` 路径与 `[` 段边界前缀通知、`include/lunivect/layout.h`、`Lunivect::Layout`（`src/layout/runtime/`）、`examples/layout-demo/` 与 `fuzz_layout_binary`，并重生成 `docs/api/reference/layout.md`、`schemas/api.schema.json`、`SKILL.md`、`llms.txt`、`llms-full.txt`。本机 Windows 全部 4 个预设 `win-msvc-debug`、`win-msvc-release`（含 `lunivect.dll` 动态库）、`win-msvc-asan`、`win-clang-debug`（开 `-DLNV_WARNINGS_AS_ERRORS=ON` 与 `lnv_all_cpp_unity`）及 `test_check_repo.py`/`test_metagen.py` 全部通过；1,000 节点 `.lnvlb` 加载+实例化在 `win-msvc-release` 实测 **1.62 ms**（≤ 5 ms 目标）；稳态数值绑定 100 轮实测 **0 堆分配**；`.lnvl` 与 `.lnvlb` 离屏渲染逐像素 `memcmp == 0`；`lnv_layout_apply_patch` OOM 注入后立即释放 `new_doc` 在 ASan 下零 UAF、重试收敛且零泄漏；Linux/macOS/Android、`shared.exports` 与 `fuzz_layout_binary` 60 s 冒烟待 CI 验证）。

### 做了什么
- **`include/lunivect/ui.h` 与 `src/ui/` 增补（RFC-0015 §5、§2.6）**：
  - `src/ui/ui_tree.c`：新增 `lnv_node_name`；`lnv_node_set_name` 拒绝含 `'/'` 的名称（`LNV_ERR_INVALID_ARGUMENT`）；`lnv_ui_find` 扩展 `'/'` 多段路径查找（上限 64 段，空段返回 `{0}`，第 0 段含 `scope` 自身前序、后续段严格后代前序）；
  - `src/ui/ui_events.c`：新增 `lnv_ui_register_handler` / `lnv_ui_unregister_handler`（上限 `LNV_UI_MAX_HANDLERS = 4096`，重名 `LNV_ERR_ALREADY_EXISTS`，回调内自注销安全）与包内分发桥 `lnv_ui_dispatch_named_handler_`（未注册时记 Debug 日志跳过）；`src/ui/ui_theme.c` 新增包内有效主题查询 `lnv_ui_effective_theme_`；
  - `src/ui/ui_binding.c`：`LnvStore` 与 `lnv_node_bind` 路径校验放宽至 `ident { "." ident | "[" index "]" }`（`index <= INT32_MAX`、禁前导零、≤ 16 段、≤ 256 B），前缀通知同时以 `.` 与 `[` 为段边界；在 `tests/ui/test_ui_extra.c` 补齐单测 `ui.binding.rfc0015_paths_handlers_and_array_store`；
- **`include/lunivect/layout.h` 与 `src/layout/runtime/`（`Lunivect::Layout`，接入 `LNV_ENABLE_LAYOUT` 与 `LNV_BUILD_SHARED`）**：
  - `layout_doc.c`：`lnv_layout_diag_count/get/destroy`、`lnv_layout_load_text/binary/uri`（`load_binary` 忽略 `desc->fs`，`load_uri` 按 `"LNVL"` 魔数自动分发）、原子引用计数 `retain/release`、`lnv_layout_doc_create_theme` 与按 `value_names` 重映射 `ENUM`/`FLAGS` 的全类型静态值转换；
  - `layout_vm.c`：有界栈机字节码求值器（预分配 64 槽栈 + 复用 `LnvStrBuf`，稳态数值/布尔/枚举绑定 0 堆分配；全部 14 个白名单纯函数；有符号 `int64_t` 溢出检查零 UB；除零/`NaN`/`Inf`/步数/栈深/64 KiB 字符串超限报求值错）；
  - `layout_runtime.c`：`lnv_layout_instantiate`（中途失败原子回滚）、通过嵌入式代理 `LnvModel` 走 `lnv_node_bind`（真实 `LNV_SOURCE_BINDING` 层 + `lnv_ui_update` 批处理 + 错误保旧值/回退 `fallback` + 按错误码节流 `on_eval_error`）、`twoway` 双向绑定、`tr` 静态/动态 `bind` 参数、`Repeat`（≤ 4096 项按键 diff）、`when`、`Component`（`param`/`param.*`/`Slot` 与嵌套 `id` 路径）与差量热重载 `lnv_layout_apply_patch`（按 RFC-0015 §6.3 稳定键保留 `LnvNode` 与交互状态、多文档引用集合保活保证 OOM 失败后调用方立即 `release(new_doc)` 零 UAF 且重试可收敛）；
- **示例、Fuzz、测试与文档**：
  - 新增 `examples/layout-demo/`（`demo.lnvl` / `demo_v2.lnvl` / `main.c`，接入 `example.layout_demo` 测试）；
  - 新增 `tests/layout/test_layout_runtime.c`（7 组测试覆盖加载/主题、14 函数/限额/零分配、Repeat/when/Component/uses/Slot、热重载与 13 点 OOM 注入零 UAF 收敛、`.lnvl == .lnvlb` 离屏 Golden 逐像素一致、1,000 节点 `.lnvlb` 性能及 PR #119 审查修复全覆盖）；
  - 新增 `tests/fuzz/fuzz_layout_binary.c` 与 9 份语料种子（含原始输入与修正 `total_size`/CRC32C 副本双路径，接入 CTest 回放与 CI 60 s 冒烟），更新 `tools/docs/api_reference.py`、`tools/checks/generated.json`、`docs/api/reference/layout.md`、`SKILL.md`/`llms.txt`/`llms-full.txt` 与 `docs/status/feature-matrix.md`；
  - **PR #119 审查修复（合并 #118 `fa0d985` 后）**：
    - 阻塞 #1（`linux-gcc-release` `-Werror=format-truncation`）：`layout_runtime.c` 的 `Repeat` 路径拼接（`count_path`/`cpath`/`item_prefix`/`kpath`）扩充目标缓冲并显式检查 `snprintf` 返回值，超 `LNVL_BIND_MAX_PATH_BYTES` 或截断时原子回滚并返回 `LNV_ERR_LIMIT_EXCEEDED`；
    - 阻塞 #2（组件展开深度与节点数防线）：`InstScope_` 追踪组件+节点总深度（超 `LNVL_MAX_NESTING_DEPTH = 256` 报 `LNV_ERR_LIMIT_EXCEEDED`），`LnvLayoutInstance::live_node_count` 追踪展开节点总数（超 `LNVL_SEMA_MAX_NODES = 200000` 报 `LNV_ERR_LIMIT_EXCEEDED`），同时将 `inst_build_node_` 拆分为按节点类型的小栈帧辅助函数（消除 MSVC ASan 256 层栈溢出），两种超限均原子回滚零泄漏；
    - 阻塞 #3（`OP_INDEX_GET` 与 `DOUBLE` 下标安全）：同步 #118 的 2 字节静态后缀操作数拼接；`DOUBLE` 下标在强转 `int64_t` 前先校验 `isfinite(d) && 0 <= d <= INT32_MAX && d == floor(d)`，消除 `1e300` UB 并拒绝非整数下标；顺带落实两条非阻塞项（`round()` 改用 C99 `round()` 修复 `0.49999999999999994` 边界；`bytes()` 先四舍五入至 0.1 再进位使 `1023.96 KiB -> "1.0 MiB"`）；
    - 阻塞 #4：`fuzz_layout_binary.c` 先测原始输入，再对 `size >= 64` 副本修正 `total_size` 和 Castagnoli CRC32C 后解码/实例化/热重载，并补入 `06_seed_ui`–`09_seed_stylesheet.lnvlb` 种子。

---

## 2026-12-09 · Neon · T3-LAY-02：Layout v1 语义分析、绑定字节码、`.lnvlb` 二进制格式、`layoutc` CLI 与 `schemas/layout.schema.json`（分支 `neon/T3-LAY-02-layout-sema-compiler`，指向 `main`）

状态：`in progress`（按已接受的 `RFC-0015` 实现无图形依赖的语义分析、绑定字节码编译器与静态验证器、`.lnvlb` v1 逐字段小端编解码器、`tools/layoutc/` CLI 与 `metagen` 生成的 `layout_schema_tables.c` / `schemas/layout.schema.json`，并同步落实 PR #116 全部 3 条非阻塞意见（收紧 `fuzz_layout_syntax.c` 格式化断言与去 trivia 等价、新增 `Lunivect::LayoutSyntax` CMake 别名、在 Linux CI 补齐 **Lua 5.5.1** 正例校验）及 PR #112 `fmt` `%.14g` 跨平台 2 位指数规整。本机 Windows 四预设 + Core-only 零图形独立 Release 构建、`test_check_repo.py`、`test_metagen.py` 全部通过；1 万行 `.lnvl` 单线程 Release 解析+语义分析实测 10.56 ms（Clang 21 Release，≤ 20 ms 目标）；Linux/macOS/Android、Lua 5.5.1 与 `fuzz_layout_bind` 待 CI 验证）。

### 做了什么
- **`metagen` 生成与模块隔离（`tools/metagen/metagen.py`、`tools/checks/generated.json`、`tools/checks/modules.json`、`tools/checks/check_repo.py`、`src/layout/CMakeLists.txt`）**：
  - 生成纯 Core 零图形元数据表 `src/layout/sema/generated/layout_schema_tables.c`（31 控件、138 属性、17 事件、33 主题令牌与 64 位 FNV-1a `metadata_hash` `0xFD5681B618103A38`）及 `schemas/layout.schema.json`（Draft 2020-12），并登记入 `generated.json`；
  - 新增 `Lunivect::LayoutSyntax` CMake 别名（PR #116 #2），在 `modules.json` 将 `layout` 细化为 `subdirs: { syntax, sema, binary -> [core] }` 与 `extra_targets: ["Lunivect::LayoutSyntax"]`，经 Core-only 全模块关闭构建证实零图形/UI 依赖；
- **语义分析与绑定字节码（`src/layout/sema/lnvl_schema.h`、`lnvl_bind.{h,c}`、`lnvl_sema_internal.h`、`lnvl_sema_values.c`、`lnvl_sema.c`）**：
  - 绑定表达式子解析器、有界栈机字节码编译器与静态验证器：支持全部运算符、单/双引号 Lua 转义、14 个白名单纯函数、`if`/`and`/`or` 短路跳转、`param.<ident>`、`item`/`index` 作用域、`twoway` 纯静态路径约束（`LNVL4003`）、`RFC-0015` §2.6 路径文法与全部硬上限（4 KiB / 512 AST / 2 KiB 字节码 / 64 依赖 / 栈深 64）；实现跨平台 `lnvl_bind_format_double`（`%.14g` 3 位 CRT 指数规整为 2 位，PR #112 备忘）；
  - 完整语义分析：5 类顶层文档、全部 20 种 `LnvValueType` 字面量与 7 个内建形式（含 `tr` 接收 `bind` 参数）、`uses` 递归静态链接与环/深度 > 16 检测（`LNVL5002`）、`Component` 循环引用检测（`LNVL3009`）、`StyleSheet`/`Theme` 选择器与过渡校验、`--handlers`/`--model-schema` 校验、编辑距离修复建议（`LNVL3001`/`3002`/`3005`）与 `LNVL6001`–`6006` Lint；
- **`.lnvlb` v1 二进制格式与 `layoutc` CLI（`specs/lnvlb-format.md`、`src/layout/binary/lnvl_binary.{h,c}`、`tools/layoutc/layoutc_main.c`）**：
  - 输出规范文档 `specs/lnvlb-format.md`；逐字段小端编解码（严禁结构体 `memcpy`）、全文件 Castagnoli CRC32C、`ENUM`/`FLAGS` 按值名存 `STRT` 索引、`uses` 静态自包含链接、不可信输入全量越界/重叠/UTF-8/DAG 深度/静态字节码校验；
  - `layoutc` 支持 `check`、`build`（含 `--strip-debug`）、`fmt`（`--check`/`--write`/`--indent`）、`--version` 与 `RFC-0015` §7.3 JSON 诊断格式；
- **PR #116 非阻塞项落实与测试/Fuzz**：
  - PR #116 #1：修复 `lnvl_format.c` 单行 `--[` 注释与首行 `--!` 注释边界，收紧 `tests/fuzz/fuzz_layout_syntax.c` 第 3 条性质为格式化重解析有错直接 `abort()` 且去 trivia 记号流严格等价；
  - PR #116 #3：在 `.github/workflows/ci.yml` 的 `linux-clang-debug` 增加从官方源下载并核对 SHA-256 的 **Lua 5.5.1** 构建与正例校验（来源：`https://www.lua.org/ftp/lua-5.5.1.tar.gz`，SHA-256：`1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce`，398,643 字节，仅 CI 构建期校验、不入库、运行时零 Lua 依赖）；
  - 新增 `tests/layout/test_layout_sema.c`（覆盖全部 `LNVL3001`–`6006` 正反例、20 类型、14 函数、`.lnvlb` 往返与损坏拒载、1 万行性能测试）、`tests/layout/test_layoutc.py`（`layout.cli.layoutc`）与 `tests/fuzz/fuzz_layout_bind.c`（接入 CTest 回放与 CI 60 s 冒烟）。

---

## 2026-12-09 · Neon · T3-MED-01：Media 音频解码（Layer 1–3）、自研只读元数据解析器、`LnvMediaAudioFeeder`、9 项 Fuzz 与零链接门禁（分支 `neon/T3-MED-01-media-audio`，指向 `main`）

状态：`done (CI)`（PR #117 已合并入 `main`；按已接受的 `RFC-0013`、`ADR-0015` 实现 `Lunivect::Media` 全部公共 API，落实 PR #113 非阻塞项 #1（`lnv_opus` 仅编译解码器、编码器拆至测试专用 `lnv_opus_test_enc` 且零链接校验断言无 `opus_encode*`/`silk_Encode*`）、PR #109 两项非阻塞项（`write_pcm` 前 `acquire` 检查 `seek_pending` 并补单测；Windows MF 按对象配对调用 `MFStartup`/`MFShutdown` 零全局状态），以及 PR #117 审查 2 项修改（Windows MF 改为每个入口配对 `CoInitializeEx(MTA)`/`CoUninitialize` 跨线程安全 + STA 打开→真实 feeder 线程解码与 Seek→第三线程销毁单测；清理 `media_metadata.c` 注释））。

### 做了什么
- **公共头文件、构建隔离与生成文档（`include/lunivect/media.h`、`include/lunivect.h`、`CMakeLists.txt`、`src/media/CMakeLists.txt`、`third_party/CMakeLists.txt`）**：
  - 完整声明 `RFC-0013` 全部 `LNV_API` 接口、硬上限常量与 `@thread`/`@ownership`/`@return`/`@stability` 注释，接入 `Lunivect::Media`、`LNV_BUILD_SHARED` `lunivect` 与 `shared.exports`；重生成 `docs/api/reference/media.md`（及 `README.md`）、`schemas/api.schema.json`、`SKILL.md`、`llms.txt`、`llms-full.txt`；
  - `audio_feeder.c` 独立 TU 仅在 `LNV_ENABLE_AUDIO=ON` 编译，支持 `LNV_ENABLE_MEDIA=ON` + `LNV_ENABLE_AUDIO=OFF` 零 `Lunivect::Audio` 符号依赖编译（`RFC-0013` §4）；
  - **PR #113 非阻塞项 #1**：将 `third_party/CMakeLists.txt` 中 `lnv_opus` 裁剪为纯解码器，编码器源码拆入仅在 `LNV_BUILD_TESTS=ON` 构建的 `lnv_opus_test_enc` 供 `deps.media` 与 `media.*` 合成测试流。
- **输入源与三层音频解码（`src/media/media_source.c`、`media_decoder.c`、`media_dec_drlibs.c`、`media_dec_xiph.c`、`media_dec_platform.c`）**：
  - 64 位原生 OS 文件读（永不 mmap，支持 RF64 > 4 GiB）、非原生 `LnvFileSystem` 前向流、≤ 1 GiB 内存源、自定义 `LnvMediaReader`（含线程安全 `cancel`）；魔数嗅探 + 256 MiB 以内超大 ID3v2 跳过；严格按 `ADR-0015` §3 区分 `INVALID_DATA`/`UNSUPPORTED`/`LIMIT_EXCEEDED`、拒绝有损整数变窄（`INVALID_ARGUMENT`）、`read_frames > 65536` 拉取式短读；
  - Layer 1 `dr_libs`（`DR*_API static` 隐藏符号 + `LnvAllocator` 桥接）：WAV/RF64、FLAC 16/24-bit 无损直通、MP3（LAME/Xing 延迟与尾部填充自动裁剪）；
  - Layer 2 `xiph`：Ogg Opus（默认应用 `OpusHead.output_gain`、`pre_skip`、EOS 页 `granulepos` 尾裁剪、80 ms 预滚精确 Seek、串接 Ogg 检出）与 Ogg Vorbis；
  - Layer 3 平台框架（运行时探测，绝不写死）：Windows `LoadLibraryW` 延迟加载 `mfplat.dll`/`mfreadwrite.dll`（零静态导入）+ 自定义 `IMFByteStream` + **每个 MF 入口（caps/open/read/seek/close）按线程配对 `CoInitializeEx(MTA)`/`CoUninitialize`（`RPC_E_CHANGED_MODE` STA 容忍不减计数，RFC-0013 §3.5 / PR #117 #1）** + **按对象配对 `MFStartup`/`MFShutdown`（PR #109 #2）**；macOS `AudioFileOpenWithCallbacks` + `ExtAudioFileWrapAudioFileID`；Android 运行时探测 API 级别；Linux 返回 `LNV_ERR_UNSUPPORTED`。
- **自研只读元数据解析器（`src/media/media_metadata.c`）**：
  - 纯 C17 Arena 分配不可变快照（与 `source` 解耦），覆盖 ID3v2.2/2.3/2.4（synchsafe、unsync、UTF-16 BOM/BE、UTF-8 + `U+FFFD`、enc=0 原始字节保留 + `is_legacy_8bit`）+ ID3v1 + WAV `ID3 `、FLAC Vorbis Comment + PICTURE、Ogg Vorbis/Opus 标签（`R128_*` + Base64 ≤ 22 MiB 前置检查）、MP4/M4A atoms（`moov`/`udta`/`meta`/`ilst`/`covr`/`iTunSMPB`/`elst`）；多值字段首值入字段、其余进 `extra_tags`；21 种封面类型 `0..20` 透传；单项超限跳过置精确 `LNV_MEDIA_TRUNC_*` 返回 `LNV_OK`。
- **`LnvMediaAudioFeeder` 供流桥接（`src/media/audio_feeder.c`）**：
  - 独立轻线程 + 定时等待 `clamp(buffered_ms/2, 2 ms, 20 ms)`（音频线程永不发信号）+ `LNV_MEDIA_FEEDER_MANUAL`；异步零 IO `feeder_seek`（仅 `EXACT`）；**每次 `write_pcm` 前以 `LNV_ATOMIC_ACQUIRE` 检查 `seek_pending` 并立即丢弃旧位置未写出缓冲（PR #109 #1）**；无缝 `queue_next` + `take_finished` 精确切换点；后台错误转 `mark_eos` + `last_decode_error`；`feeder_destroy` 调 `reader->cancel` 打断阻塞读并安全回收。
- **测试、9 项 Fuzz 与零链接门禁（`tests/media/test_media.c`、`tests/fuzz/fuzz_media_*.c`、`tools/checks/check_media_zero_link.py`、`.github/workflows/ci.yml`）**：
  - `media.decode`、`media.metadata`、`media.feeder`、`media.platform` 覆盖全部解码/裁剪/超限/元数据/1000 次异步 Seek/PR #109 #1 竞态/无缝交接/`cancel`/Windows STA 打开→真实 feeder 线程解码与 Seek→第三线程（STA 与无 COM）销毁并校验 COM 引用计数平衡；
  - 9 个 libFuzzer 目标（5 解码 + 4 元数据）及种子语料接入 CTest 回放与 CI 60 s 冒烟；
  - `tools/checks/check_media_zero_link.py` 在 Windows / Linux / macOS CI 检验 `MEDIA=OFF` 零链接 + `MEDIA=ON --expect-present` 反证（含无 Opus 编码器与无静态 MF 导入），并在 Linux CI 验证 `MEDIA=ON + AUDIO=OFF` 独立构建。

---

## 2026-12-09 · Neon · T3-LAY-01：Layout v1 词法/语法/无损 Green-Red CST/增量解析/格式化与 `specs/layout.ebnf` 冻结（分支 `neon/T3-LAY-01-layout-syntax`，基于并指向 `neon/T3-RFC-04-layout-v1`）

状态：`done (CI)`（PR #116 已合并入 `main`；按已接受的 `RFC-0015` 实现独立 `lunivect_layout_syntax` 静态库，仅依赖 `Lunivect::Core`；将 `specs/layout.ebnf` 冻结为 v1.0 Normative、`ADR-0006` 转为 `Accepted` 并登记 `DECISIONS.md`；已通过全部 CI 含 Lua 5.4 正例解析校验与 `fuzz_layout_syntax` 60 秒冒烟）。

### 做了什么
- **文法冻结与决策落地**：
  - `specs/layout.ebnf`：标注为 **v1.0 Normative**，补齐 `[ bom ]`、修正 `ws`（至少一空格/制表）、`version_pragma` 尾随 `[ ws ] , ( newline | eof )` 及带可选一元负号的数字字面量 `[ "-" ] , number`，与 `RFC-0015` §2–§3 完全一致；
  - `docs/adr/0006-layout-language.md`：状态更新为 **Accepted**（扩展名 2026-12-01 负责人；文法 2026-12-09 Claude，`RFC-0015`），并在 `DECISIONS.md` 登记；
- **`src/layout/syntax/`（`lunivect_layout_syntax`，仅依赖 `Lunivect::Core`）**：
  - `lnvl_syntax.h` / `lnvl_syntax_internal.h`：定义全量词法/语法/绿色不可变树/扁平红色视图、零拷贝 AST 视图、增量编辑、格式化与 `RFC-0015` 全部限制（16 MiB 源码、256 层深度、65,536 节点、256 诊断）；
  - `lnvl_lexer.c`：单遍无损 UTF-8 词法器，覆盖偏移 0 BOM 校验、首行 `--! lnvl <N>`、短/长字符串与完整 Lua 转义（含 `\z`、`\xHH`、`\u{...}`、`\ddd`）、十进制/十六进制浮点与整数、行/长块注释、7 个内建函数、22 个 Lua 保留字与 `LNVL1001`–`LNVL1009` 诊断；提供 `lnvl_unescape_string` / `lnvl_parse_number_i64` / `lnvl_parse_number_f64`；
  - `lnvl_parser.c`：LL(2) 递归下降解析器、100% 字节无损 Green CST 构建、`{ "}", ";", "," }` 同步点错误恢复（`LNVL2001`–`LNVL2008` + `LNVL6001`）、安全点增量词法复用与引用计数 `LnvlGreenStore_` 跨版本绿色子树复用；
  - `lnvl_ast.c`：O(log L) 行号表、扁平连续兄弟红树与无损打印 `lnvl_cst_print`、零拷贝 `LnvlNodeView`/`LnvlFieldView`/`LnvlValueView`/`LnvlTableView`/`LnvlIntrinsicView`；
  - `lnvl_format.c`：保注释/BOM/版本头格式化（规范 4 空格 + `;` 与 `preserve_local_style` 局部风格推断，幂等，含错文档原样输出）；
- **测试、Fuzz 与 CI 校验**：
  - `tests/layout/test_layout_syntax.c`（`layout.syntax`）：333 份正例（覆盖全部文法分支与真实 UI 树）、≥ 320 份负例（覆盖全部 `LNVL1xxx`/`LNVL2xxx` 错误码）、120 步增量解析与全量解析严格等价（断言绿色节点复用 `>= 2` 与词法复用）、AST 视图/解转义/数值解析、格式化保注释与幂等、257 层超深嵌套 `LNVL2003`、`LNVL_PARSE_FAST` 与 60 步 OOM 注入零泄漏；
  - `tools/checks/check_layout_lua.py` + `.github/workflows/ci.yml`：Linux `linux-clang-debug` 安装 `lua5.4` 并用 `lua5.4` 的 `load()` 验证全部 ≥ 300 份正例均为合法 Lua 语法；
  - `tests/fuzz/fuzz_layout_syntax.c` + `tests/fuzz/corpus/layout_syntax/`：libFuzzer 目标验证任意字节输入不崩溃、`print(parse(s)) == s`、单字节增量等价与格式化幂等，已接入 CI 60 秒 fuzz 冒烟与所有平台语料回放。

---

## 2026-12-09 · Neon · T3-RFC-04（PR #112 审查修改）：`RFC-0015` 按全部 12 条审查意见与 OQ-1–OQ-5 决定修订并转 `Accepted`（分支 `neon/T3-RFC-04-layout-v1`，指向 `main`）

状态：`done (CI)`（PR #112 已合并入 `main`；落实全部 OQ-1–OQ-5 决定、第 1–7 条必改项与第 8–12 条细节修订，同步修订 `docs/rfc/0011-ui-core-api.md` §9、`docs/layout/01-layout-language.md` §14 LQ-2–LQ-5 与 `DECISIONS.md`，并将 `docs/rfc/0015-layout-v1.md:3` 标为 `Accepted（2026-12-09，Claude）`）。

### 做了什么
- 落实 OQ-1–OQ-5 决定并记入 `DECISIONS.md`：`lnv_ui_find` 三参扩展 `'/'` 路径 + `lnv_node_name` + `lnv_node_set_name` 拒绝 `'/'`、`""` 等同 `NULL` 清除；`lnv_ui_register_handler` 重名返回 `LNV_ERR_ALREADY_EXISTS`；同意 v1 裁剪并在 `docs/layout/01-layout-language.md` §14 LQ-2–LQ-5 写明结论；`specs/layout.ebnf` 标 `Normative` 与 `ADR-0006` 转 `Accepted` 随 `T3-LAY-01` 同交；
- 必改项 1–7：`RFC-0015` 正式修订 `RFC-0011` §9 路径文法（支持 `[index]`，`.` 与 `[` 均为段边界，16 段/256 B 上限）与集合变更通知协议并在 `RFC-0011` §9 加注；`.lnvlb` `VALP` 中 `ENUM`/`FLAGS` 改为按值名存字符串池索引并在实例化时按 `value_names` 重映射；定义 `lnv_layout_apply_patch` 失败后实例有效性/节点双态一致性/收敛性/多文档引用保活契约及 OOM 注入测试；整数溢出唯一定为报求值错；`fmt`（locale 无关、`DOUBLE` 固定 `%.14g` 并给例）、`round`/`floor`/`ceil`（返回 `INT64`、0.5 远离零、越界报错）、`len`（纯字符串，去掉集合双重语义）；补全表达式单/双引号解码规则、保留标识符列表、`param.<ident>` 语法与 `tr()` 接受 `bind` 参数；`uses` 静态链接为自包含 `.lnvlb` 且 `load_binary` 忽略 `desc->fs`；
- 细节项 8–12：写明 `LnvLayoutDiag` 字符串生命周期、`load_*` `desc->fs` 调用线程语义、CRC32 覆盖全文件（crc32 字段置 0）且解码器逐字段小端读取、`layoutc check --handlers`/`--model-schema` 文件格式与 CI Lua `load()` 去 BOM 说明。

---

## 2026-12-09 · Neon · T3-AUD-02：Audio DSP 混音图（EQ / 限幅器 / Signalsmith Stretch）、KISS FFT 频谱抽头、波形峰值金字塔与 BPM 检测（分支 `neon/T3-AUD-02-audio-dsp-analysis`，基于并指向 `neon/T3-AUD-01-audio-core`）

状态：`done (CI)`（PR #115 已合并入 `main`；按已接受的 `RFC-0012` §5.4–§5.5 与 `ADR-0014` 完整实现全部 10 个原延期 `T3-AUD-02` Audio API，清空 `docs/status/feature-matrix.md` 中全部 10 条 Audio `LNV_ERR_NOT_IMPLEMENTED` 登记，并顺带落实 PR #113 非阻塞项 #3 将 `libogg 1.3.6` `framing.c:649` Clang UBSan 例外登记为 `KNOWN_ISSUES.md` `KI-052`。本机 Windows 全部 4 个预设 `win-msvc-debug`、`win-msvc-release`（含动态库 `lunivect.dll`）、`win-msvc-asan`、`win-clang-debug`（开 `-DLNV_WARNINGS_AS_ERRORS=ON`）与独立 `LNV_AUDIO_STRETCH=OFF` 均通过全部 8 组 Audio 测试（含 `audio.dsp`、`audio.analysis` 与挂载 10 段 EQ + 5 ms 前视限幅器 + Signalsmith Stretch 实时变速变调的 `audio.rt_probe` 1,000 次回调 `0 allocs / 0 frees / 0 new / 0 delete / 0 logs`），`check_repo.py` 全绿；0.5×–2.0× 变速与 ±12 半音变调盲听评估待负责人实机验收）。

### 做了什么
- **DSP 节点与实时混音图集成（`src/audio/dsp/dsp_eq.c`、`dsp_limiter.c`、`dsp_stretch.cpp`、`src/audio/audio_mixer.c`、`src/audio/audio_engine.c`、`src/audio/audio_internal.h`、`src/audio/CMakeLists.txt`）**：
  - **级联双二阶参数/图示 EQ（`dsp_eq.c`）**：支持 `PEAK`/`LOW_SHELF`/`HIGH_SHELF`/`LOW_PASS`/`HIGH_PASS` 共 5 类滤波器与最多 32 段（Direct Form II Transposed + 次正规数清零）；属主线程预计算 RBJ 系数块并经 `SEQ_CST` 指针替换发布，旧配置块按 `rt_callback_seq` 延迟回收，RT 线程零分配、零三角运算；
  - **前视砖墙限幅器（`dsp_limiter.c`）**：预分配环形延迟线 + $O(1)$ 均摊单调双端队列滑动窗口最大峰值检测 + 无锁原子参数 seqlock；硬砖墙保证输出峰值严格 `≤ ceiling_lin`（≤ 0 dBFS），固有前视延迟上报至 `LnvAudioChainInfo::dsp_latency_ns` 与内容时钟补偿；
  - **独立变速变调（`dsp_stretch.cpp`，受 `LNV_AUDIO_STRETCH` 门控）**：单内部 C++17 TU 封装 `Signalsmith Stretch 1.4.0` + `signalsmith-linear 0.6.4`（零 C++ 符号泄漏）；属主线程构造/配置用 `try/catch (const std::bad_alloc &)` 转 `LNV_ERR_OUT_OF_MEMORY`；支持 `0.5×–2.0×` 变速、`±12` 半音变调、`presetDefault`/`presetCheaper` 热切换；流级变速实时更新有效 `playback_rate` 并按 `inputLatency + outputLatency * tempo` 补偿源内容时钟；`BITPERFECT` 与 `LOW_LATENCY` 拒绝创建（`LNV_ERR_PRECONDITION`），关闭 `LNV_AUDIO_STRETCH` 时返回 `LNV_ERR_UNSUPPORTED`；
  - **零堆分配销毁与图快照**：`LnvAudioDsp` 采用固定地址 128 槽表 + 快照内按创建顺序扁平存储（每节点最多 8 个 DSP），销毁流/总线/DSP 全部走预分配快照池 + 侵入式延迟回收链表（`OOM` 下零堆分配、零 UAF）。
- **实时频谱与离线分析（`src/audio/analysis/analysis_fft.c`、`analysis_waveform.c`、`analysis_bpm.c`）**：
  - **KISS FFT 131.2.0 频谱抽头（`analysis_fft.c`）**：单内部 TU 隐藏前缀编译（避免与 `libopus` 内部 `kiss_fft.c` 符号冲突），FFT plan 全部落入 `LnvAllocator` 预分配块（零 `malloc`）；支持 512–16384 2 的幂次 FFT、Hann / Blackman-Harris 相干增益归一化窗（0 dBFS 正弦波 ≈ 0.0 dBFS）、IEC 61672-1 A 计权曲线与指数时间平滑；`BITPERFECT` 主总线 FFT 抽头保持整数输出逐样本无损；
  - **流式峰值金字塔波形（`analysis_waveform.c`）**：`@thread any-thread`，支持 64–4096 2 的幂次基桶大小与最多 16 层 2× 下采样 mip 金字塔；
  - **自研 BPM 检测（`analysis_bpm.c`）**：`@thread any-thread`，200 Hz 对数压缩预加重起始包络 + 60–200 BPM 归一化自相关 + 抛物线亚 bin 细化 + 周期折叠相位估计与置信度，静音/过短音频返回 0。
- **测试与文档（`tests/audio/test_audio_dsp.c`、`tests/audio/test_audio_rt_probe.cpp`、`tests/audio/test_audio.c`、`KNOWN_ISSUES.md`、`docs/status/feature-matrix.md`）**：
  - 新增 `audio.dsp`（5 项：模式/边界校验、5 类 EQ 频响 + bypass、+18 dB 过载砖墙限幅、Signalsmith Stretch 0.5×/1.0×/2.0× + ±12 st + 200 ms 延迟时钟误差 `< 10 ms`、1,000 次真实回调热替换 TSan 压测 + 永久 OOM 销毁零分配）与 `audio.analysis`（3 项：FFT 精度/A 计权/BITPERFECT、波形金字塔全层逐位对照暴力扫描、90/120/140 BPM 与相位）；
  - 升级 `audio.rt_probe` 挂载 10 段 EQ + 限幅器 + Signalsmith Stretch 实时变速变调跑 1,000 次回调实测零违规；
  - `KNOWN_ISSUES.md` 新增 `KI-052`（落实 PR #113 审查非阻塞项 #3）；`docs/status/feature-matrix.md` 清空全部 10 条 Audio `LNV_ERR_NOT_IMPLEMENTED` 登记。

---

## 2026-12-09 · Neon · T3-AUD-01：Audio 核心引擎、设备管理、内容时钟、4 种播放模式与离线/miniaudio 后端（分支 `neon/T3-AUD-01-audio-core`，基于并指向 `neon/T3-DEP-01-audio-media-deps`）

状态：`done (CI)`（PR #114 已合并；按已接受的 `RFC-0012`、`ADR-0013`、`ADR-0016` 实现 `Lunivect::Audio` 核心模块及离线/miniaudio 后端；真实硬件 WASAPI/Core Audio 独占 `BITPERFECT` 回采待负责人实机验收）。

### 做了什么
- **公共头文件与构建集成（`include/lunivect/audio.h`、`include/lunivect.h`、`src/audio/CMakeLists.txt`、`CMakeLists.txt`）**：
  - 按 `RFC-0012` §1–§5 完整声明句柄标签 `0x61`–`0x64`、4 种播放模式、`LnvAudioChainInfo`、`LnvAudioPosition` + `lnv_audio_position_at`、Engine/Output/Stream/Bus/Tap/DSP/Waveform/BPM 全部 `LNV_API` 接口与 `@thread`/`@ownership`/`@return`/`@stability` 注释；接入 `Lunivect::Audio` 静态库、`LNV_BUILD_SHARED` 动态库 `lunivect` 与 `shared.exports` 导出检验；
  - 重生成 `docs/api/reference/audio.md`（及 `README.md`）、`schemas/api.schema.json`、`SKILL.md`、`llms.txt`、`llms-full.txt`，在 `docs/status/feature-matrix.md` 登记全部 `T3-AUD-02` 延迟实现的 10 个 `LNV_ERR_NOT_IMPLEMENTED` 函数。
- **实时音频回调与混音核心（`src/audio/audio_mixer.c`、`src/audio/audio_internal.h`）**：
  - 严格零堆分配、零加锁、零日志、零系统调用：`LnvAudioStreamSlot_` 固定地址 64 槽表 + 不可变 `LnvAudioGraphSnapshot_` 原子指针交换 + epoch 延迟回收；
  - `BITPERFECT` 整数直通路径（`S16`/`S24_PACKED`/`S32` 逐样本拷贝及无损零填充拓宽 `S16→S32`、`S24_PACKED→S32(24)`），写完整数输出后再为挂载在主总线的只读 `LnvAudioTap` 单独转浮点并计算峰/RMS 电平，保持 `is_bitperfect == true`；
  - `STANDARD`/`LOW_LATENCY`/`CREATIVE` 多总线拓扑混音、5 ms 线性音量斜坡平滑、声像控制、无竞态 `seek_reset`（锁存 `flush_to_write_pos` 保留 seek 后新推帧）、单调 `read_pos` SPSC 推环与每流 512 条历史环发布；
- **SpeexDSP 1.2.1 Q8 重采样器封装（`src/audio/resampler_speex.c`，ADR-0016）**：
  - 单内部 TU 隐藏可见性前缀编译（不定义 `OUTSIDE_SPEEX`），通过 16 字节大小前缀头 + 属主线程 TLS `LnvAllocator` 接管 `OVERRIDE_SPEEX_*` 分配钩子，属主线程创建时预热滤波表，Debug 下对实时线程任何分配触发断言。
- **离线确定性后端与 `miniaudio 0.11.26` 后端（`src/audio/backend_offline.c`、`src/audio/backend_miniaudio.c`、`src/audio/audio_engine.c`，ADR-0013）**：
  - 独立可单测的 `lnv_audio_verify_bitperfect_negotiation_` 严格核对独占、`internalFormat`/`Channels`/`SampleRate`、`converter.isPassthrough` 及平台边界（Android 拒、macOS 拒满 32-bit、Linux 仅放行 ALSA `hw:`），不静默降级；
  - `miniaudio` 仅编译设备层（`MA_NO_DECODING`、`MA_API static`），经 `ma_allocation_callbacks` 接入 `LnvAllocator`，附 `ma_device` 平台字段编译期 `LNV_STATIC_ASSERT` 断言；设备 ID 超过 255 UTF-8 字节按 `RFC-0012` §5.1 跳过并记告警不截断；
  - 属主线程 `lnv_audio_output_poll` 同步派发全部 `on_event`、回收已完成 epoch、驱动 `LnvClockMap` + 512 条历史环高延迟变速插值与 `PAUSE` / `SWITCH_TO_DEFAULT`（含 `BITPERFECT` 不匹配回落）断开恢复。
- **测试套件与实时安全探针（`tests/audio/test_audio.c`、`tests/audio/test_audio_rt_probe.cpp`、`tests/cpp/header_cpp.cpp`）**：
  - `audio.core`（生命周期、4 模式、多总线、5 ms 音量斜坡、跨线程拒绝、真实 `miniaudio` 后端初始化/枚举零泄漏冒烟）；
  - `audio.bitperfect`（`ADR-0013` 条件 2 假描述协商单测 + `S16`/`S24_PACKED`/`S32(24)` 逐样本 bit-exact 与主总线只读 Tap）；
  - `audio.clock`（无竞态 `seek_reset`、同格式无缝衔接、200 ms 模拟蓝牙延迟 + `1.0×→2.0×→0.5×` 变速 + 250 ppm 漂移/抖动误差 `< 10 ms`、欠载与 EOS 仅在 `poll` 派发、100 次断开/切换热插拔零泄漏）；
  - `audio.resampler`（SpeexDSP Q8 `44.1→48 kHz` 通带纹波 `≤ ±0.05 dB` 与 `96→48 kHz` 30 kHz 阻带衰减 `≥ 100 dB`）；
  - `audio.concurrency`（多线程 feeder 并发 `write_pcm` + 属主线程创建/销毁兄弟流与轮询）；
  - `audio.rt_probe`（C++17 覆盖全局 `operator new`/`delete` + 计数 `LnvAllocator` + 日志接收器，1,000 次多流 + SpeexDSP Q8 + Tap 回调实测 `0 allocs / 0 frees / 0 new / 0 delete / 0 logs`）。

### PR #113 顺带修复
- `tests/deps/test_audio_deps.c`：将 `#define EXPORT static` 改为隐藏可见性 + 前缀宏（`lnv_spx_depstest_*`），修复 GCC/Linux Clang/macOS/Android 上 `static declaration follows non-static declaration` 编译错误并已推送到 `neon/T3-DEP-01-audio-media-deps`（`380e54a`）。

---

## 2026-12-09 · Neon · T3-DEP-01：Audio 与 Media 第三方依赖入库、许可声明生成与跨编译器冒烟验证（分支 `neon/T3-DEP-01-audio-media-deps`，指向 `main`）

状态：`in progress`（按已合并的 `ADR-0013`–`0016` 入库全部 9 项 Audio/Media 上游最小源码集，未修改任何上游文件；本机 Windows 全部 4 个预设 `win-msvc-debug`、`win-msvc-release`、`win-msvc-asan`、`win-clang-debug` 均开 `-DLNV_WARNINGS_AS_ERRORS=ON` 通过 `deps.audio` 与 `deps.media`，独立 `-DLNV_ENABLE_AUDIO=OFF -DLNV_ENABLE_MEDIA=OFF` 构建确认零 `ogg`/`opus`/`vorbis` 目标编译，`tools/deps/test_deps.py` 15/15、`deps.py verify` 与 `check_repo.py` 全绿；Linux / macOS / Android 交叉编译待 CI 验证）。

### 做了什么
- **`tools/deps/deps.py` 与 `tools/deps/test_deps.py`**：新增无标签上游按固定 40 位提交哈希导入支持（`tag == commit` 时 `git fetch --depth 1 --filter=blob:none origin <commit>`，用于 `dr_libs` 与含 UAF 修复的 `xiph/vorbis`），补充 `test_import_from_commit` 并修正 Windows `file://` 本地 URI 兼容（15/15 全过）；
- **9 项官方上游依赖入库（`third_party/MANIFEST.json`、`THIRD_PARTY_NOTICES.txt`、`docs/architecture/14-dependencies.md`）**：
  - **Audio（受 `LNV_ENABLE_AUDIO` / `LNV_AUDIO_STRETCH` 门控）**：
    1. `miniaudio 0.11.26`（`https://github.com/mackron/miniaudio`，提交 `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6`，`MIT-0`，`tree_sha256` `468a402eaf99a05d7dd17839315a9214a7d78b2f56674b78b22d253b0c1961ed`）；
    2. `Signalsmith Stretch 1.4.0`（`https://github.com/Signalsmith-Audio/signalsmith-stretch`，提交 `a670068d9aeb64913331d5cc29337b19a457a7df`，`MIT`，`tree_sha256` `edc5f94a4dc4554c1331f5e061aa5cedae59be6ff088bc77029c0042765a6d08`）；
    3. `signalsmith-linear 0.6.4`（`https://github.com/Signalsmith-Audio/linear`，提交 `de55e6a50ffcf6f8f43f649692d94691c7025151`，`MIT`，`tree_sha256` `7ee0e36a346fa6049cc8467fb2b5b71a275f70b787fffbb284f236afd614bb66`）；
    4. `KISS FFT 131.2.0`（`https://github.com/mborgerding/kissfft`，提交 `7bce4153c6bc8aba2db0e889e576f9d00505cbe1`，`BSD-3-Clause`，`tree_sha256` `4282a9e1a6cf234736735ea56b6dc9129e91065921ff68a5b49d5ddbc92c2309`）；
    5. `SpeexDSP 1.2.1` 精确 7 文件集（`https://github.com/xiph/speexdsp` 标签 `SpeexDSP-1.2.1` 提交 `1b28a0f61bc31162979e1f26f3981fc3637095c8`，`BSD-3-Clause`，`tree_sha256` `a43e6a5823df14c651d20e864e0823804fc17713d2bc8b80a0e2fd6455159ec0`；已逐文件比对与官方 `https://downloads.xiph.org/releases/speex/speexdsp-1.2.1.tar.gz`（SHA-256 `8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`）逐字节一致）；
  - **Media（受 `LNV_ENABLE_MEDIA` / `LNV_MEDIA_CODEC_OPUS` / `LNV_MEDIA_CODEC_VORBIS` 门控）**：
    6. `dr_libs`（`https://github.com/mackron/dr_libs`，提交 `dfbebc36e7a17a0f9511798c1bd77d96f0e74413`，`MIT-0`，`tree_sha256` `c18b0f2b3f1e7a24d19d0e9641af765d7978229a61b7574af267fc8bdd08d61e`）；
    7. `libogg 1.3.6`（`https://github.com/xiph/ogg`，提交 `be05b13e98b048f0b5a0f5fa8ce514d56db5f822`，`BSD-3-Clause`，`tree_sha256` `613fb0cd19d82403d872c491b7f949ebcd6d4c6a55c3b580c1f3cb6697ecf1d5`）；
    8. `libopus 1.6.1`（`https://github.com/xiph/opus`，提交 `22244de5a79bd1d6d623c32e72bf1954b56235be`，`BSD-3-Clause` + 免版税专利许可，`tree_sha256` `f27189382b127ab799b26bc3894775f9e10d53398fc955897f68cbce61903cb7`；CMake 编译设 `OPUS_EXPORT=` 隐藏符号 + `ENABLE_HARDENING` + `USE_ALLOCA`）；
    9. `libvorbis 1.3.7+2026-08-04`（`https://github.com/xiph/vorbis`，提交 `1b75110b5a2754ba1931d82dd83cb822b266a21d` 含 `ov_pcm_page_seek` UAF 修复，`BSD-3-Clause`，`tree_sha256` `c644dd7e5d55af1cbaabd5d320a3e5896739b34af6fdd0e9818c73b98a6474ea`；仅编译解码与 `vorbisfile`，不含 `vorbisenc.c`）；
- **CMake 构建与冒烟测试**：
  - `CMakeLists.txt` 与 `third_party/CMakeLists.txt` 接入上述全部开关与目标（为 `ogg` 和 `speexdsp` 在构建目录生成基于 `<stdint.h>` 的 `config_types.h` / `speexdsp_types.h`，上游零修改）；
  - 新增 `tests/deps/test_audio_deps.c` + `tests/deps/test_audio_deps_stretch.cpp`（`deps.audio`）与 `tests/deps/test_media_deps.c`（`deps.media`）；Windows x64 Release 实测 `lnv_deps_audio_tests.exe` 合计 `253.5 KiB`、`lnv_deps_media_tests.exe` 合计 `680.5 KiB`。

---

## 2026-12-09 · Neon · T3-RFC-02：`RFC-0013` 按审查意见定稿转 `Accepted`（Media 音频解码、元数据解析与 `LnvAudioStream` 供流桥接公共 API）（分支 `neon/T3-RFC-02-media-audio-api`，指向 `main`）

状态：`done (CI)`（PR #109 已合并入 `main`；已按 PR #109 全部 12 条审查意见与 2 项未决问题决定修订 `docs/rfc/0013-media-audio-api.md` 并转 `Accepted（2026-12-09，Claude）`，同步登记 `DECISIONS.md`）。

### 做了什么（PR #109 审查 12 条 + 2 项未决问题落实）
- **未决问题 1 & 2 定稿（记入 `DECISIONS.md`）**：每活跃 feeder 一条独立轻线程 + 环满时定时等待（`clamp(buffered_ms/2, 2 ms, 20 ms)`，音频线程永不发信号）；采纳 `lnv_media_audio_feeder_take_finished(feeder, &out_decoder, &out_boundary_frame, &out_boundary_ns)` 并在真实切换时刻记录流 content 时间边界（删去 `queue_next` 的边界输出参数）；
- **Feeder（#3–#6）**：`feeder_seek` 改为异步零 IO（暂停写环 → `seek_reset(target_ns)` → 投递精确 seek 至供流线程立即返回，仅支持 `EXACT`、`FAST` 返回 `UNSUPPORTED`）；补全 `LnvMediaReader` / `LnvFileSystem`（已核对 `src/core/fs.c` 跨线程与原生 64 位 seek/无 mmap 规则）与挂载 feeder 期间禁调解码器（Debug 断言）；后台解码/IO 错误停止推送、调用 `mark_eos` 并上报 `last_decode_error`；`LnvMediaReader` 新增可选线程安全 `cancel` 回调以缩短 `feeder_destroy` 最坏阻塞；
- **解码与元数据（#7–#12）**：明确 MP3（已核对 `dr_mp3.h` LAME/Xing delay+padding 自动裁剪）、AAC/ALAC（`iTunSMPB`/`elst`）与 Opus（`pre_skip` + 末页 `granulepos`）无缝裁剪规则并在测试计划补两曲 MP3/AAC 逐样本连续测项；明确 Windows Layer 3 COM（容忍 STA `RPC_E_CHANGED_MODE`）与 `MFStartup` 配对调用（T3-MED-01 实现时按对象配对调用、不维护全局计数，且 `write_pcm` 前先以 `acquire` 检 seek 请求）；明确 Opus 默认应用 `output_gain` 且 `R128_*` 相对其后电平；禁止有损整数变窄（返回 `INVALID_ARGUMENT`）；`audio_feeder.c` 独立 TU 仅在 `LNV_ENABLE_AUDIO=ON` 编译支持 `MEDIA=ON` + `AUDIO=OFF`；多值标签首值入字段、其余进 `extra_tags`，封面类型 `0..20` 原样透传。

---

## 2026-12-09 · Neon · T3-ADR-04：`ADR-0016` 按审查意见定稿转 `Accepted`（SpeexDSP 1.2.1 复现程序与原始输出入库、`os_support.h` 分配器钩子实核、官方 1.2.1 tarball 锁定）+ `RFC-0012` 第 210 行措辞修正（分支 `neon/T3-ADR-04-audio-resampler`，指向 `main`）

状态：`done (CI)`（PR #108 已合并入 `main`；已按 PR #108 全部 3 条审查意见修订，将 `docs/adr/0016-audio-resampler.md` 转为 `Accepted（2026-12-09，Claude）`，同步登记 `DECISIONS.md`；复现程序与原始输出已入库）。

### 做了什么（PR #108 审查 3 条落实）
1. **测量程序与原始输出入库**：新增 `tools/bench/bench_speex_resampler.c`、`reports/2026-12-09-adr0016-speexdsp/measurement_output.txt` 与 `reports/2026-12-09-adr0016-speexdsp/README.md`（写明官方 tarball 下载、SHA-256 核验与复现命令），ADR 表格全部注明数据来源；
2. **源码实核 `resample.c:64–79` 与 `os_support.h` 分配器钩子路径**：明确禁止定义 `OUTSIDE_SPEEX`，最小文件集增至 7 文件（纳入 `os_support.h`），通过 `OVERRIDE_SPEEX_*` + 16 字节对齐大小前缀头 + 属主线程短生命周期线程局部 `LnvAllocator *`（Debug 断言非音频实时线程）路由分配，`live_after_destroy == 0` 且 RT 期间 `0 alloc / 0 realloc / 0 free`；
3. **版本锁定**：删去 `7a158783df` 分支，严格锁定官方 `speexdsp-1.2.1.tar.gz`（包裹 TU 先 `#include <stdint.h>` 再 `#include "resample.c"`，不打补丁）。

### 官方下载核验记录（AGENTS.md §3 第 7 条，仅用于本地复现评估未入库）
- 文件：`speexdsp-1.2.1.tar.gz`（922,584 B）
- 来源：`https://downloads.xiph.org/releases/speex/speexdsp-1.2.1.tar.gz`（官方校验文件 `https://downloads.xiph.org/releases/speex/SHA256SUMS.txt`）
- SHA-256：`8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`（与官方 `SHA256SUMS.txt` 逐位一致）

---

## 2026-12-09 · Neon · T3-UI-04：`Menu`/`MenuItem`/`MenuSeparator`、`Dialog`、`TabView` 实现与 PR #107 两项非阻塞跟进（分支 `neon/T3-UI-04-menu-dialog-tabview`，指向 `main`）

状态：`done (CI)`（PR #110 已合并入 `main`；按已接受的 RFC-0014 §5–§7 完成 `Menu`/`MenuItem`/`MenuSeparator`/`Dialog`/`TabView` 实现、`LNV_WIDGETS_EXTENDED` 全部 7 个控件注册、Gallery 第 10 页 `Tabs & Overlays` 与三后端 Golden 更新，并落实 PR #107 两项非阻塞审查跟进）。

### 做了什么
- **PR #107 两项非阻塞跟进**：
  1. `src/ui/widgets/widget_list_view.c`：`LNV_LIST_CHANGE_MOVE` 当当前滚动锚点本身落在被移动区间 `[from, from+cnt)` 内时，改选首个可见非移动行作为滚动锚点（不再随被移走的行跳至末尾），在 `tests/ui/widgets/test_widgets_extended.c` 补测把顶部可见锚点行移至末尾视口偏移稳定；
  2. `src/ui/ui_tree.c`、`src/ui/ui_internal.h`、`src/ui/widgets/widget_list_view.c`：新增树内部辅助函数 `lnv_uitree_move_child_before_`，替换 `widget_list_view.c` 中直接改写兄弟链表的代码。
- **元数据、主题令牌与公共 C API（RFC-0014 §5–§7）**：
  - 新增 `metadata/widgets/{Menu,MenuItem,MenuSeparator,Dialog,TabView}.json`，追加 `metadata/ids.json`（控件 27–31、属性 100–113、事件 262–264），在 `metadata/themes/{light,dark,high_contrast}.json` 补充 `color.surface.menu`、`color.surface.dialog`、`color.tab.active`、`color.tab.inactive` 及控件默认规则，重生成全部 43 份元数据产物与 10 份 API 参考文档；
  - `include/lunivect/ui.h`：新增 `lnv_menu_open`、`lnv_menu_open_context`、`lnv_menu_close`、`LNV_DIALOG_RESULT_{NONE,ACCEPT,CANCEL}`、`LnvDialogCloseEventArgs`、`lnv_dialog_open`、`lnv_dialog_close`、`lnv_dialog_is_open`、`LnvTabChangeEventArgs`、`LnvTabCloseEventArgs`；
  - `src/ui/ui_internal.h`、`ui_tree.c`、`ui_popup.c`、`ui_events.c`、`ui_draw.c`、`ui_semantics.c`、`ui_registry.c`、`ui_layout.c`：新增 `LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT` 贯穿绘制/命中/焦点/语义/脱离清理；弹窗支持视口居中同时沿锚点继承主题与 RTL（`center_in_viewport`）以及模态遮罩点击吸收（不再穿透底层按钮）；`LNV_WIDGETS_EXTENDED` 注册全部 7 个 Phase 3 扩展控件。
- **控件实现**：
  - `src/ui/widgets/widget_menu.c`（`Menu`/`MenuItem`/`MenuSeparator`）：对齐图标/标签/快捷键/子菜单箭头四列、150 ms 悬停延时开合级联子菜单、循环引用 `LNV_ERR_PRECONDITION` 检测、非持有 `submenu` 节点（销毁父菜单不销毁子菜单）、`LnvCommand` 禁用/默认标签/快捷键联动与单次执行、`checkable` 切换、键盘导航与 `Esc`/外部点击整链关闭还原焦点、`LNV_SEM_ACTION_CLICK`；
  - `src/ui/widgets/widget_dialog.c`（`Dialog`）：`modal` 启用 `LNV_POPUP_MODAL | LNV_POPUP_SCRIM`（`dismissible` 叠加 `LNV_POPUP_LIGHT_DISMISS`）与 Tab 焦点闭环（无聚焦后代时退回聚焦 Dialog 自身）；非模态对话框不叠加 `LIGHT_DISMISS`（底层主窗口点击照常生效且不关闭对话框，仅焦点位于对话框内按 Esc 时以 `LNV_DIALOG_RESULT_CANCEL` / `LNV_POPUP_CLOSE_ESCAPE` 关闭，PR #110 审查修正）；标题栏关闭按钮、程序关闭携带自定义 `int32_t result` 派发 `LNV_UI_EVENT_CLOSE`、嵌套对话框 LIFO 焦点还原；同步更新 `docs/rfc/0014-phase3-widgets-and-list-model.md` §5.4 叶子菜单项“先关闭恢复焦点再执行命令”顺序；
  - `src/ui/widgets/widget_tab_view.c`（`TabView`）：非激活页保留全部状态且通过 `HIDDEN_BY_PARENT` 跳过测量/排列/绘制/命中/焦点/语义（切换时若焦点在被隐藏页则移出）、禁用页签跳过、`LNV_SEM_ACTION_SET_VALUE`（Int32/Float 及禁用项 `PRECONDITION`）、`onTabCloseRequested` 不自动销毁页节点、删页自动修正 `selectedIndex` 与 `onTabChange`、`Ctrl+Tab`/`Ctrl+Shift+Tab`、四方位 `tabPlacement`（含 RTL）与 `scroll`/`shrink` 溢出，稳态切页零堆分配。
- **测试与 Gallery**：
  - `tests/ui/widgets/test_widgets_overlays.c`（`ui.widgets.overlays`）：4 组测试覆盖上述全部语义与 `TabView` 100 次 `Ctrl+Tab` 切页 **0 堆分配 / 0 realloc / 0 free**；
  - `apps/gallery/gallery_pages.{h,c}` 与 `tests/apps/test_gallery.c`：新增第 10 页 `Tabs & Overlays`（3 页签 `TabView` + 可交互 `Menu`/子菜单 + 模态 `Dialog`），新增 3 张 Golden（`gallery_overlays_tabs_100`、`gallery_overlays_menu_100`、`gallery_overlays_dialog_dark_100`）并更新既有 13 张页的侧边栏（共 16×3 = 48 张 Gallery Golden，D3D11 与 Vulkan lavapipe 均已通过并目视复核，Metal CI 已过）。

---

## 2026-12-09 · Neon · T3-UI-03：`ListView`、`LnvListModel` 与 `SplitView` 实现及 PR #107 审查修改（分支 `neon/T3-UI-03-listview-splitview`，指向 `main`）

状态：`done (CI)`（PR #107 已合并入 `main`；合并 `origin/main` 解决 PR #105 带来的 `HANDOFF.md` 冲突后 CI 12/12 全绿自动合并）。

### 做了什么
- **PR #107 审查修改（16 条逐项落实）**：
  - **#1（`MOVE` 完整实现）**：`src/ui/widgets/widget_list_view.c` 按 `to_index` 语义实现 `LNV_LIST_CHANGE_MOVE`（含 O(R log R) 选区区间重排、Fenwick 三次翻转零分配块旋转、主选/焦点/锚点与已实例化行下标同步及滚动锚点补偿，仅非法区间降级 `RESET`），补测有/无 `index_of_key` 两种模型；
  - **#2 + #3（变更下标即时生效与多变更键准确）**：`lnv_wlv_on_model_changed_` 在非重入时即时应用计数/选区/焦点/锚点/已实例化下标/Fenwick 平移，将节点回收、`bind_item`、布局与 `onSelectionChange` 留到 `lnv_ui_update` 阶段 1d，补测通知 `INSERT` 后立刻 `set_selection` 及同帧 `REMOVE`+`INSERT`+`RESET`；
  - **#4（>4096 选区键上限）**：写入 `metadata/widgets/ListView.json`、重生成 `docs/api/widgets/ListView.md`、`docs/rfc/0014-phase3-widgets-and-list-model.md`，登记 `KI-049` 并补 5,000 行 `Ctrl+A` + `RESET` 测试；
  - **#5（变高向上滚动锚点稳定）**：`lnv_wlv_sync_window_` 在 Pass 3 测量前后累计锚点行前高度增量差补回 `scroll_pos_d`，补测估高 32 / 实高 60 跳到第 500 行后上滚一格位移恰为 +48 dp；
  - **#6（语义角色）**：`src/ui/ui_semantics.c` 为 `ListView` 已实例化直接子行赋 `LNV_ROLE_LIST_ITEM` 并映射 `LNV_STATE_SELECTED` → `LNV_SEM_STATE_SELECTED`（已补测）；`SplitView` 虚拟分隔条子语义节点在 `docs/status/feature-matrix.md` 与 `KI-050` 登记；
  - **#7 + #8（DOM 子节点序与焦点行指示）**：`lnv_wlv_sync_window_` 零分配按升序 `index` 重连子链表（补上滚顺序测试）；`lnv_wlv_draw_` 在 `LNV_STATE_FOCUS_VISIBLE` 时为焦点行绘制 `color.focusRing` 1.5 dp 边框；
  - **#9 + #10 + #11 + #12（`SplitView` 四项修复）**：`src/ui/widgets/widget_split_view.c` 记录未钳位 `fill` 面板的 `px_per_fill` 并在拖拽时按 `new_px / px_per_fill` 换算权重（补测 `p0≈200, p1≈100, p2≈300`）；保留已折叠面板边缘分隔条并在展开时清除 `LNV_PROP_SPLIT_VIEW_COLLAPSED`（补测同一次拖拽折叠再展开 + 折叠后再拖展开）；支持 `Tab`/`Shift+Tab` 遍历内部分隔条并绘制焦点指示；`Home`/`End` 同时钳位两侧 `[min_px, max_px]`；
  - **#13 + #14 + #15 + #16**：`include/lunivect/ui.h` 补齐 `LnvListViewDelegate` 所有权注释并重生成 `docs/api/reference/ui.md`；`float scrollOffset` 精度登记 `KI-051`；Fenwick 改为 2× 扩容并在修改 `orientation` 时清空；PR 描述补充 39 张 Gallery Golden 变更说明与 CI run id。
- **公共 C API 与元数据管线（RFC-0014 §2–§6）**：
  - `include/lunivect/ui.h`：新增 `LNV_WIDGETS_EXTENDED = 0x4u`、9 个语义角色（`LNV_ROLE_LIST_ITEM`..`LNV_ROLE_TAB_PANEL`）、`LNV_POPUP_SCRIM = 0x8u`、`LnvListModel` SPI（含可选 `index_of_key`）、`LnvListViewDelegate`、`LnvListSelectionEventArgs` / `LnvListItemEventArgs` / `LnvSplitResizeEventArgs` 及 9 个 `lnv_list_view_*` 函数；
  - `metadata/widgets/{ListView,SplitView}.json`、`metadata/ids.json`、`metadata/metadata.schema.json`、`metadata/themes/{light,dark,high_contrast}.json`、`tools/metagen/`：新增 `ListView`/`SplitView` 元数据与主题令牌（`color.scrim`、`color.splitter`、`color.splitter.hover`、`color.list.selected`、`color.list.hover`），重生成全部 38 份元数据产物与 API 参考文档；
  - `src/ui/ui_registry.c` / `src/ui/ui_props.c`：支持同名共享属性的类级默认值覆盖（如 `ListView.orientation` 默认 `vertical`，与 `Slider`/`SplitView` 默认 `horizontal` 互不干扰）；`src/ui/ui_draw.c` 与 `src/ui/ui_popup.c` 接入 `LNV_POPUP_SCRIM` 模态遮罩绘制。
- **`ListView` 虚拟化实现（`src/ui/widgets/widget_list_view.c`）**：
  - 仅实例化可见区 + 两侧过扫描区行并按 `viewType` 池化复用；等高（`itemExtent > 0`）O(1) 定位、零行数组；变高（`itemExtent == 0`）惰性分配 Fenwick 树支持 100 万行 O(log N) 定位与测量更新；
  - `lnv_ui_update` 阶段 1d 批量合并模型变更（`INSERT`/`REMOVE`/`UPDATE`/`MOVE`/`RESET`）、按锚点维护滚动位置；提供 `index_of_key` 时 `RESET` 按键重映射选区/焦点/锚点，否则清空选区并回顶；范围压缩多选（含 `Shift`/`Ctrl`/`Ctrl+A`）与键盘导航/回车激活；仅暴露已实例化行语义。
- **`SplitView` 实现（`src/ui/widgets/widget_split_view.c`）**：
  - 支持横/纵多面板、`SplitView.size`/`minSize`（默认 `48 dp`）/`maxSize`（默认 `auto`）/`collapsible`/`collapsed` 附加属性、嵌套 `SplitView` 安全复用暂存栈（ASan 实测通过）、`liveResize=true/false` 拖拽与悬停光标切换、键盘微调与 `Home`/`End` 折叠、RTL 镜像。
- **测试、基准与 Gallery**：
  - `tests/ui/widgets/test_widgets_extended.c`（`ui.widgets.extended`）：覆盖注册与语义、两层稳态分配口径（Tier 1 无文字行 200 帧滚动 **0 堆分配**；Tier 2 带文字行来回滚动 10,000 行活跃字节增长 **0**）、100 万行等高与变高、`RESET`（有/无 `index_of_key`）与滚动锚定、`SplitView` 拖拽零分配/折叠/嵌套/RTL/键盘、`LNV_POPUP_SCRIM`；
  - `benchmarks/ui/bench_list_1m.c` 与 `tools/bench/bench.py`（`B-LIST-1M`，标准报告 `reports/2026-12-09-list1m-nvidia-geforce-rtx-4070-laptop-gpu-98e8e246aa1b.{json,md}`）：Windows Release 实测 100 万行等高 P50 **0.021 ms** / P99 **0.057 ms** / `steady_state_heap_allocs=0` / `live_heap=0.2168 MiB`；100 万行变高 Fenwick P50 **0.019 ms** / P99 **0.080 ms** / `steady_state_heap_allocs=0` / `live_heap=7.8403 MiB`；
  - `apps/gallery/gallery_pages.{h,c}` 与 `tests/apps/test_gallery.c`：新增第 9 页 `List & Split`（2,000 条合成曲目 `ListView` + 嵌套横/纵 `SplitView` 详情联动），新增 `gallery_extended_100` 与 `gallery_extended_dark_100`（D3D11 + Vulkan lavapipe 均已通过并目视复核，Metal CI 已过）。

---

## 2026-12-09 · Neon · T3-ADR-03：`ADR-0015` 按审查意见修改并转 `Accepted`（Media 音频四层边界、自研元数据解析器、输入上限与链接器 map 零链接验证）（分支 `neon/T3-ADR-03-media-audio-layers`，指向 `main`）

状态：`done (CI)`（PR #105 已合并；已按 PR #105 审查意见完成全部 12 项修改，将 `docs/adr/0015-media-audio-layers-and-metadata.md` 状态改为 `Accepted（2026-12-09，Claude）`，同步登记 `DECISIONS.md` 与 `docs/status/feature-matrix.md`（Layer 4 `LNV_MEDIA_FFMPEG` 登记 `not started`））。

### 做了什么
- `docs/adr/0015-media-audio-layers-and-metadata.md`（12 条逐项落实）：
  - **#1–#4（平台接口与 Layer 4）**：macOS 改为 `AudioFileOpenWithCallbacks` + `ExtAudioFileWrapAudioFileID`；Android 区分 API 28+（`AMediaDataSource` + `AMediaExtractor_setDataSourceCustom`）与 API 26–27（仅 fd 的 `AMediaExtractor_setDataSourceFd`，其余返回 `LNV_ERR_UNSUPPORTED`）；Layer 3 改为运行时探测（`lnv_media_audio_caps()` 报告实测结果）；Phase 3 不加空转 `LNV_MEDIA_FFMPEG` 开关并登记 `feature-matrix.md` 为 `not started`；
  - **#5–#6（元数据规则）**：ID3v2 编码 0 与 ID3v1 除转 UTF-8 外保留原始字节与旧式 8 位编码标志（由应用按用户代码页解码，Media 不内置码表）；串接 Ogg 时长报告 `0`（未知），Opus 时长减去 `pre-skip`（具体 API 留给 `RFC-0013`）；
  - **#7–#10（输入硬上限确定性规则）**：音频流参数按损坏（0 声道/0 采样率 → `INVALID_DATA`）、超支持（>8 声道或采样率不在 8k–384k Hz → `UNSUPPORTED`）、帧数超限/溢出（`LIMIT_EXCEEDED`）各定唯一错误码；`read_frames > 65,536` 自动短读返回最多 65,536 帧；区分保留字节（单封面 ≤ 16 MiB、封面总计 ≤ 32 MiB/8 张、文本总计 ≤ 1 MiB）与读取字节（可 seek 跳过不计入，超大 ID3v2 最高 256 MiB 按头跳过保证音频照常播放），元数据单项超限仅跳过并置 `truncated = true` 返回 `LNV_OK`；取消流式源 4 GiB 上限以保 RF64 > 4 GiB 支持（仅限内存源 ≤ 1 GiB 与解析器内部缓冲）；
  - **#11–#12（零链接验证）**：改为三桌面平台独立 `LNV_ENABLE_MEDIA=OFF` CI 构建任务，主用链接器 map 文件（MSVC `/MAP`、GNU ld/LLD `-Wl,-Map=`、ld64 `-Wl,-map,`）验证零 `lnv_dr_libs`/`lnv_ogg`/`lnv_opus`/`lnv_vorbis`/`src/media/` 目标文件，并在 `LNV_ENABLE_MEDIA=ON` 构建用 `--expect-present` 反证，同时保留导入表/`DT_NEEDED`/`otool -L` 检查动态依赖。

---

## 2026-12-09 · Neon · T3-RFC-01：`RFC-0012` 按审查意见修改并转 `Accepted`（Audio 公共 API + `07-memory-and-lifetime.md` 句柄标签拆分 + `DECISIONS.md`）（分支 `neon/T3-RFC-01-audio-api`，指向 `main`）

状态：`done (CI)`（PR #106 已合并；已完成 Claude 3 项未决问题定稿与全部 16 项修改，将 `docs/rfc/0012-audio-api.md` 状态改为 `Accepted（2026-12-09，Claude）`，并在同 PR 同步更新 `docs/architecture/07-memory-and-lifetime.md` §1（`0x60–0x67` Audio / `0x68–0x6F` Media）、`DECISIONS.md` 与 `docs/status/feature-matrix.md`（Android `BITPERFECT` 登记 `not started` / Phase 3 返回 `LNV_ERR_UNSUPPORTED`））。

### 做了什么
- `docs/rfc/0012-audio-api.md`（16 条逐项落实）：
  - **#1–#3（3 项未决问题定稿）**：`Signalsmith Stretch` 允许于 `STANDARD` 与 `CREATIVE`（§3.2 明确 `CREATIVE` 相对 `STANDARD` 的核心区别为支持低延迟设备配置同时挂接 Stretch）；`BITPERFECT` 下允许主总线只读 `LnvAudioTap`（拷贝在写入设备缓冲后、浮点转换仅在 Tap 环内、`is_bitperfect` 保持 `true`）；全部 `on_event` 仅在 `lnv_audio_output_poll` 派发；
  - **#4–#5（线程生命周期与无竞态 Seek）**：规定预分配固定流槽位数组 `LNV_AUDIO_MAX_STREAMS` + 原子代数读、`stream_destroy`/`output_close` 前提为 feeder 已停（Debug 原子在途计数断言）；`seek_reset` 锁存当前写游标 `flush_to_write_pos`，音频线程只推进读游标至此并补测"立刻写入新帧零丢失"；
  - **#6（高延迟变速内容时钟）**：规定每流每回调发布 `(device_frame_start, source_content_ns, playback_rate, generation)` 至历史环并在属主线程按可听见设备帧插值，测试计划新增 200 ms 蓝牙量级延迟变速测项；
  - **#7–#9（`BITPERFECT` 真实性与硬件音量）**：明确 Android Phase 3 返回 `LNV_ERR_UNSUPPORTED`、macOS 校验 hog/采样率/物理整数格式并拒绝满 32 位 `S32`、Linux 仅 `hw:` 算数、流 `source_spec` 不匹配返回 `LNV_ERR_INVALID_ARGUMENT`、不支持跨格式无缝；去 `S24_IN_32` 改用 `LnvAudioSpec::valid_bits` 并定义 bit-perfect 为样本值不变（仅允许无损补零加宽容器）；新增 `lnv_audio_output_set_hardware_volume` 与 `LnvAudioChainInfo::has_hardware_volume`；
  - **#10–#16（其他 7 条）**：§3.4 定性定量选定 SpeexDSP 重采样器（≤ ±0.05 dB / ≥ 100 dB，入库前另写 `ADR-0016`）；§5.3 补充同格式无缝播放流程与逐样本连续测试；统一 `tap_read_*` 为 `[owner-thread]`；拆分 `NOT_FOUND` 与 `IO`；`LnvAudioDeviceInfo::id` 扩至 256 字节（超长跳过并记警告）；§5.6 补齐全部公共函数 `@thread`/`@ownership`/`@return` 规范表（含 `ctx` 分配器线程安全说明）；明确 `BITPERFECT` + `SWITCH_TO_DEFAULT` 新设备不匹配时暂停并派发 `DEVICE_DISCONNECTED`；
- `docs/architecture/07-memory-and-lifetime.md`、`DECISIONS.md`、`docs/status/feature-matrix.md`：按审查要求同步更新。

---

## 2026-12-09 · Neon · T3-ADR-02：`ADR-0014` 写入决定转 `Accepted`（Audio DSP 变速变调/FFT 与扩展编解码归属 Media）（分支 `neon/T3-ADR-02-audio-dsp-codecs`，指向 `main`）

状态：`done (CI)`（PR #104 已合并；已将 Claude 决定写入 `docs/adr/0014-audio-dsp-and-codecs.md` 并转 `Accepted（2026-12-09，Claude）`：Signalsmith Stretch 1.4.0 入口 `try/catch (std::bad_alloc)` 与全局 `operator new`/`delete` + `malloc` 实时探针、FFT 选 `KISS FFT 131.2.0`、`xiph/ogg+opus+vorbis` 归属 Media（`LNV_MEDIA_CODEC_OPUS`/`LNV_MEDIA_CODEC_VORBIS`）、体积按 Audio/Media 分列；同步登记 `DECISIONS.md` 与 `TECH_DEBT.md`（`TD-020` PFFFT））。

### 做了什么
- `docs/adr/0014-audio-dsp-and-codecs.md`：
  - 变速变调实测推荐 `Signalsmith Stretch 1.4.0`（MIT，+69.5 KiB，`process()` 零堆分配，精确延迟上报）；
  - FFT 同机实测三项方案：`KISS FFT 131.2.0`（+8.0 KiB、6.38 µs/FFT、BSD-3-Clause，推荐）、`PFFFT v1.3.2`（+20.5 KiB、1.25 µs/FFT、SIMD SSE/NEON、`LicenseRef-PFFFT`，备选）、`signalsmith-linear/fft.h`（独立 +9.0 KiB / 增量 ~0–2 KiB、10.18 µs/FFT、MIT 零额外依赖，备选）；
  - 扩展编解码推荐可选静态接入 `xiph/ogg + opus + vorbis`（BSD-3-Clause，配 fuzz），不入库已停更 > 6 年的 `macosforge/alac` 与专利受限 AAC（改由平台媒体框架或可选动态 FFmpeg 提供）。

---

## 2026-12-09 · Neon · T3-ADR-01：`ADR-0013` 写入决定转 `Accepted`（Audio 设备后端与基础解码归属 Media）+ `phase3-taskbook.md` 4 处更新（分支 `neon/T3-ADR-01-audio-backend`，基于并指向 `neon/T3-DOC-phase3-taskbook`）

状态：`done (CI)`（PR #102 已合并；已将 Claude 的方案 A + 5 条强制条件写入 `docs/adr/0013-audio-backend-and-decoders.md` 并转 `Accepted（2026-12-09，Claude）`，体积拆分为 Audio 约 +156 KiB / Media 基础解码约 +196 KiB，同步登记 `DECISIONS.md` 与 `TECH_DEBT.md`（`TD-018` 原生 PipeWire））。

### 做了什么
- `docs/adr/0013-audio-backend-and-decoders.md`：完整对比 6 个设备后端候选与 3 类基础解码候选，实测 `miniaudio` 仅设备层 +156.5 KiB、含 WAV/FLAC/MP3 解码 +352.0 KiB，逐项点出 `miniaudio 0.11.26` 两处源码实测缺口（回调不传硬件呈现时间戳、Core Audio 无 `kAudioDevicePropertyHogMode`，但 `ma_device` 公开底层后端句柄），推荐方案 A（`miniaudio` 低层 `ma_device` + 内置解码 + 薄平台时钟/hog 补充，零 `ma_*` 符号导出）；
- `docs/tasks/phase3-taskbook.md`：按 PR #101 意见补入 4 处修改（Opus 独立仓库归负责人决定、`T3-VAL-01` 改为本仓库 `apps/player-demo`；`T3-AI-02` 多模型费用由负责人决定、首轮仅用 Claude Code/agy；`RFC-0015` 明确纳入 `lnv_ui_find` / `lnv_ui_register_handler`；写明先 `ADR-0013` 再 `RFC-0014`/`ADR-0014`/`ADR-0015` 交替的顺序）。

---

## 2026-12-09 · Neon · Phase 3 准备：`docs/tasks/phase3-taskbook.md` 草稿（分支 `neon/T3-DOC-phase3-taskbook`，指向 `main`）

状态：`done (CI)`（PR #101 已合并；按 `ROADMAP.md` Phase 3 Opus 路线与 `docs/tasks/phase2-taskbook.md` 格式起草 `docs/tasks/phase3-taskbook.md` 并在 `docs/README.md` 登记索引）。

### 做了什么
- `docs/tasks/phase3-taskbook.md`：覆盖方向与取舍、通用规则（含实时音频安全与 fuzz 门禁）、执行顺序依赖图与分批计划、3 份前置依赖 ADR 草稿（`ADR-0013` Audio 输出/基础解码、`ADR-0014` 变速变调/FFT/扩展解码、`ADR-0015` Media 音频与元数据）、4 份前置 RFC 编号规划（`RFC-0012` Audio、`RFC-0013` Media 音频、`RFC-0014` Phase 3 控件、`RFC-0015` Layout v1）、全部 11 项执行任务（范围/交付/可自动化验收与人工验收项区分）、负责人事项清单及对齐 `ROADMAP.md` 的 Phase 3 DoD；
- `docs/README.md`：在索引表补充 `tasks/phase3-taskbook.md`。

---

## 2026-12-09 · Neon · T3-RFC-03：`RFC-0014` 按审查意见修改并转 `Accepted`（Phase 3 控件与 `LnvListModel`）（分支 `neon/T3-RFC-03-phase3-widgets`，指向 `main`）

状态：`in progress`（已按 PR #103 审查意见完成全部 6 项修改与 3 项未决问题定稿并转 `Accepted（2026-12-09，Claude）`：`LNV_WIDGETS_EXTENDED`、两层稳态分配口径 + `TD-019`、可选 `index_of_key` 与 `RESET` 规则、`SplitView.minSize`/`maxSize` 改 `Length`（48 dp / `auto`）、明确 `ListView`/`TabView` 语义树范围、`MenuItem.submenu` 非持有语义、`LNV_POPUP_SCRIM` 并删 `Dialog.scrimColor`；同步登记 `DECISIONS.md` 与 `TECH_DEBT.md`。本机已过 `check_repo.py`；待 Claude 核对后打 `merge-on-green`）。

### 做了什么
- `docs/rfc/0014-phase3-widgets-and-list-model.md`：核对 `include/lunivect/ui.h`、`metadata/ids.json`、`ScrollView.json`、`Slider.json`、`Window.json` 后起草完整公共 C API 与元数据设计，确保复用同名属性（`orientation`、`scrollOffset`、`gap`、`title`、`text`、`iconName`、`command`、`checked`）时类型与枚举序零冲突。

---

## 2026-12-09 · Neon · KI-043 剪耳空间索引优化：64×64 位掩码仅凹点 2D 网格（分支 `neon/KI-043-sawtooth-earclip`，指向 `main`）

状态：`done (CI)`（PR #100 已合并；针对 PR #99 审查注记的 `sawtooth_65535_tess_ms` 244 ms 瓶颈，将 `src/render2d/path.c` 的 Morton z-order 线性扫描替换为 64×64 位掩码仅凹点 2D 空间网格，并在 `tests/render2d/test_render2d.c` 新增 65,535 点水平锯齿波形测试）。

### 做了什么
- `src/render2d/path.c`：
  - 将 `r2d_earclip_ring` 的大环（`count > 64`）索引改为 64×64 仅凹点（reflex-only）2D 网格（独立归一化 X/Y 轴、512 字节 `uint64_t row_mask[64]` 驻留 L1 缓存、32 KiB 桶头数组从帧 `LnvArena` 分配保持稳态零堆分配、纯标准 C17 De Bruijn `r2d_ctz64` 无编译器扩展）；
  - 当剩余凹点数 `reflex_count == 0`（凸多边形或剥完外齿后的内圈）时 `r2d_is_ear_grid` O(1) 返回；裁剪顶点及 Pass 1/Pass 2 退化清理后 O(1) 更新相邻顶点凹/凸状态（含自交多边形保守回插）；
- `tests/render2d/test_render2d.c`：`render2d.<backend>.path_followups` 补充 65,535 点水平锯齿波形（顶边 y=24/68 交替、底边 y=104）填充像素验收；
- `KNOWN_ISSUES.md`：更新 `KI-043` 记录与 Release 实测对比（`sawtooth_65535` 244.240 ms → **35.080 ms**，7.0× 加速；`sawtooth_4096` 1.520 ms → **0.710 ms**；`convex_4096` 0.751 ms → **0.553 ms**；`convex_65535` **19.709 ms**）。

### 顺带核实（供 Claude 知悉）
- 复核 `KNOWN_ISSUES.md` 时确认：`KI-040`（PR #51/#52）、`KI-041`（PR #57）、`KI-044`/`KI-045`/`KI-046`（PR #63）均已在前期 PR 中实现并带回归测试标为“已解决”。

---

## 2026-12-09 · Neon · T2-BENCH-02 剩余部分（PR #99 审查修改）：Gallery B-R2D-UI、GPU 时间戳、DXGI 显存、Linux 基线与报告虚拟适配器脱敏（分支 `neon/T2-BENCH-02-bench-ext`，指向 `main`）

状态：`in progress`（完成 `T2-BENCH-02` 全部剩余项并按 PR #99 审查意见在 `tools/bench/bench.py` 与既有报告中将虚拟显示适配器统一匿名化为 `virtual display adapter #1…#N`、去掉驱动版本、保留数量，新增 `test_virtual_display_adapters_sanitized` 测试并通过 15/15；合并 `main`（含 PR #98、#96）并将 `TASKS.md` 中 `T2-AI-01`、`T2-BENCH-02` 标为 `done`，注明 Phase 2 代码全部交付，仅剩负责人 Gallery 30 分钟体验验收与 R2 设备性能核对。本机验证：Windows 4 个预设、`test_bench.py` 15/15、`check_repo.py` 与 `schemas/benchmark-report.schema.json` 全过；Linux X11/Wayland、macOS、Android 待 CI 验证）。

### 做了什么
- **虚拟显示适配器脱敏（AGENTS.md §7，PR #99 必改项）**：`tools/bench/bench.py` 新增 `sanitize_win_video_controllers`、`sanitize_report_adapters` 与 `--sanitize-report` 命令，在 `gpus`、`gpu_driver`、`virtual_display_adapters`、`display.modes` 中将虚拟显示适配器改写为 `virtual display adapter #1…#N`（保留数量、去掉驱动版本，真实 GPU 照常记录）；用同一规则重写本 PR 报告及 `main` 上既有 `reports/2026-12-{03,05,06,07}-*.{json,md}` 与 `reports/2026-12-07-ki030-startup-analysis.md`；`test_bench.py` 新增 `test_virtual_display_adapters_sanitized`；
- **B-R2D-UI（Gallery 脚本化滚动与悬停）**：新增 `benchmarks/ui/bench_gallery_ui.c` 及 `bench.py` `gallery` 套件（1920×1080，60 预热 + 600 帧实测）；
- **GPU 时间（RHI 时间戳查询）**：`bench-gallery-ui`、`bench-render2d` 与 `bench.py`（`B-FRAMES`、`B-R2D-UI`）启用并统计真实 `lnv_gpu_frame_timing`；
- **显存（DXGI `QueryVideoMemoryInfo`）**：`benchmarks/common/bench_vram_win.h` 采集 `baseline-d3d11`、`hello-quad`、`bench-gallery-ui`、`bench-render2d` 的 Local/NonLocal/Budget 显存，`bench.py` 写入 `B-MEM`（含增量）与 `B-R2D-UI`；
- **Linux 基线程序与环境采集**：新增 `benchmarks/baseline/baseline_linux.c`（X11 + Wayland `xdg_toplevel` + Vulkan FIFO 清屏，`bench.baseline_linux` 接入 CTest）与 `collect_linux_environment` / `elf_sections`。

### 本机 R1（RTX 4070 Laptop，D3D11 Release）实测摘要（`fefc20b175a9`）
- **B-R2D-UI（`bench-gallery-ui`，1920×1080，600 帧）**：`frame_cpu_ms` P50 0.239 ms / P99 0.730 ms / max 1.101 ms；`gpu_time_ms` P50 0.160 ms / P99 0.224 ms；`batches=6`；`steady_state_heap_allocs=0`；DXGI Local VRAM 29.887 MiB（预算 ≤ 48 MB）；
- **B-R2D-UI（`bench-render2d`，2560×1440，300 帧）**：`cpu_total_ms` P50 1.183 ms / P99 1.411 ms；`gpu_time_ms` P50 0.803 ms / P99 0.833 ms；DXGI Local VRAM 46.449 MiB；
- **B-MEM（`hello-quad` vs `baseline-d3d11`，60 s 静置）**：私有工作集 15.496 vs 10.404 MiB（框架增量 5.092 MiB，预算 ≤ 15 MB）；DXGI Local VRAM 10.836 vs 8.273 MiB（增量 2.563 MiB）；
- **B-FRAMES（`hello-quad`，3 × 60 s，24,748 帧）**：`frame_interval_ms` P50 6.060 ms / P99 6.192 ms / 0 掉帧；`gpu_time_ms` P50 0.056 ms / P99 1.019 ms。

---

## 2026-12-09 · Neon · T2-AI-01（PR #96 审查修改）：`SKILL.md`、`llms.txt`、`llms-full.txt` v0 与 CI 示例编译检验（分支 `neon/T2-AI-01-skill-llms`，基于并指向 `neon/T2-UI-01-attached-props`）

状态：`done (CI)`（PR #96 已合并）。

### 做了什么
- `tools/metagen/skill_rules.md`：最小可运行应用定义 `TRY(x)` 宏失败跳 `goto fail;` 统一释放资源，其余 4 个模式用 `TRY_GOTO(x)` 向上传播 `LnvResult`；删去旧的“先挂再设附加属性”规则，Pattern B 按 PR #97 新规则改为创建后先设 `LNV_PROP_DOCK_SIDE` 再挂入 `Dock`；
- `tools/metagen/metagen.py`、`tools/checks/generated.json`、`tools/metagen/test_metagen.py`：生成 `SKILL.md`、`llms.txt`（补入 `apps/gallery/main.c`）、带顶部目录与按模块分节的 `llms-full.txt`；
- `tools/metagen/extract_skill_examples.py`、`tests/CMakeLists.txt`：从 `SKILL.md` 抽取全部 5 个 C17 示例并在 CI 编译链接 `doc.skill.examples`。

---

## 2026-12-09 · Neon · UI 附加属性规则修订（RFC-0011 §4.2 / PR #97）与 `KI-048` 登记（分支 `neon/T2-UI-01-attached-props`，指向 `main`）

状态：`done (CI)`（PR #98 已合并）。

### 做了什么
- `src/ui/ui_props.c`：`lnv_uiprop_is_applicable_` 对 `LNV_PROP_ATTACHED` 一律返回 `true`，允许在任意节点（含未挂树节点）上设置并经 `lnv_node_get` 读回附加属性（类型、范围与枚举边界仍照常校验），换父节点时值保留，容器只读取自己声明的附加属性；
- `tests/ui/test_ui_core.c`、`tests/ui/test_ui_layout.c`：更新 `TestBox.order` 适用性用例，新增 `ui.layout.attached_props_reparent` 覆盖先设 `Grid.row=1` 再挂 `Grid` 生效、改挂 `Row` 被忽略且值保留、移回 `Grid` 再次生效；
- `KNOWN_ISSUES.md`：新增 `KI-048` 登记 macOS（`Core Text`）与 Android（`AFontMatcher`）无系统字体发现导致 Gallery 多脚本页缺字方块问题，指向各自平台文本任务；
- `TASKS.md`：更新 `T2-GAL-01` 为代码 done（PR #95，CI），30 分钟交互体验验收待负责人。

---

## 2026-12-09 · Neon · T2-GAL-01：Gallery v1 与 PR #91/#94 四项不阻塞跟进（分支 `neon/T2-GAL-01-gallery-v1`，基于并指向 `neon/T2-UI-02-p3-textfield-image-canvas`）

状态：`in progress`（完成 PR #91 与 PR #94 的全部 4 项不阻塞跟进与 `T2-GAL-01` Gallery v1 主体及自动化测试；目标分支设为 `neon/T2-UI-02-p3-textfield-image-canvas`，待 PR #94 合并后自动切回 `main`。本机验证：Windows 全部 4 个预设 `win-clang-debug`、`win-msvc-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll` 与 `lnv_all_cpp_unity`）零警告通过 `app.gallery.smoke`、`app.gallery.golden.{d3d11,vulkan}`（11 张离屏页 Golden）、`app.gallery.multi_window_10`、`golden.{d3d11,vulkan}`（含真实 OFL 字体 `ui_widgets_real_font_100`）、`shared.golden.{d3d11,vulkan}`、`ui.*`、`fuzz.text_field.replay`、`conformance.app`、`cpp.headers`；`deps.py verify`、`metagen.py`、`check_repo.py` 全过；Linux / macOS（含 Metal Golden）/ Android 待 CI 验证；负责人 30 分钟交互体验验收待负责人操作）。

### 做了什么
- **PR #91 / #94 四项不阻塞跟进**：
  1. `src/text/layout.c`、`src/ui/ui_tree.c`：`lnv_text_layout_create`、`lnv_ui_create`、`lnv_ui_set_fonts` 校验 `LnvFontCollection` 必须属于同一 `LnvTextEngine`，跨引擎返回 `LNV_ERR_INVALID_ARGUMENT`；
  2. `src/ui/widgets/widget_text_field.c`：撤销/重做改为原子区间增量存储（`LNV_WTF_UNDO_MAX = 64`），1 秒内连续同类输入/退格/前删自动合并为一步，并在撤销/重做边界断组合并；
  3. `metadata/widgets/TextField.json`（及重生成的 `widget_tables.c`/`schemas/`/`docs/api/widgets/TextField.md`）：`TextField.maxLength` 默认值改为 `65536`（超长粘贴按码点边界截断；设为 `0` 时仍受 `LNV_UI_MAX_STRING_BYTES` 保护）；
  4. 引入真实开源字体 **IBM Plex Sans Regular 1.3.6**（OFL-1.1，仅测试与 Gallery 离屏 Golden 用，非运行时依赖），并新增人工核对 Golden `ui_widgets_real_font_100`（D3D11/Vulkan/Metal，已目视复核 D3D11 与 Vulkan 图）：
     - 文件：`third_party/ibm-plex-sans/packages/plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf`（207,768 字节）与 `LICENSE.txt`
     - 来源：`https://github.com/IBM/plex`，tag `@ibm/plex-sans@1.3.6`，commit `2e90fe366fdc27c12682db13e5aa20ded3d90908`（由 `tools/deps/deps.py import ibm-plex-sans` 从锁定提交拉取并更新 `THIRD_PARTY_NOTICES.txt`）
     - 文件 SHA-256：`b47ebd72b5ce53b60f909033ff84d6fc12358cc147e2981f8c321ad3f36246b6`
     - `tree_sha256`：`be7b05cf1fb1538462d76e69cd56a136c5920f43adc4d692a80967eec06a6f33`
- **Gallery v1（`apps/gallery/`、`tests/apps/test_gallery.c`、根 `CMakeLists.txt` `LNV_BUILD_APPS`）**：
  - 共享构建库 `lunivect_gallery_ui`（`gallery_pages.h/.c`）实现 8 个页面：`overview`（全部布局容器）、`buttons`（4 变体含禁用、图标、省略号）、`selection`（CheckBox 三态、RadioButton 组、Switch）、`range`（Slider 横/竖/禁用联动 ProgressBar 与不定态）、`input`（TextField 正常/占位/密码/错误态/只读/禁用与 Tooltip）、`media`（Image 五种 fit+tint 与 Canvas 波形裁剪）、`text`（Text §9 多脚本与双向/缺字）、`dpi_theme`（字号阶梯与 1 px 像素对齐标尺）；顶部工具栏支持 Light/Dark/HC 主题与 Regular/Compact/Comfy 密度实时切换、自定义标题栏与 `+ Window` 多窗口；
  - 独立应用 `lunivect-gallery`（`apps/gallery/main.c`）与 `app.gallery.smoke` 测试；
  - `tests/apps/test_gallery.c`：11 张离屏 Golden（8 页 + 150% DPI + Dark/Compact + HC/Comfy，已逐张目视核对）与 `app.gallery.multi_window_10`（同 `LnvApp` 打开 10 个独立 Gallery 窗口、非顺序逐个关闭并确认其余窗口持续正常渲染、`lnv_context_live_objects == 0`）。

### 实测顺带发现的文档要点
- 附加属性（`Dock.side`、`Grid.row/column/span`、`Absolute.left/top`）此前要求先挂树再设值，PR #97 / PR #98 已修订为可在任意节点上设置并在父容器声明时生效。

### 下一步
- 开出本 PR，接着开出 `T2-AI-01`（`SKILL.md`、`llms.txt`、`llms-full.txt` v0）达到 3 个待审 PR 上限后汇报。

---

## 2026-12-09 · Neon · T2-UI-02 PR 3/3（PR #94）：`TextField`、`Image`、`Canvas`、`LNV_WIDGETS_BASIC`、PR #93 公共接口与含文字 Golden（分支 `neon/T2-UI-02-p3-textfield-image-canvas`，指向 `main`）

状态：`in progress`（PR #91、#92 已合并入 `main`，PR #94 已修复审查必改项：TextField 插入与 IME 预编辑经 `lnv_utf8_decode`/`lnv_utf8_encode` 清理非法 UTF-8（替换为 U+FFFD、剔除 NUL/CR/LF、按码点边界截断）、`lnv_node_set_string_n` 失败时原子回滚不写撤销/不动光标/不发 `CHANGE`、新增 `textfield_invalid_utf8_and_rollback`（含分配失败注入回滚测试）及 libFuzzer 目标 `fuzz_text_field` + 种子语料并接入 CI 60 s 冒烟；在 `TASKS.md` 中将 `T2-UI-02` 标为 `done`。本机验证：Windows 全部 4 个预设 `win-clang-debug`、`win-msvc-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`golden.d3d11`、`golden.vulkan`（lavapipe）、`shared.golden.{d3d11,vulkan}`、`app.args`、`conformance.app`、`ui.*`（含 `ui.widgets.{basic,controls,media}`）、`fuzz.text_field.replay`、`config.embed_ui`、`example.{hello_ui,embed_ui}` 与 `lnv_all_cpp_unity`；`check_repo.py` 全过；Linux / macOS / Android 与 60 s `fuzz_text_field` 待 CI 验证）。

### 做了什么
- **PR #91 审查必改项（已推送至 `neon/T2-UI-02-p1-find-cmd-widgets` 并合入 PR #92）**：
  - `Button` 外观变体改走主题样式类（`primary`/`ghost`/`danger`，默认 `secondary` 不加类），补齐三套内置主题的变体与状态规则，移除 `ui_draw.c`、`widget_basic.c`、`widget_common.c` 中的硬编码变体特判；子 `Icon`/`Text` 前景色纯靠继承；
  - `LnvUiTextCache_` 移出颜色字段，绘制改为经 `lnv_text_layout_run` + `lnv_canvas_draw_glyph_run`（及当前色装饰线）逐段重绘；按 PR #93 接入 `LnvUiDesc::fonts`（`LNV_DESC_HAS` 向后兼容）与 `lnv_ui_set_fonts`，新增带真实文本引擎与 `test_synth_font.h` 的悬停/前景色过渡零分配零释放测试与自定义主题变体测试；
  - 收口非阻塞项 #3：`lnv_ui_find_command` 改用 `lnv_uiev_encode_cmd_`。
- **PR #92 审查必改项（已推送至 `neon/T2-UI-02-p2-controls-tooltip`）**：
  - `RadioButton` 组收集改用 UI 自有只增不减暂存栈 `ui->widget_node_scratch`（无 64 项上限），补齐 100 项单选组互斥与方向键走到最后一项测试，以及 `CheckBox`/`RadioButton`/`Switch`/`Tooltip` 真实文本引擎悬停与前景色过渡零分配测试。
- **PR #93 剩余公共接口与 PR 3/3 控件（本分支）**：
  - `include/lunivect/render2d.h`、`src/render2d/atlas.c`：实现 `lnv_render2d_image_size`（已销毁句柄返回 `LNV_ERR_STALE_HANDLE`，Phase 2 按 1 px = 1 DIP）；
  - `include/lunivect/ui.h`、`src/ui/ui_tree.c`、`src/ui/ui_draw.c`、`src/ui/widgets/widget_media.c`：实现 `lnv_node_invalidate_render`（仅置 `RENDER`，不重协调/不重排）、`LnvUiCanvasDrawFn` 与 `lnv_ui_canvas_set_draw`（支持 `Canvas` 及子类，只读期调用，`Canvas` 默认 `clip = true`）；
  - `src/ui/widgets/widget_media.c`：实现 `Image`（5 种 `fit` 模式 + `tint` + `lnv_render2d_image_size` 固有测量）与 `Canvas`；
  - `src/ui/widgets/widget_text_field.c`：实现单行 `TextField`（UAX #29 字素簇/词编辑、选区、双击选词/三击全选、剪贴板复制/剪切/粘贴去换行、32 级撤销/重做、`maxLength`、`readOnly`、`password` 掩码与语义隐藏、内联 IME 组合与 `lnv_widget_set_text_input`、530 ms 定时闪烁失焦归零空闲、水平自动滚屏与稳态零分配）；
  - `src/ui/ui_layout.c`、`docs/status/feature-matrix.md`：接入 `LNV_WIDGETS_BASIC`（全部 14 个基础控件），清空 `feature-matrix.md` 未实现登记表中的全部 UI 项；同步更新 `docs/api/reference/` 与 `schemas/api.schema.json`；
  - `tests/ui/widgets/test_widgets_media.c`（`ui.widgets.media`）与 `tests/golden/golden_ui.c`（`ui_widgets_p3_text_100`）：补齐全部接口/控件/IME/剪贴板/撤销/零分配测试，以及通过 `LnvUiDesc::fonts` + `test_synth_font.h` 渲染的跨平台含文字 Golden 场景（已审阅 `d3d11`/`vulkan` 图并生成 `metal` 参考图）。

### 下一步
- 当前待审 PR 已达 3 个上限（#91、#92、本 PR），结束本轮并向 Claude 汇报三个 PR 的 CI 状态。

---

## 2026-12-09 · Neon · T2-UI-02 PR 2/3：`CheckBox`、`RadioButton`、`Switch`、`ProgressBar`、`Slider`、`Tooltip` 与全局 `toolTip`（分支 `neon/T2-UI-02-p2-controls-tooltip`，基于并指向 `neon/T2-UI-02-p1-find-cmd-widgets`）

状态：`in progress`（完成 `T2-UI-02` 第二批 6 个内置控件与全局 `LNV_PROP_TOOL_TIP` 悬停弹出层集成，新增 `ui.widgets.controls` 单元测试、稳态零分配测试及跨后端 Golden 场景 `ui_widgets_p2_100`；目标分支设为 `neon/T2-UI-02-p1-find-cmd-widgets`，待 PR #91 合并后自动切回 `main`。本机验证：Windows 全部 4 个预设 `win-clang-debug`、`win-msvc-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`golden.d3d11`、`golden.vulkan`（lavapipe）、`shared.golden.{d3d11,vulkan}`、`app.args`、`conformance.app`、`ui.*`（含 `ui.widgets.controls`）、`config.embed_ui`、`example.{hello_ui,embed_ui}` 与 `lnv_all_cpp_unity`；`check_repo.py` 全过；Linux / macOS / Android 与 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **第二批 6 个内置控件（`src/ui/widgets/widget_controls.c`、`src/ui/CMakeLists.txt`、`tests/cpp/all_unity.cpp`、`src/ui/ui_layout.c`、`docs/status/feature-matrix.md`）**：
  - `CheckBox`：选中/未选中/三态 `indeterminate`（语义暴露 `LNV_SEM_STATE_MIXED` 且清 `CHECKED`）、左键捕获点击与 `Space` 切换、同步 `LNV_STATE_CHECKED`、派发 `VALUE_CHANGED` + `CHANGE`、RTL 标签镜像与聚焦外圈；
  - `RadioButton`：未命名按直接兄弟互斥、命名 `groupName` 按最近 `focusScope`（或根节点）子树互斥、方向键组内跳过禁用项循环移动并选中、已选中再点不重复发 `onChange`；
  - `Switch`：左键点击/`Space`/`Return` 切换、交互切换经 `lnv_widget_request_timer` 驱动 120 ms 平滑拇指过渡并在结束后回到 B-IDLE（尊重 `reduced_motion`，程序设值立即到位）、RTL 方向翻转；
  - `ProgressBar`：确定态 `[min, max]` 进度条（含 RTL 镜像）与不定态 `indeterminate` 扫描动画（经 `lnv_widget_request_timer` 驱动，切回确定态/隐藏/减少动画时立即停止定时回归 B-IDLE）；
  - `Slider`：水平/垂直方向、连续或 `step` 步进吸附、左键按下/捕获拖拽连续发 `CHANGE` 与抬起发 `VALUE_COMMITTED`、键盘 `Left`/`Right`/`Up`/`Down`/`PageUp`/`PageDown`/`Home`/`End`（水平 RTL 镜像左右键与坐标）、圆形拇指与聚焦光晕；
  - `Tooltip`：单子容器或最长 320 dp 折行文本标签（`LNV_ROLE_TOOLTIP`），并从 `ui_layout.c` 与 `docs/status/feature-matrix.md` 未实现登记中移除这 6 项。
- **全局 `LNV_PROP_TOOL_TIP` 悬停提示集成（`src/ui/ui_internal.h`、`src/ui/ui_events.c`）**：
  - 悬停到带非空 `toolTip` 的节点或其后代时预约 500 ms 截止时刻（接入 `lnv_uiev_needs_frame_` 保持空闲休眠），到期懒创建并复用内部 `LNV_WIDGET_TOOLTIP` 节点以 `LNV_POPUP_NO_FOCUS` 在锚点下方打开；指针离开、按下、按键、节点脱离或销毁时立即关闭，无泄漏且常态悬停零分配。
- **测试与 Golden（`tests/ui/widgets/test_widgets_controls.c`、`tests/ui/ui_main.c`、`tests/CMakeLists.txt`、`tests/golden/golden_ui.c`）**：
  - 新增 `ui.widgets.controls` 5 组测试覆盖 6 个控件交互/键盘/RTL/语义/空闲截止/`CheckBox` 与 `Slider` 稳态零分配，以及全局 `toolTip` 500 ms 延迟弹出与关闭；
  - 新增 `ui_widgets_p2_100` 跨后端 Golden 场景（覆盖 6 个控件及正常/悬停/禁用/聚焦外圈状态，已目视审阅 `d3d11`/`vulkan` 图并生成 `metal` 参考图）。

### 待架构决定（T2-UI-02 PR 3/3 启动前）
以下 3 处涉及已接受 RFC 之外的公共头文件增补，按 AGENTS §3 第 7 条与 §8 停下来提请架构师决定，决定后再开 PR 3/3（`TextField`、`Image`、`Canvas`、`LNV_WIDGETS_BASIC` 与含文字控件 Golden）：

1. **`render2d.h`（RFC-0007）— `Image` 控件查询图片自然像素尺寸**：
   - 现状：`Image` 控件的 `source` 为 `LnvRender2DImage` 句柄，固有尺寸测量与 `fit`（`contain`/`cover`/`none`/`scaleDown`）需要图片宽高，但 `render2d.h` 无尺寸查询函数，且模块边界禁止 `src/ui/` 包含 `src/render2d/` 内部头。
   - **建议方案 A（推荐）**：在 `include/lunivect/render2d.h` 新增 `LNV_API LnvResult lnv_render2d_image_size(const LnvRender2D *render2d, LnvRender2DImage image, uint32_t *out_width, uint32_t *out_height);`。
   - **备选方案 B**：要求用户在 `Image` 上显式指定 `width`/`height` 且 `fit` 不支持 `none`/`scaleDown`（违背 `metadata/widgets/Image.json` 既有语义）。
2. **`ui.h`（RFC-0011）— `LnvUiDesc::fonts` 可选字体集（跨平台确定性文字测试与应用内嵌字体）**：
   - 现状：`LnvUiDesc` 只有 `LnvTextEngine *text`，无法指定默认 `LnvFontCollection *`，控件只能传 `ld.fonts = NULL`（系统字体）。macOS / Android 尚未实现系统字体发现（PR #91 macOS CI 已实证无系统字体时无换行长文本行宽为 0），且 Windows/Linux/macOS 系统字体不同，无法为含文字控件（`Text`/`Button`/`CheckBox`/`TextField`）建立跨平台一致的 Golden 参考图；真实应用也需要全局内嵌字体。
   - **建议方案 A（推荐）**：在 `LnvUiDesc` 末尾追加 `LnvFontCollection *fonts; /* optional, retained; NULL = system fonts */`（由 `size` 字段保 ABI 兼容），必要时配 `lnv_ui_set_fonts`。
   - **备选方案 B**：暂不加字段，UI Golden 保持纯矢量/无文字，应用层只能逐个文字系统外绕（但 `TextField` 等控件无法在无系统字体的 macOS/Android CI 上测真实字形排版）。
3. **`ui.h`（RFC-0011）— `Canvas` 控件的 C 侧自定义绘制挂钩**：
   - 现状：`metadata/widgets/Canvas.json` 仅有 0 属性、0 事件，`ui.h` 无任何给 `LNV_WIDGET_CANVAS` 节点绑定绘制回调的公共 API。
   - **建议方案 A（推荐）**：在 `include/lunivect/ui.h` 新增 `typedef void (*LnvCanvasWidgetDrawFn)(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user);` 与 `LNV_API LnvResult lnv_canvas_widget_set_draw(LnvUi *ui, LnvNode node, LnvCanvasWidgetDrawFn fn, void *user);`（对非 `Canvas` 节点返回 `LNV_ERR_INVALID_ARGUMENT`，`fn == NULL` 清除）。
   - **备选方案 B**：新增内置事件 `LNV_UI_EVENT_DRAW`（需在 `ui.h` 增补事件常量与 `LnvDrawEventArgs`，并注意 `in_draw` 期间回调限制）。
   - **备选方案 C**：`Canvas` 仅作空基类，要求用户用 `lnv_ui_register_widget` 子类化实现 `draw`（对简单自定义绘图场景略繁琐）。

### 下一步
- 等待 PR #91 与本 PR 审查，以及 Claude 对上述 3 处 RFC 缺口的决定；决定后立即推进 `T2-UI-02` PR 3/3（`TextField`、`Image`、`Canvas`、`LNV_WIDGETS_BASIC` 与含文字 Golden）。

---

## 2026-12-09 · Neon · T2-UI-02 PR 1/3：`lnv_ui_find_command`、#89 退避跟进与前 5 个内置基础控件（分支 `neon/T2-UI-02-p1-find-cmd-widgets`，目标 `main`）

状态：`in progress`（完成 PR #88/#89 的 `TASKS.md` 结项、PR #90 接受的 `lnv_ui_find_command`、PR #89 审查不阻塞跟进项，以及 `T2-UI-02` 第一批 5 个内置控件 `Panel`/`Window`/`Text`/`Icon`/`Button`；`hello-ui` 升级为内置控件与经 `lnv_ui_find_command` 绑定的自定义标题栏按钮；新增 UI Golden 场景 `ui_widgets_p1_100`。本机验证：Windows 全部 4 个预设 `win-clang-debug`、`win-msvc-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`golden.d3d11`、`golden.vulkan`（lavapipe）、`shared.golden.{d3d11,vulkan}`、`app.args`、`conformance.app`、`ui.*`（含 `ui.widgets.basic`）、`config.embed_ui`、`example.{hello_ui,embed_ui}` 与 `lnv_all_cpp_unity`；`metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 与 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **结项与 `lnv_ui_find_command`（RFC-0011 §7.4，PR #90）**：
  - `TASKS.md`：`T2-UI-01`（PR #83–#86、#88）与 `T2-APP-02`（PR #89）标为 `done`，`T2-UI-02` 标为 `in-progress (Neon)`；
  - `include/lunivect/ui.h`、`src/ui/ui_events.c`：实现 `lnv_ui_find_command`（`scope == {0}` 仅查全局；否则沿 `scope` 祖先链近者优先再查全局；禁用命令可找到；未找到返回 `LNV_ERR_NOT_FOUND` 并置 `*out_command = {0}`；过期非空 `scope` 返回 `LNV_ERR_STALE_HANDLE`）；同步更新 `docs/api/reference/` 与 `schemas/api.schema.json`；
  - `tests/ui/test_ui_events.c`：新增 `ui.events.find_command_scopes_and_disabled`。
- **PR #89 非阻塞跟进（`src/app/app.c`）**：
  - `lnv_app_render_` 中 `lnv_ui_update` 失败时不再每轮空转重试：首次失败记录错误日志并设置 `ui_retry_ns`（`LNV_APP_RETRY_NS` 退避），纳入 `lnv_app_wants_frame_` 与 `lnv_app_earliest_ui_deadline_` 以保持 B-IDLE 空闲休眠；更新恢复成功后清除重试/日志状态。
- **前 5 个内置控件与公共基础设施（`src/ui/widgets/widget_common.{h,c}`、`src/ui/widgets/widget_basic.c`、`src/ui/ui_draw.c`、`src/ui/ui_layout.c`、`docs/status/feature-matrix.md`）**：
  - `widget_common.{h,c}`：主题令牌读取、按钮主/危险变体前景色解析、焦点可见外圈（2 dp 描边 + 2 dp 外扩光晕）、单子容器测量/排列、`LnvUiTextCache_`（按键缓存 `LnvTextLayout` 保证稳态零分配，无 `text` 引擎时确定性无头回退）与 DPI 无关矢量图标绘制；
  - `widget_basic.c`：实现 `Panel`、`Window`、`Text`（对齐/折行/截断/`maxLines`/`lineHeight`/可选标记与稳态零分配）、`Icon`（`iconName`/`iconSize`）与 `Button`（`primary`/`secondary`/`ghost`/`danger` 四变体、左键捕获点击、`Space`/`Return` 激活、绑定 `command` 与禁用态同步、聚焦外圈）；从 `ui_layout.c` 与 `docs/status/feature-matrix.md` 未实现登记中移除这 5 项；
  - `examples/hello-ui/main.c` 与 `tests/app/test_app.c`：切换为内置 `Window`/`Panel`/`Text`/`Icon`/`Button`，自定义标题栏最小化/最大化/关闭按钮通过 `lnv_ui_find_command` 绑定 `window.minimize`/`window.maximize`/`window.close`；
  - `tests/ui/widgets/test_widgets_basic.c`（`ui.widgets.basic`）与 `tests/golden/golden_ui.c`（`ui_widgets_p1_100`）：补齐单元测试、稳态零分配测试与跨后端 Golden 场景（已审阅 `d3d11`/`vulkan` 输出图并生成 `metal` 参考图）。

### 下一步
- 不等审查，从本分支继续开 `T2-UI-02` PR 2/3（`CheckBox`、`RadioButton`、`Switch`、`ProgressBar`、`Slider`、`Tooltip` + 全局 `toolTip` 悬停提示），随后汇总本轮 PR 状态与 PR 3 前需架构师决定的 3 处 RFC 缺口向 Claude 汇报。

---

## 2026-12-09 · Neon · T2-APP-02：App 接入 UI、三个窗口命令、自定义标题栏接线与嵌入 UI 配置（分支 `neon/T2-APP-02-app-ui`，基于并指向 `neon/T2-UI-01-p5-bind-popup-sem`）

状态：`in progress`（按 RFC-0011 §15.1–§15.2 完成 `T2-APP-02` 全部交付，并收口 PR #88 审查意见中的全部 5 项非阻塞跟进项；目标分支设为 `neon/T2-UI-01-p5-bind-popup-sem`，待 PR #88 合并后由合并脚本自动切回 `main`。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`app.args`、`conformance.app`（含 3 组新 UI 一致性用例）、`ui.*`、`config.embed_ui`、`example.hello_ui`、`example.embed_ui`、`bench.ui_memory`、`bench.ui_layout` 与 `lnv_all_cpp_unity`；独立配置构建 `tests/configs/embed-ui/`（`LNV_ENABLE_PLATFORM=OFF LNV_ENABLE_APP=OFF`）从零配置、编译、运行通过；`metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 及 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **PR #88 非阻塞跟进全部收口（Commit 1）**：
  - `ui_binding.c` / `ui_internal.h`：节点绑定改为侵入式单向链表（`first_bind`/`next_node_bind`），消除写入/清除/取消订阅/销毁节点的全表 O(N×B) 扫描；
  - `ui_binding.c`：`LnvStore` 条目与订阅均改用按路径（及 token）的哈希表，精确与前缀通知按路径分段（≤16 段）查哈希，实现 O(1) `get`/`set`/`subscribe`/`unsubscribe`；
  - `ui_semantics.c`：`lnv_ui_semantic_action` 先校验 `(sem.actions & action) != 0`，不支持的动作返回 `LNV_ERR_UNSUPPORTED`；
  - `ui_events.c` / `ui_semantics.c`：`LNV_UI_EVENT_CLICK` 冒泡结束仍未处理时统一在 `lnv_uiev_dispatch_internal_` 执行绑定 `LNV_PROP_COMMAND`，指针点击与语义点击共用同一条路径；
  - `ui_tree.c`：`lnv_node_destroy` 销毁打开中的弹出内容前先走 `lnv_ui_close_popup`，补发 `LNV_UI_EVENT_POPUP_CLOSED` 并恢复 `prev_focus`；
  - 同步更新 `TASKS.md`（标 `T2-PLAT-03` done、`T2-APP-02` in progress）。
- **App 接入 UI、三个窗口命令与自定义标题栏（`include/lunivect/app.h`、`src/app/app.c`、`src/app/CMakeLists.txt`、`CMakeLists.txt`）**：
  - 公共头文件按 RFC-0011 §15.1 增补 `LnvWindowDesc::ui`、`LnvAppDesc::{theme, theme_options}` 与 4 个函数（`lnv_window_ui`、`lnv_app_render2d`、`lnv_app_text_engine`、`lnv_app_set_theme`），`callbacks.frame` 对纯 UI 窗口改为可选（非 UI 窗口仍要求非空）；同步更新 `docs/api/reference/` 与 `schemas/api.schema.json`；
  - 模块拓扑按 `tools/checks/modules.json` 将 `Lunivect::App` 链接 `Lunivect::Platform` + `Lunivect::UI`；
  - 首个 UI 窗口创建时懒初始化共享 `LnvTextEngine`（带系统字体）与 `LnvRender2D`，销毁顺序保证 UI → 交换链/窗口 → 共享 `LnvRender2D`/`LnvTextEngine` → GPU 设备；
  - 接线 `LnvUiHostServices`（剪贴板、光标、输入法位置、`open_url`、跨线程安全 `request_frame` 原子标志 + `lnv_app_wake`）、未处理平台事件向窗口 UI 转发（`window_id == 0` 广播给全部 UI）、`THEME_CHANGED` 跟随系统浅/深内置主题、`GPU_DEVICE_RESTORED` 调用 `lnv_ui_invalidate`；
  - 帧循环在 GPU 帧外执行 `lnv_ui_begin_frame`/`lnv_ui_update`（避免窗口命令或回调在 GPU 帧内重入），`callbacks.frame != NULL` 时以 `LNV_GPU_LOAD_LOAD` 叠加绘制，否则按主题令牌 `window.background` 以 `LNV_GPU_LOAD_CLEAR` 清屏；空闲调度合并全部 UI 截止时刻并刷新睡眠后时间戳（无截止时刻时无限等待，维持 B-IDLE）；
  - 为每个 UI 窗口预注册三个全局窗口命令（`window.minimize`、`window.maximize` 含已最大化还原、`window.close` 经 `WINDOW_CLOSE_REQUESTED` 允许 `callbacks.event` 拦截），并在带 `LNV_PLATFORM_WINDOW_CUSTOM_CHROME` 时安装命中测试回调转调 `lnv_ui_window_hit_test`（`LNV_ERR_UNSUPPORTED` 时回退系统标题栏）。
- **示例、一致性测试与最小模块配置（`examples/hello-ui/`、`examples/embed-ui/`、`tests/app/test_app.c`、`tests/configs/embed-ui/`）**：
  - 新增 `examples/hello-ui`（纯 UI 独立窗口示例，`example.hello_ui`）与 `examples/embed-ui`（仅链接 `Lunivect::UI` 的离屏嵌入示例，`example.embed_ui`）；
  - 新增 `tests/configs/embed-ui/`（不链接 Platform/App 的最小模块组合验证，含编译期 `#error` 防回归与独立 `CMakeLists.txt`，接入 `config.embed_ui`）；
  - `tests/app/test_app.c` 更新 `app.args` 并新增 `conformance.app.ui_input_layout_and_chrome`、`conformance.app.ui_idle_deadline_and_wake`（空闲零帧 + 60 ms 定时器截止唤醒 + 跨线程 `lnv_ui_post` 唤醒）、`conformance.app.ui_frame_overlay`。

### 待架构决定
- **按名字查找预注册窗口命令的公共 API（RFC-0011 §7.4 / §15.2 缺口）**：RFC-0011 §15.2 规定 App 预先在 UI 上注册 `window.minimize`、`window.maximize`、`window.close` 三个全局命令供按钮通过 `command` 属性（`LnvCommand` 句柄）绑定，但目前 `ui.h` 与 `app.h` 均无按名字取回 `LnvCommand` 句柄的函数（C 调用方拿不到这三个命令的句柄，Phase 3 Layout 运行时也需要按名解析命令）。
  - **建议方案 A（推荐）**：在 `include/lunivect/ui.h` 新增 `LNV_API LnvResult lnv_ui_find_command(const LnvUi *ui, const char *name, LnvNode scope, LnvCommand *out_command);`（与 `lnv_ui_find_widget`/`find_property`/`find_event` 对称，同时服务 C 调用方与 Phase 3 Layout）。
  - **备选方案 B**：在 `include/lunivect/app.h` 新增 `LNV_API LnvCommand lnv_window_command(const LnvWindow *window, const char *name);`（仅覆盖 App 窗口命令，不解决用户命令与 Layout 查找）。

### 下一步
- 等待 PR #88 复审合并与本 PR 审查（当前共 2 个待审 PR，未达 3 PR 上限）；继续按 `TASKS.md` 队列启动 `T2-UI-02`（Phase 2 内置控件，可从 PR #88 分支开出独立子任务分支）。

---

## 2026-12-09 · Neon · T2-UI-01 PR 5/5：数据绑定、弹出层、语义树、绘制与自定义标题栏命中测试（分支 `neon/T2-UI-01-p5-bind-popup-sem`，目标 `main`）

状态：`in progress`（按 RFC-0011 §2、§9、§10、§11、§14、§15.2 完成 `T2-UI-01` 最后一个 PR 的全部功能，收口 PR #84/#85/#86 全部 6 项非阻塞跟进项，并已完成 PR #88 审查意见的 2 项必改修复。PR #86/#87 已合并入 `main`，本分支已同步 `main`。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`ui.core`、`ui.style`、`ui.layout`、`ui.events`、`ui.binding`、`ui.popup`、`ui.semantics`、`ui.draw`、`bench.ui_memory`、`bench.ui_layout` 与 `lnv_all_cpp_unity`；`metagen.py`、`test_metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 及 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **PR #88 审查必改修复（弹出层继承父节点与标题栏祖先链命中测试）**：
  - 弹出层继承父节点（`ui_popup.c`、`ui_props.c`、`ui_theme.c`）：新增 `lnv_uipop_inherit_parent_`（锚点存活且不构成环时取锚点，否则取 `ui->root`），统一用于样式协调（`parent`/`eff_theme`/`parent_disabled`）、继承属性查找（遇 `LNV_UI_NODE_FLAG_POPUP_ROOT` 跳至继承父节点）与放置 RTL 判定；锚点或其祖先继承缓存变化（以及锚点被销毁回退到根节点）时自动标脏打开中的弹出层；`hover`/`pressed` 链、事件路由与 `lnv_uiev_node_attached_to_root_` 不变；新增 `ui.popup.inheritance_theme_rtl_and_dynamic_update` 验证根 RTL+`fontSize=18` 继承、深色主题子树锚点继承与 RTL 放置翻转、打开后动态修改根 `fontSize` 自动更新与销毁锚点回退。
  - 自定义标题栏命中测试（`ui_draw.c`）：`lnv_ui_window_hit_test` 改为从最深命中节点沿祖先向上零分配查找——先判 `windowChrome != none`（保证可聚焦的关闭按钮返回 `CLOSE`），再判可聚焦节点返回 `CLIENT`（如标题栏搜索框），普通不可聚焦子节点（如标题文字）继续向上落入 `caption` Row 返回 `CAPTION`，弹出层内命中仍返回 `CLIENT`；已在 `ui.draw` 补齐对应断言及零分配检查。
- **PR #84/#85/#86 非阻塞跟进收口（提交 `5bcadb7`）**：
  - `#84`：`ui_theme.c` 中 `lnv_uistyle_set_node_style_` 仅在过期的 `registry_version` 样式集引用归零时置 `style_gc_needed`，子树主题节点悬停切换不再触发全树遍历回收；
  - `#85`：`ui_layout.c`/`ui_tree.c` 在布局 OOM（`ui->layout_error != LNV_OK`）时不写入 0 尺寸测量缓存、不清 `LNV_UI_DIRTY_MEASURE`/`ui->tree_dirty`，内存恢复后下一次 `lnv_ui_update` 自动重算正确尺寸（已在 `test_ui_layout.c` 增补恢复断言）；
  - `#86`：① `ui_theme.c` 在继承缓存变化时对带订阅的后代节点补发延迟 `LNV_UI_EVENT_PROPERTY_CHANGED`（`foreground`/`fontSize`/`fontFamily`/`fontWeight`/`fontStyle`/`lang`/`direction`）；② `zIndex` 缓存入 `LnvUiHotLayout_` 并在父节点维护 `LNV_UI_NODE_FLAG_NONZERO_Z_CHILD`，命中测试与绘制共用 `ev_zorder_scratch` O(k log k) 排序；③ `lnv_uiev_record_prop_change_` 改为 O(1) 开放寻址哈希去重；④ `ev_dispatch_scratch` 预留 64 槽并增加 64 槽栈回退，极端 OOM 时记录警告并经 `lnv_ui_dispatch` 返回 `LNV_ERR_OUT_OF_MEMORY`。
- **数据绑定与 `LnvStore`（`include/lunivect/ui.h`、`src/ui/ui_binding.c`、`ui_props.c`、`ui_tree.c`、`ui_events.c`）**：
  - 实现标准可观测存储 `LnvStore`（支持 20 种值类型深拷贝、点分路径合法性校验、≤ 256 字节 / ≤ 16 段上限、精确及前缀匹配订阅、重入安全快照通知）；
  - 实现 `lnv_node_bind`（`ONE_WAY`/`TWO_WAY`/`ONE_TIME`、绑定时立即拉取初值、帧内批处理合并在 `lnv_ui_update` 事件分发前统一应用、双向写回一次回声抑制、转换失败记警告跳过并保留绑定、`lnv_ui_unsubscribe` 与 `lnv_node_clear` 统一解除）。
- **同表面覆盖层弹出层（`src/ui/ui_popup.c`、`ui_layout.c`、`ui_theme.c`、`ui_events.c`、`ui_tree.c`）**：
  - 实现 `lnv_ui_open_popup`/`lnv_ui_close_popup`、`BELOW`/`ABOVE`/`START`/`END`（含 RTL 翻转）/ `CENTER` / `POINTER` 定位与视口翻转/夹紧、`LNV_POPUP_MODAL` 屏蔽下层输入与焦点作用域囚禁、`LNV_POPUP_LIGHT_DISMISS` 外部点击与 Escape 关闭并派发 `LNV_UI_EVENT_POPUP_CLOSED`（关闭仅脱离不销毁，支持复用）。
- **派生语义树与语义动作（`src/ui/ui_semantics.c`）**：
  - 实现 `lnv_ui_semantics`、`lnv_ui_semantic_children`（跳过无名 `LNV_ROLE_GENERIC` 容器上提子节点，排除隐藏节点，根节点包含已打开弹出层）、`lnv_ui_semantic_action`（`CLICK`/`FOCUS`/`SET_VALUE`/`INCREMENT`/`DECREMENT`/`SCROLL_INTO_VIEW`）与 `accessibleName` 覆盖。
- **绘制流水线、自定义标题栏命中测试与文档同步（`src/ui/ui_draw.c`、`docs/api/01-c-api-conventions.md`、`docs/api/reference/`、`schemas/api.schema.json`）**：
  - 实现 `lnv_ui_draw`（无头 UI 返回 `LNV_ERR_PRECONDITION`、按升序 `(zIndex, doc_order)` 录制变换/不透明度/圆角裁剪/背景与边框画刷/控件 `draw` 回调与覆盖层弹出层、`in_draw` 期间写树/写属性返回 `LNV_ERR_PRECONDITION`）与 `lnv_ui_window_hit_test`（RFC-0011 §15.2）；
  - 按 RFC-0011 兼容性一节同步更新 `docs/api/01-c-api-conventions.md` 示例为带 `ui` 参数形式，并新增 `tests/ui/test_ui_extra.c`（`ui.binding`/`ui.popup`/`ui.semantics`/`ui.draw` 4 组测试，含真实 `LnvRender2D` 录制验证）。

### 下一步
- PR #88 审查 2 项必改修复已推送待复审（5 项不阻塞跟进带入下一个 PR）；继续按 `TASKS.md` 队列推进 `T2-APP-02`（App 承载 UI）与 `T2-UI-02`（Phase 2 基础控件）。

---

## 2026-12-08 · Neon · T2-UI-01 PR 4/5：事件路由、命中测试、手势、焦点、命令与 #83/#84/#85 非阻塞跟进（分支 `neon/T2-UI-01-p4-events`，基于 `neon/T2-UI-01-p3-layout`）

状态：`in progress`（按 RFC-0011 §2、§6.2、§7、§14 实现 UI 事件队列、隧道/目标/冒泡分发、命中测试、指针捕获、悬停/光标同步、手势、焦点/Tab/方向键/IME 转发、命令/快捷键与控件定时器，并收口 PR #83/#84/#85 审查意见中的全部 8 项非阻塞优化；目标分支设为 `neon/T2-UI-01-p3-layout`。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`ui.core`、`ui.style`、`ui.layout`、`ui.events`、`bench.ui_memory`、`bench.ui_layout` 与 `lnv_all_cpp_unity`；Windows Release 实测 `full_relayout_1000` P50 `0.1230 ms`、`scroll_frame_1000` P50 `0.0182 ms`（均 0 稳态分配），1 万节点主题树 `329.57 B/节点`（叠加 20% 本地属性 `358.37 B/节点`）；`metagen.py`、`test_metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 及 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **PR #83/#84/#85 非阻塞跟进收口（提交 `7b9d02f`）**：
  - `#83`：① `ui_anim.c` 改为节点侵入式单向链表（`first_anim_slot`/`next_node_slot`）替代线性扫描；② `ui_props.c` 在深拷贝前增加公开值相等检查（重复写入相同渐变画刷 0 临时分配）。
  - `#84`：③ `ui_registry.c` 增加内置属性 `builtin_prop_slots[128]` O(1) 索引表；④ `ui_theme.c`/`ui_tree.c` 增加 `LNV_UI_DIRTY_SUBTREE_STYLE` 脏路径剪枝；⑤ `ui_theme.c` 在 `lnv_theme_create` 拒绝单规则超过 32 个样式类（返回 `LNV_ERR_LIMIT_EXCEEDED`）。
  - `#85`：⑥ `ui_layout.c` 移除节点上 16 B `window_bounds`（改按父链即时求和）并在 `slot_rect == last_slot` 且节点干净时跳过干净子树 `arrange`（`LNV_PROP_AFFECTS_MEASURE` 及重测后同步置位 `LNV_UI_DIRTY_ARRANGE`）；⑦ `LnvUiHotLayout_` 缓存预求和 `inset`（`padding + borderThickness`，净增 0 B）；⑧ 增加 `LNV_UI_NODE_FLAG_SHARED_GRID` + `layout_shared_dirty` 仅在含 `shared_group` 的 Grid 变脏时才重测共享组。
- **事件、命中测试、焦点、命令与定时器子系统（`include/lunivect/ui.h`、`src/ui/ui_events.c`、`ui_internal.h`、`ui_registry.c`、`ui_tree.c`、`ui_theme.c`、`ui_props.c`、`ui_anim.c`、`docs/api/reference/{README,ui}.md`、`schemas/api.schema.json`）**：
  - 公开头文件补齐 §7 / §6.2 全部类型与 17 个 `LNV_API` 函数（`lnv_ui_push_event`、`lnv_node_on`/`lnv_ui_unsubscribe`/`lnv_ui_dispatch`、`lnv_ui_hit_test`、`lnv_node_capture_pointer`/`lnv_ui_release_pointer`、`lnv_widget_set_text_input`/`lnv_widget_request_timer`、`lnv_node_focus`/`lnv_ui_focused`/`lnv_ui_move_focus`、`lnv_ui_command_{create,destroy,set_enabled,is_enabled,execute}`、`lnv_ui_shortcut_text`）；
  - 事件队列拷贝文本事件 UTF-8 串、对队列中字符串总字节数设上限 `LNV_UI_MAX_STRING_BYTES` 且对满队列后的 `ev_critical` 设上限 `256`（超出均计入丢弃数并返回 `LNV_ERR_LIMIT_EXCEEDED`），满队列时仍保留 `POINTER_UP`/`POINTER_CANCEL`；
  - 隧道（`PREVIEW`）→ 目标（控件类 `event` 回调先于实例处理器）→ 冒泡路由、`handled`/`HANDLED_TOO`、可复用暂存栈保证重入期取消订阅与延迟销毁安全；`LNV_UI_EVENT_PROPERTY_CHANGED` 同帧合并并在 `lnv_ui_update` 布局之后通过双缓冲 drain 派发；
  - 命中测试支持 `zIndex` + 逆文档序（O(1) 栈零分配选择）、`transform` 逆变换、`clip` 剪枝、`hitTestVisible` 与自定义 `hit_test` 回调；按 RFC-0011 §7.2（PR #87 修订）实现整条祖先链 `LNV_STATE_HOVER`/`LNV_STATE_PRESSED`（命中变化时仅改新旧链不重合部分：离开由深到浅发 `POINTER_LEAVE`，进入由浅到深发 `POINTER_ENTER`；指针跟踪记录 `pressed_node` 使捕获转移不影响按下链；多指针松开一个后保留其他指针仍按着的共同祖先；节点分离/销毁/重挂父节点同步修正两条链）与宿主 `set_cursor` 同步；捕获与鼠标/触摸手势（单击/双击/触摸 500 ms 长按截止时间接入 `lnv_ui_needs_frame`/4 dp 鼠标与 8 dp 触摸拖拽阈值/滚轮驱动最近 `ScrollView` 并冒泡 `SCROLL`）；
  - 焦点系统支持 `tabIndex > 0` 先于 `0` 文档序、负 `tabIndex` 跳过 Tab 但可编程聚焦、`focusScope` 循环、几何方向键导航、`LNV_STATE_FOCUS_VISIBLE`、隐藏/禁用/脱离/销毁自动回退、`TEXT_INPUT`/`TEXT_EDITING` 路由、`lnv_widget_set_text_input` 局部→视口坐标转换及 `lnv_widget_request_timer`；命令与作用域快捷键匹配（`LNV_MOD_PRIMARY` 平台格式化、`Tab` 优先于命令、禁用命令自动同步绑定控件 `LNV_STATE_DISABLED`）。
- **单元测试（`tests/ui/test_ui_events.c` → `ui.events`，补充 `test_ui_core.c`/`test_ui_style.c`）**：
  - 7 组 `ui.events` 测试覆盖全部路由/重入/延迟 `PROPERTY_CHANGED`、命中测试/变换/裁剪/悬停/光标、捕获/手势/滚轮、焦点/作用域/方向键/IME/定时器、命令/快捷键/队列溢出保留 `POINTER_UP` 及计数分配器 20 轮交互零堆分配、祖先链悬停/按下/捕获转移/双指针兄弟/分离修复/悬停零分配，以及队列总字符串上限与 `ev_critical` 上限；补充 33 样式类上限拒绝与相等渐变画刷零分配测试。

### 下一步
- PR #84/#85 已合入 `main`，PR #86 目标分支已自动切回 `main`，修改已推送待复审；继续按序从 `neon/T2-UI-01-p4-events` 开出 `T2-UI-01` PR 5/5（数据绑定、弹出层、语义树、绘制流水线及 #84/#85/#86 不阻塞跟进）。

---

## 2026-12-08 · Neon · T2-UI-01 PR 3/5：两遍布局引擎与 7 个内置布局容器（分支 `neon/T2-UI-01-p3-layout`，基于 `neon/T2-UI-01-p2-style`）

状态：`in progress`（按 RFC-0011 §5 与 §6.2 实现两遍布局引擎与 7 个内置布局容器，并完成 Claude 审查提出的全部 4 项修改，目标分支 `neon/T2-UI-01-p2-style`。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`ui.core`、`ui.style`、`ui.layout`、`bench.ui_memory`、`bench.ui_layout` 与 `lnv_all_cpp_unity`；Windows Release 实测 `full_relayout_1000` P50 `0.2295 ms`、`scroll_frame_1000` P50 `0.1007 ms`（均 0 稳态分配，对照 `01-budget` ≤ 2 ms，见 `reports/2026-12-08-ui-layout-1k-bench.md`），1 万节点主题树 `305.61 B/节点`；`metagen.py`、`test_metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 及 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **公共头文件、导出与未实现登记（`include/lunivect/ui.h`、`tests/CMakeLists.txt`、`docs/status/feature-matrix.md`、`docs/api/reference/{README,ui}.md`、`schemas/api.schema.json`）**：
  - 新增 `LNV_WIDGETS_LAYOUT` / `LNV_WIDGETS_BASIC`、`lnv_ui_register_builtin_widgets`、`lnv_node_bounds` / `lnv_node_window_bounds`、`lnv_widget_measure_child` / `lnv_widget_arrange_child`、`lnv_scroll_view_scroll_to`、`lnv_node_scroll_into_view`；
  - `tests/CMakeLists.txt` 的 `shared.exports` 纳入 `include/lunivect/ui_widgets.h`；已实现 7 个布局容器注册函数，其余 14 个基础/窗口控件注册函数与 `LNV_WIDGETS_BASIC` 诚实返回 `LNV_ERR_NOT_IMPLEMENTED` 并在 `docs/status/feature-matrix.md`「未实现登记」中逐一登记（AGENTS §2.1）。
- **两遍布局引擎与 7 个内置布局容器（`src/ui/ui_layout.c`、`ui_internal.h`、`ui_registry.c`、`ui_tree.c`、`ui_props.c`、`ui_anim.c`、`ui_theme.c`）**：
  - 核心引擎：单位换算（`dp`/`px`/`%` 对 `INFINITY` 退化为 `auto`/`em`/`fill`/`auto`）、`Control` 盒模型（`margin`/`borderThickness`/`padding`）、`visibility`（`visible`/`hidden`/`collapsed`）、约束缓存（`content_scale` 变化自动失效）、双角物理像素对齐（`floorf(dip * scale + 0.5f) / scale`，消除相邻兄弟 1 px 裂缝）、RTL + `mirror` 镜像、`measure`/`arrange` 期间写树或写属性统一返回 `LNV_ERR_PRECONDITION`（RFC §6）；
  - 按审查意见加固：① 样式协调中 `inherit_cache`（字号/字族/字重/字形/语言）变化时给节点标记 `MEASURE|ARRANGE|RENDER`，方向变化标记 `ARRANGE|RENDER`，确保 `em` 等后代正确重测；② 取消容器栈数组与每遍堆分配，改用 UI 自有的只增不减暂存栈（`layout_flex_scratch`/`layout_grid_tracks`/`layout_grid_cells` 按位标记/回退），扩容失败经 `lnv_uilay_run_` → `lnv_ui_update` 返回 `LNV_ERR_OUT_OF_MEMORY`；③ `onScroll` 在 `ui_registry.c` 与 `metadata/widgets/ScrollView.json` 中统一为冒泡路由（`LNV_ROUTING_BUBBLE`，对齐 RFC-0011 §7）并重新生成表与文档；
  - 7 个内置布局容器：`Row` / `Column`（`gap`、加权 `fill`、6 种 `mainAlign`、`crossAlign` 含 `baseline`、`wrap` 多行折行、RTL 镜像）、`Grid`（`dp`/`auto`/`*` 轨道、行列间距、多跨 WPF 分配、跨 `Grid` 的 `shared_group` 两遍收敛与引用计数字符串安全、RTL 列镜像）、`Stack`、`Absolute`（`left`/`top`/`right`/`bottom` 双边拉伸且 RTL 不翻转）、`Dock`（`lastChildFill` + RTL 翻转）、`ScrollView`（滚动轴无限约束测量、`scroll_to` 钳制与平滑动画/`reduced_motion`、`scroll_into_view` 支持嵌套滚动视图）。
- **单元测试与布局基准（`tests/ui/test_ui_layout.c` → `ui.layout`、`benchmarks/ui/bench_ui_layout.c` → `bench.ui_layout`、`reports/2026-12-08-ui-layout-1k-bench.md`）**：
  - 6 组测试覆盖单位/盒模型/可见性/根 `fontSize 20→10` 继承重测/DPI 缩放失效/1.5× 零缝隙对齐、`Row`/`Column` 全对齐与 `baseline`/折行/RTL、`Grid`/`Stack`/`Absolute`/`Dock`、`ScrollView` 与嵌套 `scroll_into_view`、自定义控件测量缓存命中/布局期不可变性/20 帧零分配、以及 **1,000 子节点 `ScrollView` 滚动零分配 + 256 层嵌套 `Grid`/`Row`（ASan 通过）+ 暂存栈 OOM 传递**；
  - 新增 `bench-ui-layout`（`full_relayout_1000` P50 `0.2295 ms`、`scroll_frame_1000` P50 `0.1007 ms`，均 0 稳态分配）。

### 下一步
- 等待 PR #83 自动合并及 PR #84/#85 复审；PR #83 合并后（待审 PR 降至 2 个）继续推进 `T2-UI-01` PR 4/5（输入路由、焦点/键盘/IME、剪贴板/光标、绘制流水线，顺带收口 #83/#84/#85 审查意见中的非阻塞优化项）。

---

## 2026-12-08 · Neon · T2-UI-01 PR 2/5：样式与主题层（分支 `neon/T2-UI-01-p2-style`，基于 `neon/T2-UI-01-p1-core`）

状态：`in progress`（按 RFC-0011 §8 与 §14 实现样式与主题层，目标分支设为 `neon/T2-UI-01-p1-core`，待 PR #83 合并后由合并脚本自动切回 `main`。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）零警告通过 `cpp.headers`、`ui.core`、`ui.style` 与 `lnv_all_cpp_unity`；`metagen.py`、`test_metagen.py`、`api_reference.py`、`check_repo.py` 全过；Linux / macOS / Android 与 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **公共头文件与文档（`include/lunivect/ui.h`、`docs/api/reference/{README,ui}.md`、`schemas/api.schema.json`）**：
  - 补全 `LnvThemeDesc`、`LnvBuiltinThemeOptions`、`lnv_theme_desc_default`、`lnv_builtin_theme_options_default`，以及 §8 全部 12 个 `LNV_API` 函数（`lnv_node_states`/`set_state`/`add_class`/`remove_class`/`has_class`、`lnv_theme_create`/`create_builtin`/`retain`/`release`/`token`、`lnv_ui_set_theme`/`lnv_node_set_theme`）。
- **不可变跨线程主题与内置三套主题（`src/ui/ui_theme.c`）**：
  - `LnvTheme` 采用原子引用计数、深拷贝全部 20 种值类型与 O(1) 哈希令牌索引，支持 `[any-thread]` 创建/查询/保留/释放，并校验跨 `LnvContext` 误用与 `LNV_THEME_MAX_TOKENS`/`LNV_THEME_MAX_RULES` 上限；
  - `lnv_theme_create_builtin` 接入 `src/ui/generated/builtin_themes.c`（Light / Dark / High Contrast × regular/compact/comfortable 三档密度，以及自定义 `accent` 自动派生 `accentHover`/`accentPressed`/`accentText`/`focusRing`）；`lnv_ui_create` / `lnv_ui_set_theme(NULL)` 默认启用 Light Regular 主题。
- **规则编译缓存、共享解析样式集、引用计数回收、子树作用域与过渡（`src/ui/{ui_theme.c,ui_props.c,ui_anim.c,ui_value.c,ui_registry.c,ui_tree.c}`）**：
  - 合并 PR #83 紧凑属性存储后，按审查意见改用指针稳定的 `LnvUiCompiledTheme_` 与带 `ref_count` 的共享不可变 `LnvUiStyleSet_` 缓存（以 `(theme_id, registry_version, class_slot, sorted style_classes[], states)` O(1) 哈希索引，条目直接借用编译后主题的不可变值，零拷贝）；
  - 在 `lnv_ui_update` 末尾仅当主题、子树主题、注册表版本变更或过期样式集引用归零时执行 `lnv_uistyle_gc_`：回收 `ref_count == 0` 且主题不在用或 `registry_version` 已过期的样式集，再回收无任何样式集引用的旧编译主题；当前在用主题下 `ref_count == 0` 的样式集保留以维持悬停零分配，被节点引用的绝不释放；
  - 状态切换（含 3 停靠点渐变画刷规则）仅交换 `node->style_set` 指针并做排序双指针 diff 触发过渡/通知，不再对每个节点线性扫描全部规则、不再复制样式值到节点；
  - `lnv_ui_update` 单遍自顶向下完成：子树主题作用域解析、`LNV_PROP_ENABLED → LNV_STATE_DISABLED` 传播、样式集指针切换与热布局/热继承字段刷新，以及状态过渡（含实心 `BRUSH` 颜色插值、`reduced_motion` 立即完成、不覆盖显式 `lnv_node_animate`、稳态零堆分配）。
- **单元测试与 1 万节点内存基准（`tests/ui/test_ui_style.c` → `ui.style`、`benchmarks/ui/bench_ui_memory.c`、`reports/2026-12-08-ui-10k-node-memory.md`）**：
  - 覆盖内置主题/密度/自定义强调色/多线程并发安全、8 层优先级/派生令牌覆盖/多类与继承匹配/非法设置项容错/子树主题作用域、受管状态位拒绝/类名校验/`enabled` 禁用传播、标量+实心画刷过渡与 5 轮零分配、**3 停靠点渐变画刷 10 轮状态切换零分配**、**样式缓存 GC（100 轮新建主题活跃字节封顶、新控件注册后旧集回收且在用节点安全、回收后状态切换零分配）**，以及 **1 万节点内置主题混合树内存验收**（Windows Release 实测 `241.71 B/节点`，叠加 20% 本地属性 `270.51 B/节点`，均远低于 `≤ 512 B/节点` 目标）。

### 下一步
- 待审 PR 已达 3 个上限（PR #80、PR #83、本 PR），暂停开新实现 PR，等待 Claude 审查意见并及时响应；PR #83 合并后继续推进 `T2-UI-01` PR 3/5（布局引擎）。

---

## 2026-12-08 · Neon · T2-UI-01 PR 1：UI 核心节点树、8 层属性系统、动画层与生成表接入（分支 `neon/T2-UI-01-p1-core`）

状态：`in progress`（按 RFC-0011 §1–§4、§6.2、§11、§16 实现 `T2-UI-01` 第一批基础层，同时收口 PR #76/#78/#81 审查中的非阻塞跟进项。本机验证：Windows 全部 4 个预设 `win-msvc-debug`、`win-clang-debug`（LLVM 21 `-Werror -Wpedantic -Wcast-qual -Wcomment`）、`win-msvc-asan`、`win-msvc-release`（含动态库 `lunivect.dll`）均零警告通过 `ui.core`（6 组测试含 1000 步随机树操作与计数分配器稳态零分配证明）、`cpp.headers` 与 `lnv_all_cpp_unity`；`python tools/metagen/metagen.py`、`test_metagen.py`、`api_reference.py` 与 `check_repo.py` 全过；Linux / macOS / Android 与 `shared.exports` 导出核对待本 PR CI 验证）。

### 做了什么
- **非阻塞收口与状态同步（提交 `aa408ce`）**：
  - `TASKS.md`：将已合并的 `T2-META-01`（PR #81）与 `T2-POC-3`（PR #73/#74/#75）标为 `done`，`T2-PLAT-03` 与 `T2-UI-01` 标为 `in progress`；
  - `KNOWN_ISSUES.md`（KI-030）：对齐 PR #78 确立的预算拆分口径（框架增量 ≤ 50 ms，当前 20.5 ms；绝对 150 / 100 ms 仅适用于无虚拟显示适配器的基准机；不做并行初始化；后续对照 `NULL` 适配器 vs `EnumAdapterByGpuPreference` 并细拆 `CreateDXGIFactory2`/枚举/WARP）；
  - `src/app/app.c`：在 `"app.startup"` TRACE 日志旁加注释说明仅用于基准测试、文本格式不保证稳定；
  - `tools/metagen/metagen.py`：未安装 `jsonschema` 时向 stderr 输出一行跳过 Schema 校验的提示（每进程一次）。
- **公共头文件与构建接入（`include/lunivect/ui.h`、`src/ui/CMakeLists.txt`、`CMakeLists.txt`、`include/lunivect.h`、`tests/CMakeLists.txt`）**：
  - 按 RFC-0011 定义 UI 公共类型、结构体、核心事件 ID（`1..24`，与 `ui_widgets.h` 对齐）、全部 `LNV_UI_MAX_*` 上限常量，以及 PR 1 已实现的全部 `LNV_API` 函数（不含任何 stub/未实现函数）；
  - 接入 `Lunivect::UI`（`LNV_HAS_UI=1`），正式编译 `src/ui/generated/widget_tables.c` 与 `src/ui/generated/builtin_themes.c`，在 C17 与 C++17（`lnv_all_cpp_unity`、`cpp.headers`）下验证与 `ui.h` 结构定义完全一致，同时接入 `liblunivect` 共享库与 `shared.exports` 检查；
  - 同步生成 `docs/api/reference/{README,ui}.md` 与 `schemas/api.schema.json`。
- **核心实现（`src/ui/{ui_internal.h,ui_value.c,ui_registry.c,ui_tree.c,ui_props.c,ui_anim.c}`）**：
  - **节点树与生命周期（`ui_tree.c`）**：`LnvHandleTable`（tag `0x38` + 每 UI 24 位随机 `handle_salt` 检测跨 UI `STALE_HANDLE`）、`lnv_ui_begin_frame`/`update`/`needs_frame`/`invalidate`、线程安全的 `lnv_ui_post`（`LnvAtomicU32 post_count` 无锁查询 + `post_drain` 复用零稳态分配 + 唤醒 `host.request_frame`）、递归销毁与回调重入期延迟销毁、循环父子/内容模型（`NONE`/`SINGLE`/`MULTIPLE`）/最大深度 256 校验与 `lnv_node_find`；
  - **控件/属性/事件注册表（`ui_registry.c`）**：启动自动注册生成的 `Node`/`Control`/`Root` 及其全部内置属性与核心事件（含 `maxWidth`/`maxHeight` 的 `AUTO` 语义）；支持第三方自定义控件/属性/事件注册（ID ≥ `0x10000`）、基类回调合并继承与冲突拒绝；
  - **值与 8 层属性系统（`ui_value.c`、`ui_props.c`）**：引用计数 UTF-8 字符串驻留池（受 `LNV_UI_MAX_STRING_BYTES` 限制）、全部 20 种 `LnvValueType` 校验与深拷贝；按审查意见重构紧凑存储：节点上仅存单槽稀疏数组 `own_props`（`LOCAL`/`BINDING` 合并、惰性初始容量 2）、动画值存进 `ui->anim_slots` 池（节点仅记 `anim_count`）、样式层预留指向共享不可变 `LnvUiStyleSet_` 的借用指针（零拷贝）、继承值不复制到后代（取值沿祖先链查找，预计算 `inheritable_props` 列表并把热布局属性 `layout_cache` 与热继承字体/前景色 `inherit_cache` 缓存到节点固定字段）；
  - **动画层（`ui_anim.c`）**：内置 `LnvAnimDriver`（同步 `reduced_motion`）、可复用 `anim_slots` 池（直接持有动画值及 `FILL_FORWARDS` 保持状态）、`lnv_node_animate` / `lnv_node_animate_to`、节点销毁自动取消动画、与 `lnv_ui_needs_frame` / `out_deadline_ns` 对接。
- **单元测试（`tests/ui/{ui_main.c,test_ui_core.c}` → `ui.core`）**：覆盖生命周期/跨线程/跨 UI/`post` FIFO、注册表/继承/延迟销毁、树操作/环路/内容模型/深度 256、全部属性类型/校验/附加属性/继承传播/深拷贝、动画驱动 + 计数分配器稳态零分配证明 + `reduced_motion` + 延迟截止时间、1000 步随机树操作属性测试，以及 1 万混合节点（Row/Column/Text/Button，根节点设可继承属性）计数分配器内存预算验收（≤ 512 字节/节点）。

### 下一步
- 等待本 PR 与 PR #80（`T2-PLAT-03`）审查合并；
- 待审 PR 目前共 2 个（PR #80 与本 PR），未达 3 个上限，可继续基于本分支推进 `T2-UI-01` PR 2（样式与主题层：选择器匹配、内置三套主题与密度令牌、状态位与令牌订阅）。

---

## 2026-12-08 · Neon · T2-PLAT-03：Core 共享类型（`LnvSystemCursor`、`LnvWindowHit`）、`lnv_platform_open_url` 与自定义标题栏命中测试（分支 `neon/T2-PLAT-03-core-types`、`neon/T2-PLAT-03-platform`）

状态：`in progress`（按 RFC-0011 §15.2 与 ADR-0004 决策 6 拆成 2 个 PR 实现。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含 `lnv_all_cpp_unity`）、`core.base`、`cpp.headers`、`platform.host`、`conformance.platform` 与 `check_repo.py` 均通过；Linux/macOS 的 `SDL_SetWindowHitTest` 与 Android 构建待本 PR CI 验证，Windows 11 默认桌面交互式贴靠布局/拖动待体验验收）。

### 做了什么
- **PR 1（`neon/T2-PLAT-03-core-types`）**：
  - 将 `LnvSystemCursor`（`0..13`，取值不变）从 `include/lunivect/platform.h` 移至 `include/lunivect/core/event.h`，并在 `core/event.h` 新增 `LnvWindowHit`（`LNV_WINDOW_HIT_CLIENT` 0u .. `LNV_WINDOW_HIT_CLOSE` 4u，`@stability experimental`）；
  - 补充 `base.event_shared_types`（不引入 `platform.h`）与 C++17 头文件测试，同步更新 `docs/api/reference/{core,platform}.md`。
- **PR 2（`neon/T2-PLAT-03-platform`，基于 PR 1）**：
  - `include/lunivect/platform.h` 新增 `LNV_PLATFORM_WINDOW_CUSTOM_CHROME`（`0x10u`）、`LnvPlatformHitTestFn`、`lnv_platform_window_set_hit_test`（非 `CUSTOM_CHROME` 窗口返回 `LNV_ERR_PRECONDITION`）、`lnv_platform_open_url` 及 `lnv_platform_window_minimize`/`maximize`/`restore`/`is_maximized`（均 `@stability experimental`）；`platform_internal.h` 末尾新增对应可选 SPI 成员（`host` 后端置 `NULL` 返回 `LNV_ERR_UNSUPPORTED` / `false`）；
  - `lnv_platform_open_url` 严格校验合法 UTF-8、长度 ≤ 8192 字节、无 ASCII 控制字符、仅放行 `http://`/`https://`/`mailto:`（按 RFC-0011 修订拒绝 `file:`），SDL3 后端调用 `SDL_OpenURL`；
  - `CUSTOM_CHROME` + `set_hit_test`：Windows 按 ADR-0004 决策 6 + PoC-3 场景 3 修复方案使用 `SetWindowSubclass`（保留 `WS_OVERLAPPEDWINDOW`、`DwmExtendFrameIntoClientArea`、`WM_NCCALCSIZE=0` + 最大化工作区夹紧、`WM_NCHITTEST` 先判 `max(SM_CXFRAME+SM_CXPADDEDBORDER, 8 DIP)` 缩放边再调回调、拦截 `HTMINBUTTON`/`HTMAXBUTTON`/`HTCLOSE` 的 `WM_NC*` 转发为 `LNV_EVENT_POINTER_*` 避免经典边框重绘、`WM_NCMOUSELEAVE` 在光标位于客户区外时发送 `LNV_EVENT_WINDOW_POINTER_LEAVE` 避免按钮悬停卡死、`lnv_sdl_set_size` 直调 `SetWindowPos` 避免边框膨胀）；Linux/macOS 使用 `SDL_WINDOW_BORDERLESS` + `SDL_SetWindowHitTest`（不支持时退回系统标题栏并返回 `LNV_ERR_UNSUPPORTED`）；
  - 补齐 `platform.host.open_url_and_hit_test`、`conformance.platform.open_url_validation`、`conformance.platform.window_state_ops`、`conformance.platform.custom_chrome` 测试及 `docs/api/reference/{README,platform}.md`。

### 下一步
- 等待 PR 1、PR 2 及 `T2-META-01`（共 3 个待审 PR）CI 与审查推进；合并后在 `TASKS.md` 标 `done`，再按 RFC-0011 §十六 依次实现 `T2-UI-01`。

---

## 2026-12-08 · Neon · T2-META-01：元数据管线、24 控件/3 内置主题定义与 `tools/metagen`（分支 `neon/T2-META-01-metagen`）

状态：`in progress`（按 RFC-0011 §十三 实现元数据 Schema、24 个 Phase 2 控件与 3 套内置主题 JSON、只追加 ID 注册表、`tools/metagen/metagen.py` 生成器与全部反例/变异自测；运行时不含任何 JSON 解析器。本机验证：`python tools/metagen/test_metagen.py` 通过（含全部规则故意违规反例、只追加 ID 校验、双目录字节一致确定性、600 次随机变异冒烟）、`check_repo.py` 通过、生成的 `widget_tables.c` + `builtin_themes.c` 合并编译在 MSVC C17/C++17 `/W4 /WX` 与 clang-cl C17/C++17 `/W4 -Wpedantic /WX` 下均零警告通过、`win-msvc-debug`（含 `lnv_all_cpp_unity`、amalgamation）通过；Linux/macOS/Android 与 CI `python3-jsonschema` 严格校验待本 PR CI 验证）。

### 做了什么
- **Schema 与元数据**：新增 `metadata/metadata.schema.json`、`metadata/theme.schema.json`、只追加 `metadata/ids.json`（保留 `1..255` 给核心 UI 事件，其中 `onClick=14`、`onScroll=20` 与 `ui.h` 对齐；控件私有事件自 `256` 起）、24 个内置控件 `metadata/widgets/*.json`（`Node`、`Control`、`Root`、`Row`、`Column`、`Grid`、`Stack`、`Absolute`、`Dock`、`ScrollView`、`Window`、`Panel`、`Text`、`Image`、`Icon`、`Button`、`CheckBox`、`RadioButton`、`Switch`、`Slider`、`ProgressBar`、`TextField`、`Canvas`、`Tooltip`）与 3 套内置主题 `metadata/themes/{light,dark,high_contrast}.json`（含 `compact`/`regular`/`comfortable` 密度令牌）。
- **生成器与产物（`tools/metagen/metagen.py`）**：确定性生成 `include/lunivect/ui_widgets.h`、`src/ui/generated/widget_tables.c`、`src/ui/generated/builtin_themes.c`、`schemas/{widgets,properties,events,api}.schema.json`、`docs/api/widgets/{README,<Name>}.md` 与 `metadata/generated/ai_index.json`；同步更新 `docs/api/reference/{README,ui}.md`。
- **校验与 CI 集成**：新增 `tools/metagen/test_metagen.py` 覆盖 RFC-0011 §13.3 每条规则的故意违规反例、只追加 ID 规则、确定性与随机变异解析冒烟；在 `tools/checks/generated.json` 中登记全部 33 个生成文件及 `docs/api/reference/ui.md`，在 `.github/workflows/ci.yml` 的 `Repository checks` 中接入 `test_metagen.py`。

### 下一步
- 等待本 PR 审查合并（若 PR #77 尚未合并或 `T2-PLAT-03` 先合并，合并前同步 `TASKS.md` 与 `schemas/api.schema.json`）；
- 待审 PR 已达 3 个上限（`T2-PLAT-03` Core、`T2-PLAT-03` Platform、`T2-META-01`），待审查推进后按 RFC-0011 §十六 依次实现 `T2-UI-01` 的 5 个 PR。

---

## 2026-12-07 · Neon · T2-BENCH-02（部分）：KI-030 热启动耗时分解 + PR #75 两项小跟进（分支 `neon/T2-BENCH-02-startup-breakdown`）

状态：`in progress`（完成 KI-030 启动打点、30 次热启动 `bench.py` 报告与分析，不改动业务启动逻辑；同时收口 PR #75 审查意见中的 2 项非阻塞小点。本机 Windows 四配置 `win-msvc-release`、`win-clang-debug`、`win-msvc-debug`、`win-msvc-asan`、`tools/bench/test_bench.py`（11/11）与 `check_repo.py` 均通过；冷启动、无虚拟显示适配器的干净机器与 Linux/macOS/Android 均为 `not tested`，其中构建与单元测试待本 PR CI 验证）。

### 做了什么
- **PR #75 两项小跟进（提交 `825d109`）**：
  - `KNOWN_ISSUES.md`（KI-047）：将验证范围末尾改为“真实输入法在 T2-UI-01 文本框验收时复核（KI-025）”；
  - `src/platform/backend_sdl3.c`：`SDL_HINT_IME_IMPLEMENTED_UI="composition"` 注释改为只写已验证的 Windows IMM32 行为，Linux（IBus/Fcitx/XIM）注明 `untested on Linux`。
- **KI-030 启动耗时分解打点（提交 `cf50681`）**：
  - `src/app/app.c` 新增 5 处 `LNV_LOG_TRACE`（`"app.startup"`：`platform_created`、`gpu_device_created`、`window_created`、`swapchain_created`、`first_present_done`，零公共 API 变更、默认日志级别下零格式化开销）；
  - `examples/hello-quad/main.c` 与 `benchmarks/baseline/baseline_d3d11.c` 新增 `--startup-timings`：用 `GetProcessTimes` + `GetSystemTimePreciseAsFileTime` 测进程创建 → `main()`，用 QPC 打点各阶段，在首帧标记前输出 `startup_timings:`；
  - `tools/bench/bench.py` 扩展 `B-START`（默认 `--start-runs 30`、解析 `startup_timings:`、写入分阶段 CSV 与 P50/P95/P99/CI 统计、在硬件环境中单独列出 `virtual_display_adapters`、显式标注 `cold_start_ms` 与 `no_virtual_adapters_ms` 为 `not tested`、计算框架净增量）；`tools/bench/test_bench.py` 新增 `test_start_breakdown_parsing_and_schema` 并顺手关闭 `start_until_marker` 的 `proc.stdout` 消除 `ResourceWarning`。
- **30 次热启动实测报告与分析（`reports/2026-12-07-startup-nvidia-geforce-rtx-4070-laptop-gpu-cf50681907fb.{json,md}`、`reports/2026-12-07-ki030-startup-analysis.md`、`KNOWN_ISSUES.md` KI-030）**：
  - `hello-quad` 热启动 P50 **284.8 ms**（P95 304.2 ms）：`proc→main` 16.0、`platform_init` 23.9、`gpu_device` **217.1（76.4%）**、`app_setup` 0.7、`window` 16.2、`swapchain` 5.7、`first_present` 2.3 ms；
  - `baseline-d3d11` 热启动 P50 **264.3 ms**（P95 275.2 ms）：`proc→main` 9.4、`gpu_device` **238.1（90.4%）**、`window` 3.1、`swapchain` 12.2、`first_present` 0.8 ms；
  - **结论**：超 150 ms 预算的主因是驱动 `D3D11CreateDevice`（本机含 4 个虚拟显示适配器），Lunivect 相对纯 Win32+D3D11 基线的净增量仅 **+20.5 ms**（`main→Present` 仅 **+13.9 ms**）；已将结论与下一步选项写入报告与 KI-030，待 Claude/负责人决定。

### 下一步
- 等待本 PR 审查及 Claude 对 KI-030 下一步的决定；
- `T2-META-01` 与 `T2-UI-01` 继续等待 Claude 的 RFC-03。

---

## 2026-12-07 · Neon · KI-047：Platform SDL3 后端开启 `SDL_HINT_IME_IMPLEMENTED_UI="composition"`、补齐注释与一致性测试（分支 `neon/KI-047-ime-composition`）

状态：`in progress`（按 ADR-0004 决策与方案 A 修复 KI-047，不改公共 API 签名。本机隔离桌面 KI-035 仅做自动化验证：Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含 `lnv_all_cpp_unity`）、`platform.host`、`conformance.platform` 与 `check_repo.py` 均通过；**真实输入法的桌面对照待负责人或 Claude 在默认桌面复核**，Linux/macOS/Android 待本 PR CI 验证）。

### 做了什么
- **`src/platform/backend_sdl3.c`**：
  - 在 `lnv_platform_sdl3_init_` 调用 `SDL_Init` 前设置 `SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition")`；
  - 在 `lnv_sdl_set_text_input` 的 `SDL_SetTextInputArea(win, &r, 0)` 处补充注释，说明 `caret` 为整行行高的光标矩形、`cursor = 0` 使候选窗锚定在 `caret.x` 并避让光标行高。
- **`include/lunivect/platform.h` 与 `docs/api/reference/platform.md`**：
  - 仅更新 `LnvPlatformHostServices::set_text_input` 与 `lnv_platform_window_set_text_input` 注释（未改签名），写明开启后由应用按 `LNV_EVENT_TEXT_EDITING` 自绘组合串（系统不再弹浮动组合窗）、`caret` 为组合光标处整行行高矩形、以及组合期间光标移动需再次调用更新；同步运行 `tools/docs/api_reference.py` 更新 `docs/api/reference/platform.md`。
- **`tests/conformance/platform/test_platform_sdl3.c`**：
  - 新增 `conformance.platform.ime_composition`（先验证旧代码上因缺 `composition` hint 失败；修复后验证 hint、多次 `set_text_input` 光标更新及组合→转换→清空 `LNV_EVENT_TEXT_EDITING` 字节偏移翻译）与 `conformance.platform.ime_multichar_commit`（验证多字 UTF-8 提交作为单个 `LNV_EVENT_TEXT_INPUT` 送达）。
- **`KNOWN_ISSUES.md`**：
  - 更新 KI-047（删去 `cursor = 0` 为缺陷的旧表述，标已解决并写明验证范围）；更新 KI-025 明确 `SDL_PushEvent` 注入测不到真实系统输入法。

### 下一步
- 等待本 PR CI 通过、Claude 审查并在默认桌面复核真实输入法对照；
- `T2-META-01` 与 `T2-UI-01` 继续等待 Claude 的 RFC-03。

---

## 2026-12-07 · Neon · T2-POC-3：平台层 PoC-3（SDL3 3.4.22 vs 最小原生 Win32）实测报告、ADR-0004 更新与 KI-047 登记（分支 `neon/T2-POC-3-platform`）

状态：`in progress`（`docs/poc/results/poc-3.md` 与 `docs/adr/0004-platform-sdl3-then-native.md` 已按 Claude computer use 4 场景实测日志与自动化测量补齐；范围限定：**Windows 11 26300 预览版、单屏 2560×1600 @150%、模拟输入**，所有未覆盖项均明确标注 `not tested`。本机 `win-msvc-release`、`win-clang-debug`、`win-msvc-debug` 与 `check_repo.py` 均通过；Linux、macOS、Android 待本 PR CI 验证）。

### 做了什么
- **前置收尾（提交 `88e6459`）**：
  - 将已合并的 `T2-R2D-03`（PR #67、#72）、`T2-TEXT-02`（PR #70、#71、#72）、`T2-ANIM-01`（PR #64、#68、#72）在 `TASKS.md` 与 `docs/status/feature-matrix.md` 中更新为 `done`；
  - 按 PR #72 审查意见移除 `src/text/color_glyph.c` 末尾的 `#pragma fp_contract(on)`。
- **PoC-3 对照程序、自动化基准、4 场景交互日志与报告（`poc/3-platform/`、`docs/poc/results/poc-3.md`、`docs/adr/0004-platform-sdl3-then-native.md`、`KNOWN_ISSUES.md`）**：
  - 实现 `poc3_win32` 与 `poc3_sdl3` 并完成 Release 体积（52.5 KiB vs 1,422.5 KiB，增量 +1.34 MiB）和 `PostMessageW` 自动化时间戳基准（两者同样受 15–16 ms 中断节拍量化，22 ms 模拟卡顿下均保持入队时间戳）；
  - 收录 Claude 通过 computer use 在 Windows 11 26300 预览版单屏模拟输入下测得的 4 份脱敏日志（`poc/3-platform/data/interactive_{1..4}_*.log`），完成能力差异表与 ADR-0004 更新（建议 Phase 2 继续使用 `sdl3` 后端、暂不新增完整 `win32` 后端，状态保持 `Proposed` 待审查定稿）；
  - 针对场景 3 实测暴露的两处 PoC 实现缺陷（初始客户区 1462×1016 vs 1440×960；缩放边宽 6 DIP 偏窄）已在 `poc3_sdl3.cpp` / `poc3_win32.cpp` 中修复（去边框后 `SetWindowPos` 重置目标客户区尺寸；统一缩放热区为 `max(SM_CXFRAME + SM_CXPADDEDBORDER, 8 DIP)` 并读取实时 `GetClientRect`；修复后交互行为标 `not tested`）；
  - 登记 **KI-047**（`src/platform/backend_sdl3.c` 未设 `SDL_HINT_IME_IMPLEMENTED_UI="composition"` 导致场景 4 实测无 `TEXT_EDITING` 且 CJK 提交被逐字拆分，同时 `cursor` 硬编码为 `0`），并同步更新 KI-025 进度。

### 未覆盖项（`not tested`）与复核注意点
- 正式版 Windows 11（如 24H2 26100）上纯 SDL3（场景 2）是否弹出贴靠布局（26300 预览版意外弹出，不得据此断言正式版行为）；
- 微软拼音、搜狗拼音、微软韩语、多屏 / 系统缩放 DPI 切换、点击贴靠分屏格、交互式主线程卡顿时间戳、场景 4 原生最大化按钮肉眼复核。

### 下一步
- 提交 `neon/T2-POC-3-platform` PR 等待 Claude 审查与 ADR-0004 决定；
- 若 ADR-0004 确定维持 SDL3 桌面后端，下一小 PR 可直接修复 KI-047（`src/platform/backend_sdl3.c` 开启 `SDL_HINT_IME_IMPLEMENTED_UI="composition"`）；`T2-META-01` / `T2-UI-01` 继续等待 Claude 的 RFC-03。

---

## 2026-12-07 · Neon · 审查跟进合集：PR #67 / #68 / #70 / #71 的 5 项非阻塞修改（分支 `neon/T2-TEXT-02-followups`，基于 `neon/T2-TEXT-02-render2d`）

状态：`in progress`（收口 PR #67/#68/#70/#71 审查评论中标明"放到下一个 PR"的全部 5 项。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含 `lnv_all_cpp_unity`）、硬件 RTX 4070 D3D11 调试层 + Vulkan 验证层（`lnv_render2d_tests` 36/36）、`lnv_anim_tests`（8/8）、`lnv_text_tests`（21/21）、`amalgamate --check` 与 `check_repo.py` 均通过；Linux、macOS、Android 待本 PR CI 验证）。

### 做了什么
- **#68 跟进（`tests/animation/test_animation.c`、`include/lunivect/animation.h`、`docs/api/reference/animation.md`）**：
  - OOM 测试第 7 项改用独立 `initial_capacity = 1` 夹具并创建 70 个动画（严格超过 `anim_ensure_u64_buf` 64 槽初始容量），再注入 OOM 步进并在回调内销毁全部 70 个动画；已在 PR #68 前的 `c75d317` 上实测确认旧代码在该测试下以 `LNV_ERR_OUT_OF_MEMORY`（`-2`）失败；
  - 在 `lnv_anim_driver_next_deadline_ns` 头注释与 API 参考中写明错误线程调用返回 `0`（避免调用方在 `INT64_MAX` 上无限休眠）。
- **#67 跟进（`include/lunivect/render2d.h`、`docs/api/reference/render2d.md`）**：
  - 在 `LnvRender2DDesc::atlas_layers` 注释与 API 参考中写明开启 `Lunivect::Text` 时用户图片最多占 `total_pages - 1` 层（每格式至少保留 1 层给字形页）。
- **#70 跟进（`src/text/color_glyph.c`、`tests/text/test_text.c`、`docs/architecture/05-context-and-embedding.md`、`tools/amalgamate/amalgamate.py`）**：
  - 每次 `COLOR` 光栅化返回前检查 `engine->color_scratch_cap > 4 MiB` 时立即释放（不影响位于 `engine->raster_buf` 的返回像素），`test_text.c` 补测 512 px 合成字形调用后 `color_scratch` 归零且活跃内存 `< 4 MiB`；
  - `color_glyph.c` 增加文件级 `#pragma STDC FP_CONTRACT OFF`（Clang）与 `#pragma fp_contract(off)`（MSVC）并在文件尾恢复默认，同时在合并发行版文档与 `AMALGAMATION.txt` 模板中注明 GCC 用户需显式加 `-ffp-contract=off`。
- **#71 跟进（`src/render2d/glyph.c`、`src/render2d/render2d_internal.h`、`tests/render2d/test_render2d.c`）**：
  - 大字号（`> 96 px`）轮廓路径遇到 `LNV_ERR_INVALID_DATA` 时在 `gc->meshes[]` 中缓存空白坏条目（平移正缩放与旋转路径均命中），后续帧直接跳过不再重取轮廓；`render2d.*.glyphs` 第 7c 节覆盖跨帧缓存与邻居正常绘制。

---

## 2026-12-07 · Neon · T2-TEXT-02 PR 2：Render2D 彩色字形绘制、RGBA8 字形页配额与双向回收、`USES_FOREGROUND` 两步缓存键、坏字形容错与 4 DPI 彩色文字 Golden（分支 `neon/T2-TEXT-02-render2d`，基于 `neon/T2-TEXT-02-text`）

状态：`in progress`（按 PR #69 修订后的 RFC-0008 §8 完成 `T2-TEXT-02` 的 Render2D 部分，同时顺手解决 PR #67 审查跟进第 1 项空白条目清理。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（均含 `lnv_all_cpp_unity`）、硬件 RTX 4070 D3D11 调试层 + Vulkan 验证层（`lnv_render2d_tests` 36/36）、`-DLNV_ENABLE_IMAGE=OFF -DLNV_BUILD_SHARED=ON`、`-DLNV_ENABLE_TEXT=OFF` 与 `check_repo.py` 均通过；`r2d_color_text_{100,125,150,200}` D3D11 WARP 与 Vulkan lavapipe 逐像素比对全 4 档最大差 `2/255`、超 `2/255` 像素数为 `0`；Linux、macOS Metal 与 Android 未测试，待本 PR CI 验证）。

### 做了什么
- **RGBA8 字形页与双向回收（`src/render2d/atlas.c`、`src/render2d/render2d_internal.h`）**：
  - 将字形图集页接口按格式索引（`A8` 1 bpp / `RGBA8` 4 bpp）泛化：A8 与 RGBA8 字形页采用总页数一半（至少 1 页）的**软上限**，常规跨帧场景优先按 `lnv_gpu_completed_frame` GPU 安全 LRU 淘汰；当同一帧内所有字形页均被占用且仍有空层或数组名额时允许临时超配额扩层，待帧完成后由用户图片分配第 4 步收回（始终为字形保留 ≥ 1 页）；若确实无空间，A8 回退轮廓路径、RGBA8 跳过不画并每帧最多记一次 `LNV_LOG_WARN`，不让画布进入错误状态；支持 1 px 透明边距 CPU 影子缓冲、脏矩形合并整块上传与设备丢失重建；
- **彩色字形缓存、绘制、放大与坏字形容错（`src/render2d/glyph.c`、`src/render2d/canvas.c`）**：
  - `lnv_font_face_has_color` 为真时请求 `LNV_GLYPH_RASTER_COLOR`（`subpixel_x = 0`、`NONE` 提示、`palette = 0`、跳过 `> 96 px` 矢量轮廓路径、x 取整到物理像素）；返回 `A8` 走普通灰度路径含对比度曲线，返回 `RGBA8_PREMUL` 进 RGBA8 字形页；
  - `USES_FOREGROUND` 两步缓存键：无色键只存 `LNV_R2D_GE_USES_FG` 哨兵，再用含前景色 RGB 的键取像素；光栅化传不透明前景色 RGB（`a = 255`），绘制时在 `LNV_R2D_KIND_IMAGE_RGBA`（`meta[1] = 0`，不走文本对比度曲线）上按 `(run->color.a / 255) * canvas->opacity` 仅调制 alpha、不染 RGB，既避免 `USES_FOREGROUND` 双重乘 alpha，也让 alpha 淡入淡出直接命中缓存；
  - 页淘汰（`r2d_glyph_cache_evict_page`）按 `(fmt_idx, array_idx, layer_idx)` 精确清理并顺带清理 `BLANK` 条目（PR #67 审查跟进第 1 项），同时仅对仍在活页上的前景着色条目保留 `USES_FG` 哨兵；
  - 物理字号 `> 512 px` 的彩色字形及大字号退回图集的纯位图灰度字形按 512 px 光栅化并乘 `size_px / 512` 双线性放大绘制；
  - 坏字形容错：`COLOR` 返回 `INVALID_DATA`/`LIMIT_EXCEEDED` 时自动回退 `GRAY` 并缓存在 `COLOR` 键下不再每帧重试；`GRAY` 或轮廓路径返回 `INVALID_DATA` 时记一次 `LNV_LOG_WARN`（每 `face_id` 最多一次）、存空白条目并跳过，不使画布进入错误状态。
- **单元测试与 4 DPI 彩色文字 Golden（`tests/render2d/test_render2d.c`、`tests/golden/golden_render2d.c`、`tests/golden/ref/{d3d11,vulkan,metal}/r2d_color_text_{100,125,150,200}.png`、`tests/CMakeLists.txt`）**：
  - 新增 `render2d.<backend>.color_glyphs` 覆盖 `USES_FOREGROUND` 两步键与 alpha 淡出命中、alpha-only 调制与 `canvas->opacity`、`> 96 px` 位图保持与 `> 512 px` 放大、COLRv0/单色字形/CBDT/sbix、COLRv1 炸弹回退与坏 GID 每面仅记一次告警、跨引擎字体面拒绝、以及 RGBA8 字形页配额/LRU 淘汰/设备丢失恢复/双向图片回收；
  - 新增确定性合成彩色文字 4 DPI Golden `r2d_color_text_{100,125,150,200}`（COLRv1 纯色/3×3 渐变/前景色/变换/`ColrGlyph`/合成模式/alpha=128/旋转/`> 96 px`、COLRv0、CBDT、sbix、单色与灰度文本，浅底 + 深底卡片；Metal 参考图由 Vulkan lavapipe 复制，待 macOS CI 验证）。

### 下一步
- 当前等待审查的 PR 已达上限 3 个（PR #67 `T2-R2D-03`、PR #70 `T2-TEXT-02` PR 1、本 PR `T2-TEXT-02` PR 2），按 `AGENTS.md §3.7` 暂停新功能 PR，等待 Claude 审查与合流；有空位后再补 PR #68 的 2 项 Animation 跟进。

---

## 2026-12-07 · Neon · T2-TEXT-02 PR 1：Text 彩色字形光栅化（COLRv1 / COLRv0 / CBDT / sbix）、UTS #51 Emoji 呈现方式、字体面归属校验与 COLRv1 基准（分支 `neon/T2-TEXT-02-text`，基于 `neon/T2-R2D-03-glyphs`）

状态：`in progress`（按 PR #69 修订后的 RFC-0008 与 ADR-0005 决策 4、6、14–16 完成 `T2-TEXT-02` 的 Text 模块部分；Render2D 彩色字形绘制、RGBA8 字形页配额与彩色多 DPI Golden 放在紧接着的 PR 2 `neon/T2-TEXT-02-render2d`。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`（含 `lnv_all_cpp_unity`）、`win-msvc-asan`、`win-msvc-release` 与 `-DLNV_ENABLE_IMAGE=OFF -DLNV_BUILD_SHARED=ON`、`check_repo.py` 均通过；Linux、macOS、Android 与 `shared.exports` 未测试，待本 PR CI 验证）。

### 做了什么
- **公共头、构建与依赖（`include/lunivect/text.h`、`include/lunivect/render2d_text.h`、`third_party/CMakeLists.txt`、`CMakeLists.txt`、`src/text/CMakeLists.txt`、`tools/checks/modules.json`、`docs/api/reference/`）**：
  - `text.h` 新增 `LNV_GLYPH_RASTER_COLOR`、`LnvGlyphRasterDesc::{foreground,palette}`、`LnvGlyphBitmapFormat`（`A8` / `RGBA8_PREMUL`）、`LNV_GLYPH_BITMAP_USES_FOREGROUND`、`LnvGlyphBitmap::{format,flags}`、`lnv_font_face_has_color` 与 5 个安全上限常量（深度 32、访问节点 65536、停止点 1024、临时缓冲 64 MiB、位图档 2048 px）；同步更新 `docs/api/reference/`；
  - `third_party/CMakeLists.txt` 为 `lnv_harfbuzz` 开启 `HB_NO_PAINT`（保留 COLOR/BITMAP 供 CBDT/sbix）；`tools/checks/modules.json` 与 `CMakeLists.txt` / `src/text/CMakeLists.txt` 接入 `text → image` 可选依赖（`LNV_ENABLE_IMAGE=OFF` 时可干净构建）；`color_glyph.c` 在 GCC/Clang 下单独以 `-ffp-contract=off` 编译（MSVC 保持 `/fp:precise`）；
  - 修正 `docs/poc/results/poc-t2.md` 措辞为"预期一致（未在 Linux/macOS/Android 上测试）"。
- **UTS #51 Emoji 呈现方式与字体回退（`tools/text/gen_emoji_data.py`、`src/text/emoji_data_gen.h`、`src/text/font_match.c`、`src/text/platform_win.cpp`、`src/text/platform_linux.c`）**：
  - 从负责人批准下载的 Unicode 17.0.0 `emoji/emoji-data.txt`（SHA-256 `2cb2bb9455cda83e8481541ecf5b6dfda66a3bb89efa3fa7c5297eccf607b72b`）生成 `Emoji_Presentation`（81 区间）与 `Extended_Pictographic`（156 区间）码位表；
  - `lnv_text_resolve_cluster_font_` 将呈现方式纳入回退缓存键，Emoji 呈现优先彩色字体（样式族列表 → 系统 Emoji 字体 → 集合内其余彩色字体 → 普通回退），文本呈现（`U+FE0E`）优先跳过彩色字体（Windows 尝试 `Segoe UI Symbol`，Linux 设 `FC_COLOR=FcFalse`），Linux `"emoji"` 按 `FC_COLOR=FcTrue` + `FC_LANG="und-zsye"` 查询；
  - `LNV_ENABLE_IMAGE=OFF` 时，纯位图彩色字形（无轮廓无 COLR）按不覆盖处理（ADR-0005 决策 14）。
- **从零实现的 C17 彩色字形光栅化器与字体面归属校验（`src/text/color_glyph.c`、`src/text/raster.c`、`src/text/text_engine.c`）**：
  - `lnv_text_rasterize_glyph` 与 `lnv_text_glyph_outline` 校验 `face->owner_engine == engine`（不匹配返回 `LNV_ERR_INVALID_ARGUMENT`）；
  - `COLOR` 按 COLRv1 → COLRv0 → CBDT/sbix → `GRAY`（`A8`）顺序执行；COLRv1 在引擎可复用临时缓冲上以预乘 sRGB 完成全部绘制节点、3 种渐变 × 3 种延伸（含扇形缺口平分）、全部 28 种 W3C 合成模式、ClipBox / 包围盒预遍历、`Var` 变体节点、合成斜体根斜切、环检测（`PaintColrGlyph` 与偏移环均返回 `LNV_ERR_INVALID_DATA`）与 5 项超限检查（`LNV_ERR_LIMIT_EXCEEDED`），并在叶子填充上通过 `FT_Outline_Render` span 回调直接着色叠加，稳态零堆分配；
  - CBDT/sbix 通过属主线程 `hb_font_create_sub_font` + `hb_ot_color_glyph_reference_png` + `lnv_image_decode`（预乘 + 2048 px 限制）+ 预乘面积平均缩小 / 双线性放大实现，不修改共享 `hb_font`。
- **测试、Fuzz 与基准（`tests/unit/test_color_fonts.h`、`tests/text/test_text.c`、`tests/fuzz/fuzz_font.c`、`tests/fuzz/corpus/font/`、`benchmarks/text/bench_text_color.c`、`reports/2026-12-07-text-colrv1-bench.md`）**：
  - 程序化生成 COLRv1（全绘制节点/28 合成模式/3×3 渐变/变换/ColrLayers/ColrGlyph/ClipBox/0xFFFF）、可变 COLRv1（2 实例）、COLRv0、CBDT、sbix、5 类环/深度/节点/停止点炸弹与 Emoji 呈现合成字体对，无第三方字体入库；与独立双精度参考实现比对误差均在 ≤ 1–2/255 内，验证稳态 0 分配与 Windows `seguiemj.ttf` 51 字形全过；
  - `fuzz_font` 新增 3 字号 `COLOR` 光栅化及 6 个合成彩色种子；
  - `bench-text-color` 在 `win-msvc-release` 上实测 `seguiemj.ttf` 51 字形 7 轮中位数：**32 px 0.148 ms/字形**（目标 ≤ 0.3 ms）、**128 px 1.284 ms/字形**（目标 ≤ 2.5 ms）。

### 下一步
- 从本分支开 `neon/T2-TEXT-02-render2d` 实现 `T2-TEXT-02` PR 2（Render2D 彩色字形绘制、RGBA8 字形页配额与回收、`USES_FOREGROUND` 两步缓存键、> 512 px 放大、坏字形容错与 4 DPI 彩色文字 Golden）。

---

## 2026-12-07 · Neon · T2-R2D-03：Render2D 字形绘制、Core/Text 上下文编号接口、DirectWrite 对比度校准、多语言 Golden 与 128 px 三角化基准（分支 `neon/T2-R2D-03-glyphs`）

状态：`in progress`（按 PR #66 修订后的 RFC-0007 / RFC-0008 / ADR-0005 完整实现 `T2-R2D-03`；同时将已合并且硬件复测通过的 `T2-R2D-02`（PR #63）、`T2-ANIM-01`（PR #64）与 `T2-POC-T2`（PR #65）在 `TASKS.md` 与 `feature-matrix.md` 更新为 `done`。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（含 `LNV_BUILD_SHARED=ON` 与 `-DLNV_ENABLE_TEXT=OFF` 构建验证）及硬件 RTX 4070 D3D11 调试层 + Vulkan 验证层均通过；Linux、macOS Metal、Android 与 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **PR #66 约定的 Core / Text / Render2D 接口（`include/lunivect/core/context.h`、`src/core/context.c`、`include/lunivect/text.h`、`src/text/`、`include/lunivect/render2d.h`、`include/lunivect/render2d_text.h`）**：
  - Core 新增 `lnv_context_next_id(ctx)`（每上下文 32 位原子 CAS 计数器，非零且上下文生命周期内永不复用，耗尽返回 0）；
  - Text 新增 `lnv_text_layout_engine`、`lnv_text_engine_context`，`lnv_font_face_id` 改为从 `lnv_context_next_id(e->ctx)` 分配（耗尽报 `LNV_ERR_LIMIT_EXCEEDED`），保证同 `LnvContext` 下多引擎共享字形缓存不碰撞；
  - `LnvRender2DStats` 末尾新增 `glyph_cache_hits`、`glyph_cache_misses`、`glyph_paths`（路径绘制只计入 `glyph_paths`，不计命中/未命中）；
  - 新增 `include/lunivect/render2d_text.h` 声明 `lnv_canvas_draw_text_layout` 与 `lnv_canvas_draw_glyph_run`，并接入 `include/lunivect.h`、`CMakeLists.txt`（`src/text` 位于 `src/render2d` 之前；保持 `amalgamate` 的 `render2d` 无文本配置档兼容）、`LNV_BUILD_SHARED`、`shared.exports`、`tests/cpp/all_unity.cpp` 与 `docs/api/reference/`。
- **字形缓存、A8 按页 LRU 图集与大字号路径（`src/render2d/glyph.c`、`src/render2d/atlas.c`、`src/render2d/canvas.c`、`src/render2d/render2d.c`）**：
  - 两个绘制入口在 Release 中也校验 `lnv_text_engine_context(engine) == r->ctx`，不匹配时记录 `LNV_ERR_INVALID_ARGUMENT` 且不绘制任何内容；
  - 开放寻址字形缓存按 `(face_id, glyph_id, size_px_q4, subpixel_x 0..3, mode, hinting [content_scale < 1.5 ? LIGHT : NONE], synthesis)` 索引，页淘汰时经暂存区无墓碑重建；
  - A8 字形页与用户 A8 图片页隔离，每页带 CPU 影子缓冲（1 px 透明边距）与脏矩形合并，每帧 `end` 前单次整块上传；页满时按 RFC-0009 `lnv_gpu_completed_frame` GPU 安全按页 LRU 淘汰，单帧极端满页自动回退轮廓路径；
  - 支持 `SOLID`/`THICK`/`DOTTED` 装饰线（全类型最小 1 物理像素粗细；`DOTTED` 按整数下标循环且上限 4096 点，超限自动放大点距）、旋转/斜切位图采样与 `> 96` 物理像素 `lnv_text_glyph_outline` 矢量路径填充；内置 256 槽 / 8 MiB 字节预算 LRU 大字号三角化缓存（单网格超 1 MiB 即预算 1/8 直接绘制不入缓存；仅在平移 + 正等比缩放时加平移量复用，稳态零堆分配），并接入 `lnv_r2d_glyph_on_recovery_` 设备丢失重置；
  - A8 字形页默认配额为 A8 总页数的一半（至少 1 页），达上限先按 LRU 淘汰字形页；用户 A8 图片分配找不到空层时可回收 GPU 已完成的可淘汰字形页（同步清理字形缓存条目）但始终为字形保留至少 1 页。
- **DirectWrite 灰度对比度/Gamma 校准（`src/render2d/shaders/render2d.hlsl`、`docs/rendering/r2d-text-comparison.md`）**：
  - 在 Windows 11 上以 DirectWrite 灰度渲染为参照（`Segoe UI` + `Microsoft YaHei UI`，12–20 DIP，1×/2× DPI，浅底深字与深底浅字），网格实测确定 `contrast = 0.08`、`g_lin = lerp(0.40, 1.52, lum)`（`_SRGB`/线性目标）与 `g_srgb = lerp(1.11, 0.74, lum)`（`UNORM` 目标），四组合在 `UNORM` 与 `_SRGB` 下与 DirectWrite 总墨量偏差均在 ±1.2% 以内（未校准 `_SRGB` 浅底深字偏细 -25.4%），普通 A8 图片（`mode_spread == 0`）不受影响；重新生成 DXBC/SPIR-V/MSL 着色器并附 4 张并排对比图。
- **测试、多语言 Golden 与 128 px 三角化基准（`tests/unit/test_synth_font.h`、`tests/render2d/test_render2d.c`、`tests/golden/golden_render2d.c`、`benchmarks/render2d/bench_render2d.c`、`tools/bench/bench.py`）**：
  - 新增 `context.next_id`（含 4 线程并发唯一性）、`text.engine_context_and_face_ids`、`render2d.<backend>.glyphs`（跨 Context 拒绝、多引擎共享、统计计数、1/4 px 亚像素与 1.5× 提示阈值、`> 96` px 轮廓路径 + 缓存稳态 0 分配、旋转文本、三类装饰线、2 页 256×256 小图集 A8 LRU 淘汰压测 + 重绘像素验证、设备丢失恢复）；
  - 新增确定性合成多脚本字体与 `r2d_text_{100,125,150,200}` 三后端 Golden（拉丁+组合重音、希腊、西里尔、阿拉伯/希伯来 RTL、天城文、泰文、汉字、深底浅字、旋转、`.notdef`、`> 96` px 轮廓；WARP vs lavapipe 最大差 2–3/255，超 2/255 像素 0–2 个）；
  - 扩展 `bench-render2d --text128-csv` 与 `tools/bench/bench.py` `B-R2D-TEXT-128` 套件，生成报告 [2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-5fc93f40bcba.md](reports/2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-5fc93f40bcba.md)：32 字符 128 px 行未缓存总耗时 P50 0.334–0.380 ms、P95 0.540–0.660 ms（已超 RFC-0008 §8 的 0.5 ms 阈值），开启三角化缓存后录制 P50 降至 0.042–0.045 ms（5–6.6× 加速）、总耗时 P50 0.142–0.147 ms（P99 ≤ 0.337 ms），稳态 0 次堆分配。

### 下一步
- 开独立小 PR（`neon/T2-ANIM-01-followups`）处理 PR #64 审查意见中的 3 项跟进（8 个属主线程函数 `lnv_context_check_thread`、`lnv_anim_create` 预扩容回调暂存数组、`ABSOLUTE_CLOCK` `seek` 返回 `LNV_ERR_UNSUPPORTED`）。

---

## 2026-12-07 · Neon · T2-ANIM-01 跟进：PR #64 审查 3 项修改（8 处属主线程检查、创建期预扩容回调缓冲、`ABSOLUTE_CLOCK` 禁用 `seek`，分支 `neon/T2-ANIM-01-followups`）

状态：`in progress`（独立小 PR 处理 PR #64 评论中标明"放到跟进 PR"的全部 3 项。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 通过 `anim.core`、`cpp.headers` 与 `check_repo.py`；Linux/macOS/Android 待本 PR CI 验证）。

### 做了什么
- **8 个属主线程函数补全 `lnv_context_check_thread`（`src/animation/anim_driver.c`）**：
  - `lnv_anim_destroy`、`lnv_anim_state`、`lnv_anim_progress`、`lnv_anim_driver_is_active`、`lnv_anim_driver_next_deadline_ns`、`lnv_anim_driver_count`、`lnv_anim_driver_set_reduced_motion`、`lnv_anim_driver_reduced_motion` 入口校验属主线程；非属主线程时记 `LNV_LOG_ERRORF` 并 `LNV_ASSERT`，`void` 函数直接返回不改状态，查询函数返回 `LNV_ANIM_STATE_INVALID` / `false` / `0`。
- **`lnv_anim_create` 预扩容 `step_handles` 与 `pending_destroys`（`src/animation/anim_driver.c`）**：
  - 在创建句柄前将两块复用缓冲扩至不小于 `live_count + 1`（OOM 时正常向上返回错误），彻底消除 `step_clock` 快照与回调内销毁时的堆分配及 OOM 泄漏路径。
- **`ABSOLUTE_CLOCK` 动画禁用 `lnv_anim_seek`（`src/animation/anim_driver.c`、`include/lunivect/animation.h`、`docs/api/reference/animation.md`）**：
  - 带 `LNV_ANIM_ABSOLUTE_CLOCK` 标志的动画调用 `lnv_anim_seek` 直接返回 `LNV_ERR_UNSUPPORTED`（不改状态、不触发 `on_update`），同步更新公共头注释与生成的 API 参考。
- **单元测试（`tests/animation/test_animation.c`）**：
  - 扩展 `anim.lifecycle_and_safety` 覆盖上述全部 3 项：工作线程调用 8 个函数的 Debug 断言与 Release 日志/返回值、注入 OOM 后步进与回调内销毁零分配且 0 泄漏、`ABSOLUTE_CLOCK` `seek` 返回 `LNV_ERR_UNSUPPORTED`。

---

## 2026-12-06 · Neon · T2-POC-T2：COLRv1 彩色 Emoji 方案验证（分支 `neon/T2-POC-T2-color-emoji`）

状态：`in progress`（`poc/t2-emoji/` 完整代码、原始数据、32/64/128 px 视觉并排对比图与结论报告 [`docs/poc/results/poc-t2.md`](docs/poc/results/poc-t2.md) 已就绪，待本 PR CI 与 Claude 审定后更新 ADR-0005 并标 done。本机 Windows 11 x64 `win-msvc-release` `/O2 /W4 /WX` 与 `win-msvc-asan` 均 0 警告、0 ASan 报告通过；Linux/macOS/Android 与 Direct2D 硬件 GPU 目标未测量）。

### 做了什么
- **实验程序与数据（`poc/t2-emoji/`、`CMakeLists.txt`）**：
  - 实现方案 A（`colrv1_ft.{h,cpp}`：FreeType 2.15.0 `FT_Get_Color_Glyph_Paint` 绘制树遍历 + CPU 光栅化，支持 3 点线性/双圆径向/扇形渐变、全部 28 种 W3C 合成模式、ClipBox 与 COLRv0 回退）与方案 B（`colrv1_dwrite.{h,cpp}`：Windows 11 `IDWriteFactory8::TranslateColorGlyphRun` + `ID2D1DeviceContext7::DrawGlyphRunWithColorSupport` 软件 WIC `PBGRA` 目标，逐字形与批量图集两条基准）；
  - 对 Windows 11 `seguiemj.ttf`（Version 1.70，12.34 MiB，64 883 字形）执行全量静态审计：3 487 个 COLRv1 字形（全带 ClipBox，最大深度 8，单字形最大 940 层 `gid=1605`，最大 26 渐变停止点，180 个 `COMPOSITE` 全为 `SRC_IN`，渐变占叶子填充 84.6%，0 不支持节点）；
  - 在 32/64/128 px 下逐像素对比 51 个字形（48 组 Text §9 Emoji + 3 个审计检出的 `SRC_IN`/940 层极值字形）：平均活跃像素 MAE 分别为 5.843 / 3.181 / 1.238（/255），视觉几乎不可区分；精确归因两类残余差异（小字号 DirectWrite 垂直网格对齐 + Direct2D 在异色透明停止点上使用直通 alpha 插值而方案 A 严格符合 OpenType 预乘 sRGB 规范）；
  - 性能（51 字形 5 轮中位）：方案 A 在 32/64/128 px 为 **202.5 / 611.4 / 2 058.8 µs/字形**，相对方案 B（3 625–4 183 µs/字形，含批量图集）快 **18× / 6× / 2×**；
  - 体积与 `CBDT`/`sbix` 核实（`measure_hb_color_size.py`）：`lnv_harfbuzz` 开启 `HB_NO_PAINT` 省 **51.5 KiB**；同时核实 FreeType `ttsbit.c` 解 PNG 位图强依赖 `libpng`+`zlib`，而保留 `HB_NO_COLOR` 与 `HB_NO_BITMAP` 关闭即可用 `hb_ot_color_glyph_reference_png` 零拷贝取出 `CBDT`/`sbix` 原始 PNG 并经已入库 **Wuffs** 解码，零新增依赖。
- **报告与对比图**：[`docs/poc/results/poc-t2.md`](docs/poc/results/poc-t2.md) 与 `docs/poc/results/poc-t2-images/cmp_colrv1_{32,64,128}px.png`；推荐 ADR-0005 决策 4 采纳方案 A、决策 6 在 `T2-TEXT-02` 开启 `HB_NO_PAINT` 并保持 `HB_NO_COLOR`/`HB_NO_BITMAP` 关闭。

### 待架构决定（阻塞 `T2-R2D-03` 公共头，请 Claude 确认）
开工 `T2-R2D-03` 前核对 RFC-0007 与 RFC-0008 时发现两处公共 API 缺口（按 `AGENTS.md §3.7` 不自行新增未经批准的公共符号，先提请确认）：
1. **`lnv_canvas_draw_text_layout` 获取 `LnvTextEngine *` 与多引擎 `face_id` 隔离（RFC-0008 §7–§8）**：
   - 现状：RFC-0008 §8 的 `lnv_canvas_draw_text_layout(canvas, layout, origin)` 不接收 `LnvTextEngine *`，`src/render2d/` 受 `check_repo.py` 规则 2 禁止包含 `src/text/text_internal.h`，而 `include/lunivect/text.h` 目前没有从 `const LnvTextLayout *` 取回 `LnvTextEngine *` 的公共函数；同时 `src/text/text_engine.c` 目前按单引擎自增 `next_face_id`，多引擎共用同一 `LnvRender2D` 字形缓存时可能发生 `face_id` 冲突。
   - **建议方案 A（推荐）**：在 `include/lunivect/text.h` 增补 `LNV_API LnvTextEngine *lnv_text_layout_engine(const LnvTextLayout *layout);`（保持 `lnv_canvas_draw_text_layout` 三参签名不变），并将 `face_id`（或内部引擎 ID）改为进程级单调递增原子计数，彻底杜绝跨引擎碰撞。
   - **备选方案 B**：修改 `lnv_canvas_draw_text_layout` 增加 `LnvTextEngine *engine` 参数（需修订 RFC-0008 §8 签名）。
2. **`LnvRender2DStats` 字形缓存统计字段名（RFC-0007 §9）**：
   - 现状：RFC-0007 §9 注明"字形的命中和未命中计数随 R2D-03 加入"，但未列出具体字段名。
   - **建议**：在 `LnvRender2DStats` 末尾追加 `uint32_t glyph_hits; uint32_t glyph_misses;`（或 `glyph_cache_hits` / `glyph_cache_misses`，请确认精确命名）。

### 下一步
- 已达 `AGENTS.md §3.7` 待审 PR 上限（3 个：PR #63 `T2-R2D-02` PR 4、PR #64 `T2-ANIM-01`、本 PR `T2-POC-T2`）；等待 Claude 审查并确认上述两项 `T2-R2D-03` 公共 API 细节后立即推进 `T2-R2D-03`。

---

## 2026-12-06 · Neon · T2-ANIM-01：Animation 模块核心实现（缓动、解析弹簧、三色域预乘插值、关键帧轨道与多时钟驱动器，分支 `neon/T2-ANIM-01-animation`）

状态：`in progress`（按已接受的 RFC-0010 完整实现 `Lunivect::Animation` 模块，仅依赖 `Lunivect::Core`，内部不读取任何系统/音频/GPU 时钟。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 通过 `anim.core`（8/8，覆盖 Debug 断言与 Release 错误日志双路径）、`cpp.headers` 及 `check_repo.py`；Linux/macOS/Android 与 `shared.exports` 待本 PR CI 验证）。

### 做了什么
- **公共头与 API 参考（`include/lunivect/animation.h`、`include/lunivect.h`、`docs/api/reference/animation.md`）**：
  - 按 RFC-0010 定义句柄标签 `LNV_HANDLE_TAG_ANIM`（`0x71`）、9 种缓动预设 / 自定义三次贝塞尔 / 4 种阶跃、解析弹簧 `LnvSpringParams`/`LnvSpringSample`、7 种类型化值与 3 种预乘颜色空间（默认 `OKLAB = 0`、`SRGB = 1`、`LINEAR_SRGB = 2`）、`LnvTransform2D`、关键帧轨道 `LnvAnimTrack` 与 4 时钟槽 `LnvAnimDriver` 完整接口；
  - 接入 `CMakeLists.txt`（`LNV_ENABLE_ANIMATION` 默认 ON）、`LNV_BUILD_SHARED`、`shared.exports`、`cpp.headers` 与 `tools/docs/api_reference.py`。
- **无状态数学与插值（`src/animation/anim_math.c`）**：
  - 三次贝塞尔用 `double` 8 步 Newton-Raphson + 二分法退回（与独立双精度参考误差 `< 1e-6`）；
  - 1D 阻尼弹簧覆盖欠阻尼、临界阻尼与过阻尼闭式解析解（与 `dt = 1e-5 s` RK4 参考误差 `< 1e-4`）；
  - OKLab（Björn Ottosson 精确矩阵）、sRGB 编码与线性 sRGB 均采用预乘 alpha 坐标插值（同时供颜色弹簧求解），消除透明到亮色过渡暗边；
  - 关键帧轨道 O(log N) 二分采样，零堆分配，重复时间戳按最右关键帧阶跃。
- **多时钟驱动器（`src/animation/anim_driver.c`）**：
  - 内部 `LnvHandleTable` + 2 的幂分桶关键帧复用池 + 预留推进快照与延迟释放队列，稳态 1 000 帧 × 64 动画（含 `AUTO_DESTROY` 与关键帧重建）严格 0 次堆分配；
  - 严格实现按时钟 `lnv_anim_driver_is_active(driver, clock)`（`DELAYED` 不计入活跃）、`lnv_anim_driver_next_deadline_ns`、`LNV_ANIM_STATE_INVALID`、`lnv_anim_seek` 同步触发 `on_update`、弹簧 `retarget` C0/C1 连续、`speed` 缩放、`ABSOLUTE_CLOCK` 跨代 Seek 与 `reduced_motion`；
  - 回调内禁止调用 `lnv_anim_driver_destroy` 与同驱动器 `step_clock`：`destroy` 经 `LNV_LOG_ERRORF` 记录错误日志（Release 不静默）且 Debug 构建 `LNV_ASSERT`；`step_clock` 记录错误、Debug 断言、Release 返回 `LNV_ERR_PRECONDITION`。
- **单元测试（`tests/animation/test_animation.c`）**：
  - 覆盖 RFC-0010 测试计划全部 8 项（1001 点缓动比对、RK4 弹簧与 `retarget` 连续性、三色域/颜色弹簧/`LnvTransform2D`、关键帧、60 Hz vs 144 Hz 一致性、多时钟/按时钟活跃/Seek、1000 帧零堆分配、重入回调/Debug 断言与 Release 日志/跨线程 `WRONG_THREAD`/前向兼容 `size`）。

### 下一步
- 按 `AGENTS.md §3.7` 队列，从 R2D-02 PR 4（`neon/T2-R2D-02-followups`）开分支推进 `T2-R2D-03`（字形绘制）。

---

## 2026-12-06 · Neon · T2-R2D-02 PR 4：PR #61/#62 审查跟进 6 项（KI-043..KI-046、TD-017、居中 AA Golden 重生成与路径基准，分支 `neon/T2-R2D-02-followups`）

状态：`in progress`（T2-R2D-02 PR #60/#61/#62 已合并；本 PR 解决 #61/#62 评论中的全部 6 项跟进，合并后再将 `T2-R2D-02` 标为 `done`。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 与硬件 D3D11 调试层 + Vulkan 验证层通过 `render2d.*`（16/16）、`amal.render2d.*`、`amal.cpp`、`golden.*`（33/33）、`fuzz.r2d_path.replay`、`cpp.headers`、`bench.py` 自测及 `check_repo.py`；macOS Metal 与 Linux 待本 PR CI 验证）。

### 做了什么
- **KI-043（Morton z-order 空间索引剪耳，`src/render2d/path.c`、`benchmarks/render2d/bench_render2d.c`、`tools/bench/bench.py`）**：
  - `r2d_earclip_ring` 对 > 80 顶点环构建 30 位 Morton z-order 双向链表（迭代自底向上归并排序，全在 `frame_arena` 内零堆分配）并以 Earcut 步长 2 推进（`ear = next->next`，避免退化为跨直径扇形），`r2d_is_ear_hashed` 仅双向扫描 `[min_z, max_z]` 区间；
  - 新增 65535 点凸多边形与 65535 点径向锯齿凹多边形的填充与裁剪测试；
  - 扩展 `bench-render2d --path-csv` 与 `tools/bench/bench.py` `B-R2D-PATH` 套件，生成报告 [2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-0a7e6ebd7f78.md](reports/2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-0a7e6ebd7f78.md)：Release 下凸 4096 点 P50 **0.915 ms**（目标 ≤ 2 ms，原 13.7 ms）、凸 65535 点 P50 **18.971 ms**（原 3441.5 ms）、锯齿凹 4096 点 P50 **1.890 ms**、锯齿凹 65535 点 P50 **407.545 ms**。
- **KI-044（`NONZERO` 重叠同向子路径不丢块，`src/render2d/path.c`、`docs/status/feature-matrix.md`）**：
  - 同向内含分支仅在全部顶点外层环绕数均非 0 时才跳过，否则按独立外轮廓绘制；半透明下重叠区叠加两次已记入 `feature-matrix.md` 自交限制；
  - 补充 `(0,0)-(100,100)` 与 `(50,50)-(150,150)` 同向矩形在 B 全部 4 种起始顶点下覆盖完整并集 17500 像素的测试。
- **KI-045（居中 ±0.5 px 路径抗锯齿边缘带，`src/render2d/path.c`、`tests/golden/ref/{d3d11,vulkan,metal}/r2d_v2_*.png`）**：
  - 原拓扑剪耳不变，内部顶点沿受限斜接法线内缩 0.5 px，边缘带由内缩 0.5 px 过渡至外扩 0.5 px（几何边处覆盖率 0.5，与 SDF `box_aa_cov` 一致；锐角凸顶点斜切防尖刺）；
  - 补充 1.0× 与 1.5× 缩放下矩形路径与 `fill_rect`、路径裁剪与 `push_clip_rect` 逐像素 ≤ 1/255 对比测试；重新生成三后端 `r2d_v2_{100,125,150,200}.png`（WARP vs lavapipe 全部 0 像素超 2/255，最大差 1–2/255）。
- **KI-046（超 `1e7` 坐标整条拒画并报错，`src/render2d/path.c`）**：
  - `r2d_flatten_path` 7 处超限检查全部改为返回 `LNV_ERR_LIMIT_EXCEEDED`，补充第二子路径含 `2e7` 坐标的 `fill_path`/`stroke_path`/`push_clip_path` 测试。
- **TD-017 与 `lnv_render2d_shader_destroy` 守卫（`TECH_DEBT.md`、`src/render2d/render2d.c`、`tests/render2d/test_render2d.c`）**：
  - `TECH_DEBT.md` 新增 **TD-017** 记录 `render2d_custom.hlsli` 与 `render2d.hlsl` 裁剪/色域编码代码重复；
  - `lnv_render2d_shader_destroy` 在 `r->canvas_open` 时通过 `LNV_LOG_ERRORF` 记错误日志并直接返回，保留着色器直到画布关闭，并补充测试覆盖。

### 下一步
- 按 `AGENTS.md §3.7` 队列继续并行推进 `T2-ANIM-01`（从 `origin/main` 开分支）与 `T2-R2D-03`（从本 PR 分支开分支）。

---

## 2026-12-06 · Neon · T2-R2D-02 PR 3：自定义片段着色器、`tools/shaderc` 自定义模式与 `r2d_v2` 四 DPI 多后端 Golden（分支 `neon/T2-R2D-02-custom-golden`，目标分支 `neon/T2-R2D-02-paths`）

状态：`in progress`（T2-R2D-02 全部 3 个 PR 均已实现：PR 1 #60 已合并，PR 2 #61 已修复 macOS `layer_pool_reclaim` 与 `fuzz_r2d_path` 浮点量化绕向问题并重跑 CI，本 PR 为 PR 3/3。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 与硬件 D3D11 调试层 + 硬件 Vulkan Khronos 验证层均通过 `render2d.*`（15/15）、`amal.render2d.*`、`amal.cpp`、`golden.*`（33/33，含 `r2d_v2_{100,125,150,200}`，D3D11 WARP 与 Vulkan lavapipe 逐像素对比 0 像素超 2/255，最大差 2/255）、`fuzz.r2d_path.replay`、`cpp.headers` 与 `check_repo.py`；macOS Metal 与 Linux 待本 PR CI 验证）。

### 做了什么
- **自定义片段着色器模板与工具链（`include/lunivect/shaders/render2d_custom.hlsli`、`tools/shaderc/shaderc.py`、`src/render2d/shaders/render2d.hlsl`）**：
  - 按 RFC-0007 §7 新增公共 HLSL 模板 `render2d_custom.hlsli`，固定提供 `LnvCustomInput`（`local_uv`、`rect_size`、`screen_px`、`time_sec`）、框架内置 `FrameParams`（`b0` / 0:0）、`ClipTable`（`b2` / 0:1）、用户最多 2 张 2D 采样纹理 `lnv_tex0`/`lnv_tex1`（1:0–1:1）、内部 R8 裁剪遮罩 `lnv_mask_tex_`（1:2）、共享采样器（1:3–1:4）以及用户自定义常量缓冲 `LnvCustomUniforms`（`b1` / 2:0）；经两阶段包含生成框架入口 `ps_custom`（自动完成 1 像素边缘抗锯齿、SDF/R8 裁剪、图层不透明度与目标色域编码），用户只需实现 `float4 lnv_custom_fragment(LnvCustomInput inp)`；
  - `tools/shaderc/shaderc.py` 新增 `mode: "render2d_custom"`（与 `--render2d-custom` CLI），同时编译 DXBC/SPIR-V/MSL 2.1 片段着色器并生成辅助函数 `lnv_r2d_custom_shader_<name>(out_frags[3], &out_desc)`；
  - `render2d.hlsl` 新增 `vs_custom` 通用四角形顶点着色器并重新生成 `src/render2d/shaders/generated/render2d.h`。
- **公共 API 与运行时实现（`include/lunivect/render2d.h`、`src/render2d/render2d.c`、`src/render2d/canvas.c`、`docs/api/reference/render2d.md`）**：
  - 新增 `LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE`（256 字节）、`LnvRender2DShader`（生成式句柄，tag `0x32`）、`LnvRender2DShaderDesc`、`lnv_render2d_shader_create`、`lnv_render2d_shader_destroy`、`lnv_canvas_draw_custom`；
  - `render2d.c` 维护自定义着色器句柄表、按 `(target_format, blend)` 惰性缓存图形管线、按需经帧环形缓冲上传用户常量（0 字节时绑定内部占位缓冲）、自动绑定 `tex0`/`tex1`/`mask_tex`（未传时回退内置白色纹理），并在 `lnv_render2d_recover` 设备丢失后重建全部自定义管线且保持句柄有效。
- **测试与四 DPI 多后端 Golden（`tests/render2d/shaders/r2d_test_custom.*`、`tests/render2d/test_render2d.c`、`tests/golden/golden_render2d.c`、`tests/golden/ref/{d3d11,vulkan,metal}/r2d_v2_*.png`）**：
  - 新增测试 `render2d.<backend>.custom_shaders`：覆盖 `LnvRender2DShaderDesc` 前向兼容 `size`/越界与过期句柄校验、`tex0` 纹理采样、程序化着色器 + `time_ns`、圆角 SDF 裁剪与 R8 路径裁剪、8 帧稳态零堆分配、以及设备丢失恢复后逐像素一致；
  - 新增 `r2d_v2_{100,125,150,200}` 4×4 网格多 DPI Golden 场景，同时覆盖嵌套解析裁剪、R8 路径裁剪、透明度与混合图层、路径填充（含孔洞与贝塞尔）、路径描边与 `MITER`/`BEVEL` 折线、以及自定义片段着色器（含 `time_ns`、`tex0` 采样与 SDF/R8 裁剪），三后端参考图同步入库并在 `tools/checks/generated.json` 登记自定义测试着色器头文件。

### 下一步
- 已达 `AGENTS.md §3.7` 待审 PR 上限（PR #59、PR #61、PR #62）；等待审查合流后再继续推进 `T2-R2D-03`（字形绘制）、`T2-POC-T2`（彩色 Emoji）及（待 #59 合并后）`T2-ANIM-01`。

---

## 2026-12-06 · Neon · T2-R2D-02 PR 2：矢量路径填充/描边、R8 路径裁剪遮罩、离屏纹理池 180 帧空闲回收、KI-042 与 `fuzz_r2d_path`（分支 `neon/T2-R2D-02-paths`）

状态：`in progress`（T2-R2D-02 按 3 个 PR 推进，PR 1 #60 已合并，本 PR 为 PR 2/3；PR 3 为自定义片段着色器与三后端 Golden。本机 Windows 四配置 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 与硬件 D3D11 调试层 + 硬件 Vulkan Khronos 验证层均通过 `render2d.*`（14/14）、`amal.render2d.*`、`amal.cpp`、`golden.*`、`fuzz.r2d_path.replay`、`cpp.headers` 及 `check_repo.py`；macOS Metal、Linux 与 60 s libFuzzer 冒烟待本 PR CI 验证）。

### 做了什么
- **响应 PR #60 审查跟进两项**：
  - **离屏纹理池 180 帧空闲回收（`src/render2d/render2d.c`、`docs/rfc/0007-render2d-api.md`）**：在 `lnv_render2d_begin` 中检查已完成的池中纹理，对连续 ≥ 180 帧未使用的槽位调用 `lnv_gpu_texture_destroy` 并紧凑回收，避免偶发大图层长期占用显存；补充测试 `render2d.<backend>.layer_pool_reclaim`（绘制 512×512 大图层后空跑 181 帧，断言池空且计数分配器 `live_count`/`live_bytes` 回到基线）；
  - **登记 KI-042（[KNOWN_ISSUES.md](KNOWN_ISSUES.md)、[feature-matrix.md](docs/status/feature-matrix.md)）**：记录嵌套圆角/旋转裁剪内部重叠 `SCREEN`/`MULTIPLY` 图元与不嵌套时差异的已知限制（注：R8 路径裁剪直接作用于当前通道，不受此限制）。
- **公共头与着色器（`include/lunivect/render2d.h`、`src/render2d/shaders/render2d.hlsl`、`docs/api/reference/render2d.md`）**：
  - 新增 `LNV_CANVAS_MAX_PATH_POINTS`（65536）、`LnvFillRule`（`LNV_FILL_NONZERO`/`LNV_FILL_EVEN_ODD`）、`lnv_canvas_push_clip_path`、`lnv_canvas_fill_path`、`lnv_canvas_stroke_path`；
  - `render2d.hlsl` 扩展 `ClipTable` 至 5×`float4`/项（支持解析 SDF 与 R8 遮罩同槽组合）、Group 1 新增 `mask_tex`（binding 8），并新增路径三角形管线入口 `vs_path`/`ps_path`（每顶点 1 像素 AA 覆盖率插值、全渐变/混合/裁剪兼容，且支持 `R8_UNORM` 内部遮罩渲染目标）；用 `tools/shaderc/shaderc.py` 重新生成 DXBC/SPIR-V/MSL。
- **CPU 路径展平、带孔剪耳三角化、1 px AA 与描边展开（`src/render2d/path.c`、`src/render2d/canvas.c`、`src/render2d/render2d.c`）**：
  - 按 Wang 公式做 0.25 物理像素缩放自适应二/三次贝塞尔展平（全部在 `frame_arena` 内完成，稳态零堆分配）；
  - 按双精度面积与绕数分类 `NONZERO`/`EVEN_ODD` 外轮廓与孔洞，采用 Eberly 最右顶点射线法桥接多孔后执行健壮剪耳三角化（保证任意输入含自交不崩溃、无翻转三角形、位一致确定性），并仅在原始外/孔边界生成 1 物理像素 AA 边缘带（内部桥接边无接缝）；
  - 描边支持 `BUTT`/`ROUND`/`SQUARE` 线帽、`ROUND`/`MITER`/`BEVEL` 接头与 `miter_limit` 退回斜角，并在弯折内侧做非重叠内斜接裁切；`lnv_canvas_stroke_polyline` 的 `MITER`/`BEVEL` 接头改走路径描边（RFC-0007 §4）；
  - `lnv_canvas_push_clip_path` 经池化 `R8_UNORM` 纹理光栅化遮罩，按 `sort_key = 2 * color_depth + is_mask` 拓扑排序支持任意层嵌套路径裁剪及与解析圆角裁剪组合，未使用遮罩出栈自动裁除。
- **测试与 Fuzz（`tests/render2d/test_render2d.c`、`tests/fuzz/fuzz_r2d_path.c`、`.github/workflows/ci.yml`）**：
  - 新增 `path_tessellation_properties`（凹 L 形、单/双孔、三环同心圆、CW+CW 的 `NONZERO`/`EVEN_ODD`、1×/2× 贝塞尔圆面积守恒，无翻转三角形，五角星自交位一致确定性，锐角 `miter_limit` 退回）、`paths_and_clip_path`（洞填充、渐变、对角 AA、折线 `MITER`/`BEVEL`、嵌套 R8×R8 与 R8×SDF 裁剪、`MULTIPLY` 重叠、校验错误与 8 帧稳态零堆分配）、`layer_pool_reclaim`；
  - 新增 `fuzz_r2d_path`（语料 5 组，覆盖非法动词/计数、IEEE-754 极值/NaN/Inf、复杂自交与描边不变量，接入 CMake 与 CI 60 s libFuzzer 冒烟；保留 Core 文件路径规范化的既有 `fuzz_path`）。

### 下一步
- 按 `AGENTS.md §3.7` 队列继续 `T2-R2D-02` PR 3（自定义片段着色器、`tools/shaderc` Render2D 自定义模式与三后端多 DPI Golden），随后推进 `T2-R2D-03`（字形绘制）与 `T2-POC-T2`（彩色 Emoji）。

---

## 2026-12-06 · Neon · T2-R2D-02 PR 1：嵌套圆角/旋转裁剪遮罩层、`push_layer` 透明度与混合图层、离屏纹理池与离屏渲染（分支 `neon/T2-R2D-02-clip-layers`）

状态：`in progress`（T2-R2D-02 按 3 个 PR 推进，本 PR 为 PR 1/3：嵌套解析裁剪、图层、尺寸分桶离屏纹理池与任意纹理离屏一致验证；PR 2 为路径填充/描边/路径裁剪 + `fuzz_path`，PR 3 为自定义片段着色器与三后端 Golden。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 通过 `render2d.d3d11` 与 `render2d.vulkan` 11/11（软件 WARP + lavapipe 以及硬件 D3D11 调试层 + 硬件 Vulkan Khronos 验证层均零警告通过）与 `check_repo.py`；macOS Metal 与 Linux 待本 PR CI 验证）。

### 做了什么
- **公共头与 API 参考（`include/lunivect/render2d.h`、`docs/api/reference/render2d.md`）**：按 RFC-0007 §6 新增 `LNV_CANVAS_MAX_LAYER_DEPTH`（8）、`LnvCanvasLayer`（以 `LNV_DESC_HAS` 检查前向兼容 `size`）与 `lnv_canvas_push_layer`。
- **尺寸分桶离屏纹理池与深度优先多通道执行（`src/render2d/render2d.c`、`src/render2d/render2d_internal.h`）**：
  - 按 64 px（≤ 256）及 2 的幂（> 256，夹至 `max_texture_2d`）分桶复用 `RENDER_TARGET | SAMPLED` 离屏纹理，依据 RFC-0009（`lnv_gpu_current_frame` / `lnv_gpu_completed_frame`）精确判断回收时机，设备丢失恢复时自动清零复用计数；
  - `lnv_render2d_end` 在帧 Arena 内按 `depth` 降序对所有活跃离屏通道计数排序，单次 `lnv_gpu_frame_alloc` 上传全部实例并在主通道之前深度优先执行全部子图层/遮罩通道（无图层时零开销直通）；空内容图层在 `pop` 时直接裁掉并归还纹理槽，不发 GPU 通道。
- **图层与嵌套解析裁剪（`src/render2d/canvas.c`、`docs/status/feature-matrix.md`）**：
  - `r2d_phys_transform` 减去当前通道物理原点 `(pass_origin_x, pass_origin_y)`，使子通道内所有图元、渐变、像素对齐与单层 SDF 裁剪在整数平移下保持精确一致；
  - `lnv_canvas_push_layer` 支持显式边界或空边界继承当前裁剪区、组不透明度（`opacity`）与 `NORMAL`/`ADD`/`SCREEN`/`MULTIPLY` 混合模式，兼容 UNORM 与线性 `_SRGB`/`RGBA16_FLOAT` 目标；
  - `r2d_push_analytical_clip` 在已有活跃解析裁剪时不再返回 `LNV_ERR_NOT_IMPLEMENTED`，自动提升为池化离屏裁剪遮罩通道（支持 2–8 层嵌套圆角/旋转裁剪精确相交），并从 `docs/status/feature-matrix.md` 未实现表移除 `r2d_push_analytical_clip`。
- **测试（`tests/render2d/test_render2d.c`）**：
  - 更新 `validate` 覆盖 `LnvCanvasLayer` 前向兼容 `size`、越界 `opacity` 与超深 `LNV_CANVAS_MAX_LAYER_DEPTH`；
  - 新增 `render2d.<backend>.layers_and_nested_clips`：验证 3 层嵌套圆角/旋转裁剪、`push_layer(0.5)` 组不透明度（重叠处无底层透色）、`ADD`/`MULTIPLY` 与嵌套图层、空边界/空内容裁除、离屏渲染到任意纹理再 `draw_texture` 与直接上屏逐像素 0 差值、8 帧稳态零堆分配及设备丢失恢复。

### 下一步
- 已达 `AGENTS.md §3.7` 待审 PR 上限（PR #58、#59、本 PR），待 Claude 审查合流后继续 `T2-R2D-02` PR 2（路径填充/描边/路径裁剪 + `fuzz_path`）与 PR 3（自定义着色器 + 三后端 Golden）。

---

## 2026-12-06 · Neon · T2-TEXT-01 跟进：KI-041 跨样式整形上下文、`caret.c` 日志与 TD-015/TD-016（分支 `neon/T2-TEXT-01-followups`）

状态：`in progress`（响应 Claude 对 PR #54/#56/#57 审查中标为"放到下一个 PR"的 3 项跟进。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release` 通过 `text.core` 13/13、`fuzz.font.replay`、`fuzz.text_layout.replay` 与 `check_repo.py`；全平台待本 PR CI 验证）。

### 做了什么
- **KI-041（[KNOWN_ISSUES.md](KNOWN_ISSUES.md)、`src/text/layout.c`、`src/text/text_internal.h`）**：
  - 登记并关闭 KI-041：`ly_shape_slice` 改用 `hb_buffer_add_codepoints` 传入切片前后各最多 5 个码位（HarfBuzz `CONTEXT_LENGTH`）的段落（Stage 5）或行（Stage 7）上下文，并将输出 `cluster` 码位下标经 `byte_starts` 换算回相对切片起点的 UTF-8 字节偏移；
  - 整形缓存（`LnvTextShapeEntry_`）键纳入前后上下文原始字节与 `(pre_len, slice_len)`，避免独立片段与词中片段互相污染；
  - 先写失败测试再修：`tests/text/test_text.c` 新增 `text.layout_style_boundary_context`（构造含 `GSUB` `arab` `init`/`medi`/`fina` 查表的合成字体验证 `"بببب"` 单样式 vs 换色拆分字形 ID 完全一致且缓存隔离；Windows 另验系统字体 `"محمد"` 换色拆分与单样式字形 ID 完全一致）。
- **`caret.c` Debug 警告改走 Core 日志（`src/text/caret.c`）**：
  - `ct_snap_offset` 的非字素簇边界一次性 Debug 警告去掉 `fprintf(stderr, ...)` 与 `<stdio.h>`，改为经 `layout->fonts->engine->ctx` 调用 `LNV_LOG_WARNF(..., "text", ...)`，保留原子"只警告一次"计数器；在 `text.caret_hit_test_selection_move` 用 `LnvLogSink` 核对 Debug 下仅触发一次。
- **技术债登记（[TECH_DEBT.md](TECH_DEBT.md)）**：
  - 新增 **TD-015**（SheenBidi 3.0 `SB_CONFIG_DISABLE_SCRATCH_MEMORY`）与 **TD-016**（FreeType 2.13.3 `lnv_freetype` `-fno-sanitize=pointer-overflow`），均注明升级库时重新检查可去掉即去掉，且向上游报告前须先征得负责人同意。

### 下一步
- 按 `AGENTS.md §3.7` 持续工作队列，继续起草 `T2-RFC-04`（`docs/rfc/0010-animation-api.md`）与实现 `T2-R2D-02`。

---

## 2026-12-06 · Neon · T2-TEXT-01 PR 4：`core/path.h`、FreeType 灰度光栅化与字形轮廓、`fuzz_font` / `fuzz_text_layout` 与任务收尾（分支 `neon/T2-TEXT-01-raster`，目标分支 `neon/T2-TEXT-01-caret`）

状态：`in progress`（T2-TEXT-01 全部 4 个 PR 已就绪：PR #53 已合并，PR #54、PR #56 均 CI 12/12 绿待审，本 PR 为 PR 4/4，待 CI 12/12（含 `fuzz_font` 与 `fuzz_text_layout` 60 s libFuzzer 冒烟）与 Claude 审查合并后正式闭环 `T2-TEXT-01`。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（`LNV_BUILD_SHARED=ON`）通过 `text.core` 12/12、`fuzz.font.replay`、`fuzz.text_layout.replay`、`cpp.headers` 与 `check_repo.py`；macOS Core Text 与 Android `AFontMatcher` 留各自平台文本任务）。

### 做了什么
- **Core 路径类型（RFC-0007 §7，`include/lunivect/core/path.h`、`src/core/path.c`）**：
  - 定义 `LnvPathVerb`（`MOVE_TO`/`LINE_TO`/`QUAD_TO`/`CUBIC_TO`/`CLOSE`）、`LnvPathData` 与 `lnv_path_validate`（检查动词合法性、点数精确匹配、坐标有限性，任意线程）；
  - 接入 `include/lunivect/core.h`、`src/core/CMakeLists.txt`、`tests/cpp/core_unity.cpp`、合并发行版与 `docs/api/reference/core.md`。
- **属主线程 FreeType 光栅化与矢量轮廓（RFC-0008 §7，`include/lunivect/text.h`、`src/text/raster.c`）**：
  - 新增 `LnvGlyphRasterMode`、`LnvGlyphHinting`、`LnvGlyphRasterDesc`、`LnvGlyphBitmap`、`lnv_text_rasterize_glyph`、`lnv_text_glyph_outline` 并重新生成 `docs/api/reference/text.md`；
  - 引擎内维护属主线程专用的 32 槽 `FT_Face` LRU 缓存（自动经 `FT_Set_Var_Design_Coordinates` 同步可变字体轴坐标）、可复用灰度位图缓冲与可复用轮廓动词/点缓冲；跨线程调用返回 `LNV_ERR_WRONG_THREAD`；
  - `lnv_text_rasterize_glyph`：支持 8 位灰度抗锯齿、1/4 像素水平亚像素位移（`subpixel_x 0..3`）、`NONE`/`LIGHT` 提示、合体粗体（`FT_Outline_Embolden`）与 12° 合体倾斜（`FT_Outline_Transform`），`size_px > 512` 返回 `LNV_ERR_LIMIT_EXCEEDED`，空白字形返回 `0×0`；
  - `lnv_text_glyph_outline`：经 `FT_Outline_Decompose` 输出 y 向下、以画笔位置为原点的 `LnvPathData`（纯位图字形返回 `LNV_ERR_NOT_FOUND`，超大显示字号通过 1024 钳位 + 二次缩放防 26.6 定点溢出）。
- **单元测试与 Fuzz 目标（`tests/text/test_text.c`、`tests/fuzz/fuzz_font.c`、`tests/fuzz/fuzz_text_layout.c`、`.github/workflows/ci.yml`）**：
  - `text.raster_and_outlines`：构造含真实 400×700 方块轮廓的最小 TTF，覆盖 `lnv_path_validate`、`size_px > 512`、空白字形、实心像素覆盖、LIGHT 提示与亚像素、合体粗/斜体、轮廓 y 向下校验与大字号 2000、工作线程拒绝 `LNV_ERR_WRONG_THREAD`、借用字体缓冲释放后重新加载同字节字体的回归测试及零泄漏；
  - 新增 `fuzz_font`（加载、HarfBuzz 整形、FreeType 光栅化、轮廓提取 + `lnv_path_validate`）与 `fuzz_text_layout`（随机样式/选项/UTF-8 排版 + 命中/光标/选区/移动），使用静默日志槽、附轻量种子语料并接入 `tests/CMakeLists.txt` 与 CI 60 s libFuzzer 冒烟任务；
  - **CI 暴露并当场修复的三个并发/生命周期/上游 Sanitizer 问题**：
    1. `fuzz_font` 在 Linux ASan 下检出借用字体缓冲（`!blob->owned`）在 `lnv_font_collection_release` 后仍被 `engine->ft_cache` 按 `face_id` 缓存并在释放原缓冲后复用导致 UAF：改为仅对自有 `blob` 增持引用计数、新增 `ft_cache_gen` 原子代号与 `blob_ptr` 身份比对，在集合析构时递增代号（属主线程上同步驱逐，跨线程析构由下次光栅化驱逐）并补齐 `win-msvc-asan` 可复现的回归测试；
    2. `linux-clang-tsan` 检出上游 SheenBidi 3.0 `SBAllocator.c` 全局无锁暂存栈（`DetachBuffer`/`RecycleBuffer` 对 `buffer->next` 的非原子并发读写）数据竞争：在 `third_party/CMakeLists.txt` 为 `lnv_sheenbidi` 开启上游官方宏 `SB_CONFIG_DISABLE_SCRATCH_MEMORY`（已随 PR #54 合入，不修改 `third_party/sheenbidi/` 上游源码，保持 `MANIFEST.json` 哈希不变）；
    3. `fuzz_font` 在 65 536+ 次变异后于 Linux UBSan 检出上游 FreeType 2.13.3 `ftgloadr.c:156/159` 对 `base.extra_points` 做 `NULL + 0` 运算（同文件 149–151 行用了 `FT_OFFSET`，156/159 行遗漏）：在 `third_party/CMakeLists.txt` 仅对 `lnv_freetype` 加上 `-fno-sanitize=pointer-overflow`（保留 ASan 与其余全部 UBSan 检查，且不修改上游源码）。
  - 更新 `TASKS.md` 与 `docs/status/feature-matrix.md`。

### 下一步
- 已达 AGENTS §3.7 待审 PR 上限（3 个：PR #54、#56 与本 PR），等待 Claude 审查意见并及时响应；待合并后推进下一队列任务（`T2-R2D-02` / `T2-R2D-03`）。

---

## 2026-12-06 · Neon · T2-TEXT-01 PR 3：命中测试、光标、选区矩形与视觉/逻辑导航（分支 `neon/T2-TEXT-01-caret`，目标分支 `neon/T2-TEXT-01-layout`）

状态：`in progress`（T2-TEXT-01 PR 3/4，基于 PR #54 分支 `neon/T2-TEXT-01-layout`；待 PR #54 合并后合流。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan`、`win-msvc-release`（`LNV_BUILD_SHARED=ON`）通过 `text.core` 11/11 与 `check_repo.py`，Linux/macOS/Android 待本 PR CI 验证）。

### 做了什么
- **扩展公共头与 API 参考（`include/lunivect/text.h`、`docs/api/reference/text.md`）**：按 RFC-0008 §6 新增 `LnvTextAffinity`、`LnvTextPosition`、`LnvTextCaret`、`LnvTextMovement` 及 4 个 `LNV_API` 函数（`lnv_text_layout_hit_test`、`lnv_text_layout_caret`、`lnv_text_layout_selection_rects`、`lnv_text_layout_move`），接入 `CMakeLists.txt` 与 `tests/cpp/all_unity.cpp`。
- **统一视觉字素簇几何模型（`src/text/caret.c`）**：
  - 将每行字形跑段按 HarfBuzz cluster 聚合后结合 `libunibreak` UAX #29 拆分为视觉从左到右的字素簇包围盒；
  - 多字素簇连字优先查 HarfBuzz `hb_ot_layout_get_ligature_carets`（`GDEF` LigCaretList），字体无此表时按字素簇数等分（RTL 从右往左数，ADR-0005 决策 9）；
  - 非字素簇边界的 UTF-8 字节偏移自动吸附至最近边界，并在 Debug 构建通过原子标记仅警告一次（TSan 安全）；
  - 命中测试支持行内左右半区判断与越界钳制；光标支持软换行 `UPSTREAM`/`DOWNSTREAM` 归属与双向边界主/次双光标（`has_secondary`）；选区支持跨行与双向不连续多矩形合并输出；导航支持按视觉槽位单调左右跨双向边界移动、视觉词移动、视觉行首/行尾及逻辑字素簇前移/退格。
- **单元测试（`tests/text/test_text.c`：`text.caret_hit_test_selection_move`）**：覆盖命中测试、软换行双亲和光标、非边界字节吸附、双向边界主/次光标互换、双向不连续选区（单行 2 矩形）、混合 LTR/RTL 12 步单调视觉左右移动、词/逻辑导航及 Windows 阿拉伯语 `"لا"` 连字内部光标切分。

### 下一步
- 等待本 PR CI 12/12 通过后继续开 PR 4/4（`include/lunivect/core/path.h`、FreeType 灰度光栅化与字形轮廓、`fuzz_font` + 排版 fuzz，关闭 `T2-TEXT-01`）。

---

## 2026-12-06 · Neon · T2-TEXT-01 PR 2：段落排版流水线 ①–⑧、并发排版与 Unicode 17.0.0 核对（分支 `neon/T2-TEXT-01-layout`）

状态：`in progress`（T2-TEXT-01 PR 2/4；PR 1 #53 已合并。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan` 与 `LNV_BUILD_SHARED=ON` 通过 `text.core` 10/10、`cpp.headers`、`check_repo.py` 及 Unicode 17.0.0 官方 `GraphemeBreakTest`/`LineBreakTest` 核对；Linux TSan/ASan/fontconfig、macOS 与 Android 交叉编译待本 PR CI 验证）。

### 做了什么
- **响应 PR #53 审查必改项**：从 `third_party/CMakeLists.txt` 去掉 `HB_NO_BITMAP`，避免连带定义 `HB_NO_OT_FONT_BITMAP` 关掉 HarfBuzz 对 `sbix`/`CBDT` 位图彩色字形的范围计算与绘制（ADR-0005 决策 6，待 PoC-T2 定方案）。
- **扩展公共头与 API 参考（`include/lunivect/text.h`、`docs/api/reference/text.md`）**：按 RFC-0008 §3–§5 新增样式/装饰线、排版描述、度量/行/字形跑段/装饰线查询类型及 8 个 `LNV_API` 函数（`lnv_text_layout_create/destroy/metrics/line/run_count/run/decoration_count/decoration`），保持仅依赖 `lunivect/core.h` 且 C17/C++17 双编译（同步接入 `tests/cpp/all_unity.cpp`）。
- **引擎并发基础设施（`src/text/text_engine.c`、`src/text/text_internal.h`）**：
  - 锁保护每线程复用池（`hb_buffer_t` + `SBScriptLocatorRef`，调用方独占弹出/归还，销毁引擎时统一释放，避免 TLS 线程退出引发 LeakSanitizer 泄漏）；
  - 4 MiB 共享 LRU 整形缓存（Text §8，锁保护，按 `(face_id, script, dir, lang, features, raw_utf8_bytes)` 缓存 `upem` 单位 HarfBuzz 输出，跨字号复用）。
- **段落排版管线 ①–⑧（`src/text/layout.c`）**：
  - UTF-8 宽容解码（非法序列经 `lnv_utf8_decode` 转 `U+FFFD` 同时保留原始字节偏移不漂移）；
  - ①② SheenBidi 段落切分与 UAX #9 双向分析（`AUTO` P2–P3 / `LTR` / `RTL`）；
  - ③ `SBScriptLocator`（UAX #24）脚本分段；
  - ④ 逐字素簇字体选择与回退缓存（缺失时用主字体整形 `.notdef` 并计入 `missing_glyphs`，制表符按 `tab_size` 停靠位展开）；
  - ⑤ HarfBuzz `hb-ot` 整形 + 整形缓存 + 非连写脚本字距 `letter_spacing`；
  - ⑥ `libunibreak` UAX #14（`NORMAL` vs `STRICT` `-strict` 后缀，ADR-0005 决策 8）+ Windows DirectWrite SA 脚本词级断点（ADR-0005 决策 7）+ `WRAP_WORD`/`WRAP_CHAR`/`WRAP_NONE` + 超宽单词字素簇折行 + `max_lines` / `WRAP_NONE` 截断与 `ELLIPSIS`（优先 U+2026，无字形时回退 `"..."`）；
  - ⑦ SheenBidi `SBParagraphCreateLine`（UAX #9 L1–L2 行内视觉重排），被折行切断的跑段自动精确重整形；
  - ⑧ RFC-0008 §4 行高公式（`line_height == 0` 取行内字体最大 ascent/descent/gap 之和、不取整无下限；`line_height > 0` 按 `line_height × styles[0].size` 与 CSS half-leading 上下平分）、水平对齐（`max_width == 0` 以最宽行为准）、装饰线（`post` 下划线 / `OS/2` 删除线、`THICK` 两倍粗、同样式相邻合并）。
- **测试与 Unicode 17.0.0 官方一致性报告**：
  - `tests/text/test_text.c` 新增 5 组测试（共 10 项）：参数与前向兼容校验、行高/对齐/制表符/字距/装饰线合并、折行/截断/省略号/非法 UTF-8/`.notdef`、双向 L1–L2 与 `NORMAL`/`STRICT` 折行及中文标点禁则（Windows 另验汉字分流与泰语 SA 折行）、**8 线程并发排版与单线程参考逐字形逐像素位一致验证**（将由 CI `linux-clang-tsan` 覆盖）；
  - 新增 `tests/text/test_unicode_breaks.c`（`lnv_text_unicode`）与报告 [docs/text/unicode-conformance.md](docs/text/unicode-conformance.md)：官方 Unicode 17.0.0 `GraphemeBreakTest.txt` 正向 766/766（100.00%）、反向 766/766（100.00%）；`LineBreakTest.txt` `NORMAL` 19 196/19 338（99.27%，差异全部为 CJ normal/strict）、`STRICT` 19 338/19 338（100.00%）。

### 下一步
- 等待 PR 2 CI 12/12（重点观察 `linux-clang-tsan`、`linux-clang-asan` 与 `shared.exports`）及 Claude 审查合并；
- 合并后继续 PR 3（命中测试、光标含 `GDEF` LigCaretList / 字素簇等分与双向主次光标、选区矩形、按字素簇/词移动）与 PR 4（`core/path.h`、FreeType 灰度光栅化与字形轮廓、`fuzz_font` + 排版 fuzz、关闭 `T2-TEXT-01`）。

---

## 2026-12-06 · Claude · 路线调整：Studio 独立、Opus 优先；Neon 持续工作（分支 `claude/roadmap-opus-first`）

状态：`implemented`（只改文档，没有代码改动；等 PR 的 CI）。

### 做了什么
- `ROADMAP.md`：Phase 3 改为 Opus 路线（Audio、Media 的音频部分、Opus 所需控件、Layout v1 冻结、`layoutc`、热重载），Phase 4 完成 Opus 迁移；Studio 列为独立项目，Layout v1 冻结之后开工。Phase 3、4 的 DoD 相应改写。
- `docs/validation/01-reference-apps.md`、`docs/architecture/01-product-positioning.md`：Opus 改为 Phase 3 开始、Phase 4 完成；Studio 不再是 1.0 的条件。
- `AGENTS.md` §3 第 7 条：持续工作规则（提交 PR 后不等审查、叠加分支、最多 3 个待审 PR、何时停下来问、汇报格式）。
- `TASKS.md`：Phase 2 的"任务队列（Neon）"；T2-RFC-04 改为 Neon 起草、Claude 审定。
- `DECISIONS.md`：两条 2026-12-06 记录。

### 下一步
- Neon：按 `TASKS.md` 的任务队列做，从 T2-TEXT-01 PR 2 开始。
- Claude：写 RFC-03（UI 核心与 App 增补），它挡着 T2-META-01、T2-UI-01；按批审查 Neon 的 PR；Phase 2 之后写 Audio、Media 的 RFC。

---

## 2026-12-06 · Neon · T2-TEXT-01 PR 1：Text 模块地基、字体集合/匹配/回退与 UAX #29 边界（分支 `neon/T2-TEXT-01-core`）

状态：`in progress`（T2-TEXT-01 按 4 个 PR 推进，本 PR 为 PR 1/4：引擎、`LnvFontCollection`、字体发现/匹配/回退缓存、`LnvFontFace` 度量与 UAX #29 边界。已在 Windows 本机 `win-msvc-debug`、`win-clang-debug`、`win-msvc-asan` 通过 `text.core` 5/5、`cpp.headers`、`deps.text`、`check_repo.py` 与 `LNV_BUILD_SHARED=ON`；Linux fontconfig、Linux TSan/ASan、macOS 与 Android 交叉编译待 CI 验证；macOS Core Text 与 Android `AFontMatcher` 留待各自平台文本任务）。

### 做了什么
- **响应 PR #52 审查后续项**：在 `HANDOFF.md`（PR #52 节）与 `docs/status/feature-matrix.md` 的 Render2D 行补全了与 `02-renderer2d.md §11` 研发目标的对比（批次 10 达 `≤ 30` 目标；CPU 合计 P50 `1.006 ms` 略超 `≤ 1.0 ms` 目标 `+0.6%`，且系 `i7-14650HX` 上用 A8 四边形代替真实字形的结果，R2 级设备与真实文字只会更慢，优化留到 `T2-BENCH-02`）。
- **HarfBuzz 精简配置与 `/O1`/`-Os` 实测（ADR-0005 决策 6）**：
  - 在 `third_party/CMakeLists.txt` 为 `lnv_harfbuzz` 配置自定义 `HB_NO_*` 精简宏集（保留 `VAR`/`MT`/`METRICS`/`LEGACY`/`DRAW`/`COLOR`/`PAINT` 与 `GDEF` LigCaretList，仅非 Apple 定义 `HB_NO_AAT`），并将 4 个静态文本库加入 `LunivectTargets` 导出集；
  - 实测 60 000 次多脚本（Latin/Arabic/Devanagari/CJK，7 轮中位数，校验和一致）整形：MSVC `/O2` `287.19–298.70 ms`（可执行 856.0 KiB）vs `/O1` `333.87–342.65 ms`（728.5 KiB，-127.5 KiB，**慢 15.9%–19.3%**）；Clang `-O2` `240.29 ms`（822.5 KiB）vs `-Os` `359.39 ms`（747.0 KiB，-75.5 KiB，**慢 49.6%**）。两者均超过 ADR-0005 决策 6 的 `≤ 10%` 门槛，因此不启用 `/O1`/`-Os`，保留标准 Release 优化。
- **新模块 `Lunivect::Text`（`include/lunivect/text.h`、`src/text/`）**：
  - `include/lunivect/text.h`：纯 C17/C++17 公共头，仅依赖 `lunivect/core.h`，只声明 PR 1 已实现的类型与函数（零空壳），已同步更新 `docs/api/reference/text.md`、`CMakeLists.txt`（含 `LNV_BUILD_SHARED`）、`include/lunivect.h`、`tests/cpp/all_unity.cpp`；
  - **引擎与不可变引用计数集合**（`src/text/text_engine.c`）：`lnv_text_engine_create/destroy`、`lnv_font_collection_create/retain/release`；加载应用字体（路径或只读内存）时在属主线程做 FreeType 合法性校验，之后工作线程仅接触不可变 `hb_face_t`/`hb_font_t`（`hb-ot`）与纯 C SFNT 表解析，不跨线程共享 FreeType；按引擎分配稳定 `face_id`；`lnv_font_face_metrics` 按 RFC-0008 §4 处理 `hhea` 与 `OS/2 USE_TYPO_METRICS`；
  - **字体匹配、可变字体与回退缓存**（`src/text/font_match.c`）：CSS 字体族列表解析、CSS Fonts Level 4 评分、可变字体实例化（`wght`/`wdth`/`slnt`/`ital`/`opsz` + 显式轴）、合体粗体/斜体标记、逐字素簇覆盖检查（含 VS15/VS16 与 ZWJ 整体处理）与锁保护 LRU 回退缓存（ADR-0005 决策 11）；
  - **平台后端**：Windows DirectWrite（`src/text/platform_win.cpp`：`IDWriteFactory2` 系统集合与 `IDWriteFontFallback::MapCharacters` 按 BCP-47 汉字分流 + `IDWriteTextAnalyzer::AnalyzeLineBreakpoints` SA 泰语词级断点，ADR-0005 决策 7）、Linux fontconfig（`src/text/platform_linux.c`：独立 `FcConfig` 实例避免全局泄漏、`zh-Hans`/`zh-Hant` 规范化；CI 已补充 `libfontconfig-dev fonts-dejavu-core`）、macOS/Android 占位（`src/text/platform_stub.c`，应用字体仍完整可用）；
  - **纯文本 UAX #29 边界**（`src/text/boundaries.c`）：`lnv_text_next/prev_grapheme` 与 `lnv_text_next/prev_word`，底层统一走 `libunibreak`，对非合法 UTF-8 字节也保证单调推进。
- **单元测试（`tests/text/test_text.c`）**：程序化构造最小合法 TrueType 字体（常规/粗体 + `hhea` vs `OS/2 USE_TYPO_METRICS` 对比），覆盖参数与破坏数据校验、字体匹配与度量、4 线程并发匹配与引用计数释放安全、Windows DirectWrite 汉字分流（`zh-Hans` `Microsoft YaHei UI` vs `ja` `Yu Gothic UI`）与泰语 SA 断行（5 处内部词断点）、UAX #29 字素簇与词边界。

### 下一步
- 等 PR 1 CI 全绿与 Claude 审查合并；
- 合并后依次推进 `T2-TEXT-01` PR 2（段落排版流水线 ①–⑧ + Linux TSan 并发排版测试 + Unicode 官方 GraphemeBreakTest/LineBreakTest）、PR 3（命中/光标/选区/移动）与 PR 4（`core/path.h`、FreeType 灰度光栅化与字形轮廓、`fuzz_font` + 排版 fuzz、关闭 `T2-TEXT-01`）。

---

## 2026-12-05 · Claude · RFC-0009：GPU 帧查询（KI-040 的前提）

状态：implemented（`gpu.frames.frame_queries` 在本机 `win-msvc-debug` 通过，`gpu.frames.*` 与 `gpu.validate` 共 21 项通过；其余平台等 PR 的 CI）。

### 做了什么
- `include/lunivect/gpu.h`、`src/gpu/common/device.c`：新增 `lnv_gpu_current_frame`（打开的帧，帧外为 0）、`lnv_gpu_completed_frame`（GPU 已完成的最高帧，轮询后端或取宿主报告的值，不等待）。不在属主线程时两者都返回 0。
- `tests/gpu/test_gpu.c`：`gpu.frames.frame_queries`，覆盖后端报告和宿主报告两种完成方式，以及设备丢失。
- `docs/rfc/0009-gpu-frame-queries.md`、DECISIONS、KNOWN_ISSUES（KI-040）、重新生成的 API 参考。

### 为什么
审查 PR #50 时发现：Render2D 拿不到 GPU 帧号，只能根据上传环的分配推测，同一帧里上传环换块时会多计数，图集空间可能被过早复用（KI-040）。

### 下一步
- Neon：T2-R2D-01 PR 3 里改用这两个函数，删掉推测和 `gpu_frame_counter`，加回归测试，然后关闭 KI-040。

---

## 2026-12-05 · Neon · T2-R2D-01 PR 3：关闭 KI-040、多 DPI 三后端 Golden 与 §11 基准报告（分支 `neon/T2-R2D-01-golden-bench`，PR #52）

状态：`done (CI)`（T2-R2D-01 全部 3 个 PR 完成：#49、#50 已合并，#52 待 Claude 审查合并。Windows 本机 `win-msvc-debug` 60/60、`win-clang-debug`、Release 基准与 `check_repo.py` 通过，三后端 WARP / lavapipe / Metal CI 的 1.0/1.25/1.5/2.0 多 DPI Golden 全部 0 像素超 2/255。未在 Android 实机与非 NVIDIA 硬件 GPU 上运行 Render2D）。

### 做了什么
- **改掉帧推测并关闭 KI-040**：
  - 删除 `lnv_gpu_frame_alloc` 探针、`gpu_frame_counter`、`last_probe_*` 和 `retire_frame`；
  - `lnv_render2d_begin` 改用 `lnv_gpu_current_frame(r->device) != 0` 判断打开帧，图片 `last_used_frame` 记录 `lnv_gpu_current_frame`，图集回收条件改为 `lnv_gpu_completed_frame(r->device) >= used_frame`；
  - 在 `tests/render2d/test_render2d.c` 新增回归测试 `render2d.<backend>.frame_reclaim`（64 KiB 上传环，单帧内 6 次 `begin` 且每次上传 76.8 KiB 触发换块，销毁图集图片后同帧重建必须报 `LNV_ERR_LIMIT_EXCEEDED` 且原图不损坏，帧完成后成功回收复用）；更新 `KNOWN_ISSUES.md` 关闭 KI-040。
- **渐变缓存哈希索引（回应 #49 审查注记）**：
  - 在 Release 下用 `bench-render2d` 扫描 `gradients = 1..256`（1 500 次查找/帧），实测线性扫描在 256 个不同渐变下使录制耗时从 `0.700 ms` 升至 `0.819 ms`（`+0.119 ms`，占录制 ~14.5%）；
  - 在 `src/render2d/render2d.c` 为 `lnv_r2d_grad_acquire_` 增加无墓碑 O(1) 开放寻址哈希索引（槽位 `2 × grad_capacity`，驱逐时重建，零稳态分配），256 渐变下录制耗时回落至 `0.748 ms`。
- **多 DPI（1.0 / 1.25 / 1.5 / 2.0）三后端 Golden（`tests/golden/golden_render2d.c`）**：
  - 4×4 网格（160×160 DIP → 160 / 200 / 240 / 320 px）覆盖全部 T2-R2D-01 图元、三种渐变与延展模式、盒阴影、四种混合模式与透明度栈、剪刀 + 单层解析圆角裁剪、1 DIP 像素对齐、RGBA8/A8 图集、九宫格与离屏 `draw_texture`，同时校验固定场景批次数上限（`<= 12`）；接入 `lnv_golden_tests` 与 `lnv_golden_shared_tests`（`LNV_BUILD_SHARED` 导出校验）；
  - 参考图全部由工具/CI 实测生成（WARP `d3d11/`、lavapipe `vulkan/`、macOS CI run `47527681484` 制品 `metal/`），三后端两两 × 4 DPI 共 12 组逐像素对比均为 **0 像素超 2/255，最大差 2/255**。
- **§11 第一行场景基准与报告（`benchmarks/render2d/bench_render2d.c`、`tools/bench/bench.py`）**：
  - 实现 `bench-render2d`（2560×1440 离屏目标，10 剪刀区 × 50 卡片 = 10 000 混合 UI 图元 + 2 000 A8 图集四边形代替字形，共 17 000 实例、10 批次；CTest 仅做 5 帧冒烟，不设阈值）；接入 `tools/bench/bench.py --suites render2d`（`B-R2D-UI`）并在 `test_bench.py` 增加自测；
  - 在干净提交 `2c78c2d076f5` 的 `win-msvc-release` 上生成 Schema 校验通过的报告 `reports/2026-12-05-render2d-nvidia-geforce-rtx-4070-laptop-gpu-2c78c2d076f5.{json,md}` + 原始 CSV：`cpu_record_ms` P50 = `0.697 ms`、`cpu_batch_submit_ms` P50 = `0.304 ms`、`cpu_total_ms` P50 = `1.006 ms`（95% CI `1.001–1.013 ms`，min `0.920 ms`）、10 批次、17 000 实例、300 帧稳态堆分配 `0` 次。
  - **与 `02-renderer2d.md §11` 研发目标对比**：批次 10 达到 `≤ 30` 目标；CPU 合计 P50 `1.006 ms` 略超 `≤ 1.0 ms` 目标（`+0.6%`）；这是 `i7-14650HX` 上、用 A8 四边形代替真实字形的结果，R2 级设备和真实文字只会更慢；优化留到 `T2-BENCH-02`。
- **文档收尾**：更新 `TASKS.md`（`T2-R2D-01` → `done`）、`KNOWN_ISSUES.md`（关闭 KI-040）、`docs/status/feature-matrix.md` 与 `HANDOFF.md`。

### 下一步
- 等待 PR #52 CI 全绿与 Claude 审查合并；
- 合并后按计划开工 **`T2-TEXT-01`**（按 RFC-0008 `docs/rfc/0008-text-api.md` 实现 Text 模块核心）。

---

## 2026-12-05 · Neon · T2-R2D-01 PR 2：图集打包、图片、九宫格与外部纹理（分支 `neon/T2-R2D-01-atlas-images`）

状态：`in progress`（T2-R2D-01 PR 2/3；PR 1 #49 已合并。已在 Windows 本机 `win-msvc-debug` 59/59、`win-clang-debug` 4/4、`win-msvc-asan` 4/4 与 `check_repo.py` 通过，待 CI 13/13 与 Claude 审查；PR 3 将补齐多 DPI Golden 与 `02-renderer2d.md §11` CPU 基准并关闭 `T2-R2D-01`。未在 Android 实机与硬件 GPU 上单独测试）。

### 做了什么
- **响应 PR #49 审查意见**：
  - 将 `lnv_render2d_create`、`lnv_render2d_begin` 及新增的 `lnv_render2d_image_create` 的结构尺寸检查由严格 `size != sizeof(...)` 改为 `LNV_DESC_HAS(...)`（API 约定 §2.1），并补充单测验证“大于当前版本尺寸接受、小于第一版尺寸报 `LNV_ERR_INVALID_ARGUMENT`”；
  - 在 `include/lunivect/render2d.h` 的 `LNV_STROKE_CENTER` 注释中明确像素对齐开启时奇数物理宽度会整体向内偏移 0.5 物理像素。
- **图集与图片子系统（RFC-0007 §五，`src/render2d/atlas.c`、`src/render2d/canvas.c`、`src/render2d/render2d.c`）**：
  - 按需懒建 A8（`R8_UNORM`）与 RGBA8（`RGBA8_UNORM`）二维纹理数组图集（`atlas_max_arrays × atlas_layers`）；超过 `atlas_page_size / 2` 或带 `LNV_RENDER2D_IMAGE_DEDICATED` 自动分配独立 2D 纹理；
  - Guillotine（BSSF + 短剩余轴切分 + 相邻空闲矩形合并 + 页空 O(1) 重置）区域打包，每个图集图片四周带 **1 像素边沿复制** 防双线性串色（支持局部 `image_update` 触边时自动同步刷新边沿）；
  - `lnv_render2d_image_create` / `lnv_render2d_image_update` / `lnv_render2d_image_destroy`：支持在 GPU 帧外调用，CPU 像素（RGBA8 直通转预乘）暂存至下一次 `lnv_render2d_begin` 批量上传后立即释放（不保留持久 CPU 拷贝）；释放槽位延迟至 GPU 安全帧后回收复用（满时在帧外允许 `wait_idle` 回收），图集彻底满时返回 `LNV_ERR_LIMIT_EXCEEDED`；
  - 设备丢失恢复：恢复时将已建图集页与独立图片清零为透明，已有句柄保持有效且绘制为透明，直至属主调用 `lnv_render2d_image_update` 重传；
  - `lnv_canvas_draw_image`、`lnv_canvas_draw_nine_patch`、`lnv_canvas_draw_texture`：修正 `render2d.hlsl` 顶点着色器在 +1.5 px AA 扩展四边形上的 UV 映射与片元 UV 钳制，支持 `draw_texture` 在线性目标上采样 `_SRGB`/`RGBA16_FLOAT` 纹理时不二次解码；已重新生成 `src/render2d/shaders/generated/render2d.h` 与 `docs/api/reference/render2d.md` 并更新 `docs/status/feature-matrix.md`。
- **新增测试（`tests/render2d/test_render2d.c`，源树 + 合并发行版双跑）**：
  - `validate` 扩展前向兼容 `size` 验证；
  - `images`：RGBA8 + A8 + 九宫格单批次合批、4× 拉伸双线性 0 串色、带自定义 `row_pitch` 局部触边更新刷新边沿、直通 Alpha 预乘、`pixels=NULL` 透明、`src` 子矩形裁剪、独立 RGBA8/A8 图、离屏 `RENDER_TARGET | SAMPLED` 的 `draw_texture`、失效句柄拒绝；
  - `atlas_limits_recovery`：256×256×1 小图集装满 4 张 126×126 后第 5 张返回 `LNV_ERR_LIMIT_EXCEEDED`、绘制后销毁并重建验证 GPU 延迟回收复用、设备丢失后透明绘制 + 同句柄重传恢复、稳态 10 帧绘制图集与独立图零堆分配。

### 下一步
- 等待 CI 13/13（含 Linux 与 macOS Metal）与 Claude 审查合并 PR 2；
- 随后推进 T2-R2D-01 PR 3：多 DPI（`1.0 / 1.25 / 1.5 / 2.0`）Golden 套件（D3D11 WARP / Vulkan lavapipe / Metal CI）与 `02-renderer2d.md §11` CPU 记录/合批基准，并关闭 `T2-R2D-01`。

---

## 2026-12-05 · Neon · T2-R2D-01 PR 1：Render2D 核心、SDF 图元、渐变、盒阴影、像素对齐与批处理（分支 `neon/T2-R2D-01-primitives`）

状态：`in progress`（T2-R2D-01 拆分为 3 个 PR；本 PR 1 完成核心引擎、uber-shader、全部 SDF 图元/渐变/阴影/单层解析裁剪/像素对齐/批处理/稳态零分配，已在 Windows 本机 `win-msvc-debug` 59/59 与 `win-clang-debug` 通过，`check_repo.py` 9/9 通过，待 CI 12/12 与 Claude 审查；PR 2 做图集/图片/九宫格/`draw_texture`，PR 3 做多 DPI Golden 与 §11 基准。未在 Android 实机与硬件 GPU 上单独测试）。

### 做了什么
- **PoC-7 文档措辞修正**：按 PR #47 审查意见，将 `docs/poc/results/poc-7.md` 与 `HANDOFF.md` 中的 `"T2-AND-03"` 改为 `"正式的 Android 平台后端任务（Phase 3 任务书编号）"`。
- **Core 新增 `LnvInsets`**（`include/lunivect/core/math.h`）：`typedef struct LnvInsets { float left, top, right, bottom; } LnvInsets;` 与 `lnv_insets(...)`。
- **新模块 `Lunivect::Render2D`**（`include/lunivect/render2d.h`、`src/render2d/`、`CMakeLists.txt`、`include/lunivect.h`、`tools/amalgamate/amalgamate.py`、`tools/docs/api_reference.py`、`tools/checks/generated.json`）：
  - 严格按 RFC-0007 仅声明本 PR 已实现的函数（零空壳）；
  - 统一 128 字节（8 × `FLOAT4`）每实例布局 + `SV_VertexID` 实例化四边形 uber-shader（`src/render2d/shaders/render2d.hlsl` → `generated/render2d.h`，经 `shaderc.py` 生成 DXBC / SPIR-V 1.3 / MSL 2.1 并加入 `generated.json` 校验；已预留 4 个图集纹理数组槽 + 1 个扩展纹理槽供 PR 2 零改动接入）；
  - 完整图元：`fill_rect`、`fill_rounded_rect`（四角独立半径 + CSS 溢出缩放）、`fill_ellipse`、`stroke_rect`/`stroke_rounded_rect`/`stroke_ellipse`（`CENTER`/`INSIDE`/`OUTSIDE`）、`stroke_arc`（`BUTT`/`ROUND`/`SQUARE` 与整圆）、`stroke_line`、`stroke_polyline`（胶囊分段；`MITER`/`BEVEL` 接头暂按圆角画并记入 `feature-matrix.md`）、`draw_box_shadow`（解析 `erf` 高斯模糊 + 外阴影抠空）；
  - 渐变（线性/径向/锥形 + `PAD`/`REPEAT`/`REFLECT`）：预乘 sRGB 色带缓存纹理（256 × `gradient_cache_size`），跨帧复用、脏区合并上传、单帧溢出报 `LNV_ERR_LIMIT_EXCEEDED`、设备丢失后自动清空重传；
  - 状态栈（深度上限 64）：变换、剪刀矩形裁剪、单层解析 SDF 裁剪（圆角/旋转矩形，嵌套返回 `LNV_ERR_NOT_IMPLEMENTED` 并登记在 `feature-matrix.md` 未实现表）、透明度、4 种混合模式（`NORMAL`/`ADD`/`SCREEN`/`MULTIPLY`）、像素对齐开关；
  - 像素对齐（RFC-0007 §二）：轴对齐正缩放下矩形/圆角矩形边取整到物理像素、描边宽取整至 ≥ 1 物理像素，轴对齐奇数宽线段对齐到像素中心；
  - 目标格式编码（UNORM 保持 sRGB，`_SRGB`/`RGBA16_FLOAT` 转线性）与按 `(格式, 混合)` 懒建管线；
  - 接入 `LNV_BUILD_SHARED`（`shared.exports`）、`all_unity.cpp`、合并发行版 `render2d` 配置档（`Core + GPU + Render2D`）与 `docs/api/reference/render2d.md`。
- **测试（`tests/render2d/test_render2d.c`，源树 + 合并发行版双跑）**：
  - `validate`（全参数/粘性错误不覆写目标/栈溢出/未出栈/渐变缓存满/嵌套裁剪 `NOT_IMPLEMENTED`）、`primitives`、`pixel_snapping`（1.25 & 1.5 DPI 下 1 DIP 矩形描边与轴对齐线段 0 个半透明边缘像素）、`gradients`、`clip_and_blend`、`batch_and_zero_alloc`（200 混合图元合并为 1 批次 + `LnvTrackingAllocator` 稳态 10 帧 0 次堆分配 + 外部命令缓冲）、`device_loss`（模拟丢失恢复后渐变自动重传）。

### 下一步
- 等待 CI 12/12（含 Linux 与 macOS Metal）与 Claude 审查合并 PR 1；
- 随后推进 T2-R2D-01 PR 2（A8/RGBA8 纹理数组图集打包与 1 px 边沿复制、图片/九宫格/`draw_texture`、设备丢失透明与重传恢复）与 PR 3（多 DPI Golden 三后端 + §11 基准报告）。

---

## 2026-12-05 · Neon · T2-AND-02：Android 窗口 PoC（PoC-7，分支 `neon/T2-AND-02-android-poc`）

状态：`done`（小米 14 Pro / Xiaomi 23116PN5BC、Android 16 / API 36、SM8650、Adreno 750 实体机实测通过，待 Claude 审查合并。**未在其他 Android 机型、API 26–35、Mali/PowerVR GPU、`armeabi-v7a`、分屏多窗口或外接实体键盘上测试**）。

### 做了什么
- **`poc/7-android/`**：独立 Gradle 工程（Gradle 8.9 / AGP 8.2.1 / NDK r30 `30.0.16248370` / Prefab / `ANDROID_STL=c++_shared`），引入 `androidx.games:games-activity:4.4.2`（`game-activity::game-activity_static`），在 `gradle/verification-metadata.xml` 锁定 AAR SHA-256（`16069bb61a34e9cc7a4f6b4cef0ddb9e2f3f61fe781b282787f574f8880ba38e`），经篡改负向测试确认校验生效；不提交 `.aar`/`.apk`/`local.properties`。
- **Vulkan 交换链实机压测（`poc/7-android/data/stress_report.json`）**：直接使用 `Lunivect::Core` + `Lunivect::GPU` Vulkan（`LNV_NATIVE_SURFACE_ANDROID`），随 `APP_CMD_INIT_WINDOW`/`APP_CMD_TERM_WINDOW` 创建/销毁交换链：
  - **50/50 次退后台/恢复通过**：同进程（`pid=11681`），`sc_creates=51`、`sc_destroys=50`，均值 `1.83 s`（`1.531–2.422 s`），前后 `live_bytes=135,552` 零增长；
  - **4/4 次真实旋转通过**：`1080×2400 ↔ 2274×1080`（`sc_resizes=1..4`），稳定 120 FPS（3 898+ 帧），`render_err=0`；
  - **干净退出与 CheckJNI**：`APP_CMD_DESTROY` 退出后 `live_bytes=0`，Debug APK 全程 `-Xcheck:jni` 0 警告/0 错误。
- **GameTextInput 中文输入法真机实测（`poc/7-android/data/ime_events.json`）**：由负责人在小米 14 Pro 实体机操作完成 43 条 `TEXT_INPUT` 事件采集（唤起/收起键盘 `ime_insets=[0,0,0,828] ↔ [0,0,0,0]`、中文词组上屏、连续退格、中英数字标点混输），UTF-8 字节完全无损，0 JNI/ART/Vulkan 错误；实证记录 `selection`/`composingRegion` 为 **UTF-16 码元索引而非 UTF-8 字节偏移**、`GameTextInputState` 为全量幂等快照、退格同时触发 `TEXT_INPUT` 与 `KEYCODE_DEL` 等 4 条正式的 Android 平台后端任务（Phase 3 任务书编号）必避要点。
- **兼容性、体积与正式版建议（`docs/poc/results/poc-7.md`、`poc/7-android/data/apk_sizes.json`）**：
  - NDK 23 预编译静态库与 NDK r30 在 `c++_shared` 下可零警告链接、正常通过 CheckJNI，但无法被 ASan 插桩；且在 Android 16 原厂 ROM 上，官方 `wrap.sh/asan.sh` 同时 `LD_PRELOAD` `libclang_rt.asan-aarch64-android.so` 与 `libc++_shared.so`（或 `LD_PRELOAD` 进 `app_process64`）会直接触发 `SIGILL`；
  - Release APK 中 `libc++_shared.so` 占 **1 423 696 B 原始 / 466 338 B 压缩**，是 `libpoc7_android.so`（295 432 B 原始 / 129 098 B 压缩）的 **4.82× 原始 / 3.61× 压缩**；
  - **建议正式的 Android 平台后端任务（Phase 3 任务书编号）改为从 AGDK Apache-2.0 源码用 NDK r30 + `c++_static` 编译**，彻底消除 `libc++_shared.so` 体积与跨 NDK ABI/Sanitizer 摩擦。
- **文档更新**：新增 `docs/poc/results/poc-7.md`、`poc/7-android/README.md`；更新 `TASKS.md` 与 `KNOWN_ISSUES.md`（KI-021 补充 Android Vulkan 交换链实机已验证）。

### 下一步
- 等待 Claude 审查 T2-AND-02 PR 并合并；
- 随后按安排开工 `T2-R2D-01`（Render2D：图元、批处理与图集，RFC-0007 已 Accepted）或 `T2-TEXT-01`（RFC-0008 已 Accepted）。

---

## 2026-12-05 · Claude · RFC-0008：Text 公共 API（T2-RFC-02 完成）

状态：RFC Accepted；T2-TEXT-01 可以开工（not started）。T2-R2D-03 的公共函数也已定好，它同时依赖 T2-R2D-01 和 T2-TEXT-01。

### 做了什么
- `docs/rfc/0008-text-api.md`：`text.h` 与 `render2d_text.h` 的完整声明和语义。
  - 对象类别与线程：排版可以在任意线程并发进行，光栅化在属主线程；
  - 字体集合：系统字体 + 应用字体，不可变，引用计数；
  - 字体查询、样式与样式跑段；段落排版的选项（方向、对齐、折行、strict、截断、行高、tab）；
  - 结果查询：度量、行、字形跑段、装饰线；
  - 命中测试、光标（含双向主次位置）、选择矩形、视觉移动、字素簇和单词边界；
  - 灰度光栅化、提示方式、字形轮廓；
  - Render2D 画文字的两个函数。
- 回答了 ADR-0005 留给 T2-RFC-02 的四个问题（行高公式、strict、对象类别、自定义分词器），记在 DECISIONS 与 ADR-0005 的修订一节。
- RFC-0007 里"留给 RFC-02"的说法改为指向 RFC-0008。
- 本 PR 基于 #45（RFC-0007），因为用到了 #45 移进 Core 的路径类型。

### 下一步
- Neon：T2-R2D-01 做完后做 T2-TEXT-01（或由负责人安排顺序）。
- Claude：RFC-04（Animation）、RFC-03（UI 核心与 App 增补）。

---

## 2026-12-05 · Claude · RFC-0007：Render2D 公共 API（T2-RFC-01 完成）

状态：RFC Accepted；T2-R2D-01、T2-R2D-02 可以开工（not started）。T2-R2D-03 还要等 T2-TEXT-01 和 RFC-02。

### 做了什么
- `docs/rfc/0007-render2d-api.md`：`render2d.h` 的完整声明和语义。
  - 对象与帧：`LnvRender2D`、`LnvCanvas`，在 GPU 帧内 `begin`/`end`；
  - 坐标、颜色和像素对齐的规则；
  - 统一的状态栈；
  - 图元：矩形、圆角矩形、椭圆、描边、圆弧、线和折线、盒阴影、渐变；
  - 图片：图集、九宫格、任意纹理；
  - 图层、路径、自定义着色器；
  - 统计、上限和零分配要求。
- 字形部分只写了内部要求，公共函数留给 RFC-02。
- `docs/api/01-c-api-conventions.md` 示例 B 按 RFC 和现有 GPU 接口重写；`02-renderer2d.md` 加了"API 以 RFC-0007 为准"的说明。
- DECISIONS.md、TASKS.md（T2-RFC-01 → done）。

### 下一步
- Neon：T2-R2D-01（每个 PR 只声明它实现了的函数）。
- Claude：接着写 RFC-02（Text）、RFC-04（Animation）、RFC-03（UI 与 App 增补）。

---

## 2026-12-05 · Claude · GameActivity 下载获批，T2-AND-02 解除阻塞

状态：T2-AND-02 not started（不再 blocked）。

### 做了什么
- 负责人批准下载 `androidx.games:games-activity:4.4.2`。Claude 下载后核对：1 845 126 字节，sha256、sha1 都与 Google Maven 发布的值一致。哈希、内容和用法都记在 DECISIONS.md 2026-12-05。
- 下载的 AAR 只用于核对，没有提交进仓库。PoC 用 Gradle 依赖引入，并在 `gradle/verification-metadata.xml` 里锁定 sha256。
- TASKS.md、phase2-taskbook（T2-AND-02 的前置条件、§5）同步更新。

### 注意
- 这个 AAR 只有预编译静态库（NDK 23，`c++_shared`），没有源码。PoC 要验证它能否与 NDK r30 编译的代码一起链接，结论写进 `docs/poc/results/poc-7.md`，并给出产品用预编译库还是从 AGDK 源码编译的建议。
- 中文输入（GameTextInput）一项需要有人在小米 14 Pro 上实际操作，请事先约好负责人。

---

## 2026-12-05 · Neon · T2-MTL-01 PR 4：RFC-0006 Metal 嵌入接口与收尾（分支 `neon/T2-MTL-01-metal-embed`，PR #42）

状态：`done (CI)`（PR #38、#40、#41 已合并；PR #42 已在 CI 12/12 通过，待 Claude 审查合并。**未在真机 Apple Silicon、Intel Mac、iOS 上测试**；Metal GPU 计时按 KI-038 不在 T2-MTL-01 实现）。

### 做了什么
- **`include/lunivect/gpu_metal.h`**（RFC-0006、ADR-0012）：
  - 纯 C17/C++17 公共头文件，不包含任何 Apple 系统头文件，所有原生对象以 `void *` 传递；
  - 声明 `LnvGpuMetalImport`、`LnvGpuMetalTextureImport`、`lnv_gpu_device_import_metal`、`lnv_gpu_metal_set_command_buffer`、`lnv_gpu_device_restore_metal`、`lnv_gpu_texture_import_metal`、`lnv_gpu_metal_device`、`lnv_gpu_metal_command_queue`。
- **`src/gpu/metal/metal.m`**（及 `src/gpu/common/{gpu_internal.h,device.c,recovery.c}`）：
  - 导入设备（`lnv_gpu_device_import_metal`）：校验协议与 GPU 家族（`MTLGPUFamilyMac2` / `Apple4`）并 `retain`；不创建 `MTLCommandQueue`（`lnv_gpu_metal_command_queue` 返回 `NULL`），独立 `lnv_mtl_iface_imported_` 禁用交换链（`lnv_gpu_swapchain_create` 返回 `LNV_ERR_UNSUPPORTED`）与后端完成/等待（由宿主经 `lnv_gpu_frame_completed` 报告，不提交、不等待）；
  - 宿主命令缓冲（`lnv_gpu_metal_set_command_buffer`）：仅在已开帧的导入 Metal 设备上接受同设备的 `id<MTLCommandBuffer>`（借用、不 `retain`），支持帧内切换，每次 `submit` 结束自身全部编码器，帧末清空引用并回收已完成帧的初始数据暂存缓冲；
  - 设备丢失恢复（`lnv_gpu_device_restore_metal`）：经 `lnv_gpu_device_rebuild_` 采纳宿主新 `MTLDevice` 并重建全部存活对象（存活导入纹理或未先调 `lnv_gpu_device_lost` 时返回 `LNV_ERR_PRECONDITION`；新设备不符合家族要求时返回 `LNV_ERR_UNSUPPORTED` 且保持丢失无泄漏）；
  - 导入纹理（`lnv_gpu_texture_import_metal`）：独立与嵌入 Metal 设备均支持，导入时 `retain`、销毁退休后 `release`，不覆写宿主 `MTLTexture.label`；校验同设备、`MTLTextureType2D`、单采样、单层、已知像素格式、`framebufferOnly`（仅允许 `RENDER_TARGET`）与 `MTLTextureUsage`；
  - **纹理包装空闲链表（`d->tex_free`）**：`LnvMtlTexture_` 销毁时归还空闲链表、导入/创建时复用，`lnv_mtl_destroy` 统一释放，保证嵌入模式每帧导入与销毁 drawable 纹理在稳态下零堆分配。
- **合并发行版、导出检查、C++17 与 API 参考**：
  - `tools/amalgamate/amalgamate.py`：产出 `lunivect_gpu_metal.h`；`amal.reproducible` 验证 56 个文件逐字节可复现；
  - `tests/CMakeLists.txt`：`shared.exports` 在 `LNV_GPU_METAL` 下纳入 `gpu_metal.h`；
  - `tests/cpp/header_cpp.cpp`：所有平台（Windows/Linux/Android/macOS）均以 C++17 包含 `<lunivect/gpu_metal.h>`；
  - `docs/api/reference/{README.md,gpu.md}`：已用 `tools/docs/api_reference.py` 重新生成。
- **RFC-0006 嵌入测试（`tests/gpu/test_metal.m`）**：
  - `gpu.metal.native_access`：独立设备原生访问、`NULL`、独立设备拒绝嵌入专用接口及支持纹理导入；
  - `gpu.metal.embed`：设备导入校验、`command_queue == NULL`、禁止交换链与 `recover`、未设命令缓冲即提交报错、导入宿主纹理采样+渲染目标、帧内切换两次 `set_command_buffer`、断言 Lunivect 未提交任一命令缓冲且 `wait_idle` 返回 `BUSY` 直至宿主提交等待并报告 `frame_completed`、回读逐像素校验；
  - `gpu.metal.texture_import_errors`：非法参数、非纹理对象、异设备纹理、`2DArray`、多重采样、未知像素格式、usage 不匹配、`framebufferOnly`（拒绝 `SAMPLED`/`COPY_SRC`、接受 `RENDER_TARGET`）；
  - `gpu.metal.embed_zero_alloc`：`LnvTrackingAllocator` 预热 4 帧后连跑 20 帧每帧导入+清屏+销毁，验证 `total_count` 与 `live_bytes` 增量为 0，销毁后 `live_bytes == 0`；
  - `gpu.metal.embed_restore`：未报告丢失/有存活导入纹理/非法参数/不支持的新设备（保持丢失）/有效新设备恢复（`generation + 1` 并用存活管线与渲染目标出帧回读校验）。
- **验证结果**：
  - CI run `47502272610`（提交 `734f8ba`）：12/12 全绿；`macOS macos-clang-debug`（`MTL_DEBUG_LAYER=1`）45/45 单元/Golden/合并测试（含 `gpu.metal` 全部 7 项与 `amal.gpu.metal`）+ 3/3 conformance 全过；
  - 本机 Windows（`win-msvc-debug`）：55/55 通过；`check_repo.py`：9/9 通过；
  - 未在真机 Apple Silicon、Intel Mac、iOS 上测试。

### 下一步
- 等待 Claude 审查 PR #42 并打标合并；合并后 T2-MTL-01 全部完成，等待下一项 Phase 2 任务安排（如 T2-RFC-01 Render2D 完成后进入 T2-R2D-01，或 T2-POC-3）。

---

## 2026-12-05 · Neon · T2-MTL-01 PR 3：Cocoa 交换链、macOS conformance 与 KI-039 隔离验证（分支 `neon/T2-MTL-01-metal-swapchain`，PR #41）

状态：`in progress`（PR #40 已合并；PR #41 已在 macOS CI 通过 45/45 单元/Golden/合并测试与 3/3 conformance 测试，待 Claude 审查；嵌入接口 RFC-0006 将在 PR 4 实现）。

### 做了什么
- **PR #40 审查后续处理**：
  - **KI-039 纯 Metal 隔离实验**（`tests/gpu/metal_probe.m` + `.github/workflows/ci.yml`）：在探测程序中加入与 Lunivect 完全无关的最小纯 Metal 纹理采样（2×2 `RGBA8` `Private` 源纹理经 blit 写入 `(200,100,50,255)`，最小 MSL 2.1 片段着色器采样到 16×16 渲染目标并回读），在 macOS CI 对同一份二进制做对照（CI run `47477412827`，job `145540062351`）：
    - 仅开 `MTL_DEBUG_LAYER=1`：`[texsample] pixel=(200,100,50,255) expected=(200,100,50,255) ok=yes`；
    - 加开 `MTL_SHADER_VALIDATION=1`：`[texsample] pixel=(0,0,0,0) expected=(200,100,50,255) ok=no`（打印了 `Metal API Validation Enabled` 与 `Metal GPU Validation Enabled`，零验证错误/警告）。
    - **结论**：确认为 `Apple Paravirtual device` 半虚拟化驱动/平台问题，非 Lunivect 缺陷，已将实测证据登记到 `KNOWN_ISSUES.md`（KI-039）。
  - **`lnv_mtl_poll_` 错误日志**（`src/gpu/metal/metal.m`）：新增 `lnv_mtl_note_cb_error_`，当命令缓冲处于 `MTLCommandBufferStatusError` 且不属于设备丢失错误码时，通过 `LNV_LOG_ERRORF` 记录 `NSError` 的错误码与描述，不再静默视为正常完成。
  - **技术债登记**（`TECH_DEBT.md`）：登记 `TD-013`（每次 draw 重新绑定全部 uniform/纹理/采样器、无状态缓存）与 `TD-014`（运行时经 `newLibraryWithSource:` 编译 MSL、无离线 `.metallib`），均延后至 `T2-BENCH-02` 实测后再决定。
  - 记注（本次不改）：`MTLCommandBufferErrorNotPermitted` 视为设备丢失的语义留到 iOS 平台任务重审（iOS 后台提交也会报该错误码）。
- **Cocoa 交换链与帧节拍**（`src/gpu/metal/metal.m`、`src/gpu/CMakeLists.txt`、`tests/CMakeLists.txt`、`tests/amalgamation/CMakeLists.txt`、`tools/amalgamate/amalgamate.py`）：
  - `Lunivect::GPU` 与 `lnv_amal` 仅链接 `-framework Metal -framework QuartzCore -framework Foundation`（ADR-0012 §4，不依赖 AppKit；仅创建 `NSWindow`/`NSView` 的测试目标自行链接 AppKit）；`metal.m` 通过 `NSClassFromString(@"NSView")` 与本地 `@protocol` 调用视图/窗口方法；
  - 实现 `LNV_NATIVE_SURFACE_COCOA` 的 `swapchain_{create,destroy,resize,wait,acquire,present}`：支持宿主显式传入 `CAMetalLayer`（SDL3 `SDL_Metal_CreateView` 路径，可在非主线程调用，调用方自管 `contentsScale`）与仅传 `NSView` 两种模式（后者强制 `[NSThread isMainThread]`，非主线程返回 `LNV_ERR_PRECONDITION` 并提示传 `surface.layer`；自建 `CAMetalLayer` 在创建与每次 `resize` 时按 `view.window.backingScaleFactor`（无 window 时 `1.0`）同步 `contentsScale`，销毁时拆回）；
  - 校验 `CAMetalLayer` 支持的像素格式（`BGRA8_UNORM`、`BGRA8_UNORM_SRGB`、`RGBA16_FLOAT`），不支持的格式（如 `RGBA8_UNORM`）返回 `LNV_ERR_UNSUPPORTED`；
  - macOS 声明支持 `FIFO` 与 `IMMEDIATE`（不支持 `MAILBOX`，请求 `MAILBOX` 返回 `LNV_ERR_UNSUPPORTED`）及 `tearing_supported = true`（`IMMEDIATE` 设 `displaySyncEnabled = NO`，`FIFO` 设 `YES`；`maximumDrawableCount` 按 `frames_in_flight` 选 2 或 3）；
  - `swapchain_wait` 在属主线程通过已呈现命令缓冲的环形槽位做在途 GPU 帧节拍（不注册完成回调 block，遵守 `timeout_ns` 语义，`caps.present_wait = false`）；每次 `present` 单独提交命令缓冲的开销已在 `TECH_DEBT.md`（`TD-011`）登记，留到 `T2-BENCH-02` 测量；
  - 支持 `0×0` 最小化（`acquire` 返回 `BUSY`、`wait` 返回 `OK`）、`resize` 及设备丢失后的销毁与重建。
- **交换链单元测试与 macOS conformance 启用**（`tests/gpu/test_metal.m`、`tests/gpu/gpu_main.c`、`tests/CMakeLists.txt`、`tests/conformance/platform/test_platform_sdl3.c`、`tests/app/test_app.c`、`examples/hello-quad/main.c`、`examples/CMakeLists.txt`、`.github/workflows/ci.yml`）：
  - 新增 `gpu.metal.swapchain`（覆盖非 Cocoa surface / 不支持格式 / `MAILBOX` 拒绝、仅 `NSView` 路径含 `contentsScale` 创建与 resize 刷新、无 window 视图回退 `1.0`、4 帧呈现与 `swapchain_wait`、`0×0` 最小化、设备丢失重建、宿主 `CAMetalLayer` + `IMMEDIATE` + `BGRA8_UNORM_SRGB` + 不覆写宿主 `contentsScale`）及 `gpu.metal.swapchain_off_main_thread`（工作线程传 `NSView` 返回 `LNV_ERR_PRECONDITION`、传 `surface.layer` 返回 `LNV_OK`）；`lnv_gpu_tests` 与 `lnv_amal_gpu_tests` 均运行；
  - `tests/CMakeLists.txt` 在 Metal 构建下打开 `LNV_TEST_PLATFORM_GPU`；`test_platform_sdl3.c`、`test_app.c`（含 `device_loss` 恢复断言）与 `hello-quad`（`--backend metal`）接入 Metal；
  - `.github/workflows/ci.yml` 的 macOS 任务新增 `Platform and App conformance (macOS)` 步骤，运行 `ctest -L conformance`。
- **验证结果**：
  - macOS CI（`macos-clang-debug`，`MTL_DEBUG_LAYER=1`）：`lnv_metal_probe`（含 `MTL_SHADER_VALIDATION=1` 对照）、45/45 单元/Golden/合并测试（含 `gpu.metal` 与 `amal.gpu.metal`）、3/3 conformance 测试（`conformance.platform`、`conformance.app` 全部 8 项含 `device_loss`、`example.hello_quad` 双窗口 60 帧）全部通过；
  - Windows 本机（`win-msvc-debug`）：55/55 通过；`tools/checks/check_repo.py`：9/9 通过；
  - 未在真机 Apple Silicon / Intel Mac / iOS 上测试。

### 下一步
- 等待 Claude 审查 PR #41 并打标合并；
- 合并后推进 T2-MTL-01 PR 4：按 RFC-0006 实现 `include/lunivect/gpu_metal.h` 与嵌入模式测试（`tests/gpu/test_metal.m`）。

---

## 2026-12-05 · Neon · T2-MTL-01 PR 2：独立 Metal 后端核心渲染与 Golden（分支 `neon/T2-MTL-01-metal-core`，PR #40）

状态：`in progress`（PR #40 独立核心渲染、合并发行版与 Golden 参考图均已在 macOS CI 通过，待 Claude 审查；交换链 PR 3 与嵌入接口 PR 4 随后展开）。

### 做了什么
- **`src/gpu/metal/metal.m`**：按 ADR-0012（Objective-C + MRC `-fno-objc-arc` + 入口 `@autoreleasepool`）和 RFC-0006 实现独立 Metal 后端：
  - 设备创建（`MTLCreateSystemDefaultDevice` / `PREFER_LOW_POWER` 时优先 `isLowPower`；要求 `MTLGPUFamilyMac2` / `Apple4`；`LNV_GPU_DEVICE_SOFTWARE` 返回 `LNV_ERR_UNSUPPORTED`；`LNV_GPU_DEVICE_DEBUG` 开 Lunivect 检查与调试名）；
  - 缓冲（GPU `Private`、上传与回读 `Shared`）、纹理（`2D` 与 `2D_ARRAY` 含单层数组视图、mip、按层初始上传延迟至首次 `execute` 并在未用销毁时取消）、采样器、MSL 2.1 着色器编译、管线（uniform 占 buffer 0..13，顶点缓冲占 `16 + slot`，避免冲突；完整混合/剔除/绕序/写掩码/顶点格式映射）、渲染通道（viewport/scissor 含越界钳制、bind group、draw/draw_indexed）、调试名（`.label`）；
  - 帧完成跟踪（RFC-0006）：保留每帧最后一个 `id<MTLCommandBuffer>`，属主线程轮询 `status` / `waitUntilCompleted`（无完成回调 block）；
  - 设备丢失重建（`device_release` / `device_recreate`）；
  - 计时 5 个 SPI 留 NULL，`caps.timestamp_queries = false`（KI-038）；交换链 SPI 留 NULL（PR 3 实现）。
- **构建与合并发行版**：`src/gpu/CMakeLists.txt`（Apple 启用 `LNV_GPU_METAL`、`LNV_GPU_HAS_METAL=1`，链接 `Metal`/`Foundation`）、`src/gpu/common/{gpu_internal.h,device.c}`（接入 `METAL` 与 Apple 下 `AUTO` 默认选 Metal）、`tools/amalgamate/amalgamate.py` 与 `tests/amalgamation/CMakeLists.txt`（生成 `backends/lunivect_gpu_metal.m`，`lnv_amal_cpp` 跳过 `.m`，macOS 运行 `amal.gpu.metal`）。
- **共享渲染/Golden 测试与 macOS CI**：`tests/gpu/{render_fx.h,render_fx.c,test_render.c,gpu_main.c,test_gpu.c}`、`tests/cpp/header_cpp.cpp`、`tests/golden/{golden_main.c,golden_scenes.c}`、`tests/CMakeLists.txt`（Metal 不传 `SOFTWARE` 标志；新增 `gpu.metal.device` 覆盖 `AUTO`/`SOFTWARE` 拒绝/caps/两轮丢失恢复；8 个 Golden 场景接入 `golden.metal.*`）；`.github/workflows/ci.yml`（macOS 测试步设 `MTL_DEBUG_LAYER=1` 与 `LNV_TEST_TIMESTAMPS_OPTIONAL=1` 并上传失败 Golden 产物）；`docs/architecture/12-build-test-release.md` §1.4 补充 `LNV_TEST_TIMESTAMPS_OPTIONAL=1`（KI-038）CI 例外说明。
- **Metal Golden 参考图（`tests/golden/ref/metal/*.png`）**：全部 8 张直接取自 macOS CI 产物（run `47472841232`，`Apple Paravirtual device` + `MTL_DEBUG_LAYER=1`）。逐像素与 `tests/golden/ref/d3d11/`（WARP）和 `tests/golden/ref/vulkan/`（lavapipe）比对：**全部 8 个场景无一像素超过 ±1/255（0 像素超出 ±2/255）**：
  - `clear`、`triangles`、`texture_nearest`、`scissor_viewport`、`texture_array`：与 WARP 和 lavapipe 均 `max = 0/255`（逐像素一致）；
  - `texture_linear_tint`、`blend`、`render_to_texture`：与 WARP 和 lavapipe 均 `max = 1/255`（0 像素 > 2/255，浮点量化/插值舍入）。
- **文档与已知问题**：关闭 **KI-019**（MSL 2.1 已在 Metal 设备上编译运行并通过全部渲染与 Golden 测试）；新增 **KI-039** 记录 `Apple Paravirtual device` 开启 `MTL_SHADER_VALIDATION=1` 时静默将纹理采样返回 `(0,0,0,0)` 且无验证层报错的驱动限制（CI run `47472111520` 与 `47472841232` 实证）；更新 `docs/status/feature-matrix.md` 与 `TASKS.md`。

### 下一步
- 等待 Claude 审查 PR #40 并打标合并；
- 合并后推进 T2-MTL-01 PR 3（`LNV_NATIVE_SURFACE_COCOA` 交换链与帧节拍，并在 macOS CI 试跑 `conformance.app.*`）和 PR 4（按 RFC-0006 实现 `include/lunivect/gpu_metal.h` 与 `tests/gpu/test_metal.m`）。

---

## 2026-12-04 · Neon · T2-MTL-01 PR 1：ADR-0012、macOS CI 与 Metal 能力探测（分支 `neon/T2-MTL-01-metal`，PR #38）

状态：`in progress`（PR #38：ADR-0012 已由 Claude 审查转为 Accepted，macOS 构建/探测/单元测试 CI 12/12 通过，待 Claude 复核文档修改并打标合并；Metal 后端实现在后续 PR 展开）。

### 做了什么
- **`docs/adr/0012-metal-backend-objc-mrc.md`**（`Accepted`，2026-12-05，Claude 审查）：分析 Objective-C vs `metal-cpp` 及 MRC vs ARC，确立 Objective-C 仅限 `src/gpu/metal/` 与 Apple 专用测试，公共头保持纯 C17/C++17，后端采用 **MRC（`-fno-objc-arc`）** + 入口边界 `@autoreleasepool`。
- **`DECISIONS.md`**：登记 ADR-0012；按“Claude 决定，2026-12-04”记录 macOS 构建与测试直接进入主工作流 `ci.yml`、每个 PR 运行。
- **`TASKS.md`**：领取 `T2-MTL-01`（同步将已合并的 `T2-GPU-01` 更新为 `done（PR #29、#34、#35，CI）`）。
- **Apple / macOS 构建支持**：`CMakeLists.txt`（`if(APPLE) enable_language(OBJC)`）、`cmake/LunivectCompilerOptions.cmake`（`OBJC_VISIBILITY_PRESET hidden` + `$<$<COMPILE_LANGUAGE:OBJC>:-fno-objc-arc>`）、`CMakePresets.json`（新增 `macos-clang-debug`）、`src/core/{CMakeLists.txt,os.h}` 与 `tools/amalgamate/amalgamate.py`（Apple 定义 `_DARWIN_C_SOURCE`）、`src/platform/backend_sdl3.c`（消除 `__APPLE__` 下 `props` 未使用告警）。
- **`tests/gpu/metal_probe.m`** + **`tests/CMakeLists.txt`** + **`.github/workflows/ci.yml`**：新增 MRC 探测程序 `lnv_metal_probe` 与 `macOS macos-clang-debug` CI 任务（构建、运行探测、运行全部非 conformance 单元测试）。
- **`KNOWN_ISSUES.md`**：新增 **KI-038** 登记托管 macOS runner 半虚拟化设备不支持阶段边界计数器采样。

### macOS CI 实测探测结果（CI run `47357346165`，`macOS macos-clang-debug`）
- **运行器环境**：`macos-26-arm64`（`macOS 26.7.2` / `BuildVersion 25G332` / `arm64` / `Xcode 26.6`）。
- **Metal 设备**：`MTLCopyAllDevices count=1`，`MTLCreateSystemDefaultDevice()` 返回 `Apple Paravirtual device`（`lowPower=no headless=no removable=no unifiedMemory=yes maxWorkingSet=4778 MiB`；`Apple7=no Apple8=no Mac2=yes Common3=yes`）。
- **离屏渲染与 MSL 编译**：64×64 RGBA8 清屏回读 `(64,128,191,255)` 与预期一致（`ok=yes`，`cmd_gpu_s=0.090812`）；运行时 MSL 源码编译通过（`vs=yes fs=yes`）。
- **`CAMetalLayer` 窗口与 drawable**：`NSWindow + CAMetalLayer` 成功拿到 `128x128` drawable，`presentDrawable` + `commit` 完成（`status=4 ok=yes`）。
- **时间戳计数器（RFC-0005）**：`supportsCounterSampling: stage=no draw=yes blit=yes dispatch=yes`，`counterSets count=0`，`sampleTimestamps: cpu=0 gpu=0`。
- **macOS 单元测试**：41/41 全部通过（含 Core、GPU 公共层、Image、Platform host、App args、SDL3/Text 依赖冒烟、Fuzz 语料回放与合并发行版，在 Apple Silicon arm64 原生运行）。

### 对后续 T2-MTL-01 实现的验收范围结论
- **可完整在 macOS CI 上运行验收**：Metal 设备创建/导入、缓冲/纹理（含 2D 数组）/采样器/MSL 着色器/管线/渲染通道/上传/回读/调试名、共用渲染测试、Golden 图像对比（并可关闭 KI-019），以及 `CAMetalLayer` 交换链呈现。
- **T2-MTL-01 不实现 Metal GPU 计时（KI-038，Claude 决定 2026-12-05）**：`Apple Paravirtual device` 无时间戳计数器集且不支持 `AtStageBoundary`，且无可用真机验证 `MTLCounterSampleBuffer`。Metal 后端计时五个 SPI 留 NULL，所有 Metal 设备报告 `caps.timestamp_queries = false`（`lnv_gpu_set_timing` 返回 `LNV_ERR_UNSUPPORTED`），已在 `feature-matrix.md` 登记为 `not started（KI-038）`；后续 PR 在 macOS CI 跑 GPU 测试时再加 `LNV_TEST_TIMESTAMPS_OPTIONAL=1`。

### 下一步
- 等待 PR #38 合并（PR #39 RFC-0006 已合并并已 `git merge origin/main`）；
- 合并后按任务书分 PR 实现 `src/gpu/metal/`：先做独立设备（设备、缓冲/纹理含 2D 数组/采样器、MSL 2.1 着色器、管线、渲染通道、上传/回读、调试名、`device_release`/`device_recreate`、交换链与 Golden），最后按 RFC-0006 做嵌入接口（`include/lunivect/gpu_metal.h`）。

---

## 2026-12-05 · Claude · RFC-0006：Metal 后端的公共接口（`gpu_metal.h`）

状态：RFC Accepted（DECISIONS.md 2026-12-05）；头文件和实现由 Neon 在 T2-MTL-01 中完成，not started。

### 做了什么
- `docs/rfc/0006-gpu-metal-embedding.md`：嵌入宿主的 `MTLDevice`、录制进宿主的 `MTLCommandBuffer`、导入 `MTLTexture`、设备丢失后的 restore、原生对象访问，全部写成完整的 C 声明与语义；另外写明 `LNV_GPU_DEVICE_DEBUG`/`SOFTWARE` 在 Metal 上的含义，以及 Metal 的 GPU 计时不在 T2-MTL-01 实现（KI-038）。
- `DECISIONS.md`：记录这次接受。

### 下一步
- Neon：T2-MTL-01 先做独立设备，嵌入接口（本 RFC）放在最后一个 PR；实现中发现 RFC 有问题，先提出来，修订后再改。

---

## 2026-12-04 · Claude · merge-on-green 漏合并（KI-037）

状态：implemented：自测 23 项通过（新加的 4 项在旧脚本上失败）；工作流的改动要等合并后由下一次 CI 结束触发，才算在 GitHub 上验证过。

### 做了什么
- `tools/ci/merge_on_green.py`：新增 `--run-id`。脚本直接读取触发它的那次运行，替换按提交列出的运行列表里缺失或过时的那一条。
- `.github/workflows/merge-on-green.yml`：`workflow_run` 触发时传入 `github.event.workflow_run.id`。
- `tools/ci/test_merge_on_green.py`：覆盖列表里缺这次运行、列表里的状态过时、运行属于其他提交、运行失败四种情况。
- `KNOWN_ISSUES.md`：KI-037。

### 为什么
PR #36 的 CI 全绿、也带了标签，却没有合并：CI 结束 4 秒后，按提交列出的运行里还没有这次 CI（日志见 run 47350464497）。

---

## 2026-12-04 · Claude · KI-035 的跳过改为显式开启（`LNV_TEST_VK_PRESENT_OPTIONAL`）

状态：implemented：只改了 Windows 专用的测试代码；四种情况本机都核对过（见下），等 PR 的 CI。

### 做了什么
- `tests/gpu/test_vulkan.c`：PR #32 的做法是线程桌面不是 `Default` 就自动跳过 `gpu.vulkan.swapchain`。现在改为只有设了 `LNV_TEST_VK_PRESENT_OPTIONAL=1` 才跳过；没设时打印一行说明，然后照常运行。
- `tests/gpu/render_fx.h`、`docs/architecture/12-build-test-release.md` §1.4：写明这个变量，以及显式跳过的约定：能力缺失默认算失败，CI 不设 `*_OPTIONAL`。
- `KNOWN_ISSUES.md`：在 KI-035 里补上修订原因。

### 为什么
- 其他跳过（`LNV_TEST_VK_OPTIONAL`、`LNV_TEST_PLATFORM_OPTIONAL`）都要显式开启，自动跳过不符合这个约定。
- CI 不显示通过的测试的输出，日志里看不到有没有跳过。PR #32 合并前后，Windows 四个任务 `gpu.vulkan` 的耗时一样（1.0–7.3 秒），只能间接说明没有跳过。改成显式开启后，runner 的桌面名如果变了，CI 会失败，而不是悄悄丢掉交换链的覆盖。

### 验证（本机 `win-msvc-release`，lavapipe）
- `Default` 桌面，不设变量：通过。
- `Default` 桌面，设了变量：通过（不跳过）。
- 用 `CreateDesktop` 新建的桌面，不设变量：打印说明，然后在 present/acquire 处失败（`-11`），这是预期结果。
- 新建的桌面，设了变量：打印 SKIP，通过。

### 下一步
- Neon 的环境需要设 `LNV_TEST_VK_PRESENT_OPTIONAL=1`（例如在 `out\neon\build.bat` 里设），否则本机的 `gpu.vulkan` 会失败。

---

## 2026-12-04 · Neon · T2-GPU-01 第二步：2D 纹理数组与 GPU 计时（RFC-0005，PR #34 与 PR #35）

状态：
- 第一部分（2D 纹理数组，PR #34）：done（PR #34，CI：Windows WARP/lavapipe、Linux lavapipe、macOS Metal MSL 编译；本机 RTX 4070 已由 Claude 复核通过；Android 与 Metal 未测）；
- 第二部分（GPU 计时与 App `gpu_time_ns`，分支 `neon/T2-GPU-01-timing`，PR #35）：done（PR #35，CI：Windows WARP/lavapipe、Linux lavapipe 及 Xvfb/weston 上的 `conformance.app.frame_stats`；本机 RTX 4070 已由 Claude 复核通过；Android 与 Metal 未测）。

### 做了什么
- **第一部分（2D 纹理数组，PR #34，已合并）**：
  - `include/lunivect/gpu.h`、`include/lunivect/backend/gpu.h`：按 RFC-0005 增加 `LnvGpuTextureDimension`（`2D` / `2D_ARRAY`）、`LnvGpuTextureDesc::{dimension,array_layers}`、`LnvGpuTextureRegion::layer`、`LNV_GPU_BINDING_TEXTURE_ARRAY`；调整 `LnvGpuCmd::u::copy_texture` 字段顺序保持 `sizeof(LnvGpuCmd) == 64`。
  - `src/gpu/common/{resources,commands,swapchain}.c`、`src/gpu/d3d11/d3d11.c`、`src/gpu/vulkan/vulkan.c`：实现 2D 纹理数组创建/按层上传/拷贝回读/绑定视图/按层布局跟踪/设备丢失后重建；`2D_ARRAY` 带 `RENDER_TARGET` 返回 `LNV_ERR_NOT_IMPLEMENTED`（已登记到 `feature-matrix.md`）。
  - `tools/shaderc/{shaderc.py,test_shaderc.py}` 与 `tests/gpu/shaders/basic.*`：支持 `Texture2DArray` 反射（FXC/DXC/SPIRV-Cross）并新增自测。
  - `tests/gpu/{test_gpu,test_render}.c`、`tests/golden/`：新增校验、D3D11/Vulkan 渲染与 4 层 Golden 场景及参考图（WARP 与 lavapipe 逐字节一致）。
- **第二部分（GPU 计时与 App `gpu_time_ns`，PR #35）**：
  - `include/lunivect/{gpu,backend/gpu,app}.h`：按 RFC-0005 增加 `LNV_GPU_MAX_TIMING_SCOPES`、`LNV_GPU_TIMING_HISTORY`、`lnv_gpu_set_timing`、`lnv_gpu_cmd_{begin,end}_timing`、`LnvGpuTimingScope`、`LnvGpuFrameTiming`、`lnv_gpu_frame_timing`、`LNV_GPU_CMD_TIMESTAMP`、后端 SPI 5 个可选计时函数与 `LnvFrameStats::gpu_time_ns`。
  - `src/gpu/common/{gpu_internal.h,commands.c,device.c,recovery.c}`：实现公共层作用域嵌套/标签/丢弃计数/8 帧历史环/固定槽位（稳态零堆分配）、空帧修订语义（0 次 execute 的帧不调用后端计时 SPI，完成后直接返回 `LNV_OK` + `gpu_ns = 0`）、后端 SPI 全有或全无与 `timestamp_queries` 一致性校验、设备丢失清历史与恢复重建查询资源；按审查意见恢复 `lnv_gpu_submit` 在 `execute` 后无条件清空 `pending`、`timing_read` 走 `lnv_gpu_backend_result_`。
  - `src/gpu/d3d11/d3d11.c`：每帧槽一个 `D3D11_QUERY_TIMESTAMP_DISJOINT` + 时间戳查询数组，使用 `D3D11_ASYNC_GETDATA_DONOTFLUSH` 读取与溢出安全换算，disjoint 时整帧作废。
  - `src/gpu/vulkan/vulkan.c`：检查队列族 `timestampValidBits` 与 `timestampComputeAndGraphics`/`timestampPeriod` 决定 `caps.timestamp_queries`；每帧槽一个 `VkQueryPool`（`vkGetQueryPoolResults` 不带 `WAIT_BIT`，未写查询直接返回 `VK_NOT_READY` → `LNV_ERR_NOT_FOUND`），同时支持独立模式与嵌入模式；独立模式多一次提交记入 `TECH_DEBT.md`（TD-012）。
  - `src/app/app.c`：设备支持 `timestamp_queries` 时创建后自动打开计时；每次 `begin_frame` 后回填已完成帧的 `gpu_time_ns`（未完成或不支持保持 `-1`）；CSV 导出新增 `gpu_time_ns` 列。
  - `tests/gpu/{render_fx.h,test_backend.*,test_gpu.c,test_render.c,test_vulkan.c}`、`tests/app/test_app.c`、`docs/architecture/12-build-test-release.md`：覆盖 SPI 契约校验、空帧（含验证后端计时 SPI 调用次数为 0）、`BUSY`/`NOT_FOUND`/disjoint/`dropped_scopes`、录制错误、稳态零堆分配（计数分配器）、WARP 与 lavapipe 量级/嵌套/恢复测试、Vulkan 嵌入模式计时及未写结束时间戳不阻塞返回 `NOT_FOUND`、`LNV_TEST_TIMESTAMPS_OPTIONAL=1` 显式跳过约定，以及 `conformance.app.frame_stats` 的 `gpu_time_ns` + CSV 校验。
  - `docs/api/reference/`、`docs/status/feature-matrix.md`、`TASKS.md`、`TECH_DEBT.md`：重新生成 API 参考并更新功能矩阵、任务看板（含同步 T2-POC-T1 为 `done (PR #27)`）与技术债（TD-012）。

### 验证
- PR #34 CI：12/12 全部通过，已合并；PR #35 目标分支已自动切至 `main` 并合并最新 `origin/main`。
- 本机 `check_repo.py`：全部 9 项通过。
- 本机 Windows 四个预设（D3D11/WARP + Vulkan/lavapipe + `LNV_TEST_VK_VALIDATION=1`）：
  - `win-msvc-debug`：55/55 通过；
  - `win-msvc-asan`：55/55 通过（ASan 零报告）；
  - `win-msvc-release`：57/57 通过（含共享库与 Golden）；
  - `win-clang-debug`：55/55 通过（零警告）；
  - 注：本机处于非交互桌面，按 KI-035，`gpu.vulkan` 与 `amal.gpu.vulkan` 中的 `gpu.vulkan.swapchain` 打印 SKIP，不计作 Win32 交换链覆盖（由 CI 覆盖）。
  - 本机实测输出摘要：D3D11/WARP `gpu_ns=5527200 empty=300 heavy=5525600`；Vulkan/lavapipe `gpu_ns=23550100 empty=103100 heavy=22936200`（验证层零消息）；`conformance.app.frame_stats` 7/8 帧拿到 `gpu_time_ns >= 0`。

### 下一步
- 等待 PR #35 新提交 CI 全绿及 Claude 复核、打 `merge-on-green` 合并；
- #35 合并后，从最新 `origin/main` 建分支 `neon/T2-MTL-01-metal` 开始 T2-MTL-01（第一 PR：ADR-0012 + `DECISIONS.md` + macOS CI 与 Metal 探测程序）。

---

## 2026-12-04 · Neon · T2-GPU-01 第一步：Vulkan 设备丢失后重建（分支 `neon/T2-GPU-01-vulkan-rebuild`，PR #29）

状态：done（PR #29，CI）：`gpu.vulkan.recover` 在 Windows 与 Linux 的 lavapipe 上通过（Linux sanitizer 构建不开验证层）；交换链恢复由 `conformance.app.device_loss` 在 Linux 的 Xvfb（X11）与 weston（Wayland）上覆盖，Win32 surface 上的交换链恢复没有单独测试；Android 未测；导入的设备返回 `LNV_ERR_UNSUPPORTED`。

### 做了什么
- **`src/gpu/vulkan/vulkan.c`**：
  - 实现 Vulkan 后端 SPI 的 `device_release`（`lnv_vk_device_release`）与 `device_recreate`（`lnv_vk_device_recreate`），挂接到 `lnv_vk_iface_` 与 `lnv_vk_iface_imported_`。未修改 `include/` 下任何公共头文件。
  - 独立设备（`import == NULL`）：保留 `VkInstance` 与调试信使，释放并重建 `VkDevice`、队列、VMA 分配器、每帧命令池/描述符池/fence，清理待上传 staging 与延迟销毁队列；由公共层按记录重建缓冲、纹理、采样器、着色器、管线与交换链（在保留的 `VkInstance` 上重建 `VkSurfaceKHR` + `VkSwapchainKHR`）。
  - 导入设备（`d->imported || import != NULL`）：`device_recreate` 返回 `LNV_ERR_UNSUPPORTED`；`lnv_gpu_device_lost` 仅释放 Lunivect 自持对象，不销毁宿主设备。
- **`tests/gpu/test_vulkan.c`**：
  - 新增 `gpu.vulkan.recover`（通过 `lnv_gpu_device_simulate_loss` + `lnv_gpu_device_recover` 连续验证两轮丢失/恢复，核对句柄延续、回读像素与 `VkInstance` 保持一致）。
  - 更新 `gpu.vulkan.device` 与 `gpu.vulkan.embed_vulkan` 核对新行为。
- **`tests/app/test_app.c`**：
  - 更新 `conformance.app.device_loss`，Vulkan 与 D3D11 均走自动恢复路径。
- **`docs/status/feature-matrix.md`**：
  - 更新 Vulkan 设备丢失后重建、App 设备丢失自动恢复条目，并保留更新后的 `lnv_gpu_device_rebuild_` `LNV_ERR_NOT_IMPLEMENTED` 登记行（满足 `check_repo` 第 9 项）。

### 验证
- 仓库守卫 `check_repo.py` 全部 9 项通过。
- PR #29 CI 全部 11 项通过：Windows 4 个预设（含 `gpu.vulkan` / `amal.gpu.vulkan` / `conformance.app`）、Linux 4 个预设（`linux-clang-debug` / `asan` / `tsan` / `gcc-release`，含 lavapipe 验证层与 Xvfb/weston 上的 `conformance.app.device_loss`）、Android arm64 交叉编译、Fuzz smoke 与 Repository checks。
- 本机 Windows 四个预设（lavapipe + `LNV_TEST_VK_VALIDATION=1`）：
  - `win-msvc-debug`：53/55 通过（`gpu.vulkan.recover`、`gpu.vulkan.embed_vulkan`、`conformance.app` 通过，验证层零消息；仅 `gpu.vulkan.swapchain` 复现 KI-035 返回 `-11`）。
  - `win-msvc-asan`：53/55 通过（ASan 零泄漏/越界，`gpu.vulkan.recover` 通过，验证层零消息；仅 `gpu.vulkan.swapchain` 复现 KI-035）。
  - `win-msvc-release`：55/57 通过（共享库与 Golden 通过，`gpu.vulkan.recover` 通过，验证层零消息；仅 `gpu.vulkan.swapchain` 复现 KI-035）。
  - `win-clang-debug`：53/55 通过（零警告，`gpu.vulkan.recover` 通过，验证层零消息；仅 `gpu.vulkan.swapchain` 复现 KI-035）。

### 下一步
- 等 Claude 复核 PR #29 新提交后打 `merge-on-green` 合并；
- #29 合并后，从最新 `origin/main` 建分支 `neon/T2-GPU-01-arrays-timing`，按 RFC-0005 实现 T2-GPU-01 第二步（2D 纹理数组与 GPU 计时）。

---

## 2026-12-04 · Neon · 文本栈 PoC T2-POC-T1（分支 `neon/T2-POC-T1-text-poc`，PR #27）

### 做了什么
- 在根目录 `CMakeLists.txt` 增加默认关闭的 `LNV_BUILD_POC` 选项（打开时 `add_subdirectory(poc/t1-text)`），默认构建与 CI 不受影响。
- 在 `poc/t1-text/` 实现 9 阶段最小排版管线（段落 → SheenBidi 双向 → `SBScriptLocator` UAX #24 脚本分段 → DirectWrite `IDWriteFontFallback::MapCharacters` 回退 → HarfBuzz 整形 → libunibreak 断行 → SheenBidi 行内重排 → FreeType R8 图集光栅化 → RGBA8/PNG 合成），并完成 DirectWrite 原生对照、Unicode 17.0.0 官方一致性测试、Release 性能剖析、`hb-ot` vs `hb-ft` 对比、HarfBuzz 10 组精简配置体积与功能矩阵、8 线程并发排版压力测试与 Cluster/连字光标实测。
- 结论报告与 14 组并排对比图写入 `docs/poc/results/poc-t1.md` 及 `docs/poc/results/poc-t1-images/`；原始 JSON/CSV 数据与复现文档写入 `poc/t1-text/data/`、`poc/t1-text/README.md`；新发现的问题登记为 `KNOWN_ISSUES.md` 的 `KI-034`。
- 下载的 Unicode 17.0.0 官方测试数据仅存放在 `out/neon/unicode-17.0.0/`（不入库），URL 与 SHA-256 记录于 `poc/t1-text/README.md`；运行时直接读取系统字体，未提交任何字体文件。

### 怎么验证的（AGENTS §6 状态：`implemented (untested on Linux, macOS, Android)`，待 CI 跑完）
- 本机 `out\neon\check.bat`：Repository checks passed（含 `poc/` 隔离、编码/LF、SPDX、生成物核对）。
- 本机 `win-msvc-release`（`-DLNV_BUILD_POC=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：`poc_t1_unicode` 与 `poc_t1_text` 零警告编译通过；完成全部 8 个问题的实测（Unicode 17.0.0：`GraphemeBreakTest` 766/766、`WordBreakTest` 1 944/1 944、`LineBreakTest` 19 196/19 338 = 99.27%；Release 8 线程 × 250 轮 = 82 000 排版 / 5 258 000 字形零差异；10 组 HarfBuzz 配置全部经 `lld-link /LLDMAP` 与运行探针核对）。
- 本机 `win-msvc-asan`（`-DLNV_BUILD_POC=ON -DLNV_WARNINGS_AS_ERRORS=ON`）：8 线程 × 25 轮 = 8 200 次并发排版（含并发 FreeType 光栅化），ASan 零报告、零差异。
- 本机默认预设 `win-msvc-debug`（`LNV_BUILD_POC=OFF`）：53/55 通过（含 `deps.text`、`gpu.d3d11`、`golden.*`、`conformance.app`、`example.*`）；本机本次运行 `gpu.vulkan` 与 `amal.gpu.vulkan` 的 `gpu.vulkan.swapchain` 返回 `-11`（`LNV_ERR_SWAPCHAIN_OUT_OF_DATE`，本分支未修改 `src/gpu/`），默认配置全量以 CI 为准。
- **未测量**：Linux TSan 并发排版、macOS/Android 平台字体回退、HarfBuzz `/O1` 单独微基准整形耗时。

### 还剩什么问题 / 待架构决定（转 Claude，用于 ADR-0005 与 T2-RFC-02）
1. **ADR-0005 转 Accepted**：PoC-T1 证实主体选型成立，建议确认：①固定 `hb-ot` 不接 `hb-ft`；②对 `lnv_harfbuzz` 采用自定义精简宏 + `/O1`/`-Os`（保留 `VAR`/`MT`/`METRICS`/`LEGACY`/`DRAW`，非 Apple 平台加 `HB_NO_AAT`，可省 38%–49% 体积）；③强制要求字体回退结果缓存（跳过 Emoji ZWJ/VS 上下文码位）。
2. **`KI-034`（泰文等 `SA` 无空格脚本词级断行与日语 `CJ` 策略）**：`libunibreak 8.0.1` 不含词典，无空格泰文长句会退回字素簇折行。建议 1.0 在功能矩阵明确标注为已知限制，或在 T2-RFC-02 预留可选平台分词钩子（Windows `IDWriteTextAnalyzer` / macOS `CFStringTokenizer` / Android `BreakIterator`），不引入 ICU。
3. **T2-RFC-02 线程与位置映射**：实测支持工作线程并发排版（共享不可变 `hb_font_t` + 线程私有 `hb_buffer_t`，纯排版不接触 FreeType）；建议采用 HarfBuzz Cluster Level 0（`MONOTONE_GRAPHEMES`）+ `libunibreak` UAX #29 作为字素簇唯一权威边界，连字内部光标优先查 `hb_ot_layout_get_ligature_carets`、缺失时按字素簇数线性均分（10 种 Windows 系统字体实测 `GDEF LigCaretList` 覆盖率均为 0）。

---

## Phase 1 交接（2026-12-04 · Claude → 后续开发者）

负责人 2026-12-03 的决定："先把 Phase 1（地基）做完，之后交给其他 AI 开发。" Phase 1 的任务都已实现；本节是接手的入口。

### 现在有什么
- **模块**：Core、GPU（公共层、D3D11、Vulkan；嵌入宿主设备；D3D11 设备丢失后恢复）、Platform（SDL3、host）、Image（PNG/JPEG，Wuffs）、App（主循环、帧调度、实时调整尺寸、自动恢复设备）。公共 API 的设计依据：RFC-0001～0004；参考文档：`docs/api/reference/`（由头文件生成）。
- **示例**：`examples/hello-quad`、`embed-d3d11`、`embed-vulkan`。
- **工具**：
  - 着色器：`tools/shaderc`（DXBC/SPIR-V/MSL）；
  - 测试与校验：Golden、`tools/checks`（仓库守卫 9 项）；
  - 依赖与分发：`tools/deps`（第三方清单）、`tools/amalgamate`（合并发行版）；
  - 文档、品牌与基准：`tools/docs`（API 参考）、`tools/brand`（图标）、`tools/bench`（基准）；
  - 设备与 CI：`tools/android/adb_run.py`（设备测试）、`tools/ci/merge_on_green.py`。
- **状态的唯一来源**：`docs/status/feature-matrix.md`（每项写清验证范围；末尾的 `NOT_IMPLEMENTED` 登记由 CI 核对）、`TASKS.md`、`KNOWN_ISSUES.md`、`TECH_DEBT.md`。

### 怎么工作（已经验证过的流程）
- 规范：`AGENTS.md`（禁止伪实现、状态用语、公共 API 先写 RFC、提交信息格式）。
- 每个任务一个分支一个 PR。Phase 2 主要由 Neon（Gemini）开发；Claude 或 GPT/Codex 审查，审查结论写成 PR 评论，通过后由审查者打 `merge-on-green` 标签，全部检查通过后由工作流合并（AGENTS §3，DECISIONS 2026-12-04）。
- 生成物（着色器头、API 参考、第三方声明）改了源头就重新生成并提交，否则 Repository checks 失败。
- 开发机环境的坑（Windows 行尾、Git Bash 路径改写、非管理员）见仓库外的个人说明；仓库内的约定见 `AGENTS.md` §7 与 `docs/architecture/12-build-test-release.md`。

### 还没做、需要接手的
- **Phase 2**：任务书 `docs/tasks/phase2-taskbook.md`（Claude 签发，2026-12-04），任务行在 `TASKS.md` 的 Phase 2 一节。
  - 先打通 Render2D → Text → UI 核心 → 控件 → Gallery；公共 API 先由 Claude 写 RFC（T2-RFC-01…04）。
  - Text 开工前先做 T2-POC-T1（与 T2-POC-T2）；文本栈依赖已入库（T2-DEP-01，见下方 2026-12-04 的记录）。
  - Layout 是 Phase 3；PoC-L 可提前做。
- **PoC 剩余部分**：见 `docs/poc/results/phase0b-answered-by-phase1.md`。PoC-3 的输入法、标题栏、时间戳是 T2-POC-3，它决定 ADR-0004 是否增加 Win32 原生后端。
- **Phase 1 的例外**（PROJECT_STATUS 的 DoD 表，Claude 按负责人授权确认）：
  - 非 NVIDIA 设备的基准：R2 设备到位后补测；
  - PresentMon/ETW 数据（KI-029）；
  - 热启动预算（KI-030）：T2-BENCH-02 分解启动时间后由 Claude 决定；
  - 负责人的窗口体验验收（KI-026）并入 Phase 2 的 Gallery 体验验收。
- **已知问题**：KI-010（设备测试不在 CI）、KI-019（MSL 未在 Metal 上运行）、KI-021（Android 交换链未测）、KI-024（安装后的静态 Platform 需要 SDL3）、KI-025/026（输入法、拖动）、KI-027（预测呈现时间粗估）、KI-028（Wuffs 接受部分畸形 JPEG）、KI-029（基准缺项）、KI-030（热启动超预算，基线本身也超）、KI-031（声明中缺 Unicode 许可）。

---

## 2026-12-04 · Claude · 公开仓库的准备（分支 `claude/public-prep`，基于 T2-DEP-01 的分支）

负责人决定把仓库转为公开，以恢复 CI（KI-032），隐私按"轻处理"（DECISIONS 2026-12-04）。

### 做了什么
- **名称核查**（负责人同意后，BRAND §9）：网络搜索、GitHub 用户名、4 个域名、7 个包仓库、`lnv_` 前缀、`.lnvl` 扩展名，都没有发现冲突。商标数据库没有查成：USPTO 的检索页对自动访问不返回结果，连对照查询 "nvidia" 也查不到。KI-001 改为部分解决，RK-14 降为 L。
- **基准报告不再写个人程序名**：`tools/bench` 只保留操作系统与 GPU 驱动进程的名称，其他写 `(other)`；`--keep-process-names` 只供本机排查。已入库的报告也照此处理：20 个进程里 10 个名称保留，10 个改成 `(other)`，CPU 占比不变，Markdown 由 JSON 重新生成，Schema 校验通过。显示适配器列表（含几个虚拟显示适配器）是硬件环境，KI-030 的分析要用，所以保留。
- **提交邮箱**：本机仓库改用 GitHub 匿名邮箱（`git config --local`），写进 AGENTS §7。旧提交里的邮箱留在历史中，负责人接受。
- **合并工作流**：`tools/ci/merge_on_green.py` 不再自动合并来自 fork 的 PR。原因是标签在作者再次推送后仍然保留，而 fork 的作者不需要写权限就能推送。自测增加了这一种情况。工作流本身不检出、不运行 PR 的代码，原先就是这样。
- **扫描**：已跟踪的文件中没有本机用户名、个人邮箱、密钥或令牌；`.claude/` 不入库（`.gitignore`）。

- **叠放的 PR 不再被关掉**（KI-033）：`merge_on_green.py` 删除被合并的分支前，先把以它为基的 PR 改到被合并 PR 的基。之前它直接用 API 删分支，GitHub 就把叠在上面的 PR 关了：#25 合并时，本 PR（#26）被关掉，基分支已删所以不能直接重新打开。处理办法：在原提交上临时恢复 `claude/T2-DEP-01-text-stack`，重新打开 #26，改基到 `main`，再删掉临时分支。

### 验证
- `tools/bench/test_bench.py`（含新的进程名测试）、`tools/ci/test_merge_on_green.py`（含 fork 与叠放 PR 两种新情况）本机通过。
- 仓库公开后（Claude 按负责人授权改的可见性），CI 在 PR #25 与本 PR 上全部通过，#25 由工作流合并（KI-032 关闭）。

### 公开之后
- 已设置（负责人要求，2026-12-04）：外部贡献者的 fork PR 运行工作流一律需要批准（Settings → Actions → General，API 的 `approval_policy` 为 `all_external_contributors`；公开仓库默认只对首次贡献者要求批准）。

---

## 2026-12-04 · Claude · 文本栈入库 T2-DEP-01（分支 `claude/T2-DEP-01-text-stack`）

负责人 2026-12-04 确认下载文本栈。T2-DEP-01 原计划由 Neon 做；下载许可是在 Claude 的会话里给的，入库工具也是 Claude 写的，所以由 Claude 完成。Neon 可以直接从 T2-POC-T1 开始。

### 做了什么
- **入库**（`third_party/`，上游未修改，`deps.py verify` 核对）：

  | 依赖 | 版本与提交 | 来源 | 入库范围 |
  |---|---|---|---|
  | FreeType | 2.15.0，`VER-2-15-0` → 37515cf5 | gitlab.freedesktop.org（GitHub 镜像上同一标签指向同一提交） | 头文件、许可文本、`lnv_ftmodule.h` 里各模块的源码（333 个文件） |
  | HarfBuzz | 15.2.0，`15.2.0` → ed51d202 | GitHub | `harfbuzz.cc`、`hb*` 源码与头文件、`src/OT`（439 个文件） |
  | SheenBidi | 3.0.0，`v3.0.0` → cfe430e7 | GitHub | `Headers`、`Source`（99 个文件） |
  | libunibreak | 8.0.1，`libunibreak_8_0_1` → ff24f284 | GitHub | 上游库目标的源码与头文件（27 个文件） |

  每个文件的 git 哈希都与 GitHub 上该提交的文件树逐一核对过。FreeType 是从 GitLab 下载的，所以是跨托管方核对。
- **`deps.py import` 只下载要入库的文件**：先不带文件内容克隆（`--filter=blob:none`），再一次请求取回声明过的文件。HarfBuzz 仓库里有约 92 MB 测试字体，以前整仓浅克隆要全部下载。
- **`notice_files` 支持按行号摘录**：FreeType 的 `src/base/fthash.c` 是 MIT 式许可，声明在文件头注释里，`ftbase.c` 会编译它，所以摘录第 10–30 行进 `THIRD_PARTY_NOTICES.txt`。
- **构建**（`third_party/CMakeLists.txt`，只在新选项 `LNV_ENABLE_TEXT`（默认开）打开时编译；还没有模块链接它们，所以不安装）：
  - `lnv_freetype`：通过 FreeType 自己的定制钩子 `FT_CONFIG_MODULES_H`、`FT_CONFIG_OPTIONS_H` 配置，上游文件不改。
    - 模块：TrueType、CFF、sfnt（含可变字体与彩色表）、PostScript 辅助、自动提示、抗锯齿光栅化。
    - 关掉的选项：zlib/LZW（WOFF 与压缩 PCF）、`FREETYPE_PROPERTIES` 环境变量、Mac 资源分支字体、SVG 字形（1.0 不支持）。
    - CBDT/sbix 的 PNG 字形要 libpng（`FT_CONFIG_OPTION_USE_PNG`，没开），由 T2-POC-T2 决定是开它还是自己用 Wuffs 解码。
  - `lnv_harfbuzz`：单文件 `harfbuzz.cc`，用 HarfBuzz 自带的 OpenType 字体函数，不接 FreeType/ICU/GLib/平台整形；不用异常、RTTI，C 程序链接它不需要 C++ 运行库；非 Windows 用 pthread 互斥量。是否接 `hb-ft` 由 T2-POC-T1 决定。
  - `lnv_sheenbidi`：单文件 `SheenBidi.c`。
  - `lnv_unibreak`：上游库目标的 9 个源文件。
- **测试**：`deps.text`（`tests/deps/test_text_deps.c`，C17），检查四个库的版本、FreeType 的模块配置生效（有 truetype/cff/smooth，没有 type1/pcf）、坏字体被拒绝、拉丁与阿拉伯文的脚本与方向判断和整形、双向层级、断行/字素簇/断词。`tools/deps/test_deps.py` 增加了部分克隆与摘录声明的测试。

### 验证
- 本机 Windows 四种配置（win-msvc-debug、win-msvc-asan、win-clang-debug、win-msvc-release，警告即错误）全部测试通过，含新的 `deps.text`。
- 本机 Android arm64 交叉编译（NDK r30，警告即错误）通过；没有连设备，`deps.text` 没在 Android 上运行。
- 仓库守卫 `tools/checks/check_repo.py`、`deps.py verify`、`tools/deps/test_deps.py` 通过；`THIRD_PARTY_NOTICES.txt` 已重新生成。
- CI（仓库公开后）全部通过，含 Linux GCC、Clang 的 ASan/TSan、fuzz 冒烟与 Android 交叉编译；PR #25 已合并。

### 链接后的体积
MSVC x64 Release（/O2），`deps.text` 实际链入的部分，用 lld-link 的映射文件按库统计：

| 库 | 体积 | 14-dependencies 原估计 |
|---|---|---|
| HarfBuzz | 1051 KiB | 0.6–1.2 MB |
| FreeType | 443 KiB | 0.4–0.7 MB |
| libunibreak | 128 KiB | < 0.2 MB |
| SheenBidi | 95 KiB | < 0.1 MB |
| 合计 | 约 1.7 MiB（测试程序 1712 KiB） | — |

- 测试调用了 `hb_shape`，所以 HarfBuzz 的整形部分基本都链进来了。FreeType 的 bbox、glyph、多主字体、描边、合成粗体这几个可选组件测试没有调用，没有计入。
- 文本栈约 1.7 MB，与 hello-quad 整个程序（1.69 MB）相当，是 Gallery 体积预算的主要部分。HarfBuzz 的精简配置（`HB_LEAN`、`HB_MINI`、按需关闭 AAT/数学/变体等）与 `-Os` 的效果由 T2-POC-T1 测量（PoC 计划要求的"HarfBuzz 精简配置对体积与功能的影响"）。

---

## 2026-12-04 · Claude · 基准框架 T1-BENCH-01 与 PoC 结论（分支 `claude/T1-BENCH-01-bench`，PR #21）

### 做了什么
- **基准框架**：
  - `schemas/benchmark-report.schema.json`：每个值都要写来源，采不到的写 `not_measured` 与原因；
  - `tools/bench/bench.py`：环境采集 + 套件 B-SIZE/B-START/B-MEM/B-IDLE/B-FRAMES + 统计（含中位数的 bootstrap 置信区间），输出 JSON、Markdown 与原始 CSV，写出前用 Schema 校验。方法与限制见 02-benchmark-spec §5 的"实现"。
  - `tools/bench/test_bench.py`：CI 自测，用假程序跑进程类套件。
- **基线程序**：`benchmarks/baseline-d3d11`，Win32 + D3D11 + 清屏，不含 Lunivect 代码，01-budget §2 的"框架增量"减去它。
- **hello-quad**：新增 `--seconds N`，用另一个线程调用 `lnv_app_quit`。
- **工具下载**：负责人同意下载 PresentMon。用 2.6.0，SHA-256 与发布页一致，放在 `D:\Tool\PresentMon-2.6.0`；它的清单是 `asInvoker`，不会弹 UAC。但开发机账户既不是管理员，也不在"Performance Log Users"组，ETW 会话被拒绝，所以报告里 PresentMon 的项写"未测量"并附它的报错（KI-029）。
- **第一份报告**：`reports/2026-12-03-phase1-nvidia-geforce-rtx-4070-laptop-gpu-154df96b17d9.{json,md}`（开发机，RTX 4070 Laptop，Release，从干净的提交 154df96 构建）。
  - hello-quad 1.69 MB；空闲私有工作集 14.79 MiB，基线 10.41 MiB，框架增量 4.38 MiB（预算 ≤ 15 MB）；
  - 热启动中位数 489 ms，基线 374 ms，都超出 150 ms 的预算（KI-030，时间没有分解）；
  - 空闲 CPU 单核 0.10%；连续渲染帧间隔中位数 6.06 ms（165 Hz），P99 6.18 ms。
  - 第一次运行的报告没有入库：二进制是从未提交的工作区构建的（提交号带 `-modified`），环境快照还把测试工具自己的 Python 进程算成了后台负载（已修正：排除自身及子进程）。
- **PoC 结论**：`docs/poc/results/phase0b-answered-by-phase1.md`。
  - ADR-0002 补记最低 MSVC 19.44；ADR-0003 → Accepted；ADR-0004 保持 Proposed（PoC-3 的输入法等仍要做）。
  - TASKS 的 Phase 0b 各行更新。

### 接手须知
- 跑基准：先构建 Release（`win-msvc-release`），再运行 `python tools/bench/bench.py --build-dir build/win-msvc-release --out reports --presentmon <PresentMon.exe>`，约 7 分钟，期间会反复弹出小窗口。
- 要 PresentMon/ETW 数据：把账户加入"Performance Log Users"组（需要管理员），或在管理员终端里运行。

---

## 2026-12-04 · Claude · 功能矩阵核对与 API 参考 T1-DOC-01（分支 `claude/T1-DOC-01-docs`，PR #19）

### 做了什么
- **`LNV_ERR_NOT_IMPLEMENTED` 登记**：
  - `tools/checks/not_implemented.py` 找出 `src/` 中产生这个结果的函数（注释、字符串和比较不算）；
  - 读 `docs/status/feature-matrix.md` 末尾“未实现登记”表第一列的函数名；
  - `check_repo.py` 第 9 项要求两者一致：未登记的函数、以及已经不再返回该结果的登记行，都让 CI 失败。自测 3 项在 `test_check_repo.py`。
  - 目前登记 6 个函数（GPU：没有编入后端、Vulkan 设备重建、STORAGE/INDIRECT、多重采样、深度模板纹理）。
- **API 参考**：`tools/docs/api_reference.py` 从 `include/lunivect/` 生成 `docs/api/reference/`（每模块一个文件加索引）：头文件开头的说明、分节、每个 `LNV_API` 函数、内联辅助、类型与常量，各带其上方的注释。生成物入库，`tools/checks/generated.json` 让仓库守卫核对它是最新的。

### 接手须知
- 改了公共头文件就要重新运行 `python tools/docs/api_reference.py --out docs/api/reference` 并提交，否则 Repository checks 失败。
- **新增模块头文件**（例如 Image 的 `image.h`，PR #17）时，还要把新生成的 `docs/api/reference/<模块>.md` 加进 `generated.json` 的 `outputs`。

### 怎么验证的
- 本机：`check_repo.py` 通过（含第 9 项与 API 参考）；`test_check_repo.py` 29 项通过；两次生成 API 参考逐字节相同。

---

## 2026-12-03 · Claude · 图片解码 T1-IMG-01（分支 `claude/T1-IMG-01-image`）

### 先说明
- 从 main 开分支，不依赖 App。App（PR #16）先合并，本分支随后合并了 main：`CMakeLists.txt`、`tests/CMakeLists.txt`、`all_unity.cpp`、`lunivect.h` 等的冲突都是两边各自追加，两边都保留。
- KI 编号：PR #16 用了 KI-026/027，本分支用 KI-028。

### 做了什么
- **比较 stb_image 与 Wuffs**（ADR-0011，负责人同意下载两者、只入库一个）：37 个文件、Pillow 作参考。JPEG 只有 Wuffs 逐像素一致；stb 的 JPEG 最大差到 121/255。Clang 构建下 Wuffs 的 PNG 快 33–45%、JPEG 持平或更快；MSVC 下 JPEG 慢 30–40%。体积多约 130–170 KB。结论：Wuffs。比较程序与语料在会话工作目录里，不入库。
- **入库**：`third_party/wuffs`（v0.4.0-alpha.12，`deps.py import`，提交与 GitHub API 核对），按 MIT 使用；`THIRD_PARTY_NOTICES.txt` 重新生成。
- **`include/lunivect/image.h`、`src/image/image.c`**（RFC-0004）：
  - Wuffs 与解码代码同一翻译单元、函数全为 static，不导出符号；经 SYSTEM 包含路径引入，不受项目警告约束；
  - 先读文件头、比较上限、溢出检查后再分配；解码器工作内存也有上限；
  - 像素先填黑：fuzz 发现 Wuffs 会"成功"解出一个一个像素都没写的畸形 JPEG（KI-028），不填的话图像就是旧堆内存；
  - PNG 是否透明由颜色类型和 `tRNS` 判断（Wuffs 把所有调色板图报告为可能透明）。
- **测试**：
  - `image.decode`（`tests/image/data`，由 `make_test_images.py` 用 Pillow 生成，结果入库）：16 个文件逐像素一致、预乘公式、上限（含声称 100000×100000 的文件头不分配像素）、损坏/截断/非图片、未写像素回归；
  - `fuzz_image_png`、`fuzz_image_jpeg` 与种子语料回放；CI 的 fuzz 任务加上这两个目标；
  - `adb_run.py` 把 `LNV_IMAGE_TEST_DATA` 目录推到设备（与 Golden 参考图同样处理）。

### 怎么验证的
- 本机 Windows 四种配置（见 PR）；本机 libFuzzer（clang-cl + ASan）PNG 60 秒 122 万次、JPEG 90 秒 51 万次无发现（修复未写像素问题之后；修复前 JPEG 两次都在 60 秒内触发）。
- Linux、Android 设备上的 `image.decode` 要看 CI / 真机。

### 遗留
- 颜色管理（ICC 等）、WebP/AVIF/GIF、PNG 编码：not started（RFC-0004 未决问题）。
- KI-028：畸形 JPEG 得到黑图而不是错误。

---

## 2026-12-04 · Claude · 图标导出 T1-BRAND-01（分支 `claude/T1-BRAND-01-icons`，PR #20）

### 做了什么
- 负责人同意下载 resvg（构建期工具）。用 **0.50.0**（linebender/resvg，Apache-2.0 或 MIT）：本机 `D:\Tool\resvg-0.50.0`，Windows 包 SHA-256 与发布页一致；CI 下载同一个 Windows 包并核对 SHA-256。
- `tools/brand/export.py` 按 BRAND.md §6 生成框架（`lunivect`）与 Studio（`studio`）的图标：
  - Windows `.ico`：256 用 PNG，其余为 32 位 BMP；
  - macOS `.iconset`：满版 Obsidian 方形底；
  - Android mipmap 与商店 512 图；
  - Linux hicolor 位图与 scalable SVG；
  - Web 的 `favicon.ico`/`favicon.svg`/`apple-touch-icon.png`。
- 小尺寸规则：框架标志 ≤ 32 px 用 `logo-small.svg`，Studio < 48 px 去掉 `#selection`。
- 校验：尺寸、文件集合、SHA-256（`tools/brand/icons.sha256`）。CI 的 Windows win-msvc-release 任务生成、比对并上传制品 `icons`。导出物不入库（BRAND.md §6）。

### 怎么验证的
- 本机 57 个文件，尺寸全部符合；抽看 32/256/180 px 的图（小尺寸几何、去掉选框、Obsidian 底）；Pillow 能解出三个 ICO 的每个条目。
- 第一次 CI 把这一步放在 Linux 的 Repository checks 里，失败了：resvg 0.50.0 的 Linux 发布包需要 glibc 2.43（用 lief 读符号版本确认），Ubuntu 24.04 只有 2.39，程序起不来。改为在 Windows 任务里用与本机相同的 Windows 包（哈希就是用它生成的）；`export.py` 的版本检查现在会打印 resvg 自己的报错。
- 以后要在 Linux 上导出：用更新的发行版（glibc ≥ 2.43）或 `cargo install resvg --version 0.50.0`，并先确认输出与 `icons.sha256` 逐字节一致（没有测过）。

### 遗留
- macOS 26 分层 `.icon`、Android 自适应图层与 VectorDrawable、MSIX 资源：not started。
- Linux 文件名是占位，app-id 待域名核验（KI-001）。
- `apple-touch-icon` 与 iconset 的标志几乎贴满方形（沿用 `logo.svg` 的裁切），是否需要留白由设计决定。

---

## 2026-12-03 · Claude · 合并发行版 T1-AMAL-01（分支 `claude/T1-AMAL-01-amalgamate`）

### 先说明
- 从 main 开分支；Image（PR #17）若先合并，`tests/CMakeLists.txt` 与状态文档会有追加型冲突，两边都保留。
- Phase 1 只有 Core 与 GPU，所以配置档是 `core` 与 `render2d`（Core + GPU）；`ui`/`full` 等模块写好后在 `PROFILES`/`PUBLIC` 里加。

### 做了什么
- `tools/amalgamate/amalgamate.py`：
  - 输出 `lunivect.h`、`lunivect.c`、`lunivect_config.h`、`backends/lunivect_gpu_{d3d11,vulkan}.c` 与各自的公共头、`third_party/`（按清单的 `modules` 选）、`THIRD_PARTY_NOTICES.txt`（只列这些依赖；`deps.notices` 加了过滤参数）、`AMALGAMATION.txt`（源码提交与构建说明）；
  - 源文件顺序读各模块 CMake 的源文件列表；内部头文件只内联一次，带 `#line`；生成的 `.c` 自己定义 `_GNU_SOURCE`（Linux/Android）；
  - `--check-reproducible`：两次生成逐字节比对，并检查没有 CRLF。
- `tests/amalgamation/`：构建时生成 `render2d`，只用生成的文件建 `lnv_amal`（Vulkan 时连同生成的 volk/VMA 胶水）；源码树的 Core 单元测试与 GPU 测试链接它（`amal.core.*`、`amal.gpu.*`）；同样的文件以 C++17 编译（`lnv_amal_cpp`）；`amal.reproducible`。

### 怎么验证的
- 本机 Windows：MSVC Debug 与 clang-cl 下 `amal.*` 18 项通过（含 D3D11/WARP 与 Vulkan/lavapipe 渲染）；手工以 MSVC `/W4 /WX` 编译生成文件的 C17 与 C++17 版本通过。
- Linux gcc/clang 与 sanitizer 要看 CI。

### 遗留
- 只有 Windows/Linux/Android 的 D3D11 与 Vulkan 后端；Metal 后端写好后加入 `BACKENDS`。

---

## 2026-12-03 · Claude · App 模块与示例 T1-APP-01（分支 `claude/T1-APP-01-app`）

### 先说明
- PR #14（SDL3）与 #15（Platform）已在 CI 全绿后自动合并；本分支是 PR #16。
- 公共 API 写在 RFC-0003。为了让 09 §2 的循环成立，同一 RFC 给下层各加了一个函数：
  - GPU：`lnv_gpu_swapchain_wait`；
  - Platform：`lnv_platform_set_live_resize_callback`。
- PR #14、#15 的 CI 修复：
  - SDL 自带的 `.gitignore` 挡住了 7 个 `.hlsl`，`deps.py verify` 现在会报被 git 忽略的入库文件；
  - Linux 缺 `libegl-dev`，SDL 静默去掉了 Wayland；
  - TSan 报 libdbus 内部的锁顺序，只抑制 libdbus 的 deadlock 报告；
  - 平台事件队列在字符串池为空时有 NULL + 0（UBSan）；
  - weston headless 没有 seat，Wayland 剪贴板跳过（KI-025）。

### 做了什么
- **`include/lunivect/app.h`、`src/app/app.c`**：
  - `LnvApp` 持有平台与一个 GPU 设备，`LnvWindow` = 平台窗口 + 交换链 + 调度状态；
  - 帧回调录制到 App 打开的命令缓冲，返回 `true` 要下一帧；事件回调可跳过默认处理（关闭请求 → 隐藏，无可见窗口 → 退出）；
  - 循环：帧外等名额 → 抽取事件 → 逐窗口渲染。按需窗口空闲时无超时睡眠；
  - 设备丢失：发 LOST 事件 → 恢复（每 250 ms 重试）→ 发 RESTORED；后端不能恢复时 run/poll 返回 `LNV_ERR_DEVICE_LOST`；
  - 帧统计环形缓冲与 CSV；
  - 回调里销毁窗口推迟到本轮结束。
- **GPU**：D3D11 用帧延迟可等待对象实现 `swapchain_wait`，Vulkan 用 `vkWaitForPresentKHR`，acquire 不重复等待。
- **Platform**：SDL3 后端用 `SDL_AddEventWatch` 捕获模态循环的 expose（`data1 = 1`），用 `SDL_PeepEvents` 取已排队事件（不抽取），再调回调；回调里 poll 不抽取、wait 不等待。
- **示例**（`examples/`，`LNV_BUILD_EXAMPLES`）：
  - `hello-quad`：App，1–4 个窗口，空格切换连续/按需，点击转动；着色器由 shaderc 生成（`examples/hello-quad/shaders/`），check_repo 核对；
  - `embed-d3d11`：Win32 + D3D11 宿主，每帧核对宿主管线状态不变；
  - `embed-vulkan`：离屏 Vulkan 宿主，录制到宿主命令缓冲，回读核对像素，可开验证层；
  - 两个 embed 示例只链接 Core + GPU。
- **测试**：`app.args`（所有平台）；`conformance.app`（8 项，需要显示器）；`conformance.platform.live_resize`；GPU 的等待规则与真实后端等待；示例的 CTest 冒烟（`example.*`）。

### 怎么验证的
- 本机 Windows 四种配置：MSVC Debug 32/32、ASan 32/32、clang-cl 32/32、Release 34/34。Android r30 Release 交叉编译通过（App 与示例，警告即错误）；手机未连接，没有在真机上跑。
- 具体结果：
  - `conformance.app`：按需窗口不请求就不画；连续窗口每轮一帧；动画帧数正确；150% 缩放下 320×240 DIP → 480×360 像素的帧；空闲 500 ms 只唤醒 1 次（退出）、0 帧；D3D11/WARP 模拟设备丢失后自动恢复并继续出帧。
  - 示例：`embed-vulkan` 在 lavapipe 与 RTX 4070 上开验证层零消息，中心像素都是 148,96,152；`embed-d3d11` 120 帧宿主状态不变；`hello-quad` 在 RTX 4070 上 D3D11 与 Vulkan 都能跑。
- Linux X11/Wayland 要看 CI。
- **没有验证的**：真实鼠标拖动边框、跨 DPI 显示器拖动、两个 VSync 窗口的帧率（KI-026）；画面本身只由程序核对（embed 示例回读像素），`hello-quad` 的窗口画面待负责人看一眼。

### 遗留
- B-IDLE 的 ETW 测量（CPU%、唤醒次数）属于 BENCH-01。
- 预测呈现时间是粗估（KI-027）；帧统计没有 GPU 时间与实际呈现时间。
- App 在 Android 上返回 `LNV_ERR_UNSUPPORTED`（GameActivity 后端在 Phase 2）。

---

## 2026-12-03 · Claude · 平台层 T1-PLAT-01/02（分支 `claude/T1-PLAT-01-platform`）

### 先说明
- PR #12（GPU-02）、#13（CORE-04）已自动合并；PR #14（SDL3）开着，本分支叠在它上面。
- 公共 API 写在 RFC-0002。与 10-platform 草案的差别：
  - 函数用 `lnv_platform_*` 前缀，`lnv_window_*` 留给 App；
  - 后端 SPI 不公开；
  - `LnvEvent` 定义在 Core。

### 做了什么
- **Core**：`lunivect/core/event.h`，加 `lnv_event_type_name`。
- **`src/platform/`**：
  - `platform.c`：公共层，含事件队列（字符串集中存放，交付后到下一次 poll 前有效）、窗口表、跨线程唤醒、参数校验；
  - `backend_host.c`：嵌入模式；
  - `backend_sdl3.c`：桌面平台。
- **SDL3 后端的要点**：
  - SDL 窗口坐标与 DIP 的换算：窗口坐标/DIP = 显示缩放 / 像素密度。
  - 时间戳加一个启动时测得的偏移，映射到 `lnv_time_now_ns`。
  - SDL 的键码就是 USB HID 方案，直接沿用。
  - 组合文本的位置从字符数换成字节偏移。
  - 文件对话框回调可能在别的线程，打包后用 SDL 事件送回平台线程。
  - SDL 的光标是全局的，指针进入窗口时重新应用该窗口的光标。
- **构建**：
  - `LNV_ENABLE_PLATFORM` 默认开；SDL 后端只在有 `SDL3::SDL3-static` 时编译；
  - `liblunivect` 包含 Platform 和 SDL（共享构建时 SDL 用 PIC）；
  - 静态 Platform 用 build-interface 链接 SDL（KI-024）。
- **测试**：
  - `platform.host`（单元测试，所有平台）；
  - `conformance.platform`（PLAT-02，8 项，见 10-platform §8）。
  - CI 上 Linux 的一致性测试在 Xvfb 和 weston 下各跑一遍。

### 怎么验证的
- 本机 Windows 四种配置全部通过：MSVC Debug/ASan、clang-cl 27/27，Release 29/29。
  - 本机屏幕缩放 150%：320×200 DIP 窗口是 480×300 像素。
  - Unicode 剪贴板往返正确。
  - 平台窗口上 D3D11（WARP）呈现 3 帧。
- Android r30 在小米 14 Pro 上 25/25，含 `platform.host`；`shared.exports` 含新 API。
- Linux 的 X11/Wayland 要看 CI。这也是 Vulkan 的 Xlib/Wayland 交换链（KI-021）第一次实际运行。

### 遗留
- KI-024：安装后的静态 Platform 需要使用者自己链接 SDL3。
- KI-025：真实输入法与文件对话框只能人工验收（交给 PoC-3 与 App 示例）。
- 托盘、通知、自定义标题栏、手柄：Phase 2 以后。

---

## 2026-12-03 · Claude · SDL3 入库 T1-DEP-01（分支 `claude/T1-DEP-01-sdl3`）

- **入库**：负责人同意下载后，用 `deps.py import SDL3` 按标签 `release-3.4.22`（提交 4efb4a0d）入库到 `third_party/SDL3`。
  - 共 1508 个文件，约 33 MB：只含 CMake 构建、头文件、源码和 Wayland 协议。
  - 没收测试、示例、IDE 工程和 Android Java 工程。上游的 AGENTS.md/CLAUDE.md 也不在内。
  - 许可证：
    - SDL 本身是 Zlib；
    - HIDAPI 有三种许可证可选，用 BSD 那一种，声明文件里只放 BSD 文本；
    - yuv2rgb 是 BSD-3-Clause；
    - Khronos 头文件是 Apache-2.0/MIT；
    - wayland-protocols 是 MIT。
  - 已写入 `MANIFEST.json` 和 `THIRD_PARTY_NOTICES.txt`。
- **构建**：`LNV_PLATFORM_SDL3` 在桌面平台默认开。
  - SDL 构建成静态的 `SDL3::SDL3-static`，只开视频与对话框子系统，音频、GPU、渲染器、手柄等都关掉。
  - SDL 保留自己的语言级别和警告设置，只共用 sanitizer。
  - `SDL_REVISION` 写死，不让 SDL 去 describe Lunivect 的仓库。
  - Android/iOS 不构建 SDL；fuzz 预设也关掉了它。
- **CI**：Linux 安装 X11/Wayland/xkbcommon/libdecor/D-Bus/IBus 的开发包。
- **测试**：`deps.sdl3` 核对版本、事件推送与读取、视频驱动列表。Linux 必须同时有 x11 和 wayland，否则说明构建缺开发包。
- **验证**：本机 Windows 四种配置通过；Linux 第一次构建 SDL 要看 CI。

---

## 2026-12-03 · Claude · 数学 SIMD T1-CORE-04（分支 `claude/T1-CORE-04-simd`）

- `lnv_mat4_mul`、`lnv_mat4_transform` 有了 SSE2（x64）和 NEON（arm64）版本，编译时选择。标量版本留作基准（`src/core/math_internal.h`），设计说明见 06-core。
- 测试 `math.simd_matches_scalar`：
  - 2000 组随机矩阵，SIMD 和标量结果都与双精度参考比较；
  - 单位矩阵相乘逐位相等，NaN 传播一致；
  - 测试会打印用的是哪种实现，以及与标量逐位相同的比例。
- 验证：
  - Windows MSVC Release 与 clang-cl 上走 SSE2，32000 个元素全部逐位相同。
  - Android r30 在小米 14 Pro 上走 NEON，18989/32000 逐位相同，其余在容差内（标量代码被合并成 FMA）。全部测试 24/24。
- 本分支基于 GPU-02 的分支（PR #12）；PR #12 合并后，本 PR 只剩自己的改动。

---

## 2026-12-03 · Claude · D3D11 收尾 T1-GPU-02：设备丢失后恢复、宿主纹理导入（分支 `claude/T1-GPU-02-device-recovery`）

### 先说明
- PR #11（AND-01）由 merge-on-green 在 CI 全绿后自动合并：删除了分支，并在 main 上补跑 CI，补跑也通过了。自动合并从此可用。
- 负责人决定：把 Phase 1（地基）剩下的任务做完，之后交给其他 AI；同意下载 SDL3、stb_image 与 Wuffs、resvg、PresentMon；Phase 0b PoC 由 Claude 补记已被实现回答的结论，其余交接（DECISIONS.md）。
- 公共 API 变更写在 RFC-0001（`docs/rfc/0001-gpu-device-loss-recovery.md`）。

### 做了什么
- **恢复**（`src/gpu/common/recovery.c`，设计见 RHI §10.1）：
  - `lnv_gpu_device_recover`：用于 Lunivect 自己创建的设备。
  - `lnv_gpu_device_lost` + `lnv_gpu_device_restore_d3d11`：用于嵌入设备。
  - `lnv_gpu_device_simulate_loss`：给应用测试自己的恢复代码。
  - `lnv_gpu_device_generation`：内容的所有者据此重新上传。
  - 公共层现在保存采样器描述、着色器字节码（着色器和管线共同持有、按引用计数释放）、完整的管线描述和交换链描述。
- **后端 SPI**：末尾加了可选的 `device_release` / `device_recreate`。D3D11 实现了它们（拆出 `lnv_d3d_open_` / `lnv_d3d_release_device_`）；Vulkan 填 NULL（Phase 2）。
- **D3D11 宿主纹理导入** `lnv_gpu_texture_import_d3d11`，与 Vulkan 版对应。
- **测试**：
  - `gpu.frames.device_recovery`（测试后端）：新设备创建失败时不泄漏、句柄不变、对象重建、调试名、帧编号、着色器已销毁的管线、交换链、无法恢复的后端。
  - `gpu.d3d11.recover`、`gpu.d3d11.embed_removed`（D3D11On12 + `RemoveDevice` 真实移除）、`gpu.d3d11.texture_import`。
  - `gpu.vulkan.device` 核对 Vulkan 恢复返回 `NOT_IMPLEMENTED`。

### 怎么验证的
- Windows 四种配置：MSVC Debug、ASan、clang-cl 24/24，Release 26/26。D3D11 开调试层，Vulkan 在 lavapipe 上开验证层。
- Android r30 Release 在小米 14 Pro 上 24/24，含新的公共层恢复测试，`shared.exports` 也包含新函数。
- `embed_removed` 核对了宿主报告丢失后，Lunivect 对旧设备的引用计数归零。

### 遗留
- Vulkan 恢复：Phase 2。
- 真实 TDR 下的恢复时间（目标 2 秒）要等 App/Gallery 再测。
- `LNV_EVENT_GPU_*` 事件随 Platform/App 加入。

---

## 2026-12-03 · Claude · Android 无头构建 T1-AND-01（已随 PR #11 合并）

### 先说明
- PR #10（merge-on-green）已手动合并。它要在 main 上才会运行，所以本 PR 是它第一次真正合并 PR。
- 负责人决定：下载 NDK r30（SHA-1 已核对）；真机做验收，MuMu 作对照（DECISIONS.md）。
- 开发机环境（不进仓库）：
  - NDK r30 在 `D:\Tool\Android\Sdk\ndk\30.0.16248370`；
  - adb 在 `D:\Tool\platform-tools`；
  - MuMu 用 `MuMuManager.exe control -v 0 launch` 启动，用 `MuMuManager.exe adb -v 0 -c connect` 连上 adb（127.0.0.1:16384），不需要去设置里开 ADB。

### 做了什么
- **在设备上运行测试**：`ctest --preset android-arm64-debug|release` 在连着的设备上运行全部测试，说明见 12-build-test-release §1.5。
  - `tools/android/adb_run.py` 是 CTest 的 `CMAKE_CROSSCOMPILING_EMULATOR`：推送程序（`--sync`）、转发 `LNV_*` 环境变量、推送参数里的主机文件、按退出标记读取退出码。
  - Golden：推送参考图，把输出拉回 `<build>/golden-out`。
  - `--info` 打印设备信息。自测 `test_adb_run.py`（8 项，假 adb）已加进 CI 的仓库检查。
- **Golden**：
  - 参考图和输出目录可以用环境变量 `LNV_GOLDEN_REF_DIR`、`LNV_GOLDEN_OUT_DIR` 覆盖；
  - `LNV_GOLDEN_KEEP=1` 写出每个场景的渲染结果；
  - 每个场景打印一行差异统计。
- **Android 测试环境**：Android 上的测试都带 `LNV_TEST_VK_HARDWARE=1`、`LNV_GOLDEN_HARDWARE=1`（没有 lavapipe）。`cpp.headers` 在 Android 上要求硬件设备。
- **NDK 版本检查**（`cmake/LunivectAndroid.cmake`）：不是 r30 就配置失败；有意试别的版本用 `-DLNV_ANDROID_NDK_CHECK=OFF`。
- **单个动态库 `Lunivect::Lunivect`**（偿还 TD-006）：
  - `LNV_BUILD_SHARED` 另外构建 `liblunivect.so` / `lunivect.dll`；模块库仍是静态库。
  - Core 与 GPU 的设置抽成 `lnv_core_setup` / `lnv_gpu_setup`，静态库和动态库共用。
  - ELF 上加 `--exclude-libs,ALL`：新的 `shared.exports` 测试一开始就抓到 `liblunivect.so` 把整个 libc++（`c++_static`）都导出了。
  - `shared.golden.<backend>` 让 Golden 场景链接动态库运行。
  - `win-msvc-release`、`linux-gcc-release`、`android-arm64-release` 预设打开了 `LNV_BUILD_SHARED`。
- **Vulkan 选设备失败时说明原因**：逐个列出被跳过的设备、它的 Vulkan 版本和缺的条件；完全没有物理设备时单独报告。起因是 MuMu 上的报错无法定位问题。
- **CI**：Android 任务在主机上运行 `shared.exports`；仓库检查加了运行器自测。

### 怎么验证的
- 小米 14 Pro（SM8650、Adreno 750，Vulkan 1.3.128，驱动 0.762.36，Android 16，非模拟器），NDK r30 构建：
  - Release 24/24，Debug 22/22；
  - Golden 7 个场景与 lavapipe 参考图相比都是 0 个超差像素，最大差 1/255。三种情况都一样：Release 链接静态库、Release 链接 `.so`、Debug 链接静态库；
  - job 测试反复运行 40 次全部通过。
- 本机 Windows 四种配置：
  - MSVC Release 26/26（含 `shared.golden.d3d11` / `.vulkan`），其余 24/24，开着验证层；
  - `lunivect.dll` 导出 273 个函数，与头文件声明一一对应。
- Android `shared.exports`：270 个函数，与声明一一对应。修复前它确实失败过，报出了 libc++ 符号。
- MuMu（对照）：
  - Core 测试除 `core.job` 外都通过；
  - Vulkan 测试失败，原因是没有物理设备；
  - `core.job` 卡住或提前返回。用与 Lunivect 无关的探针程序查明：转译后 pthread 互斥锁不互斥，详见 KI-023。

### 遗留
- 设备测试不在 CI，需要自托管设备 runner（KI-010）。
- Android 上的窗口和交换链没有测试（KI-021，随 Android 平台层）。
- 设备上没有开验证层。
- 没有 x86_64 Android 构建。

---

## 2026-12-03 · Claude · CI 全绿后自动合并（分支 `claude/ci-merge-on-green`）

### 先说明
- PR #9（GPU-03 的状态文档）在 CI 11/11 通过后合并。
- 负责人要求 CI 绿了就自动合并。GitHub 自带的自动合并在这个仓库用不了（私有仓库，免费套餐，没有必需检查），所以改用仓库内的工作流（DECISIONS.md 2026-12-03）。

### 做了什么
- `tools/ci/merge_on_green.py`：判断一个提交是否可以合并，可以就合并对应的 PR。
  - 条件：PR 开着、不是草稿、打了 `merge-on-green` 标签、头提交没变；该提交上有 CI 运行，每个工作流的最新一次运行和所有检查都通过。
  - 合并后删除分支，并在 base 分支上补跑这些工作流。
  - 支持 `--dry-run`。
- `.github/workflows/merge-on-green.yml`：CI 或 macOS 着色器工作流跑完时运行，加上标签时也运行。只检出 base 分支，不运行 PR 的代码。
- 自测 `tools/ci/test_merge_on_green.py`（18 项）加进了 “Repository checks”。
- AGENTS.md §3 第 5 条：没有负责人同意不要打这个标签。12-build-test-release §4 说明了合并流程，并更正了 Windows CI 行（Vulkan 已在 lavapipe 上运行）。

### 怎么验证的
- 自测 18/18 通过。
- 对真实提交做 dry-run：
  - PR #8、#9 的头提交判为 ready（11 个检查）。
  - PR #6 的头提交判为 ready（12 个检查、2 个工作流；macOS 任务第一次失败、重跑后通过，按最新结果算）。
  - e07ce67（PR #8 中 CI 失败过的提交）判为 not ready。
- 工作流本身只能在进入 main 之后运行（两种触发都用默认分支上的文件），所以本 PR 要手动合并一次。它第一次真正合并 PR 之后，再把状态改成 done (CI)。

### 遗留
- 补跑在 main 上的工作流失败时，没有人会被自动通知（Auto-fix 只看 PR）。

---

## 2026-12-03 · Claude · GPU-03 合并后的状态更新

- PR #8（GPU-03）在 CI 11/11 通过后合并（08d7eb1）。以下结论来自 CI 日志，不只看了通过标记：
  - Linux 四个配置都运行了 `gpu.vulkan`（device、embed_vulkan）和 `golden.vulkan`。gcc-release 与 clang-debug 开着验证层（`LNV_TEST_VK_VALIDATION=1`），ASan 与 TSan 不开，并预加载 lavapipe。
  - Windows 四个配置的 runner 上有加载器 1.3.300，lavapipe 已注册，没有设置 `LNV_TEST_VK_OPTIONAL`。所以 Vulkan 测试真的运行了，没有走 SKIP。
- 状态文档：
  - TASKS：GPU-03 done；DEP-01 的 Vulkan 这组 done（PR #7）。PR #7 合并时漏改了这条状态，这次补上。
  - feature-matrix 与 KI-019：SPIR-V 已在 Vulkan 驱动上运行，KI-019 只剩 MSL 没在 Metal 设备上运行。
  - PROJECT_STATUS：可开工的任务列表。

---

## 2026-12-03 · Claude · Vulkan 后端 T1-GPU-03（已随 PR #8 合并）

### 先说明
- PR #7（DEP-01 的 Vulkan 依赖）已在 CI 全绿后合并。
- 负责人决定：GPU-03 一个 PR 做完；同意下载验证层源码、lavapipe 和 Vulkan SDK。SDK 安装的 UAC 被取消，本机改用源码编译的验证层（DECISIONS.md）。
- 本机测试环境（开发机路径，不进仓库）：
  - lavapipe：`D:\Tool\mesa-26.3.1\x64\lvp_icd.x86_64.json`，用 `VK_ADD_DRIVER_FILES` 加入；
  - 验证层：`D:\Tool\vvl-1.4.363.1\install\bin`，用 `VK_ADD_LAYER_PATH` 加入。

### 做了什么
- **`src/gpu/vulkan/vulkan.c`**：完整的后端 SPI，设计说明见 RHI §10.3。
- **`include/lunivect/gpu_vulkan.h`**：
  - 导入宿主设备，并给出每帧的宿主命令缓冲；
  - 导入宿主图像；
  - 原生对象访问。
  - 与 05-context 示意稿的差别记在该文档 §3。
- **volk 改为在 C++ `namespace volk` 里编译**（`third_party/volk_impl.cpp`、`lnv_volk.h`）。否则它的全局 `vk*` 符号会和宿主链接的加载器重名；这个问题接入 VMA 时由链接器当场报出。VMA 的实现文件因此只包含 Vulkan 头文件，不包含 volk.h。
- **公共层**：
  - 按后端分派；
  - `AUTO` 在没有 D3D11 的平台上选 Vulkan；
  - 新增 `lnv_gpu_texture_adopt_`，供导入纹理使用。
- **D3D11 修正**（新测试暴露的原有问题）：采样器、光栅化和混合状态不再设置调试名。运行时会把描述相同的对象合并成一个，第二个不同的名字会引发调试层警告。
- **测试**：
  - `tests/gpu/render_fx.{h,c}` 是共享的 fixture。它统计上下文日志里的警告（验证层消息、泄漏、软件回退），失败调用的 `LNV_ERR_*` 记录不计；
  - `test_render.c` 是两个后端共用的渲染测试（原 D3D11 的 6 个，加新的 `cull_winding`）；
  - `test_d3d11.c` 只保留 D3D11 专属测试；
  - `test_vulkan.c` 有 device、Win32 swapchain、`embed_vulkan`（测试扮演宿主）。
- **Golden**：
  - 场景按后端参数化；
  - Vulkan 参考图在 lavapipe 上渲染；
  - 上下文日志里有警告或验证层消息时，场景失败。
- **CI**：
  - Linux 安装加载器、lavapipe 和验证层，普通构建开验证层，sanitizer 任务加了抑制文件；
  - Windows 下载 lavapipe（sha256 核对）并注册到 `HKLM\SOFTWARE\Khronos\Vulkan\Drivers`。runner 有加载器但没有驱动，而且提权进程会忽略驱动环境变量（KI-022）。
  - 前两轮 CI 暴露并已修复的问题：
    - `vk_mem_alloc.h` 自行包含 `vulkan.h`，引出 X11 头文件；
    - gcc 的截断警告和空指针警告；
    - 加载器卸载 lavapipe 之后，LSan 和 TSan 的抑制规则失效（改为预加载）；
    - Windows 的驱动注册问题。

### 怎么验证的
- 本机 Windows：
  - MSVC Debug、Release、ASan 和 clang-cl 四种配置 24/24 通过；Vulkan 测试与 Golden 在 lavapipe 上运行，开着验证层和同步验证。
  - 同一套 Vulkan 测试在 RTX 4070 上开验证层也全部通过；Vulkan Golden 在 RTX 4070 上与 lavapipe 参考图的差异在阈值内。
- 同步验证起过作用：它发现过一批拷贝里的写后读冒险，已经修复。
- Vulkan（lavapipe）与 D3D11（WARP）的参考图逐张比较：7 个场景都没有超差像素，最大差 1/255。人工看过方向断言场景和裁剪/视口场景。
- 显式跳过路径：没有 Vulkan 驱动时，设了 `LNV_TEST_VK_OPTIONAL=1` 打印 SKIP，没设就失败，两种都核对过。
- Android arm64 Debug/Release 能交叉编译（含 Android surface 代码）。
- Linux：见 PR 的 CI。

### 遗留
- KI-021：未测试的路径，包括 Xlib、Wayland、Android 的交换链，Vulkan 1.1/1.2 设备，以及不可用呈现模式的回退。
- KI-022 已解决：Windows CI 在 lavapipe 上运行 Vulkan，但 runner 上没有验证层，验证层只在 Linux CI 和本机开。
- TD-010：屏障偏保守。TD-011：每次 execute 单独提交；重建交换链前等设备空闲。
- Vulkan 设备丢失后重建：Phase 2。D3D11 纹理导入：not started。

---

## 2026-12-03 · Claude · 第三方依赖 T1-DEP-01：清单、校验与 Vulkan 依赖（分支 `claude/T1-DEP-01-vulkan-deps`）

### 先说明
- PR #6（着色器工具 SPIR-V/MSL）在 CI 12/12 通过后合并，GPU-04 done。
- 负责人决定：DEP-01 这次**只入库 Vulkan 这组**；SDL3 与文本栈以后入库，届时先确认下载（DECISIONS.md）。

### 做了什么
- **`third_party/`**，入库三个依赖，都是浅克隆锁定的标签后核对提交号：
  - Vulkan-Headers `vulkan-sdk-1.4.363.0`：只取 C 头文件和许可文件；
  - volk：同一个 SDK 标签；
  - VMA v3.5.0：只取 `vk_mem_alloc.h` 和许可文件。
  - 共 42 个文件，约 2.9 MB。版本、提交号、许可都已逐个读过，记在 `MANIFEST.json`；Vulkan-Headers 按 MIT 使用。
- **`tools/deps/deps.py`**：
  - `verify`：用目录哈希比对清单；也检查文件范围、许可文件，以及是否有未登记的目录或文件；
  - `import`：克隆标签、核对提交，用 `git cat-file` 读取原始 blob。本机 `core.autocrlf=true` 会把检出的文件改成 CRLF，所以不能直接拿检出的文件；
  - `notices`：生成 `THIRD_PARTY_NOTICES.txt`，登记在 `generated.json`。
- **`.gitattributes`**：`third_party/*/** -text`，入库文件字节保持与上游一致。
- **check_repo**：`third_party/<dir>/` 下的上游代码交给 deps.py 检查；`third_party/` 顶层我们自己的文件照常检查（新增自测）。
- **CMake**：
  - `third_party/CMakeLists.txt` 定义 `lnv_vulkan_headers`、`lnv_volk`、`lnv_vma`，非 Apple 平台且开启 GPU 时构建；
  - `vma_impl.cpp` 编译 VMA 的实现部分，Vulkan 函数由 volk 动态提供；
  - 新增 `lnv_apply_third_party_defaults`：语言标准和 sanitizer 与项目相同，不开警告；sanitizer 部分抽成了公共函数。
- **测试 `deps.vulkan`**：
  - 编译期断言用的是入库的 1.4.363 头文件，不是系统或 SDK 自带的；
  - 运行时调用 `volkInitialize`：没有加载器时通过；有加载器时要求能取到版本号；
  - 调用 `vmaDestroyAllocator(NULL)` 确认 VMA 能链接。
- **依赖矩阵核验**（KI-002）：Wuffs、SQLite、GameActivity、PFFFT 已核对；dav1d 只核对了 GitHub 镜像。

### 怎么验证的
- 本机 Windows 四种配置 21/21 通过。`deps.vulkan` 在 RTX 4070 驱动上加载到 Vulkan 1.4.357。
- Android arm64 Debug/Release 交叉编译通过，包括 volk、VMA 和测试程序。
- `deps.py` 自测 12 项：每条规则都有故意违规的用例，导入流程用本地 git 仓库验证，不联网。
- 用文档里的 `sha256sum -t` 命令独立算出的三个目录哈希与清单一致。
- 入库文件逐个与上游检出的文件比较（把 CRLF 换回 LF 后），全部相同，且没有 CRLF。
- Linux 与 CI：见 PR。

### 遗留
- **待实现**：
  - SDL3、FreeType、HarfBuzz、SheenBidi、libunibreak 入库（DEP-01 剩余）；
  - `lunivect pack` 的 SBOM 生成（构建文档 §4）。
- **待确认**：
  - Vulkan-Headers 不在原依赖矩阵里。它只有头文件，是 Vulkan 后端（ADR-0003）和 volk/VMA 的必需部分，所以我**没有另写 ADR**，只补进了矩阵；复核者认为需要 ADR 的话再补。
  - volk 的窗口系统扩展宏（`VK_USE_PLATFORM_*`）还没定，留给 GPU-03 设在 `lnv_volk` 上（见 `third_party/CMakeLists.txt` 的注释）。

---

## 2026-12-02/03 · Claude · 着色器工具 T1-GPU-04：SPIR-V 与 MSL（分支 `claude/T1-GPU-04-spirv-msl`，PR #6）

### 先说明
- PR #5（DXBC 与 Golden）已在 CI 11/11 通过后合并。
- 负责人同意下载 DXC 与 SPIRV-Cross（DECISIONS.md）。

### 做了什么
- **编译器版本锁定**：`tools/shaderc/toolchain.json`。
  - DXC 1.9.2609：发布包的 sha256 来自 GitHub 发布资产的 digest 字段；
  - SPIRV-Cross `vulkan-sdk-1.4.363.0`：提交 `f11ba9f0…`；
  - shaderc 拒绝其他版本，生成结果因此在每台机器上逐字节相同。
- **安装脚本** `tools/shaderc/fetch_toolchain.py --dest <目录>`：
  - DXC：下载后先核对大小和 sha256，只解出编译器与许可文件，不取 `dxil.dll`；
  - SPIRV-Cross：克隆标签，核对提交，用 CMake 编译命令行工具；
  - 最后用 shaderc 的同一套版本检查确认，并打印 `LNV_DXC`/`LNV_SPIRV_CROSS`。
- **shaderc 新增 SPIR-V 1.3（Vulkan 1.1）与 MSL 2.1 输出**，设计见 RHI §4.2。要点：
  - DXC 使用 HLSL 2018 规则，语义与 fxc 一致；
  - DXC 先按寄存器编绑定号，shaderc 与 fxc 的反射核对后，按 JSON 改写 set/binding；
  - MSL 的 buffer/texture/sampler 索引等于 D3D11 寄存器号（`slot`）；
  - 检查 cbuffer 顶层成员偏移在 D3D 与 Vulkan 下一致；
  - 检查顶点输入 `TEXCOORD<n>` = location n、`SV_Target<n>` = location n、顶点输出与片元输入同名同号。
- **生成头文件**：每个入口有 `_dxbc`、`_spirv`（`uint32_t` 数组，4 字节对齐）、`_msl`（含结尾 NUL）三份代码，访问函数按格式返回。
- **`tools/shaderc/validate.py`**：从生成的头文件里取出代码，交给 `spirv-val` 或 `xcrun metal`。
- **CI**：
  - Linux 仓库检查：安装 Ubuntu 的 `spirv-tools`，校验入库的 SPIR-V；
  - Windows msvc-debug：缓存并安装锁定的编译器，设置 `LNV_SHADERC_REQUIRE_TOOLCHAIN=1`（缺工具时自测失败而不是跳过），然后重新生成并比对。

### 怎么验证的
- 本机 Windows 四种配置 20/20 CTest 通过（D3D11 测试和 Golden 改用新头文件）。
- 生成的头文件在 clang 的 C17 与 C++17、`-Wall -Wextra -Wpedantic -Wconversion -Werror` 下通过。
- `test_shaderc.py` 共 23 项：
  - 合成 SPIR-V 覆盖改写和每条规则；
  - 3 项端到端用真实编译器：绑定改写、MSL 索引、确定性、`float3x3` 后接 `float` 的偏移冲突、顶点输入乱序。
- 人工核对：
  - MSL 文本：`[[attribute(n)]]`、`[[buffer(0)]]`/`[[texture(0)]]`/`[[sampler(0)]]`；
  - 用 spirv-cross 输出的 Vulkan GLSL 视图核对 set/binding。
- `fetch_toolchain.py` 在本机完整跑过：下载、校验、克隆、编译；第二次运行复用已安装的工具；清单变化后自动重装。
- 生成结果与手工安装的同版本工具产出的逐字节相同。
- CI（PR #6，12/12 通过）：
  - Linux：`spirv-val`（SPIRV-Tools v2025.1）校验 4 个 SPIR-V 模块；
  - Windows：用 CI 上编出的工具重新生成，与入库文件逐字节一致；端到端自测运行，没有跳过；
  - macOS：负责人同意后新增 `shaders-macos.yml`，用 Xcode 26.6 的 Metal 编译器（32023.883，无需另装组件）编译 4 个 MSL，零警告，耗时约 13 秒。

### 遗留
- 生成的着色器没有在 Vulkan 驱动或 Metal 设备上运行过（KI-019，随 GPU-03 与 Metal 后端）。
- macOS 任务只在 `**/shaders/**`、`tools/shaderc/**` 或该工作流变化时运行（负责人决定，控制计费）。
- 新登记 KI-019（部分解决）、KI-020。
- 本机工具装在 `D:\Tool\shaderc-toolchain`（开发机路径，不进仓库）。

### 待架构决定（暂定，Metal 后端开工时确认）
- MSL 目标版本暂定 2.1（macOS 10.14 / iOS 12）；只生成 macOS 版，iOS 的差异以后再看。
- Metal 后端的 buffer 参数表：常量缓冲占 0–13（等于 `slot`），顶点缓冲从 16 起。

### 下一位接手者
- 改着色器：先装好工具（见上），再运行 `python tools/shaderc/shaderc.py <spec> --out <dir>`。缺工具或版本不对时，shaderc 会给出安装命令。

---

## 2026-12-02 · Claude · 着色器工具 T1-GPU-04（DXBC）与 Golden T1-GPU-05（分支 `claude/T1-GPU-04-05-shaderc-golden`，PR #5）

### 先说明
- PR #4（D3D11）已在 CI 11/11 通过后合并；Windows CI 在 WARP 上跑了 D3D11 测试。
- 本次 shaderc **只做了 DXBC**。SPIR-V/MSL 需要下载带 SPIR-V 的 DXC 与 SPIRV-Cross，按规定先请负责人确认（DECISIONS.md）。

### 做了什么
- `tools/shaderc/shaderc.py`：
  - 输入：每个着色器一个 `.shader.json`，写明源文件、入口和"资源名 → 组/绑定号"；
  - 处理：用 fxc 编译，自行解析 DXBC 的 RDEF/ISGN 段，检查各条规则，生成确定性的头文件；
  - 自测 `test_shaderc.py`：在合成的 DXBC 上验证每条规则，有 fxc 时再跑一个端到端用例。
  - 设计见 RHI §4.1。
- 测试着色器 `tests/gpu/shaders/basic.{hlsl,shader.json}`，生成物 `tests/gpu/shaders/generated/basic.h`；D3D11 测试改用它，不再在测试运行时编译。
- 生成物一致性：`tools/checks/generated.json` 增加 `platforms` 字段；Windows CI（msvc-debug）重新生成并比对。
- `tests/golden/`：
  - 自带无压缩 PNG 读写、比较规则（±2/255、≤0.1%）、差异图；
  - 7 个 D3D11 场景，参考图在 `tests/golden/ref/d3d11/`；
  - 更新脚本 `tools/golden/update.py`；CI 失败时上传 `golden-out/`。

### 怎么验证的
- 本机 Windows 四种配置 20/20 CTest 通过，Android 交叉编译通过。
- shaderc：
  - 同一源码在不同目录生成的结果逐字节相同；
  - 故意改动 HLSL 而不重新生成时，`check_repo.py` 报"out of date"。
- Golden：
  - 7 张参考图我逐张看过，内容符合场景定义；渲染到纹理的场景另有方向断言；
  - 故意换错参考图时测试失败，并写出实际图和差异图；
  - `LNV_GOLDEN_HARDWARE=1` 用 RTX 4070 渲染，与 WARP 参考图比较全部在阈值内。
- Linux 与 Windows CI：见 PR #5。

### 遗留
- shaderc 的 SPIR-V 与 MSL 输出（GPU-04 剩余）。
- Golden 的 Vulkan 参考图（随 GPU-03）。
- D3D11 的资源重建与纹理导入（GPU-02 剩余）。
- 新登记 KI-018；KI-017 已解决。

### 下一位接手者
- 写新着色器：先写 `.hlsl` 和 `.shader.json`，再运行 `python tools/shaderc/shaderc.py <spec> --out <dir>`，并把条目加进 `generated.json`。
- 更新 Golden 参考图：只能用软件光栅化器重新渲染，逐张检查，并在 PR 里附上新旧图对比。

---

## 2026-12-02 · Claude · D3D11 后端 T1-GPU-02（分支 `claude/T1-GPU-02-d3d11`，PR #4）

### 先说明
- 负责人指派 Claude 实现 GPU-02，并先于 GPU-04 进行（DECISIONS.md）。PR #3 已在 CI 11/11 通过后合并。

### 做了什么
- `src/gpu/d3d11/d3d11.c`：实现完整的 SPI。设计说明见 `docs/rendering/01-rhi.md` §10.2。
  - 用 `LNV_COM` 宏同时支持 C 与 C++ 编译，`all_unity.cpp` 会把它当 C++ 编译一遍。
- `include/lunivect/gpu_d3d11.h`：导入宿主 D3D11 设备，并保存/恢复宿主管线状态；`lnv_gpu_d3d11_device/context` 取原生对象。
- 公共层的改动：
  - `LnvGpuBindingDecl.slot`：扁平寄存器号，带校验；
  - `LNV_GPU_DEVICE_SOFTWARE` 标志；
  - UNIFORM 不能与 VERTEX/INDEX 组合；纹理到缓冲的拷贝只允许写入 READBACK 缓冲；
  - `lnv_gpu_device_create` 分派到内置后端，`AUTO` 在 Windows 上选 D3D11；
  - 后端报错时保留后端自己的说明（调用前清空错误槽）。

### 怎么验证的
- 本机 Windows 四种配置 19/19 CTest 通过。
- `gpu.d3d11` 的 9 个用例：
  - 默认在 WARP 上运行；设置 `LNV_TEST_D3D11_HARDWARE=1` 后在 NVIDIA RTX 4070 Laptop（驱动 32.0.16.2124）上也全部通过；
  - 两种设备都开着调试层，零警告零错误。调试层发现过一个真实问题：常量缓冲的部分更新，已修复。
- 嵌入状态测试：宿主管线状态逐项不变，宿主设备的引用计数复原。
- Android arm64 交叉编译（NDK r27）通过。
- Linux、CI 上的 Windows：见 PR #4。

### 遗留
- 设备丢失后重建资源：只做了检测，没有强制移除的测试工具。
- `lnv_gpu_texture_import_d3d11`。
- Golden 测试框架（GPU-05）：目前用像素断言。
- 着色器工具（GPU-04）：目前测试在运行时编译 HLSL，KI-017。
- 未测试：低功耗适配器选择、`FIFO`、`IMMEDIATE`（tearing）呈现模式。
- 新登记：TD-008、TD-009，KI-016、KI-017。

### 下一位接手者
- **GPU-03（Vulkan）**：`tests/gpu/test_d3d11.c` 的场景可以直接改写成 Vulkan 版本做对照；`slot` 字段 Vulkan 不用。
- **GPU-04**：生成的反射要填 `slot`，并强制 `TEXCOORD<location>` 语义。

---

## 2026-12-02 · Claude · GPU RHI 公共层 T1-GPU-01（分支 `claude/T1-GPU-01-rhi-common`，PR #3）

### 先说明
- 负责人把任务书中分给 Neon 的 T1-GPU-01 交给 Claude（DECISIONS.md）。PR #2 已在 CI 11/11 通过后按负责人指示合并。
- **这里没有任何真实 GPU 后端**。`lnv_gpu_device_create` 对 D3D11/Vulkan 返回 `LNV_ERR_NOT_IMPLEMENTED`，所以目前什么也画不出来。

### 做了什么
- Core 新增 `LnvNativeSurface`（`core/native.h`）：原生窗口的纯数据描述，GPU 由此不依赖 Platform。
- `include/lunivect/gpu.h`：RHI 公共 API（Phase 1 子集，RHI §9）。
- `include/lunivect/backend/gpu.h`：后端 SPI，包括已校验、已解析的命令流 `LnvGpuCmd` 和后端函数表 `LnvGpuBackendInterface`。
- `src/gpu/common/`：
  - 句柄表；
  - 描述校验与录制期校验：错误在 submit 时返回，并附具体消息；
  - 帧编号与完成跟踪：完成进度来自后端 fence 或宿主上报；
  - 延迟销毁；
  - 帧环形上传：多块合并，稳态零分配；
  - 回读、交换链后备缓冲语义、设备丢失状态、调试名、销毁时的泄漏报告、`gpu.*` 诊断计数器。
- 设计说明与草案差异：`docs/rendering/01-rhi.md` §10.1。

### 怎么验证的
- `tests/gpu/test_backend.c`：只供测试的 CPU 后端。清屏和拷贝在"GPU 完成"时才执行，因此过早释放、上传内存过早复用都会被直接发现。
- 17 个用例：
  - 7 组校验，覆盖每一类非法组合，断言错误码和消息内容；
  - 延迟销毁的帧完成序列；
  - 宿主上报完成；
  - 上传与回读的往返数据；
  - 环形内存复用与增长；
  - 稳态 1000 帧零堆分配（跟踪分配器计数）；
  - 10 万帧临时纹理（存活数不超过 3，无提前释放）；
  - 设备丢失、泄漏报告、交换链、计数器。
- 本机 Windows 四种配置 18/18 CTest 通过。
- `all_unity.cpp` 把 Core 与 GPU 全部源码作为一个 C++17 编译单元编译，确保跨模块 static 名不冲突。
- Android arm64 交叉编译（NDK r27）通过。
- Linux/TSan、NDK r30：见 PR #3 的 CI。

### 遗留
- D3D11 后端（GPU-02）与 Vulkan 后端（GPU-03），包括设备丢失后的资源重建。
- `LNV_BUILD_SHARED` 与 GPU 同开时配置阶段报错（TD-006）。
- 逐 draw 的绑定存活检查开销（TD-007）。
- KI-014、KI-015：顶点与索引的越界检查范围。

### 下一位接手者
- **GPU-02/03 实现者**：
  - 只需实现 `LnvGpuBackendInterface`；命令流满足 `backend/gpu.h` 中列出的保证，不必再校验。
  - Vulkan 必须启用 `robustBufferAccess`（KI-015）。
  - 用 `tests/gpu/test_gpu.c` 的场景加 Golden 测试做对照。
- **复核者**：重点看
  - `device.c` 的完成跟踪与 `lnv_gpu_retire_`（帧内与帧间的退休帧号）；
  - `upload_reset_slot_` 的复用时机；
  - `commands.c` 的 draw 校验。

---

## 2026-12-02 · Claude · Core 第二批（分支 `claude/t1-core-jobs`，PR #2）

### 先说明
- PR #1 已在 CI 10/10 通过后按负责人指示合并，没有非作者审查（DECISIONS.md 2026-12-02）。欢迎复核者事后审查 `main` 上的代码。

### 做了什么
- **任务执行器**（`core/job.h`、`src/core/job.c`）：
  - `LnvJob` 放在调用方存储中，提交不分配内存；`LnvJobGroup` 负责完成计数与等待，等待方会代跑排队任务。
  - 执行器是可由宿主替换的函数表 `LnvJobExecutor`；内置工作线程池 `LnvJobPool` 与内联执行器；提供 `lnv_job_parallel_for`。
  - `LnvContextDesc` 新增 `jobs`、`job_threads` 字段和 `LNV_CONTEXT_JOB_THREADS` 标志。Context 现在按 `size` 读取描述结构，旧版本程序的描述结构仍被接受。
- **线程**：信号量、`lnv_thread_set_current_priority`（Windows 含 MMCSS、Linux nice/SCHED_FIFO、Android nice）、`lnv_cpu_info`。
- **日志与诊断**：
  - 实时线程事件环 `LnvLogRing`：无格式化，环满计数，由非实时线程刷出。
  - 诊断计数器 `lnv_diag_*`：按名注册，更新是实时安全的原子操作。
- **文件系统**：
  - `LnvFileSystem` 增加可选的 `map/unmap`，`LnvFileView` 统一"映射或拷贝"。
  - 目录文件系统在所有平台上区分大小写；Windows 通过比对最终路径实现，这也缓解了 KI-008 在 Windows 上的问题。
- **守卫检查**（T1-INFRA-02 收尾）：
  - `tools/checks/modules.json` 是依赖图的单一来源，检查图无环、src 目录已声明、源码/公共头/CMake 链接只用已声明依赖。
  - `generated.json` 提供生成物一致性检查框架。
  - `test_check_repo.py` 为每项检查准备故意违规的用例（23 个），并已加入 CI。
- **Android**：`android-arm64-debug/release` 预设（API 26），CI 增加 NDK r30 交叉编译任务。

### 怎么验证的
- 本机 Windows 11 x64，四种配置（`-DLNV_WARNINGS_AS_ERRORS=ON`）：16/16 CTest 通过，单元测试 28 个新用例全部执行。
- 任务执行器：
  - 2^20 个小任务压测，逐任务检查恰好执行一次；
  - 嵌套等待（2 个工作线程，64×16 个任务）；
  - 宿主执行器替换（无 `help`，等待方必须阻塞后被唤醒），以及拒绝提交的回滚；
  - 优先级顺序；销毁时排干队列；旧版本描述结构。
- Android arm64：本机 NDK r27 交叉编译 Debug/Release 通过。**没有在设备上运行**：没有连接设备，MuMu 未启动。
- Linux（含 TSan）与 NDK r30：只在 CI 中运行，结果见 PR #2。

### 遗留
- `LnvEvent`/`LnvNativeSurface`（随 Platform/GPU）、SIMD 数学、对象调试名（随 GPU-01/UI）。
- Apple 平台：线程优先级返回 `LNV_ERR_UNSUPPORTED`；`res://` 大小写严格未实现。
- 新登记 TD-004、TD-005，KI-011…KI-013。

### 下一位接手者
- **复核者**：重点看 `job.c` 中的完成协议（`finishing_` 计数保证等待方可以安全销毁组），以及 `fs.c` 的 `lnv_fs_check_exact_name_`。
- **Neon**：Core 已可支撑 PoC 与 T1-PLAT/GPU。模块依赖规则以 `tools/checks/modules.json` 为准，新增依赖边先写 ADR。

---

## 2026-12-01 · Claude · Core 地基第一版（分支 `claude/t1-core-foundation`）

### 做了什么
- 仓库建在 GitHub（私有）：<https://github.com/cux-rn/lunivect>；`main` 上是 Phase 0 文档。
- 负责人决定已记录在 `DECISIONS.md`（全部采纳推荐项；Neon = Gemini；播放器名为 Opus；MIT 许可证已加入）。
- 构建系统：CMake ≥ 3.25 + `CMakePresets.json`（Windows MSVC/clang-cl、Linux gcc/clang + ASan/UBSan/TSan/fuzz），安装导出 `Lunivect::Core`。
- Core 模块（`include/lunivect/core/*.h` 13 个头文件，`src/core/*.c` 11 个源文件）：基础类型与结果码、原子操作、分配器与跟踪分配器、Arena/Pool/句柄表、Vec/HashMap/SPSC/MPMC、字符串/UTF-8/UTF-16/哈希/驻留、数学、日志、线程原语、单调时钟与 `LnvClockMap`、路径安全与文件系统、`LnvContext`。
- 测试：10 个单元测试套件（47 个用例）、C++17 头文件测试、Core 全部源文件作为单个 C++17 编译单元的编译检查（同时防止 static 名冲突，为合并发行版做准备）、2 个 fuzz 目标 + 语料回放。
- 仓库守卫：`tools/checks/check_repo.py`。CI：`.github/workflows/ci.yml`。

### 怎么验证的（本机 Windows 11 x64，均为 `-DLNV_WARNINGS_AS_ERRORS=ON`）
- `win-msvc-debug`、`win-msvc-release`、`win-msvc-asan`（MSVC 19.44，AddressSanitizer）、`win-clang-debug`（clang-cl 21，`-Wconversion -Wshadow -Wformat=2` 等）：各 13 项 CTest 全部通过。
- `check_repo.py` 通过，并用一个故意违规的临时文件确认它能拦截越界 include、无编号 TODO、缺 SPDX。
- **Linux（gcc/clang/ASan/UBSan/TSan）与 libFuzzer 只在 CI 中运行**，本次推送后才有第一次结果。

### 开发中发现并修复的设计问题
- Robin Hood 哈希表：原设计用 8 位探测距离，超限时会丢失被挤出的条目。改为 32 位距离，插入路径不再有失败分支（`containers.c` 注释说明了不变量）。
- 时钟映射：样本少时斜率噪声极大，启动阶段被误判为"跳变"。加入预热期（24 个观测）和物理漂移上限（±1000 ppm），样本容量提高到 256 以覆盖 2 秒窗口。

### 未完成（如实）
- 任务执行器、日志每线程环形缓冲、诊断计数器、文件内存映射、SIMD 数学、`LnvEvent`/`LnvNativeSurface`（随 Platform/GPU）。
- 依赖图无环检查、生成物一致性框架（T1-INFRA-02 剩余）；Android 预设。
- 已知限制见 `KNOWN_ISSUES.md` KI-008…KI-010。

### 下一位接手者
- **复核者（GPT/Codex 或人类）**：审查 PR；重点看 `atomic.h`（MSVC 路径）、`containers.c`（Robin Hood 与 MPMC）、`time.c`（拟合与限速修正）、`fs.c`（路径规范化）。
- **Neon（Gemini）**：Phase 0b PoC（T0-POC-1 起）；Core 剩余项可在 PoC 之间并行。

---

## 2026-12-01 · Claude（首席架构师）· Phase 0 设计初稿

### 做了什么
- 品牌：`assets/branding/` 下 13 个 SVG（主标志按原稿、小尺寸版、深/浅/单色版、字标与浅色字标、横/纵组合及浅色版、Studio 图标、favicon）与 `BRAND.md`。
- 架构与规范：`docs/` 下全部 Phase 0 交付物，索引见 `docs/README.md`；根目录治理文件；ADR 0001–0010；`specs/layout.ebnf`。
- Neon 任务书：`docs/tasks/phase1-taskbook.md`；看板 `TASKS.md`。

### 怎么验证的
- 品牌 SVG：用无头 Edge 光栅化，在 Obsidian / Light Surface / 白色背景上于 16、24、32、48、64、128 px 目视检查；小尺寸版在 16/24/32 px 放大逐像素检查。对比度由脚本按 WCAG 2.x 相对亮度公式计算（结果在 BRAND.md §4.3）。
- 第三方版本与许可证：2026-12-01 通过 GitHub Releases/License API、官方下载页与许可证原文核验（来源列在依赖矩阵 §5）。
- SDL_GPU 不支持导入外部设备、无 D3D11 后端：读取 SDL3 官方 wiki 的 `SDL_CreateGPUDeviceWithProperties` 属性列表核实。
- **没有运行任何框架代码**——仓库里没有框架代码。

### 未完成 / 未验证
- 全部 PoC 未执行；所有性能数字是目标而非实测。
- 名称/商标/包名/扩展名冲突未核验（刻意未把未公开的项目名提交给外部搜索服务）。
- 依赖矩阵中 5 项未核验（KNOWN_ISSUES KI-002）。
- 工作目录不是 git 仓库；未建立 CI。
- 没有非作者复核。

### 待负责人决定
见 `DECISIONS.md` "待负责人决定"表。

### 下一位接手者
- **Neon**：从 `docs/tasks/phase1-taskbook.md` 的 Phase 0b（T0-POC-1）开始。T0-POC-3、5、T1、L 可在 T0-POC-1 之后并行。
- **GPT/Codex**：建议先做 T0-REVIEW：复核 `docs/architecture/00-requirements-review.md`、`03-architecture-options.md`、`05-context-and-embedding.md`、`docs/rendering/01-rhi.md`，意见写入 `DECISIONS.md`。

### 待架构决定（开发者提出）
（空）
