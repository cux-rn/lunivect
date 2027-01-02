/*
 * Lunivect tests - Windows UIA Accessibility Bridge PR 1 & CI Feasibility Probe
 * (T4-A11Y-01, RFC-0017 §4, phase4-taskbook.md §4).
 * SPDX-License-Identifier: MIT
 *
 * Tests:
 *   1. a11y.win32.inproc_provider_and_dpi:
 *        In-process COM Provider verification: tree navigation, RuntimeId, IInvokeProvider,
 *        150% DPI DIP <-> screen physical pixel round-trip (get_BoundingRectangle +
 *        ElementProviderFromPoint + window move update), and cross-thread direct call rejection
 *        (UIA_E_ELEMENTNOTAVAILABLE without touching LnvUi).
 *   2. a11y.win32.com_apartment_and_lifecycle:
 *        STA + Media MF MTA-tolerance coexistence (RFC-0013 §3.5), MTA thread RPC_E_CHANGED_MODE
 *        rejection (LNV_ERR_PRECONDITION), LNV_PLATFORM_WINDOW_NO_A11Y opt-out, and 50x open/close
 *        + delayed client Release() stress test (zero UAF, zero ASan leaks).
 *   3. a11y.win32.uia_client_probe:
 *        Spawns an MTA worker running IUIAutomation::ElementFromHandle on a live LnvWindow with UI,
 *        walks the tree, checks Name / ControlType / BoundingRectangle, and calls IInvokePattern::Invoke.
 *        Prints an explicit [UIA-CI-PROBE] verdict line so Windows CI logs record whether GitHub
 *   4. a11y.win32.text_units_and_password:
 *        In-process ITextProvider / ITextRangeProvider verification for Character / Word / Document
 *        units (with UTF-8 CJK grapheme & UAX #29 word boundaries) plus IsPassword non-disclosure.
 *   5. a11y.win32.dpi_150_virtual_and_dynamic_destroy:
 *        150% DPI round-trip on SplitView virtual Thumb splitter plus dynamic NODE_DESTROYED
 *        selective provider disconnect via the incremental semantic observer.
 *   6. a11y.win32.gallery_client_automation:
 *        Real MTA IUIAutomation client automation exercising all Gallery widgets and UIA patterns
 *        (Dialog, Button, CheckBox, Switch, RadioButton, Slider, ProgressBar, TextField Value+Text,
 *        Password, ScrollView, ListView 200 rows + SizeOfSet/PositionInSet, SplitView virtual Thumb,
 *        TabView virtual TabItem + ElementFromPoint, MenuItem submenu ExpandCollapse, LiveSetting,
 *        Image, Canvas).
 *   7. a11y.win32.date_controls:
 *        The same with a window that is never shown: the name, the selection and the disabled state of the days of
 *        a Calendar, and the value, the text and the list of a DateTimePicker (RFC-0041 §10.3).
 *   8. a11y.win32.own_widget:
 *        What reaches a client that listens when a widget of the application says that something has changed, and that it does not
 *        find what accessibleHidden leaves out (RFC-0043 §8). The window is never shown.
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <imm.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_win32_internal.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"
extern "C" {
#include "lnv_test.h"
}
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_workbench.h"

namespace {

/* extra_context_flags: e.g. LNV_CONTEXT_CHECK_THREAD, which release builds leave off by default. */
static LnvResult create_headless_ui_ex(uint32_t extra_context_flags, LnvContext **out_ctx, LnvGpuDevice **out_dev,
                                       LnvRender2D **out_r2d, LnvUi **out_ui)
{
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();

    cd.flags |= extra_context_flags;
    LnvResult r = lnv_context_create(&cd, &ctx);
    if (r != LNV_OK) return r;
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        lnv_context_destroy(ctx);
        return r;
    }
    r = lnv_render2d_create(dev, nullptr, &r2d);
    if (r != LNV_OK) {
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return r;
    }
    ud.render2d = r2d;
    r = lnv_ui_create(ctx, &ud, &ui);
    if (r != LNV_OK) {
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return r;
    }
    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    if (r != LNV_OK) {
        lnv_ui_destroy(ui);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return r;
    }
    *out_ctx = ctx;
    *out_dev = dev;
    *out_r2d = r2d;
    *out_ui = ui;
    return LNV_OK;
}

static LnvResult create_headless_ui(LnvContext **out_ctx, LnvGpuDevice **out_dev, LnvRender2D **out_r2d,
                                    LnvUi **out_ui)
{
    return create_headless_ui_ex(0u, out_ctx, out_dev, out_r2d, out_ui);
}

static void destroy_headless_ui(LnvContext *ctx, LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui)
{
    if (ui != nullptr) lnv_ui_destroy(ui);
    if (r2d != nullptr) lnv_render2d_destroy(r2d);
    if (dev != nullptr) lnv_gpu_device_destroy(dev);
    if (ctx != nullptr) lnv_context_destroy(ctx);
}

static LRESULT CALLBACK a11y_test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LnvA11yWin32Bridge *bridge = reinterpret_cast<LnvA11yWin32Bridge *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_GETOBJECT && bridge != nullptr && static_cast<LONG>(lp) == static_cast<LONG>(UiaRootObjectId)) {
        intptr_t lr = lnv_a11y_win32_handle_get_object(bridge, static_cast<uintptr_t>(wp), static_cast<intptr_t>(lp));
        if (lr != 0) return static_cast<LRESULT>(lr);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND create_test_hwnd(int x, int y, int w, int h, bool visible)
{
    static const wchar_t kCls[] = L"LunivectA11yTestWnd";
    static bool registered = false;
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = a11y_test_wndproc;
        wc.hInstance = hinst;
        wc.lpszClassName = kCls;
        (void)RegisterClassExW(&wc);
        registered = true;
    }
    DWORD style = WS_OVERLAPPEDWINDOW | (visible ? WS_VISIBLE : 0u);
    return CreateWindowExW(0, kCls, L"Lunivect A11y Probe", style, x, y, w, h, nullptr, nullptr, hinst, nullptr);
}

struct ClickCounter {
    uint32_t clicks;
};

static void on_button_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ClickCounter *cc = static_cast<ClickCounter *>(user);
    LNV_UNUSED(ui);
    if (ev != nullptr && ev->type == LNV_UI_EVENT_CLICK) {
        cc->clicks += 1u;
    }
}

static const HRESULT kHrNotAvailable = static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);

struct CrossThreadArgs {
    IRawElementProviderFragment *frag;
    HRESULT hr_opts;
    HRESULT hr_prop;
    HRESULT hr_nav;
    HRESULT hr_invoke;
};

static DWORD WINAPI cross_thread_direct_call_proc(LPVOID param)
{
    CrossThreadArgs *a = static_cast<CrossThreadArgs *>(param);
    IRawElementProviderSimple *simple = nullptr;
    if (SUCCEEDED(a->frag->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&simple)))) {
        ProviderOptions opts = ProviderOptions_ClientSideProvider;
        a->hr_opts = simple->get_ProviderOptions(&opts);
        VARIANT v;
        VariantInit(&v);
        a->hr_prop = simple->GetPropertyValue(UIA_NamePropertyId, &v);
        VariantClear(&v);
        simple->Release();
    } else {
        a->hr_opts = E_FAIL;
        a->hr_prop = E_FAIL;
    }
    IRawElementProviderFragment *child = nullptr;
    a->hr_nav = a->frag->Navigate(NavigateDirection_FirstChild, &child);
    if (child != nullptr) child->Release();

    IInvokeProvider *inv = nullptr;
    if (SUCCEEDED(a->frag->QueryInterface(IID_IInvokeProvider, reinterpret_cast<void **>(&inv)))) {
        a->hr_invoke = inv->Invoke();
        inv->Release();
    } else {
        a->hr_invoke = E_FAIL;
    }
    return 0u;
}

struct MtaCreateArgs {
    LnvResult result;
};

static DWORD WINAPI mta_thread_create_proc(LPVOID param)
{
    MtaCreateArgs *a = static_cast<MtaCreateArgs *>(param);
    a->result = LNV_OK;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    HWND hwnd = create_test_hwnd(40, 40, 200, 120, false);
    if (SUCCEEDED(hr) && hwnd != nullptr && create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK) {
        LnvA11yWin32Bridge *bridge = nullptr;
        a->result = lnv_a11y_win32_create(ui, hwnd, &bridge);
        if (bridge != nullptr) lnv_a11y_win32_destroy(bridge);
        destroy_headless_ui(ctx, dev, r2d, ui);
    } else {
        a->result = LNV_ERR_IO;
    }
    if (hwnd != nullptr) DestroyWindow(hwnd);
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0u;
}

/* ---- Test 1: In-process COM Provider, 150% DPI round-trip & cross-thread guard ----------------- */

static void test_a11y_inproc_provider_and_dpi(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    bool owns_ole = (co_hr == S_OK || co_hr == S_FALSE);
    LNV_REQUIRE(owns_ole);

    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);

    LnvNode root = lnv_ui_root(ui);
    LnvNode btn = {0u};
    ClickCounter cc = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Save Document"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    {
        LnvValue mv = {};
        mv.type = LNV_VALUE_THICKNESS;
        mv.u.thickness = lnv_thickness(20.0f, 30.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, btn, LNV_PROP_MARGIN, &mv));
    }
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, on_button_click, &cc, nullptr));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));

    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.5f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    HWND hwnd = create_test_hwnd(100, 120, 420, 340, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);
    lnv_a11y_win32_set_scale_override_for_test_(bridge, 1.5f);

    IRawElementProviderFragmentRoot *root_prov = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));

    /* Navigate Root -> Button */
    IRawElementProviderFragment *root_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                    reinterpret_cast<void **>(&root_frag))));
    IRawElementProviderFragment *btn_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &btn_frag)) && btn_frag != nullptr);

    /* Verify Name, ControlType, ProviderOptions, and RuntimeId */
    IRawElementProviderSimple *btn_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(btn_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                   reinterpret_cast<void **>(&btn_simple))));
    ProviderOptions opts = ProviderOptions_ClientSideProvider;
    LNV_CHECK(SUCCEEDED(btn_simple->get_ProviderOptions(&opts)));
    LNV_CHECK((opts & (ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading)) ==
              (ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading));

    VARIANT v_name, v_ct;
    VariantInit(&v_name);
    VariantInit(&v_ct);
    LNV_CHECK(SUCCEEDED(btn_simple->GetPropertyValue(UIA_NamePropertyId, &v_name)));
    LNV_CHECK(v_name.vt == VT_BSTR && v_name.bstrVal != nullptr && wcscmp(v_name.bstrVal, L"Save Document") == 0);
    LNV_CHECK(SUCCEEDED(btn_simple->GetPropertyValue(UIA_ControlTypePropertyId, &v_ct)));
    LNV_CHECK(v_ct.vt == VT_I4 && v_ct.lVal == UIA_ButtonControlTypeId);
    VariantClear(&v_name);
    VariantClear(&v_ct);

    SAFEARRAY *rtid = nullptr;
    LNV_CHECK(SUCCEEDED(btn_frag->GetRuntimeId(&rtid)) && rtid != nullptr);
    if (rtid != nullptr) {
        LONG lb = 0, ub = 0;
        SafeArrayGetLBound(rtid, 1, &lb);
        SafeArrayGetUBound(rtid, 1, &ub);
        LNV_CHECK_EQ_INT((int)(ub - lb + 1), 4);
        int r0 = 0;
        LONG i0 = 0;
        SafeArrayGetElement(rtid, &i0, &r0);
        LNV_CHECK_EQ_INT(r0, UiaAppendRuntimeId);
        SafeArrayDestroy(rtid);
    }

    /* Invoke pattern triggers UI click callback */
    IUnknown *pat_unk = nullptr;
    LNV_CHECK(SUCCEEDED(btn_simple->GetPatternProvider(UIA_InvokePatternId, &pat_unk)) && pat_unk != nullptr);
    if (pat_unk != nullptr) {
        IInvokeProvider *inv = nullptr;
        LNV_CHECK(SUCCEEDED(pat_unk->QueryInterface(IID_IInvokeProvider, reinterpret_cast<void **>(&inv))));
        if (inv != nullptr) {
            LNV_CHECK(SUCCEEDED(inv->Invoke()));
            LNV_CHECK_EQ_U64(cc.clicks, 1u);
            inv->Release();
        }
        pat_unk->Release();
    }

    /* 150% DPI round-trip: bounds_dip -> get_BoundingRectangle (screen px) -> ElementProviderFromPoint */
    LnvRect bd = lnv_node_bounds(ui, btn);
    POINT origin = {0, 0};
    ClientToScreen(hwnd, &origin);
    UiaRect ur = {};
    LNV_CHECK(SUCCEEDED(btn_frag->get_BoundingRectangle(&ur)));
    LNV_CHECK(fabs(ur.left - (static_cast<double>(origin.x) + static_cast<double>(bd.x) * 1.5)) < 1.0);
    LNV_CHECK(fabs(ur.top - (static_cast<double>(origin.y) + static_cast<double>(bd.y) * 1.5)) < 1.0);
    LNV_CHECK(fabs(ur.width - static_cast<double>(bd.w) * 1.5) < 1.0);
    LNV_CHECK(fabs(ur.height - static_cast<double>(bd.h) * 1.5) < 1.0);

    IRawElementProviderFragment *hit_frag = nullptr;
    LNV_CHECK(SUCCEEDED(root_prov->ElementProviderFromPoint(ur.left + ur.width * 0.5, ur.top + ur.height * 0.5,
                                                            &hit_frag)));
    LNV_REQUIRE(hit_frag != nullptr);
    LNV_CHECK(hit_frag == btn_frag);
    hit_frag->Release();

    /* Move window and confirm screen bounding rectangle updates live (no stale cache) */
    SetWindowPos(hwnd, nullptr, 160, 190, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    POINT origin2 = {0, 0};
    ClientToScreen(hwnd, &origin2);
    UiaRect ur2 = {};
    LNV_CHECK(SUCCEEDED(btn_frag->get_BoundingRectangle(&ur2)));
    LNV_CHECK(fabs(ur2.left - (static_cast<double>(origin2.x) + static_cast<double>(bd.x) * 1.5)) < 1.0);
    LNV_CHECK(fabs(ur2.top - (static_cast<double>(origin2.y) + static_cast<double>(bd.y) * 1.5)) < 1.0);

    /* Cross-thread direct COM call (bypassing UIA Core) MUST return UIA_E_ELEMENTNOTAVAILABLE */
    CrossThreadArgs cta = {btn_frag, S_OK, S_OK, S_OK, S_OK};
    HANDLE th = CreateThread(nullptr, 0, cross_thread_direct_call_proc, &cta, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    WaitForSingleObject(th, 5000u);
    CloseHandle(th);
    LNV_CHECK(cta.hr_opts == kHrNotAvailable);
    LNV_CHECK(cta.hr_prop == kHrNotAvailable);
    LNV_CHECK(cta.hr_nav == kHrNotAvailable);
    LNV_CHECK(cta.hr_invoke == kHrNotAvailable);
    LNV_CHECK_EQ_U64(cc.clicks, 1u); /* untouched by cross-thread call */

    btn_simple->Release();
    btn_frag->Release();
    root_frag->Release();
    root_prov->Release();

    lnv_a11y_win32_destroy(bridge);
    DestroyWindow(hwnd);
    destroy_headless_ui(ctx, dev, r2d, ui);
    OleUninitialize();
}

/* ---- Test 2: COM apartment rules + 50x open/close + delayed client Release() ------------------- */

static void test_a11y_com_apartment_and_lifecycle(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    bool owns_ole = (co_hr == S_OK || co_hr == S_FALSE);
    LNV_REQUIRE(owns_ole);

    /* 2a. RFC-0013 §3.5 Media MF MTA tolerance on STA UI thread */
    HRESULT mf_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    LNV_CHECK(mf_hr == RPC_E_CHANGED_MODE); /* MUST NOT call CoUninitialize on RPC_E_CHANGED_MODE */

    /* 2b. MTA thread -> lnv_a11y_win32_create returns LNV_ERR_PRECONDITION */
    MtaCreateArgs ma = {LNV_OK};
    HANDLE th = CreateThread(nullptr, 0, mta_thread_create_proc, &ma, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    WaitForSingleObject(th, 10000u);
    CloseHandle(th);
    LNV_CHECK_EQ_INT(ma.result, LNV_ERR_PRECONDITION);

    /* 2c. 50x open/close + delayed client Release() after bridge & UI destroy (ASan 0 UAF / 0 leaks) */
    for (int iter = 0; iter < 50; ++iter) {
        LnvContext *ctx = nullptr;
        LnvGpuDevice *dev = nullptr;
        LnvRender2D *r2d = nullptr;
        LnvUi *ui = nullptr;
        LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);

        LnvNode root = lnv_ui_root(ui);
        LnvNode btn = {0u};
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
        LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Ephemeral"));
        LNV_CHECK_OK(lnv_node_append(ui, root, btn));

        HWND hwnd = create_test_hwnd(20, 20, 200, 120, false);
        LNV_REQUIRE(hwnd != nullptr);

        LnvA11yWin32Bridge *bridge = nullptr;
        LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);

        /* Hold extra client refs to BOTH root and button across destroy */
        IRawElementProviderFragmentRoot *root_prov = nullptr;
        IRawElementProviderFragment *root_frag = nullptr;
        IRawElementProviderFragment *btn_frag = nullptr;
        LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));
        LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                        reinterpret_cast<void **>(&root_frag))));
        LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &btn_frag)) && btn_frag != nullptr);
        LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 2u);

        /* Destroy bridge, UI, and HWND while client still holds COM refs! */
        lnv_a11y_win32_destroy(bridge);
        destroy_headless_ui(ctx, dev, r2d, ui);
        DestroyWindow(hwnd);

        /* Post-destroy COM calls must safely return UIA_E_ELEMENTNOTAVAILABLE (zero UAF!) */
        IRawElementProviderSimple *s = nullptr;
        LNV_CHECK(SUCCEEDED(btn_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                     reinterpret_cast<void **>(&s))));
        if (s != nullptr) {
            ProviderOptions opts = ProviderOptions_ClientSideProvider;
            LNV_CHECK(s->get_ProviderOptions(&opts) == kHrNotAvailable);
            VARIANT v;
            VariantInit(&v);
            LNV_CHECK(s->GetPropertyValue(UIA_NamePropertyId, &v) == kHrNotAvailable);
            VariantClear(&v);
            s->Release();
        }
        IRawElementProviderFragment *nav = nullptr;
        LNV_CHECK(btn_frag->Navigate(NavigateDirection_Parent, &nav) == kHrNotAvailable);
        if (nav != nullptr) nav->Release();

        /* Delayed Release(): drops COM refcount to 0 and frees provider + core cleanly */
        btn_frag->Release();
        root_frag->Release();
        root_prov->Release();
    }

    OleUninitialize();
}

/* ---- Test 3: Real IUIAutomation client feasibility probe (Windows CI runner check) ------------- */

struct UiaClientProbeArgs {
    HWND     hwnd;
    HANDLE   done_event;
    bool     client_created;
    bool     found_root;
    bool     found_button;
    bool     name_matched;
    bool     bounds_valid;
    bool     invoked_ok;
    HRESULT  last_hr;
    char     diag[256];
};

static DWORD WINAPI uia_client_probe_thread(LPVOID param)
{
    UiaClientProbeArgs *a = static_cast<UiaClientProbeArgs *>(param);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool init_ok = SUCCEEDED(hr);
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root_el = nullptr;
    IUIAutomationCondition *cond = nullptr;
    IUIAutomationElement *btn_el = nullptr;

    if (!init_ok) {
        a->last_hr = hr;
        (void)snprintf(a->diag, sizeof(a->diag), "CoInitializeEx(MTA) failed 0x%08lx", (unsigned long)hr);
        goto done;
    }

    hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                          reinterpret_cast<void **>(&uia));
    if (FAILED(hr) || uia == nullptr) {
        a->last_hr = hr;
        (void)snprintf(a->diag, sizeof(a->diag), "CoCreateInstance(CUIAutomation) failed 0x%08lx", (unsigned long)hr);
        goto done;
    }
    a->client_created = true;

    hr = uia->ElementFromHandle(a->hwnd, &root_el);
    if (FAILED(hr) || root_el == nullptr) {
        a->last_hr = hr;
        (void)snprintf(a->diag, sizeof(a->diag), "ElementFromHandle failed 0x%08lx", (unsigned long)hr);
        goto done;
    }
    a->found_root = true;

    {
        IUIAutomationCondition *c_ct = nullptr;
        IUIAutomationCondition *c_name = nullptr;
        VARIANT v_ct, v_name;
        VariantInit(&v_ct);
        v_ct.vt = VT_I4;
        v_ct.lVal = UIA_ButtonControlTypeId;
        hr = uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v_ct, &c_ct);
        VariantClear(&v_ct);
        if (SUCCEEDED(hr) && c_ct != nullptr) {
            VariantInit(&v_name);
            v_name.vt = VT_BSTR;
            v_name.bstrVal = SysAllocString(L"Probe Launch");
            hr = uia->CreatePropertyCondition(UIA_NamePropertyId, v_name, &c_name);
            VariantClear(&v_name);
        }
        if (SUCCEEDED(hr) && c_ct != nullptr && c_name != nullptr) {
            hr = uia->CreateAndCondition(c_ct, c_name, &cond);
        }
        if (c_ct != nullptr) c_ct->Release();
        if (c_name != nullptr) c_name->Release();
    }
    if (FAILED(hr) || cond == nullptr) {
        a->last_hr = hr;
        (void)snprintf(a->diag, sizeof(a->diag), "CreatePropertyCondition failed 0x%08lx", (unsigned long)hr);
        goto done;
    }

    hr = root_el->FindFirst(TreeScope_Descendants, cond, &btn_el);
    if (FAILED(hr) || btn_el == nullptr) {
        a->last_hr = hr;
        (void)snprintf(a->diag, sizeof(a->diag), "FindFirst(Button) failed/null 0x%08lx", (unsigned long)hr);
        goto done;
    }
    a->found_button = true;

    {
        BSTR bname = nullptr;
        if (SUCCEEDED(btn_el->get_CurrentName(&bname)) && bname != nullptr) {
            a->name_matched = (wcscmp(bname, L"Probe Launch") == 0);
            SysFreeString(bname);
        }
        RECT rc = {};
        if (SUCCEEDED(btn_el->get_CurrentBoundingRectangle(&rc))) {
            a->bounds_valid = ((rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0);
        }
        IUIAutomationInvokePattern *inv = nullptr;
        hr = btn_el->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
                                         reinterpret_cast<void **>(&inv));
        if (SUCCEEDED(hr) && inv != nullptr) {
            hr = inv->Invoke();
            a->invoked_ok = SUCCEEDED(hr);
            inv->Release();
        }
        a->last_hr = hr;
    }

done:
    if (btn_el != nullptr) btn_el->Release();
    if (cond != nullptr) cond->Release();
    if (root_el != nullptr) root_el->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->done_event);
    return 0u;
}

/* Hold an outer STA across multiple live IUIAutomation client tests on the same thread:
 * UIAutomationCore.dll caches per-thread STA marshaling state on the first
 * UiaReturnRawElementProvider call; tearing down the thread's STA to refcount 0 and
 * re-initializing it causes subsequent UiaReturnRawElementProvider calls to fail with
 * E_INVALIDARG (0x80070057). Paired with atexit(OleUninitialize). */
static bool g_uia_outer_sta_held = false;

static void release_uia_outer_sta(void)
{
    if (g_uia_outer_sta_held) {
        g_uia_outer_sta_held = false;
        OleUninitialize();
    }
}

static void ensure_uia_outer_sta(void)
{
    if (!g_uia_outer_sta_held) {
        HRESULT hr = OleInitialize(nullptr);
        if (hr == S_OK || hr == S_FALSE) {
            g_uia_outer_sta_held = true;
            (void)atexit(release_uia_outer_sta);
        }
    }
}

/* Drain queued Win32 STA messages and pump LnvApp while waiting for `h`, so cross-apartment
 * UIA calls marshaled onto this STA thread (e.g. inv->Invoke()) cannot deadlock during either
 * the probe wait or thread teardown join. Returns true iff `h` became signaled. */
static bool pump_wait_uia_handle_(HANDLE h, LnvApp *app, bool *quit, ULONGLONG timeout_ms)
{
    ULONGLONG start_ms = GetTickCount64();
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        (void)lnv_app_poll(app, quit);
        if (WaitForSingleObject(h, 0u) == WAIT_OBJECT_0) return true;
        ULONGLONG elapsed = GetTickCount64() - start_ms;
        if (elapsed >= timeout_ms) return false;
        ULONGLONG rem = timeout_ms - elapsed;
        DWORD slice = (rem > 20u) ? 20u : static_cast<DWORD>(rem);
        DWORD wr = MsgWaitForMultipleObjects(1u, &h, FALSE, slice, QS_ALLINPUT);
        if (wr == WAIT_OBJECT_0) return true;
        if (wr == WAIT_FAILED) return false;
    }
}

static void test_a11y_uia_client_probe(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvApp *app = nullptr;
    LnvWindow *win = nullptr;
    LnvWindow *win_no_a11y = nullptr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_D3D11;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.gpu = &gd;
    LnvResult r = lnv_app_create(ctx, &ad, &app);
    LNV_REQUIRE(r == LNV_OK);

    /* Verify LNV_PLATFORM_WINDOW_NO_A11Y disables the bridge */
    wd.title = "No A11y Window";
    wd.width = 240;
    wd.height = 160;
    wd.ui = true;
    wd.flags = LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_NO_A11Y;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win_no_a11y) == LNV_OK);
    LNV_CHECK(!lnv_window_a11y_active(win_no_a11y));
    lnv_window_destroy(win_no_a11y);

    /* Create real UI window with Windows UIA bridge active */
    wd.title = "Lunivect UIA CI Probe";
    wd.width = 360;
    wd.height = 240;
    wd.ui = true;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    LNV_CHECK(lnv_window_a11y_active(win));

    LnvUi *ui = lnv_window_ui(win);
    LNV_REQUIRE(ui != nullptr);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LnvNode root = lnv_ui_root(ui);
    LnvNode btn = {0u};
    ClickCounter cc = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Probe Launch"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, on_button_click, &cc, nullptr));
    LNV_CHECK_OK(lnv_node_append(ui, root, btn));

    bool quit = false;
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    LnvNativeSurface surf = {};
    LNV_REQUIRE(lnv_platform_window_native_surface(lnv_window_platform(win), &surf) == LNV_OK);
    LNV_REQUIRE(surf.kind == LNV_NATIVE_SURFACE_WIN32 && surf.window != nullptr);

    UiaClientProbeArgs probe = {};
    probe.hwnd = static_cast<HWND>(surf.window);
    probe.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(probe.done_event != nullptr);

    HANDLE th = CreateThread(nullptr, 0, uia_client_probe_thread, &probe, 0, nullptr);
    LNV_REQUIRE(th != nullptr);

    /* Pump STA Win32 messages via MsgWaitForMultipleObjects so UIA Core marshaled calls
     * (including inv->Invoke()) run promptly and never deadlock during join (KI-289). */
    bool done = pump_wait_uia_handle_(probe.done_event, app, &quit, 15000u);
    if (!done) {
        (void)snprintf(probe.diag, sizeof(probe.diag), "timed out waiting for IUIAutomation probe thread");
    }
    bool joined = pump_wait_uia_handle_(th, app, &quit, 5000u);
    if (!joined) {
        (void)snprintf(probe.diag, sizeof(probe.diag),
                       "probe thread failed to exit within 5s teardown window");
        LNV_CHECK(joined);
    }
    CloseHandle(th);
    CloseHandle(probe.done_event);

    if (probe.found_button && probe.name_matched && probe.bounds_valid && probe.invoked_ok && cc.clicks == 1u) {
        printf("[UIA-CI-PROBE] IUIAutomation client traversal + Invoke: PASS (clicks=%u)\n", (unsigned)cc.clicks);
    } else {
        printf("[UIA-CI-PROBE] IUIAutomation client restricted/incomplete: client=%d root=%d btn=%d name=%d bounds=%d inv=%d clicks=%u hr=0x%08lx (%s)\n",
               probe.client_created ? 1 : 0, probe.found_root ? 1 : 0, probe.found_button ? 1 : 0,
               probe.name_matched ? 1 : 0, probe.bounds_valid ? 1 : 0, probe.invoked_ok ? 1 : 0,
               (unsigned)cc.clicks, (unsigned long)probe.last_hr, probe.diag);
    }
    fflush(stdout);

    /* Invariant: if IUIAutomation found the button, its properties and Invoke MUST be accurate. */
    if (probe.found_button) {
        LNV_CHECK(probe.name_matched);
        LNV_CHECK(probe.bounds_valid);
        LNV_CHECK(probe.invoked_ok);
        LNV_CHECK_EQ_U64(cc.clicks, 1u);
    }

    lnv_window_destroy(win);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}

/* ---- Helpers for Gallery widgets & IUIAutomation client automation ----------------------------- */

struct DemoListModel {
    LnvListModel base;
    uint32_t     row_count;
};

static uint32_t demo_list_count(const LnvListModel *m)
{
    return reinterpret_cast<const DemoListModel *>(m)->row_count;
}
static LnvResult demo_list_sub(LnvListModel *, LnvListModelChangedFn, void *, uint64_t *tok)
{
    if (tok != nullptr) *tok = 1u;
    return LNV_OK;
}
static void demo_list_unsub(LnvListModel *, uint64_t) {}

static const LnvListModelVtbl g_demo_list_vtbl = {
    static_cast<uint32_t>(sizeof(LnvListModelVtbl)),
    demo_list_count,
    nullptr,
    nullptr,
    nullptr,
    demo_list_sub,
    demo_list_unsub,
};

static LnvResult demo_list_create_item(LnvUi *ui, uint32_t, void *, LnvNode *out_node)
{
    LnvNode row = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &row);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_length(ui, row, LNV_PROP_HEIGHT, lnv_length_dp(28.0f));
    *out_node = row;
    return LNV_OK;
}

static void demo_list_bind_item(LnvUi *ui, LnvNode item, const LnvListModel *, uint32_t index, void *)
{
    char buf[48];
    (void)snprintf(buf, sizeof(buf), "Row %u", (unsigned)(index + 1u));
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
    (void)lnv_node_set_string(ui, item, LNV_PROP_ACCESSIBLE_NAME, buf);
}

/* ---- Test 4: ITextProvider / ITextRangeProvider (Character / Word / Document + Password) ------- */

/* Custom password test widget that supplies a non-empty value_text with spaces/punctuation
 * alongside LNV_SEM_FLAG_IS_PASSWORD, proving the UIA bridge itself masks plaintext, treats
 * Word/Line/Paragraph as Document (never exposing word boundaries), and disables FindText. */
static LnvResult masked_pwd_sem_info(const LnvWidgetSelf *, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_TEXT_FIELD;
    io_info->base.name = "Masked Secret";
    io_info->base.value_text = "abc def!1";
    io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
    return LNV_OK;
}

static LnvWidgetCallbacks g_masked_pwd_cb = {
    static_cast<uint32_t>(sizeof(LnvWidgetCallbacks)),
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    masked_pwd_sem_info,
    nullptr,
    nullptr,
    nullptr, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, nullptr, nullptr
};

static LnvResult many_rect_sem_info(const LnvWidgetSelf *, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_TEXT_FIELD;
    io_info->base.name = "Many Rect Text";
    io_info->base.value_text = "many";
    return LNV_OK;
}

static LnvResult many_rect_sem_rects(const LnvWidgetSelf *, uint32_t, uint32_t, uint32_t,
                                     LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    const uint32_t k_total = 300u;
    uint32_t i;
    if (out_total != nullptr) *out_total = k_total;
    if (out_rects != nullptr) {
        uint32_t n = max_rects < k_total ? max_rects : k_total;
        for (i = 0u; i < n; ++i) {
            out_rects[i] = lnv_rect(4.0f, static_cast<float>(i) * 10.0f, 50.0f, 8.0f);
        }
    }
    return LNV_OK;
}

static LnvWidgetCallbacks g_many_rect_cb = {
    static_cast<uint32_t>(sizeof(LnvWidgetCallbacks)),
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, many_rect_sem_info, nullptr, nullptr, nullptr,
    nullptr, many_rect_sem_rects, nullptr, NULL, NULL, NULL, NULL, NULL, nullptr, nullptr
};

static void test_a11y_text_units_and_password(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);

    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);

    LnvWidgetClassDesc pwd_desc = {};
    pwd_desc.size = static_cast<uint32_t>(sizeof(pwd_desc));
    pwd_desc.name = "TestMaskedPwd";
    pwd_desc.content = LNV_CONTENT_NONE;
    pwd_desc.semantic_role = LNV_ROLE_TEXT_FIELD;
    pwd_desc.focusable = true;
    pwd_desc.callbacks = &g_masked_pwd_cb;
    LnvWidgetClassId pwd_cls = 0u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &pwd_desc, &pwd_cls) == LNV_OK);

    LnvWidgetClassDesc many_desc = {};
    many_desc.size = static_cast<uint32_t>(sizeof(many_desc));
    many_desc.name = "TestManyRectText";
    many_desc.content = LNV_CONTENT_NONE;
    many_desc.semantic_role = LNV_ROLE_TEXT_FIELD;
    many_desc.focusable = true;
    many_desc.callbacks = &g_many_rect_cb;
    LnvWidgetClassId many_cls = 0u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &many_desc, &many_cls) == LNV_OK);

    LnvNode root = lnv_ui_root(ui);
    LnvNode tf = {0u};
    LnvNode pw = {0u};
    LnvNode pw2 = {0u};
    LnvNode many_n = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "Bio"));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_TEXT, "Hello \xE4\xB8\x96\xE7\x95\x8C foo hello"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, tf));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pw));
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_ACCESSIBLE_NAME, "Passcode"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pw, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_TEXT, "Secret123"));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, pw));

    LNV_CHECK_OK(lnv_node_create(ui, pwd_cls, &pw2));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw2, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw2, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, pw2));

    LNV_CHECK_OK(lnv_node_create(ui, many_cls, &many_n));
    LNV_CHECK_OK(lnv_node_set_length(ui, many_n, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, many_n, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, many_n));

    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 400.0f;
    fi.height = 200.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    HWND hwnd = create_test_hwnd(40, 40, 400, 200, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);

    IRawElementProviderFragmentRoot *root_prov = nullptr;
    IRawElementProviderFragment *root_frag = nullptr;
    IRawElementProviderFragment *tf_frag = nullptr;
    IRawElementProviderFragment *pw_frag = nullptr;
    IRawElementProviderFragment *pw2_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));
    LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                    reinterpret_cast<void **>(&root_frag))));
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &tf_frag)) && tf_frag != nullptr);
    LNV_REQUIRE(SUCCEEDED(tf_frag->Navigate(NavigateDirection_NextSibling, &pw_frag)) && pw_frag != nullptr);
    LNV_REQUIRE(SUCCEEDED(pw_frag->Navigate(NavigateDirection_NextSibling, &pw2_frag)) && pw2_frag != nullptr);

    /* Normal TextField: ITextProvider + Character / Word / Document units (incl. UTF-8 CJK). */
    IRawElementProviderSimple *tf_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(tf_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                  reinterpret_cast<void **>(&tf_simple))));
    IUnknown *tp_unk = nullptr;
    LNV_REQUIRE(SUCCEEDED(tf_simple->GetPatternProvider(UIA_TextPatternId, &tp_unk)) && tp_unk != nullptr);
    ITextProvider *tp = nullptr;
    LNV_REQUIRE(SUCCEEDED(tp_unk->QueryInterface(IID_ITextProvider, reinterpret_cast<void **>(&tp))));

    ITextRangeProvider *doc_rng = nullptr;
    LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&doc_rng)) && doc_rng != nullptr);
    BSTR full_txt = nullptr;
    LNV_CHECK(SUCCEEDED(doc_rng->GetText(-1, &full_txt)) && full_txt != nullptr);
    LNV_CHECK(full_txt != nullptr && wcscmp(full_txt, L"Hello \u4E16\u754C foo hello") == 0);
    if (full_txt != nullptr) SysFreeString(full_txt);

    /* Character unit: collapse to start, expand to first character 'H', move 6 chars -> '\u4E16' (世). */
    ITextRangeProvider *ch_rng = nullptr;
    LNV_REQUIRE(SUCCEEDED(doc_rng->Clone(&ch_rng)) && ch_rng != nullptr);
    int moved = 0;
    LNV_CHECK(SUCCEEDED(ch_rng->MoveEndpointByRange(TextPatternRangeEndpoint_End, ch_rng,
                                                    TextPatternRangeEndpoint_Start)));
    LNV_CHECK(SUCCEEDED(ch_rng->ExpandToEnclosingUnit(TextUnit_Character)));
    BSTR c0 = nullptr;
    LNV_CHECK(SUCCEEDED(ch_rng->GetText(-1, &c0)) && c0 != nullptr && wcscmp(c0, L"H") == 0);
    if (c0 != nullptr) SysFreeString(c0);

    LNV_CHECK(SUCCEEDED(ch_rng->Move(TextUnit_Character, 6, &moved)) && moved == 6);
    BSTR c6 = nullptr;
    LNV_CHECK(SUCCEEDED(ch_rng->GetText(-1, &c6)) && c6 != nullptr && wcscmp(c6, L"\u4E16") == 0);
    if (c6 != nullptr) SysFreeString(c6);

    /* Word unit: expand at start -> "Hello". */
    ITextRangeProvider *w_rng = nullptr;
    LNV_REQUIRE(SUCCEEDED(doc_rng->Clone(&w_rng)) && w_rng != nullptr);
    LNV_CHECK(SUCCEEDED(w_rng->MoveEndpointByRange(TextPatternRangeEndpoint_End, w_rng,
                                                   TextPatternRangeEndpoint_Start)));
    LNV_CHECK(SUCCEEDED(w_rng->ExpandToEnclosingUnit(TextUnit_Word)));
    BSTR w0 = nullptr;
    LNV_CHECK(SUCCEEDED(w_rng->GetText(-1, &w0)) && w0 != nullptr && wcscmp(w0, L"Hello") == 0);
    if (w0 != nullptr) SysFreeString(w0);

    /* Document unit: expands single-char range back to entire document. */
    LNV_CHECK(SUCCEEDED(ch_rng->ExpandToEnclosingUnit(TextUnit_Document)));
    BSTR dtxt = nullptr;
    LNV_CHECK(SUCCEEDED(ch_rng->GetText(-1, &dtxt)) && dtxt != nullptr &&
              wcscmp(dtxt, L"Hello \u4E16\u754C foo hello") == 0);
    if (dtxt != nullptr) SysFreeString(dtxt);

    /* FindText: forward case-sensitive, forward ignore-case, backward ignore-case, and miss. */
    {
        BSTR q_lo = SysAllocString(L"hello");
        BSTR q_up = SysAllocString(L"HELLO");
        BSTR q_miss = SysAllocString(L"absent");
        ITextRangeProvider *r_fwd_cs = nullptr;
        ITextRangeProvider *r_fwd_ic = nullptr;
        ITextRangeProvider *r_bwd_ic = nullptr;
        ITextRangeProvider *r_miss = nullptr;
        int cmp_val = 0;

        /* Case-sensitive forward "hello" matches the trailing lowercase occurrence. */
        LNV_CHECK(SUCCEEDED(doc_rng->FindText(q_lo, FALSE, FALSE, &r_fwd_cs)) && r_fwd_cs != nullptr);
        if (r_fwd_cs != nullptr) {
            BSTR m = nullptr;
            LNV_CHECK(SUCCEEDED(r_fwd_cs->GetText(-1, &m)) && m != nullptr && wcscmp(m, L"hello") == 0);
            if (m != nullptr) SysFreeString(m);
            LNV_CHECK(SUCCEEDED(r_fwd_cs->CompareEndpoints(TextPatternRangeEndpoint_End, doc_rng,
                                                           TextPatternRangeEndpoint_End, &cmp_val)) &&
                      cmp_val == 0);
            r_fwd_cs->Release();
        }
        /* Ignore-case forward "HELLO" matches the leading "Hello". */
        LNV_CHECK(SUCCEEDED(doc_rng->FindText(q_up, FALSE, TRUE, &r_fwd_ic)) && r_fwd_ic != nullptr);
        if (r_fwd_ic != nullptr) {
            BSTR m = nullptr;
            LNV_CHECK(SUCCEEDED(r_fwd_ic->GetText(-1, &m)) && m != nullptr && wcscmp(m, L"Hello") == 0);
            if (m != nullptr) SysFreeString(m);
            LNV_CHECK(SUCCEEDED(r_fwd_ic->CompareEndpoints(TextPatternRangeEndpoint_Start, doc_rng,
                                                           TextPatternRangeEndpoint_Start, &cmp_val)) &&
                      cmp_val == 0);
            r_fwd_ic->Release();
        }
        /* Ignore-case backward "HELLO" matches the trailing "hello". */
        LNV_CHECK(SUCCEEDED(doc_rng->FindText(q_up, TRUE, TRUE, &r_bwd_ic)) && r_bwd_ic != nullptr);
        if (r_bwd_ic != nullptr) {
            BSTR m = nullptr;
            LNV_CHECK(SUCCEEDED(r_bwd_ic->GetText(-1, &m)) && m != nullptr && wcscmp(m, L"hello") == 0);
            if (m != nullptr) SysFreeString(m);
            LNV_CHECK(SUCCEEDED(r_bwd_ic->CompareEndpoints(TextPatternRangeEndpoint_End, doc_rng,
                                                           TextPatternRangeEndpoint_End, &cmp_val)) &&
                      cmp_val == 0);
            r_bwd_ic->Release();
        }
        LNV_CHECK(SUCCEEDED(doc_rng->FindText(q_miss, FALSE, FALSE, &r_miss)) && r_miss == nullptr);
        SysFreeString(q_lo);
        SysFreeString(q_up);
        SysFreeString(q_miss);
    }

    /* GetAttributeValue & FindAttribute: IsReadOnly true/false + UiaGetReservedNotSupportedValue + E_NOTIMPL. */
    {
        VARIANT v_ro;
        VariantInit(&v_ro);
        LNV_CHECK(SUCCEEDED(doc_rng->GetAttributeValue(UIA_IsReadOnlyAttributeId, &v_ro)));
        LNV_CHECK(v_ro.vt == VT_BOOL && v_ro.boolVal == VARIANT_FALSE);
        VariantClear(&v_ro);

        VARIANT want_false, want_true;
        VariantInit(&want_false);
        want_false.vt = VT_BOOL;
        want_false.boolVal = VARIANT_FALSE;
        VariantInit(&want_true);
        want_true.vt = VT_BOOL;
        want_true.boolVal = VARIANT_TRUE;

        ITextRangeProvider *fa_hit = nullptr;
        ITextRangeProvider *fa_miss = nullptr;
        LNV_CHECK(SUCCEEDED(doc_rng->FindAttribute(UIA_IsReadOnlyAttributeId, want_false, FALSE, &fa_hit)) &&
                  fa_hit != nullptr);
        if (fa_hit != nullptr) fa_hit->Release();
        LNV_CHECK(SUCCEEDED(doc_rng->FindAttribute(UIA_IsReadOnlyAttributeId, want_true, FALSE, &fa_miss)) &&
                  fa_miss == nullptr);

        /* Toggle TextField to read-only and verify IsReadOnly reflects TRUE. */
        LNV_CHECK_OK(lnv_node_set_bool(ui, tf, LNV_PROP_READ_ONLY, true));
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        VariantInit(&v_ro);
        LNV_CHECK(SUCCEEDED(doc_rng->GetAttributeValue(UIA_IsReadOnlyAttributeId, &v_ro)));
        LNV_CHECK(v_ro.vt == VT_BOOL && v_ro.boolVal == VARIANT_TRUE);
        VariantClear(&v_ro);
        LNV_CHECK(SUCCEEDED(doc_rng->FindAttribute(UIA_IsReadOnlyAttributeId, want_true, FALSE, &fa_hit)) &&
                  fa_hit != nullptr);
        if (fa_hit != nullptr) fa_hit->Release();

        /* Unknown attribute MUST return UiaGetReservedNotSupportedValue (VT_UNKNOWN), NOT VT_EMPTY. */
        VARIANT v_unsup;
        VariantInit(&v_unsup);
        LNV_CHECK(SUCCEEDED(doc_rng->GetAttributeValue(UIA_FontNameAttributeId, &v_unsup)));
        LNV_CHECK(v_unsup.vt == VT_UNKNOWN && v_unsup.punkVal != nullptr);
        HMODULE uia_mod = GetModuleHandleW(L"UIAutomationCore.dll");
        typedef HRESULT(WINAPI * FnGetNS)(IUnknown **);
        FnGetNS fn_ns = uia_mod ? reinterpret_cast<FnGetNS>(GetProcAddress(uia_mod, "UiaGetReservedNotSupportedValue"))
                                : nullptr;
        if (fn_ns != nullptr) {
            IUnknown *ns_sentinel = nullptr;
            LNV_CHECK(SUCCEEDED(fn_ns(&ns_sentinel)) && ns_sentinel != nullptr);
            LNV_CHECK(v_unsup.punkVal == ns_sentinel);
            if (ns_sentinel != nullptr) ns_sentinel->Release();
        }
        VariantClear(&v_unsup);

        /* Unsupported FindAttribute returns E_NOTIMPL; GetBoundingRectangles & RangeFromPoint succeed (RFC-0023 §4). */
        ITextRangeProvider *fa_unsup = nullptr;
        LNV_CHECK(doc_rng->FindAttribute(UIA_FontNameAttributeId, want_false, FALSE, &fa_unsup) == E_NOTIMPL);
        SAFEARRAY *rects = nullptr;
        LNV_CHECK(SUCCEEDED(doc_rng->GetBoundingRectangles(&rects)) && rects != nullptr);
        if (rects != nullptr) SafeArrayDestroy(rects);
        UiaPoint pt = {10.0, 10.0};
        ITextRangeProvider *rfp = nullptr;
        LNV_CHECK(SUCCEEDED(tp->RangeFromPoint(pt, &rfp)) && rfp != nullptr);
        if (rfp != nullptr) rfp->Release();
    }

    /* Built-in Password TextField: IsPassword == TRUE and Value/TextRange/FindText never leak plaintext. */
    IRawElementProviderSimple *pw_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                  reinterpret_cast<void **>(&pw_simple))));
    VARIANT v_pw;
    VariantInit(&v_pw);
    LNV_CHECK(SUCCEEDED(pw_simple->GetPropertyValue(UIA_IsPasswordPropertyId, &v_pw)));
    LNV_CHECK(v_pw.vt == VT_BOOL && v_pw.boolVal == VARIANT_TRUE);
    VariantClear(&v_pw);

    IUnknown *pw_val_unk = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_simple->GetPatternProvider(UIA_ValuePatternId, &pw_val_unk)) && pw_val_unk != nullptr);
    IValueProvider *pw_val = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_val_unk->QueryInterface(IID_IValueProvider, reinterpret_cast<void **>(&pw_val))));
    BSTR masked = nullptr;
    LNV_CHECK(SUCCEEDED(pw_val->get_Value(&masked)) && masked != nullptr && wcscmp(masked, L"") == 0 &&
              wcsstr(masked, L"Secret") == nullptr);
    if (masked != nullptr) SysFreeString(masked);
    pw_val->Release();
    pw_val_unk->Release();

    IUnknown *pw_tp_unk = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_simple->GetPatternProvider(UIA_TextPatternId, &pw_tp_unk)) && pw_tp_unk != nullptr);
    ITextProvider *pw_tp = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_tp_unk->QueryInterface(IID_ITextProvider, reinterpret_cast<void **>(&pw_tp))));
    ITextRangeProvider *pw_doc = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw_tp->get_DocumentRange(&pw_doc)) && pw_doc != nullptr);
    BSTR masked_doc = nullptr;
    LNV_CHECK(SUCCEEDED(pw_doc->GetText(-1, &masked_doc)) && masked_doc != nullptr &&
              wcscmp(masked_doc, L"") == 0 && wcsstr(masked_doc, L"Secret") == nullptr);
    if (masked_doc != nullptr) SysFreeString(masked_doc);
    {
        BSTR q_sec = SysAllocString(L"Secret");
        ITextRangeProvider *pw_found = nullptr;
        LNV_CHECK(SUCCEEDED(pw_doc->FindText(q_sec, FALSE, TRUE, &pw_found)) && pw_found == nullptr);
        SysFreeString(q_sec);
    }
    pw_doc->Release();
    pw_tp->Release();
    pw_tp_unk->Release();

    /* Custom non-empty password widget ("abc def!1"): proves Word/Line/Paragraph map to Document,
     * Move(Word, 1) jumps directly from start to end without exposing spaces/punctuation, and
     * FindText returns NULL. */
    IRawElementProviderSimple *pw2_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw2_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                   reinterpret_cast<void **>(&pw2_simple))));
    IUnknown *pw2_tp_unk = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw2_simple->GetPatternProvider(UIA_TextPatternId, &pw2_tp_unk)) && pw2_tp_unk != nullptr);
    ITextProvider *pw2_tp = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw2_tp_unk->QueryInterface(IID_ITextProvider, reinterpret_cast<void **>(&pw2_tp))));
    ITextRangeProvider *pw2_doc = nullptr;
    LNV_REQUIRE(SUCCEEDED(pw2_tp->get_DocumentRange(&pw2_doc)) && pw2_doc != nullptr);
    {
        BSTR m_all = nullptr;
        LNV_CHECK(SUCCEEDED(pw2_doc->GetText(-1, &m_all)) && m_all != nullptr && wcscmp(m_all, L"*********") == 0);
        if (m_all != nullptr) SysFreeString(m_all);

        /* ExpandToEnclosingUnit(Word) from start covers the entire field, NOT just "abc". */
        ITextRangeProvider *pw2_w = nullptr;
        LNV_REQUIRE(SUCCEEDED(pw2_doc->Clone(&pw2_w)) && pw2_w != nullptr);
        LNV_CHECK(SUCCEEDED(pw2_w->MoveEndpointByRange(TextPatternRangeEndpoint_End, pw2_w,
                                                       TextPatternRangeEndpoint_Start)));
        LNV_CHECK(SUCCEEDED(pw2_w->ExpandToEnclosingUnit(TextUnit_Word)));
        BSTR m_word = nullptr;
        LNV_CHECK(SUCCEEDED(pw2_w->GetText(-1, &m_word)) && m_word != nullptr && wcscmp(m_word, L"*********") == 0);
        if (m_word != nullptr) SysFreeString(m_word);

        /* Collapse to start and Move(Word, 1) -> jumps straight to end in 1 step (0 further steps). */
        LNV_CHECK(SUCCEEDED(pw2_w->MoveEndpointByRange(TextPatternRangeEndpoint_End, pw2_w,
                                                       TextPatternRangeEndpoint_Start)));
        int pw_moved = 0;
        LNV_CHECK(SUCCEEDED(pw2_w->Move(TextUnit_Word, 1, &pw_moved)) && pw_moved == 1);
        int cmp_end = -1;
        LNV_CHECK(SUCCEEDED(pw2_w->CompareEndpoints(TextPatternRangeEndpoint_Start, pw2_doc,
                                                    TextPatternRangeEndpoint_End, &cmp_end)) &&
                  cmp_end == 0);
        LNV_CHECK(SUCCEEDED(pw2_w->Move(TextUnit_Word, 1, &pw_moved)) && pw_moved == 0);

        /* Character unit still moves character by character (masked '*'). */
        ITextRangeProvider *pw2_ch = nullptr;
        LNV_REQUIRE(SUCCEEDED(pw2_doc->Clone(&pw2_ch)) && pw2_ch != nullptr);
        LNV_CHECK(SUCCEEDED(pw2_ch->MoveEndpointByRange(TextPatternRangeEndpoint_End, pw2_ch,
                                                        TextPatternRangeEndpoint_Start)));
        LNV_CHECK(SUCCEEDED(pw2_ch->ExpandToEnclosingUnit(TextUnit_Character)));
        BSTR m_ch = nullptr;
        LNV_CHECK(SUCCEEDED(pw2_ch->GetText(-1, &m_ch)) && m_ch != nullptr && wcscmp(m_ch, L"*") == 0);
        if (m_ch != nullptr) SysFreeString(m_ch);
        pw2_ch->Release();
        pw2_w->Release();

        /* FindText on password field ALWAYS returns NULL (for both plaintext and '*'). */
        BSTR q_abc = SysAllocString(L"abc");
        BSTR q_star = SysAllocString(L"*");
        ITextRangeProvider *f_pw = nullptr;
        LNV_CHECK(SUCCEEDED(pw2_doc->FindText(q_abc, FALSE, TRUE, &f_pw)) && f_pw == nullptr);
        LNV_CHECK(SUCCEEDED(pw2_doc->FindText(q_star, FALSE, FALSE, &f_pw)) && f_pw == nullptr);
        SysFreeString(q_abc);
        SysFreeString(q_star);
    }
    pw2_doc->Release();
    pw2_tp->Release();
    pw2_tp_unk->Release();
    pw2_simple->Release();

    /* Verify GetBoundingRectangles heap-reallocates without 256-rect truncation when total > 256. */
    {
        IRawElementProviderFragment *many_frag = nullptr;
        LNV_REQUIRE(SUCCEEDED(pw2_frag->Navigate(NavigateDirection_NextSibling, &many_frag)) && many_frag != nullptr);
        IRawElementProviderSimple *many_simple = nullptr;
        LNV_REQUIRE(SUCCEEDED(many_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                        reinterpret_cast<void **>(&many_simple))));
        IUnknown *many_tp_unk = nullptr;
        LNV_REQUIRE(SUCCEEDED(many_simple->GetPatternProvider(UIA_TextPatternId, &many_tp_unk)) &&
                    many_tp_unk != nullptr);
        ITextProvider *many_tp = nullptr;
        LNV_REQUIRE(SUCCEEDED(many_tp_unk->QueryInterface(IID_ITextProvider, reinterpret_cast<void **>(&many_tp))));
        ITextRangeProvider *many_doc = nullptr;
        LNV_REQUIRE(SUCCEEDED(many_tp->get_DocumentRange(&many_doc)) && many_doc != nullptr);
        SAFEARRAY *many_sa = nullptr;
        LNV_REQUIRE(SUCCEEDED(many_doc->GetBoundingRectangles(&many_sa)) && many_sa != nullptr);
        LONG lb = 0, ub = -1;
        LNV_CHECK(SUCCEEDED(SafeArrayGetLBound(many_sa, 1, &lb)) &&
                  SUCCEEDED(SafeArrayGetUBound(many_sa, 1, &ub)));
        LNV_CHECK((ub - lb + 1) == 300 * 4);
        SafeArrayDestroy(many_sa);
        many_doc->Release();
        many_tp->Release();
        many_tp_unk->Release();
        many_simple->Release();
        many_frag->Release();
    }
    pw2_frag->Release();

    w_rng->Release();
    ch_rng->Release();
    doc_rng->Release();
    tp->Release();
    tp_unk->Release();
    pw_simple->Release();
    tf_simple->Release();
    pw_frag->Release();
    tf_frag->Release();
    root_frag->Release();
    root_prov->Release();

    lnv_a11y_win32_destroy(bridge);
    DestroyWindow(hwnd);
    destroy_headless_ui(ctx, dev, r2d, ui);
    OleUninitialize();
}

/* ---- Test 5: 150% DPI on virtual children (SplitView/TabView) + dynamic node destroy ----------- */

static void test_a11y_dpi_150_virtual_and_dynamic_destroy(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);

    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED));

    LnvNode root = lnv_ui_root(ui);
    LnvNode col = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* SplitView with 2 panes -> virtual Thumb splitter child (KI-050). */
    LnvNode sv = {0u};
    LnvNode p1 = {0u}, p2 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_set_string(ui, sv, LNV_PROP_ACCESSIBLE_NAME, "MainSplit"));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &p1));
    LNV_CHECK_OK(lnv_node_set_string(ui, p1, LNV_PROP_TEXT, "LeftPane"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &p2));
    LNV_CHECK_OK(lnv_node_set_string(ui, p2, LNV_PROP_TEXT, "RightPane"));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p1));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p2));
    LNV_CHECK_OK(lnv_node_append(ui, col, sv));

    /* Ephemeral Button to test LNV_SEM_EVENT_NODE_DESTROYED selective provider disconnect. */
    LnvNode ephem = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &ephem));
    LNV_CHECK_OK(lnv_node_set_string(ui, ephem, LNV_PROP_ACCESSIBLE_NAME, "TempButton"));
    LNV_CHECK_OK(lnv_node_set_length(ui, ephem, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ephem, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, ephem));

    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.5f;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    HWND hwnd = create_test_hwnd(80, 90, 600, 450, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);
    lnv_a11y_win32_set_scale_override_for_test_(bridge, 1.5f);

    IRawElementProviderFragmentRoot *root_prov = nullptr;
    IRawElementProviderFragment *root_frag = nullptr;
    IRawElementProviderFragment *sv_frag = nullptr;
    IRawElementProviderFragment *ephem_frag = nullptr;
    IRawElementProviderFragment *splitter_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));
    LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                    reinterpret_cast<void **>(&root_frag))));
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &sv_frag)) && sv_frag != nullptr);
    LNV_REQUIRE(SUCCEEDED(sv_frag->Navigate(NavigateDirection_NextSibling, &ephem_frag)) && ephem_frag != nullptr);
    /* SplitView last child is virtual Splitter (sub_id = 1). */
    LNV_REQUIRE(SUCCEEDED(sv_frag->Navigate(NavigateDirection_LastChild, &splitter_frag)) && splitter_frag != nullptr);

    /* Verify virtual Splitter 150% DPI bounding rect & ElementProviderFromPoint round-trip! */
    UiaRect sr = {};
    LNV_CHECK(SUCCEEDED(splitter_frag->get_BoundingRectangle(&sr)));
    LNV_CHECK(sr.width > 0.0 && sr.height > 100.0);
    IRawElementProviderFragment *hit = nullptr;
    LNV_CHECK(SUCCEEDED(root_prov->ElementProviderFromPoint(sr.left + sr.width * 0.5, sr.top + sr.height * 0.5, &hit)));
    LNV_CHECK(hit == splitter_frag);
    if (hit != nullptr) hit->Release();

    /* Destroy ephem button -> observer receives LNV_SEM_EVENT_NODE_DESTROYED -> disconnects ONLY ephem_frag! */
    lnv_node_destroy(ui, ephem);
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    IRawElementProviderSimple *ephem_s = nullptr;
    LNV_REQUIRE(SUCCEEDED(ephem_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                     reinterpret_cast<void **>(&ephem_s))));
    ProviderOptions opts = ProviderOptions_ClientSideProvider;
    LNV_CHECK(ephem_s->get_ProviderOptions(&opts) == kHrNotAvailable);
    ephem_s->Release();

    /* Sibling SplitView virtual splitter remains alive and valid! */
    IRawElementProviderSimple *sp_s = nullptr;
    LNV_REQUIRE(SUCCEEDED(splitter_frag->QueryInterface(IID_IRawElementProviderSimple,
                                                        reinterpret_cast<void **>(&sp_s))));
    LNV_CHECK(SUCCEEDED(sp_s->get_ProviderOptions(&opts)));
    sp_s->Release();

    splitter_frag->Release();
    ephem_frag->Release();
    sv_frag->Release();
    root_frag->Release();
    root_prov->Release();

    lnv_a11y_win32_destroy(bridge);
    DestroyWindow(hwnd);
    destroy_headless_ui(ctx, dev, r2d, ui);
    OleUninitialize();
}

/* ---- Test 6: Real IUIAutomation client automation covering ALL Gallery widgets ----------------- */

struct GalleryClientArgs {
    HWND   hwnd;
    HANDLE done_event;
    bool   ok_button;
    bool   ok_checkbox;
    bool   ok_switch;
    bool   ok_radio;
    bool   ok_slider;
    bool   ok_progress;
    bool   ok_textfield_val;
    bool   ok_textfield_text;
    bool   ok_password;
    bool   ok_scrollview;
    bool   ok_listview;
    bool   ok_splitview;
    bool   ok_tabview;
    bool   ok_menuitem;
    bool   ok_dialog;
    bool   ok_live_text;
    bool   ok_image_canvas;
    bool   ok_dpi_hit;
    bool   ok_spinbox;
    bool   ok_textarea;
    bool   ok_combobox;
    bool   ok_toast;
    char   diag[256];
};

static IUIAutomationElement *find_by_ct_and_name(IUIAutomation *uia, IUIAutomationElement *root,
                                                 CONTROLTYPEID ct, const wchar_t *name)
{
    IUIAutomationCondition *c_ct = nullptr;
    IUIAutomationCondition *c_name = nullptr;
    IUIAutomationCondition *c_and = nullptr;
    IUIAutomationElement *el = nullptr;
    VARIANT v1, v2;
    VariantInit(&v1);
    v1.vt = VT_I4;
    v1.lVal = ct;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v1, &c_ct)) || c_ct == nullptr) return nullptr;
    VariantInit(&v2);
    v2.vt = VT_BSTR;
    v2.bstrVal = SysAllocString(name);
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NamePropertyId, v2, &c_name)) && c_name != nullptr) {
        if (SUCCEEDED(uia->CreateAndCondition(c_ct, c_name, &c_and)) && c_and != nullptr) {
            (void)root->FindFirst(TreeScope_Descendants, c_and, &el);
        }
    }
    VariantClear(&v2);
    if (c_and != nullptr) c_and->Release();
    if (c_name != nullptr) c_name->Release();
    c_ct->Release();
    return el;
}

static DWORD WINAPI gallery_uia_client_thread(LPVOID param)
{
    GalleryClientArgs *a = static_cast<GalleryClientArgs *>(param);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool init_ok = SUCCEEDED(hr);
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root = nullptr;

    if (!init_ok || FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                            reinterpret_cast<void **>(&uia))) ||
        uia == nullptr) {
        (void)snprintf(a->diag, sizeof(a->diag), "CoCreateInstance(CUIAutomation) failed");
        goto done;
    }
    if (FAILED(uia->ElementFromHandle(a->hwnd, &root)) || root == nullptr) {
        (void)snprintf(a->diag, sizeof(a->diag), "ElementFromHandle failed");
        goto done;
    }

    /* 1. Dialog (modal): WindowControlTypeId + IsModal == TRUE + Close() BEFORE interacting with main tree */
    if (IUIAutomationElement *dlg = find_by_ct_and_name(uia, root, UIA_WindowControlTypeId, L"Confirm Dialog")) {
        IUIAutomationWindowPattern *wp = nullptr;
        if (SUCCEEDED(dlg->GetCurrentPatternAs(UIA_WindowPatternId, IID_IUIAutomationWindowPattern,
                                               reinterpret_cast<void **>(&wp))) &&
            wp != nullptr) {
            BOOL is_modal = FALSE;
            if (SUCCEEDED(wp->get_CurrentIsModal(&is_modal)) && is_modal == TRUE) {
                if (SUCCEEDED(wp->Close())) a->ok_dialog = true;
            }
            wp->Release();
        }
        dlg->Release();
    }

    /* 2. Button: InvokePattern */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_ButtonControlTypeId, L"Gallery Button")) {
        IUIAutomationInvokePattern *inv = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
                                              reinterpret_cast<void **>(&inv))) &&
            inv != nullptr) {
            if (SUCCEEDED(inv->Invoke())) a->ok_button = true;
            inv->Release();
        }
        el->Release();
    }

    /* 3. CheckBox: TogglePattern (Off -> On) */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_CheckBoxControlTypeId, L"Agree Terms")) {
        IUIAutomationTogglePattern *tog = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_TogglePatternId, IID_IUIAutomationTogglePattern,
                                              reinterpret_cast<void **>(&tog))) &&
            tog != nullptr) {
            ToggleState s0 = ToggleState_On, s1 = ToggleState_Off;
            if (SUCCEEDED(tog->get_CurrentToggleState(&s0)) && s0 == ToggleState_Off && SUCCEEDED(tog->Toggle()) &&
                SUCCEEDED(tog->get_CurrentToggleState(&s1)) && s1 == ToggleState_On) {
                a->ok_checkbox = true;
            }
            tog->Release();
        }
        el->Release();
    }

    /* 4. Switch: TogglePattern (Off -> On) */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_CheckBoxControlTypeId, L"Dark Mode")) {
        IUIAutomationTogglePattern *tog = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_TogglePatternId, IID_IUIAutomationTogglePattern,
                                              reinterpret_cast<void **>(&tog))) &&
            tog != nullptr) {
            ToggleState s1 = ToggleState_Off;
            if (SUCCEEDED(tog->Toggle()) && SUCCEEDED(tog->get_CurrentToggleState(&s1)) && s1 == ToggleState_On) {
                a->ok_switch = true;
            }
            tog->Release();
        }
        el->Release();
    }

    /* 5. RadioButton: SelectionItemPattern */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_RadioButtonControlTypeId, L"Option B")) {
        IUIAutomationSelectionItemPattern *si = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                              reinterpret_cast<void **>(&si))) &&
            si != nullptr) {
            BOOL sel = FALSE;
            if (SUCCEEDED(si->Select()) && SUCCEEDED(si->get_CurrentIsSelected(&sel)) && sel == TRUE) {
                a->ok_radio = true;
            }
            si->Release();
        }
        el->Release();
    }

    /* 6. Slider: RangeValuePattern */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_SliderControlTypeId, L"Volume Slider")) {
        IUIAutomationRangeValuePattern *rv = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                              reinterpret_cast<void **>(&rv))) &&
            rv != nullptr) {
            double v = 0.0;
            if (SUCCEEDED(rv->SetValue(0.75)) && SUCCEEDED(rv->get_CurrentValue(&v)) && fabs(v - 0.75) < 0.02) {
                a->ok_slider = true;
            }
            rv->Release();
        }
        el->Release();
    }

    /* 7. ProgressBar: RangeValuePattern (IsReadOnly == TRUE) */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_ProgressBarControlTypeId, L"Download Progress")) {
        IUIAutomationRangeValuePattern *rv = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                              reinterpret_cast<void **>(&rv))) &&
            rv != nullptr) {
            BOOL ro = FALSE;
            double v = 0.0;
            if (SUCCEEDED(rv->get_CurrentIsReadOnly(&ro)) && ro == TRUE && SUCCEEDED(rv->get_CurrentValue(&v)) &&
                fabs(v - 0.4) < 0.02) {
                a->ok_progress = true;
            }
            rv->Release();
        }
        el->Release();
    }

    /* 8. TextField: ValuePattern + TextPattern (Document / Word / Character units) */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_EditControlTypeId, L"Search Box")) {
        IUIAutomationValuePattern *vp = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                              reinterpret_cast<void **>(&vp))) &&
            vp != nullptr) {
            BSTR set_s = SysAllocString(L"Hello World");
            BSTR got_s = nullptr;
            if (SUCCEEDED(vp->SetValue(set_s)) && SUCCEEDED(vp->get_CurrentValue(&got_s)) && got_s != nullptr &&
                wcscmp(got_s, L"Hello World") == 0) {
                a->ok_textfield_val = true;
            }
            if (got_s != nullptr) SysFreeString(got_s);
            if (set_s != nullptr) SysFreeString(set_s);
            vp->Release();
        }
        IUIAutomationTextPattern *tp = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                              reinterpret_cast<void **>(&tp))) &&
            tp != nullptr) {
            IUIAutomationTextRange *dr = nullptr;
            if (SUCCEEDED(tp->get_DocumentRange(&dr)) && dr != nullptr) {
                BSTR txt = nullptr;
                int moved = 0;
                if (SUCCEEDED(dr->GetText(-1, &txt)) && txt != nullptr && wcscmp(txt, L"Hello World") == 0) {
                    (void)dr->MoveEndpointByRange(TextPatternRangeEndpoint_End, dr, TextPatternRangeEndpoint_Start);
                    (void)dr->ExpandToEnclosingUnit(TextUnit_Word);
                    BSTR w0 = nullptr;
                    if (SUCCEEDED(dr->GetText(-1, &w0)) && w0 != nullptr && wcscmp(w0, L"Hello") == 0 &&
                        SUCCEEDED(dr->Move(TextUnit_Character, 1, &moved)) && moved == 1) {
                        (void)dr->ExpandToEnclosingUnit(TextUnit_Document);
                        SAFEARRAY *tf_rects = nullptr;
                        if (SUCCEEDED(dr->GetBoundingRectangles(&tf_rects)) && tf_rects != nullptr) {
                            LONG lbound = 0, ubound = -1;
                            (void)SafeArrayGetLBound(tf_rects, 1, &lbound);
                            (void)SafeArrayGetUBound(tf_rects, 1, &ubound);
                            if (ubound - lbound + 1 >= 4) {
                                double *rv = nullptr;
                                if (SUCCEEDED(SafeArrayAccessData(tf_rects, reinterpret_cast<void **>(&rv))) && rv != nullptr) {
                                    POINT pt = {static_cast<LONG>(rv[0] + rv[2] * 0.25),
                                                static_cast<LONG>(rv[1] + rv[3] * 0.5)};
                                    (void)SafeArrayUnaccessData(tf_rects);
                                    IUIAutomationTextRange *rfp = nullptr;
                                    if (SUCCEEDED(tp->RangeFromPoint(pt, &rfp)) && rfp != nullptr) {
                                        if (SUCCEEDED(rfp->ExpandToEnclosingUnit(TextUnit_Word))) {
                                            BSTR rw = nullptr;
                                            if (SUCCEEDED(rfp->GetText(-1, &rw)) && rw != nullptr && wcslen(rw) > 0u) {
                                                a->ok_textfield_text = true;
                                            }
                                            if (rw != nullptr) SysFreeString(rw);
                                        }
                                        rfp->Release();
                                    }
                                }
                            }
                            SafeArrayDestroy(tf_rects);
                        }
                    }
                    if (w0 != nullptr) SysFreeString(w0);
                }
                if (txt != nullptr) SysFreeString(txt);
                dr->Release();
            }
            tp->Release();
        }
        el->Release();
    }

    /* 9. Password TextField: IsPassword == TRUE and 4 RFC-0023 §4.3 non-disclosure invariants */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_EditControlTypeId, L"Password Field")) {
        BOOL is_pw = FALSE;
        IUIAutomationValuePattern *vp = nullptr;
        bool val_ok = false, text_ok = false;
        if (SUCCEEDED(el->get_CurrentIsPassword(&is_pw)) && is_pw == TRUE &&
            SUCCEEDED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                              reinterpret_cast<void **>(&vp))) &&
            vp != nullptr) {
            BSTR got = nullptr;
            if (SUCCEEDED(vp->get_CurrentValue(&got)) && got != nullptr && wcscmp(got, L"") == 0 &&
                wcsstr(got, L"pass") == nullptr) {
                val_ok = true;
            }
            if (got != nullptr) SysFreeString(got);
            vp->Release();
        }
        IUIAutomationTextPattern *pw_tp = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                              reinterpret_cast<void **>(&pw_tp))) &&
            pw_tp != nullptr) {
            IUIAutomationTextRange *pw_doc = nullptr;
            if (SUCCEEDED(pw_tp->get_DocumentRange(&pw_doc)) && pw_doc != nullptr) {
                /* Invariant 1 & 2: Word/Line/Paragraph map to Document, FindText -> NULL. */
                bool unit_ok = SUCCEEDED(pw_doc->ExpandToEnclosingUnit(TextUnit_Word)) &&
                               SUCCEEDED(pw_doc->ExpandToEnclosingUnit(TextUnit_Line)) &&
                               SUCCEEDED(pw_doc->ExpandToEnclosingUnit(TextUnit_Paragraph));
                BSTR q = SysAllocString(L"pass");
                IUIAutomationTextRange *found = nullptr;
                bool find_ok = (q != nullptr && SUCCEEDED(pw_doc->FindText(q, FALSE, TRUE, &found)) && found == nullptr);
                if (q != nullptr) SysFreeString(q);
                if (found != nullptr) found->Release();

                /* Invariant 3: GetBoundingRectangles returns at most 1 whole-box rect (<= 4 doubles). */
                SAFEARRAY *pw_rects = nullptr;
                bool rect_ok = false;
                if (SUCCEEDED(pw_doc->GetBoundingRectangles(&pw_rects)) && pw_rects != nullptr) {
                    LONG lb = 0, ub = -1;
                    (void)SafeArrayGetLBound(pw_rects, 1, &lb);
                    (void)SafeArrayGetUBound(pw_rects, 1, &ub);
                    rect_ok = ((ub - lb + 1) <= 4);
                    SafeArrayDestroy(pw_rects);
                }

                /* Invariant 4: RangeFromPoint at center returns offset 0 (same as DocumentRange Start). */
                RECT br = {};
                bool rfp_ok = false;
                if (SUCCEEDED(el->get_CurrentBoundingRectangle(&br))) {
                    POINT cpt = {(br.left + br.right) / 2, (br.top + br.bottom) / 2};
                    IUIAutomationTextRange *rfp = nullptr;
                    if (SUCCEEDED(pw_tp->RangeFromPoint(cpt, &rfp)) && rfp != nullptr) {
                        int cmp = 1;
                        if (SUCCEEDED(rfp->CompareEndpoints(TextPatternRangeEndpoint_Start, pw_doc,
                                                            TextPatternRangeEndpoint_Start, &cmp)) &&
                            cmp == 0) {
                            rfp_ok = true;
                        }
                        rfp->Release();
                    }
                }
                text_ok = unit_ok && find_ok && rect_ok && rfp_ok;
                pw_doc->Release();
            }
            pw_tp->Release();
        }
        a->ok_password = val_ok && text_ok;
        el->Release();
    }

    /* 10. ScrollView: ScrollPattern */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_PaneControlTypeId, L"Gallery Scroll")) {
        IUIAutomationScrollPattern *sp = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                              reinterpret_cast<void **>(&sp))) &&
            sp != nullptr) {
            BOOL vscroll = FALSE;
            double vpct = -1.0;
            if (SUCCEEDED(sp->get_CurrentVerticallyScrollable(&vscroll)) && vscroll == TRUE &&
                SUCCEEDED(sp->SetScrollPercent(UIA_ScrollPatternNoScroll, 50.0)) &&
                SUCCEEDED(sp->get_CurrentVerticalScrollPercent(&vpct)) && vpct > 20.0) {
                a->ok_scrollview = true;
            }
            sp->Release();
        }
        el->Release();
    }

    /* 11. ListView + ListItem: SizeOfSet == 200, PositionInSet == 1, SelectionItem::Select + ScrollItem */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_ListItemControlTypeId, L"Row 1")) {
        VARIANT v_sos, v_pis;
        VariantInit(&v_sos);
        VariantInit(&v_pis);
        (void)el->GetCurrentPropertyValue(UIA_SizeOfSetPropertyId, &v_sos);
        (void)el->GetCurrentPropertyValue(UIA_PositionInSetPropertyId, &v_pis);
        IUIAutomationSelectionItemPattern *si = nullptr;
        IUIAutomationScrollItemPattern *sci = nullptr;
        BOOL sel = FALSE;
        if (v_sos.vt == VT_I4 && v_sos.lVal == 200 && v_pis.vt == VT_I4 && v_pis.lVal == 1 &&
            SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                              reinterpret_cast<void **>(&si))) &&
            si != nullptr && SUCCEEDED(si->Select()) && SUCCEEDED(si->get_CurrentIsSelected(&sel)) && sel == TRUE &&
            SUCCEEDED(el->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_IUIAutomationScrollItemPattern,
                                              reinterpret_cast<void **>(&sci))) &&
            sci != nullptr && SUCCEEDED(sci->ScrollIntoView())) {
            a->ok_listview = true;
        }
        if (sci != nullptr) sci->Release();
        if (si != nullptr) si->Release();
        VariantClear(&v_sos);
        VariantClear(&v_pis);
        el->Release();
    }

    /* 12. SplitView virtual Thumb splitter (KI-050): RangeValuePattern + SetValue */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_ThumbControlTypeId, L"Splitter")) {
        IUIAutomationRangeValuePattern *rv = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                              reinterpret_cast<void **>(&rv))) &&
            rv != nullptr) {
            double v0 = 0.0, v1 = 0.0;
            if (SUCCEEDED(rv->get_CurrentValue(&v0)) && SUCCEEDED(rv->SetValue(180.0))) {
                /* SplitView reports arranged pane size; wait for the UI loop to run the next layout pass. */
                for (int attempt = 0; attempt < 50; ++attempt) {
                    if (SUCCEEDED(rv->get_CurrentValue(&v1)) && fabs(v1 - 180.0) < 2.0) {
                        a->ok_splitview = true;
                        break;
                    }
                    Sleep(10u);
                }
            }
            rv->Release();
        }
        el->Release();
    }

    /* 13. TabView virtual TabItem ("Tab Two"): SizeOfSet == 2, PositionInSet == 2, SelectionItem::Select */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_TabItemControlTypeId, L"Tab Two")) {
        VARIANT v_sos, v_pis;
        VariantInit(&v_sos);
        VariantInit(&v_pis);
        (void)el->GetCurrentPropertyValue(UIA_SizeOfSetPropertyId, &v_sos);
        (void)el->GetCurrentPropertyValue(UIA_PositionInSetPropertyId, &v_pis);
        IUIAutomationSelectionItemPattern *si = nullptr;
        BOOL sel = FALSE;
        if (v_sos.vt == VT_I4 && v_sos.lVal == 2 && v_pis.vt == VT_I4 && v_pis.lVal == 2 &&
            SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                              reinterpret_cast<void **>(&si))) &&
            si != nullptr && SUCCEEDED(si->Select()) && SUCCEEDED(si->get_CurrentIsSelected(&sel)) && sel == TRUE) {
            a->ok_tabview = true;
        }
        if (si != nullptr) si->Release();
        VariantClear(&v_sos);
        VariantClear(&v_pis);

        /* Also verify real IUIAutomation bounding rectangle & ElementFromPoint hit-test! */
        RECT rc = {};
        if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc)) && (rc.right - rc.left) > 10 && (rc.bottom - rc.top) > 10) {
            POINT pt = {(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
            IUIAutomationElement *hit = nullptr;
            if (SUCCEEDED(uia->ElementFromPoint(pt, &hit)) && hit != nullptr) {
                BSTR hname = nullptr;
                if (SUCCEEDED(hit->get_CurrentName(&hname)) && hname != nullptr && wcscmp(hname, L"Tab Two") == 0) {
                    a->ok_dpi_hit = true;
                }
                if (hname != nullptr) SysFreeString(hname);
                hit->Release();
            }
        }
        el->Release();
    }

    /* 14. MenuItem with submenu: ExpandCollapsePattern */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_MenuItemControlTypeId, L"Export Submenu")) {
        IUIAutomationExpandCollapsePattern *ec = nullptr;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                              reinterpret_cast<void **>(&ec))) &&
            ec != nullptr) {
            ExpandCollapseState s0 = ExpandCollapseState_LeafNode;
            if (SUCCEEDED(ec->get_CurrentExpandCollapseState(&s0)) && s0 == ExpandCollapseState_Collapsed &&
                SUCCEEDED(ec->Expand()) && SUCCEEDED(ec->Collapse())) {
                a->ok_menuitem = true;
            }
            ec->Release();
        }
        el->Release();
    }

    /* 15. Text with LiveSetting == Polite */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_TextControlTypeId, L"Status Ready")) {
        VARIANT v_ls;
        VariantInit(&v_ls);
        if (SUCCEEDED(el->GetCurrentPropertyValue(UIA_LiveSettingPropertyId, &v_ls)) && v_ls.vt == VT_I4 &&
            v_ls.lVal == Polite) {
            a->ok_live_text = true;
        }
        VariantClear(&v_ls);
        el->Release();
    }

    /* 16. Image + Canvas -> ImageControlTypeId */
    {
        IUIAutomationElement *img = find_by_ct_and_name(uia, root, UIA_ImageControlTypeId, L"Hero Image");
        IUIAutomationElement *cnv = find_by_ct_and_name(uia, root, UIA_ImageControlTypeId, L"Plot Canvas");
        if (img != nullptr && cnv != nullptr) a->ok_image_canvas = true;
        if (img != nullptr) img->Release();
        if (cnv != nullptr) cnv->Release();
    }

    /* 17. SpinBox -> SpinnerControlTypeId + IUIAutomationRangeValuePattern + IUIAutomationValuePattern + Increment/Decrement buttons */
    if (IUIAutomationElement *spin = find_by_ct_and_name(uia, root, UIA_SpinnerControlTypeId, L"Quantity Spin")) {
        bool rv_ok = false, vp_ok = false, inc_ok = false, dec_ok = false;
        IUIAutomationRangeValuePattern *rv = nullptr;
        IUIAutomationValuePattern *vp = nullptr;
        if (SUCCEEDED(spin->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                                reinterpret_cast<void **>(&rv))) &&
            rv != nullptr) {
            double v0 = 0.0, v1 = 0.0;
            if (SUCCEEDED(rv->get_CurrentValue(&v0)) && fabs(v0 - 10.0) < 0.01 &&
                SUCCEEDED(rv->SetValue(16.0)) && SUCCEEDED(rv->get_CurrentValue(&v1)) && fabs(v1 - 16.0) < 0.01) {
                rv_ok = true;
            }
            rv->Release();
        }
        if (SUCCEEDED(spin->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                                reinterpret_cast<void **>(&vp))) &&
            vp != nullptr) {
            BSTR b1 = nullptr, b2 = nullptr;
            BSTR s24 = SysAllocString(L"24");
            HRESULT hr_g1 = vp->get_CurrentValue(&b1);
            HRESULT hr_sv = s24 != nullptr ? vp->SetValue(s24) : E_OUTOFMEMORY;
            HRESULT hr_g2 = vp->get_CurrentValue(&b2);
            if (SUCCEEDED(hr_g1) && b1 != nullptr && wcscmp(b1, L"16") == 0 &&
                SUCCEEDED(hr_sv) && SUCCEEDED(hr_g2) && b2 != nullptr &&
                wcscmp(b2, L"24") == 0) {
                vp_ok = true;
            } else {
                (void)snprintf(a->diag, sizeof(a->diag), "vp g1=0x%lx(%ls) sv=0x%lx g2=0x%lx(%ls)",
                               (unsigned long)hr_g1, b1 ? b1 : L"(null)",
                               (unsigned long)hr_sv, (unsigned long)hr_g2, b2 ? b2 : L"(null)");
            }
            if (s24 != nullptr) SysFreeString(s24);
            if (b1 != nullptr) SysFreeString(b1);
            if (b2 != nullptr) SysFreeString(b2);
            vp->Release();
        }
        IUIAutomationElement *inc = find_by_ct_and_name(uia, spin, UIA_ButtonControlTypeId, L"Increment");
        if (inc == nullptr) {
            IUIAutomationTreeWalker *tw = nullptr;
            if (SUCCEEDED(uia->get_RawViewWalker(&tw)) && tw != nullptr) {
                (void)tw->GetFirstChildElement(spin, &inc);
                tw->Release();
            }
        }
        if (inc != nullptr) {
            BSTR iname = nullptr;
            (void)inc->get_CurrentName(&iname);
            IUIAutomationInvokePattern *inv = nullptr;
            if (iname != nullptr && wcscmp(iname, L"Increment") == 0 &&
                SUCCEEDED(inc->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
                                                   reinterpret_cast<void **>(&inv))) &&
                inv != nullptr) {
                IUIAutomationRangeValuePattern *rv2 = nullptr;
                double v_after = 0.0;
                if (SUCCEEDED(inv->Invoke()) &&
                    SUCCEEDED(spin->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                                        reinterpret_cast<void **>(&rv2))) &&
                    rv2 != nullptr) {
                    if (SUCCEEDED(rv2->get_CurrentValue(&v_after)) && fabs(v_after - 26.0) < 0.01) inc_ok = true;
                    rv2->Release();
                }
                inv->Release();
            }
            if (iname != nullptr) SysFreeString(iname);
            inc->Release();
        }
        IUIAutomationElement *dec = find_by_ct_and_name(uia, spin, UIA_ButtonControlTypeId, L"Decrement");
        if (dec == nullptr) {
            IUIAutomationTreeWalker *tw = nullptr;
            if (SUCCEEDED(uia->get_RawViewWalker(&tw)) && tw != nullptr) {
                (void)tw->GetLastChildElement(spin, &dec);
                tw->Release();
            }
        }
        if (dec != nullptr) {
            BSTR dname = nullptr;
            (void)dec->get_CurrentName(&dname);
            IUIAutomationInvokePattern *inv = nullptr;
            if (dname != nullptr && wcscmp(dname, L"Decrement") == 0 &&
                SUCCEEDED(dec->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
                                                   reinterpret_cast<void **>(&inv))) &&
                inv != nullptr) {
                IUIAutomationRangeValuePattern *rv2 = nullptr;
                double v_after = 0.0;
                if (SUCCEEDED(inv->Invoke()) &&
                    SUCCEEDED(spin->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                                        reinterpret_cast<void **>(&rv2))) &&
                    rv2 != nullptr) {
                    if (SUCCEEDED(rv2->get_CurrentValue(&v_after)) && fabs(v_after - 24.0) < 0.01) dec_ok = true;
                    rv2->Release();
                }
                inv->Release();
            }
            if (dname != nullptr) SysFreeString(dname);
            dec->Release();
        }
        a->ok_spinbox = rv_ok && vp_ok && inc_ok && dec_ok;
        if (!a->ok_spinbox && a->diag[0] == '\0') {
            IUIAutomationElement *fc = nullptr;
            BSTR fcn = nullptr;
            CONTROLTYPEID fcct = 0;
            IUIAutomationTreeWalker *tw = nullptr;
            if (SUCCEEDED(uia->get_RawViewWalker(&tw)) && tw != nullptr) {
                (void)tw->GetFirstChildElement(spin, &fc);
                if (fc != nullptr) {
                    (void)fc->get_CurrentName(&fcn);
                    (void)fc->get_CurrentControlType(&fcct);
                    fc->Release();
                }
                tw->Release();
            }
            (void)snprintf(a->diag, sizeof(a->diag), "spin rv=%d vp=%d inc=%d dec=%d fc=%ls ct=%d",
                           rv_ok ? 1 : 0, vp_ok ? 1 : 0, inc_ok ? 1 : 0, dec_ok ? 1 : 0,
                           fcn != nullptr ? fcn : L"(null)", (int)fcct);
            if (fcn != nullptr) SysFreeString(fcn);
        }
        spin->Release();
    }

    /* 18. TextArea -> DocumentControlTypeId + ITextProvider (Line, Paragraph, GetBoundingRectangles, RangeFromPoint) */
    if (IUIAutomationElement *ta = find_by_ct_and_name(uia, root, UIA_DocumentControlTypeId, L"Notes Area")) {
        IUIAutomationTextPattern *tp = nullptr;
        if (SUCCEEDED(ta->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                              reinterpret_cast<void **>(&tp))) &&
            tp != nullptr) {
            IUIAutomationTextRange *dr = nullptr;
            if (SUCCEEDED(tp->get_DocumentRange(&dr)) && dr != nullptr) {
                BSTR txt = nullptr;
                if (SUCCEEDED(dr->GetText(-1, &txt)) && txt != nullptr) {
                    bool full_ok = (wcsstr(txt, L"Line 1") != nullptr && wcsstr(txt, L"Line 2") != nullptr);
                    bool line_ok = false, para_ok = false, rect_ok = false, rfp_ok = false;

                    (void)dr->MoveEndpointByRange(TextPatternRangeEndpoint_End, dr, TextPatternRangeEndpoint_Start);
                    if (SUCCEEDED(dr->ExpandToEnclosingUnit(TextUnit_Line))) {
                        BSTR l1 = nullptr;
                        if (SUCCEEDED(dr->GetText(-1, &l1)) && l1 != nullptr) {
                            line_ok = (wcsstr(l1, L"Line 1") != nullptr && wcsstr(l1, L"Line 2") == nullptr);
                            SysFreeString(l1);
                        }
                    }

                    int moved = 0;
                    if (SUCCEEDED(dr->Move(TextUnit_Paragraph, 1, &moved)) && moved == 1 &&
                        SUCCEEDED(dr->ExpandToEnclosingUnit(TextUnit_Paragraph))) {
                        BSTR p2 = nullptr;
                        if (SUCCEEDED(dr->GetText(-1, &p2)) && p2 != nullptr) {
                            para_ok = (wcsstr(p2, L"Line 2") != nullptr);
                            SysFreeString(p2);
                        }
                    }

                    (void)dr->ExpandToEnclosingUnit(TextUnit_Document);
                    SAFEARRAY *ta_rects = nullptr;
                    if (SUCCEEDED(dr->GetBoundingRectangles(&ta_rects)) && ta_rects != nullptr) {
                        LONG lb = 0, ub = -1;
                        (void)SafeArrayGetLBound(ta_rects, 1, &lb);
                        (void)SafeArrayGetUBound(ta_rects, 1, &ub);
                        if (ub - lb + 1 >= 8) {
                            rect_ok = true;
                            double *rv = nullptr;
                            if (SUCCEEDED(SafeArrayAccessData(ta_rects, reinterpret_cast<void **>(&rv))) && rv != nullptr) {
                                POINT pt = {static_cast<LONG>(rv[0] + rv[2] * 0.5),
                                            static_cast<LONG>(rv[1] + rv[3] * 0.5)};
                                (void)SafeArrayUnaccessData(ta_rects);
                                IUIAutomationTextRange *rfp = nullptr;
                                if (SUCCEEDED(tp->RangeFromPoint(pt, &rfp)) && rfp != nullptr) {
                                    if (SUCCEEDED(rfp->ExpandToEnclosingUnit(TextUnit_Line))) {
                                        BSTR rl = nullptr;
                                        if (SUCCEEDED(rfp->GetText(-1, &rl)) && rl != nullptr) {
                                            rfp_ok = (wcsstr(rl, L"Line 1") != nullptr);
                                            SysFreeString(rl);
                                        }
                                    }
                                    rfp->Release();
                                }
                            }
                        }
                        SafeArrayDestroy(ta_rects);
                    }
                    a->ok_textarea = full_ok && line_ok && para_ok && rect_ok && rfp_ok;
                    SysFreeString(txt);
                }
                dr->Release();
            }
            tp->Release();
        }
        ta->Release();
    }

    /* 19. ComboBox -> ComboBoxControlTypeId + ExpandCollapsePattern */
    if (IUIAutomationElement *cb = find_by_ct_and_name(uia, root, UIA_ComboBoxControlTypeId, L"Color Combo")) {
        IUIAutomationExpandCollapsePattern *ec = nullptr;
        if (SUCCEEDED(cb->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                              reinterpret_cast<void **>(&ec))) &&
            ec != nullptr) {
            ExpandCollapseState st0 = ExpandCollapseState_Collapsed, st1 = ExpandCollapseState_Collapsed;
            if (SUCCEEDED(ec->Expand()) && SUCCEEDED(ec->get_CurrentExpandCollapseState(&st0)) &&
                st0 == ExpandCollapseState_Expanded && SUCCEEDED(ec->Collapse()) &&
                SUCCEEDED(ec->get_CurrentExpandCollapseState(&st1)) && st1 == ExpandCollapseState_Collapsed) {
                a->ok_combobox = true;
            }
            ec->Release();
        }
        cb->Release();
    }

    /* 20. Toast -> StatusBarControlTypeId */
    if (IUIAutomationElement *ts = find_by_ct_and_name(uia, root, UIA_StatusBarControlTypeId, L"Alert Toast")) {
        a->ok_toast = true;
        ts->Release();
    }

done:
    if (root != nullptr) root->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->done_event);
    return 0u;
}

static void test_a11y_gallery_client_automation(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvApp *app = nullptr;
    LnvWindow *win = nullptr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    gd.backend = LNV_GPU_BACKEND_D3D11;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.gpu = &gd;
    LNV_REQUIRE(lnv_app_create(ctx, &ad, &app) == LNV_OK);

    wd.title = "Lunivect UIA Gallery Automation";
    wd.width = 900;
    wd.height = 700;
    wd.ui = true;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    LNV_CHECK(lnv_window_a11y_active(win));

    LnvUi *ui = lnv_window_ui(win);
    LNV_REQUIRE(ui != nullptr);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));

    LnvNode root = lnv_ui_root(ui);
    LnvNode col = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_WIDTH, lnv_length_dp(860.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, col, LNV_PROP_HEIGHT, lnv_length_dp(660.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    /* Row 1: Button, CheckBox, Switch, RadioButton A/B, Slider, ProgressBar */
    LnvNode r1 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &r1));
    LNV_CHECK_OK(lnv_node_set_length(ui, r1, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, r1));

    ClickCounter cc = {0u};
    LnvNode btn = {0u}, chk = {0u}, sw = {0u}, rb1 = {0u}, rb2 = {0u}, sld = {0u}, prg = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Gallery Button"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, on_button_click, &cc, nullptr));
    LNV_CHECK_OK(lnv_node_append(ui, r1, btn));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_CHECK_BOX, &chk));
    LNV_CHECK_OK(lnv_node_set_string(ui, chk, LNV_PROP_ACCESSIBLE_NAME, "Agree Terms"));
    LNV_CHECK_OK(lnv_node_append(ui, r1, chk));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SWITCH, &sw));
    LNV_CHECK_OK(lnv_node_set_string(ui, sw, LNV_PROP_ACCESSIBLE_NAME, "Dark Mode"));
    LNV_CHECK_OK(lnv_node_append(ui, r1, sw));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb1));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb1, LNV_PROP_GROUP_NAME, "grp"));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb1, LNV_PROP_ACCESSIBLE_NAME, "Option A"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, rb1, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_append(ui, r1, rb1));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_RADIO_BUTTON, &rb2));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb2, LNV_PROP_GROUP_NAME, "grp"));
    LNV_CHECK_OK(lnv_node_set_string(ui, rb2, LNV_PROP_ACCESSIBLE_NAME, "Option B"));
    LNV_CHECK_OK(lnv_node_append(ui, r1, rb2));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sld));
    LNV_CHECK_OK(lnv_node_set_string(ui, sld, LNV_PROP_ACCESSIBLE_NAME, "Volume Slider"));
    LNV_CHECK_OK(lnv_node_set_float(ui, sld, LNV_PROP_MIN, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sld, LNV_PROP_MAX, 1.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sld, LNV_PROP_VALUE, 0.2f));
    LNV_CHECK_OK(lnv_node_set_length(ui, sld, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r1, sld));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &prg));
    LNV_CHECK_OK(lnv_node_set_string(ui, prg, LNV_PROP_ACCESSIBLE_NAME, "Download Progress"));
    LNV_CHECK_OK(lnv_node_set_float(ui, prg, LNV_PROP_VALUE, 0.4f));
    LNV_CHECK_OK(lnv_node_set_length(ui, prg, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r1, prg));

    /* Row 2: TextField, Password TextField, Live Text, Image, Canvas, MenuItem w/ submenu */
    LnvNode r2 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &r2));
    LNV_CHECK_OK(lnv_node_set_length(ui, r2, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, r2));

    LnvNode tf = {0u}, pw = {0u}, txt = {0u}, img = {0u}, cnv = {0u}, mi = {0u}, sub_menu = {0u}, sub_mi = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf, LNV_PROP_ACCESSIBLE_NAME, "Search Box"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf, LNV_PROP_WIDTH, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r2, tf));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pw));
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_ACCESSIBLE_NAME, "Password Field"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pw, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_TEXT, "pass"));
    LNV_CHECK_OK(lnv_node_set_length(ui, pw, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r2, pw));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt));
    LNV_CHECK_OK(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, "Status Ready"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, txt, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, r2, txt));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_IMAGE, &img));
    LNV_CHECK_OK(lnv_node_set_string(ui, img, LNV_PROP_ACCESSIBLE_NAME, "Hero Image"));
    LNV_CHECK_OK(lnv_node_set_length(ui, img, LNV_PROP_WIDTH, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, img, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r2, img));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_CANVAS, &cnv));
    LNV_CHECK_OK(lnv_node_set_string(ui, cnv, LNV_PROP_ACCESSIBLE_NAME, "Plot Canvas"));
    LNV_CHECK_OK(lnv_node_set_length(ui, cnv, LNV_PROP_WIDTH, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, cnv, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, r2, cnv));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU, &sub_menu));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &sub_mi));
    LNV_CHECK_OK(lnv_node_set_string(ui, sub_mi, LNV_PROP_TEXT, "Export PNG"));
    LNV_CHECK_OK(lnv_node_append(ui, sub_menu, sub_mi));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi));
    LNV_CHECK_OK(lnv_node_set_string(ui, mi, LNV_PROP_TEXT, "Export Submenu"));
    {
        LnvValue mv = {};
        mv.type = LNV_VALUE_NODE;
        mv.u.node = sub_menu;
        LNV_CHECK_OK(lnv_node_set(ui, mi, LNV_PROP_SUBMENU, &mv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, r2, mi));

    /* Row 3: ScrollView + ListView (200 rows) + SplitView + TabView */
    LnvNode r3 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &r3));
    LNV_CHECK_OK(lnv_node_set_length(ui, r3, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, r3));

    /* ScrollView with tall content */
    LnvNode scv = {0u}, tall = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &scv));
    LNV_CHECK_OK(lnv_node_set_string(ui, scv, LNV_PROP_ACCESSIBLE_NAME, "Gallery Scroll"));
    LNV_CHECK_OK(lnv_node_set_length(ui, scv, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, scv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &tall));
    LNV_CHECK_OK(lnv_node_set_string(ui, tall, LNV_PROP_TEXT, "Tall"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tall, LNV_PROP_HEIGHT, lnv_length_dp(600.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, scv, tall));
    LNV_CHECK_OK(lnv_node_append(ui, r3, scv));

    /* ListView with 200-row model */
    DemoListModel model = {{&g_demo_list_vtbl}, 200u};
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    del.create_item = demo_list_create_item;
    del.bind_item = demo_list_bind_item;
    LnvNode lv = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_set_string(ui, lv, LNV_PROP_ACCESSIBLE_NAME, "Tracks List"));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 1u));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &model.base));
    LNV_CHECK_OK(lnv_node_append(ui, r3, lv));

    /* SplitView (2 panes -> virtual Splitter) */
    LnvNode spv = {0u}, sp1 = {0u}, sp2 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &spv));
    LNV_CHECK_OK(lnv_node_set_length(ui, spv, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, spv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &sp1));
    LNV_CHECK_OK(lnv_node_set_string(ui, sp1, LNV_PROP_TEXT, "Pane 1"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &sp2));
    LNV_CHECK_OK(lnv_node_set_string(ui, sp2, LNV_PROP_TEXT, "Pane 2"));
    LNV_CHECK_OK(lnv_node_append(ui, spv, sp1));
    LNV_CHECK_OK(lnv_node_append(ui, spv, sp2));
    LNV_CHECK_OK(lnv_node_append(ui, r3, spv));

    /* TabView (2 tabs -> virtual TabItems) */
    LnvNode tv = {0u}, t1 = {0u}, t2 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TAB_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &t1));
    LNV_CHECK_OK(lnv_node_set_string(ui, t1, LNV_PROP_TEXT, "Tab 1 Body"));
    LNV_CHECK_OK(lnv_node_set_string(ui, t1, LNV_PROP_TAB_VIEW_TITLE, "Tab One"));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT, &t2));
    LNV_CHECK_OK(lnv_node_set_string(ui, t2, LNV_PROP_TEXT, "Tab 2 Body"));
    LNV_CHECK_OK(lnv_node_set_string(ui, t2, LNV_PROP_TAB_VIEW_TITLE, "Tab Two"));
    LNV_CHECK_OK(lnv_node_append(ui, tv, t1));
    LNV_CHECK_OK(lnv_node_append(ui, tv, t2));
    LNV_CHECK_OK(lnv_node_append(ui, r3, tv));

    /* Pro widgets (SpinBox, TextArea, ComboBox, Toast) */
    LnvNode r4 = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &r4));
    LNV_CHECK_OK(lnv_node_set_float(ui, r4, LNV_PROP_GAP, 8.0f));
    LNV_CHECK_OK(lnv_node_append(ui, col, r4));

    LnvNode spin = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPIN_BOX, &spin));
    LNV_CHECK_OK(lnv_node_set_string(ui, spin, LNV_PROP_ACCESSIBLE_NAME, "Quantity Spin"));
    LNV_CHECK_OK(lnv_spin_box_set_range(ui, spin, 0.0, 50.0, 2.0, 0));
    LNV_CHECK_OK(lnv_spin_box_set_value(ui, spin, 10.0));
    LNV_CHECK_OK(lnv_node_append(ui, r4, spin));

    LnvNode ta = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_set_string(ui, ta, LNV_PROP_ACCESSIBLE_NAME, "Notes Area"));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, ta, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_text_area_set_text(ui, ta, "Line 1\nLine 2", 13u));
    LNV_CHECK_OK(lnv_node_append(ui, r4, ta));

    LnvNode cb_pro = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COMBO_BOX, &cb_pro));
    LNV_CHECK_OK(lnv_node_set_string(ui, cb_pro, LNV_PROP_ACCESSIBLE_NAME, "Color Combo"));
    {
        const char *cb_items[2] = {"Red", "Blue"};
        LNV_CHECK_OK(lnv_combo_box_set_items(ui, cb_pro, cb_items, 2u));
    }
    LNV_CHECK_OK(lnv_node_append(ui, r4, cb_pro));

    LnvNode toast_pro = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_TOAST, &toast_pro));
    LNV_CHECK_OK(lnv_node_set_string(ui, toast_pro, LNV_PROP_ACCESSIBLE_NAME, "Alert Toast"));
    {
        LnvToastDesc td = lnv_toast_desc_default();
        td.title_utf8 = "Saved";
        td.message_utf8 = "Done";
        LNV_CHECK_OK(lnv_toast_host_push(ui, toast_pro, &td, nullptr));
    }
    LNV_CHECK_OK(lnv_node_append(ui, r4, toast_pro));

    /* Modal Dialog opened in popup layer */
    LnvNode dlg = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg));
    LNV_CHECK_OK(lnv_node_set_string(ui, dlg, LNV_PROP_TITLE, "Confirm Dialog"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, dlg, LNV_PROP_MODAL, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, dlg, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dlg, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_dialog_open(ui, dlg, root));

    bool quit = false;
    LNV_CHECK_OK(lnv_app_poll(app, &quit));

    LnvNativeSurface surf = {};
    LNV_REQUIRE(lnv_platform_window_native_surface(lnv_window_platform(win), &surf) == LNV_OK);

    GalleryClientArgs ga = {};
    ga.hwnd = static_cast<HWND>(surf.window);
    ga.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(ga.done_event != nullptr);

    HANDLE th = CreateThread(nullptr, 0, gallery_uia_client_thread, &ga, 0, nullptr);
    LNV_REQUIRE(th != nullptr);

    bool done = pump_wait_uia_handle_(ga.done_event, app, &quit, 25000u);
    if (!done) {
        (void)snprintf(ga.diag, sizeof(ga.diag), "timed out waiting for Gallery IUIAutomation thread");
    }
    bool joined = pump_wait_uia_handle_(th, app, &quit, 5000u);
    if (!joined) {
        (void)snprintf(ga.diag, sizeof(ga.diag),
                       "Gallery UIA probe thread failed to exit within 5s teardown window");
        LNV_CHECK(joined);
    }
    CloseHandle(th);
    CloseHandle(ga.done_event);

    printf("[UIA-GALLERY] btn=%d chk=%d sw=%d radio=%d sld=%d prg=%d tf=%d txt=%d pw=%d scroll=%d list=%d split=%d tab=%d menu=%d dlg=%d live=%d img=%d hit=%d spin=%d ta=%d combo=%d toast=%d diag='%s'\n",
           ga.ok_button ? 1 : 0, ga.ok_checkbox ? 1 : 0, ga.ok_switch ? 1 : 0, ga.ok_radio ? 1 : 0,
           ga.ok_slider ? 1 : 0, ga.ok_progress ? 1 : 0, ga.ok_textfield_val ? 1 : 0, ga.ok_textfield_text ? 1 : 0,
           ga.ok_password ? 1 : 0, ga.ok_scrollview ? 1 : 0, ga.ok_listview ? 1 : 0, ga.ok_splitview ? 1 : 0,
           ga.ok_tabview ? 1 : 0, ga.ok_menuitem ? 1 : 0, ga.ok_dialog ? 1 : 0, ga.ok_live_text ? 1 : 0,
           ga.ok_image_canvas ? 1 : 0, ga.ok_dpi_hit ? 1 : 0,
           ga.ok_spinbox ? 1 : 0, ga.ok_textarea ? 1 : 0, ga.ok_combobox ? 1 : 0, ga.ok_toast ? 1 : 0,
           ga.diag);
    fflush(stdout);

    LNV_CHECK(ga.ok_dialog);
    LNV_CHECK(ga.ok_button);
    LNV_CHECK_EQ_U64(cc.clicks, 1u);
    LNV_CHECK(ga.ok_checkbox);
    LNV_CHECK(ga.ok_switch);
    LNV_CHECK(ga.ok_radio);
    LNV_CHECK(ga.ok_slider);
    LNV_CHECK(ga.ok_progress);
    LNV_CHECK(ga.ok_textfield_val);
    LNV_CHECK(ga.ok_textfield_text);
    LNV_CHECK(ga.ok_password);
    LNV_CHECK(ga.ok_scrollview);
    LNV_CHECK(ga.ok_listview);
    LNV_CHECK(ga.ok_splitview);
    LNV_CHECK(ga.ok_tabview);
    LNV_CHECK(ga.ok_menuitem);
    LNV_CHECK(ga.ok_live_text);
    LNV_CHECK(ga.ok_image_canvas);
    LNV_CHECK(ga.ok_dpi_hit);
    LNV_CHECK(ga.ok_spinbox);
    LNV_CHECK(ga.ok_textarea);
    LNV_CHECK(ga.ok_combobox);
    LNV_CHECK(ga.ok_toast);

    lnv_list_view_set_model(ui, lv, nullptr);
    lnv_node_destroy(ui, sub_menu);
    lnv_node_destroy(ui, dlg);
    lnv_window_destroy(win);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}

/* ---- Provider lifetime: a lookup must not revive a provider whose count reached zero ------------- */

struct ReleaseLookupProbe {
    LnvA11yWin32Bridge *bridge;
    IRawElementProviderFragment *root_frag;
    uint32_t hits;
    bool revived;
};

static void release_lookup_hook(void *user, IRawElementProviderFragment *dying)
{
    ReleaseLookupProbe *p = static_cast<ReleaseLookupProbe *>(user);
    IRawElementProviderFragment *again = nullptr;
    lnv_a11y_win32_set_release_hook_for_test_(p->bridge, nullptr, nullptr);
    p->hits++;
    /* What a lookup on another thread can do between the final Release() and unlink_provider(). */
    if (SUCCEEDED(p->root_frag->Navigate(NavigateDirection_FirstChild, &again)) && again != nullptr) {
        if (again == dying) {
            p->revived = true; /* keep the stolen reference: releasing it would destroy the provider twice */
        } else {
            again->Release();
        }
    }
}

static void test_a11y_provider_release_lookup(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LnvNode btn = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Short-lived"));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), btn));
    HWND hwnd = create_test_hwnd(20, 20, 200, 120, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);

    IRawElementProviderFragmentRoot *root_prov = nullptr;
    IRawElementProviderFragment *root_frag = nullptr;
    IRawElementProviderFragment *btn_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));
    LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                    reinterpret_cast<void **>(&root_frag))));
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &btn_frag)) && btn_frag != nullptr);
    LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 2u);

    ReleaseLookupProbe probe = {bridge, root_frag, 0u, false};
    lnv_a11y_win32_set_release_hook_for_test_(bridge, release_lookup_hook, &probe);
    btn_frag->Release(); /* the only reference */
    lnv_a11y_win32_set_release_hook_for_test_(bridge, nullptr, nullptr);
    LNV_CHECK_EQ_INT(static_cast<int>(probe.hits), 1);
    LNV_CHECK(!probe.revived);
    LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 1u);

    root_frag->Release();
    root_prov->Release();
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

/* ---- Text ranges: arguments from other providers and other elements ----------------------------- */

/* A text range of some other UIA provider. The padding keeps a wrong cast to the bridge's own range
 * class inside this object, so the old behaviour shows as a wrong result instead of a crash. */
class ForeignTextRange final : public ITextRangeProvider {
public:
    LONG refs = 1;
    unsigned char padding[256] = {};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITextRangeProvider)) {
            *ppv = static_cast<ITextRangeProvider *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs)); }
    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider *, BOOL *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint, ITextRangeProvider *, TextPatternRangeEndpoint,
                                               int *) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID, VARIANT, BOOL, ITextRangeProvider **) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE FindText(BSTR, BOOL, BOOL, ITextRangeProvider **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID, VARIANT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetText(int, BSTR *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Move(TextUnit, int, int *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint, TextUnit, int, int *) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint, ITextRangeProvider *,
                                                  TextPatternRangeEndpoint) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Select() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY **) override { return E_NOTIMPL; }
};

/* Two text fields behind a bridge, with the document range of each. */
struct TwoFieldsFx {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    HWND hwnd;
    LnvA11yWin32Bridge *bridge;
    ITextRangeProvider *doc_a; /* "Hello world" */
    ITextRangeProvider *doc_b; /* "abc" */
};

static ITextRangeProvider *document_range_of(IRawElementProviderFragment *frag)
{
    IRawElementProviderSimple *simple = nullptr;
    IUnknown *unk = nullptr;
    ITextProvider *tp = nullptr;
    ITextRangeProvider *rng = nullptr;
    if (SUCCEEDED(frag->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&simple))) &&
        SUCCEEDED(simple->GetPatternProvider(UIA_TextPatternId, &unk)) && unk != nullptr &&
        SUCCEEDED(unk->QueryInterface(IID_ITextProvider, reinterpret_cast<void **>(&tp)))) {
        if (FAILED(tp->get_DocumentRange(&rng))) rng = nullptr;
    }
    if (tp != nullptr) tp->Release();
    if (unk != nullptr) unk->Release();
    if (simple != nullptr) simple->Release();
    return rng;
}

static bool two_fields_init(TwoFieldsFx *f)
{
    memset(f, 0, sizeof(*f));
    if (create_headless_ui(&f->ctx, &f->dev, &f->r2d, &f->ui) != LNV_OK) return false;
    const char *texts[2] = {"Hello world", "abc"};
    for (int i = 0; i < 2; ++i) {
        LnvNode tf = {0u};
        if (lnv_node_create(f->ui, LNV_WIDGET_TEXT_FIELD, &tf) != LNV_OK ||
            lnv_node_set_string(f->ui, tf, LNV_PROP_TEXT, texts[i]) != LNV_OK ||
            lnv_node_append(f->ui, lnv_ui_root(f->ui), tf) != LNV_OK) {
            return false;
        }
    }
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 300.0f;
    fi.height = 120.0f;
    if (lnv_ui_begin_frame(f->ui, &fi) != LNV_OK || lnv_ui_update(f->ui) != LNV_OK) return false;
    f->hwnd = create_test_hwnd(40, 40, 300, 120, false);
    if (f->hwnd == nullptr || lnv_a11y_win32_create(f->ui, f->hwnd, &f->bridge) != LNV_OK) return false;
    IRawElementProviderFragmentRoot *root_prov = nullptr;
    IRawElementProviderFragment *root_frag = nullptr;
    IRawElementProviderFragment *a = nullptr;
    IRawElementProviderFragment *b = nullptr;
    if (SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(f->bridge, &root_prov)) &&
        SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_frag))) &&
        SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &a)) && a != nullptr &&
        SUCCEEDED(a->Navigate(NavigateDirection_NextSibling, &b)) && b != nullptr) {
        f->doc_a = document_range_of(a);
        f->doc_b = document_range_of(b);
    }
    if (b != nullptr) b->Release();
    if (a != nullptr) a->Release();
    if (root_frag != nullptr) root_frag->Release();
    if (root_prov != nullptr) root_prov->Release();
    return f->doc_a != nullptr && f->doc_b != nullptr;
}

static void two_fields_fini(TwoFieldsFx *f)
{
    if (f->doc_b != nullptr) f->doc_b->Release();
    if (f->doc_a != nullptr) f->doc_a->Release();
    if (f->bridge != nullptr) lnv_a11y_win32_destroy(f->bridge);
    destroy_headless_ui(f->ctx, f->dev, f->r2d, f->ui);
    if (f->hwnd != nullptr) DestroyWindow(f->hwnd);
}

static void test_a11y_text_range_foreign_arguments(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    TwoFieldsFx f;
    LNV_REQUIRE(two_fields_init(&f));
    ForeignTextRange foreign;
    ITextRangeProvider *other = static_cast<ITextRangeProvider *>(&foreign);
    BOOL same = TRUE;
    int cmp = 7;

    /* Another provider's range is rejected, not cast to the bridge's own class. */
    LNV_CHECK(f.doc_a->Compare(other, &same) == E_INVALIDARG);
    LNV_CHECK(f.doc_a->CompareEndpoints(TextPatternRangeEndpoint_Start, other, TextPatternRangeEndpoint_End, &cmp) ==
              E_INVALIDARG);
    LNV_CHECK(f.doc_a->MoveEndpointByRange(TextPatternRangeEndpoint_Start, other, TextPatternRangeEndpoint_End) ==
              E_INVALIDARG);

    /* A range of another text field compares unequal, and its offsets are not taken over. */
    same = TRUE;
    LNV_CHECK(f.doc_a->Compare(f.doc_b, &same) == S_OK && same == FALSE);
    LNV_CHECK(f.doc_a->CompareEndpoints(TextPatternRangeEndpoint_Start, f.doc_b, TextPatternRangeEndpoint_End, &cmp) ==
              E_INVALIDARG);
    LNV_CHECK(f.doc_a->MoveEndpointByRange(TextPatternRangeEndpoint_End, f.doc_b, TextPatternRangeEndpoint_End) ==
              E_INVALIDARG);
    BSTR txt = nullptr;
    LNV_CHECK(SUCCEEDED(f.doc_a->GetText(-1, &txt)) && txt != nullptr && wcscmp(txt, L"Hello world") == 0);
    if (txt != nullptr) SysFreeString(txt);

    /* The bridge's own ranges of the same field still work. */
    same = FALSE;
    LNV_CHECK(f.doc_a->Compare(f.doc_a, &same) == S_OK && same == TRUE);
    LNV_CHECK(f.doc_a->CompareEndpoints(TextPatternRangeEndpoint_Start, f.doc_a, TextPatternRangeEndpoint_End, &cmp) ==
                  S_OK &&
              cmp < 0);
    LNV_CHECK_EQ_INT(static_cast<int>(foreign.refs), 1);

    two_fields_fini(&f);
    OleUninitialize();
}

/* Moving by INT_MIN units means "as far back as possible", like a large negative count. */
static void test_a11y_text_range_extreme_counts(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    TwoFieldsFx f;
    LNV_REQUIRE(two_fields_init(&f));
    ITextRangeProvider *r = nullptr;
    int moved = 0;

    /* Collapse to the end of "Hello world" (11 characters), then move the start endpoint back. */
    LNV_REQUIRE(SUCCEEDED(f.doc_a->Clone(&r)) && r != nullptr);
    LNV_CHECK(SUCCEEDED(r->MoveEndpointByRange(TextPatternRangeEndpoint_Start, r, TextPatternRangeEndpoint_End)));
    LNV_CHECK(SUCCEEDED(r->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, INT_MIN, &moved)));
    LNV_CHECK_EQ_INT(moved, -11);
    BSTR txt = nullptr;
    LNV_CHECK(SUCCEEDED(r->GetText(-1, &txt)) && txt != nullptr && wcscmp(txt, L"Hello world") == 0);
    if (txt != nullptr) SysFreeString(txt);

    /* Move the degenerate range at the end back to the first character. */
    LNV_CHECK(SUCCEEDED(r->MoveEndpointByRange(TextPatternRangeEndpoint_Start, r, TextPatternRangeEndpoint_End)));
    moved = 0;
    LNV_CHECK(SUCCEEDED(r->Move(TextUnit_Character, INT_MIN, &moved)));
    LNV_CHECK_EQ_INT(moved, -11);
    int cmp = 7;
    LNV_CHECK(SUCCEEDED(r->CompareEndpoints(TextPatternRangeEndpoint_Start, f.doc_a, TextPatternRangeEndpoint_Start,
                                            &cmp)) &&
              cmp == 0);

    /* INT_MAX forward is bounded by the text as well. */
    moved = 0;
    LNV_CHECK(SUCCEEDED(r->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character, INT_MAX, &moved)));
    LNV_CHECK_EQ_INT(moved, 11);
    r->Release();
    two_fields_fini(&f);
    OleUninitialize();
}

/* ---- lnv_a11y_win32_create from a thread that does not own the UI -------------------------------- */

struct WrongThreadCreateArgs {
    LnvUi *ui;
    HWND hwnd;
    LnvResult result;
    bool got_bridge;
};

static DWORD WINAPI wrong_thread_create_proc(LPVOID param)
{
    WrongThreadCreateArgs *a = static_cast<WrongThreadCreateArgs *>(param);
    LnvA11yWin32Bridge *bridge = nullptr;
    a->result = lnv_a11y_win32_create(a->ui, a->hwnd, &bridge);
    a->got_bridge = bridge != nullptr;
    if (bridge != nullptr) lnv_a11y_win32_destroy(bridge);
    return 0u;
}

static void test_a11y_create_wrong_thread(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui_ex(LNV_CONTEXT_CHECK_THREAD, &ctx, &dev, &r2d, &ui) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 200, 120, false);
    LNV_REQUIRE(hwnd != nullptr);

    WrongThreadCreateArgs a = {ui, hwnd, LNV_OK, false};
    HANDLE th = CreateThread(nullptr, 0, wrong_thread_create_proc, &a, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    LNV_CHECK(WaitForSingleObject(th, 10000u) == WAIT_OBJECT_0);
    CloseHandle(th);
    LNV_CHECK_EQ_INT(a.result, LNV_ERR_WRONG_THREAD);
    LNV_CHECK(!a.got_bridge);

    /* On the owner thread the bridge is created as usual. */
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

struct NotifCapture {
    uint32_t count;
    char last[256];
};

static void notif_capture_cb(void *user, const char *announcement)
{
    NotifCapture *c = static_cast<NotifCapture *>(user);
    c->count++;
    if (announcement != nullptr) {
        (void)snprintf(c->last, sizeof(c->last), "%s", announcement);
    } else {
        c->last[0] = '\0';
    }
}

static void test_a11y_password_live_region_suppressed(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 240, 160, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode root = lnv_ui_root(ui);
    LnvNode pw = {0u}, txt = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &pw) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_bool(ui, pw, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, pw, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, root, pw));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &txt) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(ui, txt, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    LNV_CHECK_OK(lnv_node_append(ui, root, txt));

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    NotifCapture cap = {};
    lnv_a11y_win32_set_notification_hook_for_test_(bridge, notif_capture_cb, &cap);

    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 240.0f;
    fi.height = 160.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* Edit password text AND directly invoke lnv_ui_semantic_announce to prove defense-in-depth in a11y_win32.cpp. */
    LNV_CHECK_OK(lnv_node_set_string(ui, pw, LNV_PROP_TEXT, "hunter2"));
    LNV_CHECK_OK(lnv_ui_semantic_announce(ui, lnv_semantic_id_node(pw), LNV_LIVE_POLITE, "hunter2"));
    fi.time_ns = 32000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(cap.count, 0u);

    /* Sanity check: a non-password live region still announces normally. */
    LNV_CHECK_OK(lnv_node_set_string(ui, txt, LNV_PROP_TEXT, "Ready"));
    fi.time_ns = 48000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(cap.count, 1u);
    LNV_CHECK(strcmp(cap.last, "Ready") == 0);

    lnv_a11y_win32_set_notification_hook_for_test_(bridge, nullptr, nullptr);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

/* ---- PR I regression tests (36#4-#12, 36#6 2000 children) ------------------------------------- */

struct FocusEvCap {
    uint32_t count;
    uint32_t root_count;
    LnvSemanticId last_target;
};

static void focus_ev_cap_cb(void *user, LnvSemanticId target, bool is_root)
{
    FocusEvCap *c = static_cast<FocusEvCap *>(user);
    c->count++;
    if (is_root) c->root_count++;
    c->last_target = target;
}

static void prI_step_frame(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static IRawElementProviderFragment *prI_find_child_by_name(IRawElementProviderFragment *parent, const wchar_t *want)
{
    IRawElementProviderFragment *cur = nullptr;
    if (FAILED(parent->Navigate(NavigateDirection_FirstChild, &cur))) return nullptr;
    while (cur != nullptr) {
        IRawElementProviderSimple *s = nullptr;
        if (SUCCEEDED(cur->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s)))) {
            VARIANT v;
            VariantInit(&v);
            if (SUCCEEDED(s->GetPropertyValue(UIA_NamePropertyId, &v)) && v.vt == VT_BSTR && v.bstrVal != nullptr &&
                wcscmp(v.bstrVal, want) == 0) {
                VariantClear(&v);
                s->Release();
                return cur;
            }
            VariantClear(&v);
            s->Release();
        }
        IRawElementProviderFragment *sub = prI_find_child_by_name(cur, want);
        if (sub != nullptr) {
            cur->Release();
            return sub;
        }
        IRawElementProviderFragment *nxt = nullptr;
        HRESULT hr = cur->Navigate(NavigateDirection_NextSibling, &nxt);
        cur->Release();
        if (FAILED(hr)) return nullptr;
        cur = nxt;
    }
    return nullptr;
}

static void test_a11y_prI_fixes(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 400, 300, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode root = lnv_ui_root(ui);
    LnvNode outer = {0u}, inner = {0u}, tf_ro = {0u}, sl_ro = {0u}, tf_mut = {0u}, sv = {0u}, dlg = {0u}, btn = {0u};
    {
        LnvValue pv = {};
        pv.type = LNV_VALUE_THICKNESS;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        pv.u.thickness = lnv_thickness(30.0f, 20.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_WIDTH, lnv_length_dp(380.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(260.0f)));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &inner) == LNV_OK);
        pv.u.thickness = lnv_thickness(40.0f, 30.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, inner, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_WIDTH, lnv_length_dp(320.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(220.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, root, outer));
        LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    }

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_ro) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_ro, LNV_PROP_ACCESSIBLE_NAME, "ROField"));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_ro, LNV_PROP_TEXT, "locked"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tf_ro, LNV_PROP_READ_ONLY, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_ro, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_ro, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, inner, tf_ro));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SLIDER, &sl_ro) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, sl_ro, LNV_PROP_ACCESSIBLE_NAME, "ROSlider"));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl_ro, LNV_PROP_MIN, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl_ro, LNV_PROP_MAX, 10.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, sl_ro, LNV_PROP_VALUE, 4.0f));
    LNV_CHECK_OK(lnv_node_append(ui, inner, sl_ro));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &tf_mut) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_mut, LNV_PROP_ACCESSIBLE_NAME, "MutField"));
    LNV_CHECK_OK(lnv_node_set_string(ui, tf_mut, LNV_PROP_TEXT, "abcd"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_mut, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tf_mut, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, inner, tf_mut));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, sv, LNV_PROP_ACCESSIBLE_NAME, "ScrollBox"));
    LNV_CHECK_OK(lnv_node_append(ui, inner, sv));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DIALOG, &dlg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, dlg, LNV_PROP_ACCESSIBLE_NAME, "TestDlg"));
    LNV_CHECK_OK(lnv_node_append(ui, inner, dlg));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "FocusBtn"));
    LNV_CHECK_OK(lnv_node_append(ui, inner, btn));

    prI_step_frame(ui, 400.0f, 300.0f, 16000000LL);

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    FocusEvCap fcap = {};
    lnv_a11y_win32_set_focus_event_hook_for_test_(bridge, focus_ev_cap_cb, &fcap);

    IRawElementProviderFragmentRoot *root_p = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    IRawElementProviderFragment *root_f = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));

    /* 36#10: ElementProviderFromPoint rejects NaN / Inf. */
    {
        IRawElementProviderFragment *hit = nullptr;
        LNV_CHECK(root_p->ElementProviderFromPoint(static_cast<double>(NAN), 10.0, &hit) == E_INVALIDARG);
        LNV_CHECK(root_p->ElementProviderFromPoint(10.0, static_cast<double>(INFINITY), &hit) == E_INVALIDARG);
    }

    /* 36#7: Read-only IValueProvider::SetValue and IRangeValueProvider::SetValue return UIA_E_ELEMENTNOTENABLED. */
    {
        IRawElementProviderFragment *pf = prI_find_child_by_name(root_f, L"ROField");
        LNV_REQUIRE(pf != nullptr);
        IRawElementProviderSimple *ps = nullptr;
        LNV_REQUIRE(SUCCEEDED(pf->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&ps))));
        IValueProvider *vp = nullptr;
        LNV_REQUIRE(SUCCEEDED(ps->GetPatternProvider(UIA_ValuePatternId, reinterpret_cast<IUnknown **>(&vp))));
        LNV_CHECK(vp->SetValue(L"changed") == static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED));
        LNV_CHECK(strcmp(lnv_node_get_string(ui, tf_ro, LNV_PROP_TEXT, nullptr), "locked") == 0);
        vp->Release();
        ps->Release();
        pf->Release();

        IRawElementProviderFragment *sf = prI_find_child_by_name(root_f, L"ROSlider");
        LNV_REQUIRE(sf != nullptr);
        IRawElementProviderSimple *ss = nullptr;
        LNV_REQUIRE(SUCCEEDED(sf->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&ss))));
        IRangeValueProvider *rvp = nullptr;
        LNV_REQUIRE(SUCCEEDED(ss->GetPatternProvider(UIA_RangeValuePatternId, reinterpret_cast<IUnknown **>(&rvp))));
        LNV_CHECK(rvp->SetValue(1e300) == E_INVALIDARG); /* 36#12 */
        LNV_CHECK(rvp->SetValue(static_cast<double>(NAN)) == E_INVALIDARG); /* 36#12 */
        rvp->Release();
        ss->Release();
        sf->Release();
    }

    /* 36#12: IScrollProvider::SetScrollPercent rejects NaN / Inf / <0 (!=-1) / >100. */
    {
        IRawElementProviderFragment *sf = prI_find_child_by_name(root_f, L"ScrollBox");
        LNV_REQUIRE(sf != nullptr);
        IRawElementProviderSimple *ss = nullptr;
        LNV_REQUIRE(SUCCEEDED(sf->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&ss))));
        IScrollProvider *scp = nullptr;
        LNV_REQUIRE(SUCCEEDED(ss->GetPatternProvider(UIA_ScrollPatternId, reinterpret_cast<IUnknown **>(&scp))));
        LNV_CHECK(scp->SetScrollPercent(-50.0, 0.0) == E_INVALIDARG);
        LNV_CHECK(scp->SetScrollPercent(0.0, static_cast<double>(NAN)) == E_INVALIDARG);
        LNV_CHECK(scp->SetScrollPercent(150.0, 0.0) == E_INVALIDARG);
        scp->Release();
        ss->Release();
        sf->Release();
    }

    /* 36#8, 36#9, 36#10, 36#12, 36#5 on MutField TextProvider & TextRangeProvider. */
    {
        IRawElementProviderFragment *mf = prI_find_child_by_name(root_f, L"MutField");
        LNV_REQUIRE(mf != nullptr);
        IRawElementProviderSimple *ms = nullptr;
        LNV_REQUIRE(SUCCEEDED(mf->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&ms))));
        ITextProvider *tp = nullptr;
        LNV_REQUIRE(SUCCEEDED(ms->GetPatternProvider(UIA_TextPatternId, reinterpret_cast<IUnknown **>(&tp))));

        ITextRangeProvider *r_bad = nullptr;
        LNV_CHECK(tp->RangeFromChild(nullptr, &r_bad) == E_INVALIDARG); /* 36#12 */
        UiaPoint bad_pt = {static_cast<double>(NAN), 10.0};
        LNV_CHECK(tp->RangeFromPoint(bad_pt, &r_bad) == E_INVALIDARG); /* 36#10 */

        /* 36#8: range [1,3) on "abcd", then change text to emoji+a (5 bytes UTF-8) -> snap to valid boundary. */
        ITextRangeProvider *rng = nullptr;
        LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&rng)));
        int moved = 0;
        LNV_CHECK(SUCCEEDED(rng->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, 1, &moved)));
        LNV_CHECK(SUCCEEDED(rng->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character, -1, &moved)));
        LNV_CHECK_OK(lnv_node_set_string(ui, tf_mut, LNV_PROP_TEXT, "\xF0\x9F\x98\x80" "a"));
        BSTR b = nullptr;
        LNV_CHECK(SUCCEEDED(rng->GetText(-1, &b)) && b != nullptr);
        if (b != nullptr) {
            for (UINT wi = 0u; wi < SysStringLen(b); ++wi) {
                LNV_CHECK(b[wi] != 0xFFFDu);
            }
            SysFreeString(b);
        }
        LNV_CHECK(rng->GetText(-2, &b) == E_INVALIDARG); /* 36#12 */

        /* 36#12: GetText(1) on emoji surrogate pair must NOT emit lone high surrogate. */
        ITextRangeProvider *er = nullptr;
        LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&er)));
        LNV_CHECK(SUCCEEDED(er->GetText(1, &b)) && b != nullptr);
        if (b != nullptr) {
            LNV_CHECK_EQ_U64(SysStringLen(b), 0u);
            SysFreeString(b);
        }
        er->Release();

        /* 36#12: Compare / CompareEndpoints clamp past-end ranges after text shrinks. */
        ITextRangeProvider *r1 = nullptr, *r2 = nullptr;
        LNV_CHECK_OK(lnv_node_set_string(ui, tf_mut, LNV_PROP_TEXT, "abcdefgh"));
        LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&r1)));
        LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&r2)));
        LNV_CHECK(SUCCEEDED(r1->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, 6, &moved)));
        LNV_CHECK(SUCCEEDED(r2->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, 7, &moved)));
        LNV_CHECK_OK(lnv_node_set_string(ui, tf_mut, LNV_PROP_TEXT, "a"));
        BOOL eq = FALSE;
        LNV_CHECK(SUCCEEDED(r1->Compare(r2, &eq)) && eq == TRUE);
        r1->Release();
        r2->Release();

        /* 36#9: Non-degenerate [0,1) on "a" moving forward by Document/Character 1 must NOT collapse to [1,1). */
        ITextRangeProvider *mr = nullptr;
        LNV_REQUIRE(SUCCEEDED(tp->get_DocumentRange(&mr)));
        moved = 99;
        LNV_CHECK(SUCCEEDED(mr->Move(TextUnit_Document, 1, &moved)));
        LNV_CHECK_EQ_INT(moved, 0);
        LNV_CHECK(SUCCEEDED(mr->GetText(-1, &b)) && b != nullptr && wcscmp(b, L"a") == 0);
        if (b != nullptr) SysFreeString(b);
        moved = 99;
        LNV_CHECK(SUCCEEDED(mr->Move(TextUnit_Character, 1, &moved)));
        LNV_CHECK_EQ_INT(moved, 0);
        LNV_CHECK(SUCCEEDED(mr->GetText(-1, &b)) && b != nullptr && wcscmp(b, L"a") == 0);
        if (b != nullptr) SysFreeString(b);
        mr->Release();

        /* 36#5: Destroy tf_mut while holding rng -> COM methods must return UIA_E_ELEMENTNOTAVAILABLE
         * and GetEnclosingElement must NOT resurrect a live provider. */
        lnv_node_destroy(ui, tf_mut);
        prI_step_frame(ui, 400.0f, 300.0f, 32000000LL);
        uint32_t live_before = lnv_a11y_win32_live_provider_count_for_test_(bridge);
        IRawElementProviderSimple *enc = nullptr;
        ITextRangeProvider *cl = nullptr;
        SAFEARRAY *ch_sa = nullptr;
        LNV_CHECK(rng->GetEnclosingElement(&enc) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE) && enc == nullptr);
        LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), live_before);
        LNV_CHECK(rng->Clone(&cl) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(rng->GetChildren(&ch_sa) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(rng->Select() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(rng->ScrollIntoView(TRUE) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        SupportedTextSelection sts = SupportedTextSelection_None;
        LNV_CHECK(tp->get_SupportedTextSelection(&sts) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));

        rng->Release();
        tp->Release();
        ms->Release();
        mf->Release();
    }

    /* 36#5: IWindowProvider methods on destroyed dialog return UIA_E_ELEMENTNOTAVAILABLE. */
    {
        IRawElementProviderFragment *df = prI_find_child_by_name(root_f, L"TestDlg");
        LNV_REQUIRE(df != nullptr);
        IRawElementProviderSimple *ds = nullptr;
        LNV_REQUIRE(SUCCEEDED(df->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&ds))));
        IWindowProvider *wp = nullptr;
        LNV_REQUIRE(SUCCEEDED(ds->GetPatternProvider(UIA_WindowPatternId, reinterpret_cast<IUnknown **>(&wp))));
        lnv_node_destroy(ui, dlg);
        prI_step_frame(ui, 400.0f, 300.0f, 48000000LL);
        BOOL bw = FALSE;
        WindowVisualState vs = WindowVisualState_Normal;
        WindowInteractionState is = WindowInteractionState_Running;
        LNV_CHECK(wp->WaitForInputIdle(1, &bw) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(wp->get_CanMaximize(&bw) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(wp->get_CanMinimize(&bw) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(wp->get_IsTopmost(&bw) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(wp->get_WindowVisualState(&vs) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        LNV_CHECK(wp->get_WindowInteractionState(&is) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
        wp->Release();
        ds->Release();
        df->Release();
    }

    /* 36#11: Clearing focus must NOT emit UIA focus-changed event on the root window. */
    LNV_CHECK_OK(lnv_node_focus(ui, btn, LNV_FOCUS_PROGRAM));
    prI_step_frame(ui, 400.0f, 300.0f, 64000000LL);
    LNV_CHECK(fcap.count > 0u);
    memset(&fcap, 0, sizeof(fcap));
    LnvNode zero = {0u};
    LNV_CHECK_OK(lnv_node_focus(ui, zero, LNV_FOCUS_PROGRAM));
    prI_step_frame(ui, 400.0f, 300.0f, 80000000LL);
    LNV_CHECK_EQ_U64(fcap.root_count, 0u);

    root_f->Release();
    root_p->Release();
    lnv_a11y_win32_set_focus_event_hook_for_test_(bridge, nullptr, nullptr);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

static void test_a11y_prI_2000_children_traverse_and_destroy(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 400, 300, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode root = lnv_ui_root(ui);
    LnvNode outer = {0u}, inner = {0u}, list_box = {0u};
    {
        LnvValue pv = {};
        pv.type = LNV_VALUE_THICKNESS;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
        pv.u.thickness = lnv_thickness(12.0f, 16.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &pv));
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &inner) == LNV_OK);
        pv.u.thickness = lnv_thickness(20.0f, 24.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, inner, LNV_PROP_PADDING, &pv));
    }
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &list_box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, list_box, LNV_PROP_ACCESSIBLE_NAME, "Box2000"));
    LNV_CHECK_OK(lnv_node_append(ui, root, outer));
    LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    LNV_CHECK_OK(lnv_node_append(ui, inner, list_box));

    for (uint32_t i = 0u; i < 2000u; ++i) {
        LnvNode item = {0u};
        char nm[32];
        (void)snprintf(nm, sizeof(nm), "it_%u", (unsigned)i);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &item) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_string(ui, item, LNV_PROP_ACCESSIBLE_NAME, nm));
        LNV_CHECK_OK(lnv_node_append(ui, list_box, item));
    }
    prI_step_frame(ui, 400.0f, 300.0f, 16000000LL);

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    IRawElementProviderFragmentRoot *root_p = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    IRawElementProviderFragment *root_f = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));

    IRawElementProviderFragment *bf = prI_find_child_by_name(root_f, L"Box2000");
    LNV_REQUIRE(bf != nullptr);

    DWORD t0 = GetTickCount();
    uint32_t visited = 0u;
    IRawElementProviderFragment *held[2000];
    memset(held, 0, sizeof(held));
    IRawElementProviderFragment *cur = nullptr;
    LNV_CHECK(SUCCEEDED(bf->Navigate(NavigateDirection_FirstChild, &cur)));
    while (cur != nullptr) {
        if (visited < 2000u) held[visited] = cur;
        visited++;
        IRawElementProviderFragment *nxt = nullptr;
        LNV_CHECK(SUCCEEDED(cur->Navigate(NavigateDirection_NextSibling, &nxt)));
        if (visited > 2000u) cur->Release();
        cur = nxt;
    }
    DWORD t1 = GetTickCount();
    uint32_t live_peak = lnv_a11y_win32_live_provider_count_for_test_(bridge);
    printf("[PRI-2000] traversed=%u in %lu ms (live_peak=%u)\n",
           (unsigned)visited, (unsigned long)(t1 - t0), (unsigned)live_peak);
    fflush(stdout);
    LNV_CHECK_EQ_U64(visited, 2000u);
    LNV_CHECK(live_peak >= 2001u);

    /* Bulk-destroy container in one frame while all 2000 providers are held alive! */
    lnv_node_destroy(ui, list_box);
    prI_step_frame(ui, 400.0f, 300.0f, 32000000LL);
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (held[i] != nullptr) {
            IRawElementProviderSimple *s = nullptr;
            if (SUCCEEDED(held[i]->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s)))) {
                ProviderOptions opts = ProviderOptions_ClientSideProvider;
                LNV_CHECK(s->get_ProviderOptions(&opts) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
                s->Release();
            }
            held[i]->Release();
        }
    }
    ULONG rc_bf = bf->Release();
    LNV_CHECK_EQ_U64(rc_bf, 0u);
    root_f->Release();
    root_p->Release();
    /* Only root (plus optionally outer while UIA holds a StructureChanged ref until destroy) may remain. */
    LNV_CHECK(lnv_a11y_win32_live_provider_count_for_test_(bridge) <= 2u);

    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

static void wb_a11y_exec_cb(LnvUi *ui, LnvCommand cmd, void *user)
{
    uint32_t *cnt = static_cast<uint32_t *>(user);
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (cnt != nullptr) (*cnt)++;
}

static IRawElementProviderFragment *wb_find_child_by_type(IRawElementProviderFragment *parent, long want_type)
{
    IRawElementProviderFragment *cur = nullptr;
    if (FAILED(parent->Navigate(NavigateDirection_FirstChild, &cur))) return nullptr;
    while (cur != nullptr) {
        IRawElementProviderSimple *s = nullptr;
        bool match = false;
        if (SUCCEEDED(cur->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s)))) {
            VARIANT v;
            VariantInit(&v);
            if (SUCCEEDED(s->GetPropertyValue(UIA_ControlTypePropertyId, &v)) &&
                v.vt == VT_I4 && v.lVal == want_type) {
                match = true;
            }
            VariantClear(&v);
            s->Release();
        }
        if (match) return cur;
        IRawElementProviderFragment *sub = wb_find_child_by_type(cur, want_type);
        if (sub != nullptr) {
            cur->Release();
            return sub;
        }
        IRawElementProviderFragment *nxt = nullptr;
        if (FAILED(cur->Navigate(NavigateDirection_NextSibling, &nxt))) nxt = nullptr;
        cur->Release();
        cur = nxt;
    }
    return nullptr;
}

static void test_a11y_workbench_toolbar_statusbar(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 480, 240, false);
    LNV_REQUIRE(hwnd != nullptr);

    uint32_t invokes = 0u;
    LnvCommand c_save = {0u}, c_chk = {0u};
    LnvCommandDesc cd = lnv_command_desc_default();
    cd.execute = wb_a11y_exec_cb;
    cd.user = &invokes;
    cd.name = "a11y.save";
    cd.label = "&Save";
    cd.icon_name = "save";
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_save));
    cd.name = "a11y.wrap";
    cd.label = "Word Wrap";
    cd.icon_name = "check";
    cd.checkable = true;
    cd.checked = true;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_chk));

    LnvNode root = lnv_ui_root(ui);
    LnvNode col = {0u}, tb = {0u}, sb = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STATUS_BAR, &sb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, sb));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));

    LnvToolBarItemDesc tbi[2];
    memset(tbi, 0, sizeof(tbi));
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[0].command_name = "a11y.save";
    tbi[0].tooltip_utf8 = "Save active document";
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND; tbi[1].command_name = "a11y.wrap";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 2u));

    LnvStatusSectionDesc sbs[3];
    memset(sbs, 0, sizeof(sbs));
    sbs[0].section_id = "msg"; sbs[0].kind = LNV_STATUS_SECTION_TEXT;
    sbs[0].text_utf8 = "Ready"; sbs[0].visible = true; sbs[0].live_region = false;
    sbs[1].section_id = "live"; sbs[1].kind = LNV_STATUS_SECTION_TEXT;
    sbs[1].text_utf8 = "Synced"; sbs[1].visible = true; sbs[1].live_region = true;
    sbs[2].section_id = "prog"; sbs[2].kind = LNV_STATUS_SECTION_PROGRESS;
    sbs[2].text_utf8 = "Build"; sbs[2].visible = true;
    LNV_CHECK_OK(lnv_status_bar_set_sections(ui, sb, sbs, 3u));
    LNV_CHECK_OK(lnv_status_bar_set_progress(ui, sb, "prog", 0.6f, false, true));
    prI_step_frame(ui, 480.0f, 240.0f, 16000000LL);

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    IRawElementProviderFragmentRoot *root_p = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    IRawElementProviderFragment *root_f = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));

    /* ToolBar + buttons */
    IRawElementProviderFragment *tb_f = wb_find_child_by_type(root_f, UIA_ToolBarControlTypeId);
    IRawElementProviderFragment *sb_f = wb_find_child_by_type(root_f, UIA_StatusBarControlTypeId);
    LNV_REQUIRE(tb_f != nullptr);
    LNV_REQUIRE(sb_f != nullptr);

    /* Verify ToolBar buttons: stripped name, tooltip description, InvokePattern, TogglePattern on checked. */
    IRawElementProviderFragment *b_save = prI_find_child_by_name(tb_f, L"Save");
    LNV_REQUIRE(b_save != nullptr);
    {
        IRawElementProviderSimple *s = nullptr;
        LNV_REQUIRE(SUCCEEDED(b_save->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
        VARIANT v;
        VariantInit(&v);
        LNV_CHECK(SUCCEEDED(s->GetPropertyValue(UIA_ControlTypePropertyId, &v)) &&
                  v.vt == VT_I4 && v.lVal == UIA_ButtonControlTypeId);
        VariantClear(&v);
        IUnknown *inv_unk = nullptr;
        LNV_CHECK(SUCCEEDED(s->GetPatternProvider(UIA_InvokePatternId, &inv_unk)) && inv_unk != nullptr);
        if (inv_unk != nullptr) {
            IInvokeProvider *inv = nullptr;
            LNV_CHECK(SUCCEEDED(inv_unk->QueryInterface(IID_IInvokeProvider, reinterpret_cast<void **>(&inv))));
            if (inv != nullptr) {
                LNV_CHECK(SUCCEEDED(inv->Invoke()));
                inv->Release();
            }
            inv_unk->Release();
        }
        s->Release();
    }
    LNV_CHECK_EQ_U64(invokes, 1u);
    b_save->Release();

    IRawElementProviderFragment *b_wrap = prI_find_child_by_name(tb_f, L"Word Wrap");
    LNV_REQUIRE(b_wrap != nullptr);
    {
        IRawElementProviderSimple *s = nullptr;
        LNV_REQUIRE(SUCCEEDED(b_wrap->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
        IUnknown *tog_unk = nullptr;
        LNV_CHECK(SUCCEEDED(s->GetPatternProvider(UIA_TogglePatternId, &tog_unk)) && tog_unk != nullptr);
        if (tog_unk != nullptr) {
            IToggleProvider *tog = nullptr;
            LNV_CHECK(SUCCEEDED(tog_unk->QueryInterface(IID_IToggleProvider, reinterpret_cast<void **>(&tog))));
            if (tog != nullptr) {
                ToggleState ts = ToggleState_Off;
                LNV_CHECK(SUCCEEDED(tog->get_ToggleState(&ts)));
                LNV_CHECK(ts == ToggleState_On);
                tog->Release();
            }
            tog_unk->Release();
        }
        s->Release();
    }
    b_wrap->Release();

    /* Verify StatusBar: default LiveSetting Off, live_region Polite, progress RangeValue 0.6. */
    IRawElementProviderFragment *s_msg = prI_find_child_by_name(sb_f, L"Ready");
    LNV_REQUIRE(s_msg != nullptr);
    {
        IRawElementProviderSimple *s = nullptr;
        LNV_REQUIRE(SUCCEEDED(s_msg->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
        VARIANT v;
        VariantInit(&v);
        LNV_CHECK(SUCCEEDED(s->GetPropertyValue(UIA_LiveSettingPropertyId, &v)) &&
                  v.vt == VT_I4 && v.lVal == 0 /* Off */);
        VariantClear(&v);
        s->Release();
    }
    s_msg->Release();

    IRawElementProviderFragment *s_live = prI_find_child_by_name(sb_f, L"Synced");
    LNV_REQUIRE(s_live != nullptr);
    {
        IRawElementProviderSimple *s = nullptr;
        LNV_REQUIRE(SUCCEEDED(s_live->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
        VARIANT v;
        VariantInit(&v);
        LNV_CHECK(SUCCEEDED(s->GetPropertyValue(UIA_LiveSettingPropertyId, &v)) &&
                  v.vt == VT_I4 && v.lVal == 1 /* Polite */);
        VariantClear(&v);
        s->Release();
    }
    s_live->Release();

    IRawElementProviderFragment *s_prog = prI_find_child_by_name(sb_f, L"Build");
    LNV_REQUIRE(s_prog != nullptr);
    {
        IRawElementProviderSimple *s = nullptr;
        LNV_REQUIRE(SUCCEEDED(s_prog->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
        VARIANT v;
        VariantInit(&v);
        LNV_CHECK(SUCCEEDED(s->GetPropertyValue(UIA_ControlTypePropertyId, &v)) &&
                  v.vt == VT_I4 && v.lVal == UIA_ProgressBarControlTypeId);
        VariantClear(&v);
        IUnknown *rv_unk = nullptr;
        LNV_CHECK(SUCCEEDED(s->GetPatternProvider(UIA_RangeValuePatternId, &rv_unk)) && rv_unk != nullptr);
        if (rv_unk != nullptr) {
            IRangeValueProvider *rv = nullptr;
            LNV_CHECK(SUCCEEDED(rv_unk->QueryInterface(IID_IRangeValueProvider, reinterpret_cast<void **>(&rv))));
            if (rv != nullptr) {
                double val = 0.0;
                LNV_CHECK(SUCCEEDED(rv->get_Value(&val)));
                LNV_CHECK(fabs(val - 0.6) < 0.02);
                rv->Release();
            }
            rv_unk->Release();
        }
        s->Release();
    }
    s_prog->Release();

    sb_f->Release();
    tb_f->Release();
    root_f->Release();
    root_p->Release();
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

/* ---- Dates (RFC-0041 §10.3) -------------------------------------------------------------------------------- */

struct DateClientArgs {
    HWND     hwnd;
    HANDLE   done_event;
    HRESULT  last_hr;
    /* a day of the calendar */
    bool     found_chosen, chosen_selected, chosen_enabled;
    bool     found_today;
    bool     found_disabled, disabled_enabled, disabled_refused, disabled_selected;
    bool     found_other, other_selected_before, other_select_ok, other_selected, chosen_selected_after;
    int      selection_count;
    /* the box */
    bool     found_box, value_ok, value_set, value_after_ok, rubbish_refused, text_ok, expanded, collapsed;
    wchar_t  value[64], value_after[64], text[64];
};

static bool date_day_is_selected(IUIAutomationElement *el)
{
    IUIAutomationSelectionItemPattern *si = nullptr;
    BOOL on = FALSE;
    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                          reinterpret_cast<void **>(&si))) &&
        si != nullptr) {
        (void)si->get_CurrentIsSelected(&on);
        si->Release();
    }
    return on == TRUE;
}

static bool date_day_select(IUIAutomationElement *el)
{
    IUIAutomationSelectionItemPattern *si = nullptr;
    HRESULT hr = E_FAIL;
    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                          reinterpret_cast<void **>(&si))) &&
        si != nullptr) {
        hr = si->Select();
        si->Release();
    }
    return SUCCEEDED(hr);
}

static void date_take_bstr(BSTR s, wchar_t *out, size_t cap)
{
    if (s != nullptr) (void)wcsncpy_s(out, cap, s, _TRUNCATE);
    SysFreeString(s);
}

static DWORD WINAPI date_uia_client_thread(LPVOID param)
{
    DateClientArgs *a = static_cast<DateClientArgs *>(param);
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root = nullptr;
    bool init_ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    a->last_hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                  reinterpret_cast<void **>(&uia));
    if (SUCCEEDED(a->last_hr) && uia != nullptr) a->last_hr = uia->ElementFromHandle(a->hwnd, &root);
    if (FAILED(a->last_hr) || root == nullptr) goto done;

    if (IUIAutomationElement *cal = find_by_ct_and_name(uia, root, UIA_ListControlTypeId, L"December 2026")) {
        IUIAutomationElement *chosen = find_by_ct_and_name(uia, cal, UIA_ListItemControlTypeId, L"Friday, 25 December 2026");
        IUIAutomationElement *other = find_by_ct_and_name(uia, cal, UIA_ListItemControlTypeId, L"Thursday, 24 December 2026");
        IUIAutomationElement *off = find_by_ct_and_name(uia, cal, UIA_ListItemControlTypeId, L"Saturday, 26 December 2026");
        IUIAutomationElement *today = find_by_ct_and_name(uia, cal, UIA_ListItemControlTypeId, L"Wednesday, 23 December 2026, Today");
        BOOL on = FALSE;
        a->found_chosen = chosen != nullptr;
        a->found_other = other != nullptr;
        a->found_disabled = off != nullptr;
        a->found_today = today != nullptr;
        if (chosen != nullptr) {
            a->chosen_selected = date_day_is_selected(chosen);
            a->chosen_enabled = SUCCEEDED(chosen->get_CurrentIsEnabled(&on)) && on == TRUE;
        }
        if (off != nullptr) {
            a->disabled_enabled = SUCCEEDED(off->get_CurrentIsEnabled(&on)) && on == TRUE;
            a->disabled_refused = !date_day_select(off);
            a->disabled_selected = date_day_is_selected(off);
        }
        if (other != nullptr) {
            a->other_selected_before = date_day_is_selected(other);
            a->other_select_ok = date_day_select(other);
            a->other_selected = date_day_is_selected(other);
            if (chosen != nullptr) a->chosen_selected_after = date_day_is_selected(chosen);
        }
        {
            IUIAutomationSelectionPattern *sp = nullptr;
            IUIAutomationElementArray *arr = nullptr;
            if (SUCCEEDED(cal->GetCurrentPatternAs(UIA_SelectionPatternId, IID_IUIAutomationSelectionPattern,
                                                   reinterpret_cast<void **>(&sp))) &&
                sp != nullptr) {
                if (SUCCEEDED(sp->GetCurrentSelection(&arr)) && arr != nullptr) {
                    (void)arr->get_Length(&a->selection_count);
                    arr->Release();
                }
                sp->Release();
            }
        }
        if (chosen != nullptr) chosen->Release();
        if (other != nullptr) other->Release();
        if (off != nullptr) off->Release();
        if (today != nullptr) today->Release();
        cal->Release();
    }

    if (IUIAutomationElement *box = find_by_ct_and_name(uia, root, UIA_EditControlTypeId, L"When")) {
        IUIAutomationValuePattern *vp = nullptr;
        IUIAutomationTextPattern *tp = nullptr;
        IUIAutomationExpandCollapsePattern *ec = nullptr;
        a->found_box = true;
        if (SUCCEEDED(box->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                               reinterpret_cast<void **>(&vp))) &&
            vp != nullptr) {
            BSTR s = nullptr;
            BSTR good = SysAllocString(L"2026-07-08");
            BSTR bad = SysAllocString(L"next week");
            a->value_ok = SUCCEEDED(vp->get_CurrentValue(&s));
            date_take_bstr(s, a->value, 64u);
            a->rubbish_refused = FAILED(vp->SetValue(bad));
            a->value_set = SUCCEEDED(vp->SetValue(good));
            s = nullptr;
            a->value_after_ok = SUCCEEDED(vp->get_CurrentValue(&s));
            date_take_bstr(s, a->value_after, 64u);
            SysFreeString(good);
            SysFreeString(bad);
            vp->Release();
        }
        if (SUCCEEDED(box->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                               reinterpret_cast<void **>(&tp))) &&
            tp != nullptr) {
            IUIAutomationTextRange *rg = nullptr;
            if (SUCCEEDED(tp->get_DocumentRange(&rg)) && rg != nullptr) {
                BSTR s = nullptr;
                a->text_ok = SUCCEEDED(rg->GetText(-1, &s));
                date_take_bstr(s, a->text, 64u);
                rg->Release();
            }
            tp->Release();
        }
        if (SUCCEEDED(box->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                               reinterpret_cast<void **>(&ec))) &&
            ec != nullptr) {
            ExpandCollapseState s0 = ExpandCollapseState_LeafNode, s1 = ExpandCollapseState_LeafNode;
            if (SUCCEEDED(ec->get_CurrentExpandCollapseState(&s0)) && s0 == ExpandCollapseState_Collapsed &&
                SUCCEEDED(ec->Expand()) && SUCCEEDED(ec->get_CurrentExpandCollapseState(&s1))) {
                a->expanded = s1 == ExpandCollapseState_Expanded;
            }
            if (SUCCEEDED(ec->Collapse()) && SUCCEEDED(ec->get_CurrentExpandCollapseState(&s1))) {
                a->collapsed = s1 == ExpandCollapseState_Collapsed;
            }
            ec->Release();
        }
        box->Release();
    }

done:
    if (root != nullptr) root->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->done_event);
    return 0;
}

/* ---- Colors and fonts (RFC-0041 §10.3) --------------------------------------------------------------------- */

struct ColorClientArgs {
    HWND     hwnd;
    HANDLE   done_event;
    HRESULT  last_hr;
    bool     found_hue, hue_set;
    double   hue_most, hue_after;
    bool     found_well, well_expanded, well_collapsed;
    int      boxes;   /* of FontPicker: its frame is not another one */
    bool     found_font, font_expanded, font_collapsed;
    wchar_t  font[64];
};

static void color_expand_and_collapse(IUIAutomationElement *el, bool *out_expanded, bool *out_collapsed)
{
    IUIAutomationExpandCollapsePattern *ec = nullptr;
    ExpandCollapseState is = ExpandCollapseState_LeafNode;
    if (FAILED(el->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                       reinterpret_cast<void **>(&ec))) ||
        ec == nullptr) {
        return;
    }
    *out_expanded = SUCCEEDED(ec->get_CurrentExpandCollapseState(&is)) && is == ExpandCollapseState_Collapsed &&
                    SUCCEEDED(ec->Expand()) && SUCCEEDED(ec->get_CurrentExpandCollapseState(&is)) &&
                    is == ExpandCollapseState_Expanded;
    *out_collapsed = SUCCEEDED(ec->Collapse()) && SUCCEEDED(ec->get_CurrentExpandCollapseState(&is)) &&
                     is == ExpandCollapseState_Collapsed;
    ec->Release();
}

static DWORD WINAPI color_uia_client_thread(LPVOID param)
{
    ColorClientArgs *a = static_cast<ColorClientArgs *>(param);
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root = nullptr;
    bool init_ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    a->last_hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                  reinterpret_cast<void **>(&uia));
    if (SUCCEEDED(a->last_hr) && uia != nullptr) a->last_hr = uia->ElementFromHandle(a->hwnd, &root);
    if (SUCCEEDED(a->last_hr) && root != nullptr) {
        if (IUIAutomationElement *hue = find_by_ct_and_name(uia, root, UIA_SliderControlTypeId, L"Hue")) {
            IUIAutomationRangeValuePattern *rv = nullptr;
            a->found_hue = true;
            if (SUCCEEDED(hue->GetCurrentPatternAs(UIA_RangeValuePatternId, IID_IUIAutomationRangeValuePattern,
                                                   reinterpret_cast<void **>(&rv))) &&
                rv != nullptr) {
                (void)rv->get_CurrentMaximum(&a->hue_most);
                a->hue_set = SUCCEEDED(rv->SetValue(120.0)) && SUCCEEDED(rv->get_CurrentValue(&a->hue_after));
                rv->Release();
            }
            hue->Release();
        }
        if (IUIAutomationElement *well = find_by_ct_and_name(uia, root, UIA_ButtonControlTypeId, L"Fill")) {
            a->found_well = true;
            color_expand_and_collapse(well, &a->well_expanded, &a->well_collapsed);
            well->Release();
        }
        if (IUIAutomationElement *font = find_by_ct_and_name(uia, root, UIA_ComboBoxControlTypeId, L"Font")) {
            IUIAutomationValuePattern *vp = nullptr;
            IUIAutomationCondition *all = nullptr;
            IUIAutomationElementArray *arr = nullptr;
            VARIANT name = {};
            a->found_font = true;
            if (SUCCEEDED(font->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                                    reinterpret_cast<void **>(&vp))) &&
                vp != nullptr) {
                BSTR s = nullptr;
                (void)vp->get_CurrentValue(&s);
                date_take_bstr(s, a->font, 64u);
                vp->Release();
            }
            name.vt = VT_BSTR;
            name.bstrVal = SysAllocString(L"Font");
            if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NamePropertyId, name, &all)) && all != nullptr) {
                if (SUCCEEDED(root->FindAll(TreeScope_Descendants, all, &arr)) && arr != nullptr) {
                    (void)arr->get_Length(&a->boxes);
                    arr->Release();
                }
                all->Release();
            }
            SysFreeString(name.bstrVal);
            color_expand_and_collapse(font, &a->font_expanded, &a->font_collapsed);
            font->Release();
        }
    }
    if (root != nullptr) root->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->done_event);
    return 0;
}

static void test_a11y_color_and_font_controls(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_color_well(ui) == LNV_OK);   /* registers ColorPicker too */
    LNV_REQUIRE(lnv_ui_register_widget_font_picker(ui) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 480, 480, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode col = {0u}, picker = {0u}, well = {0u}, font = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLOR_PICKER, &picker) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLOR_WELL, &well) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_FONT_PICKER, &font) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_color(ui, picker, LNV_PROP_COLOR, lnv_color8(255u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set_string(ui, well, LNV_PROP_ACCESSIBLE_NAME, "Fill"));
    LNV_CHECK_OK(lnv_node_set_string(ui, font, LNV_PROP_ACCESSIBLE_NAME, "Font"));
    LNV_CHECK_OK(lnv_node_set_string(ui, font, LNV_PROP_FAMILY, "Not here"));
    LNV_CHECK_OK(lnv_node_append(ui, col, picker));
    LNV_CHECK_OK(lnv_node_append(ui, col, well));
    LNV_CHECK_OK(lnv_node_append(ui, col, font));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    int64_t t = 16000000LL;
    prI_step_frame(ui, 480.0f, 480.0f, t);
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(bridge));

    ColorClientArgs a = {};
    a.hwnd = hwnd;
    a.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(a.done_event != nullptr);
    HANDLE th = CreateThread(nullptr, 0, color_uia_client_thread, &a, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    HANDLE both[2] = {a.done_event, th};
    bool finished = false;
    for (ULONGLONG start = GetTickCount64(); GetTickCount64() - start < 25000u;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        t += 16000000LL;
        prI_step_frame(ui, 480.0f, 480.0f, t);
        if (WaitForMultipleObjects(2u, both, TRUE, 0u) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        (void)MsgWaitForMultipleObjects(1u, &th, FALSE, 20u, QS_ALLINPUT);
    }
    LNV_REQUIRE(finished);   /* otherwise the thread still uses `a` */
    CloseHandle(th);
    CloseHandle(a.done_event);
    LNV_CHECK(SUCCEEDED(a.last_hr));

    LNV_CHECK(a.found_hue);
    LNV_CHECK(a.hue_set);
    LNV_CHECK(fabs(a.hue_after - 120.0) < 0.5);
    LNV_CHECK(a.hue_most > 358.0 && a.hue_most <= 360.0);
    LnvValue v = {};
    LNV_CHECK_OK(lnv_node_get(ui, picker, LNV_PROP_COLOR, &v));
    LNV_CHECK(v.u.color.r == 0u && v.u.color.g == 255u && v.u.color.b == 0u && v.u.color.a == 255u);
    LNV_CHECK(a.found_well);
    LNV_CHECK(a.well_expanded);
    LNV_CHECK(a.well_collapsed);
    LNV_CHECK(a.found_font);
    LNV_CHECK_EQ_INT(a.boxes, 1);
    LNV_CHECK(wcscmp(a.font, L"Not here") == 0);
    LNV_CHECK(a.font_expanded);
    LNV_CHECK(a.font_collapsed);

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

static LnvCalendarDayFlags date_day_flags(void *user, LnvDate date)
{
    (void)user;
    return date.month == 12u && date.day == 26u ? LNV_CALENDAR_DAY_DISABLED : 0u;
}

static void test_a11y_date_controls(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_date_time_picker(ui) == LNV_OK);   /* registers Calendar too */
    HWND hwnd = create_test_hwnd(20, 20, 480, 360, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode col = {0u}, cal = {0u}, box = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_CALENDAR, &cal) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DATE_TIME_PICKER, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, cal, LNV_PROP_TODAY, "2026-12-23"));
    LNV_CHECK_OK(lnv_node_set_string(ui, cal, LNV_PROP_DATE, "2026-12-25"));
    LNV_CHECK_OK(lnv_calendar_set_day_flags(ui, cal, date_day_flags, nullptr));
    LNV_CHECK_OK(lnv_node_set_string(ui, box, LNV_PROP_ACCESSIBLE_NAME, "When"));
    LNV_CHECK_OK(lnv_node_set_string(ui, box, LNV_PROP_DATE_TIME, "2026-12-25"));
    LNV_CHECK_OK(lnv_node_append(ui, col, cal));
    LNV_CHECK_OK(lnv_node_append(ui, col, box));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    int64_t t = 16000000LL;
    prI_step_frame(ui, 480.0f, 360.0f, t);
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(bridge));

    DateClientArgs a = {};
    a.hwnd = hwnd;
    a.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(a.done_event != nullptr);
    HANDLE th = CreateThread(nullptr, 0, date_uia_client_thread, &a, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    HANDLE both[2] = {a.done_event, th};
    bool finished = false;
    for (ULONGLONG start = GetTickCount64(); GetTickCount64() - start < 25000u;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        t += 16000000LL;
        prI_step_frame(ui, 480.0f, 360.0f, t);
        if (WaitForMultipleObjects(2u, both, TRUE, 0u) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        (void)MsgWaitForMultipleObjects(1u, &th, FALSE, 20u, QS_ALLINPUT);
    }
    LNV_REQUIRE(finished);   /* otherwise the thread still uses `a` */
    CloseHandle(th);
    CloseHandle(a.done_event);
    if (FAILED(a.last_hr)) printf("IUIAutomation: 0x%08lx\n", static_cast<unsigned long>(a.last_hr));
    LNV_CHECK(SUCCEEDED(a.last_hr));

    LNV_CHECK(a.found_chosen);
    LNV_CHECK(a.chosen_selected);
    LNV_CHECK(a.chosen_enabled);
    LNV_CHECK(a.found_today);
    LNV_CHECK(a.found_disabled);
    LNV_CHECK(!a.disabled_enabled);
    LNV_CHECK(a.disabled_refused);
    LNV_CHECK(!a.disabled_selected);
    LNV_CHECK(a.found_other);
    LNV_CHECK(!a.other_selected_before);
    LNV_CHECK(a.other_select_ok);
    LNV_CHECK(a.other_selected);
    LNV_CHECK(!a.chosen_selected_after);
    LNV_CHECK_EQ_INT(a.selection_count, 1);
    LnvDate now = {};
    LNV_CHECK_OK(lnv_calendar_get_date(ui, cal, &now));
    LNV_CHECK(now.year == 2026 && now.month == 12u && now.day == 24u);

    LNV_CHECK(a.found_box);
    LNV_CHECK(a.value_ok);
    LNV_CHECK(wcscmp(a.value, L"2026-12-25") == 0);
    LNV_CHECK(a.rubbish_refused);
    LNV_CHECK(a.value_set);
    LNV_CHECK(a.value_after_ok);
    LNV_CHECK(wcscmp(a.value_after, L"2026-07-08") == 0);
    LNV_CHECK(a.text_ok);
    LNV_CHECK(wcscmp(a.text, L"2026-07-08") == 0);
    LNV_CHECK(a.expanded);
    LNV_CHECK(a.collapsed);

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

/* ---- A widget of the application (RFC-0043 §8) -------------------------------------------------------------- */

static struct {
    const char *row1;
    char value[16];
    uint32_t rows, selected;
} g_own;

static void own_semantics(const LnvWidgetSelf *self, LnvSemantics *out)
{
    (void)self;
    out->role = LNV_ROLE_LIST;
    out->name = "Bytes";
    out->value_text = g_own.value;
}
static uint32_t own_children(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    (void)self;
    for (uint32_t i = 0u; out != nullptr && i < g_own.rows && i < max; ++i) out[i] = i + 1u;
    return g_own.rows;
}
static LnvResult own_info(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    static const char *const names[] = {"", "one", "two", "three"};
    (void)self;
    if (sub_id == 0u) return LNV_OK;
    if (sub_id > g_own.rows) return LNV_ERR_NOT_FOUND;
    io->base.role = LNV_ROLE_LIST_ITEM;
    io->base.name = sub_id == 1u ? g_own.row1 : names[sub_id];
    if (sub_id == g_own.selected) io->base.states |= LNV_SEM_STATE_SELECTED;
    return LNV_OK;
}

/* What the client has heard, as bits. */
enum : LONG {
    OWN_NAME = 1, OWN_VALUE = 2, OWN_SELECTED = 4, OWN_UNSELECTED = 8, OWN_STRUCTURE = 16, OWN_HIDDEN = 32, OWN_FOUND = 64
};

struct OwnClientArgs {
    HWND   hwnd;
    HANDLE listening, changed, hidden, done_event;
    HRESULT last_hr;
    volatile LONG heard;
    int    rows, rows_after;
    bool   found_mark, found_mark_after, found_inner, found_kept;
};

/* One object for both kinds of events. It lives on the stack of the client, which takes it off before it returns. */
class OwnEvents final : public IUIAutomationPropertyChangedEventHandler, public IUIAutomationStructureChangedEventHandler {
public:
    explicit OwnEvents(OwnClientArgs *a) : a_(a), refs_(1) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs_)); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override
    {
        if (out == nullptr) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_IUIAutomationPropertyChangedEventHandler) {
            *out = static_cast<IUIAutomationPropertyChangedEventHandler *>(this);
        } else if (iid == IID_IUIAutomationStructureChangedEventHandler) {
            *out = static_cast<IUIAutomationStructureChangedEventHandler *>(this);
        } else {
            return E_NOINTERFACE;
        }
        (void)AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE HandlePropertyChangedEvent(IUIAutomationElement *sender, PROPERTYID id, VARIANT value) override
    {
        BSTR name = nullptr;
        LONG bit = 0;
        (void)sender->get_CurrentName(&name);
        if (name != nullptr) {
            if (id == UIA_NamePropertyId && value.vt == VT_BSTR && wcscmp(value.bstrVal, L"ONE") == 0) bit = OWN_NAME;
            if (id == UIA_ValueValuePropertyId && value.vt == VT_BSTR && wcscmp(value.bstrVal, L"7 of 9") == 0 &&
                wcscmp(name, L"Bytes") == 0) {
                bit = OWN_VALUE;
            }
            if (id == UIA_SelectionItemIsSelectedPropertyId && value.vt == VT_BOOL) {
                if (value.boolVal != VARIANT_FALSE && wcscmp(name, L"two") == 0) bit = OWN_SELECTED;
                if (value.boolVal == VARIANT_FALSE && wcscmp(name, L"ONE") == 0) bit = OWN_UNSELECTED;
            }
            if (wcscmp(name, L"mark") == 0) bit = OWN_HIDDEN;
        }
        SysFreeString(name);
        if (bit != 0) (void)InterlockedOr(&a_->heard, bit);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE HandleStructureChangedEvent(IUIAutomationElement *sender, StructureChangeType type,
                                                          SAFEARRAY *) override
    {
        BSTR name = nullptr;
        (void)sender->get_CurrentName(&name);
        if (name != nullptr && wcscmp(name, L"Bytes") == 0 && type == StructureChangeType_ChildrenInvalidated) {
            (void)InterlockedOr(&a_->heard, OWN_STRUCTURE);
        }
        SysFreeString(name);
        return S_OK;
    }

private:
    OwnClientArgs *a_;
    volatile LONG refs_;
};

static int own_count_rows(IUIAutomation *uia, IUIAutomationElement *root)
{
    IUIAutomationCondition *c = nullptr;
    IUIAutomationElementArray *arr = nullptr;
    VARIANT v = {};
    int n = -1;
    v.vt = VT_I4;
    v.lVal = UIA_ListItemControlTypeId;
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &c)) && c != nullptr) {
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, c, &arr)) && arr != nullptr) {
            (void)arr->get_Length(&n);
            arr->Release();
        }
        c->Release();
    }
    return n;
}

static bool own_finds(IUIAutomation *uia, IUIAutomationElement *root, const wchar_t *name)
{
    IUIAutomationCondition *c = nullptr;
    IUIAutomationElement *el = nullptr;
    VARIANT v = {};
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(name);
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NamePropertyId, v, &c)) && c != nullptr) {
        (void)root->FindFirst(TreeScope_Descendants, c, &el);
        c->Release();
    }
    SysFreeString(v.bstrVal);
    if (el == nullptr) return false;
    el->Release();
    return true;
}

static DWORD WINAPI own_uia_client_thread(LPVOID param)
{
    OwnClientArgs *a = static_cast<OwnClientArgs *>(param);
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root = nullptr;
    OwnEvents events(a);
    PROPERTYID ids[3] = {UIA_NamePropertyId, UIA_ValueValuePropertyId, UIA_SelectionItemIsSelectedPropertyId};
    const LONG all = OWN_NAME | OWN_VALUE | OWN_SELECTED | OWN_UNSELECTED | OWN_STRUCTURE;
    bool init_ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    a->last_hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                  reinterpret_cast<void **>(&uia));
    if (SUCCEEDED(a->last_hr) && uia != nullptr) a->last_hr = uia->ElementFromHandle(a->hwnd, &root);
    if (SUCCEEDED(a->last_hr) && root != nullptr) {
        a->rows = own_count_rows(uia, root);
        a->found_mark = own_finds(uia, root, L"mark");
        a->last_hr = uia->AddPropertyChangedEventHandlerNativeArray(
            root, TreeScope_Subtree, nullptr, static_cast<IUIAutomationPropertyChangedEventHandler *>(&events), ids, 3);
        if (SUCCEEDED(a->last_hr)) {
            a->last_hr = uia->AddStructureChangedEventHandler(
                root, TreeScope_Subtree, nullptr, static_cast<IUIAutomationStructureChangedEventHandler *>(&events));
        }
        SetEvent(a->listening);
        for (int i = 0; i < 400 && (InterlockedOr(&a->heard, 0) & all) != all; ++i) Sleep(20);
        SetEvent(a->changed);
        (void)WaitForSingleObject(a->hidden, 10000u);
        a->rows_after = own_count_rows(uia, root);
        a->found_mark_after = own_finds(uia, root, L"mark");
        a->found_inner = own_finds(uia, root, L"inner");
        a->found_kept = own_finds(uia, root, L"kept");
        (void)uia->RemoveAllEventHandlers();
    }
    if (root != nullptr) root->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->listening);
    SetEvent(a->changed);
    SetEvent(a->done_event);
    return 0;
}

static void on_box_clicked(LnvUi *, LnvUiEvent *, void *user) { *static_cast<int *>(user) += 1; }

static long child_property(IRawElementProviderFragment *f, PROPERTYID id, wchar_t *text, size_t room)
{
    IRawElementProviderSimple *s = nullptr;
    VARIANT v;
    long number = 0;
    VariantInit(&v);
    text[0] = L'\0';
    if (f != nullptr && SUCCEEDED(f->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s)))) {
        if (SUCCEEDED(s->GetPropertyValue(id, &v))) {
            if (v.vt == VT_I4) number = v.lVal;
            if (v.vt == VT_BOOL) number = v.boolVal != VARIANT_FALSE ? 1 : 0;
            if (v.vt == VT_BSTR && v.bstrVal != nullptr) (void)wcsncpy_s(text, room, v.bstrVal, _TRUNCATE);
        }
        s->Release();
    }
    (void)VariantClear(&v);
    return number;
}

/* RFC-0059 §5.2, §2.6: what is written in a button is its name, a box that can be clicked is a button, and a text can be a heading. */
static void test_a11y_names_and_headings(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 240, 160, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvNode root = lnv_ui_root(ui);
    LnvNode title = {0u}, button = {0u}, words = {0u}, box = {0u}, blank = {0u}, picture = {0u}, star = {0u};
    int clicks = 0;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Settings"));
    LNV_CHECK_OK(lnv_node_set_int(ui, title, LNV_PROP_ACCESSIBLE_HEADING, 2));
    LNV_CHECK_OK(lnv_node_append(ui, root, title));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &button) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &words) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, words, LNV_PROP_TEXT, "Save"));
    LNV_CHECK_OK(lnv_node_append(ui, button, words));
    LNV_CHECK_OK(lnv_node_append(ui, root, button));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_on(ui, box, LNV_UI_EVENT_CLICK, 0u, on_box_clicked, &clicks, nullptr));
    LNV_CHECK_OK(lnv_node_append(ui, root, box));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &blank) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, blank, LNV_PROP_TEXT, " "));
    LNV_CHECK_OK(lnv_node_append(ui, root, blank));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_IMAGE, &picture) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, picture));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_IMAGE, &star) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, star, LNV_PROP_ACCESSIBLE_NAME, "Star"));
    LNV_CHECK_OK(lnv_node_append(ui, root, star));
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 240.0f;
    fi.height = 160.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    IRawElementProviderFragmentRoot *root_p = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    IRawElementProviderFragment *f[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}, *root_f = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));
    LNV_CHECK(SUCCEEDED(root_f->Navigate(NavigateDirection_FirstChild, &f[0])));
    for (int i = 1; i < 6 && f[i - 1] != nullptr; ++i) LNV_CHECK(SUCCEEDED(f[i - 1]->Navigate(NavigateDirection_NextSibling, &f[i])));
    LNV_REQUIRE(f[5] != nullptr);

    wchar_t text[64];
    LNV_CHECK_EQ_INT(child_property(f[0], UIA_HeadingLevelPropertyId, text, 64), HeadingLevel2);
    LNV_CHECK_EQ_INT(child_property(f[1], UIA_HeadingLevelPropertyId, text, 64), HeadingLevel_None);
    (void)child_property(f[1], UIA_NamePropertyId, text, 64);
    LNV_CHECK(wcscmp(text, L"Save") == 0);
    LNV_CHECK_EQ_INT(child_property(f[2], UIA_ControlTypePropertyId, text, 64), UIA_ButtonControlTypeId);
    for (int i = 0; i < 6; ++i) {                      /* KI-2295: nobody has to stop at a text of white space, or at a picture that says nothing */
        LNV_CHECK_EQ_INT(child_property(f[i], UIA_IsControlElementPropertyId, text, 64), i != 3 && i != 4);
        LNV_CHECK_EQ_INT(child_property(f[i], UIA_IsContentElementPropertyId, text, 64), i != 3 && i != 4);
    }
    IRawElementProviderSimple *simple = nullptr;
    IUnknown *pattern = nullptr;
    IInvokeProvider *invoke = nullptr;
    LNV_REQUIRE(SUCCEEDED(f[2]->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&simple))));
    LNV_CHECK(SUCCEEDED(simple->GetPatternProvider(UIA_InvokePatternId, &pattern)));
    LNV_REQUIRE(pattern != nullptr);
    LNV_REQUIRE(SUCCEEDED(pattern->QueryInterface(IID_IInvokeProvider, reinterpret_cast<void **>(&invoke))));
    LNV_CHECK(SUCCEEDED(invoke->Invoke()));
    LNV_CHECK_EQ_INT(clicks, 1);
    invoke->Release();
    pattern->Release();
    simple->Release();
    for (IRawElementProviderFragment *one : f) one->Release();
    root_f->Release();
    root_p->Release();
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

/* The header of a table is there by its columns, says which way it is sorted, and sorts (KI-2265). */
static void test_a11y_table_header(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    (void)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO);
    HWND hwnd = create_test_hwnd(20, 20, 240, 160, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvNode table = {0u};
    LnvTableColumnDesc cols[2] = {lnv_table_column_desc_default(), lnv_table_column_desc_default()};
    cols[0].column_id = 7u;
    cols[0].title_utf8 = "Name";
    cols[0].sortable = true;
    cols[1].column_id = 8u;
    cols[1].title_utf8 = "Size";
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &table) == LNV_OK);
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, table, cols, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), table));
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 240.0f;
    fi.height = 160.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    IRawElementProviderFragmentRoot *root_p = nullptr;
    IRawElementProviderFragment *root_f = nullptr, *table_f = nullptr, *head[2] = {nullptr, nullptr};
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));
    LNV_REQUIRE(SUCCEEDED(root_f->Navigate(NavigateDirection_FirstChild, &table_f)) && table_f != nullptr);
    LNV_REQUIRE(SUCCEEDED(table_f->Navigate(NavigateDirection_FirstChild, &head[0])) && head[0] != nullptr);
    LNV_REQUIRE(SUCCEEDED(head[0]->Navigate(NavigateDirection_NextSibling, &head[1])) && head[1] != nullptr);
    wchar_t text[64];
    for (int i = 0; i < 2; ++i) {
        IRawElementProviderSimple *simple = nullptr;
        IUnknown *pattern = nullptr;
        LNV_CHECK_EQ_INT(child_property(head[i], UIA_ControlTypePropertyId, text, 64), UIA_HeaderItemControlTypeId);
        (void)child_property(head[i], UIA_NamePropertyId, text, 64);
        LNV_CHECK(wcscmp(text, i == 0 ? L"Name" : L"Size") == 0);
        (void)child_property(head[i], UIA_ItemStatusPropertyId, text, 64);
        LNV_CHECK(text[0] == L'\0');
        LNV_REQUIRE(SUCCEEDED(head[i]->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&simple))));
        LNV_CHECK(SUCCEEDED(simple->GetPatternProvider(UIA_InvokePatternId, &pattern)));
        LNV_CHECK((pattern != nullptr) == (i == 0));                    /* only the first one can be sorted by */
        if (pattern != nullptr) {
            IInvokeProvider *invoke = nullptr;
            LNV_REQUIRE(SUCCEEDED(pattern->QueryInterface(IID_IInvokeProvider, reinterpret_cast<void **>(&invoke))));
            LNV_CHECK(SUCCEEDED(invoke->Invoke()));
            invoke->Release();
            pattern->Release();
            (void)child_property(head[i], UIA_ItemStatusPropertyId, text, 64);
            LNV_CHECK(wcscmp(text, L"Sorted ascending") == 0);
        }
        simple->Release();
        head[i]->Release();
    }
    table_f->Release();
    root_f->Release();
    root_p->Release();
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
    OleUninitialize();
}

static void test_a11y_own_widget(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 480, 360, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    cb.semantics = own_semantics;
    cb.semantic_virtual_children = own_children;
    cb.semantic_info = own_info;
    d.name = "A11yOwn";
    d.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &d, &id) == LNV_OK);
    g_own.row1 = "one";
    (void)snprintf(g_own.value, sizeof(g_own.value), "1 of 9");
    g_own.rows = 2u;
    g_own.selected = 1u;

    /* Column [ own, Panel "mark" [ Column [ "inner", "kept" ] ] ] */
    LnvNode col = {0u}, own = {0u}, mark = {0u}, in = {0u}, inner = {0u}, kept = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, id, &own) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &mark) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &in) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &inner) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &kept) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, mark, LNV_PROP_ACCESSIBLE_NAME, "mark"));
    LNV_CHECK_OK(lnv_node_set_string(ui, inner, LNV_PROP_ACCESSIBLE_NAME, "inner"));
    LNV_CHECK_OK(lnv_node_set_string(ui, kept, LNV_PROP_ACCESSIBLE_NAME, "kept"));
    LNV_CHECK_OK(lnv_node_append(ui, in, inner));
    LNV_CHECK_OK(lnv_node_append(ui, in, kept));
    LNV_CHECK_OK(lnv_node_append(ui, mark, in));
    LNV_CHECK_OK(lnv_node_append(ui, col, own));
    LNV_CHECK_OK(lnv_node_append(ui, col, mark));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    int64_t t = 16000000LL;
    prI_step_frame(ui, 480.0f, 360.0f, t);
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(bridge));

    OwnClientArgs a = {};
    a.hwnd = hwnd;
    a.listening = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    a.changed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    a.hidden = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    a.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(a.listening != nullptr && a.changed != nullptr && a.hidden != nullptr && a.done_event != nullptr);
    HANDLE th = CreateThread(nullptr, 0, own_uia_client_thread, &a, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    HANDLE both[2] = {a.done_event, th};
    bool finished = false;
    int stage = 0;
    for (ULONGLONG start = GetTickCount64(); GetTickCount64() - start < 40000u;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (stage == 0 && WaitForSingleObject(a.listening, 0u) == WAIT_OBJECT_0) {
            stage = 1;
            g_own.row1 = "ONE";
            (void)snprintf(g_own.value, sizeof(g_own.value), "7 of 9");
            g_own.rows = 3u;
            g_own.selected = 2u;
            lnv_node_semantics_changed(ui, own, 0u, LNV_SEM_CHANGE_STRUCTURE | LNV_SEM_CHANGE_VALUE);
            lnv_node_semantics_changed(ui, own, 1u, LNV_SEM_CHANGE_NAME);
            lnv_node_semantic_states_changed(ui, own, 1u, LNV_SEM_STATE_SELECTED);
            lnv_node_semantic_states_changed(ui, own, 2u, LNV_SEM_STATE_SELECTED);
        }
        if (stage == 1 && WaitForSingleObject(a.changed, 0u) == WAIT_OBJECT_0) {
            stage = 2;
            LNV_CHECK_OK(lnv_node_set_enum(ui, mark, LNV_PROP_ACCESSIBLE_HIDDEN, LNV_PROP_ACCESSIBLE_HIDDEN_SELF));
            LNV_CHECK_OK(lnv_node_set_enum(ui, inner, LNV_PROP_ACCESSIBLE_HIDDEN, LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE));
            LNV_CHECK_OK(lnv_node_set_string(ui, inner, LNV_PROP_ACCESSIBLE_DESCRIPTION, "not told"));
            SetEvent(a.hidden);
        }
        t += 16000000LL;
        prI_step_frame(ui, 480.0f, 360.0f, t);
        if (WaitForMultipleObjects(2u, both, TRUE, 0u) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        (void)MsgWaitForMultipleObjects(1u, &th, FALSE, 20u, QS_ALLINPUT);
    }
    LNV_REQUIRE(finished);   /* otherwise the thread still uses `a` */
    CloseHandle(th);
    CloseHandle(a.listening);
    CloseHandle(a.changed);
    CloseHandle(a.hidden);
    CloseHandle(a.done_event);
    if (FAILED(a.last_hr)) printf("IUIAutomation: 0x%08lx\n", static_cast<unsigned long>(a.last_hr));
    LNV_CHECK(SUCCEEDED(a.last_hr));

    LNV_CHECK_EQ_INT(a.rows, 2);
    LNV_CHECK_EQ_INT(a.rows_after, 3);
    LNV_CHECK((a.heard & OWN_NAME) != 0);
    LNV_CHECK((a.heard & OWN_VALUE) != 0);
    LNV_CHECK((a.heard & OWN_SELECTED) != 0);
    LNV_CHECK((a.heard & OWN_UNSELECTED) != 0);
    LNV_CHECK((a.heard & OWN_STRUCTURE) != 0);
    LNV_CHECK((a.heard & OWN_HIDDEN) == 0);
    LNV_CHECK(a.found_mark);
    LNV_CHECK(!a.found_mark_after);
    LNV_CHECK(!a.found_inner);
    LNV_CHECK(a.found_kept);

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

/* ---- Test: KI-2112 TreeView, TableView, PropertyGrid, DockSpace, Graph UIA roles & patterns ---- */

struct Ki2112TreeModel {
    LnvTreeModel base;
    uint32_t root_count;
};

static uint32_t ki2112_tree_child_count(const LnvTreeModel *m, uint64_t parent_id)
{
    const Ki2112TreeModel *tm = reinterpret_cast<const Ki2112TreeModel *>(m);
    if (parent_id == LNV_TREE_ROOT_ID) return tm->root_count;
    if (parent_id == 1ull) return 2u;
    return 0u;
}
static uint64_t ki2112_tree_child_id(const LnvTreeModel *, uint64_t parent_id, uint32_t child_index)
{
    if (parent_id == LNV_TREE_ROOT_ID) return static_cast<uint64_t>(child_index) + 1ull;
    if (parent_id == 1ull) return 100ull + static_cast<uint64_t>(child_index) + 1ull;
    return 0ull;
}
static bool ki2112_tree_has_children(const LnvTreeModel *, uint64_t node_id) { return node_id == 1ull; }
static LnvResult ki2112_tree_sub(LnvTreeModel *, LnvTreeModelChangedFn, void *, uint64_t *tok)
{
    if (tok != nullptr) *tok = 1u;
    return LNV_OK;
}
static void ki2112_tree_unsub(LnvTreeModel *, uint64_t) {}

static const LnvTreeModelVtbl g_ki2112_tree_vtbl = {
    static_cast<uint32_t>(sizeof(LnvTreeModelVtbl)),
    ki2112_tree_child_count,
    ki2112_tree_child_id,
    ki2112_tree_has_children,
    nullptr,
    ki2112_tree_sub,
    ki2112_tree_unsub,
};

static LnvResult ki2112_tree_create_item(LnvUi *ui, uint32_t, void *, LnvNode *out)
{
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void ki2112_tree_bind_item(LnvUi *ui, LnvNode item, const LnvTreeModel *, uint64_t node_id,
                                  uint32_t, bool, bool, void *user)
{
    const char *prefix = static_cast<const char *>(user);
    char buf[48];
    if (node_id >= 100ull) (void)snprintf(buf, sizeof(buf), "Child 1.%llu", (unsigned long long)(node_id - 100ull));
    else (void)snprintf(buf, sizeof(buf), "%s %llu", prefix, (unsigned long long)node_id);
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

static LnvResult ki2112_table_create_cell(LnvUi *ui, uint32_t col_id, void *, LnvNode *out)
{
    if (col_id == 30u) {
        LnvNode box = {0u}, txt = {0u};
        LnvResult r = lnv_node_create(ui, LNV_WIDGET_ROW, &box);
        if (r != LNV_OK) return r;
        r = lnv_node_create(ui, LNV_WIDGET_TEXT, &txt);
        if (r != LNV_OK) {
            (void)lnv_node_destroy(ui, box);
            return r;
        }
        if (lnv_node_append(ui, box, txt) != LNV_OK) {
            (void)lnv_node_destroy(ui, box);
            return LNV_ERR_IO;
        }
        *out = box;
        return LNV_OK;
    }
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void ki2112_table_bind_cell(LnvUi *ui, LnvNode cell, const LnvListModel *, uint32_t row, uint32_t col_id, void *)
{
    char buf[32];
    (void)snprintf(buf, sizeof(buf), "R%uC%u", (unsigned)(row + 1u), (unsigned)col_id);
    if (col_id == 30u) {
        LnvNode ch = lnv_node_first_child(ui, cell);
        if (ch.id != 0u) (void)lnv_node_set_string(ui, ch, LNV_PROP_TEXT, buf);
        (void)lnv_node_set_string(ui, cell, LNV_PROP_ACCESSIBLE_NAME, buf);
    } else {
        (void)lnv_node_set_string(ui, cell, LNV_PROP_TEXT, buf);
    }
}

struct Ki2112PropSource {
    LnvPropertySource base;
    bool flag;
};

static uint32_t ki2112_pg_count(const LnvPropertySource *) { return 2u; }
static LnvResult ki2112_pg_entry(const LnvPropertySource *, uint32_t idx, LnvPropertyEntry *out)
{
    *out = lnv_property_entry_default();
    out->group_utf8 = "General";
    if (idx == 0u) {
        out->id = 1u;
        out->name_utf8 = "enabled";
        out->type = LNV_VALUE_BOOL;
    } else {
        out->id = 2u;
        out->name_utf8 = "label";
        out->type = LNV_VALUE_STRING;
    }
    return LNV_OK;
}
static LnvResult ki2112_pg_get(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    const Ki2112PropSource *ps = reinterpret_cast<const Ki2112PropSource *>(s);
    memset(out, 0, sizeof(*out));
    if (id == 1u) {
        out->type = LNV_VALUE_BOOL;
        out->u.b = ps->flag;
    } else {
        out->type = LNV_VALUE_STRING;
        out->u.str.ptr = "hi";
        out->u.str.len = 2u;
    }
    return LNV_OK;
}
static LnvResult ki2112_pg_set(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    Ki2112PropSource *ps = reinterpret_cast<Ki2112PropSource *>(s);
    if (id == 1u && v->type == LNV_VALUE_BOOL) ps->flag = v->u.b;
    return LNV_OK;
}

static const LnvPropertySourceVtbl g_ki2112_pg_vtbl = {
    static_cast<uint32_t>(sizeof(LnvPropertySourceVtbl)),
    ki2112_pg_count,
    ki2112_pg_entry,
    ki2112_pg_get,
    ki2112_pg_set,
};

static void ki2112_graph_semantics(const LnvWidgetSelf *, LnvSemantics *out)
{
    out->role = LNV_ROLE_GRAPH;
    out->name = "SceneGraph";
}

static IUIAutomationElement *ki2112_find_by_name(IUIAutomation *uia, IUIAutomationElement *root, const wchar_t *name)
{
    IUIAutomationCondition *c = nullptr;
    IUIAutomationElement *el = nullptr;
    VARIANT v = {};
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(name);
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NamePropertyId, v, &c)) && c != nullptr) {
        (void)root->FindFirst(TreeScope_Descendants, c, &el);
        c->Release();
    }
    SysFreeString(v.bstrVal);
    return el;
}

static bool ki2112_has_pattern(IUIAutomationElement *el, PATTERNID pid)
{
    IUnknown *p = nullptr;
    HRESULT hr = el->GetCurrentPattern(pid, &p);
    bool ok = (SUCCEEDED(hr) && p != nullptr);
    if (p != nullptr) p->Release();
    return ok;
}

struct Ki2112ClientArgs {
    HWND hwnd;
    HANDLE done_event;
    HRESULT last_hr;
    /* TreeView (scrollable, single) */
    CONTROLTYPEID tree_ct, branch_ct, leaf_ct;
    bool tree_has_sel, tree_multi, tree_has_scroll, tree_vscroll;
    int branch_level, child_level;
    bool branch_sel_ok, branch_selected, tree_get_sel_ok, branch_scroll_ok;
    bool branch_ec_ok, branch_ec_idempotent, leaf_no_ec;
    /* TreeView (non-scrollable, selectionMode=none) */
    CONTROLTYPEID tree_none_ct, plain_leaf_ct;
    bool tree_none_no_sel, tree_none_no_scroll, plain_leaf_no_sel_item, plain_leaf_no_ec;
    /* TableView (virtualized 100x2, headers, multiple) */
    CONTROLTYPEID table_ct, row_ct, cell_row_ct;
    bool table_has_grid, table_has_table, table_has_sel, table_multi, table_has_scroll, table_vscroll;
    int table_rows, table_cols, table_col_hdr_cnt, table_row_hdr_cnt;
    bool table_row_major, table_hdr_names_ok;
    bool c00_ok, c00_grid_item_ok, c00_table_item_ok, c00_scroll_item_ok;
    bool c01_ok, c01_grid_item_ok, c01_table_item_ok;
    bool virtual_c95_null, oob_rejected, row_sel_ok, row_desel_ok, row_scroll_ok;
    /* TableView (headerless, non-scrollable, selectionMode=none) */
    CONTROLTYPEID plain_table_ct;
    bool plain_table_has_grid, plain_table_no_table, plain_table_no_sel, plain_table_no_scroll;
    bool plain_row_no_sel_item, plain_cell_has_grid_item, plain_cell_no_table_item;
    /* PropertyGrid */
    CONTROLTYPEID pg_ct, pg_grp_ct, pg_prop_ct;
    bool pg_has_sel, pg_no_grid, pg_no_table, pg_no_scroll;
    bool pg_grp_ec_ok, pg_grp_sel_ok, pg_grp_scroll_ok;
    bool pg_prop_sel_ok, pg_prop_scroll_ok, pg_prop_val_ok, pg_prop_no_ec;
    /* DockSpace & Graph */
    CONTROLTYPEID dock_ct, graph_ct;
};

static DWORD WINAPI ki2112_uia_client_thread(LPVOID param)
{
    Ki2112ClientArgs *a = static_cast<Ki2112ClientArgs *>(param);
    bool init_ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IUIAutomation *uia = nullptr;
    IUIAutomationElement *root = nullptr;

    a->last_hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                                  reinterpret_cast<void **>(&uia));
    if (SUCCEEDED(a->last_hr) && uia != nullptr) a->last_hr = uia->ElementFromHandle(a->hwnd, &root);
    if (FAILED(a->last_hr) || root == nullptr) goto done;

    /* 1. Scrollable single-select TreeView */
    if (IUIAutomationElement *tv = ki2112_find_by_name(uia, root, L"MainTree")) {
        (void)tv->get_CurrentControlType(&a->tree_ct);
        a->tree_has_sel = ki2112_has_pattern(tv, UIA_SelectionPatternId);
        a->tree_has_scroll = ki2112_has_pattern(tv, UIA_ScrollPatternId);
        IUIAutomationSelectionPattern *sp = nullptr;
        if (SUCCEEDED(tv->GetCurrentPatternAs(UIA_SelectionPatternId, IID_IUIAutomationSelectionPattern,
                                              reinterpret_cast<void **>(&sp))) &&
            sp != nullptr) {
            BOOL multi = TRUE;
            (void)sp->get_CurrentCanSelectMultiple(&multi);
            a->tree_multi = (multi != FALSE);
            sp->Release();
        }
        IUIAutomationScrollPattern *scp = nullptr;
        if (SUCCEEDED(tv->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                              reinterpret_cast<void **>(&scp))) &&
            scp != nullptr) {
            BOOL vs = FALSE;
            (void)scp->get_CurrentVerticallyScrollable(&vs);
            a->tree_vscroll = (vs != FALSE);
            scp->Release();
        }
        if (IUIAutomationElement *br = ki2112_find_by_name(uia, tv, L"Node 1")) {
            (void)br->get_CurrentControlType(&a->branch_ct);
            VARIANT lv = {};
            if (SUCCEEDED(br->GetCurrentPropertyValue(UIA_LevelPropertyId, &lv)) && lv.vt == VT_I4) {
                a->branch_level = static_cast<int>(lv.lVal);
            }
            VariantClear(&lv);
            IUIAutomationSelectionItemPattern *si = nullptr;
            if (SUCCEEDED(br->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                                  reinterpret_cast<void **>(&si))) &&
                si != nullptr) {
                BOOL sel = FALSE;
                a->branch_sel_ok = SUCCEEDED(si->Select());
                if (SUCCEEDED(si->get_CurrentIsSelected(&sel))) a->branch_selected = (sel != FALSE);
                si->Release();
            }
            if (SUCCEEDED(tv->GetCurrentPatternAs(UIA_SelectionPatternId, IID_IUIAutomationSelectionPattern,
                                                  reinterpret_cast<void **>(&sp))) &&
                sp != nullptr) {
                IUIAutomationElementArray *arr = nullptr;
                int len = 0;
                if (SUCCEEDED(sp->GetCurrentSelection(&arr)) && arr != nullptr) {
                    (void)arr->get_Length(&len);
                    a->tree_get_sel_ok = (len == 1);
                    arr->Release();
                }
                sp->Release();
            }
            IUIAutomationScrollItemPattern *sci = nullptr;
            if (SUCCEEDED(br->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_IUIAutomationScrollItemPattern,
                                                  reinterpret_cast<void **>(&sci))) &&
                sci != nullptr) {
                a->branch_scroll_ok = SUCCEEDED(sci->ScrollIntoView());
                sci->Release();
            }
            IUIAutomationExpandCollapsePattern *ec = nullptr;
            if (SUCCEEDED(br->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                                  reinterpret_cast<void **>(&ec))) &&
                ec != nullptr) {
                ExpandCollapseState s0 = ExpandCollapseState_LeafNode, s1 = ExpandCollapseState_LeafNode,
                                    s2 = ExpandCollapseState_LeafNode;
                bool exp_ok = SUCCEEDED(ec->get_CurrentExpandCollapseState(&s0)) &&
                              s0 == ExpandCollapseState_Collapsed && SUCCEEDED(ec->Expand()) &&
                              SUCCEEDED(ec->get_CurrentExpandCollapseState(&s1)) &&
                              s1 == ExpandCollapseState_Expanded;
                a->branch_ec_idempotent = SUCCEEDED(ec->Expand());
                if (IUIAutomationElement *ch = ki2112_find_by_name(uia, tv, L"Child 1.1")) {
                    VARIANT clv = {};
                    if (SUCCEEDED(ch->GetCurrentPropertyValue(UIA_LevelPropertyId, &clv)) && clv.vt == VT_I4) {
                        a->child_level = static_cast<int>(clv.lVal);
                    }
                    VariantClear(&clv);
                    ch->Release();
                }
                bool col_ok = SUCCEEDED(ec->Collapse()) &&
                              SUCCEEDED(ec->get_CurrentExpandCollapseState(&s2)) &&
                              s2 == ExpandCollapseState_Collapsed;
                a->branch_ec_ok = exp_ok && col_ok;
                ec->Release();
            }
            br->Release();
        }
        if (IUIAutomationElement *lf = ki2112_find_by_name(uia, tv, L"Node 2")) {
            (void)lf->get_CurrentControlType(&a->leaf_ct);
            a->leaf_no_ec = !ki2112_has_pattern(lf, UIA_ExpandCollapsePatternId);
            lf->Release();
        }
        tv->Release();
    }

    /* 2. Non-scrollable TreeView with selectionMode=none */
    if (IUIAutomationElement *tv2 = ki2112_find_by_name(uia, root, L"PlainTree")) {
        (void)tv2->get_CurrentControlType(&a->tree_none_ct);
        a->tree_none_no_sel = !ki2112_has_pattern(tv2, UIA_SelectionPatternId);
        a->tree_none_no_scroll = !ki2112_has_pattern(tv2, UIA_ScrollPatternId);
        if (IUIAutomationElement *pl = ki2112_find_by_name(uia, tv2, L"PlainLeaf 2")) {
            (void)pl->get_CurrentControlType(&a->plain_leaf_ct);
            a->plain_leaf_no_sel_item = !ki2112_has_pattern(pl, UIA_SelectionItemPatternId);
            a->plain_leaf_no_ec = !ki2112_has_pattern(pl, UIA_ExpandCollapsePatternId);
            pl->Release();
        }
        tv2->Release();
    }

    /* 3. Virtualized 100x2 TableView with headers and multiple selection */
    if (IUIAutomationElement *tb = ki2112_find_by_name(uia, root, L"MainTable")) {
        (void)tb->get_CurrentControlType(&a->table_ct);
        a->table_has_grid = ki2112_has_pattern(tb, UIA_GridPatternId);
        a->table_has_table = ki2112_has_pattern(tb, UIA_TablePatternId);
        a->table_has_sel = ki2112_has_pattern(tb, UIA_SelectionPatternId);
        a->table_has_scroll = ki2112_has_pattern(tb, UIA_ScrollPatternId);
        IUIAutomationSelectionPattern *sp = nullptr;
        if (SUCCEEDED(tb->GetCurrentPatternAs(UIA_SelectionPatternId, IID_IUIAutomationSelectionPattern,
                                              reinterpret_cast<void **>(&sp))) &&
            sp != nullptr) {
            BOOL multi = FALSE;
            (void)sp->get_CurrentCanSelectMultiple(&multi);
            a->table_multi = (multi != FALSE);
            sp->Release();
        }
        IUIAutomationScrollPattern *scp = nullptr;
        if (SUCCEEDED(tb->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                              reinterpret_cast<void **>(&scp))) &&
            scp != nullptr) {
            BOOL vs = FALSE;
            (void)scp->get_CurrentVerticallyScrollable(&vs);
            a->table_vscroll = (vs != FALSE);
            scp->Release();
        }
        IUIAutomationTablePattern *tp = nullptr;
        if (SUCCEEDED(tb->GetCurrentPatternAs(UIA_TablePatternId, IID_IUIAutomationTablePattern,
                                              reinterpret_cast<void **>(&tp))) &&
            tp != nullptr) {
            RowOrColumnMajor maj = RowOrColumnMajor_Indeterminate;
            if (SUCCEEDED(tp->get_CurrentRowOrColumnMajor(&maj))) a->table_row_major = (maj == RowOrColumnMajor_RowMajor);
            IUIAutomationElementArray *ch = nullptr, *rh = nullptr;
            if (SUCCEEDED(tp->GetCurrentColumnHeaders(&ch)) && ch != nullptr) {
                (void)ch->get_Length(&a->table_col_hdr_cnt);
                if (a->table_col_hdr_cnt == 2) {
                    IUIAutomationElement *h0 = nullptr, *h1 = nullptr;
                    BSTR n0 = nullptr, n1 = nullptr;
                    (void)ch->GetElement(0, &h0);
                    (void)ch->GetElement(1, &h1);
                    if (h0 != nullptr && h1 != nullptr && SUCCEEDED(h0->get_CurrentName(&n0)) &&
                        SUCCEEDED(h1->get_CurrentName(&n1)) && n0 != nullptr && n1 != nullptr) {
                        a->table_hdr_names_ok = (wcscmp(n0, L"Name") == 0 && wcscmp(n1, L"Size") == 0);
                    }
                    if (n0 != nullptr) SysFreeString(n0);
                    if (n1 != nullptr) SysFreeString(n1);
                    if (h0 != nullptr) h0->Release();
                    if (h1 != nullptr) h1->Release();
                }
                ch->Release();
            }
            if (SUCCEEDED(tp->GetCurrentRowHeaders(&rh)) && rh != nullptr) {
                (void)rh->get_Length(&a->table_row_hdr_cnt);
                rh->Release();
            }
            tp->Release();
        }
        IUIAutomationGridPattern *gp = nullptr;
        if (SUCCEEDED(tb->GetCurrentPatternAs(UIA_GridPatternId, IID_IUIAutomationGridPattern,
                                              reinterpret_cast<void **>(&gp))) &&
            gp != nullptr) {
            (void)gp->get_CurrentRowCount(&a->table_rows);
            (void)gp->get_CurrentColumnCount(&a->table_cols);

            IUIAutomationElement *c00 = nullptr;
            if (SUCCEEDED(gp->GetItem(0, 0, &c00)) && c00 != nullptr) {
                BSTR nm = nullptr;
                if (SUCCEEDED(c00->get_CurrentName(&nm)) && nm != nullptr) {
                    a->c00_ok = (wcscmp(nm, L"R1C10") == 0);
                    SysFreeString(nm);
                }
                a->c00_scroll_item_ok = ki2112_has_pattern(c00, UIA_ScrollItemPatternId);
                IUIAutomationGridItemPattern *gip = nullptr;
                if (SUCCEEDED(c00->GetCurrentPatternAs(UIA_GridItemPatternId, IID_IUIAutomationGridItemPattern,
                                                       reinterpret_cast<void **>(&gip))) &&
                    gip != nullptr) {
                    int r = -1, col = -1, rs = 0, cs = 0;
                    IUIAutomationElement *cg = nullptr;
                    BSTR cgn = nullptr;
                    (void)gip->get_CurrentRow(&r);
                    (void)gip->get_CurrentColumn(&col);
                    (void)gip->get_CurrentRowSpan(&rs);
                    (void)gip->get_CurrentColumnSpan(&cs);
                    if (SUCCEEDED(gip->get_CurrentContainingGrid(&cg)) && cg != nullptr) {
                        (void)cg->get_CurrentName(&cgn);
                        cg->Release();
                    }
                    a->c00_grid_item_ok =
                        (r == 0 && col == 0 && rs == 1 && cs == 1 && cgn != nullptr && wcscmp(cgn, L"MainTable") == 0);
                    if (cgn != nullptr) SysFreeString(cgn);
                    gip->Release();
                }
                IUIAutomationTableItemPattern *tip = nullptr;
                if (SUCCEEDED(c00->GetCurrentPatternAs(UIA_TableItemPatternId, IID_IUIAutomationTableItemPattern,
                                                       reinterpret_cast<void **>(&tip))) &&
                    tip != nullptr) {
                    IUIAutomationElementArray *hdrs = nullptr;
                    int hlen = 0;
                    if (SUCCEEDED(tip->GetCurrentColumnHeaderItems(&hdrs)) && hdrs != nullptr) {
                        (void)hdrs->get_Length(&hlen);
                        if (hlen == 1) {
                            IUIAutomationElement *h0 = nullptr;
                            BSTR hn = nullptr;
                            if (SUCCEEDED(hdrs->GetElement(0, &h0)) && h0 != nullptr) {
                                if (SUCCEEDED(h0->get_CurrentName(&hn)) && hn != nullptr) {
                                    a->c00_table_item_ok = (wcscmp(hn, L"Name") == 0);
                                    SysFreeString(hn);
                                }
                                h0->Release();
                            }
                        }
                        hdrs->Release();
                    }
                    tip->Release();
                }
                c00->Release();
            }

            IUIAutomationElement *c01 = nullptr;
            if (SUCCEEDED(gp->GetItem(0, 1, &c01)) && c01 != nullptr) {
                (void)c01->get_CurrentControlType(&a->cell_row_ct);
                a->c01_ok = true;
                IUIAutomationGridItemPattern *gip = nullptr;
                if (SUCCEEDED(c01->GetCurrentPatternAs(UIA_GridItemPatternId, IID_IUIAutomationGridItemPattern,
                                                       reinterpret_cast<void **>(&gip))) &&
                    gip != nullptr) {
                    int r = -1, col = -1;
                    (void)gip->get_CurrentRow(&r);
                    (void)gip->get_CurrentColumn(&col);
                    a->c01_grid_item_ok = (r == 0 && col == 1);
                    gip->Release();
                }
                IUIAutomationTableItemPattern *tip = nullptr;
                if (SUCCEEDED(c01->GetCurrentPatternAs(UIA_TableItemPatternId, IID_IUIAutomationTableItemPattern,
                                                       reinterpret_cast<void **>(&tip))) &&
                    tip != nullptr) {
                    IUIAutomationElementArray *hdrs = nullptr;
                    int hlen = 0;
                    if (SUCCEEDED(tip->GetCurrentColumnHeaderItems(&hdrs)) && hdrs != nullptr) {
                        (void)hdrs->get_Length(&hlen);
                        if (hlen == 1) {
                            IUIAutomationElement *h0 = nullptr;
                            BSTR hn = nullptr;
                            if (SUCCEEDED(hdrs->GetElement(0, &h0)) && h0 != nullptr) {
                                if (SUCCEEDED(h0->get_CurrentName(&hn)) && hn != nullptr) {
                                    a->c01_table_item_ok = (wcscmp(hn, L"Size") == 0);
                                    SysFreeString(hn);
                                }
                                h0->Release();
                            }
                        }
                        hdrs->Release();
                    }
                    tip->Release();
                }
                c01->Release();
            }

            /* Virtualized row 95 is not realized: GetItem must return S_OK with NULL without realizing it. */
            IUIAutomationElement *c95 = nullptr;
            HRESULT hr95 = gp->GetItem(95, 0, &c95);
            a->virtual_c95_null = (SUCCEEDED(hr95) && c95 == nullptr);
            if (c95 != nullptr) c95->Release();

            /* Out-of-bounds indices must fail with E_INVALIDARG. */
            IUIAutomationElement *oob = nullptr;
            HRESULT h1 = gp->GetItem(100, 0, &oob);
            HRESULT h2 = gp->GetItem(-1, 0, &oob);
            HRESULT h3 = gp->GetItem(0, 2, &oob);
            a->oob_rejected = (FAILED(h1) && FAILED(h2) && FAILED(h3));
            if (oob != nullptr) oob->Release();
            gp->Release();
        }
        /* Virtual row 0: DataItem + SelectionItem (Select + RemoveFromSelection) + ScrollItem */
        if (IUIAutomationElement *rw0 = ki2112_find_by_name(uia, tb, L"R1C10, R1C30")) {
            (void)rw0->get_CurrentControlType(&a->row_ct);
            IUIAutomationSelectionItemPattern *si = nullptr;
            if (SUCCEEDED(rw0->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                                   reinterpret_cast<void **>(&si))) &&
                si != nullptr) {
                BOOL sel1 = FALSE, sel2 = TRUE;
                a->row_sel_ok = SUCCEEDED(si->Select()) && SUCCEEDED(si->get_CurrentIsSelected(&sel1)) && (sel1 != FALSE);
                a->row_desel_ok = SUCCEEDED(si->RemoveFromSelection()) &&
                                  SUCCEEDED(si->get_CurrentIsSelected(&sel2)) && (sel2 == FALSE);
                si->Release();
            }
            IUIAutomationScrollItemPattern *sci = nullptr;
            if (SUCCEEDED(rw0->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_IUIAutomationScrollItemPattern,
                                                   reinterpret_cast<void **>(&sci))) &&
                sci != nullptr) {
                a->row_scroll_ok = SUCCEEDED(sci->ScrollIntoView());
                sci->Release();
            }
            rw0->Release();
        }
        tb->Release();
    }

    /* 4. Headerless non-scrollable TableView with selectionMode=none */
    if (IUIAutomationElement *tb2 = ki2112_find_by_name(uia, root, L"PlainTable")) {
        (void)tb2->get_CurrentControlType(&a->plain_table_ct);
        a->plain_table_has_grid = ki2112_has_pattern(tb2, UIA_GridPatternId);
        a->plain_table_no_table = !ki2112_has_pattern(tb2, UIA_TablePatternId);
        a->plain_table_no_sel = !ki2112_has_pattern(tb2, UIA_SelectionPatternId);
        a->plain_table_no_scroll = !ki2112_has_pattern(tb2, UIA_ScrollPatternId);
        IUIAutomationGridPattern *gp = nullptr;
        if (SUCCEEDED(tb2->GetCurrentPatternAs(UIA_GridPatternId, IID_IUIAutomationGridPattern,
                                               reinterpret_cast<void **>(&gp))) &&
            gp != nullptr) {
            IUIAutomationElement *c0 = nullptr;
            if (SUCCEEDED(gp->GetItem(0, 0, &c0)) && c0 != nullptr) {
                a->plain_cell_has_grid_item = ki2112_has_pattern(c0, UIA_GridItemPatternId);
                a->plain_cell_no_table_item = !ki2112_has_pattern(c0, UIA_TableItemPatternId);
                c0->Release();
            }
            gp->Release();
        }
        IUIAutomationCondition *c_di = nullptr;
        VARIANT v = {};
        v.vt = VT_I4;
        v.lVal = UIA_DataItemControlTypeId;
        if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &c_di)) && c_di != nullptr) {
            IUIAutomationElement *r0 = nullptr;
            if (SUCCEEDED(tb2->FindFirst(TreeScope_Children, c_di, &r0)) && r0 != nullptr) {
                a->plain_row_no_sel_item = !ki2112_has_pattern(r0, UIA_SelectionItemPatternId);
                r0->Release();
            }
            c_di->Release();
        }
        tb2->Release();
    }

    /* 5. PropertyGrid */
    if (IUIAutomationElement *pg = ki2112_find_by_name(uia, root, L"MainPropGrid")) {
        (void)pg->get_CurrentControlType(&a->pg_ct);
        a->pg_has_sel = ki2112_has_pattern(pg, UIA_SelectionPatternId);
        a->pg_no_grid = !ki2112_has_pattern(pg, UIA_GridPatternId);
        a->pg_no_table = !ki2112_has_pattern(pg, UIA_TablePatternId);
        a->pg_no_scroll = !ki2112_has_pattern(pg, UIA_ScrollPatternId);
        if (IUIAutomationElement *grp = ki2112_find_by_name(uia, pg, L"General")) {
            (void)grp->get_CurrentControlType(&a->pg_grp_ct);
            a->pg_grp_sel_ok = ki2112_has_pattern(grp, UIA_SelectionItemPatternId);
            a->pg_grp_scroll_ok = ki2112_has_pattern(grp, UIA_ScrollItemPatternId);
            IUIAutomationExpandCollapsePattern *ec = nullptr;
            if (SUCCEEDED(grp->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_IUIAutomationExpandCollapsePattern,
                                                   reinterpret_cast<void **>(&ec))) &&
                ec != nullptr) {
                ExpandCollapseState s0 = ExpandCollapseState_LeafNode, s1 = ExpandCollapseState_LeafNode,
                                    s2 = ExpandCollapseState_LeafNode;
                a->pg_grp_ec_ok = SUCCEEDED(ec->get_CurrentExpandCollapseState(&s0)) &&
                                  s0 == ExpandCollapseState_Expanded && SUCCEEDED(ec->Collapse()) &&
                                  SUCCEEDED(ec->get_CurrentExpandCollapseState(&s1)) &&
                                  s1 == ExpandCollapseState_Collapsed && SUCCEEDED(ec->Expand()) &&
                                  SUCCEEDED(ec->get_CurrentExpandCollapseState(&s2)) &&
                                  s2 == ExpandCollapseState_Expanded;
                ec->Release();
            }
            grp->Release();
        }
        if (IUIAutomationElement *pr = ki2112_find_by_name(uia, pg, L"enabled")) {
            (void)pr->get_CurrentControlType(&a->pg_prop_ct);
            a->pg_prop_scroll_ok = ki2112_has_pattern(pr, UIA_ScrollItemPatternId);
            a->pg_prop_no_ec = !ki2112_has_pattern(pr, UIA_ExpandCollapsePatternId);
            IUIAutomationSelectionItemPattern *si = nullptr;
            if (SUCCEEDED(pr->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
                                                  reinterpret_cast<void **>(&si))) &&
                si != nullptr) {
                BOOL sel = FALSE;
                a->pg_prop_sel_ok = SUCCEEDED(si->Select()) && SUCCEEDED(si->get_CurrentIsSelected(&sel)) && (sel != FALSE);
                si->Release();
            }
            IUIAutomationValuePattern *vp = nullptr;
            if (SUCCEEDED(pr->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                                  reinterpret_cast<void **>(&vp))) &&
                vp != nullptr) {
                BSTR val = nullptr;
                BOOL ro = FALSE;
                if (SUCCEEDED(vp->get_CurrentValue(&val)) && val != nullptr &&
                    SUCCEEDED(vp->get_CurrentIsReadOnly(&ro))) {
                    a->pg_prop_val_ok = (wcscmp(val, L"false") == 0 && ro != FALSE);
                }
                if (val != nullptr) SysFreeString(val);
                vp->Release();
            }
            pr->Release();
        }
        pg->Release();
    }

    /* 6. DockSpace & Graph roles */
    if (IUIAutomationElement *dk = ki2112_find_by_name(uia, root, L"Workspace")) {
        (void)dk->get_CurrentControlType(&a->dock_ct);
        dk->Release();
    }
    if (IUIAutomationElement *gr = ki2112_find_by_name(uia, root, L"SceneGraph")) {
        (void)gr->get_CurrentControlType(&a->graph_ct);
        gr->Release();
    }

done:
    if (root != nullptr) root->Release();
    if (uia != nullptr) uia->Release();
    if (init_ok) CoUninitialize();
    SetEvent(a->done_event);
    return 0u;
}

static void test_a11y_tree_table_property_grid(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO) == LNV_OK);

    LnvWidgetCallbacks gcb = lnv_widget_callbacks_init();
    gcb.semantics = ki2112_graph_semantics;
    LnvWidgetClassDesc gd = lnv_widget_class_desc_default();
    gd.name = "Ki2112Graph";
    gd.callbacks = &gcb;
    LnvWidgetClassId graph_cls = 0u;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &gd, &graph_cls) == LNV_OK);

    HWND hwnd = create_test_hwnd(20, 20, 640, 560, false);
    LNV_REQUIRE(hwnd != nullptr);

    LnvNode col = {0u}, tv = {0u}, tv2 = {0u}, tb = {0u}, tb2 = {0u}, pg = {0u}, dock = {0u}, graph = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);

    /* TreeView 1: scrollable, single-select */
    Ki2112TreeModel tm1 = {{&g_ki2112_tree_vtbl}, 30u};
    LnvTreeViewDelegate td1 = lnv_tree_view_delegate_default();
    td1.create_item = ki2112_tree_create_item;
    td1.bind_item = ki2112_tree_bind_item;
    td1.user = const_cast<char *>("Node");
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tv, LNV_PROP_ACCESSIBLE_NAME, "MainTree"));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_dp(280.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tv, &td1));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, &tm1.base));

    /* TreeView 2: non-scrollable, selectionMode=none */
    Ki2112TreeModel tm2 = {{&g_ki2112_tree_vtbl}, 1u};
    LnvTreeViewDelegate td2 = lnv_tree_view_delegate_default();
    td2.create_item = ki2112_tree_create_item;
    td2.bind_item = ki2112_tree_bind_item;
    td2.user = const_cast<char *>("PlainLeaf");
    /* Use leaf-only model for tm2 by making root_count=2 and picking node 2, or use plain vtbl */
    tm2.root_count = 2u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tv2, LNV_PROP_ACCESSIBLE_NAME, "PlainTree"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv2, LNV_PROP_SELECTION_MODE, 0u));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv2, LNV_PROP_WIDTH, lnv_length_dp(280.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv2, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tv2, &td2));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv2, &tm2.base));

    /* TableView 1: virtualized 100 rows, 3 cols (col 1 hidden), headers, multiselect */
    DemoListModel lm1 = {{&g_demo_list_vtbl}, 100u};
    LnvTableCellDelegate tcd = lnv_table_cell_delegate_default();
    tcd.create_cell = ki2112_table_create_cell;
    tcd.bind_cell = ki2112_table_bind_cell;
    LnvTableColumnDesc cols1[3] = {lnv_table_column_desc_default(), lnv_table_column_desc_default(),
                                   lnv_table_column_desc_default()};
    cols1[0].column_id = 10u;
    cols1[0].title_utf8 = "Name";
    cols1[0].width_dip = 120.0f;
    cols1[0].sortable = true;
    cols1[1].column_id = 20u;
    cols1[1].title_utf8 = "Hidden";
    cols1[1].hidden = true;
    cols1[2].column_id = 30u;
    cols1[2].title_utf8 = "Size";
    cols1[2].width_dip = 120.0f;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tb, LNV_PROP_ACCESSIBLE_NAME, "MainTable"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb, LNV_PROP_SELECTION_MODE, 2u));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, tb, cols1, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, tb, &tcd));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tb, &lm1.base));

    /* TableView 2: headerless, non-scrollable, selectionMode=none, 2 rows, 1 col */
    DemoListModel lm2 = {{&g_demo_list_vtbl}, 2u};
    LnvTableColumnDesc cols2[1] = {lnv_table_column_desc_default()};
    cols2[0].column_id = 10u;
    cols2[0].title_utf8 = "Col";
    cols2[0].width_dip = 120.0f;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TABLE_VIEW, &tb2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, tb2, LNV_PROP_ACCESSIBLE_NAME, "PlainTable"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, tb2, LNV_PROP_SHOW_HEADER, false));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tb2, LNV_PROP_SELECTION_MODE, 0u));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb2, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tb2, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
    LNV_CHECK_OK(lnv_table_view_set_columns(ui, tb2, cols2, 1u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(ui, tb2, &tcd));
    LNV_CHECK_OK(lnv_table_view_set_model(ui, tb2, &lm2.base));

    /* PropertyGrid: fits in viewport */
    Ki2112PropSource ps = {{&g_ki2112_pg_vtbl}, false};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PROPERTY_GRID, &pg) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, pg, LNV_PROP_ACCESSIBLE_NAME, "MainPropGrid"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, pg, LNV_PROP_SHOW_DESCRIPTIONS, false));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_WIDTH, lnv_length_dp(260.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pg, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_property_grid_set_source(ui, pg, &ps.base));

    /* DockSpace & Graph */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, dock, LNV_PROP_ACCESSIBLE_NAME, "Workspace"));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, dock, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_REQUIRE(lnv_node_create(ui, graph_cls, &graph) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, graph, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, graph, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));

    LNV_CHECK_OK(lnv_node_append(ui, col, tv));
    LNV_CHECK_OK(lnv_node_append(ui, col, tv2));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb2));
    LNV_CHECK_OK(lnv_node_append(ui, col, pg));
    LNV_CHECK_OK(lnv_node_append(ui, col, dock));
    LNV_CHECK_OK(lnv_node_append(ui, col, graph));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));

    int64_t t = 16000000LL;
    prI_step_frame(ui, 640.0f, 800.0f, t);
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(bridge));

    Ki2112ClientArgs a = {};
    a.hwnd = hwnd;
    a.done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    LNV_REQUIRE(a.done_event != nullptr);
    HANDLE th = CreateThread(nullptr, 0, ki2112_uia_client_thread, &a, 0, nullptr);
    LNV_REQUIRE(th != nullptr);
    HANDLE both[2] = {a.done_event, th};
    bool finished = false;
    for (ULONGLONG start = GetTickCount64(); GetTickCount64() - start < 30000u;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        t += 16000000LL;
        prI_step_frame(ui, 640.0f, 800.0f, t);
        if (WaitForMultipleObjects(2u, both, TRUE, 0u) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        (void)MsgWaitForMultipleObjects(1u, &th, FALSE, 20u, QS_ALLINPUT);
    }
    LNV_REQUIRE(finished);
    CloseHandle(th);
    CloseHandle(a.done_event);
    LNV_CHECK(SUCCEEDED(a.last_hr));

    /* TreeView 1 */
    LNV_CHECK_EQ_INT(static_cast<int>(a.tree_ct), UIA_TreeControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.branch_ct), UIA_TreeItemControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.leaf_ct), UIA_TreeItemControlTypeId);
    LNV_CHECK(a.tree_has_sel);
    LNV_CHECK(!a.tree_multi);
    LNV_CHECK(a.tree_has_scroll);
    LNV_CHECK(a.tree_vscroll);
    LNV_CHECK_EQ_INT(a.branch_level, 1);
    LNV_CHECK_EQ_INT(a.child_level, 2);
    LNV_CHECK(a.branch_sel_ok);
    LNV_CHECK(a.branch_selected);
    LNV_CHECK(a.tree_get_sel_ok);
    LNV_CHECK(a.branch_scroll_ok);
    LNV_CHECK(a.branch_ec_ok);
    LNV_CHECK(a.branch_ec_idempotent);
    LNV_CHECK(a.leaf_no_ec);

    /* TreeView 2 (selectionMode=none, non-scrollable) */
    LNV_CHECK_EQ_INT(static_cast<int>(a.tree_none_ct), UIA_TreeControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.plain_leaf_ct), UIA_TreeItemControlTypeId);
    LNV_CHECK(a.tree_none_no_sel);
    LNV_CHECK(a.tree_none_no_scroll);
    LNV_CHECK(a.plain_leaf_no_sel_item);
    LNV_CHECK(a.plain_leaf_no_ec);

    /* TableView 1 (virtualized 100x2, headers, multiselect) */
    LNV_CHECK_EQ_INT(static_cast<int>(a.table_ct), UIA_DataGridControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.row_ct), UIA_DataItemControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.cell_row_ct), UIA_DataItemControlTypeId);
    LNV_CHECK(a.table_has_grid);
    LNV_CHECK(a.table_has_table);
    LNV_CHECK(a.table_has_sel);
    LNV_CHECK(a.table_multi);
    LNV_CHECK(a.table_has_scroll);
    LNV_CHECK(a.table_vscroll);
    LNV_CHECK_EQ_INT(a.table_rows, 100);
    LNV_CHECK_EQ_INT(a.table_cols, 2);
    LNV_CHECK_EQ_INT(a.table_col_hdr_cnt, 2);
    LNV_CHECK_EQ_INT(a.table_row_hdr_cnt, 0);
    LNV_CHECK(a.table_row_major);
    LNV_CHECK(a.table_hdr_names_ok);
    LNV_CHECK(a.c00_ok);
    LNV_CHECK(a.c00_grid_item_ok);
    LNV_CHECK(a.c00_table_item_ok);
    LNV_CHECK(a.c00_scroll_item_ok);
    LNV_CHECK(a.c01_ok);
    LNV_CHECK(a.c01_grid_item_ok);
    LNV_CHECK(a.c01_table_item_ok);
    LNV_CHECK(a.virtual_c95_null);
    LNV_CHECK(a.oob_rejected);
    LNV_CHECK(a.row_sel_ok);
    LNV_CHECK(a.row_desel_ok);
    LNV_CHECK(a.row_scroll_ok);
    /* Verify GetItem(95, 0) did not materialize 100 rows in the TableView child pool. */
    LNV_CHECK(lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), nullptr, 0u) < 40u);

    /* TableView 2 (headerless, non-scrollable, selectionMode=none) */
    LNV_CHECK_EQ_INT(static_cast<int>(a.plain_table_ct), UIA_DataGridControlTypeId);
    LNV_CHECK(a.plain_table_has_grid);
    LNV_CHECK(a.plain_table_no_table);
    LNV_CHECK(a.plain_table_no_sel);
    LNV_CHECK(a.plain_table_no_scroll);
    LNV_CHECK(a.plain_row_no_sel_item);
    LNV_CHECK(a.plain_cell_has_grid_item);
    LNV_CHECK(a.plain_cell_no_table_item);

    /* PropertyGrid */
    LNV_CHECK_EQ_INT(static_cast<int>(a.pg_ct), UIA_DataGridControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.pg_grp_ct), UIA_TreeItemControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.pg_prop_ct), UIA_DataItemControlTypeId);
    LNV_CHECK(a.pg_has_sel);
    LNV_CHECK(a.pg_no_grid);
    LNV_CHECK(a.pg_no_table);
    LNV_CHECK(a.pg_no_scroll);
    LNV_CHECK(a.pg_grp_ec_ok);
    LNV_CHECK(a.pg_grp_sel_ok);
    LNV_CHECK(a.pg_grp_scroll_ok);
    LNV_CHECK(a.pg_prop_sel_ok);
    LNV_CHECK(a.pg_prop_scroll_ok);
    LNV_CHECK(a.pg_prop_val_ok);
    LNV_CHECK(a.pg_prop_no_ec);

    /* DockSpace & Graph */
    LNV_CHECK_EQ_INT(static_cast<int>(a.dock_ct), UIA_PaneControlTypeId);
    LNV_CHECK_EQ_INT(static_cast<int>(a.graph_ct), UIA_ImageControlTypeId);

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    lnv_a11y_win32_destroy(bridge);
    (void)lnv_tree_view_set_model(ui, tv, nullptr);
    (void)lnv_tree_view_set_model(ui, tv2, nullptr);
    (void)lnv_table_view_set_model(ui, tb, nullptr);
    (void)lnv_table_view_set_model(ui, tb2, nullptr);
    (void)lnv_property_grid_set_source(ui, pg, nullptr);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

/* KI-351: unchecked checkable ToolBar button, overflow MenuItem, MenuItem, and custom button expose UIA_TogglePatternId. */
static void ki351_win_toggle_cmd(LnvUi *ui, LnvCommand cmd, void *user)
{
    bool *state = static_cast<bool *>(user);
    if (state != nullptr) {
        *state = !(*state);
        (void)lnv_ui_command_set_checked(ui, cmd, *state);
    }
}

static LnvResult ki351_win_custom_sem(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self);
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_BUTTON;
    io_info->base.name = "Custom Pin";
    io_info->flags |= LNV_SEM_FLAG_CHECKABLE;
    return LNV_OK;
}

static void ki351_check_toggle_provider(IRawElementProviderFragment *frag, bool expect_toggle,
                                        ToggleState expect_state, bool do_toggle, ToggleState expect_after)
{
    LNV_REQUIRE(frag != nullptr);
    IRawElementProviderSimple *s = nullptr;
    LNV_REQUIRE(SUCCEEDED(frag->QueryInterface(IID_IRawElementProviderSimple, reinterpret_cast<void **>(&s))));
    IUnknown *unk = nullptr;
    LNV_CHECK(SUCCEEDED(s->GetPatternProvider(UIA_TogglePatternId, &unk)));
    if (!expect_toggle) {
        LNV_CHECK(unk == nullptr);
    } else {
        LNV_CHECK(unk != nullptr);
        if (unk != nullptr) {
            IToggleProvider *tog = nullptr;
            LNV_CHECK(SUCCEEDED(unk->QueryInterface(IID_IToggleProvider, reinterpret_cast<void **>(&tog))));
            if (tog != nullptr) {
                ToggleState ts = ToggleState_Indeterminate;
                LNV_CHECK(SUCCEEDED(tog->get_ToggleState(&ts)));
                LNV_CHECK_EQ_INT(static_cast<int>(ts), static_cast<int>(expect_state));
                if (do_toggle) {
                    LNV_CHECK(SUCCEEDED(tog->Toggle()));
                    ts = ToggleState_Indeterminate;
                    LNV_CHECK(SUCCEEDED(tog->get_ToggleState(&ts)));
                    LNV_CHECK_EQ_INT(static_cast<int>(ts), static_cast<int>(expect_after));
                }
                tog->Release();
            }
            unk->Release();
        }
    }
    s->Release();
}

static void test_a11y_checkable_toggle_pattern(void)
{
    HRESULT co_hr = OleInitialize(nullptr);
    LNV_REQUIRE(co_hr == S_OK || co_hr == S_FALSE);
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    HWND hwnd = create_test_hwnd(20, 20, 480, 240, false);
    LNV_REQUIRE(hwnd != nullptr);

    bool wrap_on = false, over_on = false;
    LnvCommand c_save = {0u}, c_wrap = {0u}, c_over = {0u};
    LnvCommandDesc cd = lnv_command_desc_default();
    cd.name = "ki351.win.save";
    cd.label = "Save";
    cd.execute = ki351_win_toggle_cmd;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_save));

    cd = lnv_command_desc_default();
    cd.name = "ki351.win.wrap";
    cd.label = "Word Wrap";
    cd.checkable = true;
    cd.checked = false;
    cd.execute = ki351_win_toggle_cmd;
    cd.user = &wrap_on;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_wrap));

    cd = lnv_command_desc_default();
    cd.name = "ki351.win.over";
    cd.label = "Overflow Opt";
    cd.checkable = true;
    cd.checked = false;
    cd.execute = ki351_win_toggle_cmd;
    cd.user = &over_on;
    LNV_CHECK_OK(lnv_ui_command_create(ui, &cd, &c_over));

    LnvNode root = lnv_ui_root(ui);
    LnvNode col = {0u}, tb = {0u}, custom_btn = {0u}, menu = {0u}, mi_plain = {0u}, mi_chk = {0u};
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TOOL_BAR, &tb) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tb, LNV_PROP_WIDTH, lnv_length_dp(190.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, col, tb));

    LnvToolBarItemDesc tbi[3];
    tbi[0] = lnv_tool_bar_item_desc_default();
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[0].command_name = "ki351.win.save";
    tbi[1] = lnv_tool_bar_item_desc_default();
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[1].command_name = "ki351.win.wrap";
    tbi[2] = lnv_tool_bar_item_desc_default();
    tbi[2].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[2].command_name = "ki351.win.over";
    LNV_CHECK_OK(lnv_tool_bar_set_items(ui, tb, tbi, 3u));

    {
        static LnvWidgetCallbacks cb_tbl;
        LnvWidgetClassDesc wcd;
        LnvWidgetClassId cid = 0u;
        memset(&cb_tbl, 0, sizeof(cb_tbl));
        cb_tbl.size = (uint32_t)sizeof(cb_tbl);
        cb_tbl.semantic_info = ki351_win_custom_sem;
        memset(&wcd, 0, sizeof(wcd));
        wcd.size = (uint32_t)sizeof(wcd);
        wcd.name = "Ki351WinToggleBtn";
        wcd.semantic_role = LNV_ROLE_BUTTON;
        wcd.callbacks = &cb_tbl;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &wcd, &cid) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, cid, &custom_btn) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, col, custom_btn));
    }
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    prI_step_frame(ui, 480.0f, 240.0f, 16000000LL);

    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_CHECK_OK(lnv_a11y_win32_create(ui, hwnd, &bridge));
    IRawElementProviderFragmentRoot *root_p = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_p)));
    IRawElementProviderFragment *root_f = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_p->QueryInterface(IID_IRawElementProviderFragment, reinterpret_cast<void **>(&root_f))));

    IRawElementProviderFragment *tb_f = wb_find_child_by_type(root_f, UIA_ToolBarControlTypeId);
    LNV_REQUIRE(tb_f != nullptr);

    IRawElementProviderFragment *b_save = prI_find_child_by_name(tb_f, L"Save");
    ki351_check_toggle_provider(b_save, false, ToggleState_Off, false, ToggleState_Off);
    b_save->Release();

    IRawElementProviderFragment *b_wrap = prI_find_child_by_name(tb_f, L"Word Wrap");
    ki351_check_toggle_provider(b_wrap, true, ToggleState_Off, true, ToggleState_On);
    LNV_CHECK(wrap_on);
    b_wrap->Release();

    IRawElementProviderFragment *b_custom = prI_find_child_by_name(root_f, L"Custom Pin");
    ki351_check_toggle_provider(b_custom, true, ToggleState_Off, false, ToggleState_Off);
    b_custom->Release();

    /* Open ToolBar overflow menu and verify overflowed checkable MenuItem exposes TogglePattern Off. */
    {
        LnvSemanticId kids[8];
        uint32_t nk = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(tb), kids, 8u);
        bool opened = false;
        for (uint32_t i = 0u; i < nk; ++i) {
            if (kids[i].sub_id == LNV_TOOLBAR_MAX_ITEMS + 1u) {
                LNV_CHECK_OK(lnv_ui_semantic_action_ex(ui, kids[i], LNV_SEM_ACTION_CLICK, nullptr));
                opened = true;
            }
        }
        LNV_CHECK(opened);
    }
    prI_step_frame(ui, 480.0f, 240.0f, 32000000LL);
    IRawElementProviderFragment *omenu_f = wb_find_child_by_type(root_f, UIA_MenuControlTypeId);
    LNV_REQUIRE(omenu_f != nullptr);
    IRawElementProviderFragment *b_over = prI_find_child_by_name(omenu_f, L"Overflow Opt");
    ki351_check_toggle_provider(b_over, true, ToggleState_Off, false, ToggleState_Off);
    b_over->Release();
    omenu_f->Release();

    /* Standalone Menu with plain and unchecked checkable MenuItem. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU, &menu) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi_plain) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, mi_plain, LNV_PROP_TEXT, "Plain Item"));
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi_plain));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_MENU_ITEM, &mi_chk) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, mi_chk, LNV_PROP_TEXT, "Show Grid"));
    LNV_CHECK_OK(lnv_node_set_bool(ui, mi_chk, LNV_PROP_CHECKABLE, true));
    LNV_CHECK_OK(lnv_node_append(ui, menu, mi_chk));
    LNV_CHECK_OK(lnv_menu_open(ui, menu, tb, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
    prI_step_frame(ui, 480.0f, 240.0f, 48000000LL);

    IRawElementProviderFragment *menu_f = nullptr;
    {
        /* Find the menu containing Show Grid. */
        IRawElementProviderFragment *cur = nullptr;
        if (SUCCEEDED(root_f->Navigate(NavigateDirection_FirstChild, &cur))) {
            while (cur != nullptr) {
                IRawElementProviderFragment *hit = prI_find_child_by_name(cur, L"Show Grid");
                if (hit != nullptr) {
                    hit->Release();
                    menu_f = cur;
                    break;
                }
                IRawElementProviderFragment *nxt = nullptr;
                if (FAILED(cur->Navigate(NavigateDirection_NextSibling, &nxt))) nxt = nullptr;
                cur->Release();
                cur = nxt;
            }
        }
    }
    LNV_REQUIRE(menu_f != nullptr);
    IRawElementProviderFragment *f_plain = prI_find_child_by_name(menu_f, L"Plain Item");
    ki351_check_toggle_provider(f_plain, false, ToggleState_Off, false, ToggleState_Off);
    f_plain->Release();
    IRawElementProviderFragment *f_chk = prI_find_child_by_name(menu_f, L"Show Grid");
    ki351_check_toggle_provider(f_chk, true, ToggleState_Off, true, ToggleState_On);
    f_chk->Release();
    menu_f->Release();

    tb_f->Release();
    root_f->Release();
    root_p->Release();
    lnv_menu_close(ui, menu);
    lnv_node_destroy(ui, menu);
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

/* ---- H2 + UI7: dying provider eviction (COM identity) & shrinking semantic_children_ex ---------- */

struct ReleaseIdentityProbe {
    LnvA11yWin32Bridge *bridge;
    IRawElementProviderFragment *parent_frag;
    IRawElementProviderFragment *held_p2;
    uint32_t hits;
    bool revived;
    bool same_identity;
    uint32_t live_during_hook;
};

static void release_identity_hook(void *user, IRawElementProviderFragment *dying)
{
    ReleaseIdentityProbe *p = static_cast<ReleaseIdentityProbe *>(user);
    IRawElementProviderFragment *p2 = nullptr;
    IRawElementProviderFragment *p3 = nullptr;
    lnv_a11y_win32_set_release_hook_for_test_(p->bridge, nullptr, nullptr);
    p->hits++;
    if (SUCCEEDED(p->parent_frag->Navigate(NavigateDirection_FirstChild, &p2)) && p2 != nullptr) {
        if (p2 == dying) {
            p->revived = true;
            return;
        }
        if (SUCCEEDED(p->parent_frag->Navigate(NavigateDirection_FirstChild, &p3)) && p3 != nullptr) {
            if (p3 == dying) {
                p->revived = true;
            } else {
                p->same_identity = (p2 == p3);
                p->live_during_hook = lnv_a11y_win32_live_provider_count_for_test_(p->bridge);
                p3->Release();
            }
        }
        /* Keep p2 alive past dying's ~A11yNodeProvider() so unlink_provider(dying) runs with p2 live. */
        p->held_p2 = p2;
    }
}

struct ShrinkingListState {
    uint32_t reported_count;
    uint32_t fill_count;
};

static ShrinkingListState *g_shrinking_list_state = nullptr;

static uint32_t shrinking_list_vchildren(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const ShrinkingListState *st = g_shrinking_list_state;
    LNV_UNUSED(self);
    if (st == nullptr) return 0u;
    if (out_sub_ids == nullptr || max == 0u) return st->reported_count;
    uint32_t n = st->fill_count < max ? st->fill_count : max;
    for (uint32_t i = 0u; i < n; ++i) out_sub_ids[i] = 7u + i;
    return n;
}

static LnvResult shrinking_list_sem_info(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self);
    if (sub_id == 0u) {
        io_info->base.role = LNV_ROLE_LIST;
        io_info->base.name = "Shrinking List";
        return LNV_OK;
    }
    if (sub_id == 7u) {
        io_info->base.role = LNV_ROLE_LIST_ITEM;
        io_info->base.name = "Only Surviving Child";
        io_info->base.states |= LNV_SEM_STATE_SELECTED;
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static void test_a11y_release_identity_and_shrinking_children(void)
{
    ensure_uia_outer_sta();
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LNV_REQUIRE(create_headless_ui(&ctx, &dev, &r2d, &ui) == LNV_OK);

    /* Part 1 (H2): Re-acquiring a provider twice while its predecessor has ref_count == 0
     * must evict the dying slot so COM identity holds and subsequent disconnect hits the live replacement. */
    LnvNode btn = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME, "Identity Button"));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), btn));

    /* Part 2 (UI7): Custom list whose virtual child count shrinks between count and fill queries. */
    static LnvWidgetCallbacks cb_tbl;
    LnvWidgetClassDesc wcd;
    LnvWidgetClassId cid = 0u;
    memset(&cb_tbl, 0, sizeof(cb_tbl));
    cb_tbl.size = static_cast<uint32_t>(sizeof(cb_tbl));
    cb_tbl.semantic_virtual_children = shrinking_list_vchildren;
    cb_tbl.semantic_info = shrinking_list_sem_info;
    memset(&wcd, 0, sizeof(wcd));
    wcd.size = static_cast<uint32_t>(sizeof(wcd));
    wcd.name = "AuditShrinkingList";
    wcd.semantic_role = LNV_ROLE_LIST;
    ShrinkingListState sstate = {2u, 0u};
    g_shrinking_list_state = &sstate;
    wcd.callbacks = &cb_tbl;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &wcd, &cid) == LNV_OK);
    LnvNode slist = {0u};
    LNV_REQUIRE(lnv_node_create(ui, cid, &slist) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), slist));

    HWND hwnd = create_test_hwnd(20, 20, 240, 160, false);
    LNV_REQUIRE(hwnd != nullptr);
    LnvA11yWin32Bridge *bridge = nullptr;
    LNV_REQUIRE(lnv_a11y_win32_create(ui, hwnd, &bridge) == LNV_OK);

    IRawElementProviderFragmentRoot *root_prov = nullptr;
    IRawElementProviderFragment *root_frag = nullptr;
    IRawElementProviderFragment *btn_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(lnv_a11y_win32_get_root_provider_for_test_(bridge, &root_prov)));
    LNV_REQUIRE(SUCCEEDED(root_prov->QueryInterface(IID_IRawElementProviderFragment,
                                                    reinterpret_cast<void **>(&root_frag))));
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &btn_frag)) && btn_frag != nullptr);
    LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 2u);

    ReleaseIdentityProbe probe = {bridge, root_frag, nullptr, 0u, false, false, 0u};
    lnv_a11y_win32_set_release_hook_for_test_(bridge, release_identity_hook, &probe);
    btn_frag->Release();
    lnv_a11y_win32_set_release_hook_for_test_(bridge, nullptr, nullptr);
    LNV_CHECK_EQ_INT(static_cast<int>(probe.hits), 1);
    LNV_CHECK(!probe.revived);
    LNV_CHECK(probe.same_identity);
    LNV_CHECK_EQ_U64(probe.live_during_hook, 3u);
    LNV_REQUIRE(probe.held_p2 != nullptr);
    LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 2u);

    /* A subsequent lookup after dying finished must still return the same held_p2. */
    IRawElementProviderFragment *btn_again = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &btn_again)) && btn_again != nullptr);
    LNV_CHECK(btn_again == probe.held_p2);
    btn_again->Release();

    /* Destroying btn must disconnect held_p2 cleanly once semantic deltas flush. */
    lnv_node_destroy(ui, btn);
    prI_step_frame(ui, 240.0f, 160.0f, 16000000LL);
    IRawElementProviderSimple *p2_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(probe.held_p2->QueryInterface(IID_IRawElementProviderSimple,
                                                        reinterpret_cast<void **>(&p2_simple))));
    ProviderOptions opts = ProviderOptions_ClientSideProvider;
    LNV_CHECK(p2_simple->get_ProviderOptions(&opts) == kHrNotAvailable);
    p2_simple->Release();
    probe.held_p2->Release();
    LNV_CHECK_EQ_U64(lnv_a11y_win32_live_provider_count_for_test_(bridge), 1u);

    /* Part 2 (UI7): Now slist is the only child of root. Test count=2, fill=0. */
    IRawElementProviderFragment *list_frag = nullptr;
    LNV_REQUIRE(SUCCEEDED(root_frag->Navigate(NavigateDirection_FirstChild, &list_frag)) && list_frag != nullptr);
    IRawElementProviderFragment *child = reinterpret_cast<IRawElementProviderFragment *>(static_cast<uintptr_t>(1u));
    LNV_CHECK(SUCCEEDED(list_frag->Navigate(NavigateDirection_FirstChild, &child)));
    LNV_CHECK(child == nullptr);
    child = reinterpret_cast<IRawElementProviderFragment *>(static_cast<uintptr_t>(1u));
    LNV_CHECK(SUCCEEDED(list_frag->Navigate(NavigateDirection_LastChild, &child)));
    LNV_CHECK(child == nullptr);

    ISelectionProvider *sel_prov = nullptr;
    LNV_REQUIRE(SUCCEEDED(list_frag->QueryInterface(IID_ISelectionProvider,
                                                    reinterpret_cast<void **>(&sel_prov))));
    SAFEARRAY *sa = nullptr;
    LNV_CHECK(SUCCEEDED(sel_prov->GetSelection(&sa)));
    LNV_REQUIRE(sa != nullptr);
    LONG ub = -1;
    LNV_CHECK(SUCCEEDED(SafeArrayGetUBound(sa, 1, &ub)));
    LNV_CHECK_EQ_INT(static_cast<int>(ub), -1);
    SafeArrayDestroy(sa);

    /* Now test count=2, fill=1 (sub_id=7, selected): LastChild must return sub_id=7, not uninitialized buf[1]. */
    sstate.reported_count = 2u;
    sstate.fill_count = 1u;
    child = nullptr;
    LNV_CHECK(SUCCEEDED(list_frag->Navigate(NavigateDirection_LastChild, &child)));
    LNV_REQUIRE(child != nullptr);
    IRawElementProviderSimple *child_simple = nullptr;
    LNV_REQUIRE(SUCCEEDED(child->QueryInterface(IID_IRawElementProviderSimple,
                                                reinterpret_cast<void **>(&child_simple))));
    VARIANT name_v;
    VariantInit(&name_v);
    LNV_CHECK(SUCCEEDED(child_simple->GetPropertyValue(UIA_NamePropertyId, &name_v)));
    LNV_CHECK(name_v.vt == VT_BSTR && name_v.bstrVal != nullptr &&
              wcscmp(name_v.bstrVal, L"Only Surviving Child") == 0);
    VariantClear(&name_v);
    child_simple->Release();
    child->Release();

    sa = nullptr;
    LNV_CHECK(SUCCEEDED(sel_prov->GetSelection(&sa)));
    LNV_REQUIRE(sa != nullptr);
    ub = -1;
    LNV_CHECK(SUCCEEDED(SafeArrayGetUBound(sa, 1, &ub)));
    LNV_CHECK_EQ_INT(static_cast<int>(ub), 0);
    SafeArrayDestroy(sa);

    sel_prov->Release();
    list_frag->Release();
    root_frag->Release();
    root_prov->Release();
    g_shrinking_list_state = nullptr;
    lnv_a11y_win32_destroy(bridge);
    destroy_headless_ui(ctx, dev, r2d, ui);
    DestroyWindow(hwnd);
}

} /* anonymous namespace */

extern "C" {

LNV_TEST_SUITE(a11y_win32) = {
    {"a11y.win32.inproc_provider_and_dpi", test_a11y_inproc_provider_and_dpi},
    {"a11y.win32.com_apartment_and_lifecycle", test_a11y_com_apartment_and_lifecycle},
    {"a11y.win32.uia_client_probe", test_a11y_uia_client_probe},
    {"a11y.win32.text_units_and_password", test_a11y_text_units_and_password},
    {"a11y.win32.dpi_150_virtual_and_dynamic_destroy", test_a11y_dpi_150_virtual_and_dynamic_destroy},
    {"a11y.win32.gallery_client_automation", test_a11y_gallery_client_automation},
    {"a11y.win32.provider_release_lookup", test_a11y_provider_release_lookup},
    {"a11y.win32.text_range_foreign_arguments", test_a11y_text_range_foreign_arguments},
    {"a11y.win32.text_range_extreme_counts", test_a11y_text_range_extreme_counts},
    {"a11y.win32.create_wrong_thread", test_a11y_create_wrong_thread},
    {"a11y.win32.password_live_region_suppressed", test_a11y_password_live_region_suppressed},
    {"a11y.win32.prI_fixes", test_a11y_prI_fixes},
    {"a11y.win32.prI_2000_children_traverse_and_destroy", test_a11y_prI_2000_children_traverse_and_destroy},
    {"a11y.win32.workbench_toolbar_statusbar", test_a11y_workbench_toolbar_statusbar},
    {"a11y.win32.date_controls", test_a11y_date_controls},
    {"a11y.win32.color_and_font_controls", test_a11y_color_and_font_controls},
    {"a11y.win32.own_widget", test_a11y_own_widget},
    {"a11y.win32.names_and_headings", test_a11y_names_and_headings},
    {"a11y.win32.table_header", test_a11y_table_header},
    {"a11y.win32.tree_table_property_grid", test_a11y_tree_table_property_grid},
    {"a11y.win32.checkable_toggle_pattern", test_a11y_checkable_toggle_pattern},
    {"a11y.win32.release_identity_and_shrinking_children", test_a11y_release_identity_and_shrinking_children},
};
LNV_TEST_SUITE_COUNT(a11y_win32);

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(a11y_win32),
};

} /* extern "C" */

int main(int argc, char **argv)
{
    /* The input methods that are installed are DLLs of others, which Windows loads into this process as soon as a field has the keys.
     * One of them writes to memory that it has freed: a hardware breakpoint caught it changing a node of ours, in one run of four (KI-2268). */
    (void)ImmDisableIME((DWORD)-1);
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}

#endif /* _WIN32 */
