#include "android_shell.hpp"
#include "host.hpp"
#include <math.h>
#include <string.h>

namespace nova::mobile {
namespace {
constexpr char kAssetTag[] = "NOVA-ANDROID-PROBE/1";
constexpr int32_t kWidth = 320;
constexpr int32_t kHeight = 192;
constexpr char kKeys[] = {'A', 'D', 'W', 'S'};

Error Failure(ErrorCode code, StringView message) {
    return {code, "AndroidShell", message};
}

Result<size_t> MemoryRead(void*, const char* name, Span<uint8_t> buffer) {
    if (strcmp(name, "probe.txt") != 0) {
        return Failure(ErrorCode::NotFound, "asset");
    }
    if (buffer.Size() < sizeof(kAssetTag) - 1) {
        return Failure(ErrorCode::BufferTooSmall, "asset");
    }
    memcpy(buffer.Data(), kAssetTag, sizeof(kAssetTag) - 1);
    return sizeof(kAssetTag) - 1;
}
} // namespace

AndroidShell::~AndroidShell() {
    Destroy();
}

Resources Resources::Embedded() { return {nullptr, MemoryRead}; }

Result<size_t> Resources::Read(AllocatorContext allocator, StringView path, Span<uint8_t> buffer) const {
    auto clean = pal::Normalize(path, allocator);
    if (!clean || clean.Value().domain != pal::Domain::Asset || clean.Value().name.View() != path ||
        !read || !buffer.Data() || !buffer.Size()) {
        return Failure(ErrorCode::InvalidArgument, "invalid asset request");
    }
    const char* normalized = clean.Value().name.TryCStr();
    if (!normalized || clean.Value().name.View().Size() <= 6 || memcmp(normalized, "res://", 6) != 0) {
        return Failure(ErrorCode::InvalidArgument, "invalid asset request");
    }
    auto count = read(context, normalized + 6, buffer);
    if (count && count.Value() > buffer.Size()) {
        return Failure(ErrorCode::BufferTooSmall, "short asset buffer");
    }
    return count;
}

Result<void> Resources::VerifyAssets(AllocatorContext allocator) const {
    uint8_t data[64];
    auto size = Read(allocator, "res://probe.txt", {data, sizeof(data)});
    if (!size) {
        return size.GetError();
    }
    if (size.Value() != sizeof(kAssetTag) - 1 || memcmp(data, kAssetTag, size.Value())) {
        return Failure(ErrorCode::IncompatibleContent, "APK probe tag mismatch");
    }
    return {};
}

Result<void> AndroidShell::Create() {
    if (m_phase != Phase::New) {
        return Failure(ErrorCode::InvalidState, "create");
    }
    if (!m_allocator.IsValid()) {
        return Failure(ErrorCode::InvalidArgument, "allocator");
    }
    camera::ScreenAdapterConfig config{};
    config.designWidth = kWidth;
    config.designHeight = kHeight;
    config.scaleMode = camera::ScaleMode::Letterbox;
    config.maxDpr = 16;
    if (!m_screen.Configure(config)) {
        return Failure(ErrorCode::InvalidState, "screen");
    }

    rhi::gles3::Gles3DeviceDesc glesDesc{};
    glesDesc.nativeWindow = nullptr;
    glesDesc.width = kWidth;
    glesDesc.height = kHeight;
    glesDesc.depth = false;
    glesDesc.stencil = false;
#if defined(__ANDROID__)
    glesDesc.enableMockDriverForTests = false;
#else
    glesDesc.enableMockDriverForTests = true;
#endif
    auto glesRes = rhi::gles3::Gles3Device::Create(m_allocator, glesDesc);
    if (glesRes) {
        m_gles3Device = std::move(glesRes.Value());
        if (m_gles3Device->SuspendSurface()) {
            ++m_gles3SuspendCount;
        }
    } else {
#if !defined(__ANDROID__)
        return glesRes.GetError();
#endif
    }

    m_phase = Phase::Created;
    Sync();
    return {};
}

bool AndroidShell::Start() {
    if (m_phase != Phase::Created && m_phase != Phase::Stopped) {
        return false;
    }
    m_phase = Phase::Started;
    return true;
}

bool AndroidShell::Resume() {
    if (m_phase != Phase::Started && m_phase != Phase::Paused) {
        return false;
    }
    m_phase = Phase::Resumed;
    Sync();
    return true;
}

bool AndroidShell::Pause() {
    if (m_phase != Phase::Resumed) {
        return false;
    }
    ++m_pauseCount;
    m_phase = Phase::Paused;
    Sync();
    return true;
}

bool AndroidShell::Stop() {
    if (m_phase != Phase::Paused && m_phase != Phase::Started) {
        return false;
    }
    ++m_stopCount;
    m_phase = Phase::Stopped;
    Sync();
    return true;
}

void AndroidShell::Destroy() {
    if (m_phase == Phase::Destroyed) {
        return;
    }
    LoseSurface();
    m_gles3Device.Reset();
    m_phase = Phase::Destroyed;
}

bool AndroidShell::Running() const {
    return m_phase == Phase::Resumed && m_focus && m_surface;
}

void AndroidShell::Sync() {
    const bool running = Running();
    if (!running) {
        if (m_pointer != -1 || m_touch != 0 || m_keys != 0) {
            ++m_pressCancelCount;
        }
        m_pointer = -1;
        m_keys = m_touch = 0;
        m_probe.moveX = m_probe.moveY = 0;
        m_probe.pressed = false;
        m_clock = false;
        m_remainder = 0;
    } else if (!m_wasRunning) {
        ++m_resumeEpoch;
        m_postResumeTouchDownCount = 0;
    }
    m_wasRunning = running;
}

void AndroidShell::WindowFocus(bool focused) {
    if (m_phase == Phase::Destroyed) {
        m_focus = false;
        return;
    }
    m_focus = focused;
    Sync();
}

bool AndroidShell::SetSurface(uint32_t width, uint32_t height, float density) {
    if (m_phase == Phase::New || m_phase == Phase::Destroyed || !width || !height ||
        width > kMaxSurfaceDimension || height > kMaxSurfaceDimension ||
        !isfinite(density) || !(density >= kMinSurfaceDensity && density <= kMaxSurfaceDensity)) {
        return false;
    }
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = uint32_t(width / density + 0.5f);
    metrics.logicalHeight = uint32_t(height / density + 0.5f);
    metrics.physicalWidth = width;
    metrics.physicalHeight = height;
    metrics.rawDpr = density;
    if (!metrics.logicalWidth || !metrics.logicalHeight || !m_screen.CommitMetrics(metrics)) {
        return false;
    }
    if (m_surface) {
        // A rotated or resized surface must not inherit a captured gesture or stale clock delta.
        if (m_pointer != -1 || m_touch != 0 || m_keys != 0) {
            ++m_pressCancelCount;
        }
        m_pointer = -1;
        m_keys = m_touch = 0;
        m_probe.moveX = m_probe.moveY = 0;
        m_probe.pressed = false;
        m_clock = false;
        m_remainder = 0;
        TrimMemory();
        if (m_gles3Device) {
            if (!m_gles3Device->ResizeSurface(width, height)) {
                LoseSurface();
                return false;
            }
            ++m_gles3ResizeCount;
        }
        ++m_surfaceAttachCount;
        Sync();
        return m_surface;
    }
    if (m_gles3Device) {
        if (m_gles3Device->GetContextInfo().surfaceSuspended) {
            if (!m_gles3Device->ResumeSurface(nullptr, width, height)) {
                return false;
            }
            ++m_gles3ResumeCount;
        } else {
            if (!m_gles3Device->ResizeSurface(width, height)) {
                return false;
            }
            ++m_gles3ResizeCount;
        }
    }
    m_surface = true;
    ++m_surfaceAttachCount;
    Sync();
    return m_surface;
}

void AndroidShell::LoseSurface() {
    if (m_surface) {
        ++m_surfaceDetachCount;
    }
    m_surface = false;
    if (m_gles3Device && !m_gles3Device->GetContextInfo().surfaceSuspended) {
        if (m_gles3Device->SuspendSurface()) {
            ++m_gles3SuspendCount;
        }
    }
    Sync();
    TrimMemory();
}

void AndroidShell::TrimMemory() {
    m_graphics = render::Graphics2D{};
}

Gles3LifecycleMetrics AndroidShell::Gles3Status() const {
    Gles3LifecycleMetrics out{};
    out.suspendCount = m_gles3SuspendCount;
    out.resumeCount = m_gles3ResumeCount;
    out.resizeCount = m_gles3ResizeCount;
    if (m_gles3Device) {
        const auto& info = m_gles3Device->GetContextInfo();
        out.initialized = m_gles3Device->IsInitialized();
        out.isRealAndroidEgl = info.isRealAndroidEgl;
        out.surfaceSuspended = info.surfaceSuspended;
        out.contextGeneration = info.contextGeneration;
        out.surfaceWidth = info.surfaceWidth;
        out.surfaceHeight = info.surfaceHeight;
    }
    return out;
}

InputLifecycleMetrics AndroidShell::InputStatus() const {
    InputLifecycleMetrics out{};
    out.resumeEpoch = m_resumeEpoch;
    out.touchDownCount = m_touchDownCount;
    out.touchUpCount = m_touchUpCount;
    out.pressCancelCount = m_pressCancelCount;
    out.rejectedStaleTouchCount = m_rejectedStaleTouchCount;
    out.postResumeTouchDownCount = m_postResumeTouchDownCount;
    out.pauseCount = m_pauseCount;
    out.stopCount = m_stopCount;
    out.surfaceAttachCount = m_surfaceAttachCount;
    out.surfaceDetachCount = m_surfaceDetachCount;
    return out;
}

bool AndroidShell::Key(uint32_t key, bool down) {
    if (!Running()) {
        return false;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if (key == uint32_t(kKeys[i])) {
            const uint32_t bit = 1u << i;
            m_keys = down ? m_keys | bit : m_keys & ~bit;
            return true;
        }
    }
    return false;
}

bool AndroidShell::Touch(Pointer event, int32_t id, float x, float y) {
    if (event != Pointer::Down && event != Pointer::Move && event != Pointer::Up &&
        event != Pointer::Cancel) {
        return false;
    }
    if (!Running() || id < 0 || (event != Pointer::Down && m_pointer != id) ||
        (event == Pointer::Down && m_pointer != -1)) {
        if (event == Pointer::Up || event == Pointer::Move || event == Pointer::Cancel) {
            ++m_rejectedStaleTouchCount;
        }
        return false;
    }
    if (event == Pointer::Up || event == Pointer::Cancel) {
        m_pointer = -1;
        m_touch = 0;
        if (event == Pointer::Cancel) {
            ++m_pressCancelCount;
        } else {
            ++m_touchUpCount;
        }
        return true;
    }
    if (!isfinite(x) || !isfinite(y)) {
        return false;
    }
    const auto& s = m_screen.CommittedMetrics();
    if (s.physicalWidth == 0u || s.physicalHeight == 0u) {
        return false;
    }
    const float logicalX = static_cast<float>(static_cast<double>(x) * static_cast<double>(s.logicalWidth) /
                                              static_cast<double>(s.physicalWidth));
    const float logicalY = static_cast<float>(static_cast<double>(y) * static_cast<double>(s.logicalHeight) /
                                              static_cast<double>(s.physicalHeight));
    const auto point = m_screen.HostToDesign({logicalX, logicalY});
    if (!point.IsInside()) {
        if (event == Pointer::Move && point.status == camera::HostToDesignStatus::OutsideViewport) {
            m_touch = 0;
            return true;
        }
        return false;
    }
    if (event == Pointer::Down) {
        ++m_touchDownCount;
        ++m_postResumeTouchDownCount;
    }
    m_pointer = id;
    const float dx = point.designPos.x - m_probe.x;
    const float dy = point.designPos.y - m_probe.y;
    m_touch = (dx < -6 ? 1u : dx > 6 ? 2u : 0u) | (dy < -6 ? 4u : dy > 6 ? 8u : 0u);
    return true;
}

bool AndroidShell::Restart() {
    if (!Running()) {
        return false;
    }
    m_probe = ProbeState{0, m_probe.resets + 1};
    m_pointer = -1;
    m_keys = m_touch = 0;
    m_clock = false;
    m_remainder = 0;
    return true;
}

void AndroidShell::Step() {
    const uint32_t mask = m_keys | m_touch;
    m_probe.moveX = int32_t((mask >> 1) & 1u) - int32_t(mask & 1u);
    m_probe.moveY = int32_t((mask >> 3) & 1u) - int32_t((mask >> 2) & 1u);
    m_probe.pressed = m_pointer >= 0;
    ++m_probe.tick;
    m_probe.phase += m_probe.pressed ? 5 : 1;
    auto advance = [](int32_t pos, int32_t direction, int32_t limit) {
        const int32_t next = pos + 8 * direction;
        return next < 4 ? 4 : next > limit - 4 ? limit - 4 : next;
    };
    const auto x = advance(m_probe.x, m_probe.moveX, kWidth);
    const auto y = advance(m_probe.y, m_probe.moveY, kHeight);
    if (m_probe.x != x || m_probe.y != y) {
        ++m_probe.motionSteps;
    }
    m_probe.x = x;
    m_probe.y = y;
}

bool AndroidShell::DrawStars() {
    m_graphics.BeginFrame();
    m_graphics.SetActiveCanvas(1, 0, 1, 1);
    if (!m_graphics.DrawRect({{0, 0}, {kWidth, kHeight}}, 0xFF211109u)) {
        return false;
    }
    const Vec2 focus{float(m_probe.x), float(m_probe.y)};
    // Integer phases keep the probe reproducible after frame skips and surface resets.
    for (uint32_t i = 0; i < 24; ++i) {
        const float distance = float((m_probe.phase + i * 37u) % 128u) / 128.0f;
        const float x = focus.x + (float(i * 97u % kWidth) - focus.x) * distance;
        const float y = focus.y + (float(i * 53u % kHeight) - focus.y) * distance;
        const float radius = 0.5f + distance * (m_probe.pressed ? 2.0f : 1.0f);
        if (!m_graphics.DrawRect({{x - radius, y - radius}, {2 * radius, 2 * radius}}, 0xFFFFE4BCu)) {
            return false;
        }
    }
    return bool(m_graphics.DrawRect({{focus.x - 3, focus.y - 3}, {6, 6}},
                                    m_probe.pressed ? 0xFF5DA8FFu : 0xFFC4FF63u));
}

bool AndroidShell::Frame(uint64_t frameNs) {
    if (!Running() || (m_clock && frameNs < m_lastNs)) {
        return false;
    }
    if (!m_graphics.IsInitialized() && !m_graphics.Initialize(m_allocator, 32, 32, 32)) {
        return false;
    }
    // Preserve unpaid fixed steps across display frames. Suspension resets the clock.
    if (m_clock) {
        const uint64_t elapsed = frameNs - m_lastNs;
        if (elapsed > (UINT64_MAX - m_remainder) / 60) {
            return false;
        }
        m_remainder += elapsed * 60;
    }
    m_clock = true;
    m_lastNs = frameNs;
    const uint64_t pending = m_remainder / 1000000000;
    const uint32_t steps = pending > 8 ? 8 : uint32_t(pending);
    for (uint32_t i = 0; i < steps; ++i) {
        Step();
    }
    m_remainder -= uint64_t(steps) * 1000000000;
    return DrawStars();
}
} // namespace nova::mobile
