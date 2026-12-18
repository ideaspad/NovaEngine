#include "ios_host.hpp"

#include <math.h>
#include <utility>

#include "core_text.hpp"
#include "device/device_factory.hpp"
#include "metal_device.hpp"
#include "runtime_app.hpp"
#ifdef NOVA_NATIVE_PACKAGE
#include "native_package.hpp"
#endif

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

namespace nova::ios_host {
namespace {

LifecycleHook lifecycle = nullptr;

void Notify(Lifecycle event) {
    if (lifecycle) {
        lifecycle(static_cast<uint32_t>(event));
    }
}

uint64_t Now() {
    return static_cast<uint64_t>(CACurrentMediaTime() * 1000000.0) + 1u;
}

UIInterfaceOrientation Orientation(UIWindowScene* scene) {
    if (@available(iOS 16.0, *)) {
        return scene.effectiveGeometry.interfaceOrientation;
    }
    return scene.interfaceOrientation;
}

// A custom CAMetalLayer view may start at 1x. Use the screen attached to
// this scene, including after display changes, never the process main screen.
CGFloat DrawableScale(UIView* view) {
    const CGFloat scale = view.window.windowScene.screen.nativeScale;
    return scale > 0 ? scale : view.traitCollection.displayScale;
}

struct Metrics {
    uint32_t width = 0;
    uint32_t height = 0;
    CGFloat scale = 0;
    UIInterfaceOrientation orientation = UIInterfaceOrientationUnknown;
    UIEdgeInsets insets{};

    bool Same(const Metrics& next) const {
        return width == next.width && height == next.height && scale == next.scale &&
               orientation == next.orientation && UIEdgeInsetsEqualToEdgeInsets(insets, next.insets);
    }
};

class Surface final : public rhi::ISurface {
public:
    Metrics metrics{};
    bool active = false;

    rhi::Extent2D Extent() const noexcept override { return {metrics.width, metrics.height}; }
    rhi::SurfaceState State() const noexcept override {
        return active ? rhi::SurfaceState::Active : rhi::SurfaceState::Minimized;
    }
    // The Metal backend maps this logical render target to the layer's physical BGRA8 attachment.
    rhi::Format PreferredFormat() const noexcept override { return rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {
        active = metrics.width != 0 && metrics.height != 0;
    }
};

// One owner on the main thread. The layer outlives the device, which in turn outlives Runtime2D.
class Session final {
public:
    runtime2d::Runtime2DApp app;
    Surface surface;

    ~Session() { Stop(); }

    void Stop() {
        app.Shutdown();
#ifdef NOVA_NATIVE_PACKAGE
        if (m_prepared) {
            native::Shutdown();
            m_prepared = false;
        }
#endif
        CloseDevice();
    }

    void Suspend(bool value) {
        m_suspended = value;
        m_visibleFrame = false;
        m_lastTime = 0;
        surface.active = !value && surface.metrics.width && surface.metrics.height;
        if (app.IsInitialized()) {
            if (app.SetSuspendReason(runtime2d::HostSuspendReason::HostSuspend, value, Now()).IsErr()) {
                m_failed = true;
            }
            if (value) {
                m_resetSurface = true;
                m_redraw = true;
            }
        }
    }

    bool CanInput() const {
        return m_visibleFrame && !m_resetSurface && !m_failed && !m_suspended && surface.active &&
               !m_recovering && app.IsInitialized() &&
               !app.IsDeviceLost() && app.CanAcceptUiInput();
    }

    void Layout(UIView* view) {
        const Metrics& metrics = surface.metrics;
        const CGFloat scale = DrawableScale(view);
        if (scale != metrics.scale || static_cast<uint32_t>(lround(view.bounds.size.width * scale)) != metrics.width ||
            static_cast<uint32_t>(lround(view.bounds.size.height * scale)) != metrics.height ||
            Orientation(view.window.windowScene) != metrics.orientation ||
            !UIEdgeInsetsEqualToEdgeInsets(view.safeAreaInsets, metrics.insets)) {
            m_resetSurface = true;
            m_visibleFrame = false;
        }
    }

    void Collect() {
        if (m_device) {
            m_device->Poll();
            m_device->CollectGarbage();
        }
    }

    bool Frame(UIView* view, double time) {
        if (m_failed || m_suspended) {
            return !m_failed;
        }
        Collect();
        if (m_device && m_device->IsLost()) {
            Lose();
        }
        CAMetalLayer* layer = (CAMetalLayer*)view.layer;
        const CGFloat scale = DrawableScale(view);
        const CGSize points = view.bounds.size;
        if (!view.window || points.width <= 0 || points.height <= 0 || scale <= 0) {
            surface.active = false;
            m_lastTime = 0;
            m_resetSurface = true;
            return true;
        }
        surface.active = true;
        if (view.contentScaleFactor != scale) {
            view.contentScaleFactor = scale;
        }
        if (layer.contentsScale != scale) {
            layer.contentsScale = scale;
        }
        const Metrics next{static_cast<uint32_t>(lround(points.width * scale)),
                           static_cast<uint32_t>(lround(points.height * scale)), scale,
                           Orientation(view.window.windowScene), view.safeAreaInsets};
        if (!next.width || !next.height) {
            surface.active = false;
            return true;
        }
        if (m_layer && m_layer != layer) {
            Lose();
        }
        const bool changed = !surface.metrics.Same(next);
        if (changed || !m_device || m_resetSurface) {
            m_waitingForDisplay = false;
            m_visibleFrame = false;
            const bool rotated = surface.metrics.orientation != next.orientation;
            surface.metrics = next;
            m_layer = layer;
            layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            layer.framebufferOnly = YES;
            layer.drawableSize = CGSizeMake(next.width, next.height);
            if (!m_device) {
                // Count the whole transaction. A replacement can open and still fail its first draw.
                if (m_recovering && ++m_attempts > 3) {
                    return false;
                }
                if (!Open()) {
                    CloseDevice();
                    return m_recovering && m_attempts < 3;
                }
            } else {
                m_image = {};
                const auto result = m_device->ReconfigureSwapchain(m_chain, next.width, next.height);
                if (result.IsErr()) {
                    return Handle(result.GetError());
                }
            }
            // Runtime2D currently uses one width for both its viewport and input. Express all
            // coordinates in drawable pixels and apply the UIKit point scale exactly once.
            const camera::SafeAreaInsets safe{static_cast<float>(next.insets.top * scale),
                                               static_cast<float>(next.insets.bottom * scale),
                                               static_cast<float>(next.insets.left * scale),
                                               static_cast<float>(next.insets.right * scale)};
            if (app.UpdateSurface(next.width, next.height, 1.0f, safe).IsErr()) {
                return false;
            }
            if (rotated) {
                Notify(Lifecycle::Orientation);
            }
            m_resetSurface = false;
            m_lastTime = 0;
        }
        // Present only enqueues GPU work. Freeze this first tick until both the
        // ordered Metal completion and this configuration's drawable arrive.
        if (m_waitingForDisplay) {
            if (m_diagnostics.firstSkipped) {
                m_resetSurface = true;
                return true;
            }
            if (!m_diagnostics.firstDisplayedAt) {
                if (CACurrentMediaTime() - m_diagnostics.firstSubmittedAt > 3.0) {
                    NSLog(@"Nova iOS first display timed out");
                    Lose();
                }
                return true;
            }
            NSLog(@"Nova iOS frame visible %ux%u tick=%llu attempt=%u submit=%.6f gpu=%.6f display=%.6f",
                  next.width, next.height, app.LastFrameResult().simTick, m_attempts,
                  m_diagnostics.firstSubmittedAt, m_diagnostics.firstGpuEnd, m_diagnostics.firstDisplayedAt);
            m_attempts = 0;
            m_visibleFrame = true;
            m_recovering = false;
            m_waitingForDisplay = false;
            m_redraw = false;
            m_lastTime = time;
            return true;
        }
        const double dt = m_lastTime && time > m_lastTime ? time - m_lastTime : 0.0;
        m_lastTime = time;
        if (!m_image.valid) {
            const auto acquired = m_device->AcquireNextImage(m_chain);
            if (acquired.IsErr()) {
                const Error error = acquired.GetError();
                return error.code == ErrorCode::OutOfCapacity || Handle(error);
            }
            m_image = acquired.Value();
            if (!m_image.valid || !m_image.view.IsValid()) {
                return false;
            }
        }
        app.SetOverrideColorView(m_image.view);
        using Code = runtime2d::RuntimeFrameResultCode;
        const Code code = m_redraw ? app.RenderFrameWithResult(m_image.view) : app.AdvanceFrameWithResult(dt);
        app.SetOverrideColorView({});
        if (code == Code::FrameSlotBusy) {
            m_redraw = true;
            return true;
        }
        if (code == Code::Failed) {
            return Handle(app.LastFrameResult().firstError);
        }
        if (code != Code::Presented) {
            m_resetSurface = true;
            return true;
        }
        const auto presented = m_device->Present(m_chain, m_image, app.LastSubmissionToken());
        m_image = {};
        if (presented.IsErr()) {
            m_redraw = true;
            return Handle(presented.GetError());
        }
        if (m_recovering && app.LastFrameResult().simTick != m_lostTick) {
            return false;
        }
        m_waitingForDisplay = !m_visibleFrame;
        m_redraw = m_waitingForDisplay;
        return true;
    }

private:
    HeapAllocator m_heap;
    CoreText m_glyph;
    CAMetalLayer* __strong m_layer = nil;
    rhi::MetalDiagnostics m_diagnostics{};
    Unique<rhi::MetalDevice> m_device;
    rhi::SwapchainHandle m_chain{};
    rhi::SwapchainImage m_image{};
    double m_lastTime = 0;
    uint64_t m_lostTick = 0;
    uint32_t m_attempts = 0;
    bool m_resetSurface = false;
    bool m_redraw = false;
    bool m_recovering = false;
    bool m_suspended = false;
    bool m_visibleFrame = false;
    bool m_waitingForDisplay = false;
    bool m_failed = false;
#ifdef NOVA_NATIVE_PACKAGE
    bool m_prepared = false;
#endif

    bool Handle(Error error) {
        if (error.code == ErrorCode::SurfaceLost) {
            m_resetSurface = true;
            return true;
        }
        if (error.code == ErrorCode::DeviceLost || m_device->IsLost() || app.IsDeviceLost()) {
            Lose();
            return true;
        }
        NSLog(@"Nova iOS frame error %u position %u", static_cast<unsigned>(error.code), error.position);
        return false;
    }

    void Lose() {
        m_waitingForDisplay = false;
        m_visibleFrame = false;
        m_lostTick = app.LastFrameResult().simTick;
        m_recovering = true;
        m_redraw = true;
        app.OnDeviceLost();
        CloseDevice();
    }

    void CloseDevice() {
        if (m_device) {
            if (m_chain.IsValid()) {
                (void)m_device->DestroySwapchain(m_chain);
            }
            m_device.Reset();
        }
        m_chain = {};
        m_image = {};
        m_layer = nil;
    }

    bool Open() {
#ifdef NOVA_NATIVE_PACKAGE
        NSBundle* bundle = NSBundle.mainBundle;
        NSString* build = [bundle objectForInfoDictionaryKey:@"NovaBuildId"];
        if (![build isKindOfClass:[NSString class]] || native::BuildId() != StringView(build.UTF8String) ||
            ![[bundle objectForInfoDictionaryKey:@"NovaGpuBackend"] isEqual:@"Metal"]) {
            return false;
        }
        const auto profile = rhi::ResolveGraphicsProfile(native::Target(), native::Backend());
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Metal;
        desc.requestedLimits.maxVertexBuffers = 2;
        desc.requestedLimits.maxTextureDimension3D = 1;
        desc.requestedLimits.maxTextureArrayLayers = 1;
        desc.enableValidation = false;
        const AllocatorContext allocator = m_heap.Context();
        auto created = rhi::CreateGraphicsDevice<rhi::GraphicsProfile::IosMetal>(
            profile, desc, [this, allocator](const rhi::DeviceDesc&) -> Result<Unique<rhi::MetalDevice>> {
                auto device = MakeUnique<rhi::MetalDevice>(allocator, allocator);
                if (!device) {
                    return Error{ErrorCode::OutOfMemory, "iOS", "Metal device allocation failed", 0};
                }
                m_diagnostics = {};
                const auto opened = device->Open((__bridge void*)m_layer, surface, m_diagnostics);
                if (opened.IsErr()) {
                    return opened.GetError();
                }
                return device;
            });
        if (created.IsErr()) {
            NSLog(@"Nova Metal initialization error %u", static_cast<unsigned>(created.GetError().code));
            return false;
        }
        m_device = std::move(created.Value());
        rhi::SwapchainDesc chain{};
        chain.surface = &surface;
        chain.width = surface.metrics.width;
        chain.height = surface.metrics.height;
        chain.format = surface.PreferredFormat();
        const auto swapchain = m_device->CreateSwapchain(chain);
        if (swapchain.IsErr()) {
            return false;
        }
        m_chain = swapchain.Value();
        if (m_recovering) {
            return app.RebindDevice(m_device.Get()).IsOk();
        }
        auto config = MakeUnique<runtime2d::ProjectConfig>(allocator);
        if (!config) {
            return false;
        }
        config->allocator = allocator;
        config->device = m_device.Get();
        config->glyphRasterizer = &m_glyph;
        config->width = chain.width;
        config->height = chain.height;
        config->dpr = 1;
        config->colorFormat = chain.format;
        config->createOffscreenTarget = false;
        config->sessionId = Now();
        m_prepared = true;
        if (native::Prepare(*config) && app.Initialize(*config).IsOk() && native::Ready(app)) {
            Notify(Lifecycle::Boot);
            return true;
        }
        Stop();
#else
        NSLog(@"Nova iOS shell requires a static native package");
#endif
        return false;
    }
};

} // namespace
} // namespace nova::ios_host

@interface NovaMetalView : UIView
@end

@implementation NovaMetalView
+ (Class)layerClass {
    return [CAMetalLayer class];
}
@end

@interface NovaTextInput : UITextField
@property(nonatomic, assign) nova::ios_host::Session* session;
- (void)cancelComposition;
@end

@implementation NovaTextInput {
    BOOL _composing;
    BOOL _resetting;
}

// RmlUi draws the actual control. UIKit only supplies the keyboard and
// candidate UI, anchored at this field's origin, and must not capture taps.
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent*)event {
    (void)point;
    (void)event;
    return NO;
}

- (CGRect)caretRectForPosition:(UITextPosition*)position {
    (void)position;
    return self.bounds;
}

- (CGRect)firstRectForRange:(UITextRange*)range {
    (void)range;
    return self.bounds;
}

- (void)deleteBackward {
    if (self.hasText || self.markedTextRange) {
        [super deleteBackward];
    } else if (_session && _session->CanInput()) {
        constexpr uint32_t key = static_cast<uint32_t>(nova::input::PhysicalKey::Backspace);
        if (_session->app.FeedKey(key, true).IsOk()) {
            (void)_session->app.FeedKey(key, false);
        }
    }
}

- (void)changed {
    if (_resetting) {
        return;
    }
    if (!_session || !_session->CanInput() || !_session->app.WantsTextInput()) {
        [self cancelComposition];
        return;
    }
    NSString* text = self.text ?: @"";
    const nova::StringView utf8(text.UTF8String, [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
    if (self.markedTextRange) {
        const auto sent = _session->app.ImeSetComposition(utf8);
        if (sent.IsErr()) {
            NSLog(@"Nova iOS preedit rejected %u", static_cast<unsigned>(sent.GetError().code));
            [self cancelComposition];
            return;
        }
        _composing = YES;
        return;
    }
    if (text.length) {
        const auto sent = _composing ? _session->app.ImeCommitComposition(utf8) : _session->app.FeedTextInput(utf8);
        if (sent.IsErr()) {
            NSLog(@"Nova iOS text input rejected %u", static_cast<unsigned>(sent.GetError().code));
            [self cancelComposition];
            return;
        }
    } else if (_composing) {
        (void)_session->app.ImeCancelComposition();
    }
    _composing = NO;
    self.text = @"";
}

- (void)cancelComposition {
    _resetting = YES;
    if (_composing && _session && _session->app.IsInitialized()) {
        (void)_session->app.ImeCancelComposition();
    }
    _composing = NO;
    self.text = @"";
    _resetting = NO;
}
@end

@interface NovaViewController : UIViewController
- (void)suspend:(BOOL)pause;
- (void)stop;
@end

@implementation NovaViewController {
    nova::ios_host::Session _session;
    CADisplayLink* _link;
    NovaTextInput* _editor;
    __weak UITouch* _touches[10];
}

- (void)loadView {
    self.view = [[NovaMetalView alloc] initWithFrame:CGRectZero];
    self.view.multipleTouchEnabled = YES;
    _editor = [[NovaTextInput alloc] initWithFrame:CGRectMake(0, 0, 1, 1)];
    _editor.textColor = UIColor.clearColor;
    _editor.tintColor = UIColor.clearColor;
    _editor.backgroundColor = UIColor.clearColor;
    _editor.session = &_session;
    _editor.autocorrectionType = UITextAutocorrectionTypeNo;
    [_editor addTarget:_editor action:@selector(changed) forControlEvents:UIControlEventEditingChanged];
    [self.view addSubview:_editor];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (!_link) {
        _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame:)];
        [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    }
}

- (void)cancelTouches {
    for (uint32_t i = 0; i < 10; ++i) {
        if (_touches[i] && _session.app.IsInitialized() && !_session.app.IsDeviceLost()) {
            (void)_session.app.FeedTouch(nova::input::EventKind::Cancel, 0, 0, i + 1u, nova::ios_host::Now());
        }
        _touches[i] = nil;
    }
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    _session.Layout(self.view);
    if (!_session.CanInput()) {
        [self cancelTouches];
    }
}

- (void)frame:(CADisplayLink*)link {
    @autoreleasepool {
        if (!_session.Frame(self.view, link.timestamp)) {
            NSLog(@"Nova stopped after an unrecoverable iOS frame or package error");
            [self stop];
            return;
        }
        if (!_session.CanInput()) {
            [self cancelTouches];
        }
        const bool wantsInput = _session.CanInput() && _session.app.WantsTextInput();
        if (wantsInput) {
            float x, y, height;
            if (_session.app.QueryTextCaret(x, y, height) && isfinite(x) && isfinite(y) && isfinite(height)) {
                const CGFloat scale = _session.surface.metrics.scale;
                const CGRect caret = CGRectMake(x / scale, y / scale, 1, height / scale);
                if (!CGRectEqualToRect(_editor.frame, caret)) {
                    _editor.frame = caret;
                }
            }
        }
        if (wantsInput && !_editor.isFirstResponder) {
            [_editor becomeFirstResponder];
        } else if (!wantsInput && _editor.isFirstResponder) {
            [_editor cancelComposition];
            [_editor resignFirstResponder];
        }
    }
}

- (void)stop {
    [_link invalidate];
    _link = nil;
    [_editor cancelComposition];
    _editor.session = nullptr;
    [_editor resignFirstResponder];
    _session.Stop();
}

- (void)suspend:(BOOL)pause {
    _link.paused = pause;
    if (pause) {
        [_editor cancelComposition];
        [_editor resignFirstResponder];
        [self cancelTouches];
    }
    _session.Suspend(pause);
}

- (void)didReceiveMemoryWarning {
    [super didReceiveMemoryWarning];
    _session.Collect();
    nova::ios_host::Notify(nova::ios_host::Lifecycle::LowMemory);
}

- (void)sendTouches:(NSSet<UITouch*>*)touches kind:(nova::input::EventKind)kind {
    using Kind = nova::input::EventKind;
    if (!_session.CanInput()) {
        return;
    }
    for (UITouch* touch in touches) {
        for (uint32_t i = 0; i < 10; ++i) {
            if (kind == Kind::Down ? _touches[i] != nil : _touches[i] != touch) {
                continue;
            }
            const CGPoint point = [touch locationInView:self.view];
            const CGFloat scale = _session.surface.metrics.scale;
            const auto sent = _session.app.FeedTouch(kind, static_cast<float>(point.x * scale),
                static_cast<float>(point.y * scale), i + 1u, static_cast<uint64_t>(touch.timestamp * 1000000.0));
            _touches[i] = sent.IsOk() && (kind == Kind::Down || kind == Kind::TouchMove) ? touch : nil;
            break;
        }
    }
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    [self sendTouches:touches kind:nova::input::EventKind::Down];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    [self sendTouches:touches kind:nova::input::EventKind::TouchMove];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    [self sendTouches:touches kind:nova::input::EventKind::Up];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    [self sendTouches:touches kind:nova::input::EventKind::Cancel];
}
@end

@interface NovaSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) NovaViewController* controller;
@end

@implementation NovaSceneDelegate
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    (void)session;
    (void)options;
    if (![scene isKindOfClass:UIWindowScene.class]) {
        return;
    }
    self.controller = [[NovaViewController alloc] init];
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    self.window.rootViewController = self.controller;
    [self.window makeKeyAndVisible];
    [self.controller suspend:scene.activationState != UISceneActivationStateForegroundActive];
}
- (void)sceneWillResignActive:(UIScene*)scene {
    (void)scene;
    [self.controller suspend:YES];
}
- (void)sceneDidEnterBackground:(UIScene*)scene {
    (void)scene;
    nova::ios_host::Notify(nova::ios_host::Lifecycle::Background);
}
- (void)sceneWillEnterForeground:(UIScene*)scene {
    (void)scene;
    nova::ios_host::Notify(nova::ios_host::Lifecycle::Foreground);
}
- (void)sceneDidBecomeActive:(UIScene*)scene {
    (void)scene;
    [self.controller suspend:NO];
}
- (void)sceneDidDisconnect:(UIScene*)scene {
    (void)scene;
    [self.controller stop];
    self.window.rootViewController = nil;
    self.window = nil;
    self.controller = nil;
}
@end

@interface NovaAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation NovaAppDelegate
- (void)applicationWillTerminate:(UIApplication*)application {
    nova::ios_host::Notify(nova::ios_host::Lifecycle::Terminate);
    for (UIScene* scene in application.connectedScenes) {
        if ([scene.delegate isKindOfClass:NovaSceneDelegate.class]) {
            [((NovaSceneDelegate*)scene.delegate).controller stop];
        }
    }
}
@end

int nova::ios_host::Run(int argc, char** argv, LifecycleHook hook) {
    @autoreleasepool {
        lifecycle = hook;
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([NovaAppDelegate class]));
    }
}
