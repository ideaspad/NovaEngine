#include "diag_profile.hpp"

#include <atomic>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "foundation.hpp"

namespace nova::diag {
namespace {

std::atomic<uint32_t> g_assertHandlerLock{0};
AssertHandlerFn g_assertHandler = nullptr;
void* g_assertUserData = nullptr;
std::atomic<uint64_t> g_debugAssertFailures{0};
std::atomic<uint64_t> g_assertFailures{0};
std::atomic<uint64_t> g_verifyFailures{0};
std::atomic<uint64_t> g_breakRequests{0};
std::atomic<uint64_t> g_degradeEvents{0};

inline void CpuSpinRelax() noexcept {
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
    _mm_pause();
#elif defined(_M_ARM64) || defined(_M_ARM)
    __yield();
#else
    _ReadWriteBarrier();
#endif
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
    asm volatile("" ::: "memory");
#endif
}

void AcquireHandlerLock() noexcept {
    uint32_t backoff = 1u;
    for (;;) {
        if (g_assertHandlerLock.load(std::memory_order_relaxed) == 0u &&
            g_assertHandlerLock.exchange(1u, std::memory_order_acquire) == 0u) {
            return;
        }
        for (uint32_t i = 0u; i < backoff; ++i) {
            CpuSpinRelax();
        }
        if (backoff < 64u) {
            backoff <<= 1u;
        }
    }
}

void ReleaseHandlerLock() noexcept { g_assertHandlerLock.store(0u, std::memory_order_release); }

} // namespace

void SetAssertHandler(AssertHandlerFn handler, void* userData) noexcept {
    AcquireHandlerLock();
    g_assertHandler = handler;
    g_assertUserData = (handler != nullptr) ? userData : nullptr;
    ReleaseHandlerLock();
}

void ResetAssertStats() noexcept {
    g_debugAssertFailures.store(0, std::memory_order_relaxed);
    g_assertFailures.store(0, std::memory_order_relaxed);
    g_verifyFailures.store(0, std::memory_order_relaxed);
    g_breakRequests.store(0, std::memory_order_relaxed);
    g_degradeEvents.store(0, std::memory_order_relaxed);
}

AssertStats GetAssertStats() noexcept {
    AssertStats stats{};
    stats.debugAssertFailures = g_debugAssertFailures.load(std::memory_order_relaxed);
    stats.assertFailures = g_assertFailures.load(std::memory_order_relaxed);
    stats.verifyFailures = g_verifyFailures.load(std::memory_order_relaxed);
    stats.breakRequests = g_breakRequests.load(std::memory_order_relaxed);
    stats.degradeEvents = g_degradeEvents.load(std::memory_order_relaxed);
    return stats;
}

AssertAction ReportAssertFailure(const AssertEvent& event) noexcept {
    switch (event.tier) {
        case AssertTier::DebugAssert:
            g_debugAssertFailures.fetch_add(1, std::memory_order_relaxed);
            break;
        case AssertTier::Assert:
            g_assertFailures.fetch_add(1, std::memory_order_relaxed);
            break;
        case AssertTier::Verify:
            g_verifyFailures.fetch_add(1, std::memory_order_relaxed);
            break;
        default:
            g_assertFailures.fetch_add(1, std::memory_order_relaxed);
            break;
    }

#if NOVA_DIAG_IS_DEBUG
    constexpr AssertAction kDefaultAction = AssertAction::Break;
#elif NOVA_DIAG_IS_SHIPPING
    constexpr AssertAction kDefaultAction = AssertAction::Degrade;
#else
    constexpr AssertAction kDefaultAction = AssertAction::Continue;
#endif
    AssertAction action = kDefaultAction;

    AssertEvent effectiveEvent = event;
#if NOVA_DIAG_IS_SHIPPING
    effectiveEvent.expression = nullptr;
    effectiveEvent.file = nullptr;
    effectiveEvent.line = 0u;
    effectiveEvent.message = nullptr;
    effectiveEvent.redacted = true;
#endif

    AssertHandlerFn handler = nullptr;
    void* userData = nullptr;
    AcquireHandlerLock();
    handler = g_assertHandler;
    userData = g_assertUserData;
    ReleaseHandlerLock();
    if (handler != nullptr) {
        action = handler(userData, effectiveEvent);
        if (action != AssertAction::Continue && action != AssertAction::Break && action != AssertAction::Degrade) {
            action = kDefaultAction;
        }
    }

    if (action == AssertAction::Break) {
        g_breakRequests.fetch_add(1, std::memory_order_relaxed);
    } else if (action == AssertAction::Degrade) {
        g_degradeEvents.fetch_add(1, std::memory_order_relaxed);
    }
    return action;
}

const char* DiagnosticsVersionTag() noexcept {
    // Touch nova_foundation to prove link closure cleanly.
    const char* foundationTag = nova::FoundationVersionTag();
    (void)foundationTag;
#if NOVA_DIAG_IS_DEBUG
    return "nova_diagnostics/0.4-debug";
#elif NOVA_DIAG_IS_DEVELOPMENT
    return "nova_diagnostics/0.4-development";
#else
    return "nova_diagnostics/0.4-shipping";
#endif
}

bool IsValidIdentifier(StringView id, size_t maxBytes) noexcept {
    if (id.Data() == nullptr || id.IsEmpty() || maxBytes == 0u || id.Size() > maxBytes) {
        return false;
    }
    for (size_t i = 0u; i < id.Size(); ++i) {
        const char c = id.Data()[i];
        if (c == '\0' || c == '\r' || c == '\n') {
            return false;
        }
    }
    return true;
}

ErrorCode ValidateSessionIdentity(const SessionIdentity& identity) noexcept {
    if (!IsValidGameId(identity.gameId) || !IsValidBuildId(identity.buildId) || !IsValidSessionId(identity.sessionId)) {
        return ErrorCode::InvalidArgument;
    }
    return ErrorCode::Ok;
}

} // namespace nova::diag
