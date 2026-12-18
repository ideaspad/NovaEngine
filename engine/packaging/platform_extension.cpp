#include "platform_extension.hpp"

#include <string.h>

namespace nova::ext {

void PlatformExtensionHost::Initialize(uint32_t targetMask, bool allowMock) noexcept {
    ShutdownAll();
    m_targetMask = targetMask;
    m_allowMock = allowMock;
    m_sessionGeneration = 1;
    m_nextRequestId = 1;
    m_requestCount = 0;
    m_appliedTransactionCount = 0;
    m_appliedCallbacks = 0;
    m_staleCallbacksRejected = 0;
    m_duplicateRequestsIgnored = 0;
    m_duplicateTransactionsIgnored = 0;
    m_canceledOrTimedOutRejected = 0;
    for (size_t i = 0; i < kMaxPendingRequests; ++i) {
        m_requests[i] = PendingRequestSlot{};
    }
    for (size_t i = 0; i < kMaxAppliedTransactions; ++i) {
        m_appliedTransactions[i] = 0;
    }
}

void PlatformExtensionHost::ShutdownAll() noexcept {
    for (size_t i = m_extensionCount; i > 0; --i) {
        if (m_extensions[i - 1] != nullptr) {
            m_extensions[i - 1]->Shutdown();
        }
        m_extensions[i - 1] = nullptr;
        m_descriptors[i - 1] = ExtensionDescriptor{};
    }
    m_extensionCount = 0;
}

uint64_t PlatformExtensionHost::AdvanceSession() noexcept {
    ++m_sessionGeneration;
    return m_sessionGeneration;
}

ErrorCode PlatformExtensionHost::RegisterExtension(IPlatformExtension* extension) noexcept {
    if (extension == nullptr) {
        return ErrorCode::InvalidArgument;
    }
    if (m_extensionCount >= kMaxPlatformExtensions) {
        return ErrorCode::OutOfCapacity;
    }
    const ExtensionDescriptor desc = extension->Describe();
    if (desc.id.IsEmpty()) {
        return ErrorCode::InvalidArgument;
    }
    if (desc.abiVersion != kPlatformExtensionAbiVersion) {
        return ErrorCode::VersionMismatch;
    }
    if ((desc.targetMask & m_targetMask) == 0) {
        return ErrorCode::UnsupportedPlatform;
    }
    // Production/release host with allowMock=false MUST reject Mock providers!
    if (desc.isMock && !m_allowMock) {
        return ErrorCode::IncompatibleContent;
    }
    for (size_t i = 0; i < m_extensionCount; ++i) {
        if (m_descriptors[i].id.Equals(desc.id)) {
            return ErrorCode::DuplicateKey;
        }
    }
    ExtensionContext ctx{};
    ctx.sessionGeneration = m_sessionGeneration;
    ctx.targetMask = m_targetMask;
    ctx.allowMock = m_allowMock;
    const Result<void> initRes = extension->Init(ctx);
    if (initRes.IsErr()) {
        return initRes.Code();
    }
    m_extensions[m_extensionCount] = extension;
    m_descriptors[m_extensionCount] = desc;
    ++m_extensionCount;
    return ErrorCode::Ok;
}

void PlatformExtensionHost::BroadcastLifecycle(LifecycleEvent ev) noexcept {
    for (size_t i = 0; i < m_extensionCount; ++i) {
        if (m_extensions[i] != nullptr) {
            m_extensions[i]->OnLifecycle(ev);
        }
    }
}

bool PlatformExtensionHost::HasCapability(uint64_t capabilityBit) const noexcept {
    if (capabilityBit == 0) {
        return false;
    }
    for (size_t i = 0; i < m_extensionCount; ++i) {
        if ((m_descriptors[i].capabilities & capabilityBit) == capabilityBit) {
            return true;
        }
    }
    return false;
}

bool PlatformExtensionHost::HasMockExtension() const noexcept {
    for (size_t i = 0; i < m_extensionCount; ++i) {
        if (m_descriptors[i].isMock) {
            return true;
        }
    }
    return false;
}

Result<ExtensionRequest> PlatformExtensionHost::BeginRequest(uint64_t capabilityBit, uint32_t timeoutMs) noexcept {
    if (capabilityBit == 0) {
        return Result<ExtensionRequest>::Failure(Error{ErrorCode::InvalidArgument, "ext", "empty capability", 0});
    }
    if (!HasCapability(capabilityBit)) {
        return Result<ExtensionRequest>::Failure(
            Error{ErrorCode::UnsupportedPlatform, "ext", "no provider registered for capability", 0});
    }
    if (m_requestCount >= kMaxPendingRequests) {
        return Result<ExtensionRequest>::Failure(Error{ErrorCode::OutOfCapacity, "ext", "request table full", 0});
    }
    PendingRequestSlot& slot = m_requests[m_requestCount++];
    slot = PendingRequestSlot{};
    slot.request.requestId = m_nextRequestId++;
    slot.request.sessionGeneration = m_sessionGeneration;
    slot.request.capabilityBit = capabilityBit;
    slot.request.timeoutMs = timeoutMs;
    slot.active = true;
    return Result<ExtensionRequest>::Success(slot.request);
}

ErrorCode PlatformExtensionHost::CancelRequest(uint64_t requestId) noexcept {
    for (size_t i = 0; i < m_requestCount; ++i) {
        if (m_requests[i].active && m_requests[i].request.requestId == requestId) {
            if (m_requests[i].completed) {
                return ErrorCode::InvalidState;
            }
            m_requests[i].canceled = true;
            return ErrorCode::Ok;
        }
    }
    return ErrorCode::NotFound;
}

ErrorCode PlatformExtensionHost::ExpireRequest(uint64_t requestId) noexcept {
    for (size_t i = 0; i < m_requestCount; ++i) {
        if (m_requests[i].active && m_requests[i].request.requestId == requestId) {
            if (m_requests[i].completed) {
                return ErrorCode::InvalidState;
            }
            m_requests[i].timedOut = true;
            return ErrorCode::Ok;
        }
    }
    return ErrorCode::NotFound;
}

bool PlatformExtensionHost::HasAppliedTransaction(uint64_t transactionId) const noexcept {
    if (transactionId == 0) {
        return false;
    }
    for (size_t i = 0; i < m_appliedTransactionCount; ++i) {
        if (m_appliedTransactions[i] == transactionId) {
            return true;
        }
    }
    return false;
}

bool PlatformExtensionHost::RecordAppliedTransaction(uint64_t transactionId) noexcept {
    if (transactionId == 0) {
        return true;
    }
    if (HasAppliedTransaction(transactionId)) {
        return false;
    }
    if (m_appliedTransactionCount >= kMaxAppliedTransactions) {
        return false;
    }
    m_appliedTransactions[m_appliedTransactionCount++] = transactionId;
    return true;
}

CallbackDispatchStatus PlatformExtensionHost::DeliverCallback(const ExtensionCallbackEnvelope& envelope) noexcept {
    // 1. Session generation guard: reject callbacks from stale/reset sessions.
    if (envelope.sessionGeneration != m_sessionGeneration) {
        ++m_staleCallbacksRejected;
        return CallbackDispatchStatus::RejectedStaleSession;
    }

    // 2. Locate pending request.
    PendingRequestSlot* target = nullptr;
    for (size_t i = 0; i < m_requestCount; ++i) {
        if (m_requests[i].active && m_requests[i].request.requestId == envelope.requestId) {
            target = &m_requests[i];
            break;
        }
    }
    if (target == nullptr) {
        return CallbackDispatchStatus::UnknownRequest;
    }
    if (target->request.sessionGeneration != m_sessionGeneration) {
        ++m_staleCallbacksRejected;
        return CallbackDispatchStatus::RejectedStaleSession;
    }
    if (target->canceled) {
        ++m_canceledOrTimedOutRejected;
        return CallbackDispatchStatus::RejectedCanceled;
    }
    if (target->timedOut) {
        ++m_canceledOrTimedOutRejected;
        return CallbackDispatchStatus::RejectedTimedOut;
    }

    // 3. Single-completion guard: duplicate callback for an already completed request MUST NOT apply twice.
    if (target->completed) {
        ++m_duplicateRequestsIgnored;
        return CallbackDispatchStatus::DuplicateRequestIgnored;
    }

    // 4. Idempotent transaction ledger: duplicate transactionId (e.g., IAP receipt replay) MUST NOT apply twice.
    if (envelope.transactionId != 0 && HasAppliedTransaction(envelope.transactionId)) {
        target->completed = true;
        ++m_duplicateTransactionsIgnored;
        return CallbackDispatchStatus::DuplicateTransactionIgnored;
    }

    if (envelope.transactionId != 0) {
        if (!RecordAppliedTransaction(envelope.transactionId)) {
            return CallbackDispatchStatus::RejectedLedgerFull;
        }
    }
    target->completed = true;
    ++m_appliedCallbacks;
    return CallbackDispatchStatus::Applied;
}

ExtensionHostReport PlatformExtensionHost::BuildReport() const noexcept {
    ExtensionHostReport report{};
    report.activeSessionGeneration = m_sessionGeneration;
    report.registeredExtensionCount = static_cast<uint32_t>(m_extensionCount);
    report.hasMockExtension = HasMockExtension();
    report.appliedCallbacks = m_appliedCallbacks;
    report.staleCallbacksRejected = m_staleCallbacksRejected;
    report.duplicateRequestsIgnored = m_duplicateRequestsIgnored;
    report.duplicateTransactionsIgnored = m_duplicateTransactionsIgnored;
    report.canceledOrTimedOutRejected = m_canceledOrTimedOutRejected;
    return report;
}

ExtensionDescriptor MockPlatformSdkExtension::Describe() const {
    ExtensionDescriptor desc{};
    desc.id = "mock_platform_sdk";
    desc.abiVersion = kPlatformExtensionAbiVersion;
    desc.targetMask = kTargetMaskAll;
    desc.capabilities = m_capabilities;
    desc.privacyManifestPath = "plugins/platform_sdk/mock/privacy-manifest.json";
    desc.isMock = true;
    return desc;
}

Result<void> MockPlatformSdkExtension::Init(const ExtensionContext& ctx) {
    if (!ctx.allowMock) {
        return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, "mock_sdk", "mock forbidden", 0});
    }
    m_initialized = true;
    return Result<void>::Success();
}

void MockPlatformSdkExtension::OnLifecycle(LifecycleEvent /*ev*/) {
    if (m_initialized) {
        ++m_lifecycleCount;
    }
}

void MockPlatformSdkExtension::Shutdown() {
    m_initialized = false;
}

} // namespace nova::ext
