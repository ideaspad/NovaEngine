#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "draw_types.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"
#include "world/entity.hpp"

namespace nova::spine_2d {

// Compile-time bounds for Spine 2D bridge (ADR-0012 STL-free, zero hot-path allocation).
inline constexpr uint32_t kMaxTracksPerInstance = 16u;
inline constexpr uint32_t kMaxTrackQueueDepth = 16u;
inline constexpr uint32_t kMaxSkinsInCombination = 16u;
inline constexpr uint32_t kMaxSlotOverrides = 64u;
inline constexpr uint32_t kMaxBoneAttachments = 32u;
inline constexpr uint32_t kMaxInterleaveBindings = 32u;
inline constexpr uint32_t kMaxPagesPerSkeleton = 16u;
inline constexpr uint32_t kMaxEventTextBytes = 64u;
inline constexpr uint32_t kMaxClipPolygonVertices = 256u;
inline constexpr uint32_t kMaxClipOutputVertices16 = 65535u;
inline constexpr uint32_t kMaxClipOutputIndices16 = 65535u * 3u;
inline constexpr uint32_t kExplicitClearAttachmentKey = UINT32_MAX;

// Capability bits matching spine.md §2.3 SPN1 header (bits 0..3; unknown bits rejected).
inline constexpr uint32_t kSpineCapTwoColor = 1u << 0u;
inline constexpr uint32_t kSpineCapSequence = 1u << 1u;
inline constexpr uint32_t kSpineCapClipping = 1u << 2u;
inline constexpr uint32_t kSpineCapScreenBlend = 1u << 3u;
inline constexpr uint32_t kSpineCapKnownMask =
    kSpineCapTwoColor | kSpineCapSequence | kSpineCapClipping | kSpineCapScreenBlend;

// Explicitly distinguishes mock/private-bridge vs official vendor spine-cpp 4.2 vs disabled.
enum class SpineRuntimeMode : uint8_t {
    Disabled = 0,
    MockPrivateBridge = 1,
    OfficialSpineCpp42 = 2,
};

[[nodiscard]] inline const char* SpineRuntimeModeName(SpineRuntimeMode mode) noexcept {
    switch (mode) {
        case SpineRuntimeMode::Disabled: return "Disabled";
        case SpineRuntimeMode::MockPrivateBridge: return "MockPrivateBridge";
        case SpineRuntimeMode::OfficialSpineCpp42: return "OfficialSpineCpp42";
    }
    return "Unknown";
}

enum class SpineClockDomain : uint8_t {
    WorldPresentation = 0,
    UiUnscaled = 1,
    Manual = 2,
};

enum class SpineBlendMode : uint8_t {
    Normal = 0,
    Additive = 1,
    Multiply = 2,
    Screen = 3,
};

[[nodiscard]] constexpr bool IsValidSpineBlendMode(uint8_t mode) noexcept { return mode <= 3u; }

enum class SpineAlphaEncoding : uint8_t {
    Straight = 0,
    Premultiplied = 1,
};

enum class SpineSlotSide : uint8_t {
    BeforeSlot = 0,
    AfterSlot = 1,
};

enum class SpineHostLostPolicy : uint8_t {
    StopEmitting = 0,
    FreezeLastConfirmed = 1,
};

// Bitmask for bone attachment inheritance options (spine.md §4).
inline constexpr uint8_t kSpineInheritTranslation = 1u << 0u;
inline constexpr uint8_t kSpineInheritRotation = 1u << 1u;
inline constexpr uint8_t kSpineInheritScale = 1u << 2u;
inline constexpr uint8_t kSpineInheritShear = 1u << 3u;
inline constexpr uint8_t kSpineInheritAll =
    kSpineInheritTranslation | kSpineInheritRotation | kSpineInheritScale | kSpineInheritShear;

// Session + World + slot + generation handle (RFC-0016 §4, spine.md §2.1).
struct SpineInstanceHandle {
    uint64_t session = 0;
    WorldKey worldKey = 0;
    uint32_t slotIndex = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0 && worldKey != 0 && generation != 0;
    }
    [[nodiscard]] constexpr bool operator==(const SpineInstanceHandle&) const noexcept = default;
};

// Stable total-order source key from order-mask.md §2:
// (creationOrder, componentLocalOrder, partOrder).
struct SpineStableSourceKey {
    uint64_t creationOrder = 0;
    uint32_t componentLocalOrder = 0;
    uint32_t partOrder = 0;

    [[nodiscard]] constexpr bool operator==(const SpineStableSourceKey&) const noexcept = default;
    [[nodiscard]] constexpr bool operator<(const SpineStableSourceKey& other) const noexcept {
        if (creationOrder != other.creationOrder) {
            return creationOrder < other.creationOrder;
        }
        if (componentLocalOrder != other.componentLocalOrder) {
            return componentLocalOrder < other.componentLocalOrder;
        }
        return partOrder < other.partOrder;
    }
};

// Fixed bounded UTF-8 text buffer (zero heap allocation, always null-terminated).
struct SpineBoundedText {
    FixedArray<char, kMaxEventTextBytes> bytes{};
    uint16_t length = 0;

    void Clear() noexcept {
        bytes[0] = '\0';
        length = 0;
    }

    void Assign(StringView text) noexcept {
        const size_t maxCopy = kMaxEventTextBytes - 1u;
        const size_t n = text.Size() < maxCopy ? text.Size() : maxCopy;
        if (n > 0u) {
            std::memcpy(bytes.Data(), text.Data(), n);
        }
        bytes[n] = '\0';
        length = static_cast<uint16_t>(n);
    }

    [[nodiscard]] StringView View() const noexcept { return StringView(bytes.Data(), length); }
    [[nodiscard]] bool Equals(StringView other) const noexcept { return View() == other; }
};

enum class SpineEventKind : uint8_t {
    Start = 0,
    Interrupt = 1,
    End = 2,
    Complete = 3,
    Dispose = 4,
    UserEvent = 5,
};

// Copied event payload buffered before dispatch (spine.md §3.2).
struct SpineEventRecord {
    uint64_t session = 0;
    WorldKey worldKey = 0;
    SpineInstanceHandle instance{};
    uint64_t playbackId = 0;
    uint32_t trackIndex = 0;
    uint32_t loopIndex = 0;
    SpineEventKind kind = SpineEventKind::Start;
    float localTime = 0.0f;
    uint32_t sourceOrder = 0;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    SpineBoundedText eventName{};
    SpineBoundedText stringValue{};
    // Empty and unflagged is a genuine empty field. An oversized name is
    // suppressed, while a truncated value retains a complete UTF-8 prefix.
    bool eventNameTruncated = false;
    bool stringValueTruncated = false;
};

// Extended 4-byte Unorm8x4 dark-tint vertex stream (spine.md §6.1).
// Stored in parallel with 20-byte nova::render::Vertex2D; alpha channel reserved zero.
struct SpineDarkColor2D {
    uint32_t darkRGBA = 0u;

    [[nodiscard]] constexpr bool operator==(const SpineDarkColor2D&) const noexcept = default;
};
static_assert(sizeof(SpineDarkColor2D) == 4u);
static_assert(alignof(SpineDarkColor2D) == 4u);

// Linear RGBA color quadruple for two-color tint & blend reference evaluation.
struct SpineColor4f {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

struct SpineBonePose {
    uint32_t boneKey = 0;
    Transform2D skeletonTransform = Transform2D::Identity();
    bool active = true;
};

struct SpineAttachmentBinding {
    uint32_t bindingId = 0;
    uint32_t boneKey = 0;
    Transform2D localOffset = Transform2D::Identity();
    uint8_t inheritMask = kSpineInheritAll;
    SpineHostLostPolicy hostLostPolicy = SpineHostLostPolicy::StopEmitting;
    uint32_t hostGeneration = 1;
    bool active = true;
};

struct SpineSlotInterleaveBinding {
    uint32_t bindingId = 0;
    uint32_t slotKey = 0;
    SpineSlotSide side = SpineSlotSide::BeforeSlot;
    SpineStableSourceKey sourceOrder{};
    uint64_t externalPayloadTag = 0;
    bool followSlotVisibility = false;
    bool inheritSkeletonClip = false; // Must be false in v1 (spine.md §5.2).
};

struct SpineMeshSegment {
    uint32_t segmentIndex = 0;
    uint32_t firstVertex = 0;
    uint32_t vertexCount = 0;
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint64_t pageTextureGuid = 0;
    uint32_t pageIndex = 0;
    rhi::TextureHandle pageTextureHandle{};
    SpineBlendMode blendMode = SpineBlendMode::Normal;
    bool twoColor = false;
    bool clipped = false;
    uint32_t clipStartSlotKey = 0;
    uint32_t clipEndSlotKey = 0;
};

enum class SpineOrderedEntryKind : uint8_t {
    MeshSegment = 0,
    InterleaveMarker = 1,
};

struct SpineOrderedEntry {
    SpineOrderedEntryKind kind = SpineOrderedEntryKind::MeshSegment;
    uint32_t segmentIndex = 0;
    uint32_t interleaveBindingId = 0;
    uint32_t slotKey = 0;
    SpineSlotSide side = SpineSlotSide::BeforeSlot;
    SpineStableSourceKey sourceOrder{};
    uint64_t externalPayloadTag = 0;
    bool visible = true;
};

// Immutable frame snapshot produced once per advanceSeq and shared across cameras (spine.md §2.1, §7.2).
struct SpineFrameSnapshot {
    uint64_t advanceSeq = 0;
    uint64_t poseVersion = 0;
    uint32_t skinVersion = 0;
    uint32_t assetVersion = 0;
    uint64_t assetGuid = 0;
    SpineInstanceHandle instance{};
    Rect2 localBounds{};
    Array<SpineBonePose> bonePoses;
    Array<uint32_t> dynamicDrawOrder;
    Array<render::Vertex2D> vertices;
    Array<SpineDarkColor2D> darkColors;
    Array<uint16_t> indices;
    Array<SpineMeshSegment> segments;
    Array<SpineOrderedEntry> orderedEntries;
    uint32_t clippedVertexCountBefore = 0;
    uint32_t clippedVertexCountAfter = 0;
    bool hasTwoColor = false;
    bool valid = false;

    explicit SpineFrameSnapshot(AllocatorContext allocator) noexcept
        : bonePoses(allocator),
          dynamicDrawOrder(allocator),
          vertices(allocator),
          darkColors(allocator),
          indices(allocator),
          segments(allocator),
          orderedEntries(allocator) {}

    SpineFrameSnapshot() noexcept = default;

    void ClearData() noexcept {
        bonePoses.Clear();
        dynamicDrawOrder.Clear();
        vertices.Clear();
        darkColors.Clear();
        indices.Clear();
        segments.Clear();
        orderedEntries.Clear();
        localBounds = Rect2{};
        clippedVertexCountBefore = 0;
        clippedVertexCountAfter = 0;
        hasTwoColor = false;
        valid = false;
    }
};

// Viewport extraction parameters (world camera, mirror viewport, or RmlUi layout box).
struct SpineViewportExtractParams {
    uint16_t viewportId = 1;
    uint16_t canvasId = 1;
    int32_t canvasOrder = 0;
    uint32_t targetGeneration = 1;
    Transform2D hostToTarget = Transform2D::Identity();
    float parentOpacity = 1.0f;
    rhi::Rect2D parentClipRect{};
    bool hasParentClip = false;
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    uint32_t sortingGroupId = 0;
    SpineStableSourceKey baseSourceOrder{};
    bool flipWindingOnReflection = true;
    bool doubleSidedPipeline = false; // Never stack double-sided AND index flip (spine.md §5.1).
};

struct SpineBridgeCapabilities {
    SpineRuntimeMode runtimeMode = SpineRuntimeMode::Disabled;
    bool supportsTwoColor = true;
    bool supportsSequence = true;
    bool supportsClipping = true;
    bool supportsScreenBlend = false;
    bool verifiedWorkingCopyIsolation = false;
    uint32_t maxWorkingCopyDomains = 1;
};

struct SpineDiagnostics {
    SpineRuntimeMode runtimeMode = SpineRuntimeMode::Disabled;
    uint32_t activeDirtyInstances = 0;
    uint64_t totalPoseEvaluations = 0;
    uint64_t totalViewportExtractions = 0;
    uint64_t totalEventsDispatched = 0;
    uint32_t peakEventsInBatch = 0;
    uint32_t totalBonesEvaluated = 0;
    uint32_t totalConstraintsEvaluated = 0;
    uint32_t lastClipVerticesBefore = 0;
    uint32_t lastClipVerticesAfter = 0;
    uint64_t baseStreamBytes = 0;
    uint64_t darkStreamBytes = 0;
    uint64_t indexStreamBytes = 0;
    uint32_t batchBreakCount = 0;
    uint32_t workingDomainWaitCount = 0;
    uint32_t workingDomainActiveCount = 0;
    uint32_t staleAsyncResultsDropped = 0;
    uint32_t activeAssetLeaseCount = 0;
    uint32_t activePageLeaseCount = 0;
};

[[nodiscard]] inline Error MakeSpineError(ErrorCode code, StringView message, uint32_t position = 0) noexcept {
    return Error{code, StringView("Spine2D"), message, position};
}

} // namespace nova::spine_2d
