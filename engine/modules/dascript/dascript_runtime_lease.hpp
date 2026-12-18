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

    // Acquire a managed lease on the shared daScript runtime.
    // - On 0 -> 1 transition: calls initCoreFn (setDasRoot + Module_BuiltIn + NEED_FUSION),
    //   then registerModuleFn (bridge-specific NEED_MODULE), then finalizeInitFn (das::Module::Initialize).
    // - On N -> N+1 transition: invokes registerModuleFn once if this callback has not been registered yet
    //   for the current lifecycle epoch, allowing multiple independent bridges (Runtime2D, Reload, Language)
    //   to coexist safely in the same process/thread without premature Shutdown or duplicate registration.
    // Throws only if a callback throws (caller bridge TU catches; refCount stays unchanged on throw).
    static inline void Acquire(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                               DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        State& st = SharedState();
        Lock(st);
        struct Guard {
            State& state;
            bool held = true;
            ~Guard() noexcept {
                if (held) {
                    Unlock(state);
                }
            }
        } guard{st};

        if (!st.initialized) {
            st.moduleCount = 0u;
            for (uint32_t i = 0u; i < kMaxModuleCallbacks; ++i) {
                st.modules[i] = nullptr;
            }
            st.shutdownFn = shutdownFn;
            if (initCoreFn != nullptr) {
                initCoreFn();
            }
            if (registerModuleFn != nullptr) {
                registerModuleFn();
                RecordModuleLocked(st, registerModuleFn);
            }
            if (finalizeInitFn != nullptr) {
                finalizeInitFn();
            }
            st.initialized = true;
            st.refCount = 1u;
            return;
        }

        if (registerModuleFn != nullptr && !HasModuleLocked(st, registerModuleFn)) {
            registerModuleFn();
            RecordModuleLocked(st, registerModuleFn);
        }
        if (st.shutdownFn == nullptr && shutdownFn != nullptr) {
            st.shutdownFn = shutdownFn;
        }
        ++st.refCount;
    }

    static inline void Release() noexcept {
        State& st = SharedState();
        DasShutdownFn shutdownToCall = nullptr;
        Lock(st);
        if (st.refCount > 0u) {
            --st.refCount;
            if (st.refCount == 0u && st.initialized) {
                shutdownToCall = st.shutdownFn;
                st.initialized = false;
                st.moduleCount = 0u;
                for (uint32_t i = 0u; i < kMaxModuleCallbacks; ++i) {
                    st.modules[i] = nullptr;
                }
                st.shutdownFn = nullptr;
            }
        }
        Unlock(st);

        if (shutdownToCall != nullptr) {
            shutdownToCall();
        }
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

    void Acquire(DasInitFn initCoreFn, DasModuleRegisterFn registerModuleFn,
                 DasInitFn finalizeInitFn, DasShutdownFn shutdownFn) {
        if (m_active) {
            return;
        }
        DasRuntimeLifecycle::Acquire(initCoreFn, registerModuleFn, finalizeInitFn, shutdownFn);
        m_active = true;
    }

    void Release() noexcept {
        if (m_active) {
            m_active = false;
            DasRuntimeLifecycle::Release();
        }
    }

    [[nodiscard]] bool IsActive() const noexcept { return m_active; }
    [[nodiscard]] static bool IsManagedActive() noexcept { return DasRuntimeLifecycle::IsInitialized(); }
    [[nodiscard]] static uint32_t ActiveLeaseCount() noexcept { return DasRuntimeLifecycle::ActiveLeaseCount(); }

private:
    bool m_active = false;
};

} // namespace nova::dascript
