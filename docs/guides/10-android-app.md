# 10. 从零开始做一个安卓程序

这一章从空文件夹做到能装上手机的程序：一个标题、一个输入框、一个按钮，按了写出“Hello, 名字!”。后面三节在它上面加：打开用户选的文件、锁屏以后接着放音乐、问用户要权限。

做完的样子在 [`examples/android-app/`](../../examples/android-app/)：一个工程，三个程序 `hello`、`player`、`permission`。这一章里的代码就是从那里抄出来的，在 Android 13 和 16 的真机上跑过。

程序最低支持 Android 8.0（API 26）。图形先用 Vulkan，不够新的设备自动换成 OpenGL ES 3.0。

要装的东西：

- **Android Studio**，或者只要它的命令行工具；JDK 17 或更新。
- 在 **SDK Manager** 里：`Android 14 (API 34)` 平台、`NDK (Side by side) 30.0.16248370`、`CMake 3.22.1`。

## 10.1 做出安装包

Lunivect 给安卓的是一个 AAR，里面有编好的库（`arm64-v8a` 给手机，`x86_64` 给电脑上的模拟器）、头文件，和几个 Java 类。

现在还没有发布下载，自己做一次。要 Python 3.10、CMake、Ninja，环境变量 `ANDROID_NDK_HOME` 指向上面的 NDK：

```sh
cmake --preset android-package-arm64  && cmake --build --preset android-package-arm64
cmake --preset android-package-x86_64 && cmake --build --preset android-package-x86_64
python tools/android/package_aar.py --arm64 build/android-package-arm64 --x86-64 build/android-package-x86_64 --out dist/lunivect.aar
```

最后一步要编 Java，用到 AndroidX 的几个包。它从 Gradle 的缓存里找；没有时会说缺哪一个，先用 Android Studio 打开 `examples/android-hello` 编一次就有了。

## 10.2 建工程

```
MyApp/
  settings.gradle
  build.gradle
  gradle.properties
  gradle/wrapper/gradle-wrapper.properties
  libs/lunivect.aar                       10.1 做出来的
  hello/
    build.gradle
    src/main/AndroidManifest.xml
    src/main/res/values/themes.xml
    src/main/cpp/CMakeLists.txt
    src/main/cpp/main.c
```

不用写 Java。下面是每个文件的全部内容。

`settings.gradle`：

```groovy
pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}
dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}
rootProject.name = 'LunivectAndroidApp'
include ':hello'
include ':player'
include ':permission'
```

只有一个程序时，后两行 `include` 删掉。

`build.gradle`：

```groovy
plugins {
    id 'com.android.application' version '8.2.1' apply false
}
```

`gradle.properties`：

```properties
org.gradle.jvmargs=-Xmx2048m -Dfile.encoding=UTF-8
android.useAndroidX=true
android.nonTransitiveRClass=true
```

`gradle/wrapper/gradle-wrapper.properties`，说用哪个版本的 Gradle：

```properties
distributionBase=GRADLE_USER_HOME
distributionPath=wrapper/dists
distributionUrl=https\://services.gradle.org/distributions/gradle-8.9-bin.zip
zipStoreBase=GRADLE_USER_HOME
zipStorePath=wrapper/dists
```

`hello/build.gradle`：

```groovy
plugins {
    id 'com.android.application'
}

android {
    namespace 'org.lunivect.example.hello'
    compileSdk 34
    ndkVersion '30.0.16248370'

    defaultConfig {
        applicationId 'org.lunivect.example.hello'
        minSdk 26
        targetSdk 34
        versionCode 1
        versionName '1.0'
        ndk {
            abiFilters 'arm64-v8a', 'x86_64'
        }
        externalNativeBuild {
            cmake {
                arguments '-DANDROID_STL=c++_static'
            }
        }
    }

    buildFeatures {
        prefab true
    }

    buildTypes {
        release {
            minifyEnabled true
            proguardFiles getDefaultProguardFile('proguard-android-optimize.txt')
            signingConfig signingConfigs.debug      // to try it; for a shop use a key of your own
        }
    }

    packagingOptions {
        jniLibs {
            useLegacyPackaging = true               // Android Gradle Plugin 8.5.1 and later: leave this out
        }
    }

    externalNativeBuild {
        cmake {
            path file('src/main/cpp/CMakeLists.txt')
        }
    }
}

dependencies {
    implementation files('../libs/lunivect.aar')
    implementation 'androidx.appcompat:appcompat:1.6.1'
    implementation 'androidx.core:core:1.9.0'
    implementation 'androidx.annotation:annotation:1.3.0'
}
```

- `prefab true` 让 CMake 找得到 AAR 里的库。
- 入口那一小块是 C++ 写的，用 `c++_static`。Lunivect 1.0 不支持 `c++_shared`，换成它安装包还会大 0.4 MB。
- 不要再加 `androidx.games:games-activity`：AAR 里已经有一份 `GameActivity`，两份会撞上。
- `useLegacyPackaging = true` 是因为 Android Gradle Plugin 8.5.1 以前的版本不会把库按 16 KB 对齐放进安装包。用 8.5.1 或更新时删掉这一段。

`hello/src/main/AndroidManifest.xml`：

```xml
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android">
    <application
        android:label="Hello Lunivect"
        android:enableOnBackInvokedCallback="true"
        android:theme="@style/App">
        <activity
            android:name="org.lunivect.app.LnvActivity"
            android:exported="true"
            android:launchMode="singleTask"
            android:configChanges="orientation|screenSize|smallestScreenSize|screenLayout|uiMode|density|fontScale|fontWeightAdjustment|locale|layoutDirection|colorMode|keyboard|keyboardHidden|navigation">
            <meta-data
                android:name="android.app.lib_name"
                android:value="hello" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
```

- `android.app.lib_name` 是下面 CMake 里库的名字。`LnvActivity` 继承 `GameActivity`，自动加载它，并把系统的启动画面留到第一帧画出来再收起，避免闪黑。自己写 `GameActivity` 子类时改继承 `LnvActivity`，或者在 `onCreate` 里调一次 `LnvFirstFrame.hold(this)`；直接用 `GameActivity` 照旧能跑。
- `configChanges` 那一长串不要删：少一个，转个方向、改个字号，系统就会把窗口拆了重建。

`hello/src/main/res/values/themes.xml`，让状态栏和底部的横条跟窗口一个颜色，深浅都跟着系统：

```xml
<?xml version="1.0" encoding="utf-8"?>
<resources>
    <!-- The bars of the system look like the window between them, by day and by night. -->
    <style name="App" parent="Theme.AppCompat.DayNight.NoActionBar">
        <item name="android:statusBarColor">?android:attr/colorBackground</item>
        <item name="android:navigationBarColor">?android:attr/colorBackground</item>
        <item name="android:windowLightStatusBar">?attr/isLightTheme</item>
    </style>
</resources>
```

`parent` 要用 `Theme.AppCompat` 开头的，不然打开就退出。

`hello/src/main/cpp/CMakeLists.txt`：

```cmake
cmake_minimum_required(VERSION 3.22)
project(hello C CXX)

find_package(lunivect REQUIRED CONFIG)

add_library(hello SHARED main.c)
set_target_properties(hello PROPERTIES C_STANDARD 17 LINKER_LANGUAGE CXX)
target_link_libraries(hello PRIVATE lunivect::lunivect lunivect::lunivect_android_entry android log m)
# Java looks for these two by name, and nothing in main.c calls them.
target_link_options(hello PRIVATE
    "-Wl,-u,GameActivity_onCreate"
    "-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode"
    "-Wl,-z,max-page-size=16384")
```

`LINKER_LANGUAGE CXX` 和 `project` 里的 `CXX` 不能少，程序自己是 C 写的也一样。

## 10.3 程序

`hello/src/main/cpp/main.c`，全部代码：

```c
#include "lunivect/app.h"
#include "lunivect/platform_android.h"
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
    (void)snprintf(text, sizeof(text), "Hello, %s!", name != NULL && name[0] != '\0' ? name : "world");
    (void)lnv_node_set_string(ui, g_answer, LNV_PROP_TEXT, text);
}

static LnvResult make_page(LnvUi *ui)
{
    LnvNode page = {0u}, title = {0u}, button = {0u};
    LnvValue around = lnv_value_thickness(lnv_thickness_all(24.0f));
    /* A widget has to be registered before it is made. */
    LnvResult r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);

    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &g_name);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &button);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &g_answer);
    if (r != LNV_OK) return r;

    (void)lnv_node_set(ui, page, LNV_PROP_PADDING, &around);
    (void)lnv_node_set_float(ui, page, LNV_PROP_GAP, 16.0f);
    (void)lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect on Android");
    (void)lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28.0f);
    (void)lnv_node_set_string(ui, g_name, LNV_PROP_PLACEHOLDER, "Your name");
    (void)lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello");
    r = lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, on_hello, NULL, NULL);

    if (r == LNV_OK) r = lnv_node_append(ui, page, title);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_name);
    if (r == LNV_OK) r = lnv_node_append(ui, page, button);
    if (r == LNV_OK) r = lnv_node_append(ui, page, g_answer);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    return r;
}

/* This is main() on Android, on a thread of its own. When the activity is closed, lnv_app_run returns; opened again, this may be called a
 * second time in the same process, so nothing may be left behind. */
void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *window = NULL;
    LnvAppDesc about = lnv_app_desc_default();
    LnvWindowDesc win = lnv_window_desc_default();
    LnvResult r = lnv_context_create(NULL, &ctx);
    (void)game_activity;
    (void)saved_state;
    (void)saved_state_size;

    if (r == LNV_OK) r = lnv_app_create(ctx, &about, &app);
    win.ui = true;                          /* the window draws an interface by itself */
    if (r == LNV_OK) r = lnv_window_create(app, &win, &window);
    if (r == LNV_OK) r = make_page(lnv_window_ui(window));
    if (r == LNV_OK) (void)lnv_app_run(app);

    lnv_window_destroy(window);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
```

- 入口是 `lnv_android_main`，不是 `main`。它在自己的线程上跑，不是 Java 的主线程，所以里面可以慢慢来，不会“应用无响应”。
- **控件用以前要登记**，不登记就建不出来（日志里写着 `widget class … is not registered`）。
- 用户按返回键退出时 `lnv_app_run` 返回。再打开时可能还是同一个进程，`lnv_android_main` 又被叫一次，所以要收拾干净，静态变量不能当成零。
- 刘海、键盘、转方向、深浅主题、系统的字号、读屏（TalkBack）都不用管，界面自己跟着变。到后台和回来的事件、安全区、方向、震动、不许熄屏，和 iOS 是同一套函数，见 [8.2](08-ios.md)、[8.3](08-ios.md)、[8.9](08-ios.md)；震动要在清单里写 `VIBRATE` 权限（10.7）。

## 10.4 装到手机上

1. 手机上：**设置 → 关于手机**，连点“版本号”七下，打开开发者选项；在 **开发者选项** 里打开 **USB 调试**。小米还要打开 **USB 安装**。
2. 接上电脑，手机上点“允许”。
3. Android Studio 里 **Open** 选 `MyApp` 文件夹，等它同步完，选中 `hello` 和手机，按 **Run**。

用命令行：

```sh
gradle :hello:assembleRelease
adb install hello/build/outputs/apk/release/hello-release.apk
adb shell am start -n org.lunivect.example.hello/org.lunivect.app.LnvActivity
adb logcat -s Lunivect AndroidRuntime      # 出错时看这里
```

Lunivect 的警告和错误在日志里，标签是 `Lunivect`。

## 10.5 打开文件

安卓的程序只能打开用户亲手选的文件，**不用写任何权限**。`examples/android-app/player` 从这里开始。叫出系统的选文件窗口：

```c
static void on_choose(LnvUi *ui, LnvUiEvent *event, void *user)
{
    static const LnvFileDialogFilter kinds[] = {{"Music", "mp3;m4a;flac;ogg;wav"}};
    Player *p = (Player *)user;
    LnvFileDialogDesc d = lnv_file_dialog_desc_default();
    (void)ui;
    (void)event;
    d.parent = p->window;
    d.filters = kinds;
    d.filter_count = 1u;
    (void)lnv_platform_show_file_dialog(p->platform, &d);     /* returns at once; then comes LNV_EVENT_FILE_DIALOG */
}
```

选好了来 `LNV_EVENT_FILE_DIALOG`（见 10.6 的 `on_event`）。给的是 `content:` 开头的地址，不是路径，不能给 `fopen`，要用 `lnv_platform_file_*` 读。播放器要一组读文件的函数：

```c
/* What the user has chosen is no path: the player reads it through these. */
static int64_t file_read(void *user, void *out, size_t bytes)
{
    size_t got = 0u;
    return lnv_platform_file_read((LnvPlatformFile *)user, out, bytes, &got) == LNV_OK ? (int64_t)got : -1;
}

static int64_t file_seek(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    const LnvSeekOrigin from = origin == LNV_MEDIA_SEEK_SET ? LNV_SEEK_SET : origin == LNV_MEDIA_SEEK_CUR ? LNV_SEEK_CUR : LNV_SEEK_END;
    uint64_t at = 0u;
    return lnv_platform_file_seek((LnvPlatformFile *)user, offset, from, &at) == LNV_OK ? (int64_t)at : -1;
}

static int64_t file_tell(void *user) { return file_seek(user, 0, LNV_MEDIA_SEEK_CUR); }

static int64_t file_total(void *user)
{
    uint64_t size = 0u;
    return lnv_platform_file_size((LnvPlatformFile *)user, &size) == LNV_OK ? (int64_t)size : -1;
}

static void file_close(void *user) { (void)lnv_platform_file_close((LnvPlatformFile *)user); }
```

打开它，开始放：

```c
/* LNV_ERR_BUSY: it comes from the network, and the timer asks again. */
static LnvResult open_wanted(Player *p)
{
    LnvMediaReader reader;
    LnvMediaMetadata about = lnv_media_metadata_default();
    LnvMediaSource *source = NULL;
    LnvPlatformFile *file = NULL;
    LnvStrBuf name;
    LnvResult r = lnv_platform_file_open_uri(p->platform, p->wanted.data, LNV_PLATFORM_FILE_READ, &file);
    if (r != LNV_OK) return r;

    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.read = file_read;
    reader.seek = file_seek;
    reader.tell = file_tell;
    reader.total_size = file_total;
    reader.close = file_close;
    reader.user = file;
    r = lnv_media_source_open_reader(p->ctx, &reader, NULL, &source);
    if (r != LNV_OK) {
        (void)lnv_platform_file_close(file);
        return r;
    }
    r = open_sound(p);
    if (r == LNV_OK) r = lnv_media_player_open(p->player, source);
    if (r != LNV_OK) {
        lnv_media_source_destroy(source);
        p->playing = false;
        return r;
    }
    lnv_media_source_destroy(p->source);    /* the one before */
    p->source = source;

    lnv_strbuf_init(&name, lnv_context_allocator(p->ctx));
    if (lnv_platform_file_display_name(p->platform, p->wanted.data, &name) == LNV_OK) say(p, name.data);
    about.title = name.data;
    if (p->controls != NULL) (void)lnv_media_controls_set_metadata(p->controls, &about);
    lnv_strbuf_destroy(&name);
    play(p, true);
    return LNV_OK;
}

static void try_wanted(Player *p)
{
    LnvResult r;
    if (p->wanted.len == 0u) return;
    r = open_wanted(p);
    if (r == LNV_ERR_BUSY) {
        say(p, "Fetching it ...");
        return;
    }
    if (r != LNV_OK) say(p, lnv_result_name(r));
    lnv_strbuf_clear(&p->wanted);
}

static void want(Player *p, const char *uri)
{
    lnv_strbuf_clear(&p->wanted);
    if (lnv_strbuf_append_cstr(&p->wanted, uri) == LNV_OK) try_wanted(p);
}
```

- **`LNV_ERR_BUSY` 不是错误**：文件在网盘上，还在下载。过一会儿再试，这里由 `on_timer` 每 250 毫秒试一次。在自己的线程里打开就一直等到下载完。
- **下次启动还要打开**（“最近的文件”）：存 `lnv_platform_file_persist_uri` 给的那段文字，不要存事件里的地址，那个地址在程序结束后就没有权限了。
- **存文件**：对话框的 `kind` 用 `LNV_FILE_DIALOG_SAVE`，再用 `LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE` 打开。安卓上写到一半失败，旧内容已经没了，重要的东西先写在自己的文件夹里。
- 选文件夹（`LNV_FILE_DIALOG_FOLDER`）返回 `LNV_ERR_UNSUPPORTED`。

**在别的程序里选“用它打开”**：清单的 `<activity>` 里加一段，来的是 `LNV_EVENT_OPEN_FILES`：

```xml
<intent-filter>
    <action android:name="android.intent.action.VIEW" />
    <category android:name="android.intent.category.DEFAULT" />
    <data android:scheme="content" android:mimeType="audio/*" />
</intent-filter>
```

自己的文件（设置、缓存）用 `lnv_platform_android_app_data_dir` 给的文件夹，那里可以用普通的路径。

## 10.6 锁屏以后接着放

默认到后台以后，声音过一会儿会被系统停掉。要接着放，做三件事。

**一、清单里声明服务和两个权限**，`<uses-permission>` 在 `<application>` 外面，`<service>` 在里面：

```xml
<uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
<uses-permission android:name="android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK" />
```

```xml
<service
    android:name="org.lunivect.platform.LnvMediaPlaybackService"
    android:foregroundServiceType="mediaPlayback"
    android:exported="false" />
```

**二、说明声音的用途，建锁屏上的控件**，`enable_bg_audio` 设成 `true`：

```c
static void close_sound(Player *p)
{
    lnv_media_controls_destroy(p->controls);
    lnv_media_player_destroy(p->player);    /* before the source that it plays, and before the output */
    lnv_media_source_destroy(p->source);
    lnv_audio_output_close(p->output);
    lnv_audio_engine_destroy(p->engine);
    p->controls = NULL;
    p->player = NULL;
    p->source = NULL;
    p->output = NULL;
    p->engine = NULL;
}

static LnvResult open_sound(Player *p)
{
    LnvAudioEngineDesc engine = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc output = lnv_audio_output_desc_default();
    LnvMediaPlayerDesc player = lnv_media_player_desc_default();
    LnvMediaControlsDesc controls = lnv_media_controls_desc_default();
    LnvResult r;
    if (p->player != NULL) return LNV_OK;
    (void)lnv_platform_set_audio_session(p->platform, LNV_AUDIO_SESSION_PLAYBACK);
    r = lnv_audio_engine_create(p->ctx, &engine, &p->engine);
    output.on_event = on_audio;
    output.user = p;
    if (r == LNV_OK) r = lnv_audio_output_open(p->engine, &output, &p->output);
    player.audio_output = p->output;
    if (r == LNV_OK) r = lnv_media_player_create(p->ctx, &player, &p->player);
    if (r != LNV_OK) {
        close_sound(p);                     /* the next file tries again from the start */
        return r;
    }
    controls.app_id = "org.lunivect.example.player";
    controls.display_name = "Lunivect Player";
    controls.enable_bg_audio = true;        /* with LnvMediaPlaybackService in the manifest */
    if (lnv_media_controls_create(p->platform, p->window, &controls, &p->controls) != LNV_OK) p->controls = NULL;
    return LNV_OK;
}
```

**三、放和停的时候告诉系统**，锁屏、通知和耳机上的按钮才对得上：

```c
static void show(Player *p)
{
    LnvMediaTimeline t = lnv_media_timeline_default();
    LnvMediaPosition at;
    (void)lnv_node_set_string(p->ui, p->button, LNV_PROP_TEXT, p->playing ? "Pause" : "Play");
    if (p->controls == NULL || lnv_media_player_position(p->player, &at) != LNV_OK) return;
    t.position_ns = at.content_ns;
    t.duration_ns = at.duration_ns;
    t.sampled_mono_ns = at.host_time_ns;
    (void)lnv_media_controls_set_state(p->controls, p->playing ? LNV_MEDIA_PLAYBACK_PLAYING : LNV_MEDIA_PLAYBACK_PAUSED,
                                       LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK);
    (void)lnv_media_controls_set_timeline(p->controls, &t);
}

static void play(Player *p, bool on)
{
    if (p->source == NULL) return;
    if ((on ? lnv_media_player_play(p->player) : lnv_media_player_pause(p->player)) == LNV_OK) p->playing = on;
    show(p);
}
```

用户在锁屏上按了什么，来 `LNV_EVENT_MEDIA_CONTROL`。锁屏时没有画面，也没有帧回调，照看播放器用 `lnv_app_set_timer`：

```c
static bool on_event(void *user, LnvApp *app, const LnvEvent *event)
{
    Player *p = (Player *)user;
    (void)app;
    if (event->type == LNV_EVENT_FILE_DIALOG) {
        if (event->u.dialog.result == LNV_OK && event->u.dialog.path_count != 0u) want(p, event->u.dialog.paths[0]);
    } else if (event->type == LNV_EVENT_OPEN_FILES) {         /* "Open with" in another program */
        if (event->u.open_files.count != 0u) want(p, event->u.open_files.paths[0]);
    } else if (event->type == LNV_EVENT_MEDIA_CONTROL) {      /* the lock screen, the headphones */
        switch (event->u.media_control.cmd) {
        case LNV_MEDIA_CMD_PLAY: play(p, true); break;
        case LNV_MEDIA_CMD_PAUSE: play(p, false); break;
        case LNV_MEDIA_CMD_TOGGLE: play(p, !p->playing); break;
        case LNV_MEDIA_CMD_SEEK_TO:
            if (p->source != NULL) (void)lnv_media_player_seek(p->player, event->u.media_control.position_ns, LNV_MEDIA_SEEK_EXACT);
            show(p);
            break;
        default: break;
        }
    }
    return false;                           /* and what the application does by itself */
}

/* Also while the screen is locked, when nothing is drawn. */
static void on_timer(LnvApp *app, int64_t now_ns, void *user)
{
    Player *p = (Player *)user;
    LnvMediaPlayerEvent event;
    (void)app;
    (void)now_ns;
    try_wanted(p);
    if (p->output != NULL) (void)lnv_audio_output_poll(p->output);
    while (p->player != NULL && lnv_media_player_poll_event(p->player, &event)) {
        if (event.type == LNV_MEDIA_EVENT_ENDED) play(p, false);
    }
}
```

**来电、闹钟、别的程序要放、拔耳机不用写代码**，声音自己停、自己接着放。只有按钮要跟着变：

```c
/* A call has stopped it, or it goes on after the call; or the headphones were pulled out. */
static void on_audio(LnvAudioOutput *output, const LnvAudioEvent *event, void *user)
{
    Player *p = (Player *)user;
    (void)output;
    if (event->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) p->playing = false;
    else if (event->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED && event->value == LNV_AUDIO_SWITCHED_GOES_ON) p->playing = true;
    else return;
    show(p);
}
```

- 正在放时服务在前台，系统不会结束程序；停了十分钟以后放手，之后系统可以随时收走。
- 锁屏上的歌名和按钮不需要通知权限。
- 不放声音的程序不要写那个服务和权限：上架时要说明为什么用。

## 10.7 权限

Lunivect 自己不要任何权限，AAR 的清单里一条也没有。用到什么写什么：

| 用到的 | 清单里写 | 要不要问用户 |
|---|---|---|
| 窗口、界面、声音、视频、剪贴板、选文件、打开网页 | 不用写 | 不用 |
| 震动 `lnv_platform_window_trigger_haptic` | `android.permission.VIBRATE` | 不用 |
| 锁屏以后接着放 | 10.6 的两条 | 不用 |
| 你自己的代码联网 | `android.permission.INTERNET` | 不用 |
| 麦克风、相机、定位、发通知 | 各自的那一条 | **要问** |

要问用户的，Lunivect 不替你问。这时需要写一小段 Java。完整的例子是 `examples/android-app/permission`，问的是麦克风。`src/main/java/org/lunivect/example/permission/MainActivity.java`：

```java
package org.lunivect.example.permission;

import android.Manifest;
import android.content.pm.PackageManager;

import org.lunivect.app.LnvActivity;

/** What only Java can ask the system for. main.c calls allowed() and ask(). */
public final class MainActivity extends LnvActivity {
    /** From any thread. */
    @androidx.annotation.Keep
    boolean allowed() {
        return checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    /** From any thread. The system shows its question, or nothing if the user has said "never". */
    @androidx.annotation.Keep
    void ask() {
        runOnUiThread(() -> requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, 1));
    }
}
```

清单里 `android:name` 改成 `.MainActivity`，再写上 `<uses-permission android:name="android.permission.RECORD_AUDIO" />`。`lnv_android_main` 收到的 `game_activity` 就是这个 Activity，头文件 `<game-activity/GameActivity.h>` 在 AAR 里。C 这边从它叫那两个函数：

```c
typedef struct Page {
    const GameActivity *activity;           /* lives until lnv_android_main has returned */
    LnvUi *ui;
    LnvNode said;
} Page;

/* Calls a method of MainActivity, on the thread of Lunivect. */
static bool call(const Page *p, const char *method, bool answers)
{
    JavaVM *vm = p->activity->vm;
    JNIEnv *env = NULL;
    const bool attach = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK;
    bool yes = false;
    jclass c;
    jmethodID m;
    if (attach && (*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return false;
    c = (*env)->GetObjectClass(env, p->activity->javaGameActivity);
    m = (*env)->GetMethodID(env, c, method, answers ? "()Z" : "()V");
    if (m != NULL && answers) yes = (*env)->CallBooleanMethod(env, p->activity->javaGameActivity, m) == JNI_TRUE;
    else if (m != NULL) (*env)->CallVoidMethod(env, p->activity->javaGameActivity, m);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
        yes = false;
    }
    (*env)->DeleteLocalRef(env, c);
    if (attach) (void)(*vm)->DetachCurrentThread(vm);    /* a thread may not end while it is attached */
    return yes;
}
```

问的窗口出来时我们的窗口失去焦点，用户答完又得到焦点，那时再看一次就行，不用等回调：

```c
static void show(Page *p)
{
    (void)lnv_node_set_string(p->ui, p->said, LNV_PROP_TEXT, call(p, "allowed", true) ? "The microphone may be used." : "The microphone may not be used.");
}

static void on_ask(LnvUi *ui, LnvUiEvent *event, void *user)
{
    (void)ui;
    (void)event;
    (void)call((const Page *)user, "ask", false);
}

/* The question of the system takes the focus away, and gives it back with the answer. Coming back from the settings is the same. */
static bool on_event(void *user, LnvApp *app, const LnvEvent *event)
{
    Page *p = (Page *)user;
    (void)app;
    if (event->type == LNV_EVENT_WINDOW_FOCUS_GAINED && p->ui != NULL) show(p);
    return false;
}
```

- `call` 在 Lunivect 的线程上，它平时不连着 Java：自己连上的，用完自己断开，不然线程结束时系统可以结束整个程序。不是自己连的不要断。
- 不要把 Activity 存进全局变量：关掉又马上打开时，新的会比旧的线程结束得早。Java 里要改界面时用 `lnv_ui_post`。
- `@Keep` 不能少：打发布包时没人叫的 Java 函数会被删掉，它看不见 C 在叫。
- 用户说过“不再询问”以后系统不再弹窗，只能请他们去设置里改。

要用 Lunivect 没有包的系统功能，都是这个写法。

## 10.8 体积

`hello` 的发布版 APK：

| | 大小 |
|---|---:|
| 只有 `arm64-v8a`（`abiFilters` 里删掉 `'x86_64'`） | **5.3 MB** |
| 照上面写的，多一份给模拟器的 `x86_64` | 10.0 MB |

5.3 MB 里 `liblunivect.so` 占 4.4 MB（装到手机上是 9.7 MB），你自己的代码和入口不到 0.1 MB，Java 和资源约 0.7 MB。

AAR 里是整个 Lunivect，用不到的部分也在。上架用 App Bundle（10.9），商店只把一种处理器的那份发给手机。想更小，直接编源码（10.10）。

## 10.9 发布

1. 用自己的钥匙签名：Android Studio 的 **Build → Generate Signed App Bundle or APK**。例子里 `signingConfig signingConfigs.debug` 只为了能直接装，要删掉。
2. `applicationId` 换成你自己的，上架以后不能再改。
3. `minifyEnabled true` 可以放心开：哪些 Java 类不能删，AAR 里带着规则。
4. Android 15 起有的手机内存页是 16 KB，商店要求库按 16 KB 对齐。Lunivect 的已经对齐，你自己的由 `-Wl,-z,max-page-size=16384` 对齐。检查：

   ```sh
   python tools/android/check_16k_alignment.py hello/build/outputs/apk/release/hello-release.apk
   ```
5. 缓存文件夹里会有一个 `lunivect/pipelines.bin`：显卡驱动编好的东西，下次启动少等几十毫秒（只在用 Vulkan 的设备上）。系统或者用户删了它没有关系，坏了、换了系统也会自己重做。

## 10.10 不用 AAR，直接编源码

已经有 CMake 工程的，把 Lunivect 的源码用 `add_subdirectory` 加进来，链接 `Lunivect::App`、`Lunivect::UI`、`Lunivect::AndroidEntry`、`lnv_agdk`。好处是没用到的函数不进安装包（10.8 的表）。Java 那几个类也要加进工程：`java.srcDirs` 里写 `src/platform/android/java`，再 `apply from: '<Lunivect>/tools/android/agdk_java.gradle'`。照抄 [`examples/android-hello/`](../../examples/android-hello/)。

要开 `minifyEnabled true` 的，自己写一份规则（AAR 里带着，直接编源码没有）。少了它，发布版一打开就崩，日志里是 `Unable to find method getWindowInsets`：

```
-keep class org.lunivect.** { *; }
-keep class com.google.androidgamesdk.** { *; }
-keep class androidx.core.graphics.Insets { *; }
-keep class androidx.core.view.WindowInsetsCompat$Type { *; }
-dontwarn com.google.androidgamesdk.**
```

剪贴板里放图片还要在清单里写一个 `provider`（AAR 自己带着）：

```xml
<provider
    android:name="org.lunivect.platform.LnvClipProvider"
    android:authorities="${applicationId}.lunivect.clip"
    android:exported="false"
    android:grantUriPermissions="true" />
```

## 10.11 出错时

| 看到的 | 原因 |
|---|---|
| Gradle：`Failed to transform lunivect.aar` | `libs/lunivect.aar` 不在 |
| CMake：`Could not find a package configuration file provided by "lunivect"` | `build.gradle` 里没有 `prefab true` |
| Gradle：`Expected output file at … libhello.so for target hello but there was none` | CMake 的 `project` 里少了 `CXX` |
| `Duplicate class com.google.androidgamesdk…` | 又加了 `androidx.games:games-activity`，删掉 |
| 打开就退出，日志有 `You need to use a Theme.AppCompat theme` | 清单里的主题不对 |
| 打开就退出，日志有 `unable to find native library lib….so` | `android.app.lib_name` 和 CMake 里库的名字不一样 |
| 打开就退出，日志有 `No implementation found for … initializeNativeCode` | CMake 里少了 `-Wl,-u,…` 那两行 |
| 打开后马上回到桌面，日志里只有 `Lunivect` 的错误 | `lnv_android_main` 返回了：上面那一行就是原因。常见的是控件没有登记 |
| 日志有 `the program has no class org.lunivect…` | 自己编源码时没有加 Java 类（10.10） |
| 锁屏几分钟以后声音停了 | 清单里没有 10.6 的服务，或者 `enable_bg_audio` 没有设 |
| 转个方向，输入的字没了 | `configChanges` 少写了 |
