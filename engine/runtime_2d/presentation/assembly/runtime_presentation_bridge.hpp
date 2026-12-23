#pragma once

// P23 Closeout Stream 1: Live Runtime2DApp Presentation Integration Facade.
//
// Wires the verified common-subset presentation stack directly into Runtime2DApp's
// live fixed-step, update, extract, render, UI (<nova-view>), and device-loss lifecycle
// without changing Runtime2DApp's public ABI (runtime_app.hpp) or introducing STL/RmlUi headers.
//
// Strictly zero-STL (ADR-0012).

#include <stddef.h>
#include <stdint.h>

#include "material_pipeline_registry.hpp"
#include "presentation_assembly.hpp"
#include "runtime_app.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::presentation::contract {
struct PresentationHandle;
}

namespace nova::runtime2d::presentation {

struct PresentationMountOptions {
    bool explicitEmptyCatalog = false;
    bool enableSpine = false;
    LayoutDigest32 apiSchemaSha256{};
    LayoutDigest32 shaderPackageSha256{};
    LayoutDigest32 opTableSha256{};
    // P24 + TD-025 formal Spine/Compute passthrough & VFX routing mode (backward-compatible defaults).
    bool enableCompute = false;
    bool requireOfficialSpineVendor = false;
    EffectExecutionMode defaultEffectExecutionMode = EffectExecutionMode::Auto;
};

struct UiSlotMountDesc {
    StringView viewKey{};
    uint32_t targetSlot = 0u;           // Non-zero => Sample offscreen RenderTexture slot
    uint64_t sourceInstanceId = 0u;     // Non-zero => Direct/Isolate presentation source
    bool worldSpaceSource = true;       // true => WorldScaled (paused when world paused), false => UIUnscaled
    bool ownedByDocument = false;       // true => retired on document close
    bool interactive = true;            // true => accepts pointer hit-testing
    float sourceWidth = 128.0f;
    float sourceHeight = 128.0f;
    bool spineActor = false; // Borrow a world pose, sourceInstanceId is the full EntityHandle::raw.
};

// Script image slots own a dedicated document and source. Open a window
// containing one matching <nova-view> before mounting, then pass this lease
// to pres_ui_bind_image / pres_ui_unbind. Close the document before remount.
struct UiScriptImageLease {
    uint64_t windowLeaseId = 0u;
    uint64_t slotKey = 0u;
    uint32_t bindingGeneration = 0u;
};

[[nodiscard]] Result<UiScriptImageLease> MountRuntimeUiImageSlot(
    Runtime2DApp& app, uint32_t documentSlot, StringView windowId, uint64_t slotKey,
    const UiSlotMountDesc& slot) noexcept;
[[nodiscard]] bool RuntimeUiImageWasDrawn(const Runtime2DApp& app, UiScriptImageLease lease,
                                           uint64_t textureGuid) noexcept;

struct UiSlotAsyncTicketHandle {
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint32_t documentSlot = 0u;
    uint32_t documentGeneration = 0u;
    uint32_t bindingGeneration = 0u;
    uint32_t slotIndex = 0u;
    uint64_t deviceEpoch = 0u;
    uint64_t ticketSeq = 0u;
    uint64_t contentVersion = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return ticketSeq != 0u && documentGeneration != 0u; }
};

struct RuntimePresentationTelemetry {
    bool initialized = false;
    bool catalogMounted = false;
    bool explicitEmptyCatalog = false;
    uint64_t catalogMountEpoch = 0u;
    uint32_t catalogRecordCount = 0u;
    uint32_t decodedNef1Count = 0u;
    uint32_t decodedSpriteMapCount = 0u;

    // 4-domain presentation clocks & redraw deduplication (P05)
    uint64_t presentationUpdateSeq = 0u;
    uint64_t worldVisualAdvances = 0u;
    uint64_t uiUnscaledAdvances = 0u;
    uint64_t redrawSkippedAdvances = 0u;

    // Fixed-step P21 Group-6 script command & rollback counters
    uint64_t committedPresentationBatches = 0u;
    uint64_t committedPresentationOps = 0u;
    uint64_t rolledBackPresentationBatches = 0u;
    uint64_t logicFingerprint = 0u;
    uint32_t activeReceipts = 0u;
    uint64_t receiptOverflowRejected = 0u;

    // Live common-subset runtime pools (P04/P10/P12/P13/P14/P20/P22/TD-019)
    uint32_t presentationSceneNodeCount = 0u;
    uint32_t activeTweenRoots = 0u;
    uint64_t tweenStepsExecuted = 0u;
    uint32_t activeCpuVfxEffects = 0u;
    uint32_t activeCpuVfxParticles = 0u;
    uint32_t extractedCpuVfxQuads = 0u;
    uint32_t activeSpriteDraws = 0u;
    uint32_t extractedSpriteSegments = 0u;
    uint32_t extractedSpriteItems = 0u;
    uint32_t activeLogicalRenderTextures = 0u;
    uint32_t renderTextureDeviceEpoch = 0u;

    // RmlUi <nova-view> presentation bridge (P20)
    bool uiNovaViewRegistered = false;
    uint32_t uiMountedDocuments = 0u;
    uint32_t uiNovaViewRenderCallbacks = 0u;
    uint32_t uiSlotDrawsLastFrame = 0u;
    uint32_t uiStaleTicketsRejected = 0u;
    uint32_t uiActiveLeases = 0u;

    // Adaptive quality controller & honest unavailable GPU timing (P22)
    uint8_t qualityCurrentTier = 0u;
    uint32_t qualityEvaluatedWindows = 0u;
    uint32_t qualityGpuUnavailableWindows = 0u;

    // TD-019 per-material pipeline registry
    uint32_t materialActiveCount = 0u;
    uint32_t materialStaleCount = 0u;

    // P24 + TD-025 formal Spine/Compute runtime passthrough & routing counters
    bool spineEnabled = false;
    bool computeEnabled = false;
    uint8_t defaultEffectExecutionMode = 0u;
    uint32_t computeRoutedEffects = 0u;
    uint32_t computeRejectedForceGpuCount = 0u;
    uint32_t extractedCpuVfxTrails = 0u;
    uint32_t extractedComputeVfxImages = 0u;
    uint64_t acceptedVfxLocalSteps = 0u;
    uint64_t pendingVfxLocalSteps = 0u;
    uint64_t rejectedVfxAdvances = 0u;
    uint32_t spineWorldDraws = 0u;
    uint64_t spinePoseEvaluations = 0u;
    ErrorCode lastVfxAdvanceError = ErrorCode::Ok;
    // Subset of acceptedVfxLocalSteps drained from existing debt after rejecting a new sample.
    uint64_t backlogOnlyVfxLocalSteps = 0u;
};

// Explicitly initializes the lazy live presentation bundle on a Runtime2DApp instance.
[[nodiscard]] Result<void> EnsureRuntimePresentationReady(Runtime2DApp& app) noexcept;

// Mounts an NPAC v1 presentation catalog (explicit 32B empty or populated with NRG1/NAT2/NSM1/NPTR/NEF1).
// Validates atomically via both PresentationAssemblySession and asset::PresentationCatalogMount;
// on ANY failure, preserves the previously active catalog and releases candidate leases cleanly.
[[nodiscard]] Result<void> MountRuntimePresentationCatalog(Runtime2DApp& app, Span<const uint8_t> catalogBytes,
                                                           Span<const uint8_t> payloadBytes,
                                                           const PresentationMountOptions& options = {}) noexcept;

// Registers or rebinds a TD-019 per-material pipeline on the app's live MaterialPipelineRegistry.
[[nodiscard]] Result<void> RegisterRuntimeMaterialPipeline(
    Runtime2DApp& app, const MaterialPipelineDesc& desc, const ExpectedMaterialLayout* expected = nullptr) noexcept;
[[nodiscard]] Result<void> RebindRuntimeMaterialPipeline(
    Runtime2DApp& app, uint32_t materialSlotId, uint32_t newGeneration, uint32_t newEpoch,
    rhi::RenderPipelineHandle newPipeline, const ExpectedMaterialLayout* expected = nullptr) noexcept;

// Creates a live logical offscreen RenderTexture in P13 RenderTexturePool + backing RHI texture,
// and registers it as a sampleable target in P20 UiPresentationBridge.
[[nodiscard]] Result<uint32_t> CreateRuntimeOffscreenTarget(Runtime2DApp& app, uint32_t width, uint32_t height) noexcept;

// Mounts / closes a document's <nova-view> slot binding table on P20 UiPresentationBridge.
// MountRuntimeUiPresentationDocumentForWindow scopes bindings to an explicit RmlUi windowId (TD-030).
[[nodiscard]] Result<uint32_t> MountRuntimeUiPresentationDocument(Runtime2DApp& app, uint32_t documentSlot,
                                                                  Span<const UiSlotMountDesc> slots) noexcept;
[[nodiscard]] Result<uint32_t> MountRuntimeUiPresentationDocumentForWindow(Runtime2DApp& app, uint32_t documentSlot,
                                                                           StringView windowId,
                                                                           Span<const UiSlotMountDesc> slots) noexcept;
[[nodiscard]] Result<void> CloseRuntimeUiPresentationDocument(Runtime2DApp& app, uint32_t documentSlot,
                                                              uint64_t gpuRetireFence = 0u) noexcept;

// Submits and delivers an async ticket bound to a mounted <nova-view> slot (rejects stale generation on close/reopen).
[[nodiscard]] Result<UiSlotAsyncTicketHandle> SubmitRuntimeUiSlotAsyncTicket(Runtime2DApp& app, uint32_t documentSlot,
                                                                             uint32_t slotIndex,
                                                                             uint64_t contentVersion = 1u) noexcept;
[[nodiscard]] Result<void> DeliverRuntimeUiSlotAsyncTicket(Runtime2DApp& app, const UiSlotAsyncTicketHandle& ticket,
                                                           uint64_t payloadTag = 1u) noexcept;

// Advances GPU fence reclamation on P13 RenderTexturePool and P20 UiPresentationBridge.
void NotifyRuntimePresentationGpuFenceCompleted(Runtime2DApp& app, uint64_t completedFence) noexcept;

// Synchronizes presentation pools on explicit device-lost / RebindDevice recovery.
void NotifyRuntimePresentationDeviceLost(Runtime2DApp& app) noexcept;
[[nodiscard]] Result<void> RecoverRuntimePresentationAfterRebind(Runtime2DApp& app) noexcept;

// Returns the last committed emitter anchor. Never samples another pose or advances an effect.
[[nodiscard]] Result<Vec2> QueryRuntimeVfxAnchor(
    const Runtime2DApp& app, const ::nova::presentation::contract::PresentationHandle& handle) noexcept;

// Queries live presentation runtime counters and diagnostics.
[[nodiscard]] RuntimePresentationTelemetry QueryRuntimePresentationTelemetry(const Runtime2DApp& app) noexcept;

} // namespace nova::runtime2d::presentation
