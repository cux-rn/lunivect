/*
 * Lunivect App - VoiceOver, Voice Control and Full Keyboard Access on macOS (RFC-0059 §3). Manual reference counting (ADR-0012).
 *
 * What there is, in which order and what has become of it is in a11y_tree.c; here that gets the names AppKit has for it. The window and
 * its view are SDL's: what the system asks of the view is answered by three methods that are added to its class, and one is added to the
 * class of the window: while somebody types, SDL gives the keys to a view of its own, and the system would ask only that one.
 * SPDX-License-Identifier: MIT
 */
#include "a11y_bridge.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#include "a11y_macos_test.h"
#include "a11y_tree.h"

#import <AppKit/AppKit.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <math.h>
#include <string.h>

/* Of the UI, for the bridges in App (declared here as in app.c). */
LNV_EXTERN_C_BEGIN
const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id);
LNV_EXTERN_C_END

/* The number for a value with which something is neither on nor off. */
#define AM_MIXED_ 2
#define AM_LINES_ 100000u

/* A place where the reader stops. The system may keep it for longer than what it stands for lives: then `bridge` is NULL. */
@interface LnvAxElement_ : NSAccessibilityElement {
@public
    LnvA11yBridge_ *_bridge;
    uint32_t _number;
    uint32_t _holder;                  /* the number of the list that it is in; 0 = none */
    uint32_t _read;                    /* when: LnvA11yBridge_.when */
    NSString *_name, *_text, *_help;
    NSRect _box;                       /* in the UI */
    uint32_t _can, _states;            /* LNV_SEM_ACTION_*, LNV_SEM_STATE_* */
    LnvSemanticFlags _flags;
    LnvSemanticRole _kind;
    uint32_t _level, _place, _places;
    double _now, _low, _high;          /* NaN: none */
    uint32_t _from, _till;             /* what is selected in the text, in bytes */
    bool _selects;
}
@end

/* A list, a table or a tree: the reader goes into it and out of it again. */
@interface LnvAxGroup_ : NSAccessibilityElement {
@public
    LnvA11yBridge_ *_bridge;
    uint32_t _number;
    bool _tree;
    NSRect _box;                       /* in the UI */
    NSString *_name;
    NSMutableArray *_in;
}
@end

/* Only where the class of the view answers by itself already: it lies over the view, and neither the mouse nor anybody else sees it. */
@interface LnvAxView_ : NSView
@end

struct LnvA11yBridge_ {
    const LnvAllocator *allocator;
    LnvUi *ui;
    NSView *view;                      /* where the UI is drawn; not retained */
    NSView *asked_view;                /* what the system asks; retained */
    NSWindow *asked_window;            /* NULL: it is of a class that is not for us to change; retained */
    LnvA11yHost_ host;
    LnvA11yTree_ tree;
    bool asked;                        /* somebody has: there is a tree */
    bool held;                         /* the UI is being updated */
    uint32_t when;                     /* what has been read before this is old */
    NSArray *given;                    /* the last answer */
    uint32_t given_pass;               /* LnvA11yTree_.pass it is from */
    uint32_t focused;                  /* the last one that was told to have the keys */
    LnvA11yNotes_ changed;
    int64_t progress_ns;               /* that a progress bar has been told of */
};

static void am_post_(id of, NSString *what, NSDictionary *with)
{
    if (with != nil) NSAccessibilityPostNotificationWithUserInfo(of, what, with);
    else NSAccessibilityPostNotification(of, what);
}
static LnvA11yMacPostFn_ g_am_post_ = am_post_;
void lnv_a11y_mac_set_post_(LnvA11yMacPostFn_ fn) { g_am_post_ = fn != NULL ? fn : am_post_; }

static NSString *am_string_(const char *utf8)
{
    NSString *s = utf8 != NULL ? [NSString stringWithUTF8String:utf8] : nil;
    return s != nil ? s : @"";
}

static void am_set_(NSString **where, NSString *s)
{
    if (*where == s) return;
    [*where release];
    *where = [s copy];
}

static void am_kick_(LnvA11yBridge_ *b)
{
    b->when += 1u;
    if (b->host.kick != NULL) b->host.kick(b->host.user);
}

/* ==== One of them ============================================================================= */

/* Read it again, once in a frame. While the UI is being updated, and when what it was is gone: what was read last. */
static void am_read_(LnvAxElement_ *e)
{
    LnvA11yBridge_ *b = e->_bridge;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId id;
    LnvStrBuf text;
    LnvA11yNode_ n;
    if (b == NULL || b->held || e->_read == b->when) return;
    id = lnv_a11y_id_(&b->tree.ids, e->_number);
    lnv_strbuf_init(&text, b->allocator);
    if (lnv_a11y_read_(b->ui, id, &text, &n) == LNV_OK) {
        e->_read = b->when;
        e->_kind = n.role;
        e->_can = n.actions;
        e->_states = n.states;
        e->_flags = n.flags;
        e->_level = n.level;
        e->_place = n.place;
        e->_places = n.places;
        e->_box = NSMakeRect(n.bounds.x, n.bounds.y, n.bounds.w, n.bounds.h);
        am_set_(&e->_name, am_string_(n.name));
        am_set_(&e->_text, am_string_(n.value));
        am_set_(&e->_help, am_string_(n.hint));
        e->_now = e->_low = e->_high = (double)NAN;
        e->_selects = false;
        if (lnv_ui_semantic_info(b->ui, id, &info) == LNV_OK) {
            e->_now = (double)info.base.value;
            e->_low = (double)info.base.min_value;
            e->_high = (double)info.base.max_value;
            e->_selects = info.has_text_selection && (info.flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u;
            e->_from = info.text_sel_start < info.text_sel_end ? info.text_sel_start : info.text_sel_end;
            e->_till = info.text_sel_start < info.text_sel_end ? info.text_sel_end : info.text_sel_start;
        }
    }
    lnv_strbuf_destroy(&text);
}

/* The handlers of the application run inside of it: after it the window may be gone, and the bridge with it. */
static BOOL am_do_(LnvAxElement_ *e, uint32_t action, const LnvValue *arg)
{
    LnvA11yBridge_ *b = e->_bridge;
    if (b == NULL || b->held) return NO;
    am_read_(e);
    if ((e->_can & action) == 0u || (e->_states & LNV_SEM_STATE_DISABLED) != 0u) return NO;
    [[e retain] autorelease];
    if (lnv_ui_semantic_action_ex(b->ui, lnv_a11y_id_(&b->tree.ids, e->_number), action, arg) != LNV_OK) return NO;
    if (e->_bridge != NULL) am_kick_(e->_bridge);
    return YES;
}

static bool am_is_text_(const LnvAxElement_ *e) { return e->_kind == LNV_ROLE_TEXT_FIELD || e->_kind == LNV_ROLE_TEXT_AREA; }
static bool am_is_toggle_button_(const LnvAxElement_ *e)
{
    return e->_kind == LNV_ROLE_BUTTON &&
           ((e->_flags & LNV_SEM_FLAG_CHECKABLE) != 0u ||
            (e->_states & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_MIXED)) != 0u);
}
static bool am_is_onoff_(const LnvAxElement_ *e)
{
    return e->_kind == LNV_ROLE_CHECKBOX || e->_kind == LNV_ROLE_SWITCH || e->_kind == LNV_ROLE_RADIO ||
           e->_kind == LNV_ROLE_TAB || am_is_toggle_button_(e);
}
static bool am_is_range_(const LnvAxElement_ *e)
{
    return e->_kind == LNV_ROLE_SLIDER || e->_kind == LNV_ROLE_SPIN_BUTTON || e->_kind == LNV_ROLE_PROGRESS;
}
static bool am_is_heading_(const LnvAxElement_ *e) { return e->_level != 0u && e->_kind == LNV_ROLE_TEXT; }

/* What AppKit calls a text by itself says it as its value, and has no label. */
static bool am_is_plain_(const LnvAxElement_ *e)
{
    return (e->_kind == LNV_ROLE_TEXT && e->_level == 0u) || e->_kind == LNV_ROLE_LIST_ITEM || e->_kind == LNV_ROLE_TABLE_ROW ||
           e->_kind == LNV_ROLE_TABLE_CELL || e->_kind == LNV_ROLE_TOAST ||
           (e->_kind == LNV_ROLE_TABLE_HEADER && (e->_can & LNV_SEM_ACTION_CLICK) == 0u);
}

static NSAccessibilityRole am_role_(const LnvAxElement_ *e)
{
    if (am_is_heading_(e)) return @"AXHeading";                               /* AppKit has a name for it only since macOS 26 */
    if (am_is_plain_(e)) return NSAccessibilityStaticTextRole;
    switch (e->_kind) {
    case LNV_ROLE_BUTTON: return am_is_toggle_button_(e) ? NSAccessibilityCheckBoxRole : NSAccessibilityButtonRole;
    case LNV_ROLE_TABLE_HEADER: return NSAccessibilityButtonRole;
    case LNV_ROLE_CHECKBOX: case LNV_ROLE_SWITCH: return NSAccessibilityCheckBoxRole;
    case LNV_ROLE_RADIO: case LNV_ROLE_TAB: return NSAccessibilityRadioButtonRole;
    case LNV_ROLE_SLIDER: return NSAccessibilitySliderRole;
    case LNV_ROLE_SPIN_BUTTON: return NSAccessibilityIncrementorRole;
    case LNV_ROLE_PROGRESS: return NSAccessibilityProgressIndicatorRole;
    case LNV_ROLE_TEXT_FIELD: return NSAccessibilityTextFieldRole;
    case LNV_ROLE_TEXT_AREA: return NSAccessibilityTextAreaRole;
    case LNV_ROLE_LINK: return NSAccessibilityLinkRole;
    case LNV_ROLE_IMAGE: case LNV_ROLE_CANVAS: case LNV_ROLE_GRAPH: return NSAccessibilityImageRole;
    case LNV_ROLE_MENU_ITEM: return NSAccessibilityMenuItemRole;
    case LNV_ROLE_COMBO_BOX: return NSAccessibilityPopUpButtonRole;
    case LNV_ROLE_TREE_ITEM: return NSAccessibilityRowRole;
    default: return NSAccessibilityGroupRole;
    }
}

/* From the corner of the UI to the screen, whose corner is at the bottom. */
static NSRect am_on_screen_(const LnvA11yBridge_ *b, NSRect r)
{
    NSView *v = b != NULL ? b->view : nil;
    if (v == nil || v.window == nil) return NSZeroRect;
    if (!v.flipped) r.origin.y = v.bounds.size.height - r.origin.y - r.size.height;
    return [v.window convertRectToScreen:[v convertRect:r toView:nil]];
}

static LnvVec2 am_in_ui_(const LnvA11yBridge_ *b, NSPoint at)
{
    NSView *v = b->view;
    at = [v convertPoint:[v.window convertPointFromScreen:at] fromView:nil];
    if (!v.flipped) at.y = v.bounds.size.height - at.y;
    return lnv_vec2((float)at.x, (float)at.y);
}

/* Offsets of the UI are bytes of UTF-8, those of AppKit are units of UTF-16. */
static NSUInteger am_units_(NSString *s, uint32_t bytes)
{
    const char *utf8 = s.UTF8String;
    NSUInteger units = 0u;
    uint32_t i;
    for (i = 0u; utf8 != NULL && i < bytes && utf8[i] != '\0'; ++i) {
        const uint8_t c = (uint8_t)utf8[i];
        if ((c & 0xC0u) != 0x80u) units += c >= 0xF0u ? 2u : 1u;
    }
    return units;
}
static uint32_t am_bytes_(NSString *s, NSUInteger units)
{
    const char *utf8 = s.UTF8String;
    NSUInteger seen = 0u;
    uint32_t i;
    if (utf8 == NULL) return 0u;
    for (i = 0u; utf8[i] != '\0'; ++i) {
        const uint8_t c = (uint8_t)utf8[i];
        if ((c & 0xC0u) == 0x80u) continue;
        if (seen >= units) break;
        seen += c >= 0xF0u ? 2u : 1u;
    }
    return i;
}
static NSRange am_within_(NSRange r, NSUInteger length)
{
    if (r.location > length) r.location = length;
    if (r.length > length - r.location) r.length = length - r.location;
    return r;
}

/* The line as it is seen that `byte` is in; false: there is none. */
static bool am_line_(const LnvAxElement_ *e, uint32_t byte, uint32_t *out_from, uint32_t *out_till)
{
    const LnvA11yBridge_ *b = e->_bridge;
    return b != NULL && !b->held &&
           lnv_ui_semantic_text_unit_range(b->ui, lnv_a11y_id_(&b->tree.ids, e->_number), 0u, byte, out_from, out_till) == LNV_OK;
}

@implementation LnvAxElement_
- (void)dealloc
{
    [_name release];
    [_text release];
    [_help release];
    [super dealloc];
}
- (BOOL)isAccessibilityElement { return _bridge != NULL; }
- (id)accessibilityParent
{
    LnvA11yBridge_ *b = _bridge;
    void **at = b != NULL && _holder != 0u ? lnv_a11y_object_(&b->tree.ids, _holder) : NULL;
    if (b == NULL) return nil;
    if (at != NULL && *at != NULL && [(id)*at isKindOfClass:[LnvAxGroup_ class]]) return (id)*at;
    return NSAccessibilityUnignoredAncestor(b->asked_view);
}
- (id)accessibilityWindow { return _bridge != NULL ? _bridge->view.window : nil; }
- (id)accessibilityTopLevelUIElement { return _bridge != NULL ? _bridge->view.window : nil; }
- (NSArray *)accessibilityChildren { return @[]; }
- (NSRect)accessibilityFrame { am_read_(self); return am_on_screen_(_bridge, _box); }
- (NSAccessibilityRole)accessibilityRole { am_read_(self); return am_role_(self); }
- (NSAccessibilitySubrole)accessibilitySubrole
{
    am_read_(self);
    if (_kind == LNV_ROLE_SWITCH) return NSAccessibilitySwitchSubrole;
    if (am_is_toggle_button_(self)) return NSAccessibilityToggleSubrole;
    if (_kind == LNV_ROLE_TAB) return NSAccessibilityTabButtonSubrole;
    if (_kind == LNV_ROLE_TREE_ITEM) return NSAccessibilityOutlineRowSubrole;
    return (_flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u ? NSAccessibilitySecureTextFieldSubrole : nil;
}
- (NSString *)accessibilityRoleDescription { return NSAccessibilityRoleDescription(self.accessibilityRole, self.accessibilitySubrole); }
- (NSString *)accessibilityLabel { am_read_(self); return am_is_plain_(self) ? nil : [[_name retain] autorelease]; }
- (NSString *)accessibilityHelp { am_read_(self); return _help.length != 0u ? [[_help retain] autorelease] : nil; }
- (BOOL)isAccessibilityEnabled { am_read_(self); return (_states & LNV_SEM_STATE_DISABLED) == 0u; }
- (BOOL)isAccessibilityFocused { am_read_(self); return (_states & LNV_SEM_STATE_FOCUSED) != 0u; }
- (void)setAccessibilityFocused:(BOOL)on { if (on) (void)am_do_(self, LNV_SEM_ACTION_FOCUS, NULL); }
- (BOOL)isAccessibilitySelected { am_read_(self); return (_states & LNV_SEM_STATE_SELECTED) != 0u; }
- (void)setAccessibilitySelected:(BOOL)on { (void)am_do_(self, on ? LNV_SEM_ACTION_SELECT : LNV_SEM_ACTION_DESELECT, NULL); }

- (id)accessibilityValue
{
    am_read_(self);
    if (am_is_onoff_(self)) {
        const uint32_t on = _kind == LNV_ROLE_TAB ? LNV_SEM_STATE_SELECTED : LNV_SEM_STATE_CHECKED;
        return (_states & LNV_SEM_STATE_MIXED) != 0u ? @(AM_MIXED_) : (_states & on) != 0u ? @1 : @0;
    }
    if (am_is_heading_(self)) return @(_level);
    if (am_is_range_(self) && isfinite(_now)) return @(_now);
    if (am_is_plain_(self) && _text.length != 0u) return [NSString stringWithFormat:@"%@, %@", _name, _text];
    if (am_is_plain_(self)) return [[_name retain] autorelease];
    return am_is_text_(self) || _text.length != 0u ? [[_text retain] autorelease] : nil;
}
- (void)setAccessibilityValue:(id)value
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    am_read_(self);
    if ([value isKindOfClass:[NSString class]] && am_is_text_(self)) {
        const char *utf8 = [(NSString *)value UTF8String];
        if (utf8 == NULL) return;
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = utf8;
        v.u.str.len = strlen(utf8);
        (void)am_do_(self, LNV_SEM_ACTION_SET_VALUE, &v);
    } else if ([value isKindOfClass:[NSNumber class]] && am_is_range_(self)) {
        v.type = LNV_VALUE_FLOAT;
        v.u.f = [(NSNumber *)value floatValue];
        (void)am_do_(self, LNV_SEM_ACTION_SET_VALUE, &v);
    }
}
- (NSString *)accessibilityValueDescription { am_read_(self); return am_is_range_(self) && _text.length != 0u ? [[_text retain] autorelease] : nil; }
- (id)accessibilityMinValue { am_read_(self); return isfinite(_low) ? @(_low) : nil; }
- (id)accessibilityMaxValue { am_read_(self); return isfinite(_high) ? @(_high) : nil; }
- (NSString *)accessibilityPlaceholderValue { return nil; }
- (NSInteger)accessibilityIndex { am_read_(self); return _place != 0u ? (NSInteger)_place - 1 : NSNotFound; }

- (BOOL)isAccessibilityExpanded { am_read_(self); return (_can & LNV_SEM_ACTION_COLLAPSE) != 0u; }
- (void)setAccessibilityExpanded:(BOOL)on { (void)am_do_(self, on ? LNV_SEM_ACTION_EXPAND : LNV_SEM_ACTION_COLLAPSE, NULL); }
- (BOOL)isAccessibilityDisclosed { return self.accessibilityExpanded; }
- (void)setAccessibilityDisclosed:(BOOL)on { self.accessibilityExpanded = on; }
- (NSInteger)accessibilityDisclosureLevel { am_read_(self); return _level != 0u ? (NSInteger)_level - 1 : 0; }

- (BOOL)accessibilityPerformPress
{
    am_read_(self);
    if (am_is_text_(self)) return am_do_(self, LNV_SEM_ACTION_FOCUS, NULL);
    if ((_can & LNV_SEM_ACTION_CLICK) != 0u) return am_do_(self, LNV_SEM_ACTION_CLICK, NULL);
    if ((_can & LNV_SEM_ACTION_SELECT) != 0u) return am_do_(self, LNV_SEM_ACTION_SELECT, NULL);
    return am_do_(self, (_can & LNV_SEM_ACTION_EXPAND) != 0u ? LNV_SEM_ACTION_EXPAND : LNV_SEM_ACTION_COLLAPSE, NULL);
}
- (BOOL)accessibilityPerformIncrement { return am_do_(self, LNV_SEM_ACTION_INCREMENT, NULL); }
- (BOOL)accessibilityPerformDecrement { return am_do_(self, LNV_SEM_ACTION_DECREMENT, NULL); }
- (BOOL)accessibilityPerformCancel { return _bridge != NULL && _bridge->host.back != NULL && _bridge->host.back(_bridge->host.user) ? YES : NO; }

- (BOOL)lnvMoveUp { return am_do_(self, LNV_SEM_ACTION_MOVE_BACKWARD, NULL); }
- (BOOL)lnvMoveDown { return am_do_(self, LNV_SEM_ACTION_MOVE_FORWARD, NULL); }
/* Shown as "Actions available". The system has no action of its own for these two. */
- (NSArray<NSAccessibilityCustomAction *> *)accessibilityCustomActions
{
    const struct { uint32_t action; LnvUiStringId name; SEL what; } all[2] = {
        {LNV_SEM_ACTION_MOVE_BACKWARD, LNV_UI_STR_MOVE_UP, @selector(lnvMoveUp)},
        {LNV_SEM_ACTION_MOVE_FORWARD, LNV_UI_STR_MOVE_DOWN, @selector(lnvMoveDown)},
    };
    NSMutableArray<NSAccessibilityCustomAction *> *out = [NSMutableArray arrayWithCapacity:2u];
    size_t i;
    am_read_(self);
    if (_bridge == NULL || (_states & LNV_SEM_STATE_DISABLED) != 0u) return out;
    for (i = 0u; i < 2u; ++i) {
        NSAccessibilityCustomAction *a;
        if ((_can & all[i].action) == 0u) continue;
        a = [[NSAccessibilityCustomAction alloc] initWithName:am_string_(lnv_ui_get_builtin_str_(_bridge->ui, all[i].name)) target:self selector:all[i].what];
        [out addObject:a];
        [a release];
    }
    return out;
}

/* ---- The text of a field ---- */

- (NSInteger)accessibilityNumberOfCharacters { am_read_(self); return (NSInteger)_text.length; }
- (NSRange)accessibilityVisibleCharacterRange { am_read_(self); return NSMakeRange(0u, _text.length); }
- (NSRange)accessibilitySelectedTextRange
{
    NSUInteger from;
    am_read_(self);
    if (!_selects) return NSMakeRange(0u, 0u);
    from = am_units_(_text, _from);
    return NSMakeRange(from, am_units_(_text, _till) - from);
}
- (NSString *)accessibilitySelectedText { return [self accessibilityStringForRange:self.accessibilitySelectedTextRange]; }
- (NSString *)accessibilityStringForRange:(NSRange)range
{
    am_read_(self);
    return _text != nil ? [_text substringWithRange:am_within_(range, _text.length)] : @"";
}
- (NSAttributedString *)accessibilityAttributedStringForRange:(NSRange)range
{
    return [[[NSAttributedString alloc] initWithString:[self accessibilityStringForRange:range]] autorelease];
}
- (NSInteger)accessibilityLineForIndex:(NSInteger)index
{
    uint32_t at, end, from = 0u, till = 0u, line = 0u, next = 0u;
    am_read_(self);
    at = am_bytes_(_text, index > 0 ? (NSUInteger)index : 0u);
    end = [_text hasSuffix:@"\n"] ? UINT32_MAX : am_bytes_(_text, _text.length);      /* behind the last letter is still the last line */
    while (line < AM_LINES_ && am_line_(self, next, &from, &till) && till > next && till <= at && till < end) {
        next = till;
        line += 1u;
    }
    return (NSInteger)line;
}
- (NSInteger)accessibilityInsertionPointLineNumber { return [self accessibilityLineForIndex:(NSInteger)self.accessibilitySelectedTextRange.location]; }
- (NSRange)accessibilityRangeForLine:(NSInteger)line
{
    uint32_t from = 0u, till = 0u, next = 0u;
    NSInteger i;
    NSUInteger first;
    am_read_(self);
    for (i = 0; i <= line && i < (NSInteger)AM_LINES_; ++i) {
        if (!am_line_(self, next, &from, &till) || (i != 0 && till <= next)) return NSMakeRange(_text.length, 0u);
        next = till;
    }
    first = am_units_(_text, from);
    return NSMakeRange(first, am_units_(_text, till) - first);
}
- (NSRect)accessibilityFrameForRange:(NSRange)range
{
    LnvA11yBridge_ *b = _bridge;
    LnvRect lines[64], all;
    uint32_t n = 0u, i;
    am_read_(self);
    range = am_within_(range, _text.length);
    if (b == NULL || b->held ||
        lnv_ui_semantic_text_rects(b->ui, lnv_a11y_id_(&b->tree.ids, _number), am_bytes_(_text, range.location), am_bytes_(_text, NSMaxRange(range)), lines,
                                   (uint32_t)LNV_ARRAY_COUNT(lines), &n) != LNV_OK || n == 0u) {
        return NSZeroRect;
    }
    all = lines[0];
    for (i = 1u; i < n && i < LNV_ARRAY_COUNT(lines); ++i) all = lnv_rect_union(all, lines[i]);
    return am_on_screen_(b, NSMakeRect(all.x, all.y, all.w, all.h));
}
- (NSRange)accessibilityRangeForPosition:(NSPoint)at
{
    LnvA11yBridge_ *b = _bridge;
    uint32_t byte = 0u;
    NSUInteger first;
    am_read_(self);
    if (b == NULL || b->held || b->view.window == nil ||
        lnv_ui_semantic_text_hit_test(b->ui, lnv_a11y_id_(&b->tree.ids, _number), am_in_ui_(b, at), &byte) != LNV_OK) {
        return NSMakeRange(0u, 0u);
    }
    first = am_units_(_text, byte);
    return first < _text.length ? [_text rangeOfComposedCharacterSequenceAtIndex:first] : NSMakeRange(first, 0u);
}

/* One class stands for everything, so this says which of the above are true of this one: otherwise a text would have a minimum. */
- (BOOL)isAccessibilitySelectorAllowed:(SEL)s
{
    static const char *const k_text[] = {"accessibilityNumberOfCharacters", "accessibilityVisibleCharacterRange", "accessibilitySelectedTextRange",
        "accessibilitySelectedText", "accessibilityStringForRange:", "accessibilityAttributedStringForRange:", "accessibilityLineForIndex:",
        "accessibilityInsertionPointLineNumber", "accessibilityRangeForLine:", "accessibilityFrameForRange:", "accessibilityRangeForPosition:"};
    const char *name = sel_getName(s);
    const uint32_t opens = LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    size_t i;
    am_read_(self);
    if (_bridge == NULL) return NO;
    for (i = 0u; i < LNV_ARRAY_COUNT(k_text); ++i) {
        if (strcmp(name, k_text[i]) == 0) return am_is_text_(self) && (_flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u ? YES : NO;
    }
    if (s == @selector(setAccessibilitySelectedTextRange:) || s == @selector(setAccessibilitySelectedText:) || s == @selector(accessibilityPlaceholderValue)) return NO;
    if (s == @selector(accessibilityPerformPress)) {
        return am_is_text_(self) ? (_can & LNV_SEM_ACTION_FOCUS) != 0u : (_can & (LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SELECT | opens)) != 0u;
    }
    if (s == @selector(accessibilityPerformIncrement)) return (_can & LNV_SEM_ACTION_INCREMENT) != 0u;
    if (s == @selector(accessibilityPerformDecrement)) return (_can & LNV_SEM_ACTION_DECREMENT) != 0u;
    if (s == @selector(setAccessibilityValue:)) return (_can & LNV_SEM_ACTION_SET_VALUE) != 0u && (am_is_text_(self) || am_is_range_(self));
    if (s == @selector(accessibilityMinValue) || s == @selector(accessibilityMaxValue) || s == @selector(accessibilityValueDescription)) return am_is_range_(self);
    if (s == @selector(setAccessibilityFocused:)) return (_can & LNV_SEM_ACTION_FOCUS) != 0u;
    if (s == @selector(isAccessibilitySelected)) return (_states & LNV_SEM_STATE_SELECTED) != 0u || (_can & LNV_SEM_ACTION_SELECT) != 0u;
    if (s == @selector(setAccessibilitySelected:)) return (_can & (LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_DESELECT)) != 0u;
    if (s == @selector(isAccessibilityExpanded) || s == @selector(setAccessibilityExpanded:)) return _kind != LNV_ROLE_TREE_ITEM && (_can & opens) != 0u;
    if (s == @selector(isAccessibilityDisclosed) || s == @selector(setAccessibilityDisclosed:)) return _kind == LNV_ROLE_TREE_ITEM && (_can & opens) != 0u;
    if (s == @selector(accessibilityDisclosureLevel)) return _kind == LNV_ROLE_TREE_ITEM;
    if (s == @selector(accessibilityIndex)) return _place != 0u;
    return [super isAccessibilitySelectorAllowed:s];
}
@end

@implementation LnvAxGroup_
- (void)dealloc
{
    [_name release];
    [_in release];
    [super dealloc];
}
- (BOOL)isAccessibilityElement { return _bridge != NULL; }
- (id)accessibilityParent { return _bridge != NULL ? NSAccessibilityUnignoredAncestor(_bridge->asked_view) : nil; }
- (id)accessibilityWindow { return _bridge != NULL ? _bridge->view.window : nil; }
- (id)accessibilityTopLevelUIElement { return _bridge != NULL ? _bridge->view.window : nil; }
- (NSAccessibilityRole)accessibilityRole { return _tree ? NSAccessibilityOutlineRole : NSAccessibilityListRole; }
- (NSString *)accessibilityRoleDescription { return NSAccessibilityRoleDescription(self.accessibilityRole, nil); }
- (NSString *)accessibilityLabel { return [[_name retain] autorelease]; }
- (NSArray *)accessibilityChildren { return [[_in copy] autorelease]; }
- (NSArray *)accessibilityVisibleChildren { return self.accessibilityChildren; }
- (NSArray *)accessibilityRows { return _tree ? self.accessibilityChildren : nil; }
- (NSArray *)accessibilitySelectedChildren
{
    NSMutableArray *out = [NSMutableArray array];
    for (LnvAxElement_ *e in self.accessibilityChildren) {
        if (e.accessibilitySelected) [out addObject:e];
    }
    return out;
}
- (NSArray *)accessibilitySelectedRows { return _tree ? self.accessibilitySelectedChildren : nil; }
- (NSRect)accessibilityFrame
{
    LnvA11yBridge_ *b = _bridge;
    if (b == NULL) return NSZeroRect;
    if (!b->held) {                                                          /* else where it was last */
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(b->ui, lnv_a11y_id_(&b->tree.ids, _number), &info) != LNV_OK) return NSZeroRect;
        _box = NSMakeRect(info.bounds_dip.x, info.bounds_dip.y, info.bounds_dip.w, info.bounds_dip.h);
    }
    return am_on_screen_(b, _box);
}
- (BOOL)isAccessibilitySelectorAllowed:(SEL)s
{
    if (s == @selector(accessibilityRows) || s == @selector(accessibilitySelectedRows)) return _tree;
    return [super isAccessibilitySelectorAllowed:s];
}
@end

/* ==== All of them ============================================================================= */

/* What it stood for is gone. The system may hold it still. */
static void am_drop_(void *object, void *user)
{
    NSAccessibilityElement *e = (NSAccessibilityElement *)object;
    LNV_UNUSED(user);
    if ([e isKindOfClass:[LnvAxElement_ class]]) {
        ((LnvAxElement_ *)e)->_bridge = NULL;
    } else {
        ((LnvAxGroup_ *)e)->_bridge = NULL;
        [((LnvAxGroup_ *)e)->_in removeAllObjects];
    }
    [e release];
}

/* Where the object of a number is kept, if it is one of these: a list with a name that has nothing in it is read itself. */
static void **am_kept_(LnvA11yBridge_ *b, uint32_t number, Class kind)
{
    void **at = lnv_a11y_object_(&b->tree.ids, number);
    if (at != NULL && *at != NULL && ![(id)*at isKindOfClass:kind]) {
        am_drop_(*at, NULL);
        *at = NULL;
    }
    return at;
}

static LnvAxElement_ *am_element_(LnvA11yBridge_ *b, uint32_t number)
{
    void **at = am_kept_(b, number, [LnvAxElement_ class]);
    if (at == NULL) return nil;
    if (*at == NULL) {
        LnvAxElement_ *e = [[LnvAxElement_ alloc] init];
        if (e == nil) return nil;
        e->_bridge = b;
        e->_number = number;
        e->_read = b->when - 1u;
        *at = e;
    }
    return (LnvAxElement_ *)*at;
}

static LnvAxGroup_ *am_group_(LnvA11yBridge_ *b, LnvSemanticId holder)
{
    const uint32_t number = lnv_a11y_number_(&b->tree.ids, holder);
    void **at = am_kept_(b, number, [LnvAxGroup_ class]);
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvAxGroup_ *g;
    if (at == NULL) return nil;
    if (*at == NULL) {
        g = [[LnvAxGroup_ alloc] init];
        if (g == nil) return nil;
        g->_bridge = b;
        g->_number = number;
        g->_in = [[NSMutableArray alloc] init];
        *at = g;
    }
    g = (LnvAxGroup_ *)*at;
    if (lnv_ui_semantic_info(b->ui, holder, &info) == LNV_OK) {
        g->_tree = info.base.role == LNV_ROLE_TREE;
        g->_box = NSMakeRect(info.bounds_dip.x, info.bounds_dip.y, info.bounds_dip.w, info.bounds_dip.h);
        am_set_(&g->_name, info.base.name != NULL && info.base.name[0] != '\0' ? am_string_(info.base.name) : nil);
    }
    return g;
}

/* It only takes notes: the UI is in the middle of an update. The system does not say where its cursor is, so whatever it has an object of
 * is told about when it changes; what nobody listens to costs a message. */
static void am_observe_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)user;
    uint32_t i;
    lnv_a11y_observe_(ui, events, count, &b->tree);
    for (i = 0u; i < count; ++i) {
        const LnvSemanticEventKind kind = events[i].kind;
        const uint32_t number = lnv_a11y_has_number_(&b->tree.ids, events[i].id);
        void **at = number != 0u ? lnv_a11y_object_(&b->tree.ids, number) : NULL;
        if (at == NULL || *at == NULL) continue;
        if (kind == LNV_SEM_EVENT_VALUE_CHANGED || kind == LNV_SEM_EVENT_STATE_CHANGED || kind == LNV_SEM_EVENT_NAME_CHANGED || kind == LNV_SEM_EVENT_TEXT_SEL_CHANGED) {
            lnv_a11y_note_(&b->changed, number, kind, b->focused, b->tree.cursor);
        }
    }
}

static NSArray *am_elements_(LnvA11yBridge_ *b)
{
    NSMutableArray *all;
    const LnvA11yStop_ *stops;
    uint32_t n = 0u, i;
    if (b->held) return b->given;
    if (!b->asked) {
        lnv_a11y_tree_init_(&b->tree, b->ui, b->allocator, am_drop_, b);
        if (lnv_ui_set_semantic_observer(b->ui, am_observe_, b) != LNV_OK) {
            lnv_a11y_tree_destroy_(&b->tree);
            return nil;
        }
        b->asked = true;
        b->given_pass = 0u;
        b->focused = 0u;
        b->changed.count = 0u;
    }
    stops = lnv_a11y_stops_(&b->tree, &n);
    if (b->given != nil && b->given_pass == b->tree.pass) return b->given;
    all = [NSMutableArray arrayWithCapacity:n];
    for (i = 0u; i < n; ++i) {
        LnvAxElement_ *e = am_element_(b, stops[i].number);
        LnvAxGroup_ *g = !lnv_semantic_id_is_null(stops[i].holder) ? am_group_(b, stops[i].holder) : nil;
        if (e == nil) continue;
        e->_holder = g != nil ? g->_number : 0u;
        if (g == nil) {
            [all addObject:e];
            continue;
        }
        if ([all indexOfObjectIdenticalTo:g] == NSNotFound) {
            [g->_in removeAllObjects];
            [all addObject:g];
        }
        [g->_in addObject:e];
    }
    [b->given release];
    b->given = [all copy];
    b->given_pass = b->tree.pass;
    return b->given;
}

/* What has the keys; nil: nothing that the reader stops at. */
static LnvAxElement_ *am_focus_(LnvA11yBridge_ *b)
{
    uint32_t number;
    (void)am_elements_(b);
    if (!b->asked || b->held) return nil;
    number = lnv_a11y_has_number_(&b->tree.ids, lnv_ui_semantic_focused(b->ui));
    return lnv_a11y_is_stop_(&b->tree, number) ? am_element_(b, number) : nil;
}

static id am_hit_(LnvA11yBridge_ *b, NSPoint at)
{
    uint32_t number;
    (void)am_elements_(b);
    if (!b->asked || b->held || b->view.window == nil) return nil;
    number = lnv_a11y_at_(&b->tree, am_in_ui_(b, at));
    return number != 0u ? am_element_(b, number) : nil;
}

/* ==== The view ================================================================================ */

static char g_am_bridge_, g_am_ours_;

/* Of a view or of a window. */
static LnvA11yBridge_ *am_of_(id of) { return (LnvA11yBridge_ *)[(NSValue *)objc_getAssociatedObject(of, &g_am_bridge_) pointerValue]; }

static bool am_says_itself_(Class c, SEL s) { return class_getInstanceMethod(c, s) != class_getInstanceMethod(class_getSuperclass(c), s); }

static void am_add_(Class c, SEL s, id block)
{
    const IMP imp = imp_implementationWithBlock(block);
    if (!class_addMethod(c, s, imp, method_getTypeEncoding(class_getInstanceMethod(c, s)))) imp_removeBlock(imp);
}

static void am_add_focus_(Class c)
{
    const Class up = class_getSuperclass(c);
    const SEL focus = @selector(accessibilityFocusedUIElement);
    am_add_(c, focus, ^id(id of) {
        struct objc_super s = {of, up};
        LnvA11yBridge_ *b = am_of_(of);
        id on = b != NULL ? am_focus_(b) : nil;
        return on != nil ? on : ((id (*)(struct objc_super *, SEL)) objc_msgSendSuper)(&s, focus);
    });
}

/* Three answers for all the views of the class, or one for all its windows. One that has no bridge says what it would have said. False: the
 * class has one of them itself, or it is of AppKit, which is not for us to change. */
static bool am_teach_(Class c, bool window)
{
    const SEL children = @selector(accessibilityChildren), hit = @selector(accessibilityHitTest:), focus = @selector(accessibilityFocusedUIElement);
    const Class up = class_getSuperclass(c);
    if (objc_getAssociatedObject(c, &g_am_ours_) != nil) return true;
    if (c == [NSView class] || c == [NSWindow class] || c == [NSPanel class] || am_says_itself_(c, focus)) return false;
    if (!window && (am_says_itself_(c, children) || am_says_itself_(c, hit))) return false;
    am_add_focus_(c);
    objc_setAssociatedObject(c, &g_am_ours_, @YES, OBJC_ASSOCIATION_RETAIN);
    if (window) return true;
    am_add_(c, children, ^NSArray *(NSView *v) {
        struct objc_super s = {v, up};
        LnvA11yBridge_ *b = am_of_(v);
        return b != NULL ? am_elements_(b) : ((NSArray * (*)(struct objc_super *, SEL)) objc_msgSendSuper)(&s, children);
    });
    am_add_(c, hit, ^id(NSView *v, NSPoint at) {
        struct objc_super s = {v, up};
        LnvA11yBridge_ *b = am_of_(v);
        id on = b != NULL ? am_hit_(b, at) : nil;
        return on != nil ? on : ((id (*)(struct objc_super *, SEL, NSPoint)) objc_msgSendSuper)(&s, hit, at);
    });
    return true;
}

@implementation LnvAxView_
- (NSView *)hitTest:(NSPoint)at { LNV_UNUSED(at); return nil; }
- (BOOL)isAccessibilityElement { return NO; }
- (NSArray *)accessibilityChildren { LnvA11yBridge_ *b = am_of_(self); return b != NULL ? am_elements_(b) : nil; }
- (id)accessibilityFocusedUIElement { LnvA11yBridge_ *b = am_of_(self); return b != NULL ? am_focus_(b) : nil; }
- (id)accessibilityHitTest:(NSPoint)at { LnvA11yBridge_ *b = am_of_(self); return b != NULL ? am_hit_(b, at) : nil; }
@end

/* ==== The window ============================================================================== */

LnvA11yBridge_ *lnv_a11y_bridge_create_(LnvUi *ui, const LnvAllocator *allocator, void *view, const LnvA11yHost_ *host)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)lnv_alloc(allocator, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_));
    if (b == NULL) return NULL;
    memset(b, 0, sizeof(*b));
    b->allocator = allocator;
    b->ui = ui;
    b->view = (NSView *)view;
    b->host = *host;
    b->when = 1u;
    @autoreleasepool {
        /* The picture is in a view of its own on top of the one that the window is made of, and only that is asked. */
        NSWindow *window = b->view.window;
        const bool all = window != nil && window.contentView != nil && [b->view isDescendantOf:window.contentView];
        NSView *of = all ? window.contentView : b->view;
        if (am_teach_([of class], false)) {
            b->asked_view = [of retain];
        } else {
            b->asked_view = [[LnvAxView_ alloc] initWithFrame:of.bounds];
            b->asked_view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
            [of addSubview:b->asked_view];
        }
        objc_setAssociatedObject(b->asked_view, &g_am_bridge_, [NSValue valueWithPointer:b], OBJC_ASSOCIATION_RETAIN);
        if (all && am_teach_([window class], true)) {
            b->asked_window = [window retain];
            objc_setAssociatedObject(window, &g_am_bridge_, [NSValue valueWithPointer:b], OBJC_ASSOCIATION_RETAIN);
        }
    }
    return b;
}

static void am_end_(LnvA11yBridge_ *b)
{
    if (!b->asked) return;
    (void)lnv_ui_set_semantic_observer(b->ui, NULL, NULL);
    [b->given release];
    b->given = nil;
    lnv_a11y_tree_destroy_(&b->tree);
    b->asked = false;
}

void lnv_a11y_bridge_destroy_(LnvA11yBridge_ *b)
{
    if (b == NULL) return;
    @autoreleasepool {
        objc_setAssociatedObject(b->asked_view, &g_am_bridge_, nil, OBJC_ASSOCIATION_RETAIN);
        if (b->asked_window != nil) objc_setAssociatedObject(b->asked_window, &g_am_bridge_, nil, OBJC_ASSOCIATION_RETAIN);
        [b->asked_window release];
        if ([b->asked_view isKindOfClass:[LnvAxView_ class]]) [b->asked_view removeFromSuperview];
        [b->asked_view release];
        am_end_(b);
    }
    lnv_free(b->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_));
}

void lnv_a11y_bridge_hold_(LnvA11yBridge_ *b)
{
    if (b != NULL) b->held = true;
}

/* What has become of the things that the system knows. */
static void am_tell_(LnvA11yBridge_ *b, int64_t now_ns)
{
    uint32_t i;
    for (i = 0u; i < b->changed.count; ++i) {
        const uint32_t number = b->changed.at[i].number;
        LnvAxElement_ *e = lnv_a11y_is_stop_(&b->tree, number) ? am_element_(b, number) : nil;
        if (e == nil) continue;
        am_read_(e);
        switch (b->changed.at[i].kind) {
        case LNV_SEM_EVENT_TEXT_SEL_CHANGED: g_am_post_(e, NSAccessibilitySelectedTextChangedNotification, nil); break;
        case LNV_SEM_EVENT_NAME_CHANGED: g_am_post_(e, am_is_plain_(e) ? NSAccessibilityValueChangedNotification : NSAccessibilityTitleChangedNotification, nil); break;
        case LNV_SEM_EVENT_STATE_CHANGED:
            if (am_is_onoff_(e)) g_am_post_(e, NSAccessibilityValueChangedNotification, nil);
            else if (e->_kind == LNV_ROLE_TREE_ITEM && (e->_can & (LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE)) != 0u)
                g_am_post_(e, e.accessibilityExpanded ? NSAccessibilityRowExpandedNotification : NSAccessibilityRowCollapsedNotification, nil);
            break;
        default:
            if (e->_kind == LNV_ROLE_PROGRESS) {
                if (b->progress_ns != 0 && now_ns - b->progress_ns < LNV_NS_PER_SEC) break;
                b->progress_ns = now_ns;
            }
            g_am_post_(e, NSAccessibilityValueChangedNotification, nil);
            break;
        }
    }
    b->changed.count = 0u;
}

void lnv_a11y_bridge_update_(LnvA11yBridge_ *b, int64_t now_ns, float scale)
{
    LnvA11yNews_ news;
    LnvAxElement_ *on;
    NSWindow *window;
    const char *text;
    bool now = false, any;
    LNV_UNUSED(scale);
    if (b == NULL) return;
    b->held = false;
    if (!b->asked) return;
    @autoreleasepool {
        b->when += 1u;
        window = b->view.window;
        any = lnv_a11y_news_(&b->tree, now_ns, &news);
        if (any && (news.screen || news.layout) && window != nil) {
            LnvAxElement_ *to;
            (void)am_elements_(b);
            to = news.to != 0u ? am_element_(b, news.to) : nil;
            g_am_post_(window, NSAccessibilityLayoutChangedNotification, to != nil ? @{NSAccessibilityUIElementsKey : @[ to ]} : nil);
        }
        on = am_focus_(b);
        if ((on != nil ? on->_number : 0u) != b->focused) {
            b->focused = on != nil ? on->_number : 0u;
            if (on != nil) g_am_post_(on, NSAccessibilityFocusedUIElementChangedNotification, nil);
        }
        /* A name that is made of what is in it: only of what has the keys is it known that it has changed. */
        if (any && news.name && on != nil && on->_number == b->tree.cursor)
            lnv_a11y_note_(&b->changed, on->_number, LNV_SEM_EVENT_NAME_CHANGED, b->focused, b->tree.cursor);
        am_tell_(b, now_ns);
        while (any && (text = lnv_a11y_say_(&b->tree, &now)) != NULL) {
            if (window == nil) continue;
            g_am_post_(window, NSAccessibilityAnnouncementRequestedNotification,
                       @{NSAccessibilityAnnouncementKey : am_string_(text), NSAccessibilityPriorityKey : now ? @(NSAccessibilityPriorityHigh) : @(NSAccessibilityPriorityMedium)});
        }
    }
}

void lnv_a11y_bridge_rest_(LnvA11yBridge_ *b)
{
    if (b == NULL || b->held || [NSWorkspace sharedWorkspace].voiceOverEnabled || [NSWorkspace sharedWorkspace].switchControlEnabled) return;
    am_end_(b);
}

#endif /* TARGET_OS_OSX */
