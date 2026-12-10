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
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_win32_internal.h"
extern "C" {
#include "lnv_test.h"
}
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"

namespace {

static LnvResult create_headless_ui(LnvContext **out_ctx, LnvGpuDevice **out_dev,
                                    LnvRender2D **out_r2d, LnvUi **out_ui)
{
    LnvContext *ctx = nullptr;
    LnvGpuDevice *dev = nullptr;
    LnvRender2D *r2d = nullptr;
    LnvUi *ui = nullptr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();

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
    if (r != LNV_OK) {
        printf("[UIA-CI-PROBE] SKIP: lnv_app_create failed (%s)\n", lnv_result_name(r));
        lnv_context_destroy(ctx);
        return;
    }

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

    /* Pump STA Win32 messages so UIA Core UseComThreading can marshal calls onto this thread! */
    DWORD start_ms = GetTickCount();
    while (WaitForSingleObject(probe.done_event, 10u) == WAIT_TIMEOUT) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        (void)lnv_app_poll(app, &quit);
        if (GetTickCount() - start_ms > 10000u) {
            (void)snprintf(probe.diag, sizeof(probe.diag), "timed out waiting for IUIAutomation probe thread");
            break;
        }
    }
    WaitForSingleObject(th, 5000u);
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
    nullptr,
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

    LnvNode root = lnv_ui_root(ui);
    LnvNode tf = {0u};
    LnvNode pw = {0u};
    LnvNode pw2 = {0u};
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

        /* Unsupported FindAttribute / deferred GetBoundingRectangles / RangeFromPoint return E_NOTIMPL. */
        ITextRangeProvider *fa_unsup = nullptr;
        LNV_CHECK(doc_rng->FindAttribute(UIA_FontNameAttributeId, want_false, FALSE, &fa_unsup) == E_NOTIMPL);
        SAFEARRAY *rects = nullptr;
        LNV_CHECK(doc_rng->GetBoundingRectangles(&rects) == E_NOTIMPL);
        UiaPoint pt = {10.0, 10.0};
        ITextRangeProvider *rfp = nullptr;
        LNV_CHECK(tp->RangeFromPoint(pt, &rfp) == E_NOTIMPL);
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
                        a->ok_textfield_text = true;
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

    /* 9. Password TextField: IsPassword == TRUE and masked value */
    if (IUIAutomationElement *el = find_by_ct_and_name(uia, root, UIA_EditControlTypeId, L"Password Field")) {
        BOOL is_pw = FALSE;
        IUIAutomationValuePattern *vp = nullptr;
        if (SUCCEEDED(el->get_CurrentIsPassword(&is_pw)) && is_pw == TRUE &&
            SUCCEEDED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern,
                                              reinterpret_cast<void **>(&vp))) &&
            vp != nullptr) {
            BSTR got = nullptr;
            if (SUCCEEDED(vp->get_CurrentValue(&got)) && got != nullptr && wcscmp(got, L"") == 0 &&
                wcsstr(got, L"pass") == nullptr) {
                a->ok_password = true;
            }
            if (got != nullptr) SysFreeString(got);
            vp->Release();
        }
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
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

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

    DWORD start_ms = GetTickCount();
    while (WaitForSingleObject(ga.done_event, 10u) == WAIT_TIMEOUT) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        (void)lnv_app_poll(app, &quit);
        if (GetTickCount() - start_ms > 20000u) {
            (void)snprintf(ga.diag, sizeof(ga.diag), "timed out waiting for Gallery IUIAutomation thread");
            break;
        }
    }
    WaitForSingleObject(th, 5000u);
    CloseHandle(th);
    CloseHandle(ga.done_event);

    printf("[UIA-GALLERY] btn=%d chk=%d sw=%d radio=%d sld=%d prg=%d tf=%d txt=%d pw=%d scroll=%d list=%d split=%d tab=%d menu=%d dlg=%d live=%d img=%d hit=%d diag='%s'\n",
           ga.ok_button ? 1 : 0, ga.ok_checkbox ? 1 : 0, ga.ok_switch ? 1 : 0, ga.ok_radio ? 1 : 0,
           ga.ok_slider ? 1 : 0, ga.ok_progress ? 1 : 0, ga.ok_textfield_val ? 1 : 0, ga.ok_textfield_text ? 1 : 0,
           ga.ok_password ? 1 : 0, ga.ok_scrollview ? 1 : 0, ga.ok_listview ? 1 : 0, ga.ok_splitview ? 1 : 0,
           ga.ok_tabview ? 1 : 0, ga.ok_menuitem ? 1 : 0, ga.ok_dialog ? 1 : 0, ga.ok_live_text ? 1 : 0,
           ga.ok_image_canvas ? 1 : 0, ga.ok_dpi_hit ? 1 : 0, ga.diag);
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

    lnv_list_view_set_model(ui, lv, nullptr);
    lnv_node_destroy(ui, sub_menu);
    lnv_node_destroy(ui, dlg);
    lnv_window_destroy(win);
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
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
};
LNV_TEST_SUITE_COUNT(a11y_win32);

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(a11y_win32),
};

} /* extern "C" */

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}

#endif /* _WIN32 */
