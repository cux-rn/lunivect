# Render2D 文本对比度与 Gamma 校准报告（T2-R2D-03）

> 对应规格：ADR-0005 决策 13、RFC-0008 §八、`src/render2d/shaders/render2d.hlsl`（`KIND_IMAGE_A8` 且 `mode_spread == 1`）。
> 状态：Windows 11（DirectWrite 灰度渲染）已实测；Linux、macOS、Android 未对比。

## 一、目标与方法

FreeType 以线性几何覆盖率输出 A8 灰度位图。不做补偿时，不同颜色空间的渲染目标会出现两类视觉失真：

- 在线性混合目标（`RGBA8_UNORM_SRGB` / `RGBA16_FLOAT`）上，白底深字明显偏细、黑底浅字明显偏粗（膨胀）；
- 在 sRGB 编码混合目标（`RGBA8_UNORM`）上，黑底浅字偏暗、不同极性间笔画视觉字重不一致。

校准实验在 Windows 11 上以系统 DirectWrite 灰度渲染（`D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE`，`DWRITE_MEASURING_MODE_NATURAL`，默认 `IDWriteRenderingParams`）作为参照，使用相同字体与字号（`Segoe UI` 拉丁 + `Microsoft YaHei UI` 汉字，12 / 14 / 16 / 20 DIP），分别在 1.0× 与 2.0× 内容缩放、浅底深字（`#111111` / `#FFFFFF`）与深底浅字（`#F2F2F2` / `#141414`）下，对比 DirectWrite、Render2D `RGBA8_UNORM` 与 Render2D `RGBA8_UNORM_SRGB` 的 sRGB 归一化总墨量（所有非背景像素 `|v - bg| / |fg - bg|` 之和）和并排渲染图。

## 二、未校准基线 vs 校准结果

着色器对文本覆盖率 $\alpha \in (0, 1)$ 施加对比度微调与基于前景色 sRGB 相对亮度 $L = \text{dot}(\text{fg}_{\text{sRGB}}, (0.2126, 0.7152, 0.0722))$ 的幂次曲线：

```hlsl
alpha = saturate(alpha + 0.08 * alpha * (1.0 - alpha));
if (target_info.y > 0.5) {
    // 线性混合目标（_SRGB / RGBA16_FLOAT）
    alpha = pow(alpha, lerp(0.40, 1.52, lum));
} else {
    // sRGB 混合目标（UNORM）
    alpha = pow(alpha, lerp(1.11, 0.74, lum));
}
```

实测 sRGB 归一化总墨量对比（越接近 DirectWrite 0% 偏差，视觉字重越一致）：

| 场景 | DirectWrite 灰度 | 未校准 UNORM | 未校准 `_SRGB` | 校准后 UNORM（偏差） | 校准后 `_SRGB`（偏差） | UNORM vs `_SRGB` |
|---|---:|---:|---:|---:|---:|---:|
| 浅底深字 1.0× | 10447.6 | 10555.7 (+1.2%) | 7774.9 (-25.4%) | 10458.6 (+0.1%) | 10320.4 (-1.2%) | -1.3% |
| 深底浅字 1.0× | 11767.1 | 10554.1 (-10.1%) | 13198.0 (+12.4%) | 11841.1 (+0.6%) | 11885.0 (+1.0%) | +0.4% |
| 浅底深字 2.0× | 42543.0 | 42729.0 (+0.6%) | 36516.4 (-14.0%) | 42550.9 (+0.0%) | 42335.0 (-0.5%) | -0.5% |
| 深底浅字 2.0× | 46250.7 | 42727.8 (-7.5%) | 48808.8 (+5.7%) | 45736.1 (-1.1%) | 45851.0 (-0.9%) | +0.3% |

## 三、并排对比截图

每张图自上而下依次为：DirectWrite 灰度 / Render2D `RGBA8_UNORM` / Render2D `RGBA8_UNORM_SRGB`（蓝色 2 px 分隔线）：

- 1.0× 浅底深字：[cmp_light_1x.png](r2d-text-comparison/cmp_light_1x.png)
- 1.0× 深底浅字：[cmp_dark_1x.png](r2d-text-comparison/cmp_dark_1x.png)
- 2.0× 浅底深字：[cmp_light_2x.png](r2d-text-comparison/cmp_light_2x.png)
- 2.0× 深底浅字：[cmp_dark_2x.png](r2d-text-comparison/cmp_dark_2x.png)

## 四、结论

1. 采用默认参数 `contrast = 0.08`、`g_lin = lerp(0.40, 1.52, lum)`（线性目标）与 `g_srgb = lerp(1.11, 0.74, lum)`（UNORM 目标）后，四个测试组合在 `UNORM` 与 `_SRGB` 两种目标上与 Windows 11 DirectWrite 灰度的总墨量偏差均在 ±1.2% 以内，两种目标之间的字重偏差在 ±1.3% 以内。
2. 普通 A8 图片绘制（`lnv_canvas_draw_image`）使用 `mode_spread == 0`，不经过该曲线，原有行为与 Golden 不受影响。
3. 本参数尚未在 macOS Core Text（2× Retina）或 Linux/Android 上做肉眼比对；Phase 3/4 平台后端接入后再复核是否需要按平台微调。
