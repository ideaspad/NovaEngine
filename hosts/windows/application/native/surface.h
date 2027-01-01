#ifndef NOVA_WINDOWS_APPLICATION_SURFACE_H
#define NOVA_WINDOWS_APPLICATION_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef NOVA_SURFACE_BUILD
#define NOVA_SURFACE_API __declspec(dllexport)
#else
#define NOVA_SURFACE_API __declspec(dllimport)
#endif

#ifdef __cplusplus
#define NOVA_SURFACE_NOEXCEPT noexcept
extern "C" {
#else
#define NOVA_SURFACE_NOEXCEPT
#endif

// Sequential Windows x64 ABI. The three flags describe independent outcomes,
// including when ViewDraw reports an error after submission.
typedef struct NovaSurfaceReceipt {
    uint64_t frame;
    uint64_t device;
    uint64_t epoch;
    uint64_t completion;
    uint32_t vendor;
    uint32_t adapter;
    uint32_t records;
    uint32_t drawCalls;
    uint32_t submitted;
    uint32_t readback;
    uint32_t presented;
} NovaSurfaceReceipt;

// Call synchronously on the HWND owner thread. Keep the HWND alive through
// ViewClose. String and buffer arguments are borrowed until return.
NOVA_SURFACE_API uint32_t __cdecl LiveOpen(void* window, uint32_t width, uint32_t height, const wchar_t* directory,
                                           const char* compatibilityHex, const char* deliveryHex,
                                           uint64_t firstGuid) NOVA_SURFACE_NOEXCEPT;
NOVA_SURFACE_API uint32_t __cdecl ViewDraw(const uint32_t* rows, uint32_t count, uint8_t* rgba, uint64_t bytes,
                                           NovaSurfaceReceipt* receipt) NOVA_SURFACE_NOEXCEPT;
NOVA_SURFACE_API uint32_t __cdecl ViewBlit(void* window, int32_t width, int32_t height, const uint8_t* bgra,
                                           int32_t bytes) NOVA_SURFACE_NOEXCEPT;
NOVA_SURFACE_API uint32_t __cdecl ViewClose(void) NOVA_SURFACE_NOEXCEPT;

#ifdef NOVA_SURFACE_PREVIEW
// Exactly 16 little-endian lengths, each followed by that many PNG bytes.
// A zero length preserves that slot. The first upload must supply every slot.
NOVA_SURFACE_API uint32_t __cdecl ViewImages(const uint8_t* batch, uint32_t bytes) NOVA_SURFACE_NOEXCEPT;
#endif

#ifdef __cplusplus
}
#endif
#undef NOVA_SURFACE_API
#undef NOVA_SURFACE_NOEXCEPT
#endif
