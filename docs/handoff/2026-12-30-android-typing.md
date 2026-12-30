# 2026-12-30 Android 的打字：在真机上过一遍（T7-IOS-01 的前置检查）

软键盘的文字镜像搬成 Android 和 iOS 共用的一份以后（KI-2261），在 Android 平板上模拟输入法打字，查出三个以前就有的错，都已修：

| 编号 | 现象 | 在哪一层 |
|---|---|---|
| KI-2258 | 应用用 `lnv_text_area_set_text` 改写正在输入的多行文本框后，再打的字插错地方或重复 | UI，iOS 也会中 |
| KI-2259 | 打字时换文本框，后一个的内容可能整个被前一个的替换掉 | Android 后端 |
| KI-2290 | 超过 3 KB 的文字里一直打字会丢几个字 | UI，iOS 也会中 |

## 怎么测的

`tools/android/ime_probe.py`，用法写在 `docs/architecture/12-build-test-release.md`。例子程序 `examples/android-hello` 带上 `ime_probe` 才会跑，平常不受影响。

- Android 13 平板（Adreno 650）：113 项加没有镜像的 1 项，连续四遍全对。去掉 KI-2259 的改动，113 项里错 37 项。
- Android 16 手机：未测试。它的屏幕一亮就被别的程序关掉，要有人在手机前面。
- 桌面：`ui.` 1761 项、`mobile.` 19 项、`platform.host.` 67 项全过（Windows，Clang）。

## 留意

- 输入法手里的一段文字换掉的那一瞬间（一帧左右），正好按下的那个字仍会丢。只在长文字里、停手半秒以后才会发生，没有另外处理。
- iOS 的后端和界面在同一个线程上，KI-2259 的情形应当不存在；接好以后用同样的步骤在模拟器里直接调 `UITextInput` 的方法验证。
