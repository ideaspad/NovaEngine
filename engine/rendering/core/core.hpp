#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "core/canvas.hpp"
#include "core/pipeline_cache.hpp"
#include "core/render_pipeline.hpp"
#include "core/render_target.hpp"
#include "core/viewport.hpp"

namespace nova::render {

inline constexpr rhi::u32 kRenderCoreUmbrellaApiVersion = 1u;
inline constexpr rhi::u32 kAllPassFlagBits = (1u << 6) - 1u;
inline constexpr rhi::u32 kAllPlanInvalidationReasonBits = (1u << 19) - 1u;

[[nodiscard]] constexpr bool IsKnownPassSlot(PassSlot slot) noexcept {
    switch (slot) {
        case PassSlot::PreWorld2D:
        case PassSlot::World2DOpaque:
        case PassSlot::World2DTransparent:
        case PassSlot::PostProcess:
        case PassSlot::ScreenCanvasUI:
        case PassSlot::Overlay:
        case PassSlot::PresentBlit:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsKnownDependencyKind(DependencyKind kind) noexcept {
    return static_cast<rhi::u8>(kind) <= static_cast<rhi::u8>(DependencyKind::WriteAfterWrite);
}

[[nodiscard]] constexpr bool IsKnownPassMergeCutReason(PassMergeCutReason reason) noexcept {
    return static_cast<rhi::u8>(reason) <= static_cast<rhi::u8>(PassMergeCutReason::PartialViewportClear);
}

[[nodiscard]] constexpr bool IsKnownPipelineLookupKind(PipelineLookupKind kind) noexcept {
    return static_cast<rhi::u8>(kind) <= static_cast<rhi::u8>(PipelineLookupKind::Prewarm);
}

[[nodiscard]] constexpr bool IsValidPassFlagsMask(PassFlags flags) noexcept {
    return (static_cast<rhi::u32>(flags) & ~kAllPassFlagBits) == 0u;
}

[[nodiscard]] constexpr bool IsValidPlanInvalidationReasonMask(PlanInvalidationReason reasons) noexcept {
    return (static_cast<rhi::u32>(reasons) & ~kAllPlanInvalidationReasonBits) == 0u;
}

[[nodiscard]] constexpr bool IsValidSafeAreaInsetsBasic(const SafeAreaInsets& insets) noexcept {
    return insets.left >= 0.0f && insets.top >= 0.0f && insets.right >= 0.0f && insets.bottom >= 0.0f;
}

// Cross-header public RenderCore umbrella ABI, enum, ownership, and constexpr invariants.
static_assert(sizeof(ShaderDomain) == sizeof(rhi::u8) &&
                      std::is_same_v<std::underlying_type_t<ShaderDomain>, rhi::u8>,
              "ShaderDomain must remain 8-bit");
static_assert(static_cast<rhi::u8>(ShaderDomain::Canvas2D) == 0u &&
                      static_cast<rhi::u8>(ShaderDomain::PostProcess) == 2u &&
                      static_cast<rhi::u8>(ShaderDomain::ParticleSimulation) == 3u &&
                      !IsValidShaderDomain(static_cast<ShaderDomain>(1u)),
              "ShaderDomain retired value 1 and stable domain IDs must not drift");
static_assert(sizeof(PipelineLookupKind) == sizeof(rhi::u8) &&
                      std::is_same_v<std::underlying_type_t<PipelineLookupKind>, rhi::u8>,
              "PipelineLookupKind must remain 8-bit");
static_assert(sizeof(PassSlot) == sizeof(rhi::u8) && std::is_same_v<std::underlying_type_t<PassSlot>, rhi::u8>,
              "PassSlot must remain 8-bit");
static_assert(static_cast<rhi::u8>(PassSlot::PreWorld2D) == 0u &&
                      static_cast<rhi::u8>(PassSlot::World2DOpaque) == 2u &&
                      static_cast<rhi::u8>(PassSlot::World2DTransparent) == 3u &&
                      PassSlot::World2D == PassSlot::World2DTransparent &&
                      static_cast<rhi::u8>(PassSlot::PostProcess) == 4u &&
                      static_cast<rhi::u8>(PassSlot::ScreenCanvasUI) == 5u &&
                      PassSlot::ScreenUI == PassSlot::ScreenCanvasUI &&
                      static_cast<rhi::u8>(PassSlot::Overlay) == 6u &&
                      static_cast<rhi::u8>(PassSlot::PresentBlit) == 7u && !IsKnownPassSlot(static_cast<PassSlot>(1u)),
              "PassSlot retired slot 1 and stable slot IDs must not drift");
static_assert(sizeof(DependencyKind) == sizeof(rhi::u8) &&
                      std::is_same_v<std::underlying_type_t<DependencyKind>, rhi::u8>,
              "DependencyKind must remain 8-bit");
static_assert(sizeof(PlanInvalidationReason) == sizeof(rhi::u32) &&
                      std::is_same_v<std::underlying_type_t<PlanInvalidationReason>, rhi::u32>,
              "PlanInvalidationReason must remain 32-bit");
static_assert(sizeof(PassFlags) == sizeof(rhi::u32) && std::is_same_v<std::underlying_type_t<PassFlags>, rhi::u32>,
              "PassFlags must remain 32-bit");
static_assert(sizeof(PassMergeCutReason) == sizeof(rhi::u8) &&
                      std::is_same_v<std::underlying_type_t<PassMergeCutReason>, rhi::u8>,
              "PassMergeCutReason must remain 8-bit");

static_assert(std::is_trivially_copyable_v<SafeAreaInsets> && std::is_standard_layout_v<SafeAreaInsets>,
              "SafeAreaInsets must remain trivially copyable and standard layout");
static_assert(sizeof(SafeAreaInsets) == 16u && alignof(SafeAreaInsets) == 4u, "SafeAreaInsets ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<ClampedViewportResult> && std::is_standard_layout_v<ClampedViewportResult>,
              "ClampedViewportResult must remain trivially copyable and standard layout");
static_assert(sizeof(ClampedViewportResult) == 44u && alignof(ClampedViewportResult) == 4u,
              "ClampedViewportResult ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineLeaseTag> && std::is_standard_layout_v<PipelineLeaseTag>,
              "PipelineLeaseTag must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineLeaseTag) == 8u && alignof(PipelineLeaseTag) == 4u,
              "PipelineLeaseTag ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineAcquireResult> && std::is_standard_layout_v<PipelineAcquireResult>,
              "PipelineAcquireResult must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineAcquireResult) == 40u && alignof(PipelineAcquireResult) == 8u,
              "PipelineAcquireResult ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineCacheStats> && std::is_standard_layout_v<PipelineCacheStats>,
              "PipelineCacheStats must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineCacheStats) == 96u && alignof(PipelineCacheStats) == 8u,
              "PipelineCacheStats ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PipelineCacheTelemetry> &&
                      std::is_standard_layout_v<PipelineCacheTelemetry>,
              "PipelineCacheTelemetry must remain trivially copyable and standard layout");
static_assert(sizeof(PipelineCacheTelemetry) == 72u && alignof(PipelineCacheTelemetry) == 8u,
              "PipelineCacheTelemetry ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<PassDependencyEdge> && std::is_standard_layout_v<PassDependencyEdge>,
              "PassDependencyEdge must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<ResourceLifetimeEntry> && std::is_standard_layout_v<ResourceLifetimeEntry>,
              "ResourceLifetimeEntry must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<FramePlanStats> && std::is_standard_layout_v<FramePlanStats>,
              "FramePlanStats must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<SegmentedSubmitResult> && std::is_standard_layout_v<SegmentedSubmitResult>,
              "SegmentedSubmitResult must remain trivially copyable and standard layout");

static_assert(std::is_abstract_v<IRenderPass> && std::has_virtual_destructor_v<IRenderPass>,
              "IRenderPass must remain a polymorphic interface with a virtual destructor");
static_assert(!std::is_copy_constructible_v<Material> && !std::is_copy_assignable_v<Material> &&
                      std::is_nothrow_move_constructible_v<Material> && std::is_nothrow_move_assignable_v<Material>,
              "Material must be non-copyable and nothrow movable");
static_assert(!std::is_copy_constructible_v<PipelineCache> && !std::is_copy_assignable_v<PipelineCache> &&
                      !std::is_move_constructible_v<PipelineCache> && !std::is_move_assignable_v<PipelineCache>,
              "PipelineCache must be non-copyable and non-movable");
static_assert(!std::is_copy_constructible_v<RenderPipeline> && !std::is_copy_assignable_v<RenderPipeline> &&
                      !std::is_move_constructible_v<RenderPipeline> && !std::is_move_assignable_v<RenderPipeline>,
              "RenderPipeline must be non-copyable and non-movable");

static_assert(IsKnownPassSlot(PassSlot::PreWorld2D) && IsKnownPassSlot(PassSlot::PresentBlit) &&
              !IsKnownPassSlot(static_cast<PassSlot>(8u)));
static_assert(IsKnownDependencyKind(DependencyKind::ReadAfterWrite) &&
              IsKnownDependencyKind(DependencyKind::WriteAfterWrite) &&
              !IsKnownDependencyKind(static_cast<DependencyKind>(3u)));
static_assert(IsKnownPassMergeCutReason(PassMergeCutReason::None) &&
              IsKnownPassMergeCutReason(PassMergeCutReason::PartialViewportClear) &&
              !IsKnownPassMergeCutReason(static_cast<PassMergeCutReason>(16u)));
static_assert(IsKnownPipelineLookupKind(PipelineLookupKind::Runtime) &&
              IsKnownPipelineLookupKind(PipelineLookupKind::Prewarm) &&
              !IsKnownPipelineLookupKind(static_cast<PipelineLookupKind>(2u)));
static_assert(IsValidPassFlagsMask(PassFlags::ForceSegmentBreak) &&
              !IsValidPassFlagsMask(static_cast<PassFlags>(1u << 6)));
static_assert(IsValidPlanInvalidationReasonMask(PlanInvalidationReason::AttachmentTargetDescChanged) &&
              !IsValidPlanInvalidationReasonMask(static_cast<PlanInvalidationReason>(1u << 19)));
static_assert(IsValidSafeAreaInsetsBasic(SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}) &&
              !IsValidSafeAreaInsetsBasic(SafeAreaInsets{-1.0f, 0.0f, 0.0f, 0.0f}));

} // namespace nova::render
