#pragma once

#include "spine_2d_private_adapter.hpp"
#include "spine_private_bridge.hpp"

// Concrete P16 -> P03 adapter wrapping nova::spine::SpinePrivateBridge.
// Compiles cleanly under both NOVA_ENABLE_SPINE=1 (MockPrivateBridge or OfficialVendor42)
// and NOVA_ENABLE_SPINE=0 (Disabled, zero Spine runtime symbols).

namespace nova::spine_2d {

class P03SpinePrivateAdapter final : public ISpinePrivateRuntime {
public:
    explicit P03SpinePrivateAdapter(nova::spine::SpinePrivateBridge* bridge,
                                    bool supportsScreenBlend = false,
                                    bool forceDisableParallelIsolationForTest = false) noexcept
        : m_bridge(bridge),
          m_supportsScreenBlend(supportsScreenBlend),
          m_forceDisableParallelIsolationForTest(forceDisableParallelIsolationForTest) {}

    void SetSupportsScreenBlend(bool enabled) noexcept { m_supportsScreenBlend = enabled; }
    void SetForceDisableParallelIsolationForTest(bool disabled) noexcept {
        m_forceDisableParallelIsolationForTest = disabled;
    }

    [[nodiscard]] nova::spine::SpineAdmissionInfo QueryAdmissionInfo() const noexcept override {
        if (m_bridge == nullptr) {
            return nova::spine::QuerySpineAdmissionInfo();
        }
        return m_bridge->AdmissionInfo();
    }

    [[nodiscard]] bool SupportsParallelWorkingDomains() const noexcept override {
        if (m_forceDisableParallelIsolationForTest || m_bridge == nullptr) {
            return false;
        }
        const nova::spine::SpineAdmissionInfo info = m_bridge->AdmissionInfo();
        const nova::spine::SpineWorkingDomainStats stats = m_bridge->WorkingDomainStats();
        return info.compileTimeEnabled && info.supportsParallelWorkingDomains && stats.configuredMaxDomains > 1u;
    }

    [[nodiscard]] bool SupportsScreenBlend() const noexcept override { return m_supportsScreenBlend; }

    [[nodiscard]] nova::spine::SpineWorkingDomainStats QueryWorkingDomainStats() const noexcept override {
        if (m_bridge == nullptr) {
            return nova::spine::SpineWorkingDomainStats{};
        }
        return m_bridge->WorkingDomainStats();
    }

#if NOVA_ENABLE_SPINE
    [[nodiscard]] bool HasBoneKey(nova::spine::SpineInstanceHandle handle, uint32_t key) const noexcept override {
        return m_bridge && m_bridge->HasBoneKey(handle, key);
    }
    [[nodiscard]] bool HasSlotKey(nova::spine::SpineInstanceHandle handle, uint32_t key) const noexcept override {
        return m_bridge && m_bridge->HasSlotKey(handle, key);
    }
    [[nodiscard]] Result<nova::spine::SpineAssetHandle> LoadAssetFromSpn1(
        uint64_t assetGuid,
        uint64_t contentVersion,
        Span<const uint8_t> spn1Body,
        Span<const nova::spine::Spn1DeclaredDependency> declaredTextureDeps,
        nova::spine::SpineAssetDesc& outDesc,
        nova::spine::Spn1ValidationDiagnostic* outDiag = nullptr) noexcept override {
        if (m_bridge == nullptr) {
            return Result<nova::spine::SpineAssetHandle>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        const Result<nova::spine::SpineAssetHandle> loadRes =
            m_bridge->LoadAssetFromSpn1(assetGuid, contentVersion, spn1Body, declaredTextureDeps, outDiag);
        if (loadRes.IsErr()) {
            return loadRes;
        }
        const Result<nova::spine::SpineAssetDesc> descRes = m_bridge->DescribeAsset(loadRes.Value());
        if (descRes.IsErr()) {
            (void)m_bridge->UnloadAsset(loadRes.Value());
            return Result<nova::spine::SpineAssetHandle>::Failure(descRes.GetError());
        }
        outDesc = descRes.Value();
        return loadRes;
    }

    void ReleaseAsset(nova::spine::SpineAssetHandle handle) noexcept override {
        if (m_bridge != nullptr && handle.IsValid()) {
            (void)m_bridge->UnloadAsset(handle);
        }
    }

    [[nodiscard]] Result<nova::spine::SpineInstanceHandle> CreateInstance(
        nova::spine::SpineAssetHandle assetHandle, uint32_t creationOrder) noexcept override {
        if (m_bridge == nullptr) {
            return Result<nova::spine::SpineInstanceHandle>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->CreateInstance(assetHandle, creationOrder);
    }

    void DestroyInstance(nova::spine::SpineInstanceHandle handle) noexcept override {
        if (m_bridge != nullptr && handle.IsValid()) {
            (void)m_bridge->DestroyInstance(handle);
        }
    }

    [[nodiscard]] Result<void> ResetInstance(nova::spine::SpineInstanceHandle handle) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->ResetInstanceForPool(handle);
    }

    [[nodiscard]] Result<uint64_t> SubmitTrackCommand(
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineTrackCommand& cmd,
        Span<nova::spine::SpineTrackEvent> outImmediateEvents,
        uint32_t& outImmediateEventCount) noexcept override {
        if (m_bridge == nullptr) {
            return Result<uint64_t>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SubmitTrackCommand(handle, cmd, outImmediateEvents, outImmediateEventCount);
    }

    [[nodiscard]] Result<void> ClearTrack(
        nova::spine::SpineInstanceHandle handle,
        uint32_t trackIndex,
        Span<nova::spine::SpineTrackEvent> outImmediateEvents,
        uint32_t& outImmediateEventCount) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->ClearTrack(handle, trackIndex, outImmediateEvents, outImmediateEventCount);
    }

    [[nodiscard]] Result<void> SetTimeScale(
        nova::spine::SpineInstanceHandle handle, float timeScale) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SetTimeScale(handle, timeScale);
    }

    [[nodiscard]] Result<void> SetSkinCombination(
        nova::spine::SpineInstanceHandle handle,
        Span<const nova::spine::SpineSkinLayerEntry> skinLayers) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SetSkinCombination(handle, skinLayers);
    }

    [[nodiscard]] Result<void> ApplyAttachmentOverride(
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineAttachmentOverride& ov) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->ApplyAttachmentOverride(handle, ov);
    }

    [[nodiscard]] Result<void> SetSlotDrawOrder(
        nova::spine::SpineInstanceHandle handle, Span<const uint32_t> slotKeys) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SetSlotDrawOrder(handle, slotKeys);
    }

    [[nodiscard]] Result<void> SetSlotVisible(
        nova::spine::SpineInstanceHandle handle, uint32_t slotKey, bool visible) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SetSlotVisible(handle, slotKey, visible);
    }

    [[nodiscard]] Result<void> SetClipState(
        nova::spine::SpineInstanceHandle handle,
        bool enabled,
        uint32_t contourVertices,
        uint32_t endSlotKey,
        bool forceOverflowForTest = false) noexcept override {
        if (m_bridge == nullptr) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->SetClipState(handle, enabled, contourVertices, endSlotKey, forceOverflowForTest);
    }

    [[nodiscard]] Result<nova::spine::SpineEvaluationOutput> StepAndEvaluate(
        nova::spine::SpineInstanceHandle handle,
        float deltaSeconds,
        const nova::spine::SpineCoordinateMapping& coordMap,
        Span<const nova::spine::SpineSlotBoundaryRule> slotBoundaries,
        nova::spine::SpineEvaluationBuffers& outBuffers) noexcept override {
        if (m_bridge == nullptr) {
            return Result<nova::spine::SpineEvaluationOutput>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->StepAndEvaluate(handle, deltaSeconds, coordMap, slotBoundaries, outBuffers);
    }

    [[nodiscard]] Result<nova::spine::SpineWorkingDomainHandle> BeginWorkingDomainEvaluation(
        nova::spine::SpineInstanceHandle handle, float deltaSeconds) noexcept override {
        if (m_bridge == nullptr) {
            return Result<nova::spine::SpineWorkingDomainHandle>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->BeginWorkingDomainEvaluation(handle, deltaSeconds);
    }

    [[nodiscard]] Result<uintptr_t> QueryWorkingDomainAttachmentAddressTag(
        nova::spine::SpineWorkingDomainHandle domain) const noexcept override {
        if (m_bridge == nullptr) {
            return Result<uintptr_t>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->QueryWorkingDomainAttachmentAddressTag(domain);
    }

    [[nodiscard]] Result<nova::spine::SpineEvaluationOutput> FinishWorkingDomainEvaluation(
        nova::spine::SpineWorkingDomainHandle domain,
        nova::spine::SpineInstanceHandle handle,
        const nova::spine::SpineCoordinateMapping& coordMap,
        Span<const nova::spine::SpineSlotBoundaryRule> slotBoundaries,
        nova::spine::SpineEvaluationBuffers& outBuffers) noexcept override {
        if (m_bridge == nullptr) {
            return Result<nova::spine::SpineEvaluationOutput>::Failure(
                MakeSpineError(ErrorCode::InvalidState, StringView("P03 SpinePrivateBridge is null"), 1));
        }
        return m_bridge->FinishWorkingDomainEvaluation(domain, handle, coordMap, slotBoundaries, outBuffers);
    }

    void AbortWorkingDomainEvaluation(nova::spine::SpineWorkingDomainHandle domain) noexcept override {
        if (m_bridge != nullptr && domain.IsValid()) {
            m_bridge->AbortWorkingDomainEvaluation(domain);
        }
    }
#else
    [[nodiscard]] static Error DisabledErr() noexcept {
        return MakeSpineError(ErrorCode::UnsupportedPlatform, StringView("Spine extension disabled at compile time"), 0);
    }

    [[nodiscard]] Result<nova::spine::SpineAssetHandle> LoadAssetFromSpn1(
        uint64_t, uint64_t, Span<const uint8_t>, Span<const nova::spine::Spn1DeclaredDependency>,
        nova::spine::SpineAssetDesc&, nova::spine::Spn1ValidationDiagnostic*) noexcept override {
        return Result<nova::spine::SpineAssetHandle>::Failure(DisabledErr());
    }
    void ReleaseAsset(nova::spine::SpineAssetHandle) noexcept override {}
    [[nodiscard]] Result<nova::spine::SpineInstanceHandle> CreateInstance(
        nova::spine::SpineAssetHandle, uint32_t) noexcept override {
        return Result<nova::spine::SpineInstanceHandle>::Failure(DisabledErr());
    }
    void DestroyInstance(nova::spine::SpineInstanceHandle) noexcept override {}
    [[nodiscard]] Result<void> ResetInstance(nova::spine::SpineInstanceHandle) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<uint64_t> SubmitTrackCommand(
        nova::spine::SpineInstanceHandle, const nova::spine::SpineTrackCommand&,
        Span<nova::spine::SpineTrackEvent>, uint32_t& outCount) noexcept override {
        outCount = 0u;
        return Result<uint64_t>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> ClearTrack(
        nova::spine::SpineInstanceHandle, uint32_t, Span<nova::spine::SpineTrackEvent>,
        uint32_t& outCount) noexcept override {
        outCount = 0u;
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> SetTimeScale(nova::spine::SpineInstanceHandle, float) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> SetSkinCombination(
        nova::spine::SpineInstanceHandle, Span<const nova::spine::SpineSkinLayerEntry>) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> ApplyAttachmentOverride(
        nova::spine::SpineInstanceHandle, const nova::spine::SpineAttachmentOverride&) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> SetSlotDrawOrder(
        nova::spine::SpineInstanceHandle, Span<const uint32_t>) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> SetSlotVisible(
        nova::spine::SpineInstanceHandle, uint32_t, bool) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<void> SetClipState(
        nova::spine::SpineInstanceHandle, bool, uint32_t, uint32_t, bool) noexcept override {
        return Result<void>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<nova::spine::SpineEvaluationOutput> StepAndEvaluate(
        nova::spine::SpineInstanceHandle, float, const nova::spine::SpineCoordinateMapping&,
        Span<const nova::spine::SpineSlotBoundaryRule>, nova::spine::SpineEvaluationBuffers&) noexcept override {
        return Result<nova::spine::SpineEvaluationOutput>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<nova::spine::SpineWorkingDomainHandle> BeginWorkingDomainEvaluation(
        nova::spine::SpineInstanceHandle, float) noexcept override {
        return Result<nova::spine::SpineWorkingDomainHandle>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<uintptr_t> QueryWorkingDomainAttachmentAddressTag(
        nova::spine::SpineWorkingDomainHandle) const noexcept override {
        return Result<uintptr_t>::Failure(DisabledErr());
    }
    [[nodiscard]] Result<nova::spine::SpineEvaluationOutput> FinishWorkingDomainEvaluation(
        nova::spine::SpineWorkingDomainHandle, nova::spine::SpineInstanceHandle,
        const nova::spine::SpineCoordinateMapping&, Span<const nova::spine::SpineSlotBoundaryRule>,
        nova::spine::SpineEvaluationBuffers&) noexcept override {
        return Result<nova::spine::SpineEvaluationOutput>::Failure(DisabledErr());
    }
    void AbortWorkingDomainEvaluation(nova::spine::SpineWorkingDomainHandle) noexcept override {}
#endif

private:
    nova::spine::SpinePrivateBridge* m_bridge = nullptr;
    bool m_supportsScreenBlend = false;
    bool m_forceDisableParallelIsolationForTest = false;
};

} // namespace nova::spine_2d
