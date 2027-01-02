/* Says what the system makes of a program of lnv_add_app; tools/checks/check_app.py reads it. SPDX-License-Identifier: MIT */
#include "lnv_app_info.h"
#include "lunivect/core.h"

#include <stdio.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

#if defined(APP_SMOKE_LATE)
int app_smoke_late(void);
#endif

int main(int argc, char **argv)
{
    LnvContextDesc desc = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    if (lnv_context_create(&desc, &ctx) != LNV_OK) return 1;
    lnv_context_destroy(ctx);
#if defined(APP_SMOKE_LATE)
    if (!app_smoke_late()) return 2;
#endif
    printf("id=%s\nname=%s\nversion=%s\n", LNV_APP_INFO_ID, LNV_APP_INFO_NAME, LNV_APP_INFO_VERSION);
    printf("argument=%s\n", argc > 1 ? argv[1] : "");
#if defined(_WIN32)
    printf("code page=%u\n", GetACP());
    printf("dpi=%d\n", AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) ? 2 : 0);
    printf("console=%d\n", GetConsoleWindow() != NULL);
#elif defined(__APPLE__)
    {
        char id[256] = "";
        const CFStringRef text = CFBundleGetIdentifier(CFBundleGetMainBundle());
        if (text != NULL) (void)CFStringGetCString(text, id, (CFIndex)sizeof(id), kCFStringEncodingUTF8);
        printf("bundle=%s\n", id);
    }
#endif
    return 0;
}
