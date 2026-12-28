# RFC-0051：粒子

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-08`（粒子部分）
- 模块：`Lunivect::Render2D`（粒子本身）、`Lunivect::UI`（放粒子的控件）
- 取代：`RFC-0029` §6.2 的草稿

## 1. 做什么

| 例子 | 用什么写 |
|---|---|
| 完成任务时撒彩纸，点赞时迸出几颗星 | `ParticleView` 盖在上面，`lnv_particle_view_burst` |
| 背景里飘雪、下雨、浮尘 | `ParticleView` 放在底下，`rate` 不是 0 |
| 标题的字由许多小点拼成，点散开，又聚成另一句 | `lnv_particle_homes_from_text` 加 `lnv_particles_set_homes` |
| 鼠标靠近时小点躲开 | `lnv_particles_set_forces` |
| 自己写的控件、`Canvas` 里 | 直接用 `LnvParticles`，不用 `ParticleView` |

不做：粒子互相碰撞、撞到控件和边界；拿控件当粒子；序列帧图集；自己写着色器；在布局文件里写粒子的样子（在代码里设）。`Game2D` 的发射器跟着镜头和世界坐标走，不动；游戏用它，界面用这个。

## 2. `LnvParticles`

新头文件 `include/lunivect/render2d_particles.h`，新文件 `src/render2d/particles.c`。没有人调用时不链接。一个 `LnvParticles` 是一种粒子的一池；要两种就建两个。

```c
typedef struct LnvParticles LnvParticles;            /* opaque */

#define LNV_PARTICLES_MAX 16384u
#define LNV_PARTICLE_MAX_COLORS 8u
#define LNV_PARTICLE_MAX_FORCES 8u

typedef uint32_t LnvParticleLook;
#define LNV_PARTICLE_DISC   0u
#define LNV_PARTICLE_SOFT   1u   /* a disc without an edge: glow, dust */
#define LNV_PARTICLE_RECT   2u
#define LNV_PARTICLE_STREAK 3u   /* a line along the way it has come in the last `streak` seconds */
#define LNV_PARTICLE_IMAGE  4u

typedef struct LnvParticleStyle {
    uint32_t size;                 /* = sizeof(LnvParticleStyle) */
    /* Birth */
    float rate;                    /* per second; 0: only lnv_particles_burst */
    LnvRect area;                  /* where; a point if it has no size, a line if it has only one side */
    bool ellipse;                  /* the ellipse in `area` instead */
    bool edge;                     /* only on its edge */
    float life_min, life_max;      /* seconds, > 0 */
    float speed_min, speed_max;    /* DIP per second */
    float angle, spread;           /* radians. 0: to the right, PI / 2: down. `spread`: the whole fan, 2 PI: everywhere */
    /* Way */
    LnvVec2 gravity;               /* DIP per second^2; also wind */
    float drag;                    /* what is lost of the speed in one second, 0..1 */
    float turbulence;              /* DIP per second^2; 0: none */
    float turbulence_size;         /* DIP, how large the swirls are, > 0 */
    float home_time;               /* seconds until it is about home again (lnv_particles_set_homes); 0: nothing pulls it */
    float spin_min, spin_max;      /* radians per second */
    float tumble_min, tumble_max;  /* radians per second: paper that turns over, its width becomes 0 and grows again */
    bool along;                    /* turned the way it flies; `spin` does not count then */
    /* Look */
    LnvParticleLook look;
    LnvRender2DImage image;        /* of LNV_PARTICLE_IMAGE, borrowed; tinted with the colour */
    LnvCanvasBlend blend;
    float size_min, size_max;      /* DIP, the width when it is born */
    float size_end;                /* what it is multiplied with at the end of its life */
    float aspect;                  /* height / width */
    float streak;                  /* seconds */
    float fade_in, fade_out;       /* shares of its life, 0..1 */
    LnvColor8 colors[LNV_PARTICLE_MAX_COLORS];
    uint32_t color_count;          /* 1..8 */
    bool colors_over_life;         /* goes through them while it lives; false: it is born with one of them */
} LnvParticleStyle;

LNV_INLINE LnvParticleStyle lnv_particle_style_default(void);    /* white discs of 4 DIP, 1 second, in all directions */
LNV_INLINE LnvParticleStyle lnv_particle_style_confetti(void);
LNV_INLINE LnvParticleStyle lnv_particle_style_snow(void);
LNV_INLINE LnvParticleStyle lnv_particle_style_sparks(void);
LNV_INLINE LnvParticleStyle lnv_particle_style_dust(void);

LNV_API LnvResult lnv_particles_create(LnvContext *ctx, uint32_t capacity, uint64_t seed, const LnvParticleStyle *style, LnvParticles **out);
LNV_API void      lnv_particles_destroy(LnvParticles *p);
LNV_API LnvResult lnv_particles_set_style(LnvParticles *p, const LnvParticleStyle *style);   /* those that live keep what they were born with */
LNV_API const LnvParticleStyle *lnv_particles_style(const LnvParticles *p);
LNV_API void      lnv_particles_set_emitting(LnvParticles *p, bool emitting);                /* `rate`; true at the beginning */
LNV_API uint32_t  lnv_particles_burst(LnvParticles *p, LnvVec2 at, uint32_t count);          /* `area` moved by `at`; how many there was room for */
LNV_API void      lnv_particles_kick(LnvParticles *p, LnvVec2 from, float speed);            /* pushes all of them away from `from` */
LNV_API void      lnv_particles_clear(LnvParticles *p);                                      /* also the homes */
LNV_API LnvResult lnv_particles_set_forces(LnvParticles *p, const LnvParticleForce *forces, uint32_t count);
LNV_API LnvResult lnv_particles_set_homes(LnvParticles *p, const LnvParticleHome *homes, uint32_t count);
LNV_API void      lnv_particles_advance(LnvParticles *p, int64_t dt_ns);
LNV_API void      lnv_particles_draw(const LnvParticles *p, LnvCanvas *canvas, LnvVec2 origin);
LNV_API uint32_t  lnv_particles_count(const LnvParticles *p);
LNV_API bool      lnv_particles_at_rest(const LnvParticles *p);

typedef struct LnvParticleForce {
    LnvVec2 at;
    float radius;                  /* DIP, > 0: nothing beyond it */
    float push;                    /* DIP per second^2 in the middle, falls to 0 at `radius`. > 0: away, < 0: towards it */
    float swirl;                   /* the same, sideways */
} LnvParticleForce;

typedef struct LnvParticleHome {
    LnvVec2 at;
    LnvColor8 color;               /* instead of the colours of the style */
} LnvParticleHome;
```

规则：

1. **内存**只在 `create` 和 `set_homes` 时要。其余的函数不分配，也不会失败。`capacity` 是 1 到 `LNV_PARTICLES_MAX`，满了就不再出生。
2. **参数**：不是有限数、超出上面写的范围、`min` 比 `max` 大、绝对值超过 1e6（样子、家、力、`burst` 的位置都一样），返回 `LNV_ERR_INVALID_ARGUMENT`，什么都不变。这样算出来的都是有限数，画的时候不会因为一个粒子让整块画布出错。`blend` 只能是 `LNV_CANVAS_BLEND_NORMAL` 到 `MULTIPLY` 四种：别的要一层图层。
3. **`advance`**：拆成相等的小步，每步不超过 1/60 秒（多出千分之一以内的算一步，60 赫兹的一帧就是一步）。小于等于 0 的什么都不做，超过 60 秒的按 60 秒算（可以用它让雪一开始就飘满）。每一小步里出生的，出生时刻散在这一步里，不挤成一团。
4. **速度的算法**：先加所有的加速度，再乘阻力，再用新速度移动。有弹簧拉着回家时（`home_time` 不是 0）不算 `drag`：弹簧自己有阻力，多乘一遍就到不了家。有家、没有东西拉、也没有加速度时，慢到每秒 0.01 DIP 就停下，不然只靠阻力永远不会正好是 0。位置、速度变成不是有限数，或者离原点横竖超过 1e6 DIP 的，当场消失。
5. **随机数**自己写（`src/core` 里已有的就用已有的），同一个 `seed` 和同一串调用，在同一个平台上结果逐位相同。`seed` 是 0 时用一个固定的数。
6. **`turbulence`** 是一个没有源的旋涡场（几个正弦的旋度），随时间慢慢变，只由位置、时间和 `seed` 决定。
7. **画的次序就是出生的次序**，后出生的在上面。前面的消失时，后面的次序不变：不能用“最后一个填到空位”。
8. **`draw`**：不改 `p`。`origin` 加在所有位置上。大小或不透明度是 0 的不画。看不见的（在画布的裁剪外面）不记录。`DISC` 用圆角矩形，`SOFT` 用圆角矩形的阴影，`STREAK` 用圆头的线，`RECT` 用矩形：都是已有的画法，不加着色器。同一种粒子要合成一批画。
9. **颜色**：`colors_over_life` 按 sRGB 逐通道插值，和默认的渐变一样。`fade_in`、`fade_out` 乘在不透明度上，两段重叠时取小的。
10. **`at_rest`**：再 `advance` 也不会有变化：没有活着的，而且不出生（`rate` 是 0，或者 `set_emitting(false)`）；有“家”的，都到了家、停住了，没有力在推，也不在转（`RECT`、`IMAGE` 的 `spin`、`tumble`）。

### 有“家”的粒子

`set_homes` 之后，这一池变成固定的一群：不出生，不老死，`rate`、`life`、`burst`（返回 0）、`fade`、`size_end`、`colors` 不起作用，颜色用各自的。每个都被拉向自己的家：临界阻尼的弹簧，`home_time` 秒后剩下不到原来距离的百分之二。`home_time` 是 0 时没有东西拉它，随它飞；以后用 `set_style` 改成不是 0，就都回来。

- 池子里原来没有东西时，它们直接在家里出现。
- 原来有的话（这就是“一句话变成另一句”）：第 `k` 个去第 `k mod count` 个家；新的家更多时，多出来的从第 `k mod 原来的个数` 个现在的位置出发。所以个数是两者中大的，没有突然出现和消失的。颜色和大小在 `home_time` 里变过去。
- `count` 是 0：不要家了，全部清掉。超过 `capacity`：`LNV_ERR_LIMIT_EXCEEDED`。数组是复制的。

三个函数从别的东西里取点。点排成方格，每格 `spacing` DIP，格子中心在形状里面的算一个。放不下 `max` 个时自己放宽间距，直到放得下，所以不会因为多而失败。放宽以后漏掉了细的形状（得到的不到 `max` 的四分之一）时，退回放宽前的间距，隔几个取一个：按 `spacing` 取得到点的，至少给一个。`out` 由调用者给。

```c
LNV_API LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                               LnvParticleHome *out, uint32_t max, uint32_t *out_count);
/* Pixels whose alpha is at least 128, with their colours; the picture is laid over `dst`. RGBA8, not premultiplied. */
LNV_API LnvResult lnv_particle_homes_from_pixels(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride, LnvRect dst,
                                                 float spacing, LnvParticleHome *out, uint32_t max, uint32_t *out_count);
/* In render2d_text.h, src/render2d/particles_text.c. The letters with the colours of the layout; emoji are left out. */
LNV_API LnvResult lnv_particle_homes_from_text(LnvTextEngine *engine, const LnvTextLayout *layout, LnvVec2 origin, float spacing,
                                               LnvParticleHome *out, uint32_t max, uint32_t *out_count);
```

路径用扫描线算，一条线一条线地求交点，不对每个点把整条路径走一遍。曲线先拉直（误差 0.1 DIP）。路径里的数不是有限数：`LNV_ERR_INVALID_ARGUMENT`；超过一千万，或者曲线多得拉不直：`LNV_ERR_LIMIT_EXCEEDED`。`spacing` 小于 0.25 按 0.25 算；横竖超过 65,536 格，或者图片上超过 16,777,216 格时也放宽，所以再高再空的形状都很快算完。所有边一共和超过四百万行相交时也放宽间距，再密、再高的形状都在一秒以内算完。没有 `Render2D` 的界面里（只有测试这样用），应用直接改粒子不会叫醒控件，藏起来的父级里也照样走时间。

## 3. `ParticleView`

控件编号 54，基类 `Node`，没有孩子，`hitTest` 默认 `false`（盖在上面也不挡点击），读屏不报（装饰）。属性用已有的 `playing`（默认 `true`）、`playbackSpeed`。事件用已有的 `onFinish`。和 `AnimatedImage` 一样单独注册：`lnv_ui_register_widget_particle_view`，不用不链接。

```c
/* The view shows `p` and lets time pass for it. `take`: the view destroys it when it goes or gets another one; if this fails it is
 * still the caller's. Otherwise it has to live until then. NULL: none. */
LNV_API LnvResult lnv_particle_view_set(LnvUi *ui, LnvNode node, LnvParticles *p, bool take);
LNV_API LnvParticles *lnv_particle_view_particles(const LnvUi *ui, LnvNode node);
/* lnv_particles_burst at `at` in the view, and shows it. */
LNV_API LnvResult lnv_particle_view_burst(LnvUi *ui, LnvNode node, LnvVec2 at, uint32_t count);
```

1. 粒子的 (0, 0) 是控件的左上角。飞出控件的照样画（要裁剪就写 `clip`）。
2. 时间从第一次画出来算。看不见（`visibility`、滚出去、窗口不画）时停着，再看见时接着走，一次最多走 100 毫秒。
3. 控件销毁后还在淡出时（`exitMotion`），自己的粒子跟着淡出；应用的粒子、用应用的图片画的，不再画：销毁控件以后可以马上销毁它们。
4. `at_rest` 时不要求下一帧，不耗电。应用直接改了 `LnvParticles`（`burst`、`set_forces`、`set_homes`……）以后要叫 `lnv_node_invalidate_render`，它就醒来。
5. 从有东西在动变成 `at_rest` 时发一次 `onFinish`。处理函数里可以销毁这个控件、换粒子。
6. 减少动画时：不走时间。有“家”的直接在家里，原来不在的话发一次 `onFinish`；别的不画，`burst` 之后（或者飞到一半才设了减少动画）的下一次更新发 `onFinish`，等着它的应用不会卡住。一直在出生的（雪）不发。
7. 应用在自己写的控件里要同样的效果：`lnv_particles_advance` 在 `timer` 里做，`lnv_particles_draw` 在 `draw` 里做，指南里写一个完整的例子。

## 4. 体积和速度

| 量什么 | 目标 |
|---|---|
| 不用粒子的程序 | 不变 |
| `LnvParticles`，不取点 | 8 KB 以内 |
| 取点的三个函数 | 各 3 KB 以内（字的那个不算文字引擎） |
| `ParticleView` | 3 KB 以内 |
| 4,096 个，走一帧，开 `turbulence` | 0.3 毫秒以内（Release） |
| 4,096 个 `DISC`，记录和提交 | 1 毫秒以内，绘制调用不超过 4 次 |

超出一半以上先停下来问。

做完以后量的（MSVC x64，Release，目标文件里的代码）：`particles.c` 13.7 KB，全都用到时链接后约 11 KB；从形状取点 5.0 KB，从图片 3.1 KB，从文字再加 2.0 KB；`ParticleView` 3.1 KB。`LnvParticles` 比目标大三分之一多，接受：每个函数都不大（画 2.7 KB，走一步 1.2 KB，别的都在 1 KB 以内），没有可以去掉的一块，而且不用的程序一个字节也不多。

## 5. 测试

- 没有随机的一个粒子：走 1 秒、不同的帧率，和手算的抛物线、阻力对照。
- 出生：10,000 个的平均数和范围对得上 `area`（矩形、椭圆、边）、`speed`、`angle` 和 `spread`；椭圆里是均匀的，不是中间密。
- 次序：随机地出生、消失 1,000 步，画的次序一直是出生的次序（和一个慢的写法对照）。
- 家：散开，`home_time` 以后都在百分之二以内；一句话变成另一句，多的、少的、一样多的；`at_rest` 最后成立，而且成立以后再走 1 秒，画面逐位不变。
- 取点：矩形、带洞的环（两种规则）、文字，和逐点判断的慢写法对照；放不下时间距变大，个数不超过 `max`；随机路径。
- 坏参数、极大的数、`capacity` 是 1、分配失败。
- `ParticleView`：不挡点击；停下以后 `lnv_ui_needs_frame` 是假；藏起来 10 秒再出现，只走了一步；`onFinish` 只发一次，处理函数里销毁自己、换粒子、再 `burst`；`take` 的两种；销毁界面；减少动画。
- 逐像素：`SOFT`、`STREAK`、`RECT` 翻面、`IMAGE` 各一个；四个现成的样子加一句由点拼成的字，一张参考图（`ui_particles_dark_100`）。
- 路径取点的模糊测试 `particle_homes`。
