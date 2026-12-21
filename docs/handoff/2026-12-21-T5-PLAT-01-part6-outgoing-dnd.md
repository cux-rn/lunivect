# 交接：T5-PLAT-01 第 6 部分 — 对外 OS 级拖放（Win32 OLE `DoDragDrop`，RFC-0026 §4）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 6 部分（叠在 `neon/T5-PLAT-01-part5-system-tray` `05c68e4b5` 之上）
- **分支**：`neon/T5-PLAT-01-part6-outgoing-dnd`
- **状态**：`in progress`（Windows Win32 OLE `DoDragDrop` 已实现；**未在 macOS `NSDraggingSession` / Linux X11 XDND / Wayland `wl_data_device.start_drag` 实现**，这些平台保持 `caps_ex.outgoing_dnd == false` 并返回 `LNV_ERR_UNSUPPORTED`；**Win32 `DoDragDrop` 真机鼠标拖放待负责人/审查者按下方步骤手动验收**）

## 改动摘要

- 公共头与事件：
  - `include/lunivect/core/event.h` & `src/core/event.c`：新增 `LNV_EVENT_DRAG_OUT_COMPLETE = 0x505u`（`"DRAG_OUT_COMPLETE"`、`window_id` 固定为 `0u`）、`LnvDragAction`、`LnvDragOutEventData`。
  - `include/lunivect/platform.h`：新增 `LNV_DRAG_MAX_*` 硬上限、`LnvDragDesc`、`lnv_drag_desc_default`、`lnv_platform_start_drag`、`lnv_platform_cancel_drag`，并在 `LnvPlatformHostServices` 尾部追加 `start_drag` / `cancel_drag`（冻结 `LNV_PLATFORM_HOST_SERVICES_SIZE_1_0`）。
  - 重新生成 `docs/api/reference/`、`SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`。
- 通用层（`src/platform/drag_out.c`、`platform.c`）：
  - 发起即全量校验并深拷贝 `LnvDragPayload_`（`allowed_actions`、非空载荷、UTF-8、绝对路径与无控制字符、规范化 MIME 去重、`text/plain` UTF-8、溢出校验总字节 `<= 64 MiB`、可选预览图 `1..256` RGBA8）。
  - `in_drag_modal` 重入守卫：模态拖拽期间拒绝并发 `start_drag`（`LNV_ERR_BUSY`），`poll_event`/`wait_event` 不嵌套泵取，`lnv_platform_destroy` 保持 `void` 签名并拦截销毁（日志+取消+Debug 断言）。
  - 源窗口中途销毁时触发尽力取消且不吞掉平台级 `LNV_EVENT_DRAG_OUT_COMPLETE`（`window_id == 0u`）；同一 `drag_id` 完成事件单次交付；`lnv_platform_destroy` 退出例外不发送完成事件。
- Win32 OLE 原生桥（`src/platform/drag_out_win32.c`）：
  - 纯 C17 手写 `IDataObject`、`IEnumFORMATETC`、`IDropSource` 虚表（无 `__uuidof`，无 SDL 依赖）。
  - 严格遵守 RFC-0026 §4.2 #2 并发锁协议：COM 外壳分配在 Win32 进程堆（独立于 `LnvPlatform`/`LnvAllocator`）；读者在 `CRITICAL_SECTION` 内仅将数据拷贝进独立 `GlobalAlloc(GMEM_MOVEABLE)` 后解锁，解锁后绝不再访问 `payload`；平台线程在解绑 `shell->payload = NULL` 后释放 `LnvDragPayload_`。
  - COM 套间校验：未初始化时成对 `OleInitialize`/`OleUninitialize`；MTA 返回 `LNV_ERR_PRECONDITION`。
  - 支持 `CF_UNICODETEXT`（LF→CRLF）、`CF_HDROP`（UTF-16LE multi-SZ）、`PNG`、`CF_DIB`（剥离 14B BMP 文件头）与任意自定义注册 MIME 格式；同时提供 `text_utf8` 和 `text/plain` MIME 时跳过重复的 `text/plain` 自定义格式。
  - 预览图：`IDragSourceHelper::InitializeFromBitmap`（`CLSID_DragDropHelper`，32 位预乘 BGRA 底向上 DIB，热点按源窗口缩放从 DIP 换算并夹紧）；`IDataObject::SetData` 接住 helper 写入的私有格式（上限 64 项，`fRelease=TRUE` 直接接管 `STGMEDIUM` 以保活 `pUnkForRelease`/位图上下文），并在 `GetData`/`QueryGetData`/`EnumFormatEtc` 中暴露、`Release` 时释放。
  - 释放按键补发：`DoDragDrop` 前记录逻辑按键（兼容 `SM_SWAPBUTTON`），返回后若发起按键已松开则向源窗口补发对应的 `WM_L/R/MBUTTONUP`（坐标取当前光标客户端位置，保留其余按住键与 Ctrl/Shift）。
  - `IDropSource::QueryContinueDrag` 支持 `cancel_drag` 与 Esc 取消；拖拽光标使用 `DRAGDROP_S_USEDEFAULTCURSORS`。
- 构建与统一编译：
  - `src/platform/CMakeLists.txt`：Windows 链接 `ole32 shell32`。
  - `tools/amalgamate/amalgamate.py`：`drag_out_win32.c` 按 `defined(_WIN32)` 纳入合并源码包。
  - `tests/cpp/all_unity.cpp`：补充 `system_prefs.c`、`tray.c`、`drag_out.c`。
- 手动验收程序：`examples/drag-out-demo/main.c`（仅 Windows 构建，不加入自动化 ctest）。
- 测试：
  - `tests/platform/test_platform_host.c`：`platform.host.outgoing_dnd_validation_lifecycle_and_cancel`。
  - `tests/conformance/platform/test_platform_sdl3.c`：`conformance.platform.outgoing_dnd_native_contract`（Windows 下实测 `IDataObject` 三种格式提取、解绑后 `DV_E_FORMATETC` 安全返回与 COM MTA 返回 `LNV_ERR_PRECONDITION`；非 Windows 验证 `caps_ex.outgoing_dnd == false` 与 `LNV_ERR_UNSUPPORTED`）。

## Windows 手动拖放验收步骤（供审查者执行）

1. 构建：`cmake --build build/win-msvc-debug --target drag-out-demo`
2. 运行：`build/win-msvc-debug/examples/drag-out-demo.exe <任意测试文件的绝对路径>`
3. **文本拖放**：在窗口**上半部**按下左键并拖动超过 6 px 到记事本 / 浏览器输入框，松开后确认出现 `"Hello from Lunivect OLE Drag-and-Drop!\nLine 2."`，控制台打印 `DRAG_OUT_COMPLETE: drag_id=... action=1 result=0 accepted=1`。
4. **文件拖放**：在窗口**下半部**按下左键并拖动超过 6 px 到资源管理器目录，确认文件被复制（或按住 Shift 观察移动图标），控制台打印 `DRAG_OUT_COMPLETE`。
5. **Esc 取消**：再次拖动并在目标释放前按 `Esc`，确认控制台打印 `accepted=0 action=0 result=0`。

## 验证与未测范围

- **PR #351 审查修订（Windows 本机 `win-msvc-debug` + `win-clang-debug` / LLVM 21.1.0）**：`lnv_platform_tests`、`lnv_amal_full` 与 `lnv_amal_full_cpp` 均构建通过；`conformance.platform.outgoing_dnd_native_contract`（含 `IDragSourceHelper::InitializeFromBitmap`、`SetData`/`EnumFormatEtc`、跳过重复 `text/plain` 与 `WM_LBUTTONUP` 补发）与 `platform.host.outgoing_dnd_validation_lifecycle_and_cancel` 全部通过。
- **Windows 本机（`win-msvc-debug` + `win-clang-debug` / LLVM 21.1.0）**：0 警告 0 错误；`lnv_all_cpp_unity`、`lnv_amal_full` 与 `drag-out-demo` 均构建通过；`platform.host.outgoing_dnd_validation_lifecycle_and_cancel`、`platform.host.tray_validation_atomic_and_lifecycle`、`platform.host.caps_ex_and_window_metadata`、`conformance.platform.outgoing_dnd_native_contract`、`conformance.platform.multiwindow_metadata_and_mixed_dpi` 全部通过（`win-clang-debug` 复测 `outgoing_dnd_validation_lifecycle_and_cancel` 与 `outgoing_dnd_native_contract` 通过）。
- **WSL `Lunivect-CI`（`linux-gcc-release` + `linux-clang-asan`）**：0 警告 0 错误；`lnv_all_cpp_unity` 与 `lnv_platform_tests` 构建通过；`linux-gcc-release` 通过 `outgoing_dnd_validation_lifecycle_and_cancel`、`caps_ex_and_window_metadata`、`outgoing_dnd_native_contract`、`multiwindow_metadata_and_mixed_dpi`；`linux-clang-asan` 通过 `outgoing_dnd_validation_lifecycle_and_cancel` 与 `outgoing_dnd_native_contract`。
- **ABI 检查**：`python tools/checks/check_abi.py --check` 通过（`716/1017/235`）。
- **macOS `NSDraggingSession`、Linux X11 XDND、Wayland `wl_data_device.start_drag`**：未实现（保持 `caps_ex.outgoing_dnd == false` 返回 `LNV_ERR_UNSUPPORTED`），未在 macOS 上测试。
- **Win32 `DoDragDrop` 真实鼠标跨进程拖放**：未在自动化 CI 中测试，需按上方步骤手动验收。
