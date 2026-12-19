#pragma once

#include <cstddef>
#include <cstdint>

#include "binding/pipeline.hpp"
#include "draw_types.hpp"
#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "sorting_group2d.hpp"

namespace nova::render {

enum class MaskInteraction2D : uint8_t {
    None = 0,               // Ignore local domain SpriteMasks; still obeys explicit parent clip
    VisibleInsideMask = 1,  // Draw only where local mask union is hit (and parent clip passes)
    VisibleOutsideMask = 2, // Draw only where local mask union is NOT hit (and parent clip passes)
};

enum class MaskShapeKind2D : uint8_t {
    Rect = 0,
    SpriteAlpha = 1,
    ConvexOrMesh = 2,
    SoftRect = 3,
    ContinuousTexture = 4,
};

struct SoftEdgeWidths2D {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    [[nodiscard]] constexpr bool IsZero() const noexcept {
        return left == 0.0f && top == 0.0f && right == 0.0f && bottom == 0.0f;
    }
};

// Validates that all 4 soft-edge widths are finite and >= 0 (order-mask.md §6).
[[nodiscard]] Result<void> ValidateSoftEdgeWidths2D(const SoftEdgeWidths2D& widths) noexcept;

// Evaluates axis-aligned soft-edge rectangle coverage at pixel center (order-mask.md §6):
// d = (x - L, y - T, R - x, B - y), outside -> 0, zero width inside -> 1, else smoothstep(d / w).
[[nodiscard]] Result<float> EvaluateSoftRectCoverage2D(Vec2 pxCenter, const Rect2& rect,
                                                       const SoftEdgeWidths2D& widths) noexcept;

// Evaluates combined coverage scalar k = localCov * parentCov * elementAlpha (order-mask.md §6).
// When inverted is true, local coverage is complemented (1 - localCov) before multiplying.
[[nodiscard]] Result<float> EvaluateContinuousMaskScale2D(float localCoverage, float parentCoverage, float elementAlpha,
                                                          bool inverted = false) noexcept;

struct ColorRGBAF2D {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

// Applies continuous mask coverage k to premultiplied RGBA once (all 4 channels scaled by k).
[[nodiscard]] ColorRGBAF2D ApplyContinuousCoveragePremul2D(ColorRGBAF2D premulColor, float k) noexcept;

// Applies continuous mask coverage k to straight-alpha RGBA (RGB preserved, Alpha scaled by k).
[[nodiscard]] ColorRGBAF2D ApplyContinuousCoverageStraight2D(ColorRGBAF2D straightColor, float k) noexcept;

// ============================================================================
// Stencil Bit Allocator & Pipeline State Table (order-mask.md §5)
// ============================================================================

enum class StencilOpRole2D : uint8_t {
    ClearBit = 0,
    WriteUnionMember = 1,
    TestVisibleInside = 2,
    TestVisibleOutside = 3,
    TestIgnoreLocal = 4,
};

struct StencilPipelineSpec2D {
    rhi::DepthStencilState depthStencil{};
    uint8_t colorWriteMask = 0x0Fu;
    uint8_t readMask = 0u;
    uint8_t writeMask = 0u;
    uint8_t reference = 0u;
};

// Generates exact RHI DepthStencilState + colorWriteMask matching order-mask.md §5 table.
// Rejects invalid parentRef (parentRef & ~parentReadMask != 0), overlapping localBit, or non-stencil format.
[[nodiscard]] Result<StencilPipelineSpec2D> MakeStencilPipelineSpec2D(
    StencilOpRole2D role, uint8_t parentReadMask, uint8_t parentRef, uint8_t localBit,
    rhi::Format depthStencilFormat = rhi::Format::D24UnormS8Uint) noexcept;

// Tracks available writable stencil bits while protecting sentinel/reserved bits from mutation.
class StencilBitAllocator2D {
public:
    explicit StencilBitAllocator2D(uint8_t writableMask = 0xFFu) noexcept : m_writableMask(writableMask) {}

    void Reset(uint8_t writableMask = 0xFFu) noexcept {
        m_writableMask = writableMask;
        m_usedMask = 0u;
    }

    [[nodiscard]] Result<uint8_t> AllocateBit() noexcept;
    [[nodiscard]] Result<void> ReleaseBit(uint8_t bit) noexcept;

    [[nodiscard]] uint8_t WritableMask() const noexcept { return m_writableMask; }
    [[nodiscard]] uint8_t UsedMask() const noexcept { return m_usedMask; }
    [[nodiscard]] uint8_t AvailableMask() const noexcept { return static_cast<uint8_t>(m_writableMask & ~m_usedMask); }
    [[nodiscard]] uint32_t AvailableCount() const noexcept;

private:
    uint8_t m_writableMask = 0xFFu;
    uint8_t m_usedMask = 0u;
};

// ============================================================================
// SpriteMask Sweep-Line Resolver & Exhaustion Fallback (order-mask.md §4, §6, V08)
// ============================================================================

enum class MaskResolutionPath2D : uint8_t {
    None = 0,
    RectClip = 1,
    Stencil = 2,
    DirectMaskSample = 3,
    CoverageTarget = 4,
    Rejected = 5,
};

inline constexpr uint32_t kMaskAttemptRectClip = 1u << 0u;
inline constexpr uint32_t kMaskAttemptStencil = 1u << 1u;
inline constexpr uint32_t kMaskAttemptDirectSample = 1u << 2u;
inline constexpr uint32_t kMaskAttemptCoverageTarget = 1u << 3u;

struct MaskCapabilities2D {
    uint16_t viewportId = 1u;
    uint32_t targetEpoch = 1u;
    rhi::Format depthStencilFormat = rhi::Format::D24UnormS8Uint;
    bool hasStencilAttachment = true;
    uint32_t availableSamplerUnits = 4u;
    bool allowDirectMaskSample = false;
    bool allowCoverageTarget = false;
    uint32_t availableCoverageTargets = 0u;
    bool supportsMaxBlendForContinuousUnion = true;
};

struct MaskFailureDiagnostics2D {
    uint16_t viewportId = 0u;
    uint32_t targetEpoch = 0u;
    uint32_t domainGroupId = 0u;
    uint32_t maskDepth = 0u;
    uint8_t availableStencilMask = 0u;
    uint32_t availableSamplerUnits = 0u;
    uint32_t attemptedPathsMask = 0u;
    ErrorCode errorCode = ErrorCode::Ok;
    const char* reason = "";
};

struct SpriteMaskDef2D {
    uint32_t maskId = 0u;
    uint32_t domainGroupId = 0u;
    bool hasCustomRange = false;
    int16_t backLayer = INT16_MIN;
    int16_t backOrder = INT16_MIN;
    int16_t frontLayer = INT16_MAX;
    int16_t frontOrder = INT16_MAX;
    MaskShapeKind2D shapeKind = MaskShapeKind2D::SpriteAlpha;
    Rect2 boundsRect{};
    SoftEdgeWidths2D softEdges{};
    float alphaThreshold = 0.5f;
    bool inverted = false;
    SourceOrderKey2D sourceOrder{};
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
};

struct MaskReceiver2D {
    uint32_t receiverIndex = 0u;
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    MaskInteraction2D interaction = MaskInteraction2D::None;
};

enum class MaskCommandKind2D : uint8_t {
    ClearStencilBit = 0,
    WriteMaskMember = 1,
    SetReceiverState = 2,
    ActivateCoverageFallback = 3,
    ReleaseStencilBit = 4,
};

struct MaskCommand2D {
    MaskCommandKind2D kind = MaskCommandKind2D::SetReceiverState;
    uint32_t receiverIndex = 0u;
    uint32_t maskId = 0u;
    uint32_t maskStateId = 0u;
    uint8_t allocatedBit = 0u;
    StencilPipelineSpec2D stencilSpec{};
    MaskResolutionPath2D path = MaskResolutionPath2D::None;
    Rect2 conservativeClearRect{};
};

struct MaskSweepSummary2D {
    MaskResolutionPath2D selectedPath = MaskResolutionPath2D::None;
    uint8_t allocatedBit = 0u;
    uint32_t stencilClearCount = 0u;
    uint32_t stencilWriteCount = 0u;
    uint32_t unionRebuildCount = 0u;
    uint32_t receiverStateCount = 0u;
    uint32_t skippedEmptyInsideCount = 0u;
    Rect2 conservativeBounds{};
};

// Evaluates a single domain's SpriteMasks + parent clip at a 2D point (CPU reference for V08).
// Returns whether a pixel at `point` with the given `interaction` writes color.
[[nodiscard]] bool EvaluateSpriteMaskPoint2D(Vec2 point, const Rect2* parentClipRect,
                                             Span<const SpriteMaskDef2D> activeMasks,
                                             MaskInteraction2D interaction) noexcept;

// Bounded, STL-free sweep-line SpriteMask resolver (order-mask.md §4-7, V08).
class MaskSweepResolver2D {
public:
    static constexpr size_t kMaxMasksPerDomain = 256u;
    static constexpr size_t kBitsetWords = kMaxMasksPerDomain / 64u;

    MaskSweepResolver2D() noexcept = default;
    ~MaskSweepResolver2D() = default;
    MaskSweepResolver2D(const MaskSweepResolver2D&) = delete;
    MaskSweepResolver2D& operator=(const MaskSweepResolver2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCommandCapacity = 256u) noexcept;
    void Reset() noexcept;

    // Resolves SpriteMask sweep-line union & stencil/fallback states for a single local sorting domain.
    // On exhaustion without legal fallback, rolls back bit allocation, populates LastDiagnostics(),
    // and returns ErrorCode::OutOfCapacity (never silently drops innermost mask!).
    [[nodiscard]] Result<MaskSweepSummary2D> ResolveDomain(
        uint32_t domainGroupId, uint32_t maskDepth, uint8_t parentReadMask, uint8_t parentRef,
        const Rect2* parentClipRect, Span<const SpriteMaskDef2D> masks, Span<const MaskReceiver2D> sortedReceivers,
        const MaskCapabilities2D& caps, StencilBitAllocator2D& bitAllocator) noexcept;

    [[nodiscard]] Span<const MaskCommand2D> Commands() const noexcept { return m_commands.AsSpan(); }
    [[nodiscard]] const MaskFailureDiagnostics2D& LastDiagnostics() const noexcept { return m_lastDiagnostics; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    enum class SweepEventKind : uint8_t {
        Enter = 0, // Must precede Receiver at same (layer, order)
        Leave = 1, // Must follow Receiver at same (layer, order)
    };

    struct SweepEvent {
        int16_t layer = 0;
        int16_t order = 0;
        SweepEventKind kind = SweepEventKind::Enter;
        uint32_t maskSlot = 0u;
    };

    [[nodiscard]] static bool EventBefore(const SweepEvent& a, const SweepEvent& b) noexcept;
    [[nodiscard]] Result<void> EmitCommand(const MaskCommand2D& cmd) noexcept;

    AllocatorContext m_allocator{};
    Array<SweepEvent> m_events;
    Array<SweepEvent> m_eventScratch;
    Array<MaskCommand2D> m_commands;
    MaskFailureDiagnostics2D m_lastDiagnostics{};
    bool m_initialized = false;
};

} // namespace nova::render
