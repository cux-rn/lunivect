2026-12-27 · Claude（架构）：**画布里一个命令画不了，只少这一个，不再丢掉整帧**（`KI-2201`，RFC-0029 §5.6，修订 RFC-0007 的错误模型）

以前画布记下第一个错误就忽略后面的调用，`lnv_render2d_end` 什么也不画。一个控件用到第 257 种渐变，整个窗口这一帧就没有了。

1. **按错误的种类分。** `LIMIT_EXCEEDED`、`INVALID_ARGUMENT`、`STALE_HANDLE`、`UNSUPPORTED` 只丢那一个命令；`OUT_OF_MEMORY`、`DEVICE_LOST`、`PRECONDITION` 仍然整张不画，因为剩下的画面不可信。
2. **画好了，`lnv_render2d_end` 就返回 `LNV_OK`。** 宿主看到错误通常会丢掉这一帧；画好了还返回错误，窗口照样会空。错误从 `lnv_canvas_error`、日志和 `LnvRender2DStats.dropped_commands` 看。写控件的人要看到自己的错，所以 `examples/widget-test-host` 在 `end` 之前也查 `lnv_canvas_error`。
3. **参数错误也这样。** 它多半是一个控件的错，不该由整个窗口承担。
4. **push 失败，到它的 pop 为止什么都不画。** 裁剪没有生效还照画，会盖住别的控件。
5. **日志不刷屏**：同一种错误（不看里面的数字）记一次，600 帧没有出现过才重新记。
6. **栈里可以放 guard**（`lnv_canvas_push_guard`、`lnv_canvas_pop_guard`），把一个控件的 push 和 pop 与外面隔开。没有用按值返回的结构体：没有 `size`，以后加不了字段，也可能配错。
7. **渐变的名额用完时只用首尾两个颜色**，没有用平均色：更像原来的渐变，也几乎不要新代码。

没有采用：返回丢掉了哪些命令的列表（日志和计数够用）；让应用自己查还剩多少名额（控件之间仍然要互相猜）。

代价：`hello-ui` 大 4.4 KB（MSVC Release；其中着色器少 5 KB，代码多 9 KB），这是每个程序都用到的路径描边和错误处理本身，没有办法做成不用就不带。`hello-quad` 小 1.1 KB。
