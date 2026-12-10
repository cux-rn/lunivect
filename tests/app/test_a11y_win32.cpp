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
 *        runners permit full IUIAutomation client traversal.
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

static void test_a11y_uia_client_probe(void)
{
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

} /* anonymous namespace */

extern "C" {

LNV_TEST_SUITE(a11y_win32) = {
    {"a11y.win32.inproc_provider_and_dpi", test_a11y_inproc_provider_and_dpi},
    {"a11y.win32.com_apartment_and_lifecycle", test_a11y_com_apartment_and_lifecycle},
    {"a11y.win32.uia_client_probe", test_a11y_uia_client_probe},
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
