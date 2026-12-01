# Multimedia 04 · Game2D 与音游时间设计

> 状态：Phase 0 草案 · 2026-12-01 · 实现阶段：Phase 4

## 1. Game2D 范围

| 组件 | 内容 | 依赖 |
|---|---|---|
| 游戏循环 | 固定步长模拟 + 插值渲染（时钟文档 §6）；`CONTINUOUS` 帧调度 | App 或宿主 |
| 输入状态 | 键盘/鼠标/手柄/触摸的"当前状态 + 本帧按下/释放边沿"，**每个边沿保留操作系统时间戳**；动作映射（Action → 多个物理输入） | Core 事件 |
| Sprite / 图集 | 纹理区域、九宫格、翻转、颜色调制、帧动画 | Render2D |
| Scene / Camera2D | 层（视差系数）、相机（位置、缩放、旋转、跟随、震动、视口），世界↔屏幕坐标转换 | — |
| TileMap | 多层、静态实例缓冲（只在修改时重建）、视锥剔除；Tiled（`.tmj` JSON）导入作为工具/扩展 | — |
| 粒子 | CPU 模拟（Phase 4），发射器参数可在 `.lnvl` 中声明；GPU 粒子在 3D 阶段评估 | Render2D |
| 碰撞 | AABB、圆、凸多边形（SAT）；宽相位：均匀网格；查询：点、射线、形状重叠 | — |
| 物理（可选扩展） | 接入第三方 2D 物理库（候选 Box2D v3，MIT——实现前核验） | Extension |
| 资源管理 | 异步加载、引用计数、按场景分组卸载；资源包（`.lnvpak`，带上限检查） | Core/Image |
| 音频 | 音效池、空间化（2D 声像）、音乐流 | Audio（可选） |
| HUD / 菜单 | 直接使用 UI + Layout（同一渲染器） | UI |

Game2D 不拥有任何 GPU 管线：全部经 Render2D 提交。

## 2. 音游的时间设计（强制规则）

**禁止**用"每帧固定移动 N 像素"实现音符下落。以下三件事必须解耦：

| 量 | 由什么决定 |
|---|---|
| 歌曲时间 | 音频内容时钟 C（时钟文档 §3），而不是帧数或系统时间累加 |
| 音符位置 | `y = judge_line_y − (note_time − song_time(t_present) − visual_offset) × scroll_speed` |
| 判定 | `delta = (song_time(input_timestamp) − input_offset) − note_time` |

其中：

- `t_present`：本帧预测呈现时刻（帧调度文档 §4）。
- `song_time(t)`：通过音频时钟映射把 H 时刻转换为歌曲时间。
- `input_timestamp`：输入事件的**操作系统时间戳**（平台层保留），而不是事件被处理时的时刻——否则判定精度受帧率影响。
- `visual_offset`、`input_offset`：用户校准值（§4）。

因此：刷新率 60/144/240 Hz 下，同一时刻音符位置一致；掉帧不改变判定；帧率只影响画面平滑度。

## 3. 判定窗口与谱面

- 谱面时间以毫秒或"拍 + BPM 变化表"存储，加载时统一换算为内容时钟纳秒。
- 判定窗口（示例，最终由 Rhythm 项目设计确定）：Perfect ±20 ms、Great ±45 ms、Good ±80 ms、Miss > 120 ms。窗口宽度必须明显大于系统时间误差（目标：输入时间戳到内容时钟映射误差 P99 < 2 ms）。
- 长按音符：按下与释放分别判定；释放判定宽容度单独配置。

## 4. 延迟校准

| 校准 | 方法 |
|---|---|
| 音频输出延迟 | 设备报告值 + 用户"听节拍敲击"校准（统计 30 次敲击中位数） |
| 视觉延迟 | "看闪烁敲击"校准，得到 `visual_offset` |
| 输入延迟 | 由上两者推出；高级用户可用外部设备（光电传感器 + 麦克风）测量 |

校准值按"音频设备 + 显示器"组合保存（换耳机或显示器后提示重新校准）。

## 5. 4K 下落式音游（Lunivect Rhythm）验证要求

| 指标 | 目标（初步，PoC-8/Phase 4 验证） |
|---|---|
| 帧时间 | 240 Hz 下 P99 ≤ 4.17 ms，1% Low ≥ 228 FPS |
| 掉帧率 | 5 分钟高密度谱面 < 0.1% |
| 输入事件 → 判定的时间误差 | 与外部测量对比 P99 < 2 ms（扣除校准值） |
| 音频欠载 | 0 |
| 音符位置一致性 | 60/144/240 Hz 录屏对比，同一歌曲时间的音符位置误差 < 1 px |
| 输入到显示延迟 | 测量并报告（Present-to-photon 依赖显示器，只报告不考核） |

Lunivect Rhythm 的玩法、视觉、音效、谱面必须原创，不复刻任何现有音游（包括 osu!mania）的界面与资源。osu! 谱面导入功能只在 Opus 播放器中作为"导入用户本机文件"提供（需求审查 R-19）。

## 6. API 草案（节选）

```c
LnvResult lnv_game_create(LnvContext *ctx, const LnvGameDesc *d, LnvGame **out); /* d: fixed_dt_ns, max_steps */
void      lnv_game_frame(LnvGame *g, int64_t t_present_ns);   /* 推进模拟到 t_present，返回插值 alpha */
bool      lnv_input_pressed(const LnvInputState *s, LnvAction a, int64_t *out_timestamp_ns); /* 本帧按下边沿 + 时间戳 */
LnvResult lnv_sprite_batch_draw(LnvRender2DFrame *f, const LnvSprite *sprites, uint32_t count);
```
