# 8. iOS 和 iPadOS

> 状态：`in progress`（`T7-IOS-01`）。能编译、能显示、能触摸、能打字，剪贴板、文件、方向、震动、系统设置、声音和视频、旁白（VoiceOver）都有；真机上还没有全部试过。做到哪一步看[特性矩阵](../status/feature-matrix.md)。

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

用 CMake 建工程的，名字、版本、图标和 `Info.plist` 可以交给 `lnv_add_app`，见[第 17 章](17-shipping.md)。下面是不用它的做法。

在 Mac 上（Xcode 16 或更新）：

```sh
cmake --preset ios-arm64-release          # 真机；模拟器用 ios-sim-arm64-debug
cmake --build --preset ios-arm64-release
python3 tools/ios/package_app.py --binary build/ios-arm64-release/examples/device-test \
    --plist examples/device-test/Info.plist --out dist --ipa lunivect-device-test.ipa
```

- 库都是静态的，编进你自己的程序里。用 Xcode 工程的，加 Lunivect 的 Swift 包，见[第 9 章](09-ios-app.md)。
- `package_app.py` 做出 `.app` 和 `.ipa`，并检查平台、架构、链接的库、包里的文件和 `Info.plist`。签名是临时的（没有证书）：装到真机前要用你自己的证书重新签名，这一步不在这个仓库里。
- 编译时要在本机运行的工具（`layoutc`、`svgc`）由 CMake 先给这台 Mac 编一份，不用管。
- 模拟器里的测试：先 `python3 tools/ios/simulators.py boot iphone`，再 `ctest --preset ios-sim-arm64-debug`。
- 没有 Mac：`.github/workflows/ios.yml` 在 GitHub 的机器上做同样的事，产物里有 `.ipa` 和模拟器的截图。

## 8.6 省电

什么都没变时，屏幕的回调会停掉，一帧都不画；有触摸、动画、定时器或别的线程叫醒时再开。所以不要把窗口设成 `LNV_FRAME_CONTINUOUS`，除非真的每一帧都不同。120 Hz 的设备在低电量模式下最多 60 帧，发热时系统也会降下来。

## 8.7 剪贴板

函数和桌面一样（[3.10](03-ui-and-themes.md)），文字框里的剪切、复制、粘贴不用管。只有一件事不同：**程序读别的应用复制的内容时，iOS 会问用户“允许粘贴吗”**。所以：

- 只在用户按了“粘贴”以后才读。不要在启动、回到前台时顺手看一眼剪贴板里有什么。
- 只想知道“粘贴”该不该亮，用 `lnv_platform_clipboard_has_format`、`lnv_platform_clipboard_list_formats`：它们只看类型，不会问。
- 自己做粘贴按钮时用 `lnv_platform_clipboard_read_async`。用户在想要不要允许的时候，界面照样动；用 `lnv_platform_clipboard_get_text` 会停在那里等。用户不允许时，回答是 `LNV_ERR_NOT_FOUND`，和里面没有内容一样：iOS 不说是哪一种。

## 8.8 让用户选文件

iOS 的程序只能打开用户亲手选的文件，而且不是用路径打开。`lnv_platform_file_*` 在每个系统上都能用，所以只写一份：

```c
#include "lunivect/platform.h"

typedef enum Ask { ASK_OPEN = 1, ASK_SAVE } Ask;

static LnvResult ask_for_file(LnvPlatform *platform, LnvPlatformWindow *window, bool save)
{
    static const LnvFileDialogFilter kinds[] = {{"文字", "txt;md"}};
    LnvFileDialogDesc d = lnv_file_dialog_desc_default();
    d.kind = save ? LNV_FILE_DIALOG_SAVE : LNV_FILE_DIALOG_OPEN;
    d.parent = window;
    d.filters = kinds;
    d.filter_count = 1u;
    d.default_location = save ? "笔记.txt" : NULL;
    d.request_id = (uint64_t)(save ? ASK_SAVE : ASK_OPEN);
    return lnv_platform_show_file_dialog(platform, &d); /* 马上返回；用户选好了，来 LNV_EVENT_FILE_DIALOG */
}

static LnvResult read_chosen(LnvPlatform *platform, const char *uri, LnvStrBuf *out)
{
    char part[4096];
    size_t got = 0u;
    LnvPlatformFile *file = NULL;
    LnvResult r = lnv_platform_file_open_uri(platform, uri, LNV_PLATFORM_FILE_READ, &file);
    if (r != LNV_OK) return r; /* LNV_ERR_BUSY：还在 iCloud 上，已经开始下载，过一会儿再打开 */
    while ((r = lnv_platform_file_read(file, part, sizeof(part), &got)) == LNV_OK && got > 0u) {
        const LnvStr piece = {part, got};
        r = lnv_strbuf_append(out, piece);
        if (r != LNV_OK) break;
    }
    (void)lnv_platform_file_close(file);
    return r;
}

static LnvResult write_chosen(LnvPlatform *platform, const char *uri, const void *data, size_t size)
{
    LnvPlatformFile *file = NULL;
    LnvResult closed, r = lnv_platform_file_open_uri(platform, uri, LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE, &file);
    if (r != LNV_OK) return r;
    r = lnv_platform_file_write(file, data, size, NULL);
    closed = lnv_platform_file_close(file); /* 存没存上，看这一句 */
    return r != LNV_OK ? r : closed;
}

static void on_file_dialog(LnvPlatform *platform, const LnvEvent *event, LnvStrBuf *text)
{
    const LnvFileDialogEventData *d = &event->u.dialog;
    if (d->result != LNV_OK || d->path_count == 0u) return; /* 没有成功，或者用户取消了 */
    if (d->request_id == (uint64_t)ASK_OPEN) (void)read_chosen(platform, d->paths[0], text);
    if (d->request_id == (uint64_t)ASK_SAVE) (void)write_chosen(platform, d->paths[0], text->data, text->len);
}
```

- **`paths` 里的不是路径**：事件带着 `LNV_FILE_DIALOG_FLAG_OPAQUE_URI`，不能拆、不能拼，也不能给 `fopen`。显示给人看的名字用 `lnv_platform_file_display_name` 取。
- **下次启动还要打开**（“最近的文件”）：存 `lnv_platform_file_persist_uri` 给的那段文字，不要存 `paths`。文件改了名、换了文件夹也找得到。
- **关闭时才真的写进用户的文件**，一次写完。中间出错、磁盘满了（`LNV_ERR_NO_SPACE`），旧的文件原样还在。
- **iCloud 上还没下载的**：在界面线程打开返回 `LNV_ERR_BUSY` 并开始下载；在自己的线程里打开会等到下载完。
- 同时只能有一个对话框，第二个返回 `LNV_ERR_BUSY`；选文件夹返回 `LNV_ERR_UNSUPPORTED`。
- Android 上是同一套函数，区别见 [10.5](10-android-app.md)。

**在别的程序里选“用它打开”**（“文件”App、邮件的附件）：`Info.plist` 里写明能打开什么，来的是 `LNV_EVENT_OPEN_FILES`。

```xml
<key>CFBundleDocumentTypes</key>
<array>
    <dict>
        <key>CFBundleTypeName</key>          <string>Text</string>
        <key>CFBundleTypeRole</key>          <string>Editor</string>
        <key>LSHandlerRank</key>             <string>Alternate</string>
        <key>LSItemContentTypes</key>
        <array><string>public.plain-text</string></array>
    </dict>
</array>
<key>LSSupportsOpeningDocumentsInPlace</key>
<true/>
```

- `event->u.open_files.paths` 里的和用户选的文件一样，是一段不能拆的文字：用上面的 `read_chosen`、`write_chosen` 读写，要记住就用 `lnv_platform_file_persist_uri`。
- 程序没有在跑时，是这个文件把它启动的：平台对象建好以后，事件就在队列里。
- `LSSupportsOpeningDocumentsInPlace` 打开的就是用户的那一份；不写的话，系统先拷一份到程序自己的 `Documents/Inbox`，改的是拷贝。
- 自己的网址（`CFBundleURLTypes` 里登记的，比如 `myapp://item/7`）走同一个事件，`paths` 里就是那个网址。它谁都能写，当成不可信的输入来读。

## 8.9 方向、全屏、震动、不许熄屏

```c
LnvPlatformWindow *window = lnv_window_platform((LnvWindow *)my_window_ctx);
LnvPlatform *platform = lnv_app_platform((LnvApp *)my_window_ctx);
(void)lnv_platform_window_set_preferred_orientation(window, LNV_ORIENTATION_LANDSCAPE); /* 看视频时横过来 */
(void)lnv_platform_window_set_fullscreen(window, true);                                 /* 藏起时间和底部的横条 */
(void)lnv_platform_set_keep_awake(platform, LNV_KEEP_AWAKE_DISPLAY);                    /* 放的时候不熄屏 */
(void)lnv_platform_window_trigger_haptic(window, LNV_HAPTIC_SELECTION);                 /* 轻轻一下 */
```

看完要自己改回来：`LNV_ORIENTATION_UNSPECIFIED`、`false`、`LNV_KEEP_AWAKE_OFF`。

- 方向只能是 `Info.plist` 里写了的；没写的返回 `LNV_ERR_UNSUPPORTED`。iPad 分屏时系统可以不照办。
- `LNV_ORIENTATION_LANDSCAPE` 是两个横向里的任何一个，手机已经横着就不翻。
- iPad 没有震动，返回 `LNV_ERR_UNSUPPORTED`，不用理它。用户在系统里关掉震动时返回 `LNV_OK`，只是不震。
- 不许熄屏只在前台有效。`LNV_KEEP_AWAKE_SYSTEM` 返回 `LNV_ERR_UNSUPPORTED`：到了后台还要跑，只有放声音（8.11）。
- `lnv_platform_open_url` 只认 `http`、`https`、`mailto`。

## 8.10 跟着系统设置

深浅、减少动画、提高对比度、减少透明、语言、文字方向都由 `Lunivect::App` 跟着变，和桌面一样。手机上多一样**文字大小**：用户在“设置”里调了，界面里的字整体放大或缩小，控件跟着变高，不用写代码。要自己定，在 `LnvAppDesc.prefs_flags` 里加 `LNV_APP_PREFS_NO_AUTO_FONT_SCALE`，再用 `lnv_ui_set_font_scale`（[第 3 章](03-ui-and-themes.md)）。写死了高度的地方，字放大以后会被切掉：高度交给内容，或者用 `minHeight`。

## 8.11 声音和视频

播放照[第 5 章](05-audio-and-clocks.md)写，下面是手机上多出来的。整段例子在 `examples/device-test/sound.c`，能直接照抄。

**说明用途。** 会话的类别由应用定，放第一个声音以前说一次：

```c
LnvPlatform *platform = lnv_app_platform((LnvApp *)my_window_ctx);
(void)lnv_platform_set_audio_session(platform, LNV_AUDIO_SESSION_PLAYBACK);
```

| 类别 | 用在 | 静音键 | 别的应用在放音乐 | 锁屏、到后台 |
|---|---|---|---|---|
| `LNV_AUDIO_SESSION_PLAYBACK` | 音乐、播客、视频 | 照样有声 | 它停下 | 接着放（要写 `Info.plist`） |
| `LNV_AUDIO_SESSION_AMBIENT` | 游戏音效、按键声 | 没有声 | 一起响 | 停 |
| `LNV_AUDIO_SESSION_RECORD` | 边录边放 | 照样有声 | 它停下 | 接着放（要写 `Info.plist`） |

不说就是系统的默认：静音键管用，别的应用停下，到后台停。`RECORD` 要麦克风，`Info.plist` 里没有 `NSMicrophoneUsageDescription` 时系统会直接结束程序。桌面上这个函数什么都不做，返回 `LNV_OK`，所以不用分平台写。

**后台播放。** `Info.plist` 里加：

```xml
<key>UIBackgroundModes</key>
<array><string>audio</string></array>
```

没有写也不会出错：到后台时声音停，回来从停的地方接着放。写了、类别是 `PLAYBACK`，而且真的在出声，系统才让程序在后台跑；停了几秒以后照样会睡。

在后台没有画面，也没有帧回调，照看播放器用 `lnv_app_set_timer`：取事件、放下一首、告诉锁屏放到哪里了。

**来电、闹钟、拔耳机不用写代码。** `LnvAudioOutput` 自己处理：

| 发生什么 | 声音 | 之后 |
|---|---|---|
| 来电、闹钟、别的应用要放 | 停在原处 | 系统说可以继续时自己接着放；没有说（比如用户去听别的了）就停着，用户按播放再放 |
| 耳机拔掉、蓝牙断开 | 停在原处 | 不会自己从喇叭里响，用户按播放再放 |

要做的只有让按钮跟着变：打开输出时给一个 `on_event`，`LNV_AUDIO_EVENT_DEVICE_DISCONNECTED` 是停了；`LNV_AUDIO_EVENT_DEVICE_SWITCHED` 而且 `value` 是 `LNV_AUDIO_SWITCHED_GOES_ON` 是又放了（别的值只是换了设备，或者还回来但不继续）。它只在 `lnv_audio_output_poll` 里叫。不用 `LnvAudioOutput` 的程序（自己的声音代码）用 `lnv_app_set_audio_suspend_hook`。

**锁屏和控制中心**上的名字、封面、按钮是 `lunivect/media_controls.h`，和 Windows、macOS、Linux 同一套。用户按了那里的按钮，收到 `LNV_EVENT_MEDIA_CONTROL`；来电和拔耳机不走这个事件。

```c
#include "lunivect/app.h"
#include "lunivect/media.h"
#include "lunivect/media_controls.h"

typedef struct Music {
    LnvAudioOutput *output;
    LnvMediaPlayer *player;
    LnvMediaControls *controls;
    bool playing;
} Music;

static void music_tell(Music *m)
{
    LnvMediaTimeline t = lnv_media_timeline_default();
    LnvMediaPosition at;
    if (lnv_media_player_position(m->player, &at) != LNV_OK) return;
    t.position_ns = at.content_ns;
    t.duration_ns = at.duration_ns;
    t.sampled_mono_ns = at.host_time_ns;
    (void)lnv_media_controls_set_state(m->controls, m->playing ? LNV_MEDIA_PLAYBACK_PLAYING : LNV_MEDIA_PLAYBACK_PAUSED,
                                       LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK);
    (void)lnv_media_controls_set_timeline(m->controls, &t);
}

static void music_play(Music *m, bool play)
{
    if ((play ? lnv_media_player_play(m->player) : lnv_media_player_pause(m->player)) == LNV_OK) m->playing = play;
    music_tell(m);
}

/* LnvAudioOutputDesc::on_event：系统停了它，或者又放了 */
static void music_on_audio(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    Music *m = (Music *)user;
    LNV_UNUSED(output);
    if (event->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) m->playing = false;
    if (event->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED && event->value == LNV_AUDIO_SWITCHED_GOES_ON) m->playing = true;
    music_tell(m);
}

/* LnvAppCallbacks::event 里叫它 */
static void music_on_event(Music *m, const LnvEvent *event)
{
    if (event->type != LNV_EVENT_MEDIA_CONTROL) return;
    switch (event->u.media_control.cmd) {
    case LNV_MEDIA_CMD_PLAY: music_play(m, true); break;
    case LNV_MEDIA_CMD_PAUSE: music_play(m, false); break;
    case LNV_MEDIA_CMD_TOGGLE: music_play(m, !m->playing); break;
    case LNV_MEDIA_CMD_SEEK_TO:
        (void)lnv_media_player_seek(m->player, event->u.media_control.position_ns, LNV_MEDIA_SEEK_EXACT);
        music_tell(m);
        break;
    default: break;
    }
}

/* 开始放的时候：lnv_app_set_timer(app, 250 * LNV_NS_PER_MS, music_on_timer, m) */
static void music_on_timer(LnvApp *app, int64_t now_ns, void *user)
{
    Music *m = (Music *)user;
    LnvMediaPlayerEvent event;
    LNV_UNUSED(app);
    LNV_UNUSED(now_ns);
    (void)lnv_audio_output_poll(m->output);
    while (lnv_media_player_poll_event(m->player, &event)) {
        if (event.type == LNV_MEDIA_EVENT_ENDED) music_play(m, false);       /* 或者放下一首 */
    }
}
```

**视频**用系统的硬件解码，画面直接是 Metal 贴图，不经过 CPU，10 位的 HEVC 也是。到后台时系统会收走解码器，回来时播放器自己重建，跳过错过的画面，跟上声音。所以有声音的视频到后台可以接着响；没有声音的，收到 `LNV_EVENT_DID_ENTER_BACKGROUND` 时自己 `lnv_media_player_pause`，不然回来时已经放过去了。不要在后台取画面（`lnv_media_player_acquire_frame`）：放在帧回调里就不会，那时没有帧。

放完、停了几秒以后，声音设备自己关掉省电；别的应用的音乐要等最后一个 `LnvAudioOutput` 关掉才会回来，所以很久不放声音时把它关掉。

## 8.12 旁白（VoiceOver）

不用接任何东西：窗口里的内置控件旁白都能读、能按、能调。界面里要写的（图标按钮的名字、标题、会自己变的字）和别的系统一样，见 [3.6](03-ui-and-themes.md)。iOS 上多知道几样：

- **两指搓一下**是“返回”：和安卓的返回键、键盘的 `Esc` 走同一条路，先关最上面的菜单或对话框；没有开着的，而应用叫过 `lnv_app_set_has_back_stack(app, true)`，应用就收到 `LNV_EVENT_BACK_REQUESTED`。两样都没有时旁白会响一声，说明没有东西可退。
- **三指翻页**翻列表和滚动区，念“第 3 页，共 10 页”。列表只建看得见的行，旁白仍然能一直划到最后一行。
- 输入框在编辑时能逐字念、用转子移动光标，和系统自己的一样。
- iOS 15 到 17 上，手指摸到不是对话框的浮层（提示、下拉列表）时，念的可能是它下面的控件；一项一项地划不受影响。iOS 18 起没有这个问题。
