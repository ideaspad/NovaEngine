#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi::metal {

// N03-M08 / RFC-0018 §4 optional enhancement gating policy (HOST CONTRACT ONLY).
// Strictly decoupled from Objective-C++ metal_device.mm so Memoryless, Texture Array,
// MSAA, and Argument Buffers admission rules can be verified independently on Windows/Linux.

enum class MetalGpuFamily : u8 {
    Unknown = 0u,
    Apple3 = 3u,
    Apple4 = 4u,
    Apple5 = 5u,
    Apple6 = 6u,
    Apple7 = 7u,
    Apple8 = 8u,
    Apple9 = 9u,
};

enum class CapabilityQueryState : u8 {
    Unqueried = 0u,
    Supported = 1u,
    Unsupported = 2u,
    QueryFailed = 3u,
};

enum class EnhancementDecision : u8 {
    Enabled = 0u,
    FallbackToBaseline = 1u,
    Rejected = 2u,
};

enum class EnhancementReason : u16 {
    Ok = 0u,
    DeviceFamilyUnsupported,
    CapabilityUnqueried,
    CapabilityQueryFailed,
    BackendNotImplemented,
    PolicyDisabled,

    // Memoryless
    MemorylessLoadOpRequiresPriorContents,
    MemorylessStoreOpRequiresPersist,
    MemorylessCrossPassReadForbidden,
    MemorylessCopyOrReadbackForbidden,
    MemorylessStorageUsageForbidden,
    MemorylessUsageUnknown,
    MemorylessPassLifetimeUnproven,
    MemorylessResolveTargetInvalid,

    // Texture Array
    TextureArrayUnsupported,
    TextureArrayZeroLayers,
    TextureArrayLayerCountExceeded,
    TextureArrayLayerOutOfBounds,
    TextureArrayViewRangeOutOfBounds,
    TextureArrayHeterogeneousLayerSpec,
    TextureArrayReflectionOrBatchingUnsupported,
    TextureArrayNoFallbackAsset,

    // MSAA
    MsaaSampleCountInvalid,
    MsaaDeviceSampleCountUnsupported,
    MsaaFormatSampleCountUnsupported,
    MsaaBackendSampleCountUnsupported,
    MsaaPolicySampleCountUnsupported,
    MsaaColorDepthSampleMismatch,
    MsaaResolveUnsupported,
    MsaaResolveTargetInvalid,

    // Argument Buffers
    ArgumentBuffersUnsupported,
    ArgumentBuffersTierInsufficient,
    ArgumentBuffersResidencyNotVerified,
    ArgumentBuffersInFlightUpdateNotVerified,
    ArgumentBuffersSlotLimitExceeded,
    ArgumentBuffersBindlessClaimForbidden,
    ArgumentBuffersNoMeasuredCpuGain,
};

[[nodiscard]] inline const char* EnhancementReasonName(EnhancementReason reason) noexcept {
    switch (reason) {
        case EnhancementReason::Ok: return "Ok";
        case EnhancementReason::DeviceFamilyUnsupported: return "DeviceFamilyUnsupported";
        case EnhancementReason::CapabilityUnqueried: return "CapabilityUnqueried";
        case EnhancementReason::CapabilityQueryFailed: return "CapabilityQueryFailed";
        case EnhancementReason::BackendNotImplemented: return "BackendNotImplemented";
        case EnhancementReason::PolicyDisabled: return "PolicyDisabled";
        case EnhancementReason::MemorylessLoadOpRequiresPriorContents: return "MemorylessLoadOpRequiresPriorContents";
        case EnhancementReason::MemorylessStoreOpRequiresPersist: return "MemorylessStoreOpRequiresPersist";
        case EnhancementReason::MemorylessCrossPassReadForbidden: return "MemorylessCrossPassReadForbidden";
        case EnhancementReason::MemorylessCopyOrReadbackForbidden: return "MemorylessCopyOrReadbackForbidden";
        case EnhancementReason::MemorylessStorageUsageForbidden: return "MemorylessStorageUsageForbidden";
        case EnhancementReason::MemorylessUsageUnknown: return "MemorylessUsageUnknown";
        case EnhancementReason::MemorylessPassLifetimeUnproven: return "MemorylessPassLifetimeUnproven";
        case EnhancementReason::MemorylessResolveTargetInvalid: return "MemorylessResolveTargetInvalid";
        case EnhancementReason::TextureArrayUnsupported: return "TextureArrayUnsupported";
        case EnhancementReason::TextureArrayZeroLayers: return "TextureArrayZeroLayers";
        case EnhancementReason::TextureArrayLayerCountExceeded: return "TextureArrayLayerCountExceeded";
        case EnhancementReason::TextureArrayLayerOutOfBounds: return "TextureArrayLayerOutOfBounds";
        case EnhancementReason::TextureArrayViewRangeOutOfBounds: return "TextureArrayViewRangeOutOfBounds";
        case EnhancementReason::TextureArrayHeterogeneousLayerSpec: return "TextureArrayHeterogeneousLayerSpec";
        case EnhancementReason::TextureArrayReflectionOrBatchingUnsupported:
            return "TextureArrayReflectionOrBatchingUnsupported";
        case EnhancementReason::TextureArrayNoFallbackAsset: return "TextureArrayNoFallbackAsset";
        case EnhancementReason::MsaaSampleCountInvalid: return "MsaaSampleCountInvalid";
        case EnhancementReason::MsaaDeviceSampleCountUnsupported: return "MsaaDeviceSampleCountUnsupported";
        case EnhancementReason::MsaaFormatSampleCountUnsupported: return "MsaaFormatSampleCountUnsupported";
        case EnhancementReason::MsaaBackendSampleCountUnsupported: return "MsaaBackendSampleCountUnsupported";
        case EnhancementReason::MsaaPolicySampleCountUnsupported: return "MsaaPolicySampleCountUnsupported";
        case EnhancementReason::MsaaColorDepthSampleMismatch: return "MsaaColorDepthSampleMismatch";
        case EnhancementReason::MsaaResolveUnsupported: return "MsaaResolveUnsupported";
        case EnhancementReason::MsaaResolveTargetInvalid: return "MsaaResolveTargetInvalid";
        case EnhancementReason::ArgumentBuffersUnsupported: return "ArgumentBuffersUnsupported";
        case EnhancementReason::ArgumentBuffersTierInsufficient: return "ArgumentBuffersTierInsufficient";
        case EnhancementReason::ArgumentBuffersResidencyNotVerified: return "ArgumentBuffersResidencyNotVerified";
        case EnhancementReason::ArgumentBuffersInFlightUpdateNotVerified:
            return "ArgumentBuffersInFlightUpdateNotVerified";
        case EnhancementReason::ArgumentBuffersSlotLimitExceeded: return "ArgumentBuffersSlotLimitExceeded";
        case EnhancementReason::ArgumentBuffersBindlessClaimForbidden: return "ArgumentBuffersBindlessClaimForbidden";
        case EnhancementReason::ArgumentBuffersNoMeasuredCpuGain: return "ArgumentBuffersNoMeasuredCpuGain";
    }
    return "Unknown";
}

// -----------------------------------------------------------------------------
// 1. Memoryless Attachment Gating (RFC-0018 §4 & A7)
// -----------------------------------------------------------------------------

struct MemorylessPolicyCaps {
    MetalGpuFamily gpuFamily = MetalGpuFamily::Apple3;
    CapabilityQueryState deviceSupport = CapabilityQueryState::Unsupported;
    bool backendImplemented = false;
    bool enginePolicyAllowed = false;
};

struct MemorylessAttachmentRequest {
    AttachmentType attachmentType = AttachmentType::Color;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Discard;
    bool hasStencil = false;
    LoadOp stencilLoadOp = LoadOp::Discard;
    StoreOp stencilStoreOp = StoreOp::Discard;
    u32 sampleCount = 1u;
    bool hasSeparatePersistentResolveTarget = false;
    bool resolveTargetIsMemoryless = false;
    bool renderCoreProvedSinglePhysicalPassLifetime = false;
    bool sampledInAnotherPass = false;
    bool copiedOrReadback = false;
    bool usageUnknown = false;
    TextureUsage usage = TextureUsage::ColorAttachment;
    // When false, invalid/unsupported Memoryless falls back to normal persistent attachment.
    // When true (hard request / strict contract test), returns Rejected.
    bool hardRequireMemoryless = false;
};

struct MemorylessGateResult {
    EnhancementDecision decision = EnhancementDecision::FallbackToBaseline;
    EnhancementReason reason = EnhancementReason::Ok;
    bool useMemorylessStorage = false;
    bool allocatePersistentAttachment = true;
};

[[nodiscard]] constexpr MemorylessGateResult EvaluateMemorylessPolicy(
    const MemorylessPolicyCaps& caps, const MemorylessAttachmentRequest& req) noexcept {
    const auto deny = [&](EnhancementReason reason, bool alwaysReject) constexpr noexcept -> MemorylessGateResult {
        MemorylessGateResult out{};
        out.decision = (alwaysReject || req.hardRequireMemoryless) ? EnhancementDecision::Rejected
                                                                   : EnhancementDecision::FallbackToBaseline;
        out.reason = reason;
        out.useMemorylessStorage = false;
        out.allocatePersistentAttachment = !alwaysReject && !req.hardRequireMemoryless;
        return out;
    };

    // Structural invalid resolve target is always rejected.
    if (req.hasSeparatePersistentResolveTarget && req.resolveTargetIsMemoryless) {
        return deny(EnhancementReason::MemorylessResolveTargetInvalid, true);
    }

    // 4-layer capability gate.
    if (static_cast<u8>(caps.gpuFamily) < static_cast<u8>(MetalGpuFamily::Apple3)) {
        return deny(EnhancementReason::DeviceFamilyUnsupported, false);
    }
    if (caps.deviceSupport == CapabilityQueryState::Unqueried) {
        return deny(EnhancementReason::CapabilityUnqueried, false);
    }
    if (caps.deviceSupport == CapabilityQueryState::QueryFailed) {
        return deny(EnhancementReason::CapabilityQueryFailed, false);
    }
    if (caps.deviceSupport != CapabilityQueryState::Supported) {
        return deny(EnhancementReason::DeviceFamilyUnsupported, false);
    }
    if (!caps.backendImplemented) {
        return deny(EnhancementReason::BackendNotImplemented, false);
    }
    if (!caps.enginePolicyAllowed) {
        return deny(EnhancementReason::PolicyDisabled, false);
    }

    // Consumer/RenderCore lifetime & usage proof (RFC-0018 §4).
    if (req.usageUnknown) {
        return deny(EnhancementReason::MemorylessUsageUnknown, false);
    }
    if (!req.renderCoreProvedSinglePhysicalPassLifetime) {
        return deny(EnhancementReason::MemorylessPassLifetimeUnproven, false);
    }
    if (req.sampledInAnotherPass || HasUsage(req.usage, TextureUsage::Sampled) ||
        HasUsage(req.usage, TextureUsage::Present)) {
        return deny(EnhancementReason::MemorylessCrossPassReadForbidden, false);
    }
    if (req.copiedOrReadback || HasUsage(req.usage, TextureUsage::CopySrc) ||
        HasUsage(req.usage, TextureUsage::CopyDst)) {
        return deny(EnhancementReason::MemorylessCopyOrReadbackForbidden, false);
    }
    if (HasUsage(req.usage, TextureUsage::Storage)) {
        return deny(EnhancementReason::MemorylessStorageUsageForbidden, false);
    }
    if (req.loadOp == LoadOp::Load || (req.hasStencil && req.stencilLoadOp == LoadOp::Load)) {
        return deny(EnhancementReason::MemorylessLoadOpRequiresPriorContents, false);
    }
    if (req.storeOp != StoreOp::Discard || (req.hasStencil && req.stencilStoreOp != StoreOp::Discard)) {
        return deny(EnhancementReason::MemorylessStoreOpRequiresPersist, false);
    }
    if (req.sampleCount > 1u && req.attachmentType == AttachmentType::Color &&
        !req.hasSeparatePersistentResolveTarget) {
        // MSAA color attachment with Discard and no resolve target produces no visible output;
        // if caller intended resolve without providing a separate persistent target, disallow memoryless.
        return deny(EnhancementReason::MemorylessResolveTargetInvalid, false);
    }

    MemorylessGateResult ok{};
    ok.decision = EnhancementDecision::Enabled;
    ok.reason = EnhancementReason::Ok;
    ok.useMemorylessStorage = true;
    ok.allocatePersistentAttachment = false;
    return ok;
}

// -----------------------------------------------------------------------------
// 2. Texture Array Gating & Bounds Validation (RFC-0018 §4 & A7)
// -----------------------------------------------------------------------------

struct TextureArrayPolicyCaps {
    CapabilityQueryState deviceSupport = CapabilityQueryState::Unsupported;
    u32 deviceMaxArrayLayers = 1u;
    u32 backendMaxArrayLayers = 1u;
    u32 policyMaxArrayLayers = 1u;
    bool uploadPathSupported = false;
    bool reflectionSupported = false;
    bool batchingSupported = false;
};

[[nodiscard]] constexpr u32 EffectiveMaxTextureArrayLayers(const TextureArrayPolicyCaps& caps) noexcept {
    if (caps.deviceSupport != CapabilityQueryState::Supported) {
        return 1u;
    }
    u32 limit = caps.deviceMaxArrayLayers;
    if (caps.backendMaxArrayLayers < limit) {
        limit = caps.backendMaxArrayLayers;
    }
    if (caps.policyMaxArrayLayers < limit) {
        limit = caps.policyMaxArrayLayers;
    }
    return limit == 0u ? 1u : limit;
}

struct TextureArrayRequest {
    u32 layerCount = 1u;
    u32 baseArrayLayer = 0u;
    u32 viewLayerCount = 1u;
    u32 sampleLayerIndex = 0u;
    bool homogeneousLayerSpecs = true;
    bool hasEquivalentSingleLayerOrAtlasFallback = false;
    bool fallbackPreservesTransparentOrder = false;
    bool hardRequireTextureArray = false;
};

struct TextureArrayGateResult {
    EnhancementDecision decision = EnhancementDecision::Rejected;
    EnhancementReason reason = EnhancementReason::Ok;
    u32 effectiveMaxLayers = 1u;
    bool useTextureArray = false;
    bool useSingleLayerOrAtlasFallback = false;
};

[[nodiscard]] constexpr TextureArrayGateResult EvaluateTextureArrayPolicy(const TextureArrayPolicyCaps& caps,
                                                                          const TextureArrayRequest& req) noexcept {
    TextureArrayGateResult out{};
    out.effectiveMaxLayers = EffectiveMaxTextureArrayLayers(caps);

    // Structural & bounds errors are ALWAYS rejected (never masked by fallback).
    if (req.layerCount == 0u) {
        out.decision = EnhancementDecision::Rejected;
        out.reason = EnhancementReason::TextureArrayZeroLayers;
        return out;
    }
    if (!req.homogeneousLayerSpecs) {
        out.decision = EnhancementDecision::Rejected;
        out.reason = EnhancementReason::TextureArrayHeterogeneousLayerSpec;
        return out;
    }
    if (req.viewLayerCount == 0u || req.baseArrayLayer >= req.layerCount ||
        req.viewLayerCount > (req.layerCount - req.baseArrayLayer)) {
        out.decision = EnhancementDecision::Rejected;
        out.reason = EnhancementReason::TextureArrayViewRangeOutOfBounds;
        return out;
    }
    if (req.sampleLayerIndex >= req.viewLayerCount) {
        out.decision = EnhancementDecision::Rejected;
        out.reason = EnhancementReason::TextureArrayLayerOutOfBounds;
        return out;
    }

    // Single-layer 2D texture does not require the Texture Array enhancement.
    if (req.layerCount == 1u) {
        out.decision = EnhancementDecision::Enabled;
        out.reason = EnhancementReason::Ok;
        out.useTextureArray = false;
        return out;
    }

    const auto fallbackOrReject = [&](EnhancementReason reason) constexpr noexcept -> TextureArrayGateResult {
        TextureArrayGateResult res{};
        res.effectiveMaxLayers = out.effectiveMaxLayers;
        res.reason = reason;
        if (!req.hardRequireTextureArray && req.hasEquivalentSingleLayerOrAtlasFallback &&
            req.fallbackPreservesTransparentOrder) {
            res.decision = EnhancementDecision::FallbackToBaseline;
            res.useSingleLayerOrAtlasFallback = true;
            return res;
        }
        res.decision = EnhancementDecision::Rejected;
        if (!req.hardRequireTextureArray &&
            (!req.hasEquivalentSingleLayerOrAtlasFallback || !req.fallbackPreservesTransparentOrder)) {
            res.reason = (reason == EnhancementReason::TextureArrayLayerCountExceeded ||
                          reason == EnhancementReason::CapabilityUnqueried ||
                          reason == EnhancementReason::CapabilityQueryFailed ||
                          reason == EnhancementReason::TextureArrayReflectionOrBatchingUnsupported)
                             ? reason
                             : EnhancementReason::TextureArrayNoFallbackAsset;
        }
        return res;
    };

    if (caps.deviceSupport == CapabilityQueryState::Unqueried) {
        return fallbackOrReject(EnhancementReason::CapabilityUnqueried);
    }
    if (caps.deviceSupport == CapabilityQueryState::QueryFailed) {
        return fallbackOrReject(EnhancementReason::CapabilityQueryFailed);
    }
    if (caps.deviceSupport != CapabilityQueryState::Supported) {
        return fallbackOrReject(EnhancementReason::TextureArrayUnsupported);
    }
    if (req.layerCount > out.effectiveMaxLayers) {
        return fallbackOrReject(EnhancementReason::TextureArrayLayerCountExceeded);
    }
    if (!caps.uploadPathSupported || !caps.reflectionSupported || !caps.batchingSupported) {
        return fallbackOrReject(EnhancementReason::TextureArrayReflectionOrBatchingUnsupported);
    }

    out.decision = EnhancementDecision::Enabled;
    out.reason = EnhancementReason::Ok;
    out.useTextureArray = true;
    return out;
}

// -----------------------------------------------------------------------------
// 3. MSAA Sample Count Intersection & Resolve Gating (RFC-0018 §2, §4 & A7)
// -----------------------------------------------------------------------------

inline constexpr u8 kSampleCount1Bit = 1u << 0;
inline constexpr u8 kSampleCount2Bit = 1u << 1;
inline constexpr u8 kSampleCount4Bit = 1u << 2;
inline constexpr u8 kSampleCount8Bit = 1u << 3;

[[nodiscard]] constexpr u8 MsaaSampleCountToMask(u32 sampleCount) noexcept {
    switch (sampleCount) {
        case 1u: return kSampleCount1Bit;
        case 2u: return kSampleCount2Bit;
        case 4u: return kSampleCount4Bit;
        case 8u: return kSampleCount8Bit;
        default: return 0u;
    }
}

struct MsaaPolicyCaps {
    u8 deviceSampleMask = kSampleCount1Bit;
    u8 colorFormatSampleMask = kSampleCount1Bit;
    u8 depthFormatSampleMask = kSampleCount1Bit;
    u8 backendSampleMask = kSampleCount1Bit;
    u8 policySampleMask = kSampleCount1Bit;
    bool supportsMsaaResolve = false;
    bool colorFormatSupportsResolve = false;
};

[[nodiscard]] constexpr u8 IntersectMsaaSampleMask(const MsaaPolicyCaps& caps, bool hasDepthAttachment) noexcept {
    u8 mask = static_cast<u8>(caps.deviceSampleMask & caps.colorFormatSampleMask & caps.backendSampleMask &
                              caps.policySampleMask);
    if (hasDepthAttachment) {
        mask = static_cast<u8>(mask & caps.depthFormatSampleMask);
    }
    return mask;
}

struct MsaaRequest {
    u32 requestedSampleCount = 1u;
    bool hasDepthAttachment = false;
    u32 depthSampleCount = 1u;
    bool requiresResolve = false;
    bool resolveTargetIsSingleSample = true;
    bool resolveTargetMatchesFormatAndExtent = true;
    // RFC-0018 §4: optional quality tier may fall back to 1x; hard-specified sample count MUST reject.
    bool hardRequireSampleCount = false;
};

struct MsaaGateResult {
    EnhancementDecision decision = EnhancementDecision::Rejected;
    EnhancementReason reason = EnhancementReason::Ok;
    u8 effectiveSampleMask = 0u;
    u32 effectiveSampleCount = 0u;
    bool useResolve = false;
};

[[nodiscard]] constexpr MsaaGateResult EvaluateMsaaPolicy(const MsaaPolicyCaps& caps, const MsaaRequest& req) noexcept {
    MsaaGateResult out{};
    out.effectiveSampleMask = IntersectMsaaSampleMask(caps, req.hasDepthAttachment);

    const u8 requestedBit = MsaaSampleCountToMask(req.requestedSampleCount);
    if (requestedBit == 0u) {
        out.decision = EnhancementDecision::Rejected;
        out.reason = EnhancementReason::MsaaSampleCountInvalid;
        return out;
    }
    if (req.hasDepthAttachment) {
        if (MsaaSampleCountToMask(req.depthSampleCount) == 0u) {
            out.decision = EnhancementDecision::Rejected;
            out.reason = EnhancementReason::MsaaSampleCountInvalid;
            return out;
        }
        if (req.depthSampleCount != req.requestedSampleCount) {
            out.decision = EnhancementDecision::Rejected;
            out.reason = EnhancementReason::MsaaColorDepthSampleMismatch;
            return out;
        }
    }

    const auto fallbackOrReject = [&](EnhancementReason reason, bool alwaysReject) constexpr noexcept -> MsaaGateResult {
        MsaaGateResult res{};
        res.effectiveSampleMask = out.effectiveSampleMask;
        res.reason = reason;
        if (!alwaysReject && !req.hardRequireSampleCount && req.requestedSampleCount > 1u &&
            (out.effectiveSampleMask & kSampleCount1Bit) != 0u) {
            res.decision = EnhancementDecision::FallbackToBaseline;
            res.effectiveSampleCount = 1u;
            res.useResolve = false;
            return res;
        }
        res.decision = EnhancementDecision::Rejected;
        res.effectiveSampleCount = 0u;
        return res;
    };

    if ((caps.deviceSampleMask & requestedBit) == 0u) {
        return fallbackOrReject(EnhancementReason::MsaaDeviceSampleCountUnsupported, false);
    }
    if ((caps.colorFormatSampleMask & requestedBit) == 0u ||
        (req.hasDepthAttachment && (caps.depthFormatSampleMask & requestedBit) == 0u)) {
        return fallbackOrReject(EnhancementReason::MsaaFormatSampleCountUnsupported, false);
    }
    if ((caps.backendSampleMask & requestedBit) == 0u) {
        return fallbackOrReject(EnhancementReason::MsaaBackendSampleCountUnsupported, false);
    }
    if ((caps.policySampleMask & requestedBit) == 0u) {
        return fallbackOrReject(EnhancementReason::MsaaPolicySampleCountUnsupported, false);
    }

    if (req.requestedSampleCount > 1u && req.requiresResolve) {
        if (!caps.supportsMsaaResolve || !caps.colorFormatSupportsResolve) {
            return fallbackOrReject(EnhancementReason::MsaaResolveUnsupported, false);
        }
        if (!req.resolveTargetIsSingleSample || !req.resolveTargetMatchesFormatAndExtent) {
            return fallbackOrReject(EnhancementReason::MsaaResolveTargetInvalid, true);
        }
    }

    out.decision = EnhancementDecision::Enabled;
    out.reason = EnhancementReason::Ok;
    out.effectiveSampleCount = req.requestedSampleCount;
    out.useResolve = (req.requestedSampleCount > 1u && req.requiresResolve);
    return out;
}

// -----------------------------------------------------------------------------
// 4. Argument Buffers Tier 1 / Tier 2 Gating (RFC-0018 §4 & A7)
// -----------------------------------------------------------------------------

enum class MetalArgumentBufferTier : u8 {
    None = 0u,
    Tier1 = 1u,
    Tier2 = 2u,
};

struct ArgumentBufferPolicyCaps {
    MetalGpuFamily gpuFamily = MetalGpuFamily::Apple3;
    CapabilityQueryState queryState = CapabilityQueryState::Unsupported;
    MetalArgumentBufferTier deviceTier = MetalArgumentBufferTier::None;
    MetalArgumentBufferTier backendImplementedTier = MetalArgumentBufferTier::None;
    MetalArgumentBufferTier policyMaxTier = MetalArgumentBufferTier::None;
    u32 maxArgumentBufferSlots = 0u;
    bool residencyTrackingVerified = false;
    bool inFlightUpdateVerified = false;
    // RFC-0018 §5: Do not enable by default without measured CPU binding cost reduction.
    bool cpuBindingGainMeasured = false;
};

[[nodiscard]] constexpr MetalArgumentBufferTier EffectiveArgumentBufferTier(
    const ArgumentBufferPolicyCaps& caps) noexcept {
    if (caps.queryState != CapabilityQueryState::Supported) {
        return MetalArgumentBufferTier::None;
    }
    u8 tier = static_cast<u8>(caps.deviceTier);
    if (static_cast<u8>(caps.backendImplementedTier) < tier) {
        tier = static_cast<u8>(caps.backendImplementedTier);
    }
    if (static_cast<u8>(caps.policyMaxTier) < tier) {
        tier = static_cast<u8>(caps.policyMaxTier);
    }
    return static_cast<MetalArgumentBufferTier>(tier);
}

struct ArgumentBufferRequest {
    MetalArgumentBufferTier requestedTier = MetalArgumentBufferTier::Tier1;
    u32 requiredSlots = 0u;
    bool requestBindlessFeatureClaim = false;
    bool hardRequireArgumentBuffers = false;
};

struct ArgumentBufferGateResult {
    EnhancementDecision decision = EnhancementDecision::FallbackToBaseline;
    EnhancementReason reason = EnhancementReason::Ok;
    MetalArgumentBufferTier effectiveTier = MetalArgumentBufferTier::None;
    bool useArgumentBuffers = false;
    bool usePerSlotBinding = true;
    // RFC-0018 §4: NEVER claim Bindless solely from GPU family.
    bool allowBindlessFeatureClaim = false;
};

[[nodiscard]] constexpr ArgumentBufferGateResult EvaluateArgumentBufferPolicy(
    const ArgumentBufferPolicyCaps& caps, const ArgumentBufferRequest& req) noexcept {
    const auto fallbackOrReject = [&](EnhancementReason reason) constexpr noexcept -> ArgumentBufferGateResult {
        ArgumentBufferGateResult res{};
        res.decision =
            req.hardRequireArgumentBuffers ? EnhancementDecision::Rejected : EnhancementDecision::FallbackToBaseline;
        res.reason = reason;
        res.effectiveTier = MetalArgumentBufferTier::None;
        res.useArgumentBuffers = false;
        res.usePerSlotBinding = !req.hardRequireArgumentBuffers;
        res.allowBindlessFeatureClaim = false;
        return res;
    };

    if (req.requestedTier == MetalArgumentBufferTier::None) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersUnsupported);
    }
    if (caps.queryState == CapabilityQueryState::Unqueried) {
        return fallbackOrReject(EnhancementReason::CapabilityUnqueried);
    }
    if (caps.queryState == CapabilityQueryState::QueryFailed) {
        return fallbackOrReject(EnhancementReason::CapabilityQueryFailed);
    }
    if (caps.queryState != CapabilityQueryState::Supported) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersUnsupported);
    }

    const MetalArgumentBufferTier effectiveTier = EffectiveArgumentBufferTier(caps);
    if (static_cast<u8>(effectiveTier) < static_cast<u8>(req.requestedTier)) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersTierInsufficient);
    }
    if (!caps.residencyTrackingVerified) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersResidencyNotVerified);
    }
    if (!caps.inFlightUpdateVerified) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersInFlightUpdateNotVerified);
    }
    if (req.requiredSlots == 0u || req.requiredSlots > caps.maxArgumentBufferSlots) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersSlotLimitExceeded);
    }
    if (!caps.cpuBindingGainMeasured) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersNoMeasuredCpuGain);
    }

    // Bindless requires verified Tier 2; Tier 1 (even on Apple9) can NEVER claim Feature::Bindless.
    if (req.requestBindlessFeatureClaim && effectiveTier != MetalArgumentBufferTier::Tier2) {
        return fallbackOrReject(EnhancementReason::ArgumentBuffersBindlessClaimForbidden);
    }

    ArgumentBufferGateResult ok{};
    ok.decision = EnhancementDecision::Enabled;
    ok.reason = EnhancementReason::Ok;
    ok.effectiveTier = effectiveTier;
    ok.useArgumentBuffers = true;
    ok.usePerSlotBinding = false;
    ok.allowBindlessFeatureClaim = (effectiveTier == MetalArgumentBufferTier::Tier2);
    return ok;
}

// -----------------------------------------------------------------------------
// 5. Combined M08 Policy Snapshot (Independence Guarantee per A7)
// -----------------------------------------------------------------------------

struct MetalEnhancementCapsSet {
    MemorylessPolicyCaps memoryless{};
    TextureArrayPolicyCaps textureArray{};
    MsaaPolicyCaps msaa{};
    ArgumentBufferPolicyCaps argumentBuffers{};
};

struct MetalEnhancementRequestSet {
    MemorylessAttachmentRequest memoryless{};
    TextureArrayRequest textureArray{};
    MsaaRequest msaa{};
    ArgumentBufferRequest argumentBuffers{};
};

struct MetalEnhancementEvaluation {
    MemorylessGateResult memoryless{};
    TextureArrayGateResult textureArray{};
    MsaaGateResult msaa{};
    ArgumentBufferGateResult argumentBuffers{};
    // Derived optional feature bits: only set bits that passed full 4-layer verification.
    Feature optionalFeatures = Feature::None;
};

[[nodiscard]] constexpr MetalEnhancementEvaluation EvaluateAllEnhancements(
    const MetalEnhancementCapsSet& caps, const MetalEnhancementRequestSet& req) noexcept {
    MetalEnhancementEvaluation eval{};
    eval.memoryless = EvaluateMemorylessPolicy(caps.memoryless, req.memoryless);
    eval.textureArray = EvaluateTextureArrayPolicy(caps.textureArray, req.textureArray);
    eval.msaa = EvaluateMsaaPolicy(caps.msaa, req.msaa);
    eval.argumentBuffers = EvaluateArgumentBufferPolicy(caps.argumentBuffers, req.argumentBuffers);
    if (eval.argumentBuffers.decision == EnhancementDecision::Enabled &&
        eval.argumentBuffers.allowBindlessFeatureClaim) {
        eval.optionalFeatures = eval.optionalFeatures | Feature::Bindless;
    }
    return eval;
}

} // namespace nova::rhi::metal
