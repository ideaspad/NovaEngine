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

// State 0 ready, 1 still pending at timeout, 2 unsupported, 3 expired or map
// failure, 4 lost, 5 invalid identity or interval, 6 pending queue overflow.
// Begin and end are raw D3D12 ticks. Only a ready interval is a measurement.
typedef struct NovaComposeStamp {
    uint64_t frame;
    uint64_t device;
    uint64_t epoch;
    uint64_t completion;
    uint64_t begin;
    uint64_t end;
    uint64_t frequency;
    uint32_t state;
    uint32_t pendingPolls;
} NovaComposeStamp;

// Synchronous, one owner thread from Open through Close. UTF-8 strings.
// Return 0 on success, 1 for rejected input or state, 2 for host or rendering failure.
NOVA_COMPOSE_API uint32_t __cdecl NovaComposeOpen(const char* contentDir, const char* compatibility,
                                                  const char* delivery) NOVA_COMPOSE_NOEXCEPT;

// Top-left, tightly packed 960 x 540 RGBA8, or null with zero bytes to skip
// pixel readback in cost runs. Rejected input leaves a zero receipt,
// the destination untouched and no frame started. After submission inspect each result flag.
NOVA_COMPOSE_API uint32_t __cdecl NovaComposeDraw(const NovaComposeQuad* quads, uint32_t count, uint8_t* rgba,
                                                  uint32_t bytes, NovaComposeReceipt* out) NOVA_COMPOSE_NOEXCEPT;

// After each draw collect completed stamps in FIFO order with drain = 0 and
// capacity >= 16. At a phase boundary use drain = 1 once to collect all outstanding
// stamps with a shared 2 s timeout. The plain profile always returns zero stamps.
NOVA_COMPOSE_API uint32_t __cdecl NovaComposePoll(NovaComposeStamp* stamps, uint32_t capacity, uint32_t* count,
                                                  uint32_t drain) NOVA_COMPOSE_NOEXCEPT;

NOVA_COMPOSE_API uint32_t __cdecl NovaComposeClose(void) NOVA_COMPOSE_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_COMPOSE_NOEXCEPT
#undef NOVA_COMPOSE_API
