/*
 * Lunivect App - Windows UI Automation (UIA) COM Provider bridge (T4-A11Y-01 PR 1, RFC-0017 §4).
 * SPDX-License-Identifier: MIT
 *
 * Strictly obeys RFC-0017 §4.2 invariants:
 *   1. Dynamic LoadLibraryW("UIAutomationCore.dll") + GetProcAddress (zero static uiautomationcore.lib import).
 *   2. UI thread must be COM STA; RPC_E_CHANGED_MODE disables bridge cleanly without calling CoUninitialize.
 *   3. Providers NEVER cache raw LnvUi* or LnvUiNode_*; they hold refcounted A11yBridgeCore + LnvNode handle.
 *   4. ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading; NO SendMessageTimeoutW marshaling.
 *      Every COM method verifies GetCurrentThreadId() == core->owner_thread_id && !core->detached && core->ui != NULL,
 *      returning UIA_E_ELEMENTNOTAVAILABLE on any cross-thread direct call or after disconnect.
 *   5. Bridge converts LnvUi window DIP coordinates <-> UIA screen physical pixel coordinates via ClientToScreen + DPI.
 *   6. Teardown disconnects ONLY this window's intrusive live provider list via UiaDisconnectProvider
 *      (NEVER UiaDisconnectAllProviders).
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
#include <new>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_win32_internal.h"

namespace {

/* ---- Dynamic UIAutomationCore.dll loader -------------------------------------------------------- */

typedef LRESULT(WINAPI *FnUiaReturnRawElementProvider)(HWND, WPARAM, LPARAM, IRawElementProviderSimple *);
typedef HRESULT(WINAPI *FnUiaHostProviderFromHwnd)(HWND, IRawElementProviderSimple **);
typedef HRESULT(WINAPI *FnUiaDisconnectProvider)(IRawElementProviderSimple *);
typedef BOOL(WINAPI *FnUiaClientsAreListening)(void);
typedef HRESULT(WINAPI *FnUiaRaiseAutomationEvent)(IRawElementProviderSimple *, EVENTID);
typedef HRESULT(WINAPI *FnUiaRaiseAutomationPropertyChangedEvent)(IRawElementProviderSimple *, PROPERTYID, VARIANT,
                                                                  VARIANT);
typedef HRESULT(WINAPI *FnUiaRaiseStructureChangedEvent)(IRawElementProviderSimple *, StructureChangeType, int *, int);

struct UiaApi {
    HMODULE                                 dll;
    FnUiaReturnRawElementProvider           ReturnRawElementProvider;
    FnUiaHostProviderFromHwnd               HostProviderFromHwnd;
    FnUiaDisconnectProvider                 DisconnectProvider;
    FnUiaClientsAreListening                ClientsAreListening;
    FnUiaRaiseAutomationEvent               RaiseAutomationEvent;
    FnUiaRaiseAutomationPropertyChangedEvent RaiseAutomationPropertyChangedEvent;
    FnUiaRaiseStructureChangedEvent         RaiseStructureChangedEvent;
    bool                                    available;
};

static INIT_ONCE g_uia_once = INIT_ONCE_STATIC_INIT;
static UiaApi    g_uia = {};

static BOOL CALLBACK uia_init_once_cb(PINIT_ONCE, PVOID, PVOID *)
{
    HMODULE mod = LoadLibraryW(L"UIAutomationCore.dll");
    if (mod == nullptr) return TRUE;
    g_uia.dll = mod;
    g_uia.ReturnRawElementProvider =
        reinterpret_cast<FnUiaReturnRawElementProvider>(GetProcAddress(mod, "UiaReturnRawElementProvider"));
    g_uia.HostProviderFromHwnd =
        reinterpret_cast<FnUiaHostProviderFromHwnd>(GetProcAddress(mod, "UiaHostProviderFromHwnd"));
    g_uia.DisconnectProvider =
        reinterpret_cast<FnUiaDisconnectProvider>(GetProcAddress(mod, "UiaDisconnectProvider"));
    g_uia.ClientsAreListening =
        reinterpret_cast<FnUiaClientsAreListening>(GetProcAddress(mod, "UiaClientsAreListening"));
    g_uia.RaiseAutomationEvent =
        reinterpret_cast<FnUiaRaiseAutomationEvent>(GetProcAddress(mod, "UiaRaiseAutomationEvent"));
    g_uia.RaiseAutomationPropertyChangedEvent = reinterpret_cast<FnUiaRaiseAutomationPropertyChangedEvent>(
        GetProcAddress(mod, "UiaRaiseAutomationPropertyChangedEvent"));
    g_uia.RaiseStructureChangedEvent =
        reinterpret_cast<FnUiaRaiseStructureChangedEvent>(GetProcAddress(mod, "UiaRaiseStructureChangedEvent"));
    g_uia.available = (g_uia.ReturnRawElementProvider != nullptr && g_uia.HostProviderFromHwnd != nullptr &&
                       g_uia.DisconnectProvider != nullptr);
    return TRUE;
}

static bool uia_ensure_loaded()
{
    InitOnceExecuteOnce(&g_uia_once, uia_init_once_cb, nullptr, nullptr);
    return g_uia.available;
}

/* ---- UTF-8 -> BSTR helper ----------------------------------------------------------------------- */

static BSTR utf8_to_bstr(const char *utf8)
{
    if (utf8 == nullptr || utf8[0] == '\0') {
        return SysAllocStringLen(L"", 0u);
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (wlen <= 0) return SysAllocStringLen(L"", 0u);
    BSTR b = SysAllocStringLen(nullptr, static_cast<UINT>(wlen - 1));
    if (b == nullptr) return nullptr;
    (void)MultiByteToWideChar(CP_UTF8, 0, utf8, -1, b, wlen);
    return b;
}

/* ---- Role -> UIA ControlTypeId (RFC-0017 §4.3) -------------------------------------------------- */

static long role_to_uia_control_type(LnvSemanticRole role)
{
    switch (role) {
    case LNV_ROLE_WINDOW:      return UIA_WindowControlTypeId;
    case LNV_ROLE_DIALOG:      return UIA_WindowControlTypeId;
    case LNV_ROLE_GROUP:       return UIA_GroupControlTypeId;
    case LNV_ROLE_GENERIC:     return UIA_GroupControlTypeId;
    case LNV_ROLE_TEXT:        return UIA_TextControlTypeId;
    case LNV_ROLE_IMAGE:       return UIA_ImageControlTypeId;
    case LNV_ROLE_CANVAS:      return UIA_ImageControlTypeId;
    case LNV_ROLE_BUTTON:      return UIA_ButtonControlTypeId;
    case LNV_ROLE_LINK:        return UIA_HyperlinkControlTypeId;
    case LNV_ROLE_CHECKBOX:    return UIA_CheckBoxControlTypeId;
    case LNV_ROLE_SWITCH:      return UIA_CheckBoxControlTypeId;
    case LNV_ROLE_RADIO:       return UIA_RadioButtonControlTypeId;
    case LNV_ROLE_SLIDER:      return UIA_SliderControlTypeId;
    case LNV_ROLE_PROGRESS:    return UIA_ProgressBarControlTypeId;
    case LNV_ROLE_TEXT_FIELD:  return UIA_EditControlTypeId;
    case LNV_ROLE_SCROLL_VIEW: return UIA_PaneControlTypeId;
    case LNV_ROLE_LIST:        return UIA_ListControlTypeId;
    case LNV_ROLE_LIST_ITEM:   return UIA_ListItemControlTypeId;
    case LNV_ROLE_SPLITTER:    return UIA_ThumbControlTypeId;
    case LNV_ROLE_MENU:        return UIA_MenuControlTypeId;
    case LNV_ROLE_MENU_ITEM:   return UIA_MenuItemControlTypeId;
    case LNV_ROLE_SEPARATOR:   return UIA_SeparatorControlTypeId;
    case LNV_ROLE_TAB_LIST:    return UIA_TabControlTypeId;
    case LNV_ROLE_TAB:         return UIA_TabItemControlTypeId;
    case LNV_ROLE_TAB_PANEL:   return UIA_PaneControlTypeId;
    case LNV_ROLE_TOOLTIP:     return UIA_ToolTipControlTypeId;
    default:                   return UIA_CustomControlTypeId;
    }
}

/* ---- Forward declarations & shared bridge control block ----------------------------------------- */

class A11yNodeProvider;

struct A11yBridgeCore {
    LONG              ref_count;
    SRWLOCK           lock;
    LnvUi            *ui;
    HWND              hwnd;
    DWORD             owner_thread_id;
    float             scale_override;
    bool              detached;
    A11yNodeProvider *live_head;
    A11yNodeProvider *live_tail;
    uint32_t          live_count;

    void add_ref() { InterlockedIncrement(&ref_count); }
    void release()
    {
        if (InterlockedDecrement(&ref_count) == 0) {
            delete this;
        }
    }

    float current_scale() const
    {
        if (scale_override > 0.0f) return scale_override;
        if (hwnd != nullptr) {
            UINT dpi = GetDpiForWindow(hwnd);
            if (dpi > 0u) return static_cast<float>(dpi) / 96.0f;
        }
        return 1.0f;
    }

    void link_provider(A11yNodeProvider *p);
    void unlink_provider(A11yNodeProvider *p);
    A11yNodeProvider *find_or_create_node(LnvNode node, bool is_root);
};

/* ---- COM UIA Provider (handles both Root FragmentRoot and child Fragment nodes) ----------------- */

class A11yNodeProvider final : public IRawElementProviderSimple,
                               public IRawElementProviderFragment,
                               public IRawElementProviderFragmentRoot,
                               public IInvokeProvider,
                               public IToggleProvider,
                               public IValueProvider,
                               public IRangeValueProvider {
public:
    A11yBridgeCore   *core_;
    LnvNode           node_;
    bool              is_root_;
    bool              disconnected_;
    bool              linked_;
    LONG              ref_count_;
    A11yNodeProvider *prev_;
    A11yNodeProvider *next_;

    A11yNodeProvider(A11yBridgeCore *core, LnvNode node, bool is_root)
        : core_(core),
          node_(node),
          is_root_(is_root),
          disconnected_(false),
          linked_(false),
          ref_count_(1),
          prev_(nullptr),
          next_(nullptr)
    {
        core_->add_ref();
        core_->link_provider(this);
    }

    ~A11yNodeProvider()
    {
        core_->unlink_provider(this);
        core_->release();
    }

    bool usable_on_this_thread(LnvUi **out_ui) const
    {
        if (disconnected_ || core_ == nullptr) return false;
        if (GetCurrentThreadId() != core_->owner_thread_id) return false;
        AcquireSRWLockShared(&core_->lock);
        bool ok = (!core_->detached && core_->ui != nullptr);
        LnvUi *ui = core_->ui;
        ReleaseSRWLockShared(&core_->lock);
        if (!ok) return false;
        if (out_ui != nullptr) *out_ui = ui;
        return true;
    }

    LnvNode effective_node(LnvUi *ui) const { return is_root_ ? lnv_ui_root(ui) : node_; }

    /* ---- IUnknown ----------------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IRawElementProviderSimple)) {
            *ppv = static_cast<IRawElementProviderSimple *>(this);
        } else if (IsEqualIID(riid, IID_IRawElementProviderFragment)) {
            *ppv = static_cast<IRawElementProviderFragment *>(this);
        } else if (is_root_ && IsEqualIID(riid, IID_IRawElementProviderFragmentRoot)) {
            *ppv = static_cast<IRawElementProviderFragmentRoot *>(this);
        } else if (IsEqualIID(riid, IID_IInvokeProvider)) {
            *ppv = static_cast<IInvokeProvider *>(this);
        } else if (IsEqualIID(riid, IID_IToggleProvider)) {
            *ppv = static_cast<IToggleProvider *>(this);
        } else if (IsEqualIID(riid, IID_IValueProvider)) {
            *ppv = static_cast<IValueProvider *>(this);
        } else if (IsEqualIID(riid, IID_IRangeValueProvider)) {
            *ppv = static_cast<IRangeValueProvider *>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_count_)); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        LONG n = InterlockedDecrement(&ref_count_);
        if (n == 0) {
            delete this;
            return 0u;
        }
        return static_cast<ULONG>(n);
    }

    /* ---- IRawElementProviderSimple ------------------------------------------------------------ */
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pid, IUnknown **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return S_OK;
        LnvSemantics sem = {};
        if (lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;

        if (pid == UIA_InvokePatternId && (sem.actions & LNV_SEM_ACTION_CLICK) != 0u &&
            sem.role != LNV_ROLE_CHECKBOX && sem.role != LNV_ROLE_SWITCH) {
            *ret = static_cast<IInvokeProvider *>(this);
            AddRef();
        } else if (pid == UIA_TogglePatternId &&
                   (sem.role == LNV_ROLE_CHECKBOX || sem.role == LNV_ROLE_SWITCH)) {
            *ret = static_cast<IToggleProvider *>(this);
            AddRef();
        } else if (pid == UIA_ValuePatternId &&
                   (sem.role == LNV_ROLE_TEXT_FIELD || sem.role == LNV_ROLE_SLIDER)) {
            *ret = static_cast<IValueProvider *>(this);
            AddRef();
        } else if (pid == UIA_RangeValuePatternId &&
                   (sem.role == LNV_ROLE_SLIDER || sem.role == LNV_ROLE_PROGRESS || sem.role == LNV_ROLE_SPLITTER)) {
            *ret = static_cast<IRangeValueProvider *>(this);
            AddRef();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID pid, VARIANT *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        VariantInit(ret);
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        bool have_sem = (target.id != 0u && lnv_ui_semantics(ui, target, &sem) == LNV_OK);
        if (!have_sem && !is_root_) return UIA_E_ELEMENTNOTAVAILABLE;

        switch (pid) {
        case UIA_ControlTypePropertyId:
            ret->vt = VT_I4;
            ret->lVal = is_root_ ? UIA_WindowControlTypeId : role_to_uia_control_type(sem.role);
            break;
        case UIA_NamePropertyId: {
            const char *name = (have_sem && sem.name != nullptr) ? sem.name : "";
            if (is_root_ && name[0] == '\0' && core_->hwnd != nullptr) {
                wchar_t wbuf[256];
                int n = GetWindowTextW(core_->hwnd, wbuf, 256);
                if (n > 0) {
                    ret->vt = VT_BSTR;
                    ret->bstrVal = SysAllocStringLen(wbuf, static_cast<UINT>(n));
                    break;
                }
            }
            ret->vt = VT_BSTR;
            ret->bstrVal = utf8_to_bstr(name);
            break;
        }
        case UIA_HelpTextPropertyId:
            if (have_sem && sem.description != nullptr && sem.description[0] != '\0') {
                ret->vt = VT_BSTR;
                ret->bstrVal = utf8_to_bstr(sem.description);
            }
            break;
        case UIA_IsEnabledPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (!have_sem || (sem.states & LNV_SEM_STATE_DISABLED) == 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsKeyboardFocusablePropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && (sem.states & LNV_SEM_STATE_FOCUSABLE) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_HasKeyboardFocusPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && (sem.states & LNV_SEM_STATE_FOCUSED) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsOffscreenPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && (sem.states & LNV_SEM_STATE_HIDDEN) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsContentElementPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (is_root_ || (have_sem && sem.role != LNV_ROLE_SEPARATOR)) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsControlElementPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = VARIANT_TRUE;
            break;
        case UIA_FrameworkIdPropertyId:
            ret->vt = VT_BSTR;
            ret->bstrVal = SysAllocString(L"Lunivect");
            break;
        default:
            break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        if (is_root_ && core_->hwnd != nullptr && g_uia.HostProviderFromHwnd != nullptr) {
            return g_uia.HostProviderFromHwnd(core_->hwnd, ret);
        }
        return S_OK;
    }

    /* ---- Semantic tree navigation helpers ----------------------------------------------------- */
    static bool find_parent_and_index(const LnvUi *ui, LnvNode cur, LnvNode target,
                                      LnvNode *out_parent, uint32_t *out_idx, uint32_t *out_count)
    {
        uint32_t n = lnv_ui_semantic_children(ui, cur, nullptr, 0u);
        if (n == 0u) return false;
        LnvNode stack_buf[64];
        LnvNode *buf = stack_buf;
        if (n > 64u) {
            buf = static_cast<LnvNode *>(malloc(static_cast<size_t>(n) * sizeof(LnvNode)));
            if (buf == nullptr) return false;
        }
        (void)lnv_ui_semantic_children(ui, cur, buf, n);
        for (uint32_t i = 0u; i < n; ++i) {
            if (buf[i].id == target.id) {
                *out_parent = cur;
                *out_idx = i;
                *out_count = n;
                if (buf != stack_buf) free(buf);
                return true;
            }
            if (find_parent_and_index(ui, buf[i], target, out_parent, out_idx, out_count)) {
                if (buf != stack_buf) free(buf);
                return true;
            }
        }
        if (buf != stack_buf) free(buf);
        return false;
    }

    /* ---- IRawElementProviderFragment ---------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection dir, IRawElementProviderFragment **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode root = lnv_ui_root(ui);
        if (root.id == 0u) return S_OK;
        LnvNode self_node = is_root_ ? root : node_;

        if (dir == NavigateDirection_Parent) {
            if (is_root_) return S_OK;
            LnvNode parent = {0u};
            uint32_t idx = 0u, cnt = 0u;
            if (!find_parent_and_index(ui, root, self_node, &parent, &idx, &cnt)) return S_OK;
            bool p_is_root = (parent.id == root.id);
            A11yNodeProvider *prov = core_->find_or_create_node(parent, p_is_root);
            if (prov == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(prov);
            return S_OK;
        }

        if (dir == NavigateDirection_FirstChild || dir == NavigateDirection_LastChild) {
            uint32_t n = lnv_ui_semantic_children(ui, self_node, nullptr, 0u);
            if (n == 0u) return S_OK;
            LnvNode stack_buf[64];
            LnvNode *buf = stack_buf;
            if (n > 64u) {
                buf = static_cast<LnvNode *>(malloc(static_cast<size_t>(n) * sizeof(LnvNode)));
                if (buf == nullptr) return E_OUTOFMEMORY;
            }
            (void)lnv_ui_semantic_children(ui, self_node, buf, n);
            LnvNode child = (dir == NavigateDirection_FirstChild) ? buf[0] : buf[n - 1u];
            if (buf != stack_buf) free(buf);
            A11yNodeProvider *prov = core_->find_or_create_node(child, false);
            if (prov == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(prov);
            return S_OK;
        }

        if (dir == NavigateDirection_NextSibling || dir == NavigateDirection_PreviousSibling) {
            if (is_root_) return S_OK;
            LnvNode parent = {0u};
            uint32_t idx = 0u, cnt = 0u;
            if (!find_parent_and_index(ui, root, self_node, &parent, &idx, &cnt)) return S_OK;
            if (dir == NavigateDirection_NextSibling && idx + 1u >= cnt) return S_OK;
            if (dir == NavigateDirection_PreviousSibling && idx == 0u) return S_OK;
            uint32_t want = (dir == NavigateDirection_NextSibling) ? (idx + 1u) : (idx - 1u);
            LnvNode stack_buf[64];
            LnvNode *buf = stack_buf;
            if (cnt > 64u) {
                buf = static_cast<LnvNode *>(malloc(static_cast<size_t>(cnt) * sizeof(LnvNode)));
                if (buf == nullptr) return E_OUTOFMEMORY;
            }
            (void)lnv_ui_semantic_children(ui, parent, buf, cnt);
            LnvNode sib = buf[want];
            if (buf != stack_buf) free(buf);
            A11yNodeProvider *prov = core_->find_or_create_node(sib, false);
            if (prov == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(prov);
            return S_OK;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        if (is_root_) {
            /* Root fragment delegates RuntimeId to host HWND provider per UIA spec. */
            return S_OK;
        }
        SAFEARRAY *sa = SafeArrayCreateVector(VT_I4, 0, 4);
        if (sa == nullptr) return E_OUTOFMEMORY;
        int rtid[4];
        rtid[0] = UiaAppendRuntimeId;
        rtid[1] = static_cast<int>(node_.id & 0xFFFFFFFFu);
        rtid[2] = static_cast<int>(node_.id >> 32);
        rtid[3] = 0; /* sub_id == 0 in PR 1 */
        for (LONG i = 0; i < 4; ++i) {
            HRESULT hr = SafeArrayPutElement(sa, &i, &rtid[i]);
            if (FAILED(hr)) {
                SafeArrayDestroy(sa);
                return hr;
            }
        }
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        memset(ret, 0, sizeof(*ret));
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT origin = {0, 0};
        if (core_->hwnd != nullptr) {
            ClientToScreen(core_->hwnd, &origin);
        }
        float scale = core_->current_scale();
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return S_OK;
        LnvRect b = lnv_node_bounds(ui, target);
        if (is_root_ && (b.w <= 0.0f || b.h <= 0.0f) && core_->hwnd != nullptr) {
            RECT rc = {};
            if (GetClientRect(core_->hwnd, &rc)) {
                ret->left = static_cast<double>(origin.x);
                ret->top = static_cast<double>(origin.y);
                ret->width = static_cast<double>(rc.right - rc.left);
                ret->height = static_cast<double>(rc.bottom - rc.top);
                return S_OK;
            }
        }
        ret->left = static_cast<double>(origin.x) + static_cast<double>(b.x) * static_cast<double>(scale);
        ret->top = static_cast<double>(origin.y) + static_cast<double>(b.y) * static_cast<double>(scale);
        ret->width = static_cast<double>(b.w) * static_cast<double>(scale);
        ret->height = static_cast<double>(b.h) * static_cast<double>(scale);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action(ui, target, LNV_SEM_ACTION_FOCUS, nullptr);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yNodeProvider *root_prov = core_->find_or_create_node(lnv_ui_root(ui), true);
        if (root_prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderFragmentRoot *>(root_prov);
        return S_OK;
    }

    /* ---- IRawElementProviderFragmentRoot ------------------------------------------------------ */
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y,
                                                       IRawElementProviderFragment **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT origin = {0, 0};
        if (core_->hwnd != nullptr) {
            ClientToScreen(core_->hwnd, &origin);
        }
        float scale = core_->current_scale();
        if (!(scale > 0.0f)) scale = 1.0f;
        float x_dip = static_cast<float>((x - static_cast<double>(origin.x)) / static_cast<double>(scale));
        float y_dip = static_cast<float>((y - static_cast<double>(origin.y)) / static_cast<double>(scale));
        LnvNode hit = lnv_ui_hit_test(ui, lnv_vec2(x_dip, y_dip));
        LnvNode root = lnv_ui_root(ui);
        if (hit.id == 0u || hit.id == root.id) {
            A11yNodeProvider *rp = core_->find_or_create_node(root, true);
            if (rp == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(rp);
            return S_OK;
        }
        /* Walk up past unnamed LNV_ROLE_GENERIC containers so hit lands on a semantic node. */
        LnvNode cur = hit;
        while (cur.id != 0u && cur.id != root.id) {
            LnvSemantics sem = {};
            if (lnv_ui_semantics(ui, cur, &sem) == LNV_OK &&
                (sem.role != LNV_ROLE_GENERIC || (sem.name != nullptr && sem.name[0] != '\0'))) {
                break;
            }
            cur = lnv_node_parent(ui, cur);
        }
        bool hit_root = (cur.id == 0u || cur.id == root.id);
        A11yNodeProvider *prov = core_->find_or_create_node(hit_root ? root : cur, hit_root);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderFragment *>(prov);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode foc = lnv_ui_focused(ui);
        if (foc.id == 0u) return S_OK;
        LnvNode root = lnv_ui_root(ui);
        A11yNodeProvider *prov = core_->find_or_create_node(foc, foc.id == root.id);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderFragment *>(prov);
        return S_OK;
    }

    /* ---- IInvokeProvider ---------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Invoke() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action(ui, target, LNV_SEM_ACTION_CLICK, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    /* ---- IToggleProvider ---------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Toggle() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action(ui, target, LNV_SEM_ACTION_CLICK, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = ToggleState_Off;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((sem.states & LNV_SEM_STATE_MIXED) != 0u) {
            *ret = ToggleState_Indeterminate;
        } else if ((sem.states & LNV_SEM_STATE_CHECKED) != 0u) {
            *ret = ToggleState_On;
        } else {
            *ret = ToggleState_Off;
        }
        return S_OK;
    }

    /* ---- IValueProvider ----------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR val) override
    {
        if (val == nullptr) return E_INVALIDARG;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        int need = WideCharToMultiByte(CP_UTF8, 0, val, -1, nullptr, 0, nullptr, nullptr);
        if (need <= 0) return E_INVALIDARG;
        char *utf8 = static_cast<char *>(malloc(static_cast<size_t>(need)));
        if (utf8 == nullptr) return E_OUTOFMEMORY;
        (void)WideCharToMultiByte(CP_UTF8, 0, val, -1, utf8, need, nullptr, nullptr);
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = utf8;
        v.u.str.len = static_cast<size_t>(need - 1);
        LnvResult r = lnv_ui_semantic_action(ui, target, LNV_SEM_ACTION_SET_VALUE, &v);
        free(utf8);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_Value(BSTR *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = utf8_to_bstr(sem.value_text != nullptr ? sem.value_text : "");
        return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = ((sem.states & (LNV_SEM_STATE_READ_ONLY | LNV_SEM_STATE_DISABLED)) != 0u ||
                sem.role == LNV_ROLE_PROGRESS)
                   ? TRUE
                   : FALSE;
        return S_OK;
    }

    /* ---- IRangeValueProvider ------------------------------------------------------------------ */
    HRESULT STDMETHODCALLTYPE SetValue(double val) override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        if (target.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLOAT;
        v.u.f = static_cast<float>(val);
        LnvResult r = lnv_ui_semantic_action(ui, target, LNV_SEM_ACTION_SET_VALUE, &v);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_Value(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = isnan(sem.value) ? 0.0 : static_cast<double>(sem.value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Maximum(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 1.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = isnan(sem.max_value) ? 1.0 : static_cast<double>(sem.max_value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Minimum(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvNode target = effective_node(ui);
        LnvSemantics sem = {};
        if (target.id == 0u || lnv_ui_semantics(ui, target, &sem) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = isnan(sem.min_value) ? 0.0 : static_cast<double>(sem.min_value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_LargeChange(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.1;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_SmallChange(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.05;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }
};

void A11yBridgeCore::link_provider(A11yNodeProvider *p)
{
    AcquireSRWLockExclusive(&lock);
    if (!p->linked_) {
        p->prev_ = live_tail;
        p->next_ = nullptr;
        if (live_tail != nullptr) {
            live_tail->next_ = p;
        } else {
            live_head = p;
        }
        live_tail = p;
        p->linked_ = true;
        ++live_count;
    }
    ReleaseSRWLockExclusive(&lock);
}

void A11yBridgeCore::unlink_provider(A11yNodeProvider *p)
{
    AcquireSRWLockExclusive(&lock);
    if (p->linked_) {
        if (p->prev_ != nullptr) {
            p->prev_->next_ = p->next_;
        } else {
            live_head = p->next_;
        }
        if (p->next_ != nullptr) {
            p->next_->prev_ = p->prev_;
        } else {
            live_tail = p->prev_;
        }
        p->prev_ = nullptr;
        p->next_ = nullptr;
        p->linked_ = false;
        if (live_count > 0u) --live_count;
    }
    ReleaseSRWLockExclusive(&lock);
}

A11yNodeProvider *A11yBridgeCore::find_or_create_node(LnvNode node, bool is_root)
{
    AcquireSRWLockShared(&lock);
    for (A11yNodeProvider *it = live_head; it != nullptr; it = it->next_) {
        if (!it->disconnected_ && it->is_root_ == is_root && (is_root || it->node_.id == node.id)) {
            it->AddRef();
            ReleaseSRWLockShared(&lock);
            return it;
        }
    }
    ReleaseSRWLockShared(&lock);
    return new (std::nothrow) A11yNodeProvider(this, node, is_root);
}

} /* anonymous namespace */

struct LnvA11yWin32Bridge {
    A11yBridgeCore   *core;
    A11yNodeProvider *root_provider;
    bool              owns_com_sta;
};

extern "C" {

LnvResult lnv_a11y_win32_create(LnvUi *ui, void *hwnd, LnvA11yWin32Bridge **out_bridge)
{
    if (out_bridge != NULL) *out_bridge = NULL;
    if (ui == NULL || hwnd == NULL || out_bridge == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (!uia_ensure_loaded()) return LNV_ERR_UNSUPPORTED;

    /* RFC-0017 §4.2 #1: Caller UI thread must be STA; reject MTA (RPC_E_CHANGED_MODE). */
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool owns_sta = false;
    if (hr == S_OK) {
        owns_sta = true;
    } else if (hr == S_FALSE) {
        /* Caller already initialized STA; balance our probe refcount. */
        CoUninitialize();
        owns_sta = false;
    } else if (hr == RPC_E_CHANGED_MODE) {
        return LNV_ERR_PRECONDITION;
    } else {
        return LNV_ERR_UNSUPPORTED;
    }

    A11yBridgeCore *core = new (std::nothrow) A11yBridgeCore();
    if (core == nullptr) {
        if (owns_sta) CoUninitialize();
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(core, 0, sizeof(*core));
    core->ref_count = 1;
    InitializeSRWLock(&core->lock);
    core->ui = ui;
    core->hwnd = static_cast<HWND>(hwnd);
    core->owner_thread_id = GetCurrentThreadId();
    core->scale_override = 0.0f;
    core->detached = false;

    A11yNodeProvider *root = new (std::nothrow) A11yNodeProvider(core, lnv_ui_root(ui), true);
    if (root == nullptr) {
        core->release();
        if (owns_sta) CoUninitialize();
        return LNV_ERR_OUT_OF_MEMORY;
    }

    LnvA11yWin32Bridge *bridge = new (std::nothrow) LnvA11yWin32Bridge();
    if (bridge == nullptr) {
        root->disconnected_ = true;
        root->Release();
        core->release();
        if (owns_sta) CoUninitialize();
        return LNV_ERR_OUT_OF_MEMORY;
    }
    bridge->core = core;
    bridge->root_provider = root;
    bridge->owns_com_sta = owns_sta;
    *out_bridge = bridge;
    return LNV_OK;
}

intptr_t lnv_a11y_win32_handle_get_object(LnvA11yWin32Bridge *bridge, uintptr_t wparam, intptr_t lparam)
{
    if (bridge == NULL || bridge->core == NULL || bridge->root_provider == NULL) return 0;
    if (static_cast<LONG>(lparam) != static_cast<LONG>(UiaRootObjectId)) return 0;
    if (GetCurrentThreadId() != bridge->core->owner_thread_id || bridge->core->detached) return 0;
    if (g_uia.ReturnRawElementProvider == nullptr) return 0;
    return static_cast<intptr_t>(g_uia.ReturnRawElementProvider(
        bridge->core->hwnd, static_cast<WPARAM>(wparam), static_cast<LPARAM>(lparam),
        static_cast<IRawElementProviderSimple *>(bridge->root_provider)));
}

void lnv_a11y_win32_destroy(LnvA11yWin32Bridge *bridge)
{
    if (bridge == NULL) return;
    A11yBridgeCore *core = bridge->core;
    if (core != nullptr) {
        /* RFC-0017 §4.2 #6: detach ui and snapshot ONLY this window's live providers. */
        AcquireSRWLockExclusive(&core->lock);
        core->ui = nullptr;
        core->detached = true;
        uint32_t cap = core->live_count;
        A11yNodeProvider **snapshot = nullptr;
        uint32_t count = 0u;
        if (cap > 0u) {
            snapshot = static_cast<A11yNodeProvider **>(malloc(static_cast<size_t>(cap) * sizeof(A11yNodeProvider *)));
            if (snapshot != nullptr) {
                for (A11yNodeProvider *it = core->live_head; it != nullptr && count < cap; it = it->next_) {
                    it->disconnected_ = true;
                    it->AddRef();
                    snapshot[count++] = it;
                }
            } else {
                for (A11yNodeProvider *it = core->live_head; it != nullptr; it = it->next_) {
                    it->disconnected_ = true;
                }
            }
        }
        ReleaseSRWLockExclusive(&core->lock);

        if (snapshot != nullptr) {
            for (uint32_t i = 0u; i < count; ++i) {
                if (g_uia.DisconnectProvider != nullptr) {
                    (void)g_uia.DisconnectProvider(static_cast<IRawElementProviderSimple *>(snapshot[i]));
                }
                snapshot[i]->Release();
            }
            free(snapshot);
        }
    }

    if (bridge->root_provider != nullptr) {
        bridge->root_provider->Release();
        bridge->root_provider = nullptr;
    }
    if (core != nullptr) {
        core->release();
        bridge->core = nullptr;
    }
    if (bridge->owns_com_sta) {
        CoUninitialize();
        bridge->owns_com_sta = false;
    }
    delete bridge;
}

HRESULT lnv_a11y_win32_get_root_provider_for_test_(LnvA11yWin32Bridge *bridge,
                                                   IRawElementProviderFragmentRoot **out_root)
{
    if (out_root == NULL) return E_POINTER;
    *out_root = NULL;
    if (bridge == NULL || bridge->root_provider == NULL) return E_INVALIDARG;
    bridge->root_provider->AddRef();
    *out_root = static_cast<IRawElementProviderFragmentRoot *>(bridge->root_provider);
    return S_OK;
}

void lnv_a11y_win32_set_scale_override_for_test_(LnvA11yWin32Bridge *bridge, float scale)
{
    if (bridge == NULL || bridge->core == NULL) return;
    AcquireSRWLockExclusive(&bridge->core->lock);
    bridge->core->scale_override = scale;
    ReleaseSRWLockExclusive(&bridge->core->lock);
}

uint32_t lnv_a11y_win32_live_provider_count_for_test_(const LnvA11yWin32Bridge *bridge)
{
    if (bridge == NULL || bridge->core == NULL) return 0u;
    AcquireSRWLockShared(&bridge->core->lock);
    uint32_t n = bridge->core->live_count;
    ReleaseSRWLockShared(&bridge->core->lock);
    return n;
}

} /* extern "C" */

#endif /* _WIN32 */
