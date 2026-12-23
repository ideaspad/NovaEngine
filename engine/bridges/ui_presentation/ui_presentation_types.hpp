#pragma once

// NovaEngine P20: RmlUi Presentation Bridge & Dynamic UI Geometry Integration.
// Public header strictly exposes ZERO RmlUi headers/types and ZERO STL containers (ADR-0012).

#include <stddef.h>
#include <stdint.h>

#include "device/handles.hpp"
#include "draw_types.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"
#include "ui_dom.hpp"

namespace nova::render {
class Graphics2D;
}

namespace nova::ui_presentation {

inline constexpr uint32_t kMaxSlotsPerDocument = 16u;
inline constexpr uint32_t kMaxDocuments = 8u;
inline constexpr uint32_t kMaxShapeContourVertices = 16u;
inline constexpr uint32_t kMaxClipAncestors = 16u;
inline constexpr uint32_t kMaxDirectPrimitivesPerSlot = 16u;
inline constexpr uint32_t kMaxIsolateTargets = 8u;
inline constexpr uint32_t kMaxAsyncTickets = 32u;
inline constexpr uint32_t kMaxRegisteredSources = 16u;
inline constexpr uint32_t kMaxRegisteredTargets = 16u;
inline constexpr uint32_t kMaxFrameDrawRecords = 128u;
inline constexpr uint32_t kMaxPointerEvents = 32u;

enum class SlotFitMode : uint8_t {
    Contain = 0,
    Cover = 1,
};

enum class SlotInputMode : uint8_t {
    None = 0,
    Box = 1,
    Shape = 2,
};

enum class SlotOwnership : uint8_t {
    Borrow = 0,
    Own = 1,
};

enum class SlotSourceKind : uint8_t {
    ColorPatchMatrix = 0,
    Sprite = 1,
    Effect = 2,
    RenderTexture = 3,
    SpineActor = 4,
    Composite = 5,
};

enum class SlotRenderMode : uint8_t {
    Direct = 0,
    Sample = 1,
    Isolate = 2,
};

enum class PresentationClockDomain : uint8_t {
    WorldScaled = 0,
    WorldUnscaled = 1,
    UIUnscaled = 2,
};

enum class SlotStage : uint8_t {
    Mount = 0,
    Prepare = 1,
    Preflight = 2,
    Render = 3,
    Publish = 4,
    HitTest = 5,
    TicketCallback = 6,
    DeviceRebuild = 7,
};

struct ColorPremulF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

struct SoftEdgeWidths {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

struct PixelRectI {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return right <= left || bottom <= top; }
    [[nodiscard]] constexpr int32_t Width() const noexcept { return IsEmpty() ? 0 : (right - left); }
    [[nodiscard]] constexpr int32_t Height() const noexcept { return IsEmpty() ? 0 : (bottom - top); }
    [[nodiscard]] constexpr bool ContainsPointF(float x, float y) const noexcept {
        return !IsEmpty() && x >= static_cast<float>(left) && y >= static_cast<float>(top) &&
               x < static_cast<float>(right) && y < static_cast<float>(bottom);
    }
};

struct RectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return right <= left || bottom <= top; }
    [[nodiscard]] constexpr float Width() const noexcept { return IsEmpty() ? 0.0f : (right - left); }
    [[nodiscard]] constexpr float Height() const noexcept { return IsEmpty() ? 0.0f : (bottom - top); }
    [[nodiscard]] constexpr bool ContainsHalfOpen(float x, float y) const noexcept {
        return !IsEmpty() && x >= left && y >= top && x < right && y < bottom;
    }
};

// Full generational identity for a mounted UI presentation document table.
struct DocumentTableIdentity {
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint32_t contextSlot = 0u;
    uint32_t contextGeneration = 0u;
    uint32_t documentSlot = 0u;
    uint32_t documentGeneration = 0u;
    uint32_t bindingGeneration = 0u;
    uint64_t layoutRevision = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return sessionId != 0u && worldKey != 0u && contextSlot != 0u && contextGeneration != 0u &&
               documentSlot != 0u && documentGeneration != 0u && bindingGeneration != 0u;
    }

    [[nodiscard]] constexpr bool MatchesDocument(const DocumentTableIdentity& other) const noexcept {
        return sessionId == other.sessionId && worldKey == other.worldKey && contextSlot == other.contextSlot &&
               contextGeneration == other.contextGeneration && documentSlot == other.documentSlot &&
               documentGeneration == other.documentGeneration;
    }

    [[nodiscard]] constexpr bool MatchesBinding(const DocumentTableIdentity& other) const noexcept {
        return MatchesDocument(other) && bindingGeneration == other.bindingGeneration;
    }
};

// Generational handle to a registered RenderTexture logical target (aligns with P13 value identity).
struct RenderTextureRef {
    uint64_t worldKey = 0u;
    uint32_t slot = 0u;
    uint32_t generation = 0u;
    uint64_t descRevision = 0u;
    uint64_t contentVersion = 0u;
    uint64_t deviceEpoch = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return worldKey != 0u && slot != 0u && generation != 0u && deviceEpoch != 0u;
    }
};

// Camera snapshot token for unprojecting RenderTexture hits back to world space.
struct CameraInverseToken {
    uint32_t viewportId = 0u;
    uint64_t metricsRevision = 0u;
    uint64_t cameraGeneration = 0u;
    uint64_t presentationToken = 0u;
    Transform2D targetPixelToWorld = Transform2D::Identity();
    bool valid = false;
    // Optional camera coverage in physical target pixels, after clamping.
    // Slot hits outside this half-open box still belong to UI, never to the world.
    bool hasPixelViewport = false;
    RectF pixelViewport{};
};

// Baseline color-patch / matrix primitive (works without Spine per specs/presentation-work.md).
struct ColorPatchPrimitive {
    RectF localRect{};                  // In source coordinates [0..sourceExtent]
    Transform2D localTransform = Transform2D::Identity();
    ColorPremulF color{};               // Premultiplied linear RGBA (or straight RGB for Additive)
    render::BlendMode2D blendMode = render::BlendMode2D::PremultipliedAlpha;
    rhi::TextureHandle texture{};       // Optional texture; invalid => solid color patch
    Rect2 uvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    uint32_t localPartOrder = 0u;
    uint64_t stableSourceId = 0u;
};

// Declared CPU contour polygon in source space for InputMode::Shape hit testing.
struct ShapeContour {
    FixedArray<Vec2, kMaxShapeContourVertices> vertices{};
    uint32_t vertexCount = 0u;
};

// Optional Spine slot adapter hook for @p16-spine-bridge (zero Spine vendor types!).
struct SpineSlotDrawSpan {
    uint64_t skeletonInstanceId = 0u;
    uint32_t poseSequence = 0u;
    uint32_t slotIndex = 0u;
    uint32_t localOrder = 0u;
    RectF localBounds{};
    Transform2D boneWorldTransform = Transform2D::Identity();
    ColorPremulF tintColor{1.0f, 1.0f, 1.0f, 1.0f};
    ColorPremulF darkColor{0.0f, 0.0f, 0.0f, 0.0f};
    render::BlendMode2D blendMode = render::BlendMode2D::PremultipliedAlpha;
    rhi::TextureHandle atlasPageTexture{};
    Rect2 uvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    bool hasClipEnd = false;
};

struct SpinePoseRequest {
    uint64_t worldKey = 0u;
    uint64_t sourceInstanceId = 0u;
    uint64_t sampleSeq = 0u;
    double clockTimeSeconds = 0.0;
    double deltaTimeSeconds = 0.0;
    PresentationClockDomain clockDomain = PresentationClockDomain::UIUnscaled;
};

class ISpineSlotSourceAdapter {
public:
    virtual ~ISpineSlotSourceAdapter() = default;

    [[nodiscard]] virtual bool HasActor(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept = 0;

    // Called at most ONCE per (sourceInstanceId, sampleSeq) across all viewports/mirrors!
    [[nodiscard]] virtual Result<uint32_t> EvaluatePoseOnce(const SpinePoseRequest& request) noexcept = 0;

    // Extracts ordered draw spans for the evaluated pose into caller-provided bounded buffer.
    [[nodiscard]] virtual Result<uint32_t> ExtractDrawSpans(
        uint64_t worldKey, uint64_t sourceInstanceId, uint32_t poseSequence,
        Span<SpineSlotDrawSpan> outSpans) const noexcept = 0;

    // Diagnostic adapters can record spans without a Graphics2D target.
    // A live target requires an actual mesh consumer.
    [[nodiscard]] virtual Result<void> SubmitDirect(uint64_t, uint64_t, uint32_t, const Transform2D&,
                                                    float, render::Graphics2D&) noexcept {
        return Error{ErrorCode::UnsupportedPlatform, StringView("UI.Spine"), StringView("no direct mesh consumer"), 0u};
    }

    // Notification when an owned UI Spine instance should stop/retire or a borrowed one unsubscribes.
    virtual void ReleaseSubscription(uint64_t worldKey, uint64_t sourceInstanceId, SlotOwnership ownership) noexcept = 0;

    // True only for a live actor in this world waiting for its first evaluated pose.
    // Missing, retired and stale actors must still reach the normal extraction checks.
    // This private virtual extends the bridge ABI. Rebuild all adapters and consumers together.
    [[nodiscard]] virtual bool AwaitingFirstPose(uint64_t, uint64_t) const noexcept { return false; }
};

// Describes one slot in a document's binding table.
struct SlotBindingDesc {
    ui::UiFixedText<64> viewKey{};
    SlotFitMode fitMode = SlotFitMode::Contain;
    SlotInputMode inputMode = SlotInputMode::None;
    bool elementPointerEventsAuto = false;
    SlotOwnership ownership = SlotOwnership::Borrow;
    SlotSourceKind sourceKind = SlotSourceKind::ColorPatchMatrix;
    SlotRenderMode renderMode = SlotRenderMode::Direct;
    PresentationClockDomain clockDomain = PresentationClockDomain::WorldScaled;
    uint64_t sourceWorldKey = 0u;
    uint64_t sourceInstanceId = 0u;
    uint32_t sampleTargetSlot = 0u;       // For RenderMode::Sample (or producer target read)
    uint32_t writeTargetSlot = 0u;        // Optional target written by this slot (for cycle detection)
    Vec2 sourceExtent{0.0f, 0.0f};
    Rect2 sourceUvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    float tweenOpacity = 1.0f;
    float outerMaskCoverage = 1.0f;
    SoftEdgeWidths softEdge{};
    bool required = true;
    ShapeContour hitContour{};
};

// Describes a registered baseline or render-texture source in the bridge.
struct PresentationSourceDesc {
    uint64_t worldKey = 0u;
    uint64_t sourceInstanceId = 0u;
    SlotSourceKind kind = SlotSourceKind::ColorPatchMatrix;
    PresentationClockDomain clockDomain = PresentationClockDomain::WorldScaled;
    Vec2 extent{140.0f, 140.0f};
    FixedArray<ColorPatchPrimitive, kMaxDirectPrimitivesPerSlot> primitives{};
    uint32_t primitiveCount = 0u;
    bool alive = true;
};

// Describes a registered logical RenderTexture target for Sample mode & dependency preflight.
struct RegisteredTargetDesc {
    RenderTextureRef ref{};
    uint32_t width = 0u;
    uint32_t height = 0u;
    rhi::TextureHandle texture{};
    bool writtenThisFrameOrValidHistory = false;
    bool alive = true;
    bool hasCameraInverse = false;
    CameraInverseToken cameraToken{};
};

// Layout & render-state snapshot captured during RmlUi Element::OnRender (in physical pixels).
struct SlotRenderGeometryInput {
    uint32_t slotIndex = 0u;
    Vec2 contentOriginPhysical{0.0f, 0.0f};
    Vec2 contentSizePhysical{0.0f, 0.0f};
    float dpr = 1.0f;
    float rmlEffectiveOpacity = 1.0f;
    Transform2D ancestorTransform = Transform2D::Identity();
    FixedArray<PixelRectI, kMaxClipAncestors> ancestorClips{};
    uint32_t ancestorClipCount = 0u;
    bool visible = true;
};

// Recorded draw emitted during a frame (shared monotonic paint order with regular UI).
struct RecordedSlotDraw {
    uint64_t stablePaintOrder = 0u;
    uint32_t documentSlot = 0u;
    uint32_t slotIndex = 0u;
    SlotRenderMode renderMode = SlotRenderMode::Direct;
    render::BlendMode2D blendMode = render::BlendMode2D::PremultipliedAlpha;
    RectF dstRectPhysical{};
    PixelRectI clipRectPhysical{};
    ColorPremulF effectiveColor{};
    rhi::TextureHandle sampledTexture{};
    uint64_t sampledContentVersion = 0u;
    uint64_t deviceEpoch = 0u;
    uint32_t isolateTargetId = 0u;
    bool isTextOrRegularUi = false;
    ui::UiFixedText<64> label{};
};

// Immutable hit-test record published atomically after frame presentation.
struct PublishedSlotHitRecord {
    uint64_t presentationToken = 0u;
    uint64_t surfaceRevision = 0u;
    DocumentTableIdentity identity{};
    uint32_t slotIndex = 0u;
    uint64_t stablePaintOrder = 0u;
    SlotInputMode inputMode = SlotInputMode::None;
    SlotRenderMode renderMode = SlotRenderMode::Direct;
    Vec2 sourceExtent{0.0f, 0.0f};
    Rect2 sourceUvRect{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    RectF contentRectInContentSpace{};
    RectF imageRectInContentSpace{};
    RectF imageRectPhysical{};
    PixelRectI visibleClipPhysical{};
    float dpr = 1.0f;
    Transform2D ancestorTransform = Transform2D::Identity();
    Transform2D invAncestorTransform = Transform2D::Identity();
    Transform2D sourceToPhysical = Transform2D::Identity();
    Transform2D physicalToSource = Transform2D::Identity();
    bool hasValidInverse = false;
    ShapeContour shapeContour{};
    bool hasTargetCamera = false;
    uint32_t targetWidth = 0u;
    uint32_t targetHeight = 0u;
    CameraInverseToken cameraToken{};
    uint32_t sampleTargetSlot = 0u;
};

struct SlotHitResult {
    bool hit = false;
    ErrorCode rejectReason = ErrorCode::Ok;
    uint32_t documentSlot = 0u;
    uint32_t slotIndex = 0u;
    Vec2 sourcePoint{0.0f, 0.0f};
    Vec2 uvPoint{0.0f, 0.0f};
    Vec2 targetPixelPoint{0.0f, 0.0f};
    Vec2 worldPoint{0.0f, 0.0f};
    bool hasWorldPoint = false;
    uint64_t presentationToken = 0u;
};

enum class PointerEventKind : uint8_t {
    Down = 0,
    Move = 1,
    Up = 2,
    Click = 3,
    Cancel = 4,
};

struct SlotPointerEvent {
    PointerEventKind kind = PointerEventKind::Down;
    uint32_t pointerId = 0u;
    uint32_t documentSlot = 0u;
    uint32_t documentGeneration = 0u;
    uint32_t bindingGeneration = 0u;
    uint32_t slotIndex = 0u;
    uint64_t presentationToken = 0u;
    Vec2 sourcePoint{0.0f, 0.0f};
    bool outOfBounds = false;
};

enum class CaptureCancelReason : uint8_t {
    ScrollTakeover = 0,
    FocusLost = 1,
    ModalCovered = 2,
    BindingInvalidated = 3,
    SurfaceRevisionChanged = 4,
    DocumentClosed = 5,
    DeviceLost = 6,
};

// Async load / readback ticket bound to exact document + slot + binding generation.
struct AsyncSlotTicket {
    uint64_t ticketId = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint32_t documentSlot = 0u;
    uint32_t documentGeneration = 0u;
    uint32_t bindingGeneration = 0u;
    uint32_t slotIndex = 0u;
    uint64_t deviceEpoch = 0u;
    uint64_t contentVersion = 0u;
    bool valid = false;
};

// Latched first error per frame / context (rmlui.md §4, ADR-0018).
struct PresentationFirstError {
    bool latched = false;
    ErrorCode code = ErrorCode::Ok;
    SlotStage stage = SlotStage::Mount;
    uint32_t documentSlot = 0u;
    uint32_t slotIndex = 0u;
    ui::UiFixedText<96> detail{};

    void Clear() noexcept {
        latched = false;
        code = ErrorCode::Ok;
        stage = SlotStage::Mount;
        documentSlot = 0u;
        slotIndex = 0u;
        detail.Clear();
    }
};

// Explicit lease counters to prove zero leaks and return to baseline after close/reopen (V16).
struct LeaseCounters {
    uint32_t activeSourceLeases = 0u;
    uint32_t activeTextureLeases = 0u;
    uint32_t activeIsolateTargetLeases = 0u;
    uint32_t activeTicketLeases = 0u;
    uint32_t retiredPendingGpuLeases = 0u;

    [[nodiscard]] constexpr uint32_t TotalActive() const noexcept {
        return activeSourceLeases + activeTextureLeases + activeIsolateTargetLeases + activeTicketLeases;
    }

    [[nodiscard]] constexpr uint32_t TotalAll() const noexcept { return TotalActive() + retiredPendingGpuLeases; }
};

struct BridgeLimits {
    uint32_t maxDrawCommandsPerFrame = kMaxFrameDrawRecords;
    uint32_t maxIsolateTargets = kMaxIsolateTargets;
    uint32_t maxClipDepth = kMaxClipAncestors;
};

// Summary counters for deterministic test assertions (V16/V13/V08).
struct FrameDiagnostics {
    uint64_t frameAttempt = 0u;
    uint64_t publishedPresentationToken = 0u;
    uint32_t worldSourceAdvanceCount = 0u;
    uint32_t uiSourceAdvanceCount = 0u;
    uint32_t spinePoseEvaluateCount = 0u;
    uint32_t emittedSlotDraws = 0u;
    uint32_t suppressedZeroAlphaDraws = 0u;
    uint32_t skippedEmptyClipSlots = 0u;
    uint32_t rejectedStaleCallbacks = 0u;
    uint32_t canceledCaptures = 0u;
};

} // namespace nova::ui_presentation
