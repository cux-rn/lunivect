# 9. 从零开始做一个 iOS 程序

这一章从空的 Xcode 工程做到能装上手机的程序，C 和 Swift 各一份。程序跑起来以后的事（前后台、安全区、键盘、声音、选文件）在[第 8 章](08-ios.md)。

做完的样子在 [`examples/ios-app/`](../../examples/ios-app/)：一个工程、两个程序 `HelloC` 和 `HelloSwift`，都是一个标题、一个输入框、一个按钮，按了写出“Hello, 名字!”。CI 每周和发布前都会编它们、装进模拟器、看画面是不是空的。

需要一台 Mac，Xcode 16 或更新。程序最低支持 iOS 15.0。

## 9.1 做出安装包

Lunivect 给 iOS 的是一个 Swift 包，里面是编好的静态库（`XCFramework`）。用 C 写程序也用它：Xcode 自己会处理，工程里不需要有 Swift 代码。

现在还没有发布下载，自己做一次，大约要编三遍（真机、两种模拟器）：

```sh
brew install cmake ninja
for p in ios-package-device ios-package-sim-arm64 ios-package-sim-x86_64; do
  cmake --preset $p && cmake --build --preset $p
done
python3 tools/ios/make_package.py --device build/ios-package-device/sdk \
    --simulator build/ios-package-sim-arm64/sdk --simulator build/ios-package-sim-x86_64/sdk --out dist/ios
```

得到的 `dist/ios/Lunivect/` 是一个完整的文件夹，可以拷到任何地方：

```
Lunivect/
  Package.swift
  Frameworks/      每个部分一个 .xcframework
  Sources/         隐私清单，和要链接哪些系统框架
  LICENSE, THIRD_PARTY_NOTICES.txt
```

没有 Mac 时，GitHub 上的 `.github/workflows/ios.yml` 选 `package` 运行，产物 `lunivect-ios-package` 就是它。

## 9.2 建工程

1. Xcode 里 **File → New → Project → iOS → App**。Interface 选 **Storyboard**（选 SwiftUI 也行，反正下一步要删），Language 随便。
2. 删掉模板生成的全部源文件和 `Main.storyboard`、`LaunchScreen.storyboard`：`AppDelegate`、`SceneDelegate`、`ViewController`、`ContentView`、带 `@main` 的那个。Lunivect 自己启动 UIKit、自己建窗口。
3. 把 `Lunivect` 文件夹拷到工程文件旁边。**File → Add Package Dependencies… → Add Local…**，选它。在弹出的表里只勾 `Lunivect`，加到你的程序里。以后要用别的部分，见 9.6。
4. 目标的 **Build Settings** 里：
   - **Generate Info.plist File** 改成 **No**；
   - **Info.plist File** 写 `Info.plist`；
   - **iOS Deployment Target** 是 15.0 或更高。
5. 在工程文件旁边放一个 `Info.plist`，内容照抄 [`examples/ios-app/Info.plist`](../../examples/ios-app/Info.plist)。每个键是干什么的，见 [8.4](08-ios.md)；少了 `UILaunchScreen`，画面会缩在中间，四周是黑的。

   新工程会自动把旁边的文件当成资源拷进程序，编译时报 `Multiple commands produce … Info.plist`。这时在左边选中 `Info.plist`，把右边 **Target Membership** 里的勾去掉。

不想从头来，直接拷 `examples/ios-app/`，改 **Bundle Identifier** 就行。

## 9.3 C

新建 `main.c`，这是全部代码：

```c
#include "lunivect/app.h"
#include "lunivect/platform_ios.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>

static LnvNode g_name, g_answer;

static void on_hello(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const char *name = lnv_node_get_string(ui, g_name, LNV_PROP_TEXT, NULL);
    char text[256];
    (void)event;
    (void)user;
    snprintf(text, sizeof(text), "Hello, %s!", name != NULL && name[0] != '\0' ? name : "world");
    lnv_node_set_string(ui, g_answer, LNV_PROP_TEXT, text);
}

static LnvResult make_page(LnvUi *ui)
{
    LnvNode page = {0u}, title = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    /* A widget has to be registered before it is made. Those that are not do not come into the program. */
    LnvResult r = lnv_ui_register_widget_column(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_text_field(ui);
    if (r == LNV_OK) r = lnv_ui_register_widget_button(ui);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &g_name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &g_answer);
    if (r != LNV_OK) return r;

    lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect in C");
    lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28.0f);
    lnv_node_set_string(ui, g_name, LNV_PROP_PLACEHOLDER, "Your name");
    lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_hello, NULL, NULL);

    if (r == LNV_OK) r = lnv_node_append(ui, page, title);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_name);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_answer);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    return r;
}

/* Called once, when the application comes to the front for the first time. */
static LnvResult create_app(void *user, LnvApp **out_app)
{
    LnvContext *ctx = NULL;
    LnvWindow *window = NULL;
    LnvAppDesc app = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)user;
    if (r == LNV_OK) r = lnv_app_create(ctx, &app, out_app);
    win.ui = true;                          /* the window draws an interface by itself */
    if (r == LNV_OK) r = lnv_window_create(*out_app, &win, &window);
    if (r == LNV_OK) r = make_page(lnv_window_ui(window));
    return r;
}

int main(int argc, char **argv)
{
    return lnv_ios_main(argc, argv, create_app, NULL, NULL) == LNV_OK ? 0 : 1;
}
```

- 不能自己写循环，也没有 `lnv_app_run`：`lnv_ios_main` 启动 UIKit，程序第一次到前台时调用 `create_app`，之后每一帧由系统来叫。它不会返回。
- `create_app` 返回错误时进程退出，原因在 Xcode 的控制台里。
- **每种控件用以前登记一次**：`lnv_ui_register_widget_<名字>(ui)`，不登记就建不出来（日志里写着 `widget class … is not registered`）。没登记的控件不进程序。不想一个个写，用 `lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC)`，但是这样所有控件都会进程序（KI-2276）。
- 控件、属性、事件和桌面上完全一样，见[第 3 章](03-ui-and-themes.md)。桌面和手机共用一份代码时，把 `main` 分开写就行，[8.1](08-ios.md) 有例子。

## 9.4 Swift

新建 `main.swift`，名字不能改（写在顶层的代码只能在这个文件里），别的文件里也不能有 `@main`：

```swift
import Foundation
import Lunivect

/// Most functions of Lunivect give a result code. In Swift an error is easier to pass on.
struct LunivectError: Error {
    let code: LnvResult
}

func check(_ code: LnvResult) throws {
    if code != 0 { throw LunivectError(code: code) }
}

/// A title, a field for a name, a button and the answer.
final class Page {
    private let ui: OpaquePointer
    private let nameField: LnvNode
    private let answer: LnvNode

    init(_ ui: OpaquePointer) throws {
        func node(_ widget: LnvWidgetClassId) throws -> LnvNode {
            var made = LnvNode()
            try check(lnv_node_create(ui, widget, &made))
            return made
        }
        // A widget has to be registered before it is made. Those that are not do not come into the program.
        try check(lnv_ui_register_widget_column(ui))
        try check(lnv_ui_register_widget_text(ui))
        try check(lnv_ui_register_widget_text_field(ui))
        try check(lnv_ui_register_widget_button(ui))

        let column = try node(LNV_WIDGET_COLUMN)
        let title = try node(LNV_WIDGET_TEXT)
        let button = try node(LNV_WIDGET_BUTTON)
        self.ui = ui
        nameField = try node(LNV_WIDGET_TEXT_FIELD)
        answer = try node(LNV_WIDGET_TEXT)

        var around = lnv_value_thickness(lnv_thickness_all(24))
        lnv_node_set(ui, column, LNV_PROP_PADDING, &around)
        lnv_node_set_float(ui, column, LNV_PROP_GAP, 16)
        lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect in Swift")
        lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28)
        lnv_node_set_string(ui, nameField, LNV_PROP_PLACEHOLDER, "Your name")
        lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello")

        // C calls the closure, so it cannot hold `self`. The last but one argument is given back to it as `user` instead.
        // passRetained keeps the page until the application ends.
        try check(lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, { _, _, user in
            Unmanaged<Page>.fromOpaque(user!).takeUnretainedValue().sayHello()
        }, Unmanaged.passRetained(self).toOpaque(), nil))

        for child in [title, nameField, button, answer] {
            try check(lnv_node_append(ui, column, child))
        }
        try check(lnv_node_append(ui, lnv_ui_root(ui), column))
    }

    private func sayHello() {
        let name = lnv_node_get_string(ui, nameField, LNV_PROP_TEXT, nil).map { String(cString: $0) } ?? ""
        lnv_node_set_string(ui, answer, LNV_PROP_TEXT, "Hello, \(name.isEmpty ? "world" : name)!")
    }
}

func createApp(_ outApp: UnsafeMutablePointer<OpaquePointer?>?) throws {
    var context: OpaquePointer?
    var window: OpaquePointer?
    var app = lnv_app_desc_default()
    var win = lnv_window_desc_default()
    try check(lnv_context_create(nil, &context))
    try check(lnv_app_create(context, &app, outApp))
    win.ui = true                           // the window draws an interface by itself
    try check(lnv_window_create(outApp?.pointee, &win, &window))
    if let ui = lnv_window_ui(window) { _ = try Page(ui) }
}

// Called once, when the application comes to the front for the first time.
let result = lnv_ios_main(CommandLine.argc, CommandLine.unsafeArgv, { _, outApp in
    do {
        try createApp(outApp)
        return 0
    } catch let error as LunivectError {
        return error.code
    } catch {
        return -1
    }
}, nil, nil)
exit(result == 0 ? 0 : 1)
```

Swift 直接调 C 的接口，没有另外一层包装。要记住四件事：

- **不透明的指针都是 `OpaquePointer`**：`LnvUi *`、`LnvApp *`、`LnvContext *` 在 Swift 里是同一个类型，编译器分不出传错了哪个。
- **描述结构先取默认值再改**：`var win = lnv_window_desc_default()`。不要写 `LnvWindowDesc()`，那样每个字段都是 0，不是默认的样子。
- **回调是 C 函数指针，不能带外面的变量**。要用的东西放进一个对象，用 `Unmanaged` 当 `user` 传进去，像上面的 `Page`。
- **字符串只在调用的时候有效**：`lnv_node_get_string` 给的指针，马上用 `String(cString:)` 拷出来。

Swift 5 和 Swift 6 两种语言模式都能编。界面的函数只能在主线程上叫；别的线程要改界面，用 `lnv_ui_post`。

## 9.5 装到手机上：签名

模拟器不用签名。装到真机要签：

1. Xcode → **Settings → Accounts**，加上你的 Apple 账户。
2. 目标的 **Signing & Capabilities** 里勾上 **Automatically manage signing**，选 **Team**。
3. **Bundle Identifier** 换成你自己的（例子里的 `org.lunivect.hello.c` 别人也在用，会报已经被占用）。
4. 手机接上电脑，在 **设置 → 隐私与安全性 → 开发者模式** 里打开，重启一次。
5. 选中手机，按 **Run**。用免费账户时，第一次还要在手机的 **设置 → 通用 → VPN 与设备管理** 里信任自己。免费账户签的程序 7 天以后打不开，要再装一次。

Lunivect 是静态库，已经编进你的程序里，没有要单独签名的框架，也不要选 **Embed & Sign**。

上架用 **Product → Archive**，和别的程序一样。Lunivect 不需要任何权限和 Entitlement，用到什么功能才写什么：后台播放见 9.8；拍照、麦克风、定位这些 Lunivect 不碰，你自己用了就自己写用途说明。

## 9.6 分成几个部分

| 产品 | 有什么 | 头文件 |
|---|---|---|
| `Lunivect` | 窗口、界面、画布、文字、图片、动画、Metal | 其余全部 |
| `LunivectLayout` | `.lnvl` 布局文件（[第 4 章](04-layout-workflow.md)） | `layout.h` |
| `LunivectAudio` | 声音（[第 5 章](05-audio-and-clocks.md)） | `audio.h` |
| `LunivectMedia` | 音乐和视频文件，自动带上 `LunivectAudio` | `media.h`、`media_ui.h` |
| `LunivectGame2D` | 2D 游戏，自动带上 `LunivectAudio` | `game2d.h` |
| `Lunivect3D` | 三维画面和 `Viewport3D` | `render3d.h`、`scene3d.h`、`ext/viewport3d.h` |
| `LunivectModelImport` | 读 glTF 模型，自动带上 `Lunivect3D` | `ext/model_import.h` |
| `LunivectSvg` | 运行时读 `.svg` | `ext/svg.h` |
| `LunivectInspect` | 开发时看界面结构的工具接口 | `inspect.h` |

要用哪个，在目标的 **General → Frameworks, Libraries, and Embedded Content** 里按 **+** 加上。C 里照常 `#include "lunivect/layout.h"`；Swift 里 `import LunivectLayout`，名字和产品一样。

**没加的部分不进程序；加了的部分，没用到的函数也不进程序**：链接器按函数去掉没人用的代码。Xcode 的 Release 默认就这样做（**Dead Code Stripping** = Yes），不要关掉它。有些库要求加的 `-ObjC` 不影响这一点，`-all_load` 会把加进来的每个部分整个放进去，别用。

## 9.7 尺寸和体积

体积由你用到什么决定。自己量：**Product → Archive → Distribute App → 导出一个开发用的 `.ipa`**，看里面程序文件的大小。App Store 上的下载大小还会再压缩一次。

CI 每次打包都用最小的程序量，结果在产物 `lunivect-ios-package` 的 `sizes.txt` 里。2026-12-31 量到的（arm64，`-Os`，`-dead_strip`，去掉符号，没压缩）：

| 程序 | 字节 |
|---|---|
| 只用到基础部分的几个函数 | 68 136 |
| 9.3 的 C 程序（窗口、文字、输入框、按钮） | 3 234 048 |
| 同一个程序，九个部分都写进链接的命令，但是不用 | 3 234 048 |

不用的部分一个字节也不进程序。例外是工程的 `Other Linker Flags` 里写了 `-ObjC`：这时多 16 KB 左右。

界面的长度单位和 UIKit 的点（point）是一回事。窗口永远和屏幕（iPad 分屏时是分到的那一块）一样大，`LnvWindowDesc` 里的宽高在 iOS 上不起作用；刘海和底部横条的位置由框架让开，见 [8.3](08-ios.md)。

## 9.8 后台播放

默认到后台声音就停，回来接着放。音乐类的程序要在锁屏以后继续放，做两件事：

1. `Info.plist` 里加：

   ```xml
   <key>UIBackgroundModes</key>
   <array><string>audio</string></array>
   ```

   或者在 **Signing & Capabilities → + Capability → Background Modes** 里勾 **Audio, AirPlay, and Picture in Picture**，效果一样。
2. 音频会话的类别用 `PLAYBACK`。怎么写、来电和拔耳机时会发生什么、锁屏上的歌名和按钮，都在 [8.11](08-ios.md)。

不放声音的程序不要加这个键：审核时会问为什么需要。

## 9.9 隐私清单

苹果要求程序说明为什么用某些系统函数（“Required Reason API”），写在 `PrivacyInfo.xcprivacy` 里，不写会被退回。

**Lunivect 自己用到的已经写好了**，跟着 Swift 包自动进你的程序，你不用做任何事：

| 部分 | 用到的 | 理由 |
|---|---|---|
| `Lunivect` | 文件的时间和大小（`stat` 一类） | `C617.1`：程序自己的文件；`0A2A.1`：给调用它的程序用 |
| `LunivectAudio` | 开机以来的时间（`mach_absolute_time`） | `35F9.1`：量经过了多久 |
| `LunivectMedia` | 文件的时间和大小（`fstat`） | `0A2A.1`：同上 |

它们都写着：不跟踪用户，不收集任何数据。Lunivect 在 iOS 上从不联网。

**你要自己写的**有两种：

- 你的代码、别的库用到的函数。
- **用了 `lnv_fs_disk_space` 时**：剩多少空间这件事，只有你知道是为什么问，所以 Lunivect 不替你写。新建一个 **App Privacy** 文件（**File → New → File…**，名字不改），加一条：类别 `NSPrivacyAccessedAPICategoryDiskSpace`，理由 `E174.1`（写文件前看放不放得下）或者 `85F4.1`（显示给用户看）。没有叫过这个函数，它就不在你的程序里，不用写。

检查有没有漏：

```sh
APP=路径/HelloC.app
python3 tools/ios/privacy.py $(find $APP -name PrivacyInfo.xcprivacy | sed 's/^/--manifest /') $APP/HelloC
```

它从程序的符号表里找出用到的函数，和清单对照。漏写、多写都报错，返回 1。上架前也可以在 Xcode 的 **Organizer** 里右键归档，选 **Generate Privacy Report** 看合起来的结果。

## 9.10 不用 Swift 包

也能把 `.xcframework` 直接拖进工程，那样有三件事要自己做：

1. 拖进来以后选 **Do Not Embed**：它们是静态库。用到的部分和它带上的部分都要拖（`LunivectMedia` 要 `LunivectAudio`，`LunivectModelImport` 要 `Lunivect3D`）。
2. **Other Linker Flags** 加 `-lc++`，再链接这些系统框架：

   | 部分 | 系统框架 |
   |---|---|
   | `Lunivect` | `AVFoundation` `CoreFoundation` `CoreGraphics` `CoreText` `Foundation` `Metal` `QuartzCore` `UIKit` `UniformTypeIdentifiers` |
   | `LunivectAudio` | `AVFoundation` `AudioToolbox` `CoreAudio` `CoreFoundation` `Foundation` |
   | `LunivectMedia` | `AVFoundation` `AudioToolbox` `CoreFoundation` `CoreMedia` `CoreVideo` `Foundation` `Metal` `VideoToolbox` |
   | `LunivectGame2D` | 没有新的；**Preprocessor Macros** 加 `LNV_HAS_AUDIO=1` |

3. 把 `Sources/` 里各部分的 `PrivacyInfo.xcprivacy` 合成一份，放进你的程序。

用 CMake 写 iOS 程序的不需要这个包：`find_package(Lunivect)` 或者把源码放进工程，和桌面一样，见[第 1 章](01-getting-started.md)和 [8.5](08-ios.md)。

## 9.11 用发布的包

自己要把包放到网上给别的工程用时，打包时多写一个地址：

```sh
python3 tools/ios/make_package.py … --out dist/ios --url https://example.com/lunivect/0.1.0
```

`dist/ios/release/` 里多出每个部分的 `.xcframework.zip`，和一份 `Package.swift`，里面已经填好每个文件的地址和 SHA-256。把 zip 传到那个地址，把 `Package.swift` 和 `Sources/` 放进一个 git 仓库、打上版本标签；用的人在 **Add Package Dependencies…** 里填仓库的地址。文件下载后和 SHA-256 对不上，Xcode 会拒绝。

## 9.12 出错时

| 看到的 | 原因 |
|---|---|
| `Missing package product 'Lunivect'` | `Lunivect` 文件夹不在工程旁边，或者 `Frameworks/` 是空的 |
| `No such module 'Lunivect'`（Swift） | 没有把产品加到这个目标：**General → Frameworks, Libraries, and Embedded Content** |
| `Unable to resolve module dependency: 'Lunivect'`（Swift） | 同上；或者工程放在区分大小写的磁盘上，放到普通的磁盘上 |
| `'lunivect/layout.h' file not found` | 没有加 `LunivectLayout` 这个产品，见 9.6 |
| `Undefined symbol: _lnv_…` | 同上，声明有了，库没有加 |
| `duplicate symbol '_main'`、`'main' attribute cannot be used in a module that contains top-level code` | 模板的 `@main` 没有删干净 |
| `Multiple commands produce … Info.plist` | 见 9.2 第 5 步 |
| 打开就退出 | `create_app` 返回了错误，看 Xcode 的控制台。常见的是控件没有登记（9.3）。A10 和更旧的处理器返回 `LNV_ERR_UNSUPPORTED` |
| 画面缩在中间，四周是黑的 | `Info.plist` 里没有 `UILaunchScreen` |
| 120 Hz 的 iPhone 只有 60 帧 | `Info.plist` 里没有 `CADisableMinimumFrameDurationOnPhone` |
