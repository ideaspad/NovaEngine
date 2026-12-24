#include "ui_presentation_bridge.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "ui_window_stack.hpp"

namespace nova::ui_presentation {

namespace {

[[nodiscard]] Error MakeBridgeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    Error err{};
    err.code = code;
    err.sourceTag = StringView("ui_presentation");
    err.message = message != nullptr ? StringView(message) : StringView();
    err.position = position;
    return err;
}

[[nodiscard]] bool IsValidFitMode(SlotFitMode mode) noexcept {
    return mode == SlotFitMode::Contain || mode == SlotFitMode::Cover;
}

[[nodiscard]] bool IsValidInputMode(SlotInputMode mode) noexcept {
    return mode == SlotInputMode::None || mode == SlotInputMode::Box || mode == SlotInputMode::Shape;
}

[[nodiscard]] bool IsValidOwnership(SlotOwnership ownership) noexcept {
    return ownership == SlotOwnership::Borrow || ownership == SlotOwnership::Own;
}

[[nodiscard]] bool IsValidSourceKind(SlotSourceKind kind) noexcept {
    const uint8_t raw = static_cast<uint8_t>(kind);
    return raw <= static_cast<uint8_t>(SlotSourceKind::Composite);
}

[[nodiscard]] bool IsValidRenderMode(SlotRenderMode mode) noexcept {
    return mode == SlotRenderMode::Direct || mode == SlotRenderMode::Sample || mode == SlotRenderMode::Isolate;
}

[[nodiscard]] bool IsValidClockDomain(PresentationClockDomain domain) noexcept {
    return domain == PresentationClockDomain::WorldScaled || domain == PresentationClockDomain::WorldUnscaled ||
           domain == PresentationClockDomain::UIUnscaled;
}

[[nodiscard]] uint32_t PackPremulRgba8(const ColorPremulF& c) noexcept {
    auto toU8 = [](float v) noexcept -> uint32_t {
        const float clamped = Clamp01(v);
        return static_cast<uint32_t>(floorf(clamped * 255.0f + 0.5f));
    };
    const uint32_t r = toU8(c.r);
    const uint32_t g = toU8(c.g);
    const uint32_t b = toU8(c.b);
    const uint32_t a = toU8(c.a);
    return (a << 24u) | (b << 16u) | (g << 8u) | r;
}

} // namespace

UiPresentationBridge::~UiPresentationBridge() noexcept { DetachWindowStackObserver(); }

void UiPresentationBridge::OnWindowStackObserverEvent(void* userData, const ui::UiWindowStack* stack,
                                                      ui::UiWindowStackObserverEvent event,
                                                      ui::UiWindowHandle /*affectedWindow*/) noexcept {
    auto* self = static_cast<UiPresentationBridge*>(userData);
    if (self == nullptr || stack == nullptr) {
        return;
    }
    if (event == ui::UiWindowStackObserverEvent::StackShutdown) {
        if (self->m_boundWindowStack == stack) {
            self->m_boundWindowStack = nullptr;
        }
        if (self->m_capture.active && self->m_captureWindowGuard.stack == stack) {
            self->CancelActiveCapture(CaptureCancelReason::DocumentClosed);
        }
        for (uint32_t i = 0u; i < self->m_candidateHitCount; ++i) {
            if (self->m_candidateHitGuards[i].stack == stack) {
                self->m_candidateHitGuards[i] = HitWindowGuard{};
            }
        }
        for (uint32_t i = 0u; i < self->m_publishedHitCount; ++i) {
            if (self->m_publishedHitGuards[i].stack == stack) {
                self->m_publishedHitGuards[i] = HitWindowGuard{};
            }
        }
        return;
    }

    if (self->m_capture.active && self->m_captureWindowGuard.stack == stack) {
        const ui::UiWindowHandle h{self->m_captureWindowGuard.slot, self->m_captureWindowGuard.generation,
                                   self->m_captureWindowGuard.stackGeneration};
        if (!stack->IsWindowInputAllowed(h)) {
            CaptureCancelReason reason = CaptureCancelReason::FocusLost;
            if (event == ui::UiWindowStackObserverEvent::StackCleared || !stack->IsWindowHandleAlive(h) ||
                stack->GetWindowState(h) == ui::UiWindowState::Closing) {
                reason = CaptureCancelReason::DocumentClosed;
            } else if (stack->IsWindowBlockedByModal(h)) {
                reason = CaptureCancelReason::ModalCovered;
            }
            self->CancelActiveCapture(reason);
        }
    }
}

void UiPresentationBridge::BindWindowStackObserver(ui::UiWindowStack* stack) noexcept {
    if (stack == nullptr || stack == m_boundWindowStack) {
        return;
    }
    DetachWindowStackObserver();
    if (stack->RegisterStackObserver(this, &UiPresentationBridge::OnWindowStackObserverEvent)) {
        m_boundWindowStack = stack;
    }
}

void UiPresentationBridge::DetachWindowStackObserver() noexcept {
    if (m_boundWindowStack != nullptr) {
        m_boundWindowStack->UnregisterStackObserver(this, &UiPresentationBridge::OnWindowStackObserverEvent);
        m_boundWindowStack = nullptr;
    }
}

bool UiPresentationBridge::IsHitGuardInputAllowed(const HitWindowGuard& guard,
                                                  ErrorCode& outRejectReason) const noexcept {
    if (guard.stack == nullptr) {
        return true;
    }
    const ui::UiWindowHandle h{guard.slot, guard.generation, guard.stackGeneration};
    if (guard.stack->IsWindowInputAllowed(h)) {
        return true;
    }
    outRejectReason = guard.stack->IsWindowBlockedByModal(h) ? ErrorCode::InvalidState : ErrorCode::StaleLease;
    return false;
}

void UiPresentationBridge::Initialize(uint64_t sessionId, uint64_t initialDeviceEpoch,
                                      const BridgeLimits& limits) noexcept {
    Reset();
    m_sessionId = sessionId != 0u ? sessionId : 1u;
    m_deviceEpoch = initialDeviceEpoch != 0u ? initialDeviceEpoch : 1u;
    m_deviceReady = true;
    m_limits = limits;
    if (m_limits.maxDrawCommandsPerFrame == 0u || m_limits.maxDrawCommandsPerFrame > kMaxFrameDrawRecords) {
        m_limits.maxDrawCommandsPerFrame = kMaxFrameDrawRecords;
    }
    if (m_limits.maxIsolateTargets == 0u || m_limits.maxIsolateTargets > kMaxIsolateTargets) {
        m_limits.maxIsolateTargets = kMaxIsolateTargets;
    }
    if (m_limits.maxClipDepth == 0u || m_limits.maxClipDepth > kMaxClipAncestors) {
        m_limits.maxClipDepth = kMaxClipAncestors;
    }
}

void UiPresentationBridge::Reset() noexcept {
    DetachWindowStackObserver();
    m_sessionId = 1u;
    m_deviceEpoch = 1u;
    m_deviceReady = true;
    m_limits = BridgeLimits{};
    m_spineAdapter = nullptr;
    m_worldScaledClock = 0.0;
    m_worldUnscaledClock = 0.0;
    m_uiUnscaledClock = 0.0;
    m_lastWorldScaledDt = 0.0;
    m_lastWorldUnscaledDt = 0.0;
    m_lastUiUnscaledDt = 0.0;
    m_sampleSeq = 0u;
    m_framePrepared = false;
    m_currentSurfaceRevision = 0u;
    m_publishedSurfaceRevision = 0u;
    m_nextPresentationToken = 1u;
    m_publishedPresentationToken = 0u;
    m_nextPaintOrder = 1u;
    m_nextTicketId = 1u;
    m_frameIsolateAllocCount = 0u;
    for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
        m_sources[i] = SourceEntry{};
    }
    for (size_t i = 0u; i < kMaxRegisteredTargets; ++i) {
        m_targets[i] = TargetEntry{};
    }
    for (size_t i = 0u; i < kMaxDocuments; ++i) {
        m_documents[i] = MountedDocument{};
    }
    for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
        m_tickets[i] = TicketEntry{};
        m_retiredLeases[i] = RetiredLeaseEntry{};
    }
    m_frameDrawCount = 0u;
    m_candidateHitCount = 0u;
    m_publishedHitCount = 0u;
    m_capture = PointerCaptureState{};
    m_captureWindowGuard = HitWindowGuard{};
    m_pointerEventCount = 0u;
    m_firstError.Clear();
    m_leases = LeaseCounters{};
    m_diagnostics = FrameDiagnostics{};
    m_isolateSurface.Reset(kIsolateSurfaceDim, kIsolateSurfaceDim);
    m_compositedSurface.Reset(kIsolateSurfaceDim, kIsolateSurfaceDim);
}

UiPresentationBridge::SourceEntry* UiPresentationBridge::FindSourceMut(uint64_t worldKey,
                                                                       uint64_t sourceInstanceId) noexcept {
    if (worldKey == 0u || sourceInstanceId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
        if (m_sources[i].occupied && m_sources[i].desc.worldKey == worldKey &&
            m_sources[i].desc.sourceInstanceId == sourceInstanceId) {
            return &m_sources[i];
        }
    }
    return nullptr;
}

const UiPresentationBridge::SourceEntry* UiPresentationBridge::FindSourceConst(
    uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
    if (worldKey == 0u || sourceInstanceId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
        if (m_sources[i].occupied && m_sources[i].desc.worldKey == worldKey &&
            m_sources[i].desc.sourceInstanceId == sourceInstanceId) {
            return &m_sources[i];
        }
    }
    return nullptr;
}

UiPresentationBridge::TargetEntry* UiPresentationBridge::FindTargetMut(uint32_t targetSlot) noexcept {
    if (targetSlot == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxRegisteredTargets; ++i) {
        if (m_targets[i].occupied && m_targets[i].desc.ref.slot == targetSlot) {
            return &m_targets[i];
        }
    }
    return nullptr;
}

const UiPresentationBridge::TargetEntry* UiPresentationBridge::FindTargetConst(uint32_t targetSlot) const noexcept {
    if (targetSlot == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxRegisteredTargets; ++i) {
        if (m_targets[i].occupied && m_targets[i].desc.ref.slot == targetSlot) {
            return &m_targets[i];
        }
    }
    return nullptr;
}

Result<void> UiPresentationBridge::RegisterSource(const PresentationSourceDesc& desc) noexcept {
    if (desc.worldKey == 0u || desc.sourceInstanceId == 0u || !IsValidSourceKind(desc.kind) ||
        !IsValidClockDomain(desc.clockDomain) || !IsFiniteFloat(desc.extent.x) || !IsFiniteFloat(desc.extent.y) ||
        desc.extent.x <= 0.0f || desc.extent.y <= 0.0f || desc.primitiveCount > kMaxDirectPrimitivesPerSlot) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid source descriptor", 1u));
    }
    if (SourceEntry* existing = FindSourceMut(desc.worldKey, desc.sourceInstanceId); existing != nullptr) {
        existing->desc = desc;
        existing->desc.alive = true;
        return Result<void>::Success();
    }
    for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
        if (!m_sources[i].occupied) {
            m_sources[i] = SourceEntry{};
            m_sources[i].desc = desc;
            m_sources[i].desc.alive = true;
            m_sources[i].occupied = true;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "source registry full", 2u));
}

Result<void> UiPresentationBridge::UpdateSourcePrimitives(uint64_t worldKey, uint64_t sourceInstanceId,
                                                          Span<const ColorPatchPrimitive> primitives) noexcept {
    if (primitives.Size() > kMaxDirectPrimitivesPerSlot) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "too many primitives for source", 1u));
    }
    SourceEntry* entry = FindSourceMut(worldKey, sourceInstanceId);
    if (entry == nullptr || !entry->desc.alive) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "source not found", 2u));
    }
    entry->desc.primitiveCount = static_cast<uint32_t>(primitives.Size());
    for (size_t i = 0u; i < primitives.Size(); ++i) {
        entry->desc.primitives[i] = primitives.Data()[i];
    }
    return Result<void>::Success();
}

void UiPresentationBridge::UnregisterSource(uint64_t worldKey, uint64_t sourceInstanceId) noexcept {
    if (SourceEntry* entry = FindSourceMut(worldKey, sourceInstanceId); entry != nullptr) {
        entry->desc.alive = false;
        entry->occupied = false;
    }
}

bool UiPresentationBridge::IsSourceAlive(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
    const SourceEntry* entry = FindSourceConst(worldKey, sourceInstanceId);
    return entry != nullptr && entry->desc.alive;
}

uint32_t UiPresentationBridge::GetSourceAdvanceCount(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
    const SourceEntry* entry = FindSourceConst(worldKey, sourceInstanceId);
    return entry != nullptr ? entry->advanceCount : 0u;
}

double UiPresentationBridge::GetSourceElapsedTime(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept {
    const SourceEntry* entry = FindSourceConst(worldKey, sourceInstanceId);
    return entry != nullptr ? entry->elapsedTime : 0.0;
}

Result<void> UiPresentationBridge::RegisterTarget(const RegisteredTargetDesc& desc) noexcept {
    if (!desc.ref.IsValid() || desc.width == 0u || desc.height == 0u) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid render target desc", 1u));
    }
    if (TargetEntry* existing = FindTargetMut(desc.ref.slot); existing != nullptr) {
        existing->desc = desc;
        existing->desc.alive = true;
        return Result<void>::Success();
    }
    for (size_t i = 0u; i < kMaxRegisteredTargets; ++i) {
        if (!m_targets[i].occupied) {
            m_targets[i] = TargetEntry{};
            m_targets[i].desc = desc;
            m_targets[i].desc.alive = true;
            m_targets[i].occupied = true;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "target registry full", 2u));
}

Result<void> UiPresentationBridge::UpdateTargetContent(uint32_t targetSlot, uint64_t contentVersion,
                                                       uint64_t deviceEpoch, rhi::TextureHandle texture,
                                                       bool hasCameraInverse,
                                                       const CameraInverseToken& cameraToken) noexcept {
    TargetEntry* entry = FindTargetMut(targetSlot);
    if (entry == nullptr || !entry->desc.alive) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "target slot not found", 1u));
    }
    if (contentVersion == 0u || deviceEpoch == 0u) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid target content version", 2u));
    }
    entry->desc.ref.contentVersion = contentVersion;
    entry->desc.ref.deviceEpoch = deviceEpoch;
    entry->desc.texture = texture;
    entry->desc.writtenThisFrameOrValidHistory = true;
    entry->desc.hasCameraInverse = hasCameraInverse;
    entry->desc.cameraToken = cameraToken;
    return Result<void>::Success();
}

void UiPresentationBridge::MarkTargetUnwritten(uint32_t targetSlot) noexcept {
    if (TargetEntry* entry = FindTargetMut(targetSlot); entry != nullptr) {
        entry->desc.writtenThisFrameOrValidHistory = false;
    }
}

void UiPresentationBridge::DestroyTarget(uint32_t targetSlot) noexcept {
    if (TargetEntry* entry = FindTargetMut(targetSlot); entry != nullptr) {
        entry->desc.alive = false;
        entry->desc.writtenThisFrameOrValidHistory = false;
        entry->occupied = false;
    }
}

const RegisteredTargetDesc* UiPresentationBridge::FindTarget(uint32_t targetSlot) const noexcept {
    const TargetEntry* entry = FindTargetConst(targetSlot);
    return (entry != nullptr && entry->desc.alive) ? &entry->desc : nullptr;
}

UiPresentationBridge::MountedDocument* UiPresentationBridge::ResolveMountedDocument(
    const DocumentTableIdentity& identity) noexcept {
    if (!identity.IsValid() || identity.sessionId != m_sessionId || identity.documentSlot == 0u ||
        identity.documentSlot > kMaxDocuments) {
        return nullptr;
    }
    MountedDocument& doc = m_documents[identity.documentSlot - 1u];
    if (!doc.occupied || !doc.identity.MatchesBinding(identity)) {
        return nullptr;
    }
    return &doc;
}

const UiPresentationBridge::MountedDocument* UiPresentationBridge::ResolveMountedDocument(
    const DocumentTableIdentity& identity) const noexcept {
    if (!identity.IsValid() || identity.sessionId != m_sessionId || identity.documentSlot == 0u ||
        identity.documentSlot > kMaxDocuments) {
        return nullptr;
    }
    const MountedDocument& doc = m_documents[identity.documentSlot - 1u];
    if (!doc.occupied || !doc.identity.MatchesBinding(identity)) {
        return nullptr;
    }
    return &doc;
}

Result<void> UiPresentationBridge::ValidateSingleSlotDesc(uint64_t docWorldKey, const SlotBindingDesc& desc,
                                                          bool& outSourceAvailable,
                                                          ErrorCode& outUnavailableReason) const noexcept {
    outSourceAvailable = false;
    outUnavailableReason = ErrorCode::Ok;

    if (desc.viewKey.IsEmpty()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "empty view-key", 1u));
    }
    if (!IsValidFitMode(desc.fitMode) || !IsValidInputMode(desc.inputMode) || !IsValidOwnership(desc.ownership) ||
        !IsValidSourceKind(desc.sourceKind) || !IsValidRenderMode(desc.renderMode) ||
        !IsValidClockDomain(desc.clockDomain)) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "unknown slot enum value", 2u));
    }
    if (!IsFiniteFloat(desc.sourceExtent.x) || !IsFiniteFloat(desc.sourceExtent.y) || desc.sourceExtent.x <= 0.0f ||
        desc.sourceExtent.y <= 0.0f) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid source extent", 3u));
    }
    if (!IsFiniteFloat(desc.tweenOpacity) || !IsFiniteFloat(desc.outerMaskCoverage) ||
        !AreSoftEdgeWidthsValid(desc.softEdge)) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid opacity or soft edge", 4u));
    }
    // rmlui.md §2: input-mode=none requires pointer-events: none; box/shape requires pointer-events: auto.
    if (desc.inputMode == SlotInputMode::None && desc.elementPointerEventsAuto) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::IncompatibleContent, "input-mode=none conflicts with pointer-events:auto", 5u));
    }
    if (desc.inputMode != SlotInputMode::None && !desc.elementPointerEventsAuto) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::IncompatibleContent, "interactive input-mode requires pointer-events:auto", 6u));
    }
    if (desc.inputMode == SlotInputMode::Shape &&
        (desc.hitContour.vertexCount < 3u || desc.hitContour.vertexCount > kMaxShapeContourVertices)) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid shape hit contour", 7u));
    }
    if (desc.sourceWorldKey != 0u && desc.sourceWorldKey != docWorldKey) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::CrossContext, "slot source worldKey mismatch", 8u));
    }

    // Validate mode/source compatibility.
    if (desc.renderMode == SlotRenderMode::Sample) {
        if (desc.sourceKind != SlotSourceKind::RenderTexture) {
            return Result<void>::Failure(
                MakeBridgeError(ErrorCode::IncompatibleContent, "Sample mode requires RenderTexture sourceKind", 9u));
        }
        const TargetEntry* target = FindTargetConst(desc.sampleTargetSlot);
        if (target == nullptr || !target->desc.alive) {
            if (desc.required) {
                return Result<void>::Failure(
                    MakeBridgeError(ErrorCode::MissingDependency, "required RenderTexture target missing", 10u));
            }
            outSourceAvailable = false;
            outUnavailableReason = ErrorCode::MissingDependency;
            return Result<void>::Success();
        }
        if (target->desc.ref.worldKey != docWorldKey) {
            return Result<void>::Failure(MakeBridgeError(ErrorCode::CrossContext, "target worldKey mismatch", 11u));
        }
        outSourceAvailable = true;
        return Result<void>::Success();
    }

    if (desc.sourceKind == SlotSourceKind::RenderTexture) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::IncompatibleContent, "RenderTexture sourceKind requires Sample renderMode", 12u));
    }

    if (desc.sourceKind == SlotSourceKind::SpineActor) {
        if (m_spineAdapter == nullptr || !m_spineAdapter->HasActor(docWorldKey, desc.sourceInstanceId)) {
            if (desc.required) {
                return Result<void>::Failure(
                    MakeBridgeError(ErrorCode::MissingDependency, "required Spine actor/adapter unavailable", 13u));
            }
            outSourceAvailable = false;
            outUnavailableReason = ErrorCode::MissingDependency;
            return Result<void>::Success();
        }
        outSourceAvailable = true;
        return Result<void>::Success();
    }

    const SourceEntry* source = FindSourceConst(docWorldKey, desc.sourceInstanceId);
    if (source == nullptr || !source->desc.alive) {
        if (desc.required) {
            return Result<void>::Failure(
                MakeBridgeError(ErrorCode::MissingDependency, "required presentation source missing", 14u));
        }
        outSourceAvailable = false;
        outUnavailableReason = ErrorCode::NotFound;
        return Result<void>::Success();
    }
    if (source->desc.kind != desc.sourceKind && desc.sourceKind != SlotSourceKind::Composite) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::IncompatibleContent, "source kind mismatch", 15u));
    }

    outSourceAvailable = true;
    return Result<void>::Success();
}

void UiPresentationBridge::AcquireSlotLeases(MountedSlotState& slot) noexcept {
    if (!slot.active || !slot.sourceAvailable) {
        return;
    }
    if (slot.desc.renderMode == SlotRenderMode::Sample) {
        if (!slot.holdsTextureLease) {
            if (TargetEntry* t = FindTargetMut(slot.desc.sampleTargetSlot); t != nullptr) {
                ++t->readerLeaseCount;
            }
            slot.holdsTextureLease = true;
            ++m_leases.activeTextureLeases;
        }
    } else {
        if (!slot.holdsSourceLease) {
            if (SourceEntry* s = FindSourceMut(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId); s != nullptr) {
                ++s->borrowLeaseCount;
            }
            slot.holdsSourceLease = true;
            ++m_leases.activeSourceLeases;
        }
    }
}

void UiPresentationBridge::EnqueueRetiredLease(uint64_t retireFence, uint32_t count) noexcept {
    if (count == 0u || retireFence == 0u) {
        return;
    }
    // 1. Coalesce into an existing active slot with the exact same retireFence.
    size_t freeIdx = kMaxAsyncTickets;
    size_t maxFenceIdx = 0u;
    for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
        if (m_retiredLeases[i].active) {
            if (m_retiredLeases[i].retireFence == retireFence) {
                m_retiredLeases[i].count += count;
                m_leases.retiredPendingGpuLeases += count;
                return;
            }
            if (!m_retiredLeases[maxFenceIdx].active ||
                m_retiredLeases[i].retireFence > m_retiredLeases[maxFenceIdx].retireFence) {
                maxFenceIdx = i;
            }
        } else if (freeIdx == kMaxAsyncTickets) {
            freeIdx = i;
        }
    }
    // 2. Allocate a free slot if available.
    if (freeIdx < kMaxAsyncTickets) {
        m_retiredLeases[freeIdx].active = true;
        m_retiredLeases[freeIdx].retireFence = retireFence;
        m_retiredLeases[freeIdx].count = count;
        m_leases.retiredPendingGpuLeases += count;
        return;
    }
    // 3. Retirement ring full: conservatively coalesce with max(retireFence) so leases are NEVER permanently leaked.
    if (retireFence > m_retiredLeases[maxFenceIdx].retireFence) {
        m_retiredLeases[maxFenceIdx].retireFence = retireFence;
    }
    m_retiredLeases[maxFenceIdx].count += count;
    m_leases.retiredPendingGpuLeases += count;
}

void UiPresentationBridge::ReleaseSlotLeases(MountedSlotState& slot, uint64_t gpuRetireFence) noexcept {
    if (slot.holdsTextureLease) {
        if (TargetEntry* t = FindTargetMut(slot.desc.sampleTargetSlot); t != nullptr && t->readerLeaseCount > 0u) {
            --t->readerLeaseCount;
        }
        slot.holdsTextureLease = false;
        if (m_leases.activeTextureLeases > 0u) {
            --m_leases.activeTextureLeases;
        }
        EnqueueRetiredLease(gpuRetireFence, 1u);
    }
    if (slot.holdsSourceLease) {
        if (slot.desc.sourceKind == SlotSourceKind::SpineActor && m_spineAdapter != nullptr) {
            m_spineAdapter->ReleaseSubscription(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId,
                                                slot.desc.ownership);
        } else if (SourceEntry* s = FindSourceMut(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId); s != nullptr) {
            if (s->borrowLeaseCount > 0u) {
                --s->borrowLeaseCount;
            }
            // rmlui.md §3 & §7: Borrow only unsubscribes (world actor stays alive); Own stops & retires UI-private source.
            if (slot.desc.ownership == SlotOwnership::Own) {
                s->desc.alive = false;
                s->occupied = false;
            }
        }
        slot.holdsSourceLease = false;
        if (m_leases.activeSourceLeases > 0u) {
            --m_leases.activeSourceLeases;
        }
    }
}

Result<DocumentTableIdentity> UiPresentationBridge::MountDocumentBindingTable(
    uint64_t worldKey, uint32_t contextSlot, uint32_t contextGeneration, uint32_t documentSlot,
    uint64_t layoutRevision, Span<const SlotBindingDesc> slots) noexcept {
    if (worldKey == 0u || contextSlot == 0u || contextGeneration == 0u || documentSlot == 0u ||
        documentSlot > kMaxDocuments) {
        return Result<DocumentTableIdentity>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "invalid document identity arguments", 1u));
    }
    if (slots.Size() > kMaxSlotsPerDocument) {
        return Result<DocumentTableIdentity>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "slot count exceeds kMaxSlotsPerDocument", 2u));
    }

    // Atomic candidate validation BEFORE mutating any live document!
    FixedArray<bool, kMaxSlotsPerDocument> candidateAvailable{};
    FixedArray<ErrorCode, kMaxSlotsPerDocument> candidateReasons{};

    for (size_t i = 0u; i < slots.Size(); ++i) {
        const SlotBindingDesc& s = slots.Data()[i];
        // Case-sensitive duplicate view-key check within document.
        for (size_t j = 0u; j < i; ++j) {
            if (slots.Data()[j].viewKey.Equals(s.viewKey.View())) {
                return Result<DocumentTableIdentity>::Failure(
                    MakeBridgeError(ErrorCode::DuplicateKey, "duplicate view-key in document binding table",
                                    static_cast<uint32_t>(i)));
            }
        }
        bool avail = false;
        ErrorCode reason = ErrorCode::Ok;
        const Result<void> vres = ValidateSingleSlotDesc(worldKey, s, avail, reason);
        if (vres.IsErr()) {
            return Result<DocumentTableIdentity>::Failure(vres.GetError());
        }
        candidateAvailable[i] = avail;
        candidateReasons[i] = reason;
    }

    // Safe switchover: if an active document occupied this slot, release its leases and cancel its capture/tickets.
    MountedDocument& doc = m_documents[documentSlot - 1u];
    if (doc.occupied) {
        if (m_capture.active && m_capture.identity.MatchesDocument(doc.identity)) {
            CancelActiveCapture(CaptureCancelReason::BindingInvalidated);
        }
        for (uint32_t i = 0u; i < doc.slotCount; ++i) {
            ReleaseSlotLeases(doc.slots[i], 0u);
            doc.slots[i] = MountedSlotState{};
        }
    }

    const uint32_t docGen = doc.nextDocumentGeneration++;
    const uint32_t bindGen = doc.nextBindingGeneration++;

    doc.occupied = true;
    doc.inputEnabled = true;
    doc.identity.sessionId = m_sessionId;
    doc.identity.worldKey = worldKey;
    doc.identity.contextSlot = contextSlot;
    doc.identity.contextGeneration = contextGeneration;
    doc.identity.documentSlot = documentSlot;
    doc.identity.documentGeneration = docGen;
    doc.identity.bindingGeneration = bindGen;
    doc.identity.layoutRevision = layoutRevision;
    doc.slotCount = static_cast<uint32_t>(slots.Size());

    for (size_t i = 0u; i < slots.Size(); ++i) {
        MountedSlotState& st = doc.slots[i];
        st = MountedSlotState{};
        st.desc = slots.Data()[i];
        if (st.desc.sourceWorldKey == 0u) {
            st.desc.sourceWorldKey = worldKey;
        }
        st.active = true;
        st.sourceAvailable = candidateAvailable[i];
        st.unavailableReason = candidateReasons[i];
        AcquireSlotLeases(st);
    }

    return Result<DocumentTableIdentity>::Success(doc.identity);
}

Result<DocumentTableIdentity> UiPresentationBridge::RebindDocumentSlot(
    const DocumentTableIdentity& identity, uint32_t slotIndex, const SlotBindingDesc& newDesc) noexcept {
    MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<DocumentTableIdentity>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "stale or unknown document identity", 1u));
    }
    if (slotIndex >= doc->slotCount) {
        return Result<DocumentTableIdentity>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "slot index out of range", 2u));
    }
    for (uint32_t i = 0u; i < doc->slotCount; ++i) {
        if (i != slotIndex && doc->slots[i].desc.viewKey.Equals(newDesc.viewKey.View())) {
            return Result<DocumentTableIdentity>::Failure(
                MakeBridgeError(ErrorCode::DuplicateKey, "rebind view-key duplicates another slot", slotIndex));
        }
    }

    // Validate candidate BEFORE mutating existing live binding (rmlui.md §7.1).
    bool avail = false;
    ErrorCode reason = ErrorCode::Ok;
    const Result<void> vres = ValidateSingleSlotDesc(doc->identity.worldKey, newDesc, avail, reason);
    if (vres.IsErr()) {
        return Result<DocumentTableIdentity>::Failure(vres.GetError());
    }

    if (m_capture.active && m_capture.identity.MatchesDocument(doc->identity) && m_capture.slotIndex == slotIndex) {
        CancelActiveCapture(CaptureCancelReason::BindingInvalidated);
    }

    ReleaseSlotLeases(doc->slots[slotIndex], 0u);

    MountedSlotState& st = doc->slots[slotIndex];
    st = MountedSlotState{};
    st.desc = newDesc;
    if (st.desc.sourceWorldKey == 0u) {
        st.desc.sourceWorldKey = doc->identity.worldKey;
    }
    st.active = true;
    st.sourceAvailable = avail;
    st.unavailableReason = reason;
    AcquireSlotLeases(st);

    doc->identity.bindingGeneration = doc->nextBindingGeneration++;
    return Result<DocumentTableIdentity>::Success(doc->identity);
}

Result<void> UiPresentationBridge::SetSlotTweenOpacity(const DocumentTableIdentity& identity, uint32_t slotIndex,
                                                       float tweenOpacity) noexcept {
    MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid document identity", 1u));
    }
    if (slotIndex >= doc->slotCount || !IsFiniteFloat(tweenOpacity)) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid slot or opacity", 2u));
    }
    doc->slots[slotIndex].desc.tweenOpacity = Clamp01(tweenOpacity);
    return Result<void>::Success();
}

Result<void> UiPresentationBridge::SetSlotOuterMaskCoverage(const DocumentTableIdentity& identity, uint32_t slotIndex,
                                                            float coverage) noexcept {
    MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid document identity", 1u));
    }
    if (slotIndex >= doc->slotCount || !IsFiniteFloat(coverage)) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid slot or coverage", 2u));
    }
    doc->slots[slotIndex].desc.outerMaskCoverage = Clamp01(coverage);
    return Result<void>::Success();
}

Result<void> UiPresentationBridge::UpdateDocumentLayoutRevision(const DocumentTableIdentity& identity,
                                                                uint64_t newLayoutRevision) noexcept {
    MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid document identity", 1u));
    }
    doc->identity.layoutRevision = newLayoutRevision;
    return Result<void>::Success();
}

Result<void> UiPresentationBridge::CloseDocument(const DocumentTableIdentity& identity,
                                                 uint64_t gpuRetireFence) noexcept {
    MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "document already closed or stale", 1u));
    }
    // Step 1: disable input immediately.
    doc->inputEnabled = false;
    // Step 2: cancel active pointer capture (dispatches exactly ONE cancel event).
    if (m_capture.active && m_capture.identity.MatchesDocument(doc->identity)) {
        CancelActiveCapture(CaptureCancelReason::DocumentClosed);
    }
    // Step 3: unbind slots and release Borrow / stop Own leases.
    for (uint32_t i = 0u; i < doc->slotCount; ++i) {
        ReleaseSlotLeases(doc->slots[i], gpuRetireFence);
        doc->slots[i] = MountedSlotState{};
    }
    // Remove published hit records belonging to this document so late clicks cannot hit it.
    uint32_t writeIdx = 0u;
    for (uint32_t i = 0u; i < m_publishedHitCount; ++i) {
        if (!m_publishedHits[i].identity.MatchesDocument(doc->identity)) {
            if (writeIdx != i) {
                m_publishedHits[writeIdx] = m_publishedHits[i];
                m_publishedHitGuards[writeIdx] = m_publishedHitGuards[i];
            }
            ++writeIdx;
        }
    }
    m_publishedHitCount = writeIdx;

    doc->slotCount = 0u;
    doc->occupied = false;
    doc->identity = DocumentTableIdentity{};
    return Result<void>::Success();
}

bool UiPresentationBridge::IsDocumentMounted(const DocumentTableIdentity& identity) const noexcept {
    return ResolveMountedDocument(identity) != nullptr;
}

Result<uint32_t> UiPresentationBridge::LookupSlotIndexByKey(const DocumentTableIdentity& identity,
                                                            StringView viewKey) const noexcept {
    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<uint32_t>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "stale document identity", 1u));
    }
    for (uint32_t i = 0u; i < doc->slotCount; ++i) {
        if (doc->slots[i].active && doc->slots[i].desc.viewKey.Equals(viewKey)) {
            return Result<uint32_t>::Success(i);
        }
    }
    return Result<uint32_t>::Failure(MakeBridgeError(ErrorCode::NotFound, "view-key not found", 2u));
}

bool UiPresentationBridge::IsSlotSourceAvailable(const DocumentTableIdentity& identity,
                                                 uint32_t slotIndex) const noexcept {
    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr || slotIndex >= doc->slotCount) {
        return false;
    }
    return doc->slots[slotIndex].active && doc->slots[slotIndex].sourceAvailable;
}

ErrorCode UiPresentationBridge::GetSlotOptionalUnavailableReason(const DocumentTableIdentity& identity,
                                                                 uint32_t slotIndex) const noexcept {
    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr || slotIndex >= doc->slotCount) {
        return ErrorCode::InvalidHandle;
    }
    return doc->slots[slotIndex].unavailableReason;
}

bool UiPresentationBridge::HasLiveDocumentInSlot(uint32_t documentSlot) const noexcept {
    if (documentSlot == 0u || documentSlot > kMaxDocuments) {
        return false;
    }
    return m_documents[documentSlot - 1u].occupied;
}

DocumentTableIdentity UiPresentationBridge::ActiveDocumentIdentity(uint32_t documentSlot) const noexcept {
    if (documentSlot == 0u || documentSlot > kMaxDocuments || !m_documents[documentSlot - 1u].occupied) {
        return DocumentTableIdentity{};
    }
    return m_documents[documentSlot - 1u].identity;
}

void UiPresentationBridge::AdvanceClocks(double deltaSeconds, bool worldPaused) noexcept {
    if (!(deltaSeconds > 0.0) || !IsFiniteFloat(static_cast<float>(deltaSeconds))) {
        m_lastWorldScaledDt = 0.0;
        m_lastWorldUnscaledDt = 0.0;
        m_lastUiUnscaledDt = 0.0;
        return;
    }
    m_lastUiUnscaledDt = deltaSeconds;
    m_lastWorldUnscaledDt = deltaSeconds;
    m_lastWorldScaledDt = worldPaused ? 0.0 : deltaSeconds;

    m_uiUnscaledClock += m_lastUiUnscaledDt;
    m_worldUnscaledClock += m_lastWorldUnscaledDt;
    m_worldScaledClock += m_lastWorldScaledDt;
    ++m_sampleSeq;
}

void UiPresentationBridge::AdvanceSourceOnce(uint64_t worldKey, uint64_t sourceInstanceId,
                                             PresentationClockDomain domain, SlotSourceKind kind) noexcept {
    if (m_sampleSeq == 0u) {
        return;
    }
    double dt = 0.0;
    double clockNow = 0.0;
    switch (domain) {
        case PresentationClockDomain::WorldScaled:
            dt = m_lastWorldScaledDt;
            clockNow = m_worldScaledClock;
            break;
        case PresentationClockDomain::WorldUnscaled:
            dt = m_lastWorldUnscaledDt;
            clockNow = m_worldUnscaledClock;
            break;
        case PresentationClockDomain::UIUnscaled:
            dt = m_lastUiUnscaledDt;
            clockNow = m_uiUnscaledClock;
            break;
    }
    if (!(dt > 0.0)) {
        return;
    }

    if (kind == SlotSourceKind::SpineActor) {
        if (m_spineAdapter != nullptr && m_spineAdapter->AwaitingFirstPose(worldKey, sourceInstanceId)) {
            return;
        }
        SourceEntry* tracker = FindSourceMut(worldKey, sourceInstanceId);
        if (tracker == nullptr) {
            // Allocate lightweight tracking entry so Spine deduplication works across viewports.
            for (size_t i = 0u; i < kMaxRegisteredSources; ++i) {
                if (!m_sources[i].occupied) {
                    m_sources[i] = SourceEntry{};
                    m_sources[i].occupied = true;
                    m_sources[i].desc.worldKey = worldKey;
                    m_sources[i].desc.sourceInstanceId = sourceInstanceId;
                    m_sources[i].desc.kind = SlotSourceKind::SpineActor;
                    m_sources[i].desc.clockDomain = domain;
                    m_sources[i].desc.alive = true;
                    tracker = &m_sources[i];
                    break;
                }
            }
        }
        if (tracker != nullptr && tracker->lastAdvancedSampleSeq == m_sampleSeq) {
            return;
        }
        if (m_spineAdapter != nullptr) {
            SpinePoseRequest req{};
            req.worldKey = worldKey;
            req.sourceInstanceId = sourceInstanceId;
            req.sampleSeq = m_sampleSeq;
            req.clockTimeSeconds = clockNow;
            req.deltaTimeSeconds = dt;
            req.clockDomain = domain;
            const Result<uint32_t> poseRes = m_spineAdapter->EvaluatePoseOnce(req);
            if (poseRes.IsOk() && tracker != nullptr) {
                tracker->lastSpinePoseSeq = poseRes.Value();
            }
            ++m_diagnostics.spinePoseEvaluateCount;
        }
        if (tracker != nullptr) {
            tracker->lastAdvancedSampleSeq = m_sampleSeq;
            tracker->elapsedTime += dt;
            ++tracker->advanceCount;
        }
        if (domain == PresentationClockDomain::UIUnscaled) {
            ++m_diagnostics.uiSourceAdvanceCount;
        } else {
            ++m_diagnostics.worldSourceAdvanceCount;
        }
        return;
    }

    SourceEntry* entry = FindSourceMut(worldKey, sourceInstanceId);
    if (entry == nullptr || !entry->desc.alive) {
        return;
    }
    if (entry->lastAdvancedSampleSeq == m_sampleSeq) {
        return;
    }
    entry->lastAdvancedSampleSeq = m_sampleSeq;
    entry->elapsedTime += dt;
    ++entry->advanceCount;
    if (domain == PresentationClockDomain::UIUnscaled) {
        ++m_diagnostics.uiSourceAdvanceCount;
    } else {
        ++m_diagnostics.worldSourceAdvanceCount;
    }
}

void UiPresentationBridge::AdvanceWorldSourceForViewport(uint64_t worldKey, uint64_t sourceInstanceId) noexcept {
    const SourceEntry* entry = FindSourceConst(worldKey, sourceInstanceId);
    if (entry != nullptr) {
        AdvanceSourceOnce(worldKey, sourceInstanceId, entry->desc.clockDomain, entry->desc.kind);
    } else if (m_spineAdapter != nullptr && m_spineAdapter->HasActor(worldKey, sourceInstanceId)) {
        AdvanceSourceOnce(worldKey, sourceInstanceId, PresentationClockDomain::WorldScaled, SlotSourceKind::SpineActor);
    }
}

Result<void> UiPresentationBridge::PreflightTargetDependencies() noexcept {
    // 1. Validate all Sample targets (self-sampling, alive, written, deviceEpoch) and collect read->write edges.
    struct DepEdge {
        uint32_t fromTarget = 0u;
        uint32_t toTarget = 0u;
    };
    FixedArray<DepEdge, kMaxDocuments * kMaxSlotsPerDocument> edges{};
    uint32_t edgeCount = 0u;
    uint32_t neededIsolateTargets = 0u;

    for (uint32_t d = 0u; d < kMaxDocuments; ++d) {
        const MountedDocument& doc = m_documents[d];
        if (!doc.occupied) {
            continue;
        }
        for (uint32_t s = 0u; s < doc.slotCount; ++s) {
            const MountedSlotState& slot = doc.slots[s];
            if (!slot.active || !slot.sourceAvailable) {
                continue;
            }
            if (slot.desc.renderMode == SlotRenderMode::Isolate) {
                ++neededIsolateTargets;
            }
            if (slot.desc.renderMode == SlotRenderMode::Sample) {
                if (slot.desc.sampleTargetSlot != 0u && slot.desc.sampleTargetSlot == slot.desc.writeTargetSlot) {
                    LatchFirstError(ErrorCode::CyclicDependency, SlotStage::Preflight, doc.identity.documentSlot, s,
                                    "self-sampling RenderTexture cycle");
                    return Result<void>::Failure(
                        MakeBridgeError(ErrorCode::CyclicDependency, "self-sampling RenderTexture cycle", s));
                }
                const TargetEntry* t = FindTargetConst(slot.desc.sampleTargetSlot);
                if (t == nullptr || !t->desc.alive) {
                    LatchFirstError(ErrorCode::InvalidHandle, SlotStage::Preflight, doc.identity.documentSlot, s,
                                    "RenderTexture target destroyed or missing");
                    return Result<void>::Failure(
                        MakeBridgeError(ErrorCode::InvalidHandle, "RenderTexture target missing", s));
                }
                if (t->desc.ref.deviceEpoch != m_deviceEpoch) {
                    LatchFirstError(ErrorCode::StaleLease, SlotStage::Preflight, doc.identity.documentSlot, s,
                                    "RenderTexture device epoch mismatch");
                    return Result<void>::Failure(
                        MakeBridgeError(ErrorCode::StaleLease, "RenderTexture device epoch stale", s));
                }
                if (!t->desc.writtenThisFrameOrValidHistory) {
                    LatchFirstError(ErrorCode::InvalidState, SlotStage::Preflight, doc.identity.documentSlot, s,
                                    "sampling unwritten RenderTexture");
                    return Result<void>::Failure(
                        MakeBridgeError(ErrorCode::InvalidState, "sampling unwritten RenderTexture", s));
                }
                if (slot.desc.writeTargetSlot != 0u && edgeCount < edges.Size()) {
                    edges[edgeCount++] = DepEdge{slot.desc.writeTargetSlot, slot.desc.sampleTargetSlot};
                }
            }
        }
    }

    // 2. Check cross-slot feedback loops (directed cycle detection over target slots via iterative DFS).
    for (uint32_t startEdge = 0u; startEdge < edgeCount; ++startEdge) {
        const uint32_t startNode = edges[startEdge].fromTarget;
        FixedArray<uint32_t, kMaxRegisteredTargets> stack{};
        FixedArray<uint32_t, kMaxRegisteredTargets> visited{};
        uint32_t stackTop = 0u;
        uint32_t visitedCount = 0u;
        stack[stackTop++] = edges[startEdge].toTarget;
        while (stackTop > 0u) {
            const uint32_t cur = stack[--stackTop];
            if (cur == startNode) {
                LatchFirstError(ErrorCode::CyclicDependency, SlotStage::Preflight, 0u, 0u,
                                "cross-slot RenderTexture feedback loop");
                return Result<void>::Failure(
                    MakeBridgeError(ErrorCode::CyclicDependency, "cross-slot RenderTexture feedback loop", startNode));
            }
            bool alreadyVisited = false;
            for (uint32_t v = 0u; v < visitedCount; ++v) {
                if (visited[v] == cur) {
                    alreadyVisited = true;
                    break;
                }
            }
            if (alreadyVisited) {
                continue;
            }
            if (visitedCount < visited.Size()) {
                visited[visitedCount++] = cur;
            }
            for (uint32_t e = 0u; e < edgeCount; ++e) {
                if (edges[e].fromTarget == cur && stackTop < stack.Size()) {
                    stack[stackTop++] = edges[e].toTarget;
                }
            }
        }
    }

    // 3. Check isolate target pool capacity before issuing any GPU work.
    if (neededIsolateTargets > m_limits.maxIsolateTargets) {
        LatchFirstError(ErrorCode::OutOfCapacity, SlotStage::Preflight, 0u, 0u, "isolate target pool capacity exceeded");
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "isolate target pool capacity exceeded", neededIsolateTargets));
    }

    return Result<void>::Success();
}

void UiPresentationBridge::LatchFirstError(ErrorCode code, SlotStage stage, uint32_t docSlot, uint32_t slotIndex,
                                           const char* detail) noexcept {
    if (m_firstError.latched) {
        return;
    }
    m_firstError.latched = true;
    m_firstError.code = code;
    m_firstError.stage = stage;
    m_firstError.documentSlot = docSlot;
    m_firstError.slotIndex = slotIndex;
    m_firstError.detail.Assign(detail != nullptr ? StringView(detail) : StringView());
}

Result<void> UiPresentationBridge::PrepareFrame(uint64_t surfaceRevision) noexcept {
    ++m_diagnostics.frameAttempt;
    m_firstError.Clear();
    m_framePrepared = false;
    m_frameDrawCount = 0u;
    m_candidateHitCount = 0u;
    m_nextPaintOrder = 1u;

    // Release any isolate target leases left from previous uncommitted frame attempt.
    if (m_frameIsolateAllocCount > 0u) {
        if (m_leases.activeIsolateTargetLeases >= m_frameIsolateAllocCount) {
            m_leases.activeIsolateTargetLeases -= m_frameIsolateAllocCount;
        } else {
            m_leases.activeIsolateTargetLeases = 0u;
        }
        m_frameIsolateAllocCount = 0u;
    }

    m_isolateSurface.Reset(kIsolateSurfaceDim, kIsolateSurfaceDim);
    m_compositedSurface.Reset(kIsolateSurfaceDim, kIsolateSurfaceDim);

    if (!m_deviceReady) {
        LatchFirstError(ErrorCode::DeviceLost, SlotStage::Prepare, 0u, 0u, "device not ready");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::DeviceLost, "device not ready", 1u));
    }

    if (m_currentSurfaceRevision != 0u && surfaceRevision != m_currentSurfaceRevision && m_capture.active) {
        CancelActiveCapture(CaptureCancelReason::SurfaceRevisionChanged);
    }
    m_currentSurfaceRevision = surfaceRevision;

    // Deduplicated source advances across all mounted documents (each source advances at most once per sampleSeq).
    for (uint32_t d = 0u; d < kMaxDocuments; ++d) {
        const MountedDocument& doc = m_documents[d];
        if (!doc.occupied) {
            continue;
        }
        for (uint32_t s = 0u; s < doc.slotCount; ++s) {
            const MountedSlotState& slot = doc.slots[s];
            if (!slot.active || !slot.sourceAvailable) {
                continue;
            }
            if (slot.desc.renderMode != SlotRenderMode::Sample) {
                AdvanceSourceOnce(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId, slot.desc.clockDomain,
                                  slot.desc.sourceKind);
            }
        }
    }

    const Result<void> preflightRes = PreflightTargetDependencies();
    if (preflightRes.IsErr()) {
        return preflightRes;
    }

    m_framePrepared = true;
    return Result<void>::Success();
}

void UiPresentationBridge::DiscardPreparedFrame() noexcept {
    m_framePrepared = false;
    m_frameDrawCount = 0u;
    m_candidateHitCount = 0u;
    m_nextPaintOrder = 1u;
    if (m_frameIsolateAllocCount > 0u) {
        if (m_leases.activeIsolateTargetLeases >= m_frameIsolateAllocCount) {
            m_leases.activeIsolateTargetLeases -= m_frameIsolateAllocCount;
        } else {
            m_leases.activeIsolateTargetLeases = 0u;
        }
        m_frameIsolateAllocCount = 0u;
    }
    m_firstError.Clear();
}

Result<uint64_t> UiPresentationBridge::RecordRegularUiDraw(uint32_t documentSlot, const RectF& dstRectPhysical,
                                                           const PixelRectI& clipRectPhysical,
                                                           StringView label) noexcept {
    if (!m_framePrepared) {
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::InvalidState, "PrepareFrame not called", 1u));
    }
    if (m_firstError.latched) {
        return Result<uint64_t>::Failure(MakeBridgeError(m_firstError.code, "frame already has latched error", 2u));
    }
    if (m_frameDrawCount >= m_limits.maxDrawCommandsPerFrame) {
        LatchFirstError(ErrorCode::OutOfCapacity, SlotStage::Render, documentSlot, 0u,
                        "draw command capacity exceeded");
        m_frameDrawCount = 0u;
        m_candidateHitCount = 0u;
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "draw command capacity exceeded", 3u));
    }
    const uint64_t paintOrder = m_nextPaintOrder++;
    RecordedSlotDraw& rec = m_frameDraws[m_frameDrawCount++];
    rec = RecordedSlotDraw{};
    rec.stablePaintOrder = paintOrder;
    rec.documentSlot = documentSlot;
    rec.dstRectPhysical = dstRectPhysical;
    rec.clipRectPhysical = clipRectPhysical;
    rec.deviceEpoch = m_deviceEpoch;
    rec.isTextOrRegularUi = true;
    rec.label.Assign(label);
    return Result<uint64_t>::Success(paintOrder);
}

Result<void> UiPresentationBridge::RenderSlotInPlace(const DocumentTableIdentity& identity,
                                                     const SlotRenderGeometryInput& geomInput,
                                                     render::Graphics2D* optionalGraphics2D) noexcept {
    if (m_firstError.latched) {
        return Result<void>::Failure(MakeBridgeError(m_firstError.code, "frame error already latched", 1u));
    }
    if (!m_framePrepared) {
        LatchFirstError(ErrorCode::InvalidState, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "PrepareFrame not called");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "PrepareFrame not called", 2u));
    }
    if (!m_deviceReady) {
        LatchFirstError(ErrorCode::DeviceLost, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "device lost during render");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::DeviceLost, "device lost during render", 3u));
    }

    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        LatchFirstError(ErrorCode::InvalidHandle, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "stale document identity during slot render");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "stale document identity", 4u));
    }
    if (doc->identity.layoutRevision != identity.layoutRevision) {
        LatchFirstError(ErrorCode::StaleLease, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "layout revision mismatch during slot render");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::StaleLease, "layout revision mismatch", 5u));
    }
    if (geomInput.slotIndex >= doc->slotCount) {
        LatchFirstError(ErrorCode::InvalidArgument, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "slot index out of range");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "slot index out of range", 6u));
    }
    if (geomInput.ancestorClipCount > m_limits.maxClipDepth) {
        LatchFirstError(ErrorCode::OutOfCapacity, SlotStage::Render, identity.documentSlot, geomInput.slotIndex,
                        "clip ancestor stack overflow");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "clip ancestor stack overflow", 7u));
    }

    const MountedSlotState& slot = doc->slots[geomInput.slotIndex];
    if (!slot.active || !slot.sourceAvailable || !geomInput.visible) {
        return Result<void>::Success();
    }
    if (slot.desc.sourceKind == SlotSourceKind::SpineActor && m_spineAdapter != nullptr &&
        m_spineAdapter->AwaitingFirstPose(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId)) {
        // A pending preview has no drawable geometry, isolation surface or hit region yet.
        return Result<void>::Success();
    }

    // Compute content rect (pre-ancestorTransform) and transform into post-ancestorTransform physical space (rmlui.md §6).
    Transform2D invAncestor = Transform2D::Identity();
    if (!geomInput.ancestorTransform.TryInverse(invAncestor)) {
        // Singular ancestor matrix: skip draw and emit NO hit record.
        return Result<void>::Success();
    }
    const RectF contentRect{
        geomInput.contentOriginPhysical.x,
        geomInput.contentOriginPhysical.y,
        geomInput.contentOriginPhysical.x + geomInput.contentSizePhysical.x,
        geomInput.contentOriginPhysical.y + geomInput.contentSizePhysical.y,
    };
    const RectF contentRectPhysicalAabb = TransformRectAabb(geomInput.ancestorTransform, contentRect);
    PixelRectI effectiveClip = ToConservativePixelRect(contentRectPhysicalAabb);
    for (uint32_t c = 0u; c < geomInput.ancestorClipCount; ++c) {
        effectiveClip = IntersectPixelRects(effectiveClip, geomInput.ancestorClips[c]);
    }
    if (effectiveClip.IsEmpty()) {
        ++m_diagnostics.skippedEmptyClipSlots;
        return Result<void>::Success();
    }

    const FitTransformResult fit =
        ComputeFitTransform(geomInput.contentOriginPhysical, geomInput.contentSizePhysical, slot.desc.sourceExtent,
                            slot.desc.fitMode, geomInput.ancestorTransform);
    if (!fit.valid) {
        // Singular matrix or invalid extent: skip draw and emit NO hit record (rmlui.md §6).
        return Result<void>::Success();
    }

    const RectF imageRectPhysicalAabb = TransformRectAabb(geomInput.ancestorTransform, fit.imageRectInContentSpace);

    // Effective visible clip for Contain intersects post-transform image rect AABB (excluding letterbox margins).
    PixelRectI visibleHitClip = effectiveClip;
    if (slot.desc.fitMode == SlotFitMode::Contain) {
        const PixelRectI imgPx = ToConservativePixelRect(imageRectPhysicalAabb);
        visibleHitClip = IntersectPixelRects(effectiveClip, imgPx);
        if (visibleHitClip.IsEmpty()) {
            ++m_diagnostics.skippedEmptyClipSlots;
            return Result<void>::Success();
        }
    }

    // Compute effective opacity ONCE: RmlUi computed effective opacity * tweenOpacity * outerMaskCoverage.
    const float effectiveOpacity =
        ComputeEffectiveOpacity(geomInput.rmlEffectiveOpacity, slot.desc.tweenOpacity, slot.desc.outerMaskCoverage);

    // Save command cursor, Graphics2D watermark & stack depths for unconditional restore & atomic rollback on error.
    const uint32_t savedDrawCursor = m_frameDrawCount;
    const uint32_t savedHitCursor = m_candidateHitCount;
    const uint32_t savedIsolateAllocCount = m_frameIsolateAllocCount;
    const bool hasG2D = (optionalGraphics2D != nullptr && optionalGraphics2D->IsInitialized());
    const render::Graphics2DWatermark g2dWatermark = hasG2D ? optionalGraphics2D->CaptureWatermark()
                                                            : render::Graphics2DWatermark{};
    const uint32_t g2dTransformBefore = hasG2D ? optionalGraphics2D->TransformStackDepth() : 0u;
    const uint32_t g2dOpacityBefore = hasG2D ? optionalGraphics2D->OpacityStackDepth() : 0u;
    const uint32_t g2dClipBefore = hasG2D ? optionalGraphics2D->ClipStackDepth() : 0u;

    auto restoreG2D = [&]() noexcept {
        if (!hasG2D) {
            return;
        }
        while (optionalGraphics2D->ClipStackDepth() > g2dClipBefore) {
            (void)optionalGraphics2D->PopClipRect();
        }
        while (optionalGraphics2D->OpacityStackDepth() > g2dOpacityBefore) {
            (void)optionalGraphics2D->PopOpacity();
        }
        while (optionalGraphics2D->TransformStackDepth() > g2dTransformBefore) {
            (void)optionalGraphics2D->PopTransform();
        }
    };

    auto rollbackAndFail = [&](ErrorCode code, const char* msg) noexcept -> Result<void> {
        if (hasG2D) {
            optionalGraphics2D->RollbackToWatermark(g2dWatermark);
        }
        restoreG2D();
        m_frameDrawCount = savedDrawCursor;
        m_candidateHitCount = savedHitCursor;
        if (m_frameIsolateAllocCount > savedIsolateAllocCount) {
            const uint32_t delta = m_frameIsolateAllocCount - savedIsolateAllocCount;
            m_frameIsolateAllocCount = savedIsolateAllocCount;
            if (m_leases.activeIsolateTargetLeases >= delta) {
                m_leases.activeIsolateTargetLeases -= delta;
            } else {
                m_leases.activeIsolateTargetLeases = 0u;
            }
        }
        LatchFirstError(code, SlotStage::Render, identity.documentSlot, geomInput.slotIndex, msg);
        return Result<void>::Failure(MakeBridgeError(code, msg, geomInput.slotIndex));
    };

    // Zero-alpha zero-glow suppression (rmlui.md §5, frame-walkthrough.md §4, V16):
    // When effectiveOpacity == 0, suppress ALL draws including additive sparks so RGB is strictly (0,0,0)!
    if (effectiveOpacity <= 0.0f) {
        ++m_diagnostics.suppressedZeroAlphaDraws;
        restoreG2D();
        return Result<void>::Success();
    }

    const uint64_t slotBasePaintOrder = m_nextPaintOrder;

    // Push Graphics2D clip if Graphics2D is attached.
    if (optionalGraphics2D != nullptr && optionalGraphics2D->IsInitialized()) {
        rhi::Rect2D scissor{};
        scissor.x = effectiveClip.left;
        scissor.y = effectiveClip.top;
        scissor.width = static_cast<uint32_t>(effectiveClip.Width());
        scissor.height = static_cast<uint32_t>(effectiveClip.Height());
        if (optionalGraphics2D->PushClipRect(scissor).IsErr()) {
            return rollbackAndFail(ErrorCode::OutOfCapacity, "Graphics2D PushClipRect failed");
        }
    }

    if (slot.desc.renderMode == SlotRenderMode::Sample) {
        const TargetEntry* target = FindTargetConst(slot.desc.sampleTargetSlot);
        if (target == nullptr || !target->desc.alive || target->desc.ref.deviceEpoch != m_deviceEpoch ||
            !target->desc.writtenThisFrameOrValidHistory) {
            return rollbackAndFail(ErrorCode::StaleLease, "RenderTexture target became invalid");
        }
        if (m_frameDrawCount >= m_limits.maxDrawCommandsPerFrame) {
            return rollbackAndFail(ErrorCode::OutOfCapacity, "draw command capacity exceeded on Sample slot");
        }
        RecordedSlotDraw& rec = m_frameDraws[m_frameDrawCount++];
        rec = RecordedSlotDraw{};
        rec.stablePaintOrder = m_nextPaintOrder++;
        rec.documentSlot = identity.documentSlot;
        rec.slotIndex = geomInput.slotIndex;
        rec.renderMode = SlotRenderMode::Sample;
        rec.blendMode = render::BlendMode2D::PremultipliedAlpha;
        rec.dstRectPhysical = imageRectPhysicalAabb;
        rec.clipRectPhysical = effectiveClip;
        rec.effectiveColor = ScalePremulByOpacity(ColorPremulF{1.0f, 1.0f, 1.0f, 1.0f}, effectiveOpacity);
        rec.sampledTexture = target->desc.texture;
        rec.sampledContentVersion = target->desc.ref.contentVersion;
        rec.deviceEpoch = target->desc.ref.deviceEpoch;
        rec.label = slot.desc.viewKey;
        ++m_diagnostics.emittedSlotDraws;

        if (hasG2D && target->desc.texture.IsValid()) {
            render::DrawSubmitOptions opts{};
            opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
            opts.explicitStableOrder = rec.stablePaintOrder;
            const Rect2 dst{
                Vec2(imageRectPhysicalAabb.left, imageRectPhysicalAabb.top),
                Vec2(imageRectPhysicalAabb.Width(), imageRectPhysicalAabb.Height()),
            };
            if (optionalGraphics2D
                    ->DrawImage(target->desc.texture, slot.desc.sourceUvRect, dst, 0.0f, 0.0f,
                                PackPremulRgba8(rec.effectiveColor), opts)
                    .IsErr()) {
                return rollbackAndFail(ErrorCode::OutOfCapacity, "Graphics2D DrawImage failed");
            }
        }
    } else if (slot.desc.renderMode == SlotRenderMode::Isolate) {
        if (m_frameIsolateAllocCount >= m_limits.maxIsolateTargets) {
            return rollbackAndFail(ErrorCode::OutOfCapacity, "isolate target pool exhausted");
        }
        if (m_frameDrawCount >= m_limits.maxDrawCommandsPerFrame) {
            return rollbackAndFail(ErrorCode::OutOfCapacity, "draw command capacity exceeded on Isolate slot");
        }
        ++m_frameIsolateAllocCount;
        ++m_leases.activeIsolateTargetLeases;
        const uint32_t isolateId = m_frameIsolateAllocCount;

        // Render internal primitives into isolated premultiplied surface cleared to transparent black (0,0,0,0)
        // at FULL internal alpha (outer group opacity is NOT applied per primitive!).
        m_isolateSurface.Reset(kIsolateSurfaceDim, kIsolateSurfaceDim, ColorPremulF{0.0f, 0.0f, 0.0f, 0.0f});

        ColorPremulF representativeInner{0.0f, 0.0f, 0.0f, 0.0f};
        bool hasAnyInner = false;

        if (slot.desc.sourceKind == SlotSourceKind::SpineActor && m_spineAdapter != nullptr) {
            FixedArray<SpineSlotDrawSpan, kMaxDirectPrimitivesPerSlot> spans{};
            const SourceEntry* tracker = FindSourceConst(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId);
            const uint32_t poseSeq = tracker != nullptr ? tracker->lastSpinePoseSeq : 0u;
            const Result<uint32_t> spanCountRes = m_spineAdapter->ExtractDrawSpans(
                slot.desc.sourceWorldKey, slot.desc.sourceInstanceId, poseSeq, spans.AsSpan());
            if (spanCountRes.IsErr()) {
                return rollbackAndFail(spanCountRes.Code(), "Spine ExtractDrawSpans failed");
            }
            const uint32_t spanCount = spanCountRes.Value();
            for (uint32_t i = 0u; i < spanCount; ++i) {
                const SpineSlotDrawSpan& sp = spans[i];
                const PixelRectI dstPx{0, 0, static_cast<int32_t>(kIsolateSurfaceDim),
                                       static_cast<int32_t>(kIsolateSurfaceDim)};
                m_isolateSurface.FillRect(dstPx, sp.tintColor, sp.blendMode);
                representativeInner = (sp.blendMode == render::BlendMode2D::Additive)
                                          ? CompositeAdditive(representativeInner, sp.tintColor)
                                          : CompositePremulOver(representativeInner, sp.tintColor);
                hasAnyInner = true;
            }
        } else {
            const SourceEntry* src = FindSourceConst(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId);
            if (src == nullptr || !src->desc.alive) {
                return rollbackAndFail(ErrorCode::InvalidHandle, "source unavailable during Isolate render");
            }
            for (uint32_t p = 0u; p < src->desc.primitiveCount; ++p) {
                const ColorPatchPrimitive& prim = src->desc.primitives[p];
                const float scaleX = static_cast<float>(kIsolateSurfaceDim) / slot.desc.sourceExtent.x;
                const float scaleY = static_cast<float>(kIsolateSurfaceDim) / slot.desc.sourceExtent.y;
                const PixelRectI pxRect{
                    FloorToInt32(prim.localRect.left * scaleX),
                    FloorToInt32(prim.localRect.top * scaleY),
                    CeilToInt32(prim.localRect.right * scaleX),
                    CeilToInt32(prim.localRect.bottom * scaleY),
                };
                m_isolateSurface.FillRect(pxRect, prim.color, prim.blendMode);
                representativeInner = (prim.blendMode == render::BlendMode2D::Additive)
                                          ? CompositeAdditive(representativeInner, prim.color)
                                          : CompositePremulOver(representativeInner, prim.color);
                hasAnyInner = true;
            }
        }

        // Composite the isolated target ONCE with outer effectiveOpacity!
        const PixelRectI compRect{0, 0, static_cast<int32_t>(kIsolateSurfaceDim),
                                  static_cast<int32_t>(kIsolateSurfaceDim)};
        m_compositedSurface.CompositeIsolatedSurface(m_isolateSurface, compRect, effectiveOpacity);

        const ColorPremulF finalColor =
            hasAnyInner ? ScalePremulByOpacity(representativeInner, effectiveOpacity) : ColorPremulF{};

        RecordedSlotDraw& rec = m_frameDraws[m_frameDrawCount++];
        rec = RecordedSlotDraw{};
        rec.stablePaintOrder = m_nextPaintOrder++;
        rec.documentSlot = identity.documentSlot;
        rec.slotIndex = geomInput.slotIndex;
        rec.renderMode = SlotRenderMode::Isolate;
        rec.blendMode = render::BlendMode2D::PremultipliedAlpha;
        rec.dstRectPhysical = imageRectPhysicalAabb;
        rec.clipRectPhysical = effectiveClip;
        rec.effectiveColor = finalColor;
        rec.deviceEpoch = m_deviceEpoch;
        rec.isolateTargetId = isolateId;
        rec.label = slot.desc.viewKey;
        ++m_diagnostics.emittedSlotDraws;

        if (hasG2D) {
            render::DrawSubmitOptions opts{};
            opts.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
            opts.explicitStableOrder = rec.stablePaintOrder;
            const Rect2 dst{
                Vec2(imageRectPhysicalAabb.left, imageRectPhysicalAabb.top),
                Vec2(imageRectPhysicalAabb.Width(), imageRectPhysicalAabb.Height()),
            };
            if (optionalGraphics2D->DrawRect(dst, PackPremulRgba8(finalColor), 0.0f, 0.0f, opts).IsErr()) {
                return rollbackAndFail(ErrorCode::OutOfCapacity, "Graphics2D DrawRect failed on Isolate");
            }
        }
    } else {
        // Direct mode: emit primitives / Spine spans directly in local order with effectiveOpacity applied.
        if (slot.desc.sourceKind == SlotSourceKind::SpineActor && m_spineAdapter != nullptr) {
            FixedArray<SpineSlotDrawSpan, kMaxDirectPrimitivesPerSlot> spans{};
            const SourceEntry* tracker = FindSourceConst(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId);
            const uint32_t poseSeq = tracker != nullptr ? tracker->lastSpinePoseSeq : 0u;
            const Result<uint32_t> spanCountRes = m_spineAdapter->ExtractDrawSpans(
                slot.desc.sourceWorldKey, slot.desc.sourceInstanceId, poseSeq, spans.AsSpan());
            if (spanCountRes.IsErr()) {
                return rollbackAndFail(spanCountRes.Code(), "Spine ExtractDrawSpans failed");
            }
            const uint32_t spanCount = spanCountRes.Value();
            if (spanCount > m_limits.maxDrawCommandsPerFrame - m_frameDrawCount) {
                return rollbackAndFail(ErrorCode::OutOfCapacity, "draw command capacity exceeded on Spine Direct slot");
            }
            if (optionalGraphics2D && optionalGraphics2D->IsInitialized()) {
                const auto drawn = m_spineAdapter->SubmitDirect(
                    slot.desc.sourceWorldKey, slot.desc.sourceInstanceId, poseSeq,
                    fit.sourceToPhysical, effectiveOpacity, *optionalGraphics2D);
                if (drawn.IsErr()) return rollbackAndFail(drawn.Code(), "Spine Direct submission failed");
            }
            for (uint32_t i = 0u; i < spanCount; ++i) {
                const SpineSlotDrawSpan& sp = spans[i];
                const ColorPremulF eff = (sp.blendMode == render::BlendMode2D::Additive)
                                             ? ScaleAdditiveByOpacity(sp.tintColor, effectiveOpacity)
                                             : ScalePremulByOpacity(sp.tintColor, effectiveOpacity);
                RecordedSlotDraw& rec = m_frameDraws[m_frameDrawCount++];
                rec = RecordedSlotDraw{};
                rec.stablePaintOrder = m_nextPaintOrder++;
                rec.documentSlot = identity.documentSlot;
                rec.slotIndex = geomInput.slotIndex;
                rec.renderMode = SlotRenderMode::Direct;
                rec.blendMode = sp.blendMode;
                rec.dstRectPhysical = fit.imageRectInContentSpace;
                rec.clipRectPhysical = effectiveClip;
                rec.effectiveColor = eff;
                rec.sampledTexture = sp.atlasPageTexture;
                rec.deviceEpoch = m_deviceEpoch;
                rec.label = slot.desc.viewKey;
                ++m_diagnostics.emittedSlotDraws;
            }
        } else {
            const SourceEntry* src = FindSourceConst(slot.desc.sourceWorldKey, slot.desc.sourceInstanceId);
            if (src == nullptr || !src->desc.alive) {
                return rollbackAndFail(ErrorCode::InvalidHandle, "source unavailable during Direct render");
            }
            if (src->desc.primitiveCount > m_limits.maxDrawCommandsPerFrame - m_frameDrawCount) {
                return rollbackAndFail(ErrorCode::OutOfCapacity, "draw command capacity exceeded on Direct slot");
            }
            for (uint32_t p = 0u; p < src->desc.primitiveCount; ++p) {
                const ColorPatchPrimitive& prim = src->desc.primitives[p];
                const ColorPremulF eff = (prim.blendMode == render::BlendMode2D::Additive)
                                             ? ScaleAdditiveByOpacity(prim.color, effectiveOpacity)
                                             : ScalePremulByOpacity(prim.color, effectiveOpacity);
                // Render into reference composited surface for exact pixel verification.
                const float scaleX = static_cast<float>(kIsolateSurfaceDim) / slot.desc.sourceExtent.x;
                const float scaleY = static_cast<float>(kIsolateSurfaceDim) / slot.desc.sourceExtent.y;
                const PixelRectI pxRect{
                    FloorToInt32(prim.localRect.left * scaleX),
                    FloorToInt32(prim.localRect.top * scaleY),
                    CeilToInt32(prim.localRect.right * scaleX),
                    CeilToInt32(prim.localRect.bottom * scaleY),
                };
                m_compositedSurface.FillRect(pxRect, eff, prim.blendMode);

                // Transform primitive bounds to physical UI coordinates.
                const Transform2D primToPhys = fit.sourceToPhysical.Compose(prim.localTransform);
                const Vec2 p0 = primToPhys.Apply(Vec2(prim.localRect.left, prim.localRect.top));
                const Vec2 p1 = primToPhys.Apply(Vec2(prim.localRect.right, prim.localRect.bottom));
                RectF dstPhys{};
                dstPhys.left = p0.x < p1.x ? p0.x : p1.x;
                dstPhys.right = p0.x > p1.x ? p0.x : p1.x;
                dstPhys.top = p0.y < p1.y ? p0.y : p1.y;
                dstPhys.bottom = p0.y > p1.y ? p0.y : p1.y;

                RecordedSlotDraw& rec = m_frameDraws[m_frameDrawCount++];
                rec = RecordedSlotDraw{};
                rec.stablePaintOrder = m_nextPaintOrder++;
                rec.documentSlot = identity.documentSlot;
                rec.slotIndex = geomInput.slotIndex;
                rec.renderMode = SlotRenderMode::Direct;
                rec.blendMode = prim.blendMode;
                rec.dstRectPhysical = dstPhys;
                rec.clipRectPhysical = effectiveClip;
                rec.effectiveColor = eff;
                rec.sampledTexture = prim.texture;
                rec.deviceEpoch = m_deviceEpoch;
                rec.label = slot.desc.viewKey;
                ++m_diagnostics.emittedSlotDraws;

                if (optionalGraphics2D != nullptr && optionalGraphics2D->IsInitialized()) {
                    render::DrawSubmitOptions opts{};
                    opts.blendMode = static_cast<uint8_t>(prim.blendMode);
                    opts.explicitStableOrder = rec.stablePaintOrder;
                    const Rect2 dst{Vec2(dstPhys.left, dstPhys.top), Vec2(dstPhys.Width(), dstPhys.Height())};
                    Result<void> gRes = Result<void>::Success();
                    if (prim.texture.IsValid()) {
                        gRes = optionalGraphics2D->DrawImage(prim.texture, prim.uvRect, dst, 0.0f, 0.0f,
                                                             PackPremulRgba8(eff), opts);
                    } else {
                        gRes = optionalGraphics2D->DrawRect(dst, PackPremulRgba8(eff), 0.0f, 0.0f, opts);
                    }
                    if (gRes.IsErr()) {
                        return rollbackAndFail(ErrorCode::OutOfCapacity, "Graphics2D submit failed on Direct slot");
                    }
                }
            }
        }
    }

    // Emit candidate hit record if interactive (rmlui.md §4, §6).
    if (slot.desc.inputMode != SlotInputMode::None && m_candidateHitCount < m_candidateHits.Size()) {
        const uint32_t hitIdx = m_candidateHitCount++;
        HitWindowGuard guard{};
        if (ui::UiWindowStack* renderingStack = ui::UiWindowStack::GetCurrentlyRenderingStack();
            renderingStack != nullptr) {
            BindWindowStackObserver(renderingStack);
            const ui::UiWindowHandle winHandle = renderingStack->ResolveRenderingNovaViewWindow(
                slot.desc.viewKey.View(), geomInput.contentOriginPhysical.x, geomInput.contentOriginPhysical.y,
                geomInput.contentSizePhysical.x, geomInput.contentSizePhysical.y, true);
            if (winHandle.IsValid()) {
                guard.stack = renderingStack;
                guard.slot = winHandle.slot;
                guard.generation = winHandle.generation;
                guard.stackGeneration = winHandle.stackGeneration;
            }
        }
        m_candidateHitGuards[hitIdx] = guard;

        PublishedSlotHitRecord& hit = m_candidateHits[hitIdx];
        hit = PublishedSlotHitRecord{};
        hit.presentationToken = m_nextPresentationToken;
        hit.surfaceRevision = m_currentSurfaceRevision;
        hit.identity = doc->identity;
        hit.slotIndex = geomInput.slotIndex;
        hit.stablePaintOrder = slotBasePaintOrder;
        hit.inputMode = slot.desc.inputMode;
        hit.renderMode = slot.desc.renderMode;
        hit.sourceExtent = slot.desc.sourceExtent;
        hit.sourceUvRect = slot.desc.sourceUvRect;
        hit.contentRectInContentSpace = contentRect;
        hit.imageRectInContentSpace = fit.imageRectInContentSpace;
        hit.imageRectPhysical = imageRectPhysicalAabb;
        hit.visibleClipPhysical = visibleHitClip;
        hit.dpr = geomInput.dpr > 0.0f ? geomInput.dpr : 1.0f;
        hit.ancestorTransform = geomInput.ancestorTransform;
        hit.invAncestorTransform = invAncestor;
        hit.sourceToPhysical = fit.sourceToPhysical;
        hit.physicalToSource = fit.physicalToSource;
        hit.hasValidInverse = fit.valid;
        hit.shapeContour = slot.desc.hitContour;
        hit.sampleTargetSlot = slot.desc.sampleTargetSlot;
        if (slot.desc.renderMode == SlotRenderMode::Sample) {
            if (const TargetEntry* target = FindTargetConst(slot.desc.sampleTargetSlot);
                target != nullptr && target->desc.alive) {
                hit.targetWidth = target->desc.width;
                hit.targetHeight = target->desc.height;
                hit.hasTargetCamera = target->desc.hasCameraInverse;
                hit.cameraToken = target->desc.cameraToken;
            }
        }
    }

    restoreG2D();
    return Result<void>::Success();
}

Result<uint64_t> UiPresentationBridge::FinalizeAndPublishFrame(uint64_t gpuSubmitFence) noexcept {
    if (!m_framePrepared) {
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::InvalidState, "frame not prepared", 1u));
    }
    m_framePrepared = false;

    const uint32_t frameIsolates = m_frameIsolateAllocCount;
    m_frameIsolateAllocCount = 0u;
    if (frameIsolates > 0u) {
        if (m_leases.activeIsolateTargetLeases >= frameIsolates) {
            m_leases.activeIsolateTargetLeases -= frameIsolates;
        } else {
            m_leases.activeIsolateTargetLeases = 0u;
        }
        if (gpuSubmitFence != 0u && !m_firstError.latched) {
            EnqueueRetiredLease(gpuSubmitFence, frameIsolates);
        }
    }

    if (m_firstError.latched) {
        // Atomic rejection: do NOT publish hit snapshot or advance presentation token!
        m_frameDrawCount = 0u;
        m_candidateHitCount = 0u;
        return Result<uint64_t>::Failure(
            MakeBridgeError(m_firstError.code, "frame aborted due to latched slot error", m_firstError.slotIndex));
    }

    const uint64_t token = m_nextPresentationToken++;
    m_publishedPresentationToken = token;
    m_publishedSurfaceRevision = m_currentSurfaceRevision;
    m_diagnostics.publishedPresentationToken = token;

    m_publishedHitCount = m_candidateHitCount;
    for (uint32_t i = 0u; i < m_candidateHitCount; ++i) {
        m_publishedHits[i] = m_candidateHits[i];
        m_publishedHits[i].presentationToken = token;
        m_publishedHitGuards[i] = m_candidateHitGuards[i];
    }

    return Result<uint64_t>::Success(token);
}

SlotHitResult UiPresentationBridge::HitTestHostPhysical(Vec2 hostPhysicalPoint, float dpr,
                                                        uint64_t expectedSurfaceRevision) const noexcept {
    if (!IsFiniteFloat(dpr) || dpr <= 0.0f) {
        SlotHitResult fail{};
        fail.rejectReason = ErrorCode::InvalidArgument;
        return fail;
    }
    return HitTestLogical(Vec2(hostPhysicalPoint.x / dpr, hostPhysicalPoint.y / dpr), dpr, expectedSurfaceRevision);
}

SlotHitResult UiPresentationBridge::HitTestLogical(Vec2 logicalPoint, float dpr,
                                                   uint64_t expectedSurfaceRevision) const noexcept {
    SlotHitResult out{};
    if (!m_deviceReady) {
        out.rejectReason = ErrorCode::DeviceLost;
        return out;
    }
    if (!IsFiniteFloat(logicalPoint.x) || !IsFiniteFloat(logicalPoint.y) || !IsFiniteFloat(dpr) || dpr <= 0.0f) {
        out.rejectReason = ErrorCode::InvalidArgument;
        return out;
    }
    if (m_publishedPresentationToken == 0u || expectedSurfaceRevision != m_publishedSurfaceRevision) {
        out.rejectReason = ErrorCode::StaleLease;
        return out;
    }

    // Apply DPR ONCE to obtain physical pixel coordinates (rmlui.md §6, frame-walkthrough.md §4).
    const Vec2 physPt(logicalPoint.x * dpr, logicalPoint.y * dpr);

    // Evaluate front-to-back by highest stablePaintOrder.
    int32_t bestIdx = -1;
    uint64_t bestOrder = 0u;
    Vec2 bestSourcePt{};
    ErrorCode firstSpecificReject = ErrorCode::NotFound;

    for (uint32_t i = 0u; i < m_publishedHitCount; ++i) {
        const PublishedSlotHitRecord& rec = m_publishedHits[i];
        if (rec.inputMode == SlotInputMode::None) {
            continue;
        }
        ErrorCode guardReject = ErrorCode::Ok;
        if (!IsHitGuardInputAllowed(m_publishedHitGuards[i], guardReject)) {
            firstSpecificReject = guardReject;
            continue;
        }
        const MountedDocument* doc = ResolveMountedDocument(rec.identity);
        if (doc == nullptr || !doc->inputEnabled || doc->identity.layoutRevision != rec.identity.layoutRevision) {
            firstSpecificReject = ErrorCode::StaleLease;
            continue;
        }
        if (!rec.hasValidInverse) {
            firstSpecificReject = ErrorCode::SingularMatrix;
            continue;
        }
        // Strict half-open visible clip check in post-transform physical space [left, right) x [top, bottom).
        if (!rec.visibleClipPhysical.ContainsPointF(physPt.x, physPt.y)) {
            continue;
        }
        // Un-transform into pre-ancestorTransform content space to check content box & letterbox exclusion accurately.
        const Vec2 contentPt = rec.invAncestorTransform.Apply(physPt);
        if (!rec.contentRectInContentSpace.ContainsHalfOpen(contentPt.x, contentPt.y) ||
            !rec.imageRectInContentSpace.ContainsHalfOpen(contentPt.x, contentPt.y)) {
            continue;
        }
        const Vec2 srcPt = rec.physicalToSource.Apply(physPt);
        if (srcPt.x < 0.0f || srcPt.y < 0.0f || srcPt.x >= rec.sourceExtent.x || srcPt.y >= rec.sourceExtent.y) {
            continue;
        }
        if (rec.inputMode == SlotInputMode::Shape && !PointInContour(rec.shapeContour, srcPt)) {
            continue;
        }
        if (bestIdx < 0 || rec.stablePaintOrder >= bestOrder) {
            bestIdx = static_cast<int32_t>(i);
            bestOrder = rec.stablePaintOrder;
            bestSourcePt = srcPt;
        }
    }

    if (bestIdx < 0) {
        out.rejectReason = firstSpecificReject;
        return out;
    }

    const PublishedSlotHitRecord& rec = m_publishedHits[static_cast<uint32_t>(bestIdx)];
    out.documentSlot = rec.identity.documentSlot;
    out.slotIndex = rec.slotIndex;
    out.sourcePoint = bestSourcePt;
    out.presentationToken = rec.presentationToken;

    // Compute normalized UV in [0,1) mapped through sourceUvRect.
    const float localU = bestSourcePt.x / rec.sourceExtent.x;
    const float localV = bestSourcePt.y / rec.sourceExtent.y;
    const float mappedU = rec.sourceUvRect.position.x + localU * rec.sourceUvRect.size.x;
    const float mappedV = rec.sourceUvRect.position.y + localV * rec.sourceUvRect.size.y;
    out.uvPoint = Vec2(mappedU, mappedV);

    if (rec.renderMode == SlotRenderMode::Sample) {
        out.targetPixelPoint =
            Vec2(mappedU * static_cast<float>(rec.targetWidth), mappedV * static_cast<float>(rec.targetHeight));
        if (rec.hasTargetCamera) {
            const TargetEntry* target = FindTargetConst(rec.sampleTargetSlot);
            const bool cameraValid =
                rec.cameraToken.valid && target != nullptr && target->desc.alive &&
                target->desc.ref.deviceEpoch == m_deviceEpoch &&
                target->desc.hasCameraInverse && target->desc.cameraToken.valid &&
                target->desc.cameraToken.viewportId == rec.cameraToken.viewportId &&
                target->desc.cameraToken.cameraGeneration == rec.cameraToken.cameraGeneration &&
                target->desc.cameraToken.metricsRevision == rec.cameraToken.metricsRevision &&
                (rec.cameraToken.presentationToken == 0u ||
                 rec.cameraToken.presentationToken == rec.presentationToken);
            if (!cameraValid) {
                out.hit = false;
                out.rejectReason = ErrorCode::StaleLease;
                return out;
            }
            const auto& token = rec.cameraToken;
            if (!token.hasPixelViewport ||
                token.pixelViewport.ContainsHalfOpen(out.targetPixelPoint.x, out.targetPixelPoint.y)) {
                const Vec2 world = token.targetPixelToWorld.Apply(out.targetPixelPoint);
                if (IsFiniteFloat(world.x) && IsFiniteFloat(world.y)) {
                    out.worldPoint = world;
                    out.hasWorldPoint = true;
                }
            }
        }
    }

    out.hit = true;
    out.rejectReason = ErrorCode::Ok;
    return out;
}

void UiPresentationBridge::PushPointerEvent(const SlotPointerEvent& ev) noexcept {
    if (m_pointerEventCount < kMaxPointerEvents) {
        m_pointerEvents[m_pointerEventCount++] = ev;
    }
}

const PublishedSlotHitRecord* UiPresentationBridge::FindPublishedRecord(const DocumentTableIdentity& identity,
                                                                        uint32_t slotIndex) const noexcept {
    for (uint32_t i = 0u; i < m_publishedHitCount; ++i) {
        if (m_publishedHits[i].identity.MatchesBinding(identity) && m_publishedHits[i].slotIndex == slotIndex) {
            return &m_publishedHits[i];
        }
    }
    return nullptr;
}

Result<SlotHitResult> UiPresentationBridge::ProcessPointerDown(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                               uint64_t surfaceRevision) noexcept {
    const SlotHitResult hit = HitTestLogical(logicalPoint, dpr, surfaceRevision);
    if (!hit.hit) {
        return Result<SlotHitResult>::Success(hit);
    }
    if (m_capture.active) {
        CancelActiveCapture(CaptureCancelReason::FocusLost);
    }
    const DocumentTableIdentity docId = ActiveDocumentIdentity(hit.documentSlot);
    if (!docId.IsValid()) {
        SlotHitResult stale{};
        stale.rejectReason = ErrorCode::StaleLease;
        return Result<SlotHitResult>::Success(stale);
    }

    m_capture.active = true;
    m_capture.pointerId = pointerId;
    m_capture.identity = docId;
    m_capture.slotIndex = hit.slotIndex;
    m_capture.presentationToken = hit.presentationToken;
    m_capture.startSourcePoint = hit.sourcePoint;
    m_capture.movedBeyondClickSlop = false;
    m_captureWindowGuard = HitWindowGuard{};
    for (uint32_t i = 0u; i < m_publishedHitCount; ++i) {
        if (m_publishedHits[i].identity.MatchesBinding(docId) && m_publishedHits[i].slotIndex == hit.slotIndex) {
            m_captureWindowGuard = m_publishedHitGuards[i];
            break;
        }
    }

    SlotPointerEvent ev{};
    ev.kind = PointerEventKind::Down;
    ev.pointerId = pointerId;
    ev.documentSlot = docId.documentSlot;
    ev.documentGeneration = docId.documentGeneration;
    ev.bindingGeneration = docId.bindingGeneration;
    ev.slotIndex = hit.slotIndex;
    ev.presentationToken = hit.presentationToken;
    ev.sourcePoint = hit.sourcePoint;
    PushPointerEvent(ev);

    return Result<SlotHitResult>::Success(hit);
}

Result<bool> UiPresentationBridge::ProcessPointerMove(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                      uint64_t surfaceRevision) noexcept {
    if (!m_capture.active || m_capture.pointerId != pointerId) {
        return Result<bool>::Success(false);
    }
    ErrorCode guardReject = ErrorCode::Ok;
    if (!IsHitGuardInputAllowed(m_captureWindowGuard, guardReject)) {
        CancelActiveCapture(guardReject == ErrorCode::InvalidState ? CaptureCancelReason::ModalCovered
                                                                   : CaptureCancelReason::DocumentClosed);
        return Result<bool>::Success(false);
    }
    if (surfaceRevision != m_publishedSurfaceRevision) {
        CancelActiveCapture(CaptureCancelReason::SurfaceRevisionChanged);
        return Result<bool>::Success(false);
    }
    const PublishedSlotHitRecord* rec = FindPublishedRecord(m_capture.identity, m_capture.slotIndex);
    if (rec == nullptr || !rec->hasValidInverse) {
        CancelActiveCapture(CaptureCancelReason::BindingInvalidated);
        return Result<bool>::Success(false);
    }
    if (!IsFiniteFloat(logicalPoint.x) || !IsFiniteFloat(logicalPoint.y) || !IsFiniteFloat(dpr) || dpr <= 0.0f) {
        return Result<bool>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid pointer move args", 1u));
    }
    const Vec2 physPt(logicalPoint.x * dpr, logicalPoint.y * dpr);
    const Vec2 contentPt = rec->invAncestorTransform.Apply(physPt);
    const Vec2 srcPt = rec->physicalToSource.Apply(physPt);
    const bool oob = !rec->visibleClipPhysical.ContainsPointF(physPt.x, physPt.y) ||
                     !rec->contentRectInContentSpace.ContainsHalfOpen(contentPt.x, contentPt.y) ||
                     !rec->imageRectInContentSpace.ContainsHalfOpen(contentPt.x, contentPt.y);

    const float dx = srcPt.x - m_capture.startSourcePoint.x;
    const float dy = srcPt.y - m_capture.startSourcePoint.y;
    if ((dx * dx + dy * dy) > 16.0f) {
        m_capture.movedBeyondClickSlop = true;
    }

    // rmlui.md §6: dragging outside still delivers Move to captured slot using latest valid mapping (oob allowed).
    SlotPointerEvent ev{};
    ev.kind = PointerEventKind::Move;
    ev.pointerId = pointerId;
    ev.documentSlot = m_capture.identity.documentSlot;
    ev.documentGeneration = m_capture.identity.documentGeneration;
    ev.bindingGeneration = m_capture.identity.bindingGeneration;
    ev.slotIndex = m_capture.slotIndex;
    ev.presentationToken = rec->presentationToken;
    ev.sourcePoint = srcPt;
    ev.outOfBounds = oob;
    PushPointerEvent(ev);
    return Result<bool>::Success(true);
}

Result<bool> UiPresentationBridge::ProcessPointerUp(uint32_t pointerId, Vec2 logicalPoint, float dpr,
                                                    uint64_t surfaceRevision) noexcept {
    if (!m_capture.active || m_capture.pointerId != pointerId) {
        // Late pointer-up after close/cancel NEVER clicks a reopened same-name slot (rmlui.md §6, §8.4).
        return Result<bool>::Success(false);
    }
    ErrorCode guardReject = ErrorCode::Ok;
    if (!IsHitGuardInputAllowed(m_captureWindowGuard, guardReject)) {
        CancelActiveCapture(guardReject == ErrorCode::InvalidState ? CaptureCancelReason::ModalCovered
                                                                   : CaptureCancelReason::DocumentClosed);
        return Result<bool>::Success(false);
    }
    const PointerCaptureState cap = m_capture;
    m_capture = PointerCaptureState{};
    m_captureWindowGuard = HitWindowGuard{};

    const SlotHitResult hit = HitTestLogical(logicalPoint, dpr, surfaceRevision);
    const bool insideSameSlot =
        hit.hit && hit.documentSlot == cap.identity.documentSlot && hit.slotIndex == cap.slotIndex &&
        ActiveDocumentIdentity(hit.documentSlot).MatchesBinding(cap.identity);

    SlotPointerEvent upEv{};
    upEv.kind = PointerEventKind::Up;
    upEv.pointerId = pointerId;
    upEv.documentSlot = cap.identity.documentSlot;
    upEv.documentGeneration = cap.identity.documentGeneration;
    upEv.bindingGeneration = cap.identity.bindingGeneration;
    upEv.slotIndex = cap.slotIndex;
    upEv.presentationToken = cap.presentationToken;
    upEv.sourcePoint = insideSameSlot ? hit.sourcePoint : cap.startSourcePoint;
    upEv.outOfBounds = !insideSameSlot;
    PushPointerEvent(upEv);

    if (insideSameSlot && !cap.movedBeyondClickSlop) {
        SlotPointerEvent clickEv = upEv;
        clickEv.kind = PointerEventKind::Click;
        PushPointerEvent(clickEv);
        return Result<bool>::Success(true);
    }
    return Result<bool>::Success(false);
}

void UiPresentationBridge::CancelActiveCapture(CaptureCancelReason /*reason*/) noexcept {
    if (!m_capture.active) {
        return;
    }
    SlotPointerEvent cancelEv{};
    cancelEv.kind = PointerEventKind::Cancel;
    cancelEv.pointerId = m_capture.pointerId;
    cancelEv.documentSlot = m_capture.identity.documentSlot;
    cancelEv.documentGeneration = m_capture.identity.documentGeneration;
    cancelEv.bindingGeneration = m_capture.identity.bindingGeneration;
    cancelEv.slotIndex = m_capture.slotIndex;
    cancelEv.presentationToken = m_capture.presentationToken;
    cancelEv.sourcePoint = m_capture.startSourcePoint;
    PushPointerEvent(cancelEv);

    m_capture = PointerCaptureState{};
    m_captureWindowGuard = HitWindowGuard{};
    ++m_diagnostics.canceledCaptures;
}

Result<AsyncSlotTicket> UiPresentationBridge::SubmitAsyncTicket(const DocumentTableIdentity& identity,
                                                                uint32_t slotIndex,
                                                                uint64_t contentVersion) noexcept {
    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr) {
        return Result<AsyncSlotTicket>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid document for async ticket", 1u));
    }
    if (slotIndex >= doc->slotCount) {
        return Result<AsyncSlotTicket>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "slot index out of range", 2u));
    }
    for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
        if (!m_tickets[i].active) {
            AsyncSlotTicket t{};
            t.ticketId = m_nextTicketId++;
            t.sessionId = doc->identity.sessionId;
            t.worldKey = doc->identity.worldKey;
            t.documentSlot = doc->identity.documentSlot;
            t.documentGeneration = doc->identity.documentGeneration;
            t.bindingGeneration = doc->identity.bindingGeneration;
            t.slotIndex = slotIndex;
            t.deviceEpoch = m_deviceEpoch;
            t.contentVersion = contentVersion;
            t.valid = true;

            m_tickets[i].active = true;
            m_tickets[i].ticket = t;
            ++m_leases.activeTicketLeases;
            return Result<AsyncSlotTicket>::Success(t);
        }
    }
    return Result<AsyncSlotTicket>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "async ticket pool full", 3u));
}

Result<void> UiPresentationBridge::DeliverAsyncTicketCallback(const AsyncSlotTicket& ticket,
                                                              uint64_t payloadTag) noexcept {
    if (!ticket.valid || ticket.ticketId == 0u) {
        ++m_diagnostics.rejectedStaleCallbacks;
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid async ticket", 1u));
    }

    // Locate ticket entry and ALWAYS release its candidate lease on delivery (whether accepted or rejected!).
    TicketEntry* entry = nullptr;
    for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
        if (m_tickets[i].active && m_tickets[i].ticket.ticketId == ticket.ticketId) {
            entry = &m_tickets[i];
            break;
        }
    }
    if (entry == nullptr) {
        ++m_diagnostics.rejectedStaleCallbacks;
        return Result<void>::Failure(MakeBridgeError(ErrorCode::StaleLease, "ticket already consumed or unknown", 2u));
    }
    entry->active = false;
    if (m_leases.activeTicketLeases > 0u) {
        --m_leases.activeTicketLeases;
    }

    // Verify full generational identity against live mounted document & device epoch!
    if (!m_deviceReady || ticket.deviceEpoch != m_deviceEpoch || ticket.sessionId != m_sessionId ||
        ticket.documentSlot == 0u || ticket.documentSlot > kMaxDocuments) {
        ++m_diagnostics.rejectedStaleCallbacks;
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::StaleLease, "stale async ticket rejected (epoch/session)", 3u));
    }

    MountedDocument& doc = m_documents[ticket.documentSlot - 1u];
    if (!doc.occupied || doc.identity.worldKey != ticket.worldKey ||
        doc.identity.documentGeneration != ticket.documentGeneration ||
        doc.identity.bindingGeneration != ticket.bindingGeneration || ticket.slotIndex >= doc.slotCount) {
        ++m_diagnostics.rejectedStaleCallbacks;
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::StaleLease, "stale async ticket rejected (closed/reopened slot)", 4u));
    }

    doc.slots[ticket.slotIndex].lastDeliveredPayload = payloadTag;
    return Result<void>::Success();
}

uint64_t UiPresentationBridge::GetSlotLastDeliveredPayload(const DocumentTableIdentity& identity,
                                                           uint32_t slotIndex) const noexcept {
    const MountedDocument* doc = ResolveMountedDocument(identity);
    if (doc == nullptr || slotIndex >= doc->slotCount) {
        return 0u;
    }
    return doc->slots[slotIndex].lastDeliveredPayload;
}

void UiPresentationBridge::OnDeviceLost(uint64_t /*newPendingEpoch*/) noexcept {
    m_deviceReady = false;
    m_framePrepared = false;
    CancelActiveCapture(CaptureCancelReason::DeviceLost);
    m_publishedHitCount = 0u;
    m_publishedPresentationToken = 0u;
    if (m_frameIsolateAllocCount > 0u) {
        if (m_leases.activeIsolateTargetLeases >= m_frameIsolateAllocCount) {
            m_leases.activeIsolateTargetLeases -= m_frameIsolateAllocCount;
        } else {
            m_leases.activeIsolateTargetLeases = 0u;
        }
        m_frameIsolateAllocCount = 0u;
    }
    // Old-epoch RenderTextures become unreadable until rebuilt and redrawn (rmlui.md §7.3).
    for (size_t i = 0u; i < kMaxRegisteredTargets; ++i) {
        if (m_targets[i].occupied) {
            m_targets[i].desc.writtenThisFrameOrValidHistory = false;
        }
    }
}

Result<void> UiPresentationBridge::RebuildDevice(bool simulateFailure) noexcept {
    if (simulateFailure) {
        m_deviceReady = false;
        LatchFirstError(ErrorCode::DeviceLost, SlotStage::DeviceRebuild, 0u, 0u, "device rebuild failed");
        return Result<void>::Failure(MakeBridgeError(ErrorCode::DeviceLost, "device rebuild failed", 1u));
    }
    ++m_deviceEpoch;
    m_deviceReady = true;
    m_firstError.Clear();
    return Result<void>::Success();
}

void UiPresentationBridge::CollectCompletedGpuFences(uint64_t completedFence) noexcept {
    for (size_t i = 0u; i < kMaxAsyncTickets; ++i) {
        if (m_retiredLeases[i].active && m_retiredLeases[i].retireFence <= completedFence) {
            const uint32_t n = m_retiredLeases[i].count;
            m_retiredLeases[i].active = false;
            m_retiredLeases[i].retireFence = 0u;
            m_retiredLeases[i].count = 0u;
            if (m_leases.retiredPendingGpuLeases >= n) {
                m_leases.retiredPendingGpuLeases -= n;
            } else {
                m_leases.retiredPendingGpuLeases = 0u;
            }
        }
    }
}

Span<const SlotPointerEvent> UiPresentationBridge::DrainPointerEvents(Span<SlotPointerEvent> outEvents) noexcept {
    const size_t toCopy =
        static_cast<size_t>(m_pointerEventCount) < outEvents.Size() ? static_cast<size_t>(m_pointerEventCount)
                                                                    : outEvents.Size();
    for (size_t i = 0u; i < toCopy; ++i) {
        outEvents.Data()[i] = m_pointerEvents[i];
    }
    if (toCopy < m_pointerEventCount) {
        const uint32_t remain = m_pointerEventCount - static_cast<uint32_t>(toCopy);
        for (uint32_t i = 0u; i < remain; ++i) {
            m_pointerEvents[i] = m_pointerEvents[i + static_cast<uint32_t>(toCopy)];
        }
        m_pointerEventCount = remain;
    } else {
        m_pointerEventCount = 0u;
    }
    return Span<const SlotPointerEvent>(outEvents.Data(), toCopy);
}

} // namespace nova::ui_presentation
