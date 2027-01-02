# 17. 把程序交给别人

程序写好以后，还要有名字、版本和图标，每个系统要的样子都不一样。在 CMake 里把它们说一次，其余的由 `lnv_add_app` 做。

现成的例子：[`examples/photo-folder/`](../../examples/photo-folder/)，一个看图片的程序，它是这样建的（省掉了把 `.lnvl` 编进去的那一步，见[第 4 章](04-layout-workflow.md)）：

```cmake
lnv_add_app(photo-folder
    SOURCES main.c photos.c
    ID org.lunivect.photofolder  NAME "图片文件夹"  VERSION 1.0.0
    ICON photo-folder.svg  COPYRIGHT "2027 The Lunivect authors"  DEVELOPER "Lunivect"  LICENSE MIT
    DESCRIPTION "看一个文件夹里的图片"  CATEGORY Graphics  FILE_TYPES png jpg jpeg webp gif)
target_link_libraries(photo-folder PRIVATE Lunivect::App Lunivect::Layout Lunivect::Image)
```

## 17.1 最短的写法

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyPlayer LANGUAGES C CXX)
find_package(Lunivect CONFIG REQUIRED COMPONENTS UI App)

lnv_add_app(my-player
    SOURCES main.c
    ID org.example.myplayer  NAME "My Player"  VERSION 1.2.0
    ICON icon.svg)
target_link_libraries(my-player PRIVATE Lunivect::UI Lunivect::App)
```

它代替 `add_executable`，后面照常用 `target_link_libraries`、`target_sources`、[`lnv_add_svg`](03-ui-and-themes.md)。源码直接放进工程、用 `add_subdirectory` 的也一样。

程序里不用再写一遍名字，`lnv_app_info.h` 是它生成的：

```c
#include "lnv_app_info.h"
#include "lunivect/app.h"

LnvAppDesc desc = lnv_app_desc_default();
LnvApp *app = NULL;
desc.app_name = LNV_APP_INFO_NAME;
desc.app_id = LNV_APP_INFO_ID;      /* Linux finds the icon of the window with it */
LnvResult r = lnv_app_create(ctx, &desc, &app);
if (r != LNV_OK) printf("%s %s: %s\n", LNV_APP_INFO_NAME, LNV_APP_INFO_VERSION, lnv_result_name(r));
```

然后装到一个空文件夹：

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --component my-player --prefix dist
```

`dist` 里就是能发给别人的东西。共享库 `Lunivect::Lunivect`、微软编译器的运行库，用到了就会一起放进去。不写 `--component` 时，工程里别的安装规则也会执行。

## 17.2 可以说的

| 参数 | 是什么 |
|---|---|
| `ID` | 必填。域名倒过来写，只用字母、数字和 `-`。系统靠它认出程序：设置、权限、快捷方式都跟着它，**定了就不要改** |
| `NAME` | 必填。给人看的名字，什么文字都行 |
| `VERSION` | 必填。一到三个数：`1.2.0` |
| `ICON` | 必填。一张 `.svg`，或者不小于 1024×1024 的 `.png`，见 17.3 |
| `COPYRIGHT` | `"2027 Example"`，不写 © |
| `DESCRIPTION` | 一句话，说程序做什么 |
| `DEVELOPER`、`HOMEPAGE` | 你的名字、网址 |
| `LICENSE` | SPDX 写法：`MIT`、`GPL-3.0-or-later`。不写就是专有软件 |
| `CATEGORY` | `AudioVideo` `Audio` `Video` `Development` `Education` `Game` `Graphics` `Network` `Office` `Science` `Settings` `System` `Utility` 中的一个 |
| `FILE_TYPES` | 能打开的文件：`mp3 flac`，见 17.4 |
| `ICON_BACKGROUND` | iOS 的图标不能透明，这是垫在后面的颜色，默认白色 |

源文件按 C17、C++17 编译，用 UTF-8 保存。想用别的标准，先设 `CMAKE_C_STANDARD`、`CMAKE_CXX_STANDARD`。

## 17.3 图标

给一张图，各种大小由工具 `iconc` 画出来（它在 SDK 的 `bin` 里，编程序时自动调用，不用显卡）。

- 用 `.svg` 最好：每种大小都重新画一遍，边缘清楚。能画的范围和[第 3 章的插图](03-ui-and-themes.md)一样；有画不了的东西（文字、滤镜）时，编译停下来，告诉你在第几行。文字先在画图软件里转成路径。
- `.png` 是缩小得来的，16 像素时会糊一些。
- 16 像素也要认得出来：少画细节，线不要比画面的 1/16 细。
- 不是正方形的放在中间，两边留空。

想先看看效果：

```sh
iconc icon.svg --png 16 small.png --png 256 large.png --ico app.ico
```

## 17.4 每个系统得到什么

| 系统 | 装出来的 |
|---|---|
| Windows | `my-player.exe`：里面有图标、版本信息和清单。有了清单，窗口在每个屏幕上都清楚，`main` 收到的参数是 UTF-8，路径可以超过 260 个字符（系统里也要打开“长路径”）。没有黑色的控制台窗口 |
| macOS | `My Player.app`：`Info.plist`、图标。里面的程序叫 `my-player`（目标的名字）：名字里有 ö、é 这类字母时，苹果的 `codesign` 签不好它 |
| Linux | `bin/my-player`；`share` 里有 `.desktop`、九种大小的图标、给软件中心看的说明、自己的文件类型 |
| iOS | `my-player.app`：`Info.plist`、图标 |
| 安卓 | 工程里要的那个 `.so`，见 17.8 |

- **Debug 版在 Windows 上留着控制台**，日志写在那里；其他版本没有。
- **文件类型**：macOS、Linux 装好以后，右键“打开方式”里就有你的程序。Windows 要写注册表，由安装程序做（17.5）。用户点了文件，程序这样收到：Windows、Linux 在命令行参数里，macOS、iOS 和安卓是 `LNV_EVENT_OPEN_FILES`。程序已经开着时怎么交给它，见 `LnvSingleInstanceDesc`。
- **许可说明**：`THIRD_PARTY_NOTICES.txt` 里有 Lunivect 自己的许可，和这个程序真的用到的第三方代码，多的不写。它要跟程序一起发（macOS 和 iOS 的在 `.app` 里面）。你自己加的库、字体、图片，它不知道，要另外写上。

## 17.5 Windows：签名和安装程序

没有签名的程序，下载的人第一次打开时会看到“Windows 已保护你的电脑”。有代码签名证书的话，打包以前签：

```sh
signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a dist\my-player.exe
```

证书和 `signtool` 怎么来，见微软的 [SignTool](https://learn.microsoft.com/windows/win32/seccrypto/signtool)。

安装程序用现成的工具做，把 `dist` 整个放进去：[Inno Setup](https://jrsoftware.org/isinfo.php)、[WiX](https://wixtoolset.org/)，或者微软的 [MSIX](https://learn.microsoft.com/windows/msix/)。要登记文件类型，就在安装程序里写这几项（Inno Setup 的写法）：

```
[Registry]
Root: HKA; Subkey: "Software\Classes\org.example.myplayer.mp3"; ValueType: string; ValueData: "MP3 audio"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\org.example.myplayer.mp3\shell\open\command"; ValueType: string; ValueData: """{app}\my-player.exe"" ""%1"""
Root: HKA; Subkey: "Software\Classes\.mp3\OpenWithProgids"; ValueType: string; ValueName: "org.example.myplayer.mp3"; ValueData: ""; Flags: uninsdeletevalue
```

## 17.6 macOS：签名和公证

自己电脑上编的能直接打开。要给别人下载，得用苹果开发者账号的 `Developer ID Application` 证书签名，再交给苹果检查一次（公证）：

```sh
# 用了共享库时，先签里面的
codesign --force --timestamp --options runtime --sign "Developer ID Application: Example (TEAMID)" "dist/My Player.app/Contents/Frameworks/"*.dylib
codesign --force --timestamp --options runtime --sign "Developer ID Application: Example (TEAMID)" "dist/My Player.app"

ditto -c -k --keepParent "dist/My Player.app" my-player.zip
xcrun notarytool submit my-player.zip --keychain-profile "my-profile" --wait
xcrun stapler staple "dist/My Player.app"
```

`my-profile` 是先用 `xcrun notarytool store-credentials` 存好的账号。每一步的说明在苹果的 [Notarizing macOS software before distribution](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)。做成 `.dmg` 用系统自带的 `hdiutil create -srcfolder dist -format UDZO my-player.dmg`。

签名以后不要再动 `.app` 里的文件，动了签名就坏了。

## 17.7 Linux

装进系统（或者 `~/.local`）以后，让桌面重新看一遍：

```sh
update-desktop-database ~/.local/share/applications
update-mime-database ~/.local/share/mime
```

- `.desktop` 的文件名就是 `ID`。程序里的 `app_id` 要和它一样，Wayland 上窗口才有图标，用上面的 `LNV_APP_INFO_ID` 就不会错。
- 做 [Flatpak](https://docs.flatpak.org/)：构建步骤写 `cmake-ninja`，要的文件都在规定的位置。做 [AppImage](https://docs.appimage.org/)：把 `dist` 当作 `AppDir/usr`。Flathub 还要截图和更新记录，那两样自己加进说明文件。
- 程序要在多旧的系统上跑，就在多旧的系统上编。用到文字的程序还需要系统里的 `fontconfig`，一般的桌面都有。

## 17.8 手机

**iOS**：同一段 `lnv_add_app`，用 `-DCMAKE_SYSTEM_NAME=iOS` 配置，编出 `my-player.app`。图标是在你的电脑上画的，所以还要说 `iconc` 在哪里：`-DLNV_ICONC=<电脑上的 SDK>/bin/iconc`。签名、后台播放、隐私清单见[第 9 章](09-ios-app.md)。用 Xcode 工程的不需要它：`iconc icon.svg --opaque "#ffffff" --png 1024 icon.png`，把这一张拖进 `Assets`。

**安卓**：名字、版本和 `ID` 写在 Gradle 工程里，那里先于 CMake 读。图标画一次，放进工程：

```sh
iconc icon.svg --opaque "#e8f0ff" --android app/src/main/res
```

再在清单的 `<application>` 里写 `android:icon="@mipmap/ic_launcher"`。`--opaque` 是图标背后的颜色。桌面会把图标切成圆形或者别的形状，所以图会缩小一些，不会被切到。工程怎么建见[第 10 章](10-android-app.md)；直接编源码的，`lnv_add_app` 会做出那个 `.so`，并加上它需要的链接选项。

## 17.9 出错时

| 看到什么 | 怎么办 |
|---|---|
| `the program iconc was not found` | SDK 的 `bin` 里没有它，或者你是在给手机编：加 `-DLNV_ICONC=<路径>` |
| `icon.svg:12:5: not drawn: …` | 图标里有画不了的东西，在第 12 行。换掉它，文字转成路径 |
| `a picture for an icon needs 1024 to 16384` | `.png` 太小，换大的或者用 `.svg` |
| `… is linked into the program, and its license … does not allow that` | 静态链接了 LGPL 的代码。改用共享库 `Lunivect::Lunivect`，或者不用那一部分 |
| 双击没反应，也没有窗口 | 从命令行跑 Debug 版，日志在控制台里 |
| macOS 说“已损坏，无法打开” | 没有签名或公证，见 17.6 |
