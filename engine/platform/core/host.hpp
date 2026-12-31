#pragma once
#include <foundation.hpp>
#include "display_metrics.hpp"
#include "haptics.hpp"

namespace nova::pal {
enum class Capability { Image, Glyph, Storage, Workers };
enum class Availability { Available, Unsupported, Unavailable };
struct CapabilityInfo {
    Availability status = Availability::Unsupported;
    uint32_t value = 0;
};
struct IClock {
    virtual ~IClock() = default;
    virtual double NowMonotonicSeconds() const = 0;
};
struct ILifecycle {
    virtual ~ILifecycle() = default;
    virtual CapabilityInfo Query(Capability feature) const = 0;
    virtual void PumpControl() = 0;
    virtual bool Paused() const = 0;
    virtual uint64_t Revision() const = 0;
};
struct ISurfaceProvider {
    virtual ~ISurfaceProvider() = default;
    virtual Result<void> RequestImage() = 0;
};
struct IInputBridge {
    virtual ~IInputBridge() = default;
    virtual void ReleaseKeys() = 0;
};
struct IGlyphRasterizer {
    virtual ~IGlyphRasterizer() = default;
    virtual Result<float> MeasureGlyph(uint32_t codepoint) = 0;
};

enum class Domain { Asset, User };
struct Path {
    Domain domain = Domain::Asset;
    String name;
};
[[nodiscard]] Result<Path> Normalize(StringView path, AllocatorContext allocator);
struct IVfs {
    virtual ~IVfs() = default;
    [[nodiscard]] virtual Result<Array<uint8_t>> ReadFileSync(StringView path) = 0;
    [[nodiscard]] virtual Result<void> WriteUser(StringView path, Span<const uint8_t> bytes) = 0;
};

struct Ticket {
    uint64_t session = 0;
    uint64_t world = 0;
    uint64_t request = 0;
    uint64_t version = 0;
    bool operator==(const Ticket&) const = default;
};
using ReadCallback = Callback<void(Ticket, Result<Array<uint8_t>>&&)>;
// Owner-thread API. Accepted reads copy the path, hold the callback until cancellation or Pump,
// and never reenter the caller from ReadFileAsync. The host owns the allocator until drain.
struct IAsyncVFS {
    virtual ~IAsyncVFS() = default;
    [[nodiscard]] virtual Result<Ticket> ReadFileAsync(StringView path, ReadCallback callback) = 0;
    [[nodiscard]] virtual bool Cancel(Ticket ticket) = 0;
    virtual void Pump() = 0;
};
struct PlatformHostServices {
    IClock* clock = nullptr;
    IAllocator* memory = nullptr;
    IVfs* vfs = nullptr;
    IAsyncVFS* io = nullptr;
    ILifecycle* lifecycle = nullptr;
    ISurfaceProvider* surface = nullptr;
    IInputBridge* input = nullptr;
    IGlyphRasterizer* rasterizer = nullptr;
    [[nodiscard]] Result<void> Validate() const;
    [[nodiscard]] Result<void> RequestImage() const;
    [[nodiscard]] Result<void> ValidateCapability(Capability feature) const;
    [[nodiscard]] Result<float> MeasureGlyph(uint32_t codepoint) const;
};

// Independent host blocking reasons merged into a unified lifecycle gate (docs/platform.md §3.1).
// Each host event only sets or clears its own bit; player manual pause is tracked separately.
enum class SuspendReason : uint32_t {
    None = 0u,
    Blur = 1u << 0u,
    Hidden = 1u << 1u,
    PageSuspend = 1u << 2u,
    HostSuspend = 1u << 3u,
    DeviceLost = 1u << 4u,
    SurfaceLost = 1u << 5u,
};

struct LifecycleTransition {
    bool reasonChanged = false;
    bool manualPauseChanged = false;
    bool becameHostBlocked = false;
    bool becameHostUnblocked = false;
    bool effectivePauseChanged = false;
    bool becameRunning = false;
    bool shouldReleaseInput = false;
    bool shouldStopAcquire = false;
    bool deviceRecoveryAborted = false;
    uint64_t revision = 0;
    uint64_t deviceGeneration = 0;
    uint64_t surfaceGeneration = 0;
};

class LifecycleCoordinator {
public:
    // Fallible bridges write releaseResult during ReleaseKeys. The pointer is
    // borrowed for this call only. A failed cancellation keeps the host blocked
    // until a later notification retries it with the same bridge contract.
    [[nodiscard]] LifecycleTransition SetReason(SuspendReason reason, bool active, IInputBridge* input = nullptr,
                                                const Result<void>* releaseResult = nullptr);
    [[nodiscard]] LifecycleTransition SetManualPaused(bool paused);
    [[nodiscard]] uint64_t BeginDeviceRecovery() noexcept;
    [[nodiscard]] bool FailDeviceRecovery(uint64_t candidateGeneration) noexcept;
    [[nodiscard]] LifecycleTransition CompleteDeviceRecovery(uint64_t candidateGeneration, bool redrawVerified = true);
    // Zero arms the gate without a candidate. Nonzero IDs are strictly
    // increasing over this coordinator's lifetime, including failed attempts.
    void BeginAwaitingFirstFrame(uint64_t attemptFrameId = 0) noexcept;
    void InvalidateFirstFrameAttempt() noexcept;
    [[nodiscard]] LifecycleTransition ConfirmFirstFrame(uint64_t attemptFrameId, uint64_t deviceGeneration,
                                                        uint64_t surfaceGeneration) noexcept;
    [[nodiscard]] uint64_t OnSurfaceChanged(IInputBridge* input = nullptr);
    void BumpClockEpoch() noexcept {
        ++m_revision;
    }

    [[nodiscard]] bool HasReason(SuspendReason reason) const noexcept {
        const uint32_t bits = static_cast<uint32_t>(reason);
        return bits != 0u && (m_reasons & bits) == bits;
    }
    [[nodiscard]] uint32_t ActiveReasons() const noexcept {
        return m_reasons;
    }
    [[nodiscard]] bool HostBlocked() const noexcept {
        return m_reasons != 0u || m_inputReleasePending;
    }
    [[nodiscard]] bool InputReleasePending() const noexcept {
        return m_inputReleasePending;
    }
    [[nodiscard]] bool ManualPaused() const noexcept {
        return m_manualPaused;
    }
    [[nodiscard]] bool Paused() const noexcept {
        // A pending redraw can acquire a surface, but the kernel must not
        // advance or admit new interaction before it is confirmed.
        return HostBlocked() || m_manualPaused || m_awaitingFirstFrame;
    }
    [[nodiscard]] bool SurfaceAvailable() const noexcept {
        return !HasReason(SuspendReason::SurfaceLost) && !HasReason(SuspendReason::DeviceLost);
    }
    [[nodiscard]] bool CanAcquireSurface() const noexcept {
        return SurfaceAvailable();
    }
    [[nodiscard]] bool CanAcceptGameplayInput() const noexcept {
        return !Paused();
    }
    [[nodiscard]] bool CanAcceptUiInput() const noexcept {
        return !HostBlocked() && !m_awaitingFirstFrame;
    }
    [[nodiscard]] bool IsAwaitingFirstFrame() const noexcept {
        return m_awaitingFirstFrame;
    }
    [[nodiscard]] uint64_t PendingFirstFrameId() const noexcept {
        return m_pendingFirstFrameId;
    }
    [[nodiscard]] bool CanStepSimulation() const noexcept {
        return !Paused();
    }
    [[nodiscard]] bool DeviceRecoveryInProgress() const noexcept {
        return m_deviceRecoveryInProgress;
    }
    [[nodiscard]] uint64_t Revision() const noexcept {
        return m_revision;
    }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept {
        return m_deviceGeneration;
    }
    [[nodiscard]] uint64_t SurfaceGeneration() const noexcept {
        return m_surfaceGeneration;
    }
    [[nodiscard]] uint64_t HostSuspendTransitions() const noexcept {
        return m_hostSuspendTransitions;
    }
    [[nodiscard]] uint64_t HostResumeTransitions() const noexcept {
        return m_hostResumeTransitions;
    }
    [[nodiscard]] uint64_t InputReleaseTransitions() const noexcept {
        return m_inputReleaseTransitions;
    }

private:
    uint32_t m_reasons = 0u;
    bool m_manualPaused = false;
    bool m_inputReleasePending = false;
    bool m_deviceRecoveryInProgress = false;
    bool m_awaitingFirstFrame = false;
    uint64_t m_pendingFirstFrameId = 0;
    uint64_t m_lastFirstFrameAttempt = 0;
    uint64_t m_revision = 0;
    uint64_t m_deviceGeneration = 0;
    uint64_t m_surfaceGeneration = 0;
    uint64_t m_hostSuspendTransitions = 0;
    uint64_t m_hostResumeTransitions = 0;
    uint64_t m_inputReleaseTransitions = 0;
};

// Synchronizes PAL haptics mute state directly from LifecycleCoordinator so FocusLost (Blur),
// Paused (manual pause), Occluded (Hidden), and Background (PageSuspend/HostSuspend/DeviceLost/SurfaceLost)
// atomically mute and cancel active gamepad rumble.
inline void SyncHapticsWithLifecycle(PalHapticsController& haptics, const LifecycleCoordinator& lifecycle) noexcept {
    const bool focusLost = lifecycle.HasReason(SuspendReason::Blur);
    const bool paused = lifecycle.ManualPaused();
    const bool occluded = lifecycle.HasReason(SuspendReason::Hidden);
    const bool background =
        lifecycle.HasReason(SuspendReason::PageSuspend) || lifecycle.HasReason(SuspendReason::HostSuspend) ||
        lifecycle.HasReason(SuspendReason::DeviceLost) || lifecycle.HasReason(SuspendReason::SurfaceLost);
    haptics.SyncSuspendState(focusLost, paused, occluded, background);
}

static constexpr size_t kAsyncReadSlots = 8u;

enum class AsyncSlotState : uint8_t {
    Free = 0,
    InFlight,
    Ready,
    Retired,
};

struct AsyncReadConfig {
    uint64_t maxInFlightBytes = 0;
    uint64_t maxPumpDeliveryBytes = 0;
    uint64_t initialRequestSequence = 0;
};

struct AsyncReadMetrics {
    uint64_t activeSlots = 0;
    uint64_t retiredSlots = 0;
    uint64_t inFlightProducers = 0;
    uint64_t reservedBytes = 0;
    uint64_t peakActiveSlots = 0;
    uint64_t peakOccupiedSlots = 0;
    uint64_t peakInFlightBytes = 0;
    uint64_t acceptedCount = 0;
    uint64_t deliveredCount = 0;
    uint64_t canceledCount = 0;
    uint64_t discardedCount = 0;
    uint64_t lateRetiredDrops = 0;
    uint64_t duplicateDrops = 0;
    uint64_t rejectedCapacity = 0;
    uint64_t rejectedClosed = 0;
    uint64_t rejectedInvalid = 0;
    uint64_t copiedBytes = 0;
    uint64_t pumpCalls = 0;
};

// Owner-thread 8-slot async VFS queue enforcing Free -> InFlight -> Ready -> Retired lifecycle,
// full 4-field Ticket checks, byte-budget reservation, non-reentrant Pump(), and safe drain/restart.
class AsyncReadQueue final : public IAsyncVFS {
public:
    explicit AsyncReadQueue(AllocatorContext allocator, AsyncReadConfig config = {});
    ~AsyncReadQueue() override;
    AsyncReadQueue(const AsyncReadQueue&) = delete;
    AsyncReadQueue& operator=(const AsyncReadQueue&) = delete;

    [[nodiscard]] Result<Ticket> Submit(StringView path, uint64_t declaredBytes, ReadCallback callback);
    [[nodiscard]] Result<Ticket> ReadFileAsync(StringView path, ReadCallback callback) override;
    [[nodiscard]] bool CancelRequest(Ticket ticket, bool producerAborted = false);
    [[nodiscard]] bool Cancel(Ticket ticket) override;
    [[nodiscard]] bool CompleteFromProducer(Ticket ticket, Result<Array<uint8_t>>&& payload);
    [[nodiscard]] bool ReleaseRetiredProducer(Ticket ticket);
    void Pump() override;

    void SetOwner(uint64_t session, uint64_t world, uint64_t version, bool retireExisting = true);
    void BeginShutdown();
    [[nodiscard]] Result<void> Restart(uint64_t session, uint64_t world, uint64_t version);

    [[nodiscard]] bool IsClosed() const noexcept {
        return m_closed;
    }
    [[nodiscard]] bool IsDrained() const noexcept {
        return m_metrics.activeSlots == 0 && m_metrics.retiredSlots == 0 && m_metrics.inFlightProducers == 0 &&
               m_metrics.reservedBytes == 0;
    }
    [[nodiscard]] Ticket Owner() const noexcept {
        return m_owner;
    }
    [[nodiscard]] uint64_t NextRequestSequence() const noexcept {
        return m_next;
    }
    [[nodiscard]] AsyncSlotState SlotState(size_t index) const noexcept;
    [[nodiscard]] Ticket SlotTicket(size_t index) const noexcept;
    [[nodiscard]] StringView SlotPath(size_t index) const noexcept;
    [[nodiscard]] bool TryGetInFlightPath(Ticket ticket, StringView& outPath) const noexcept;
    [[nodiscard]] bool IsInFlight(Ticket ticket) const noexcept;
    [[nodiscard]] Result<void> ValidateProducerTicket(Ticket ticket, uint64_t payloadBytes) const noexcept;
    [[nodiscard]] const AsyncReadMetrics& Metrics() const noexcept {
        return m_metrics;
    }

private:
    struct Slot {
        AsyncSlotState state = AsyncSlotState::Free;
        bool producerActive = false;
        bool resultOk = false;
        Ticket ticket{};
        uint64_t declaredBytes = 0;
        uint64_t reservedBytes = 0;
        String path;
        ReadCallback callback;
        Error resultError{};
        Array<uint8_t> resultBytes;
    };

    void RetireAllActive();
    void ClearSlotToFree(Slot& slot) noexcept;
    [[nodiscard]] bool MatchesOwner(const Ticket& ticket) const noexcept;
    void UpdatePeaks() noexcept;

    AllocatorContext m_allocator{};
    AsyncReadConfig m_config{};
    FixedArray<Slot, kAsyncReadSlots> m_slots;
    Ticket m_owner{1, 1, 0, 1};
    uint64_t m_next = 0;
    bool m_closed = false;
    bool m_pumping = false;
    bool m_budgetDeferred = false;
    uint8_t m_pumpStart = 0;
    AsyncReadMetrics m_metrics{};
};

class FrameClock {
public:
    // Negative jumps preserve the high-water mark. A lifecycle transition starts a new epoch.
    double Sample(const PlatformHostServices& host);

private:
    double m_last = 0;
    uint64_t m_revision = 0;
    bool m_started = false;
};

// One in-memory user mount per host. No filesystem aliases or implicit network access.
class HeadlessHost final : public IClock, public IVfs, public IAsyncVFS, public ILifecycle, public IInputBridge {
public:
    PlatformHostServices Services() {
        return {this, &heap, this, this, this, nullptr, this, nullptr};
    }
    double NowMonotonicSeconds() const override {
        return now;
    }
    CapabilityInfo Query(Capability feature) const override;
    void PumpControl() override {
        ++pumps;
    }
    bool Paused() const override {
        return m_lifecycle.Paused();
    }
    uint64_t Revision() const override {
        return m_lifecycle.Revision();
    }
    void NotifyPause(bool paused);
    LifecycleTransition SetSuspendReason(SuspendReason reason, bool active);
    LifecycleTransition SetManualPaused(bool paused);
    [[nodiscard]] const LifecycleCoordinator& Lifecycle() const noexcept {
        return m_lifecycle;
    }
    [[nodiscard]] LifecycleCoordinator& Lifecycle() noexcept {
        return m_lifecycle;
    }
    void ReleaseKeys() override {
        ++releases;
    }
    Result<Array<uint8_t>> ReadFileSync(StringView path) override;
    Result<void> WriteUser(StringView path, Span<const uint8_t> bytes) override;
    Result<Ticket> ReadFileAsync(StringView path, ReadCallback callback) override;
    bool Cancel(Ticket ticket) override;
    void Pump() override;
    void BeginShutdown();
    [[nodiscard]] Result<void> Restart(uint64_t session, uint64_t world, uint64_t version);
    void SetOwner(uint64_t session, uint64_t world, uint64_t version) {
        m_owner = {session, world, 0, version};
    }
    HeapAllocator heap;
    double now = 0;
    uint64_t pumps = 0;
    uint64_t releases = 0;
    uint64_t discarded = 0;

private:
    struct File {
        String name;
        Array<uint8_t> bytes;
    };
    struct Pending {
        Ticket ticket{};
        String path;
        ReadCallback callback;
    };
    FixedArray<File, 8> m_files;
    FixedArray<Pending, 8> m_pending;
    LifecycleCoordinator m_lifecycle;
    Ticket m_owner{1, 1, 0, 1};
    uint64_t m_next = 0;
    bool m_closed = false;
    bool m_pumping = false;
};
} // namespace nova::pal
