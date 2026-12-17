#pragma once

#include <stddef.h>
#include <stdint.h>
#include <atomic>
#include <new>
#include <type_traits>
#include <utility>

#include "allocator.hpp"

namespace nova {

// Unique<T> (MEM-06): single owner, move-only, destroy and release through the
// recorded allocation context or an explicit deleter.
template <typename T>
class Unique {
public:
    using Deleter = void (*)(T* ptr, void* context) noexcept;

    Unique() noexcept = default;
    Unique(T* ptr, Deleter deleter, void* context) noexcept : m_ptr(ptr), m_deleter(deleter), m_context(context) {}
    ~Unique() { Reset(); }

    Unique(const Unique&) = delete;
    Unique& operator=(const Unique&) = delete;

    Unique(Unique&& other) noexcept { MoveFrom(other); }
    Unique& operator=(Unique&& other) noexcept {
        if (this != &other) {
            Reset();
            MoveFrom(other);
        }
        return *this;
    }

    [[nodiscard]] T* Get() const noexcept { return m_ptr; }
    [[nodiscard]] T& operator*() const noexcept { return *m_ptr; }
    [[nodiscard]] T* operator->() const noexcept { return m_ptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_ptr != nullptr; }

    // Transfers ownership to the caller. Custom deleters are not applied.
    [[nodiscard]] T* Release() noexcept {
        T* result = m_ptr;
        m_ptr = nullptr;
        m_deleter = nullptr;
        m_context = nullptr;
        m_allocator = AllocatorContext{};
        m_hasAllocator = false;
        return result;
    }

    void Reset() noexcept {
        if (m_ptr != nullptr) {
            if (m_deleter != nullptr) {
                m_deleter(m_ptr, m_context);
            } else if (m_hasAllocator && m_allocator.IsValid()) {
                m_ptr->~T();
                m_allocator.DeallocateRaw(m_ptr, sizeof(T), alignof(T));
            }
        }
        m_ptr = nullptr;
        m_deleter = nullptr;
        m_context = nullptr;
        m_allocator = AllocatorContext{};
        m_hasAllocator = false;
    }

private:
    void MoveFrom(Unique& other) noexcept {
        m_ptr = other.m_ptr;
        m_deleter = other.m_deleter;
        m_context = other.m_context;
        m_allocator = other.m_allocator;
        m_hasAllocator = other.m_hasAllocator;
        other.m_ptr = nullptr;
        other.m_deleter = nullptr;
        other.m_context = nullptr;
        other.m_allocator = AllocatorContext{};
        other.m_hasAllocator = false;
    }

    T* m_ptr = nullptr;
    Deleter m_deleter = nullptr;
    void* m_context = nullptr;
    AllocatorContext m_allocator{};
    bool m_hasAllocator = false;

    template <typename U, typename... Args>
    friend Unique<U> MakeUnique(AllocatorContext allocator, Args&&... args) noexcept;
};

template <typename T, typename... Args>
[[nodiscard]] Unique<T> MakeUnique(AllocatorContext allocator, Args&&... args) noexcept {
    if (!allocator.IsValid()) {
        return Unique<T>();
    }
    void* memory = allocator.AllocateRaw(sizeof(T), alignof(T));
    if (memory == nullptr) {
        return Unique<T>();
    }
    T* object = ::new (memory) T(std::forward<Args>(args)...);
    Unique<T> result;
    result.m_ptr = object;
    result.m_allocator = allocator;
    result.m_hasAllocator = true;
    return result;
}

// Atomic reference count primitive with no resurrection from zero and explicit
// double-release / double-retain detection (MEM-06 negative cases).
enum class RefReleaseResult : uint8_t {
    NotLast = 0,
    DroppedToZero,
    DoubleRelease,
};

class SharedCount {
public:
    explicit SharedCount(uint32_t initial = 1) noexcept : m_count(initial) {}
    SharedCount(const SharedCount&) = delete;
    SharedCount& operator=(const SharedCount&) = delete;

    [[nodiscard]] uint32_t Count() const noexcept { return m_count.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t DoubleReleaseCount() const noexcept {
        return m_doubleReleaseCount.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t DoubleRetainCount() const noexcept {
        return m_doubleRetainCount.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool TryRetain() noexcept {
        uint32_t current = m_count.load(std::memory_order_relaxed);
        while (current != 0) {
            if (m_count.compare_exchange_weak(current, current + 1, std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return true;
            }
        }
        m_doubleRetainCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    [[nodiscard]] RefReleaseResult TryRelease() noexcept {
        uint32_t current = m_count.load(std::memory_order_acquire);
        for (;;) {
            if (current == 0) {
                m_doubleReleaseCount.fetch_add(1, std::memory_order_relaxed);
                return RefReleaseResult::DoubleRelease;
            }
            if (m_count.compare_exchange_weak(current, current - 1, std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
                return current == 1 ? RefReleaseResult::DroppedToZero : RefReleaseResult::NotLast;
            }
        }
    }

private:
    std::atomic<uint32_t> m_count{0};
    std::atomic<uint64_t> m_doubleReleaseCount{0};
    std::atomic<uint64_t> m_doubleRetainCount{0};
};

namespace detail {

template <typename T>
struct SharedControl {
    SharedCount count;
    AllocatorContext allocator;
    alignas(T) unsigned char storage[sizeof(T)];

    explicit SharedControl(AllocatorContext context) noexcept : count(1), allocator(context) {}
    SharedControl(const SharedControl&) = delete;
    SharedControl& operator=(const SharedControl&) = delete;

    [[nodiscard]] T* Object() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
    [[nodiscard]] const T* Object() const noexcept { return std::launder(reinterpret_cast<const T*>(storage)); }
};

} // namespace detail

// Shared<T> (MEM-06): explicit shared payload with atomic CPU ownership. The
// final releasing holder destroys the payload and returns the control block to
// the recorded allocation context.
template <typename T>
class Shared {
public:
    Shared() noexcept = default;
    Shared(const Shared& other) noexcept : m_control(other.m_control) {
        if (m_control != nullptr && !m_control->count.TryRetain()) {
            m_control = nullptr;
        }
    }
    Shared(Shared&& other) noexcept : m_control(other.m_control) { other.m_control = nullptr; }
    Shared& operator=(const Shared& other) noexcept {
        if (this != &other) {
            Reset();
            if (other.m_control != nullptr && other.m_control->count.TryRetain()) {
                m_control = other.m_control;
            }
        }
        return *this;
    }
    Shared& operator=(Shared&& other) noexcept {
        if (this != &other) {
            Reset();
            m_control = other.m_control;
            other.m_control = nullptr;
        }
        return *this;
    }
    ~Shared() { Reset(); }

    [[nodiscard]] bool IsValid() const noexcept { return m_control != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return m_control != nullptr; }
    [[nodiscard]] T* Get() noexcept { return m_control != nullptr ? m_control->Object() : nullptr; }
    [[nodiscard]] const T* Get() const noexcept { return m_control != nullptr ? m_control->Object() : nullptr; }
    [[nodiscard]] T& operator*() noexcept { return *Get(); }
    [[nodiscard]] const T& operator*() const noexcept { return *Get(); }
    [[nodiscard]] T* operator->() noexcept { return Get(); }
    [[nodiscard]] const T* operator->() const noexcept { return Get(); }
    [[nodiscard]] uint32_t UseCount() const noexcept {
        return m_control != nullptr ? m_control->count.Count() : 0;
    }
    [[nodiscard]] uint64_t DoubleReleaseCount() const noexcept {
        return m_control != nullptr ? m_control->count.DoubleReleaseCount() : 0;
    }

private:
    void Reset() noexcept {
        if (m_control == nullptr) {
            return;
        }
        detail::SharedControl<T>* control = m_control;
        m_control = nullptr;
        const RefReleaseResult result = control->count.TryRelease();
        if (result == RefReleaseResult::DroppedToZero) {
            control->Object()->~T();
            const AllocatorContext allocator = control->allocator;
            control->~SharedControl<T>();
            allocator.DeallocateRaw(control, sizeof(detail::SharedControl<T>), alignof(detail::SharedControl<T>));
        }
    }

    detail::SharedControl<T>* m_control = nullptr;

    template <typename U, typename... Args>
    friend Shared<U> MakeShared(AllocatorContext allocator, Args&&... args) noexcept;
};

template <typename T, typename... Args>
[[nodiscard]] Shared<T> MakeShared(AllocatorContext allocator, Args&&... args) noexcept {
    if (!allocator.IsValid()) {
        return Shared<T>();
    }
    void* memory = allocator.AllocateRaw(sizeof(detail::SharedControl<T>), alignof(detail::SharedControl<T>));
    if (memory == nullptr) {
        return Shared<T>();
    }
    detail::SharedControl<T>* control = ::new (memory) detail::SharedControl<T>(allocator);
    ::new (static_cast<void*>(control->storage)) T(std::forward<Args>(args)...);
    Shared<T> result;
    result.m_control = control;
    return result;
}

} // namespace nova
