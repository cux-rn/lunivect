2026-12-26 · 负责人：节拍检测和代码编辑器的文本存储删掉；以后不主动加和界面无关的功能

负责人问已经做好的非视觉功能有哪些，“怕我们多管闲事”。清点以后，框架自己不用、也只有少数软件用得上的有两样，负责人决定都删掉。

| 删掉的 | 为什么 |
|---|---|
| 节拍检测：`lnv_audio_bpm_detect`、`LnvAudioBpmResult`（`src/audio/analysis/analysis_bpm.c`） | 只有音游和 DJ 软件用得上 |
| 代码编辑器的文本存储：`src/ext/code_editor_buf.*`，连同只为那批控件留的空壳 `lnv_ext_register_all`、`lunivect/ext/ext.h`、`LNV_ENABLE_EXT`、`Lunivect::Ext` | 编辑器由软件自己写（`2026-12-26-software-features-out-of-1.0.md`），留着没有人用 |

两样都是 `@stability experimental`，没有发布过。要用时从提交 `e15fee4e9` 里取。`Lunivect::Ext::ModelImport`（3D 模型导入）是另一个库，不动。

**以后的规矩**

- 设置、撤销、文件监视、复制和删除目录、`.lnvpak`、3D 模型导入留着，只修错误，不再加功能。
- 正在做的拖放做完以后，和界面无关的功能不再主动加，等负责人的哪个软件真的要用时再做。
- 按这条挪出 1.0 的（Claude 定，负责人可以改回来）：
  - `T5-REF-07` 剩下的 Wayland 全局热键、托盘点击；
  - `T5-REF-12` 里的 Unicode 规范化，文字在中间省略留下；
  - `T5-REF-14` 苹果系统上音频线程的调度。
- 判断的办法：框架自己用到，或者几乎每种软件都要、而且各系统写法不同，才算地基。
