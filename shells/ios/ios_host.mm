#include "ios_host.hpp"

#include <math.h>
#include <time.h>
#include <utility>

#include "core_text.hpp"
#include "hardware_input.hpp"
#include "device/device_factory.hpp"
#include "metal_device.hpp"
#include "runtime_app.hpp"
#include "resize_retry.hpp"
#include "text_input.hpp"
#ifdef NOVA_IOS_BURST
#include "live_vfx.hpp"
#include "live_vfx_program.hpp"
#endif
#ifdef NOVA_NATIVE_PACKAGE
#include "native_package.hpp"
#include "package_mount.hpp"
#endif
#ifdef NOVA_IOS_ARENA_TICK
#include "device/arena_tick.hpp"
#endif

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

namespace nova::ios_host {
namespace {

#ifdef NOVA_IOS_BURST
#include "ios_burst.inc"

#ifdef NOVA_IOS_BURST_QA
// Test caller only. Exercise the same callback, PSOs, submission and readback
// used by the package. No synchronous capture occurs in a shipping game.
[[nodiscard]] bool CheckBurst(rhi::MetalDevice& device, AllocatorContext allocator, bool indirect) {
    BurstBackend<rhi::MetalDevice> provider;
    const auto hooks = provider.Bind(device, allocator, indirect);
    runtime2d::LiveVfxDispatch req{1, 1, 1, 30, 1, 1, 65, 60, 60, 16, 0, 16, 8, 6, 0, 8};
    if (!hooks.prepare(hooks.context, req)) return false;
    const auto verify = [&](uint32_t left, uint32_t right, uint32_t top, uint32_t bottom) {
        uint8_t pixels[16 * 16 * 4]{};
        const auto image = hooks.dispatchDraw(hooks.context, req);
        if (!image || !device.Readback(image.Value().texture, {pixels, sizeof(pixels)})) return false;
        for (uint32_t y = 0; y < 16; ++y) {
            for (uint32_t x = 0; x < 16; ++x) {
                const bool covered = x >= left && x < right && y >= top && y < bottom;
                for (uint32_t ch = 0; ch < 4; ++ch) {
                    if (pixels[4 * (y * 16 + x) + ch] != (covered ? 255 : 0)) return false;
                }
            }
        }
        return true;
    };
    // Clamp speed to 8px/s, advance by half a second. Center is (8,12).
    const bool moving = verify(4, 12, 9, 15);
    req.step = req.lifetimeSteps;
    const bool drained = moving && verify(0, 0, 0, 0);
    hooks.retire(hooks.context, req.instanceId, req.playGeneration);
    if (!drained || !hooks.supportsTimedTrail) return false;
    // At one pixel per step, every second point is accepted. The fourth
    // insertion wraps the 3-slot ring. Death at step 10 preserves the tail.
    req = {1, 1, 1, 1, 1, 2, 1, 8, 60, 16, 60, 0, 1, 1, 0, 0, 2, 3, 8, 2, 2, true};
    if (!hooks.prepare(hooks.context, req)) return false;
    const auto strip = [&](uint32_t step, uint32_t left, uint32_t right) {
        req.step = step;
        return verify(left, right, 7, 9);
    };
    const bool history = strip(1, 0, 0) && strip(8, 10, 14) && strip(10, 10, 14) &&
                         strip(12, 12, 14) && strip(14, 0, 0) && strip(6, 8, 12);
    hooks.retire(hooks.context, req.instanceId, req.playGeneration);
    return provider.Reset() && history && device.WaitIdle().IsOk();
}
#endif
#endif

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
            const auto result = app.SetSuspendReason(runtime2d::HostSuspendReason::HostSuspend, value, Now());
            // PAL retries a failed release on the next lifecycle notification.
            // Keep the host blocked until resume. A failed resume remains fatal.
            if (result.IsErr() && !app.CanDeferInputRelease(value, result)) {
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
            const Metrics previous = surface.metrics;
            const bool rotated = previous.orientation != next.orientation;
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
                    // DropImage already invalidated the drawable. Do not acquire, deliver input or
                    // advance simulation until Poll/Collect has freed enough retirement slots.
                    if (m_resizeRetry.WaitForDrain(*m_device.Get(), m_imageCount, result.Code(), time)) {
                        surface.metrics = previous;
                        m_resetSurface = true;
                        m_redraw = true;
                        m_lastTime = 0;
                        return true;
                    }
                    return Handle(result.GetError());
                }
                m_resizeRetry.Reset();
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
#ifdef NOVA_IOS_BURST
    BurstBackend<rhi::MetalDevice> m_bursts;
    bool m_burstReady = false;
#endif
    rhi::SwapchainHandle m_chain{};
    rhi::SwapchainImage m_image{};
    double m_lastTime = 0;
    uint64_t m_lostTick = 0;
    uint32_t m_attempts = 0;
    uint32_t m_imageCount = 0;
    ResizeRetry m_resizeRetry;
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
#ifdef NOVA_IOS_BURST
            if (m_burstReady && app.IsInitialized()) {
                const auto cleared = app.SetPresentationVfxBackend({});
                if (!cleared) m_failed = true;
            }
            const bool detached = m_bursts.Reset();
            m_burstReady = false;
#endif
            if (m_chain.IsValid()) {
                (void)m_device->DestroySwapchain(m_chain);
            }
            m_device.Reset();
#ifdef NOVA_IOS_BURST
            if (!detached) m_bursts.OnDeviceDestroyed();
#endif
        }
        m_resizeRetry.Reset();
        m_imageCount = 0;
        m_chain = {};
        m_image = {};
        m_layer = nil;
    }

    Result<void> BindPresentation() noexcept {
#ifdef NOVA_IOS_BURST
        if (m_burstReady) {
            const auto hooks = m_bursts.Bind(*m_device.Get(), m_heap.Context(), NOVA_IOS_BURST_INDIRECT != 0);
            if (!hooks.IsBound()) return Error{ErrorCode::InvalidState, "iOS.Burst", "previous device still bound"};
            return app.SetPresentationVfxBackend(hooks);
        }
#endif
        return {};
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
#ifdef NOVA_IOS_BURST
        const auto configured = ConfigureBurst(*m_device.Get(), allocator, {kBurstBundle, sizeof(kBurstBundle)},
                                               kBurstMinimum, kBurstMsl, NOVA_IOS_BURST_INDIRECT != 0);
        if (!configured) {
            const auto code = configured.GetError().code;
            NSLog(@"Nova iOS Metal burst unavailable code=%u", static_cast<unsigned>(code));
            if (NOVA_IOS_BURST_REQUIRED || code != ErrorCode::UnsupportedPlatform) return false;
        }
        m_burstReady = configured.IsOk();
#ifdef NOVA_IOS_BURST_QA
        if ([NSProcessInfo.processInfo.arguments containsObject:@"-NovaQABurst"]) {
            if (!m_burstReady || !CheckBurst(*m_device.Get(), allocator, false) ||
                !CheckBurst(*m_device.Get(), allocator, true) || m_diagnostics.computeDispatches != 16 ||
                m_diagnostics.directDraws != 8 || m_diagnostics.indirectDraws != 8) {
                NSLog(@"Nova iOS burst pixel check failed");
                return false;
            }
            NSLog(@"Nova iOS burst pixel PASS build=%@ items=65 timed=6 dispatch=16 direct=8 indirect=8", build);
        }
#endif
#endif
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
        m_imageCount = chain.imageCount;
        if (m_recovering) {
            return app.RebindDevice(m_device.Get()).IsOk() && BindPresentation().IsOk();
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
        config->monotonicClockNs = [](void*) noexcept -> uint64_t {
            timespec sample{};
            if (clock_gettime(CLOCK_MONOTONIC, &sample) != 0) return 0;
            return static_cast<uint64_t>(sample.tv_sec) * 1000000000ULL + static_cast<uint64_t>(sample.tv_nsec);
        };
        auto bind = [this]() noexcept { return BindPresentation(); };
        using Mount = InitialMount<runtime2d::Runtime2DApp, decltype(bind)>;
        Mount mount{app, bind, native::Ready, native::PackageError};
        m_prepared = true;
        const auto started = native::Prepare(*config)
            ? app.InitializeWithPackage(*config, Mount::Apply, &mount)
            : Result<void>::Failure(mount.Failure("native package preparation failed"));
        if (started) {
            Notify(Lifecycle::Boot);
            return true;
        }
        const auto error = started.GetError();
        NSLog(@"Nova iOS initialization rejected code=%u position=%u", static_cast<unsigned>(error.code),
              error.position);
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

@interface NovaTextInput : UITextField <UITextFieldDelegate>
@property(nonatomic, assign) nova::ios_host::Session* session;
- (void)bindGeneration:(uint64_t)generation;
- (BOOL)matchesGeneration:(uint64_t)generation;
- (void)detachEditor;
@end

@implementation NovaTextInput {
    nova::ios_host::TextInputLease _lease;
    BOOL _resetting;
}

- (void)bindGeneration:(uint64_t)generation {
    _lease.generation = generation;
    self.delegate = self;
}

- (BOOL)matchesGeneration:(uint64_t)generation {
    return _lease.Matches(generation);
}

- (BOOL)currentTarget {
    return _session && _session->CanInput() && _lease.Matches(_session->app.TextInputGeneration());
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
    if (![self currentTarget]) return;
    if (self.hasText || self.markedTextRange || _lease.correcting) {
        [super deleteBackward];
    } else {
        constexpr uint32_t key = static_cast<uint32_t>(nova::input::PhysicalKey::Backspace);
        if (_session->app.FeedKey(key, true).IsOk()) {
            (void)_session->app.FeedKey(key, false);
        }
    }
}

- (void)resetNative {
    _resetting = YES;
    self.text = @"";
    if (self.inputAccessoryView) {
        self.inputAccessoryView = nil;
        [self reloadInputViews];
    }
    _resetting = NO;
}

- (void)detachEditor {
    auto* session = _session;
    _session = nullptr;
    self.delegate = nil;
    if (session && session->app.IsInitialized()) _lease.Cancel(session->app);
    _lease = {};
    [self resetNative];
}

- (void)discardPending {
    // Reopen a new native field next frame. A late UIKit completion for the
    // canceled draft can arrive even when the same game control keeps focus.
    [self detachEditor];
}

// RmlUi owns the actual text control. Do not expose rejected characters (the
// target may be a password) or retry each frame against a full destination.
- (void)offerCorrection {
    if (self.inputAccessoryView) return;
    UIToolbar* bar = [UIToolbar new];
    [bar sizeToFit];
    bar.items = @[
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCancel
                                                     target:self action:@selector(discardPending)],
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace
                                                     target:nil action:nil],
        [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"exclamationmark.triangle"]
                                         style:UIBarButtonItemStylePlain target:nil action:nil],
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace
                                                     target:nil action:nil],
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone
                                                     target:self action:@selector(retryPending)]
    ];
    _resetting = YES;
    self.inputAccessoryView = bar;
    [self reloadInputViews];
    _resetting = NO;
}

- (void)submitRetry:(BOOL)retry {
    using nova::ios_host::NativeEdit;
    if (_resetting || !_session) return;
    if (![self currentTarget]) {
        [self detachEditor];
        return;
    }
    NSString* text = self.text ?: @"";
    const char* bytes = text.UTF8String;
    if (!bytes && text.length) {
        _lease.correcting = true;
        if (self.markedTextRange) _lease.composing = true;
        [self offerCorrection];
        return;
    }
    const nova::StringView utf8(bytes, [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
    const auto result = _lease.Apply(_session->app, utf8, self.markedTextRange != nil, retry);
    switch (result.action) {
        case NativeEdit::Accepted: [self resetNative]; break;
        case NativeEdit::Marked: break;
        case NativeEdit::Correct: [self offerCorrection]; break;
        case NativeEdit::Retire: [self detachEditor]; break;
    }
    if (result.code != nova::ErrorCode::Ok) {
        NSLog(@"Nova iOS text input rejected %u", static_cast<unsigned>(result.code));
    }
}

- (void)changed {
    [self submitRetry:NO];
}

- (void)retryPending {
    if (_lease.correcting) [self submitRetry:YES];
}

- (BOOL)textFieldShouldReturn:(UITextField*)textField {
    (void)textField;
    [self retryPending];
    return NO;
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
    __weak UITouch* _touches[nova::ios_host::HardwareInput::kTouchSlots];
    __weak UITouch* _mouse;
    nova::ios_host::HardwareInput _hardware;
    bool _scrolling;
}

- (void)loadView {
    self.view = [[NovaMetalView alloc] initWithFrame:CGRectZero];
    self.view.multipleTouchEnabled = YES;
    UIHoverGestureRecognizer* hover = [[UIHoverGestureRecognizer alloc] initWithTarget:self action:@selector(hover:)];
    hover.cancelsTouchesInView = NO;
    [self.view addGestureRecognizer:hover];
    UIPanGestureRecognizer* wheel = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(scrollWheel:)];
    wheel.allowedTouchTypes = @[];
    wheel.allowedScrollTypesMask = UIScrollTypeMaskAll;
    wheel.cancelsTouchesInView = NO;
    [self.view addGestureRecognizer:wheel];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(windowDidResignKey:)
                                               name:UIWindowDidResignKeyNotification object:nil];
}

- (BOOL)canBecomeFirstResponder {
    return YES;
}

- (void)windowDidResignKey:(NSNotification*)note {
    if (note.object == self.view.window) [self cancelTouches];
}

// Leave unknown presses and all native text editing in UIKit's responder chain.
- (NSSet<UIPress*>*)routeKeys:(NSSet<UIPress*>*)presses phase:(nova::ios_host::HardwareInput::Phase)phase {
    if (!_session.CanInput() || !self.view.window.isKeyWindow || _editor || _session.app.TextInputGeneration()) {
        return presses;
    }
    NSMutableSet<UIPress*>* fallback = nil;
    for (UIPress* press in presses) {
        UIKey* key = press.key;
        const UIKeyModifierFlags flags = key.modifierFlags;
        uint32_t mods = nova::input::kModNone;
        if (flags & UIKeyModifierShift) mods |= nova::input::kModShift;
        if (flags & UIKeyModifierControl) mods |= nova::input::kModCtrl;
        if (flags & UIKeyModifierAlternate) mods |= nova::input::kModAlt;
        if (flags & UIKeyModifierCommand) mods |= nova::input::kModMeta;
        if (flags & UIKeyModifierAlphaShift) mods |= nova::input::kModCapsLock;
        if (!key || !_hardware.Key(_session.app, static_cast<uint32_t>(key.keyCode), phase, mods,
                                    nova::ios_host::Now())) {
            if (!fallback) fallback = [NSMutableSet set];
            [fallback addObject:press];
        }
    }
    return fallback;
}

- (void)pressesBegan:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
    NSSet<UIPress*>* rest = [self routeKeys:presses phase:nova::ios_host::HardwareInput::Phase::Begin];
    if (rest.count) [super pressesBegan:rest withEvent:event];
}

- (void)pressesChanged:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
    NSSet<UIPress*>* rest = [self routeKeys:presses phase:nova::ios_host::HardwareInput::Phase::Change];
    if (rest.count) [super pressesChanged:rest withEvent:event];
}

- (void)pressesEnded:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
    NSSet<UIPress*>* rest = [self routeKeys:presses phase:nova::ios_host::HardwareInput::Phase::End];
    if (rest.count) [super pressesEnded:rest withEvent:event];
}

- (void)pressesCancelled:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
    NSSet<UIPress*>* rest = [self routeKeys:presses phase:nova::ios_host::HardwareInput::Phase::End];
    if (rest.count) [super pressesCancelled:rest withEvent:event];
}

- (void)hover:(UIHoverGestureRecognizer*)gesture {
    if (!_session.CanInput() || !self.view.window.isKeyWindow || _mouse ||
        (gesture.state != UIGestureRecognizerStateBegan && gesture.state != UIGestureRecognizerStateChanged)) {
        return;
    }
    const CGPoint p = [gesture locationInView:self.view];
    const CGFloat scale = _session.surface.metrics.scale;
    (void)_session.app.FeedPointerMove(static_cast<float>(p.x * scale), static_cast<float>(p.y * scale),
                                       1u, nova::ios_host::Now());
}

- (void)scrollWheel:(UIPanGestureRecognizer*)gesture {
    const CGPoint delta = [gesture translationInView:self.view];
    [gesture setTranslation:CGPointZero inView:self.view];
    if (gesture.state == UIGestureRecognizerStateBegan) {
        _scrolling = _session.CanInput() && self.view.window.isKeyWindow;
    }
    const bool deliver = _scrolling && _session.CanInput() && self.view.window.isKeyWindow;
    if (gesture.state == UIGestureRecognizerStateEnded || gesture.state == UIGestureRecognizerStateCancelled ||
        gesture.state == UIGestureRecognizerStateFailed) _scrolling = false;
    if (!deliver || gesture.state == UIGestureRecognizerStateCancelled ||
        gesture.state == UIGestureRecognizerStateFailed || (!delta.x && !delta.y)) return;
    const CGPoint p = [gesture locationInView:self.view];
    const CGFloat scale = _session.surface.metrics.scale;
    // Pan translates content. FeedWheel takes the change in scroll offset.
    (void)_session.app.FeedWheel(static_cast<float>(-delta.x), static_cast<float>(-delta.y),
                                 static_cast<float>(p.x * scale), static_cast<float>(p.y * scale),
                                 nova::ios_host::Now());
}

- (void)sendMouse:(UITouch*)touch event:(UIEvent*)event kind:(nova::input::EventKind)kind {
    using Kind = nova::input::EventKind;
    if (!self.view.window.isKeyWindow) return;
    const CGPoint point = [touch locationInView:self.view];
    const CGFloat scale = _session.surface.metrics.scale;
    const float x = static_cast<float>(point.x * scale);
    const float y = static_cast<float>(point.y * scale);
    const uint64_t now = nova::ios_host::Now();
    if (kind == Kind::Down) {
        if (_hardware.BeginMouse(_session.app, static_cast<uint32_t>(event.buttonMask), x, y, now)) {
            _mouse = touch;
        }
    } else if (_mouse == touch) {
        if (kind == Kind::TouchMove) {
            (void)_session.app.FeedPointerMove(x, y, 1u, now);
        } else {
            _mouse = nil;
            _hardware.EndMouse(_session.app, kind == Kind::Cancel, x, y, now);
        }
    }
}

- (void)removeEditor {
    [_editor detachEditor];
    [_editor resignFirstResponder];
    [_editor removeFromSuperview];
    _editor = nil;
}

- (void)openEditor:(uint64_t)generation {
    _editor = [[NovaTextInput alloc] initWithFrame:CGRectMake(0, 0, 1, 1)];
    _editor.textColor = UIColor.clearColor;
    _editor.tintColor = UIColor.clearColor;
    _editor.backgroundColor = UIColor.clearColor;
    _editor.session = &_session;
    [_editor bindGeneration:generation];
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
    _scrolling = false;
    _mouse = nil;
    if (_session.app.IsInitialized() && !_session.app.IsDeviceLost()) {
        const uint64_t now = nova::ios_host::Now();
        _hardware.ReleaseKeys(_session.app, now);
        _hardware.EndMouse(_session.app, true, 0, 0, now);
    } else {
        _hardware = {};
    }
    for (uint32_t i = 0; i < nova::ios_host::HardwareInput::kTouchSlots; ++i) {
        _hardware.Touch(_session.app, i, nova::input::EventKind::Cancel, 0, 0, nova::ios_host::Now());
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
        if (_session.CanInput()) _hardware.Retry(_session.app, nova::ios_host::Now());
        if (!_session.Frame(self.view, link.timestamp)) {
            NSLog(@"Nova stopped after an unrecoverable iOS frame or package error");
            [self stop];
            return;
        }
        if (!_session.CanInput()) {
            [self cancelTouches];
        }
#ifdef NOVA_IOS_ARENA_TICK
        if (_session.CanInput()) nova::native::TickArena(_session.app, link.timestamp);
#endif
        const uint64_t generation = _session.CanInput() ? _session.app.TextInputGeneration() : 0;
        if (_editor && ![_editor matchesGeneration:generation]) [self removeEditor];
        if (generation) {
            if (!_editor) {
                _hardware.ReleaseKeys(_session.app, nova::ios_host::Now());
                [self openEditor:generation];
            }
            float x = 0, y = 0, height = 0;
            const bool available = _session.app.QueryTextCaret(x, y, height);
            const CGSize bounds = self.view.bounds.size;
            const auto anchor = nova::ios_host::NativeCaret(available, x, y, height, _session.surface.metrics.scale,
                                                            bounds.width, bounds.height);
            const CGRect caret = CGRectMake(anchor.x, anchor.y, 1, anchor.height);
            if (!CGRectEqualToRect(_editor.frame, caret)) {
                _editor.frame = caret;
            }
            if (!_editor.isFirstResponder) [_editor becomeFirstResponder];
        } else if (_session.CanInput() && !self.isFirstResponder && self.view.window.isKeyWindow) {
            [self becomeFirstResponder];
        }
    }
}

- (void)stop {
    [_link invalidate];
    _link = nil;
    [self removeEditor];
    [self cancelTouches];
    _session.Stop();
}

- (void)suspend:(BOOL)pause {
    _link.paused = pause;
    if (pause) {
        [self removeEditor];
        [self cancelTouches];
    }
    _session.Suspend(pause);
    // The PAL release barrier now owns any deferred work.
    if (pause) _hardware = {};
}

- (void)didReceiveMemoryWarning {
    [super didReceiveMemoryWarning];
    _session.Collect();
    nova::ios_host::Notify(nova::ios_host::Lifecycle::LowMemory);
}

- (void)sendTouches:(NSSet<UITouch*>*)touches event:(UIEvent*)event kind:(nova::input::EventKind)kind {
    using Kind = nova::input::EventKind;
    if (!_session.CanInput()) {
        return;
    }
    for (UITouch* touch in touches) {
        if (touch.type == UITouchTypeIndirectPointer) {
            [self sendMouse:touch event:event kind:kind];
            continue;
        }
        for (uint32_t i = 0; i < nova::ios_host::HardwareInput::kTouchSlots; ++i) {
            if (kind == Kind::Down ? !_hardware.TouchAvailable(i) : _touches[i] != touch) {
                continue;
            }
            const CGPoint point = [touch locationInView:self.view];
            const CGFloat scale = _session.surface.metrics.scale;
            const bool keep = _hardware.Touch(_session.app, i, kind, static_cast<float>(point.x * scale),
                static_cast<float>(point.y * scale), static_cast<uint64_t>(touch.timestamp * 1000000.0));
            _touches[i] = keep ? touch : nil;
            break;
        }
    }
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    [self sendTouches:touches event:event kind:nova::input::EventKind::Down];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    [self sendTouches:touches event:event kind:nova::input::EventKind::TouchMove];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    [self sendTouches:touches event:event kind:nova::input::EventKind::Up];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    [self sendTouches:touches event:event kind:nova::input::EventKind::Cancel];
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
