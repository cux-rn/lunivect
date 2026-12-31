/*
 * --self-test: the page for the system, with nobody there (T7-IOS-01). What is not looked at: whether a phone really vibrates or stays on.
 * SPDX-License-Identifier: MIT
 */
#include "system.h"

#include <string.h>

DtSystemStep dt_system_step(DtPages *p, uint32_t step, uint32_t waited_ms, const char *file, void (*expect)(bool good, const char *what))
{
    DtSystemStep s;
    const LnvPlatformWindow *w = p->sys.window;
    uint32_t i;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 300u;
    switch (step) {
    case 0u:
        dt_system_do(p, DT_ACTION_COPY);
        dt_system_do(p, DT_ACTION_PASTE);
        s.wait_ms = 1000u;                                     /* it is read on another thread */
        break;
    case 1u:
        if (!dt_step_wait(&s, dt_system_said(p, DT_ACTION_PASTE, "和上面复制的一样"), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(dt_system_said(p, DT_ACTION_PASTE, "和上面复制的一样"), "复制的文字粘贴回来");
        dt_system_do(p, DT_ACTION_IMAGE);
        expect(dt_system_said(p, DT_ACTION_IMAGE, "读回来的一样"), "复制的图读回来");
        dt_system_do(p, DT_ACTION_FORMATS);
        expect(dt_system_said(p, DT_ACTION_FORMATS, "image/"), "剪贴板里是图");
        expect(dt_system_too_much(p), "太大的放不进剪贴板时，原来的还在");
        for (i = 0u; i < 7u; ++i) dt_system_do(p, DT_ACTION_HAPTIC);
        dt_system_do(p, DT_ACTION_AWAKE);
        expect(dt_system_said(p, DT_ACTION_AWAKE, "一直亮着"), "不许熄屏");
        dt_system_do(p, DT_ACTION_AWAKE);
        s.shot = "system";
        break;
    case 2u:
        (void)lnv_fs_write_all(file, "old", 3u, LNV_FS_REPLACE);
        dt_device_pick_next(file);
        dt_system_do(p, DT_ACTION_SAVE);
        break;
    case 3u:
    case 6u:
    case 10u:                                                  /* the system's window comes from another program, and takes its time */
        s.stay = !dt_device_picking(w) && waited_ms < 20000u;
        if (!s.stay) expect(dt_device_picking(w), "选文件的窗口出来了");
        s.wait_ms = s.stay ? 200u : 2500u;
        if (step == 3u && !s.stay) s.shot = "files";
        break;
    case 4u:
        expect(dt_device_pick(w, file) == LNV_OK, "选一个地方");
        s.wait_ms = 1500u;
        break;
    case 5u:
        if (!dt_step_wait(&s, dt_system_said(p, DT_ACTION_SAVE, "长的一样，再存短的一样"), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(dt_system_said(p, DT_ACTION_SAVE, "长的一样，再存短的一样"), "存文件，长的换成短的");
        dt_device_pick_next(file);
        dt_system_do(p, DT_ACTION_OPEN);
        break;
    case 7u:
        expect(dt_device_pick(w, file) == LNV_OK, "选一个文件");
        s.wait_ms = 1500u;
        break;
    case 8u:
        if (!dt_step_wait(&s, dt_system_said(p, DT_ACTION_OPEN, "和系统说的一样"), waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(dt_system_said(p, DT_ACTION_OPEN, "和系统说的一样"), "打开文件");
        dt_system_do(p, DT_ACTION_AGAIN);
        expect(dt_system_said(p, DT_ACTION_AGAIN, "和系统说的一样"), "用记下来的书签再打开");
        break;
    case 9u:
        dt_device_pick_next(NULL);
        dt_system_do(p, DT_ACTION_OPEN);
        break;
    case 11u:
        expect(dt_device_pick(w, NULL) == LNV_OK, "不选，关掉");
        s.wait_ms = 1500u;
        break;
    case 12u:
        if (waited_ms == 0u) {
            expect(dt_system_said(p, DT_ACTION_OPEN, "没有选"), "关掉窗口就是没有选");
            (void)lnv_fs_remove(file);
        }
        dt_system_do(p, DT_ACTION_AGAIN);
        s.stay = dt_system_said(p, DT_ACTION_AGAIN, "过几秒") && waited_ms < 10000u;        /* the system does not answer yet: LNV_ERR_BUSY */
        if (s.stay) {
            s.wait_ms = 1000u;
            break;
        }
        expect(dt_system_said(p, DT_ACTION_AGAIN, "NOT_FOUND"), "删掉以后书签打不开，不会崩");
        dt_system_do(p, DT_ACTION_FULL);
        s.wait_ms = 1000u;
        break;
    case 13u:
        expect(dt_system_said(p, DT_ACTION_FULL, "全屏"), "全屏");
        s.shot = "full";
        break;
    case 14u:
        dt_system_do(p, DT_ACTION_FULL);
        expect(dt_system_said(p, DT_ACTION_FULL, "回来了"), "从全屏回来");
        s.wait_ms = 600u;
        break;
    case 15u:
    case 16u:
    case 17u:
        dt_system_do(p, DT_ACTION_TURN);
        expect(!dt_system_said(p, DT_ACTION_TURN, "不行"), "锁定方向");
        s.wait_ms = 1500u;
        break;
    case 18u:
        (void)lnv_fs_write_all(file, "from outside", 12u, LNV_FS_REPLACE);
        p->sys.opened_with = 0u;
        if (dt_device_open_with(file) == LNV_ERR_UNSUPPORTED) s.wait_ms = 0u;
        break;
    case 19u:
        if (dt_device_slow_file(&i) == NULL) break;            /* both are there, or none */
        if (!dt_step_wait(&s, p->sys.opened_with != 0u, waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(p->sys.opened_with == 1u && dt_system_said(p, DT_ACTION_OPEN, "读到 12 字节，和系统说的一样"), "别的程序交过来的文件");
        (void)lnv_fs_remove(file);
        break;
    case 20u: {                                                /* the thread that draws does not wait for it, and gets it later */
        const char *slow = dt_device_slow_file(&i);
        uint32_t ms = 0u;
        LnvResult r;
        if (slow == NULL) break;
        r = dt_system_read(p, slow, i, &ms);
        if (waited_ms == 0u) expect(r == LNV_ERR_BUSY, "还没到的文件：先说还没有");
        if (ms > 1500u) expect(false, "还没到的文件：界面没有等它");
        s.stay = r == LNV_ERR_BUSY && waited_ms < DT_STEP_PATIENCE_MS;
        s.wait_ms = 200u;
        if (!s.stay) expect(r == LNV_OK, "还没到的文件：到了以后读到全部");
        break;
    }
    default: s.done = true; break;
    }
    return s;
}
