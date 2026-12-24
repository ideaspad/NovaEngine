#pragma once

#include <stddef.h>
#include <stdint.h>

#include "allocator.hpp"
#include "capacity.hpp"

namespace nova {

// Frame linear arena (MEM-03). Alignment padding is counted only when the
// request succeeds; failed requests leave the cursor untouched.
class LinearArena {
public:
    LinearArena() noexcept = default;
    LinearArena(AllocatorContext allocator, size_t capacityBytes, size_t baseAlignment = 64) noexcept;
    ~LinearArena();

    LinearArena(const LinearArena&) = delete;
    LinearArena& operator=(const LinearArena&) = delete;
    LinearArena(LinearArena&& other) noexcept;
    LinearArena& operator=(LinearArena&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_base != nullptr; }
    [[nodiscard]] void* Base() noexcept { return m_base; }
    [[nodiscard]] const void* Base() const noexcept { return m_base; }
    [[nodiscard]] size_t CapacityBytes() const noexcept { return m_capacity; }
    [[nodiscard]] size_t UsedBytes() const noexcept { return m_used; }
    [[nodiscard]] size_t BaseAlignment() const noexcept { return m_baseAlignment; }
    [[nodiscard]] uint64_t FailureCount() const noexcept { return m_failureCount; }

    [[nodiscard]] bool TryAllocate(size_t sizeBytes, size_t alignment, void*& out) noexcept;
    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment = 1) noexcept;

    void Reset() noexcept { m_used = 0; }
    [[nodiscard]] size_t Mark() const noexcept { return m_used; }
    [[nodiscard]] bool Rewind(size_t mark) noexcept {
        if (m_base == nullptr || mark > m_used) {
            return false;
        }
        m_used = mark;
        return true;
    }

private:
    void ReleaseStorage() noexcept;

    AllocatorContext m_allocator{};
    void* m_base = nullptr;
    size_t m_capacity = 0;
    size_t m_used = 0;
    size_t m_baseAlignment = 64;
    uint64_t m_failureCount = 0;
};

inline LinearArena::LinearArena(AllocatorContext allocator, size_t capacityBytes, size_t baseAlignment) noexcept
    : m_allocator(allocator), m_baseAlignment(baseAlignment) {
    if (!allocator.IsValid() || capacityBytes == 0 || !IsValidAlignment(baseAlignment)) {
        return;
    }
    void* base = allocator.AllocateRaw(capacityBytes, baseAlignment);
    if (base == nullptr) {
        return;
    }
    if ((reinterpret_cast<uintptr_t>(base) & (baseAlignment - 1)) != 0) {
        allocator.DeallocateRaw(base, capacityBytes, baseAlignment);
        return;
    }
    m_base = base;
    m_capacity = capacityBytes;
}

inline LinearArena::~LinearArena() { ReleaseStorage(); }

inline void LinearArena::ReleaseStorage() noexcept {
    if (m_base != nullptr) {
        if (m_allocator.IsValid()) {
            m_allocator.DeallocateRaw(m_base, m_capacity, m_baseAlignment);
        }
        m_base = nullptr;
    }
    m_capacity = 0;
    m_used = 0;
}

inline LinearArena::LinearArena(LinearArena&& other) noexcept
    : m_allocator(other.m_allocator), m_base(other.m_base), m_capacity(other.m_capacity), m_used(other.m_used),
      m_baseAlignment(other.m_baseAlignment), m_failureCount(other.m_failureCount) {
    other.m_base = nullptr;
    other.m_capacity = 0;
    other.m_used = 0;
    other.m_failureCount = 0;
}

inline LinearArena& LinearArena::operator=(LinearArena&& other) noexcept {
    if (this != &other) {
        ReleaseStorage();
        m_allocator = other.m_allocator;
        m_base = other.m_base;
        m_capacity = other.m_capacity;
        m_used = other.m_used;
        m_baseAlignment = other.m_baseAlignment;
        m_failureCount = other.m_failureCount;
        other.m_base = nullptr;
        other.m_capacity = 0;
        other.m_used = 0;
        other.m_failureCount = 0;
    }
    return *this;
}

inline bool LinearArena::TryAllocate(size_t sizeBytes, size_t alignment, void*& out) noexcept {
    if (m_base == nullptr || !IsValidAlignment(alignment) || alignment > m_baseAlignment) {
        ++m_failureCount;
        return false;
    }
    size_t aligned = 0;
    if (!AlignUpChecked(m_used, alignment, aligned)) {
        ++m_failureCount;
        return false;
    }
    if (aligned > m_capacity || sizeBytes > m_capacity - aligned) {
        ++m_failureCount;
        return false;
    }
    unsigned char* base = static_cast<unsigned char*>(m_base);
    out = static_cast<void*>(base + aligned);
    if (sizeBytes != 0) {
        m_used = aligned + sizeBytes;
    }
    return true;
}

inline void* LinearArena::Allocate(size_t sizeBytes, size_t alignment) noexcept {
    void* result = nullptr;
    if (!TryAllocate(sizeBytes, alignment, result)) {
        return nullptr;
    }
    return result;
}

} // namespace nova
