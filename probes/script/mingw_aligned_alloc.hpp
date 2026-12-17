#pragma once

// MinGW/w64devkit MSVCRT compatibility shim via daScript's official DAS_ALIGNED_ALLOC hook.
// w64devkit targets MSVCRT (< 0x900), which lacks _aligned_msize in <malloc.h> and libmsvcrt.a.
// Zero modifications to locked upstream daScript sources are needed.
#if defined(__MINGW32__) && !defined(_UCRT) && !defined(DAS_ALIGNED_ALLOC)
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define DAS_ALIGNED_ALLOC 1
#define DAS_ALLOC_ALIGNMENT_WIN 64

namespace nova::das_compat {

struct alignas(16) AlignedHeader {
    void* rawPtr;
    size_t requestedSize;
};

static_assert(sizeof(AlignedHeader) == 16);

} // namespace nova::das_compat

inline size_t das_alloc_alignment(size_t size) {
    if (size >= 2u * 1024u * 1024u) {
        return 2u * 1024u * 1024u;
    }
    if (size >= 2048u) {
        return 64u;
    }
    return 16u;
}

inline void* das_aligned_alloc16(size_t size) {
    constexpr size_t kAlign = 64u;
    constexpr size_t kOverhead = kAlign + sizeof(nova::das_compat::AlignedHeader);
    if (size == 0u || size > SIZE_MAX - kOverhead) {
        return nullptr;
    }
    void* raw = malloc(size + kOverhead);
    if (!raw) {
        return nullptr;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(raw);
    const uintptr_t aligned =
        (base + sizeof(nova::das_compat::AlignedHeader) + (kAlign - 1u)) & ~static_cast<uintptr_t>(kAlign - 1u);
    auto* header = reinterpret_cast<nova::das_compat::AlignedHeader*>(aligned) - 1;
    header->rawPtr = raw;
    header->requestedSize = size;
    return reinterpret_cast<void*>(aligned);
}

inline void das_aligned_free16(void* ptr) {
    if (!ptr) {
        return;
    }
    const auto* header = reinterpret_cast<const nova::das_compat::AlignedHeader*>(ptr) - 1;
    free(header->rawPtr);
}

inline size_t das_aligned_memsize(void* ptr) {
    if (!ptr) {
        return 0u;
    }
    const auto* header = reinterpret_cast<const nova::das_compat::AlignedHeader*>(ptr) - 1;
    return header->requestedSize;
}
#endif
