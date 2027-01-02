/*
 * Lunivect Platform - the iOS backend: UIKit's one window with a CAMetalLayer, fingers, the safe area, the display's callback, and the way
 * to the background and back (T7-IOS-01, RFC-0025 §3, §4, §9, §10.2). What does not need UIKit is in mobile_window.c, where a desktop can
 * test it. Manual reference counting (ADR-0012).
 *
 * UIKit owns the run loop, so everything here is called by it, on the main thread, which is the platform's thread. Only lnv_ios_wake comes
 * from others.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "ios_internal.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_parts.h"
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#if __has_feature(objc_arc)
#  error "backend_ios.m is written for manual reference counting: compile it with -fno-objc-arc"
#endif

@interface LnvIosView_ : UIView
@end
@interface LnvIosController_ : UIViewController
@end
@interface LnvIosAppDelegate_ : UIResponder <UIApplicationDelegate>
@property (nonatomic, retain) UIWindow *window;
@end
@interface LnvIosSceneDelegate_ : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, retain) UIWindow *window;
@end
@interface LnvIosTicker_ : NSObject
- (void)tick:(CADisplayLink *)link;
@end

/* There is one UIApplication in a process, so there is one of these. */
typedef struct LnvIosState_ {
    const LnvIosLoop_ *loop;           /* NULL: lnv_ios_main has not been called */
    LnvPlatform *platform;             /* NULL before lnv_platform_create and after lnv_platform_destroy */
    LnvMobileShell_ shell;
    LnvMobileTouches_ touches;
    LnvMobileMoves_ moves;
    LnvMobileLink_ pace;
    LnvPointerButton mouse_button;     /* that is down */
    int64_t last_touch_ns;
    LnvMobileRate_ rate;               /* of the link */
    UIWindow *window;                  /* goes with its scene; the controller and the view, whose layer the swapchain has, stay */
    LnvIosController_ *controller;
    LnvIosView_ *view;                 /* the controller's */
    CADisplayLink *link;
    CFRunLoopSourceRef source;         /* lnv_platform_wake: from any thread */
    CFRunLoopTimerRef timer;           /* starts the link again when it is stopped */
    bool in_front;                     /* false in the background: the GPU must not get anything then, or the system ends the process */
    bool started, ended;
    bool in_turn;
    bool kicked;                       /* somebody wanted a look while there was one */
    LnvIosReader_ reader;              /* all NULL: a screen reader finds nothing */
} LnvIosState_;

static LnvIosState_ g_lnv_ios_;

#define LNV_IOS_FOREVER_ 1e10          /* seconds; CFRunLoop has no other word for never */

/* ---- Looking ---------------------------------------------------------------------------------- */

LNV_NORETURN static void lnv_ios_end_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    const bool started = s->started;
    s->ended = true;
    s->started = false;
    [s->link invalidate];
    if (started) s->loop->stop(s->loop->user);
    exit(started ? EXIT_SUCCESS : EXIT_FAILURE);   /* UIApplicationMain does not return, and there is nothing left to show */
}

static float lnv_ios_refresh_rate_(void);

/* The display calls as often as the application wants frames, and no more. */
static void lnv_ios_pace_(float limit)
{
    LnvIosState_ *s = &g_lnv_ios_;
    const LnvMobileRate_ rate = lnv_mobile_rate_(limit, lnv_ios_refresh_rate_());
    if (s->link == nil || (rate.least == s->rate.least && rate.best == s->rate.best)) return;
    s->rate = rate;
    s->pace.period_ns = (int64_t)(1e9 / (double)rate.best);
    s->link.preferredFrameRateRange = CAFrameRateRangeMake(rate.least, rate.most, rate.best);
}

/* There is no message for the headroom of the screen. When to look again. */
static int64_t lnv_ios_color_before_(void)
{
    LnvPlatformWindow *const w = g_lnv_ios_.shell.window;
    return w != NULL && w->display_color_look != NULL ? w->display_color_look(g_lnv_ios_.platform, w, lnv_time_now_ns()) : INT64_MAX;
}

void lnv_ios_turn_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    int64_t next = INT64_MAX, keys, wheel, color;
    float limit = 0.0f;
    LnvMobilePlan_ plan;
    bool go_on;
    if (!s->started || s->in_turn) return;
    s->in_turn = true;
    @autoreleasepool {
        keys = lnv_ios_text_before_(lnv_time_now_ns());
        wheel = lnv_ios_pointer_before_(lnv_time_now_ns());
        (void)lnv_ios_color_before_();
        s->kicked = false;
        go_on = s->loop->turn(s->loop->user, &next, &limit);
        if (go_on) lnv_ios_text_after_();
    }
    s->in_turn = false;
    if (!go_on) lnv_ios_end_();
    color = lnv_ios_color_before_();               /* it may have been asked for only now */
    if (color < next) next = color;
    if (keys < next) next = keys;
    if (wheel < next) next = wheel;
    lnv_ios_pace_(limit);
    if (!s->in_front) {                            /* the link stands still, and the application asks for no frames: only its timer */
        const int64_t now = lnv_time_now_ns();
        const double wait = s->kicked ? 0.0 : next == INT64_MAX ? LNV_IOS_FOREVER_ : (double)(next - now) * 1e-9;
        CFRunLoopTimerSetNextFireDate(s->timer, CFAbsoluteTimeGetCurrent() + (wait > 0.02 ? wait : 0.02));
        return;
    }
    plan = lnv_mobile_plan_(&s->pace, lnv_time_now_ns(), s->kicked ? 0 : next);
    s->link.paused = !plan.run;
    CFRunLoopTimerSetNextFireDate(s->timer, plan.wake_ns == INT64_MAX ? CFAbsoluteTimeGetCurrent() + LNV_IOS_FOREVER_
                                            : CFAbsoluteTimeGetCurrent() + (double)(plan.wake_ns - lnv_time_now_ns()) * 1e-9);
}

/* Something is queued: with the next frame. */
void lnv_ios_kick_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    if (!s->started) return;
    s->kicked = true;
    if (!s->in_front) {
        CFRunLoopTimerSetNextFireDate(s->timer, CFAbsoluteTimeGetCurrent());
        return;
    }
    s->pace.idle_since_ns = 0;
    s->link.paused = NO;
}

/* The application has to have heard it before the system goes on: what is queued, and what there was no memory for. */
static void lnv_ios_look_now_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    uint32_t i;
    lnv_ios_turn_();
    for (i = 0u; i < 100u && s->platform != NULL && lnv_mobile_owes_(&s->shell); ++i) {
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        lnv_mobile_retry_(s->platform, &s->shell);
        lnv_ios_turn_();
    }
}

static void lnv_ios_source_perform_(void *info)
{
    LNV_UNUSED(info);
    lnv_ios_kick_();
}

static void lnv_ios_timer_fired_(CFRunLoopTimerRef timer, void *info)
{
    LNV_UNUSED(timer);
    LNV_UNUSED(info);
    if (g_lnv_ios_.in_front) lnv_ios_kick_();
    else lnv_ios_turn_();                          /* runs in the background as long as the system lets it: with sound, say */
}

static void lnv_ios_layout_(void);
static void lnv_ios_insets_(bool first);

LnvPlatformWindow *lnv_ios_window_(LnvPlatform **out_platform)
{
    *out_platform = g_lnv_ios_.platform;
    return g_lnv_ios_.platform != NULL ? g_lnv_ios_.shell.window : NULL;
}

UIViewController *lnv_ios_controller_(void)
{
    return g_lnv_ios_.controller;
}

void lnv_ios_set_reader_(const LnvIosReader_ *reader)
{
    if (reader != NULL) g_lnv_ios_.reader = *reader;
    else memset(&g_lnv_ios_.reader, 0, sizeof(g_lnv_ios_.reader));
}

void *lnv_ios_view_(void)
{
    return g_lnv_ios_.view;
}

void lnv_ios_editing_changed_(void)
{
    if (g_lnv_ios_.reader.editing != NULL) g_lnv_ios_.reader.editing(g_lnv_ios_.reader.user);
}

int64_t lnv_ios_last_touch_(void)
{
    return g_lnv_ios_.last_touch_ns;
}

void lnv_ios_insets_changed_(void)
{
    lnv_ios_insets_(false);
}

/* From the background: what has become of the size meanwhile, before the first frame. */
static void lnv_ios_here_again_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    if (s->platform == NULL || !s->shell.backgrounded) return;
    lnv_mobile_foreground_(s->platform, &s->shell, lnv_time_now_ns());
    lnv_ios_layout_();
    lnv_ios_insets_(false);
    lnv_ios_settings_();                           /* the user may come from the system's own */
}

@implementation LnvIosTicker_
- (void)tick:(CADisplayLink *)link
{
    LnvIosState_ *s = &g_lnv_ios_;
    LNV_UNUSED(link);
    if (!s->in_front) return;
    /* On an iPad a window can be seen for as long as it likes without becoming active: it is in front as soon as it is drawn again. */
    lnv_ios_here_again_();
    lnv_ios_turn_();
}
@end

/* The program can be seen: the first time, begin. */
static void lnv_ios_to_front_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    if (s->ended || s->view == nil) return;
    s->in_front = true;
    if (!s->started) {
        LnvIosTicker_ *ticker;
        CFRunLoopSourceContext src;
        bool ok;
        [s->window layoutIfNeeded];                /* so that the first window has its size */
        memset(&src, 0, sizeof(src));
        src.perform = lnv_ios_source_perform_;     /* before `start`, whose threads may wake us already */
        s->source = CFRunLoopSourceCreate(NULL, 0, &src);
        CFRunLoopAddSource(CFRunLoopGetMain(), s->source, kCFRunLoopCommonModes);
        s->timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + LNV_IOS_FOREVER_, LNV_IOS_FOREVER_, 0, 0, lnv_ios_timer_fired_, NULL);
        CFRunLoopAddTimer(CFRunLoopGetMain(), s->timer, kCFRunLoopCommonModes);
        s->in_turn = true;                         /* nothing looks while it is being made */
        @autoreleasepool {
            ok = s->loop->start(s->loop->user);
        }
        s->in_turn = false;
        if (!ok) lnv_ios_end_();
        s->started = true;
        ticker = [[LnvIosTicker_ alloc] init];
        s->link = [[CADisplayLink displayLinkWithTarget:ticker selector:@selector(tick:)] retain];   /* which keeps the ticker */
        [ticker release];
        lnv_ios_pace_(0.0f);
        [s->link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        lnv_ios_turn_();                           /* the first frame is there before the launch screen goes */
    }
    lnv_ios_kick_();
}

/* ---- What UIKit says -------------------------------------------------------------------------- */

static void lnv_ios_layout_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    const CGSize size = s->view.bounds.size;
    UIScreen *screen = s->view.window.windowScene != nil ? s->view.window.windowScene.screen : [UIScreen mainScreen];
    const CGFloat scale = screen.nativeScale > 0.0 ? screen.nativeScale : (CGFloat)1.0;
    const int32_t w = (int32_t)lround((double)(size.width * scale)), h = (int32_t)lround((double)(size.height * scale));
    const bool other = w != s->shell.pixel_w || h != s->shell.pixel_h;
    if (w <= 0 || h <= 0) return;
    if (s->shell.backgrounded) return;             /* turned and not, for the pictures in the list of programs: see lnv_ios_here_again_ */
    if (s->view.contentScaleFactor != scale) s->view.contentScaleFactor = scale;   /* the layer's too */
    lnv_mobile_configured_(s->platform, &s->shell, w, h, (float)scale, lnv_time_now_ns());
    if (!other || !s->in_front) return;
    /* The picture of the new size goes into the same step as the new size, or the old one would be seen stretched. */
    lnv_ios_turn_();
    lnv_ios_kick_();
}

static void lnv_ios_insets_(bool first)
{
    LnvIosState_ *s = &g_lnv_ios_;
    const UIEdgeInsets in = s->view.safeAreaInsets;    /* points, which are DIP */
    LnvMobileEdges_ e;
    LnvWindowInsets next;
    if (s->shell.window == NULL || s->shell.backgrounded) return;
    memset(&e, 0, sizeof(e));
    e.bars[0] = (float)in.left;
    e.bars[1] = (float)in.top;
    e.bars[2] = (float)in.right;
    e.bars[3] = (float)in.bottom;
    e.gestures[3] = (float)in.bottom;                  /* the bar at the bottom: a swipe from there is the system's */
    e.keyboard[3] = lnv_ios_keyboard_cover_();
    next = lnv_mobile_insets_of_(&e, 1.0f);
    lnv_mobile_insets_(s->platform, &s->shell, &next, first, lnv_time_now_ns());
    lnv_ios_kick_();
}

static LnvSystemTheme lnv_ios_theme_(UITraitCollection *traits)
{
    if (traits.userInterfaceStyle == UIUserInterfaceStyleDark) return LNV_THEME_DARK;
    if (traits.userInterfaceStyle == UIUserInterfaceStyleLight) return LNV_THEME_LIGHT;
    return LNV_THEME_UNKNOWN;
}

LnvKeyMods lnv_ios_mods_(UIKeyModifierFlags f)
{
    LnvKeyMods m = 0u;
    if ((f & UIKeyModifierShift) != 0) m |= LNV_MOD_SHIFT;
    if ((f & UIKeyModifierControl) != 0) m |= LNV_MOD_CTRL;
    if ((f & UIKeyModifierAlternate) != 0) m |= LNV_MOD_ALT;
    if ((f & UIKeyModifierCommand) != 0) m |= LNV_MOD_SUPER;
    if ((f & UIKeyModifierAlphaShift) != 0) m |= LNV_MOD_CAPS;
    return m;
}

/* When it was on the glass: UIKit stamps with the clock of CACurrentMediaTime. */
static int64_t lnv_ios_when_(const UITouch *t, int64_t now, double stamped_now)
{
    int64_t not_before = g_lnv_ios_.last_touch_ns;     /* not changed: the next finger may have been there earlier than this one */
    return lnv_platform_event_time_(now, (int64_t)(stamped_now * 1e9), (int64_t)(t.timestamp * 1e9), &not_before);
}

static void lnv_ios_touches_(NSSet<UITouch *> *touches, UIEvent *event, LnvEventType type)
{
    LnvIosState_ *s = &g_lnv_ios_;
    const int64_t now = lnv_time_now_ns();
    const double stamped_now = CACurrentMediaTime();
    int64_t last = s->last_touch_ns;
    if (s->platform == NULL) return;
    if (type == LNV_EVENT_POINTER_DOWN) lnv_ios_pointer_let_go_();
    for (UITouch *t in touches) {
        const uint64_t id = type == LNV_EVENT_POINTER_DOWN ? lnv_mobile_touch_down_(&s->touches, t) : lnv_mobile_touch_id_(&s->touches, t);
        LnvMobilePointer_ at;
        if (id == 0u) continue;
        memset(&at, 0, sizeof(at));
        at.type = type;
        at.id = id;
        at.mods = event != nil ? lnv_ios_mods_(event.modifierFlags) : 0u;
        if (t.type == UITouchTypePencil) {
            at.pointer_type = LNV_POINTER_PEN;
        } else if (t.type == UITouchTypeIndirectPointer) {
            at.pointer_type = LNV_POINTER_MOUSE;
            at.id = 0u;
            if (type == LNV_EVENT_POINTER_DOWN) {
                s->mouse_button = (event.buttonMask & UIEventButtonMaskSecondary) != 0 ? LNV_BUTTON_RIGHT : LNV_BUTTON_LEFT;
            }
            at.button = s->mouse_button;
            at.clicks = (uint32_t)t.tapCount;
        } else {
            at.pointer_type = LNV_POINTER_TOUCH;
        }
        if (type == LNV_EVENT_POINTER_MOVE) {
            /* All places since the last frame, not only the last one; the last one is among them. */
            NSArray<UITouch *> *all = [event coalescedTouchesForTouch:t];
            if (all.count == 0u) all = [NSArray arrayWithObject:t];
            for (UITouch *c in all) {
                const CGPoint pt = [c preciseLocationInView:s->view];
                at.x = (float)pt.x;
                at.y = (float)pt.y;
                at.pressure = c.maximumPossibleForce > 0.0 ? (float)(c.force / c.maximumPossibleForce) : 1.0f;
                at.ns = lnv_ios_when_(c, now, stamped_now);
                if (at.ns > last) last = at.ns;
                lnv_mobile_move_(s->platform, &s->shell, &s->moves, &at);
            }
        } else {
            const CGPoint pt = [t preciseLocationInView:s->view];
            at.x = (float)pt.x;
            at.y = (float)pt.y;
            at.pressure = t.maximumPossibleForce > 0.0 ? (float)(t.force / t.maximumPossibleForce) : 1.0f;
            at.ns = lnv_ios_when_(t, now, stamped_now);
            if (at.ns > last) last = at.ns;
            lnv_mobile_pointer_(s->platform, &s->shell, &at);
            if (type != LNV_EVENT_POINTER_DOWN) lnv_mobile_touch_up_(&s->touches, t);
        }
    }
    lnv_mobile_moves_send_(s->platform, &s->shell, &s->moves);
    s->last_touch_ns = last;
    lnv_ios_kick_();
}

@implementation LnvIosView_
+ (Class)layerClass { return [CAMetalLayer class]; }
- (void)layoutSubviews
{
    [super layoutSubviews];
    lnv_ios_layout_();
    lnv_ios_keyboard_measure_();
}
- (void)safeAreaInsetsDidChange { [super safeAreaInsetsDidChange]; lnv_ios_insets_(false); }
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { lnv_ios_touches_(touches, event, LNV_EVENT_POINTER_DOWN); }
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { lnv_ios_touches_(touches, event, LNV_EVENT_POINTER_MOVE); }
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { lnv_ios_touches_(touches, event, LNV_EVENT_POINTER_UP); }
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { lnv_ios_touches_(touches, event, LNV_EVENT_POINTER_CANCEL); }
- (NSArray *)accessibilityElements
{
    const LnvIosReader_ *r = &g_lnv_ios_.reader;
    return r->elements != NULL ? (NSArray *)r->elements(r->user) : nil;
}
- (BOOL)accessibilityPerformEscape
{
    const LnvIosReader_ *r = &g_lnv_ios_.reader;
    return r->escape != NULL && r->escape(r->user);
}
/* iOS 18 asks this, with a place in the view. Before that the system looks through the frames of all of them itself: iOS 15 takes the
 * smallest, 16 and 17 the first from the top, which can be one that is covered. */
- (id)accessibilityHitTest:(CGPoint)at withEvent:(UIEvent *)event API_AVAILABLE(ios(18.0))
{
    const LnvIosReader_ *r = &g_lnv_ios_.reader;
    LNV_UNUSED(event);
    return r->hit != NULL ? (id)r->hit(r->user, (float)at.x, (float)at.y) : nil;
}
- (void)traitCollectionDidChange:(UITraitCollection *)before
{
    LnvIosState_ *s = &g_lnv_ios_;
    [super traitCollectionDidChange:before];
    if (s->platform == NULL) return;
    lnv_mobile_theme_(s->platform, &s->shell, lnv_ios_theme_(self.traitCollection), lnv_time_now_ns());
    lnv_ios_kick_();
}
@end

@implementation LnvIosController_
- (void)loadView
{
    LnvIosView_ *v = [[LnvIosView_ alloc] initWithFrame:[UIScreen mainScreen].bounds];
    v.multipleTouchEnabled = YES;
    v.opaque = YES;
    self.view = v;
    lnv_ios_text_attach_(v, self);
    lnv_ios_pointer_attach_(v);
    [v release];
}
- (BOOL)canBecomeFirstResponder { return YES; }                    /* for the keys, while no text is edited */
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return lnv_ios_orientations_(); }
- (BOOL)prefersStatusBarHidden { return lnv_ios_fullscreen_(); }
- (BOOL)prefersHomeIndicatorAutoHidden { return lnv_ios_fullscreen_(); }
- (UIStatusBarStyle)preferredStatusBarStyle { return lnv_ios_bar_style_(); }
- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    (void)[self becomeFirstResponder];
}
/* Also those of the view that text is typed in: a press goes up from there. What is handed on becomes text. */
- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
    NSSet<UIPress *> *rest = lnv_ios_presses_(presses, true);
    if (rest.count != 0u) [super pressesBegan:rest withEvent:event];
}
- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
    NSSet<UIPress *> *rest = lnv_ios_presses_(presses, false);
    if (rest.count != 0u) [super pressesEnded:rest withEvent:event];
}
- (void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
    NSSet<UIPress *> *rest = lnv_ios_presses_(presses, false);
    if (rest.count != 0u) [super pressesCancelled:rest withEvent:event];
}
@end

/* `scene` nil: a program without scenes in its Info.plist. */
static UIWindow *lnv_ios_open_(UIWindowScene *scene)
{
    LnvIosState_ *s = &g_lnv_ios_;
    UIWindow *w = scene != nil ? [[UIWindow alloc] initWithWindowScene:scene] : [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    if (s->controller == nil) {
        s->controller = [[LnvIosController_ alloc] init];
        s->view = (LnvIosView_ *)s->controller.view;
    }
    w.backgroundColor = [UIColor systemBackgroundColor];   /* seen until the first frame, like the launch screen */
    s->window.rootViewController = nil;                    /* one that came before has its scene no more */
    w.rootViewController = s->controller;
    [s->window release];
    s->window = w;
    [w makeKeyAndVisible];
    return w;
}

static void lnv_ios_did_become_active_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    lnv_ios_here_again_();
    if (s->shell.window != NULL && s->shell.window->display_color_changed != NULL) {
        s->shell.window->display_color_changed(s->platform, s->shell.window);   /* low power mode, which takes the headroom, may be on */
    }
    lnv_mobile_focus_(s->platform, &s->shell, true, lnv_time_now_ns());   /* a window that comes later hears of it when it is made */
    lnv_ios_to_front_();
}

static void lnv_ios_will_resign_active_(void)
{
    lnv_ios_text_let_go_();
    lnv_ios_pointer_let_go_();
    lnv_mobile_focus_(g_lnv_ios_.platform, &g_lnv_ios_.shell, false, lnv_time_now_ns());
    lnv_ios_kick_();                                       /* it can still be seen: frames go on */
}

static void lnv_ios_did_enter_background_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    if (s->platform != NULL) {
        lnv_mobile_background_(s->platform, &s->shell, lnv_time_now_ns());
        lnv_ios_look_now_();                               /* in there the application waits until the GPU is done */
    }
    s->in_front = false;
    s->link.paused = YES;
    if (s->timer != NULL && s->started) CFRunLoopTimerSetNextFireDate(s->timer, CFAbsoluteTimeGetCurrent());     /* what is due here */
}

static void lnv_ios_will_enter_foreground_(void)
{
    LnvIosState_ *s = &g_lnv_ios_;
    if (s->platform != NULL) lnv_mobile_foreground_soon_(s->platform, &s->shell, lnv_time_now_ns());
    lnv_ios_to_front_();
}

static void lnv_ios_opened_(NSArray<NSURL *> *urls)
{
    lnv_ios_files_opened_(g_lnv_ios_.platform, urls, lnv_time_now_ns());
    if (g_lnv_ios_.platform != NULL) lnv_ios_kick_();
}

static NSArray<NSURL *> *lnv_ios_urls_(NSSet<UIOpenURLContext *> *contexts)
{
    NSMutableArray<NSURL *> *urls = [NSMutableArray array];
    for (UIOpenURLContext *c in contexts) [urls addObject:c.URL];
    return urls;
}

@implementation LnvIosSceneDelegate_
- (void)dealloc { [_window release]; [super dealloc]; }
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
    LNV_UNUSED(session);
    lnv_ios_opened_(lnv_ios_urls_(options.URLContexts));   /* first, as the window makes the platform */
    if ([scene isKindOfClass:[UIWindowScene class]]) self.window = lnv_ios_open_((UIWindowScene *)scene);
}
- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)contexts { LNV_UNUSED(scene); lnv_ios_opened_(lnv_ios_urls_(contexts)); }
- (void)sceneWillEnterForeground:(UIScene *)scene { LNV_UNUSED(scene); lnv_ios_will_enter_foreground_(); }
- (void)sceneDidBecomeActive:(UIScene *)scene { LNV_UNUSED(scene); lnv_ios_did_become_active_(); }
- (void)sceneWillResignActive:(UIScene *)scene { LNV_UNUSED(scene); lnv_ios_will_resign_active_(); }
- (void)sceneDidEnterBackground:(UIScene *)scene { LNV_UNUSED(scene); lnv_ios_did_enter_background_(); }
@end

@implementation LnvIosAppDelegate_
- (void)dealloc { [_window release]; [super dealloc]; }
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options
{
    LNV_UNUSED(app);
    LNV_UNUSED(options);
    /* With scenes UIKit asks for the window later, and calls the functions of the scene and not the four below. */
    if ([[NSBundle mainBundle] objectForInfoDictionaryKey:@"UIApplicationSceneManifest"] == nil) self.window = lnv_ios_open_(nil);
    return YES;
}
/* Without scenes, also for the one that has started the program. */
- (BOOL)application:(UIApplication *)app openURL:(NSURL *)url options:(NSDictionary<UIApplicationOpenURLOptionsKey, id> *)options
{
    LNV_UNUSED(app);
    LNV_UNUSED(options);
    lnv_ios_opened_(@[url]);
    return YES;
}
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)session
                              options:(UISceneConnectionOptions *)options
{
    UISceneConfiguration *c = [UISceneConfiguration configurationWithName:nil sessionRole:session.role];
    LNV_UNUSED(app);
    LNV_UNUSED(options);
    if ([session.role isEqualToString:UIWindowSceneSessionRoleApplication]) c.delegateClass = [LnvIosSceneDelegate_ class];
    return c;
}
- (void)applicationWillEnterForeground:(UIApplication *)app { LNV_UNUSED(app); lnv_ios_will_enter_foreground_(); }
- (void)applicationDidBecomeActive:(UIApplication *)app { LNV_UNUSED(app); lnv_ios_did_become_active_(); }
- (void)applicationWillResignActive:(UIApplication *)app { LNV_UNUSED(app); lnv_ios_will_resign_active_(); }
- (void)applicationDidEnterBackground:(UIApplication *)app { LNV_UNUSED(app); lnv_ios_did_enter_background_(); }
- (void)applicationDidReceiveMemoryWarning:(UIApplication *)app
{
    LNV_UNUSED(app);
    if (g_lnv_ios_.platform == NULL) return;
    lnv_mobile_low_memory_(g_lnv_ios_.platform, LNV_MEM_PRESSURE_CRITICAL, lnv_time_now_ns());
    lnv_ios_kick_();
}
- (void)applicationWillTerminate:(UIApplication *)app
{
    LnvIosState_ *s = &g_lnv_ios_;
    LNV_UNUSED(app);
    if (!s->started) return;
    if (s->platform != NULL) lnv_mobile_terminating_(s->platform, lnv_time_now_ns());
    lnv_ios_turn_();
    lnv_ios_end_();
}
@end

LnvResult lnv_ios_run_(int argc, char **argv, const LnvIosLoop_ *loop)
{
    if (pthread_main_np() == 0) return LNV_ERR_WRONG_THREAD;
    if (g_lnv_ios_.loop != NULL) return LNV_ERR_BUSY;
    g_lnv_ios_.loop = loop;
    g_lnv_ios_.shell.os = "iOS";
    @autoreleasepool {
        (void)UIApplicationMain(argc, argv, nil, NSStringFromClass([LnvIosAppDelegate_ class]));
    }
    return LNV_OK;                                         /* never */
}

/* ---- The backend ------------------------------------------------------------------------------ */

static void lnv_ios_destroy(LnvPlatform *p)
{
    LNV_UNUSED(p);
    lnv_ios_files_close_();
    lnv_ios_files_end_();
    lnv_ios_system_end_();
    g_lnv_ios_.platform = NULL;
    p->be_state = NULL;
}

static void lnv_ios_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    LNV_UNUSED(p);
    out->event_time = LNV_EVENT_TIME_OS;
    out->windows = true;
    out->clipboard = true;
    out->file_dialogs = true;
    out->cursors = false;
    out->text_input = true;
    out->fullscreen = true;
}

static void lnv_ios_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    LNV_UNUSED(p);
    out->multi_window = false;
    out->window_insets = true;
    out->system_locale = true;
    out->system_prefs = true;
    out->clipboard_mime = true;
    out->orientation = true;
    out->haptics = lnv_ios_can_haptics_();
    out->window_background = true;
    out->window_display_color = true;
}

static void lnv_ios_pump(LnvPlatform *p, int64_t timeout_ns)
{
    /* UIKit has put its events into the queue itself. To wait is to let it run, not to hold its thread. */
    const int64_t begin = lnv_time_now_ns();
    lnv_mobile_retry_(p, &g_lnv_ios_.shell);
    while (timeout_ns != 0 && lnv_platform_queue_empty_(p)) {
        double secs = LNV_IOS_FOREVER_;
        lnv_platform_wait_wake_(p, 0);
        if (p->woken) return;
        if (timeout_ns > 0) {
            const int64_t left = timeout_ns - (lnv_time_now_ns() - begin);
            if (left <= 0) return;
            secs = (double)left * 1e-9;
        }
        if (lnv_mobile_owes_(&g_lnv_ios_.shell) && secs > 0.01) secs = 0.01;
        (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, secs, true);
        lnv_mobile_retry_(p, &g_lnv_ios_.shell);
    }
}

static void lnv_ios_wake(LnvPlatform *p)
{
    lnv_platform_signal_wake_(p);
    if (g_lnv_ios_.source != NULL) CFRunLoopSourceSignal(g_lnv_ios_.source);
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

static LnvResult lnv_ios_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvIosState_ *s = &g_lnv_ios_;
    LnvNativeSurface surface;
    const LnvResult r = lnv_mobile_can_open_(p, &s->shell, desc);
    if (r != LNV_OK) return r;
    lnv_mobile_attach_(p, &s->shell, w, lnv_time_now_ns());
    memset(&surface, 0, sizeof(surface));
    surface.kind = LNV_NATIVE_SURFACE_UIKIT;
    surface.window = s->view;
    surface.layer = s->view.layer;
    lnv_mobile_surface_created_(p, &s->shell, &surface, lnv_time_now_ns());
    lnv_ios_insets_(true);
    return LNV_OK;
}

static void lnv_ios_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    if (g_lnv_ios_.shell.window != w) return;
    lnv_ios_text_let_go_();
    lnv_ios_pointer_let_go_();
    lnv_mobile_detach_(&g_lnv_ios_.shell);
}

static LnvResult lnv_ios_window_set_title(LnvPlatform *p, LnvPlatformWindow *w, const char *title)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(title);
    return LNV_OK;                                         /* nothing shows one (RFC-0025 §9) */
}

static LnvResult lnv_ios_window_show(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    return show ? LNV_OK : LNV_ERR_UNSUPPORTED;
}

static LnvResult lnv_ios_window_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(cursor);
    return LNV_OK;
}

static LnvResult lnv_ios_window_restore(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    return LNV_OK;
}

static bool lnv_ios_window_is_maximized(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    return false;
}

static float lnv_ios_refresh_rate_(void)
{
    UIScreen *screen = g_lnv_ios_.window.windowScene != nil ? g_lnv_ios_.window.windowScene.screen : [UIScreen mainScreen];
    return screen.maximumFramesPerSecond > 0 ? (float)screen.maximumFramesPerSecond : 60.0f;
}

static uint32_t lnv_ios_display_count(LnvPlatform *p)
{
    LNV_UNUSED(p);
    return 1u;
}

static LnvResult lnv_ios_display_info(LnvPlatform *p, uint32_t index, LnvDisplayInfo *out)
{
    LNV_UNUSED(p);
    if (index != 0u) return LNV_ERR_INVALID_ARGUMENT;
    lnv_mobile_display_(&g_lnv_ios_.shell, "iOS", lnv_ios_refresh_rate_(), out);
    return LNV_OK;
}

static LnvResult lnv_ios_display_info_ex(LnvPlatform *p, uint32_t index, LnvDisplayInfoEx *out)
{
    LNV_UNUSED(p);
    if (index != 0u) return LNV_ERR_INVALID_ARGUMENT;
    lnv_mobile_display_ex_(&g_lnv_ios_.shell, lnv_ios_refresh_rate_(), out);
    return LNV_OK;
}

static uint32_t lnv_ios_window_display_id(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    return 1u;
}

static LnvSystemTheme lnv_ios_system_theme(LnvPlatform *p)
{
    LNV_UNUSED(p);
    return lnv_ios_theme_(g_lnv_ios_.view.traitCollection);
}

static int64_t lnv_ios_now_ns(const LnvPlatform *p)
{
    LNV_UNUSED(p);
    return lnv_time_now_ns();
}

static LnvResult lnv_ios_window_get_insets(const LnvPlatform *p, const LnvPlatformWindow *w, LnvWindowInsets *out_insets)
{
    LNV_UNUSED(p);
    *out_insets = w->insets;
    return LNV_OK;
}

/* What an iPhone does not have stays NULL, and is LNV_ERR_UNSUPPORTED (RFC-0025 §9). */
static const LnvPlatformBackendIface k_lnv_ios_be_ = {
    .name = "ios",
    .destroy = lnv_ios_destroy,
    .caps = lnv_ios_caps,
    .caps_ex = lnv_ios_caps_ex,
    .pump = lnv_ios_pump,
    .wake = lnv_ios_wake,
    .window_create = lnv_ios_window_create,
    .window_destroy = lnv_ios_window_destroy,
    .window_set_title = lnv_ios_window_set_title,
    .window_show = lnv_ios_window_show,
    .window_set_cursor = lnv_ios_window_set_cursor,
    .window_restore = lnv_ios_window_restore,
    .window_is_maximized = lnv_ios_window_is_maximized,
    .display_count = lnv_ios_display_count,
    .display_info = lnv_ios_display_info,
    .display_info_ex = lnv_ios_display_info_ex,
    .window_display_id = lnv_ios_window_display_id,
    .system_theme = lnv_ios_system_theme,
    .now_ns = lnv_ios_now_ns,
    .preferred_locales = lnv_ios_preferred_locales,
    .window_get_insets = lnv_ios_window_get_insets,
    .window_set_text_input = lnv_ios_window_set_text_input,
    .window_set_text_input_ex = lnv_ios_window_set_text_input_ex,
    .window_set_fullscreen = lnv_ios_window_set_fullscreen,
    .window_set_background = lnv_ios_window_set_background,
    .window_set_preferred_orientation = lnv_ios_window_set_preferred_orientation,
    .window_trigger_haptic = lnv_ios_window_trigger_haptic,
    .open_url = lnv_ios_open_url,
    .clipboard_set_text = lnv_ios_clipboard_set_text,
    .clipboard_get_text = lnv_ios_clipboard_get_text,
    .clipboard_set_data = lnv_ios_clipboard_set_data,
    .clipboard_get_data = lnv_ios_clipboard_get_data,
    .clipboard_has_format = lnv_ios_clipboard_has_format,
    .clipboard_list_formats = lnv_ios_clipboard_list_formats,
    .clipboard_clear = lnv_ios_clipboard_clear,
    .show_file_dialog = lnv_ios_show_file_dialog,
    .file_open = lnv_ios_file_open,
    .file_name = lnv_ios_file_name,
    .file_token = lnv_ios_file_token,
    .set_keep_awake = lnv_ios_set_keep_awake,
    .set_audio_session = lnv_ios_set_audio_session,
    .display_color_live = true,
    .system_prefs = lnv_ios_system_prefs,
};

LnvResult lnv_platform_ios_init_(LnvPlatform *p)
{
    if (g_lnv_ios_.loop == NULL || g_lnv_ios_.view == nil) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_create: the iOS backend needs a program that starts with lnv_ios_main, and is created by its "
                                  "init function; inside an application of your own use the host backend with your UIView");
    }
    if (g_lnv_ios_.platform != NULL) return lnv_platform_fail_(p, LNV_ERR_BUSY, "lnv_platform_create: there is one iOS platform at a time");
    p->be = &k_lnv_ios_be_;
    p->be_state = &g_lnv_ios_;
    g_lnv_ios_.platform = p;
    lnv_ios_system_begin_(p);
    lnv_ios_files_begin_(p);
    lnv_mobile_theme_(p, &g_lnv_ios_.shell, lnv_ios_theme_(g_lnv_ios_.view.traitCollection), lnv_time_now_ns());
    return LNV_OK;
}

#endif /* LNV_PLATFORM_HAS_IOS */
