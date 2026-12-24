#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "camera2d_controller.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "screen_adapter.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"

namespace nova::camera {

// Explicit sample selection for coordinate queries (docs/camera.md §2).
enum class CameraSample : uint8_t {
    FixedTick,
    InterpolatedVisual,
};

// Authoritative 2D camera state (CAM-03).
struct Camera2DState {
    Vec2 position{};            // World-space center of the camera (+Y down)
    float rotation = 0.0f;      // Radians
    float zoom = 1.0f;          // Must be finite and > 0; zoom > 1 zooms in
    float nearZ = -1000.0f;
    float farZ = 1000.0f;
    bool pixelSnap = false;     // Applies ONLY to visual matrix; never mutates authoritative position
    bool clampToBounds = false; // Auto-centers when worldBounds is smaller than visible view
    Rect2 worldBounds{};
    float pixelsPerUnit = 0.0f; // Optional pixel-art grid density (> 0 snaps to 1/pixelsPerUnit; 0 = physical framebuffer grid)
};

// Precomputed 2D forward and inverse coordinate matrices (CAM-03).
struct ViewProj2D {
    Mat3 worldToCanvas = Mat3::Identity();
    Mat3 canvasToWorld = Mat3::Identity();
    Mat3 worldToScreen = Mat3::Identity();
    Mat3 screenToWorld = Mat3::Identity();
    Mat3 worldToNdc = Mat3::Identity();
    bool valid = false;
};

struct ProjectedPoint2D {
    Vec2 screenLogicalPos{};
    Vec2 designCanvasPos{};
    bool insideViewport = false;
};

// Version token pinning picking/projection queries to a specific immutable snapshot.
struct SnapshotToken {
    uint16_t viewportId = 0;
    uint64_t metricsRevision = 0;
    uint64_t cameraGeneration = 0;

    [[nodiscard]] constexpr bool operator==(const SnapshotToken& other) const noexcept {
        return viewportId == other.viewportId && metricsRevision == other.metricsRevision &&
               cameraGeneration == other.cameraGeneration;
    }
    [[nodiscard]] constexpr bool operator!=(const SnapshotToken& other) const noexcept { return !(*this == other); }
};

// Immutable per-viewport camera snapshot (CAM-04).
struct Camera2DSnapshot {
    uint16_t viewportId = 0;
    uint64_t metricsRevision = 0;
    uint64_t cameraGeneration = 0;
    uint64_t tickIndex = 0;
    float interpolationAlpha = 1.0f;

    ScreenLayout layout{};
    Camera2DState fixedState{};  // Authoritative FixedTick state (unpolluted by shake/pixelSnap)
    Camera2DState visualState{}; // Interpolated + visual shake state
    ViewProj2D fixedViewProj{};  // World <-> Screen for FixedTick sample
    ViewProj2D visualViewProj{}; // World <-> Screen for InterpolatedVisual sample (includes pixelSnap)
    Shake2DSample shake{};
    bool valid = false;

    [[nodiscard]] constexpr SnapshotToken Token() const noexcept {
        return SnapshotToken{viewportId, metricsRevision, cameraGeneration};
    }
};

// Stateless 2D camera validation, bounds clamping, pixel-grid snapping, matrix construction and picking (CAM-03).
[[nodiscard]] Result<void> ValidateCamera2DState(const Camera2DState& state) noexcept;
[[nodiscard]] Vec2 ClampCameraPositionToBounds(Vec2 position, float rotation, float zoom, Vec2 logicalCanvasSize,
                                               const Rect2& worldBounds) noexcept;
[[nodiscard]] Result<Vec2> SnapPositionToPixelGrid(Vec2 position, float pixelsPerUnit,
                                                   float rotationRadians = 0.0f) noexcept;
[[nodiscard]] Result<ViewProj2D> BuildViewProj2D(const ScreenLayout& layout, const Camera2DState& state,
                                                 bool applyVisualPixelSnap) noexcept;
// Target pixels are already physical. Use the same checked projection for drawing and picking.
// Empty viewports are clear-only and must not publish a camera inverse.
[[nodiscard]] Result<ViewProj2D> BuildTargetViewProj2D(const PixelRect& viewport,
                                                       const Camera2DState& state) noexcept;
[[nodiscard]] Result<Vec2> TransformScreenToWorld(const ViewProj2D& viewProj, const ScreenLayout& layout,
                                                  Vec2 screenLogicalPos, float edgeTolerance = 0.0f) noexcept;
[[nodiscard]] Result<ProjectedPoint2D> TransformWorldToScreen(const ViewProj2D& viewProj, const ScreenLayout& layout,
                                                              Vec2 worldPos, float edgeTolerance = 0.0f) noexcept;

// Multi-viewport 2D camera system maintaining double-buffered immutable snapshots
// with monotonic (metricsRevision, cameraGeneration) guards (CAM-04, CAM-05).
class Camera2DSystem {
public:
    static constexpr size_t kMaxViewports = 8;

    Camera2DSystem() noexcept = default;

    // Viewport lifecycle.
    [[nodiscard]] Result<void> RegisterViewport(uint16_t viewportId, const ScreenAdapterConfig& config,
                                                const NormalizedViewport& normalizedViewport = NormalizedViewport{}) noexcept;
    [[nodiscard]] Result<void> UnregisterViewport(uint16_t viewportId) noexcept;
    [[nodiscard]] bool HasViewport(uint16_t viewportId) const noexcept;
    [[nodiscard]] uint32_t ActiveViewportCount() const noexcept;

    // Screen adaptation transactions (atomic per metricsRevision).
    [[nodiscard]] Result<void> CommitViewport(uint16_t viewportId, const SurfaceMetrics& metrics,
                                              const ScreenAdapterConfig& config,
                                              const NormalizedViewport& viewport) noexcept;
    [[nodiscard]] Result<void> CommitSurfaceMetrics(uint16_t viewportId, const SurfaceMetrics& metrics) noexcept;
    [[nodiscard]] Result<void> UpdateAdapterConfig(uint16_t viewportId, const ScreenAdapterConfig& config) noexcept;
    [[nodiscard]] Result<void> SetNormalizedViewport(uint16_t viewportId, const NormalizedViewport& viewport) noexcept;

    // Camera state updates and switching.
    [[nodiscard]] Result<void> SetCameraState(uint16_t viewportId, const Camera2DState& state) noexcept;
    [[nodiscard]] Result<void> SwitchCamera(uint16_t viewportId, const Camera2DState& newState) noexcept;
    [[nodiscard]] Result<void> StepFixedTick(uint16_t viewportId, const Camera2DState& nextFixedState) noexcept;
    [[nodiscard]] Result<void> StepVisualFrame(uint16_t viewportId, float alpha, float visualDtSeconds) noexcept;

    // Integrated follow + trauma shake controller, bounds & pixel-snap controls per viewport (CAM-05).
    [[nodiscard]] Result<void> ConfigureController(uint16_t viewportId, const Follow2DConfig& followConfig,
                                                   const Shake2DConfig& shakeConfig) noexcept;
    [[nodiscard]] Result<void> SetFollowConfig(uint16_t viewportId, const Follow2DConfig& followConfig) noexcept;
    [[nodiscard]] Result<void> SetShakeConfig(uint16_t viewportId, const Shake2DConfig& shakeConfig) noexcept;
    [[nodiscard]] Result<void> SetFollowTarget(uint16_t viewportId, Vec2 targetWorldPos,
                                               Vec2 targetVelocity = Vec2{}) noexcept;
    [[nodiscard]] Result<void> TeleportCamera(uint16_t viewportId, Vec2 worldPos) noexcept;
    [[nodiscard]] Result<void> AddTrauma(uint16_t viewportId, float traumaDelta, uint32_t seed = 0u) noexcept;
    [[nodiscard]] Result<void> AddShakeImpulse(uint16_t viewportId, float traumaDelta, uint32_t seed = 0u) noexcept;
    [[nodiscard]] Result<void> ResetShake(uint16_t viewportId, uint32_t seed = 1u) noexcept;
    [[nodiscard]] Result<void> SetReducedMotion(uint16_t viewportId, bool enabled) noexcept;
    [[nodiscard]] Result<void> SetWorldBounds(uint16_t viewportId, const Rect2& worldBounds,
                                              bool enabled = true) noexcept;
    [[nodiscard]] Result<void> SetPixelSnap(uint16_t viewportId, bool enabled, float pixelsPerUnit = 0.0f) noexcept;
    [[nodiscard]] Result<void> StepControllerFixedTick(uint16_t viewportId, float fixedDtSeconds) noexcept;

    // Immutable snapshot queries (double-buffered front snapshot).
    [[nodiscard]] Result<Camera2DSnapshot> GetSnapshot(uint16_t viewportId) const noexcept;
    [[nodiscard]] Result<SnapshotToken> GetSnapshotToken(uint16_t viewportId) const noexcept;
    // Owner thread only. Borrow for this synchronous read, never across a mutation,
    // frame or job boundary. Copy GetSnapshot() or CameraView2D for deferred work.
    [[nodiscard]] const Camera2DSnapshot* TryPeekPublishedSnapshot(uint16_t viewportId) const noexcept;

    // Generation- and revision-verified picking/projection (CAM-04).
    // Mismatched metricsRevision returns ErrorCode::VersionMismatch;
    // mismatched cameraGeneration returns ErrorCode::StaleLease.
    [[nodiscard]] Result<Vec2> ScreenToWorld2D(uint16_t viewportId, Vec2 screenLogicalPos, CameraSample sample,
                                               uint64_t expectedMetricsRevision,
                                               uint64_t expectedCameraGeneration) const noexcept;
    [[nodiscard]] Result<Vec2> ScreenToWorld2D(const SnapshotToken& token, Vec2 screenLogicalPos,
                                               CameraSample sample) const noexcept;
    [[nodiscard]] Result<ProjectedPoint2D> WorldToScreen2D(uint16_t viewportId, Vec2 worldPos, CameraSample sample,
                                                           uint64_t expectedMetricsRevision,
                                                           uint64_t expectedCameraGeneration) const noexcept;
    [[nodiscard]] Result<ProjectedPoint2D> WorldToScreen2D(const SnapshotToken& token, Vec2 worldPos,
                                                           CameraSample sample) const noexcept;

private:
    struct ViewportSlot {
        bool occupied = false;
        uint16_t viewportId = 0;
        ScreenAdapter adapter{};
        Camera2DController controller{};
        Camera2DState previousFixedState{};
        Camera2DState currentFixedState{};
        bool hasCameraHistory = false;
        float lastVisualAlpha = 1.0f;
        uint64_t cameraGeneration = 0;
        uint64_t tickIndex = 0;
        FixedArray<Camera2DSnapshot, 2> buffers{};
        uint8_t publishedIndex = 0;
    };

    [[nodiscard]] ViewportSlot* FindSlot(uint16_t viewportId) noexcept;
    [[nodiscard]] const ViewportSlot* FindSlot(uint16_t viewportId) const noexcept;
    [[nodiscard]] Result<void> PublishSnapshot(ViewportSlot& slot, float visualAlpha, bool bumpGeneration) noexcept;

    FixedArray<ViewportSlot, kMaxViewports> m_slots{};
};

// Owned job input. Consumers must additionally validate the scene transform version.
struct CameraView2D {
    SnapshotToken token{};
    CameraSample sample = CameraSample::FixedTick;
    ViewProj2D projection{};
    FixedArray<Vec2, 4> worldCorners{};
    Rect2 worldBounds{};
};

// Caller-owned per viewport, scoped to one system lifetime. Never caches a slot address.
// Resolve revalidates publication even on hits. An unpublished viewport cannot serve a cached view.
class CameraViewCache2D {
public:
    explicit CameraViewCache2D(Camera2DSystem& system) noexcept : m_system(system) {}
    [[nodiscard]] Result<CameraView2D> Resolve(const SnapshotToken& token, CameraSample sample) noexcept;

private:
    const Camera2DSystem& m_system;
    FixedArray<CameraView2D, 2> m_views{};
};

} // namespace nova::camera
