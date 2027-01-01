/*
 * A program with nothing of Lunivect in it: a window, a label, and a layer that is drawn into with Metal, all as Apple's examples have them.
 * It is to be compared with: what goes wrong here, too, is not ours (KI-2281). It is in the same application because an iPad runs only what
 * it has been given a certificate for; it runs instead of the pages if Info.plist has the key LNVBench with "--plain" (tools/ios/
 * bench_app.py), or with that argument.
 * After five seconds the label says how many pictures the display has used; the same line is in lunivect-test.txt.
 * With "--plain-gone" its scene has a class that the application does not have when it runs without this: it is the application from before
 * an update that has no such class any more (KI-2292, tools/ios/update_test.py).
 * SPDX-License-Identifier: MIT
 */
#include "device.h"

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DT_PLAIN_SECONDS 5.0

@interface DtPlainView : UIView
@end
@implementation DtPlainView
+ (Class)layerClass { return [CAMetalLayer class]; }
@end

@interface DtPlainScene : UIResponder <UIWindowSceneDelegate> {
    UILabel *_label;
    CAMetalLayer *_layer;
    id<MTLCommandQueue> _queue;
    CADisplayLink *_link;
    CFTimeInterval _began, _longest;
    unsigned _given, _none, _seen, _dropped;
}
@property(nonatomic, retain) UIWindow *window;
@end

@implementation DtPlainScene
- (void)dealloc
{
    [_window release];
    [_label release];
    [_layer release];
    [_queue release];
    [super dealloc];
}
- (void)tell
{
    NSString *line = [NSString stringWithFormat:@"纯系统：%.0f 秒里要了 %u 张画布，给了 %u 张，屏幕用上 %u 张，没用上 %u 张；等一张最长 %.0f 毫秒", DT_PLAIN_SECONDS, _given + _none,
                                                _given, _seen, _dropped, _longest * 1e3];
    NSString *folder = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES) firstObject];
    const int fd = open([folder stringByAppendingPathComponent:@"lunivect-test.txt"].fileSystemRepresentation, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    _label.text = [@"这一页只有系统自己的东西，没有 Lunivect。\n看得见这行字，窗口就接上了屏幕。\n\n" stringByAppendingString:line];
    if (fd >= 0) {
        (void)dprintf(fd, "%s\n", line.UTF8String);
        (void)close(fd);
    }
    printf("DEVICE-TEST %s\nDEVICE-TEST done %u problems\n", line.UTF8String, _seen != 0u ? 0u : 1u);
    (void)fflush(stdout);
}
- (void)turn:(CADisplayLink *)link
{
    const CFTimeInterval before = CACurrentMediaTime();
    id<CAMetalDrawable> drawable = [_layer nextDrawable];
    const CFTimeInterval took = CACurrentMediaTime() - before;
    if (took > _longest) _longest = took;
    if (drawable != nil) {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        id<MTLCommandBuffer> buffer = [_queue commandBuffer];
        _given += 1u;
        pass.colorAttachments[0].texture = drawable.texture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.5, _given % 60u / 60.0, 1.0);
        [[buffer renderCommandEncoderWithDescriptor:pass] endEncoding];
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
        _seen += 1u;                                                       /* it does not say */
#else
        [drawable addPresentedHandler:^(id<MTLDrawable> d) {
            const bool seen = d.presentedTime != 0.0;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (seen) self->_seen += 1u;
                else self->_dropped += 1u;
            });
        }];
#endif
        [buffer presentDrawable:drawable];
        [buffer commit];
    } else {
        _none += 1u;
    }
    if (link.timestamp - _began < DT_PLAIN_SECONDS) return;
    [_link invalidate];
    _link = nil;
    [self tell];
}
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
    UIViewController *controller = [[[UIViewController alloc] init] autorelease];
    DtPlainView *square = [[[DtPlainView alloc] initWithFrame:CGRectMake(40.0, 320.0, 160.0, 160.0)] autorelease];
    LNV_UNUSED(session);
    LNV_UNUSED(options);
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    self.window = [[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene] autorelease];
    controller.view.backgroundColor = UIColor.whiteColor;
    _label = [[UILabel alloc] initWithFrame:CGRectMake(40.0, 100.0, 300.0, 200.0)];
    _label.numberOfLines = 0;
    _label.textColor = UIColor.blackColor;
    _label.text = @"这一页只有系统自己的东西，没有 Lunivect。\n看得见这行字，窗口就接上了屏幕。";
    [controller.view addSubview:_label];
    [controller.view addSubview:square];
    _layer = [(CAMetalLayer *)square.layer retain];
    _layer.device = [MTLCreateSystemDefaultDevice() autorelease];
    _layer.drawableSize = CGSizeMake(320.0, 320.0);
    _queue = [_layer.device newCommandQueue];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene *)scene
{
    LNV_UNUSED(scene);
    if (_link != nil || _began != 0.0) return;
    _began = CACurrentMediaTime();
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(turn:)];
    [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
}
@end

static Class g_scene_class;

@interface DtPlainApp : UIResponder <UIApplicationDelegate>
@end
@implementation DtPlainApp
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)session
                              options:(UISceneConnectionOptions *)options
{
    UISceneConfiguration *c = [UISceneConfiguration configurationWithName:nil sessionRole:session.role];
    LNV_UNUSED(app);
    LNV_UNUSED(options);
    c.delegateClass = g_scene_class;
    return c;
}
@end

bool dt_plain_main(int argc, char **argv)
{
    bool asked = false, gone = false;
    int i;
    @autoreleasepool {
        NSString *key = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"LNVBench"];
        if ([key isKindOfClass:[NSString class]]) {
            gone = [key isEqualToString:@"--plain-gone"];
            asked = gone || [key isEqualToString:@"--plain"];
        }
    }
    for (i = 1; i < argc; ++i) asked = asked || strcmp(argv[i], "--plain") == 0;
    if (!asked) return false;
    g_scene_class = [DtPlainScene class];
    if (gone) {
        g_scene_class = objc_allocateClassPair([DtPlainScene class], "DtGoneScene", 0);
        objc_registerClassPair(g_scene_class);
    }
    @autoreleasepool {
        (void)UIApplicationMain(argc, argv, nil, NSStringFromClass([DtPlainApp class]));
    }
    return true;
}
