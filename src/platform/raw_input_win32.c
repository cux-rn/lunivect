/*
 * Lunivect Platform - Windows dedicated high-priority Raw Input thread (T4-PLAT-04, RFC-0018).
 * SPDX-License-Identifier: MIT
 *
 * Captures WM_INPUT keyboard make/break edges on a dedicated THREAD_PRIORITY_TIME_CRITICAL
 * thread with a private HWND_MESSAGE window and stamps them with lnv_time_now_ns() (QPC) before
 * pushing into the lock-free SPSC ring.
 *
 * Foreground mode (default, flags == 0): registers with dwFlags = 0 (no RIDEV_INPUTSINK).
 * Empirically verified on Windows 11: Windows routes WM_INPUT (RIM_INPUT) to the process's
 * dedicated HWND_MESSAGE thread whenever any window of the process is foreground, and delivers
 * 0 events while unfocused. Explicit LNV_RAW_INPUT_BACKGROUND registers RIDEV_INPUTSINK.
 */
#include "platform_internal.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <string.h>

#define LNV_RAW_WIN32_WM_STOP_ (WM_APP + 1u)

typedef struct LnvRawInputWin32_ {
    LnvPlatform *platform;
    HANDLE       thread;
    HANDLE       ready_event;
    LnvAtomicU64 msg_hwnd_bits;  /* (uint64_t)(uintptr_t)HWND, published with SEQ_CST */
    LnvAtomicU32 stop_requested; /* 1 when owner requests exit (normal stop or startup timeout) */
    LnvResult    init_result;
    bool         priority_warned;
    wchar_t      class_name[64];
} LnvRawInputWin32_;

/* Map IBM Set-1 PS/2 MakeCode (+ RI_KEY_E0/RI_KEY_E1) to USB HID Usage (LNV_SCANCODE_* / SDL). */
static uint32_t lnv_win32_scancode_to_hid_(USHORT make_code, USHORT flags, USHORT vkey)
{
    bool e0 = (flags & RI_KEY_E0) != 0u;
    bool e1 = (flags & RI_KEY_E1) != 0u;

    /* Ignore Win32 synthetic 0xFF buffer-overflow prefix and Pause's trailing 0x45 after E1. */
    if (make_code == 0xFFu) return 0u;
    if (e1) {
        if (make_code == 0x1Du) return 72u; /* Pause */
        return 0u;
    }

    /* Some SendInput calls supply only VKey with wScan == 0: translate via MapVirtualKeyW. */
    if (make_code == 0u && vkey != 0u) {
        UINT mapped = MapVirtualKeyW((UINT)vkey, MAPVK_VK_TO_VSC_EX);
        if (mapped != 0u) {
            if ((mapped & 0xFF00u) == 0xE000u) e0 = true;
            make_code = (USHORT)(mapped & 0xFFu);
        }
    }

    if (e0) {
        switch (make_code) {
        case 0x1Cu: return 88u;  /* KP_ENTER */
        case 0x1Du: return 228u; /* RCTRL */
        case 0x35u: return 84u;  /* KP_DIVIDE */
        case 0x37u: return 70u;  /* PRINTSCREEN */
        case 0x38u: return 230u; /* RALT */
        case 0x45u: return 83u;  /* NUMLOCK */
        case 0x46u: return 72u;  /* Ctrl+Break -> PAUSE */
        case 0x47u: return 74u;  /* HOME */
        case 0x48u: return 82u;  /* UP */
        case 0x49u: return 75u;  /* PAGEUP */
        case 0x4Bu: return 80u;  /* LEFT */
        case 0x4Du: return 79u;  /* RIGHT */
        case 0x4Fu: return 77u;  /* END */
        case 0x50u: return 81u;  /* DOWN */
        case 0x51u: return 78u;  /* PAGEDOWN */
        case 0x52u: return 73u;  /* INSERT */
        case 0x53u: return 76u;  /* DELETE */
        case 0x5Bu: return 227u; /* LGUI */
        case 0x5Cu: return 231u; /* RGUI */
        case 0x5Du: return 101u; /* APPLICATION */
        default:    return 0u;
        }
    }

    switch (make_code) {
    case 0x01u: return 41u;  /* ESCAPE */
    case 0x02u: return 30u;  /* 1 */
    case 0x03u: return 31u;  /* 2 */
    case 0x04u: return 32u;  /* 3 */
    case 0x05u: return 33u;  /* 4 */
    case 0x06u: return 34u;  /* 5 */
    case 0x07u: return 35u;  /* 6 */
    case 0x08u: return 36u;  /* 7 */
    case 0x09u: return 37u;  /* 8 */
    case 0x0Au: return 38u;  /* 9 */
    case 0x0Bu: return 39u;  /* 0 */
    case 0x0Cu: return 45u;  /* MINUS */
    case 0x0Du: return 46u;  /* EQUALS */
    case 0x0Eu: return 42u;  /* BACKSPACE */
    case 0x0Fu: return 43u;  /* TAB */
    case 0x10u: return 20u;  /* Q */
    case 0x11u: return 26u;  /* W */
    case 0x12u: return 8u;   /* E */
    case 0x13u: return 21u;  /* R */
    case 0x14u: return 23u;  /* T */
    case 0x15u: return 28u;  /* Y */
    case 0x16u: return 24u;  /* U */
    case 0x17u: return 12u;  /* I */
    case 0x18u: return 18u;  /* O */
    case 0x19u: return 19u;  /* P */
    case 0x1Au: return 47u;  /* LEFTBRACKET */
    case 0x1Bu: return 48u;  /* RIGHTBRACKET */
    case 0x1Cu: return 40u;  /* RETURN */
    case 0x1Du: return 224u; /* LCTRL */
    case 0x1Eu: return 4u;   /* A */
    case 0x1Fu: return 22u;  /* S */
    case 0x20u: return 7u;   /* D */
    case 0x21u: return 9u;   /* F */
    case 0x22u: return 10u;  /* G */
    case 0x23u: return 11u;  /* H */
    case 0x24u: return 13u;  /* J */
    case 0x25u: return 14u;  /* K */
    case 0x26u: return 15u;  /* L */
    case 0x27u: return 51u;  /* SEMICOLON */
    case 0x28u: return 52u;  /* APOSTROPHE */
    case 0x29u: return 53u;  /* GRAVE */
    case 0x2Au: return 225u; /* LSHIFT */
    case 0x2Bu: return 49u;  /* BACKSLASH */
    case 0x2Cu: return 29u;  /* Z */
    case 0x2Du: return 27u;  /* X */
    case 0x2Eu: return 6u;   /* C */
    case 0x2Fu: return 25u;  /* V */
    case 0x30u: return 5u;   /* B */
    case 0x31u: return 17u;  /* N */
    case 0x32u: return 16u;  /* M */
    case 0x33u: return 54u;  /* COMMA */
    case 0x34u: return 55u;  /* PERIOD */
    case 0x35u: return 56u;  /* SLASH */
    case 0x36u: return 229u; /* RSHIFT */
    case 0x37u: return 85u;  /* KP_MULTIPLY */
    case 0x38u: return 226u; /* LALT */
    case 0x39u: return 44u;  /* SPACE */
    case 0x3Au: return 57u;  /* CAPSLOCK */
    case 0x3Bu: return 58u;  /* F1 */
    case 0x3Cu: return 59u;  /* F2 */
    case 0x3Du: return 60u;  /* F3 */
    case 0x3Eu: return 61u;  /* F4 */
    case 0x3Fu: return 62u;  /* F5 */
    case 0x40u: return 63u;  /* F6 */
    case 0x41u: return 64u;  /* F7 */
    case 0x42u: return 65u;  /* F8 */
    case 0x43u: return 66u;  /* F9 */
    case 0x44u: return 67u;  /* F10 */
    case 0x45u: return 83u;  /* NUMLOCK */
    case 0x46u: return 71u;  /* SCROLLLOCK */
    case 0x47u: return 95u;  /* KP_7 */
    case 0x48u: return 96u;  /* KP_8 */
    case 0x49u: return 97u;  /* KP_9 */
    case 0x4Au: return 86u;  /* KP_MINUS */
    case 0x4Bu: return 92u;  /* KP_4 */
    case 0x4Cu: return 93u;  /* KP_5 */
    case 0x4Du: return 94u;  /* KP_6 */
    case 0x4Eu: return 87u;  /* KP_PLUS */
    case 0x4Fu: return 89u;  /* KP_1 */
    case 0x50u: return 90u;  /* KP_2 */
    case 0x51u: return 91u;  /* KP_3 */
    case 0x52u: return 98u;  /* KP_0 */
    case 0x53u: return 99u;  /* KP_PERIOD */
    case 0x56u: return 100u; /* NONUSBACKSLASH */
    case 0x57u: return 68u;  /* F11 */
    case 0x58u: return 69u;  /* F12 */
    case 0x64u: return 104u; /* F13 */
    case 0x65u: return 105u; /* F14 */
    case 0x66u: return 106u; /* F15 */
    case 0x67u: return 107u; /* F16 */
    case 0x68u: return 108u; /* F17 */
    case 0x69u: return 109u; /* F18 */
    case 0x6Au: return 110u; /* F19 */
    case 0x6Bu: return 111u; /* F20 */
    case 0x6Cu: return 112u; /* F21 */
    case 0x6Du: return 113u; /* F22 */
    case 0x6Eu: return 114u; /* F23 */
    case 0x76u: return 115u; /* F24 */
    default:    return 0u;
    }
}

static LRESULT CALLBACK lnv_raw_win32_wndproc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LnvRawInputWin32_ *w32 = (LnvRawInputWin32_ *)(uintptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    if (msg == LNV_RAW_WIN32_WM_STOP_) {
        PostQuitMessage(0);
        return 0;
    }

    if (msg == WM_INPUT && w32 != NULL) {
        /* Stamp timestamp immediately upon arrival in the Core monotonic QPC domain. */
        int64_t ts_ns = lnv_time_now_ns();
        LnvRawInputState_ *raw = &w32->platform->raw;
        WPARAM code = GET_RAWINPUT_CODE_WPARAM(wp);
        RAWINPUT ri;
        UINT sz = (UINT)sizeof(ri);

        /* Default foreground-only mode ignores any RIM_INPUTSINK packets. */
        if ((raw->flags & LNV_RAW_INPUT_BACKGROUND) == 0u && code != RIM_INPUT) {
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1
            && ri.header.dwType == RIM_TYPEKEYBOARD) {
            const RAWKEYBOARD *rk = &ri.data.keyboard;
            uint32_t scancode = lnv_win32_scancode_to_hid_(rk->MakeCode, rk->Flags, rk->VKey);
            if (scancode != 0u) {
                bool pressed = (rk->Flags & RI_KEY_BREAK) == 0u;
                uint32_t ev_flags = 0u;
                uint32_t fg_gen = lnv_atomic_load_u32(&raw->focus_loss_gen, LNV_ORDER_ACQUIRE);

                if (fg_gen != raw->seen_focus_loss_gen) {
                    memset(raw->held_bits, 0, sizeof(raw->held_bits));
                    raw->seen_focus_loss_gen = fg_gen;
                }

                if (pressed) {
                    ev_flags |= LNV_RAW_INPUT_EVENT_PRESSED;
                    if (scancode < 512u) {
                        uint64_t bit = 1ULL << (scancode & 63u);
                        if ((raw->held_bits[scancode >> 6u] & bit) != 0u) {
                            ev_flags |= LNV_RAW_INPUT_EVENT_REPEAT;
                        } else {
                            raw->held_bits[scancode >> 6u] |= bit;
                        }
                    }
                } else if (scancode < 512u) {
                    raw->held_bits[scancode >> 6u] &= ~(1ULL << (scancode & 63u));
                }

                if (code == RIM_INPUTSINK) {
                    ev_flags |= LNV_RAW_INPUT_EVENT_BACKGROUND;
                }

                lnv_platform_raw_input_push_(raw, ts_ns, (uint64_t)(uintptr_t)ri.header.hDevice,
                                             scancode, LNV_RAW_INPUT_KEYBOARD, ev_flags);
            }
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI lnv_raw_win32_thread_(LPVOID param)
{
    LnvRawInputWin32_ *w32 = (LnvRawInputWin32_ *)param;
    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    RAWINPUTDEVICE rid;
    MSG m;
    ATOM cls_atom;
    HWND hwnd = NULL;

    if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL)) {
        w32->priority_warned = true;
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = lnv_raw_win32_wndproc_;
    wc.hInstance = hinst;
    wc.lpszClassName = w32->class_name;
    cls_atom = RegisterClassExW(&wc);
    if (cls_atom == 0u) {
        w32->init_result = LNV_ERR_IO;
        SetEvent(w32->ready_event);
        return 0;
    }

    hwnd = CreateWindowExW(0u, w32->class_name, L"", 0u, 0, 0, 0, 0,
                           HWND_MESSAGE, NULL, hinst, NULL);
    if (hwnd == NULL) {
        UnregisterClassW(w32->class_name, hinst);
        w32->init_result = LNV_ERR_IO;
        SetEvent(w32->ready_event);
        return 0;
    }

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)(uintptr_t)w32);
    /* Dekker pair with owner's store(stop_requested, SEQ_CST) + load(msg_hwnd_bits, SEQ_CST):
     * guarantees either owner posts WM_STOP_ to hwnd or this thread observes stop_requested != 0. */
    lnv_atomic_store_u64(&w32->msg_hwnd_bits, (uint64_t)(uintptr_t)hwnd, LNV_ORDER_SEQ_CST);

    rid.usUsagePage = 0x01u; /* HID_USAGE_PAGE_GENERIC */
    rid.usUsage = 0x06u;     /* HID_USAGE_GENERIC_KEYBOARD */
    rid.dwFlags = (w32->platform->raw.flags & LNV_RAW_INPUT_BACKGROUND) != 0u ? RIDEV_INPUTSINK : 0u;
    rid.hwndTarget = hwnd;
    if (!RegisterRawInputDevices(&rid, 1u, (UINT)sizeof(rid))) {
        lnv_atomic_store_u64(&w32->msg_hwnd_bits, 0u, LNV_ORDER_RELEASE);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
        UnregisterClassW(w32->class_name, hinst);
        w32->init_result = LNV_ERR_IO;
        SetEvent(w32->ready_event);
        return 0;
    }

    w32->init_result = LNV_OK;
    SetEvent(w32->ready_event);

    if (lnv_atomic_load_u32(&w32->stop_requested, LNV_ORDER_SEQ_CST) == 0u) {
        while (GetMessageW(&m, NULL, 0u, 0u) > 0) {
            DispatchMessageW(&m);
        }
    }

    rid.dwFlags = RIDEV_REMOVE;
    rid.hwndTarget = NULL;
    (void)RegisterRawInputDevices(&rid, 1u, (UINT)sizeof(rid));

    lnv_atomic_store_u64(&w32->msg_hwnd_bits, 0u, LNV_ORDER_RELEASE);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    DestroyWindow(hwnd);
    UnregisterClassW(w32->class_name, hinst);
    return 0;
}

LnvResult lnv_platform_raw_input_win32_start_(LnvPlatform *p)
{
    static LnvAtomicU32 lnv_raw_class_seq_;
    LnvRawInputWin32_ *w32;
    uint32_t seq;
    DWORD wait_rc;

    w32 = (LnvRawInputWin32_ *)lnv_alloc(p->allocator, sizeof(*w32), LNV_ALIGNOF(LnvRawInputWin32_));
    if (w32 == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                  "lnv_platform_raw_input_enable: out of memory for Win32 raw input state");
    }
    memset(w32, 0, sizeof(*w32));
    w32->platform = p;
    w32->init_result = LNV_ERR_IO;

    seq = lnv_atomic_fetch_add_u32(&lnv_raw_class_seq_, 1u, LNV_ORDER_RELAXED) + 1u;
    {
        /* Build unique wide class name L"LnvRawInput_<seq>" without snprintf locale dependencies. */
        static const wchar_t prefix[] = L"LnvRawInput_";
        size_t pos = 0u;
        wchar_t digits[16];
        size_t dcnt = 0u;
        while (prefix[pos] != L'\0') {
            w32->class_name[pos] = prefix[pos];
            pos++;
        }
        do {
            digits[dcnt++] = (wchar_t)(L'0' + (seq % 10u));
            seq /= 10u;
        } while (seq > 0u && dcnt < 16u);
        while (dcnt > 0u) {
            w32->class_name[pos++] = digits[--dcnt];
        }
        w32->class_name[pos] = L'\0';
    }

    w32->ready_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (w32->ready_event == NULL) {
        lnv_free(p->allocator, w32, sizeof(*w32), LNV_ALIGNOF(LnvRawInputWin32_));
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_raw_input_enable: CreateEventW failed");
    }

    w32->thread = CreateThread(NULL, 0u, lnv_raw_win32_thread_, w32, 0u, NULL);
    if (w32->thread == NULL) {
        CloseHandle(w32->ready_event);
        lnv_free(p->allocator, w32, sizeof(*w32), LNV_ALIGNOF(LnvRawInputWin32_));
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_raw_input_enable: CreateThread failed");
    }

    wait_rc = WaitForSingleObject(w32->ready_event, 10000u);

    if (wait_rc != WAIT_OBJECT_0 || w32->init_result != LNV_OK) {
        LnvResult err = (wait_rc == WAIT_OBJECT_0 && w32->init_result != LNV_OK)
                      ? w32->init_result : LNV_ERR_IO;
        HWND hwnd;
        /* Signal stop before reading msg_hwnd_bits (SEQ_CST Dekker pair with thread) and
         * wait INFINITE for thread exit BEFORE closing ready_event or freeing w32 (no UAF). */
        lnv_atomic_store_u32(&w32->stop_requested, 1u, LNV_ORDER_SEQ_CST);
        hwnd = (HWND)(uintptr_t)lnv_atomic_load_u64(&w32->msg_hwnd_bits, LNV_ORDER_SEQ_CST);
        if (hwnd != NULL) {
            (void)PostMessageW(hwnd, LNV_RAW_WIN32_WM_STOP_, 0u, 0);
        }
        (void)WaitForSingleObject(w32->thread, INFINITE);
        CloseHandle(w32->thread);
        CloseHandle(w32->ready_event);
        lnv_free(p->allocator, w32, sizeof(*w32), LNV_ALIGNOF(LnvRawInputWin32_));
        return lnv_platform_fail_(p, err,
                                  wait_rc != WAIT_OBJECT_0
                                      ? "lnv_platform_raw_input_enable: Win32 raw input thread startup timed out"
                                      : "lnv_platform_raw_input_enable: Win32 RegisterRawInputDevices failed");
    }

    /* Thread has already signaled ready_event and will never touch it again. */
    CloseHandle(w32->ready_event);
    w32->ready_event = NULL;

    if (w32->priority_warned) {
        LNV_LOG_WARNF(p->ctx, "platform.raw_input",
                      "SetThreadPriority(THREAD_PRIORITY_TIME_CRITICAL) denied; continuing at normal priority");
    }

    p->raw.win32 = w32;
    return LNV_OK;
}

void lnv_platform_raw_input_win32_stop_(LnvPlatform *p)
{
    LnvRawInputWin32_ *w32;
    HWND hwnd;
    if (p == NULL || p->raw.win32 == NULL) return;
    w32 = (LnvRawInputWin32_ *)p->raw.win32;
    p->raw.win32 = NULL;

    lnv_atomic_store_u32(&w32->stop_requested, 1u, LNV_ORDER_SEQ_CST);
    hwnd = (HWND)(uintptr_t)lnv_atomic_load_u64(&w32->msg_hwnd_bits, LNV_ORDER_SEQ_CST);
    if (hwnd != NULL) {
        (void)PostMessageW(hwnd, LNV_RAW_WIN32_WM_STOP_, 0u, 0);
    }
    if (w32->thread != NULL) {
        (void)WaitForSingleObject(w32->thread, INFINITE);
        CloseHandle(w32->thread);
        w32->thread = NULL;
    }
    lnv_free(p->allocator, w32, sizeof(*w32), LNV_ALIGNOF(LnvRawInputWin32_));
}

#endif /* defined(_WIN32) */
