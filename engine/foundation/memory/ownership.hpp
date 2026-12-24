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
            // Move out of `other` before destroying our previous payload so
            // self-nested assignment (e.g. `root = std::move(root->child)`)
            // never reads or clears already-freed storage.
            Unique old(std::move(*this));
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
        m_deallocate = nullptr;
        m_context = nullptr;
        return result;
    }

    void Reset() noexcept {
        T* ptr = m_ptr;
        Deleter deleter = m_deleter;
        DeallocateFn deallocate = m_deallocate;
        void* context = m_context;
        m_ptr = nullptr;
        m_deleter = nullptr;
        m_deallocate = nullptr;
        m_context = nullptr;
        if (ptr != nullptr) {
            if (deleter != nullptr) {
                deleter(ptr, context);
            } else if (deallocate != nullptr) {
                ptr->~T();
                (void)deallocate(context, ptr, sizeof(T), alignof(T));
            }
        }
    }

private:
    void MoveFrom(Unique& other) noexcept {
        m_ptr = other.m_ptr;
        m_deleter = other.m_deleter;
        m_deallocate = other.m_deallocate;
        m_context = other.m_context;
        other.m_ptr = nullptr;
        other.m_deleter = nullptr;
        other.m_deallocate = nullptr;
        other.m_context = nullptr;
    }

    T* m_ptr = nullptr;
    Deleter m_deleter = nullptr;
    DeallocateFn m_deallocate = nullptr;
    void* m_context = nullptr;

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
    if ((reinterpret_cast<uintptr_t>(memory) & (alignof(T) - 1)) != 0) {
        (void)allocator.DeallocateRaw(memory, sizeof(T), alignof(T));
        return Unique<T>();
    }
    T* object = ::new (memory) T(std::forward<Args>(args)...);
    Unique<T> result;
    result.m_ptr = object;
    result.m_deallocate = allocator.deallocate;
    result.m_context = allocator.state;
    return result;
}

// Atomic reference count primitive with no resurrection from zero, UINT32_MAX
// overflow protection, and single-instruction fetch_sub release on live counts.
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

    [[nodiscard]] bool TryRetain() noexcept {
        uint32_t current = m_count.load(std::memory_order_relaxed);
        while (current != 0u && current != UINT32_MAX) {
            if (m_count.compare_exchange_weak(current, current + 1u, std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] RefReleaseResult TryRelease() noexcept {
        uint32_t current = m_count.load(std::memory_order_acquire);
        for (;;) {
            if (current == 0u) {
                return RefReleaseResult::DoubleRelease;
            }
            if (m_count.compare_exchange_weak(current, current - 1u, std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
                return current == 1u ? RefReleaseResult::DroppedToZero : RefReleaseResult::NotLast;
            }
        }
    }

private:
    std::atomic<uint32_t> m_count{0};
};
static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>));

namespace detail {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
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
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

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
        if (this != &other && m_control != other.m_control) {
            // Retain the source before releasing our previous control block so
            // self-nested assignment (e.g. `root = root->child`) never UAFs.
            detail::SharedControl<T>* nextControl = other.m_control;
            if (nextControl != nullptr && !nextControl->count.TryRetain()) {
                nextControl = nullptr;
            }
            detail::SharedControl<T>* oldControl = m_control;
            m_control = nextControl;
            ReleaseControl(oldControl);
        }
        return *this;
    }
    Shared& operator=(Shared&& other) noexcept {
        if (this != &other) {
            // Take and clear `other` before releasing our previous control block
            // so self-nested assignment (`root = std::move(root->child)`) never UAFs.
            detail::SharedControl<T>* nextControl = other.m_control;
            other.m_control = nullptr;
            detail::SharedControl<T>* oldControl = m_control;
            m_control = nextControl;
            ReleaseControl(oldControl);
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

private:
    static void ReleaseControl(detail::SharedControl<T>* control) noexcept {
        if (control == nullptr) {
            return;
        }
        const RefReleaseResult result = control->count.TryRelease();
        if (result == RefReleaseResult::DroppedToZero) {
            control->Object()->~T();
            const AllocatorContext allocator = control->allocator;
            control->~SharedControl<T>();
            allocator.DeallocateRaw(control, sizeof(detail::SharedControl<T>), alignof(detail::SharedControl<T>));
        }
    }

    void Reset() noexcept {
        detail::SharedControl<T>* control = m_control;
        m_control = nullptr;
        ReleaseControl(control);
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
    if ((reinterpret_cast<uintptr_t>(memory) & (alignof(detail::SharedControl<T>) - 1)) != 0) {
        (void)allocator.DeallocateRaw(memory, sizeof(detail::SharedControl<T>), alignof(detail::SharedControl<T>));
        return Shared<T>();
    }
    detail::SharedControl<T>* control = ::new (memory) detail::SharedControl<T>(allocator);
    ::new (static_cast<void*>(control->storage)) T(std::forward<Args>(args)...);
    Shared<T> result;
    result.m_control = control;
    return result;
}

} // namespace nova
