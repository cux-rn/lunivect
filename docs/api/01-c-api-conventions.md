# API 01 · C API 规范与示例

> 状态：Phase 0 草案 · 2026-12-01
> 目标：简洁、一致、可预测；没有宏魔法；每个函数的错误、所有权、线程语义都写在声明旁。

## 1. 命名

| 元素 | 规则 | 例 |
|---|---|---|
| 函数 | `lnv_<模块或对象>_<动词>[_<限定>]`，全小写下划线 | `lnv_window_create`、`lnv_node_set_string`、`lnv_gpu_cmd_draw_indexed` |
| 类型 | `Lnv` + 帕斯卡命名 | `LnvWindow`、`LnvGpuTextureDesc` |
| 枚举值、宏 | `LNV_` + 大写 | `LNV_WINDOW_RESIZABLE`、`LNV_ERR_STALE_HANDLE` |
| 描述结构 | `<对象>Desc`，首字段 `uint32_t size` | `LnvWindowDesc` |
| 输出参数 | `out_` 前缀，放在最后 | `LnvWindow **out_window` |
| 布尔查询 | `lnv_<对象>_is_<形容词>` / `_has_<名词>` | `lnv_window_is_visible` |
| 前缀避让 | 不使用 `lv_`（LVGL 占用） | — |

动词固定集合：`create/destroy`（拥有）、`import`（借用外部对象）、`retain/release`（共享只读）、`get/set`（属性）、`begin/end`（成对作用域）、`push/pop`（栈）、`add/remove`（集合）、`load/save`（IO）、`find`（查询，可能失败）。

## 2. 函数签名模式

```c
/* 可能失败 → 返回 LnvResult，结果经 out_ 参数返回；失败时 *out_ 被置零 */
LNV_API LnvResult lnv_image_load(LnvContext *ctx, const char *uri, const LnvImageLoadDesc *desc, LnvImage *out_image);

/* 不可能失败（纯查询）→ 直接返回值；对无效句柄返回零值并在 Debug 中断言 */
LNV_API LnvSize   lnv_image_size(LnvImage image);

/* 销毁接受 NULL / 零句柄 */
LNV_API void      lnv_image_release(LnvImage image);
```

### 2.1 描述结构与默认值

```c
LnvWindowDesc d = LNV_WINDOW_DESC_INIT;   /* 宏展开为 { .size = sizeof(LnvWindowDesc), 其余为文档化的默认值 } */
d.title  = "Hello";
d.width  = 1280;
d.height = 720;
```

- 零值必须是合理默认（与 sokol 一致），`_INIT` 宏只负责设置 `size` 与少数非零默认。
- 库读取结构时以 `size` 判断调用方编译时的结构版本，只读取存在的字段——新版本库可接受旧版本程序的结构（ABI 演进）。
- 要带进不少代码的可选能力，字段是指向静态描述的指针，由函数给出（`lnv_image_codec_webp()`、`lnv_window_color_auto()`），`NULL` 是不用；不写成枚举。没有叫到那个函数的程序，链接器就不把实现放进去。

### 2.2 字符串

- 输入：`const char *` UTF-8，NUL 结尾；需要长度的场景提供 `_n` 变体（`lnv_node_set_string_n(ui, node, prop, ptr, len)`）。
- 输出：①返回内部只读指针（注明有效期）；或②调用方提供缓冲区 `(char *buf, size_t cap, size_t *out_len)`，`out_len` 总是返回所需长度（含截断时）。

### 2.3 回调

```c
typedef void (*LnvUiHandlerFn)(LnvUi *ui, LnvUiEvent *ev, void *user);
LNV_API LnvResult lnv_node_on(LnvUi *ui, LnvNode node, LnvUiEventType type, uint32_t flags,
                              LnvUiHandlerFn fn, void *user, LnvSubscription *out_sub);
LNV_API void      lnv_ui_unsubscribe(LnvUi *ui, LnvSubscription sub);  /* 返回后保证不再回调 */
```

回调中允许调用同一 Context 的大部分 API（包括销毁触发回调的节点——销毁延迟到事件分发结束）；文档对每个回调列出禁止调用的函数。

### 2.4 头文件注释格式（metagen 与 AI 文档解析依赖此格式）

```c
/**
 * Create a top-level window.
 * @thread main-thread
 * @param app          Owning application. Must outlive the window.
 * @param desc         Window description; copied, may be freed after return.
 * @param out_window   Receives the window. Set to NULL on failure.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (flag not supported by platform backend),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns the window; destroy with lnv_window_destroy before lnv_app_destroy.
 * @since 0.1  @stability experimental
 */
LNV_API LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window);
```

`@thread`、`@return`、`@ownership` 三样，每个 `LNV_API` 函数都要有，`tools/checks/check_repo.py` 会查。头文件里的小函数（`LNV_INLINE`）只算一个值、
填一份默认值的可以不写，意思是：任何线程都能调用，不涉及所有权。

### 2.5 不看返回值就是错的函数

得到一个对象、读写一个文件、提交一帧、要到内存以后马上就写的函数，前面写 `LNV_MUST_CHECK`：

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_store_create(LnvContext *ctx, const LnvStoreDesc *desc, LnvStore **out_store);
```

调用时丢掉返回值，编译器就警告；真的不在乎，写 `(void)lnv_...`。C++17、C23 和 Clang 的 C17 里有效；GCC 的 C17 里是空的（它连 `(void)` 也警告），MSVC 的 C 里
也是空的。别的函数不标：标得太多，大家就到处写 `(void)`，等于没有标。

### 2.6 默认值

第一个成员是 `size` 的结构都由一个函数给出：多数是 `lnv_<名字>_default()`，有的是带参数的（`lnv_paint_solid`、`lnv_canvas_shape_…`）。从它开始写，不要自己填 `size`。
例外只有框架自己填写、传给回调的。`check_repo.py` 的规则 18 会查。

## 3. 稳定性等级

| 等级 | 含义 | 头文件标记 |
|---|---|---|
| Experimental | 可在任意次版本改变 | `@stability experimental` |
| Stable | 遵守语义化版本与 ABI 规则（构建文档 §5） | `@stability stable` |
| Deprecated | 至少保留一个次版本，编译期警告 | `LNV_DEPRECATED("use lnv_x instead")` |

## 4. 示例 A：Standalone 应用（对应任务书 §22 的参考写法，补全错误处理与生命周期）

```c
#include <lunivect.h>
#include <stdio.h>

/* 事件处理器的统一签名：typedef void (*LnvUiHandlerFn)(LnvUi *ui, LnvUiEvent *ev, void *user); */
static void handle_start(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (void)user;
    lnv_node_set_string(ui, ev->target, LNV_PROP_TEXT, "Started");
}

int main(int argc, char **argv)
{
    LnvApp *app = NULL;
    LnvWindow *window = NULL;
    int exit_code = 1;

    LnvAppDesc app_desc = LNV_APP_DESC_INIT;
    app_desc.argc = argc;
    app_desc.argv = argv;
    app_desc.app_id = "com.example.hello";            /* 用于设置存储、通知、单实例 */
    LnvResult r = lnv_app_create(&app_desc, &app);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_app_create: %s\n", lnv_result_name(r));
        return 1;                                      /* app 创建失败时没有 Context 可查询详情 */
    }

    LnvWindowDesc win_desc = LNV_WINDOW_DESC_INIT;
    win_desc.title  = "Hello Lunivect";
    win_desc.width  = 1280;
    win_desc.height = 720;
    win_desc.flags  = LNV_WINDOW_RESIZABLE | LNV_WINDOW_HIDDEN;   /* 先隐藏，布局加载完再显示，避免白屏闪烁 */
    r = lnv_window_create(app, &win_desc, &window);
    if (r != LNV_OK) goto fail;

    /* 处理器必须在加载布局前注册，布局中 onClick = "handleStart" 才能解析 */
    r = lnv_ui_register_handler(lnv_window_ui(window), "handleStart", handle_start, NULL);
    if (r != LNV_OK) goto fail;

    r = lnv_window_load_layout(window, "res://ui/main.lnvl");
    if (r != LNV_OK) goto fail;                        /* 布局诊断已写入日志；lnv_app_last_error 给出摘要 */

    lnv_window_show(window);
    exit_code = lnv_app_run(app);                      /* 返回 lnv_app_quit(app, code) 的 code */

fail:
    if (exit_code != 0 && r != LNV_OK)
        fprintf(stderr, "error: %s: %s\n", lnv_result_name(r), lnv_app_last_error(app));
    lnv_window_destroy(window);                        /* 接受 NULL */
    lnv_app_destroy(app);
    return exit_code;
}
```

## 5. 示例 B：只用 Render2D 嵌入到现有 Win32 + D3D11 程序

```c
/* 宿主已经有：ID3D11Device *dev; ID3D11DeviceContext *imm; IDXGISwapChain1 *swap; float dpi;
 * 接口见 gpu_d3d11.h 与 RFC-0007（render2d.h）；省略了错误处理。 */
LnvContext *ctx = NULL; LnvGpuDevice *gpu = NULL; LnvRender2D *r2d = NULL;

LnvContextDesc cd = lnv_context_desc_default();
cd.allocator = &host_allocator;
lnv_context_create(&cd, &ctx);
LnvGpuD3D11Import imp = {0};
imp.size = sizeof(imp); imp.device = dev; imp.immediate_context = imm;   /* 默认保存并恢复宿主管线状态 */
lnv_gpu_device_import_d3d11(ctx, &imp, NULL, &gpu);
LnvRender2DDesc rd = {0};
rd.size = sizeof(rd);
lnv_render2d_create(gpu, &rd, &r2d);

/* 每帧，在宿主自己的渲染之后： */
ID3D11Texture2D *back; IDXGISwapChain1_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&back);
LnvGpuD3D11TextureImport ti = {0};
ti.size = sizeof(ti); ti.texture = back; ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
LnvGpuTexture target;
lnv_gpu_texture_import_d3d11(gpu, &ti, &target);    /* 借用宿主纹理 */

lnv_gpu_begin_frame(gpu, NULL);
LnvRender2DTarget t = {0};
t.size = sizeof(t); t.texture = target; t.load = LNV_GPU_LOAD_LOAD; t.content_scale = dpi / 96.0f;
LnvCanvas *c = NULL;
lnv_render2d_begin(r2d, &t, &c);
LnvPaint fill = lnv_paint_solid(lnv_color8(0x26, 0x33, 0x46, 0xFF));
lnv_canvas_fill_rounded_rect(c, lnv_rect(20, 20, 240, 64), lnv_corner_radii(8), &fill);
lnv_render2d_end(r2d, c, NULL);      /* 自己取命令缓冲并提交；D3D11 下直接录在宿主的 immediate context 上 */
lnv_gpu_end_frame(gpu);

lnv_gpu_texture_destroy(gpu, target);   /* 只释放包装，不释放宿主纹理 */
ID3D11Texture2D_Release(back);
/* 宿主自行 Present */
```

## 6. 示例 C：嵌入完整 UI 到宿主循环（无 Platform/App 模块）

```c
LnvUi *ui;
lnv_ui_create(ctx, &(LnvUiDesc){ .size = sizeof(LnvUiDesc), .render2d = r2d,
                                 .host_services = &my_host_services /* 剪贴板、光标、IME 区域 */ }, &ui);
lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC);
LnvNode root;
lnv_layout_load(ui, "res://overlay.lnvlb", LNV_NODE_NONE, &root);

/* 宿主每帧（宿主消息循环中把 WM_* 转为 LnvEvent）： */
lnv_ui_begin_frame(ui, &(LnvUiFrameInfo){ .size = sizeof(LnvUiFrameInfo),
                   .time_ns = host_time_ns, .viewport = { w, h }, .content_scale = dpi / 96.0f });
for (size_t i = 0; i < host_event_count; ++i) lnv_ui_push_event(ui, &host_events[i]);
lnv_ui_update(ui);
lnv_render2d_begin(r2d, &target_desc, &f);
lnv_ui_draw(ui, f);
lnv_render2d_end(r2d, f, NULL);

int64_t deadline;
bool wants_frame = lnv_ui_needs_frame(ui, &deadline);   /* 宿主据此决定是否持续重绘 */
```

## 7. 示例 D：源码集成（合并发行版）

```c
/* my_engine_ui.c —— 在宿主项目中新增的唯一一个编译单元 */
#define LNV_CONFIG_FILE "my_lunivect_config.h"   /* 关闭 Platform/App/Audio/Media，只开 GPU-D3D11 后端 */
#include "lunivect.c"
#include "backends/lunivect_gpu_d3d11.c"
/* third_party/ 下的 FreeType、HarfBuzz（C++）等按其各自方式加入宿主构建 */
```

## 8. 未来语言绑定的约束（现在就遵守）

- 不在公共 API 中使用：可变参数函数（提供 `_v`/数组版本除外）、位域、`long`（宽度不定）、按值传递超过 64 字节的结构、联合体作为参数（事件联合体只作为只读输出）。
- 每个回调都带 `void *user`。
- 枚举底层类型固定为 `uint32_t`（`typedef uint32_t LnvXxx;` + `#define` 或枚举常量），避免不同编译器的枚举宽度差异。
- 句柄是含单个 `uint64_t` 的结构体——绑定生成器可将其映射为不透明类型。
