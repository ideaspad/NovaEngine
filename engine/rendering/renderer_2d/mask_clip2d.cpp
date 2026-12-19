#include "mask_clip2d.hpp"

#include <cmath>
#include <cstring>

namespace nova::render {

namespace {

[[nodiscard]] Error MakeMaskError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.MaskClip2D"), StringView(message), position};
}

[[nodiscard]] float Clamp01(float x) noexcept {
    if (x <= 0.0f) {
        return 0.0f;
    }
    if (x >= 1.0f) {
        return 1.0f;
    }
    return x;
}

[[nodiscard]] float Smoothstep01(float t) noexcept {
    const float c = Clamp01(t);
    return c * c * (3.0f - 2.0f * c);
}

[[nodiscard]] bool IsSingleBitU8(uint8_t v) noexcept { return v != 0u && (v & static_cast<uint8_t>(v - 1u)) == 0u; }

[[nodiscard]] bool HasStencilChannel(rhi::Format format) noexcept {
    return format == rhi::Format::D24UnormS8Uint;
}

[[nodiscard]] bool LayerOrderLess(int16_t aLayer, int16_t aOrder, int16_t bLayer, int16_t bOrder) noexcept {
    if (aLayer != bLayer) {
        return aLayer < bLayer;
    }
    return aOrder < bOrder;
}

[[nodiscard]] bool LayerOrderLessEq(int16_t aLayer, int16_t aOrder, int16_t bLayer, int16_t bOrder) noexcept {
    return !LayerOrderLess(bLayer, bOrder, aLayer, aOrder);
}

[[nodiscard]] Rect2 UnionRects(const Rect2& a, const Rect2& b) noexcept {
    if (a.IsEmpty()) {
        return b;
    }
    if (b.IsEmpty()) {
        return a;
    }
    const float minX = a.position.x < b.position.x ? a.position.x : b.position.x;
    const float minY = a.position.y < b.position.y ? a.position.y : b.position.y;
    const float aMaxX = a.position.x + a.size.x;
    const float aMaxY = a.position.y + a.size.y;
    const float bMaxX = b.position.x + b.size.x;
    const float bMaxY = b.position.y + b.size.y;
    const float maxX = aMaxX > bMaxX ? aMaxX : bMaxX;
    const float maxY = aMaxY > bMaxY ? aMaxY : bMaxY;
    return Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
}

[[nodiscard]] bool PointInRectHalfOpen(Vec2 p, const Rect2& r) noexcept {
    if (r.IsEmpty()) {
        return false;
    }
    return p.x >= r.position.x && p.x < (r.position.x + r.size.x) && p.y >= r.position.y &&
           p.y < (r.position.y + r.size.y);
}

[[nodiscard]] size_t NextGrowthMask(size_t current, size_t needed) noexcept {
    size_t next = current > 0u ? current : 64u;
    while (next < needed) {
        if (next > (static_cast<size_t>(-1) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

} // namespace

// ============================================================================
// Soft-Edge & Continuous Mask Math (order-mask.md §6)
// ============================================================================

Result<void> ValidateSoftEdgeWidths2D(const SoftEdgeWidths2D& widths) noexcept {
    if (!IsFiniteFloat2D(widths.left) || !IsFiniteFloat2D(widths.top) || !IsFiniteFloat2D(widths.right) ||
        !IsFiniteFloat2D(widths.bottom)) {
        return MakeMaskError(ErrorCode::InvalidArgument, "soft-edge widths must be finite", 1u);
    }
    if (widths.left < 0.0f || widths.top < 0.0f || widths.right < 0.0f || widths.bottom < 0.0f) {
        return MakeMaskError(ErrorCode::InvalidArgument, "soft-edge widths must be non-negative", 2u);
    }
    return Result<void>::Success();
}

Result<float> EvaluateSoftRectCoverage2D(Vec2 pxCenter, const Rect2& rect, const SoftEdgeWidths2D& widths) noexcept {
    const Result<void> valid = ValidateSoftEdgeWidths2D(widths);
    if (valid.IsErr()) {
        return Result<float>::Failure(valid.GetError());
    }
    if (!IsFiniteFloat2D(pxCenter.x) || !IsFiniteFloat2D(pxCenter.y) || !IsFiniteFloat2D(rect.position.x) ||
        !IsFiniteFloat2D(rect.position.y) || !IsFiniteFloat2D(rect.size.x) || !IsFiniteFloat2D(rect.size.y)) {
        return MakeMaskError(ErrorCode::InvalidArgument, "soft rect evaluation inputs must be finite", 3u);
    }
    if (rect.size.x <= 0.0f || rect.size.y <= 0.0f) {
        return 0.0f;
    }
    const float L = rect.position.x;
    const float T = rect.position.y;
    const float R = rect.position.x + rect.size.x;
    const float B = rect.position.y + rect.size.y;

    const float dLeft = pxCenter.x - L;
    const float dTop = pxCenter.y - T;
    const float dRight = R - pxCenter.x;
    const float dBottom = B - pxCenter.y;
    if (dLeft < 0.0f || dTop < 0.0f || dRight < 0.0f || dBottom < 0.0f) {
        return 0.0f;
    }
    const float fLeft = (widths.left == 0.0f) ? 1.0f : Smoothstep01(dLeft / widths.left);
    const float fTop = (widths.top == 0.0f) ? 1.0f : Smoothstep01(dTop / widths.top);
    const float fRight = (widths.right == 0.0f) ? 1.0f : Smoothstep01(dRight / widths.right);
    const float fBottom = (widths.bottom == 0.0f) ? 1.0f : Smoothstep01(dBottom / widths.bottom);
    return fLeft * fTop * fRight * fBottom;
}

Result<float> EvaluateContinuousMaskScale2D(float localCoverage, float parentCoverage, float elementAlpha,
                                            bool inverted) noexcept {
    if (!IsFiniteFloat2D(localCoverage) || !IsFiniteFloat2D(parentCoverage) || !IsFiniteFloat2D(elementAlpha)) {
        return MakeMaskError(ErrorCode::InvalidArgument, "continuous mask coverage inputs must be finite", 1u);
    }
    const float localClamped = Clamp01(localCoverage);
    const float effLocal = inverted ? (1.0f - localClamped) : localClamped;
    return effLocal * Clamp01(parentCoverage) * Clamp01(elementAlpha);
}

ColorRGBAF2D ApplyContinuousCoveragePremul2D(ColorRGBAF2D premulColor, float k) noexcept {
    const float ck = Clamp01(k);
    return ColorRGBAF2D{premulColor.r * ck, premulColor.g * ck, premulColor.b * ck, premulColor.a * ck};
}

ColorRGBAF2D ApplyContinuousCoverageStraight2D(ColorRGBAF2D straightColor, float k) noexcept {
    const float ck = Clamp01(k);
    return ColorRGBAF2D{straightColor.r, straightColor.g, straightColor.b, straightColor.a * ck};
}

// ============================================================================
// Stencil Pipeline State Table & Bit Allocator (order-mask.md §5)
// ============================================================================

Result<StencilPipelineSpec2D> MakeStencilPipelineSpec2D(StencilOpRole2D role, uint8_t parentReadMask, uint8_t parentRef,
                                                        uint8_t localBit, rhi::Format depthStencilFormat) noexcept {
    if (!HasStencilChannel(depthStencilFormat)) {
        return MakeMaskError(ErrorCode::InvalidArgument, "stencil pipeline requires D24UnormS8Uint attachment", 1u);
    }
    if ((parentRef & parentReadMask) != parentRef) {
        return MakeMaskError(ErrorCode::InvalidArgument, "parentRef must satisfy (parentRef & parentReadMask) == parentRef",
                             2u);
    }
    if (role != StencilOpRole2D::TestIgnoreLocal) {
        if (!IsSingleBitU8(localBit)) {
            return MakeMaskError(ErrorCode::InvalidArgument, "localBit must be a single non-zero stencil bit", 3u);
        }
        if ((parentReadMask & localBit) != 0u) {
            return MakeMaskError(ErrorCode::InvalidArgument, "localBit must be disjoint from parentReadMask", 4u);
        }
    }

    StencilPipelineSpec2D spec{};
    spec.depthStencil.format = depthStencilFormat;
    spec.depthStencil.depthWriteEnabled = false;
    spec.depthStencil.depthCompare = rhi::CompareOp::Always;
    spec.depthStencil.stencilEnabled = true;

    rhi::StencilFaceState face{};
    face.failOp = rhi::StencilOp::Keep;
    face.depthFailOp = rhi::StencilOp::Keep;

    switch (role) {
        case StencilOpRole2D::ClearBit:
            face.compare = rhi::CompareOp::Always;
            face.passOp = rhi::StencilOp::Zero;
            spec.readMask = 0u;
            spec.reference = 0u;
            spec.writeMask = localBit;
            spec.colorWriteMask = 0u;
            break;
        case StencilOpRole2D::WriteUnionMember:
            face.compare = rhi::CompareOp::Equal;
            face.passOp = rhi::StencilOp::Replace;
            spec.readMask = parentReadMask;
            spec.reference = static_cast<uint8_t>(parentRef | localBit);
            spec.writeMask = localBit;
            spec.colorWriteMask = 0u;
            break;
        case StencilOpRole2D::TestVisibleInside:
            face.compare = rhi::CompareOp::Equal;
            face.passOp = rhi::StencilOp::Keep;
            spec.readMask = static_cast<uint8_t>(parentReadMask | localBit);
            spec.reference = static_cast<uint8_t>(parentRef | localBit);
            spec.writeMask = 0u;
            spec.colorWriteMask = 0x0Fu;
            break;
        case StencilOpRole2D::TestVisibleOutside:
            face.compare = rhi::CompareOp::Equal;
            face.passOp = rhi::StencilOp::Keep;
            spec.readMask = static_cast<uint8_t>(parentReadMask | localBit);
            spec.reference = parentRef;
            spec.writeMask = 0u;
            spec.colorWriteMask = 0x0Fu;
            break;
        case StencilOpRole2D::TestIgnoreLocal:
            face.compare = rhi::CompareOp::Equal;
            face.passOp = rhi::StencilOp::Keep;
            spec.readMask = parentReadMask;
            spec.reference = parentRef;
            spec.writeMask = 0u;
            spec.colorWriteMask = 0x0Fu;
            if (parentReadMask == 0u) {
                spec.depthStencil.stencilEnabled = false;
            }
            break;
    }

    spec.depthStencil.stencilReadMask = spec.readMask;
    spec.depthStencil.stencilWriteMask = spec.writeMask;
    spec.depthStencil.stencilReference = spec.reference;
    spec.depthStencil.stencilFront = face;
    spec.depthStencil.stencilBack = face;
    return spec;
}

Result<uint8_t> StencilBitAllocator2D::AllocateBit() noexcept {
    const uint8_t freeMask = AvailableMask();
    if (freeMask == 0u) {
        return MakeMaskError(ErrorCode::OutOfCapacity, "all writable stencil bits exhausted", 1u);
    }
    // Lowest free bit: x & (-x).
    const uint8_t bit = static_cast<uint8_t>(freeMask & static_cast<uint8_t>(~freeMask + 1u));
    m_usedMask = static_cast<uint8_t>(m_usedMask | bit);
    return bit;
}

Result<void> StencilBitAllocator2D::ReleaseBit(uint8_t bit) noexcept {
    if (!IsSingleBitU8(bit) || (m_usedMask & bit) == 0u) {
        return MakeMaskError(ErrorCode::InvalidState, "attempt to release unallocated stencil bit", bit);
    }
    m_usedMask = static_cast<uint8_t>(m_usedMask & ~bit);
    return Result<void>::Success();
}

uint32_t StencilBitAllocator2D::AvailableCount() const noexcept {
    uint8_t v = AvailableMask();
    uint32_t count = 0u;
    while (v != 0u) {
        count += (v & 1u);
        v >>= 1u;
    }
    return count;
}

// ============================================================================
// CPU Reference Evaluator & Sweep-Line Resolver (order-mask.md §4, V08)
// ============================================================================

bool EvaluateSpriteMaskPoint2D(Vec2 point, const Rect2* parentClipRect, Span<const SpriteMaskDef2D> activeMasks,
                               MaskInteraction2D interaction) noexcept {
    // Explicit parent clip constrains ALL three interaction modes (order-mask.md §4).
    if (parentClipRect != nullptr && !PointInRectHalfOpen(point, *parentClipRect)) {
        return false;
    }
    if (interaction == MaskInteraction2D::None) {
        return true;
    }
    bool inUnion = false;
    for (size_t i = 0u; i < activeMasks.Size(); ++i) {
        const SpriteMaskDef2D& m = activeMasks[i];
        bool hit = PointInRectHalfOpen(point, m.boundsRect);
        if (m.inverted) {
            hit = !hit;
        }
        if (hit) {
            inUnion = true;
            break;
        }
    }
    if (interaction == MaskInteraction2D::VisibleInsideMask) {
        return inUnion;
    }
    // VisibleOutsideMask
    return !inUnion;
}

Result<void> MaskSweepResolver2D::Initialize(AllocatorContext allocator, size_t initialCommandCapacity) noexcept {
    if (!allocator.IsValid()) {
        return MakeMaskError(ErrorCode::InvalidArgument, "valid allocator required for MaskSweepResolver2D", 1u);
    }
    m_allocator = allocator;
    m_events = Array<SweepEvent>(allocator);
    m_eventScratch = Array<SweepEvent>(allocator);
    m_commands = Array<MaskCommand2D>(allocator);
    if (!m_events.Reserve(128u) || !m_eventScratch.Reserve(128u) ||
        (initialCommandCapacity > 0u && !m_commands.Reserve(initialCommandCapacity))) {
        return MakeMaskError(ErrorCode::OutOfMemory, "MaskSweepResolver2D initial reserve failed", 2u);
    }
    m_initialized = true;
    Reset();
    return Result<void>::Success();
}

void MaskSweepResolver2D::Reset() noexcept {
    m_events.Clear();
    m_eventScratch.Clear();
    m_commands.Clear();
    m_lastDiagnostics = MaskFailureDiagnostics2D{};
}

bool MaskSweepResolver2D::EventBefore(const SweepEvent& a, const SweepEvent& b) noexcept {
    if (a.layer != b.layer) {
        return a.layer < b.layer;
    }
    if (a.order != b.order) {
        return a.order < b.order;
    }
    if (a.kind != b.kind) {
        return static_cast<uint8_t>(a.kind) < static_cast<uint8_t>(b.kind);
    }
    return a.maskSlot < b.maskSlot;
}

Result<void> MaskSweepResolver2D::EmitCommand(const MaskCommand2D& cmd) noexcept {
    if (m_commands.Size() == m_commands.Capacity()) {
        if (!m_commands.Reserve(NextGrowthMask(m_commands.Capacity(), m_commands.Size() + 1u))) {
            return MakeMaskError(ErrorCode::OutOfMemory, "MaskSweepResolver2D command growth failed", 1u);
        }
    }
    (void)m_commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<MaskSweepSummary2D> MaskSweepResolver2D::ResolveDomain(
    uint32_t domainGroupId, uint32_t maskDepth, uint8_t parentReadMask, uint8_t parentRef,
    const Rect2* parentClipRect, Span<const SpriteMaskDef2D> masks, Span<const MaskReceiver2D> sortedReceivers,
    const MaskCapabilities2D& caps, StencilBitAllocator2D& bitAllocator) noexcept {
    if (!m_initialized) {
        return MakeMaskError(ErrorCode::InvalidState, "MaskSweepResolver2D not initialized", 1u);
    }
    Reset();

    if ((parentRef & parentReadMask) != parentRef) {
        return MakeMaskError(ErrorCode::InvalidArgument, "invalid parentReadMask/parentRef pair", 2u);
    }
    if (masks.Size() > kMaxMasksPerDomain) {
        return MakeMaskError(ErrorCode::OutOfCapacity, "mask count exceeds kMaxMasksPerDomain",
                             static_cast<uint32_t>(masks.Size()));
    }

    // Validate all mask definitions up front (even if emitters write no color).
    bool needsContinuous = false;
    Rect2 allMasksConservativeBounds{};
    for (size_t i = 0u; i < masks.Size(); ++i) {
        const SpriteMaskDef2D& m = masks[i];
        if (!IsFiniteFloat2D(m.alphaThreshold) || m.alphaThreshold < 0.0f || m.alphaThreshold > 1.0f) {
            return MakeMaskError(ErrorCode::InvalidArgument, "SpriteMask alphaThreshold must be finite in [0, 1]",
                                 static_cast<uint32_t>(i));
        }
        if (m.hasCustomRange && LayerOrderLess(m.frontLayer, m.frontOrder, m.backLayer, m.backOrder)) {
            return MakeMaskError(ErrorCode::InvalidArgument, "SpriteMask back range must be <= front range",
                                 static_cast<uint32_t>(i));
        }
        if (m.shapeKind == MaskShapeKind2D::SoftRect) {
            const Result<void> sw = ValidateSoftEdgeWidths2D(m.softEdges);
            if (sw.IsErr()) {
                return sw.GetError();
            }
            if (!m.softEdges.IsZero()) {
                needsContinuous = true;
            }
        } else if (m.shapeKind == MaskShapeKind2D::ContinuousTexture) {
            needsContinuous = true;
        }
        allMasksConservativeBounds = UnionRects(allMasksConservativeBounds, m.boundsRect);
    }

    // Check receiver order (sweep-line requires non-decreasing (sortingLayer, orderInLayer)) and local participation.
    bool anyLocalReceiver = false;
    for (size_t i = 0u; i < sortedReceivers.Size(); ++i) {
        if (i > 0u && LayerOrderLess(sortedReceivers[i].sortingLayer, sortedReceivers[i].orderInLayer,
                                     sortedReceivers[i - 1u].sortingLayer, sortedReceivers[i - 1u].orderInLayer)) {
            return MakeMaskError(ErrorCode::InvalidArgument,
                                 "sortedReceivers must be ordered by non-decreasing (sortingLayer, orderInLayer)",
                                 static_cast<uint32_t>(i));
        }
        if (sortedReceivers[i].interaction != MaskInteraction2D::None) {
            anyLocalReceiver = true;
        }
    }

    MaskSweepSummary2D summary{};
    summary.conservativeBounds = allMasksConservativeBounds;

    if (!anyLocalReceiver || masks.IsEmpty()) {
        // No local masks or no receivers asking for local masks.
        // VisibleInsideMask with empty mask set skips drawing; VisibleOutsideMask & None pass with parent clip only.
        for (size_t i = 0u; i < sortedReceivers.Size(); ++i) {
            const MaskReceiver2D& r = sortedReceivers[i];
            if (r.interaction == MaskInteraction2D::VisibleInsideMask) {
                summary.skippedEmptyInsideCount += 1u;
                continue;
            }
            MaskCommand2D cmd{};
            cmd.kind = MaskCommandKind2D::SetReceiverState;
            cmd.receiverIndex = r.receiverIndex;
            cmd.maskStateId = (parentReadMask == 0u) ? 0u : (1000u + static_cast<uint32_t>(parentReadMask));
            cmd.path = (parentClipRect != nullptr) ? MaskResolutionPath2D::RectClip : MaskResolutionPath2D::None;
            if (parentReadMask != 0u && caps.hasStencilAttachment && HasStencilChannel(caps.depthStencilFormat)) {
                const auto spec = MakeStencilPipelineSpec2D(StencilOpRole2D::TestIgnoreLocal, parentReadMask, parentRef,
                                                            0u, caps.depthStencilFormat);
                if (spec.IsErr()) {
                    return spec.GetError();
                }
                cmd.stencilSpec = spec.Value();
            }
            const auto pushed = EmitCommand(cmd);
            if (pushed.IsErr()) {
                return pushed.GetError();
            }
            summary.receiverStateCount += 1u;
        }
        summary.selectedPath = (parentClipRect != nullptr) ? MaskResolutionPath2D::RectClip : MaskResolutionPath2D::None;
        return summary;
    }

    // Build Enter/Leave sweep events (2 * M).
    const size_t eventCount = masks.Size() * 2u;
    if (m_events.Capacity() < eventCount && !m_events.Reserve(NextGrowthMask(m_events.Capacity(), eventCount))) {
        return MakeMaskError(ErrorCode::OutOfMemory, "sweep event reserve failed", 3u);
    }
    if (m_eventScratch.Capacity() < eventCount &&
        !m_eventScratch.Reserve(NextGrowthMask(m_eventScratch.Capacity(), eventCount))) {
        return MakeMaskError(ErrorCode::OutOfMemory, "sweep event scratch reserve failed", 4u);
    }
    for (size_t i = 0u; i < masks.Size(); ++i) {
        const SpriteMaskDef2D& m = masks[i];
        const int16_t bLayer = m.hasCustomRange ? m.backLayer : INT16_MIN;
        const int16_t bOrder = m.hasCustomRange ? m.backOrder : INT16_MIN;
        const int16_t fLayer = m.hasCustomRange ? m.frontLayer : INT16_MAX;
        const int16_t fOrder = m.hasCustomRange ? m.frontOrder : INT16_MAX;
        (void)m_events.TryPushBack(SweepEvent{bLayer, bOrder, SweepEventKind::Enter, static_cast<uint32_t>(i)});
        (void)m_events.TryPushBack(SweepEvent{fLayer, fOrder, SweepEventKind::Leave, static_cast<uint32_t>(i)});
        (void)m_eventScratch.TryPushBack(SweepEvent{});
        (void)m_eventScratch.TryPushBack(SweepEvent{});
    }

    // Iterative bottom-up stable merge sort on sweep events.
    if (eventCount > 1u) {
        SweepEvent* src = m_events.Data();
        SweepEvent* dst = m_eventScratch.Data();
        bool swapped = false;
        for (size_t width = 1u; width < eventCount;) {
            for (size_t left = 0u; left < eventCount;) {
                const size_t mid = (width < eventCount - left) ? (left + width) : eventCount;
                const size_t right = (width < eventCount - mid) ? (mid + width) : eventCount;
                size_t a = left;
                size_t b = mid;
                size_t out = left;
                while (a < mid && b < right) {
                    if (EventBefore(src[b], src[a])) {
                        dst[out++] = src[b++];
                    } else {
                        dst[out++] = src[a++];
                    }
                }
                while (a < mid) dst[out++] = src[a++];
                while (b < right) dst[out++] = src[b++];
                left = right;
            }
            SweepEvent* tmp = src;
            src = dst;
            dst = tmp;
            swapped = !swapped;
            if (width > eventCount / 2u) {
                break;
            }
            width *= 2u;
        }
        if (swapped) {
            std::memcpy(m_events.Data(), m_eventScratch.Data(), eventCount * sizeof(SweepEvent));
        }
    }

    // Select execution path: Stencil (hard shapes) vs DirectMaskSample vs CoverageTarget vs Preflight Reject.
    uint32_t attemptedPaths = 0u;
    uint8_t allocatedBit = 0u;
    MaskResolutionPath2D chosenPath = MaskResolutionPath2D::Rejected;

    if (!needsContinuous) {
        attemptedPaths |= kMaskAttemptStencil;
        if (caps.hasStencilAttachment && HasStencilChannel(caps.depthStencilFormat)) {
            const Result<uint8_t> bitRes = bitAllocator.AllocateBit();
            if (bitRes.IsOk()) {
                allocatedBit = bitRes.Value();
                chosenPath = MaskResolutionPath2D::Stencil;
            }
        }
    }

    if (chosenPath == MaskResolutionPath2D::Rejected) {
        // Stencil unavailable, exhausted, or continuous coverage required -> attempt legal fallback paths.
        attemptedPaths |= kMaskAttemptDirectSample;
        if (caps.allowDirectMaskSample && caps.availableSamplerUnits >= 1u && masks.Size() == 1u) {
            chosenPath = MaskResolutionPath2D::DirectMaskSample;
        } else {
            attemptedPaths |= kMaskAttemptCoverageTarget;
            if (caps.allowCoverageTarget && caps.availableCoverageTargets >= 1u &&
                (!needsContinuous || masks.Size() <= 1u || caps.supportsMaxBlendForContinuousUnion)) {
                chosenPath = MaskResolutionPath2D::CoverageTarget;
            }
        }
    }

    if (chosenPath == MaskResolutionPath2D::Rejected) {
        m_lastDiagnostics.viewportId = caps.viewportId;
        m_lastDiagnostics.targetEpoch = caps.targetEpoch;
        m_lastDiagnostics.domainGroupId = domainGroupId;
        m_lastDiagnostics.maskDepth = maskDepth;
        m_lastDiagnostics.availableStencilMask = bitAllocator.AvailableMask();
        m_lastDiagnostics.availableSamplerUnits = caps.availableSamplerUnits;
        m_lastDiagnostics.attemptedPathsMask = attemptedPaths;
        m_lastDiagnostics.errorCode = ErrorCode::OutOfCapacity;
        m_lastDiagnostics.reason =
            needsContinuous ? "continuous mask requires direct-sample or coverage target fallback"
                            : "stencil bits exhausted and no legal equivalent fallback available";
        return MakeMaskError(ErrorCode::OutOfCapacity, m_lastDiagnostics.reason, domainGroupId);
    }

    summary.selectedPath = chosenPath;
    summary.allocatedBit = allocatedBit;

    // Helper to release stencil bit on any mid-way OOM error so retry never leaks stencil state.
    auto cleanupOnError = [&]() noexcept {
        if (allocatedBit != 0u) {
            (void)bitAllocator.ReleaseBit(allocatedBit);
        }
        m_commands.Clear();
    };

    FixedArray<uint64_t, kBitsetWords> activeBits{};
    FixedArray<uint64_t, kBitsetWords> builtBits{};
    bool bitInitialized = false;
    bool bitHasDirtyContent = false;
    Rect2 dirtyUnionBounds{};
    size_t evCursor = 0u;
    uint32_t nextMaskStateId = 1u;

    auto isActiveEmpty = [&]() noexcept -> bool {
        for (size_t w = 0u; w < kBitsetWords; ++w) {
            if (activeBits[w] != 0u) {
                return false;
            }
        }
        return true;
    };

    auto activeEqualsBuilt = [&]() noexcept -> bool {
        for (size_t w = 0u; w < kBitsetWords; ++w) {
            if (activeBits[w] != builtBits[w]) {
                return false;
            }
        }
        return true;
    };

    for (size_t ri = 0u; ri < sortedReceivers.Size(); ++ri) {
        const MaskReceiver2D& rec = sortedReceivers[ri];

        // Advance Enter events with key <= receiver (Enter precedes Receiver at equal key),
        // and Leave events with key < receiver (Leave follows Receiver at equal key).
        while (evCursor < eventCount) {
            const SweepEvent& ev = *m_events.TryGet(evCursor);
            const bool shouldProcess =
                (ev.kind == SweepEventKind::Enter)
                    ? LayerOrderLessEq(ev.layer, ev.order, rec.sortingLayer, rec.orderInLayer)
                    : LayerOrderLess(ev.layer, ev.order, rec.sortingLayer, rec.orderInLayer);
            if (!shouldProcess) {
                break;
            }
            const size_t word = ev.maskSlot >> 6u;
            const uint64_t maskBit = UINT64_C(1) << (ev.maskSlot & 63u);
            if (ev.kind == SweepEventKind::Enter) {
                activeBits[word] |= maskBit;
            } else {
                activeBits[word] &= ~maskBit;
            }
            ++evCursor;
        }

        if (rec.interaction == MaskInteraction2D::None) {
            MaskCommand2D cmd{};
            cmd.kind = MaskCommandKind2D::SetReceiverState;
            cmd.receiverIndex = rec.receiverIndex;
            cmd.maskStateId = 0u;
            cmd.path = chosenPath;
            if (chosenPath == MaskResolutionPath2D::Stencil) {
                const auto spec = MakeStencilPipelineSpec2D(StencilOpRole2D::TestIgnoreLocal, parentReadMask, parentRef,
                                                            0u, caps.depthStencilFormat);
                if (spec.IsErr()) {
                    cleanupOnError();
                    return spec.GetError();
                }
                cmd.stencilSpec = spec.Value();
            }
            if (EmitCommand(cmd).IsErr()) {
                cleanupOnError();
                return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit ignore receiver state", rec.receiverIndex);
            }
            summary.receiverStateCount += 1u;
            continue;
        }

        const bool emptyNow = isActiveEmpty();
        if (emptyNow) {
            if (rec.interaction == MaskInteraction2D::VisibleInsideMask) {
                summary.skippedEmptyInsideCount += 1u;
                continue;
            }
            // VisibleOutsideMask with zero active masks draws everywhere inside parent clip.
            // Use a stable reserved maskStateId (2u) so consecutive empty-outside receivers can batch cleanly.
            MaskCommand2D cmd{};
            cmd.kind = MaskCommandKind2D::SetReceiverState;
            cmd.receiverIndex = rec.receiverIndex;
            cmd.maskStateId = static_cast<uint32_t>(MaskInteraction2D::VisibleOutsideMask);
            cmd.path = chosenPath;
            if (chosenPath == MaskResolutionPath2D::Stencil) {
                const auto spec = MakeStencilPipelineSpec2D(StencilOpRole2D::TestIgnoreLocal, parentReadMask, parentRef,
                                                            0u, caps.depthStencilFormat);
                if (spec.IsErr()) {
                    cleanupOnError();
                    return spec.GetError();
                }
                cmd.stencilSpec = spec.Value();
            }
            if (EmitCommand(cmd).IsErr()) {
                cleanupOnError();
                return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit outside-empty receiver state",
                                     rec.receiverIndex);
            }
            summary.receiverStateCount += 1u;
            continue;
        }

        // Non-empty active set with a real local receiver: rebuild union only if active set changed!
        if (!bitInitialized || !activeEqualsBuilt()) {
            if (chosenPath == MaskResolutionPath2D::Stencil) {
                if (bitHasDirtyContent) {
                    const auto clearSpec = MakeStencilPipelineSpec2D(StencilOpRole2D::ClearBit, parentReadMask,
                                                                     parentRef, allocatedBit, caps.depthStencilFormat);
                    if (clearSpec.IsErr()) {
                        cleanupOnError();
                        return clearSpec.GetError();
                    }
                    MaskCommand2D clr{};
                    clr.kind = MaskCommandKind2D::ClearStencilBit;
                    clr.allocatedBit = allocatedBit;
                    clr.stencilSpec = clearSpec.Value();
                    clr.path = chosenPath;
                    clr.conservativeClearRect = dirtyUnionBounds;
                    if (EmitCommand(clr).IsErr()) {
                        cleanupOnError();
                        return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit stencil clear", rec.receiverIndex);
                    }
                    summary.stencilClearCount += 1u;
                    dirtyUnionBounds = Rect2{};
                }

                const auto writeSpec = MakeStencilPipelineSpec2D(StencilOpRole2D::WriteUnionMember, parentReadMask,
                                                                 parentRef, allocatedBit, caps.depthStencilFormat);
                if (writeSpec.IsErr()) {
                    cleanupOnError();
                    return writeSpec.GetError();
                }
                for (size_t mIdx = 0u; mIdx < masks.Size(); ++mIdx) {
                    const size_t word = mIdx >> 6u;
                    const uint64_t maskBit = UINT64_C(1) << (mIdx & 63u);
                    if ((activeBits[word] & maskBit) != 0u) {
                        MaskCommand2D wr{};
                        wr.kind = MaskCommandKind2D::WriteMaskMember;
                        wr.maskId = masks[mIdx].maskId;
                        wr.allocatedBit = allocatedBit;
                        wr.stencilSpec = writeSpec.Value();
                        wr.path = chosenPath;
                        wr.conservativeClearRect = masks[mIdx].boundsRect;
                        if (EmitCommand(wr).IsErr()) {
                            cleanupOnError();
                            return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit stencil write",
                                                 masks[mIdx].maskId);
                        }
                        summary.stencilWriteCount += 1u;
                        dirtyUnionBounds = UnionRects(dirtyUnionBounds, masks[mIdx].boundsRect);
                    }
                }
                bitHasDirtyContent = true;
            } else {
                // DirectMaskSample or CoverageTarget fallback path.
                MaskCommand2D fb{};
                fb.kind = MaskCommandKind2D::ActivateCoverageFallback;
                fb.path = chosenPath;
                fb.maskStateId = nextMaskStateId;
                fb.conservativeClearRect = allMasksConservativeBounds;
                if (EmitCommand(fb).IsErr()) {
                    cleanupOnError();
                    return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit coverage fallback", rec.receiverIndex);
                }
                for (size_t mIdx = 0u; mIdx < masks.Size(); ++mIdx) {
                    const size_t word = mIdx >> 6u;
                    const uint64_t maskBit = UINT64_C(1) << (mIdx & 63u);
                    if ((activeBits[word] & maskBit) != 0u) {
                        MaskCommand2D wr{};
                        wr.kind = MaskCommandKind2D::WriteMaskMember;
                        wr.maskId = masks[mIdx].maskId;
                        wr.path = chosenPath;
                        wr.conservativeClearRect = masks[mIdx].boundsRect;
                        if (EmitCommand(wr).IsErr()) {
                            cleanupOnError();
                            return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit fallback mask write",
                                                 masks[mIdx].maskId);
                        }
                    }
                }
            }
            builtBits = activeBits;
            bitInitialized = true;
            summary.unionRebuildCount += 1u;
            ++nextMaskStateId;
        }

        MaskCommand2D testCmd{};
        testCmd.kind = MaskCommandKind2D::SetReceiverState;
        testCmd.receiverIndex = rec.receiverIndex;
        testCmd.allocatedBit = allocatedBit;
        testCmd.maskStateId = (nextMaskStateId << 2u) | static_cast<uint32_t>(rec.interaction);
        testCmd.path = chosenPath;
        if (chosenPath == MaskResolutionPath2D::Stencil) {
            const StencilOpRole2D role = (rec.interaction == MaskInteraction2D::VisibleInsideMask)
                                             ? StencilOpRole2D::TestVisibleInside
                                             : StencilOpRole2D::TestVisibleOutside;
            const auto testSpec =
                MakeStencilPipelineSpec2D(role, parentReadMask, parentRef, allocatedBit, caps.depthStencilFormat);
            if (testSpec.IsErr()) {
                cleanupOnError();
                return testSpec.GetError();
            }
            testCmd.stencilSpec = testSpec.Value();
        }
        if (EmitCommand(testCmd).IsErr()) {
            cleanupOnError();
            return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit receiver stencil test", rec.receiverIndex);
        }
        summary.receiverStateCount += 1u;
    }

    // Final cleanup: emit exit ClearBit across full dirty union bounds and release bit!
    if (chosenPath == MaskResolutionPath2D::Stencil) {
        if (bitHasDirtyContent) {
            const auto clearSpec = MakeStencilPipelineSpec2D(StencilOpRole2D::ClearBit, parentReadMask, parentRef,
                                                             allocatedBit, caps.depthStencilFormat);
            if (clearSpec.IsErr()) {
                cleanupOnError();
                return clearSpec.GetError();
            }
            MaskCommand2D clr{};
            clr.kind = MaskCommandKind2D::ClearStencilBit;
            clr.allocatedBit = allocatedBit;
            clr.stencilSpec = clearSpec.Value();
            clr.path = chosenPath;
            clr.conservativeClearRect = dirtyUnionBounds;
            if (EmitCommand(clr).IsErr()) {
                cleanupOnError();
                return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit final stencil clear", domainGroupId);
            }
            summary.stencilClearCount += 1u;
        }
        MaskCommand2D rel{};
        rel.kind = MaskCommandKind2D::ReleaseStencilBit;
        rel.allocatedBit = allocatedBit;
        rel.path = chosenPath;
        if (EmitCommand(rel).IsErr()) {
            cleanupOnError();
            return MakeMaskError(ErrorCode::OutOfMemory, "failed to emit stencil bit release", domainGroupId);
        }
        (void)bitAllocator.ReleaseBit(allocatedBit);
    }

    return summary;
}

} // namespace nova::render
