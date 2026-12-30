# 8. iOS 和 iPadOS

> 状态：`in progress`（`T7-IOS-01`）。能编译、能显示、能触摸、能打字；剪贴板、文件选择、触感反馈、锁定方向、读屏还没有做，对应的函数返回 `LNV_ERR_UNSUPPORTED`。做到哪一步看[特性矩阵](../status/feature-matrix.md)。

最低 iOS 15.0，只有 arm64，图形用 Metal，要 A11 或更新的处理器（iPhone 8 起；iPhone 6s 和 7 装得上 iOS 15，但建 App 时返回 `LNV_ERR_UNSUPPORTED`）。完整的例子是 [`examples/device-test/`](../../examples/device-test/)：一个能装到手机上的检查程序，它的 `Info.plist` 可以直接拿来改。

## 8.1 入口

iOS 的主线程从头到尾归系统，不能自己写循环，所以没有 `lnv_app_run`（它在 iOS 上返回 `LNV_ERR_UNSUPPORTED`），换成 `lnv_ios_main`（`lunivect/platform_ios.h`）。它启动 UIKit，在程序第一次到前台时调用你的函数建好应用，之后按屏幕的节拍推动它。其余代码和桌面一样：

```c
#include "lunivect/app.h"
#include "lunivect/platform_ios.h"

static LnvResult make_app(void *user, LnvApp **out_app)
{
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *window = NULL;
    LnvResult r = lnv_context_create(NULL, &ctx);
    LNV_UNUSED(user);
    if (r == LNV_OK) r = lnv_app_create(ctx, &ad, out_app);
    wd.ui = true;
    if (r == LNV_OK) r = lnv_window_create(*out_app, &wd, &window);
    /* ... lnv_window_ui(window): build the interface ... */
    return r;
}

static int run(int argc, char **argv)     /* main calls it */
{
#if defined(LNV_PLATFORM_IOS)
    return lnv_ios_main(argc, argv, make_app, NULL, NULL) == LNV_OK ? 0 : 1;
#else
    LnvApp *app = NULL;
    LnvContext *ctx;
    LnvResult r = make_app(NULL, &app);
    LNV_UNUSED(argc);
    LNV_UNUSED(argv);
    if (r != LNV_OK) return 1;
    r = lnv_app_run(app);
    ctx = lnv_app_context(app);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
#endif
}
```

- 只有一个窗口，它总是和屏幕（iPad 分屏时是分到的那一块）一样大，`LnvWindowDesc` 里的宽高不起作用。再建一个返回 `LNV_ERR_UNSUPPORTED`。
- `lnv_app_quit` 会结束进程。Apple 不希望应用自己退出，留给工具和测试用。
- 建应用的函数在程序**第一次到前台**时才被调用：系统有时先在后台启动程序，那时不许用显卡。

## 8.2 到后台和回来

| 事件 | 什么时候 | 要做什么 |
|---|---|---|
| `LNV_EVENT_WILL_ENTER_BACKGROUND` | 用户切走、锁屏 | **在这里保存。** 之后系统随时可能不打招呼就结束程序 |
| `LNV_EVENT_DID_ENTER_BACKGROUND` | 紧接着 | 放掉能重建的大块内存 |
| `LNV_EVENT_WILL_ENTER_FOREGROUND`、`LNV_EVENT_DID_ENTER_FOREGROUND` | 回来 | 界面自己会重画；要刷新数据就在这里 |
| `LNV_EVENT_LOW_MEMORY` | 系统说内存不够 | 放掉缓存 |
| `LNV_EVENT_WINDOW_FOCUS_LOST` / `_GAINED` | 拉下通知中心、来电、iPad 上点了另一个窗口 | 一般什么都不用做：画面还看得见 |

在后台时 `Lunivect::App` 不画、不取事件、不碰显卡（在后台给显卡发命令，系统会直接结束程序）。显存和界面都留着，回来不用重建。

## 8.3 刘海、圆角、底部的横条

默认不用管：窗口的背景铺满整块屏幕，内容自动缩到安全区里，弹出层也一样。要自己排（比如视频铺满全屏），用 `lnv_ui_set_safe_area_mode(ui, LNV_SAFE_AREA_MANUAL)`，再用 `lnv_ui_get_safe_insets` 取四边的距离。旋转、iPad 改窗口大小时收到 `LNV_EVENT_WINDOW_RESIZED` 和 `LNV_EVENT_INSETS_CHANGED`。

长度单位和 UIKit 的点（point）是一回事：1 DIP = 1 pt。

## 8.4 `Info.plist` 里要有的

| 键 | 没有会怎样 |
|---|---|
| `UILaunchScreen`（空字典就行） | 系统当成老程序，画面缩在中间，四周是黑的 |
| `CADisableMinimumFrameDurationOnPhone` = `true` | 120 Hz 的 iPhone 上最多 60 帧 |
| `UIApplicationSceneManifest`，里面 `UIApplicationSupportsMultipleScenes` = `false` | 走旧的启动方式，以后的系统可能不再支持 |
| `UISupportedInterfaceOrientations` 四个方向都写 | iPad 上不能分屏 |
| `UIDeviceFamily` = 1 和 2 | 只写 1 时，iPad 上是放大的 iPhone 画面 |
| `UIApplicationSupportsIndirectInputEvents` = `true` | iPad 的鼠标和触控板被当成手指，没有右键 |
| `MinimumOSVersion` = `15.0` | 装不上 |

想让用户在“文件”App 里看到程序的文档文件夹，再加 `UIFileSharingEnabled` 和 `LSSupportsOpeningDocumentsInPlace`。那个文件夹用 `lnv_folder_path(NULL, LNV_FOLDER_DOCUMENTS, NULL, &path)` 取；设置和缓存照旧用 `LNV_FOLDER_CONFIG`、`LNV_FOLDER_CACHE`。桌面、下载、音乐、图片、视频这五个在 iOS 上没有，返回 `LNV_ERR_UNSUPPORTED`。

## 8.5 编译和打包

在 Mac 上（Xcode 16 或更新）：

```sh
cmake --preset ios-arm64-release          # 真机；模拟器用 ios-sim-arm64-debug
cmake --build --preset ios-arm64-release
python3 tools/ios/package_app.py --binary build/ios-arm64-release/examples/device-test \
    --plist examples/device-test/Info.plist --out dist --ipa lunivect-device-test.ipa
```

- 库都是静态的，编进你自己的程序里。用 Xcode 工程的，把 `Lunivect::App` 的静态库加进去，再链接 `UIKit`、`QuartzCore`、`Metal`、`CoreText`、`CoreGraphics`、`Foundation`、`AVFoundation`。
- `package_app.py` 做出 `.app` 和 `.ipa`，并检查平台、架构、链接的库、包里的文件和 `Info.plist`。签名是临时的（没有证书）：装到真机前要用你自己的证书重新签名，这一步不在这个仓库里。
- 编译时要在本机运行的工具（`layoutc`、`svgc`）由 CMake 先给这台 Mac 编一份，不用管。
- 模拟器里的测试：先 `python3 tools/ios/simulators.py boot iphone`，再 `ctest --preset ios-sim-arm64-debug`。
- 没有 Mac：`.github/workflows/ios.yml` 在 GitHub 的机器上做同样的事，产物里有 `.ipa` 和模拟器的截图。

## 8.6 省电

什么都没变时，屏幕的回调会停掉，一帧都不画；有触摸、动画、定时器或别的线程叫醒时再开。所以不要把窗口设成 `LNV_FRAME_CONTINUOUS`，除非真的每一帧都不同。120 Hz 的设备在低电量模式下最多 60 帧，发热时系统也会降下来。
