#pragma once

// P01 Presentation Common Protocol - Async Tickets, Receipts & First-Error Latch.
//
// Freezes error codes (aligned 1:1 with nova::ErrorCode), first-error latch
// semantics, async request tickets, and command receipts (RFC-0016 §4,
// script-bridge.md §2/§4, components.md §09). Zero STL (ADR-0012).

#include "identity.hpp"

namespace nova::presentation::contract {

// ============================================================================
// Frozen Wire Error Codes (Values aligned 1:1 with nova::ErrorCode 0..28)
// ============================================================================

enum class ContractError : uint16_t {
    Ok = 0u,
    InvalidArgument = 1u,
    NotFound = 2u,
    AlreadyExists = 3u,
    OutOfCapacity = 4u,
    CyclicDependency = 5u,
    MissingDependency = 6u,
    InvalidHandle = 7u,
    InvalidState = 8u,
    VersionMismatch = 9u,
    CompileFailed = 10u,
    IOError = 11u,
    UnsupportedPlatform = 12u,
    DeviceLost = 13u,
    SurfaceLost = 14u,
    InternalError = 15u,
    Canceled = 16u,
    QuotaExceeded = 17u,
    IncompatibleContent = 18u,
    OutOfMemory = 19u,
    SizeOverflow = 20u,
    InvalidAlignment = 21u,
    CrossContext = 22u,
    DuplicateKey = 23u,
    InvalidEncoding = 24u,
    Overflow = 25u,
    SingularMatrix = 26u,
    StaleLease = 27u,
    BufferTooSmall = 28u,
};

enum class ErrorStage : uint8_t {
    None = 0u,
    WireDecode = 1u,
    CatalogEnvelope = 2u,
    CatalogGraph = 3u,
    PayloadDecode = 4u,
    SemanticValidate = 5u,
    BatchEncode = 6u,
    FixedStepPreflight = 7u,
    FixedStepCommit = 8u,
    PresentationAcquire = 9u,
    PresentationAdvance = 10u,
    RenderExtract = 11u,
    DeviceSubmit = 12u,
    AsyncCompletion = 13u,
    HotReload = 14u,
};

// ============================================================================
// First-Error Record & Immutable First-Error Latch (script-bridge.md §4)
// ============================================================================

struct FirstError {
    ContractError code = ContractError::Ok;
    ErrorStage stage = ErrorStage::None;
    uint8_t hasError = 0u; // Strictly 0 or 1
    uint32_t opIndex = 0u; // 1-based operation ordinal in batch (0 if not op-scoped)
    uint32_t recordIndex = UINT32_MAX;
    uint32_t byteOffset = 0u;
    uint64_t assetGuid = 0u;
    uint64_t fieldId = 0u;
    uint32_t requiredCapacity = 0u;
    uint32_t availableCapacity = 0u;

    [[nodiscard]] constexpr bool IsOk() const noexcept { return hasError == 0u && code == ContractError::Ok; }
    [[nodiscard]] constexpr bool HasError() const noexcept { return hasError != 0u || code != ContractError::Ok; }

    [[nodiscard]] static constexpr FirstError Make(ContractError errCode,
                                                   ErrorStage errStage,
                                                   uint32_t errOpIndex = 0u,
                                                   uint32_t errRecordIndex = UINT32_MAX,
                                                   uint32_t errByteOffset = 0u,
                                                   uint64_t errAssetGuid = 0u,
                                                   uint64_t errFieldId = 0u,
                                                   uint32_t required = 0u,
                                                   uint32_t available = 0u) noexcept {
        FirstError out{};
        out.code = errCode;
        out.stage = errStage;
        out.hasError = (errCode != ContractError::Ok) ? 1u : 0u;
        out.opIndex = errOpIndex;
        out.recordIndex = errRecordIndex;
        out.byteOffset = errByteOffset;
        out.assetGuid = errAssetGuid;
        out.fieldId = errFieldId;
        out.requiredCapacity = required;
        out.availableCapacity = available;
        return out;
    }

    [[nodiscard]] constexpr bool operator==(const FirstError& other) const noexcept = default;
};

static_assert(sizeof(FirstError) == 40u);
static_assert(alignof(FirstError) == 8u);
static_assert(offsetof(FirstError, code) == 0u);
static_assert(offsetof(FirstError, stage) == 2u);
static_assert(offsetof(FirstError, hasError) == 3u);
static_assert(offsetof(FirstError, opIndex) == 4u);
static_assert(offsetof(FirstError, recordIndex) == 8u);
static_assert(offsetof(FirstError, byteOffset) == 12u);
static_assert(offsetof(FirstError, assetGuid) == 16u);
static_assert(offsetof(FirstError, fieldId) == 24u);
static_assert(offsetof(FirstError, requiredCapacity) == 32u);
static_assert(offsetof(FirstError, availableCapacity) == 36u);
static_assert(std::is_trivially_copyable_v<FirstError>);
static_assert(std::is_standard_layout_v<FirstError>);
static_assert(FirstError{}.IsOk() && !FirstError{}.HasError());
static_assert(FirstError{}.recordIndex == UINT32_MAX);

// Enforces script-bridge.md §4: once the first error is latched, subsequent
// errors (such as tail capacity overflow) MUST NOT overwrite it.
class FirstErrorLatch {
public:
    constexpr void Reset() noexcept { m_first = FirstError{}; }

    // Returns true if this call latched the first error; false if an error was already latched or err is Ok.
    constexpr bool TryLatch(const FirstError& err) noexcept {
        if (!err.HasError() || m_first.HasError()) {
            return false;
        }
        m_first = err;
        m_first.hasError = 1u;
        return true;
    }

    [[nodiscard]] constexpr bool HasError() const noexcept { return m_first.HasError(); }
    [[nodiscard]] constexpr const FirstError& First() const noexcept { return m_first; }

private:
    FirstError m_first{};
};

// ============================================================================
// Execution Context Identity, Async Ticket & Command Receipt
// ============================================================================

enum class RequestDomain : uint8_t {
    FixedStep = 0u,
    PresentationVisual = 1u,
    UiIndependent = 2u,
    AssetAsync = 3u,
    ReadbackAsync = 4u,
};

struct ExecutionContextIdentity {
    uint64_t session = 0u;
    WorldKey world{};
    uint32_t programVersion = 0u;
    uint32_t reserved = 0u;
    uint64_t catalogVersion = 0u;
    uint64_t leaseVersion = 0u;
    uint64_t deviceGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0u && world.IsValid() && programVersion != 0u && reserved == 0u;
    }
    [[nodiscard]] constexpr bool operator==(const ExecutionContextIdentity& other) const noexcept = default;
};

static_assert(sizeof(ExecutionContextIdentity) == 48u);
static_assert(alignof(ExecutionContextIdentity) == 8u);
static_assert(offsetof(ExecutionContextIdentity, session) == 0u);
static_assert(offsetof(ExecutionContextIdentity, world) == 8u);
static_assert(offsetof(ExecutionContextIdentity, programVersion) == 16u);
static_assert(offsetof(ExecutionContextIdentity, reserved) == 20u);
static_assert(offsetof(ExecutionContextIdentity, catalogVersion) == 24u);
static_assert(offsetof(ExecutionContextIdentity, leaseVersion) == 32u);
static_assert(offsetof(ExecutionContextIdentity, deviceGeneration) == 40u);
static_assert(std::is_trivially_copyable_v<ExecutionContextIdentity>);
static_assert(std::is_standard_layout_v<ExecutionContextIdentity>);
static_assert(!ExecutionContextIdentity{}.IsValid());

// Async request ticket (RFC-0016 §4, script-bridge.md §2, components.md §09).
// requestId is monotonically allocated per domain and never wraps or reuses.
struct AsyncTicket {
    uint64_t requestId = 0u;
    uint64_t session = 0u;
    WorldKey world{};
    uint32_t programVersion = 0u;
    uint32_t targetSlot = UINT32_MAX;
    uint32_t targetGeneration = 0u;
    RequestDomain domain = RequestDomain::FixedStep;
    uint8_t flags = 0u; // bit 0: requiresDeviceGen, bit 1: canceled
    uint16_t reserved = 0u;
    uint64_t sourceAssetVersion = 0u;
    uint64_t targetLeaseVersion = 0u;
    uint64_t deviceGeneration = 0u;

    static constexpr uint8_t kFlagRequiresDeviceGen = 0x01u;
    static constexpr uint8_t kFlagCanceled = 0x02u;
    static constexpr uint8_t kKnownFlagsMask = kFlagRequiresDeviceGen | kFlagCanceled;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        if (requestId == 0u || session == 0u || !world.IsValid() || programVersion == 0u || reserved != 0u) {
            return false;
        }
        if (static_cast<uint8_t>(domain) > static_cast<uint8_t>(RequestDomain::ReadbackAsync)) {
            return false;
        }
        if ((flags & static_cast<uint8_t>(~kKnownFlagsMask)) != 0u) {
            return false;
        }
        if (targetSlot != UINT32_MAX && targetGeneration == 0u) {
            return false;
        }
        if ((flags & kFlagRequiresDeviceGen) != 0u && deviceGeneration == 0u) {
            return false;
        }
        return true;
    }

    [[nodiscard]] constexpr bool IsCanceled() const noexcept { return (flags & kFlagCanceled) != 0u; }

    [[nodiscard]] constexpr ContractError ValidateAgainst(const ExecutionContextIdentity& live,
                                                          uint32_t expectedTargetSlot,
                                                          uint32_t expectedTargetGen,
                                                          uint64_t expectedSourceAssetVersion) const noexcept {
        if (!IsValid()) {
            return ContractError::InvalidHandle;
        }
        if (IsCanceled()) {
            return ContractError::Canceled;
        }
        if (session != live.session || world != live.world) {
            return ContractError::CrossContext;
        }
        if (programVersion != live.programVersion) {
            return ContractError::VersionMismatch;
        }
        if (targetLeaseVersion != 0u && targetLeaseVersion != live.leaseVersion) {
            return ContractError::StaleLease;
        }
        if (sourceAssetVersion != 0u && expectedSourceAssetVersion != 0u &&
            sourceAssetVersion != expectedSourceAssetVersion) {
            return ContractError::StaleLease;
        }
        if (expectedTargetSlot != UINT32_MAX &&
            (targetSlot != expectedTargetSlot || targetGeneration != expectedTargetGen)) {
            return ContractError::StaleLease;
        }
        if (((flags & kFlagRequiresDeviceGen) != 0u || deviceGeneration != 0u) &&
            deviceGeneration != live.deviceGeneration) {
            return ContractError::DeviceLost;
        }
        return ContractError::Ok;
    }

    [[nodiscard]] constexpr bool operator==(const AsyncTicket& other) const noexcept = default;
};

static_assert(sizeof(AsyncTicket) == 64u);
static_assert(alignof(AsyncTicket) == 8u);
static_assert(offsetof(AsyncTicket, requestId) == 0u);
static_assert(offsetof(AsyncTicket, session) == 8u);
static_assert(offsetof(AsyncTicket, world) == 16u);
static_assert(offsetof(AsyncTicket, programVersion) == 24u);
static_assert(offsetof(AsyncTicket, targetSlot) == 28u);
static_assert(offsetof(AsyncTicket, targetGeneration) == 32u);
static_assert(offsetof(AsyncTicket, domain) == 36u);
static_assert(offsetof(AsyncTicket, flags) == 37u);
static_assert(offsetof(AsyncTicket, reserved) == 38u);
static_assert(offsetof(AsyncTicket, sourceAssetVersion) == 40u);
static_assert(offsetof(AsyncTicket, targetLeaseVersion) == 48u);
static_assert(offsetof(AsyncTicket, deviceGeneration) == 56u);
static_assert(std::is_trivially_copyable_v<AsyncTicket>);
static_assert(std::is_standard_layout_v<AsyncTicket>);
static_assert(!AsyncTicket{}.IsValid());
static_assert(AsyncTicket{}.targetSlot == UINT32_MAX);

// Monotonic per-domain request sequence allocator that never wraps or reuses.
class MonotonicRequestAllocator {
public:
    explicit constexpr MonotonicRequestAllocator(uint64_t startAfter = 0u) noexcept : m_last(startAfter) {}

    [[nodiscard]] constexpr bool Next(uint64_t& outRequestId) noexcept {
        if (m_last == UINT64_MAX) {
            return false;
        }
        ++m_last;
        outRequestId = m_last;
        return true;
    }

    [[nodiscard]] constexpr uint64_t LastIssued() const noexcept { return m_last; }

private:
    uint64_t m_last = 0u;
};

enum class ReceiptStatus : uint8_t {
    None = 0u,
    Staged = 1u,
    PendingResources = 2u,
    Ready = 3u,
    Failed = 4u,
    Canceled = 5u,
    Stale = 6u,
    Published = 7u,
};

// Command/request receipt (script-bridge.md §2).
// resultHandle is valid ONLY when status is Ready or Published.
struct CommandReceipt {
    uint64_t requestId = 0u;
    uint64_t session = 0u;
    WorldKey world{};
    uint32_t programVersion = 0u;
    uint32_t opOrdinal = 0u;
    ReceiptStatus status = ReceiptStatus::None;
    RequestDomain domain = RequestDomain::FixedStep;
    ContractError errorCode = ContractError::Ok;
    uint32_t requiredCapacity = 0u;
    uint32_t availableCapacity = 0u;
    uint32_t reserved = 0u;
    uint64_t leaseVersion = 0u;
    PresentationHandle resultHandle{};

    [[nodiscard]] constexpr bool HasLiveResultHandle() const noexcept {
        return (status == ReceiptStatus::Ready || status == ReceiptStatus::Published) && resultHandle.IsValid();
    }

    [[nodiscard]] constexpr bool IsTerminal() const noexcept {
        return status == ReceiptStatus::Ready || status == ReceiptStatus::Published ||
               status == ReceiptStatus::Failed || status == ReceiptStatus::Canceled || status == ReceiptStatus::Stale;
    }

    [[nodiscard]] constexpr bool IsConsistent() const noexcept {
        if (reserved != 0u) {
            return false;
        }
        if (static_cast<uint8_t>(status) > static_cast<uint8_t>(ReceiptStatus::Published)) {
            return false;
        }
        if (static_cast<uint8_t>(domain) > static_cast<uint8_t>(RequestDomain::ReadbackAsync)) {
            return false;
        }
        if (status == ReceiptStatus::None) {
            return requestId == 0u && !resultHandle.IsValid();
        }
        if (requestId == 0u || session == 0u || !world.IsValid()) {
            return false;
        }
        if (status == ReceiptStatus::Staged || status == ReceiptStatus::PendingResources ||
            status == ReceiptStatus::Failed || status == ReceiptStatus::Canceled || status == ReceiptStatus::Stale) {
            // Staged/pending/failed/canceled/stale receipts MUST NOT expose a live handle.
            if (resultHandle.IsValid()) {
                return false;
            }
        }
        if (status == ReceiptStatus::Failed && errorCode == ContractError::Ok) {
            return false;
        }
        if (status == ReceiptStatus::Ready || status == ReceiptStatus::Published) {
            if (errorCode != ContractError::Ok) {
                return false;
            }
            if (resultHandle.IsValid() && !resultHandle.MatchesSessionAndWorld(session, world)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator==(const CommandReceipt& other) const noexcept = default;
};

static_assert(sizeof(CommandReceipt) == 88u);
static_assert(alignof(CommandReceipt) == 8u);
static_assert(offsetof(CommandReceipt, requestId) == 0u);
static_assert(offsetof(CommandReceipt, session) == 8u);
static_assert(offsetof(CommandReceipt, world) == 16u);
static_assert(offsetof(CommandReceipt, programVersion) == 24u);
static_assert(offsetof(CommandReceipt, opOrdinal) == 28u);
static_assert(offsetof(CommandReceipt, status) == 32u);
static_assert(offsetof(CommandReceipt, domain) == 33u);
static_assert(offsetof(CommandReceipt, errorCode) == 34u);
static_assert(offsetof(CommandReceipt, requiredCapacity) == 36u);
static_assert(offsetof(CommandReceipt, availableCapacity) == 40u);
static_assert(offsetof(CommandReceipt, reserved) == 44u);
static_assert(offsetof(CommandReceipt, leaseVersion) == 48u);
static_assert(offsetof(CommandReceipt, resultHandle) == 56u);
static_assert(std::is_trivially_copyable_v<CommandReceipt>);
static_assert(std::is_standard_layout_v<CommandReceipt>);
static_assert(CommandReceipt{}.IsConsistent() && !CommandReceipt{}.HasLiveResultHandle() &&
              !CommandReceipt{}.IsTerminal());

} // namespace nova::presentation::contract
