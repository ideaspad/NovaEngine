#include "host.hpp"
#include <math.h>

namespace nova::pal {
namespace {
constexpr uint32_t kAllSuspendReasonsMask =
    static_cast<uint32_t>(SuspendReason::Blur) | static_cast<uint32_t>(SuspendReason::Hidden) |
    static_cast<uint32_t>(SuspendReason::PageSuspend) | static_cast<uint32_t>(SuspendReason::HostSuspend) |
    static_cast<uint32_t>(SuspendReason::DeviceLost) | static_cast<uint32_t>(SuspendReason::SurfaceLost);

constexpr bool IsSingleSuspendReason(SuspendReason reason) noexcept {
    const uint32_t bits = static_cast<uint32_t>(reason);
    return bits != 0u && (bits & kAllSuspendReasonsMask) == bits && (bits & (bits - 1u)) == 0u;
}

Error Fail(ErrorCode code, StringView message) {
    return {code, "PAL", message};
}
Result<Array<uint8_t>> Copy(AllocatorContext allocator, Span<const uint8_t> bytes) {
    Array<uint8_t> copy(allocator);
    if (!copy.Reserve(bytes.Size())) {
        return Fail(ErrorCode::OutOfMemory, "bytes");
    }
    for (size_t i = 0; i < bytes.Size(); ++i) {
        if (!copy.TryPushBack(bytes[i])) {
            return Fail(ErrorCode::OutOfCapacity, "bytes");
        }
    }
    return copy;
}
} // namespace
Result<Path> Normalize(StringView path, AllocatorContext allocator) {
    if (!path.CheckUtf8().IsValid() || path.ContainsEmbeddedNul()) {
        return Fail(ErrorCode::InvalidEncoding, "UTF-8");
    }
    const bool user = path.StartsWith("user://");
    if (!user && !path.StartsWith("res://")) {
        return Fail(ErrorCode::InvalidArgument, "domain");
    }
    const size_t prefix = user ? 7 : 6;
    Path result{user ? Domain::User : Domain::Asset, String(allocator)};
    if (!result.name.TryAssign(path.First(prefix))) {
        return Fail(ErrorCode::OutOfMemory, "prefix");
    }
    size_t start = prefix;
    for (size_t i = start; i <= path.Size(); ++i) {
        if (i < path.Size() && path[i] != '/') {
            const unsigned char ch = static_cast<unsigned char>(path[i]);
            if (path[i] == '\\' || path[i] == ':' || ch < 32u || ch == 0x7Fu) {
                return Fail(ErrorCode::InvalidArgument, "segment");
            }
            continue;
        }
        const StringView part = path.Substr(start, i - start);
        start = i + 1;
        if (part.IsEmpty() || part == ".." || (part == "." && i == path.Size())) {
            return Fail(ErrorCode::InvalidArgument, "traversal");
        }
        if (part == ".") {
            continue;
        }
        if ((result.name.Size() > prefix && !result.name.TryAppend("/")) || !result.name.TryAppend(part)) {
            return Fail(ErrorCode::OutOfMemory, "path");
        }
    }
    if (result.name.Size() <= prefix) {
        return Fail(ErrorCode::InvalidArgument, "empty");
    }
    return result;
}
Result<void> PlatformHostServices::Validate() const {
    if (!clock || !memory || !vfs || !io || !lifecycle) {
        return Fail(ErrorCode::MissingDependency, "required host service");
    }
    return {};
}
Result<void> PlatformHostServices::RequestImage() const {
    if (!lifecycle) {
        return Fail(ErrorCode::MissingDependency, "lifecycle");
    }
    const Availability status = lifecycle->Query(Capability::Image).status;
    if (status == Availability::Unsupported) {
        return Fail(ErrorCode::UnsupportedPlatform, "image");
    }
    if (!surface || status != Availability::Available) {
        return Fail(ErrorCode::SurfaceLost, "image unavailable");
    }
    return surface->RequestImage();
}
Result<void> PlatformHostServices::ValidateCapability(Capability feature) const {
    if (!lifecycle) {
        return Fail(ErrorCode::MissingDependency, "lifecycle");
    }
    const Availability status = lifecycle->Query(feature).status;
    if (status == Availability::Unsupported) {
        return Fail(ErrorCode::UnsupportedPlatform, "capability");
    }
    switch (feature) {
        case Capability::Image:
            if (!surface || status != Availability::Available) {
                return Fail(ErrorCode::SurfaceLost, "image unavailable");
            }
            return {};
        case Capability::Glyph:
            if (status == Availability::Unavailable) {
                return Fail(ErrorCode::InvalidState, "glyph unavailable");
            }
            if (!rasterizer || status != Availability::Available) {
                return Fail(ErrorCode::MissingDependency, "glyph rasterizer");
            }
            return {};
        case Capability::Storage:
            if (status == Availability::Unavailable) {
                return Fail(ErrorCode::InvalidState, "storage unavailable");
            }
            if (!vfs || status != Availability::Available) {
                return Fail(ErrorCode::MissingDependency, "vfs");
            }
            return {};
        case Capability::Workers:
            if (status == Availability::Unavailable) {
                return Fail(ErrorCode::InvalidState, "workers unavailable");
            }
            if (status != Availability::Available) {
                return Fail(ErrorCode::UnsupportedPlatform, "workers");
            }
            return {};
        default:
            return Fail(ErrorCode::UnsupportedPlatform, "capability");
    }
}
Result<float> PlatformHostServices::MeasureGlyph(uint32_t codepoint) const {
    Result<void> ready = ValidateCapability(Capability::Glyph);
    if (!ready) {
        return ready.GetError();
    }
    return rasterizer->MeasureGlyph(codepoint);
}

LifecycleTransition LifecycleCoordinator::SetReason(SuspendReason reason, bool active, IInputBridge* input,
                                                    const Result<void>* releaseResult) {
    LifecycleTransition tr{};
    tr.revision = m_revision;
    tr.deviceGeneration = m_deviceGeneration;
    tr.surfaceGeneration = m_surfaceGeneration;
    if (!IsSingleSuspendReason(reason)) {
        return tr;
    }

    const uint32_t bit = static_cast<uint32_t>(reason);
    const bool hadReason = (m_reasons & bit) != 0u;
    const bool wasHostBlocked = HostBlocked();
    const bool wasPaused = Paused();
    const bool wasSurfaceAvailable = SurfaceAvailable();
    if (m_inputReleasePending && input && releaseResult) {
        // Retry before clearing the final reason. Missing a retry must not turn
        // a duplicate resume event into a successful first interaction.
        input->ReleaseKeys();
        m_inputReleasePending = releaseResult->IsErr();
        tr.shouldReleaseInput = true;
    }

    if (reason == SuspendReason::DeviceLost && active) {
        if (hadReason) {
            if (m_deviceRecoveryInProgress) {
                m_deviceRecoveryInProgress = false;
                m_pendingFirstFrameId = 0;
                ++m_deviceGeneration;
                tr.deviceRecoveryAborted = true;
                tr.deviceGeneration = m_deviceGeneration;
            }
            return tr;
        }
        m_reasons |= bit;
        m_deviceRecoveryInProgress = false;
        m_pendingFirstFrameId = 0;
        ++m_deviceGeneration;
        tr.reasonChanged = true;
    } else if (hadReason != active) {
        if (active) {
            m_reasons |= bit;
            if (reason == SuspendReason::SurfaceLost) {
                m_pendingFirstFrameId = 0;
                ++m_surfaceGeneration;
            }
        } else {
            m_reasons &= ~bit;
            if (reason == SuspendReason::DeviceLost) {
                m_deviceRecoveryInProgress = false;
            }
        }
        tr.reasonChanged = true;
    } else if (!tr.shouldReleaseInput) {
        return tr;
    }

    const bool isHostBlocked = HostBlocked();
    const bool isPaused = Paused();
    const bool isSurfaceAvailable = SurfaceAvailable();

    tr.becameHostBlocked = (!wasHostBlocked && isHostBlocked);
    tr.becameHostUnblocked = (wasHostBlocked && !isHostBlocked);
    tr.effectivePauseChanged = (wasPaused != isPaused);
    tr.becameRunning = (wasPaused && !isPaused);
    tr.shouldReleaseInput = tr.becameHostBlocked || tr.shouldReleaseInput;
    tr.shouldStopAcquire = (wasSurfaceAvailable && !isSurfaceAvailable);

    if (tr.effectivePauseChanged) {
        ++m_revision;
    }
    if (tr.becameHostBlocked) {
        // A redraw prepared before blur/occlusion cannot authorize fresh
        // input, even if the same surface comes back before completion.
        InvalidateFirstFrameAttempt();
        ++m_hostSuspendTransitions;
        if (input != nullptr) {
            input->ReleaseKeys();
            m_inputReleasePending = releaseResult && releaseResult->IsErr();
            ++m_inputReleaseTransitions;
        }
    } else if (tr.becameHostUnblocked) {
        ++m_hostResumeTransitions;
    }

    tr.revision = m_revision;
    tr.deviceGeneration = m_deviceGeneration;
    tr.surfaceGeneration = m_surfaceGeneration;
    return tr;
}

LifecycleTransition LifecycleCoordinator::SetManualPaused(bool paused) {
    LifecycleTransition tr{};
    tr.revision = m_revision;
    tr.deviceGeneration = m_deviceGeneration;
    tr.surfaceGeneration = m_surfaceGeneration;
    if (m_manualPaused == paused) {
        return tr;
    }
    const bool wasPaused = Paused();
    m_manualPaused = paused;
    const bool isPaused = Paused();

    tr.manualPauseChanged = true;
    tr.effectivePauseChanged = (wasPaused != isPaused);
    tr.becameRunning = (wasPaused && !isPaused);
    if (tr.effectivePauseChanged) {
        ++m_revision;
    }
    tr.revision = m_revision;
    return tr;
}

uint64_t LifecycleCoordinator::BeginDeviceRecovery() noexcept {
    if (!HasReason(SuspendReason::DeviceLost)) {
        return 0;
    }
    m_deviceRecoveryInProgress = true;
    return m_deviceGeneration;
}

bool LifecycleCoordinator::FailDeviceRecovery(uint64_t candidateGeneration) noexcept {
    if (!m_deviceRecoveryInProgress || candidateGeneration != m_deviceGeneration) {
        return false;
    }
    m_deviceRecoveryInProgress = false;
    return true;
}

LifecycleTransition LifecycleCoordinator::CompleteDeviceRecovery(uint64_t candidateGeneration, bool redrawVerified) {
    LifecycleTransition tr{};
    tr.revision = m_revision;
    tr.deviceGeneration = m_deviceGeneration;
    tr.surfaceGeneration = m_surfaceGeneration;
    if (!HasReason(SuspendReason::DeviceLost) || !m_deviceRecoveryInProgress ||
        candidateGeneration != m_deviceGeneration || !redrawVerified) {
        return tr;
    }
    return SetReason(SuspendReason::DeviceLost, false, nullptr);
}

void LifecycleCoordinator::BeginAwaitingFirstFrame(uint64_t attemptFrameId) noexcept {
    if (attemptFrameId != 0 && attemptFrameId <= m_lastFirstFrameAttempt) {
        return;
    }
    if (!Paused()) {
        ++m_revision;
    }
    m_awaitingFirstFrame = true;
    m_pendingFirstFrameId = attemptFrameId;
    if (attemptFrameId != 0) {
        m_lastFirstFrameAttempt = attemptFrameId;
    }
}

void LifecycleCoordinator::InvalidateFirstFrameAttempt() noexcept {
    m_pendingFirstFrameId = 0;
}

LifecycleTransition LifecycleCoordinator::ConfirmFirstFrame(uint64_t attemptFrameId, uint64_t deviceGeneration,
                                                            uint64_t surfaceGeneration) noexcept {
    LifecycleTransition tr{};
    tr.revision = m_revision;
    tr.deviceGeneration = m_deviceGeneration;
    tr.surfaceGeneration = m_surfaceGeneration;
    if (!m_awaitingFirstFrame || attemptFrameId == 0 || attemptFrameId != m_pendingFirstFrameId ||
        deviceGeneration != m_deviceGeneration || surfaceGeneration != m_surfaceGeneration || HostBlocked()) {
        return tr;
    }
    m_awaitingFirstFrame = false;
    m_pendingFirstFrameId = 0;
    ++m_revision;
    tr.effectivePauseChanged = !m_manualPaused;
    tr.becameRunning = !Paused();
    tr.revision = m_revision;
    return tr;
}

uint64_t LifecycleCoordinator::OnSurfaceChanged(IInputBridge* input) {
    ++m_surfaceGeneration;
    m_pendingFirstFrameId = 0;
    if (input != nullptr && !HostBlocked()) {
        input->ReleaseKeys();
        ++m_inputReleaseTransitions;
    }
    return m_surfaceGeneration;
}

AsyncReadQueue::AsyncReadQueue(AllocatorContext allocator, AsyncReadConfig config)
    : m_allocator(allocator), m_config(config), m_next(config.initialRequestSequence) {}

AsyncReadQueue::~AsyncReadQueue() {
    BeginShutdown();
}

void AsyncReadQueue::ClearSlotToFree(Slot& slot) noexcept {
    slot.state = AsyncSlotState::Free;
    slot.producerActive = false;
    slot.resultOk = false;
    slot.ticket = {};
    slot.declaredBytes = 0;
    slot.reservedBytes = 0;
    slot.path = String{};
    slot.callback.Reset();
    slot.resultError = {};
    slot.resultBytes.Reset();
}

bool AsyncReadQueue::MatchesOwner(const Ticket& ticket) const noexcept {
    return ticket.session == m_owner.session && ticket.world == m_owner.world && ticket.version == m_owner.version;
}

void AsyncReadQueue::UpdatePeaks() noexcept {
    if (m_metrics.activeSlots > m_metrics.peakActiveSlots) {
        m_metrics.peakActiveSlots = m_metrics.activeSlots;
    }
    const uint64_t occupied = m_metrics.activeSlots + m_metrics.retiredSlots;
    if (occupied > m_metrics.peakOccupiedSlots) {
        m_metrics.peakOccupiedSlots = occupied;
    }
    if (m_metrics.reservedBytes > m_metrics.peakInFlightBytes) {
        m_metrics.peakInFlightBytes = m_metrics.reservedBytes;
    }
}

void AsyncReadQueue::RetireAllActive() {
    m_budgetDeferred = false;
    m_pumpStart = 0;
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        if (slot.state == AsyncSlotState::Ready) {
            ReadCallback revoked = std::move(slot.callback);
            (void)revoked;
            m_metrics.reservedBytes -= slot.reservedBytes;
            --m_metrics.activeSlots;
            ++m_metrics.discardedCount;
            ClearSlotToFree(slot);
        } else if (slot.state == AsyncSlotState::InFlight) {
            ReadCallback revoked = std::move(slot.callback);
            (void)revoked;
            slot.state = AsyncSlotState::Retired;
            --m_metrics.activeSlots;
            ++m_metrics.retiredSlots;
            ++m_metrics.discardedCount;
        }
    }
}

Result<Ticket> AsyncReadQueue::Submit(StringView path, uint64_t declaredBytes, ReadCallback callback) {
    if (m_closed) {
        callback.Reset();
        ++m_metrics.rejectedClosed;
        return Fail(ErrorCode::InvalidState, "async vfs closed");
    }
    if (!callback || !m_owner.session || !m_owner.world) {
        callback.Reset();
        ++m_metrics.rejectedInvalid;
        return Fail(ErrorCode::InvalidArgument, "request");
    }
    Result<Path> canon = Normalize(path, m_allocator);
    if (!canon) {
        callback.Reset();
        ++m_metrics.rejectedInvalid;
        return canon.GetError();
    }
    if (m_next == UINT64_MAX) {
        callback.Reset();
        ++m_metrics.rejectedCapacity;
        return Fail(ErrorCode::OutOfCapacity, "sequence exhausted");
    }
    if (m_config.maxInFlightBytes > 0 &&
        (declaredBytes > m_config.maxInFlightBytes ||
         m_metrics.reservedBytes > m_config.maxInFlightBytes - declaredBytes)) {
        callback.Reset();
        ++m_metrics.rejectedCapacity;
        return Fail(ErrorCode::OutOfCapacity, "byte budget");
    }
    if (declaredBytes > UINT64_MAX - m_metrics.reservedBytes) {
        callback.Reset();
        ++m_metrics.rejectedCapacity;
        return Fail(ErrorCode::SizeOverflow, "byte budget");
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        if (slot.state == AsyncSlotState::Free) {
            Ticket ticket = m_owner;
            ticket.request = ++m_next;
            slot.state = AsyncSlotState::InFlight;
            slot.producerActive = true;
            slot.resultOk = false;
            slot.ticket = ticket;
            slot.declaredBytes = declaredBytes;
            slot.reservedBytes = declaredBytes;
            slot.path = std::move(canon.Value().name);
            slot.callback = std::move(callback);
            slot.resultError = {};
            slot.resultBytes.Reset();

            m_metrics.reservedBytes += declaredBytes;
            ++m_metrics.activeSlots;
            ++m_metrics.inFlightProducers;
            ++m_metrics.acceptedCount;
            UpdatePeaks();
            return ticket;
        }
    }
    callback.Reset();
    ++m_metrics.rejectedCapacity;
    return Fail(ErrorCode::OutOfCapacity, "reads");
}

Result<Ticket> AsyncReadQueue::ReadFileAsync(StringView path, ReadCallback callback) {
    return Submit(path, 0u, std::move(callback));
}

bool AsyncReadQueue::CancelRequest(Ticket ticket, bool producerAborted) {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        if (slot.ticket != ticket) {
            continue;
        }
        if (slot.state == AsyncSlotState::Ready) {
            ReadCallback revoked = std::move(slot.callback);
            (void)revoked;
            m_metrics.reservedBytes -= slot.reservedBytes;
            --m_metrics.activeSlots;
            ++m_metrics.canceledCount;
            ClearSlotToFree(slot);
            return true;
        }
        if (slot.state == AsyncSlotState::InFlight) {
            ReadCallback revoked = std::move(slot.callback);
            (void)revoked;
            ++m_metrics.canceledCount;
            --m_metrics.activeSlots;
            if (producerAborted) {
                m_metrics.reservedBytes -= slot.reservedBytes;
                --m_metrics.inFlightProducers;
                ClearSlotToFree(slot);
            } else {
                slot.state = AsyncSlotState::Retired;
                ++m_metrics.retiredSlots;
                UpdatePeaks();
            }
            return true;
        }
        return false;
    }
    return false;
}

bool AsyncReadQueue::Cancel(Ticket ticket) {
    return CancelRequest(ticket, false);
}

bool AsyncReadQueue::CompleteFromProducer(Ticket ticket, Result<Array<uint8_t>>&& payload) {
    Result<Array<uint8_t>> owned = std::move(payload);
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        if (slot.state == AsyncSlotState::Free || slot.ticket != ticket) {
            continue;
        }
        if (slot.state == AsyncSlotState::Retired) {
            m_metrics.reservedBytes -= slot.reservedBytes;
            --m_metrics.inFlightProducers;
            --m_metrics.retiredSlots;
            ++m_metrics.lateRetiredDrops;
            ClearSlotToFree(slot);
            return false;
        }
        if (slot.state == AsyncSlotState::Ready) {
            ++m_metrics.duplicateDrops;
            return false;
        }
        // State == InFlight
        slot.producerActive = false;
        --m_metrics.inFlightProducers;

        if (m_closed || !MatchesOwner(slot.ticket)) {
            ReadCallback revoked = std::move(slot.callback);
            (void)revoked;
            m_metrics.reservedBytes -= slot.reservedBytes;
            --m_metrics.activeSlots;
            ++m_metrics.discardedCount;
            ClearSlotToFree(slot);
            return false;
        }

        if (owned.IsOk()) {
            const uint64_t actualBytes = static_cast<uint64_t>(owned.Value().Size());
            if (slot.declaredBytes > 0 && actualBytes > slot.declaredBytes) {
                slot.resultOk = false;
                slot.resultError = Fail(ErrorCode::OutOfCapacity, "payload exceeds declared bytes");
                slot.resultBytes.Reset();
            } else if (slot.declaredBytes == 0 && actualBytes > UINT64_MAX - m_metrics.reservedBytes) {
                slot.resultOk = false;
                slot.resultError = Fail(ErrorCode::OutOfCapacity, "payload exceeds byte budget");
                slot.resultBytes.Reset();
            } else if (m_config.maxInFlightBytes > 0 && slot.declaredBytes == 0 &&
                       (actualBytes > m_config.maxInFlightBytes ||
                        m_metrics.reservedBytes > m_config.maxInFlightBytes - actualBytes)) {
                slot.resultOk = false;
                slot.resultError = Fail(ErrorCode::OutOfCapacity, "payload exceeds byte budget");
                slot.resultBytes.Reset();
            } else {
                slot.resultOk = true;
                slot.resultError = {};
                slot.resultBytes = std::move(owned.Value());
                if (slot.declaredBytes == 0 && actualBytes > 0) {
                    slot.reservedBytes = actualBytes;
                    m_metrics.reservedBytes += actualBytes;
                    UpdatePeaks();
                }
                m_metrics.copiedBytes += actualBytes;
            }
        } else {
            slot.resultOk = false;
            slot.resultError = owned.GetError();
            slot.resultBytes.Reset();
        }
        slot.state = AsyncSlotState::Ready;
        return true;
    }
    ++m_metrics.duplicateDrops;
    return false;
}

bool AsyncReadQueue::ReleaseRetiredProducer(Ticket ticket) {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        if (slot.state == AsyncSlotState::Retired && slot.ticket == ticket) {
            m_metrics.reservedBytes -= slot.reservedBytes;
            --m_metrics.inFlightProducers;
            --m_metrics.retiredSlots;
            ++m_metrics.lateRetiredDrops;
            ClearSlotToFree(slot);
            return true;
        }
    }
    return false;
}

void AsyncReadQueue::Pump() {
    if (m_pumping) {
        return;
    }
    m_pumping = true;
    ++m_metrics.pumpCalls;
    const uint64_t end = m_next;
    uint64_t deliveredBytesThisPump = 0;
    const size_t start = m_pumpStart;
    const bool previouslyDeferred = m_budgetDeferred;
    m_budgetDeferred = false;
    m_pumpStart = 0;

    for (size_t offset = 0; offset < m_slots.Size(); ++offset) {
        const size_t i = (start + offset) % kAsyncReadSlots;
        Slot& slot = m_slots[i];
        if (slot.state != AsyncSlotState::Ready || slot.ticket.request > end) {
            continue;
        }
        const uint64_t itemBytes = slot.resultOk ? static_cast<uint64_t>(slot.resultBytes.Size()) : 0u;
        if (m_config.maxPumpDeliveryBytes > 0 && deliveredBytesThisPump > 0 && itemBytes > 0 &&
            (itemBytes > m_config.maxPumpDeliveryBytes ||
             deliveredBytesThisPump > m_config.maxPumpDeliveryBytes - itemBytes)) {
            // Preserve slot order after one deferral, including callback submissions.
            // Under sustained pressure rotate to the first skipped slot next time.
            if (!m_budgetDeferred && previouslyDeferred) {
                m_pumpStart = static_cast<uint8_t>(i);
            }
            m_budgetDeferred = true;
            continue;
        }

        const Ticket ticket = slot.ticket;
        ReadCallback callback = std::move(slot.callback);
        const bool ok = slot.resultOk;
        const Error err = slot.resultError;
        Array<uint8_t> bytes = std::move(slot.resultBytes);

        m_metrics.reservedBytes -= slot.reservedBytes;
        --m_metrics.activeSlots;
        ClearSlotToFree(slot);

        if (!m_closed && MatchesOwner(ticket)) {
            ++m_metrics.deliveredCount;
            deliveredBytesThisPump += itemBytes;
            Result<Array<uint8_t>> outcome =
                ok ? Result<Array<uint8_t>>::Success(std::move(bytes)) : Result<Array<uint8_t>>::Failure(err);
            callback.Invoke(ticket, std::move(outcome));
        } else {
            ++m_metrics.discardedCount;
        }
    }
    m_pumping = false;
}

void AsyncReadQueue::SetOwner(uint64_t session, uint64_t world, uint64_t version, bool retireExisting) {
    m_owner = {session, world, 0, version};
    if (retireExisting) {
        RetireAllActive();
    }
}

void AsyncReadQueue::BeginShutdown() {
    m_closed = true;
    m_owner = {};
    RetireAllActive();
}

Result<void> AsyncReadQueue::Restart(uint64_t session, uint64_t world, uint64_t version) {
    if (m_pumping || !IsDrained()) {
        return Fail(ErrorCode::InvalidState, "async vfs not drained");
    }
    if (!session || !world) {
        return Fail(ErrorCode::InvalidArgument, "owner");
    }
    m_closed = false;
    m_owner = {session, world, 0, version};
    return {};
}

AsyncSlotState AsyncReadQueue::SlotState(size_t index) const noexcept {
    if (index >= m_slots.Size()) {
        return AsyncSlotState::Free;
    }
    return m_slots[index].state;
}

Ticket AsyncReadQueue::SlotTicket(size_t index) const noexcept {
    if (index >= m_slots.Size()) {
        return {};
    }
    return m_slots[index].ticket;
}

StringView AsyncReadQueue::SlotPath(size_t index) const noexcept {
    if (index >= m_slots.Size()) {
        return {};
    }
    return m_slots[index].path.View();
}

bool AsyncReadQueue::TryGetInFlightPath(Ticket ticket, StringView& outPath) const noexcept {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        if (m_slots[i].state == AsyncSlotState::InFlight && m_slots[i].ticket == ticket) {
            outPath = m_slots[i].path.View();
            return true;
        }
    }
    return false;
}

bool AsyncReadQueue::IsInFlight(Ticket ticket) const noexcept {
    if (m_closed || !MatchesOwner(ticket)) {
        return false;
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        if (m_slots[i].state == AsyncSlotState::InFlight && m_slots[i].ticket == ticket) {
            return true;
        }
    }
    return false;
}

Result<void> AsyncReadQueue::ValidateProducerTicket(Ticket ticket, uint64_t payloadBytes) const noexcept {
    if (m_closed) {
        return Fail(ErrorCode::InvalidState, "async vfs closed");
    }
    if (!MatchesOwner(ticket)) {
        return Fail(ErrorCode::InvalidState, "stale async vfs owner");
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        const Slot& slot = m_slots[i];
        if (slot.state == AsyncSlotState::InFlight && slot.ticket == ticket) {
            if (slot.declaredBytes > 0 && payloadBytes > slot.declaredBytes) {
                return Fail(ErrorCode::OutOfCapacity, "payload exceeds declared bytes");
            }
            if (slot.declaredBytes == 0 && payloadBytes > UINT64_MAX - m_metrics.reservedBytes) {
                return Fail(ErrorCode::OutOfCapacity, "payload exceeds byte budget");
            }
            if (m_config.maxInFlightBytes > 0 && slot.declaredBytes == 0 &&
                (payloadBytes > m_config.maxInFlightBytes ||
                 m_metrics.reservedBytes > m_config.maxInFlightBytes - payloadBytes)) {
                return Fail(ErrorCode::OutOfCapacity, "payload exceeds byte budget");
            }
            return {};
        }
    }
    return Fail(ErrorCode::NotFound, "ticket not in flight");
}

double FrameClock::Sample(const PlatformHostServices& host) {
    if (!host.clock || !host.lifecycle) {
        return 0;
    }
    const double now = host.clock->NowMonotonicSeconds();
    if (!isfinite(now)) {
        return 0;
    }
    if (!m_started || m_revision != host.lifecycle->Revision() || host.lifecycle->Paused()) {
        m_revision = host.lifecycle->Revision();
        m_last = now;
        m_started = true;
        return 0;
    }
    if (now <= m_last) {
        return 0;
    }
    const double delta = now - m_last;
    m_last = now;
    return delta;
}
CapabilityInfo HeadlessHost::Query(Capability feature) const {
    switch (feature) {
        case Capability::Storage:
            return {Availability::Available, 8};
        case Capability::Workers:
            return {Availability::Available, 0};
        case Capability::Glyph:
            return {Availability::Unavailable, 0};
        default:
            return {};
    }
}
void HeadlessHost::NotifyPause(bool paused) {
    (void)m_lifecycle.SetReason(SuspendReason::HostSuspend, paused, this);
}
LifecycleTransition HeadlessHost::SetSuspendReason(SuspendReason reason, bool active) {
    return m_lifecycle.SetReason(reason, active, this);
}
LifecycleTransition HeadlessHost::SetManualPaused(bool paused) {
    return m_lifecycle.SetManualPaused(paused);
}
Result<Array<uint8_t>> HeadlessHost::ReadFileSync(StringView path) {
    const AllocatorContext alloc = heap.Context();
    Result<Path> canon = Normalize(path, alloc);
    if (!canon) {
        return canon.GetError();
    }
    if (canon.Value().domain == Domain::Asset && canon.Value().name.View() == "res://fixture") {
        const uint8_t contents[] = {1, 2, 3};
        return Copy(alloc, {contents, 3});
    }
    for (size_t i = 0; i < m_files.Size(); ++i) {
        if (m_files[i].name.View() == canon.Value().name.View()) {
            return Copy(alloc, m_files[i].bytes.AsSpan());
        }
    }
    return Fail(ErrorCode::NotFound, "file");
}
Result<void> HeadlessHost::WriteUser(StringView path, Span<const uint8_t> bytes) {
    Result<Path> canon = Normalize(path, heap.Context());
    if (!canon) {
        return canon.GetError();
    }
    if (canon.Value().domain != Domain::User) {
        return Fail(ErrorCode::InvalidArgument, "read-only asset");
    }
    for (size_t i = 0; i < m_files.Size(); ++i) {
        File& file = m_files[i];
        if (file.name.IsEmpty() || file.name.View() == canon.Value().name.View()) {
            Result<Array<uint8_t>> owned = Copy(heap.Context(), bytes);
            if (!owned) {
                return owned.GetError();
            }
            file = {std::move(canon.Value().name), std::move(owned.Value())};
            return {};
        }
    }
    return Fail(ErrorCode::OutOfCapacity, "files");
}
Result<Ticket> HeadlessHost::ReadFileAsync(StringView path, ReadCallback callback) {
    if (m_closed) {
        callback.Reset();
        return Fail(ErrorCode::InvalidState, "host closed");
    }
    if (!callback || !m_owner.world || !m_owner.session) {
        callback.Reset();
        return Fail(ErrorCode::InvalidArgument, "request");
    }
    Result<Path> canon = Normalize(path, heap.Context());
    if (!canon) {
        callback.Reset();
        return canon.GetError();
    }
    for (size_t i = 0; i < m_pending.Size(); ++i) {
        if (!m_pending[i].callback && m_next != UINT64_MAX) {
            Ticket ticket = m_owner;
            ticket.request = ++m_next;
            m_pending[i] = {ticket, std::move(canon.Value().name), std::move(callback)};
            return ticket;
        }
    }
    callback.Reset();
    return Fail(ErrorCode::OutOfCapacity, "reads");
}
bool HeadlessHost::Cancel(Ticket ticket) {
    for (size_t i = 0; i < m_pending.Size(); ++i) {
        if (m_pending[i].callback && m_pending[i].ticket == ticket) {
            Pending retired = std::move(m_pending[i]);
            return true;
        }
    }
    return false;
}
void HeadlessHost::Pump() {
    if (m_pumping) {
        return;
    }
    m_pumping = true;
    const uint64_t end = m_next;
    for (size_t i = 0; i < m_pending.Size(); ++i) {
        if (!m_pending[i].callback || m_pending[i].ticket.request > end) {
            continue;
        }
        Pending read = std::move(m_pending[i]);
        Result<Array<uint8_t>> data = ReadFileSync(read.path.View());
        Ticket expected = m_owner;
        expected.request = read.ticket.request;
        if (!m_closed && read.ticket == expected) {
            read.callback.Invoke(read.ticket, std::move(data));
        } else {
            ++discarded;
        }
    }
    m_pumping = false;
}
void HeadlessHost::BeginShutdown() {
    m_closed = true;
    m_owner = {};
    for (size_t i = 0; i < m_pending.Size(); ++i) {
        if (m_pending[i].callback) {
            Pending retired = std::move(m_pending[i]);
            ++discarded;
        }
    }
}
Result<void> HeadlessHost::Restart(uint64_t session, uint64_t world, uint64_t version) {
    if (m_pumping) {
        return Fail(ErrorCode::InvalidState, "pumping");
    }
    if (!session || !world) {
        return Fail(ErrorCode::InvalidArgument, "owner");
    }
    m_closed = false;
    m_owner = {session, world, 0, version};
    return {};
}
} // namespace nova::pal
