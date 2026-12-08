# 任务书 · Phase 2（Render2D、Text、UI 核心、Metal、Gallery v1）

> 版本：v0.1 · 2026-12-04 · 签发：Claude（首席架构师；负责人 2026-12-04 授权决定开发方向）· 执行：Neon（Gemini，主要开发）· 审查：Claude 或 GPT/Codex（AGENTS.md §3）
> 输入：`ROADMAP.md` 的 Phase 2 与其 DoD、`HANDOFF.md` 顶部"Phase 1 交接"、本文列出的各模块设计文档。
> 使用方式与 Phase 1 任务书相同：按编号领取，开始前在 `TASKS.md` 把状态改为 `in progress (Neon)`；完成后附 PR 与验收清单。**验收标准中的每一条都必须可由 CI 或脚本复现**，人工验收项单独标注。

## 0. 方向与取舍

最终目标（DECISIONS.md 2026-12-04）：轻量、高性能、跨平台、低依赖、功能强，吸收现有开源框架的长处，做一个更现代的框架。Phase 2 据此取舍：

1. **先打通一条完整竖切**：Render2D → Text → UI 核心 → 基础控件 → Gallery，在 Windows（D3D11、Vulkan）与 Linux（Vulkan）上可用，再横向扩展。Gallery 是本阶段的验收载体。
2. **依赖只加文本栈四件**（ADR-0005：FreeType、HarfBuzz、SheenBidi、libunibreak）。路径三角化先自己写剪耳法，不引入 libtess2；数据证明不够时再写 ADR。
3. **性能从第一天就测**：Render2D 文档 §11 的目标、稳态帧零堆分配、空闲零唤醒，都在任务的验收里，不留到阶段末。
4. **公共 API 先 RFC 后代码**。RFC 由 Claude 写（Neon 可以起草，Claude 定稿）；Neon 不自行决定公共 API（AGENTS.md §8）。
5. 同一时间活跃开发的模块不超过 3 个（ROADMAP 原则）。Neon 同时进行的任务不超过 2 个。
6. Layout（`.lnvl`）属于 Phase 3。Phase 2 的界面用 C API 构建；PoC-L 可以提前做，不计入本阶段 DoD。

## 1. 通用规则

Phase 1 任务书 §0 的 1–6 条全部适用，另加：

7. 渲染功能带 Golden，在 D3D11（WARP）与 Vulkan（lavapipe）上都通过；Metal 后端落地后加上 Metal。
8. 稳态帧不分配堆内存：用 Core 的计数分配器写测试证明。
9. 解析不可信输入（字体文件、路径数据、元数据 JSON）的代码带 fuzz 目标。
10. 新的公共头文件或对已有公共头文件的修改，PR 描述里引用已 Accepted 的 RFC。

尺寸估计：S ≈ 1–3 天、M ≈ 1–2 周、L ≈ 2–4 周（单人全职估计，仅用于排序）。

## 2. 执行顺序

```
T2-RFC-01 ─> T2-GPU-01 ─> T2-R2D-01 ─┬─> T2-R2D-02
                                      └─> T2-R2D-03 <─ T2-TEXT-01 <─ T2-RFC-02 <─ T2-POC-T1 <─ T2-DEP-01
T2-RFC-04 ─> T2-ANIM-01
T2-RFC-03 ─> T2-META-01 ─> T2-UI-01 ─> T2-UI-02 ─> T2-GAL-01 ─> T2-BENCH-02
T2-RFC-03 ─> T2-PLAT-03 ─────────────────────────┘（APP-02 也依赖它）
                                 └─> T2-APP-02 ─> T2-AI-01
T2-RFC-01 ─> T2-MTL-01（独立，随时并行）
T2-POC-3、T2-AND-02（独立）
```

建议批次（每批内可并行）：

| 批次 | Neon | Claude | 其他 |
|---|---|---|---|
| 1 | T2-GPU-01；T2-DEP-01 → T2-POC-T1 | T2-RFC-01、T2-RFC-04，随后 T2-RFC-03 | 负责人批准文本栈下载 |
| 2 | T2-R2D-01；T2-ANIM-01 | T2-RFC-02（PoC-T1 之后）；审查 | GPT/Codex：T2-MTL-01 或 T2-POC-3 |
| 3 | T2-TEXT-01；T2-META-01 | 审查 | |
| 4 | T2-R2D-02、T2-R2D-03；T2-UI-01 | 审查 | |
| 5 | T2-UI-02；T2-APP-02 | 审查 | T2-POC-T2 → T2-TEXT-02 |
| 6 | T2-GAL-01；T2-AI-01；T2-BENCH-02 | 审查；按基准数据修订预算 | 负责人体验验收 |

---

## 3. RFC（Claude）

| ID | 内容 | 必须决定的事 | 依赖 | 尺寸 |
|---|---|---|---|---|
| T2-RFC-01 | Render2D 公共 API；GPU 的 Phase 2 增补 | Canvas 即时 API 的形状（`lnv_canvas_*`）；显示列表与批处理对外暴露到什么程度；离屏目标；自定义着色器接口（Render2D §9）；DIP 与内容缩放的传入方式。GPU：2D 纹理数组、时间戳查询的公共 API 与 SPI 成员 | — | S |
| T2-RFC-02 | Text 公共 API | `LnvTextEngine`/`LnvFontCollection`/`LnvTextLayout` 的对象类别与所有权；线程（排版能否在工作线程）；字节偏移与字素簇边界规则（Text §5）；系统字体发现放在 Text 内按平台实现（Text 不依赖 Platform） | T2-POC-T1 | S |
| T2-RFC-03 | UI 核心 API；App 增补 | `LnvUi`/`LnvNode`/属性 ID/控件类注册/`LnvUiHostServices`/事件路由/主题的 C API；元数据 JSON Schema 定稿（UI §8）；App 如何承载 `LnvUi` | T2-RFC-01 | M |
| T2-RFC-04 | Animation 公共 API | 缓动、关键帧、属性动画的接口；Animation 不依赖 UI，也不读时钟：帧时间由调用者传入 | — | S |

每个 RFC Accepted 后在 `DECISIONS.md` 记一行。

---

## 4. 任务

### GPU

#### T2-GPU-01 RHI Phase 2 增补（D3D11、Vulkan）
- **范围**：`include/lunivect/gpu.h`、`include/lunivect/backend/gpu.h`、`src/gpu/`（Metal 除外）、`tests/gpu/`
- **交付**：2D 纹理数组（创建、按层上传、采样）；时间戳查询（GPU 时间进入 App 的帧统计）；Vulkan 设备丢失后重建（删掉"未实现登记"中的 `lnv_gpu_device_rebuild_`）
- **验收**：纹理数组每层采样的 Golden（两个后端）；时间戳在 WARP 与 lavapipe 上单调且量级合理；Vulkan 模拟设备丢失后恢复并继续出帧（模拟方法写进测试注释）；`check_repo` 第 9 项随登记表更新通过
- **不在范围**：MSAA、深度模板、计算管线（Phase 3/6）
- **依赖**：T2-RFC-01 · **尺寸**：M
- **分两步做**（DECISIONS 2026-12-04）：
  1. Vulkan 设备重建只改后端内部，不改公共头文件，所以不等 RFC，可以先做；
  2. 纹理数组与时间戳按 RFC-0005 做（T2-RFC-01 的 GPU 部分，2026-12-04 Accepted）。这一步的范围另外包括：
     - `include/lunivect/app.h`、`src/app/`、`tests/app/`：`LnvFrameStats::gpu_time_ns` 与 CSV 列；
     - `tools/shaderc/`：反射出 `Texture2DArray`；
     - `docs/status/feature-matrix.md`。

  两步可以分成两个 PR。

#### T2-MTL-01 Metal 后端
- **范围**：`src/gpu/metal/`、`cmake/`（Apple 部分）、`.github/workflows/`（macOS 任务）、`tests/gpu/`
- **交付**：
  - 先写 ADR-0012：Metal 后端用 Objective-C（`.m` 只出现在 `src/gpu/metal/`，公共头文件仍是 C17），并说明 ARC 的取舍；
  - 设备创建与导入（`MTLDevice`、`CAMetalLayer`）、交换链、缓冲、纹理（含数组）、采样器、着色器（shaderc 生成的 MSL）、管线、渲染通道、上传、回读、调试名。
- **验收**：macOS CI 构建通过；共用渲染测试与 Golden 在 macOS runner 上通过。**先确认 runner 上 Metal 设备可用**；不可用就只做编译检查并登记 KNOWN_ISSUES，不得写成"通过"。完成后关闭 KI-019。
- **注意**：没有 Mac 真机，以 CI 为准。私有仓库的 macOS 分钟数贵：工作流只在 `src/gpu/`、着色器、`tests/gpu/` 或工作流本身变化时运行（同 `shaders-macos.yml`）。
- **依赖**：T2-RFC-01 · **尺寸**：L

### Render2D（设计：`docs/rendering/02-renderer2d.md`）

#### T2-R2D-01 图元、批处理与图集
- **范围**：`include/lunivect/render2d.h`、`src/render2d/`、`tests/render2d/`
- **交付**：§2 的 SDF 图元（矩形、四角独立半径圆角矩形、椭圆、圆环、圆弧、描边、线段与短折线、盒阴影）；渐变（线性、径向、锥形）；图片与九宫格；统一实例格式与 uber-shader；批处理（§7 第 1、2、4 条）；DIP → 物理像素与像素对齐（§3）；剪刀矩形裁剪；帧 Arena 显示列表；R8 与 RGBA8 图集页（纹理数组层）
- **验收**：每种图元 × DPI 1.0/1.25/1.5/2.0 的 Golden（WARP、lavapipe）；批处理测试（固定场景的批次数上限）；稳态帧零堆分配；§11 第一行场景的 CPU 录制 + 批处理时间写入基准报告（记录数值，CI 不卡阈值）
- **依赖**：T2-RFC-01、T2-GPU-01 · **尺寸**：L

#### T2-R2D-02 裁剪、图层、路径与离屏
- **范围**：同 T2-R2D-01；`tests/fuzz/`
- **交付**：1 层 SDF 圆角裁剪（§4）；遮罩层（嵌套圆角、路径裁剪）；`push_layer`/`pop_layer` 透明度组与按尺寸桶复用的纹理池（§6）；矢量路径（按缩放自适应展平 + 剪耳三角化 + 1 物理像素 AA 边缘带）；渲染到任意纹理；自定义片段着色器（§9）
- **验收**：裁剪组合与图层透明度的 Golden；三角化的性质测试（面积守恒、无翻转三角形、自交输入不崩溃）与 `fuzz_path`；离屏结果与上屏结果逐像素一致
- **依赖**：T2-R2D-01 · **尺寸**：L

#### T2-R2D-03 字形绘制
- **范围**：`src/render2d/`、`tests/render2d/`
- **交付**：§5 的字形缓存键、图集页 LRU、批量上传、> 96 物理像素的字形走路径；消费 Text 的定位字形跑段
- **验收**：Text §9 多脚本页面的 Golden（两个后端）；图集淘汰压力测试（页满、反复淘汰后结果不变）
- **依赖**：T2-R2D-01、T2-TEXT-01 · **尺寸**：M

### Text（设计：`docs/text/01-text-system.md`，ADR-0005）

#### T2-DEP-01 文本栈入库（T1-DEP-01 剩余部分）
- **范围**：`third_party/`、`tools/deps/`、`THIRD_PARTY_NOTICES.txt`、`docs/architecture/14-dependencies.md`
- **前置**：**负责人确认下载**（DECISIONS.md 2026-12-03）。
- **交付**：FreeType 2.15.0、HarfBuzz 15.2.0、SheenBidi 3.0.0、libunibreak 8.0.1（或更新的补丁版本）按 `tools/deps` 流程入库：上游未修改、哈希、许可、声明；CMake 目标只在 `LNV_ENABLE_TEXT` 打开时编译
- **验收**：`deps.py verify` 通过；C17/C++17、Windows 四种配置、Linux sanitizer 都能编译；各库链接后的体积写入 HANDOFF
- **依赖**：— · **尺寸**：S

#### T2-POC-T1 文本栈 PoC（即 T0-POC-T1）
- **范围**：`poc/t1-text/`、`docs/poc/results/`
- **交付**：按 `docs/poc/01-poc-plan.md` 的 PoC-T1；结论写入 `docs/poc/results/poc-t1.md`。Claude 据此把 ADR-0005 转 Accepted 或修订，并写 T2-RFC-02。
- **依赖**：T2-DEP-01 · **尺寸**：M

#### T2-TEXT-01 Text 模块核心
- **范围**：`include/lunivect/text.h`、`src/text/`、`tests/text/`、`tests/fuzz/`；`third_party/CMakeLists.txt` 中 `lnv_harfbuzz` 的编译选项
- **交付**：§1 管线 ①–⑧；字体集合与匹配（§3，按语言标签选择汉字字形）；系统字体发现与回退（Windows DirectWrite、Linux fontconfig；平台 API，不是入库依赖）；灰度光栅化与 1/4 px 亚像素定位（§4）；段落排版 API（§5）；缓存（§8）。另外实现 ADR-0005 补充决策中的三项：
  - HarfBuzz 精简配置与 `/O1` 的整形耗时对比（决策 6）；
  - Windows 上泰文等 SA 段落用 DirectWrite 分词（决策 7）；
  - 回退缓存（决策 11）。
- **验收**：§9 测试集中除 IME 与彩色 Emoji 以外的各项：GraphemeBreakTest 全部通过；LineBreakTest 通过率写入报告；汉字统一 Golden；双向光标与选择测试；回退链耗尽时绘制 `.notdef` 并产生缺字报告；`fuzz_font`
- **依赖**：T2-RFC-02 · **尺寸**：L

#### T2-POC-T2 彩色 Emoji（即 PoC-T2）
- **范围**：`poc/t2-emoji/`、`docs/poc/results/`
- **交付**：PoC 计划的 PoC-T2 对比；结论写入 `docs/poc/results/poc-t2.md`；Claude 据此补充 ADR-0005
- **依赖**：T2-TEXT-01 · **尺寸**：M

#### T2-TEXT-02 彩色字形
- **范围**：`src/text/`、`src/render2d/`（彩色图集）、`tests/text/`
- **交付**：CBDT/sbix 位图、COLR v0、COLR v1（按 PoC-T2 选定的方案）→ RGBA 图集
- **验收**：Emoji Golden（ZWJ 序列、肤色修饰、国旗）
- **依赖**：T2-POC-T2、T2-R2D-03 · **尺寸**：M

### Animation

#### T2-ANIM-01 Animation 基础
- **范围**：`include/lunivect/animation.h`、`src/animation/`、`tests/animation/`
- **交付**：缓动函数（CSS 标准集、三次贝塞尔、弹簧）；关键帧轨道（float、向量、颜色；颜色插值见 RFC-0010）；属性动画驱动（帧时间由调用者传入）；完成与取消回调
- **验收**：缓动与双精度参考实现的误差测试；相同时间序列的结果确定；稳态推进零堆分配
- **依赖**：T2-RFC-04 · **尺寸**：S

### UI 核心与控件（设计：`docs/ui/01-ui-object-model.md`）

#### T2-META-01 元数据管线
- **范围**：`metadata/`、`tools/metagen/`、`schemas/`、`tools/checks/generated.json`
- **交付**：`metadata/metadata.schema.json`（UI §8 的格式，按 T2-RFC-03 定稿）；`tools/metagen` 从 `metadata/widgets/*.json` 生成 C 注册表与属性 ID 头文件、`schemas/widgets|properties|events.schema.json`、控件参考文档；`schemas/api.schema.json` 从公共头文件生成（复用 `tools/docs/api_reference.py` 的解析）；生成物入库并由仓库守卫核对
- **验收**：未知类型、未知属性、重复名称被拒；改元数据而不更新生成物时 CI 失败；每条规则有"故意违规"的自测
- **依赖**：T2-RFC-03 · **尺寸**：M

#### T2-UI-01 UI 核心
- **范围**：`include/lunivect/ui.h`、`src/ui/core/`、`tests/ui/`
- **交付**（UI 文档的 Phase 2 子集）：
  - 节点树：`LnvPool` + 热字段结构体数组（§2）；
  - 属性系统：§3 的全部值来源与优先级、`affects` 脏标记、同帧合并；
  - 样式与主题：§4 的令牌、类型/类/状态规则、密度三档、Default Light/Dark 与 High Contrast；
  - 布局：§5 的两遍算法、全部单位、物理像素取整、RTL 镜像；Row/Column/Grid/Stack/Absolute/Dock/ScrollView；
  - 事件：§6 的路由、命中测试、指针捕获、焦点作用域与 Tab 顺序、命令与快捷键、点击/双击/长按/拖动/滚动手势；
  - 数据绑定：§7 的 `LnvModel`/`LnvStore`，单向与双向；
  - 弹出层：同表面覆盖层（原生弹出窗口在 Phase 3）；
  - 自定义控件注册（§12）；语义树的数据结构（平台无障碍桥在 Phase 4）。
- **验收**：每种容器、单位、取整、RTL 的布局测试；事件路由、焦点、捕获测试；属性优先级测试；1 万节点树的测量 + 排列时间写入基准报告；稳态帧零堆分配；树操作的随机性质测试（随机增删移动后不变量成立）
- **依赖**：T2-RFC-03、T2-META-01、T2-R2D-01、T2-TEXT-01、T2-ANIM-01 · **尺寸**：L

#### T2-UI-02 Phase 2 控件
- **范围**：`metadata/widgets/`、`src/ui/widgets/`、`tests/ui/widgets/`
- **交付**：UI §13 的 Phase 2 清单：Window、Panel、Text、Image、Icon、Button、CheckBox、RadioButton、Switch、Slider、ProgressBar、TextField、ScrollView、Row/Column/Grid/Stack/Absolute/Dock、Canvas、Tooltip。TextField 包括输入法组合文本（Text §6）、按字素簇编辑、选择、剪贴板（经 `LnvUiHostServices`）、撤销。
- **验收**：每个控件有元数据、全部状态（悬停/按下/禁用/焦点/错误）的 Golden、键盘操作测试；TextField 的组合事件注入测试
- **依赖**：T2-UI-01、T2-R2D-03 · **尺寸**：L（可按控件拆成多个 PR）

#### T2-APP-02 App 接入 UI
- **范围**：`src/app/`、`include/lunivect/app.h`（按 T2-RFC-03）、`examples/`、`tests/app/`、`tests/configs/`
- **交付**：App 窗口承载 `LnvUi`；`LnvUiHostServices`（剪贴板、光标、输入法位置、打开 URL）由 Platform 实现；Platform 事件 → UI；动画与脏标记驱动按需重绘；`examples/hello-ui`；"嵌入 UI"示例（不链接 Platform/App）。接口按 RFC-0011 §十五.1，包括三个窗口命令和自定义标题栏回调的接法
- **验收**：`conformance.app` 新增 UI 用例（点击、键盘、DPI 变化后布局、空闲零帧）；`tests/configs/` 的"嵌入 UI"组合（04-modules §3）构建并运行
- **依赖**：T2-UI-01、T2-PLAT-03 · **尺寸**：M

### Gallery、AI 文档与基准

#### T2-GAL-01 Gallery v1
- **范围**：`apps/gallery/`、`tests/apps/`
- **交付**：每个 Phase 2 控件一页（全部状态可见）；Text §9 多脚本页；DPI 页；主题与密度切换；多窗口
- **验收**：`docs/validation/01-reference-apps.md` §1 中适用于 Phase 2 的指标；每页离屏截图 Golden；打开 10 个窗口再任意关闭、无泄漏的测试
- **依赖**：T2-UI-02、T2-APP-02 · **尺寸**：M

#### T2-AI-01 `SKILL.md` 与 `llms.txt` v0
- **范围**：`tools/metagen/`、根目录 `SKILL.md`、`llms.txt`、`llms-full.txt`
- **交付**：按 AI 文档 §3 的结构；参考部分全部由元数据与 `api.schema.json` 生成，规则部分人工写；只描述已经存在的 API
- **验收**：生成物一致性检查；`SKILL.md` 中的每个代码示例在 CI 中编译
- **依赖**：T2-META-01、T2-APP-02 · **尺寸**：S

#### T2-BENCH-02 基准扩展与启动时间分解
- **范围**：`tools/bench/`、`benchmarks/`、`schemas/benchmark-report.schema.json`
- **交付**：B-R2D-UI（Gallery 脚本化滚动/悬停）；GPU 时间（时间戳查询）；显存（DXGI `QueryVideoMemoryInfo`）；启动时间分解（进程开始 → main → 设备 → 窗口 → 首帧，程序内打点，KI-030）；Linux 基线程序与环境采集
- **验收**：报告符合 Schema；有了分解数据后，Claude 决定热启动预算是否修订（写入 `01-budget.md` 并在 DECISIONS 记录理由）
- **依赖**：T2-GPU-01、T2-GAL-01 · **尺寸**：M

### 平台与 Android

#### T2-PLAT-03 Platform 增补（2026-12-08 随 RFC-0011 新增）
- **范围**：`include/lunivect/core/event.h`、`include/lunivect/platform.h`、`include/lunivect/backend/platform.h`、`src/platform/`、`tests/conformance/platform/`、`tests/platform/`
- **交付**（RFC-0011 §十二、§十五.2、§十五.3）：`LnvSystemCursor` 移到 Core（值不变）、新增 `LnvWindowHit`；`lnv_platform_open_url`（SDL3 用 `SDL_OpenURL`，只放行 http/https/mailto，见 RFC-0011 的修订）；窗口的最小化、最大化、还原与查询；`LNV_PLATFORM_WINDOW_CUSTOM_CHROME` 与 `lnv_platform_window_set_hit_test`：Windows 按 ADR-0004 决策 6 给 SDL 的 HWND 加子类（`WM_NCCALCSIZE`、`WM_NCHITTEST` 返回 `HTMINBUTTON`/`HTMAXBUTTON`/`HTCLOSE`，缩放边宽 `max(SM_CXFRAME + SM_CXPADDEDBORDER, 8 DIP)`，去边框后按期望客户区重设尺寸）；Linux、macOS 用 `SDL_SetWindowHitTest`（按钮区按 CLIENT）；host 后端返回 `UNSUPPORTED`
- **验收**：注入 `WM_NCHITTEST` 核对返回值；最大化后不越出工作区；`open_url` 的参数校验（非法协议、超长、非 UTF-8）；贴靠布局的真机验收由负责人在正式版 Windows 11 上做（人工项，ADR-0004 决策 8）
- **依赖**：RFC-0011 · **尺寸**：M


#### T2-POC-3 平台 PoC 剩余部分
- **范围**：`poc/3-platform/`、`docs/poc/results/`
- **交付**：SDL3 后端在真实输入法（微软拼音、微软日语、微软韩语）下的组合事件与候选窗定位；自定义标题栏与 Windows 11 贴靠布局；输入时间戳精度。结论写入 `docs/poc/results/poc-3.md`；Claude 据此决定 ADR-0004（是否增加 Win32 原生后端）。
- **人工项**：输入法需要在真实输入法下操作：执行者写清单与脚本，在本机执行并记录。
- **依赖**：— · **尺寸**：M

#### T2-AND-02 Android 窗口 PoC（PoC-7 剩余部分）
- **范围**：`poc/7-android/`、`docs/poc/results/`
- **前置**：GameActivity 的下载需要负责人确认。已批准（2026-12-05）：用 `androidx.games:games-activity:4.4.2`，通过 Gradle 依赖校验锁定 sha256；预编译库还是从源码编译由本 PoC 定（DECISIONS.md 2026-12-05）。
- **交付**：GameActivity + Vulkan 交换链随 `INIT_WINDOW/TERM_WINDOW` 创建销毁；前后台切换 50 次；旋转屏幕；GameTextInput 中文输入。结论写入 `docs/poc/results/poc-7.md`。
- **设备**：小米 14 Pro 真机（`tools/android/adb_run.py`）；模拟器结果仅作参考。
- **依赖**：— · **尺寸**：M

---

## 5. 需要负责人的事

1. 下载：文本栈四件（T2-DEP-01，已批准 2026-12-04）；GameActivity（T2-AND-02，已批准 2026-12-05，见 DECISIONS.md）。
2. 设备：R2 级（Intel Iris Xe 或 AMD 780M）Windows 设备，用于性能预算的主要考核（`01-budget.md`，RK-04）；Mac 可选（Metal 以 CI 为准）。
3. 体验验收：Gallery（Phase 2 DoD）。Phase 1 中 hello-quad 的体验验收并入这一项（DECISIONS.md 2026-12-04）。
4. 可选：管理员权限下的 PresentMon/ETW 测量（KI-029）。

其余技术决定由 Claude 作出并记录（DECISIONS.md 2026-12-04）。

## 6. Phase 2 完成定义（DoD）

- [ ] 上述任务全部验收通过；CI（Windows、Linux、macOS 的 Metal、Android 构建）全绿。
- [ ] Render2D Golden 覆盖 Render2D 文档 §12；Text 文档 §9 测试集通过；Phase 2 控件全部完成并各有 Gallery 页面。
- [ ] D3D11、Vulkan、Metal 三个后端的 Golden 一致。
- [ ] 元数据 → Schema、文档、注册表的生成管线在 CI 中运行；`SKILL.md`、`llms.txt` v0 由元数据生成。
- [ ] 性能：Gallery 在 R2 设备上达到 B-R2D-UI、B-START、B-MEM、B-IDLE 预算；没有 R2 设备或有偏差时，由 Claude 写明例外与原因。
- [ ] ASan/UBSan/TSan 零报告；新 fuzz 目标（字体、路径、元数据）冒烟通过。
- [ ] `feature-matrix.md`、`HANDOFF.md`、`KNOWN_ISSUES.md` 与代码一致。
- [ ] 负责人体验验收 Gallery。

## 7. Phase 2 明确不做

Layout 语言与 `layoutc`（Phase 3；PoC-L 可提前）、Studio、Phase 3 控件（ListView、TreeView、Menu、Dialog 等）、原生弹出窗口、子像素文本、脏区重绘、模糊与背景模糊效果、D3D12、Audio、平台无障碍桥（Phase 4）。
