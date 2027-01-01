/*
 * The device-test on iOS: see device.h. Manual reference counting, as in src/platform/backend_ios.m (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "device.h"

#include "lunivect/folders.h"

#import <AVFoundation/AVFoundation.h>
#import <MediaPlayer/MediaPlayer.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

static UIView *dt_view(const LnvPlatformWindow *window)
{
    LnvNativeSurface s;
    memset(&s, 0, sizeof(s));
    if (lnv_platform_window_native_surface(window, &s) != LNV_OK || s.kind != LNV_NATIVE_SURFACE_UIKIT) return nil;
    return (UIView *)s.window;
}

static void dt_copy(char *out, size_t cap, NSString *text)
{
    if (text == nil || ![text getCString:out maxLength:cap encoding:NSUTF8StringEncoding]) out[0] = '\0';
}

/* ==== What it is ============================================================================== */

void dt_device_read(DtDevice *out)
{
    UIScreen *screen = [UIScreen mainScreen];
    NSProcessInfo *process = [NSProcessInfo processInfo];
    UIDevice *device = [UIDevice currentDevice];             /* its `name` is what the user has called it: not that */
    const char *simulated = getenv("SIMULATOR_MODEL_IDENTIFIER");
    struct utsname u;                                         /* neither is u.nodename */
    memset(out, 0, sizeof(*out));
    out->simulated = simulated != NULL;
    if (simulated != NULL) {
        dt_copy(out->model, sizeof(out->model), [NSString stringWithFormat:@"%s（模拟器）", simulated]);
    } else if (uname(&u) == 0) {
        dt_copy(out->model, sizeof(out->model), [NSString stringWithFormat:@"%s（真机）", u.machine]);
    }
    dt_copy(out->system, sizeof(out->system), [NSString stringWithFormat:@"%@ %@", device.systemName, device.systemVersion]);
    dt_copy(out->gamut, sizeof(out->gamut), screen.traitCollection.displayGamut == UIDisplayGamutP3 ? @"P3" : @"sRGB");
    dt_copy(out->build, sizeof(out->build), [[NSBundle mainBundle] objectForInfoDictionaryKey:@"LNVCommit"]);
    dt_copy(out->bench, sizeof(out->bench), [[NSBundle mainBundle] objectForInfoDictionaryKey:@"LNVBench"]);
    out->pixel_w = (uint32_t)screen.nativeBounds.size.width;
    out->pixel_h = (uint32_t)screen.nativeBounds.size.height;
    out->scale = (float)screen.nativeScale;
    out->max_fps = (uint32_t)screen.maximumFramesPerSecond;
    if (@available(iOS 16.0, *)) out->headroom = (float)screen.potentialEDRHeadroom;
    out->low_power = process.lowPowerModeEnabled;
    out->hot = process.thermalState >= NSProcessInfoThermalStateSerious;
    switch (process.thermalState) {
    case NSProcessInfoThermalStateNominal: dt_copy(out->heat, sizeof(out->heat), @"正常"); break;
    case NSProcessInfoThermalStateFair: dt_copy(out->heat, sizeof(out->heat), @"微热"); break;
    case NSProcessInfoThermalStateSerious: dt_copy(out->heat, sizeof(out->heat), @"热"); break;
    default: dt_copy(out->heat, sizeof(out->heat), @"过热"); break;
    }
}

/* ==== Who waits for whom ====================================================================== */

/* Lunivect has no such numbers to give, and needs none: they are looked up where they are made, by standing in the way of two methods. */
static struct {
    DtPace now;
    double interval, wait;       /* s, of all together */
    id (*next)(id, SEL);
    void (*tick)(id, SEL, CADisplayLink *);
} g_pace;

static id dt_next_drawable(id self, SEL cmd)
{
    const CFTimeInterval from = CACurrentMediaTime();
    id drawable = g_pace.next(self, cmd);
    const double took = CACurrentMediaTime() - from;
    g_pace.now.pictures += 1u;
    g_pace.wait += took;
    if (took * 1000.0 > g_pace.now.worst_wait_ms) g_pace.now.worst_wait_ms = took * 1000.0;
    return drawable;
}

static void dt_tick(id self, SEL cmd, CADisplayLink *link)
{
    g_pace.now.calls += 1u;
    g_pace.interval += link.targetTimestamp - link.timestamp;
    g_pace.now.asked = link.preferredFrameRateRange.preferred;
    g_pace.tick(self, cmd, link);
}

static CAMetalLayer *dt_layer(const LnvPlatformWindow *window)
{
    CALayer *layer = dt_view(window).layer;
    return [layer isKindOfClass:[CAMetalLayer class]] ? (CAMetalLayer *)layer : nil;
}

LnvResult dt_device_pace_begin(const LnvPlatformWindow *window, uint32_t drawables)
{
    CAMetalLayer *layer = dt_layer(window);
    if (layer == nil) return LNV_ERR_UNSUPPORTED;
    if (g_pace.next == NULL) {
        Method next = class_getInstanceMethod([CAMetalLayer class], @selector(nextDrawable));
        Method tick = class_getInstanceMethod(NSClassFromString(@"LnvIosTicker_"), @selector(tick:));
        if (next == NULL || tick == NULL) return LNV_ERR_UNSUPPORTED;
        g_pace.next = (id (*)(id, SEL))method_getImplementation(next);
        g_pace.tick = (void (*)(id, SEL, CADisplayLink *))method_getImplementation(tick);
        (void)method_setImplementation(next, (IMP)dt_next_drawable);
        (void)method_setImplementation(tick, (IMP)dt_tick);
    }
    if (drawables != 0u) layer.maximumDrawableCount = drawables;
    memset(&g_pace.now, 0, sizeof(g_pace.now));
    g_pace.interval = g_pace.wait = 0.0;
    return LNV_OK;
}

LnvResult dt_device_pace(const LnvPlatformWindow *window, DtPace *out)
{
    CAMetalLayer *layer = dt_layer(window);
    memset(out, 0, sizeof(*out));
    if (layer == nil || g_pace.next == NULL) return LNV_ERR_UNSUPPORTED;
    *out = g_pace.now;
    out->drawables = (uint32_t)layer.maximumDrawableCount;
    if (out->calls > 0u) out->interval_ms = g_pace.interval * 1000.0 / out->calls;
    if (out->pictures > 0u) out->wait_ms = g_pace.wait * 1000.0 / out->pictures;
    return LNV_OK;
}

LnvResult dt_device_documents(LnvStrBuf *out)
{
    return lnv_folder_path(NULL, LNV_FOLDER_DOCUMENTS, NULL, out);
}

LnvResult dt_device_share(const LnvPlatformWindow *window, const char *path)
{
    UIView *view = dt_view(window);
    UIViewController *from = view.window.rootViewController;
    UIActivityViewController *sheet;
    NSURL *file = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    if (from == nil) return LNV_ERR_UNSUPPORTED;
    if (from.presentedViewController != nil) return LNV_OK;  /* pressed twice */
    sheet = [[UIActivityViewController alloc] initWithActivityItems:[NSArray arrayWithObject:file] applicationActivities:nil];
    /* On an iPad it hangs at a place of the view, and the system throws without one. */
    sheet.popoverPresentationController.sourceView = view;
    sheet.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(view.bounds), CGRectGetMidY(view.bounds), 1.0, 1.0);
    sheet.popoverPresentationController.permittedArrowDirections = 0;
    [from presentViewController:sheet animated:YES completion:nil];
    [sheet release];
    return LNV_OK;
}

/* ==== When it crashes ========================================================================= */

static int g_dt_fd = -1;
static intptr_t g_dt_slide;

static void dt_put(const char *text) { (void)!write(g_dt_fd, text, strlen(text)); }

static void dt_put_hex(uintptr_t v)
{
    char text[20];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do {
        text[--i] = "0123456789abcdef"[v & 15u];
        v >>= 4u;
    } while (v != 0u);
    dt_put(" 0x");
    dt_put(text + i);
}

/* Only write(): the program is broken. The addresses are as in the file of the program: `atos -o device-test.dSYM <address>` names them. */
static void dt_on_signal(int number)
{
    void *at[40];
    char digits[3];
    int i, n;
    digits[0] = (char)('0' + number / 10 % 10);
    digits[1] = (char)('0' + number % 10);
    digits[2] = '\0';
    dt_put("\n崩溃：信号 ");
    dt_put(digits);
    n = backtrace(at, 40);
    for (i = 0; i < n; ++i) dt_put_hex((uintptr_t)at[i] - (uintptr_t)g_dt_slide);
    dt_put("\n");
    (void)raise(number);                                     /* the handler is gone (SA_RESETHAND): now it ends, and iOS writes its own report */
}

static void dt_on_exception(NSException *e)
{
    dt_put("\n崩溃：");
    dt_put(e.name.UTF8String != NULL ? e.name.UTF8String : "?");
    dt_put("：");
    dt_put(e.reason.UTF8String != NULL ? e.reason.UTF8String : "?");
    for (NSNumber *n in e.callStackReturnAddresses) dt_put_hex((uintptr_t)n.unsignedLongLongValue - (uintptr_t)g_dt_slide);
    dt_put("\n");
}

void dt_device_catch_crashes(const char *path)
{
    static const int numbers[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGTRAP, SIGFPE, SIGSYS};
    static unsigned char other_stack[64u * 1024u];           /* the own one may be what is full */
    stack_t st;
    struct sigaction a;
    size_t i;
    g_dt_fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (g_dt_fd < 0) return;
    g_dt_slide = _dyld_get_image_vmaddr_slide(0);
    memset(&st, 0, sizeof(st));
    st.ss_sp = other_stack;
    st.ss_size = sizeof(other_stack);
    (void)sigaltstack(&st, NULL);
    memset(&a, 0, sizeof(a));
    a.sa_handler = dt_on_signal;
    a.sa_flags = (int)SA_RESETHAND | SA_ONSTACK;
    (void)sigemptyset(&a.sa_mask);
    for (i = 0u; i < sizeof(numbers) / sizeof(numbers[0]); ++i) (void)sigaction(numbers[i], &a, NULL);
    NSSetUncaughtExceptionHandler(dt_on_exception);
}

/* ==== For --self-test ========================================================================= */

static bool g_turn_refused;

bool dt_device_turn_refused(void) { return g_turn_refused; }

LnvResult dt_device_turn(const LnvPlatformWindow *window, bool landscape)
{
    UIWindowScene *scene = dt_view(window).window.windowScene;
    g_turn_refused = false;
    if (scene == nil) return LNV_ERR_UNSUPPORTED;
    if (@available(iOS 16.0, *)) {
        UIWindowSceneGeometryPreferencesIOS *to = [[UIWindowSceneGeometryPreferencesIOS alloc]
            initWithInterfaceOrientations:landscape ? UIInterfaceOrientationMaskLandscapeRight : UIInterfaceOrientationMaskPortrait];
        [scene requestGeometryUpdateWithPreferences:to errorHandler:^(NSError *error) {
            fprintf(stderr, "the window is not turned: %s\n", error.localizedDescription.UTF8String);
            dispatch_async(dispatch_get_main_queue(), ^{ g_turn_refused = true; });
        }];
        [to release];
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

/* A finger that is nowhere: what a view asks a UITouch for is answered here. */
@interface DtTouch : UITouch {
@public
    CGPoint _at;
    NSTimeInterval _when;
    UITouchPhase _how;
}
@end
@implementation DtTouch
- (CGPoint)locationInView:(UIView *)view { LNV_UNUSED(view); return _at; }
- (CGPoint)preciseLocationInView:(UIView *)view { LNV_UNUSED(view); return _at; }
- (NSTimeInterval)timestamp { return _when; }
- (UITouchPhase)phase { return _how; }
- (UITouchType)type { return UITouchTypeDirect; }
- (CGFloat)force { return 0.0; }
- (CGFloat)maximumPossibleForce { return 0.0; }
@end

@interface DtTouchEvent : UIEvent {
@public
    NSArray<NSArray<UITouch *> *> *_places;                  /* of finger i; borrowed */
    NSArray<UITouch *> *_fingers;
}
@end
@implementation DtTouchEvent
- (NSArray<UITouch *> *)coalescedTouchesForTouch:(UITouch *)touch
{
    const NSUInteger i = [_fingers indexOfObjectIdenticalTo:touch];
    return i != NSNotFound && i < _places.count ? [_places objectAtIndex:i] : nil;
}
- (UIKeyModifierFlags)modifierFlags { return 0; }
- (UIEventButtonMask)buttonMask { return 0; }
@end

LnvResult dt_device_touch(const LnvPlatformWindow *window, uint32_t what, const LnvVec2 *at, uint32_t count)
{
    static DtTouch *finger[DT_TOUCHES];
    static NSTimeInterval clock;
    UIView *view = dt_view(window);
    NSMutableArray *fingers = [NSMutableArray array], *places = [NSMutableArray array];
    DtTouchEvent *event;
    uint32_t i, k;
    if (view == nil || count == 0u || count > DT_TOUCHES) return LNV_ERR_UNSUPPORTED;
    /* A movement of a third of a second that has just been: everything of it is told at once. */
    if (what == DT_TOUCH_DOWN) clock = CACurrentMediaTime() - 0.4;
    for (i = 0u; i < count; ++i) {
        NSMutableArray *all = [NSMutableArray array];
        CGPoint before;
        if (finger[i] == nil) finger[i] = [[DtTouch alloc] init];
        before = finger[i]->_at;
        if (what == DT_TOUCH_MOVE) {
            for (k = 1u; k <= 4u; ++k) {
                DtTouch *place = [[DtTouch alloc] init];
                place->_at = CGPointMake(before.x + (at[i].x - before.x) * k / 4.0, before.y + (at[i].y - before.y) * k / 4.0);
                place->_when = clock + k / 240.0;
                place->_how = UITouchPhaseMoved;
                [all addObject:place];
                [place release];
            }
        }
        finger[i]->_at = CGPointMake(at[i].x, at[i].y);
        finger[i]->_when = clock + (what == DT_TOUCH_DOWN ? 0.0 : 4.0 / 240.0);
        finger[i]->_how = what == DT_TOUCH_DOWN ? UITouchPhaseBegan : what == DT_TOUCH_MOVE ? UITouchPhaseMoved
                          : what == DT_TOUCH_UP ? UITouchPhaseEnded : UITouchPhaseCancelled;
        [fingers addObject:finger[i]];
        [places addObject:all];
    }
    if (what != DT_TOUCH_DOWN) clock += 4.0 / 240.0;
    event = [[DtTouchEvent alloc] init];
    event->_places = places;
    event->_fingers = fingers;
    switch (what) {
    case DT_TOUCH_DOWN: [view touchesBegan:[NSSet setWithArray:fingers] withEvent:event]; break;
    case DT_TOUCH_MOVE: [view touchesMoved:[NSSet setWithArray:fingers] withEvent:event]; break;
    case DT_TOUCH_UP: [view touchesEnded:[NSSet setWithArray:fingers] withEvent:event]; break;
    default: [view touchesCancelled:[NSSet setWithArray:fingers] withEvent:event]; break;
    }
    [event release];
    return LNV_OK;
}

/* ==== Typing ================================================================================= */

/* The view that has the keyboard: a message to nobody in particular goes to the first responder. */
static UIView<UITextInput> *g_typing;

@interface UIResponder (DtTyping)
- (void)dtWhoTypes:(id)sender;
@end
@implementation UIResponder (DtTyping)
- (void)dtWhoTypes:(id)sender
{
    LNV_UNUSED(sender);
    if ([self isKindOfClass:[UIView class]] && [self conformsToProtocol:@protocol(UITextInput)]) g_typing = (UIView<UITextInput> *)self;
}
@end

static UIView<UITextInput> *dt_typing(void)
{
    g_typing = nil;
    (void)[[UIApplication sharedApplication] sendAction:@selector(dtWhoTypes:) to:nil from:nil forEvent:nil];
    return g_typing;
}

static UILabel *g_words;

bool dt_device_after(uint32_t ms, void (*fn)(void *user), void *user)
{
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * (int64_t)NSEC_PER_MSEC), dispatch_get_main_queue(), user, fn);
    return true;
}

void dt_device_words(const LnvPlatformWindow *window, const char *text)
{
    UIView *view = dt_view(window);
    [g_words removeFromSuperview];
    [g_words release];
    g_words = nil;
    if (text == NULL || view == nil) return;
    g_words = [[UILabel alloc] initWithFrame:CGRectInset(view.bounds, 40.0, 160.0)];
    g_words.numberOfLines = 0;
    g_words.textAlignment = NSTextAlignmentCenter;
    g_words.textColor = UIColor.labelColor;
    g_words.backgroundColor = UIColor.systemBackgroundColor;
    g_words.text = [NSString stringWithUTF8String:text];
    [view addSubview:g_words];
}

/* The key on the keyboard. This is private, and the library has nothing of the kind: a program that calls deleteBackward itself never sees
 * that the keyboard selects something first, and it was there that a flag was cut in two. */
static LnvResult dt_press_delete(void)
{
    const Class keyboard = NSClassFromString(@"UIKeyboardImpl");
    const SEL active = NSSelectorFromString(@"activeInstance"), press = NSSelectorFromString(@"handleDelete");
    id k = [keyboard respondsToSelector:active] ? ((id(*)(id, SEL))objc_msgSend)(keyboard, active) : nil;
    if (![k respondsToSelector:press]) return LNV_ERR_UNSUPPORTED;
    ((void (*)(id, SEL))objc_msgSend)(k, press);
    return LNV_OK;
}

static UITextField *g_plain;

LnvResult dt_device_plain_begin(const LnvPlatformWindow *window)
{
    UIView *view = dt_view(window), *around = view.window;
    if (g_plain != nil || around == nil) return LNV_ERR_PRECONDITION;
    g_plain = [[UITextField alloc] initWithFrame:CGRectMake(20.0, 120.0, 280.0, 44.0)];
    g_plain.backgroundColor = UIColor.systemBackgroundColor;
    g_plain.borderStyle = UITextBorderStyleRoundedRect;
    g_plain.autocorrectionType = UITextAutocorrectionTypeNo;
    g_plain.spellCheckingType = UITextSpellCheckingTypeNo;
    g_plain.autocapitalizationType = UITextAutocapitalizationTypeNone;
    g_plain.accessibilityLabel = @"系统的框";
    /* Next to our view and not in it: that says itself what is in it, and a reader does not look for more. */
    [around addSubview:g_plain];
    if ([g_plain becomeFirstResponder]) return LNV_OK;
    dt_device_plain_end();
    return LNV_ERR_IO;
}

LnvResult dt_device_plain_set(const char *text)
{
    if (g_plain == nil) return LNV_ERR_PRECONDITION;
    g_plain.text = [NSString stringWithUTF8String:text];
    g_plain.selectedTextRange = [g_plain textRangeFromPosition:g_plain.endOfDocument toPosition:g_plain.endOfDocument];
    return LNV_OK;
}

void dt_device_plain_end(void)
{
    (void)[g_plain resignFirstResponder];
    [g_plain removeFromSuperview];
    [g_plain release];
    g_plain = nil;
}

LnvResult dt_device_type(DtTypeWhat what, const char *text, LnvVec2 at)
{
    UIView<UITextInput> *v = dt_typing();
    NSString *s = [NSString stringWithUTF8String:text];
    UITextRange *range;
    if (v == nil) return LNV_ERR_PRECONDITION;
    switch (what) {
    case DT_TYPE_INSERT: [v insertText:s]; break;
    case DT_TYPE_MARK: [v setMarkedText:s selectedRange:NSMakeRange(s.length, 0u)]; break;
    case DT_TYPE_UNMARK: [v unmarkText]; break;
    case DT_TYPE_DELETE: [v deleteBackward]; break;
    case DT_TYPE_PRESS_DELETE: return dt_press_delete();
    case DT_TYPE_REPLACE:
    case DT_TYPE_SELECT:
        range = [v textRangeFromPosition:[v positionFromPosition:v.beginningOfDocument offset:(NSInteger)at.x]
                              toPosition:[v positionFromPosition:v.beginningOfDocument offset:(NSInteger)at.y]];
        if (what == DT_TYPE_SELECT) v.selectedTextRange = range;
        else [v replaceRange:at.x < at.y ? range : [v textRangeFromPosition:v.beginningOfDocument toPosition:v.endOfDocument] withText:s];
        break;
    case DT_TYPE_DRAG_BEGIN: [v beginFloatingCursorAtPoint:CGPointMake(at.x, at.y)]; break;
    case DT_TYPE_DRAG_TO: [v updateFloatingCursorAtPoint:CGPointMake(at.x, at.y)]; break;
    default: [v endFloatingCursor]; break;
    }
    return LNV_OK;
}

static const char *dt_between(UIView<UITextInput> *v, UITextPosition *from, UITextPosition *to)
{
    const char *s = [v textInRange:[v textRangeFromPosition:from toPosition:to]].UTF8String;
    return s != NULL ? s : "\xef\xbf\xbd";       /* half of a character */
}

LnvResult dt_device_typed(LnvStrBuf *out)
{
    UIView<UITextInput> *v = dt_typing();
    if (v == nil) return LNV_ERR_PRECONDITION;
    return out == NULL ? LNV_OK : lnv_strbuf_append_cstr(out, dt_between(v, v.beginningOfDocument, v.endOfDocument));
}

bool dt_device_takes_locale(void) { return false; }
bool dt_device_keeps_typed(void) { return false; }

LnvResult dt_device_typed_selection(uint32_t *from, uint32_t *to)
{
    UIView<UITextInput> *v = dt_typing();
    UITextRange *s = v.selectedTextRange;
    *from = *to = 0u;
    if (s == nil) return LNV_ERR_PRECONDITION;
    *from = (uint32_t)strlen(dt_between(v, v.beginningOfDocument, s.start));
    *to = (uint32_t)strlen(dt_between(v, v.beginningOfDocument, s.end));
    return LNV_OK;
}

LnvResult dt_device_typed_marked(uint32_t *from, uint32_t *to)
{
    UIView<UITextInput> *v = dt_typing();
    UITextRange *m = v.markedTextRange;
    *from = *to = 0u;
    if (v == nil) return LNV_ERR_PRECONDITION;
    if (m == nil) return LNV_ERR_NOT_FOUND;
    *from = (uint32_t)strlen(dt_between(v, v.beginningOfDocument, m.start));
    *to = (uint32_t)strlen(dt_between(v, v.beginningOfDocument, m.end));
    return LNV_OK;
}

static UIDocumentPickerViewController *dt_picker(const LnvPlatformWindow *window)
{
    UIViewController *top = dt_view(window).window.rootViewController.presentedViewController;
    if (![top isKindOfClass:[UIDocumentPickerViewController class]] || top.isBeingPresented || top.isBeingDismissed) return nil;
    return (UIDocumentPickerViewController *)top;
}

LnvResult dt_device_open_with(const char *path)
{
    LNV_UNUSED(path);
    return LNV_ERR_UNSUPPORTED;                                 /* only another program can */
}

const char *dt_device_slow_file(uint32_t *out_size)
{
    *out_size = 0u;
    return NULL;
}

void dt_device_pick_next(const char *path) { LNV_UNUSED(path); }

bool dt_device_picking(const LnvPlatformWindow *window) { return dt_picker(window) != nil; }

LnvResult dt_device_pick(const LnvPlatformWindow *window, const char *path)
{
    UIDocumentPickerViewController *picker = [[dt_picker(window) retain] autorelease];
    id<UIDocumentPickerDelegate> hears = [[picker.delegate retain] autorelease];
    if (picker == nil) return LNV_ERR_PRECONDITION;
    [picker dismissViewControllerAnimated:YES completion:nil];
    if (path != NULL) [hears documentPicker:picker didPickDocumentsAtURLs:@[[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]]]];
    else [hears documentPickerWasCancelled:picker];
    return LNV_OK;
}

/* ==== Listening =============================================================================== */

bool dt_device_later(void (*fn)(void *user), void *user)
{
    dispatch_async_f(dispatch_get_main_queue(), user, fn);
    return true;
}

bool dt_device_listens(void) { return UIAccessibilityIsVoiceOverRunning(); }

/* As it goes from one to the next: what is in a list comes with it. nil: none is called so. */
static id dt_heard(NSArray *all, NSString *name, uint32_t *places, uint32_t *nameless)
{
    id found = nil;
    for (id e in all) {
        const bool stops = [e isAccessibilityElement];
        if (stops) {
            *places += 1u;
            if ([[e accessibilityLabel] length] == 0u) *nameless += 1u;
        }
        if (found == nil && name != nil && [[e accessibilityLabel] isEqualToString:name]) found = e;
        if (!stops) {
            id in = dt_heard([e accessibilityElements], name, places, nameless);
            if (found == nil) found = in;
        }
    }
    return found;
}

/* What the two fields say that they are: [0] the system's, [1] ours; [][1] while it is edited. */
static UIAccessibilityTraits g_kinds[2][2];
static BOOL g_kind_known[2][2];

static BOOL dt_same_kind(id ours, uint32_t *out_system, uint32_t *out_ours)
{
    const NSUInteger typing = g_plain.isFirstResponder ? 1u : 0u, edited = [ours conformsToProtocol:@protocol(UITextInput)] ? 1u : 0u;
    UITextView *lines = [[UITextView alloc] initWithFrame:CGRectZero];
    BOOL same = YES;
    NSUInteger i;
    g_kinds[0][typing] = g_plain.accessibilityTraits;
    g_kinds[1][edited] = [ours accessibilityTraits];
    g_kind_known[0][typing] = g_kind_known[1][edited] = YES;
    fprintf(stderr, "traits: the system's %llx (edited %u), ours %llx (edited %u), a UITextView %llx\n", (unsigned long long)g_kinds[0][typing],
            (unsigned)typing, (unsigned long long)g_kinds[1][edited], (unsigned)edited, (unsigned long long)lines.accessibilityTraits);
    [lines release];
    if (out_system != NULL) *out_system = (uint32_t)g_kinds[0][typing];
    if (out_ours != NULL) *out_ours = (uint32_t)g_kinds[1][edited];
    /* UIKit gives a view that is a UITextInput more than a UITextField says: that it has several lines, and that a reader can work with its text. */
    for (i = 0u; i < 2u; ++i) same = same && (!g_kind_known[0][i] || !g_kind_known[1][i] || (g_kinds[0][i] & ~g_kinds[1][i]) == 0u);
    return same;
}

LnvResult dt_device_hear(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless)
{
    UIView *view = dt_view(window);
    uint32_t places = 0u, nameless = 0u;
    id e = dt_heard(view.accessibilityElements, name != NULL ? [NSString stringWithUTF8String:name] : nil, &places, &nameless);
    BOOL done = NO;
    if (out_places != NULL) *out_places = places;
    if (out_nameless != NULL) *out_nameless = nameless;
    if (what == DT_HEAR_ALL) return LNV_OK;
    if (what == DT_HEAR_BACK) return [view accessibilityPerformEscape] ? LNV_OK : LNV_ERR_PRECONDITION;
    if (e == nil) return LNV_ERR_NOT_FOUND;
    if (what == DT_HEAR_KIND) return g_plain != nil && dt_same_kind(e, out_places, out_nameless) ? LNV_OK : LNV_ERR_PRECONDITION;
    if (what != DT_HEAR_EDITED && [e isAccessibilityElement]) [e accessibilityElementDidBecomeFocused];
    switch (what) {
    case DT_HEAR_PRESS: done = [e isAccessibilityElement] && [e accessibilityActivate]; break;
    case DT_HEAR_MORE: [e accessibilityIncrement]; done = YES; break;
    case DT_HEAR_PAGE: done = [e accessibilityScroll:UIAccessibilityScrollDirectionDown]; break;
    default: done = [e conformsToProtocol:@protocol(UITextInput)]; break;
    }
    return done ? LNV_OK : LNV_ERR_PRECONDITION;
}

/* ==== Sound =================================================================================== */

LnvResult dt_device_sound(uint32_t what)
{
    NSNotificationCenter *c = [NSNotificationCenter defaultCenter];
    if (what == DT_CALL_BEGINS) {
        [c postNotificationName:AVAudioSessionInterruptionNotification object:[AVAudioSession sharedInstance]
                       userInfo:@{AVAudioSessionInterruptionTypeKey : @(AVAudioSessionInterruptionTypeBegan)}];
    } else if (what == DT_CALL_OVER) {
        [c postNotificationName:AVAudioSessionInterruptionNotification object:[AVAudioSession sharedInstance]
                       userInfo:@{AVAudioSessionInterruptionTypeKey : @(AVAudioSessionInterruptionTypeEnded),
                                  AVAudioSessionInterruptionOptionKey : @(AVAudioSessionInterruptionOptionShouldResume)}];
    } else if (what != DT_UNPLUGGED) {
        return LNV_ERR_UNSUPPORTED;
    } else {
        [c postNotificationName:AVAudioSessionRouteChangeNotification object:[AVAudioSession sharedInstance]
                       userInfo:@{AVAudioSessionRouteChangeReasonKey : @(AVAudioSessionRouteChangeReasonOldDeviceUnavailable)}];
    }
    return LNV_OK;
}

LnvResult dt_device_playing(LnvStrBuf *out_title, bool *moves)
{
    NSDictionary *now = [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo;
    NSString *title = [now objectForKey:MPMediaItemPropertyTitle];
    *moves = [[now objectForKey:MPNowPlayingInfoPropertyPlaybackRate] doubleValue] > 0.0;
    return title != nil ? lnv_strbuf_append_cstr(out_title, title.UTF8String) : LNV_ERR_NOT_FOUND;
}
