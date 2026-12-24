#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../memory/ownership.hpp"
#include "array.hpp"
#include "span.hpp"

namespace nova {

template <typename T>
class SnapshotPublisher;

namespace detail {

inline void SnapshotSpinPause() noexcept {
#if (defined(__clang__) || defined(__GNUC__)) && (defined(__x86_64__) || defined(__i386__)) && !defined(__wasm__)
    __builtin_ia32_pause();
#elif (defined(__clang__) || defined(__GNUC__)) && defined(__aarch64__) && !defined(__wasm__)
    asm volatile("yield" ::: "memory");
#endif
}

template <typename T>
struct SnapshotControl {
    SharedCount count;
    AllocatorContext allocator;
    size_t size = 0;
    size_t allocationBytes = 0;

    static constexpr size_t HeaderBytes() noexcept {
        return (sizeof(SnapshotControl) + alignof(T) - 1) & ~(alignof(T) - 1);
    }
    static constexpr size_t AllocationAlignment() noexcept {
        return alignof(SnapshotControl) > alignof(T) ? alignof(SnapshotControl) : alignof(T);
    }

    explicit SnapshotControl(AllocatorContext context) noexcept : count(1), allocator(context) {}
    SnapshotControl(const SnapshotControl&) = delete;
    SnapshotControl& operator=(const SnapshotControl&) = delete;

    // Publication starts element lifetimes after the header is initialized.
    [[nodiscard]] T* ElementStorage() noexcept {
        return reinterpret_cast<T*>(reinterpret_cast<unsigned char*>(this) + HeaderBytes());
    }
    [[nodiscard]] T* Elements() noexcept {
        return size != 0 ? std::launder(ElementStorage()) : nullptr;
    }
};

} // namespace detail

// Immutable shared read-only snapshot (ARR-06). Copies share one immutable
// element block; old readers keep the old values after a writer publishes a
// replacement. The block is destroyed and returned to its allocator when the
// final reader exits.
template <typename T>
class Snapshot {
public:
    Snapshot() noexcept = default;
    Snapshot(const Snapshot& other) noexcept : m_control(other.m_control) {
        if (m_control != nullptr && !m_control->count.TryRetain()) {
            m_control = nullptr;
        }
    }
    Snapshot(Snapshot&& other) noexcept : m_control(other.m_control) { other.m_control = nullptr; }
    Snapshot& operator=(const Snapshot& other) noexcept {
        if (this != &other && m_control != other.m_control) {
            // Retain source before Reset() to prevent self-nested assignment UAF.
            detail::SnapshotControl<T>* nextControl = nullptr;
            if (other.m_control != nullptr && other.m_control->count.TryRetain()) {
                nextControl = other.m_control;
            }
            Reset();
            m_control = nextControl;
        }
        return *this;
    }
    Snapshot& operator=(Snapshot&& other) noexcept {
        if (this != &other) {
            // Detach source before Reset() so a nested other is not freed while being read.
            detail::SnapshotControl<T>* nextControl = other.m_control;
            other.m_control = nullptr;
            Reset();
            m_control = nextControl;
        }
        return *this;
    }
    ~Snapshot() { Reset(); }

    [[nodiscard]] bool IsValid() const noexcept { return m_control != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return IsValid(); }
    [[nodiscard]] size_t Size() const noexcept { return m_control != nullptr ? m_control->size : 0; }
    [[nodiscard]] const T* Data() const noexcept {
        return m_control != nullptr ? m_control->Elements() : nullptr;
    }
    [[nodiscard]] const T* begin() const noexcept { return Data(); }
    [[nodiscard]] const T* end() const noexcept {
        const T* data = Data();
        return data != nullptr ? data + Size() : nullptr;
    }
    [[nodiscard]] Span<const T> View() const noexcept { return Span<const T>(Data(), Size()); }
    [[nodiscard]] uint32_t ReaderCount() const noexcept {
        return m_control != nullptr ? m_control->count.Count() : 0;
    }

private:
    void Reset() noexcept {
        if (m_control == nullptr) {
            return;
        }
        detail::SnapshotControl<T>* control = m_control;
        m_control = nullptr;
        if (control->count.TryRelease() == RefReleaseResult::DroppedToZero) {
            if constexpr (!detail::kCanSkipDestroy<T>) {
                T* elements = control->Elements();
                for (size_t i = control->size; i > 0; --i) {
                    ArrayRelocator<T>::Destroy(elements + (i - 1));
                }
            }
            const AllocatorContext allocator = control->allocator;
            const size_t bytes = control->allocationBytes;
            control->~SnapshotControl<T>();
            allocator.DeallocateRaw(control, bytes, detail::SnapshotControl<T>::AllocationAlignment());
        }
    }

    detail::SnapshotControl<T>* m_control = nullptr;

    friend class SnapshotPublisher<T>;
};

// Writer-side publisher (ARR-06). Publishing copies the writer's current
// values into a new immutable snapshot; allocation or k-th copy failure keeps
// the previously published snapshot untouched.
template <typename T>
class SnapshotPublisher {
public:
    SnapshotPublisher() noexcept = default;
    explicit SnapshotPublisher(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~SnapshotPublisher() {
        detail::SnapshotControl<T>* current = m_current.exchange(nullptr, std::memory_order_seq_cst);
        if (current != nullptr) {
            while (m_activeAcquires.load(std::memory_order_seq_cst) != 0) {
                detail::SnapshotSpinPause();
            }
            Snapshot<T> previous;
            previous.m_control = current;
        }
    }

    SnapshotPublisher(const SnapshotPublisher&) = delete;
    SnapshotPublisher& operator=(const SnapshotPublisher&) = delete;
    SnapshotPublisher(SnapshotPublisher&&) = delete;
    SnapshotPublisher& operator=(SnapshotPublisher&&) = delete;

    [[nodiscard]] bool TryPublish(const Array<T>& writer) noexcept {
        if (!m_allocator.IsValid()) {
            return false;
        }
        const size_t count = writer.Size();
        size_t elementBytes = 0;
        if (!CheckByteSize(count, sizeof(T), elementBytes)) {
            return false;
        }
        size_t totalBytes = 0;
        if (!CheckAddSize(detail::SnapshotControl<T>::HeaderBytes(), elementBytes, totalBytes)) {
            return false;
        }
        constexpr size_t alignment = detail::SnapshotControl<T>::AllocationAlignment();
        void* memory = m_allocator.AllocateRaw(totalBytes, alignment);
        if (memory == nullptr) {
            return false;
        }
        if ((reinterpret_cast<uintptr_t>(memory) & (alignment - 1)) != 0) {
            (void)m_allocator.DeallocateRaw(memory, totalBytes, alignment);
            return false;
        }
        detail::SnapshotControl<T>* control = ::new (memory) detail::SnapshotControl<T>(m_allocator);
        control->size = count;
        control->allocationBytes = totalBytes;
        T* elements = control->ElementStorage();
        const T* source = writer.Data();
        if constexpr (detail::kCanTriviallyRelocate<T> && std::is_trivially_copy_constructible_v<T>) {
            if (count != 0) {
                memcpy(elements, source, elementBytes);
            }
        } else {
            size_t constructed = 0;
            for (; constructed < count; ++constructed) {
                if (!ArrayRelocator<T>::CopyConstruct(elements + constructed, source[constructed])) {
                    break;
                }
            }
            if (constructed != count) {
                for (size_t i = constructed; i > 0; --i) {
                    ArrayRelocator<T>::Destroy(std::launder(elements + (i - 1)));
                }
                control->~SnapshotControl<T>();
                m_allocator.DeallocateRaw(memory, totalBytes, alignment);
                return false;
            }
        }
        // Full seq_cst Dekker ordering across m_current and m_activeAcquires prevents
        // ARM64 StoreLoad reordering between publisher retirement and reader acquire.
        detail::SnapshotControl<T>* previousControl = m_current.exchange(control, std::memory_order_seq_cst);
        m_generation.fetch_add(1, std::memory_order_release);
        if (previousControl != nullptr) {
            while (m_activeAcquires.load(std::memory_order_seq_cst) != 0) {
                detail::SnapshotSpinPause();
            }
            Snapshot<T> previous;
            previous.m_control = previousControl;
        }
        return true;
    }

    [[nodiscard]] Snapshot<T> Current() const noexcept {
        m_activeAcquires.fetch_add(1, std::memory_order_seq_cst);
        detail::SnapshotControl<T>* control = m_current.load(std::memory_order_seq_cst);
        Snapshot<T> snapshot;
        if (control != nullptr && control->count.TryRetain()) {
            snapshot.m_control = control;
        }
        m_activeAcquires.fetch_sub(1, std::memory_order_release);
        return snapshot;
    }
    [[nodiscard]] bool HasPublished() const noexcept {
        return m_current.load(std::memory_order_acquire) != nullptr;
    }
    [[nodiscard]] uint64_t PublishedGeneration() const noexcept {
        return m_generation.load(std::memory_order_acquire);
    }

private:
    AllocatorContext m_allocator{};
    std::atomic<detail::SnapshotControl<T>*> m_current{nullptr};
    std::atomic<uint64_t> m_generation{0};
    mutable std::atomic<uint32_t> m_activeAcquires{0};
};

} // namespace nova
