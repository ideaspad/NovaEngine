#include "ios_host.hpp"
#include "ios_display_haptics.hpp"

#include <math.h>
#include <stdint.h>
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

#import <AVFoundation/AVFoundation.h>
#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

@interface NovaCoreHapticsDriver : NSObject
- (int32_t)attachController:(GCController*)controller
            outHostDeviceId:(uint64_t*)outHostId
         outSupportsHaptics:(BOOL*)outSupportsHaptics;
- (int32_t)detachController:(GCController*)controller;
- (nova::ios_host::IosHapticsSinkStatus)dispatchCommand:(const nova::ios_host::IosDualMotorCommand&)command;
- (void)stopAll;
- (void)shutdown;
@end

@implementation NovaCoreHapticsDriver {
    GCController* __strong _controllers[nova::ios_host::kIosMaxGamepadSlots];
    CHHapticEngine* __strong _leftEngines[nova::ios_host::kIosMaxGamepadSlots];
    CHHapticEngine* __strong _rightEngines[nova::ios_host::kIosMaxGamepadSlots];
    id<CHHapticPatternPlayer> __strong _leftPlayers[nova::ios_host::kIosMaxGamepadSlots];
    id<CHHapticPatternPlayer> __strong _rightPlayers[nova::ios_host::kIosMaxGamepadSlots];
    BOOL _leftRunning[nova::ios_host::kIosMaxGamepadSlots];
    BOOL _rightRunning[nova::ios_host::kIosMaxGamepadSlots];
}

- (void)stopSlot:(uint32_t)slot stopEngines:(BOOL)stopEngines {
    if (slot >= nova::ios_host::kIosMaxGamepadSlots) {
        return;
    }
    NSError* error = nil;
    if (_leftPlayers[slot]) {
        [_leftPlayers[slot] stopAtTime:CHHapticTimeImmediate error:&error];
        _leftPlayers[slot] = nil;
    }
    if (_rightPlayers[slot]) {
        [_rightPlayers[slot] stopAtTime:CHHapticTimeImmediate error:&error];
        _rightPlayers[slot] = nil;
    }
    if (stopEngines) {
        if (_leftEngines[slot]) {
            [_leftEngines[slot] stopWithCompletionHandler:nil];
            _leftRunning[slot] = NO;
        }
        if (_rightEngines[slot]) {
            [_rightEngines[slot] stopWithCompletionHandler:nil];
            _rightRunning[slot] = NO;
        }
    }
}

- (void)configureEngine:(CHHapticEngine*)engine slot:(uint32_t)slot isLeft:(BOOL)isLeft {
    if (!engine) {
        return;
    }
    __weak NovaCoreHapticsDriver* weakSelf = self;
    engine.stoppedHandler = ^(CHHapticEngineStoppedReason reason) {
        (void)reason;
        NovaCoreHapticsDriver* strongSelf = weakSelf;
        if (!strongSelf) {
            return;
        }
        if (isLeft) {
            strongSelf->_leftRunning[slot] = NO;
        } else {
            strongSelf->_rightRunning[slot] = NO;
        }
    };
    engine.resetHandler = ^{
        NovaCoreHapticsDriver* strongSelf = weakSelf;
        if (!strongSelf) {
            return;
        }
        if (isLeft) {
            strongSelf->_leftRunning[slot] = NO;
            strongSelf->_leftPlayers[slot] = nil;
        } else {
            strongSelf->_rightRunning[slot] = NO;
            strongSelf->_rightPlayers[slot] = nil;
        }
    };
}

- (int32_t)attachController:(GCController*)controller
            outHostDeviceId:(uint64_t*)outHostId
         outSupportsHaptics:(BOOL*)outSupportsHaptics {
    if (!controller) {
        return -1;
    }
    const uint64_t hostId = static_cast<uint64_t>(reinterpret_cast<uintptr_t>((__bridge void*)controller));
    int32_t freeSlot = -1;
    for (uint32_t i = 0u; i < nova::ios_host::kIosMaxGamepadSlots; ++i) {
        if (_controllers[i] == controller) {
            if (outHostId) *outHostId = hostId;
            if (outSupportsHaptics) *outSupportsHaptics = (_leftEngines[i] != nil || _rightEngines[i] != nil);
            return static_cast<int32_t>(i);
        }
        if (freeSlot < 0 && _controllers[i] == nil) {
            freeSlot = static_cast<int32_t>(i);
        }
    }
    if (freeSlot < 0) {
        return -1;
    }
    const uint32_t slot = static_cast<uint32_t>(freeSlot);
    _controllers[slot] = controller;
    _leftEngines[slot] = nil;
    _rightEngines[slot] = nil;
    _leftPlayers[slot] = nil;
    _rightPlayers[slot] = nil;
    _leftRunning[slot] = NO;
    _rightRunning[slot] = NO;

    GCDeviceHaptics* haptics = controller.haptics;
    if (haptics) {
        _leftEngines[slot] = [haptics createEngineWithLocality:GCHapticsLocalityLeftHandle];
        _rightEngines[slot] = [haptics createEngineWithLocality:GCHapticsLocalityRightHandle];
        if (!_leftEngines[slot] && !_rightEngines[slot]) {
            _leftEngines[slot] = [haptics createEngineWithLocality:GCHapticsLocalityDefault];
        }
        [self configureEngine:_leftEngines[slot] slot:slot isLeft:YES];
        [self configureEngine:_rightEngines[slot] slot:slot isLeft:NO];
    }
    if (outHostId) *outHostId = hostId;
    if (outSupportsHaptics) *outSupportsHaptics = (_leftEngines[slot] != nil || _rightEngines[slot] != nil);
    return freeSlot;
}

- (int32_t)detachController:(GCController*)controller {
    if (!controller) {
        return -1;
    }
    for (uint32_t i = 0u; i < nova::ios_host::kIosMaxGamepadSlots; ++i) {
        if (_controllers[i] == controller) {
            [self stopSlot:i stopEngines:YES];
            _leftEngines[i] = nil;
            _rightEngines[i] = nil;
            _controllers[i] = nil;
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

- (BOOL)playContinuousOnEngine:(CHHapticEngine*)engine
                       running:(BOOL*)running
                     outPlayer:(id<CHHapticPatternPlayer> __strong*)outPlayer
                     intensity:(float)intensity
                     sharpness:(float)sharpness
                      duration:(NSTimeInterval)duration {
    if (!engine || intensity <= 0.0f) {
        return YES;
    }
    NSError* error = nil;
    if (running && !(*running)) {
        if (![engine startAndReturnError:&error]) {
            return NO;
        }
        *running = YES;
    }
    CHHapticEventParameter* intensityParam =
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                      value:intensity];
    CHHapticEventParameter* sharpnessParam =
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness
                                                      value:sharpness];
    CHHapticEvent* event =
        [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
                                      parameters:@[intensityParam, sharpnessParam]
                                    relativeTime:0.0
                                        duration:duration];
    CHHapticPattern* pattern = [[CHHapticPattern alloc] initWithEvents:@[event] parameters:@[] error:&error];
    if (!pattern) {
        return NO;
    }
    id<CHHapticPatternPlayer> player = [engine createPlayerWithPattern:pattern error:&error];
    if (!player) {
        return NO;
    }
    if (![player startAtTime:CHHapticTimeImmediate error:&error]) {
        return NO;
    }
    if (outPlayer) {
        *outPlayer = player;
    }
    return YES;
}

- (nova::ios_host::IosHapticsSinkStatus)dispatchCommand:(const nova::ios_host::IosDualMotorCommand&)command {
    using Status = nova::ios_host::IosHapticsSinkStatus;
    if (command.slotIndex >= nova::ios_host::kIosMaxGamepadSlots) {
        return Status::HardwareError;
    }
    const uint32_t slot = command.slotIndex;
    [self stopSlot:slot stopEngines:NO];
    if (command.stopMotors || !command.IsActive()) {
        return Status::Ok;
    }
    if (!_controllers[slot]) {
        return Status::ControllerDisconnected;
    }
    const uint32_t clampedMs = nova::ios_host::ClampIosHapticsDurationMs(command.durationMs);
    const NSTimeInterval durationSec = static_cast<NSTimeInterval>(clampedMs > 0u ? clampedMs : 1u) * 0.001;
    const float low = nova::ios_host::ClampIosHapticsIntensity(command.lowFreqIntensity);
    const float high = nova::ios_host::ClampIosHapticsIntensity(command.highFreqIntensity);
    const float sharp = nova::ios_host::ClampIosHapticsIntensity(command.highFreqSharpness);

    BOOL ok = YES;
    if (_leftEngines[slot] && low > 0.0f) {
        ok = [self playContinuousOnEngine:_leftEngines[slot]
                                  running:&_leftRunning[slot]
                                outPlayer:&_leftPlayers[slot]
                                intensity:low
                                sharpness:0.25f
                                 duration:durationSec];
    }
    if (ok && _rightEngines[slot] && high > 0.0f) {
        ok = [self playContinuousOnEngine:_rightEngines[slot]
                                  running:&_rightRunning[slot]
                                outPlayer:&_rightPlayers[slot]
                                intensity:high
                                sharpness:sharp
                                 duration:durationSec];
    } else if (ok && !_rightEngines[slot] && _leftEngines[slot] && high > 0.0f && low <= 0.0f) {
        ok = [self playContinuousOnEngine:_leftEngines[slot]
                                  running:&_leftRunning[slot]
                                outPlayer:&_leftPlayers[slot]
                                intensity:high
                                sharpness:sharp
                                 duration:durationSec];
    }
    return ok ? Status::Ok : Status::EngineNotRunning;
}

- (void)stopAll {
    for (uint32_t i = 0u; i < nova::ios_host::kIosMaxGamepadSlots; ++i) {
        [self stopSlot:i stopEngines:YES];
    }
}

- (void)shutdown {
    [self stopAll];
    for (uint32_t i = 0u; i < nova::ios_host::kIosMaxGamepadSlots; ++i) {
        _leftEngines[i] = nil;
        _rightEngines[i] = nil;
        _controllers[i] = nil;
    }
}
@end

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

class Session;
Session* activeSession = nullptr;
LifecycleHook lifecycle = nullptr;

IosHapticsSinkStatus DispatchIosCoreHaptics(void* userContext,
                                            const IosDualMotorCommand& command) noexcept {
    if (userContext == nullptr) {
        return IosHapticsSinkStatus::EngineNotRunning;
    }
    NovaCoreHapticsDriver* driver = (__bridge NovaCoreHapticsDriver*)userContext;
    return [driver dispatchCommand:command];
}

void StopAllIosCoreHaptics(void* userContext) noexcept {
    if (userContext == nullptr) {
        return;
    }
    NovaCoreHapticsDriver* driver = (__bridge NovaCoreHapticsDriver*)userContext;
    [driver stopAll];
}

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

    Session() { activeSession = this; }
    ~Session() { Stop(); }

    void InitHaptics() {
        if (!m_hapticsDriver) {
            m_hapticsDriver = [[NovaCoreHapticsDriver alloc] init];
            m_hapticsSink.SetBackend(&DispatchIosCoreHaptics, &StopAllIosCoreHaptics,
                                     (__bridge void*)m_hapticsDriver,
                                     IosHapticsBackendKind::GameControllerDualMotor);
            m_displayHaptics.SetIosHapticsSink(&m_hapticsSink);
        }
        SyncConnectedControllers();
    }

    void SyncConnectedControllers() {
        if (!m_hapticsDriver || m_displayHaptics.IsShutDown()) {
            return;
        }
        for (GCController* controller in [GCController controllers]) {
            OnControllerConnected(controller);
        }
    }

    void OnControllerConnected(GCController* controller) {
        if (!m_hapticsDriver || !controller || m_displayHaptics.IsShutDown()) {
            return;
        }
        uint64_t hostId = 0u;
        BOOL supportsHaptics = NO;
        const int32_t slot = [m_hapticsDriver attachController:controller
                                               outHostDeviceId:&hostId
                                            outSupportsHaptics:&supportsHaptics];
        if (slot >= 0) {
            if (m_displayHaptics.OnControllerConnected(static_cast<uint32_t>(slot), hostId,
                                                       supportsHaptics ? true : false)) {
                Notify(Lifecycle::ControllerConnected);
            }
        }
    }

    void OnControllerDisconnected(GCController* controller) {
        if (!m_hapticsDriver || !controller) {
            return;
        }
        const int32_t slot = [m_hapticsDriver detachController:controller];
        if (slot >= 0) {
            (void)m_displayHaptics.OnControllerDisconnected(static_cast<uint32_t>(slot));
            Notify(Lifecycle::ControllerDisconnected);
        }
    }

    void OnWillResignActive() {
        m_displayHaptics.OnWillResignActive();
        Notify(Lifecycle::WillResignActive);
    }

    void OnDidBecomeActive() {
        m_displayHaptics.OnDidBecomeActive();
        Notify(Lifecycle::DidBecomeActive);
    }

    void OnDidEnterBackground() {
        m_displayHaptics.OnDidEnterBackground();
        Notify(Lifecycle::Background);
    }

    void OnWillEnterForeground() {
        m_displayHaptics.OnWillEnterForeground();
        Notify(Lifecycle::Foreground);
    }

    void OnAudioSessionInterrupted(bool interrupted) {
        m_displayHaptics.OnAudioSessionInterrupted(interrupted);
        Notify(interrupted ? Lifecycle::AudioSessionInterrupted : Lifecycle::AudioSessionResumed);
    }

    void MarkProMotionRefreshNeeded() { m_resetSurface = true; }

    IosDisplayHapticsBridge& DisplayHaptics() noexcept { return m_displayHaptics; }
    const IosDisplayHapticsBridge& DisplayHaptics() const noexcept { return m_displayHaptics; }

    void Stop() {
        if (activeSession == this) {
            activeSession = nullptr;
        }
        m_displayHaptics.Shutdown();
        m_hapticsSink.Shutdown();
        if (m_hapticsDriver) {
            [m_hapticsDriver shutdown];
            m_hapticsDriver = nil;
        }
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

    bool Frame(UIView* view, double time, CADisplayLink* link) {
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
        UIScreen* screen = view.window.windowScene.screen;
        const uint32_t maxFps = (screen && screen.maximumFramesPerSecond > 0)
                                    ? static_cast<uint32_t>(screen.maximumFramesPerSecond)
                                    : kIosStandardRefreshRateHz;
        const bool lowPowerMode = NSProcessInfo.processInfo.isLowPowerModeEnabled ? true : false;
        const auto proResult = BuildIosProMotionMetrics(maxFps, lowPowerMode);
        const IosProMotionMetrics nextProMotion = proResult ? proResult.Value() : IosProMotionMetrics{};
        const bool proChanged = !m_displayHaptics.HasCommittedDisplayMetrics() ||
                                !(m_displayHaptics.ActiveProMotion() == nextProMotion);
        const bool changed = !surface.metrics.Same(next) || proChanged;
        if (changed || !m_device || m_resetSurface) {
            const pal::DisplaySafeAreaInsets safePts{
                static_cast<float>(next.insets.top), static_cast<float>(next.insets.bottom),
                static_cast<float>(next.insets.left), static_cast<float>(next.insets.right)};
            const pal::DisplayOrientation palOrient =
                MapUiKitInterfaceOrientation(static_cast<uint32_t>(next.orientation));
            const auto staged = m_displayHaptics.StageIosDisplayMetrics(
                static_cast<double>(points.width), static_cast<double>(points.height),
                static_cast<float>(scale), safePts, nextProMotion, 0u, palOrient, next.width, next.height);
            if (!staged) {
                // Fail-closed: preserve last committed display metrics and retry on next valid layout.
                m_resetSurface = true;
                m_visibleFrame = false;
                m_lastTime = 0;
                return true;
            }
            const pal::DisplayMetricsSnapshot* pendingMetrics = m_displayHaptics.PendingDisplayMetrics();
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
                    (void)m_displayHaptics.RollbackDisplayMetrics();
                    surface.metrics = previous;
                    return false;
                }
                if (!Open()) {
                    (void)m_displayHaptics.RollbackDisplayMetrics();
                    surface.metrics = previous;
                    CloseDevice();
                    return m_recovering && m_attempts < 3;
                }
            } else {
                m_image = {};
                const auto result = m_device->ReconfigureSwapchain(m_chain, next.width, next.height);
                if (result.IsErr()) {
                    (void)m_displayHaptics.RollbackDisplayMetrics();
                    // DropImage already invalidated the drawable. Do not acquire, deliver input or
                    // advance simulation until Poll/Collect has freed enough retirement slots.
                    if (m_resizeRetry.WaitForDrain(*m_device.Get(), m_imageCount, result.Code(), time)) {
                        surface.metrics = previous;
                        m_resetSurface = true;
                        m_redraw = true;
                        m_lastTime = 0;
                        return true;
                    }
                    surface.metrics = previous;
                    return Handle(result.GetError());
                }
                m_resizeRetry.Reset();
            }
            // Runtime2D currently uses one width for both its viewport and input. Express all
            // coordinates in drawable pixels and apply the UIKit point scale exactly once.
            const pal::DisplaySafeAreaInsets scaledSafe =
                pendingMetrics ? ScaleSafeAreaToDrawablePixels(*pendingMetrics)
                               : pal::DisplaySafeAreaInsets{
                                     static_cast<float>(next.insets.top * scale),
                                     static_cast<float>(next.insets.bottom * scale),
                                     static_cast<float>(next.insets.left * scale),
                                     static_cast<float>(next.insets.right * scale)};
            const camera::SafeAreaInsets safe{scaledSafe.top, scaledSafe.bottom, scaledSafe.left,
                                              scaledSafe.right};
            if (app.UpdateSurface(next.width, next.height, 1.0f, safe).IsErr()) {
                (void)m_displayHaptics.RollbackDisplayMetrics();
                surface.metrics = previous;
                return false;
            }
            const auto committed = m_displayHaptics.CommitDisplayMetrics();
            if (!committed) {
                (void)m_displayHaptics.RollbackDisplayMetrics();
                surface.metrics = previous;
                return false;
            }
            if (link) {
                if (@available(iOS 15.0, *)) {
                    const IosProMotionMetrics& activePro = m_displayHaptics.ActiveProMotion();
                    link.preferredFrameRateRange = CAFrameRateRangeMake(
                        static_cast<float>(activePro.EffectivePreferredMinHz()),
                        static_cast<float>(activePro.EffectivePreferredMaxHz()),
                        static_cast<float>(activePro.EffectivePreferredHz()));
                }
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
        (void)m_displayHaptics.TickHaptics(dt);
        m_displayHaptics.ReconcileSinkSignals(m_hapticsSink);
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
    IosCoreHapticsSink m_hapticsSink;
    IosDisplayHapticsBridge m_displayHaptics{&m_hapticsSink};
    NovaCoreHapticsDriver* __strong m_hapticsDriver = nil;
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
- (void)willResignActive;
- (void)didEnterBackground;
- (void)willEnterForeground;
- (void)didBecomeActive;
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

- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)loadView {
    self.view = [[NovaMetalView alloc] initWithFrame:CGRectZero];
    self.view.multipleTouchEnabled = YES;
    _session.InitHaptics();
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
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(audioSessionInterrupted:)
                                               name:AVAudioSessionInterruptionNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(controllerDidConnect:)
                                               name:GCControllerDidConnectNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(controllerDidDisconnect:)
                                               name:GCControllerDidDisconnectNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(powerStateDidChange:)
                                               name:NSProcessInfoPowerStateDidChangeNotification object:nil];
}

- (void)audioSessionInterrupted:(NSNotification*)note {
    NSNumber* typeValue = note.userInfo[AVAudioSessionInterruptionTypeKey];
    if (![typeValue isKindOfClass:[NSNumber class]]) {
        return;
    }
    const AVAudioSessionInterruptionType type =
        static_cast<AVAudioSessionInterruptionType>(typeValue.unsignedIntegerValue);
    if (type == AVAudioSessionInterruptionTypeBegan) {
        _session.OnAudioSessionInterrupted(true);
    } else if (type == AVAudioSessionInterruptionTypeEnded) {
        _session.OnAudioSessionInterrupted(false);
    }
}

- (void)controllerDidConnect:(NSNotification*)note {
    if ([note.object isKindOfClass:[GCController class]]) {
        _session.OnControllerConnected((GCController*)note.object);
    }
}

- (void)controllerDidDisconnect:(NSNotification*)note {
    if ([note.object isKindOfClass:[GCController class]]) {
        _session.OnControllerDisconnected((GCController*)note.object);
    }
}

- (void)powerStateDidChange:(NSNotification*)note {
    (void)note;
    _session.MarkProMotionRefreshNeeded();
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
        if (!_session.Frame(self.view, link.timestamp, link)) {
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
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [_link invalidate];
    _link = nil;
    [self removeEditor];
    [self cancelTouches];
    _session.Stop();
}

- (void)willResignActive {
    _session.OnWillResignActive();
    [self suspend:YES];
}

- (void)didEnterBackground {
    _session.OnDidEnterBackground();
}

- (void)willEnterForeground {
    _session.OnWillEnterForeground();
}

- (void)didBecomeActive {
    _session.OnDidBecomeActive();
    [self suspend:NO];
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
    if (scene.activationState == UISceneActivationStateBackground) {
        [self.controller willResignActive];
        [self.controller didEnterBackground];
    } else if (scene.activationState != UISceneActivationStateForegroundActive) {
        [self.controller willResignActive];
    } else {
        [self.controller suspend:NO];
    }
}
- (void)sceneWillResignActive:(UIScene*)scene {
    (void)scene;
    [self.controller willResignActive];
}
- (void)sceneDidEnterBackground:(UIScene*)scene {
    (void)scene;
    [self.controller didEnterBackground];
}
- (void)sceneWillEnterForeground:(UIScene*)scene {
    (void)scene;
    [self.controller willEnterForeground];
}
- (void)sceneDidBecomeActive:(UIScene*)scene {
    (void)scene;
    [self.controller didBecomeActive];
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

bool nova::ios_host::RequestHapticsPulse(uint32_t slotIndex, float lowFreqMotor, float highFreqMotor,
                                         uint32_t durationMs, uint64_t expectedGeneration) noexcept {
    if (activeSession == nullptr) {
        return false;
    }
    const pal::HapticsPulseRequest req{slotIndex, lowFreqMotor, highFreqMotor, durationMs, expectedGeneration};
    return activeSession->DisplayHaptics().RequestPulse(req).IsOk();
}

void nova::ios_host::CancelAllHaptics() noexcept {
    if (activeSession != nullptr) {
        activeSession->DisplayHaptics().CancelAllHaptics();
    }
}

bool nova::ios_host::IsHapticsMuted() noexcept {
    return activeSession == nullptr || activeSession->DisplayHaptics().IsHapticsMuted();
}

uint64_t nova::ios_host::DisplayMetricsGeneration() noexcept {
    return activeSession != nullptr ? activeSession->DisplayHaptics().MetricsGeneration() : 0u;
}

uint32_t nova::ios_host::ActiveRefreshRateHz() noexcept {
    return activeSession != nullptr ? activeSession->DisplayHaptics().ActiveRefreshRateHz()
                                    : kIosStandardRefreshRateHz;
}

bool nova::ios_host::QueryDisplayHapticsDiagnostics(IosDisplayHapticsDiagnostics& outDiag) noexcept {
    if (activeSession == nullptr) {
        outDiag = {};
        return false;
    }
    outDiag = activeSession->DisplayHaptics().SnapshotDiagnostics();
    return true;
}
