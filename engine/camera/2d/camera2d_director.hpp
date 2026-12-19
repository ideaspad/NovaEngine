#pragma once

#include <cstddef>
#include <cstdint>

#include "camera2d_controller.hpp"
#include "camera2d_system.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "screen_adapter.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::camera {

// Explicit viewport output kind (camera-target.md §1, §4).
// Unspecified MUST be rejected at assembly/registration; no implicit fullscreen fallback.
enum class ViewportOutputKind : uint8_t {
    Unspecified = 0,
    Surface = 1,
    RenderTexture = 2,
};

// Explicit camera follow mode (camera-target.md §2.1).
enum class CameraFollowMode : uint8_t {
    Static = 0,
    SingleTarget = 1,
    TargetGroup = 2,
};

// Easing curve for interruptible virtual camera transitions (camera-target.md §2.3).
enum class CameraEaseCurve : uint8_t {
    Linear = 0,
    SmoothStep = 1,
    EaseInQuad = 2,
    EaseOutQuad = 3,
    EaseInOutQuad = 4,
    EaseInOutCubic = 5,
};

// Reason why a TargetGroup framing could not fully enclose all active members.
enum class FramingClipReason : uint8_t {
    None = 0,
    MinZoomReached = 1,
    WorldBoundsConstrained = 2,
    Both = 3,
};

// Logical reference to an offscreen RenderTexture output target (value-only, zero RHI pointers).
struct ViewportTargetRef {
    uint64_t worldKey = 0;
    uint32_t slot = 0;
    uint32_t generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return worldKey != 0u && slot != 0u && generation != 0u && width > 0u && height > 0u;
    }
};

// Explicit viewport declaration (camera-target.md §1, §2.1).
struct ViewportOutputDecl {
    static constexpr uint32_t kCurrentSchemaVersion = 1u;

    uint32_t schemaVersion = 0u;
    uint16_t viewportId = 0u;
    bool enabled = true;
    int32_t outputOrder = 0;
    uint32_t visibleLayerMask = 0xFFFFFFFFu;
    ViewportOutputKind outputKind = ViewportOutputKind::Unspecified;
    NormalizedViewport normalizedViewport{};
    ScreenAdapterConfig adapterConfig{};
    ViewportTargetRef renderTarget{};
};

// One member of a TargetGroup framing calculation (camera-target.md §2.1, §2.2).
struct TargetGroupMember {
    uint64_t memberId = 0;
    Vec2 worldPosition{};
    Vec2 worldVelocity{};
    float radius = 0.0f;
    float weight = 1.0f;
    bool enabled = true;
};

// TargetGroup framing limits and margins (camera-target.md §2.1, §2.2).
struct TargetGroupConfig {
    float paddingX = 0.0f;
    float paddingY = 0.0f;
    float minZoom = 0.25f;
    float maxZoom = 4.0f;
    float defaultZoom = 1.0f;
};

// Diagnostics reported when a TargetGroup cannot keep all active members inside frame.
struct FramingClipDiagnostic {
    static constexpr size_t kMaxRecordedMembers = 16;

    bool clipped = false;
    bool clippedX = false;
    bool clippedY = false;
    FramingClipReason reason = FramingClipReason::None;
    FixedArray<uint64_t, kMaxRecordedMembers> outOfFrameMemberIds{};
    uint32_t outOfFrameCount = 0;
    FixedArray<uint64_t, kMaxRecordedMembers> excludedMemberIds{};
    uint32_t excludedCount = 0;
};

// Result of evaluating TargetGroup framing before damping.
struct TargetGroupFrameResult {
    Vec2 center{};
    Vec2 velocity{};
    float zoom = 1.0f;
    Vec2 halfExtents{};
    uint32_t activeMemberCount = 0;
    uint64_t membershipHash = 0;
    FramingClipDiagnostic diagnostic{};
};

// Virtual camera definition registered inside a viewport stack (camera-target.md §2.1).
struct VirtualCamera2DDesc {
    uint32_t cameraId = 0;
    bool enabled = true;
    int32_t priority = 0;
    Camera2DState initialState{};
    CameraFollowMode followMode = CameraFollowMode::Static;
    Follow2DConfig followConfig{};
    TargetGroupConfig targetGroupConfig{};
    Vec2 targetAnchorOffset{};
};

// Transition blend parameters (camera-target.md §2.3).
struct CameraBlendConfig {
    float durationSeconds = 0.0f;
    CameraEaseCurve curve = CameraEaseCurve::Linear;
};

// Embedded RenderTexture box in UI/RmlUi space for hit-test unprojection (camera-target.md §2.4).
struct EmbeddedTextureHitBox {
    Rect2 contentBoxLogical{};
    Rect2 clipRectLogical{};
    bool hasClipRect = false;
    Transform2D boxToHostTransform = Transform2D::Identity();
    Extent2U sourceTextureSize{};
    Rect2 displayUvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    bool preserveAspectFit = false;
    bool decorativeOnly = false;
    uint64_t expectedTargetContentVersion = 0;
    uint64_t expectedBoxRevision = 0;
};

// Result of unprojecting a UI/host pointer through an embedded RenderTexture into world space.
struct EmbeddedTextureHitResult {
    bool hit = false;
    Vec2 normalizedUv{};
    Vec2 sourceTexturePixelPos{};
    Vec2 worldPos{};
    ErrorCode rejectReason = ErrorCode::Ok;
};

// Snapshot published by Camera2DDirector for one viewport (extends Camera2DSnapshot with
// active camera ID, blend progress, framing diagnostics, and explicit output metadata).
struct DirectorViewportSnapshot {
    Camera2DSnapshot camera{};
    ViewportOutputKind outputKind = ViewportOutputKind::Unspecified;
    ViewportTargetRef renderTarget{};
    uint32_t visibleLayerMask = 0;
    int32_t outputOrder = 0;
    bool viewportEnabled = false;
    uint32_t activeCameraId = 0;
    uint64_t presentationStepSeq = 0;
    bool blendActive = false;
    float blendWeight = 1.0f;
    FramingClipDiagnostic framingDiagnostic{};
};

// Pure helpers (stateless, deterministic).
[[nodiscard]] float EvaluateCameraEaseCurve(CameraEaseCurve curve, float t) noexcept;
[[nodiscard]] Result<void> ValidateViewportOutputDecl(const ViewportOutputDecl& decl) noexcept;
[[nodiscard]] Result<void> ValidateTargetGroupConfig(const TargetGroupConfig& config) noexcept;
[[nodiscard]] Result<void> ValidateVirtualCamera2DDesc(const VirtualCamera2DDesc& desc) noexcept;
[[nodiscard]] Result<void> ValidateCameraBlendConfig(const CameraBlendConfig& config) noexcept;

// Computes TargetGroup weighted center, velocity, local-axis projected half extents,
// and clamped zoom for a design canvas W x H (camera-target.md §2.2).
[[nodiscard]] Result<TargetGroupFrameResult> SolveTargetGroupFraming(Span<const TargetGroupMember> members,
                                                                     const TargetGroupConfig& config,
                                                                     Vec2 designCanvasSize,
                                                                     float cameraRotation,
                                                                     Vec2 fallbackCenter,
                                                                     float fallbackZoom) noexcept;

// Post-damping / post-bounds-clamp coverage check: recomputes max local projection
// from the final center, shrinks zoom at most once if needed, re-clamps bounds,
// and reports any remaining out-of-frame members without iterating (camera-target.md §2.2).
[[nodiscard]] Result<void> VerifyAndRefineTargetGroupCoverage(Span<const TargetGroupMember> members,
                                                              const TargetGroupConfig& config,
                                                              Vec2 designCanvasSize,
                                                              const Camera2DState& currentState,
                                                              Camera2DState& outRefinedState,
                                                              FramingClipDiagnostic& outDiagnostic) noexcept;

// Builds a ViewProj2D projecting over the full pixel extent [0, W) x [0, H) of an
// offscreen RenderTexture without inheriting host screen offset or DPR (camera-target.md §4).
[[nodiscard]] Result<ViewProj2D> BuildRenderTextureViewProj2D(Extent2U textureExtent,
                                                              const Camera2DState& state,
                                                              bool applyVisualPixelSnap) noexcept;

// Inverse-transforms a host/UI pointer through an embedded RenderTexture box (e.g., RmlUi)
// into source RT logical pixel coordinates and source camera world space (camera-target.md §2.4).
// Rejects decorative boxes, stale versions, out-of-clip/out-of-box/letterbox-padding hits,
// and right/bottom half-open edges.
[[nodiscard]] Result<EmbeddedTextureHitResult> TransformEmbeddedTextureHitToWorld(
    const EmbeddedTextureHitBox& box,
    const ViewProj2D& sourceVisualViewProj,
    Vec2 pointerPos,
    float hostDpr = 1.0f,
    bool pointerIsPhysicalPixels = false,
    uint64_t actualTargetContentVersion = 0,
    uint64_t actualBoxRevision = 0) noexcept;

// High-level multi-viewport, multi-camera 2D director (camera-target.md §2).
// - Manages up to kMaxViewports viewports, each with explicit Surface or RenderTexture output.
// - Each viewport holds up to kMaxCamerasPerViewport virtual cameras selected by
//   (priority DESC, cameraId ASC).
// - Supports Static, SingleTarget, and TargetGroup follow modes, teleport/history reset,
//   interruptible camera blending (starting from already-blended unshaken unsnapped pose),
//   visual-only trauma-squared shake with eventSeq dedup, reducedMotion accessibility,
//   and presentationStepSeq dedup so redraws never double-advance blend or shake.
class Camera2DDirector {
public:
    static constexpr size_t kMaxViewports = 8;
    static constexpr size_t kMaxCamerasPerViewport = 16;
    static constexpr size_t kMaxTargetGroupMembers = 16;

    Camera2DDirector() noexcept = default;

    // Viewport registration and explicit output declaration.
    [[nodiscard]] Result<void> RegisterViewport(const ViewportOutputDecl& decl) noexcept;
    [[nodiscard]] Result<void> UnregisterViewport(uint16_t viewportId) noexcept;
    [[nodiscard]] Result<void> SetViewportEnabled(uint16_t viewportId, bool enabled) noexcept;
    [[nodiscard]] bool HasViewport(uint16_t viewportId) const noexcept;
    [[nodiscard]] uint32_t ActiveViewportCount() const noexcept;

    // Surface metrics or RenderTexture extent updates (bumps metricsRevision).
    [[nodiscard]] Result<void> CommitSurfaceMetrics(uint16_t viewportId, const SurfaceMetrics& metrics) noexcept;
    [[nodiscard]] Result<void> ResizeRenderTextureViewport(uint16_t viewportId,
                                                           const ViewportTargetRef& newTarget) noexcept;

    // Virtual camera stack operations per viewport.
    [[nodiscard]] Result<void> AddVirtualCamera(uint16_t viewportId, const VirtualCamera2DDesc& desc,
                                                const CameraBlendConfig& blendOnActivate = CameraBlendConfig{}) noexcept;
    [[nodiscard]] Result<void> RemoveVirtualCamera(uint16_t viewportId, uint32_t cameraId,
                                                   const CameraBlendConfig& blendOnFallback = CameraBlendConfig{}) noexcept;
    [[nodiscard]] Result<void> SetVirtualCameraEnabled(uint16_t viewportId, uint32_t cameraId, bool enabled,
                                                       const CameraBlendConfig& blend = CameraBlendConfig{}) noexcept;
    [[nodiscard]] Result<void> SetVirtualCameraPriority(uint16_t viewportId, uint32_t cameraId, int32_t priority,
                                                        const CameraBlendConfig& blend = CameraBlendConfig{}) noexcept;
    [[nodiscard]] Result<void> SetVirtualCameraState(uint16_t viewportId, uint32_t cameraId,
                                                     const Camera2DState& state) noexcept;

    // Follow targets and teleport/reset.
    [[nodiscard]] Result<void> SetSingleTarget(uint16_t viewportId, uint32_t cameraId, Vec2 worldPosition,
                                               Vec2 worldVelocity = Vec2{}) noexcept;
    [[nodiscard]] Result<void> SetTargetGroupMembers(uint16_t viewportId, uint32_t cameraId,
                                                     Span<const TargetGroupMember> members,
                                                     bool preserveFollowHistory = true) noexcept;
    [[nodiscard]] Result<void> TeleportCamera(uint16_t viewportId, uint32_t cameraId, Vec2 worldPosition) noexcept;

    // Visual-only shake control (never mutates authoritative fixed state).
    [[nodiscard]] Result<void> SetShakeConfig(uint16_t viewportId, const Shake2DConfig& config) noexcept;
    [[nodiscard]] Result<void> AddShakeImpulse(uint16_t viewportId, float traumaDelta, uint32_t seed = 0u,
                                               uint64_t eventSeq = 0u) noexcept;
    [[nodiscard]] Result<void> SetReducedMotion(uint16_t viewportId, bool enabled) noexcept;
    [[nodiscard]] Result<void> ResetShake(uint16_t viewportId, uint32_t seed = 1u) noexcept;

    // Fixed-step authoritative update (follow, target group, bounds clamp).
    [[nodiscard]] Result<void> StepFixedTick(uint16_t viewportId, float fixedDtSeconds) noexcept;

    // Visual presentation evaluation (interpolation, interruptible blend, shake, visual pixel snap).
    // Calling EvaluateVisual repeatedly with the SAME non-zero presentationStepSeq does NOT
    // re-advance blend time or shake decay (redraw-safe).
    [[nodiscard]] Result<void> EvaluateVisual(uint16_t viewportId, uint64_t presentationStepSeq,
                                              float interpolationAlpha, float visualDtSeconds) noexcept;

    // Snapshot & projection queries.
    [[nodiscard]] Result<DirectorViewportSnapshot> GetSnapshot(uint16_t viewportId) const noexcept;
    [[nodiscard]] Result<SnapshotToken> GetSnapshotToken(uint16_t viewportId) const noexcept;

    [[nodiscard]] Result<Vec2> ScreenToWorld(const SnapshotToken& token, Vec2 screenLogicalPos,
                                             CameraSample sample) const noexcept;
    [[nodiscard]] Result<ProjectedPoint2D> WorldToScreen(const SnapshotToken& token, Vec2 worldPos,
                                                         CameraSample sample) const noexcept;
    [[nodiscard]] Result<Vec2> HostToFramebuffer(const SnapshotToken& token, Vec2 hostLogicalPos) const noexcept;

private:
    struct VirtualCameraSlot {
        bool occupied = false;
        VirtualCamera2DDesc desc{};
        Camera2DController followController{};
        Camera2DState previousFixedState{};
        Camera2DState currentFixedState{};
        bool hasHistory = false;
        FixedArray<TargetGroupMember, kMaxTargetGroupMembers> groupMembers{};
        uint32_t groupMemberCount = 0;
        uint64_t lastMembershipHash = 0;
        bool hasLastMembershipHash = false;
        FramingClipDiagnostic lastDiagnostic{};
    };

    struct BlendRuntime {
        bool active = false;
        Camera2DState frozenSource{};
        float elapsedSeconds = 0.0f;
        float durationSeconds = 0.0f;
        CameraEaseCurve curve = CameraEaseCurve::Linear;
    };

    struct ViewportEntry {
        bool occupied = false;
        ViewportOutputDecl decl{};
        ScreenAdapter adapter{};
        ScreenLayout rtLayout{};
        bool hasCommittedLayout = false;
        uint64_t rtMetricsRevision = 0;
        uint64_t cameraGeneration = 0;
        uint64_t tickIndex = 0;

        FixedArray<VirtualCameraSlot, kMaxCamerasPerViewport> cameras{};
        uint32_t activeCameraId = 0;
        bool hasActiveCamera = false;

        BlendRuntime blend{};
        Camera2DState lastBlendedUnshakenPose{};
        bool hasBlendedPose = false;

        Camera2DController shakeController{};
        uint64_t lastConsumedImpulseSeq = 0;
        uint64_t lastPresentationStepSeq = 0;
        bool hasEvaluatedVisual = false;
        float lastVisualAlpha = 1.0f;

        FixedArray<DirectorViewportSnapshot, 2> buffers{};
        uint8_t publishedIndex = 0;
    };

    [[nodiscard]] ViewportEntry* FindViewport(uint16_t viewportId) noexcept;
    [[nodiscard]] const ViewportEntry* FindViewport(uint16_t viewportId) const noexcept;
    [[nodiscard]] static VirtualCameraSlot* FindCamera(ViewportEntry& vp, uint32_t cameraId) noexcept;
    [[nodiscard]] static const VirtualCameraSlot* FindCamera(const ViewportEntry& vp, uint32_t cameraId) noexcept;
    [[nodiscard]] static VirtualCameraSlot* SelectBestCamera(ViewportEntry& vp) noexcept;
    [[nodiscard]] static const ScreenLayout& ActiveLayout(const ViewportEntry& vp) noexcept;
    void HandleActiveCameraChange(ViewportEntry& vp, uint32_t previousCameraId, const CameraBlendConfig& blend) noexcept;
    [[nodiscard]] Result<void> PublishViewportSnapshot(ViewportEntry& vp, float visualAlpha,
                                                       bool bumpGeneration) noexcept;

    FixedArray<ViewportEntry, kMaxViewports> m_viewports{};
};

} // namespace nova::camera
