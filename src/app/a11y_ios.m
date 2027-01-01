/*
 * Lunivect App - VoiceOver, Switch Control and Voice Control on iOS (RFC-0059 §3). Manual reference counting (ADR-0012).
 *
 * What there is, in which order and what has become of it is in a11y_tree.c; here that gets the names UIKit has for it.
 * SPDX-License-Identifier: MIT
 */
#include "a11y_bridge.h"

#if defined(LNV_PLATFORM_IOS)

#include "a11y_ios_test.h"
#include "a11y_tree.h"
#include "../platform/ios_internal.h"

#import <UIKit/UIKit.h>

#include <string.h>

/* Of the UI, for the bridges in App (declared here as in app.c). */
LNV_EXTERN_C_BEGIN
const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id);
LNV_EXTERN_C_END

/* A place where the reader stops. The system may keep it for longer than what it stands for lives: then `bridge` is NULL. */
@interface LnvA11yElement_ : UIAccessibilityElement {
@public
    LnvA11yBridge_ *_bridge;
    uint32_t _number;
    uint32_t _read;                    /* when: LnvA11yBridge_.when */
    NSString *_name, *_text, *_help;
    CGRect _box;                       /* in the view */
    uint32_t _can, _states;            /* LNV_SEM_ACTION_*, LNV_SEM_STATE_* */
    LnvSemanticRole _role;
    UIAccessibilityTraits _kind;
}
@end

/* A list, a table or a tree: it is not read itself, but the reader says where it begins and ends. */
@interface LnvA11yGroup_ : UIAccessibilityElement {
@public
    LnvA11yBridge_ *_bridge;
    uint32_t _number;
    UIAccessibilityContainerType _sort;
    CGRect _box;                       /* in the view */
    NSMutableArray *_in;
}
@end

struct LnvA11yBridge_ {
    const LnvAllocator *allocator;
    LnvUi *ui;
    UIView *view;                      /* not retained */
    LnvA11yHost_ host;
    LnvA11yTree_ tree;
    bool asked;                        /* somebody has: there is a tree */
    bool held;                         /* the UI is being updated */
    uint32_t when;                     /* what has been read before this is old */
    NSArray *given;                    /* the last answer */
    uint32_t given_pass;               /* LnvA11yTree_.pass it is from */
    UIView *editing;                   /* what UIKit edits the text in, while it is in `given`; not retained */
    uint32_t edited;                   /* the field that it stands for */
    UITextField *like;                 /* what a field of the system says that it is; nil: nobody has asked */
};

static void ai_post_(UIAccessibilityNotifications what, id with) { UIAccessibilityPostNotification(what, with); }
static LnvA11yIosPostFn_ g_ai_post_ = ai_post_;
void lnv_a11y_ios_set_post_(LnvA11yIosPostFn_ fn) { g_ai_post_ = fn != NULL ? fn : ai_post_; }
static UIView *ai_typing_(void) { return (UIView *)lnv_ios_editing_view_(); }
static LnvA11yIosTypingFn_ g_ai_typing_ = ai_typing_;
void lnv_a11y_ios_set_typing_(LnvA11yIosTypingFn_ fn) { g_ai_typing_ = fn != NULL ? fn : ai_typing_; }

static NSString *ai_string_(const char *utf8)
{
    NSString *s = utf8 != NULL ? [NSString stringWithUTF8String:utf8] : nil;
    return s != nil ? s : @"";
}

/* "{0} of {1}", in the language of the application. */
static NSString *ai_of_(const LnvUi *ui, uint32_t place, uint32_t places)
{
    NSString *s = ai_string_(lnv_ui_get_builtin_str_(ui, LNV_UI_STR_TAB_POSITION));
    s = [s stringByReplacingOccurrencesOfString:@"{0}" withString:[NSString stringWithFormat:@"%u", (unsigned)place]];
    return [s stringByReplacingOccurrencesOfString:@"{1}" withString:[NSString stringWithFormat:@"%u", (unsigned)places]];
}

static void ai_kick_(LnvA11yBridge_ *b)
{
    b->when += 1u;
    if (b->host.kick != NULL) b->host.kick(b->host.user);
}

/* ==== One of them ============================================================================= */

/* "Text field", and that it can be typed in after two taps: UIKit has no name for that trait. A field of its own knows it, and only while there
 * is a reader, so it is asked each time. */
static UIAccessibilityTraits ai_field_(LnvA11yBridge_ *b)
{
    if (b->like == nil) b->like = [[UITextField alloc] initWithFrame:CGRectZero];
    return b->like.accessibilityTraits;
}

static bool ai_is_toggle_(const LnvA11yNode_ *n)
{
    return n->role == LNV_ROLE_CHECKBOX || n->role == LNV_ROLE_SWITCH ||
           ((n->role == LNV_ROLE_BUTTON || n->role == LNV_ROLE_MENU_ITEM) &&
            ((n->flags & LNV_SEM_FLAG_CHECKABLE) != 0u ||
             (n->states & (LNV_SEM_STATE_CHECKED | LNV_SEM_STATE_MIXED)) != 0u));
}

static UIAccessibilityTraits ai_traits_(LnvA11yBridge_ *b, const LnvA11yNode_ *n)
{
    UIAccessibilityTraits t = UIAccessibilityTraitNone;
    bool on = (n->states & (LNV_SEM_STATE_SELECTED | LNV_SEM_STATE_CHECKED)) != 0u;
    switch (n->role) {
    case LNV_ROLE_BUTTON: case LNV_ROLE_MENU_ITEM: case LNV_ROLE_COMBO_BOX: case LNV_ROLE_RADIO: case LNV_ROLE_TAB:
        t = UIAccessibilityTraitButton;
        break;
    case LNV_ROLE_TABLE_HEADER:
        t = UIAccessibilityTraitHeader | ((n->actions & LNV_SEM_ACTION_CLICK) != 0u ? UIAccessibilityTraitButton : UIAccessibilityTraitNone);
        break;
    case LNV_ROLE_CHECKBOX: case LNV_ROLE_SWITCH:
        t = UIAccessibilityTraitButton;
        break;
    case LNV_ROLE_SLIDER: case LNV_ROLE_SPIN_BUTTON: t = UIAccessibilityTraitAdjustable; break;
    case LNV_ROLE_PROGRESS: t = UIAccessibilityTraitUpdatesFrequently; break;
    case LNV_ROLE_LINK: t = UIAccessibilityTraitLink; break;
    case LNV_ROLE_IMAGE: case LNV_ROLE_CANVAS: case LNV_ROLE_GRAPH: t = UIAccessibilityTraitImage; break;
    case LNV_ROLE_TEXT: t = UIAccessibilityTraitStaticText; break;
    case LNV_ROLE_TEXT_FIELD: case LNV_ROLE_TEXT_AREA: t = ai_field_(b); break;
    default: break;
    }
    if (ai_is_toggle_(n)) {
        if (@available(iOS 17.0, *)) {
            t |= UIAccessibilityTraitToggleButton;             /* says "on" and "off" for its value, in the language of the system */
            on = false;
        }
    }
    if (n->level != 0u && n->role != LNV_ROLE_TREE_ITEM) t |= UIAccessibilityTraitHeader;
    if (on) t |= UIAccessibilityTraitSelected;
    if ((n->states & LNV_SEM_STATE_DISABLED) != 0u) t |= UIAccessibilityTraitNotEnabled;
    return t;
}

static NSString *ai_value_(const LnvUi *ui, const LnvA11yNode_ *n)
{
    NSString *s = ai_string_(n->value);
    if (ai_is_toggle_(n) && (n->states & LNV_SEM_STATE_MIXED) == 0u) {
        if (@available(iOS 17.0, *)) return (n->states & LNV_SEM_STATE_CHECKED) != 0u ? @"1" : @"0";
    }
    if (n->place == 0u || n->places < n->place) return s;
    return s.length != 0u ? [NSString stringWithFormat:@"%@, %@", s, ai_of_(ui, n->place, n->places)] : ai_of_(ui, n->place, n->places);
}

static void ai_set_(NSString **where, NSString *s)
{
    if (*where == s) return;
    [*where release];
    *where = [s copy];
}

/* Read it again, once in a frame. While the UI is being updated, and when what it was is gone: what was read last. */
static void ai_read_(LnvA11yElement_ *e)
{
    LnvA11yBridge_ *b = e->_bridge;
    LnvStrBuf text;
    LnvA11yNode_ n;
    if (b == NULL || b->held || e->_read == b->when) return;
    lnv_strbuf_init(&text, b->allocator);
    if (lnv_a11y_read_(b->ui, lnv_a11y_id_(&b->tree.ids, e->_number), &text, &n) == LNV_OK) {
        e->_read = b->when;
        e->_role = n.role;
        e->_can = n.actions;
        e->_states = n.states;
        e->_kind = ai_traits_(b, &n);
        e->_box = CGRectMake(n.bounds.x, n.bounds.y, n.bounds.w, n.bounds.h);
        ai_set_(&e->_name, ai_string_(n.name));
        ai_set_(&e->_text, ai_value_(b->ui, &n));
        ai_set_(&e->_help, ai_string_(n.hint));
    }
    lnv_strbuf_destroy(&text);
}

/* The handlers of the application run inside of it: after it the window may be gone, and the bridge with it. */
static bool ai_do_(LnvA11yElement_ *e, uint32_t action)
{
    LnvA11yBridge_ *b = e->_bridge;
    if (b == NULL || b->held) return false;
    ai_read_(e);
    if ((e->_can & action) == 0u || (e->_states & LNV_SEM_STATE_DISABLED) != 0u) return false;
    [[e retain] autorelease];
    if (lnv_ui_semantic_action_ex(b->ui, lnv_a11y_id_(&b->tree.ids, e->_number), action, NULL) != LNV_OK) return false;
    if (e->_bridge != NULL) ai_kick_(e->_bridge);
    return true;
}

/* Up and down are the way of the scroll bar, left and right the way of the fingers: to the left is further on. */
static bool ai_scroll_(LnvA11yBridge_ *b, uint32_t number, UIAccessibilityScrollDirection way)
{
    uint32_t page = 0u, pages = 0u;
    bool done = false;
    if (b == NULL || b->held) return false;
    switch (way) {
    case UIAccessibilityScrollDirectionUp: done = lnv_a11y_scroll_(&b->tree, number, 0, -1, &page, &pages); break;
    case UIAccessibilityScrollDirectionDown: done = lnv_a11y_scroll_(&b->tree, number, 0, 1, &page, &pages); break;
    case UIAccessibilityScrollDirectionRight: done = lnv_a11y_scroll_(&b->tree, number, -1, 0, &page, &pages); break;
    case UIAccessibilityScrollDirectionLeft: done = lnv_a11y_scroll_(&b->tree, number, 1, 0, &page, &pages); break;
    case UIAccessibilityScrollDirectionPrevious:
        done = lnv_a11y_scroll_(&b->tree, number, 0, -1, &page, &pages) || lnv_a11y_scroll_(&b->tree, number, -1, 0, &page, &pages);
        break;
    case UIAccessibilityScrollDirectionNext:
        done = lnv_a11y_scroll_(&b->tree, number, 0, 1, &page, &pages) || lnv_a11y_scroll_(&b->tree, number, 1, 0, &page, &pages);
        break;
    }
    if (!done) return false;
    ai_kick_(b);
    g_ai_post_(UIAccessibilityPageScrolledNotification, ai_of_(b->ui, page, pages));
    return true;
}

@implementation LnvA11yElement_
- (void)dealloc
{
    [_name release];
    [_text release];
    [_help release];
    [super dealloc];
}
- (BOOL)isAccessibilityElement { return _bridge != NULL; }
- (NSString *)accessibilityLabel { ai_read_(self); return [[_name retain] autorelease]; }
- (NSString *)accessibilityValue { ai_read_(self); return [[_text retain] autorelease]; }
- (NSString *)accessibilityHint { ai_read_(self); return [[_help retain] autorelease]; }
- (UIAccessibilityTraits)accessibilityTraits
{
    ai_read_(self);
    /* The reader may have been switched on since this was read. */
    return _bridge != NULL && (_role == LNV_ROLE_TEXT_FIELD || _role == LNV_ROLE_TEXT_AREA) ? _kind | ai_field_(_bridge) : _kind;
}
- (CGRect)accessibilityFrame
{
    ai_read_(self);
    return _bridge != NULL ? UIAccessibilityConvertFrameToScreenCoordinates(_box, _bridge->view) : CGRectZero;
}

/* NO: the system taps where it is, as a finger would. That is right for a text field, whose keyboard comes with the tap, and for whatever
 * says nothing about what it can do. */
- (BOOL)accessibilityActivate
{
    ai_read_(self);
    if (_role == LNV_ROLE_TEXT_FIELD || _role == LNV_ROLE_TEXT_AREA) return NO;
    if ((_can & LNV_SEM_ACTION_CLICK) != 0u) return ai_do_(self, LNV_SEM_ACTION_CLICK);
    return ai_do_(self, LNV_SEM_ACTION_SELECT);
}
- (void)accessibilityIncrement { (void)ai_do_(self, LNV_SEM_ACTION_INCREMENT); }
- (void)accessibilityDecrement { (void)ai_do_(self, LNV_SEM_ACTION_DECREMENT); }
- (BOOL)accessibilityScroll:(UIAccessibilityScrollDirection)direction { return ai_scroll_(_bridge, _number, direction); }
- (BOOL)accessibilityPerformEscape
{
    return _bridge != NULL && _bridge->host.back != NULL && _bridge->host.back(_bridge->host.user);
}

- (BOOL)lnvMoveUp:(UIAccessibilityCustomAction *)a { LNV_UNUSED(a); return ai_do_(self, LNV_SEM_ACTION_MOVE_BACKWARD); }
- (BOOL)lnvMoveDown:(UIAccessibilityCustomAction *)a { LNV_UNUSED(a); return ai_do_(self, LNV_SEM_ACTION_MOVE_FORWARD); }
- (BOOL)lnvExpand:(UIAccessibilityCustomAction *)a { LNV_UNUSED(a); return ai_do_(self, LNV_SEM_ACTION_EXPAND); }
- (BOOL)lnvCollapse:(UIAccessibilityCustomAction *)a { LNV_UNUSED(a); return ai_do_(self, LNV_SEM_ACTION_COLLAPSE); }
- (NSArray<UIAccessibilityCustomAction *> *)accessibilityCustomActions
{
    const struct { uint32_t action; LnvUiStringId name; SEL what; } all[4] = {
        {LNV_SEM_ACTION_MOVE_BACKWARD, LNV_UI_STR_MOVE_UP, @selector(lnvMoveUp:)},
        {LNV_SEM_ACTION_MOVE_FORWARD, LNV_UI_STR_MOVE_DOWN, @selector(lnvMoveDown:)},
        {LNV_SEM_ACTION_EXPAND, LNV_UI_STR_EXPAND, @selector(lnvExpand:)},
        {LNV_SEM_ACTION_COLLAPSE, LNV_UI_STR_COLLAPSE, @selector(lnvCollapse:)},
    };
    NSMutableArray<UIAccessibilityCustomAction *> *out = [NSMutableArray arrayWithCapacity:2u];
    size_t i;
    ai_read_(self);
    if (_bridge == NULL || (_states & LNV_SEM_STATE_DISABLED) != 0u) return out;
    for (i = 0u; i < 4u; ++i) {
        UIAccessibilityCustomAction *a;
        if ((_can & all[i].action) == 0u) continue;
        if (@available(iOS 18.0, *)) {
            if (i >= 2u) break;                                 /* accessibilityExpandedStatus says it and does it */
        }
        a = [[UIAccessibilityCustomAction alloc] initWithName:ai_string_(lnv_ui_get_builtin_str_(_bridge->ui, all[i].name)) target:self selector:all[i].what];
        [out addObject:a];
        [a release];
    }
    return out;
}
- (UIAccessibilityExpandedStatus)accessibilityExpandedStatus API_AVAILABLE(ios(18.0))
{
    ai_read_(self);
    if ((_can & LNV_SEM_ACTION_COLLAPSE) != 0u) return UIAccessibilityExpandedStatusExpanded;
    return (_can & LNV_SEM_ACTION_EXPAND) != 0u ? UIAccessibilityExpandedStatusCollapsed : UIAccessibilityExpandedStatusUnsupported;
}

- (void)accessibilityElementDidBecomeFocused
{
    LnvA11yBridge_ *b = _bridge;
    if (b == NULL || b->held) return;
    lnv_a11y_reached_(&b->tree, _number);
    ai_kick_(b);
}
@end

@implementation LnvA11yGroup_
- (void)dealloc { [_in release]; [super dealloc]; }
- (BOOL)isAccessibilityElement { return NO; }
- (UIAccessibilityContainerType)accessibilityContainerType { return _sort; }
- (NSArray *)accessibilityElements { return _in; }
- (NSInteger)accessibilityElementCount { return (NSInteger)_in.count; }
- (id)accessibilityElementAtIndex:(NSInteger)i { return i >= 0 && (NSUInteger)i < _in.count ? [_in objectAtIndex:(NSUInteger)i] : nil; }
- (NSInteger)indexOfAccessibilityElement:(id)e
{
    const NSUInteger i = [_in indexOfObjectIdenticalTo:e];
    return i == NSNotFound ? NSNotFound : (NSInteger)i;
}
- (CGRect)accessibilityFrame
{
    if (_bridge == NULL) return CGRectZero;
    if (!_bridge->held) {                                                    /* else where it was last */
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(_bridge->ui, lnv_a11y_id_(&_bridge->tree.ids, _number), &info) != LNV_OK) return CGRectZero;
        _box = CGRectMake(info.bounds_dip.x, info.bounds_dip.y, info.bounds_dip.w, info.bounds_dip.h);
    }
    return UIAccessibilityConvertFrameToScreenCoordinates(_box, _bridge->view);
}
- (BOOL)accessibilityScroll:(UIAccessibilityScrollDirection)direction { return ai_scroll_(_bridge, _number, direction); }
@end

/* ==== All of them ============================================================================= */

/* What it stood for is gone. The system may hold it still. */
static void ai_drop_(void *object, void *user)
{
    UIAccessibilityElement *e = (UIAccessibilityElement *)object;
    LNV_UNUSED(user);
    if ([e isKindOfClass:[LnvA11yElement_ class]]) {
        ((LnvA11yElement_ *)e)->_bridge = NULL;
    } else {
        ((LnvA11yGroup_ *)e)->_bridge = NULL;
        [((LnvA11yGroup_ *)e)->_in removeAllObjects];
    }
    e.accessibilityContainer = nil;
    [e release];
}

/* Where the object of a number is kept, if it is one of these. A list with a name that has nothing in it is read itself, and then it gets its
 * first row, or the other way round: that takes another kind of object. */
static void **ai_kept_(LnvA11yBridge_ *b, uint32_t number, Class kind)
{
    void **at = lnv_a11y_object_(&b->tree.ids, number);
    if (at != NULL && *at != NULL && ![(id)*at isKindOfClass:kind]) {
        ai_drop_(*at, NULL);
        *at = NULL;
    }
    return at;
}

static LnvA11yElement_ *ai_element_(LnvA11yBridge_ *b, uint32_t number)
{
    void **at = ai_kept_(b, number, [LnvA11yElement_ class]);
    if (at == NULL) return nil;
    if (*at == NULL) {
        LnvA11yElement_ *e = [[LnvA11yElement_ alloc] initWithAccessibilityContainer:b->view];
        if (e == nil) return nil;
        e->_bridge = b;
        e->_number = number;
        e->_read = b->when - 1u;
        *at = e;
    }
    return (LnvA11yElement_ *)*at;
}

static LnvA11yGroup_ *ai_group_(LnvA11yBridge_ *b, LnvSemanticId holder)
{
    const uint32_t number = lnv_a11y_number_(&b->tree.ids, holder);
    void **at = ai_kept_(b, number, [LnvA11yGroup_ class]);
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvA11yGroup_ *g;
    if (at == NULL) return nil;
    if (*at == NULL) {
        g = [[LnvA11yGroup_ alloc] initWithAccessibilityContainer:b->view];
        if (g == nil) return nil;
        g->_bridge = b;
        g->_number = number;
        g->_in = [[NSMutableArray alloc] init];
        *at = g;
    }
    g = (LnvA11yGroup_ *)*at;
    if (lnv_ui_semantic_info(b->ui, holder, &info) == LNV_OK) {
        g->_sort = UIAccessibilityContainerTypeList;
        g->_box = CGRectMake(info.bounds_dip.x, info.bounds_dip.y, info.bounds_dip.w, info.bounds_dip.h);
        g.accessibilityLabel = info.base.name != NULL && info.base.name[0] != '\0' ? ai_string_(info.base.name) : nil;
    }
    return g;
}

/* The field that is edited: UIKit reads it letter by letter and says what is deleted, but only in the view that it edits the text in. */
static UIView *ai_edited_(LnvA11yBridge_ *b, uint32_t *out_number)
{
    UIView *v = g_ai_typing_();
    *out_number = v != nil ? lnv_a11y_edited_(&b->tree) : 0u;
    return *out_number != 0u ? v : nil;
}

static void ai_edit_(LnvA11yBridge_ *b, UIView *v, LnvA11yElement_ *of)
{
    if (b->editing != nil && b->editing != v) {
        b->editing.isAccessibilityElement = NO;
        b->editing.accessibilityLabel = nil;
        b->editing.accessibilityHint = nil;
    }
    b->editing = v;
    b->edited = v != nil ? of->_number : 0u;
    if (v == nil) return;
    v.isAccessibilityElement = YES;
    v.accessibilityLabel = of.accessibilityLabel;
    v.accessibilityHint = of.accessibilityHint;
    v.accessibilityFrame = of.accessibilityFrame;
}

static NSArray *ai_elements_(LnvA11yBridge_ *b)
{
    NSMutableArray *all;
    const LnvA11yStop_ *stops;
    UIView *edited;
    uint32_t n = 0u, i, edited_number = 0u;
    if (b->held) return b->given;
    if (!b->asked) {
        lnv_a11y_tree_init_(&b->tree, b->ui, b->allocator, ai_drop_, b);
        if (lnv_ui_set_semantic_observer(b->ui, lnv_a11y_observe_, &b->tree) != LNV_OK) {
            lnv_a11y_tree_destroy_(&b->tree);
            return nil;
        }
        b->asked = true;
        b->given_pass = 0u;
    }
    stops = lnv_a11y_stops_(&b->tree, &n);
    edited = ai_edited_(b, &edited_number);
    if (b->given != nil && b->given_pass == b->tree.pass && edited == b->editing && edited_number == b->edited) return b->given;
    all = [NSMutableArray arrayWithCapacity:n];
    for (i = 0u; i < n; ++i) {
        LnvA11yElement_ *e = ai_element_(b, stops[i].number);
        LnvA11yGroup_ *g = !lnv_semantic_id_is_null(stops[i].holder) ? ai_group_(b, stops[i].holder) : nil;
        if (e == nil) continue;
        if (g != nil) {
            if ([all indexOfObjectIdenticalTo:g] == NSNotFound) {
                [g->_in removeAllObjects];
                [all addObject:g];
            }
            e.accessibilityContainer = g;
            [g->_in addObject:e];
        } else {
            e.accessibilityContainer = b->view;
        }
        if (stops[i].number == edited_number) {
            ai_edit_(b, edited, e);
            if (g != nil) [g->_in replaceObjectAtIndex:g->_in.count - 1u withObject:edited];
            else [all addObject:edited];
        } else if (g == nil) {
            [all addObject:e];
        }
    }
    if (edited == nil) ai_edit_(b, nil, nil);
    [b->given release];
    b->given = [all copy];
    b->given_pass = b->tree.pass;
    return b->given;
}

static id ai_seen_(LnvA11yBridge_ *b, uint32_t number)
{
    uint32_t edited_number = 0u;
    UIView *edited = number != 0u ? ai_edited_(b, &edited_number) : nil;
    if (number == 0u) return nil;
    return edited != nil && edited_number == number ? (id)edited : (id)ai_element_(b, number);
}

static void *ai_ask_(void *user)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)user;
    return [[ai_elements_(b) retain] autorelease];
}

static void *ai_hit_(void *user, float x, float y)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)user;
    if (b->held) return NULL;
    (void)ai_elements_(b);
    return b->asked ? ai_seen_(b, lnv_a11y_at_(&b->tree, lnv_vec2(x, y))) : nil;
}

static bool ai_escape_(void *user)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)user;
    return b->host.back != NULL && b->host.back(b->host.user);
}

/* The keyboard has come or gone between two updates: another object stands for the field, and the cursor of the reader has to follow. */
static void ai_editing_(void *user)
{
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)user;
    uint32_t number = 0u;
    if (!b->asked || b->held) return;
    if (ai_edited_(b, &number) == b->editing && number == b->edited) return;
    if (number == 0u) number = b->tree.cursor;
    b->when += 1u;
    (void)ai_elements_(b);
    g_ai_post_(UIAccessibilityLayoutChangedNotification, ai_seen_(b, number));
}

/* ==== The window ============================================================================== */

LnvA11yBridge_ *lnv_a11y_bridge_create_(LnvUi *ui, const LnvAllocator *allocator, void *view, const LnvA11yHost_ *host)
{
    LnvIosReader_ r;
    LnvA11yBridge_ *b = (LnvA11yBridge_ *)lnv_alloc(allocator, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_));
    if (b == NULL) return NULL;
    memset(b, 0, sizeof(*b));
    b->allocator = allocator;
    b->ui = ui;
    b->view = (UIView *)view;
    b->host = *host;
    b->when = 1u;
    r.user = b;
    r.elements = ai_ask_;
    r.hit = ai_hit_;
    r.escape = ai_escape_;
    r.editing = ai_editing_;
    lnv_ios_set_reader_(&r);
    return b;
}

static void ai_end_(LnvA11yBridge_ *b)
{
    if (!b->asked) return;
    (void)lnv_ui_set_semantic_observer(b->ui, NULL, NULL);
    ai_edit_(b, nil, nil);
    [b->given release];
    b->given = nil;
    lnv_a11y_tree_destroy_(&b->tree);
    b->asked = false;
}

void lnv_a11y_bridge_destroy_(LnvA11yBridge_ *b)
{
    if (b == NULL) return;
    lnv_ios_set_reader_(NULL);
    ai_end_(b);
    [b->like release];
    lnv_free(b->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvA11yBridge_));
}

void lnv_a11y_bridge_hold_(LnvA11yBridge_ *b)
{
    if (b != NULL) b->held = true;
}

void lnv_a11y_bridge_update_(LnvA11yBridge_ *b, int64_t now_ns, float scale)
{
    LnvA11yNews_ news;
    const char *text;
    uint32_t edited;
    bool now = false, any;
    LNV_UNUSED(scale);
    if (b == NULL) return;
    b->held = false;
    if (!b->asked) return;
    b->when += 1u;
    any = lnv_a11y_news_edited_(&b->tree, now_ns, g_ai_typing_() != nil, b->edited, &edited, &news);
    if (b->editing != nil && edited == b->edited) b->editing.accessibilityFrame = ai_element_(b, edited).accessibilityFrame;    /* it may have scrolled */
    if (!any) return;
    if (news.screen || news.layout) {                                       /* one of them at the most, or the reader begins twice */
        (void)ai_elements_(b);
        g_ai_post_(news.screen ? UIAccessibilityScreenChangedNotification : UIAccessibilityLayoutChangedNotification, ai_seen_(b, news.to));
    }
    /* A value that is another one by itself is not told: there is no notification for it, and "the layout has changed" would read all of
     * the element again and sound a tone. */
    while ((text = lnv_a11y_say_(&b->tree, &now)) != NULL) {
        NSDictionary *how = @{UIAccessibilitySpeechAttributeQueueAnnouncement : now ? @NO : @YES};
        NSAttributedString *say = [[NSAttributedString alloc] initWithString:ai_string_(text) attributes:how];
        g_ai_post_(UIAccessibilityAnnouncementNotification, say);
        [say release];
    }
}

void lnv_a11y_bridge_rest_(LnvA11yBridge_ *b)
{
    if (b == NULL || b->held || UIAccessibilityIsVoiceOverRunning() || UIAccessibilityIsSwitchControlRunning()) return;
    ai_end_(b);
}

#endif /* LNV_PLATFORM_IOS */
