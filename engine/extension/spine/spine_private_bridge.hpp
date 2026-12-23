#pragma once

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "spine_bridge_types.hpp"
#include "spine_config.hpp"
#include "spn1_format.hpp"

// Official Spine private-bridge abstraction (P03 -> P16 boundary).
//
// Strict isolation guarantees (ADR-0012, docs/third-party.md, spine.md §1):
// 1. ZERO vendor Spine headers, ZERO STL containers, and ZERO exceptions in this header.
// 2. When NOVA_ENABLE_SPINE == 0, no Spine runtime translation unit is compiled or linked;
//    all gate queries are constexpr/inline and return ErrorCode::UnsupportedPlatform.
// 3. When NOVA_ENABLE_SPINE == 1, all vendor types (or contract-mock state) live strictly
//    behind the opaque pImpl inside engine/extension/spine/private/.

namespace nova::spine {

#if NOVA_ENABLE_SPINE

class SpinePrivateBridge {
public:
    SpinePrivateBridge() noexcept = default;
    ~SpinePrivateBridge() noexcept;

    SpinePrivateBridge(const SpinePrivateBridge&) = delete;
    SpinePrivateBridge& operator=(const SpinePrivateBridge&) = delete;
    SpinePrivateBridge(SpinePrivateBridge&& other) noexcept;
    SpinePrivateBridge& operator=(SpinePrivateBridge&& other) noexcept;

    [[nodiscard]] static constexpr bool IsCompileTimeEnabled() noexcept { return true; }

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          const SpineBridgeConfig& config = SpineBridgeConfig{}) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] SpineAdmissionInfo AdmissionInfo() const noexcept;
    [[nodiscard]] SpineWorkingDomainStats WorkingDomainStats() const noexcept;

    // Asset loading / unloading (memory view only; bridge never opens files or uploads GPU textures).
    [[nodiscard]] Result<SpineAssetHandle> LoadAssetFromSpn1(
        uint64_t assetGuid, uint64_t contentVersion, Span<const uint8_t> spn1Body,
        Span<const Spn1DeclaredDependency> declaredTextureDeps,
        Spn1ValidationDiagnostic* outDiag = nullptr) noexcept;
    [[nodiscard]] Result<SpineAssetDesc> DescribeAsset(SpineAssetHandle asset) const noexcept;
    [[nodiscard]] Result<void> UnloadAsset(SpineAssetHandle asset) noexcept;

    // Instance lifecycle & pool reuse (generation-checked handles).
    [[nodiscard]] Result<SpineInstanceHandle> CreateInstance(SpineAssetHandle asset,
                                                             uint32_t creationOrder) noexcept;
    [[nodiscard]] Result<void> DestroyInstance(SpineInstanceHandle instance) noexcept;
    [[nodiscard]] Result<void> ResetInstanceForPool(SpineInstanceHandle instance) noexcept;

    // Track commands & immediate event drain (spine.md §3.1, §3.2).
    // Returns unique playId on success. Immediate callbacks (Interrupt/End/Start) are copied by value.
    [[nodiscard]] Result<uint64_t> SubmitTrackCommand(SpineInstanceHandle instance, const SpineTrackCommand& cmd,
                                                      Span<SpineTrackEvent> outImmediateEvents,
                                                      uint32_t& outImmediateEventCount) noexcept;
    [[nodiscard]] Result<void> ClearTrack(SpineInstanceHandle instance, uint32_t trackIndex,
                                          Span<SpineTrackEvent> outImmediateEvents,
                                          uint32_t& outImmediateEventCount) noexcept;
    [[nodiscard]] Result<void> SetTimeScale(SpineInstanceHandle instance, float timeScale) noexcept;

    // Outfit / skin combination & attachment overrides (atomic validation; failure preserves old state).
    [[nodiscard]] Result<void> SetSkinCombination(SpineInstanceHandle instance,
                                                  Span<const SpineSkinLayerEntry> skinLayers) noexcept;
    [[nodiscard]] Result<void> ApplyAttachmentOverride(SpineInstanceHandle instance,
                                                       const SpineAttachmentOverride& ov) noexcept;

    // A binding must identify exactly one bone, independently of the first published pose.
    [[nodiscard]] bool HasBoneKey(SpineInstanceHandle instance, uint32_t boneKey) const noexcept;

    // Dynamic slot order, visibility, and clipping configuration (spine.md §5).
    [[nodiscard]] Result<void> SetSlotDrawOrder(SpineInstanceHandle instance,
                                                Span<const uint32_t> slotKeys) noexcept;
    [[nodiscard]] bool HasSlotKey(SpineInstanceHandle instance, uint32_t slotKey) const noexcept;
    [[nodiscard]] Result<void> SetSlotVisible(SpineInstanceHandle instance, uint32_t slotKey,
                                              bool visible) noexcept;
    [[nodiscard]] Result<void> SetClipState(SpineInstanceHandle instance, bool enabled, uint32_t contourVertices,
                                            uint32_t endSlotKey, bool forceOverflowForTest = false) noexcept;

    // Atomic single-call step + evaluation (acquires an isolated working domain internally).
    [[nodiscard]] Result<SpineEvaluationOutput> StepAndEvaluate(
        SpineInstanceHandle instance, float deltaSeconds, const SpineCoordinateMapping& coordMap,
        Span<const SpineSlotBoundaryRule> slotBoundaries, SpineEvaluationBuffers& outBuffers) noexcept;

    // Two-phase working-domain evaluation for parallel workers and deterministic interleaving verification.
    // BeginWorkingDomainEvaluation acquires an exclusive mutable Sequence/LinkedMesh working copy.
    // FinishWorkingDomainEvaluation copies geometry/events into outBuffers and releases the domain lease.
    [[nodiscard]] Result<SpineWorkingDomainHandle> BeginWorkingDomainEvaluation(SpineInstanceHandle instance,
                                                                                float deltaSeconds) noexcept;
    [[nodiscard]] Result<uintptr_t> QueryWorkingDomainAttachmentAddressTag(
        SpineWorkingDomainHandle domain) const noexcept;
    [[nodiscard]] Result<SpineEvaluationOutput> FinishWorkingDomainEvaluation(
        SpineWorkingDomainHandle domain, SpineInstanceHandle instance, const SpineCoordinateMapping& coordMap,
        Span<const SpineSlotBoundaryRule> slotBoundaries, SpineEvaluationBuffers& outBuffers) noexcept;
    void AbortWorkingDomainEvaluation(SpineWorkingDomainHandle domain) noexcept;

private:
    struct Impl;
    Impl* m_impl = nullptr;
    AllocatorContext m_allocator{};
};

#else // NOVA_ENABLE_SPINE == 0

// Compile-time disabled gate: header-only, zero link symbols, zero pools, zero vendor dependencies.
class SpinePrivateBridge {
public:
    constexpr SpinePrivateBridge() noexcept = default;
    ~SpinePrivateBridge() noexcept = default;

    SpinePrivateBridge(const SpinePrivateBridge&) = delete;
    SpinePrivateBridge& operator=(const SpinePrivateBridge&) = delete;
    SpinePrivateBridge(SpinePrivateBridge&&) noexcept = default;
    SpinePrivateBridge& operator=(SpinePrivateBridge&&) noexcept = default;

    [[nodiscard]] static constexpr bool IsCompileTimeEnabled() noexcept { return false; }
    [[nodiscard]] constexpr bool IsInitialized() const noexcept { return false; }
    [[nodiscard]] constexpr SpineAdmissionInfo AdmissionInfo() const noexcept { return QuerySpineAdmissionInfo(); }
    [[nodiscard]] constexpr SpineWorkingDomainStats WorkingDomainStats() const noexcept {
        return SpineWorkingDomainStats{};
    }

    [[nodiscard]] static inline Result<void> DisabledFailure() noexcept {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView::FromBytes("Spine.Gate", 10),
                                           StringView::FromBytes("Spine extension disabled at compile time", 38), 0u});
    }

    [[nodiscard]] inline Result<void> Initialize(AllocatorContext /*allocator*/,
                                                 const SpineBridgeConfig& /*config*/ = SpineBridgeConfig{}) noexcept {
        return DisabledFailure();
    }
    inline void Shutdown() noexcept {}
};

#endif // NOVA_ENABLE_SPINE

} // namespace nova::spine
