#pragma once

#include <cstdint>

#include "spine_bridge_types.hpp"
#include "spine_config.hpp"
#include "spn1_format.hpp"
#include "spine_2d_types.hpp"

// P16 -> P03 Private-Bridge Consumer Boundary.
// STRICT ISOLATION (ADR-0012 & spine.md §1):
//   - P16 NEVER includes vendor Spine headers (<spine/...>).
//   - P16 NEVER holds raw vendor objects or exceptions.
//   - All cross-boundary data uses pure Nova value types, generational handles,
//     caller-owned output spans, and explicit release functions.

namespace nova::spine_2d {

struct SpinePrivateSkinValidateRequest {
    Span<const uint32_t> skinKeys{};
    Span<const nova::spine::SpineAttachmentOverride> attachmentOverrides{};
};

// Abstract STL-free interface consumed by SpineBridge2D, implemented by
// P03SpinePrivateAdapter (wrapping engine/extension/spine/SpinePrivateBridge).
class ISpinePrivateRuntime {
public:
    virtual ~ISpinePrivateRuntime() = default;

    [[nodiscard]] virtual nova::spine::SpineAdmissionInfo QueryAdmissionInfo() const noexcept = 0;
    [[nodiscard]] virtual bool SupportsParallelWorkingDomains() const noexcept = 0;
    [[nodiscard]] virtual bool SupportsScreenBlend() const noexcept = 0;
    [[nodiscard]] virtual nova::spine::SpineWorkingDomainStats QueryWorkingDomainStats() const noexcept = 0;

    // Asset lifecycle (SPN1 body already stripped of NBL1 envelope).
    [[nodiscard]] virtual Result<nova::spine::SpineAssetHandle> LoadAssetFromSpn1(
        uint64_t assetGuid,
        uint64_t contentVersion,
        Span<const uint8_t> spn1Body,
        Span<const nova::spine::Spn1DeclaredDependency> declaredTextureDeps,
        nova::spine::SpineAssetDesc& outDesc,
        nova::spine::Spn1ValidationDiagnostic* outDiag = nullptr) noexcept = 0;
    virtual void ReleaseAsset(nova::spine::SpineAssetHandle handle) noexcept = 0;

    // Instance lifecycle.
    [[nodiscard]] virtual Result<nova::spine::SpineInstanceHandle> CreateInstance(
        nova::spine::SpineAssetHandle assetHandle, uint32_t creationOrder) noexcept = 0;
    virtual void DestroyInstance(nova::spine::SpineInstanceHandle handle) noexcept = 0;
    [[nodiscard]] virtual Result<void> ResetInstance(nova::spine::SpineInstanceHandle handle) noexcept = 0;

    // Track commands & immediate event drain (spine.md §3.1, §3.2).
    [[nodiscard]] virtual Result<uint64_t> SubmitTrackCommand(
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineTrackCommand& cmd,
        Span<nova::spine::SpineTrackEvent> outImmediateEvents,
        uint32_t& outImmediateEventCount) noexcept = 0;
    [[nodiscard]] virtual Result<void> ClearTrack(
        nova::spine::SpineInstanceHandle handle,
        uint32_t trackIndex,
        Span<nova::spine::SpineTrackEvent> outImmediateEvents,
        uint32_t& outImmediateEventCount) noexcept = 0;
    [[nodiscard]] virtual Result<void> SetTimeScale(
        nova::spine::SpineInstanceHandle handle, float timeScale) noexcept = 0;

    // Skinning & attachment overrides (atomic validation before mutation).
    [[nodiscard]] virtual Result<void> SetSkinCombination(
        nova::spine::SpineInstanceHandle handle,
        Span<const nova::spine::SpineSkinLayerEntry> skinLayers) noexcept = 0;
    [[nodiscard]] virtual Result<void> ApplyAttachmentOverride(
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineAttachmentOverride& ov) noexcept = 0;

    // Dynamic draw order, slot visibility, and clipping configuration (spine.md §5).
    [[nodiscard]] virtual Result<void> SetSlotDrawOrder(
        nova::spine::SpineInstanceHandle handle, Span<const uint32_t> slotKeys) noexcept = 0;
    [[nodiscard]] virtual Result<void> SetSlotVisible(
        nova::spine::SpineInstanceHandle handle, uint32_t slotKey, bool visible) noexcept = 0;
    [[nodiscard]] virtual Result<void> SetClipState(
        nova::spine::SpineInstanceHandle handle,
        bool enabled,
        uint32_t contourVertices,
        uint32_t endSlotKey,
        bool forceOverflowForTest = false) noexcept = 0;

    // Single-call atomic step + evaluation.
    [[nodiscard]] virtual Result<nova::spine::SpineEvaluationOutput> StepAndEvaluate(
        nova::spine::SpineInstanceHandle handle,
        float deltaSeconds,
        const nova::spine::SpineCoordinateMapping& coordMap,
        Span<const nova::spine::SpineSlotBoundaryRule> slotBoundaries,
        nova::spine::SpineEvaluationBuffers& outBuffers) noexcept = 0;

    // Two-phase working-domain evaluation for concurrent Spine 4.2 Sequence isolation (spine.md §7.1).
    [[nodiscard]] virtual Result<nova::spine::SpineWorkingDomainHandle> BeginWorkingDomainEvaluation(
        nova::spine::SpineInstanceHandle handle, float deltaSeconds) noexcept = 0;
    [[nodiscard]] virtual Result<uintptr_t> QueryWorkingDomainAttachmentAddressTag(
        nova::spine::SpineWorkingDomainHandle domain) const noexcept = 0;
    [[nodiscard]] virtual Result<nova::spine::SpineEvaluationOutput> FinishWorkingDomainEvaluation(
        nova::spine::SpineWorkingDomainHandle domain,
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineCoordinateMapping& coordMap,
        Span<const nova::spine::SpineSlotBoundaryRule> slotBoundaries,
        nova::spine::SpineEvaluationBuffers& outBuffers) noexcept = 0;
    virtual void AbortWorkingDomainEvaluation(nova::spine::SpineWorkingDomainHandle domain) noexcept = 0;
    [[nodiscard]] virtual bool HasSlotKey(nova::spine::SpineInstanceHandle, uint32_t) const noexcept {
        return false;
    }
    [[nodiscard]] virtual bool HasBoneKey(nova::spine::SpineInstanceHandle, uint32_t) const noexcept {
        return false;
    }
};

} // namespace nova::spine_2d
