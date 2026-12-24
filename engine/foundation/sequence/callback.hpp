#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <type_traits>
#include <utility>

namespace nova {

// Callback<Signature> (kernel.md §2.1): stores a call entry, context and
// optional release hook. Invocation is a direct call with no allocation.
// Registration defines ownership; Reset and destruction run the release hook.
template <typename Signature>
class Callback;

template <typename R, typename... Args>
class Callback<R(Args...)> {
public:
    using Function = R (*)(void* context, Args... args);
    using Destroy = void (*)(void* context) noexcept;

    Callback() noexcept = default;
    Callback(Function function, void* context, Destroy destroy = nullptr) noexcept
        : m_function(function), m_context(context), m_destroy(destroy) {}
    ~Callback() noexcept { Reset(); }

    Callback(const Callback&) = delete;
    Callback& operator=(const Callback&) = delete;

    Callback(Callback&& other) noexcept { MoveFrom(other); }
    Callback& operator=(Callback&& other) noexcept {
        if (this != __builtin_addressof(other)) {
            // Swap state into *this before running the previous release hook so:
            // 1) a source Callback owned inside oldContext is already empty before oldDestroy runs;
            // 2) re-entrant Reset() or reassignment of *this inside oldDestroy operates on the new state
            //    without resurrecting stale state or leaking the newly installed hook.
            Destroy oldDestroy = m_destroy;
            void* oldContext = m_context;
            m_function = other.m_function;
            m_context = other.m_context;
            m_destroy = other.m_destroy;
            other.m_function = nullptr;
            other.m_context = nullptr;
            other.m_destroy = nullptr;
            if (oldDestroy != nullptr) {
                oldDestroy(oldContext);
            }
        }
        return *this;
    }

    [[nodiscard]] bool IsValid() const noexcept { return m_function != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return IsValid(); }

    // Precondition: IsValid(). Invocation performs no allocation.
    // Entry and context are snapshotted before calling so re-entrant Reset()/destruction is safe.
    R Invoke(Args... args) const {
        const Function fn = m_function;
        void* const ctx = m_context;
        assert(fn != nullptr && "Callback::Invoke() called on invalid Callback");
        if (fn == nullptr) {
            if constexpr (std::is_void_v<R>) {
                return;
            } else if constexpr (std::is_default_constructible_v<R>) {
                return R{};
            } else {
                abort();
            }
        }
        if constexpr (std::is_void_v<R>) {
            fn(ctx, std::forward<Args>(args)...);
        } else {
            return fn(ctx, std::forward<Args>(args)...);
        }
    }

    // Null-safe invocation without asserting on an invalid Callback.
    [[nodiscard]] bool TryInvoke(Args... args) const
        requires std::is_void_v<R>
    {
        const Function fn = m_function;
        void* const ctx = m_context;
        if (fn == nullptr) {
            return false;
        }
        fn(ctx, std::forward<Args>(args)...);
        return true;
    }

    template <typename Out = R>
        requires(!std::is_void_v<R> && !std::is_reference_v<R> && std::is_assignable_v<Out&, R>)
    [[nodiscard]] bool TryInvoke(Out& outResult, Args... args) const {
        const Function fn = m_function;
        void* const ctx = m_context;
        if (fn == nullptr) {
            return false;
        }
        outResult = fn(ctx, std::forward<Args>(args)...);
        return true;
    }

    void Reset() noexcept {
        Destroy destroy = m_destroy;
        void* context = m_context;
        m_function = nullptr;
        m_context = nullptr;
        m_destroy = nullptr;
        if (destroy != nullptr) {
            destroy(context);
        }
    }

private:
    void MoveFrom(Callback& other) noexcept {
        m_function = other.m_function;
        m_context = other.m_context;
        m_destroy = other.m_destroy;
        other.m_function = nullptr;
        other.m_context = nullptr;
        other.m_destroy = nullptr;
    }

    Function m_function = nullptr;
    void* m_context = nullptr;
    Destroy m_destroy = nullptr;
};

static_assert(sizeof(Callback<void()>) ==
                  sizeof(Callback<void()>::Function) + sizeof(void*) + sizeof(Callback<void()>::Destroy),
              "Callback<Signature> must remain packed to exactly three pointers (ABI layout invariant)");
static_assert(alignof(Callback<void()>) == alignof(void*),
              "Callback<Signature> alignment must match pointer alignment");
static_assert(!std::is_copy_constructible_v<Callback<void()>>, "Callback must be non-copyable");
static_assert(!std::is_copy_assignable_v<Callback<void()>>, "Callback must be non-copy-assignable");
static_assert(std::is_nothrow_default_constructible_v<Callback<void()>>,
              "Callback must be nothrow default-constructible");
static_assert(std::is_nothrow_move_constructible_v<Callback<void()>>, "Callback must be nothrow move-constructible");
static_assert(std::is_nothrow_move_assignable_v<Callback<void()>>, "Callback must be nothrow move-assignable");
static_assert(std::is_nothrow_destructible_v<Callback<void()>>, "Callback must be nothrow destructible");

} // namespace nova
