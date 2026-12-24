#include "platform_extension.hpp"

#include <string.h>

namespace nova::ext {

namespace {

inline constexpr size_t kMaxExtensionIdBytes = 128u;
inline constexpr size_t kMaxPrivacyManifestPathBytes = 256u;
inline constexpr uint32_t kTargetMaskStaticOnlyHosts = kTargetMaskIOS | kTargetMaskWeb;

[[nodiscard]] char AsciiLower(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

[[nodiscard]] bool IsAsciiAlphaNum(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

[[nodiscard]] bool EqualsAsciiIgnoreCase(StringView lhs, StringView rhs) noexcept {
    if (lhs.Size() != rhs.Size()) {
        return false;
    }
    if (lhs.IsEmpty()) {
        return true;
    }
    if (lhs.Data() == nullptr || rhs.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < lhs.Size(); ++i) {
        if (AsciiLower(lhs[i]) != AsciiLower(rhs[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool StartsWithAsciiIgnoreCase(StringView text, const char* prefix) noexcept {
    if (prefix == nullptr || text.Data() == nullptr) {
        return false;
    }
    const size_t prefixLen = strlen(prefix);
    if (text.Size() < prefixLen) {
        return false;
    }
    for (size_t i = 0; i < prefixLen; ++i) {
        if (AsciiLower(text[i]) != AsciiLower(prefix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool EndsWithAsciiIgnoreCase(StringView text, const char* suffix) noexcept {
    if (suffix == nullptr || text.Data() == nullptr) {
        return false;
    }
    const size_t suffixLen = strlen(suffix);
    if (text.Size() < suffixLen) {
        return false;
    }
    const size_t start = text.Size() - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i) {
        if (AsciiLower(text[start + i]) != AsciiLower(suffix[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsDynamicExtensionIdentifierOrPath(StringView value) noexcept {
    if (value.IsEmpty() || value.Data() == nullptr) {
        return false;
    }
    if (StartsWithAsciiIgnoreCase(value, "dlopen:") || StartsWithAsciiIgnoreCase(value, "dynlib:") ||
        StartsWithAsciiIgnoreCase(value, "dynamic:")) {
        return true;
    }
    return EndsWithAsciiIgnoreCase(value, ".dylib") || EndsWithAsciiIgnoreCase(value, ".so") ||
           EndsWithAsciiIgnoreCase(value, ".dll") || EndsWithAsciiIgnoreCase(value, ".framework") ||
           EndsWithAsciiIgnoreCase(value, ".bundle") || EndsWithAsciiIgnoreCase(value, ".wasm") ||
           EndsWithAsciiIgnoreCase(value, ".node") || EndsWithAsciiIgnoreCase(value, ".exe") ||
           EndsWithAsciiIgnoreCase(value, ".js") || EndsWithAsciiIgnoreCase(value, ".mjs") ||
           EndsWithAsciiIgnoreCase(value, ".cjs");
}

[[nodiscard]] bool IsValidExtensionId(StringView id) noexcept {
    if (id.IsEmpty() || id.Data() == nullptr || id.Size() > kMaxExtensionIdBytes) {
        return false;
    }
    if (!IsAsciiAlphaNum(id[0]) || id[id.Size() - 1u] == '.') {
        return false;
    }
    for (size_t i = 0; i < id.Size(); ++i) {
        const char ch = id[i];
        const bool ok = IsAsciiAlphaNum(ch) || ch == '.' || ch == '_' || ch == '-';
        if (!ok) {
            return false;
        }
        if (ch == '.' && i + 1u < id.Size() && id[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsSafeRelativeManifestPath(StringView path) noexcept {
    if (path.IsEmpty() || path.Data() == nullptr || path.Size() > kMaxPrivacyManifestPathBytes) {
        return false;
    }
    if (path[0] == '/' || path[path.Size() - 1u] == '/') {
        return false;
    }
    size_t segStart = 0u;
    for (size_t i = 0; i <= path.Size(); ++i) {
        const bool atEnd = (i == path.Size());
        const char ch = atEnd ? '/' : path[i];
        if (!atEnd) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (uch < 0x20u || uch == 0x7fu || ch == '\\' || ch == ':') {
                return false;
            }
        }
        if (ch == '/') {
            const size_t segLen = i - segStart;
            if (segLen == 0u) {
                return false;
            }
            if ((segLen == 1u && path[segStart] == '.') ||
                (segLen == 2u && path[segStart] == '.' && path[segStart + 1u] == '.')) {
                return false;
            }
            const char lastCh = path[i - 1u];
            if (lastCh == '.' || lastCh == ' ') {
                return false;
            }
            segStart = i + 1u;
        }
    }
    return true;
}

[[nodiscard]] bool IsSingleBitU64(uint64_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

} // namespace

void PlatformExtensionHost::Initialize(uint32_t targetMask, bool allowMock) noexcept {
    ShutdownAll();
    // Strip retired (Minigame/OHOS) and unknown target bits; a zero effective mask fails closed.
    m_targetMask = targetMask & kTargetMaskAll;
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
    for (size_t i = 0; i < kMaxPendingRequests; ++i) {
        m_requests[i] = PendingRequestSlot{};
    }
    m_requestCount = 0;
}

uint64_t PlatformExtensionHost::AdvanceSession() noexcept {
    ++m_sessionGeneration;
    if (m_sessionGeneration == 0u) {
        m_sessionGeneration = 1u;
    }
    return m_sessionGeneration;
}

ErrorCode PlatformExtensionHost::RegisterExtension(IPlatformExtension* extension) noexcept {
    if (extension == nullptr) {
        return ErrorCode::InvalidArgument;
    }
    if (m_extensionCount >= kMaxPlatformExtensions) {
        return ErrorCode::OutOfCapacity;
    }
    if (m_targetMask == 0u) {
        return ErrorCode::UnsupportedPlatform;
    }
    const ExtensionDescriptor desc = extension->Describe();
    if (desc.id.IsEmpty()) {
        return ErrorCode::InvalidArgument;
    }
    if (desc.abiVersion != kPlatformExtensionAbiVersion) {
        return ErrorCode::VersionMismatch;
    }
    // Fail closed on retired/unknown target bits or non-intersecting target mask.
    if ((desc.targetMask & ~kTargetMaskAll) != 0u || (desc.targetMask & m_targetMask) == 0u) {
        return ErrorCode::UnsupportedPlatform;
    }
    // Strict iOS / Web(WASM) static-only policy: fail closed on any dynamic library/module descriptor.
    if ((m_targetMask & kTargetMaskStaticOnlyHosts) != 0u) {
        if (IsDynamicExtensionIdentifierOrPath(desc.id) ||
            (!desc.privacyManifestPath.IsEmpty() && IsDynamicExtensionIdentifierOrPath(desc.privacyManifestPath))) {
            return ErrorCode::UnsupportedPlatform;
        }
    }
    if (!IsValidExtensionId(desc.id)) {
        return ErrorCode::InvalidArgument;
    }
    if (!desc.privacyManifestPath.IsEmpty() && !IsSafeRelativeManifestPath(desc.privacyManifestPath)) {
        return ErrorCode::InvalidArgument;
    }
    // Production/release host with allowMock=false MUST reject Mock providers!
    if (desc.isMock && !m_allowMock) {
        return ErrorCode::IncompatibleContent;
    }
    // iOS App Store release hosts require a validated privacy manifest path for registered extensions.
    if ((m_targetMask & kTargetMaskIOS) != 0u && !m_allowMock && desc.privacyManifestPath.IsEmpty()) {
        return ErrorCode::InvalidArgument;
    }
    for (size_t i = 0; i < m_extensionCount; ++i) {
        if (m_extensions[i] == extension || EqualsAsciiIgnoreCase(m_descriptors[i].id, desc.id)) {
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
    if (!IsSingleBitU64(capabilityBit)) {
        return Result<ExtensionRequest>::Failure(Error{ErrorCode::InvalidArgument, "ext", "invalid capability bit", 0});
    }
    if (m_targetMask == 0u || !HasCapability(capabilityBit)) {
        return Result<ExtensionRequest>::Failure(
            Error{ErrorCode::UnsupportedPlatform, "ext", "no provider registered for capability", 0});
    }
    if (m_requestCount >= kMaxPendingRequests) {
        return Result<ExtensionRequest>::Failure(Error{ErrorCode::OutOfCapacity, "ext", "request table full", 0});
    }
    if (m_nextRequestId == 0u) {
        m_nextRequestId = 1u;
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
    if (requestId == 0u) {
        return ErrorCode::NotFound;
    }
    for (size_t i = 0; i < m_requestCount; ++i) {
        if (m_requests[i].active && m_requests[i].request.requestId == requestId) {
            if (m_requests[i].completed || m_requests[i].canceled || m_requests[i].timedOut ||
                m_requests[i].request.sessionGeneration != m_sessionGeneration) {
                return ErrorCode::InvalidState;
            }
            m_requests[i].canceled = true;
            return ErrorCode::Ok;
        }
    }
    return ErrorCode::NotFound;
}

ErrorCode PlatformExtensionHost::ExpireRequest(uint64_t requestId) noexcept {
    if (requestId == 0u) {
        return ErrorCode::NotFound;
    }
    for (size_t i = 0; i < m_requestCount; ++i) {
        if (m_requests[i].active && m_requests[i].request.requestId == requestId) {
            if (m_requests[i].completed || m_requests[i].canceled || m_requests[i].timedOut ||
                m_requests[i].request.sessionGeneration != m_sessionGeneration) {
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
    // 1. Session generation guard: reject callbacks from stale/reset/zero sessions.
    if (envelope.sessionGeneration == 0u || envelope.sessionGeneration != m_sessionGeneration) {
        ++m_staleCallbacksRejected;
        return CallbackDispatchStatus::RejectedStaleSession;
    }

    // 2. Locate pending request.
    if (envelope.requestId == 0u) {
        return CallbackDispatchStatus::UnknownRequest;
    }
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
    if ((ctx.targetMask & kTargetMaskAll) == 0u || (ctx.targetMask & ~kTargetMaskAll) != 0u) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, "mock_sdk", "unsupported target mask", 0});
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
