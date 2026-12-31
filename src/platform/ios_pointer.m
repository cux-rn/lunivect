/*
 * What a trackpad, a mouse and a Pencil above the glass do on an iPad besides touching (T7-IOS-01, RFC-0025 §8.5): UIKit has no events for
 * it, only gesture recognizers, so each of them says one thing. Fingers and pressed buttons are touches, in backend_ios.m.
 * Info.plist has to say UIApplicationSupportsIndirectInputEvents, or UIKit turns all of it into fingers.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_parts.h"
#include <math.h>
#include <string.h>

@interface LnvIosPointing_ : NSObject <UIGestureRecognizerDelegate>
@end

typedef struct LnvIosPointer_ {
    UIView *view;
    UIHoverGestureRecognizer *mouse, *pencil;
    UIPanGestureRecognizer *pad, *wheel;
    UIPinchGestureRecognizer *pinch;
    UIRotationGestureRecognizer *turn;
    LnvMobileGlide_ glide;
    float pinched;                     /* see lnv_platform_measure_pinch_ */
    float turned;                      /* since the gesture began, clockwise */
} LnvIosPointer_;

static LnvIosPointer_ g_iosp_;

static void lnv_iosp_send_(LnvEvent *ev)
{
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    if (w == NULL) return;
    ev->window_id = w->id;
    ev->timestamp_ns = lnv_time_now_ns();
    (void)lnv_platform_queue_event_(p, ev, NULL, 0u);
    lnv_ios_kick_();
}

static void lnv_iosp_gesture_(UIGestureRecognizer *g, LnvEventType type, float scale, float turned)
{
    const CGPoint at = [g locationInView:g_iosp_.view];
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    switch (g.state) {
    case UIGestureRecognizerStateBegan: ev.u.gesture.phase = LNV_GESTURE_BEGIN; break;
    case UIGestureRecognizerStateChanged: ev.u.gesture.phase = LNV_GESTURE_UPDATE; break;
    case UIGestureRecognizerStateEnded: ev.u.gesture.phase = LNV_GESTURE_END; break;
    default: ev.u.gesture.phase = LNV_GESTURE_CANCEL; break;
    }
    ev.u.gesture.finger_count = 2u;
    ev.u.gesture.center_x = (float)at.x;
    ev.u.gesture.center_y = (float)at.y;
    ev.u.gesture.scale = 1.0f;
    if (type == LNV_EVENT_GESTURE_PINCH) {
        lnv_platform_measure_pinch_(&ev, scale, true, &g_iosp_.pinched);
    } else {
        if (ev.u.gesture.phase == LNV_GESTURE_BEGIN) g_iosp_.turned = turned;
        if (ev.u.gesture.phase == LNV_GESTURE_UPDATE && isfinite(turned)) {
            ev.u.gesture.rotation_rad = g_iosp_.turned - turned;       /* UIKit counts clockwise */
            g_iosp_.turned = turned;
        }
    }
    lnv_iosp_send_(&ev);
}

@implementation LnvIosPointing_
- (void)hovers:(UIHoverGestureRecognizer *)g
{
    const CGPoint at = [g locationInView:g_iosp_.view];
    const bool pencil = g == g_iosp_.pencil;
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    LnvEvent ev;
    if (w == NULL) return;
    memset(&ev, 0, sizeof(ev));
    if (g.state == UIGestureRecognizerStateBegan || g.state == UIGestureRecognizerStateChanged) {
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.pointer_type = pencil ? LNV_POINTER_PEN : LNV_POINTER_MOUSE;
        ev.u.pointer.pointer_id = pencil ? LNV_MOBILE_TOUCHES_ + 1u : 0u;       /* no finger has that */
        ev.u.pointer.x = (float)at.x;
        ev.u.pointer.y = (float)at.y;
        ev.u.pointer.pressure = pencil ? 0.0f : 1.0f;
        ev.u.pointer.mods = lnv_ios_mods_(g.modifierFlags);
    } else {
        ev.type = LNV_EVENT_WINDOW_POINTER_LEAVE;
    }
    lnv_iosp_send_(&ev);
}
- (void)scrolls:(UIPanGestureRecognizer *)g
{
    UIView *v = g_iosp_.view;
    const CGPoint at = [g locationInView:v], by = [g translationInView:v];
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    LnvMobileScroll_ s;
    if (w == NULL) return;
    s.x = (float)at.x;
    s.y = (float)at.y;
    s.dx = (float)by.x;
    s.dy = (float)by.y;
    s.notches = g == g_iosp_.wheel;
    s.mods = lnv_ios_mods_(g.modifierFlags);
    s.ns = lnv_time_now_ns();
    if (g.state == UIGestureRecognizerStateBegan || g.state == UIGestureRecognizerStateChanged) {
        g_iosp_.glide.on = false;
        [g setTranslation:CGPointZero inView:v];
        lnv_mobile_scroll_(p, w->id, &s);
    } else if (g.state == UIGestureRecognizerStateEnded) {
        const CGPoint speed = [g velocityInView:v];
        lnv_mobile_scroll_(p, w->id, &s);
        lnv_mobile_glide_begin_(&g_iosp_.glide, &s, (float)speed.x, (float)speed.y);
    }
    lnv_ios_kick_();
}
- (void)pinches:(UIPinchGestureRecognizer *)g { lnv_iosp_gesture_(g, LNV_EVENT_GESTURE_PINCH, (float)g.scale, 0.0f); }
- (void)turns:(UIRotationGestureRecognizer *)g { lnv_iosp_gesture_(g, LNV_EVENT_GESTURE_ROTATE, 1.0f, (float)g.rotation); }

/* What hovers is a touch for UIKit, too (UITouchPhaseRegionEntered). Of the others only the trackpad is for them: what two fingers do on
 * the glass the application finds out itself. */
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldReceiveTouch:(UITouch *)touch
{
    LNV_UNUSED(touch);
    return g == g_iosp_.mouse || g == g_iosp_.pencil;
}
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldReceiveEvent:(UIEvent *)event
{
    if (g == g_iosp_.pad || g == g_iosp_.wheel) {
        if (event.type != UIEventTypeScroll) return NO;
        g_iosp_.glide.on = false;                  /* fingers on the trackpad hold what still runs */
        return YES;
    }
    if (g == g_iosp_.pinch || g == g_iosp_.turn) return event.type == UIEventTypeTransform;
    return YES;
}
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)other
{
    LNV_UNUSED(g);
    LNV_UNUSED(other);
    return YES;
}
@end

static void lnv_iosp_add_(UIGestureRecognizer *g, id<UIGestureRecognizerDelegate> teller)
{
    g.cancelsTouchesInView = NO;
    g.delaysTouchesEnded = NO;
    g.delegate = teller;
    [g_iosp_.view addGestureRecognizer:g];         /* which keeps it */
    [g release];
}

void lnv_ios_pointer_attach_(UIView *view)
{
    LnvIosPointer_ *s = &g_iosp_;
    LnvIosPointing_ *t;
    if (s->view != nil) return;
    s->view = view;
    t = [[LnvIosPointing_ alloc] init];            /* for good: a recognizer does not keep it */
    s->mouse = [[UIHoverGestureRecognizer alloc] initWithTarget:t action:@selector(hovers:)];
    s->mouse.allowedTouchTypes = @[ @(UITouchTypeIndirectPointer) ];
    lnv_iosp_add_(s->mouse, t);
    s->pencil = [[UIHoverGestureRecognizer alloc] initWithTarget:t action:@selector(hovers:)];
    s->pencil.allowedTouchTypes = @[ @(UITouchTypePencil) ];
    lnv_iosp_add_(s->pencil, t);
    s->pad = [[UIPanGestureRecognizer alloc] initWithTarget:t action:@selector(scrolls:)];
    s->pad.allowedScrollTypesMask = UIScrollTypeMaskContinuous;
    lnv_iosp_add_(s->pad, t);
    s->wheel = [[UIPanGestureRecognizer alloc] initWithTarget:t action:@selector(scrolls:)];
    s->wheel.allowedScrollTypesMask = UIScrollTypeMaskDiscrete;
    lnv_iosp_add_(s->wheel, t);
    s->pinch = [[UIPinchGestureRecognizer alloc] initWithTarget:t action:@selector(pinches:)];
    lnv_iosp_add_(s->pinch, t);
    s->turn = [[UIRotationGestureRecognizer alloc] initWithTarget:t action:@selector(turns:)];
    lnv_iosp_add_(s->turn, t);
}

int64_t lnv_ios_pointer_before_(int64_t now)
{
    LnvPlatform *p;
    LnvPlatformWindow *w = lnv_ios_window_(&p);
    if (w == NULL) {
        g_iosp_.glide.on = false;
        return INT64_MAX;
    }
    return lnv_mobile_glide_step_(p, w->id, &g_iosp_.glide, now) ? 0 : INT64_MAX;
}

void lnv_ios_pointer_let_go_(void)
{
    g_iosp_.glide.on = false;
}

#endif /* LNV_PLATFORM_HAS_IOS */
