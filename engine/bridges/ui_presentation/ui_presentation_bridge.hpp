#pragma once

// NovaEngine P20: Two-phase RmlUi presentation bridge.
// Public header exposes ZERO RmlUi headers/types and ZERO STL containers (ADR-0012).

#include <stddef.h>
#include <stdint.h>

#include "graphics2d.hpp"
#include "ui_presentation_math.hpp"
#include "ui_presentation_types.hpp"

namespace nova::ui {
class UiWindowStack;
struct UiWindowHandle;
enum class UiWindowStackObserverEvent : uint8_t;
} // namespace nova::ui

namespace nova::ui_presentation {

class UiPresentationBridge {
public:
    static constexpr uint32_t kIsolateSurfaceDim = 16u;

    UiPresentationBridge() noexcept = default;
    ~UiPresentationBridge() noexcept;
    UiPresentationBridge(const UiPresentationBridge&) = delete;
    UiPresentationBridge& operator=(const UiPresentationBridge&) = delete;

    void Initialize(uint64_t sessionId, uint64_t initialDeviceEpoch = 1u,
                    const BridgeLimits& limits = BridgeLimits{}) noexcept;
    void Reset() noexcept;

    // Runtime2D owns a single active world. After closing all its documents,
    // discard borrowed sources and undelivered tickets too. Preserve device
    // readiness, generations, ticket IDs and GPU leases awaiting a real fence.
    void RetireClosedWorld(uint64_t worldKey) noexcept {
        for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
            if (m_sources[i].occupied && m_sources[i].desc.worldKey == worldKey) m_sources[i] = {};
        }
        for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
            if (m_tickets[i].active && m_tickets[i].ticket.worldKey == worldKey) {
                m_tickets[i] = {};
                --m_leases.activeTicketLeases;
            }
        }
        m_worldScaledClock = m_worldUnscaledClock = 0.0;
        m_framePrepared = false;
        m_frameDrawCount = m_candidateHitCount = m_publishedHitCount = m_pointerEventCount = 0u;
        m_publishedPresentationToken = 0u;
    }

    // Optional hook for @p16-spine-bridge (zero Spine headers in P20).
    void RegisterSpineAdapter(ISpineSlotSourceAdapter* adapter) noexcept { m_spineAdapter = adapter; }
    [[nodiscard]] ISpineSlotSourceAdapter* SpineAdapter() const noexcept { return m_spineAdapter; }

    // Baseline source & RenderTexture target registries.
    [[nodiscard]] Result<void> RegisterSource(const PresentationSourceDesc& desc) noexcept;
    [[nodiscard]] Result<void> UpdateSourcePrimitives(uint64_t worldKey, uint64_t sourceInstanceId,
                                                      Span<const ColorPatchPrimitive> primitives) noexcept;
    void UnregisterSource(uint64_t worldKey, uint64_t sourceInstanceId) noexcept;
    [[nodiscard]] bool IsSourceAlive(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept;
    [[nodiscard]] uint32_t GetSourceAdvanceCount(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept;
    [[nodiscard]] double GetSourceElapsedTime(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept;

    [[nodiscard]] Result<void> RegisterTarget(const RegisteredTargetDesc& desc) noexcept;
    [[nodiscard]] Result<void> UpdateTargetContent(uint32_t targetSlot, uint64_t contentVersion, uint64_t deviceEpoch,
                                                   rhi::TextureHandle texture, bool hasCameraInverse = false,
                                                   const CameraInverseToken& cameraToken = CameraInverseToken{}) noexcept;
    void MarkTargetUnwritten(uint32_t targetSlot) noexcept;
    void DestroyTarget(uint32_t targetSlot) noexcept;
    [[nodiscard]] const RegisteredTargetDesc* FindTarget(uint32_t targetSlot) const noexcept;

    // Document slot mounting, hot-swap, rebind & lifecycle (rmlui.md §2, §3, §7).
    [[nodiscard]] Result<DocumentTableIdentity> MountDocumentBindingTable(
        uint64_t worldKey, uint32_t contextSlot, uint32_t contextGeneration, uint32_t documentSlot,
        uint64_t layoutRevision, Span<const SlotBindingDesc> slots) noexcept;

    [[nodiscard]] Result<DocumentTableIdentity> RebindDocumentSlot(
        const DocumentTableIdentity& identity, uint32_t slotIndex, const SlotBindingDesc& newDesc) noexcept;

    [[nodiscard]] Result<void> SetSlotTweenOpacity(const DocumentTableIdentity& identity, uint32_t slotIndex,
                                                   float tweenOpacity) noexcept;
    [[nodiscard]] Result<void> SetSlotOuterMaskCoverage(const DocumentTableIdentity& identity, uint32_t slotIndex,
                                                        float coverage) noexcept;
    [[nodiscard]] Result<void> UpdateDocumentLayoutRevision(const DocumentTableIdentity& identity,
                                                            uint64_t newLayoutRevision) noexcept;

    // Closes document: disables input, emits single cancel if captured, invalidates tickets,
    // releases Borrow leases (leaving world sources alive), stops/retires Own sources, bumps generation.
    [[nodiscard]] Result<void> CloseDocument(const DocumentTableIdentity& identity,
                                             uint64_t gpuRetireFence = 0u) noexcept;

    [[nodiscard]] bool IsDocumentMounted(const DocumentTableIdentity& identity) const noexcept;
    [[nodiscard]] Result<uint32_t> LookupSlotIndexByKey(const DocumentTableIdentity& identity,
                                                        StringView viewKey) const noexcept;
    [[nodiscard]] bool IsSlotSourceAvailable(const DocumentTableIdentity& identity, uint32_t slotIndex) const noexcept;
    [[nodiscard]] ErrorCode GetSlotOptionalUnavailableReason(const DocumentTableIdentity& identity,
                                                             uint32_t slotIndex) const noexcept;
    [[nodiscard]] bool HasLiveDocumentInSlot(uint32_t documentSlot) const noexcept;
    [[nodiscard]] DocumentTableIdentity ActiveDocumentIdentity(uint32_t documentSlot) const noexcept;

    // Clocks & cross-viewport advance deduplication (rmlui.md §4, V16).
    void AdvanceClocks(double deltaSeconds, bool worldPaused) noexcept;
    [[nodiscard]] double WorldScaledClockSeconds() const noexcept { return m_worldScaledClock; }
    [[nodiscard]] double WorldUnscaledClockSeconds() const noexcept { return m_worldUnscaledClock; }
    [[nodiscard]] double UiUnscaledClockSeconds() const noexcept { return m_uiUnscaledClock; }
    [[nodiscard]] uint64_t CurrentSampleSeq() const noexcept { return m_sampleSeq; }

    // Marks that a world viewport / preview camera already needed this source in the current sampleSeq.
    void AdvanceWorldSourceForViewport(uint64_t worldKey, uint64_t sourceInstanceId) noexcept;

    // Two-phase frame execution (rmlui.md §4).
    [[nodiscard]] Result<void> PrepareFrame(uint64_t surfaceRevision) noexcept;

    // Records a regular UI / CJK text draw in the same monotonic paint order as slots.
    [[nodiscard]] Result<uint64_t> RecordRegularUiDraw(uint32_t documentSlot, const RectF& dstRectPhysical,
                                                       const PixelRectI& clipRectPhysical, StringView label) noexcept;

    // Invoked during RmlUi Element::OnRender for a mounted <nova-view> slot.
    [[nodiscard]] Result<void> RenderSlotInPlace(const DocumentTableIdentity& identity,
                                                 const SlotRenderGeometryInput& geomInput,
                                                 render::Graphics2D* optionalGraphics2D = nullptr) noexcept;

    // Finalizes frame, checks latched first error, atomically publishes hit snapshot & presentation token.
    [[nodiscard]] Result<uint64_t> FinalizeAndPublishFrame(uint64_t gpuSubmitFence = 0u) noexcept;
    // Discards an extracted/prepared frame without modifying published hit snapshots or GPU retire fences.
    void DiscardPreparedFrame() noexcept;

    // Hit testing & pointer capture state machine (rmlui.md §6, frame-walkthrough.md §4).
    [[nodiscard]] SlotHitResult HitTestLogical(Vec2 logicalPoint, float dpr, uint64_t expectedSurfaceRevision) const noexcept;
    [[nodiscard]] SlotHitResult HitTestHostPhysical(Vec2 hostPhysicalPoint, float dpr,
                                                    uint64_t expectedSurfaceRevision) const noexcept;

    [[nodiscard]] Result<SlotHitResult> ProcessPointerDown(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                           uint64_t surfaceRevision) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerMove(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                  uint64_t surfaceRevision) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerUp(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                uint64_t surfaceRevision) noexcept;
    void CancelActiveCapture(CaptureCancelReason reason) noexcept;
    [[nodiscard]] bool HasActiveCapture() const noexcept { return m_capture.active; }

    // Async ticket lifecycle (stale ticket/callback rejection on close/reopen, V16).
    [[nodiscard]] Result<AsyncSlotTicket> SubmitAsyncTicket(const DocumentTableIdentity& identity, uint32_t slotIndex,
                                                            uint64_t contentVersion = 0u) noexcept;
    [[nodiscard]] Result<void> DeliverAsyncTicketCallback(const AsyncSlotTicket& ticket,
                                                          uint64_t payloadTag = 0u) noexcept;
    [[nodiscard]] uint64_t GetSlotLastDeliveredPayload(const DocumentTableIdentity& identity,
                                                       uint32_t slotIndex) const noexcept;

    // Device lost / rebuild & GPU fence completion (rmlui.md §7, V13/V16).
    void OnDeviceLost(uint64_t newPendingEpoch) noexcept;
    [[nodiscard]] Result<void> RebuildDevice(bool simulateFailure = false) noexcept;
    [[nodiscard]] bool IsDeviceReady() const noexcept { return m_deviceReady; }
    [[nodiscard]] uint64_t DeviceEpoch() const noexcept { return m_deviceEpoch; }
    void CollectCompletedGpuFences(uint64_t completedFence) noexcept;

    // Inspection & diagnostics.
    [[nodiscard]] const PresentationFirstError& FirstError() const noexcept { return m_firstError; }
    [[nodiscard]] const LeaseCounters& Leases() const noexcept { return m_leases; }
    [[nodiscard]] const FrameDiagnostics& Diagnostics() const noexcept { return m_diagnostics; }
    [[nodiscard]] Span<const RecordedSlotDraw> LastFrameDraws() const noexcept {
        return Span<const RecordedSlotDraw>(m_frameDraws.Data(), m_frameDrawCount);
    }
    [[nodiscard]] Span<const PublishedSlotHitRecord> PublishedHitRecords() const noexcept {
        return Span<const PublishedSlotHitRecord>(m_publishedHits.Data(), m_publishedHitCount);
    }
    [[nodiscard]] Span<const SlotPointerEvent> DrainPointerEvents(Span<SlotPointerEvent> outEvents) noexcept;
    [[nodiscard]] uint32_t PendingPointerEventCount() const noexcept { return m_pointerEventCount; }

    // Reference software premultiplied surface of the last rendered frame (for exact V13/V16 pixel checks).
    [[nodiscard]] const SoftwarePremulSurface<kIsolateSurfaceDim, kIsolateSurfaceDim>& LastCompositedSurface()
        const noexcept {
        return m_compositedSurface;
    }
    [[nodiscard]] const SoftwarePremulSurface<kIsolateSurfaceDim, kIsolateSurfaceDim>& LastIsolateSurface()
        const noexcept {
        return m_isolateSurface;
    }

private:
    struct SourceEntry {
        PresentationSourceDesc desc{};
        bool occupied = false;
        uint32_t advanceCount = 0u;
        double elapsedTime = 0.0;
        uint64_t lastAdvancedSampleSeq = 0u;
        uint32_t lastSpinePoseSeq = 0u;
        uint32_t borrowLeaseCount = 0u;
    };

    struct TargetEntry {
        RegisteredTargetDesc desc{};
        bool occupied = false;
        uint32_t readerLeaseCount = 0u;
    };

    struct MountedSlotState {
        SlotBindingDesc desc{};
        bool active = false;
        bool sourceAvailable = false;
        ErrorCode unavailableReason = ErrorCode::Ok;
        uint64_t lastDeliveredPayload = 0u;
        bool holdsSourceLease = false;
        bool holdsTextureLease = false;
    };

    struct MountedDocument {
        bool occupied = false;
        bool inputEnabled = false;
        uint32_t nextDocumentGeneration = 1u;
        uint32_t nextBindingGeneration = 1u;
        DocumentTableIdentity identity{};
        FixedArray<MountedSlotState, kMaxSlotsPerDocument> slots{};
        uint32_t slotCount = 0u;
    };

    struct TicketEntry {
        AsyncSlotTicket ticket{};
        bool active = false;
    };

    struct RetiredLeaseEntry {
        bool active = false;
        uint64_t retireFence = 0u;
        uint32_t count = 0u;
    };

    struct PointerCaptureState {
        bool active = false;
        uint32_t pointerId = 0u;
        DocumentTableIdentity identity{};
        uint32_t slotIndex = 0u;
        uint64_t presentationToken = 0u;
        Vec2 startSourcePoint{0.0f, 0.0f};
        bool movedBeyondClickSlop = false;
    };

    struct HitWindowGuard {
        const ui::UiWindowStack* stack = nullptr;
        uint32_t slot = 0u;
        uint32_t generation = 0u;
        uint32_t stackGeneration = 0u;
    };

    static void OnWindowStackObserverEvent(void* userData, const ui::UiWindowStack* stack,
                                           ui::UiWindowStackObserverEvent event,
                                           ui::UiWindowHandle affectedWindow) noexcept;
    void BindWindowStackObserver(ui::UiWindowStack* stack) noexcept;
    void DetachWindowStackObserver() noexcept;
    [[nodiscard]] bool IsHitGuardInputAllowed(const HitWindowGuard& guard, ErrorCode& outRejectReason) const noexcept;

    [[nodiscard]] SourceEntry* FindSourceMut(uint64_t worldKey, uint64_t sourceInstanceId) noexcept;
    [[nodiscard]] const SourceEntry* FindSourceConst(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept;
    [[nodiscard]] TargetEntry* FindTargetMut(uint32_t targetSlot) noexcept;
    [[nodiscard]] const TargetEntry* FindTargetConst(uint32_t targetSlot) const noexcept;
    [[nodiscard]] MountedDocument* ResolveMountedDocument(const DocumentTableIdentity& identity) noexcept;
    [[nodiscard]] const MountedDocument* ResolveMountedDocument(const DocumentTableIdentity& identity) const noexcept;

    [[nodiscard]] Result<void> ValidateSingleSlotDesc(uint64_t docWorldKey, const SlotBindingDesc& desc,
                                                      bool& outSourceAvailable,
                                                      ErrorCode& outUnavailableReason) const noexcept;
    void AcquireSlotLeases(MountedSlotState& slot) noexcept;
    void ReleaseSlotLeases(MountedSlotState& slot, uint64_t gpuRetireFence) noexcept;
    void EnqueueRetiredLease(uint64_t retireFence, uint32_t count) noexcept;
    void AdvanceSourceOnce(uint64_t worldKey, uint64_t sourceInstanceId, PresentationClockDomain domain,
                           SlotSourceKind kind) noexcept;
    [[nodiscard]] Result<void> PreflightTargetDependencies() noexcept;
    void LatchFirstError(ErrorCode code, SlotStage stage, uint32_t docSlot, uint32_t slotIndex,
                         const char* detail) noexcept;
    void PushPointerEvent(const SlotPointerEvent& ev) noexcept;
    [[nodiscard]] const PublishedSlotHitRecord* FindPublishedRecord(const DocumentTableIdentity& identity,
                                                                    uint32_t slotIndex) const noexcept;

    uint64_t m_sessionId = 1u;
    uint64_t m_deviceEpoch = 1u;
    bool m_deviceReady = true;
    BridgeLimits m_limits{};
    ISpineSlotSourceAdapter* m_spineAdapter = nullptr;

    double m_worldScaledClock = 0.0;
    double m_worldUnscaledClock = 0.0;
    double m_uiUnscaledClock = 0.0;
    double m_lastWorldScaledDt = 0.0;
    double m_lastWorldUnscaledDt = 0.0;
    double m_lastUiUnscaledDt = 0.0;
    uint64_t m_sampleSeq = 0u;

    bool m_framePrepared = false;
    uint64_t m_currentSurfaceRevision = 0u;
    uint64_t m_publishedSurfaceRevision = 0u;
    uint64_t m_nextPresentationToken = 1u;
    uint64_t m_publishedPresentationToken = 0u;
    uint64_t m_nextPaintOrder = 1u;
    uint64_t m_nextTicketId = 1u;
    uint32_t m_frameIsolateAllocCount = 0u;

    FixedArray<SourceEntry, kMaxRegisteredSources> m_sources{};
    FixedArray<TargetEntry, kMaxRegisteredTargets> m_targets{};
    FixedArray<MountedDocument, kMaxDocuments> m_documents{};
    FixedArray<TicketEntry, kMaxAsyncTickets> m_tickets{};
    FixedArray<RetiredLeaseEntry, kMaxAsyncTickets> m_retiredLeases{};

    FixedArray<RecordedSlotDraw, kMaxFrameDrawRecords> m_frameDraws{};
    uint32_t m_frameDrawCount = 0u;

    FixedArray<PublishedSlotHitRecord, kMaxSlotsPerDocument * kMaxDocuments> m_candidateHits{};
    FixedArray<HitWindowGuard, kMaxSlotsPerDocument * kMaxDocuments> m_candidateHitGuards{};
    uint32_t m_candidateHitCount = 0u;
    FixedArray<PublishedSlotHitRecord, kMaxSlotsPerDocument * kMaxDocuments> m_publishedHits{};
    FixedArray<HitWindowGuard, kMaxSlotsPerDocument * kMaxDocuments> m_publishedHitGuards{};
    uint32_t m_publishedHitCount = 0u;

    PointerCaptureState m_capture{};
    HitWindowGuard m_captureWindowGuard{};
    ui::UiWindowStack* m_boundWindowStack = nullptr;
    FixedArray<SlotPointerEvent, kMaxPointerEvents> m_pointerEvents{};
    uint32_t m_pointerEventCount = 0u;

    PresentationFirstError m_firstError{};
    LeaseCounters m_leases{};
    FrameDiagnostics m_diagnostics{};

    SoftwarePremulSurface<kIsolateSurfaceDim, kIsolateSurfaceDim> m_isolateSurface{};
    SoftwarePremulSurface<kIsolateSurfaceDim, kIsolateSurfaceDim> m_compositedSurface{};
};

} // namespace nova::ui_presentation
