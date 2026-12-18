#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../hash/hash.hpp"
#include "string_view.hpp"
#include "utf8.hpp"

namespace nova {

// Owning UTF-8 byte string (TEXT-02). Content may contain embedded NUL bytes;
// C-string entry points reject embedded NUL and return false/nullptr without
// modifying the existing value. Allocation failure preserves the old value.
class String {
public:
    String() noexcept = default;
    explicit String(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~String() { Release(); }

    String(const String&) = delete;
    String& operator=(const String&) = delete;

    String(String&& other) noexcept
        : m_allocator(other.m_allocator), m_data(other.m_data), m_size(other.m_size),
          m_capacity(other.m_capacity), m_generation(other.m_generation) {
        other.m_data = nullptr;
        other.m_size = 0;
        other.m_capacity = 0;
        other.m_generation = 0;
    }
    String& operator=(String&& other) noexcept {
        if (this != &other) {
            const AllocatorContext oldAllocator = m_allocator;
            char* const oldData = m_data;
            const size_t oldCapacity = m_capacity;
            m_allocator = other.m_allocator;
            m_data = other.m_data;
            m_size = other.m_size;
            m_capacity = other.m_capacity;
            m_generation = other.m_generation;
            other.m_data = nullptr;
            other.m_size = 0;
            other.m_capacity = 0;
            other.m_generation = 0;
            if (oldData != nullptr && oldAllocator.IsValid()) {
                size_t oldBytes = 0;
                if (CheckAddSize(oldCapacity, 1, oldBytes)) {
                    oldAllocator.DeallocateRaw(oldData, oldBytes, 1);
                }
            }
        }
        return *this;
    }

    [[nodiscard]] bool TryAssign(StringView view) noexcept {
        if (view.Size() == 0) {
            m_size = 0;
            if (m_data != nullptr) {
                m_data[0] = '\0';
            }
            return true;
        }
        size_t aliasOffset = 0;
        const bool aliased = TryAliasOffset(view, aliasOffset);
        if (!EnsureCapacity(view.Size())) {
            return false;
        }
        const char* src = aliased ? (m_data + aliasOffset) : view.Data();
        memmove(m_data, src, view.Size());
        m_size = view.Size();
        m_data[m_size] = '\0';
        return true;
    }

    [[nodiscard]] bool TryAppend(StringView view) noexcept {
        if (view.Size() == 0) {
            return true;
        }
        size_t newSize = 0;
        if (!CheckAddSize(m_size, view.Size(), newSize)) {
            return false;
        }
        size_t aliasOffset = 0;
        const bool aliased = TryAliasOffset(view, aliasOffset);
        if (!EnsureCapacity(newSize)) {
            return false;
        }
        const char* src = aliased ? (m_data + aliasOffset) : view.Data();
        memmove(m_data + m_size, src, view.Size());
        m_size = newSize;
        m_data[m_size] = '\0';
        return true;
    }

    // Zero-terminated interface: rejects content with embedded NUL bytes.
    [[nodiscard]] bool TryAssignCString(StringView view) noexcept {
        if (view.ContainsEmbeddedNul()) {
            return false;
        }
        return TryAssign(view);
    }

    [[nodiscard]] bool TryAppendCString(StringView view) noexcept {
        if (view.ContainsEmbeddedNul()) {
            return false;
        }
        return TryAppend(view);
    }

    [[nodiscard]] bool TryCopyFrom(const String& other) noexcept { return TryAssign(other.View()); }

    // Ensures storage can hold at least newCapacity bytes (excluding trailing NUL)
    // without further reallocation. Preserves existing content and state on failure.
    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        if (newCapacity <= m_capacity) {
            return true;
        }
        return ReallocateTo(newCapacity);
    }

    [[nodiscard]] bool operator==(const String& other) const noexcept { return View() == other.View(); }
    [[nodiscard]] bool operator!=(const String& other) const noexcept { return !(*this == other); }
    [[nodiscard]] bool operator==(StringView other) const noexcept { return View() == other; }
    [[nodiscard]] bool operator!=(StringView other) const noexcept { return !(*this == other); }

    [[nodiscard]] bool ContainsEmbeddedNul() const noexcept {
        if (m_data == nullptr) {
            return false;
        }
        for (size_t i = 0; i < m_size; ++i) {
            if (m_data[i] == '\0') {
                return true;
            }
        }
        return false;
    }

    // Returns a NUL-terminated pointer, or nullptr when the value contains an
    // embedded NUL byte (or the allocator is not usable and content is absent).
    [[nodiscard]] const char* TryCStr() const noexcept {
        if (ContainsEmbeddedNul()) {
            return nullptr;
        }
        return m_data != nullptr ? m_data : "";
    }

    [[nodiscard]] const char* Data() const noexcept { return m_data != nullptr ? m_data : ""; }
    [[nodiscard]] StringView View() const noexcept { return StringView(m_data, m_size); }
    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_size == 0; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] Utf8Validation CheckUtf8() const noexcept { return ValidateUtf8(m_data, m_size); }
    [[nodiscard]] uint64_t StorageGeneration() const noexcept { return m_generation; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

    void Clear() noexcept {
        m_size = 0;
        if (m_data != nullptr) {
            m_data[0] = '\0';
        }
    }

    void Release() noexcept {
        if (m_data != nullptr) {
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckAddSize(m_capacity, 1, bytes)) {
                    m_allocator.DeallocateRaw(m_data, bytes, 1);
                }
            }
        }
        m_data = nullptr;
        m_size = 0;
        m_capacity = 0;
        m_generation = 0;
    }

private:
    [[nodiscard]] bool TryAliasOffset(StringView view, size_t& outOffset) const noexcept {
        if (m_data == nullptr || view.Data() == nullptr || m_capacity == 0) {
            return false;
        }
        const uintptr_t base = reinterpret_cast<uintptr_t>(m_data);
        const uintptr_t end = base + m_capacity + 1;
        const uintptr_t ptr = reinterpret_cast<uintptr_t>(view.Data());
        if (ptr >= base && ptr < end) {
            outOffset = static_cast<size_t>(ptr - base);
            return true;
        }
        return false;
    }

    [[nodiscard]] bool ReallocateTo(size_t newCapacity) noexcept {
        if (!m_allocator.IsValid()) {
            return false;
        }
        size_t allocationBytes = 0;
        if (!CheckAddSize(newCapacity, 1, allocationBytes)) {
            return false;
        }
        void* candidate = m_allocator.AllocateRaw(allocationBytes, 1);
        if (candidate == nullptr) {
            return false;
        }
        char* newData = static_cast<char*>(candidate);
        if (m_size != 0 && m_data != nullptr) {
            memcpy(newData, m_data, m_size);
        }
        newData[m_size] = '\0';
        if (m_data != nullptr) {
            size_t oldBytes = 0;
            if (CheckAddSize(m_capacity, 1, oldBytes)) {
                m_allocator.DeallocateRaw(m_data, oldBytes, 1);
            }
        }
        m_data = newData;
        m_capacity = newCapacity;
        ++m_generation;
        return true;
    }

    [[nodiscard]] bool EnsureCapacity(size_t requiredBytes) noexcept {
        if (requiredBytes <= m_capacity) {
            return true;
        }
        if (!m_allocator.IsValid()) {
            return false;
        }
        size_t newCapacity = m_capacity == 0 ? requiredBytes : m_capacity;
        while (newCapacity < requiredBytes) {
            size_t doubled = 0;
            if (!CheckAddSize(newCapacity, newCapacity, doubled)) {
                newCapacity = requiredBytes;
                break;
            }
            newCapacity = doubled;
        }
        return ReallocateTo(newCapacity);
    }

    AllocatorContext m_allocator{};
    char* m_data = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
    uint64_t m_generation = 0;
};

[[nodiscard]] inline uint64_t HashKey(const String& key) noexcept { return Fnv1a64(key.View()); }

} // namespace nova
