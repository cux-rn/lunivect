/*
 * The system around the window on an iPhone or iPad (T7-IOS-01, RFC-0025 §8.5, §9): which way up, the bars, taps that are felt, the screen
 * that stays on, addresses, and what the user has set. The rules that need no UIKit are in mobile_system.c.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_parts.h"
#include <string.h>

typedef struct LnvIosSystem_ {
    LnvMobileSettings_ settings;
    id watch;                          /* LnvIosSettingsWatch_, while there is a platform */
    UIInterfaceOrientationMask mask;   /* 0: whatever Info.plist allows */
    bool fullscreen;
    bool styled, light_text;           /* the clock: what goes with the background of the application */
    UISelectionFeedbackGenerator *selection;
    UINotificationFeedbackGenerator *notice;
    UIImpactFeedbackGenerator *impact[3];
} LnvIosSystem_;

static LnvIosSystem_ g_iosy_;

/* ---- Which way up ----------------------------------------------------------------------------- */

/* The device's top on the left is the interface's LandscapeRight: UIKit names it after the button at the bottom. */
static uint32_t lnv_iosy_bits_(UIInterfaceOrientationMask mask)
{
    return ((mask & UIInterfaceOrientationMaskPortrait) != 0u ? LNV_MOBILE_UP_ : 0u) |
           ((mask & UIInterfaceOrientationMaskPortraitUpsideDown) != 0u ? LNV_MOBILE_DOWN_ : 0u) |
           ((mask & UIInterfaceOrientationMaskLandscapeRight) != 0u ? LNV_MOBILE_LEFT_ : 0u) |
           ((mask & UIInterfaceOrientationMaskLandscapeLeft) != 0u ? LNV_MOBILE_RIGHT_ : 0u);
}

static UIInterfaceOrientationMask lnv_iosy_mask_(uint32_t bits)
{
    return ((bits & LNV_MOBILE_UP_) != 0u ? UIInterfaceOrientationMaskPortrait : 0u) |
           ((bits & LNV_MOBILE_DOWN_) != 0u ? UIInterfaceOrientationMaskPortraitUpsideDown : 0u) |
           ((bits & LNV_MOBILE_LEFT_) != 0u ? UIInterfaceOrientationMaskLandscapeRight : 0u) |
           ((bits & LNV_MOBILE_RIGHT_) != 0u ? UIInterfaceOrientationMaskLandscapeLeft : 0u);
}

UIInterfaceOrientationMask lnv_ios_orientations_(void)
{
    if (g_iosy_.mask != 0u) return g_iosy_.mask;
    return [UIDevice currentDevice].userInterfaceIdiom == UIUserInterfaceIdiomPad ? UIInterfaceOrientationMaskAll
                                                                                  : UIInterfaceOrientationMaskAllButUpsideDown;
}

LnvResult lnv_ios_window_set_preferred_orientation(LnvPlatform *p, LnvPlatformWindow *w, LnvScreenOrientation orientation)
{
    UIViewController *controller = lnv_ios_controller_();
    UIWindow *window = controller.view.window;
    UIWindowScene *scene = window.windowScene;
    const UIInterfaceOrientationMask allowed = [[UIApplication sharedApplication] supportedInterfaceOrientationsForWindow:window];
    const UIInterfaceOrientation now = scene != nil ? scene.interfaceOrientation : UIInterfaceOrientationPortrait;
    const uint32_t bits = lnv_mobile_turns_(orientation, lnv_iosy_bits_(allowed), lnv_iosy_bits_((UIInterfaceOrientationMask)1u << (uint32_t)now));
    LNV_UNUSED(w);
    if (bits == 0u) {                              /* UIKit would end the program */
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_preferred_orientation: UISupportedInterfaceOrientations in "
                                                         "Info.plist does not have it");
    }
    g_iosy_.mask = orientation == LNV_ORIENTATION_UNSPECIFIED ? 0u : lnv_iosy_mask_(bits);
    if (@available(iOS 16.0, *)) {
        [controller setNeedsUpdateOfSupportedInterfaceOrientations];
        if (scene != nil && g_iosy_.mask != 0u) {
            UIWindowSceneGeometryPreferencesIOS *wish =
                [[[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:g_iosy_.mask] autorelease];
            /* An iPad that shows several programs at once does not turn for one of them. */
            [scene requestGeometryUpdateWithPreferences:wish errorHandler:^(NSError *error) { LNV_UNUSED(error); }];
        }
    } else {
        /* Up to iOS 15 the interface follows the device, and this is how a program says that the device has been turned. */
        if (g_iosy_.mask != 0u && (g_iosy_.mask & ((UIInterfaceOrientationMask)1u << (uint32_t)now)) == 0u) {
            const UIInterfaceOrientation to = (bits & LNV_MOBILE_UP_) != 0u     ? UIInterfaceOrientationPortrait
                                              : (bits & LNV_MOBILE_LEFT_) != 0u ? UIInterfaceOrientationLandscapeRight
                                              : (bits & LNV_MOBILE_RIGHT_) != 0u ? UIInterfaceOrientationLandscapeLeft
                                                                                 : UIInterfaceOrientationPortraitUpsideDown;
            [[UIDevice currentDevice] setValue:[NSNumber numberWithInteger:to] forKey:@"orientation"];
        }
        [UIViewController attemptRotationToDeviceOrientation];
    }
    return LNV_OK;
}

/* ---- The bars --------------------------------------------------------------------------------- */

bool lnv_ios_fullscreen_(void) { return g_iosy_.fullscreen; }

UIStatusBarStyle lnv_ios_bar_style_(void)
{
    if (!g_iosy_.styled) return UIStatusBarStyleDefault;
    return g_iosy_.light_text ? UIStatusBarStyleLightContent : UIStatusBarStyleDarkContent;
}

LnvResult lnv_ios_window_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen)
{
    UIViewController *controller = lnv_ios_controller_();
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    if (g_iosy_.fullscreen == fullscreen) return LNV_OK;
    g_iosy_.fullscreen = fullscreen;
    [controller setNeedsStatusBarAppearanceUpdate];
    [controller setNeedsUpdateOfHomeIndicatorAutoHidden];
    return LNV_OK;                                 /* the safe area follows by itself */
}

/* An application with a dark theme of its own on a light system would have a black clock on black. */
LnvResult lnv_ios_window_set_background(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color)
{
    UIViewController *controller = lnv_ios_controller_();
    const bool light_text = lnv_mobile_dark_(color);
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    controller.view.window.backgroundColor = [UIColor colorWithRed:(CGFloat)color.r / 255.0
                                                             green:(CGFloat)color.g / 255.0
                                                              blue:(CGFloat)color.b / 255.0
                                                             alpha:1.0];
    if (g_iosy_.styled && g_iosy_.light_text == light_text) return LNV_OK;
    g_iosy_.styled = true;
    g_iosy_.light_text = light_text;
    [controller setNeedsStatusBarAppearanceUpdate];
    return LNV_OK;
}

/* ---- Felt ------------------------------------------------------------------------------------- */

/* Every iPhone that runs this has the motor (from the 8 on), and no iPad has one. */
bool lnv_ios_can_haptics_(void)
{
    return [UIDevice currentDevice].userInterfaceIdiom == UIUserInterfaceIdiomPhone;
}

LnvResult lnv_ios_window_trigger_haptic(LnvPlatform *p, LnvPlatformWindow *w, LnvHapticKind kind)
{
    LnvIosSystem_ *s = &g_iosy_;
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    if (!lnv_ios_can_haptics_()) return LNV_ERR_UNSUPPORTED;       /* not worth a line in the log each time */
    if (kind == LNV_HAPTIC_SELECTION) {
        if (s->selection == nil) s->selection = [[UISelectionFeedbackGenerator alloc] init];
        [s->selection selectionChanged];
        [s->selection prepare];                    /* the next one comes soon, and without delay then */
    } else if (kind <= LNV_HAPTIC_HEAVY) {
        static const UIImpactFeedbackStyle style[3] = {UIImpactFeedbackStyleLight, UIImpactFeedbackStyleMedium, UIImpactFeedbackStyleHeavy};
        const uint32_t i = kind - LNV_HAPTIC_LIGHT;
        if (s->impact[i] == nil) s->impact[i] = [[UIImpactFeedbackGenerator alloc] initWithStyle:style[i]];
        [s->impact[i] impactOccurred];
        [s->impact[i] prepare];
    } else {
        if (s->notice == nil) s->notice = [[UINotificationFeedbackGenerator alloc] init];
        [s->notice notificationOccurred:kind == LNV_HAPTIC_SUCCESS   ? UINotificationFeedbackTypeSuccess
                                        : kind == LNV_HAPTIC_WARNING ? UINotificationFeedbackTypeWarning
                                                                     : UINotificationFeedbackTypeError];
    }
    return LNV_OK;
}

/* ---- The rest --------------------------------------------------------------------------------- */

LnvResult lnv_ios_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind)
{
    if (kind == LNV_KEEP_AWAKE_SYSTEM) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_set_keep_awake: iOS keeps a program awake only while the screen is on, "
                                                         "or while it plays sound with UIBackgroundModes audio");
    }
    [UIApplication sharedApplication].idleTimerDisabled = kind == LNV_KEEP_AWAKE_DISPLAY;
    return LNV_OK;
}

LnvResult lnv_ios_open_url(LnvPlatform *p, const char *url)
{
    const size_t cap = strlen(url) * 3u + 1u;      /* at most 8 KiB came in */
    char *plain = (char *)lnv_alloc(p->allocator, cap, 1u);
    NSURL *to = nil;
    if (plain == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_open_url: out of memory");
    if (lnv_mobile_url_(url, plain, cap)) to = [NSURL URLWithString:[NSString stringWithUTF8String:plain]];
    lnv_free(p->allocator, plain, cap, 1u);
    if (to == nil) return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_open_url: not an address");
    [[UIApplication sharedApplication] openURL:to options:@{} completionHandler:^(BOOL opened) {
        LnvPlatform *now;
        (void)lnv_ios_window_(&now);
        if (!opened && now != NULL) LNV_LOG_WARNF(now->ctx, "platform", "lnv_platform_open_url: %s", "no program on this device opens it");
    }];
    return LNV_OK;
}

LnvResult lnv_ios_system_prefs(LnvPlatform *p, LnvSystemPrefs *out)
{
    UITraitCollection *traits = lnv_ios_controller_().traitCollection;
    LNV_UNUSED(p);
    out->theme = traits.userInterfaceStyle == UIUserInterfaceStyleDark    ? LNV_THEME_DARK
                 : traits.userInterfaceStyle == UIUserInterfaceStyleLight ? LNV_THEME_LIGHT
                                                                         : LNV_THEME_UNKNOWN;
    out->high_contrast = UIAccessibilityDarkerSystemColorsEnabled();
    out->reduced_motion = UIAccessibilityIsReduceMotionEnabled();
    out->reduced_transparency = UIAccessibilityIsReduceTransparencyEnabled();
    /* How much the text that one reads is larger than with the setting in the middle. */
    out->font_scale = lnv_mobile_font_scale_((float)[[UIFontMetrics defaultMetrics] scaledValueForValue:100.0] / 100.0f);
    out->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN | LNV_SYS_PREF_REDUCED_MOTION_KNOWN | LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN |
                       LNV_SYS_PREF_FONT_SCALE_KNOWN;
    return LNV_OK;
}

LnvResult lnv_ios_preferred_locales(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvResult r;
    @autoreleasepool {
        NSString *all = [[NSLocale preferredLanguages] componentsJoinedByString:@","];
        const char *utf8 = all.UTF8String;
        r = lnv_locale_from_bcp47_csv_(utf8 != NULL ? utf8 : "", out_nul_separated, out_count, false);
    }
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
}

/* ---- Changes ---------------------------------------------------------------------------------- */

void lnv_ios_settings_(void)
{
    LnvPlatform *p;
    LnvStrBuf names;
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    uint32_t count = 0u;
    const int64_t now = lnv_time_now_ns();
    (void)lnv_ios_window_(&p);
    if (p == NULL) return;
    lnv_strbuf_init(&names, p->allocator);
    if (lnv_ios_preferred_locales(p, &names, &count) == LNV_OK) lnv_mobile_locales_(p, &g_iosy_.settings, &names, now);
    lnv_strbuf_destroy(&names);
    (void)lnv_ios_system_prefs(p, &prefs);
    lnv_mobile_prefs_(p, &g_iosy_.settings, &prefs, now);
    lnv_ios_clipboard_look_(false);
    lnv_ios_kick_();
}

@interface LnvIosSettingsWatch_ : NSObject
- (void)changed:(NSNotification *)note;
- (void)copied:(NSNotification *)note;
@end
@implementation LnvIosSettingsWatch_
- (void)changed:(NSNotification *)note
{
    LNV_UNUSED(note);
    lnv_ios_settings_();
}
- (void)copied:(NSNotification *)note              /* here; what others copy is seen when the program is in front again */
{
    LNV_UNUSED(note);
    lnv_ios_clipboard_look_(false);
}
@end

void lnv_ios_system_begin_(LnvPlatform *p)
{
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    NSArray<NSNotificationName> *names = @[
        UIContentSizeCategoryDidChangeNotification, UIAccessibilityReduceMotionStatusDidChangeNotification,
        UIAccessibilityDarkerSystemColorsStatusDidChangeNotification, UIAccessibilityReduceTransparencyStatusDidChangeNotification,
        NSCurrentLocaleDidChangeNotification
    ];
    lnv_mobile_settings_init_(&g_iosy_.settings, p->allocator);
    g_iosy_.watch = [[LnvIosSettingsWatch_ alloc] init];
    for (NSNotificationName name in names) [center addObserver:g_iosy_.watch selector:@selector(changed:) name:name object:nil];
    [center addObserver:g_iosy_.watch selector:@selector(copied:) name:UIPasteboardChangedNotification object:nil];
    lnv_ios_audio_begin_();
    lnv_ios_clipboard_look_(true);
    lnv_ios_settings_();
}

void lnv_ios_system_end_(void)
{
    LnvIosSystem_ *s = &g_iosy_;
    uint32_t i;
    lnv_ios_audio_end_();
    [[NSNotificationCenter defaultCenter] removeObserver:s->watch];
    [s->watch release];
    [s->selection release];
    [s->notice release];
    for (i = 0u; i < 3u; ++i) [s->impact[i] release];
    lnv_mobile_settings_free_(&s->settings);
    memset(s, 0, sizeof(*s));
    [UIApplication sharedApplication].idleTimerDisabled = NO;
}

#endif /* LNV_PLATFORM_HAS_IOS */
