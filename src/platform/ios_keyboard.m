/*
 * What is typed on an iPhone or iPad (T7-IOS-01, RFC-0025 §5): the soft keyboard and its input methods through UITextInput, the keys of a
 * hardware keyboard, and how much of the window the keyboard covers. The text is in mobile_text.c, the rules are in mobile_input.c.
 * SPDX-License-Identifier: MIT
 *
 * UIKit asks one invisible view for the text, and never draws a caret, a selection or a loupe of its own: that takes a UITextInteraction,
 * which there is not, as the controls have theirs (§5.3).
 * Manual reference counting (ADR-0012).
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_internal.h"
#include "ios_parts.h"
#include <math.h>
#include <string.h>

/* ---- Positions -------------------------------------------------------------------------------- */

/* All in UTF-16 units, as UIKit counts. */
@interface LnvIosPlace_ : UITextPosition {
@public
    int32_t at;
}
@end
@implementation LnvIosPlace_
@end

@interface LnvIosRange_ : UITextRange {
@public
    int32_t from, to;
}
@end

static LnvIosPlace_ *lnv_iosk_place_(int32_t at)
{
    LnvIosPlace_ *p = [[[LnvIosPlace_ alloc] init] autorelease];
    p->at = at;
    return p;
}

static LnvIosRange_ *lnv_iosk_range_(int32_t from, int32_t to)
{
    LnvIosRange_ *r = [[[LnvIosRange_ alloc] init] autorelease];
    r->from = from < to ? from : to;
    r->to = from < to ? to : from;
    return r;
}

@implementation LnvIosRange_
- (UITextPosition *)start { return lnv_iosk_place_(from); }
- (UITextPosition *)end { return lnv_iosk_place_(to); }
- (BOOL)isEmpty { return from == to; }
@end

/* ---- The state -------------------------------------------------------------------------------- */

@interface LnvIosTyping_ : UIView <UITextInput> {
    id<UITextInputDelegate> _teller;       /* not retained, as UIKit wants it */
    NSDictionary<NSAttributedStringKey, id> *_markedStyle;
    UITextInputStringTokenizer *_tokenizer;
}
@end

typedef struct LnvIosText_ {
    UIView *view;                      /* the backend's */
    UIResponder *idle;
    LnvIosTyping_ *typing;
    UIView *probe;                     /* as high as the keyboard, and moved by UIKit in the same way */
    LnvMobileText_ text;
    LnvMobileKeys_ keys;
    LnvMobileDrag_ drag;
    LnvTextInputKind kind;
    LnvTextInputAction action;
    bool autocorrect;
    uint32_t origin;                   /* bytes of the document before the text here */
    enum { ASK_NOTHING, ASK_SHOW, ASK_HIDE } ask;
    bool other_keys;                   /* another kind of keyboard, while there is one */
    bool telling;                      /* UIKit is hearing that the text is another: what it says now is about the old one */
    bool untold;                       /* the caret has moved while the space bar was held */
    bool behind;                       /* a key is queued that the application has not seen, and it may move the caret */
    CGRect keyboard;                   /* on the screen, where it is going to be */
    float cover;                       /* of the view, when it has got there */
    uint32_t moving;                   /* animations of the probe that are running */
} LnvIosText_;

static LnvIosText_ g_iosk_ = { .text = { .comp_start = -1, .comp_end = -1 } };

/* May UIKit edit now? After a key that only the application gets, it has to have seen it: an arrow and a letter within one frame would
 * else put the letter where the caret was. */
static bool lnv_iosk_edit_(LnvPlatform **p, uint32_t *window_id, int64_t *ns)
{
    LnvIosText_ *k = &g_iosk_;
    LnvPlatformWindow *w;
    bool stale = false;
    if (k->telling || !k->text.open) return false;
    if (k->behind) {
        k->behind = false;
        lnv_ios_turn_();
    }
    w = lnv_ios_window_(p);
    *ns = lnv_time_now_ns();
    if (w == NULL || !lnv_platform_ime_accept_backend_event_(*p, w, *ns, &stale)) {
        if (stale) k->ask = ASK_HIDE;
        return false;
    }
    *window_id = w->id;
    return k->text.open;
}

/* An edit of UIKit's is done. It is not told of it: it would drop what it composes. */
static void lnv_iosk_edited_(void)
{
    lnv_mobile_text_hide_(&g_iosk_.text);
    lnv_ios_kick_();
}

static int32_t lnv_iosk_16_(uint32_t utf8_at)
{
    return lnv_mobile_utf8_to_utf16_(g_iosk_.text.text, g_iosk_.text.len, utf8_at);
}

static NSString *lnv_iosk_string_(int32_t from, int32_t to)
{
    const LnvMobileText_ *t = &g_iosk_.text;
    const uint32_t a = lnv_mobile_utf16_to_utf8_(t->text, t->len, from), b = lnv_mobile_utf16_to_utf8_(t->text, t->len, to);
    NSString *s = b > a ? [[[NSString alloc] initWithBytes:t->text + a length:b - a encoding:NSUTF8StringEncoding] autorelease] : nil;
    return s != nil ? s : @"";
}

static bool lnv_iosk_composing_(void)
{
    return g_iosk_.text.comp_start >= 0 && g_iosk_.text.comp_end > g_iosk_.text.comp_start;
}

/* What UIKit calls, for the log: also if nothing comes of it. */
static void lnv_iosk_trace_(const char *what, int32_t from, int32_t to, NSUInteger units)
{
    LnvPlatform *p = NULL;
    if (lnv_ios_window_(&p) != NULL) lnv_mobile_text_trace_(p, &g_iosk_.text, what, from, to, (uint32_t)units);
}

/* The same, about what is selected. */
static void lnv_iosk_trace_here_(const char *what, NSUInteger units)
{
    lnv_iosk_trace_(what, lnv_iosk_16_(g_iosk_.text.sel_start), lnv_iosk_16_(g_iosk_.text.sel_end), units);
}

/* What UIKit takes for one character. */
static void lnv_iosk_one_(void *user, int32_t at, int32_t *from, int32_t *to)
{
    NSString *all = (NSString *)user;
    if (at >= 0 && (NSUInteger)at < all.length) {
        const NSRange one = [all rangeOfComposedCharacterSequenceAtIndex:(NSUInteger)at];
        *from = (int32_t)one.location;
        *to = (int32_t)(one.location + one.length);
    }
}

/* The text, and what kind of keyboard goes with it ---------------------------------------------- */

@implementation LnvIosTyping_
- (void)dealloc
{
    [_markedStyle release];
    [_tokenizer release];
    [super dealloc];
}
- (BOOL)canBecomeFirstResponder { return YES; }
/* For touches it is not there. Without user interaction it would get no keys either. */
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent *)event
{
    LNV_UNUSED(point);
    LNV_UNUSED(event);
    return NO;
}
/* Three fingers are the application's: UIKit's undo and copy do not know what the controls have. */
- (UIEditingInteractionConfiguration)editingInteractionConfiguration { return UIEditingInteractionConfigurationNone; }

- (UIKeyboardType)keyboardType
{
    switch (g_iosk_.kind) {
    case LNV_TEXT_INPUT_EMAIL: return UIKeyboardTypeEmailAddress;
    case LNV_TEXT_INPUT_URL: return UIKeyboardTypeURL;
    case LNV_TEXT_INPUT_NUMBER:
        /* The one with digits only has no return key. */
        return g_iosk_.action != LNV_TEXT_ACTION_DEFAULT ? UIKeyboardTypeNumbersAndPunctuation : UIKeyboardTypeASCIICapableNumberPad;
    case LNV_TEXT_INPUT_DECIMAL: return UIKeyboardTypeNumbersAndPunctuation;     /* the decimal pad has no minus */
    default: return UIKeyboardTypeDefault;
    }
}
- (UIReturnKeyType)returnKeyType
{
    switch (g_iosk_.action) {
    case LNV_TEXT_ACTION_DONE: return UIReturnKeyDone;
    case LNV_TEXT_ACTION_NEXT: return UIReturnKeyNext;
    case LNV_TEXT_ACTION_SEARCH: return UIReturnKeySearch;
    case LNV_TEXT_ACTION_SEND: return UIReturnKeySend;
    case LNV_TEXT_ACTION_GO: return UIReturnKeyGo;
    default: return g_iosk_.kind == LNV_TEXT_INPUT_SEARCH ? UIReturnKeySearch : UIReturnKeyDefault;
    }
}
- (BOOL)isSecureTextEntry { return g_iosk_.kind == LNV_TEXT_INPUT_PASSWORD; }
- (UITextAutocorrectionType)autocorrectionType
{
    return g_iosk_.autocorrect ? UITextAutocorrectionTypeDefault : UITextAutocorrectionTypeNo;    /* what the user has set */
}
- (UITextAutocapitalizationType)autocapitalizationType
{
    return g_iosk_.autocorrect && (g_iosk_.kind == LNV_TEXT_INPUT_DEFAULT || g_iosk_.kind == LNV_TEXT_INPUT_MULTILINE)
               ? UITextAutocapitalizationTypeSentences
               : UITextAutocapitalizationTypeNone;
}
- (UITextSpellCheckingType)spellCheckingType { return UITextSpellCheckingTypeNo; }                /* nobody would draw the red line */
- (UITextSmartQuotesType)smartQuotesType { return g_iosk_.autocorrect ? UITextSmartQuotesTypeDefault : UITextSmartQuotesTypeNo; }
- (UITextSmartDashesType)smartDashesType { return g_iosk_.autocorrect ? UITextSmartDashesTypeDefault : UITextSmartDashesTypeNo; }
- (UITextSmartInsertDeleteType)smartInsertDeleteType { return UITextSmartInsertDeleteTypeNo; }
- (UITextInlinePredictionType)inlinePredictionType API_AVAILABLE(ios(17.0))
{
    return UITextInlinePredictionTypeNo;       /* it is composed text for UIKit, and would look like that here */
}
- (UITextContentType)textContentType
{
    switch (g_iosk_.kind) {
    case LNV_TEXT_INPUT_EMAIL: return UITextContentTypeEmailAddress;
    case LNV_TEXT_INPUT_URL: return UITextContentTypeURL;
    case LNV_TEXT_INPUT_PASSWORD: return UITextContentTypePassword;                               /* the key above the keyboard */
    default: return nil;
    }
}

/* ---- UIKeyInput ------------------------------------------------------------------------------- */

- (BOOL)hasText
{
    return g_iosk_.text.len != 0u || !g_iosk_.text.mirrored || g_iosk_.origin != 0u;
}
- (void)insertText:(NSString *)text
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    const char *utf8 = text.UTF8String;
    LnvMobileText_ *t = &g_iosk_.text;
    lnv_iosk_trace_here_("insertText", text.length);
    if (utf8 == NULL || utf8[0] == '\0' || !lnv_iosk_edit_(&p, &id, &ns)) return;
    if ((utf8[0] == '\n' && utf8[1] == '\0' && g_iosk_.kind != LNV_TEXT_INPUT_MULTILINE) || (utf8[0] == '\t' && utf8[1] == '\0')) {
        const bool tab = utf8[0] == '\t';
        (void)lnv_mobile_text_unmark_(p, id, t, ns);
        lnv_mobile_press_(p, id, tab ? LNV_KEY_TAB : LNV_KEY_RETURN, tab ? LNV_SCANCODE_TAB : LNV_SCANCODE_RETURN, 0u, ns);
        g_iosk_.behind = true;
    } else {
        (void)lnv_mobile_text_insert_(p, id, t, ns, utf8, strlen(utf8));
    }
    lnv_iosk_edited_();
}
- (void)deleteBackward
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    LnvMobileText_ *t = &g_iosk_.text;
    int32_t from = 0, to = 0;
    lnv_iosk_trace_here_("deleteBackward", 0u);
    if (!lnv_iosk_edit_(&p, &id, &ns)) return;
    (void)lnv_mobile_text_back_(t, lnv_iosk_one_, lnv_iosk_string_(0, INT32_MAX), &from, &to);
    if (!t->mirrored && t->comp_start < 0) {
        /* The control says nothing of its text, so it gets the key. What is kept here is only for the input method. */
        (void)lnv_mobile_text_replace_(p, id, t, ns, from, to, "", 0u);
        lnv_mobile_press_(p, id, LNV_KEY_BACKSPACE, LNV_SCANCODE_BACKSPACE, 0u, ns);
    } else if (from == to) {
        lnv_mobile_press_(p, id, LNV_KEY_BACKSPACE, LNV_SCANCODE_BACKSPACE, 0u, ns);      /* before the part of the document that is here */
        g_iosk_.behind = true;
    } else {
        (void)lnv_mobile_text_replace_(p, id, t, ns, from, to, "", 0u);
    }
    lnv_iosk_edited_();
}

/* ---- UITextInput: what there is --------------------------------------------------------------- */

- (id<UITextInputDelegate>)inputDelegate { return _teller; }
- (void)setInputDelegate:(id<UITextInputDelegate>)teller { _teller = teller; }
- (id<UITextInputTokenizer>)tokenizer
{
    if (_tokenizer == nil) _tokenizer = [[UITextInputStringTokenizer alloc] initWithTextInput:self];
    return _tokenizer;
}
- (UIView *)textInputView { return self; }
- (NSString *)textInRange:(UITextRange *)range
{
    LnvIosRange_ *r = (LnvIosRange_ *)range;
    return r != nil ? lnv_iosk_string_(r->from, r->to) : @"";
}
- (UITextRange *)selectedTextRange
{
    return lnv_iosk_range_(lnv_iosk_16_(g_iosk_.text.sel_start), lnv_iosk_16_(g_iosk_.text.sel_end));
}
- (UITextRange *)markedTextRange
{
    const LnvMobileText_ *t = &g_iosk_.text;
    return lnv_iosk_composing_() ? lnv_iosk_range_(lnv_iosk_16_((uint32_t)t->comp_start), lnv_iosk_16_((uint32_t)t->comp_end)) : nil;
}
- (NSDictionary<NSAttributedStringKey, id> *)markedTextStyle { return _markedStyle; }
- (void)setMarkedTextStyle:(NSDictionary<NSAttributedStringKey, id> *)style
{
    if (style == _markedStyle) return;
    [_markedStyle release];
    _markedStyle = [style copy];
}
- (UITextPosition *)beginningOfDocument { return lnv_iosk_place_(0); }
- (UITextPosition *)endOfDocument { return lnv_iosk_place_(lnv_iosk_16_(g_iosk_.text.len)); }

/* ---- UITextInput: edits ----------------------------------------------------------------------- */

- (void)setSelectedTextRange:(UITextRange *)range
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    LnvIosRange_ *r = (LnvIosRange_ *)range;
    if (r != nil) lnv_iosk_trace_("setSelectedTextRange", r->from, r->to, 0u);
    if (r == nil || g_iosk_.drag.on || !lnv_iosk_edit_(&p, &id, &ns)) return;
    (void)lnv_mobile_text_select_(p, id, &g_iosk_.text, ns, r->from, r->to);
    lnv_iosk_edited_();
}
- (void)replaceRange:(UITextRange *)range withText:(NSString *)text
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    LnvIosRange_ *r = (LnvIosRange_ *)range;
    const char *utf8 = text.UTF8String;
    if (r != nil) lnv_iosk_trace_("replaceRange", r->from, r->to, text.length);
    if (r == nil || utf8 == NULL || !lnv_iosk_edit_(&p, &id, &ns)) return;
    (void)lnv_mobile_text_replace_(p, id, &g_iosk_.text, ns, r->from, r->to, utf8, strlen(utf8));
    lnv_iosk_edited_();
}
- (void)setMarkedText:(NSString *)text selectedRange:(NSRange)selected
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    const char *utf8 = text != nil ? text.UTF8String : "";
    const NSUInteger len = text.length;
    const NSUInteger from = selected.location <= len ? selected.location : len;           /* NSNotFound, too */
    const NSUInteger many = selected.length <= len - from ? selected.length : len - from;
    lnv_iosk_trace_("setMarkedText", (int32_t)from, (int32_t)(from + many), len);
    if (utf8 == NULL || !lnv_iosk_edit_(&p, &id, &ns)) return;
    (void)lnv_mobile_text_mark_(p, id, &g_iosk_.text, ns, utf8, strlen(utf8), (int32_t)from, (int32_t)(from + many));
    lnv_iosk_edited_();
}
- (void)unmarkText
{
    LnvPlatform *p;
    uint32_t id;
    int64_t ns;
    lnv_iosk_trace_("unmarkText", -1, -1, 0u);
    if (!lnv_iosk_edit_(&p, &id, &ns)) return;
    (void)lnv_mobile_text_unmark_(p, id, &g_iosk_.text, ns);
    lnv_iosk_edited_();
}

/* ---- UITextInput: counting -------------------------------------------------------------------- */

- (UITextRange *)textRangeFromPosition:(UITextPosition *)from toPosition:(UITextPosition *)to
{
    return from != nil && to != nil ? lnv_iosk_range_(((LnvIosPlace_ *)from)->at, ((LnvIosPlace_ *)to)->at) : nil;
}
- (UITextPosition *)positionFromPosition:(UITextPosition *)position offset:(NSInteger)offset
{
    const NSInteger at = position != nil ? (NSInteger)((LnvIosPlace_ *)position)->at + offset : -1;
    return at >= 0 && at <= (NSInteger)lnv_iosk_16_(g_iosk_.text.len) ? lnv_iosk_place_((int32_t)at) : nil;
}
- (UITextPosition *)positionFromPosition:(UITextPosition *)position inDirection:(UITextLayoutDirection)direction offset:(NSInteger)offset
{
    if (direction == UITextLayoutDirectionLeft) return [self positionFromPosition:position offset:-offset];
    if (direction == UITextLayoutDirectionRight) return [self positionFromPosition:position offset:offset];
    return nil;                                    /* only the control knows where its lines are */
}
- (NSComparisonResult)comparePosition:(UITextPosition *)position toPosition:(UITextPosition *)other
{
    const int32_t a = position != nil ? ((LnvIosPlace_ *)position)->at : 0, b = other != nil ? ((LnvIosPlace_ *)other)->at : 0;
    return a < b ? NSOrderedAscending : a > b ? NSOrderedDescending : NSOrderedSame;
}
- (NSInteger)offsetFromPosition:(UITextPosition *)from toPosition:(UITextPosition *)to
{
    return from != nil && to != nil ? (NSInteger)((LnvIosPlace_ *)to)->at - ((LnvIosPlace_ *)from)->at : 0;
}
- (UITextPosition *)positionWithinRange:(UITextRange *)range farthestInDirection:(UITextLayoutDirection)direction
{
    return direction == UITextLayoutDirectionLeft || direction == UITextLayoutDirectionUp ? range.start : range.end;
}
- (UITextRange *)characterRangeByExtendingPosition:(UITextPosition *)position inDirection:(UITextLayoutDirection)direction
{
    const int32_t at = position != nil ? ((LnvIosPlace_ *)position)->at : 0;
    return direction == UITextLayoutDirectionLeft || direction == UITextLayoutDirectionUp ? lnv_iosk_range_(0, at)
                                                                                          : lnv_iosk_range_(at, lnv_iosk_16_(g_iosk_.text.len));
}
- (NSWritingDirection)baseWritingDirectionForPosition:(UITextPosition *)position inDirection:(UITextStorageDirection)direction
{
    LNV_UNUSED(position);
    LNV_UNUSED(direction);
    return NSWritingDirectionNatural;
}
- (void)setBaseWritingDirection:(NSWritingDirection)direction forRange:(UITextRange *)range
{
    LNV_UNUSED(direction);
    LNV_UNUSED(range);
}

/* ---- UITextInput: where it is ----------------------------------------------------------------- */

/* The caret is all the control has said. Empty for the rest, and not CGRectNull: UIKit calculates with it, and it is infinite. */
- (CGRect)caretRectForPosition:(UITextPosition *)position
{
    const LnvRect c = g_iosk_.text.caret;
    const int32_t at = position != nil ? ((LnvIosPlace_ *)position)->at : -1;
    if (at != lnv_iosk_16_(g_iosk_.text.sel_end) && at != lnv_iosk_16_(g_iosk_.text.sel_start)) return CGRectZero;
    return CGRectMake((CGFloat)c.x, (CGFloat)c.y, (CGFloat)c.w, (CGFloat)c.h);
}
- (CGRect)firstRectForRange:(UITextRange *)range
{
    LnvIosRange_ *r = (LnvIosRange_ *)range;
    const int32_t at = lnv_iosk_16_(g_iosk_.text.sel_end);
    return r != nil && r->from <= at && at <= r->to ? [self caretRectForPosition:lnv_iosk_place_(at)] : CGRectZero;
}
- (NSArray<UITextSelectionRect *> *)selectionRectsForRange:(UITextRange *)range
{
    LNV_UNUSED(range);
    return @[];
}
- (UITextPosition *)closestPositionToPoint:(CGPoint)point
{
    LNV_UNUSED(point);
    return nil;
}
- (UITextPosition *)closestPositionToPoint:(CGPoint)point withinRange:(UITextRange *)range
{
    LNV_UNUSED(point);
    LNV_UNUSED(range);
    return nil;
}
- (UITextRange *)characterRangeAtPoint:(CGPoint)point
{
    LNV_UNUSED(point);
    return nil;
}

/* ---- The space bar as a trackpad -------------------------------------------------------------- */

- (void)beginFloatingCursorAtPoint:(CGPoint)point
{
    lnv_iosk_trace_here_("beginFloatingCursor", 0u);
    lnv_mobile_drag_begin_(&g_iosk_.drag, &g_iosk_.text, g_iosk_.kind == LNV_TEXT_INPUT_MULTILINE, (float)point.x, (float)point.y);
}
- (void)updateFloatingCursorAtPoint:(CGPoint)point
{
    lnv_mobile_drag_move_(&g_iosk_.drag, (float)point.x, (float)point.y);
    lnv_ios_kick_();
}
- (void)endFloatingCursor
{
    lnv_mobile_drag_end_(&g_iosk_.drag);
    lnv_iosk_trace_here_("endFloatingCursor", 0u);
    if (!g_iosk_.untold) return;
    g_iosk_.untold = false;
    g_iosk_.telling = true;
    [_teller selectionWillChange:self];
    [_teller selectionDidChange:self];
    g_iosk_.telling = false;
}
@end

/* ---- What the application says ---------------------------------------------------------------- */

static void lnv_iosk_will_(LnvMobileNews_ news)
{
    LnvIosTyping_ *v = g_iosk_.typing;
    g_iosk_.telling = true;
    if (news == LNV_MOBILE_NEWS_TEXT_) [[v inputDelegate] textWillChange:v];
    if (news != LNV_MOBILE_NEWS_NONE_) [[v inputDelegate] selectionWillChange:v];
    g_iosk_.telling = false;
}

static void lnv_iosk_did_(LnvMobileNews_ news)
{
    LnvIosTyping_ *v = g_iosk_.typing;
    if (news == LNV_MOBILE_NEWS_TEXT_) lnv_iosk_trace_here_("told of another text,", (NSUInteger)lnv_iosk_16_(g_iosk_.text.len));
    else if (news == LNV_MOBILE_NEWS_SELECTION_) lnv_iosk_trace_here_("told of another selection,", 0u);
    g_iosk_.telling = true;
    if (news != LNV_MOBILE_NEWS_NONE_) [[v inputDelegate] selectionDidChange:v];
    if (news == LNV_MOBILE_NEWS_TEXT_) [[v inputDelegate] textDidChange:v];
    g_iosk_.telling = false;
}

static void lnv_iosk_close_(void)
{
    LnvIosText_ *k = &g_iosk_;
    const bool had = k->text.open && (k->text.len != 0u || k->text.comp_start >= 0);
    if (!k->text.open) return;
    lnv_mobile_drag_end_(&k->drag);
    k->untold = false;
    lnv_iosk_will_(had ? LNV_MOBILE_NEWS_TEXT_ : LNV_MOBILE_NEWS_NONE_);
    lnv_mobile_text_close_(&k->text);
    lnv_iosk_did_(had ? LNV_MOBILE_NEWS_TEXT_ : LNV_MOBILE_NEWS_NONE_);
    k->origin = 0u;
    k->ask = ASK_HIDE;
}

LnvResult lnv_ios_window_set_text_input_ex(LnvPlatform *p, LnvPlatformWindow *w, const LnvTextInputConfig *cfg)
{
    LnvIosText_ *k = &g_iosk_;
    LnvMobileNews_ news;
    bool first, other;
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    if (!cfg->enabled) {
        lnv_iosk_close_();
        lnv_ios_kick_();
        return LNV_OK;
    }
    first = !k->text.open;
    other = cfg->kind != k->kind || cfg->action != k->action || cfg->autocorrect != k->autocorrect;
    if (!first && !other && lnv_mobile_text_only_caret_(&k->text, cfg)) return LNV_OK;
    k->kind = cfg->kind;
    k->action = cfg->action;
    k->autocorrect = cfg->autocorrect;
    if (other) k->other_keys = true;
    news = lnv_mobile_text_news_(&k->text, cfg);
    if (news == LNV_MOBILE_NEWS_SELECTION_ && k->drag.on) {
        k->untold = true;                          /* our own arrows; UIKit would end the drag if it heard of each */
        news = LNV_MOBILE_NEWS_NONE_;
    }
    lnv_iosk_will_(news);
    (void)lnv_mobile_text_take_(&k->text, cfg);
    k->text.open = true;
    k->origin = cfg->mirror_utf8 != NULL ? cfg->mirror_origin_byte : 0u;
    lnv_iosk_did_(news);
    /* The user may have put the keyboard away with its own key; it comes back when they touch the field, and not with every change. */
    if (first || (!k->typing.isFirstResponder && lnv_time_now_ns() - lnv_ios_last_touch_() < LNV_NS_PER_SEC)) k->ask = ASK_SHOW;
    lnv_ios_kick_();
    return LNV_OK;
}

LnvResult lnv_ios_window_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    cfg.enabled = enabled;
    cfg.caret_dip = caret;
    return lnv_ios_window_set_text_input_ex(p, w, &cfg);
}

int64_t lnv_ios_text_before_(int64_t now)
{
    LnvIosText_ *k = &g_iosk_;
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    int64_t next;
    if (k->moving != 0u) lnv_ios_insets_changed_();
    if (w == NULL) return INT64_MAX;
    next = lnv_mobile_keys_repeat_(p, w->id, &k->keys, lnv_iosk_composing_(), now);
    if (lnv_mobile_drag_step_(p, w->id, &k->drag, &k->text, now) || k->moving != 0u) next = 0;
    return next;
}

void lnv_ios_text_after_(void)
{
    LnvIosText_ *k = &g_iosk_;
    const int ask = k->ask;
    void *was = lnv_ios_editing_view_();
    k->behind = false;
    k->ask = ASK_NOTHING;
    if (ask == ASK_SHOW && !k->typing.isFirstResponder) {
        k->other_keys = false;
        (void)[k->typing becomeFirstResponder];
    } else if (ask == ASK_HIDE && k->typing.isFirstResponder) {
        k->other_keys = false;
        (void)[k->typing resignFirstResponder];
        (void)[k->idle becomeFirstResponder];
    } else if (k->other_keys) {
        k->other_keys = false;
        if (k->typing.isFirstResponder) [k->typing reloadInputViews];
    }
    if (lnv_ios_editing_view_() != was || (ask != ASK_NOTHING && was != NULL)) lnv_ios_editing_changed_();
}

void *lnv_ios_editing_view_(void)
{
    const LnvIosText_ *k = &g_iosk_;
    return k->text.open && k->typing.isFirstResponder ? k->typing : NULL;
}

void lnv_ios_text_let_go_(void)
{
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    if (w != NULL) lnv_mobile_keys_release_(p, w->id, &g_iosk_.keys, lnv_time_now_ns());
    else memset(&g_iosk_.keys, 0, sizeof(g_iosk_.keys));
    lnv_mobile_drag_end_(&g_iosk_.drag);
}

/* ---- Keys ------------------------------------------------------------------------------------- */

NSSet<UIPress *> *lnv_ios_presses_(NSSet<UIPress *> *presses, bool down)
{
    NSMutableSet<UIPress *> *rest = [NSMutableSet setWithCapacity:presses.count];
    LnvIosText_ *k = &g_iosk_;
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    const int64_t now = lnv_time_now_ns();
    for (UIPress *press in presses) {
        UIKey *key = press.key;
        bool pass = true;
        if (key != nil && w != NULL) {
            if (down) {
                LnvMobileKey_ one;
                one.usage = (uint32_t)key.keyCode;
                one.plain = key.charactersIgnoringModifiers.UTF8String;
                one.mods = lnv_ios_mods_(key.modifierFlags);
                one.typing = k->text.open && k->typing.isFirstResponder;
                one.composing = one.typing && lnv_iosk_composing_();
                one.ns = now;
                pass = lnv_mobile_key_down_(p, w->id, &k->keys, &one);
                if (!pass && one.typing) k->behind = true;
            } else {
                pass = lnv_mobile_key_up_(p, w->id, &k->keys, (uint32_t)key.keyCode, lnv_ios_mods_(key.modifierFlags), now);
            }
        }
        if (pass) [rest addObject:press];
    }
    lnv_ios_kick_();
    return rest;
}

/* ---- How high the keyboard is ----------------------------------------------------------------- */

@interface LnvIosKeyboardWatch_ : NSObject
- (void)moves:(NSNotification *)note;
@end

static UIScreen *lnv_iosk_screen_(void)
{
    UIWindowScene *scene = g_iosk_.view.window.windowScene;
    return scene != nil ? scene.screen : [UIScreen mainScreen];
}

static LnvRect lnv_iosk_rect_(CGRect r)
{
    return lnv_rect((float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height);
}

/* What the keyboard is going to cover, where the view is now. */
static float lnv_iosk_goal_(void)
{
    UIView *v = g_iosk_.view;
    UIScreen *screen = lnv_iosk_screen_();
    if (v.window == nil || CGRectIsEmpty(g_iosk_.keyboard)) return 0.0f;
    return lnv_mobile_keyboard_cover_(lnv_iosk_rect_(v.bounds), lnv_iosk_rect_([v convertRect:screen.bounds fromCoordinateSpace:screen.coordinateSpace]),
                                      lnv_iosk_rect_([v convertRect:g_iosk_.keyboard fromCoordinateSpace:screen.coordinateSpace]));
}

float lnv_ios_keyboard_cover_(void)
{
    LnvIosText_ *k = &g_iosk_;
    if (k->moving != 0u) {
        CALayer *seen = k->probe.layer.presentationLayer;
        if (seen != nil) return (float)seen.bounds.size.height;
    }
    return k->cover;
}

void lnv_ios_keyboard_measure_(void)
{
    LnvIosText_ *k = &g_iosk_;
    const float goal = lnv_iosk_goal_();
    if (goal == k->cover) return;
    k->cover = goal;
    [k->probe.layer removeAllAnimations];          /* turned: it is there at once, like everything else */
    k->probe.frame = CGRectMake(0.0, 0.0, 1.0, (CGFloat)goal);
    lnv_ios_insets_changed_();
}

@implementation LnvIosKeyboardWatch_
- (void)moves:(NSNotification *)note
{
    LnvIosText_ *k = &g_iosk_;
    const double secs = [note.userInfo[UIKeyboardAnimationDurationUserInfoKey] doubleValue];
    const NSUInteger curve = (NSUInteger)[note.userInfo[UIKeyboardAnimationCurveUserInfoKey] integerValue];
    NSValue *where = note.userInfo[UIKeyboardFrameEndUserInfoKey];
    const bool hides = [note.name isEqualToString:UIKeyboardWillHideNotification];
    float goal;
    if (where == nil) return;
    k->keyboard = hides ? CGRectZero : where.CGRectValue;
    goal = lnv_iosk_goal_();
    if (goal == k->cover) return;
    k->cover = goal;
    if (secs > 0.0 && k->view.window != nil) {
        k->moving += 1u;
        /* The same curve, which is none of the public ones, so that what is above the keyboard goes with it. */
        [UIView animateWithDuration:secs
                              delay:0.0
                            options:(UIViewAnimationOptions)(curve << 16) | UIViewAnimationOptionBeginFromCurrentState
                         animations:^{ g_iosk_.probe.frame = CGRectMake(0.0, 0.0, 1.0, (CGFloat)goal); }
                         completion:^(BOOL finished) {
                             LNV_UNUSED(finished);
                             g_iosk_.moving -= 1u;
                             lnv_ios_insets_changed_();
                         }];
    } else {
        k->probe.frame = CGRectMake(0.0, 0.0, 1.0, (CGFloat)goal);
    }
    lnv_ios_insets_changed_();
}
@end

void lnv_ios_text_attach_(UIView *view, UIResponder *idle)
{
    LnvIosText_ *k = &g_iosk_;
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    LnvIosKeyboardWatch_ *watch;
    if (k->view != nil) return;                    /* there is one view for as long as the program runs */
    k->view = view;
    k->idle = idle;
    k->probe = [[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 1.0, 0.0)];
    k->probe.userInteractionEnabled = NO;
    [view addSubview:k->probe];
    k->typing = [[LnvIosTyping_ alloc] initWithFrame:view.bounds];     /* as large, so that its points are the window's */
    k->typing.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    k->typing.opaque = NO;
    /* The buttons above an iPad's keyboard would send undo and paste, which only the controls know how to do. */
    k->typing.inputAssistantItem.leadingBarButtonGroups = @[];
    k->typing.inputAssistantItem.trailingBarButtonGroups = @[];
    [view addSubview:k->typing];
    watch = [[LnvIosKeyboardWatch_ alloc] init];                       /* for good */
    [center addObserver:watch selector:@selector(moves:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [center addObserver:watch selector:@selector(moves:) name:UIKeyboardWillHideNotification object:nil];
}

#endif /* LNV_PLATFORM_HAS_IOS */
