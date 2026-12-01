# PoC 01 · 关键技术验证计划

> 状态：Phase 0 草案 · 2026-12-01
> 规则：PoC 代码放在 `poc/<id>-<name>/`，**不是正式实现**，不得被 `src/` 引用或复制（见目录结构文档 §3）。每个 PoC 交付：`README.md`（问题、方法、环境、结论）+ 原始数据 + 对相关 ADR 的更新建议。结论必须基于测量数据；测不到就写"未测量"。

## 1. 总览与优先级

| ID | 问题 | 阻塞 | 优先级 | 工作量 |
|---|---|---|---|---|
| PoC-1 | 工具链与 C17/C++17 双编译基线、NDK r30 无头构建 | Phase 1 全部 | P0 | S |
| PoC-2 | 首个 Windows 图形后端：D3D11 vs D3D12 vs Vulkan 的帧时间与延迟；着色器工具链 | ADR-0003 | P0 | L |
| PoC-3 | 平台层：SDL3 的输入法、自定义标题栏、输入时间戳、体积，对照最小 Win32 | ADR-0004 | P0 | M |
| PoC-4 | 嵌入：D3D11 宿主状态保持、Vulkan 宿主录制 | 补充要求 §5–7 | P0 | M |
| PoC-5 | 体积与内存基线：SDL3 + FreeType + HarfBuzz + D3D11 最小文本程序 | 性能预算 | P0 | S |
| PoC-T1 | 文本栈集成：多脚本排版与渲染、性能 | ADR-0005 | P0 | L |
| PoC-L | Layout 解析器原型：CST 往返、错误恢复、增量、fuzz | ADR-0006 | P0 | M |
| PoC-6 | 帧调度：静止 CPU、动画模式、多窗口混合刷新率、实时调整尺寸 | 帧调度设计 | P1 | M |
| PoC-I | 图片解码库：stb_image vs Wuffs 的安全性（fuzz）与性能 | Image 模块 | P1 | S |
| PoC-T2 | COLRv1 彩色 Emoji：FreeType 绘制树自实现 vs DirectWrite | Text | P1 | M |
| PoC-7 | Android：GameActivity + Vulkan 表面生命周期 + GameTextInput；无头 ELF 离屏渲染 | Android 后端 | P1 | M |
| PoC-A | 音频：WASAPI 时钟映射、独占 bit-perfect、设备切换、重采样质量 | Audio（Phase 4） | P2 | M |
| PoC-8 | 音游链路：输入时间戳 → 内容时钟判定误差 | Rhythm | P2 | M |
| PoC-9 | 媒体：Media Foundation 硬解 NV12 零拷贝到 D3D11 + YUV 着色器 | Media（Phase 5） | P2 | M |

Phase 0 的退出条件包含全部 **P0** PoC 完成（见 ROADMAP）。

## 2. 各 PoC 规格

### PoC-1 工具链基线
- **做**：一个 200 行级的 C17 小库（原子、线程、UTF-8 解码）在 MSVC 2022、clang-cl、clang、gcc 下分别以 C17 与 C++17 编译并运行测试；CMake 预设；NDK r30 交叉编译 arm64 `.so`、`.a` 与 ELF 可执行文件，并在真机上运行。
- **成功标准**：确定 MSVC 最低版本（`<stdatomic.h>` 可用性）、`-std=c17` 下需要的封装清单；Android ELF 在真机上运行输出正确。
- **产出**：`docs/poc/results/poc-1.md`、Phase 1 CMake 预设草稿。

### PoC-2 图形后端与着色器工具链
- **场景**：同一 2D 场景（1 万实例化 SDF 圆角矩形 + 2000 字形四边形，图集纹理），窗口 1440p。
- **实现**：D3D11、D3D12、Vulkan 三个**最小**后端（只够画这个场景），Flip 模型 + 等待对象 / Vulkan FIFO 与 MAILBOX。
- **测量**（R1 与至少一台非 NVIDIA 设备）：60/144/240 Hz 下 CPU 帧时间、GPU 时间、呈现间隔分布（PresentMon）、PresentMon 报告的显示延迟；冷启动到首帧；代码行数（复杂度指标）。
- **着色器**：同一 HLSL 源经 FXC→DXBC、DXC→SPIR-V/DXIL、SPIRV-Cross→MSL（只编译不运行）；对比 Slang 输出同样目标的可行性。
- **决策规则**：见架构路线文档 §5 决策门。
- **产出**：ADR-0003 转 Accepted 或修订。

### PoC-3 平台层
- **做**：SDL3（3.4.x，静态链接，关闭未用子系统）与一个最小 Win32 窗口程序对照。
- **测试**：①IME：微软拼音、搜狗拼音、微软日语、微软韩语——组合文本事件序列、候选窗位置跟随光标、提交、取消；②自定义标题栏：拖动、双击最大化、Windows 11 贴靠布局浮出菜单（悬停最大化按钮）；③输入事件时间戳来源与精度（与 `GetMessageTime`/原始输入对比）；④静态体积；⑤每显示器 DPI 切换。
- **产出**：能力差异表、ADR-0004 结论（是否 Phase 1 增加 Win32 后端）。

### PoC-4 嵌入
- **做**：一个 D3D11 宿主（自己画一个三角形并设置非默认状态），在其上叠加最小 Render2D 原型；绘制前后用 `ID3D11DeviceContext` 的 Get* 系列完整读取管线状态并比较。Vulkan 宿主：宿主命令缓冲中插入动态渲染段，验证层零报错。
- **成功标准**：状态比较零差异；宿主画面不受影响；`ASSUME_DIRTY` 模式的开销差异测量。

### PoC-5 体积与内存
- **做**：静态链接的最小程序：窗口 + D3D11 + FreeType + HarfBuzz 渲染一行多语言文本 + 一个矩形。另做"仅窗口 + 设备 + 清屏"的基线程序。
- **测量**：B-SIZE（按依赖归因，链接映射分析）、B-MEM（私有工作集、提交、框架增量）、B-START。
- **产出**：性能预算 §3 的估计值替换为实测值；若超出 R-04 阈值，提出裁剪方案。

### PoC-T1 文本栈
- **做**：FreeType + HarfBuzz + SheenBidi + libunibreak 的最小排版器：段落 → 双向 → 脚本分段 → 回退（DirectWrite 系统回退查询）→ 整形 → 断行 → 重排；渲染到图集并显示。
- **测试**：Text 文档 §9 测试集的子集（每种脚本 3 段）；与系统原生渲染截图并排对比；UAX #14、#29 官方测试数据通过率。
- **测量**：每段排版时间、整形缓存命中、首次字形光栅化尖峰。
- **产出**：ADR-0005 转 Accepted 或修订；HarfBuzz 精简配置对体积与功能的影响。

### PoC-L 布局解析器
- **做**：按 `specs/layout.ebnf` 实现词法、语法、绿/红 CST、错误恢复、格式无损打印、增量重解析。
- **测试**：往返无损性质测试；增量 == 全量性质测试；libFuzzer 1 小时无崩溃无超时；Lua 5.5 对语料的 `load` 兼容性检查。
- **测量**：1 万行解析时间、单字符编辑增量时间。
- **产出**：文法修订建议、ADR-0006 输入。

### PoC-6 帧调度
- **测量**：静止 60 s CPU 与唤醒次数（ETW）；动画模式帧时间；144 Hz + 60 Hz 两窗口同时动画的帧时间分布（单线程）；拖动调整窗口尺寸时的内容跟随。
- **决策**：是否在 Phase 2 引入渲染线程。

### PoC-I 图片解码
- **做**：stb_image 与 Wuffs 分别解码 PNG/JPEG 测试集；各跑 fuzz 1 小时（ASan）。
- **比较**：崩溃/越界数、解码速度、代码体积、API 是否支持尺寸预检与内存上限。

### PoC-T2 彩色 Emoji
- **做**：在 Windows 11 上渲染 Segoe UI Emoji 的 COLRv1 字形：方案 A 遍历 FreeType 绘制树并用 CPU 光栅化；方案 B 调用 DirectWrite 光栅化彩色字形为位图。
- **比较**：正确性（与系统渲染对比）、工作量、跨平台一致性、性能。

### PoC-7 Android
- **做**：GameActivity 应用，Vulkan 交换链随 `INIT_WINDOW/TERM_WINDOW` 创建销毁、前后台切换 50 次、旋转屏幕；GameTextInput 中文输入；无头 ELF 用 Vulkan 离屏渲染一张图并写出 PNG（`adb` 推送运行）。
- **设备**：真机（arm64）；模拟器结果仅作参考。

### PoC-A 音频
- **做**：miniaudio WASAPI 共享/独占；`IAudioClock::GetPosition` 时钟映射拟合（时钟文档 §2）；独占模式 16/24-bit 文件通过硬件回采逐样本比对（如有硬件）；播放中切换/拔出设备。
- **成功标准**：映射拟合误差 P99 < 0.5 ms；设备切换无崩溃；bit-perfect 验证通过或明确记录无法验证的原因。

### PoC-8 音游链路
- **做**：最小下落音符程序：音频播放 + 时钟映射 + 按键时间戳判定 + 240 Hz 渲染；自动演奏模式统计判定误差；可选硬件测量输入到显示延迟。

### PoC-9 媒体
- **做**：Media Foundation Source Reader + D3D11 设备管理器，硬解 H.264 → NV12 纹理 → 双 SRV → YUV→RGB 着色器 → 显示；音频经 PoC-A 路径；同步误差统计。

## 3. 资源需求（需负责人协助）

| 需求 | 用于 |
|---|---|
| 一台非 NVIDIA 的 Windows 设备（Intel 或 AMD 核显） | PoC-2、PoC-5、PoC-6 |
| 一台 Android arm64 真机（可 USB 调试） | PoC-1、PoC-7 |
| （可选）光电传感器或高速摄像机 | PoC-8 延迟测量 |
| （可选）支持 SPDIF/USB 回采的音频接口 | PoC-A bit-perfect 验证 |
| （可选）Mac | Metal 后端（Phase 2） |
