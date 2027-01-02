/*
 * Lunivect App - Windows UI Automation (UIA) COM Provider bridge (T4-A11Y-01 PR 3, RFC-0017 §2-§5).
 * SPDX-License-Identifier: MIT
 *
 * Strictly obeys RFC-0017 §4.2 invariants:
 *   1. Dynamic LoadLibraryW("UIAutomationCore.dll") + GetProcAddress (zero static uiautomationcore.lib import).
 *   2. UI thread must be COM STA; RPC_E_CHANGED_MODE disables bridge cleanly without calling CoUninitialize.
 *   3. Providers NEVER cache raw LnvUi* or LnvUiNode_*; they hold refcounted A11yBridgeCore + LnvSemanticId.
 *   4. ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading; NO SendMessageTimeoutW marshaling.
 *      Every COM method verifies GetCurrentThreadId() == core->owner_thread_id && !core->detached && core->ui != NULL,
 *      returning UIA_E_ELEMENTNOTAVAILABLE on any cross-thread direct call or after disconnect.
 *   5. Bridge converts LnvUi window DIP coordinates <-> UIA screen physical pixel coordinates via ClientToScreen + DPI.
 *   6. Teardown disconnects ONLY this window's intrusive live provider list via UiaDisconnectProvider
 *      (NEVER UiaDisconnectAllProviders).
 *   7. Full RFC-0017 §4.3 pattern matrix (Invoke, Toggle, Value, RangeValue, Selection, SelectionItem,
 *      Scroll, ScrollItem, ExpandCollapse, Window, Text/TextRange with Character/Word/Document units)
 *      and incremental semantic observer events.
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

#include <float.h>
#include <math.h>
#include <new>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "a11y_name.h"
#include "a11y_win32_internal.h"
#include "lunivect/text.h"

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
typedef HRESULT(WINAPI *FnUiaRaiseNotificationEvent)(IRawElementProviderSimple *, NotificationKind,
                                                     NotificationProcessing, BSTR, BSTR);
typedef HRESULT(WINAPI *FnUiaGetReservedNotSupportedValue)(IUnknown **);

struct UiaApi {
    HMODULE                                  dll;
    FnUiaReturnRawElementProvider            ReturnRawElementProvider;
    FnUiaHostProviderFromHwnd                HostProviderFromHwnd;
    FnUiaDisconnectProvider                  DisconnectProvider;
    FnUiaClientsAreListening                 ClientsAreListening;
    FnUiaRaiseAutomationEvent                RaiseAutomationEvent;
    FnUiaRaiseAutomationPropertyChangedEvent RaiseAutomationPropertyChangedEvent;
    FnUiaRaiseStructureChangedEvent          RaiseStructureChangedEvent;
    FnUiaRaiseNotificationEvent              RaiseNotificationEvent;
    FnUiaGetReservedNotSupportedValue        GetReservedNotSupportedValue;
    bool                                     available;
};

static INIT_ONCE g_uia_once = INIT_ONCE_STATIC_INIT;
static UiaApi    g_uia = {};

static BOOL CALLBACK uia_init_once_cb(PINIT_ONCE, PVOID, PVOID *)
{
    /* System32 only: a plain LoadLibraryW searches the application directory first (DLL planting). */
    HMODULE mod = LoadLibraryExW(L"UIAutomationCore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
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
    g_uia.RaiseNotificationEvent =
        reinterpret_cast<FnUiaRaiseNotificationEvent>(GetProcAddress(mod, "UiaRaiseNotificationEvent"));
    g_uia.GetReservedNotSupportedValue =
        reinterpret_cast<FnUiaGetReservedNotSupportedValue>(GetProcAddress(mod, "UiaGetReservedNotSupportedValue"));
    g_uia.available = (g_uia.ReturnRawElementProvider != nullptr && g_uia.HostProviderFromHwnd != nullptr &&
                       g_uia.DisconnectProvider != nullptr);
    return TRUE;
}

static bool uia_ensure_loaded()
{
    InitOnceExecuteOnce(&g_uia_once, uia_init_once_cb, nullptr, nullptr);
    return g_uia.available;
}

/* ---- UTF-8 -> BSTR helpers ---------------------------------------------------------------------- */

static BSTR utf8_slice_to_bstr(const char *utf8, size_t byte_len)
{
    if (utf8 == nullptr || byte_len == 0u) {
        return SysAllocStringLen(L"", 0u);
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, static_cast<int>(byte_len), nullptr, 0);
    if (wlen <= 0) return SysAllocStringLen(L"", 0u);
    BSTR b = SysAllocStringLen(nullptr, static_cast<UINT>(wlen));
    if (b == nullptr) return nullptr;
    (void)MultiByteToWideChar(CP_UTF8, 0, utf8, static_cast<int>(byte_len), b, wlen);
    return b;
}

static BSTR utf8_to_bstr(const char *utf8)
{
    if (utf8 == nullptr || utf8[0] == '\0') {
        return SysAllocStringLen(L"", 0u);
    }
    return utf8_slice_to_bstr(utf8, strlen(utf8));
}

static BSTR masked_password_bstr(const char *utf8, size_t byte_len)
{
    if (utf8 == nullptr || byte_len == 0u) return SysAllocStringLen(L"", 0u);
    size_t count = 0u;
    size_t off = 0u;
    while (off < byte_len) {
        size_t next = lnv_text_next_grapheme(utf8, byte_len, off);
        if (next <= off) break;
        off = next;
        count++;
    }
    BSTR b = SysAllocStringLen(nullptr, static_cast<UINT>(count));
    if (b == nullptr) return nullptr;
    for (size_t i = 0u; i < count; ++i) b[i] = L'*';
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
    case LNV_ROLE_TEXT_AREA:   return UIA_DocumentControlTypeId;
    case LNV_ROLE_COMBO_BOX:   return UIA_ComboBoxControlTypeId;
    case LNV_ROLE_TOAST:       return UIA_StatusBarControlTypeId;
    case LNV_ROLE_SPIN_BUTTON: return UIA_SpinnerControlTypeId;
    case LNV_ROLE_TOOL_BAR:    return UIA_ToolBarControlTypeId;
    case LNV_ROLE_STATUS_BAR:  return UIA_StatusBarControlTypeId;
    case LNV_ROLE_MENU_BAR:    return UIA_MenuBarControlTypeId;
    case LNV_ROLE_SCROLL_VIEW: return UIA_PaneControlTypeId;
    case LNV_ROLE_LIST:        return UIA_ListControlTypeId;
    case LNV_ROLE_LIST_ITEM:   return UIA_ListItemControlTypeId;
    case LNV_ROLE_TREE:        return UIA_TreeControlTypeId;
    case LNV_ROLE_TREE_ITEM:   return UIA_TreeItemControlTypeId;
    case LNV_ROLE_TABLE:       return UIA_DataGridControlTypeId;
    case LNV_ROLE_TABLE_ROW:   return UIA_DataItemControlTypeId;
    case LNV_ROLE_TABLE_CELL:  return UIA_DataItemControlTypeId;
    case LNV_ROLE_TABLE_HEADER: return UIA_HeaderItemControlTypeId;
    case LNV_ROLE_DOCK_SPACE:  return UIA_PaneControlTypeId;
    case LNV_ROLE_GRAPH:       return UIA_ImageControlTypeId;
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

struct A11yProvSlot {
    uint64_t          node_id;
    uint32_t          sub_id;
    uint32_t          state; /* 0 = empty, 1 = occupied, 2 = tombstone */
    A11yNodeProvider *prov;
};

struct A11yNodeSlot {
    uint64_t          node_id;
    uint32_t          state; /* 0 = empty, 1 = occupied, 2 = tombstone */
    uint32_t          pad;
    A11yNodeProvider *head;
};

static inline uint64_t a11y_hash_u64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBULL;
    x ^= x >> 31;
    return x;
}

static inline uint64_t a11y_hash_sem(uint64_t node_id, uint32_t sub_id)
{
    return a11y_hash_u64(node_id ^ (static_cast<uint64_t>(sub_id) * 0x9E3779B97F4A7C15ULL));
}

struct A11yBridgeCore {
    LONG              ref_count;
    SRWLOCK           lock;
    LnvUi            *ui;
    HWND              hwnd;
    DWORD             owner_thread_id;
    float             scale_override;
    bool              detached;
    bool              client_active;
    A11yNodeProvider *live_head;
    A11yNodeProvider *live_tail;
    A11yNodeProvider *root_indexed;
    A11yProvSlot     *prov_slots;
    uint32_t          prov_cap;
    uint32_t          prov_count;
    uint32_t          prov_tombs;
    A11yNodeSlot     *node_slots;
    uint32_t          node_cap;
    uint32_t          node_count;
    uint32_t          node_tombs;
    uint32_t          unindexed_live_count;
    uint32_t          live_count;
    LnvSemanticId    *nav_buf;
    uint32_t          nav_cap;
    /* lnv_a11y_win32_set_release_hook_for_test_: runs after a node provider's count reached zero,
     * before it is destroyed. Guarded by `lock`. */
    void (*release_hook_for_test)(void *user, IRawElementProviderFragment *dying);
    void             *release_hook_user_for_test;
    void (*notification_hook_for_test)(void *user, const char *announcement);
    void             *notification_hook_user_for_test;
    void (*focus_event_hook_for_test)(void *user, LnvSemanticId target, bool is_root);
    void             *focus_event_hook_user_for_test;

    void add_ref() { InterlockedIncrement(&ref_count); }
    void release()
    {
        if (InterlockedDecrement(&ref_count) == 0) {
            free(prov_slots);
            free(node_slots);
            free(nav_buf);
            delete this;
        }
    }

    bool usable_on_this_thread(LnvUi **out_ui) const
    {
        if (GetCurrentThreadId() != owner_thread_id) return false;
        AcquireSRWLockShared(const_cast<SRWLOCK *>(&lock));
        bool ok = (!detached && ui != nullptr);
        LnvUi *u = ui;
        ReleaseSRWLockShared(const_cast<SRWLOCK *>(&lock));
        if (!ok) return false;
        if (out_ui != nullptr) *out_ui = u;
        return true;
    }

    bool usable_provider_on_this_thread(const A11yNodeProvider *p, LnvUi **out_ui) const;

    float current_scale() const
    {
        if (scale_override > 0.0f) return scale_override;
        if (hwnd != nullptr) {
            UINT dpi = GetDpiForWindow(hwnd);
            if (dpi > 0u) return static_cast<float>(dpi) / 96.0f;
        }
        return 1.0f;
    }

    bool should_raise_events() const
    {
        if (client_active) return true;
        if (g_uia.ClientsAreListening != nullptr && g_uia.ClientsAreListening()) return true;
        return false;
    }

    bool prov_rehash_locked(uint32_t new_cap);
    bool node_rehash_locked(uint32_t new_cap);
    void index_insert_locked(A11yNodeProvider *p);
    void index_remove_locked(A11yNodeProvider *p);
    A11yNodeProvider *prov_find_locked(LnvSemanticId id) const;
    A11yNodeProvider *node_head_locked(uint64_t node_id) const;
    void link_provider(A11yNodeProvider *p);
    void unlink_provider(A11yNodeProvider *p);
    A11yNodeProvider *find_existing(LnvSemanticId id, bool is_root);
    A11yNodeProvider *find_or_create_sem(LnvSemanticId id, bool is_root);
    void disconnect_matching_node(LnvSemanticId id);
};

/* ---- ITextRangeProvider & ITextProvider tear-offs (RFC-0017 §4.3 OQ-3) -------------------------- */

static bool read_textfield_value(LnvUi *ui, LnvSemanticId id, LnvSemanticInfo *out_info,
                                 const char **out_text, size_t *out_len)
{
    *out_info = lnv_semantic_info_init();
    if (lnv_ui_semantic_info(ui, id, out_info) != LNV_OK) return false;
    const char *t = out_info->base.value_text != nullptr ? out_info->base.value_text : "";
    *out_text = t;
    *out_len = strlen(t);
    return true;
}

static TextUnit effective_text_unit(TextUnit unit, bool is_password)
{
    /* Password fields must not expose word/line/paragraph boundaries derived from plaintext
     * (which would reveal whitespace/punctuation positions and segment lengths); treat all
     * non-Character units as Document. */
    if (is_password && unit != TextUnit_Character) {
        return TextUnit_Document;
    }
    return unit;
}

static unsigned char ascii_fold_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
}

static bool utf8_is_boundary(const char *s, size_t len, size_t off)
{
    if (off == 0u || off == len) return true;
    return (static_cast<unsigned char>(s[off]) & 0xC0u) != 0x80u;
}

/* Case-folding for FindText currently covers ASCII letters ('A'-'Z' -> 'a'-'z');
 * non-ASCII bytes are compared byte-for-byte in UTF-8. */
static bool slice_equals_utf8(const char *a, const char *b, size_t n, bool ignore_case)
{
    if (!ignore_case) return memcmp(a, b, n) == 0;
    for (size_t i = 0u; i < n; ++i) {
        if (ascii_fold_lower(static_cast<unsigned char>(a[i])) !=
            ascii_fold_lower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

static HRESULT set_not_supported_variant(VARIANT *ret)
{
    VariantInit(ret);
    if (g_uia.GetReservedNotSupportedValue != nullptr) {
        IUnknown *unk = nullptr;
        HRESULT hr = g_uia.GetReservedNotSupportedValue(&unk);
        if (SUCCEEDED(hr) && unk != nullptr) {
            ret->vt = VT_UNKNOWN;
            ret->punkVal = unk;
            return S_OK;
        }
        if (FAILED(hr)) return hr;
    }
    return E_NOTIMPL;
}

static bool is_textfield_readonly(const LnvSemanticInfo &info)
{
    return (info.base.states & (LNV_SEM_STATE_READ_ONLY | LNV_SEM_STATE_DISABLED)) != 0u;
}

static bool container_is_selectable(const LnvUi *ui, LnvSemanticId target)
{
    if (target.sub_id == 0u) {
        LnvWidgetClassId w = lnv_node_widget(ui, target.node);
        if (w != 0u && lnv_ui_widget_has_property(ui, w, LNV_PROP_SELECTION_MODE)) {
            LnvValue v = {};
            if (lnv_node_get(ui, target.node, LNV_PROP_SELECTION_MODE, &v) == LNV_OK &&
                v.type == LNV_VALUE_ENUM && v.u.bits == 0u) {
                return false;
            }
        }
    }
    return true;
}

static bool is_grid_cell(LnvSemanticRole role, const LnvSemanticInfo &info)
{
    return info.row_index > 0u && info.col_index > 0u &&
           role != LNV_ROLE_TABLE_HEADER && role != LNV_ROLE_TABLE_ROW;
}

static LnvSemanticId find_containing_table(const LnvUi *ui, LnvSemanticId id)
{
    LnvSemanticId cur = id;
    for (uint32_t hop = 0u; hop < 4u; ++hop) {
        LnvSemanticId p = lnv_ui_semantic_parent(ui, cur);
        if (p.node.id == 0u) break;
        LnvSemanticInfo pi = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, p, &pi) == LNV_OK && pi.base.role == LNV_ROLE_TABLE) {
            return p;
        }
        cur = p;
    }
    LnvSemanticId none = {{0u}, 0u, 0u};
    return none;
}

static bool table_has_headers(const LnvUi *ui, LnvSemanticId table_id)
{
    uint32_t n = lnv_ui_semantic_children_ex(ui, table_id, nullptr, 0u);
    if (n == 0u) return false;
    LnvSemanticId stack_buf[64];
    LnvSemanticId *buf = stack_buf;
    if (n > 64u) {
        buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(n) * sizeof(LnvSemanticId)));
        if (buf == nullptr) return false;
    }
    uint32_t got = lnv_ui_semantic_children_ex(ui, table_id, buf, n);
    if (got > n) got = n;
    bool found = false;
    for (uint32_t i = 0u; i < got; ++i) {
        LnvSemanticInfo ci = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, buf[i], &ci) == LNV_OK && ci.base.role == LNV_ROLE_TABLE_HEADER) {
            found = true;
            break;
        }
    }
    if (buf != stack_buf) free(buf);
    return found;
}

static size_t step_unit_forward(LnvUi *ui, LnvSemanticId id, const char *text, size_t len, size_t pos,
                                 TextUnit unit)
{
    if (pos >= len) return len;
    switch (unit) {
    case TextUnit_Character:
        return lnv_text_next_grapheme(text, len, pos);
    case TextUnit_Word:
        return lnv_text_next_word(text, len, pos, nullptr);
    case TextUnit_Line:
    case TextUnit_Paragraph: {
        uint32_t u = (unit == TextUnit_Line) ? 0u : 1u;
        uint32_t sb = 0u, eb = 0u;
        if (lnv_ui_semantic_text_unit_range(ui, id, u, (uint32_t)pos, &sb, &eb) == LNV_OK) {
            if (eb > pos) return (size_t)eb;
        }
        return len;
    }
    case TextUnit_Format:
    case TextUnit_Page:
    case TextUnit_Document:
    default:
        return len;
    }
}

static size_t step_unit_backward(LnvUi *ui, LnvSemanticId id, const char *text, size_t len, size_t pos,
                                  TextUnit unit)
{
    if (pos == 0u) return 0u;
    switch (unit) {
    case TextUnit_Character:
        return lnv_text_prev_grapheme(text, len, pos);
    case TextUnit_Word:
        return lnv_text_prev_word(text, len, pos, nullptr);
    case TextUnit_Line:
    case TextUnit_Paragraph: {
        uint32_t u = (unit == TextUnit_Line) ? 0u : 1u;
        uint32_t sb = 0u, eb = 0u;
        if (lnv_ui_semantic_text_unit_range(ui, id, u, (uint32_t)pos, &sb, &eb) == LNV_OK) {
            if ((size_t)sb < pos) return (size_t)sb;
            size_t prev_cp = lnv_text_prev_grapheme(text, len, pos);
            if (lnv_ui_semantic_text_unit_range(ui, id, u, (uint32_t)prev_cp, &sb, &eb) == LNV_OK) {
                return (size_t)sb;
            }
        }
        return 0u;
    }
    case TextUnit_Format:
    case TextUnit_Page:
    case TextUnit_Document:
    default:
        return 0u;
    }
}

/* Private interface id answered only by A11yTextRangeProvider::QueryInterface. Ranges passed into a
 * range method may come from any UIA provider; this tells the bridge's own ranges apart without RTTI. */
static const IID kIidLnvTextRange = {0x3c7b5a7e, 0x9d2f, 0x4e61, {0xa8, 0x0b, 0x52, 0x6e, 0x1d, 0x94, 0xc7, 0x3f}};

class A11yTextRangeProvider final : public ITextRangeProvider {
public:
    A11yBridgeCore *core_;
    LnvSemanticId   id_;
    size_t          start_;
    size_t          end_;
    LONG            ref_count_;

    A11yTextRangeProvider(A11yBridgeCore *core, LnvSemanticId id, size_t start, size_t end)
        : core_(core), id_(id), start_(start), end_(end < start ? start : end), ref_count_(1)
    {
        core_->add_ref();
    }

    ~A11yTextRangeProvider() { core_->release(); }

    void clamp_to_text(const char *text, size_t len)
    {
        auto snap = [&](size_t &p) {
            if (p > len) p = len;
            while (p > 0u && p < len && (static_cast<unsigned char>(text[p]) & 0xC0u) == 0x80u) --p;
        };
        snap(start_);
        snap(end_);
        if (end_ < start_) end_ = start_;
    }

    bool alive_on_this_thread(LnvUi **out_ui, LnvSemanticInfo *out_info = nullptr,
                              const char **out_text = nullptr, size_t *out_len = nullptr) const
    {
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return false;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return false;
        if (out_ui != nullptr) *out_ui = ui;
        if (out_info != nullptr) *out_info = info;
        if (out_text != nullptr) *out_text = text;
        if (out_len != nullptr) *out_len = len;
        return true;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITextRangeProvider)) {
            *ppv = static_cast<ITextRangeProvider *>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, kIidLnvTextRange)) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    /* `range` as one of this bridge's ranges, or nullptr when it belongs to another provider or
     * window. The caller's reference keeps it alive; no reference is added. */
    A11yTextRangeProvider *own_range(ITextRangeProvider *range) const
    {
        void *p = nullptr;
        if (range == nullptr || FAILED(range->QueryInterface(kIidLnvTextRange, &p)) || p == nullptr) return nullptr;
        A11yTextRangeProvider *other = static_cast<A11yTextRangeProvider *>(p);
        other->Release();
        return other->core_ == core_ ? other : nullptr;
    }

    bool same_element(const A11yTextRangeProvider *other) const
    {
        return other->id_.node.id == id_.node.id && other->id_.sub_id == id_.sub_id;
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

    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!alive_on_this_thread(&ui, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);
        A11yTextRangeProvider *c = new (std::nothrow) A11yTextRangeProvider(core_, id_, start_, end_);
        if (c == nullptr) return E_OUTOFMEMORY;
        *ret = c;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider *range, BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!alive_on_this_thread(&ui, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yTextRangeProvider *other = own_range(range);
        if (other == nullptr) return E_INVALIDARG;
        if (!same_element(other)) return S_OK;
        clamp_to_text(text, len);
        other->clamp_to_text(text, len);
        *ret = (other->start_ == start_ && other->end_ == end_) ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint endpoint, ITextRangeProvider *target_range,
                                               TextPatternRangeEndpoint target_endpoint, int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!alive_on_this_thread(&ui, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yTextRangeProvider *other = own_range(target_range);
        if (other == nullptr || !same_element(other)) return E_INVALIDARG; /* offsets of another text */
        clamp_to_text(text, len);
        other->clamp_to_text(text, len);
        size_t a = (endpoint == TextPatternRangeEndpoint_Start) ? start_ : end_;
        size_t b = (target_endpoint == TextPatternRangeEndpoint_Start) ? other->start_ : other->end_;
        *ret = (a < b) ? -1 : ((a > b) ? 1 : 0);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) override
    {
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);

        const TextUnit eff = effective_text_unit(unit, (info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u);
        if (eff == TextUnit_Document || eff == TextUnit_Page || eff == TextUnit_Format) {
            start_ = 0u;
            end_ = len;
            return S_OK;
        }
        if (len == 0u) {
            start_ = 0u;
            end_ = 0u;
            return S_OK;
        }
        size_t anchor = start_ < len ? start_ : step_unit_backward(ui, id_, text, len, len, eff);
        if (eff == TextUnit_Character) {
            /* Snap anchor to grapheme start if mid-grapheme. */
            size_t next = lnv_text_next_grapheme(text, len, anchor);
            size_t prev = (next > 0u) ? lnv_text_prev_grapheme(text, len, next) : 0u;
            start_ = prev;
            end_ = next;
        } else if (eff == TextUnit_Word) {
            size_t next = lnv_text_next_word(text, len, anchor, nullptr);
            size_t prev = (next > 0u) ? lnv_text_prev_word(text, len, next, nullptr) : 0u;
            if (prev > anchor && anchor > 0u) {
                prev = lnv_text_prev_word(text, len, anchor, nullptr);
                next = lnv_text_next_word(text, len, prev, nullptr);
            }
            start_ = prev;
            end_ = next;
        } else if (eff == TextUnit_Line || eff == TextUnit_Paragraph) {
            uint32_t u = (eff == TextUnit_Line) ? 0u : 1u;
            uint32_t sb = 0u, eb = 0u;
            uint32_t q = (start_ < len) ? (uint32_t)start_ : (uint32_t)lnv_text_prev_grapheme(text, len, len);
            if (lnv_ui_semantic_text_unit_range(ui, id_, u, q, &sb, &eb) == LNV_OK) {
                start_ = (size_t)sb;
                end_ = (size_t)eb;
            } else {
                start_ = 0u;
                end_ = len;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID attr_id, VARIANT val, BOOL /*backward*/,
                                            ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);

        if (attr_id == UIA_IsReadOnlyAttributeId) {
            if (val.vt != VT_BOOL) return S_OK;
            const bool want_ro = (val.boolVal != VARIANT_FALSE);
            if (want_ro == is_textfield_readonly(info)) {
                A11yTextRangeProvider *found = new (std::nothrow) A11yTextRangeProvider(core_, id_, start_, end_);
                if (found == nullptr) return E_OUTOFMEMORY;
                *ret = found;
            }
            return S_OK;
        }
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE FindText(BSTR needle_bstr, BOOL backward, BOOL ignore_case,
                                       ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);

        /* Never search inside password fields (must not reveal plaintext or length hints). */
        if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) return S_OK;
        if (needle_bstr == nullptr) return S_OK;
        const UINT wlen = SysStringLen(needle_bstr);
        if (wlen == 0u) return S_OK;

        const int need_bytes = WideCharToMultiByte(CP_UTF8, 0, needle_bstr, static_cast<int>(wlen), nullptr, 0,
                                                   nullptr, nullptr);
        if (need_bytes <= 0) return S_OK;
        const size_t nlen = static_cast<size_t>(need_bytes);
        const size_t hay_len = end_ - start_;
        if (nlen > hay_len) return S_OK;

        char stack_buf[256];
        char *nbuf = (nlen <= sizeof(stack_buf)) ? stack_buf : static_cast<char *>(malloc(nlen));
        if (nbuf == nullptr) return E_OUTOFMEMORY;
        (void)WideCharToMultiByte(CP_UTF8, 0, needle_bstr, static_cast<int>(wlen), nbuf, need_bytes, nullptr, nullptr);

        const char *hay = text + start_;
        bool matched = false;
        size_t match_off = 0u;
        const size_t last_start = hay_len - nlen;
        if (backward != FALSE) {
            for (size_t off = last_start + 1u; off > 0u; --off) {
                const size_t pos = off - 1u;
                if (utf8_is_boundary(hay, hay_len, pos) && utf8_is_boundary(hay, hay_len, pos + nlen) &&
                    slice_equals_utf8(hay + pos, nbuf, nlen, ignore_case != FALSE)) {
                    matched = true;
                    match_off = pos;
                    break;
                }
            }
        } else {
            for (size_t pos = 0u; pos <= last_start; ++pos) {
                if (utf8_is_boundary(hay, hay_len, pos) && utf8_is_boundary(hay, hay_len, pos + nlen) &&
                    slice_equals_utf8(hay + pos, nbuf, nlen, ignore_case != FALSE)) {
                    matched = true;
                    match_off = pos;
                    break;
                }
            }
        }
        if (nbuf != stack_buf) free(nbuf);

        if (matched) {
            A11yTextRangeProvider *found =
                new (std::nothrow) A11yTextRangeProvider(core_, id_, start_ + match_off, start_ + match_off + nlen);
            if (found == nullptr) return E_OUTOFMEMORY;
            *ret = found;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID attr_id, VARIANT *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        VariantInit(ret);
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;

        if (attr_id == UIA_IsReadOnlyAttributeId) {
            ret->vt = VT_BOOL;
            ret->boolVal = is_textfield_readonly(info) ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        }
        return set_not_supported_variant(ret);
    }

    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);

        LnvRect sbuf[256];
        LnvRect *rects = sbuf;
        LnvRect *heap_rects = nullptr;
        uint32_t total = 0u;
        if (lnv_ui_semantic_text_rects(ui, id_, (uint32_t)start_, (uint32_t)end_, sbuf, 256u, &total) != LNV_OK) {
            total = 0u;
        }
        uint32_t n = total;
        if (total > 256u) {
            uint32_t cap = total <= 65536u ? total : 65536u;
            heap_rects = static_cast<LnvRect *>(malloc(static_cast<size_t>(cap) * sizeof(LnvRect)));
            if (heap_rects != nullptr) {
                uint32_t total2 = 0u;
                if (lnv_ui_semantic_text_rects(ui, id_, (uint32_t)start_, (uint32_t)end_, heap_rects, cap, &total2) ==
                    LNV_OK) {
                    rects = heap_rects;
                    n = total2 < cap ? total2 : cap;
                } else {
                    n = 256u;
                }
            } else {
                n = 256u;
            }
        }
        SAFEARRAY *sa = SafeArrayCreateVector(VT_R8, 0, static_cast<ULONG>(n * 4u));
        if (sa == nullptr) {
            free(heap_rects);
            return E_OUTOFMEMORY;
        }
        if (n > 0u) {
            POINT origin = {0, 0};
            if (core_->hwnd != nullptr) ClientToScreen(core_->hwnd, &origin);
            float scale = core_->current_scale();
            if (!(scale > 0.0f)) scale = 1.0f;
            double *dst = nullptr;
            if (FAILED(SafeArrayAccessData(sa, reinterpret_cast<void **>(&dst)))) {
                SafeArrayDestroy(sa);
                free(heap_rects);
                return E_FAIL;
            }
            for (uint32_t i = 0u; i < n; ++i) {
                dst[i * 4u + 0u] = static_cast<double>(origin.x) + static_cast<double>(rects[i].x) * static_cast<double>(scale);
                dst[i * 4u + 1u] = static_cast<double>(origin.y) + static_cast<double>(rects[i].y) * static_cast<double>(scale);
                dst[i * 4u + 2u] = static_cast<double>(rects[i].w) * static_cast<double>(scale);
                dst[i * 4u + 3u] = static_cast<double>(rects[i].h) * static_cast<double>(scale);
            }
            (void)SafeArrayUnaccessData(sa);
        }
        free(heap_rects);
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple **ret) override;

    HRESULT STDMETHODCALLTYPE GetText(int max_length, BSTR *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        if (max_length < -1) return E_INVALIDARG;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);
        size_t slice_len = end_ - start_;
        BSTR b = ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u)
                     ? masked_password_bstr(text + start_, slice_len)
                     : utf8_slice_to_bstr(text + start_, slice_len);
        if (b == nullptr) return E_OUTOFMEMORY;
        UINT blen = SysStringLen(b);
        if (max_length >= 0 && static_cast<UINT>(max_length) < blen) {
            UINT cut = static_cast<UINT>(max_length);
            /* Never split a UTF-16 surrogate pair at the truncation edge (36#12). */
            if (cut > 0u && b[cut - 1u] >= 0xD800u && b[cut - 1u] <= 0xDBFFu) {
                --cut;
            }
            BSTR trunc = SysAllocStringLen(b, cut);
            SysFreeString(b);
            if (trunc == nullptr) return E_OUTOFMEMORY;
            b = trunc;
        }
        *ret = b;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);
        if (count == 0) return S_OK;

        const TextUnit eff = effective_text_unit(unit, (info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u);
        bool was_degenerate = (start_ == end_);
        int moved = 0;
        size_t pos = start_;
        if (count > 0) {
            for (int i = 0; i < count; ++i) {
                size_t next = step_unit_forward(ui, id_, text, len, pos, eff);
                if (next <= pos || (!was_degenerate && next >= len)) break;
                pos = next;
                moved++;
            }
        } else {
            for (int i = 0; i > count; --i) { /* not -count: INT_MIN has no negation */
                size_t prev = step_unit_backward(ui, id_, text, len, pos, eff);
                if (prev >= pos) break;
                pos = prev;
                moved--;
            }
        }
        start_ = pos;
        end_ = was_degenerate ? pos : step_unit_forward(ui, id_, text, len, pos, eff);
        *ret = moved;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint endpoint, TextUnit unit, int count,
                                                 int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        clamp_to_text(text, len);
        if (count == 0) return S_OK;

        const TextUnit eff = effective_text_unit(unit, (info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u);
        size_t pos = (endpoint == TextPatternRangeEndpoint_Start) ? start_ : end_;
        int moved = 0;
        if (count > 0) {
            for (int i = 0; i < count; ++i) {
                size_t next = step_unit_forward(ui, id_, text, len, pos, eff);
                if (next <= pos) break;
                pos = next;
                moved++;
            }
        } else {
            for (int i = 0; i > count; --i) { /* not -count: INT_MIN has no negation */
                size_t prev = step_unit_backward(ui, id_, text, len, pos, eff);
                if (prev >= pos) break;
                pos = prev;
                moved--;
            }
        }
        if (endpoint == TextPatternRangeEndpoint_Start) {
            start_ = pos;
            if (end_ < start_) end_ = start_;
        } else {
            end_ = pos;
            if (start_ > end_) start_ = end_;
        }
        *ret = moved;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint endpoint, ITextRangeProvider *target_range,
                                                  TextPatternRangeEndpoint target_endpoint) override
    {
        LnvUi *ui = nullptr;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!alive_on_this_thread(&ui, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yTextRangeProvider *other = own_range(target_range);
        if (other == nullptr || !same_element(other)) return E_INVALIDARG; /* offsets of another text */
        clamp_to_text(text, len);
        other->clamp_to_text(text, len);
        size_t pos = (target_endpoint == TextPatternRangeEndpoint_Start) ? other->start_ : other->end_;
        if (endpoint == TextPatternRangeEndpoint_Start) {
            start_ = pos;
            if (end_ < start_) end_ = start_;
        } else {
            end_ = pos;
            if (start_ > end_) start_ = end_;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Select() override
    {
        LnvUi *ui = nullptr;
        LnvSemanticInfo info;
        if (!alive_on_this_thread(&ui, &info)) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.actions & LNV_SEM_ACTION_FOCUS) != 0u) {
            (void)lnv_ui_semantic_action_ex(ui, id_, LNV_SEM_ACTION_FOCUS, nullptr);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE AddToSelection() override { return UIA_E_INVALIDOPERATION; }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL) override
    {
        LnvUi *ui = nullptr;
        if (!alive_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        (void)lnv_ui_semantic_action_ex(ui, id_, LNV_SEM_ACTION_SCROLL_INTO_VIEW, nullptr);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!alive_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
        return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
    }
};

class A11yTextProvider final : public ITextProvider {
public:
    A11yBridgeCore *core_;
    LnvSemanticId   id_;
    LONG            ref_count_;

    A11yTextProvider(A11yBridgeCore *core, LnvSemanticId id) : core_(core), id_(id), ref_count_(1)
    {
        core_->add_ref();
    }
    ~A11yTextProvider() { core_->release(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITextProvider)) {
            *ppv = static_cast<ITextProvider *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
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

    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        size_t s = info.text_sel_start <= len ? info.text_sel_start : len;
        size_t e = info.text_sel_end <= len ? info.text_sel_end : len;
        if (s > e) {
            size_t tmp = s;
            s = e;
            e = tmp;
        }
        SAFEARRAY *sa = SafeArrayCreateVector(VT_UNKNOWN, 0, 1);
        if (sa == nullptr) return E_OUTOFMEMORY;
        A11yTextRangeProvider *rng = new (std::nothrow) A11yTextRangeProvider(core_, id_, s, e);
        if (rng == nullptr) {
            SafeArrayDestroy(sa);
            return E_OUTOFMEMORY;
        }
        LONG idx = 0;
        IUnknown *unk = static_cast<IUnknown *>(rng);
        HRESULT hr = SafeArrayPutElement(sa, &idx, unk);
        rng->Release(); /* SafeArrayPutElement AddRef'd unk */
        if (FAILED(hr)) {
            SafeArrayDestroy(sa);
            return hr;
        }
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        SAFEARRAY *sa = SafeArrayCreateVector(VT_UNKNOWN, 0, 1);
        if (sa == nullptr) return E_OUTOFMEMORY;
        A11yTextRangeProvider *rng = new (std::nothrow) A11yTextRangeProvider(core_, id_, 0u, len);
        if (rng == nullptr) {
            SafeArrayDestroy(sa);
            return E_OUTOFMEMORY;
        }
        LONG idx = 0;
        IUnknown *unk = static_cast<IUnknown *>(rng);
        HRESULT hr = SafeArrayPutElement(sa, &idx, unk);
        rng->Release();
        if (FAILED(hr)) {
            SafeArrayDestroy(sa);
            return hr;
        }
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple *child, ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        if (child == nullptr) return E_INVALIDARG;
        return get_DocumentRange(ret);
    }

    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint pt, ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        if (!isfinite(pt.x) || !isfinite(pt.y)) return E_INVALIDARG;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;

        POINT origin = {0, 0};
        if (core_->hwnd != nullptr) ClientToScreen(core_->hwnd, &origin);
        float scale = core_->current_scale();
        if (!(scale > 0.0f)) scale = 1.0f;
        LnvVec2 pt_dip = lnv_vec2(
            static_cast<float>((pt.x - static_cast<double>(origin.x)) / static_cast<double>(scale)),
            static_cast<float>((pt.y - static_cast<double>(origin.y)) / static_cast<double>(scale)));

        uint32_t byte_off = 0u;
        if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
            byte_off = 0u;
        } else if (lnv_ui_semantic_text_hit_test(ui, id_, pt_dip, &byte_off) != LNV_OK) {
            if (pt_dip.y < info.bounds_dip.y ||
                (pt_dip.y <= info.bounds_dip.y + info.bounds_dip.h && pt_dip.x < info.bounds_dip.x)) {
                byte_off = 0u;
            } else {
                byte_off = (uint32_t)len;
            }
        }
        A11yTextRangeProvider *rng = new (std::nothrow) A11yTextRangeProvider(core_, id_, (size_t)byte_off, (size_t)byte_off);
        if (rng == nullptr) return E_OUTOFMEMORY;
        *ret = rng;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yTextRangeProvider *rng = new (std::nothrow) A11yTextRangeProvider(core_, id_, 0u, len);
        if (rng == nullptr) return E_OUTOFMEMORY;
        *ret = rng;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(SupportedTextSelection *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = SupportedTextSelection_None;
        LnvUi *ui = nullptr;
        if (!core_->usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info;
        const char *text = nullptr;
        size_t len = 0u;
        if (!read_textfield_value(ui, id_, &info, &text, &len)) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = SupportedTextSelection_Single;
        return S_OK;
    }
};

/* ---- COM UIA Node Provider (Root FragmentRoot + real/virtual Fragment nodes) -------------------- */

class A11yNodeProvider final : public IRawElementProviderSimple,
                               public IRawElementProviderFragment,
                               public IRawElementProviderFragmentRoot,
                               public IInvokeProvider,
                               public IToggleProvider,
                               public IValueProvider,
                               public IRangeValueProvider,
                               public ISelectionProvider,
                               public ISelectionItemProvider,
                               public IScrollProvider,
                               public IScrollItemProvider,
                               public IExpandCollapseProvider,
                               public IWindowProvider,
                               public IGridProvider,
                               public IGridItemProvider,
                               public ITableProvider,
                               public ITableItemProvider {
public:
    A11yBridgeCore   *core_;
    LnvSemanticId     id_;
    bool              is_root_;
    bool              disconnected_;
    bool              linked_;
    bool              indexed_;
    LONG              ref_count_;
    A11yNodeProvider *prev_;
    A11yNodeProvider *next_;
    A11yNodeProvider *node_prev_;
    A11yNodeProvider *node_next_;

    A11yNodeProvider(A11yBridgeCore *core, LnvSemanticId id, bool is_root)
        : core_(core),
          id_(id),
          is_root_(is_root),
          disconnected_(false),
          linked_(false),
          indexed_(false),
          ref_count_(1),
          prev_(nullptr),
          next_(nullptr),
          node_prev_(nullptr),
          node_next_(nullptr)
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
        if (core_ == nullptr) return false;
        return core_->usable_provider_on_this_thread(this, out_ui);
    }

    LnvSemanticId effective_id(LnvUi *ui) const { return is_root_ ? lnv_ui_semantic_root(ui) : id_; }

    /* AddRef unless the count already reached zero. A provider at zero stays in the live list until
     * the thread that released it reaches unlink_provider; it must not be handed out again then. */
    bool try_add_ref()
    {
        for (;;) {
            LONG c = InterlockedCompareExchange(&ref_count_, 0, 0);
            if (c <= 0) return false;
            if (InterlockedCompareExchange(&ref_count_, c + 1, c) == c) return true;
        }
    }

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
        } else if (IsEqualIID(riid, IID_ISelectionProvider)) {
            *ppv = static_cast<ISelectionProvider *>(this);
        } else if (IsEqualIID(riid, IID_ISelectionItemProvider)) {
            *ppv = static_cast<ISelectionItemProvider *>(this);
        } else if (IsEqualIID(riid, IID_IScrollProvider)) {
            *ppv = static_cast<IScrollProvider *>(this);
        } else if (IsEqualIID(riid, IID_IScrollItemProvider)) {
            *ppv = static_cast<IScrollItemProvider *>(this);
        } else if (IsEqualIID(riid, IID_IExpandCollapseProvider)) {
            *ppv = static_cast<IExpandCollapseProvider *>(this);
        } else if (IsEqualIID(riid, IID_IWindowProvider)) {
            *ppv = static_cast<IWindowProvider *>(this);
        } else if (IsEqualIID(riid, IID_IGridProvider)) {
            *ppv = static_cast<IGridProvider *>(this);
        } else if (IsEqualIID(riid, IID_IGridItemProvider)) {
            *ppv = static_cast<IGridItemProvider *>(this);
        } else if (IsEqualIID(riid, IID_ITableProvider)) {
            *ppv = static_cast<ITableProvider *>(this);
        } else if (IsEqualIID(riid, IID_ITableItemProvider)) {
            *ppv = static_cast<ITableItemProvider *>(this);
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
            AcquireSRWLockShared(&core_->lock);
            void (*hook)(void *, IRawElementProviderFragment *) = core_->release_hook_for_test;
            void *hook_user = core_->release_hook_user_for_test;
            ReleaseSRWLockShared(&core_->lock);
            if (hook != nullptr) hook(hook_user, static_cast<IRawElementProviderFragment *>(this));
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
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return S_OK;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        const LnvSemanticRole role = lnv_a11y_role_(ui, target, &info);

        switch (pid) {
        case UIA_InvokePatternId:
            if (role == LNV_ROLE_BUTTON || role == LNV_ROLE_LINK || role == LNV_ROLE_MENU_ITEM ||
                (role == LNV_ROLE_TABLE_HEADER && (info.base.actions & LNV_SEM_ACTION_CLICK) != 0u)) {
                *ret = static_cast<IInvokeProvider *>(this);
                AddRef();
            }
            break;
        case UIA_TogglePatternId:
            if (role == LNV_ROLE_CHECKBOX || role == LNV_ROLE_SWITCH ||
                ((role == LNV_ROLE_BUTTON || role == LNV_ROLE_MENU_ITEM) &&
                 ((info.flags & LNV_SEM_FLAG_CHECKABLE) != 0u ||
                  (info.base.states & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_MIXED)) != 0u))) {
                *ret = static_cast<IToggleProvider *>(this);
                AddRef();
            }
            break;
        case UIA_ValuePatternId:
            if (role == LNV_ROLE_TEXT_FIELD || role == LNV_ROLE_TEXT_AREA ||
                role == LNV_ROLE_COMBO_BOX || role == LNV_ROLE_SLIDER ||
                role == LNV_ROLE_SPIN_BUTTON ||
                (role == LNV_ROLE_TABLE_ROW && info.base.value_text != nullptr && info.base.value_text[0] != '\0')) {
                *ret = static_cast<IValueProvider *>(this);
                AddRef();
            }
            break;
        case UIA_RangeValuePatternId:
            if (role == LNV_ROLE_SLIDER || role == LNV_ROLE_PROGRESS ||
                role == LNV_ROLE_SPLITTER || role == LNV_ROLE_SPIN_BUTTON) {
                *ret = static_cast<IRangeValueProvider *>(this);
                AddRef();
            }
            break;
        case UIA_SelectionPatternId:
            if (role == LNV_ROLE_TAB_LIST || role == LNV_ROLE_COMBO_BOX ||
                ((role == LNV_ROLE_LIST || role == LNV_ROLE_TREE || role == LNV_ROLE_TABLE) &&
                 container_is_selectable(ui, target))) {
                *ret = static_cast<ISelectionProvider *>(this);
                AddRef();
            }
            break;
        case UIA_SelectionItemPatternId:
            if (role == LNV_ROLE_TAB || role == LNV_ROLE_LIST_ITEM || role == LNV_ROLE_RADIO ||
                ((role == LNV_ROLE_TREE_ITEM || role == LNV_ROLE_TABLE_ROW) &&
                 (info.base.actions & LNV_SEM_ACTION_SELECT) != 0u)) {
                *ret = static_cast<ISelectionItemProvider *>(this);
                AddRef();
            }
            break;
        case UIA_ScrollPatternId:
            if (role == LNV_ROLE_SCROLL_VIEW || role == LNV_ROLE_LIST || role == LNV_ROLE_TEXT_AREA ||
                ((role == LNV_ROLE_TREE || role == LNV_ROLE_TABLE) &&
                 ((info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u ||
                  info.scroll_h_percent >= 0.0f || info.scroll_v_percent >= 0.0f))) {
                *ret = static_cast<IScrollProvider *>(this);
                AddRef();
            }
            break;
        case UIA_ScrollItemPatternId:
            if (role == LNV_ROLE_LIST_ITEM ||
                ((role == LNV_ROLE_TREE_ITEM || role == LNV_ROLE_TABLE_ROW ||
                  role == LNV_ROLE_TABLE_HEADER || is_grid_cell(role, info)) &&
                 (info.base.actions & LNV_SEM_ACTION_SCROLL_INTO_VIEW) != 0u)) {
                *ret = static_cast<IScrollItemProvider *>(this);
                AddRef();
            }
            break;
        case UIA_GridPatternId:
            if (role == LNV_ROLE_TABLE && info.col_count > 0u) {
                *ret = static_cast<IGridProvider *>(this);
                AddRef();
            }
            break;
        case UIA_TablePatternId:
            if (role == LNV_ROLE_TABLE && info.col_count > 0u && table_has_headers(ui, target)) {
                *ret = static_cast<ITableProvider *>(this);
                AddRef();
            }
            break;
        case UIA_GridItemPatternId:
            if (is_grid_cell(role, info)) {
                *ret = static_cast<IGridItemProvider *>(this);
                AddRef();
            }
            break;
        case UIA_TableItemPatternId:
            if (is_grid_cell(role, info)) {
                LnvSemanticId grid = find_containing_table(ui, target);
                if (grid.node.id != 0u && table_has_headers(ui, grid)) {
                    *ret = static_cast<ITableItemProvider *>(this);
                    AddRef();
                }
            }
            break;
        case UIA_ExpandCollapsePatternId:
            if ((info.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) != 0u) {
                *ret = static_cast<IExpandCollapseProvider *>(this);
                AddRef();
            }
            break;
        case UIA_WindowPatternId:
            if (role == LNV_ROLE_DIALOG) {
                *ret = static_cast<IWindowProvider *>(this);
                AddRef();
            }
            break;
        case UIA_TextPatternId:
            if (role == LNV_ROLE_TEXT_FIELD || role == LNV_ROLE_TEXT_AREA) {
                A11yTextProvider *tp = new (std::nothrow) A11yTextProvider(core_, target);
                if (tp == nullptr) return E_OUTOFMEMORY;
                *ret = static_cast<ITextProvider *>(tp);
            }
            break;
        default:
            break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID pid, VARIANT *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        VariantInit(ret);
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        bool have_sem = (target.node.id != 0u && lnv_ui_semantic_info(ui, target, &info) == LNV_OK);
        if (!have_sem && !is_root_) return UIA_E_ELEMENTNOTAVAILABLE;

        switch (pid) {
        case UIA_ControlTypePropertyId:
            ret->vt = VT_I4;
            ret->lVal = is_root_ ? UIA_WindowControlTypeId : role_to_uia_control_type(lnv_a11y_role_(ui, target, &info));
            break;
        case UIA_HeadingLevelPropertyId:
            ret->vt = VT_I4;
            ret->lVal = have_sem && info.level != 0u && info.base.role != LNV_ROLE_TREE_ITEM
                            ? HeadingLevel1 + static_cast<long>(info.level < 9u ? info.level : 9u) - 1
                            : HeadingLevel_None;
            break;
        case UIA_LevelPropertyId:
            if (have_sem && info.base.role == LNV_ROLE_TREE_ITEM && info.level > 0u) {
                ret->vt = VT_I4;
                ret->lVal = static_cast<LONG>(info.level);
            }
            break;
        case UIA_NamePropertyId: {
            const char *name = (have_sem && info.base.name != nullptr) ? info.base.name : "";
            if (!is_root_ && have_sem && name[0] == '\0' && lnv_a11y_is_control_(info.base.role)) {
                LnvStrBuf inside;                      /* what is written in the button */
                lnv_strbuf_init(&inside, lnv_default_allocator());
                const LnvResult r = lnv_a11y_name_inside_(ui, target, &inside);
                BSTR bs = r == LNV_OK ? utf8_to_bstr(lnv_strbuf_cstr(&inside)) : nullptr;
                lnv_strbuf_destroy(&inside);
                if (bs == nullptr) return E_OUTOFMEMORY;
                ret->vt = VT_BSTR;
                ret->bstrVal = bs;
                break;
            }
            if (is_root_ && name[0] == '\0' && core_->hwnd != nullptr) {
                wchar_t wbuf[256];
                int n = GetWindowTextW(core_->hwnd, wbuf, 256);
                if (n > 0) {
                    BSTR bs = SysAllocStringLen(wbuf, static_cast<UINT>(n));
                    if (bs == nullptr) return E_OUTOFMEMORY;
                    ret->vt = VT_BSTR;
                    ret->bstrVal = bs;
                    break;
                }
            }
            {
                BSTR bs = utf8_to_bstr(name);
                if (bs == nullptr) return E_OUTOFMEMORY;
                ret->vt = VT_BSTR;
                ret->bstrVal = bs;
            }
            break;
        }
        case UIA_AutomationIdPropertyId:
            if (have_sem && target.sub_id == 0u) {
                const char *nid = lnv_node_name(ui, target.node);
                if (nid != nullptr && nid[0] != '\0') {
                    BSTR bs = utf8_to_bstr(nid);
                    if (bs == nullptr) return E_OUTOFMEMORY;
                    ret->vt = VT_BSTR;
                    ret->bstrVal = bs;
                }
            }
            break;
        case UIA_ItemStatusPropertyId:                       /* which way a column is sorted */
            if (have_sem && info.base.role == LNV_ROLE_TABLE_HEADER && info.base.value_text != nullptr && info.base.value_text[0] != '\0') {
                ret->bstrVal = utf8_to_bstr(info.base.value_text);
                if (ret->bstrVal == nullptr) return E_OUTOFMEMORY;
                ret->vt = VT_BSTR;
            }
            break;
        case UIA_HelpTextPropertyId:
            if (have_sem && info.base.description != nullptr && info.base.description[0] != '\0') {
                BSTR bs = utf8_to_bstr(info.base.description);
                if (bs == nullptr) return E_OUTOFMEMORY;
                ret->vt = VT_BSTR;
                ret->bstrVal = bs;
            }
            break;
        case UIA_IsEnabledPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal =
                (!have_sem || (info.base.states & LNV_SEM_STATE_DISABLED) == 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsKeyboardFocusablePropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal =
                (have_sem && (info.base.states & LNV_SEM_STATE_FOCUSABLE) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_HasKeyboardFocusPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal =
                (have_sem && (info.base.states & LNV_SEM_STATE_FOCUSED) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsOffscreenPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && (info.base.states & LNV_SEM_STATE_HIDDEN) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsPasswordPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && (info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsDialogPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = (have_sem && info.base.role == LNV_ROLE_DIALOG) ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_SizeOfSetPropertyId:
            if (have_sem && info.set_size > 0u) {
                ret->vt = VT_I4;
                ret->lVal = static_cast<LONG>(info.set_size);
            }
            break;
        case UIA_PositionInSetPropertyId:
            if (have_sem && info.pos_in_set > 0u) {
                ret->vt = VT_I4;
                ret->lVal = static_cast<LONG>(info.pos_in_set);
            }
            break;
        case UIA_LiveSettingPropertyId:
            if (have_sem) {
                ret->vt = VT_I4;
                if (info.live_region == LNV_LIVE_ASSERTIVE) ret->lVal = Assertive;
                else if (info.live_region == LNV_LIVE_POLITE) ret->lVal = Polite;
                else ret->lVal = Off;
            }
            break;
        case UIA_OrientationPropertyId:
            if (have_sem && (info.flags & (LNV_SEM_FLAG_HORIZONTAL | LNV_SEM_FLAG_VERTICAL)) != 0u) {
                ret->vt = VT_I4;
                ret->lVal = ((info.flags & LNV_SEM_FLAG_HORIZONTAL) != 0u) ? OrientationType_Horizontal
                                                                           : OrientationType_Vertical;
            }
            break;
        case UIA_IsContentElementPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = is_root_ || (have_sem && info.base.role != LNV_ROLE_SEPARATOR &&
                                        (is_grid_cell(info.base.role, info) || !lnv_a11y_is_silent_(ui, target, &info)))
                               ? VARIANT_TRUE
                               : VARIANT_FALSE;
            break;
        case UIA_IsControlElementPropertyId:
            ret->vt = VT_BOOL;
            ret->boolVal = is_root_ || !have_sem || is_grid_cell(info.base.role, info) ||
                           !lnv_a11y_is_silent_(ui, target, &info)
                               ? VARIANT_TRUE
                               : VARIANT_FALSE;
            break;
        case UIA_FrameworkIdPropertyId: {
            BSTR bs = SysAllocString(L"Lunivect");
            if (bs == nullptr) return E_OUTOFMEMORY;
            ret->vt = VT_BSTR;
            ret->bstrVal = bs;
            break;
        }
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

    /* ---- IRawElementProviderFragment ---------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection dir, IRawElementProviderFragment **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId root = lnv_ui_semantic_root(ui);
        if (root.node.id == 0u) return S_OK;
        LnvSemanticId self_id = is_root_ ? root : id_;

        if (dir == NavigateDirection_Parent) {
            if (is_root_) return S_OK;
            LnvSemanticId parent = lnv_ui_semantic_parent(ui, self_id);
            if (parent.node.id == 0u) return S_OK;
            bool p_is_root = (parent.node.id == root.node.id && parent.sub_id == 0u);
            A11yNodeProvider *prov = core_->find_or_create_sem(parent, p_is_root);
            if (prov == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(prov);
            return S_OK;
        }

        if (dir == NavigateDirection_FirstChild || dir == NavigateDirection_LastChild) {
            uint32_t n = lnv_ui_semantic_children_ex(ui, self_id, nullptr, 0u);
            if (n == 0u) return S_OK;
            LnvSemanticId stack_buf[64];
            LnvSemanticId *buf = stack_buf;
            if (n > 64u) {
                buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(n) * sizeof(LnvSemanticId)));
                if (buf == nullptr) return E_OUTOFMEMORY;
            }
            uint32_t got = lnv_ui_semantic_children_ex(ui, self_id, buf, n);
            if (got > n) got = n;
            if (got == 0u) {
                if (buf != stack_buf) free(buf);
                return S_OK;
            }
            LnvSemanticId child = (dir == NavigateDirection_FirstChild) ? buf[0] : buf[got - 1u];
            if (buf != stack_buf) free(buf);
            A11yNodeProvider *prov = core_->find_or_create_sem(child, false);
            if (prov == nullptr) return E_OUTOFMEMORY;
            *ret = static_cast<IRawElementProviderFragment *>(prov);
            return S_OK;
        }

        if (dir == NavigateDirection_NextSibling || dir == NavigateDirection_PreviousSibling) {
            if (is_root_) return S_OK;
            LnvSemanticId parent = lnv_ui_semantic_parent(ui, self_id);
            if (parent.node.id == 0u) return S_OK;
            /* Reuse a scratch buffer on core_ (detached across callbacks for re-entrancy safety, 36#6). */
            LnvSemanticId *buf = core_->nav_buf;
            uint32_t cap = core_->nav_cap;
            core_->nav_buf = nullptr;
            core_->nav_cap = 0u;
            if (buf == nullptr || cap == 0u) {
                cap = 64u;
                buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(cap) * sizeof(LnvSemanticId)));
                if (buf == nullptr) return E_OUTOFMEMORY;
            }
            uint32_t cnt = lnv_ui_semantic_children_ex(ui, parent, buf, cap);
            if (cnt > cap) {
                LnvSemanticId *nb =
                    static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(cnt) * sizeof(LnvSemanticId)));
                if (nb == nullptr) {
                    if (core_->nav_buf == nullptr) {
                        core_->nav_buf = buf;
                        core_->nav_cap = cap;
                    } else {
                        free(buf);
                    }
                    return E_OUTOFMEMORY;
                }
                free(buf);
                buf = nb;
                cap = cnt;
                cnt = lnv_ui_semantic_children_ex(ui, parent, buf, cap);
                if (cnt > cap) cnt = cap;
            }
            uint32_t idx = cnt;
            for (uint32_t i = 0u; i < cnt; ++i) {
                if (buf[i].node.id == self_id.node.id && buf[i].sub_id == self_id.sub_id) {
                    idx = i;
                    break;
                }
            }
            LnvSemanticId sib = {{0u}, 0u, 0u};
            if (idx < cnt) {
                if (dir == NavigateDirection_NextSibling && idx + 1u < cnt) sib = buf[idx + 1u];
                else if (dir == NavigateDirection_PreviousSibling && idx > 0u) sib = buf[idx - 1u];
            }
            if (core_->nav_buf == nullptr) {
                core_->nav_buf = buf;
                core_->nav_cap = cap;
            } else {
                free(buf);
            }
            if (sib.node.id == 0u) return S_OK;
            A11yNodeProvider *prov = core_->find_or_create_sem(sib, false);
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
        if (is_root_) return S_OK;
        SAFEARRAY *sa = SafeArrayCreateVector(VT_I4, 0, 4);
        if (sa == nullptr) return E_OUTOFMEMORY;
        int rtid[4];
        rtid[0] = UiaAppendRuntimeId;
        rtid[1] = static_cast<int>(id_.node.id & 0xFFFFFFFFu);
        rtid[2] = static_cast<int>(id_.node.id >> 32);
        rtid[3] = static_cast<int>(id_.sub_id);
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
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return S_OK;
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvRect b = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        if (lnv_ui_semantic_info(ui, target, &info) == LNV_OK) {
            b = info.bounds_dip;
        } else if (!is_root_) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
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
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.actions & LNV_SEM_ACTION_FOCUS) == 0u) return S_OK;
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_FOCUS, nullptr);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        A11yNodeProvider *root_prov = core_->find_or_create_sem(lnv_ui_semantic_root(ui), true);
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
        if (!isfinite(x) || !isfinite(y)) return E_INVALIDARG;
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
        LnvSemanticId root = lnv_ui_semantic_root(ui);
        LnvSemanticId hit = lnv_ui_semantic_hit_test(ui, lnv_vec2(x_dip, y_dip));
        bool hit_root = (hit.node.id == 0u || (hit.node.id == root.node.id && hit.sub_id == 0u));
        A11yNodeProvider *prov = core_->find_or_create_sem(hit_root ? root : hit, hit_root);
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
        LnvSemanticId foc = lnv_ui_semantic_focused(ui);
        if (foc.node.id == 0u) return S_OK;
        LnvSemanticId root = lnv_ui_semantic_root(ui);
        bool is_r = (foc.node.id == root.node.id && foc.sub_id == 0u);
        A11yNodeProvider *prov = core_->find_or_create_sem(foc, is_r);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderFragment *>(prov);
        return S_OK;
    }

    /* ---- IInvokeProvider ---------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Invoke() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_CLICK, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    /* ---- IToggleProvider ---------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Toggle() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_CLICK, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = ToggleState_Off;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if ((info.base.states & LNV_SEM_STATE_MIXED) != 0u) *ret = ToggleState_Indeterminate;
        else if ((info.base.states & LNV_SEM_STATE_CHECKED) != 0u) *ret = ToggleState_On;
        else *ret = ToggleState_Off;
        return S_OK;
    }

    /* ---- IValueProvider ----------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR val) override
    {
        if (val == nullptr) return E_INVALIDARG;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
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
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_SET_VALUE, &v);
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
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        const char *vt = info.base.value_text != nullptr ? info.base.value_text : "";
        if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
            *ret = masked_password_bstr(vt, strlen(vt));
        } else {
            *ret = utf8_to_bstr(vt);
        }
        return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *ret = ((info.base.states & (LNV_SEM_STATE_READ_ONLY | LNV_SEM_STATE_DISABLED)) != 0u ||
                info.base.role == LNV_ROLE_PROGRESS || info.base.role == LNV_ROLE_TABLE_ROW)
                   ? TRUE
                   : FALSE;
        return S_OK;
    }

    /* ---- IRangeValueProvider ------------------------------------------------------------------ */
    HRESULT STDMETHODCALLTYPE SetValue(double val) override
    {
        if (!isfinite(val) || fabs(val) > static_cast<double>(FLT_MAX)) return E_INVALIDARG;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.states & (LNV_SEM_STATE_READ_ONLY | LNV_SEM_STATE_DISABLED)) != 0u) {
            return UIA_E_ELEMENTNOTENABLED;
        }
        if ((isfinite(info.base.min_value) && val < static_cast<double>(info.base.min_value)) ||
            (isfinite(info.base.max_value) && val > static_cast<double>(info.base.max_value))) {
            return E_INVALIDARG;
        }
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLOAT;
        v.u.f = static_cast<float>(val);
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_SET_VALUE, &v);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_Value(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *ret = isnan(info.base.value) ? 0.0 : static_cast<double>(info.base.value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Maximum(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 1.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *ret = isnan(info.base.max_value) ? 1.0 : static_cast<double>(info.base.max_value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Minimum(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        *ret = isnan(info.base.min_value) ? 0.0 : static_cast<double>(info.base.min_value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_LargeChange(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.1;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) == LNV_OK && !isnan(info.step) && info.step > 0.0f) {
            *ret = static_cast<double>(info.step) * 5.0;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_SmallChange(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0.05;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) == LNV_OK && !isnan(info.step) && info.step > 0.0f) {
            *ret = static_cast<double>(info.step);
        }
        return S_OK;
    }

    /* ---- ISelectionProvider ------------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo self_info = lnv_semantic_info_init();
        (void)lnv_ui_semantic_info(ui, target, &self_info);
        const bool rows_only = (self_info.base.role == LNV_ROLE_TABLE || self_info.base.role == LNV_ROLE_TREE);
        uint32_t n = lnv_ui_semantic_children_ex(ui, target, nullptr, 0u);
        LnvSemanticId stack_buf[64];
        LnvSemanticId *buf = stack_buf;
        if (n > 64u) {
            buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(n) * sizeof(LnvSemanticId)));
            if (buf == nullptr) return E_OUTOFMEMORY;
        }
        uint32_t got = (n > 0u) ? lnv_ui_semantic_children_ex(ui, target, buf, n) : 0u;
        if (got > n) got = n;

        auto child_is_selected = [&](LnvSemanticId cid) -> bool {
            LnvSemanticInfo ci = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, cid, &ci) != LNV_OK) return false;
            if ((ci.base.states & LNV_SEM_STATE_SELECTED) == 0u) return false;
            if (rows_only && ci.base.role != LNV_ROLE_TABLE_ROW && ci.base.role != LNV_ROLE_TREE_ITEM) return false;
            return true;
        };

        uint32_t sel_count = 0u;
        for (uint32_t i = 0u; i < got; ++i) {
            if (child_is_selected(buf[i])) sel_count++;
        }
        SAFEARRAY *sa = SafeArrayCreateVector(VT_UNKNOWN, 0, sel_count);
        if (sa == nullptr) {
            if (buf != stack_buf) free(buf);
            return E_OUTOFMEMORY;
        }
        LONG out_i = 0;
        for (uint32_t i = 0u; i < got && static_cast<uint32_t>(out_i) < sel_count; ++i) {
            if (child_is_selected(buf[i])) {
                A11yNodeProvider *prov = core_->find_or_create_sem(buf[i], false);
                if (prov == nullptr) {
                    SafeArrayDestroy(sa);
                    if (buf != stack_buf) free(buf);
                    return E_OUTOFMEMORY;
                }
                IUnknown *unk = static_cast<IRawElementProviderSimple *>(prov);
                HRESULT hr = SafeArrayPutElement(sa, &out_i, unk);
                prov->Release();
                if (FAILED(hr)) {
                    SafeArrayDestroy(sa);
                    if (buf != stack_buf) free(buf);
                    return hr;
                }
                out_i++;
            }
        }
        if (buf != stack_buf) free(buf);
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_CanSelectMultiple(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = ((info.flags & LNV_SEM_FLAG_MULTISELECT) != 0u) ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_IsSelectionRequired(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.base.role == LNV_ROLE_TAB_LIST) ? TRUE : FALSE;
        return S_OK;
    }

    /* ---- ISelectionItemProvider --------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Select() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_SELECT, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE AddToSelection() override { return Select(); }

    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action_ex(ui, effective_id(ui), LNV_SEM_ACTION_DESELECT, nullptr);
        if (r == LNV_ERR_PRECONDITION) return UIA_E_ELEMENTNOTENABLED;
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = ((info.base.states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_CHECKED)) != 0u) ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId parent = lnv_ui_semantic_parent(ui, effective_id(ui));
        if (parent.node.id == 0u) return S_OK;
        LnvSemanticId root = lnv_ui_semantic_root(ui);
        A11yNodeProvider *prov = core_->find_or_create_sem(parent, parent.node.id == root.node.id && parent.sub_id == 0u);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderSimple *>(prov);
        return S_OK;
    }

    /* ---- IScrollProvider ---------------------------------------------------------------------- */
    static float apply_scroll_amount(float cur, ScrollAmount amt)
    {
        if (amt == ScrollAmount_NoAmount || cur < 0.0f) return -1.0f;
        float delta = 0.0f;
        if (amt == ScrollAmount_LargeDecrement) delta = -15.0f;
        else if (amt == ScrollAmount_SmallDecrement) delta = -5.0f;
        else if (amt == ScrollAmount_SmallIncrement) delta = 5.0f;
        else if (amt == ScrollAmount_LargeIncrement) delta = 15.0f;
        float next = cur + delta;
        if (next < 0.0f) next = 0.0f;
        if (next > 100.0f) next = 100.0f;
        return next;
    }

    HRESULT STDMETHODCALLTYPE Scroll(ScrollAmount horiz, ScrollAmount vert) override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        float hp = apply_scroll_amount(info.scroll_h_percent, horiz);
        float vp = apply_scroll_amount(info.scroll_v_percent, vert);
        if (hp < 0.0f && vp < 0.0f) return S_OK;
        LnvValue arg;
        memset(&arg, 0, sizeof(arg));
        arg.type = LNV_VALUE_POINT;
        arg.u.vec2 = lnv_vec2(hp, vp);
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_SCROLL, &arg);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE SetScrollPercent(double horiz, double vert) override
    {
        if (!isfinite(horiz) || !isfinite(vert) || horiz > 100.0 || vert > 100.0 ||
            (horiz < 0.0 && horiz != UIA_ScrollPatternNoScroll) ||
            (vert < 0.0 && vert != UIA_ScrollPatternNoScroll)) {
            return E_INVALIDARG;
        }
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        float hp = (horiz == UIA_ScrollPatternNoScroll) ? -1.0f : static_cast<float>(horiz);
        float vp = (vert == UIA_ScrollPatternNoScroll) ? -1.0f : static_cast<float>(vert);
        LnvValue arg;
        memset(&arg, 0, sizeof(arg));
        arg.type = LNV_VALUE_POINT;
        arg.u.vec2 = lnv_vec2(hp, vp);
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_SCROLL, &arg);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_HorizontalScrollPercent(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = UIA_ScrollPatternNoScroll;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_h_percent >= 0.0f) ? static_cast<double>(info.scroll_h_percent) : UIA_ScrollPatternNoScroll;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_VerticalScrollPercent(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = UIA_ScrollPatternNoScroll;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_v_percent >= 0.0f) ? static_cast<double>(info.scroll_v_percent) : UIA_ScrollPatternNoScroll;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HorizontalViewSize(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 100.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_h_view_percent > 0.0f) ? static_cast<double>(info.scroll_h_view_percent) : 100.0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_VerticalViewSize(double *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 100.0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_v_view_percent > 0.0f) ? static_cast<double>(info.scroll_v_view_percent) : 100.0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HorizontallyScrollable(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_h_percent >= 0.0f) ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_VerticallyScrollable(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = (info.scroll_v_percent >= 0.0f) ? TRUE : FALSE;
        return S_OK;
    }

    /* ---- IScrollItemProvider ------------------------------------------------------------------ */
    HRESULT STDMETHODCALLTYPE ScrollIntoView() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvResult r = lnv_ui_semantic_action_ex(ui, effective_id(ui), LNV_SEM_ACTION_SCROLL_INTO_VIEW, nullptr);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    /* ---- IExpandCollapseProvider -------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE Expand() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.states & LNV_SEM_STATE_DISABLED) != 0u) return UIA_E_ELEMENTNOTENABLED;
        if ((info.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) == 0u) {
            return UIA_E_INVALIDOPERATION;
        }
        if ((info.base.states & LNV_SEM_STATE_EXPANDED) != 0u) return S_OK;
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_EXPAND, nullptr);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE Collapse() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.states & LNV_SEM_STATE_DISABLED) != 0u) return UIA_E_ELEMENTNOTENABLED;
        if ((info.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) == 0u) {
            return UIA_E_INVALIDOPERATION;
        }
        if ((info.base.states & LNV_SEM_STATE_EXPANDED) == 0u) return S_OK;
        LnvResult r = lnv_ui_semantic_action_ex(ui, target, LNV_SEM_ACTION_COLLAPSE, nullptr);
        return (r == LNV_OK) ? S_OK : UIA_E_INVALIDOPERATION;
    }

    HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(ExpandCollapseState *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = ExpandCollapseState_LeafNode;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        if ((info.base.actions & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) == 0u) {
            *ret = ExpandCollapseState_LeafNode;
        } else {
            *ret = ((info.base.states & LNV_SEM_STATE_EXPANDED) != 0u) ? ExpandCollapseState_Expanded
                                                                       : ExpandCollapseState_Collapsed;
        }
        return S_OK;
    }

    /* ---- IWindowProvider (Dialog minimal read-only + Close) ----------------------------------- */
    HRESULT STDMETHODCALLTYPE SetVisualState(WindowVisualState) override { return UIA_E_INVALIDOPERATION; }

    HRESULT STDMETHODCALLTYPE Close() override
    {
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        if (target.node.id == 0u) return UIA_E_ELEMENTNOTAVAILABLE;
        lnv_dialog_close(ui, target.node, LNV_DIALOG_RESULT_CANCEL);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE WaitForInputIdle(int, BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = TRUE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_CanMaximize(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_CanMinimize(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_IsModal(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = ((info.flags & LNV_SEM_FLAG_IS_MODAL) != 0u) ? TRUE : FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_WindowVisualState(WindowVisualState *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = WindowVisualState_Normal;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_WindowInteractionState(WindowInteractionState *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = WindowInteractionState_Running;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = WindowInteractionState_ReadyForUserInteraction;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_IsTopmost(BOOL *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = FALSE;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = TRUE;
        return S_OK;
    }

    /* ---- IGridProvider (KI-2112) -------------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE GetItem(int row, int column, IRawElementProviderSimple **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (target.node.id == 0u || lnv_ui_semantic_info(ui, target, &info) != LNV_OK) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (row < 0 || column < 0 || static_cast<uint32_t>(row) >= info.row_count ||
            static_cast<uint32_t>(column) >= info.col_count) {
            return E_INVALIDARG;
        }
        const uint32_t want_r = static_cast<uint32_t>(row) + 1u;
        const uint32_t want_c = static_cast<uint32_t>(column) + 1u;
        uint32_t n = lnv_ui_semantic_children_ex(ui, target, nullptr, 0u);
        if (n == 0u) return S_OK; /* virtualized/unrealized row: return NULL without materializing */
        LnvSemanticId stack_buf[64];
        LnvSemanticId *buf = stack_buf;
        if (n > 64u) {
            buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(n) * sizeof(LnvSemanticId)));
            if (buf == nullptr) return E_OUTOFMEMORY;
        }
        uint32_t got = lnv_ui_semantic_children_ex(ui, target, buf, n);
        if (got > n) got = n;
        LnvSemanticId found = {{0u}, 0u, 0u};
        for (uint32_t i = 0u; i < got && found.node.id == 0u; ++i) {
            LnvSemanticInfo ci = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, buf[i], &ci) != LNV_OK) continue;
            if (is_grid_cell(ci.base.role, ci) && ci.row_index == want_r && ci.col_index == want_c) {
                found = buf[i];
                break;
            }
            if (ci.base.role == LNV_ROLE_TABLE_ROW && (ci.row_index == 0u || ci.row_index == want_r)) {
                LnvSemanticId row_buf[32];
                uint32_t rn = lnv_ui_semantic_children_ex(ui, buf[i], row_buf, 32u);
                if (rn > 32u) rn = 32u;
                for (uint32_t j = 0u; j < rn; ++j) {
                    LnvSemanticInfo gi = lnv_semantic_info_init();
                    if (lnv_ui_semantic_info(ui, row_buf[j], &gi) == LNV_OK &&
                        is_grid_cell(gi.base.role, gi) && gi.row_index == want_r && gi.col_index == want_c) {
                        found = row_buf[j];
                        break;
                    }
                }
            }
        }
        if (buf != stack_buf) free(buf);
        if (found.node.id == 0u) return S_OK; /* cell in a virtualized off-screen row: leave *ret = nullptr */
        A11yNodeProvider *prov = core_->find_or_create_sem(found, false);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderSimple *>(prov);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_RowCount(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = static_cast<int>(info.row_count);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_ColumnCount(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = static_cast<int>(info.col_count);
        return S_OK;
    }

    /* ---- IGridItemProvider (KI-2112) ---------------------------------------------------------- */
    HRESULT STDMETHODCALLTYPE get_Row(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = info.row_index > 0u ? static_cast<int>(info.row_index - 1u) : 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Column(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 0;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = info.col_index > 0u ? static_cast<int>(info.col_index - 1u) : 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_RowSpan(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 1;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_ColumnSpan(int *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = 1;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_ContainingGrid(IRawElementProviderSimple **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId grid = find_containing_table(ui, effective_id(ui));
        if (grid.node.id == 0u) return S_OK;
        LnvSemanticId root = lnv_ui_semantic_root(ui);
        A11yNodeProvider *prov =
            core_->find_or_create_sem(grid, grid.node.id == root.node.id && grid.sub_id == 0u);
        if (prov == nullptr) return E_OUTOFMEMORY;
        *ret = static_cast<IRawElementProviderSimple *>(prov);
        return S_OK;
    }

    /* ---- ITableProvider & ITableItemProvider (KI-2112) ---------------------------------------- */
    HRESULT build_header_array(LnvUi *ui, LnvSemanticId table_id, uint32_t match_col_index, SAFEARRAY **ret)
    {
        uint32_t n = lnv_ui_semantic_children_ex(ui, table_id, nullptr, 0u);
        LnvSemanticId stack_buf[64];
        LnvSemanticId *buf = stack_buf;
        if (n > 64u) {
            buf = static_cast<LnvSemanticId *>(malloc(static_cast<size_t>(n) * sizeof(LnvSemanticId)));
            if (buf == nullptr) return E_OUTOFMEMORY;
        }
        uint32_t got = (n > 0u) ? lnv_ui_semantic_children_ex(ui, table_id, buf, n) : 0u;
        if (got > n) got = n;

        uint32_t hcount = 0u;
        for (uint32_t i = 0u; i < got; ++i) {
            LnvSemanticInfo ci = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, buf[i], &ci) == LNV_OK && ci.base.role == LNV_ROLE_TABLE_HEADER &&
                (match_col_index == 0u || ci.col_index == match_col_index)) {
                hcount++;
            }
        }
        SAFEARRAY *sa = SafeArrayCreateVector(VT_UNKNOWN, 0, hcount);
        if (sa == nullptr) {
            if (buf != stack_buf) free(buf);
            return E_OUTOFMEMORY;
        }
        LONG out_i = 0;
        for (uint32_t i = 0u; i < got && static_cast<uint32_t>(out_i) < hcount; ++i) {
            LnvSemanticInfo ci = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, buf[i], &ci) == LNV_OK && ci.base.role == LNV_ROLE_TABLE_HEADER &&
                (match_col_index == 0u || ci.col_index == match_col_index)) {
                A11yNodeProvider *prov = core_->find_or_create_sem(buf[i], false);
                if (prov == nullptr) {
                    SafeArrayDestroy(sa);
                    if (buf != stack_buf) free(buf);
                    return E_OUTOFMEMORY;
                }
                IUnknown *unk = static_cast<IRawElementProviderSimple *>(prov);
                HRESULT hr = SafeArrayPutElement(sa, &out_i, unk);
                prov->Release();
                if (FAILED(hr)) {
                    SafeArrayDestroy(sa);
                    if (buf != stack_buf) free(buf);
                    return hr;
                }
                out_i++;
            }
        }
        if (buf != stack_buf) free(buf);
        *ret = sa;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRowHeaders(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
        return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE GetColumnHeaders(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        return build_header_array(ui, effective_id(ui), 0u, ret);
    }

    HRESULT STDMETHODCALLTYPE get_RowOrColumnMajor(RowOrColumnMajor *ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = RowOrColumnMajor_RowMajor;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, effective_id(ui), &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRowHeaderItems(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        *ret = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
        return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE GetColumnHeaderItems(SAFEARRAY **ret) override
    {
        if (ret == nullptr) return E_POINTER;
        *ret = nullptr;
        LnvUi *ui = nullptr;
        if (!usable_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId target = effective_id(ui);
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(ui, target, &info) != LNV_OK) return UIA_E_ELEMENTNOTAVAILABLE;
        LnvSemanticId grid = find_containing_table(ui, target);
        if (grid.node.id == 0u || info.col_index == 0u) {
            *ret = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
            return (*ret != nullptr) ? S_OK : E_OUTOFMEMORY;
        }
        return build_header_array(ui, grid, info.col_index, ret);
    }
};

HRESULT STDMETHODCALLTYPE A11yTextRangeProvider::GetEnclosingElement(IRawElementProviderSimple **ret)
{
    if (ret == nullptr) return E_POINTER;
    *ret = nullptr;
    LnvUi *ui = nullptr;
    if (!alive_on_this_thread(&ui)) return UIA_E_ELEMENTNOTAVAILABLE;
    LnvSemanticId root = lnv_ui_semantic_root(ui);
    bool is_r = (id_.node.id == root.node.id && id_.sub_id == 0u);
    A11yNodeProvider *prov = core_->find_or_create_sem(id_, is_r);
    if (prov == nullptr) return E_OUTOFMEMORY;
    *ret = static_cast<IRawElementProviderSimple *>(prov);
    return S_OK;
}

bool A11yBridgeCore::usable_provider_on_this_thread(const A11yNodeProvider *p, LnvUi **out_ui) const
{
    if (GetCurrentThreadId() != owner_thread_id) return false;
    AcquireSRWLockShared(const_cast<SRWLOCK *>(&lock));
    bool ok = (!detached && ui != nullptr && p != nullptr && !p->disconnected_);
    LnvUi *u = ui;
    ReleaseSRWLockShared(const_cast<SRWLOCK *>(&lock));
    if (!ok) return false;
    if (out_ui != nullptr) *out_ui = u;
    return true;
}

bool A11yBridgeCore::prov_rehash_locked(uint32_t new_cap)
{
    A11yProvSlot *ns = static_cast<A11yProvSlot *>(calloc(static_cast<size_t>(new_cap), sizeof(A11yProvSlot)));
    if (ns == nullptr) return false;
    uint32_t mask = new_cap - 1u;
    uint32_t ncnt = 0u;
    for (uint32_t i = 0u; i < prov_cap; ++i) {
        if (prov_slots[i].state != 1u) continue;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_sem(prov_slots[i].node_id, prov_slots[i].sub_id)) & mask;
        while (ns[idx].state == 1u) idx = (idx + 1u) & mask;
        ns[idx] = prov_slots[i];
        ncnt++;
    }
    free(prov_slots);
    prov_slots = ns;
    prov_cap = new_cap;
    prov_count = ncnt;
    prov_tombs = 0u;
    return true;
}

bool A11yBridgeCore::node_rehash_locked(uint32_t new_cap)
{
    A11yNodeSlot *ns = static_cast<A11yNodeSlot *>(calloc(static_cast<size_t>(new_cap), sizeof(A11yNodeSlot)));
    if (ns == nullptr) return false;
    uint32_t mask = new_cap - 1u;
    uint32_t ncnt = 0u;
    for (uint32_t i = 0u; i < node_cap; ++i) {
        if (node_slots[i].state != 1u) continue;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_u64(node_slots[i].node_id)) & mask;
        while (ns[idx].state == 1u) idx = (idx + 1u) & mask;
        ns[idx] = node_slots[i];
        ncnt++;
    }
    free(node_slots);
    node_slots = ns;
    node_cap = new_cap;
    node_count = ncnt;
    node_tombs = 0u;
    return true;
}

void A11yBridgeCore::index_insert_locked(A11yNodeProvider *p)
{
    if (p->indexed_ || p->disconnected_) return;
    if (p->is_root_) {
        if (root_indexed != nullptr && root_indexed != p) {
            root_indexed->indexed_ = false;
            root_indexed->disconnected_ = true;
        }
        root_indexed = p;
        p->indexed_ = true;
        return;
    }
    /* Evict any dying provider still occupying the same (node.id, sub_id) slot between final
     * Release() and unlink_provider() so COM identity and selective disconnect see the replacement. */
    {
        A11yNodeProvider *existing = prov_find_locked(p->id_);
        if (existing != nullptr && existing != p) {
            index_remove_locked(existing);
            existing->disconnected_ = true;
        }
    }
    if (prov_cap == 0u || (prov_count + prov_tombs + 1u) * 10u >= prov_cap * 7u) {
        uint32_t ncap = (prov_cap == 0u) ? 64u : ((prov_count * 2u >= prov_cap / 2u) ? prov_cap * 2u : prov_cap);
        if (!prov_rehash_locked(ncap)) {
            unindexed_live_count++;
            return;
        }
    }
    if (node_cap == 0u || (node_count + node_tombs + 1u) * 10u >= node_cap * 7u) {
        uint32_t ncap = (node_cap == 0u) ? 64u : ((node_count * 2u >= node_cap / 2u) ? node_cap * 2u : node_cap);
        if (!node_rehash_locked(ncap)) {
            unindexed_live_count++;
            return;
        }
    }
    /* Insert into prov_slots keyed by (node.id, sub_id). */
    {
        uint32_t mask = prov_cap - 1u;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_sem(p->id_.node.id, p->id_.sub_id)) & mask;
        uint32_t first_tomb = UINT32_MAX;
        for (;;) {
            if (prov_slots[idx].state == 0u) break;
            if (prov_slots[idx].state == 2u && first_tomb == UINT32_MAX) first_tomb = idx;
            idx = (idx + 1u) & mask;
        }
        uint32_t dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
        if (prov_slots[dst].state == 2u) prov_tombs--;
        prov_slots[dst].node_id = p->id_.node.id;
        prov_slots[dst].sub_id = p->id_.sub_id;
        prov_slots[dst].state = 1u;
        prov_slots[dst].prov = p;
        prov_count++;
    }
    /* Insert into node_slots intrusive list keyed by node.id. */
    {
        uint32_t mask = node_cap - 1u;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_u64(p->id_.node.id)) & mask;
        uint32_t first_tomb = UINT32_MAX;
        for (;;) {
            if (node_slots[idx].state == 0u) break;
            if (node_slots[idx].state == 1u && node_slots[idx].node_id == p->id_.node.id) {
                A11yNodeProvider *old_h = node_slots[idx].head;
                p->node_prev_ = nullptr;
                p->node_next_ = old_h;
                if (old_h != nullptr) old_h->node_prev_ = p;
                node_slots[idx].head = p;
                p->indexed_ = true;
                return;
            }
            if (node_slots[idx].state == 2u && first_tomb == UINT32_MAX) first_tomb = idx;
            idx = (idx + 1u) & mask;
        }
        uint32_t dst = (first_tomb != UINT32_MAX) ? first_tomb : idx;
        if (node_slots[dst].state == 2u) node_tombs--;
        node_slots[dst].node_id = p->id_.node.id;
        node_slots[dst].state = 1u;
        node_slots[dst].head = p;
        p->node_prev_ = nullptr;
        p->node_next_ = nullptr;
        node_count++;
    }
    p->indexed_ = true;
}

void A11yBridgeCore::index_remove_locked(A11yNodeProvider *p)
{
    if (!p->indexed_) return;
    p->indexed_ = false;
    if (p->is_root_) {
        if (root_indexed == p) root_indexed = nullptr;
        return;
    }
    if (prov_cap > 0u) {
        uint32_t mask = prov_cap - 1u;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_sem(p->id_.node.id, p->id_.sub_id)) & mask;
        for (uint32_t probes = 0u; probes < prov_cap; ++probes) {
            if (prov_slots[idx].state == 0u) break;
            if (prov_slots[idx].state == 1u && prov_slots[idx].prov == p) {
                prov_slots[idx].state = 2u;
                prov_slots[idx].prov = nullptr;
                prov_count--;
                prov_tombs++;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    if (node_cap > 0u) {
        uint32_t mask = node_cap - 1u;
        uint32_t idx = static_cast<uint32_t>(a11y_hash_u64(p->id_.node.id)) & mask;
        for (uint32_t probes = 0u; probes < node_cap; ++probes) {
            if (node_slots[idx].state == 0u) break;
            if (node_slots[idx].state == 1u && node_slots[idx].node_id == p->id_.node.id) {
                if (p->node_prev_ != nullptr) p->node_prev_->node_next_ = p->node_next_;
                else if (node_slots[idx].head == p) node_slots[idx].head = p->node_next_;
                if (p->node_next_ != nullptr) p->node_next_->node_prev_ = p->node_prev_;
                p->node_prev_ = nullptr;
                p->node_next_ = nullptr;
                if (node_slots[idx].head == nullptr) {
                    node_slots[idx].state = 2u;
                    node_count--;
                    node_tombs++;
                }
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
}

A11yNodeProvider *A11yBridgeCore::prov_find_locked(LnvSemanticId id) const
{
    if (prov_cap == 0u) return nullptr;
    uint32_t mask = prov_cap - 1u;
    uint32_t idx = static_cast<uint32_t>(a11y_hash_sem(id.node.id, id.sub_id)) & mask;
    for (uint32_t probes = 0u; probes < prov_cap; ++probes) {
        if (prov_slots[idx].state == 0u) return nullptr;
        if (prov_slots[idx].state == 1u && prov_slots[idx].node_id == id.node.id &&
            prov_slots[idx].sub_id == id.sub_id) {
            return prov_slots[idx].prov;
        }
        idx = (idx + 1u) & mask;
    }
    return nullptr;
}

A11yNodeProvider *A11yBridgeCore::node_head_locked(uint64_t node_id) const
{
    if (node_cap == 0u) return nullptr;
    uint32_t mask = node_cap - 1u;
    uint32_t idx = static_cast<uint32_t>(a11y_hash_u64(node_id)) & mask;
    for (uint32_t probes = 0u; probes < node_cap; ++probes) {
        if (node_slots[idx].state == 0u) return nullptr;
        if (node_slots[idx].state == 1u && node_slots[idx].node_id == node_id) {
            return node_slots[idx].head;
        }
        idx = (idx + 1u) & mask;
    }
    return nullptr;
}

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
        index_insert_locked(p);
    }
    ReleaseSRWLockExclusive(&lock);
}

void A11yBridgeCore::unlink_provider(A11yNodeProvider *p)
{
    AcquireSRWLockExclusive(&lock);
    if (p->indexed_) {
        index_remove_locked(p);
    } else if (p->linked_ && !p->disconnected_ && unindexed_live_count > 0u) {
        unindexed_live_count--;
    }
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

A11yNodeProvider *A11yBridgeCore::find_existing(LnvSemanticId id, bool is_root)
{
    AcquireSRWLockShared(&lock);
    A11yNodeProvider *hit = is_root ? root_indexed : prov_find_locked(id);
    if (hit != nullptr && !hit->disconnected_ && hit->try_add_ref()) {
        ReleaseSRWLockShared(&lock);
        return hit;
    }
    if (unindexed_live_count > 0u) {
        for (A11yNodeProvider *it = live_head; it != nullptr; it = it->next_) {
            if (!it->indexed_ && !it->disconnected_ && it->is_root_ == is_root &&
                (is_root || (it->id_.node.id == id.node.id && it->id_.sub_id == id.sub_id)) && it->try_add_ref()) {
                ReleaseSRWLockShared(&lock);
                return it;
            }
        }
    }
    ReleaseSRWLockShared(&lock);
    return nullptr;
}

A11yNodeProvider *A11yBridgeCore::find_or_create_sem(LnvSemanticId id, bool is_root)
{
    A11yNodeProvider *existing = find_existing(id, is_root);
    if (existing != nullptr) return existing;
    return new (std::nothrow) A11yNodeProvider(this, id, is_root);
}

void A11yBridgeCore::disconnect_matching_node(LnvSemanticId id)
{
    /* Collect live providers belonging to the destroyed node in O(1 + k) via node/prov hash maps (36#6). */
    A11yNodeProvider *stack_list[16];
    A11yNodeProvider **list = stack_list;
    uint32_t count = 0u;
    uint32_t cap = 16u;

    auto push_dying = [&](A11yNodeProvider *it) {
        it->disconnected_ = true;
        if (it->indexed_) {
            index_remove_locked(it);
        } else if (unindexed_live_count > 0u) {
            unindexed_live_count--;
        }
        if (count == cap) {
            uint32_t ncap = cap * 2u;
            A11yNodeProvider **nb = static_cast<A11yNodeProvider **>(
                malloc(static_cast<size_t>(ncap) * sizeof(A11yNodeProvider *)));
            if (nb == nullptr) return;
            memcpy(nb, list, static_cast<size_t>(count) * sizeof(A11yNodeProvider *));
            if (list != stack_list) free(list);
            list = nb;
            cap = ncap;
        }
        if (it->try_add_ref()) list[count++] = it;
    };

    AcquireSRWLockExclusive(&lock);
    if (id.sub_id != 0u) {
        A11yNodeProvider *it = prov_find_locked(id);
        if (it != nullptr && !it->disconnected_ && !it->is_root_) {
            push_dying(it);
        }
    } else {
        A11yNodeProvider *it = node_head_locked(id.node.id);
        while (it != nullptr) {
            A11yNodeProvider *nxt = it->node_next_;
            if (!it->disconnected_ && !it->is_root_) {
                push_dying(it);
            }
            it = nxt;
        }
    }
    if (unindexed_live_count > 0u) {
        for (A11yNodeProvider *it = live_head; it != nullptr; it = it->next_) {
            if (!it->indexed_ && !it->disconnected_ && !it->is_root_ &&
                it->id_.node.id == id.node.id && (id.sub_id == 0u || it->id_.sub_id == id.sub_id)) {
                push_dying(it);
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);

    for (uint32_t i = 0u; i < count; ++i) {
        if (g_uia.DisconnectProvider != nullptr) {
            (void)g_uia.DisconnectProvider(static_cast<IRawElementProviderSimple *>(list[i]));
        }
        list[i]->Release();
    }
    if (list != stack_list) free(list);
}

/* ---- Incremental Semantic Observer -> UIA Events (RFC-0017 §3 & §4.2 #7) ------------------------ */

static void a11y_semantic_observer_cb(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    A11yBridgeCore *core = static_cast<A11yBridgeCore *>(user);
    if (core == nullptr || events == nullptr || count == 0u) return;
    if (core->detached || GetCurrentThreadId() != core->owner_thread_id) return;

    LnvSemanticId root = lnv_ui_semantic_root(ui);
    bool raise = core->should_raise_events();

    for (uint32_t i = 0u; i < count; ++i) {
        const LnvSemanticEvent &ev = events[i];
        if (ev.kind == LNV_SEM_EVENT_NODE_DESTROYED) {
            core->disconnect_matching_node(ev.id);
            continue;
        }
        if (!raise) continue;
        /* Clearing focus must not emit AutomationFocusChangedEvent on the root window (36#11). */
        if (ev.kind == LNV_SEM_EVENT_FOCUS_CHANGED && ev.id.node.id == 0u) continue;

        bool is_r = (ev.id.node.id == 0u || (ev.id.node.id == root.node.id && ev.id.sub_id == 0u));
        LnvSemanticId target = is_r ? root : ev.id;
        A11yNodeProvider *prov = core->find_or_create_sem(target, is_r);
        if (prov == nullptr) continue;
        IRawElementProviderSimple *simple = static_cast<IRawElementProviderSimple *>(prov);

        switch (ev.kind) {
        case LNV_SEM_EVENT_FOCUS_CHANGED:
            {
                AcquireSRWLockShared(&core->lock);
                void (*fhook)(void *, LnvSemanticId, bool) = core->focus_event_hook_for_test;
                void *fuser = core->focus_event_hook_user_for_test;
                ReleaseSRWLockShared(&core->lock);
                if (fhook != nullptr) fhook(fuser, target, is_r);
            }
            if (g_uia.RaiseAutomationEvent != nullptr) {
                (void)g_uia.RaiseAutomationEvent(simple, UIA_AutomationFocusChangedEventId);
            }
            break;
        case LNV_SEM_EVENT_VALUE_CHANGED:
            if (g_uia.RaiseAutomationPropertyChangedEvent != nullptr) {
                LnvSemanticInfo info = lnv_semantic_info_init();
                if (lnv_ui_semantic_info(ui, target, &info) == LNV_OK) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    if (info.base.role == LNV_ROLE_SLIDER || info.base.role == LNV_ROLE_PROGRESS ||
                        info.base.role == LNV_ROLE_SPLITTER || info.base.role == LNV_ROLE_SPIN_BUTTON) {
                        v_new.vt = VT_R8;
                        v_new.dblVal = isnan(info.base.value) ? 0.0 : static_cast<double>(info.base.value);
                        (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_RangeValueValuePropertyId, v_old,
                                                                        v_new);
                    } else if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u) {
                        BSTR bs = utf8_to_bstr(info.base.value_text != nullptr ? info.base.value_text : "");
                        if (bs != nullptr) {
                            v_new.vt = VT_BSTR;
                            v_new.bstrVal = bs;
                            (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_ValueValuePropertyId, v_old,
                                                                            v_new);
                            VariantClear(&v_new);
                        }
                    }
                }
            }
            break;
        case LNV_SEM_EVENT_STATE_CHANGED:
            if (g_uia.RaiseAutomationPropertyChangedEvent != nullptr) {
                uint32_t diff = ev.old_states ^ ev.new_states;
                if ((diff & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_MIXED)) != 0u) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    v_old.vt = VT_I4;
                    v_old.lVal = (ev.old_states & LNV_SEM_STATE_MIXED)
                                     ? ToggleState_Indeterminate
                                     : ((ev.old_states & LNV_SEM_STATE_CHECKED) ? ToggleState_On : ToggleState_Off);
                    v_new.vt = VT_I4;
                    v_new.lVal = (ev.new_states & LNV_SEM_STATE_MIXED)
                                     ? ToggleState_Indeterminate
                                     : ((ev.new_states & LNV_SEM_STATE_CHECKED) ? ToggleState_On : ToggleState_Off);
                    (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_ToggleToggleStatePropertyId, v_old,
                                                                    v_new);
                }
                if ((diff & LNV_SEM_STATE_SELECTED) != 0u) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    v_old.vt = VT_BOOL;
                    v_old.boolVal = (ev.old_states & LNV_SEM_STATE_SELECTED) ? VARIANT_TRUE : VARIANT_FALSE;
                    v_new.vt = VT_BOOL;
                    v_new.boolVal = (ev.new_states & LNV_SEM_STATE_SELECTED) ? VARIANT_TRUE : VARIANT_FALSE;
                    (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_SelectionItemIsSelectedPropertyId,
                                                                    v_old, v_new);
                }
                if ((diff & LNV_SEM_STATE_EXPANDED) != 0u) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    v_old.vt = VT_I4;
                    v_old.lVal = (ev.old_states & LNV_SEM_STATE_EXPANDED) ? ExpandCollapseState_Expanded
                                                                          : ExpandCollapseState_Collapsed;
                    v_new.vt = VT_I4;
                    v_new.lVal = (ev.new_states & LNV_SEM_STATE_EXPANDED) ? ExpandCollapseState_Expanded
                                                                          : ExpandCollapseState_Collapsed;
                    (void)g_uia.RaiseAutomationPropertyChangedEvent(
                        simple, UIA_ExpandCollapseExpandCollapseStatePropertyId, v_old, v_new);
                }
                if ((diff & LNV_SEM_STATE_DISABLED) != 0u) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    v_old.vt = VT_BOOL;
                    v_old.boolVal = (ev.old_states & LNV_SEM_STATE_DISABLED) ? VARIANT_FALSE : VARIANT_TRUE;
                    v_new.vt = VT_BOOL;
                    v_new.boolVal = (ev.new_states & LNV_SEM_STATE_DISABLED) ? VARIANT_FALSE : VARIANT_TRUE;
                    (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_IsEnabledPropertyId, v_old, v_new);
                }
            }
            break;
        case LNV_SEM_EVENT_NAME_CHANGED:
            if (g_uia.RaiseAutomationPropertyChangedEvent != nullptr) {
                LnvSemanticInfo info = lnv_semantic_info_init();
                if (lnv_ui_semantic_info(ui, target, &info) == LNV_OK) {
                    VARIANT v_old, v_new;
                    VariantInit(&v_old);
                    VariantInit(&v_new);
                    BSTR bs = utf8_to_bstr(info.base.name != nullptr ? info.base.name : "");
                    if (bs != nullptr) {
                        v_new.vt = VT_BSTR;
                        v_new.bstrVal = bs;
                        (void)g_uia.RaiseAutomationPropertyChangedEvent(simple, UIA_NamePropertyId, v_old, v_new);
                        VariantClear(&v_new);
                    }
                }
            }
            break;
        case LNV_SEM_EVENT_STRUCTURE_CHANGED:
            if (g_uia.RaiseStructureChangedEvent != nullptr) {
                int rtid[4] = {UiaAppendRuntimeId, static_cast<int>(target.node.id & 0xFFFFFFFFu),
                               static_cast<int>(target.node.id >> 32), static_cast<int>(target.sub_id)};
                (void)g_uia.RaiseStructureChangedEvent(simple, StructureChangeType_ChildrenInvalidated, rtid, 4);
            }
            break;
        case LNV_SEM_EVENT_TEXT_SEL_CHANGED:
            if (g_uia.RaiseAutomationEvent != nullptr) {
                (void)g_uia.RaiseAutomationEvent(simple, UIA_Text_TextSelectionChangedEventId);
            }
            break;
        case LNV_SEM_EVENT_LIVE_REGION: {
            /* Defense-in-depth: never raise live-region announcements for password fields (36#3). */
            LnvSemanticInfo live_info = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, target, &live_info) == LNV_OK &&
                (live_info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
                break;
            }
            AcquireSRWLockShared(&core->lock);
            void (*notif_hook)(void *, const char *) = core->notification_hook_for_test;
            void *notif_hook_user = core->notification_hook_user_for_test;
            ReleaseSRWLockShared(&core->lock);
            if (notif_hook != nullptr) notif_hook(notif_hook_user, ev.announcement);
            if (ev.announcement != nullptr && ev.announcement[0] != '\0' && g_uia.RaiseNotificationEvent != nullptr) {
                BSTR msg = utf8_to_bstr(ev.announcement);
                BSTR act = SysAllocString(L"LunivectLiveRegion");
                if (msg != nullptr && act != nullptr) {
                    NotificationProcessing proc = (ev.live_region == LNV_LIVE_ASSERTIVE)
                                                      ? NotificationProcessing_ImportantMostRecent
                                                      : NotificationProcessing_CurrentThenMostRecent;
                    (void)g_uia.RaiseNotificationEvent(simple, NotificationKind_Other, proc, msg, act);
                }
                if (msg != nullptr) SysFreeString(msg);
                if (act != nullptr) SysFreeString(act);
            } else if (g_uia.RaiseAutomationEvent != nullptr) {
                (void)g_uia.RaiseAutomationEvent(simple, UIA_LiveRegionChangedEventId);
            }
            break;
        }
        default:
            break;
        }
        prov->Release();
    }
}

} /* anonymous namespace */

struct LnvA11yWin32Bridge {
    A11yBridgeCore   *core;
    A11yNodeProvider *root_provider;
    LnvUi            *ui;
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
    core->client_active = false;

    /* Subscribe to incremental semantic delta events (RFC-0017 §3). This is the first call into the
     * UI, and it fails with LNV_ERR_WRONG_THREAD off the UI's owner thread. */
    LnvResult r = lnv_ui_set_semantic_observer(ui, a11y_semantic_observer_cb, core);
    if (r != LNV_OK) {
        core->release();
        if (owns_sta) CoUninitialize();
        return r;
    }

    A11yNodeProvider *root = new (std::nothrow) A11yNodeProvider(core, lnv_ui_semantic_root(ui), true);
    if (root == nullptr) {
        (void)lnv_ui_set_semantic_observer(ui, NULL, NULL);
        core->release();
        if (owns_sta) CoUninitialize();
        return LNV_ERR_OUT_OF_MEMORY;
    }

    LnvA11yWin32Bridge *bridge = new (std::nothrow) LnvA11yWin32Bridge();
    if (bridge == nullptr) {
        (void)lnv_ui_set_semantic_observer(ui, NULL, NULL);
        root->disconnected_ = true;
        root->Release();
        core->release();
        if (owns_sta) CoUninitialize();
        return LNV_ERR_OUT_OF_MEMORY;
    }
    bridge->core = core;
    bridge->root_provider = root;
    bridge->ui = ui;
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
    bridge->core->client_active = true;
    return static_cast<intptr_t>(g_uia.ReturnRawElementProvider(
        bridge->core->hwnd, static_cast<WPARAM>(wparam), static_cast<LPARAM>(lparam),
        static_cast<IRawElementProviderSimple *>(bridge->root_provider)));
}

void lnv_a11y_win32_destroy(LnvA11yWin32Bridge *bridge)
{
    if (bridge == NULL) return;
    /* RFC-0017 §4.2 #6 step 1: detach semantic observer before releasing any provider. */
    if (bridge->ui != NULL) {
        (void)lnv_ui_set_semantic_observer(bridge->ui, NULL, NULL);
        bridge->ui = NULL;
    }

    A11yBridgeCore *core = bridge->core;
    if (core != nullptr) {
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
                    core->index_remove_locked(it);
                    if (it->try_add_ref()) snapshot[count++] = it; /* else being destroyed by its releaser */
                }
            } else {
                for (A11yNodeProvider *it = core->live_head; it != nullptr; it = it->next_) {
                    it->disconnected_ = true;
                    core->index_remove_locked(it);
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
    bridge->core->client_active = true;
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

void lnv_a11y_win32_set_release_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                               void (*fn)(void *user, IRawElementProviderFragment *dying),
                                               void *user)
{
    if (bridge == NULL || bridge->core == NULL) return;
    AcquireSRWLockExclusive(&bridge->core->lock);
    bridge->core->release_hook_for_test = fn;
    bridge->core->release_hook_user_for_test = fn != NULL ? user : NULL;
    ReleaseSRWLockExclusive(&bridge->core->lock);
}

void lnv_a11y_win32_set_notification_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                                    void (*fn)(void *user, const char *announcement),
                                                    void *user)
{
    if (bridge == NULL || bridge->core == NULL) return;
    AcquireSRWLockExclusive(&bridge->core->lock);
    bridge->core->notification_hook_for_test = fn;
    bridge->core->notification_hook_user_for_test = fn != NULL ? user : NULL;
    ReleaseSRWLockExclusive(&bridge->core->lock);
}

void lnv_a11y_win32_set_focus_event_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                                   void (*fn)(void *user, LnvSemanticId target, bool is_root),
                                                   void *user)
{
    if (bridge == NULL || bridge->core == NULL) return;
    AcquireSRWLockExclusive(&bridge->core->lock);
    bridge->core->focus_event_hook_for_test = fn;
    bridge->core->focus_event_hook_user_for_test = fn != NULL ? user : NULL;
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
