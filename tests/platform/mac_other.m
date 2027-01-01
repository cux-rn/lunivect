/*
 * The other program of the tests on a Mac: it drags something into our window, takes what we drag, or looks at the clipboard.
 * SPDX-License-Identifier: MIT
 *
 *     mac_other give text|html|files|web <path>...     a red window; dragging from it gives that
 *     mac_other take copy|move|none                    a green window; says what it gets
 *     mac_other keys plain|full                        a yellow window, in front with the keyboard; says what is typed. full: fills the screen
 *     mac_other read <type>                            what the clipboard has for a type of the system
 *     mac_other write <text>
 * One line on stdout for everything that happens. It ends when its stdin does.
 */
#import <AppKit/AppKit.h>

#include <stdio.h>
#include <string.h>

static void say(NSString *s)
{
    printf("%s\n", [s stringByReplacingOccurrencesOfString:@"\n" withString:@"|"].UTF8String);
    (void)fflush(stdout);
}

@interface Give : NSView <NSDraggingSource> {
@public
    NSArray<NSPasteboardItem *> *(^items)(void);     /* new ones for every drag: each can be written once */
    bool started;
}
@end
@implementation Give
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDown:(NSEvent *)e
{
    (void)e;
    say(@"down");
    started = false;                   /* there can be movements left of the drag before */
}
- (void)mouseDragged:(NSEvent *)e
{
    NSMutableArray *all = [NSMutableArray array];
    if (started) return;
    started = true;
    for (NSPasteboardItem *item in items()) {
        NSDraggingItem *di = [[[NSDraggingItem alloc] initWithPasteboardWriter:item] autorelease];
        [di setDraggingFrame:NSMakeRect(0, 0, 20, 20) contents:[[[NSImage alloc] initWithSize:NSMakeSize(20, 20)] autorelease]];
        [all addObject:di];
    }
    (void)[self beginDraggingSessionWithItems:all event:e source:self];
    say(@"begun");
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c
{
    (void)s;
    (void)c;
    return NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink | NSDragOperationGeneric;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op
{
    (void)s;
    (void)p;
    say([NSString stringWithFormat:@"end %s", op == NSDragOperationCopy ? "copy" : op == NSDragOperationMove ? "move" : op == NSDragOperationLink ? "link"
         : op == NSDragOperationNone ? "none" : "other"]);
}
@end

static void say_content(NSPasteboard *pb)
{
    NSArray<NSURL *> *files = [pb readObjectsForClasses:@[ NSURL.class ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    NSString *text = [pb stringForType:NSPasteboardTypeString];
    NSString *html = [pb stringForType:NSPasteboardTypeHTML];
    NSString *own = [pb stringForType:@"org.lunivect.drag"];
    NSArray<NSAttributedString *> *shown = [pb readObjectsForClasses:@[ NSAttributedString.class ] options:nil];
    if (text != nil) say([NSString stringWithFormat:@"text %@", text]);
    if (html != nil) say([NSString stringWithFormat:@"html %@", html]);
    if (html != nil && shown.count > 0u) say([NSString stringWithFormat:@"shown %@", shown.firstObject.string]);
    if (own != nil) say(@"marked");
    for (NSURL *u in files) {
        say([NSString stringWithFormat:@"file %@ %s", u.path, [NSFileManager.defaultManager fileExistsAtPath:u.path] ? "there" : "missing"]);
    }
}

@interface Take : NSView {
@public
    NSDragOperation op;
}
@end
@implementation Take
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    say([NSString stringWithFormat:@"enter%s%s%s", (info.draggingSourceOperationMask & NSDragOperationCopy) != 0u ? " copy" : "",
         (info.draggingSourceOperationMask & NSDragOperationMove) != 0u ? " move" : "", (info.draggingSourceOperationMask & NSDragOperationLink) != 0u ? " link" : ""]);
    return op;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { (void)info; return op; }
- (void)draggingExited:(id<NSDraggingInfo>)info { (void)info; say(@"exit"); }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
    say(@"drop");
    say_content(info.draggingPasteboard);
    say(@"dropped");
    return YES;
}
@end

@interface Keys : NSView
@end
@implementation Keys
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDown:(NSEvent *)e { (void)e; say(@"down"); }
- (void)keyDown:(NSEvent *)e { say([NSString stringWithFormat:@"key %@", e.characters]); }
@end

static void keys(bool full)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(560, 320, 200, 200) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered defer:NO];
    w.backgroundColor = NSColor.yellowColor;
    w.contentView = [[[Keys alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    w.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidBecomeKeyNotification object:w queue:nil usingBlock:^(NSNotification *n) { (void)n; say(@"has the keyboard"); }];
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidResignKeyNotification object:w queue:nil usingBlock:^(NSNotification *n) { (void)n; say(@"has lost it"); }];
    [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidEnterFullScreenNotification object:w queue:nil usingBlock:^(NSNotification *n) { (void)n; say(@"full"); }];
    [w makeFirstResponder:w.contentView];
    [NSApp activateIgnoringOtherApps:YES];
    [w makeKeyAndOrderFront:nil];
    if (full) [w performSelector:@selector(toggleFullScreen:) withObject:nil afterDelay:0.5];
}

static void window(NSView *v, NSColor *color, double x)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(x, 320, 200, 200) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    w.backgroundColor = color;
    w.contentView = v;
    [w orderFrontRegardless];
}

static NSPasteboardItem *item_with(NSString *s, NSPasteboardType type)
{
    NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
    (void)[item setString:s forType:type];
    return item;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        const char *mode = argc > 1 ? argv[1] : "", *what = argc > 2 ? argv[2] : "";
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        int i;
        (void)[NSApplication sharedApplication];
        if (strcmp(mode, "read") == 0) {
            NSData *d = [pb dataForType:[NSString stringWithUTF8String:what]];
            if (strcmp(what, "all") == 0) say_content(pb);
            else if (d == nil) say(@"nothing");
            else say([[[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] autorelease]);
            return 0;
        }
        if (strcmp(mode, "write") == 0) {
            [pb clearContents];
            (void)[pb setString:[NSString stringWithUTF8String:what] forType:NSPasteboardTypeString];
            return 0;
        }
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        if (strcmp(mode, "keys") == 0) {
            keys(strcmp(what, "full") == 0);
        } else if (strcmp(mode, "take") == 0) {
            Take *t = [[[Take alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
            t->op = strcmp(what, "copy") == 0 ? NSDragOperationCopy : strcmp(what, "move") == 0 ? NSDragOperationMove : NSDragOperationNone;
            [t registerForDraggedTypes:@[ @"public.data", NSPasteboardTypeString, NSPasteboardTypeFileURL, NSPasteboardTypeHTML, @"org.lunivect.drag" ]];
            window(t, NSColor.greenColor, 560);
        } else {
            Give *g = [[[Give alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
            NSMutableArray<NSString *> *files = [NSMutableArray array];
            for (i = 3; i < argc; ++i) [files addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[i]]].absoluteString];
            if (strcmp(what, "web") == 0) [files addObject:@"file://computer/share/a"];
            g->items = [^{
                NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray array];
                for (NSString *url in files) [items addObject:item_with(url, NSPasteboardTypeFileURL)];
                if (strcmp(what, "text") == 0) [items addObject:item_with(@"Gr\u00fc\u00dfe \u4e2d\u6587", NSPasteboardTypeString)];
                if (strcmp(what, "html") == 0) {
                    [items addObject:item_with(@"<meta charset='utf-8'><b>\u4e2d</b>", NSPasteboardTypeHTML)];
                    (void)[items.lastObject setString:@"\u4e2d" forType:NSPasteboardTypeString];
                }
                return (NSArray<NSPasteboardItem *> *)items;
            } copy];
            window(g, NSColor.redColor, 560);
        }
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            while (getchar() != EOF) {}
            exit(0);
        });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ say(@"ready"); });
        [NSApp run];
    }
    return 0;
}
