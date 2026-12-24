#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sync/resource_state.hpp"

namespace nova::render {

inline constexpr rhi::u32 kMaxRenderTargetSampleCount = 8u;
inline constexpr rhi::u32 kDefaultTransientPoolMaxEntries = 16u;
inline constexpr rhi::u64 kDefaultTransientPoolMaxResidentBytes = UINT64_C(64) * 1024u * 1024u;
inline constexpr rhi::u32 kAllRenderTargetTextureUsageBits =
        static_cast<rhi::u32>(rhi::TextureUsage::Sampled) |
        static_cast<rhi::u32>(rhi::TextureUsage::ColorAttachment) |
        static_cast<rhi::u32>(rhi::TextureUsage::DepthStencilAttachment) |
        static_cast<rhi::u32>(rhi::TextureUsage::Storage) |
        static_cast<rhi::u32>(rhi::TextureUsage::CopySrc) |
        static_cast<rhi::u32>(rhi::TextureUsage::CopyDst) |
        static_cast<rhi::u32>(rhi::TextureUsage::Present);

struct RenderTargetDesc {
    rhi::Extent2D extent{0, 0};
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool hasDepth = true;
    rhi::Format depthFormat = rhi::Format::D32Float;
    rhi::u32 sampleCount = 1;
    // Optional explicit usages & stencil view (TextureUsage::None uses default target usages).
    rhi::TextureUsage colorUsage = rhi::TextureUsage::None;
    rhi::TextureUsage depthUsage = rhi::TextureUsage::None;
    rhi::TextureAspect depthViewAspect = rhi::TextureAspect::Depth;
    bool hasStencilView = false;

    [[nodiscard]] constexpr bool operator==(const RenderTargetDesc& other) const noexcept {
        return extent.width == other.extent.width && extent.height == other.extent.height &&
               colorFormat == other.colorFormat && hasDepth == other.hasDepth &&
               (!hasDepth || (depthFormat == other.depthFormat && depthUsage == other.depthUsage &&
                              depthViewAspect == other.depthViewAspect && hasStencilView == other.hasStencilView)) &&
               sampleCount == other.sampleCount && colorUsage == other.colorUsage;
    }
    [[nodiscard]] constexpr bool operator!=(const RenderTargetDesc& other) const noexcept { return !(*this == other); }
};

[[nodiscard]] constexpr bool IsValidRenderTargetSampleCount(rhi::u32 sampleCount) noexcept {
    return sampleCount != 0u && sampleCount <= kMaxRenderTargetSampleCount && (sampleCount & (sampleCount - 1u)) == 0u;
}

[[nodiscard]] constexpr rhi::u8 RenderTargetSampleCountBit(rhi::u32 sampleCount) noexcept {
    switch (sampleCount) {
        case 1u: return 0x01u;
        case 2u: return 0x02u;
        case 4u: return 0x04u;
        case 8u: return 0x08u;
        default: return 0u;
    }
}

[[nodiscard]] constexpr bool HasOnlyKnownRenderTargetTextureUsage(rhi::TextureUsage usage) noexcept {
    return (static_cast<rhi::u32>(usage) & ~kAllRenderTargetTextureUsageBits) == 0u;
}

[[nodiscard]] constexpr bool IsValidRenderTargetDepthViewAspect(rhi::Format depthFormat,
                                                                rhi::TextureAspect aspect) noexcept {
    switch (aspect) {
        case rhi::TextureAspect::Depth: return rhi::IsDepthFormatEnum(depthFormat);
        case rhi::TextureAspect::Stencil: return rhi::IsStencilFormatEnum(depthFormat);
        case rhi::TextureAspect::All: return rhi::IsDepthFormatEnum(depthFormat) || rhi::IsStencilFormatEnum(depthFormat);
        case rhi::TextureAspect::Color:
        default: return false;
    }
}

[[nodiscard]] constexpr bool IsValidRenderTargetDescBasic(const RenderTargetDesc& desc) noexcept {
    if (desc.extent.width == 0u || desc.extent.height == 0u) {
        return false;
    }
    if (!IsValidRenderTargetSampleCount(desc.sampleCount)) {
        return false;
    }
    if (!rhi::IsColorFormatEnum(desc.colorFormat)) {
        return false;
    }
    if (desc.colorUsage != rhi::TextureUsage::None) {
        if (!HasOnlyKnownRenderTargetTextureUsage(desc.colorUsage) ||
            !rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::ColorAttachment) ||
            rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::DepthStencilAttachment)) {
            return false;
        }
        if (desc.sampleCount > 1u &&
            (rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::Sampled) ||
             rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::Storage) ||
             rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::CopyDst) ||
             rhi::HasUsage(desc.colorUsage, rhi::TextureUsage::Present))) {
            return false;
        }
    }
    if (desc.hasDepth) {
        if (!rhi::IsDepthFormatEnum(desc.depthFormat) && !rhi::IsStencilFormatEnum(desc.depthFormat)) {
            return false;
        }
        if (!IsValidRenderTargetDepthViewAspect(desc.depthFormat, desc.depthViewAspect)) {
            return false;
        }
        if (desc.hasStencilView && !rhi::IsStencilFormatEnum(desc.depthFormat)) {
            return false;
        }
        if (desc.depthUsage != rhi::TextureUsage::None) {
            if (!HasOnlyKnownRenderTargetTextureUsage(desc.depthUsage) ||
                !rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::DepthStencilAttachment) ||
                rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::ColorAttachment) ||
                rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::Present)) {
                return false;
            }
            if (desc.sampleCount > 1u &&
                (rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::Sampled) ||
                 rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::Storage) ||
                 rhi::HasUsage(desc.depthUsage, rhi::TextureUsage::CopyDst))) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] constexpr bool CheckedRenderTargetPixelCountU64(rhi::Extent2D extent, rhi::u64& outPixels) noexcept {
    if (extent.width == 0u || extent.height == 0u) {
        outPixels = 0u;
        return false;
    }
    outPixels = static_cast<rhi::u64>(extent.width) * static_cast<rhi::u64>(extent.height);
    return true;
}

[[nodiscard]] constexpr bool CheckedRenderTargetSampleCountU64(rhi::Extent2D extent, rhi::u32 sampleCount,
                                                               rhi::u64& outSamples) noexcept {
    if (!IsValidRenderTargetSampleCount(sampleCount)) {
        return false;
    }
    rhi::u64 pixels = 0u;
    if (!CheckedRenderTargetPixelCountU64(extent, pixels)) {
        return false;
    }
    const rhi::u64 samples = static_cast<rhi::u64>(sampleCount);
    if (pixels > UINT64_MAX / samples) {
        return false;
    }
    outSamples = pixels * samples;
    return true;
}

enum class OutputTargetRoute : rhi::u8 {
    SuspendedZeroArea = 0,
    DirectDefaultFramebuffer = 1,
    ManagedOffscreenTarget = 2,
};

[[nodiscard]] constexpr bool IsKnownOutputTargetRoute(OutputTargetRoute route) noexcept {
    return static_cast<rhi::u8>(route) <= static_cast<rhi::u8>(OutputTargetRoute::ManagedOffscreenTarget);
}

[[nodiscard]] const char* OutputTargetRouteName(OutputTargetRoute route) noexcept;

enum class DirectOutputBlocker : rhi::u32 {
    None = 0u,
    ZeroExtent = 1u << 0,
    DirectOutputDisabled = 1u << 1,
    SurfaceUnavailable = 1u << 2,
    RequiresPostProcess = 1u << 3,
    RequiresIntermediateSample = 1u << 4,
    RequiresResolutionScaling = 1u << 5,
    RequiresColorConversion = 1u << 6,
    RequiresReadback = 1u << 7,
    RequiresRollbackIsolation = 1u << 8,
    HostBlitActive = 1u << 9,
    SampleCountMismatch = 1u << 10,
};

inline constexpr rhi::u32 kAllDirectOutputBlockerBits = (1u << 11) - 1u;

[[nodiscard]] constexpr DirectOutputBlocker operator|(DirectOutputBlocker a, DirectOutputBlocker b) noexcept {
    return static_cast<DirectOutputBlocker>(static_cast<rhi::u32>(a) | static_cast<rhi::u32>(b));
}
[[nodiscard]] constexpr DirectOutputBlocker operator&(DirectOutputBlocker a, DirectOutputBlocker b) noexcept {
    return static_cast<DirectOutputBlocker>(static_cast<rhi::u32>(a) & static_cast<rhi::u32>(b));
}
constexpr DirectOutputBlocker& operator|=(DirectOutputBlocker& a, DirectOutputBlocker b) noexcept {
    a = a | b;
    return a;
}
constexpr DirectOutputBlocker& operator&=(DirectOutputBlocker& a, DirectOutputBlocker b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr DirectOutputBlocker AllDirectOutputBlockers() noexcept {
    return static_cast<DirectOutputBlocker>(kAllDirectOutputBlockerBits);
}
[[nodiscard]] constexpr bool HasDirectOutputBlocker(DirectOutputBlocker set, DirectOutputBlocker flag) noexcept {
    return (static_cast<rhi::u32>(set) & static_cast<rhi::u32>(flag)) != 0u;
}
[[nodiscard]] constexpr bool HasAnyDirectOutputBlocker(DirectOutputBlocker blockers) noexcept {
    return blockers != DirectOutputBlocker::None;
}
[[nodiscard]] constexpr bool IsValidDirectOutputBlockerMask(DirectOutputBlocker blockers) noexcept {
    return (static_cast<rhi::u32>(blockers) & ~kAllDirectOutputBlockerBits) == 0u;
}
[[nodiscard]] const char* PrimaryDirectOutputBlockerName(DirectOutputBlocker blockers) noexcept;

struct OutputTargetRequest {
    rhi::Extent2D surfaceExtent{0, 0};
    rhi::Extent2D renderExtent{0, 0};
    rhi::u32 targetSampleCount = 1;
    rhi::u32 surfaceSampleCount = 1;
    bool allowDirectDefaultFramebuffer = false;
    bool surfaceAvailable = true;
    bool hasPostProcess = false;
    bool requiresIntermediateSample = false;
    bool requiresColorConversion = false;
    bool hasReadback = false;
    bool requiresRollbackIsolation = false;
    bool hostBlitActive = false;
};

struct OutputTargetDecision {
    OutputTargetRoute route = OutputTargetRoute::ManagedOffscreenTarget;
    DirectOutputBlocker blockers = DirectOutputBlocker::None;
    bool singlePresenterConfirmed = true;
};

[[nodiscard]] constexpr bool IsValidOutputTargetDecision(const OutputTargetDecision& decision) noexcept {
    if (!IsKnownOutputTargetRoute(decision.route) || !IsValidDirectOutputBlockerMask(decision.blockers)) {
        return false;
    }
    switch (decision.route) {
        case OutputTargetRoute::SuspendedZeroArea:
            return HasDirectOutputBlocker(decision.blockers, DirectOutputBlocker::ZeroExtent);
        case OutputTargetRoute::DirectDefaultFramebuffer:
            return decision.blockers == DirectOutputBlocker::None && decision.singlePresenterConfirmed;
        case OutputTargetRoute::ManagedOffscreenTarget:
            return decision.blockers != DirectOutputBlocker::None;
    }
    return false;
}

// Selects between zero-area pause, safe direct FBO 0 output, or managed offscreen target
// + single final present (RFC-0013 §04 / §07). Never allows dual presenters when hostBlitActive.
[[nodiscard]] OutputTargetDecision SelectOutputTargetRoute(const OutputTargetRequest& request) noexcept;

// Owns a color texture (and optional depth texture) plus their default views.
class RenderTarget {
public:
    RenderTarget() noexcept = default;
    ~RenderTarget() = default;
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;
    RenderTarget(RenderTarget&& other) noexcept;
    RenderTarget& operator=(RenderTarget&& other) noexcept;

    [[nodiscard]] Result<void> Create(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept;
    [[nodiscard]] Result<void> Destroy(rhi::IDevice& device) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_color.IsValid() && m_colorView.IsValid(); }
    [[nodiscard]] bool HasDepth() const noexcept { return m_hasDepth; }
    [[nodiscard]] bool HasStencilView() const noexcept { return m_stencilView.IsValid(); }
    [[nodiscard]] rhi::Extent2D Extent() const noexcept { return m_extent; }
    [[nodiscard]] rhi::Format ColorFormat() const noexcept { return m_colorFormat; }
    [[nodiscard]] rhi::Format DepthFormat() const noexcept { return m_depthFormat; }
    [[nodiscard]] rhi::u32 SampleCount() const noexcept { return m_sampleCount; }
    [[nodiscard]] rhi::TextureUsage ColorUsage() const noexcept { return m_colorUsage; }
    [[nodiscard]] rhi::TextureUsage DepthUsage() const noexcept { return m_depthUsage; }
    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept { return m_color; }
    [[nodiscard]] rhi::TextureViewHandle ColorView() const noexcept { return m_colorView; }
    [[nodiscard]] rhi::TextureHandle DepthTexture() const noexcept { return m_depth; }
    [[nodiscard]] rhi::TextureViewHandle DepthView() const noexcept { return m_depthView; }
    [[nodiscard]] rhi::TextureViewHandle StencilView() const noexcept { return m_stencilView; }
    [[nodiscard]] rhi::u64 Generation() const noexcept { return m_generation; }
    [[nodiscard]] rhi::u64 EstimatedBytes() const noexcept;

private:
    void ResetFields() noexcept;

    rhi::TextureHandle m_color{};
    rhi::TextureHandle m_depth{};
    rhi::TextureViewHandle m_colorView{};
    rhi::TextureViewHandle m_depthView{};
    rhi::TextureViewHandle m_stencilView{};
    rhi::Extent2D m_extent{0, 0};
    rhi::Format m_colorFormat = rhi::Format::Undefined;
    rhi::Format m_depthFormat = rhi::Format::Undefined;
    rhi::TextureUsage m_colorUsage = rhi::TextureUsage::None;
    rhi::TextureUsage m_depthUsage = rhi::TextureUsage::None;
    rhi::u32 m_sampleCount = 1;
    rhi::u64 m_generation = 0;
    bool m_hasDepth = false;
};

// Graph-owned pool for transient offscreen targets (RFC-0013 §03 / Renderer2D §4).
// Matches exact target descriptions and requires same-epoch GPU fence completion
// via device.IsComplete(token) before reusing a released entry (never infers
// completion from idle frame count).
class TransientRenderTargetPool {
public:
    TransientRenderTargetPool() noexcept = default;
    ~TransientRenderTargetPool() = default;
    TransientRenderTargetPool(const TransientRenderTargetPool&) = delete;
    TransientRenderTargetPool& operator=(const TransientRenderTargetPool&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::u32 maxEntries = 16u,
                                          rhi::u64 maxResidentBytes = UINT64_C(64) * 1024u * 1024u) noexcept;
    [[nodiscard]] Result<rhi::u32> Acquire(rhi::IDevice& device, const RenderTargetDesc& desc) noexcept;
    [[nodiscard]] Result<void> Release(rhi::u32 entryIndex, rhi::SubmissionToken retireToken) noexcept;
    [[nodiscard]] Result<void> ReclaimCompleted(rhi::IDevice& device, rhi::u64 targetMaxResidentBytes = 0u) noexcept;
    [[nodiscard]] Result<void> Reset(rhi::IDevice& device) noexcept;

    [[nodiscard]] const RenderTarget* TryGet(rhi::u32 entryIndex) const noexcept;
    [[nodiscard]] RenderTarget* TryGet(rhi::u32 entryIndex) noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] rhi::u32 EntryCount() const noexcept { return static_cast<rhi::u32>(m_entries.Size()); }
    [[nodiscard]] rhi::u32 ActiveCount() const noexcept { return m_activeCount; }
    [[nodiscard]] rhi::u64 ResidentBytes() const noexcept { return m_residentBytes; }
    [[nodiscard]] rhi::u64 ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] rhi::u64 PeakConcurrentBytes() const noexcept { return m_peakConcurrentBytes; }
    [[nodiscard]] rhi::u64 AcquireHits() const noexcept { return m_acquireHits; }
    [[nodiscard]] rhi::u64 AcquireMisses() const noexcept { return m_acquireMisses; }

private:
    struct PoolEntry {
        RenderTarget target;
        RenderTargetDesc desc{};
        rhi::u32 deviceEpoch = 0;
        rhi::u64 estimatedBytes = 0;
        rhi::SubmissionToken retireToken{};
        bool inUse = false;
        bool hasRetireToken = false;
    };

    AllocatorContext m_allocator{};
    Array<PoolEntry> m_entries;
    rhi::u32 m_maxEntries = 16u;
    rhi::u64 m_maxResidentBytes = UINT64_C(64) * 1024u * 1024u;
    rhi::u32 m_activeCount = 0;
    rhi::u64 m_residentBytes = 0;
    rhi::u64 m_activeBytes = 0;
    rhi::u64 m_peakConcurrentBytes = 0;
    rhi::u64 m_acquireHits = 0;
    rhi::u64 m_acquireMisses = 0;
    bool m_initialized = false;
};

// Window/main render-target lifecycle: resizing creates a new pair of targets,
// recomputes attachments, and retires old handles through the device's
// fence-gated deferred deletion queue so in-flight submissions keep them alive.
class WindowRenderTargets {
public:
    WindowRenderTargets() noexcept = default;
    ~WindowRenderTargets() = default;
    WindowRenderTargets(const WindowRenderTargets&) = delete;
    WindowRenderTargets& operator=(const WindowRenderTargets&) = delete;

    [[nodiscard]] Result<void> Resize(rhi::IDevice& device, rhi::Extent2D extent,
                                      rhi::Format colorFormat = rhi::Format::RGBA8Unorm,
                                      rhi::Format depthFormat = rhi::Format::D32Float) noexcept;
    [[nodiscard]] Result<void> Release(rhi::IDevice& device) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_current.IsValid(); }
    [[nodiscard]] rhi::Extent2D Extent() const noexcept { return m_extent; }
    [[nodiscard]] const RenderTarget& Current() const noexcept { return m_current; }
    [[nodiscard]] RenderTarget& Current() noexcept { return m_current; }
    [[nodiscard]] rhi::u64 Generation() const noexcept { return m_generation; }
    [[nodiscard]] rhi::u32 ResizeCount() const noexcept { return m_resizeCount; }

private:
    RenderTarget m_current;
    rhi::Extent2D m_extent{0, 0};
    rhi::u64 m_generation = 0;
    rhi::u32 m_resizeCount = 0;
};

// ABI / layout, ownership, and constexpr validator invariants.
static_assert(sizeof(OutputTargetRoute) == sizeof(rhi::u8) &&
                      std::is_same_v<std::underlying_type_t<OutputTargetRoute>, rhi::u8>,
              "OutputTargetRoute must remain 8-bit");
static_assert(sizeof(DirectOutputBlocker) == sizeof(rhi::u32) &&
                      std::is_same_v<std::underlying_type_t<DirectOutputBlocker>, rhi::u32>,
              "DirectOutputBlocker must remain 32-bit");
static_assert(std::is_trivially_copyable_v<RenderTargetDesc> && std::is_standard_layout_v<RenderTargetDesc>,
              "RenderTargetDesc must remain trivially copyable and standard layout");
static_assert(sizeof(RenderTargetDesc) == 32u && alignof(RenderTargetDesc) == 4u, "RenderTargetDesc ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<OutputTargetRequest> && std::is_standard_layout_v<OutputTargetRequest>,
              "OutputTargetRequest must remain trivially copyable and standard layout");
static_assert(sizeof(OutputTargetRequest) == 32u && alignof(OutputTargetRequest) == 4u,
              "OutputTargetRequest ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<OutputTargetDecision> && std::is_standard_layout_v<OutputTargetDecision>,
              "OutputTargetDecision must remain trivially copyable and standard layout");
static_assert(sizeof(OutputTargetDecision) == 12u && alignof(OutputTargetDecision) == 4u,
              "OutputTargetDecision ABI layout mismatch");
static_assert(!std::is_copy_constructible_v<RenderTarget> && !std::is_copy_assignable_v<RenderTarget> &&
                      std::is_nothrow_move_constructible_v<RenderTarget> &&
                      std::is_nothrow_move_assignable_v<RenderTarget>,
              "RenderTarget must be non-copyable and nothrow movable");
static_assert(!std::is_copy_constructible_v<TransientRenderTargetPool> &&
                      !std::is_copy_assignable_v<TransientRenderTargetPool> &&
                      !std::is_move_constructible_v<TransientRenderTargetPool> &&
                      !std::is_move_assignable_v<TransientRenderTargetPool>,
              "TransientRenderTargetPool must be non-copyable and non-movable");
static_assert(!std::is_copy_constructible_v<WindowRenderTargets> && !std::is_copy_assignable_v<WindowRenderTargets> &&
                      !std::is_move_constructible_v<WindowRenderTargets> &&
                      !std::is_move_assignable_v<WindowRenderTargets>,
              "WindowRenderTargets must be non-copyable and non-movable");

static_assert(IsValidRenderTargetSampleCount(1u) && IsValidRenderTargetSampleCount(2u) &&
              IsValidRenderTargetSampleCount(4u) && IsValidRenderTargetSampleCount(8u));
static_assert(!IsValidRenderTargetSampleCount(0u) && !IsValidRenderTargetSampleCount(3u) &&
              !IsValidRenderTargetSampleCount(16u));
static_assert(RenderTargetSampleCountBit(1u) == 0x01u && RenderTargetSampleCountBit(4u) == 0x04u &&
              RenderTargetSampleCountBit(8u) == 0x08u && RenderTargetSampleCountBit(3u) == 0u);
static_assert(IsKnownOutputTargetRoute(OutputTargetRoute::SuspendedZeroArea) &&
              IsKnownOutputTargetRoute(OutputTargetRoute::ManagedOffscreenTarget) &&
              !IsKnownOutputTargetRoute(static_cast<OutputTargetRoute>(3u)));
static_assert(IsValidDirectOutputBlockerMask(AllDirectOutputBlockers()));
static_assert(!IsValidDirectOutputBlockerMask(static_cast<DirectOutputBlocker>(1u << 11)));
static_assert(IsValidOutputTargetDecision(
        OutputTargetDecision{OutputTargetRoute::DirectDefaultFramebuffer, DirectOutputBlocker::None, true}));
static_assert(!IsValidOutputTargetDecision(
        OutputTargetDecision{OutputTargetRoute::DirectDefaultFramebuffer, DirectOutputBlocker::HostBlitActive, true}));
static_assert(!IsValidOutputTargetDecision(
        OutputTargetDecision{OutputTargetRoute::ManagedOffscreenTarget, DirectOutputBlocker::None, true}));

} // namespace nova::render
