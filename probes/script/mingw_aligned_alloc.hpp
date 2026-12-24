#pragma once

// MinGW/w64devkit MSVCRT compatibility shim via daScript's official DAS_ALIGNED_ALLOC hook.
// w64devkit targets MSVCRT (< 0x900), which lacks _aligned_msize in <malloc.h> and libmsvcrt.a.
// Zero modifications to locked upstream daScript sources are needed.
#if (defined(__MINGW32__) && !defined(_UCRT) && !defined(DAS_ALIGNED_ALLOC)) || defined(NOVA_TEST_MINGW_ALIGNED_ALLOC)
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifndef DAS_ALIGNED_ALLOC
#define DAS_ALIGNED_ALLOC 1
#endif
#ifndef DAS_ALLOC_ALIGNMENT_WIN
#define DAS_ALLOC_ALIGNMENT_WIN 64
#endif

namespace nova::das_compat {

constexpr size_t kAlignedAllocAlignment = 64u;
constexpr uint64_t kAlignedHeaderMagic = 0x4E4F564144415331ULL;

struct alignas(16) AlignedHeader {
    uint64_t magic;
    void* rawPtr;
    size_t requestedSize;
    uintptr_t rawAddrCheck;
};

constexpr size_t kAlignedAllocOverhead = kAlignedAllocAlignment + sizeof(AlignedHeader);

static_assert(sizeof(AlignedHeader) == 32u);
static_assert(alignof(AlignedHeader) == 16u);
static_assert(kAlignedAllocAlignment >= sizeof(AlignedHeader));
static_assert((kAlignedAllocAlignment & (kAlignedAllocAlignment - 1u)) == 0u);
static_assert((kAlignedAllocAlignment % alignof(AlignedHeader)) == 0u);

[[nodiscard]] inline AlignedHeader* ValidateAlignedHeader(void* ptr) noexcept {
    if (ptr == nullptr) {
        return nullptr;
    }
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if (addr < sizeof(AlignedHeader) || (addr & (kAlignedAllocAlignment - 1u)) != 0u) {
        return nullptr;
    }
    auto* header = reinterpret_cast<AlignedHeader*>(addr - sizeof(AlignedHeader));
    if (header->magic != kAlignedHeaderMagic || header->rawPtr == nullptr) {
        return nullptr;
    }
    const uintptr_t rawAddr = reinterpret_cast<uintptr_t>(header->rawPtr);
    if ((rawAddr ^ static_cast<uintptr_t>(kAlignedHeaderMagic)) != header->rawAddrCheck) {
        return nullptr;
    }
    if (rawAddr > addr - sizeof(AlignedHeader)) {
        return nullptr;
    }
    if ((addr - rawAddr) > kAlignedAllocOverhead) {
        return nullptr;
    }
    return header;
}

} // namespace nova::das_compat

[[nodiscard]] inline size_t das_alloc_alignment(size_t size) noexcept {
    if (size >= 2u * 1024u * 1024u) {
        return 2u * 1024u * 1024u;
    }
    if (size >= 2048u) {
        return 64u;
    }
    return 16u;
}

[[nodiscard]] inline void* das_aligned_alloc16(size_t size) noexcept {
    constexpr size_t kAlign = nova::das_compat::kAlignedAllocAlignment;
    constexpr size_t kOverhead = nova::das_compat::kAlignedAllocOverhead;
    if (size == 0u || size > SIZE_MAX - kOverhead) {
        return nullptr;
    }
    void* raw = malloc(size + kOverhead);
    if (raw == nullptr) {
        return nullptr;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(raw);
    if (base > UINTPTR_MAX - kOverhead) {
        free(raw);
        return nullptr;
    }
    const uintptr_t aligned =
        (base + sizeof(nova::das_compat::AlignedHeader) + (kAlign - 1u)) & ~static_cast<uintptr_t>(kAlign - 1u);
    auto* header = reinterpret_cast<nova::das_compat::AlignedHeader*>(aligned - sizeof(nova::das_compat::AlignedHeader));
    header->magic = nova::das_compat::kAlignedHeaderMagic;
    header->rawPtr = raw;
    header->requestedSize = size;
    header->rawAddrCheck = base ^ static_cast<uintptr_t>(nova::das_compat::kAlignedHeaderMagic);
    return reinterpret_cast<void*>(aligned);
}

inline void das_aligned_free16(void* ptr) noexcept {
    nova::das_compat::AlignedHeader* header = nova::das_compat::ValidateAlignedHeader(ptr);
    if (header == nullptr) {
        return;
    }
    void* raw = header->rawPtr;
    header->magic = 0u;
    header->rawPtr = nullptr;
    header->requestedSize = 0u;
    header->rawAddrCheck = 0u;
    free(raw);
}

[[nodiscard]] inline size_t das_aligned_memsize(void* ptr) noexcept {
    const nova::das_compat::AlignedHeader* header = nova::das_compat::ValidateAlignedHeader(ptr);
    if (header == nullptr) {
        return 0u;
    }
    return header->requestedSize;
}
#endif
