// LBSHIP-02. The no-VM app owns the UIKit scene. NativeAOT has a separate entry point.
#import <AVFAudio/AVAudioSession.h>
#import <QuartzCore/CADisplayLink.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#import <UIKit/UIKit.h>

#include "host.hpp"
#include <nova/runtime.hpp>
#include <string.h>

#if NOVA_LIBRARY_MANAGED
#error NativeAOT must not link the native UIApplicationMain
#endif

namespace {

constexpr int kOk = static_cast<int>(nova::Status::Ok);
constexpr int kPending = static_cast<int>(nova::Status::Pending);
constexpr int kCancelled = static_cast<int>(nova::Status::Cancelled);

// A captured touch can end outside the view. Floor signed coordinates to
// the containing pixel and reject invalid values before narrowing.
constexpr bool Pixel(CGFloat point, CGFloat extent, int pixels, int& result) noexcept {
    if (!(extent > 0) || pixels <= 0) {
        return false;
    }
    const double scaled = point * pixels / extent;
    if (!(scaled >= INT32_MIN && scaled < 2147483648.0)) {
        return false;
    }
    const int truncated = static_cast<int>(scaled);
    result = scaled < truncated ? truncated - 1 : truncated;
    return true;
}

} // namespace

@interface NovaSurface : UIView
- (void)setVisible:(BOOL)visible focused:(BOOL)focused;
- (void)sync:(BOOL)cancel;
#if NOVA_LIBRARY_DEVELOPMENT
- (void)endSession:(UILongPressGestureRecognizer*)gesture;
#endif
- (void)shutdown;
@end

@implementation NovaSurface {
    CADisplayLink* _display;
    CAMetalLayer* _metal;
    UITouch* _touch;
    int _width;
    int _height;
    BOOL _visible;
    BOOL _focused;
    BOOL _interrupted;
    BOOL _audioActive;
    BOOL _statePending;
    BOOL _started;
    BOOL _closed;
}

- (void)setAudioActive:(BOOL)active {
    if (_audioActive == active) {
        return;
    }
    AVAudioSession* session = AVAudioSession.sharedInstance;
    NSError* error = nil;
    if (active && ![session setCategory:AVAudioSessionCategoryAmbient error:&error]) {
        NSLog(@"NovaIos: ambient audio category failed: %@", error);
        return;
    }
    if (![session setActive:active error:&error]) {
        NSLog(@"NovaIos: audio session transition failed: %@", error);
        return;
    }
    _audioActive = active;
}

- (void)setVisible:(BOOL)visible focused:(BOOL)focused {
    if (_closed) {
        return;
    }
    _visible = visible;
    _focused = focused;
    if (!visible || focused) {
        // A suspended process may never receive the audio interruption's end notification.
        _interrupted = NO;
    }
    if (focused) {
        [self setAudioActive:YES];
    }
    [self sync:!visible || !focused];
    if (!visible) {
        [self setAudioActive:NO];
        // The host keeps its own reference until Recover drains the old GPU queue.
        [_metal removeFromSuperlayer];
        _metal = nil;
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    [self sync:NO];
}

- (void)sync:(BOOL)cancel {
    if (_closed) {
        return;
    }
    const CGFloat scale = self.traitCollection.displayScale;
    const CGSize size = self.bounds.size;
    const int width = static_cast<int>(size.width * scale + 0.5);
    const int height = static_cast<int>(size.height * scale + 0.5);
    const bool sized = self.window && nova::ios_lib::IsValidExtent(width, height);
    const bool focused = _focused && self.window.isKeyWindow && !_interrupted;
    const bool active = focused && _visible && sized;
    const bool resized = _width != width || _height != height;
    if (resized && _touch) {
        cancel = YES;
    }
    if (cancel || !active || resized) {
        _touch = nil;
    }
    if (!active) {
        _display.paused = YES;
        // A background layout (including during a pending replacement) must
        // not submit a resize or try to recover the detached layer.
        const int flags = (_visible ? NOVA_IOS_FLAG_VISIBLE : 0) | (cancel ? NOVA_IOS_FLAG_CANCEL : 0) |
                          (_interrupted ? NOVA_IOS_FLAG_INTERRUPTED : 0);
        if (_started && NovaIosState(flags, nullptr, 0, 0) != kOk) {
            [self shutdown];
        }
        return;
    }

    const bool replacing = _started && !_metal;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (!_metal) {
        _metal = [CAMetalLayer layer];
        [self.layer addSublayer:_metal];
    }
    _metal.frame = self.bounds;
    _metal.contentsScale = scale;
    [CATransaction commit];
    void* layer = (__bridge void*)_metal;
    if (!_started) {
        const char* root = NSBundle.mainBundle.resourcePath.fileSystemRepresentation;
        if (!root || strcmp(NovaIosBackendName(), "metal") != 0 ||
            NovaIosStart(nullptr, layer, root, width, height) != kOk) {
            [self shutdown];
            return;
        }
        _started = YES;
        _display = [CADisplayLink displayLinkWithTarget:self selector:@selector(frameReady:)];
        [_display addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    } else if (replacing) {
        // Announce the real replacement once. Retry only the active sync
        // below if the host still needs time to retire the previous layer.
        const int lost = NOVA_IOS_FLAG_VISIBLE | NOVA_IOS_FLAG_SIZED | NOVA_IOS_FLAG_LOST | NOVA_IOS_FLAG_CANCEL;
        if (NovaIosState(lost, layer, width, height) != kOk) {
            [self shutdown];
            return;
        }
    }
    _width = width;
    _height = height;
    const int flags = NOVA_IOS_FLAG_ACTIVE | (cancel ? NOVA_IOS_FLAG_CANCEL : 0);
    _display.paused = NO;
    const int status = NovaIosState(flags, layer, width, height);
    _statePending = status == kPending;
    if (status != kOk && !_statePending) {
        [self shutdown];
    }
}

- (void)frameReady:(CADisplayLink*)link {
    if (!_started || link != _display || link.paused) {
        return;
    }
    if (_statePending) {
        [self sync:NO];
        return;
    }
    const int result = NovaIosTick();
    if (result == kPending) {
        // Warm-up can take several ticks. Preserve the first queued touch.
        [self sync:NO];
    } else if (result == kCancelled) {
        // The host consumed the interrupted frame. Never replay it.
        [self sync:YES];
    } else if (result != kOk) {
        [self shutdown];
    }
}

- (void)audioChanged:(NSNotification*)notification {
    if (!NSThread.isMainThread) {
        [self performSelectorOnMainThread:@selector(audioChanged:) withObject:notification waitUntilDone:NO];
        return;
    }
    NSNumber* type = notification.userInfo[AVAudioSessionInterruptionTypeKey];
    NSNumber* reason = notification.userInfo[AVAudioSessionInterruptionReasonKey];
    // Older iOS releases can deliver the suspension notice on the next foreground.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    const bool delayed = reason && reason.unsignedIntegerValue == AVAudioSessionInterruptionReasonAppWasSuspended;
#pragma clang diagnostic pop
    if (!type || _closed || !_visible || delayed) {
        return;
    }
    _interrupted = type.unsignedIntegerValue == AVAudioSessionInterruptionTypeBegan;
    if (_interrupted) {
        _audioActive = NO;
    } else if (_focused) {
        [self setAudioActive:YES];
    }
    [self sync:_interrupted];
}

- (void)keyChanged:(NSNotification*)notification {
    [self sync:[notification.name isEqualToString:UIWindowDidResignKeyNotification]];
}

- (BOOL)sendTouch:(UITouch*)touch kind:(int)kind {
    const CGPoint point = [touch locationInView:self];
    const CGSize size = self.bounds.size;
    int x = 0;
    int y = 0;
    if (!Pixel(point.x, size.width, _width, x) || !Pixel(point.y, size.height, _height, y)) {
        return NO;
    }
    return NovaIosInput(kind, 1, x, y) == kOk;
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    UITouch* touch = touches.anyObject;
    if (_started && !_statePending && !_display.paused && !_touch && touch &&
        [self sendTouch:touch kind:NOVA_IOS_INPUT_CAPTURE]) {
        _touch = touch;
    }
}

- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    if (_touch && [touches containsObject:_touch]) {
        UITouch* touch = _touch;
        _touch = nil;
        if (![self sendTouch:touch kind:NOVA_IOS_INPUT_UNCAPTURE]) {
            [self sync:YES];
        }
    }
}

- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    if (_touch && [touches containsObject:_touch]) {
        [self sync:YES];
    }
}

- (void)terminate:(NSNotification*)notification {
    (void)notification;
    [self shutdown];
}

#if NOVA_LIBRARY_DEVELOPMENT
- (void)endSession:(UILongPressGestureRecognizer*)gesture {
    if (gesture.state == UIGestureRecognizerStateBegan) {
        [self shutdown];
    }
}
#endif

- (void)shutdown {
    if (_closed) {
        return;
    }
    _closed = YES;
    _touch = nil;
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [self setAudioActive:NO];
    [_display invalidate];
    _display = nil;
    // A failed Start can also leave a pending cleanup owned by the host.
    while (NovaIosStop() == kPending) {
    }
    [_metal removeFromSuperlayer];
    _metal = nil;
    _started = NO;
}

@end

@interface NovaSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) NovaSurface* surface;
@end

@implementation NovaSceneDelegate

- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    (void)session;
    (void)options;
    if (![scene isKindOfClass:[UIWindowScene class]]) {
        return;
    }
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    UIViewController* controller = [[UIViewController alloc] init];
    self.window.rootViewController = controller;
    UIView* container = controller.view;
    container.backgroundColor = UIColor.blackColor;
    NovaSurface* surface = [[NovaSurface alloc] initWithFrame:CGRectZero];
    self.surface = surface;
    surface.multipleTouchEnabled = YES;
#if NOVA_LIBRARY_DEVELOPMENT
    UILongPressGestureRecognizer* finish = [[UILongPressGestureRecognizer alloc]
        initWithTarget:surface action:@selector(endSession:)];
    finish.numberOfTouchesRequired = 3;
    finish.minimumPressDuration = 1.5;
    [surface addGestureRecognizer:finish];
#endif
    surface.translatesAutoresizingMaskIntoConstraints = NO;
    [container addSubview:surface];
    UILayoutGuide* safe = container.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [surface.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [surface.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [surface.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [surface.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
    ]];
    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    [center addObserver:surface selector:@selector(keyChanged:)
                   name:UIWindowDidResignKeyNotification object:self.window];
    [center addObserver:surface selector:@selector(keyChanged:)
                   name:UIWindowDidBecomeKeyNotification object:self.window];
    [center addObserver:surface selector:@selector(audioChanged:)
                   name:AVAudioSessionInterruptionNotification object:nil];
    [center addObserver:surface selector:@selector(terminate:) name:UIApplicationWillTerminateNotification object:nil];
    [self.window makeKeyAndVisible];
    if (scene.activationState == UISceneActivationStateForegroundActive) {
        [surface setVisible:YES focused:YES];
    }
}

- (void)sceneWillEnterForeground:(UIScene*)scene {
    (void)scene;
    [self.surface setVisible:YES focused:NO];
}

- (void)sceneDidBecomeActive:(UIScene*)scene {
    (void)scene;
    [self.surface setVisible:YES focused:YES];
}

- (void)sceneWillResignActive:(UIScene*)scene {
    (void)scene;
    [self.surface setVisible:YES focused:NO];
}

- (void)sceneDidEnterBackground:(UIScene*)scene {
    (void)scene;
    [self.surface setVisible:NO focused:NO];
}

- (void)sceneDidDisconnect:(UIScene*)scene {
    (void)scene;
    [self.surface shutdown];
    self.surface = nil;
    self.window = nil;
}

@end

@interface NovaApplicationDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation NovaApplicationDelegate
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([NovaApplicationDelegate class]));
    }
}
