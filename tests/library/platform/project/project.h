#ifndef NOVA_OUTFIT_PROJECT_H
#define NOVA_OUTFIT_PROJECT_H

#include <nova/language.h>

/* Private to the two game builds. The project owns this interface and both
   buffers. A call is synchronous and valid only during its Frame callback.
   Layout is in native uint32_t words. The first word is the project version. */
#define NOVA_OUTFIT_VERSION 0x4e560102u
#define NOVA_OUTFIT_EDGES 64u
#define NOVA_OUTFIT_INPUT (5u + NOVA_OUTFIT_EDGES)
#define NOVA_OUTFIT_COMMAND 24u

#if defined(_WIN32) && NOVA_LIBRARY_MANAGED
#define NOVA_OUTFIT_ENTRY __declspec(dllexport)
#else
#define NOVA_OUTFIT_ENTRY
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Input = version, current outfit, held key, captured pointer, count, ordered edges.
   Edge bits 0..7 = press/release/capture/uncapture (0..3), 8..15 = control code. */
NOVA_OUTFIT_ENTRY uint32_t NOVA_LANG_CALL NovaGameInput(const NovaLangScope* scope, uint32_t* input, uint32_t count);
/* Command = version, desired outfit, alpha, GUID, LocalId, batch count, bytes,
   ticks, frequency, managed flag, managed frame allocation, three GC counts,
   frame SDK calls, empty and single ticks. All 64-bit fields use two words, least significant first. */
NOVA_OUTFIT_ENTRY uint32_t NOVA_LANG_CALL NovaGameDraw(const NovaLangScope* scope, const uint32_t* command,
                                                       uint32_t count);

#ifdef __cplusplus
}

namespace nova::project {
[[nodiscard]] bool Clock(uint64_t& ticks) noexcept;
[[nodiscard]] uint64_t Frequency() noexcept;
} // namespace nova::project
#endif
#endif
