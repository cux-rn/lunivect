/*
 * Lunivect Platform - native macOS Cocoa global NSMenu bridge (RFC-0026 §7).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting).
 * Untested locally on macOS; validated via macOS CI.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <SDL3/SDL.h>

#include <string.h>

#define LNV_COCOA_DEDUP_CAP_ 16u

typedef struct LnvCocoaDedupToken_ {
    LnvKey key;
    LnvKeyMods mods;
    bool repeat;
    bool used;
} LnvCocoaDedupToken_;

typedef struct LnvCocoaAppMenu_ LnvCocoaAppMenu_;

@interface LnvCocoaMenuItemWrapper : NSObject {
  @public
    LnvCocoaAppMenu_ *owner_;
    uint64_t itemEpoch_;
    uint32_t itemId_;
    LnvAppMenuItemKind kind_;
    LnvAppMenuRole role_;
    LnvKey shortcutKey_;
    LnvKeyMods shortcutMods_;
    NSMenuItem *nsItem_;
}
- (void)onMenuItemAction:(id)sender;
@end

@interface LnvCocoaMenuDelegate : NSObject <NSMenuDelegate> {
  @public
    LnvCocoaAppMenu_ *owner_;
}
- (void)menuWillOpen:(NSMenu *)menu;
- (void)menuDidClose:(NSMenu *)menu;
@end

typedef struct LnvCocoaMenuBuild_ {
    NSMenu *mainMenu;
    NSMenuItem *servicesItem;
    NSMenu *windowsMenu;
    NSMenu *helpMenu;
    NSMutableArray *allMenus;
    NSMutableArray *wrappers;
} LnvCocoaMenuBuild_;

struct LnvCocoaAppMenu_ {
    LnvPlatform *platform;
    bool alive;
    NSMenu *defaultMenu;
    NSMenuItem *defaultServices;    /* in defaultMenu, or nil */
    LnvCocoaMenuDelegate *delegate;
    LnvCocoaMenuBuild_ *current;
    LnvCocoaMenuBuild_ *pending;
    bool hasPending;
    bool statesDirty;
    uint32_t inMenuTracking;
    LnvCocoaDedupToken_ dedup[LNV_COCOA_DEDUP_CAP_];
    uint32_t dedupCount;
    uint32_t suppressQuitCount;
};

static LnvKey lnv_cocoa_norm_key_(LnvKey k)
{
    if (k >= (LnvKey)'A' && k <= (LnvKey)'Z') {
        return k + ((LnvKey)'a' - (LnvKey)'A');
    }
    return k;
}

static LnvKeyMods lnv_cocoa_sdl_mods_(SDL_Keymod m)
{
    LnvKeyMods out = 0u;
    if ((m & SDL_KMOD_SHIFT) != 0) out |= LNV_MOD_SHIFT;
    if ((m & SDL_KMOD_CTRL) != 0) out |= LNV_MOD_CTRL;
    if ((m & SDL_KMOD_ALT) != 0) out |= LNV_MOD_ALT;
    if ((m & SDL_KMOD_GUI) != 0) out |= LNV_MOD_SUPER;
    return out;
}

static void lnv_cocoa_register_dedup_(LnvCocoaAppMenu_ *st, LnvKey key, LnvKeyMods mods, bool repeat)
{
    if (st == NULL || key == LNV_KEY_UNKNOWN) return;
    if (st->dedupCount >= LNV_COCOA_DEDUP_CAP_) return;
    st->dedup[st->dedupCount].key = lnv_cocoa_norm_key_(key);
    st->dedup[st->dedupCount].mods = mods & (LNV_MOD_SHIFT | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER);
    st->dedup[st->dedupCount].repeat = repeat;
    st->dedup[st->dedupCount].used = false;
    st->dedupCount++;
}

static void lnv_cocoa_build_free_(LnvCocoaAppMenu_ *st, LnvCocoaMenuBuild_ *b)
{
    NSUInteger i;
    if (b == NULL) return;
    if (b->wrappers != nil) {
        for (i = 0u; i < [b->wrappers count]; ++i) {
            LnvCocoaMenuItemWrapper *w = (LnvCocoaMenuItemWrapper *)[b->wrappers objectAtIndex:i];
            w->owner_ = NULL;
            if (w->nsItem_ != nil && [w->nsItem_ target] == w) {
                [w->nsItem_ setTarget:nil];
                [w->nsItem_ setAction:NULL];
            }
            w->nsItem_ = nil;
        }
        [b->wrappers release];
        b->wrappers = nil;
    }
    if (b->allMenus != nil) {
        for (i = 0u; i < [b->allMenus count]; ++i) {
            NSMenu *m = (NSMenu *)[b->allMenus objectAtIndex:i];
            if ([m delegate] == st->delegate) {
                [m setDelegate:nil];
            }
        }
        [b->allMenus release];
        b->allMenus = nil;
    }
    if (b->mainMenu != nil) {
        [b->mainMenu release];
        b->mainMenu = nil;
    }
    b->servicesItem = nil;
    b->windowsMenu = nil;
    b->helpMenu = nil;
    lnv_free(st->platform->allocator, b, sizeof(LnvCocoaMenuBuild_), LNV_ALIGNOF(LnvCocoaMenuBuild_));
}

static NSMenuItem *lnv_cocoa_item_with_(NSMenu *menu)
{
    NSMenu *up = [menu supermenu];
    const NSInteger at = up != nil ? [up indexOfItemWithSubmenu:menu] : -1;
    return at >= 0 ? [up itemAtIndex:at] : nil;
}

/* The menu that the system fills with the services. macOS 26 stays with the first one that it was ever given: that one moves to `item`.
 * Older versions take the one that is there. */
static void lnv_cocoa_show_services_(NSMenuItem *item)
{
    NSMenu *now;
    [NSApp setServicesMenu:[item submenu]];
    now = [NSApp servicesMenu];
    if (item == nil || now == nil || now == [item submenu]) return;
    [now retain];
    [lnv_cocoa_item_with_(now) setSubmenu:nil];
    [item setSubmenu:now];
    [now release];
}

static void lnv_cocoa_apply_system_menus_(const LnvCocoaAppMenu_ *st, LnvCocoaMenuBuild_ *b)
{
    if (NSApp == nil) return;
    lnv_cocoa_show_services_(b != NULL ? b->servicesItem : st->defaultServices);
    if (b == NULL) {
        [NSApp setWindowsMenu:nil];
        [NSApp setHelpMenu:nil];
        return;
    }
    [NSApp setWindowsMenu:b->windowsMenu];
    [NSApp setHelpMenu:b->helpMenu];
}

static void lnv_cocoa_install_build_(LnvCocoaAppMenu_ *st, LnvCocoaMenuBuild_ *b)
{
    if (NSApp == nil) return;
    if (b != NULL && b->mainMenu != nil) {
        [NSApp setMainMenu:b->mainMenu];
        lnv_cocoa_apply_system_menus_(st, b);
    } else {
        lnv_cocoa_apply_system_menus_(st, NULL);
        [NSApp setMainMenu:st->defaultMenu];
    }
}

static bool lnv_cocoa_sync_build_item_(LnvCocoaMenuBuild_ *b, uint32_t item_id, bool enabled, bool checked)
{
    NSUInteger i;
    if (b == NULL || b->wrappers == nil) return false;
    for (i = 0u; i < [b->wrappers count]; ++i) {
        LnvCocoaMenuItemWrapper *w = (LnvCocoaMenuItemWrapper *)[b->wrappers objectAtIndex:i];
        if (w->itemId_ == item_id && w->nsItem_ != nil) {
            [w->nsItem_ setEnabled:enabled ? YES : NO];
            if (w->kind_ == LNV_APP_MENU_ITEM_CHECKBOX) {
                [w->nsItem_ setState:checked ? NSControlStateValueOn : NSControlStateValueOff];
            }
            return true;
        }
    }
    return false;
}

static void lnv_cocoa_flush_pending_(LnvCocoaAppMenu_ *st)
{
    if (st == NULL || !st->alive || st->inMenuTracking > 0u) return;
    if (st->hasPending) {
        LnvCocoaMenuBuild_ *old = st->current;
        st->current = st->pending;
        st->pending = NULL;
        st->hasPending = false;
        st->statesDirty = false;
        lnv_cocoa_install_build_(st, st->current);
        lnv_cocoa_build_free_(st, old);
        return;
    }
    if (st->statesDirty && st->current != NULL && st->platform->app_menu_mirror != NULL) {
        const LnvAppMenuMirror_ *m = st->platform->app_menu_mirror;
        uint32_t i;
        for (i = 0u; i < m->node_count; ++i) {
            const LnvAppMenuMirrorNode_ *node = &m->nodes[i];
            if (node->item_id != 0u && node->kind != LNV_APP_MENU_ITEM_SEPARATOR) {
                (void)lnv_cocoa_sync_build_item_(st->current, node->item_id, node->enabled, node->checked);
            }
        }
        st->statesDirty = false;
    }
}

@implementation LnvCocoaMenuItemWrapper

- (void)onMenuItemAction:(id)sender
{
    LnvCocoaAppMenu_ *st = owner_;
    LnvPlatform *p;
    NSEvent *cur;
    LnvEvent ev;
    bool new_checked = false;
    (void)sender;
    if (st == NULL || !st->alive || st->platform == NULL) return;
    p = st->platform;

    cur = NSApp != nil ? [NSApp currentEvent] : nil;
    if (cur != nil && [cur type] == NSEventTypeKeyDown && shortcutKey_ != LNV_KEY_UNKNOWN) {
        lnv_cocoa_register_dedup_(st, shortcutKey_, shortcutMods_, [cur isARepeat] ? true : false);
    }
    lnv_sdl_catch_up_(p);              /* the keys before this one are in the queue of SDL, and come first (KI-333) */

    if (role_ == LNV_APP_MENU_ROLE_QUIT && itemId_ == 0u) {
        st->suppressQuitCount++;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_QUIT_REQUESTED;
        ev.window_id = 0u;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        lnv_platform_wake(p);
        return;
    }

    if (role_ == LNV_APP_MENU_ROLE_QUIT) {
        st->suppressQuitCount++;
    }

    if (kind_ == LNV_APP_MENU_ITEM_CHECKBOX && nsItem_ != nil) {
        bool was_checked = ([nsItem_ state] == NSControlStateValueOn);
        new_checked = !was_checked;
        [nsItem_ setState:new_checked ? NSControlStateValueOn : NSControlStateValueOff];
    }

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.window_id = 0u;
    ev.u.app_menu.menu_epoch = itemEpoch_; /* Strictly bound at item creation; NEVER read p->app_menu_epoch */
    ev.u.app_menu.item_id = itemId_;
    ev.u.app_menu.role = role_;
    ev.u.app_menu.target_window_id = lnv_platform_focused_window_id_(p);
    ev.u.app_menu.checked = new_checked;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    lnv_platform_wake(p);
}

@end

@implementation LnvCocoaMenuDelegate

- (void)menuWillOpen:(NSMenu *)menu
{
    (void)menu;
    if (owner_ != NULL && owner_->alive) {
        owner_->inMenuTracking++;
    }
}

- (void)menuDidClose:(NSMenu *)menu
{
    (void)menu;
    if (owner_ != NULL && owner_->alive) {
        if (owner_->inMenuTracking > 0u) {
            owner_->inMenuTracking--;
        }
        if (owner_->inMenuTracking == 0u) {
            lnv_cocoa_flush_pending_(owner_);
        }
    }
}

@end

static NSString *lnv_cocoa_key_equiv_(LnvKey key)
{
    unichar ch;
    if (key == LNV_KEY_UNKNOWN) return @"";
    if (key >= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1) &&
        key <= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12)) {
        ch = (unichar)(NSF1FunctionKey + (key - LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1)));
        return [NSString stringWithCharacters:&ch length:1];
    }
    switch (key) {
    case LNV_KEY_RETURN: return @"\r";
    case LNV_KEY_ESCAPE: return @"\x1b";
    case LNV_KEY_BACKSPACE:
        ch = (unichar)NSBackspaceCharacter;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_TAB: return @"\t";
    case LNV_KEY_SPACE: return @" ";
    case LNV_KEY_DELETE:
        ch = (unichar)NSDeleteCharacter;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_LEFT:
        ch = (unichar)NSLeftArrowFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_RIGHT:
        ch = (unichar)NSRightArrowFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_UP:
        ch = (unichar)NSUpArrowFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_DOWN:
        ch = (unichar)NSDownArrowFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_HOME:
        ch = (unichar)NSHomeFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_END:
        ch = (unichar)NSEndFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_PAGEUP:
        ch = (unichar)NSPageUpFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_PAGEDOWN:
        ch = (unichar)NSPageDownFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    case LNV_KEY_INSERT:
        ch = (unichar)NSInsertFunctionKey;
        return [NSString stringWithCharacters:&ch length:1];
    default:
        break;
    }
    if ((key & LNV_KEY_SCANCODE_MASK) == 0u && key > 0u && key <= 0xFFFFu) {
        ch = (unichar)lnv_cocoa_norm_key_(key);
        return [NSString stringWithCharacters:&ch length:1];
    }
    return @"";
}

static NSEventModifierFlags lnv_cocoa_mod_mask_(LnvKeyMods mods)
{
    NSEventModifierFlags mask = 0;
    if ((mods & LNV_MOD_SUPER) != 0u) mask |= NSEventModifierFlagCommand;
    if ((mods & LNV_MOD_CTRL) != 0u) mask |= NSEventModifierFlagControl;
    if ((mods & LNV_MOD_ALT) != 0u) mask |= NSEventModifierFlagOption;
    if ((mods & LNV_MOD_SHIFT) != 0u) mask |= NSEventModifierFlagShift;
    return mask;
}

static bool lnv_cocoa_populate_menu_(LnvCocoaAppMenu_ *st,
                                     LnvCocoaMenuBuild_ *build,
                                     NSMenu *nsMenu,
                                     const LnvAppMenuMirror_ *mirror,
                                     uint32_t first_idx,
                                     uint32_t count,
                                     uint64_t next_epoch)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        const LnvAppMenuMirrorNode_ *node = &mirror->nodes[first_idx + i];
        if (node->kind == LNV_APP_MENU_ITEM_SEPARATOR) {
            [nsMenu addItem:[NSMenuItem separatorItem]];
            continue;
        }
        {
            const char *label_c = mirror->strings + node->label_offset;
            NSString *title = [NSString stringWithUTF8String:label_c];
            NSString *key_eq = lnv_cocoa_key_equiv_(node->key);
            NSMenuItem *item;
            if (title == nil) return false;
            item = [[NSMenuItem alloc] initWithTitle:title action:NULL keyEquivalent:key_eq];
            if (item == nil) return false;
            [item setEnabled:node->enabled ? YES : NO];
            if (node->key != LNV_KEY_UNKNOWN) {
                [item setKeyEquivalentModifierMask:lnv_cocoa_mod_mask_(node->mods)];
            }
            if (node->kind == LNV_APP_MENU_ITEM_CHECKBOX) {
                [item setState:node->checked ? NSControlStateValueOn : NSControlStateValueOff];
            }
            if (node->kind == LNV_APP_MENU_ITEM_SUBMENU) {
                NSMenu *sub = [[NSMenu alloc] initWithTitle:title];
                if (sub == nil) {
                    [item release];
                    return false;
                }
                if (node->role != LNV_APP_MENU_ROLE_SERVICES) {      /* AppKit fills that one, and wants to be its delegate */
                    [sub setAutoenablesItems:NO];
                    [sub setDelegate:st->delegate];
                }
                [build->allMenus addObject:sub];
                if (node->child_count > 0u) {
                    if (!lnv_cocoa_populate_menu_(st, build, sub, mirror,
                                                  node->first_child, node->child_count, next_epoch)) {
                        [sub release];
                        [item release];
                        return false;
                    }
                }
                if (node->role == LNV_APP_MENU_ROLE_SERVICES) {
                    build->servicesItem = item;
                } else if (node->role == LNV_APP_MENU_ROLE_WINDOW_MENU) {
                    build->windowsMenu = sub;
                } else if (node->role == LNV_APP_MENU_ROLE_HELP_MENU) {
                    build->helpMenu = sub;
                }
                [item setSubmenu:sub];
                [sub release];
                if (node->item_id != 0u) {
                    LnvCocoaMenuItemWrapper *w = [[LnvCocoaMenuItemWrapper alloc] init];
                    if (w == nil) {
                        [item release];
                        return false;
                    }
                    w->owner_ = st;
                    w->itemEpoch_ = next_epoch;
                    w->itemId_ = node->item_id;
                    w->kind_ = node->kind;
                    w->role_ = node->role;
                    w->nsItem_ = item;
                    [build->wrappers addObject:w];
                    [w release];
                }
            } else {
                LnvCocoaMenuItemWrapper *w = [[LnvCocoaMenuItemWrapper alloc] init];
                if (w == nil) {
                    [item release];
                    return false;
                }
                w->owner_ = st;
                w->itemEpoch_ = next_epoch;
                w->itemId_ = node->item_id;
                w->kind_ = node->kind;
                w->role_ = node->role;
                w->shortcutKey_ = node->key;
                w->shortcutMods_ = node->mods;
                w->nsItem_ = item;
                [build->wrappers addObject:w];
                [w release];

                switch (node->role) {
                case LNV_APP_MENU_ROLE_HIDE:
                    [item setTarget:NSApp];
                    [item setAction:@selector(hide:)];
                    break;
                case LNV_APP_MENU_ROLE_HIDE_OTHERS:
                    [item setTarget:NSApp];
                    [item setAction:@selector(hideOtherApplications:)];
                    break;
                case LNV_APP_MENU_ROLE_SHOW_ALL:
                    [item setTarget:NSApp];
                    [item setAction:@selector(unhideAllApplications:)];
                    break;
                case LNV_APP_MENU_ROLE_MINIMIZE:
                    [item setTarget:nil];
                    [item setAction:@selector(performMiniaturize:)];
                    break;
                case LNV_APP_MENU_ROLE_ZOOM:
                    [item setTarget:nil];
                    [item setAction:@selector(performZoom:)];
                    break;
                case LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN:
                    [item setTarget:nil];
                    [item setAction:@selector(toggleFullScreen:)];
                    break;
                default:
                    [item setTarget:w];
                    [item setAction:@selector(onMenuItemAction:)];
                    break;
                }
            }
            [nsMenu addItem:item];
            [item release];
        }
    }
    return true;
}

static LnvCocoaMenuBuild_ *lnv_cocoa_build_tree_(LnvCocoaAppMenu_ *st,
                                                 const LnvAppMenuMirror_ *mirror,
                                                 uint64_t next_epoch)
{
    LnvCocoaMenuBuild_ *build;
    uint32_t i;
    build = (LnvCocoaMenuBuild_ *)lnv_alloc(st->platform->allocator,
                                            sizeof(LnvCocoaMenuBuild_),
                                            LNV_ALIGNOF(LnvCocoaMenuBuild_));
    if (build == NULL) return NULL;
    memset(build, 0, sizeof(*build));
    build->mainMenu = [[NSMenu alloc] initWithTitle:@"MainMenu"];
    build->allMenus = [[NSMutableArray alloc] init];
    build->wrappers = [[NSMutableArray alloc] init];
    if (build->mainMenu == nil || build->allMenus == nil || build->wrappers == nil) {
        lnv_cocoa_build_free_(st, build);
        return NULL;
    }
    [build->mainMenu setAutoenablesItems:NO];
    [build->mainMenu setDelegate:st->delegate];
    [build->allMenus addObject:build->mainMenu];

    for (i = 0u; i < mirror->root_count; ++i) {
        uint32_t idx = mirror->root_indices[i];
        const LnvAppMenuMirrorNode_ *top = &mirror->nodes[idx];
        const char *title_c = mirror->strings + top->label_offset;
        NSString *title = [NSString stringWithUTF8String:title_c];
        NSMenuItem *topItem;
        NSMenu *sub;
        if (title == nil) {
            lnv_cocoa_build_free_(st, build);
            return NULL;
        }
        topItem = [[NSMenuItem alloc] initWithTitle:title action:NULL keyEquivalent:@""];
        sub = [[NSMenu alloc] initWithTitle:title];
        if (topItem == nil || sub == nil) {
            [topItem release];
            [sub release];
            lnv_cocoa_build_free_(st, build);
            return NULL;
        }
        [topItem setEnabled:top->enabled ? YES : NO];
        [sub setAutoenablesItems:NO];
        [sub setDelegate:st->delegate];
        [build->allMenus addObject:sub];
        if (top->child_count > 0u) {
            if (!lnv_cocoa_populate_menu_(st, build, sub, mirror,
                                          top->first_child, top->child_count, next_epoch)) {
                [sub release];
                [topItem release];
                lnv_cocoa_build_free_(st, build);
                return NULL;
            }
        }
        if (top->role == LNV_APP_MENU_ROLE_SERVICES) {
            build->servicesItem = topItem;
        } else if (top->role == LNV_APP_MENU_ROLE_WINDOW_MENU) {
            build->windowsMenu = sub;
        } else if (top->role == LNV_APP_MENU_ROLE_HELP_MENU) {
            build->helpMenu = sub;
        }
        [topItem setSubmenu:sub];
        [sub release];
        [build->mainMenu addItem:topItem];
        [topItem release];
    }
    return build;
}

void *lnv_cocoa_app_menu_init_(LnvPlatform *p)
{
    LnvCocoaAppMenu_ *st;
    NSAutoreleasePool *pool;
    if (p == NULL) return NULL;
    st = (LnvCocoaAppMenu_ *)lnv_alloc(p->allocator, sizeof(LnvCocoaAppMenu_), LNV_ALIGNOF(LnvCocoaAppMenu_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->platform = p;
    st->alive = true;

    pool = [[NSAutoreleasePool alloc] init];
    if (NSApp != nil) {
        NSMenu *def = [NSApp mainMenu];
        if (def != nil) st->defaultMenu = [def retain];
        st->defaultServices = lnv_cocoa_item_with_([NSApp servicesMenu]);
    }
    st->delegate = [[LnvCocoaMenuDelegate alloc] init];
    if (st->delegate != nil) {
        st->delegate->owner_ = st;
    }
    [pool drain];
    if (st->delegate == nil) {
        if (st->defaultMenu != nil) {
            pool = [[NSAutoreleasePool alloc] init];
            [st->defaultMenu release];
            [pool drain];
        }
        lnv_free(p->allocator, st, sizeof(LnvCocoaAppMenu_), LNV_ALIGNOF(LnvCocoaAppMenu_));
        return NULL;
    }
    return st;
}

void lnv_cocoa_app_menu_destroy_(LnvPlatform *p, void *state)
{
    LnvCocoaAppMenu_ *st = (LnvCocoaAppMenu_ *)state;
    NSAutoreleasePool *pool;
    NSUInteger i;
    if (st == NULL) return;
    st->alive = false;

    pool = [[NSAutoreleasePool alloc] init];
    if (st->current != NULL && st->current->allMenus != nil) {
        for (i = 0u; i < [st->current->allMenus count]; ++i) {
            NSMenu *m = (NSMenu *)[st->current->allMenus objectAtIndex:i];
            if ([m respondsToSelector:@selector(cancelTrackingWithoutAnimation)]) {
                [m cancelTrackingWithoutAnimation];
            }
        }
    }
    if (NSApp != nil) {
        lnv_cocoa_apply_system_menus_(st, NULL);
        [NSApp setMainMenu:st->defaultMenu];
    }
    lnv_cocoa_build_free_(st, st->pending);
    st->pending = NULL;
    lnv_cocoa_build_free_(st, st->current);
    st->current = NULL;
    if (st->delegate != nil) {
        st->delegate->owner_ = NULL;
        [st->delegate release];
        st->delegate = nil;
    }
    if (st->defaultMenu != nil) {
        [st->defaultMenu release];
        st->defaultMenu = nil;
    }
    [pool drain];

    lnv_free(p->allocator, st, sizeof(LnvCocoaAppMenu_), LNV_ALIGNOF(LnvCocoaAppMenu_));
}

LnvResult lnv_cocoa_app_menu_set_(LnvPlatform *p, void *state, const LnvAppMenuMirror_ *mirror, uint64_t next_epoch)
{
    LnvCocoaAppMenu_ *st = (LnvCocoaAppMenu_ *)state;
    NSAutoreleasePool *pool;
    LnvCocoaMenuBuild_ *build = NULL;
    if (st == NULL || !st->alive) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_set_app_menu: Cocoa app menu unavailable");
    }
    pool = [[NSAutoreleasePool alloc] init];
    if (mirror != NULL && mirror->root_count > 0u) {
        build = lnv_cocoa_build_tree_(st, mirror, next_epoch);
        if (build == NULL) {
            [pool drain];
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                      "lnv_platform_set_app_menu: failed to build NSMenu tree");
        }
    }
    if (st->inMenuTracking > 0u) {
        lnv_cocoa_build_free_(st, st->pending);
        st->pending = build;
        st->hasPending = true;
        st->statesDirty = false;
    } else {
        LnvCocoaMenuBuild_ *old = st->current;
        st->current = build;
        lnv_cocoa_install_build_(st, st->current);
        lnv_cocoa_build_free_(st, old);
        st->statesDirty = false;
    }
    [pool drain];
    return LNV_OK;
}

LnvResult lnv_cocoa_app_menu_set_item_state_(void *state, uint32_t item_id, bool enabled, bool checked)
{
    LnvCocoaAppMenu_ *st = (LnvCocoaAppMenu_ *)state;
    NSAutoreleasePool *pool;
    if (st == NULL || !st->alive) return LNV_ERR_UNSUPPORTED;
    pool = [[NSAutoreleasePool alloc] init];
    if (st->inMenuTracking > 0u) {
        if (st->hasPending && st->pending != NULL) {
            (void)lnv_cocoa_sync_build_item_(st->pending, item_id, enabled, checked);
        } else {
            st->statesDirty = true;
        }
    } else if (st->current != NULL) {
        (void)lnv_cocoa_sync_build_item_(st->current, item_id, enabled, checked);
    }
    [pool drain];
    return LNV_OK;
}

bool lnv_cocoa_app_menu_filter_sdl_event_(void *state, const void *sdl_event)
{
    LnvCocoaAppMenu_ *st = (LnvCocoaAppMenu_ *)state;
    const SDL_Event *e = (const SDL_Event *)sdl_event;
    if (st == NULL || !st->alive || e == NULL) return false;
    if (e->type == SDL_EVENT_QUIT) {
        if (st->suppressQuitCount > 0u) {
            st->suppressQuitCount--;
            return true;
        }
        return false;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && st->dedupCount > 0u) {
        LnvKey k = lnv_cocoa_norm_key_((LnvKey)e->key.key);
        LnvKeyMods mods = lnv_cocoa_sdl_mods_(e->key.mod);
        bool repeat = e->key.repeat ? true : false;
        uint32_t i;
        for (i = 0u; i < st->dedupCount; ++i) {
            if (!st->dedup[i].used &&
                st->dedup[i].key == k &&
                st->dedup[i].mods == mods &&
                st->dedup[i].repeat == repeat) {
                st->dedup[i].used = true;
                return true;
            }
        }
    }
    return false;
}

void lnv_cocoa_app_menu_end_pump_(void *state)
{
    LnvCocoaAppMenu_ *st = (LnvCocoaAppMenu_ *)state;
    if (st == NULL) return;
    st->dedupCount = 0u;
    st->suppressQuitCount = 0u;
}

#else /* non-macOS Apple targets */

void *lnv_cocoa_app_menu_init_(LnvPlatform *p)
{
    LNV_UNUSED(p);
    return NULL;
}

void lnv_cocoa_app_menu_destroy_(LnvPlatform *p, void *state)
{
    LNV_UNUSED(p);
    LNV_UNUSED(state);
}

LnvResult lnv_cocoa_app_menu_set_(LnvPlatform *p, void *state, const LnvAppMenuMirror_ *mirror, uint64_t next_epoch)
{
    LNV_UNUSED(state);
    LNV_UNUSED(mirror);
    LNV_UNUSED(next_epoch);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_set_app_menu: unsupported on this Apple target");
}

LnvResult lnv_cocoa_app_menu_set_item_state_(void *state, uint32_t item_id, bool enabled, bool checked)
{
    LNV_UNUSED(state);
    LNV_UNUSED(item_id);
    LNV_UNUSED(enabled);
    LNV_UNUSED(checked);
    return LNV_ERR_UNSUPPORTED;
}

bool lnv_cocoa_app_menu_filter_sdl_event_(void *state, const void *sdl_event)
{
    LNV_UNUSED(state);
    LNV_UNUSED(sdl_event);
    return false;
}

void lnv_cocoa_app_menu_end_pump_(void *state)
{
    LNV_UNUSED(state);
}

#endif
