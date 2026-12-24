#pragma once

#include "graphics2d.hpp"
#include "screen_adapter.hpp"
#include "gles3_device.hpp"

namespace nova::mobile {

// The callback receives a validated, NUL-terminated asset name relative to the APK assets root.
// On Android reads run on the startup worker, never inside the frame loop.
struct Resources {
    void* context = nullptr;
    Result<size_t> (*read)(void*, const char*, Span<uint8_t>) = nullptr;
    [[nodiscard]] Result<size_t> Read(AllocatorContext allocator, StringView path, Span<uint8_t> buffer) const;
    [[nodiscard]] Result<void> VerifyAssets(AllocatorContext allocator) const;
    static Resources Embedded();
};

enum class Phase : uint8_t { New, Created, Started, Resumed, Paused, Stopped, Destroyed };
enum class Pointer : uint8_t { Down, Move, Up, Cancel };

struct Gles3LifecycleMetrics {
    bool initialized = false;
    bool isRealAndroidEgl = false;
    bool surfaceSuspended = true;
    uint32_t contextGeneration = 0;
    uint32_t surfaceWidth = 0;
    uint32_t surfaceHeight = 0;
    uint32_t suspendCount = 0;
    uint32_t resumeCount = 0;
    uint32_t resizeCount = 0;
};

struct InputLifecycleMetrics {
    uint32_t resumeEpoch = 0;
    uint32_t touchDownCount = 0;
    uint32_t touchUpCount = 0;
    uint32_t pressCancelCount = 0;
    uint32_t rejectedStaleTouchCount = 0;
    uint32_t postResumeTouchDownCount = 0;
    uint32_t pauseCount = 0;
    uint32_t stopCount = 0;
    uint32_t surfaceAttachCount = 0;
    uint32_t surfaceDetachCount = 0;
};

// Standalone procedural star-field probe. No game project is linked into the APK.
struct ProbeState {
    uint64_t tick = 0;
    uint32_t resets = 0;
    uint32_t motionSteps = 0;
    uint32_t phase = 0;
    int32_t x = 160;
    int32_t y = 96;
    int32_t moveX = 0;
    int32_t moveY = 0;
    bool pressed = false;
};

// Owner thread only. Instances are borrowed until the next mutation.
class AndroidShell {
public:
    static constexpr uint32_t kMaxSurfaceDimension = 32768u;
    static constexpr float kMinSurfaceDensity = 0.5f;
    static constexpr float kMaxSurfaceDensity = 16.0f;
    static constexpr uint32_t kMaxStepsPerFrame = 8u;

    explicit AndroidShell(AllocatorContext allocator) : m_allocator(allocator) {}
    ~AndroidShell();
    AndroidShell(const AndroidShell&) = delete;
    AndroidShell& operator=(const AndroidShell&) = delete;
    AndroidShell(AndroidShell&&) = delete;
    AndroidShell& operator=(AndroidShell&&) = delete;

    [[nodiscard]] Result<void> Create();
    [[nodiscard]] bool Start();
    [[nodiscard]] bool Resume();
    [[nodiscard]] bool Pause();
    [[nodiscard]] bool Stop();
    void Destroy();
    [[nodiscard]] bool SetSurface(uint32_t width, uint32_t height, float density);
    void LoseSurface();
    void WindowFocus(bool focused);
    void TrimMemory();
    [[nodiscard]] bool Key(uint32_t key, bool down);
    [[nodiscard]] bool Touch(Pointer event, int32_t id, float x, float y);
    [[nodiscard]] bool Restart();
    [[nodiscard]] bool Frame(uint64_t frameNs);
    [[nodiscard]] bool Running() const;
    Phase State() const { return m_phase; }
    const ProbeState& Probe() const { return m_probe; }
    camera::PixelRect Viewport() const { return m_screen.Layout().framebufferRect; }
    Span<const render::Instance2D> Instances() const { return m_graphics.Instances(); }
    bool HasFrameStorage() const { return m_graphics.IsInitialized(); }

    [[nodiscard]] Gles3LifecycleMetrics Gles3Status() const;
    [[nodiscard]] InputLifecycleMetrics InputStatus() const;
    [[nodiscard]] const rhi::gles3::Gles3Device* Gles3() const { return m_gles3Device.Get(); }

private:
    void Sync();
    void Step();
    [[nodiscard]] bool DrawStars();

    AllocatorContext m_allocator;
    Unique<rhi::gles3::Gles3Device> m_gles3Device;
    ProbeState m_probe;
    camera::ScreenAdapter m_screen;
    render::Graphics2D m_graphics;
    Phase m_phase = Phase::New;
    bool m_surface = false;
    bool m_focus = false;
    bool m_clock = false;
    bool m_wasRunning = false;
    uint32_t m_gles3SuspendCount = 0;
    uint32_t m_gles3ResumeCount = 0;
    uint32_t m_gles3ResizeCount = 0;
    uint32_t m_resumeEpoch = 0;
    uint32_t m_touchDownCount = 0;
    uint32_t m_touchUpCount = 0;
    uint32_t m_pressCancelCount = 0;
    uint32_t m_rejectedStaleTouchCount = 0;
    uint32_t m_postResumeTouchDownCount = 0;
    uint32_t m_pauseCount = 0;
    uint32_t m_stopCount = 0;
    uint32_t m_surfaceAttachCount = 0;
    uint32_t m_surfaceDetachCount = 0;
    uint64_t m_lastNs = 0;
    uint64_t m_remainder = 0;
    int32_t m_pointer = -1;
    uint32_t m_keys = 0;
    uint32_t m_touch = 0;
};
} // namespace nova::mobile
