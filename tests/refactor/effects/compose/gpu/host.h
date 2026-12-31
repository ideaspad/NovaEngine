#pragma once

#include <stdint.h>

#ifdef NOVA_COMPOSE_BUILD
#define NOVA_COMPOSE_API __declspec(dllexport)
#else
#define NOVA_COMPOSE_API __declspec(dllimport)
#endif

#ifdef __cplusplus
#define NOVA_COMPOSE_NOEXCEPT noexcept
extern "C" {
#else
#define NOVA_COMPOSE_NOEXCEPT
#endif

// Sequential PaintQuad layout. Row is attribution only. Array position determines paint order.
typedef struct NovaComposeQuad {
    uint64_t guid;
    uint64_t slice;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t rgba;
    uint32_t row;
} NovaComposeQuad;

typedef struct NovaComposeReceipt {
    uint64_t frame;
    uint64_t device;
    uint64_t epoch;
    uint64_t completion;
    uint64_t mount;
    uint32_t vendor;
    uint32_t adapter;
    uint32_t records;
    uint32_t drawCalls;
    uint32_t submitted;
    uint32_t readback;
    uint32_t presented;
    uint32_t status;
} NovaComposeReceipt;

// Synchronous, one owner thread from Open through Close. UTF-8 strings.
// Return 0 on success, 1 for rejected input or state, 2 for host or rendering failure.
NOVA_COMPOSE_API uint32_t __cdecl NovaComposeOpen(const char* contentDir, const char* compatibility,
                                                  const char* delivery) NOVA_COMPOSE_NOEXCEPT;

// Top-left, tightly packed 960 x 540 RGBA8. Rejected input leaves a zero receipt,
// the destination untouched and no frame started. After submission inspect each result flag.
NOVA_COMPOSE_API uint32_t __cdecl NovaComposeDraw(const NovaComposeQuad* quads, uint32_t count, uint8_t* rgba,
                                                  uint32_t bytes, NovaComposeReceipt* out) NOVA_COMPOSE_NOEXCEPT;

NOVA_COMPOSE_API uint32_t __cdecl NovaComposeClose(void) NOVA_COMPOSE_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_COMPOSE_NOEXCEPT
#undef NOVA_COMPOSE_API
