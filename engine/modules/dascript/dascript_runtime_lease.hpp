#pragma once

// Unified process-wide daScript 0.6.6 runtime lifecycle refcounting (G14 / WP-12).
// Pure Foundation C++20 header: zero daScript headers, zero OS/platform headers,
// zero STL containers/strings, zero exceptions (ADR-0012; uses <atomic> primitive only).
//
// Shared via C++20 inline static state across every private daScript bridge TU
// (dascript_language.cpp, dascript_reload.cpp, script_bridge_das.cpp, test bridges)
// even when compiled standalone without linking a common daScript helper library.

#include <atomic>
#include <stdint.h>

namespace nova::dascript {

using DasInitFn = void (*)();
using DasModuleRegisterFn = void (*)();
using DasShutdownFn = void (*)();

class DasRuntimeLifecycle final {
public:
    static constexpr uint32_t kMaxModuleCallbacks = 16u;

    struct State {
        uint32_t refCount = 0u;
        bool initialized = false;
        uint32_t moduleCount = 0u;
        uint64_t epoch = 0u;
        DasModuleRegisterFn modules[kMaxModuleCallbacks]{};
        DasShutdownFn shutdownFn = nullptr;
        std::atomic<uint32_t> spinLock{0u};
    };

    static inline State& SharedState() noexcept {
        static State s_state{};
        return s_state;
    }

    static inline uint32_t ActiveLeaseCount() noexcept {
        State& st = SharedState();
        Lock(st);
        const uint32_t n = st.refCount;
        Unlock(st);
        return n;
    }

    static inline bool IsInitialized() noexcept {
        State& st = SharedState();
        Lock(st);
        const bool ok = st.initialized && st.refCount > 0u;
        Unlock(st);
        return ok;
    }

    static inline uint64_t CurrentEpoch() noexcept {
        State& st = SharedState();
        Lock(st);
        const uint64_t ep = (st.initialized && st.refCount > 0u) ? st.epoch : 0u;
        Unlock(st);
        return ep;
    }

    static inline bool IsEpochActive(uint64_t expectedEpoch) noexcept {
        if (expectedEpoch == 0u) {
            return false;
        }
        State& st = SharedState();
        Lock(st);
        const bool ok = st.initialized && st.refCount > 0u && st.epoch == expectedEpoch;
        Unlock(st);
        return ok;
    }

    // Acquire a managed lease on the shared daScript runtime and return its active lifecycle epoch
    // (0 on refcount saturation).
    // - On 0 -> 1 transition: calls initCoreFn (setDasRoot + Module_BuiltIn + NEED_FUSION),
    //   then registerModuleFn (bridge-specific NEED_MODULE), then finalizeInitFn (das::Module::Initialize).
    //   If a callback throws before completion, partial state is rolled back cleanly without leaking.
    // - On N -> N+1 transition: invokes registerModuleFn once if this callback has not been registered yet
    //   for the current lifecycle epoch, allowing multiple independent bridges (Runtime2D, Reload, Language)
    //   to coexist safely in the same process/thread without premature Shutdown or duplicate registration.
    static inline uint64_t AcquireEpoch(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                                        DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        State& st = SharedState();
        Lock(st);
        struct Guard {
            State& state;
            bool rollbackInit = false;
            bool coreStarted = false;
            DasShutdownFn rollbackShutdown = nullptr;
            ~Guard() noexcept {
                if (rollbackInit) {
                    state.initialized = false;
                    state.refCount = 0u;
                    state.moduleCount = 0u;
                    for (uint32_t i = 0u; i < kMaxModuleCallbacks; ++i) {
                        state.modules[i] = nullptr;
                    }
                    state.shutdownFn = nullptr;
                    if (coreStarted && rollbackShutdown != nullptr) {
                        rollbackShutdown();
                    }
                }
                Unlock(state);
            }
        } guard{st};

        if (!st.initialized) {
            st.moduleCount = 0u;
            for (uint32_t i = 0u; i < kMaxModuleCallbacks; ++i) {
                st.modules[i] = nullptr;
            }
            st.shutdownFn = nullptr;
            guard.rollbackInit = true;
            guard.rollbackShutdown = shutdownFn;
            if (initCoreFn != nullptr) {
                guard.coreStarted = true;
                initCoreFn();
            }
            if (registerModuleFn != nullptr) {
                registerModuleFn();
                RecordModuleLocked(st, registerModuleFn);
            }
            if (finalizeInitFn != nullptr) {
                finalizeInitFn();
            }
            st.shutdownFn = shutdownFn;
            st.epoch = (st.epoch + 1u == 0u) ? 1u : (st.epoch + 1u);
            st.initialized = true;
            st.refCount = 1u;
            guard.rollbackInit = false;
            return st.epoch;
        }

        if (st.refCount == UINT32_MAX) {
            return 0u;
        }

        if (registerModuleFn != nullptr && !HasModuleLocked(st, registerModuleFn)) {
            registerModuleFn();
            RecordModuleLocked(st, registerModuleFn);
        }
        if (st.shutdownFn == nullptr && shutdownFn != nullptr) {
            st.shutdownFn = shutdownFn;
        }
        ++st.refCount;
        return st.epoch;
    }

    static inline void Acquire(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                               DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        (void)AcquireEpoch(initCoreFn, registerModuleFn, finalizeInitFn, shutdownFn);
    }

    // Release one lease reference. When expectedEpoch is non-zero, stale-generation releases
    // (whose epoch no longer matches the active lifecycle epoch) are rejected without
    // touching the active epoch's refcount or triggering premature shutdown.
    static inline bool ReleaseEpoch(uint64_t expectedEpoch) noexcept {
        State& st = SharedState();
        Lock(st);
        if (!st.initialized || st.refCount == 0u) {
            Unlock(st);
            return false;
        }
        if (expectedEpoch != 0u && st.epoch != expectedEpoch) {
            Unlock(st);
            return false;
        }
        DasShutdownFn shutdownToCall = nullptr;
        --st.refCount;
        if (st.refCount == 0u) {
            shutdownToCall = st.shutdownFn;
            st.initialized = false;
            st.moduleCount = 0u;
            for (uint32_t i = 0u; i < kMaxModuleCallbacks; ++i) {
                st.modules[i] = nullptr;
            }
            st.shutdownFn = nullptr;
        }
        if (shutdownToCall != nullptr) {
            // Keep the lifecycle lock held across shutdown so a concurrent Acquire
            // cannot race Module::Initialize against Module::Shutdown.
            shutdownToCall();
        }
        Unlock(st);
        return true;
    }

    static inline void Release() noexcept {
        (void)ReleaseEpoch(0u);
    }

private:
    static inline void CpuSpinRelax() noexcept {
#if (defined(__clang__) || defined(__GNUC__)) && (defined(__x86_64__) || defined(__i386__))
        __builtin_ia32_pause();
#elif (defined(__clang__) || defined(__GNUC__)) && (defined(__aarch64__) || defined(__arm__))
        __asm__ volatile("yield" ::: "memory");
#endif
    }

    static inline void Lock(State& st) noexcept {
        for (;;) {
            if (st.spinLock.exchange(1u, std::memory_order_acquire) == 0u) {
                return;
            }
            while (st.spinLock.load(std::memory_order_relaxed) != 0u) {
                CpuSpinRelax();
            }
        }
    }

    static inline void Unlock(State& st) noexcept {
        st.spinLock.store(0u, std::memory_order_release);
    }

    static inline bool HasModuleLocked(const State& st, DasModuleRegisterFn fn) noexcept {
        for (uint32_t i = 0u; i < st.moduleCount && i < kMaxModuleCallbacks; ++i) {
            if (st.modules[i] == fn) {
                return true;
            }
        }
        return false;
    }

    static inline void RecordModuleLocked(State& st, DasModuleRegisterFn fn) noexcept {
        if (fn != nullptr && st.moduleCount < kMaxModuleCallbacks) {
            st.modules[st.moduleCount++] = fn;
        }
    }
};

// Scoped RAII lease over the process-wide daScript runtime.
// Construct BEFORE das::ModuleGroup / das::ProgramPtr / das::Context so destruction order
// always tears down all daScript contexts/programs/groups BEFORE das::Module::Shutdown().
class DasRuntimeLease final {
public:
    DasRuntimeLease() noexcept = default;
    DasRuntimeLease(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                    DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        Acquire(initCoreFn, registerModuleFn, finalizeInitFn, shutdownFn);
    }
    ~DasRuntimeLease() noexcept { Release(); }

    DasRuntimeLease(const DasRuntimeLease&) = delete;
    DasRuntimeLease& operator=(const DasRuntimeLease&) = delete;

    DasRuntimeLease(DasRuntimeLease&& other) noexcept
        : m_active(other.m_active), m_epoch(other.m_epoch) {
        other.m_active = false;
        other.m_epoch = 0u;
    }

    DasRuntimeLease& operator=(DasRuntimeLease&& other) noexcept {
        if (this != &other) {
            Release();
            m_active = other.m_active;
            m_epoch = other.m_epoch;
            other.m_active = false;
            other.m_epoch = 0u;
        }
        return *this;
    }

    void Acquire(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                 DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        if (m_active) {
            if (DasRuntimeLifecycle::IsEpochActive(m_epoch)) {
                return;
            }
            // Stale lease epoch (runtime was shut down externally); clear before re-acquiring.
            m_active = false;
            m_epoch = 0u;
        }
        const uint64_t epoch =
            DasRuntimeLifecycle::AcquireEpoch(initCoreFn, registerModuleFn, finalizeInitFn, shutdownFn);
        if (epoch != 0u) {
            m_epoch = epoch;
            m_active = true;
        }
    }

    void Release() noexcept {
        if (m_active) {
            const uint64_t epoch = m_epoch;
            m_active = false;
            m_epoch = 0u;
            (void)DasRuntimeLifecycle::ReleaseEpoch(epoch);
        }
    }

    [[nodiscard]] bool IsActive() const noexcept {
        return m_active && DasRuntimeLifecycle::IsEpochActive(m_epoch);
    }
    [[nodiscard]] uint64_t Epoch() const noexcept { return m_active ? m_epoch : 0u; }
    [[nodiscard]] static bool IsManagedActive() noexcept { return DasRuntimeLifecycle::IsInitialized(); }
    [[nodiscard]] static uint32_t ActiveLeaseCount() noexcept { return DasRuntimeLifecycle::ActiveLeaseCount(); }
    [[nodiscard]] static uint64_t CurrentEpoch() noexcept { return DasRuntimeLifecycle::CurrentEpoch(); }

private:
    bool m_active = false;
    uint64_t m_epoch = 0u;
};

} // namespace nova::dascript
