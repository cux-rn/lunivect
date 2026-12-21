# 交接：T7-AND-01 Part 6 — Android 双 ABI Prefab v2 AAR 打包器

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part6-prefab-aar`（基线 `origin/main` `fc997a2b9`，本地提交；待审 PR 6/6 满额，暂未开 PR）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §10.1 第 6 项（Accepted）
- **状态**：`implemented (dual-ABI cross-build & 16 KB gate verified; Gradle consumer & x86_64 emulator untested)`

## 1. 改动范围

- `tools/android/package_aar.py`（新增，纯 Python 零外部依赖）：
  - 生成确定性（固定时间戳 `2026-01-01 00:00:00`、排序、统一权限）标准 **Prefab v2 `.aar`**：
    - `AndroidManifest.xml`、`R.txt`、`classes.jar`（含 `META-INF/MANIFEST.MF`）
    - `THIRD_PARTY_NOTICES.txt` 与 `META-INF/THIRD_PARTY_NOTICES.txt`
    - `prefab/prefab.json`（`schema_version: 2`、`name: "lunivect"`）、`prefab/modules/lunivect/module.json`
    - `prefab/modules/lunivect/include/lunivect/**`（递归收集公开 `.h`/`.hpp`）
    - `jni/{arm64-v8a,x86_64}/liblunivect.so`
    - `prefab/modules/lunivect/libs/android.{arm64-v8a,x86_64}/{abi.json,liblunivect.so}`（`api: 26`、`ndk: 30`、`stl: "c++_static"`、`static: false`）
  - 对两个输入 `.so` 及产出的 `.aar` 自动调用 `check_16k_alignment.py`（失败时删除未通过校验的 `.aar` 并报错退出）。
- `tools/android/test_package_aar.py`（新增）：验证确定性字节一致、Prefab v2 目录与 JSON 内容、`check_16k_alignment`（4 个 ELF 镜像均通过）、拒绝 4 KB 对齐 `.so`。

## 2. 验证结果

- `python -m unittest discover -s tools/android -p "test_*.py" -v`：**19/19 通过**。
- Android NDK r30（API 26，`LNV_BUILD_SHARED=ON`，`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `arm64-v8a` `liblunivect.so`：构建通过。
  - `x86_64` `liblunivect.so`：构建通过。
- `tools/android/package_aar.py` + `tools/android/check_16k_alignment.py --require-abi arm64-v8a --require-abi x86_64`：
  - 产出 `lunivect-1.0.0.aar`（53,003,347 字节，未入库），**`PASS: 16 KB alignment verified (4 ELF image(s))`**。

## 3. 未测试项与后续

- **未测试项**：尚未在 `x86_64` Android 模拟器运行；尚未用独立最小 Gradle 消费工程引入该 `.aar` 做 `prefab` 链接构建测试；尚未在 `ci.yml` 与 `check_release.py` 接入打包门禁；Zygote APK 模式下的 `AFontMatcher_match` 与 `libicu.so` `ubrk_*` 验证待 `#363` 合入后执行。
- 另附本轮本地完成的 **Part 5（AAudio）双真机实测记录**（无需改代码）：
  - Android 13 平板（API 33）与 Android 16 手机（API 36）均运行 `lnv_audio_tests audio.` **32/32 通过**（含 `audio.core.real_backend_smoke`）；
  - 独立 `aaudio_probe` 在两台真机上均成功打开 `STANDARD` / `LOW_LATENCY` / `CREATIVE`（`backend='aaudio'`、`F32/48000Hz/2ch`；`LOW_LATENCY`/`CREATIVE` `period=1536`、`lat_ns=32000000`），`BITPERFECT` 均按 RFC-0012 §3.2 返回 `LNV_ERR_UNSUPPORTED`（`-4`）。
