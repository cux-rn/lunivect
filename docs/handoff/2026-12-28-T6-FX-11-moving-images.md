# 交接：第 19 批 · 会动的图片、WebP、从图片取颜色

- 日期：2026-12-28
- 分支：`claude/rv-batch19`（Neon 写的 `neon/T6-FX-11-moving-images`，加上 Claude 审查后的修改）
- 状态：`implemented (untested on macOS, Android, iOS)`
- 设计：`RFC-0049`

## 1. 做了什么

| 任务 | 内容 |
|---|---|
| `T6-PAR-06` | GIF 和 WebP 的解码器，各自用到才链接；`LnvImageAnimation` 把 GIF、APNG、WebP 一帧一帧合成好给出来 |
| `T6-FX-11` | 控件 `AnimatedImage` 和桥 `lunivect/image_ui.h`；`lnv_image_main_colors`、`lnv_image_accent_color` |

用法在 `docs/guides/03-ui-and-themes.md` §3.14。没有新增依赖：解码用的是已经在 `third_party` 里的 Wuffs，动的 WebP 的外层自己读。

## 2. 审查里改掉的

**解码**
1. 坏的带透明的 WebP 会把以前释放掉的内存当成像素给出来（模糊测试查出来的）。解码前先清零。
2. GIF 的大小、透明和循环次数原来有三处各读一遍，读法不一样，和 Wuffs 也不一样。现在走一遍全读出来，按 Wuffs 的读法。
3. 会动的 WebP 和 APNG 可能出现透明，`has_alpha` 原来说没有。

**取颜色**：聚类重写。原来中间用双精度累加，结果会跟着编译器走；很大的图步长会溢出；灰色正好在两格的边上，一张灰图会出来两种灰。现在中间全是整数。

**控件**：重写。
1. 原来自己存一份整张图，1080p 的动图多占 8 MB，每帧多复制一次。现在用来源留着的那一份。
2. 原来自己算一遍看不看得见，只会算没有转过、没有缩放过的盒子。现在由画的时候约下一帧，没有画就没有下一帧；为此 `Render2D` 有了一个内部函数 `lnv_r2d_canvas_shows_`。
3. 一帧的时间原来从交给控件时算起，界面闲着的时候交过去，第一次更新就连跳四帧。
4. `lnv_animated_image_set` 失败时原来会销毁动画，照常规写法的调用者会再销毁一次。现在失败了还是调用者的。
5. 坏在中间的图原来停住不动，也不发 `onFinish`。现在当作这一遍到头了。

## 3. 留下的

- `lnv_image_main_colors` 用约 80 KB 栈，头文件里写了。
- 体积比设计里估的大，实际的数在 `RFC-0049` §6。
- 没有在真手机上试过。

## 4. 检查

三批合在一起、按审查改完以后跑了一遍整套，全部通过：

| 环境 | 跑了什么 |
|---|---|
| Windows Release | 界面 1,654 项、绘制 133 项和参考图 123 张（D3D11、D3D12、软件 Vulkan 各一遍）、核心、文字、动画、布局、快照、Gallery、图片 |
| Windows ASan | 同上，绘制和参考图只跑 D3D11 |
| Linux GCC Release、Clang ASan+UBSan | 界面 1,541 项（只跑派生类的 327 项）、绘制和参考图（软件 Vulkan、GLES3）、核心、文字、布局、图片 |
| 仓库检查 | `check_repo.py`、`check_abi.py`、文档示例、用例登记、不用不链接 |
| 模糊测试（ASan） | GIF 94 万个输入、PNG 29 万、APNG 68 万、WebP 1.1 万 |

**模糊测试在整套里又查出一处越界读**（第 9 处）：GIF 正好断在一帧的描述里时，`lnv_image_gif_info_` 多读一个字节。已经改掉；新用例 `image_anim.every_length` 把八个文件在每一个长度上都截断一遍，每一段放在大小正好的内存里。

没有测：Android、iOS。macOS 上的结果写在汇总里；Metal 的参考图还没有，下一个 PR 补。
