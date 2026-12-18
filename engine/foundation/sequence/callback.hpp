#pragma once

#include <assert.h>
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
    ~Callback() { Reset(); }

    Callback(const Callback&) = delete;
    Callback& operator=(const Callback&) = delete;

    Callback(Callback&& other) noexcept { MoveFrom(other); }
    Callback& operator=(Callback&& other) noexcept {
        if (this != &other) {
            Function nextFunction = other.m_function;
            void* nextContext = other.m_context;
            Destroy nextDestroy = other.m_destroy;
            other.m_function = nullptr;
            other.m_context = nullptr;
            other.m_destroy = nullptr;
            Reset();
            m_function = nextFunction;
            m_context = nextContext;
            m_destroy = nextDestroy;
        }
        return *this;
    }

    [[nodiscard]] bool IsValid() const noexcept { return m_function != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return IsValid(); }

    // Precondition: IsValid(). Invocation performs no allocation.
    R Invoke(Args... args) const {
        assert(m_function != nullptr && "Callback::Invoke() called on invalid Callback");
        if constexpr (std::is_void_v<R>) {
            m_function(m_context, std::forward<Args>(args)...);
        } else {
            return m_function(m_context, std::forward<Args>(args)...);
        }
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

} // namespace nova
