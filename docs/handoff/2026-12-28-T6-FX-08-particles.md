# 交接：第 21 批 · 粒子

- 日期：2026-12-28
- 分支：`claude/rv-batch21`（Neon 写的 `neon/T6-FX-08-particles`，加上 Claude 审查后的修改）
- 状态：`implemented (untested on macOS, Android, iOS)`
- 设计：`RFC-0051`

## 1. 做了什么

| 内容 | 在哪里 |
|---|---|
| 粒子本身、画、有“家”的粒子 | `src/render2d/particles.c`、`include/lunivect/render2d_particles.h` |
| 从形状、图片、文字里取点 | `src/render2d/particles_path.c`、`particles_pixels.c`、`particles_text.c` |
| 控件 `ParticleView` | `src/ui/widgets/widget_particle_view.c` |

用法在 `docs/guides/03-ui-and-themes.md` §3.16。

## 2. 审查里改掉的

1. 取点时行数没有上限：很高又很窄的形状要走几千万行，一张很大的空图会一直算下去。现在横竖最多 65,536 格，图片最多 16,777,216 格。
2. 取点原来写了两遍（形状一遍、文字一遍），而且每一行都从头看起还没结束的边。现在是一份，每一行只看碰得到的边。
3. 样子里的数只要是有限数就收，1e30 的 `rate` 转成整数是未定义行为，转得太快会算出 NaN，让整块画布出错。现在绝对值最多 1e6，算出来的都是有限数。
4. 60 赫兹的一帧（16,666,667 纳秒）原来走两小步，现在走一步，省一半时间。
5. `onFinish`：应用自己清掉粒子、飞到一半用户设了减少动画、减少动画时一句话变成另一句，原来都不发，等着它的应用会卡住。
6. 飞着的粒子得到“家”时大小会跳一下，现在和颜色一起变过去。
7. `RECT`、`IMAGE` 到了家还在转，原来却说停住了，画面会停在随便一个角度。

## 3. 留下的

- `from_path` 和 `from_text` 用默认的分配器，不用上下文的：接口里没有上下文。
- 粒子到了家，鼠标的力还推着它时，它会停在两边相等的地方，但 `at_rest` 是假，一直要帧。鼠标离开时应用要把力拿掉。

## 4. 检查

@@CHECKS@@
