#pragma once

// NovaEngine Presentation RenderTexture Pool, Graph Preflight & Async Readback umbrella header (P13 / V13).
// Every included header compiles standalone and depends ONLY on nova_foundation (strict ADR-0012 zero-STL).

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "render_texture_pool.hpp"
#include "target_graph_preflight.hpp"
#include "target_types.hpp"

namespace nova::presentation::targets {

// ============================================================================
// Cross-Header Enum Validators & Bounds/Validity Helpers (Zero ABI Impact)
// ============================================================================

[[nodiscard]] constexpr bool IsValidPhysicalSlotState(PhysicalSlotState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(PhysicalSlotState::IdleReusable);
}

[[nodiscard]] constexpr bool IsValidReadbackTicketState(ReadbackTicketState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(ReadbackTicketState::Failed);
}

[[nodiscard]] constexpr bool IsTerminalReadbackTicketState(ReadbackTicketState state) noexcept {
    return state == ReadbackTicketState::Delivered || state == ReadbackTicketState::Canceled ||
           state == ReadbackTicketState::Failed;
}

[[nodiscard]] constexpr bool IsValidPassResourceAccess(PassResourceAccess access) noexcept {
    return static_cast<uint8_t>(access) <= static_cast<uint8_t>(PassResourceAccess::WriteCopyDst);
}

[[nodiscard]] constexpr bool IsWritePassResourceAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::WriteAttachment || access == PassResourceAccess::WriteCopyDst;
}

[[nodiscard]] constexpr TargetUsageFlags RequiredUsageForPassAccess(PassResourceAccess access) noexcept {
    switch (access) {
        case PassResourceAccess::WriteAttachment:
            return TargetUsageFlags::ColorAttachment;
        case PassResourceAccess::ReadSampled:
            return TargetUsageFlags::Sampled;
        case PassResourceAccess::ReadCopySrc:
            return TargetUsageFlags::CopySrc;
        case PassResourceAccess::WriteCopyDst:
            return TargetUsageFlags::CopyDst;
    }
    return TargetUsageFlags::None;
}

[[nodiscard]] constexpr bool IsValidAttachmentLoadOp(AttachmentLoadOp op) noexcept {
    return static_cast<uint8_t>(op) <= static_cast<uint8_t>(AttachmentLoadOp::DontCare);
}

[[nodiscard]] constexpr bool IsValidAttachmentStoreOp(AttachmentStoreOp op) noexcept {
    return op == AttachmentStoreOp::Store || op == AttachmentStoreOp::DontCare;
}

[[nodiscard]] constexpr bool IsValidRenderTexturePoolConfig(const RenderTexturePoolConfig& cfg) noexcept {
    return cfg.maxLogicalTargets > 0u &&
           cfg.maxLogicalTargets <= static_cast<uint32_t>(RenderTexturePool::kMaxLogicalSlots) &&
           cfg.maxPhysicalSlots > 0u &&
           cfg.maxPhysicalSlots <= static_cast<uint32_t>(RenderTexturePool::kMaxPhysicalSlots) &&
           cfg.maxResidentBytes > 0u &&
           cfg.maxInFlightReadbacks <= static_cast<uint32_t>(RenderTexturePool::kMaxReadbackTickets) &&
           cfg.initialDeviceEpoch > 0u;
}

[[nodiscard]] constexpr bool IsValidTargetPublishRequest(const TargetPublishRequest& req) noexcept {
    return req.handle.IsValid() && req.submitToken.IsValid() && req.physicalAllocId.IsValid() &&
           req.contentVersion > 0u;
}

[[nodiscard]] constexpr bool IsValidPassResourceDecl(const PassResourceDecl& decl) noexcept {
    if (!decl.logicalHandle.IsValid() || decl.deviceEpoch == 0u || !decl.subresource.IsValid()) {
        return false;
    }
    if (!IsValidPassResourceAccess(decl.access) || !IsValidAttachmentLoadOp(decl.loadOp) ||
        !IsValidAttachmentStoreOp(decl.storeOp) || !IsValidTargetUsageFlags(decl.declaredTargetUsage)) {
        return false;
    }
    return HasUsage(decl.declaredTargetUsage, RequiredUsageForPassAccess(decl.access));
}

[[nodiscard]] constexpr uint32_t SafePassResourceCount(const TargetPassDecl& pass) noexcept {
    return pass.resourceCount <= static_cast<uint32_t>(TargetPassDecl::kMaxResourcesPerPass)
               ? pass.resourceCount
               : static_cast<uint32_t>(TargetPassDecl::kMaxResourcesPerPass);
}

[[nodiscard]] constexpr uint32_t SafeLivePassCount(const GraphPreflightReport& report) noexcept {
    return report.livePassCount <= static_cast<uint32_t>(GraphPreflightReport::kMaxPasses)
               ? report.livePassCount
               : static_cast<uint32_t>(GraphPreflightReport::kMaxPasses);
}

// ============================================================================
// Cross-Header ABI, Enum Width & Capacity Invariants
// ============================================================================

static_assert(sizeof(TargetFormat) == 1u && sizeof(TargetColorEncoding) == 1u && sizeof(TargetAlphaMode) == 1u &&
              sizeof(TargetRetentionPolicy) == 1u && sizeof(SubresourceAspect) == 1u && sizeof(LeaseAccessKind) == 1u);
static_assert(sizeof(TargetUsageFlags) == 4u && std::is_same_v<std::underlying_type_t<TargetUsageFlags>, uint32_t>);
static_assert(sizeof(PhysicalSlotState) == 1u && std::is_same_v<std::underlying_type_t<PhysicalSlotState>, uint8_t>);
static_assert(sizeof(ReadbackTicketState) == 1u &&
              std::is_same_v<std::underlying_type_t<ReadbackTicketState>, uint8_t>);
static_assert(sizeof(PassResourceAccess) == 1u && std::is_same_v<std::underlying_type_t<PassResourceAccess>, uint8_t>);
static_assert(sizeof(AttachmentLoadOp) == 1u && std::is_same_v<std::underlying_type_t<AttachmentLoadOp>, uint8_t>);
static_assert(sizeof(AttachmentStoreOp) == 1u && std::is_same_v<std::underlying_type_t<AttachmentStoreOp>, uint8_t>);

static_assert(std::is_trivially_copyable_v<TargetPublishRequest> && std::is_standard_layout_v<TargetPublishRequest> &&
              std::is_trivially_destructible_v<TargetPublishRequest> && sizeof(TargetPublishRequest) == 56u);
static_assert(std::is_trivially_copyable_v<ReadbackDeliveryMeta> && std::is_standard_layout_v<ReadbackDeliveryMeta> &&
              std::is_trivially_destructible_v<ReadbackDeliveryMeta>);
static_assert(std::is_trivially_copyable_v<RenderTexturePoolConfig> &&
              std::is_standard_layout_v<RenderTexturePoolConfig> &&
              std::is_trivially_destructible_v<RenderTexturePoolConfig>);
static_assert(std::is_trivially_copyable_v<RenderTexturePoolStats> &&
              std::is_standard_layout_v<RenderTexturePoolStats> &&
              std::is_trivially_destructible_v<RenderTexturePoolStats>);
static_assert(std::is_trivially_copyable_v<TargetCommandReceipt> && std::is_standard_layout_v<TargetCommandReceipt> &&
              std::is_trivially_destructible_v<TargetCommandReceipt> && sizeof(TargetCommandReceipt) == 64u);
static_assert(std::is_trivially_copyable_v<PassResourceDecl> && std::is_standard_layout_v<PassResourceDecl> &&
              std::is_trivially_destructible_v<PassResourceDecl>);
static_assert(std::is_trivially_copyable_v<TargetPassDecl> && std::is_standard_layout_v<TargetPassDecl> &&
              std::is_trivially_destructible_v<TargetPassDecl>);
static_assert(std::is_trivially_copyable_v<GraphPreflightReport> && std::is_standard_layout_v<GraphPreflightReport> &&
              std::is_trivially_destructible_v<GraphPreflightReport>);

static_assert(std::is_default_constructible_v<FenceCompletionState> &&
              std::is_trivially_copyable_v<FenceCompletionState> &&
              std::is_trivially_destructible_v<FenceCompletionState>);
static_assert(std::is_default_constructible_v<RenderTexturePool> &&
              std::is_trivially_destructible_v<RenderTexturePool>);

static_assert(FenceCompletionState::kMaxTrackedQueues == 8u);
static_assert(RenderTexturePool::kMaxLogicalSlots == 32u && RenderTexturePool::kMaxPhysicalSlots == 32u &&
              RenderTexturePool::kMaxActiveLeases == 64u && RenderTexturePool::kMaxReadbackTickets == 16u &&
              RenderTexturePool::kMaxQueuesPerSlot == 4u);
static_assert(TargetPassDecl::kMaxResourcesPerPass == 16u && GraphPreflightReport::kMaxPasses == 32u);

namespace targets_umbrella_invariants {

[[nodiscard]] constexpr bool VerifyTargetsUmbrellaInvariants() noexcept {
    if (!IsValidPhysicalSlotState(PhysicalSlotState::Free) ||
        !IsValidPhysicalSlotState(PhysicalSlotState::IdleReusable) ||
        IsValidPhysicalSlotState(static_cast<PhysicalSlotState>(5u))) {
        return false;
    }
    if (!IsValidReadbackTicketState(ReadbackTicketState::Empty) ||
        !IsValidReadbackTicketState(ReadbackTicketState::Failed) ||
        IsValidReadbackTicketState(static_cast<ReadbackTicketState>(8u)) ||
        IsTerminalReadbackTicketState(ReadbackTicketState::Submitted) ||
        !IsTerminalReadbackTicketState(ReadbackTicketState::Delivered) ||
        !IsTerminalReadbackTicketState(ReadbackTicketState::Canceled) ||
        !IsTerminalReadbackTicketState(ReadbackTicketState::Failed)) {
        return false;
    }
    if (!IsValidPassResourceAccess(PassResourceAccess::WriteCopyDst) ||
        IsValidPassResourceAccess(static_cast<PassResourceAccess>(4u)) ||
        !IsWritePassResourceAccess(PassResourceAccess::WriteAttachment) ||
        !IsWritePassResourceAccess(PassResourceAccess::WriteCopyDst) ||
        IsWritePassResourceAccess(PassResourceAccess::ReadSampled) ||
        RequiredUsageForPassAccess(PassResourceAccess::ReadCopySrc) != TargetUsageFlags::CopySrc) {
        return false;
    }
    if (!IsValidAttachmentLoadOp(AttachmentLoadOp::DontCare) ||
        IsValidAttachmentLoadOp(static_cast<AttachmentLoadOp>(3u)) ||
        !IsValidAttachmentStoreOp(AttachmentStoreOp::DontCare) ||
        IsValidAttachmentStoreOp(static_cast<AttachmentStoreOp>(2u))) {
        return false;
    }
    if (!IsValidRenderTexturePoolConfig(RenderTexturePoolConfig{})) {
        return false;
    }
    RenderTexturePoolConfig badCfg{};
    badCfg.maxLogicalTargets = static_cast<uint32_t>(RenderTexturePool::kMaxLogicalSlots + 1u);
    if (IsValidRenderTexturePoolConfig(badCfg)) {
        return false;
    }
    if (IsValidTargetPublishRequest(TargetPublishRequest{})) {
        return false;
    }
    constexpr TargetPublishRequest kGoodPublish{LogicalTargetHandle{1u, 1u, 1u}, 1u,
                                                SubmissionFenceToken{1u, 0u, 1u}, PhysicalAllocationId{1u}, 1u};
    if (!IsValidTargetPublishRequest(kGoodPublish)) {
        return false;
    }
    PassResourceDecl decl{};
    decl.logicalHandle = LogicalTargetHandle{1u, 1u, 1u};
    decl.deviceEpoch = 1u;
    decl.access = PassResourceAccess::ReadSampled;
    decl.declaredTargetUsage = TargetUsageFlags::Sampled;
    if (!IsValidPassResourceDecl(decl)) {
        return false;
    }
    decl.declaredTargetUsage = TargetUsageFlags::ColorAttachment;
    if (IsValidPassResourceDecl(decl)) {
        return false;
    }
    TargetPassDecl pass{};
    pass.resourceCount = static_cast<uint32_t>(TargetPassDecl::kMaxResourcesPerPass + 5u);
    GraphPreflightReport rep{};
    rep.livePassCount = static_cast<uint32_t>(GraphPreflightReport::kMaxPasses + 5u);
    if (SafePassResourceCount(pass) != TargetPassDecl::kMaxResourcesPerPass ||
        SafeLivePassCount(rep) != GraphPreflightReport::kMaxPasses) {
        return false;
    }
    return true;
}

static_assert(VerifyTargetsUmbrellaInvariants());

} // namespace targets_umbrella_invariants

} // namespace nova::presentation::targets
