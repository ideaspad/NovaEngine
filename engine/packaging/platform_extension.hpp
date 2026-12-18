#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::ext {

inline constexpr uint32_t kPlatformExtensionAbiVersion = 1;
inline constexpr size_t kMaxPlatformExtensions = 8;
inline constexpr size_t kMaxPendingRequests = 32;
inline constexpr size_t kMaxAppliedTransactions = 64;

inline constexpr uint64_t kCapLogin = UINT64_C(1) << 0;
inline constexpr uint64_t kCapIap = UINT64_C(1) << 1;
inline constexpr uint64_t kCapRewardedAd = UINT64_C(1) << 2;
inline constexpr uint64_t kCapShare = UINT64_C(1) << 3;
inline constexpr uint64_t kCapHaptics = UINT64_C(1) << 4;
inline constexpr uint64_t kCapPrivacyConsent = UINT64_C(1) << 5;

inline constexpr uint32_t kTargetMaskDesktop = 1u << 0;
inline constexpr uint32_t kTargetMaskWeb = 1u << 1;
// Bits 2..3 reserved (retired WeChat/Douyin minigame targets under ADR-0020; do not recycle).
inline constexpr uint32_t kTargetMaskReservedRetiredMinigame = (1u << 2) | (1u << 3);
inline constexpr uint32_t kTargetMaskAndroid = 1u << 4;
inline constexpr uint32_t kTargetMaskIOS = 1u << 5;
// Bit 6 reserved (removed HarmonyOS NEXT / OHOS target under ADR-0024/0027; do not recycle).
inline constexpr uint32_t kTargetMaskReservedRetiredOHOS = 1u << 6;
inline constexpr uint32_t kTargetMaskAll =
    kTargetMaskDesktop | kTargetMaskWeb | kTargetMaskAndroid | kTargetMaskIOS;

enum class LifecycleEvent : uint8_t {
    Boot = 0,
    Background,
    Foreground,
    Terminate,
    LowMemory,
    Orientation,
};

struct ExtensionDescriptor {
    StringView id{};
    uint32_t abiVersion = kPlatformExtensionAbiVersion;
    uint32_t targetMask = 0;
    uint64_t capabilities = 0;
    StringView privacyManifestPath{};
    bool isMock = false;
};

struct ExtensionContext {
    uint64_t sessionGeneration = 1;
    uint32_t targetMask = kTargetMaskWeb;
    bool allowMock = false;
};

class IPlatformExtension {
public:
    virtual ~IPlatformExtension() = default;
    [[nodiscard]] virtual ExtensionDescriptor Describe() const = 0;
    [[nodiscard]] virtual Result<void> Init(const ExtensionContext& ctx) = 0;
    virtual void OnLifecycle(LifecycleEvent ev) = 0;
    virtual void Shutdown() = 0;
};

struct ExtensionRequest {
    uint64_t requestId = 0;
    uint64_t sessionGeneration = 0;
    uint64_t capabilityBit = 0;
    uint32_t timeoutMs = 15000;
};

struct ExtensionCallbackEnvelope {
    uint64_t requestId = 0;
    uint64_t sessionGeneration = 0;
    uint64_t transactionId = 0;
    ErrorCode status = ErrorCode::Ok;
    uint64_t payloadHash = 0;
};

enum class CallbackDispatchStatus : uint8_t {
    Applied = 0,
    RejectedStaleSession,
    DuplicateRequestIgnored,
    DuplicateTransactionIgnored,
    RejectedCanceled,
    RejectedTimedOut,
    UnknownRequest,
    RejectedLedgerFull,
};

struct ExtensionHostReport {
    uint64_t activeSessionGeneration = 0;
    uint32_t registeredExtensionCount = 0;
    bool hasMockExtension = false;
    uint32_t appliedCallbacks = 0;
    uint32_t staleCallbacksRejected = 0;
    uint32_t duplicateRequestsIgnored = 0;
    uint32_t duplicateTransactionsIgnored = 0;
    uint32_t canceledOrTimedOutRejected = 0;
};

// Versioned platform SDK extension host with session guard, single-completion,
// idempotent transaction ledger, and explicit Mock visibility (REL-03).
class PlatformExtensionHost {
public:
    void Initialize(uint32_t targetMask, bool allowMock) noexcept;
    void ShutdownAll() noexcept;

    // Starts a new session generation; invalidates callbacks belonging to previous sessions.
    [[nodiscard]] uint64_t AdvanceSession() noexcept;
    [[nodiscard]] uint64_t ActiveSessionGeneration() const noexcept { return m_sessionGeneration; }

    [[nodiscard]] ErrorCode RegisterExtension(IPlatformExtension* extension) noexcept;
    void BroadcastLifecycle(LifecycleEvent ev) noexcept;

    [[nodiscard]] bool HasCapability(uint64_t capabilityBit) const noexcept;
    [[nodiscard]] bool HasMockExtension() const noexcept;

    // Submits an async request for a capability; fails with UnsupportedPlatform if no provider exists.
    [[nodiscard]] Result<ExtensionRequest> BeginRequest(uint64_t capabilityBit, uint32_t timeoutMs = 15000) noexcept;
    [[nodiscard]] ErrorCode CancelRequest(uint64_t requestId) noexcept;
    [[nodiscard]] ErrorCode ExpireRequest(uint64_t requestId) noexcept;

    // Delivers a typed callback envelope from native/JS bridge; enforces session match & idempotency.
    [[nodiscard]] CallbackDispatchStatus DeliverCallback(const ExtensionCallbackEnvelope& envelope) noexcept;

    [[nodiscard]] ExtensionHostReport BuildReport() const noexcept;

private:
    struct PendingRequestSlot {
        ExtensionRequest request{};
        bool active = false;
        bool completed = false;
        bool canceled = false;
        bool timedOut = false;
    };

    [[nodiscard]] bool HasAppliedTransaction(uint64_t transactionId) const noexcept;
    [[nodiscard]] bool RecordAppliedTransaction(uint64_t transactionId) noexcept;

    IPlatformExtension* m_extensions[kMaxPlatformExtensions]{};
    ExtensionDescriptor m_descriptors[kMaxPlatformExtensions]{};
    size_t m_extensionCount = 0;

    PendingRequestSlot m_requests[kMaxPendingRequests]{};
    size_t m_requestCount = 0;

    uint64_t m_appliedTransactions[kMaxAppliedTransactions]{};
    size_t m_appliedTransactionCount = 0;

    uint32_t m_targetMask = kTargetMaskWeb;
    bool m_allowMock = false;
    uint64_t m_sessionGeneration = 1;
    uint64_t m_nextRequestId = 1;

    uint32_t m_appliedCallbacks = 0;
    uint32_t m_staleCallbacksRejected = 0;
    uint32_t m_duplicateRequestsIgnored = 0;
    uint32_t m_duplicateTransactionsIgnored = 0;
    uint32_t m_canceledOrTimedOutRejected = 0;
};

// Built-in desktop/headless Mock SDK extension; ALWAYS exposes isMock = true.
class MockPlatformSdkExtension final : public IPlatformExtension {
public:
    explicit MockPlatformSdkExtension(uint64_t capabilities = kCapLogin | kCapIap | kCapRewardedAd | kCapPrivacyConsent) noexcept
        : m_capabilities(capabilities) {}

    [[nodiscard]] ExtensionDescriptor Describe() const override;
    [[nodiscard]] Result<void> Init(const ExtensionContext& ctx) override;
    void OnLifecycle(LifecycleEvent ev) override;
    void Shutdown() override;

    [[nodiscard]] uint32_t LifecycleCount() const noexcept { return m_lifecycleCount; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    uint64_t m_capabilities = 0;
    bool m_initialized = false;
    uint32_t m_lifecycleCount = 0;
};

} // namespace nova::ext
