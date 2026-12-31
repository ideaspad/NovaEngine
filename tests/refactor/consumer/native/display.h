#pragma once

#include <stdint.h>

#ifdef NOVA_COUNTER_DISPLAY_BUILD
#define NOVA_COUNTER_API __declspec(dllexport)
#else
#define NOVA_COUNTER_API __declspec(dllimport)
#endif

#ifdef __cplusplus
#define NOVA_COUNTER_NOEXCEPT noexcept
extern "C" {
#else
#define NOVA_COUNTER_NOEXCEPT
#endif

// Sequential PaintQuad layout. Row is attribution only. Array position determines paint order.
typedef struct CounterQuad {
    uint64_t guid;
    uint64_t slice;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t rgba;
    uint32_t row;
} CounterQuad;

typedef struct CounterReceipt {
    uint64_t frame;
    uint64_t device;
    uint64_t epoch;
    uint64_t completion;
    uint64_t mount;
    uint64_t texture;
    uint32_t vendor;
    uint32_t adapter;
    uint32_t records;
    uint32_t drawCalls;
    uint32_t submitted;
    uint32_t readback;
    uint32_t presented;
    uint32_t status;
    int64_t beginQpc;
    int64_t endQpc;
} CounterReceipt;

typedef struct CounterInput {
    uint32_t message;
    int32_t x;
    int32_t y;
    uint32_t key;
    uint64_t serial;
    uint32_t injected;
} CounterInput;

// Synchronous owner-thread calls. A delivery supplies a UTF-8 directory and
// pinned digests. A source game passes nulls. Borrowed inputs live through return.
// 0 success, 1 invalid request, 2 host failure, 3 readback failure, 4 present failure.
NOVA_COUNTER_API uint32_t __cdecl CounterOpen(uint32_t visible, const char* content, const char* compatibility,
                                              const char* delivery) NOVA_COUNTER_NOEXCEPT;
NOVA_COUNTER_API uint32_t __cdecl CounterNext(CounterInput* out) NOVA_COUNTER_NOEXCEPT;
NOVA_COUNTER_API uint32_t __cdecl CounterSend(uint32_t message, int32_t x, int32_t y,
                                              CounterInput* out) NOVA_COUNTER_NOEXCEPT;

#ifndef NOVA_PACK_ONLY
// A pending image replaces the current image after a successful presentation.
NOVA_COUNTER_API uint32_t __cdecl CounterStage(uint64_t guid, uint64_t slice, const uint8_t* rgba, uint64_t size,
                                               uint32_t width, uint32_t height, uint32_t x, uint32_t y,
                                               uint32_t sliceWidth, uint32_t sliceHeight) NOVA_COUNTER_NOEXCEPT;
NOVA_COUNTER_API uint32_t __cdecl CounterDiscard(void) NOVA_COUNTER_NOEXCEPT;
#endif

// Redraw = 1 resubmits the last presented view without accepting new commands.
// A null pixel buffer with zero bytes skips capture. A full image uses 960 x 540
// RGBA8 pixels. Source builds can also exercise a short readback buffer.
// Preview only. Status 5 means submitted but occluded, with no readback error.
// Status 6 means a visible window was minimized before a new, uncaptured draw.
// No submission occurred for 6. Only the status and QPC fields are populated.
NOVA_COUNTER_API uint32_t __cdecl CounterDraw(const CounterQuad* quads, uint32_t count, uint32_t redraw, uint8_t* rgba,
                                              uint32_t bytes, CounterReceipt* out) NOVA_COUNTER_NOEXCEPT;
NOVA_COUNTER_API uint32_t __cdecl CounterClose(void) NOVA_COUNTER_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_COUNTER_NOEXCEPT
#undef NOVA_COUNTER_API
