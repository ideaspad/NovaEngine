#ifndef NOVA_UI_CONTROLS_H
#define NOVA_UI_CONTROLS_H

#include <nova/ui_layout.h>

#if defined(_WIN32)
#if defined(NOVA_UI_BINDING_EXPORTS)
#define NOVA_UI_CONTROLS_API __declspec(dllexport)
#else
#define NOVA_UI_CONTROLS_API __declspec(dllimport)
#endif
#define NOVA_UI_CONTROLS_CALL __cdecl
#else
#if defined(NOVA_UI_BINDING_EXPORTS) && defined(__GNUC__)
#define NOVA_UI_CONTROLS_API __attribute__((visibility("default")))
#else
#define NOVA_UI_CONTROLS_API
#endif
#define NOVA_UI_CONTROLS_CALL
#endif

#ifdef __cplusplus
#define NOVA_UI_CONTROLS_NOEXCEPT noexcept
extern "C" {
#else
#define NOVA_UI_CONTROLS_NOEXCEPT
#endif

enum {
    NOVA_UI_CONTROLS_ABI = 1,
    NOVA_UI_MAX_EVENTS = 65536,
    NOVA_UI_PRESS = 1,
    NOVA_UI_RELEASE = 2,
    NOVA_UI_KEY = 3,
    NOVA_UI_BLUR = 4,
    NOVA_UI_SCROLL_TO = 5,
    NOVA_UI_REQUEST_IMAGE = 6,
    NOVA_UI_RESOLVE_IMAGE = 7,
    NOVA_UI_COMPOSITION = 8,
    NOVA_UI_COMMIT = 9,
    NOVA_UI_CANCEL = 10
};

enum {
    NOVA_UI_KEY_NEXT = 0,
    NOVA_UI_KEY_PREVIOUS = 1,
    NOVA_UI_KEY_ENTER = 2,
    NOVA_UI_KEY_ESCAPE = 3,
    NOVA_UI_KEY_BACKSPACE = 4
};

enum { NOVA_UI_IMAGE_EMPTY = 0, NOVA_UI_IMAGE_PENDING = 1, NOVA_UI_IMAGE_READY = 2, NOVA_UI_IMAGE_FAILED = 3 };

// Zero-initialize each event. Pointer events use slots 0..63 and target pixels.
// Scroll uses a shown row and a logical offset. Resolve uses the complete image
// ticket from RequestImage, with resource=0 for failure. Composition, commit
// and cancel require the current keyboard token. Input text is borrowed UTF-8.
typedef struct NovaUiControlEvent {
    uint32_t kind;
    uint32_t row;
    uint32_t pointer;
    uint32_t key;
    float x;
    float y;
    float offset;
    uint32_t reserved;
    uint64_t token;
    uint64_t imageKey;
    uint64_t resource;
    NovaUiUtf8 text;
} NovaUiControlEvent;

// Only release and key can return an action. A rejected operation has no
// action or image ticket. Row numbers refer to the same presented snapshot.
typedef struct NovaUiControlResult {
    uint32_t status;
    uint32_t reserved;
    NovaUiHit hit;
    uint64_t token;
    uint64_t imageKey;
    uint32_t row;
    uint32_t reserved2;
} NovaUiControlResult;

typedef struct NovaUiControlState {
    uint64_t keyboardToken;
    uint32_t keyboardRow;
    uint32_t requested;
    NovaUiRect area;
    uint64_t imageKey;
    uint64_t generation;
    uint64_t resource;
    uint32_t imageState;
    float offset;
    uint32_t textSize;
    uint32_t preeditSize;
} NovaUiControlState;

// Both calls use the original handle on its owner thread. All buffers are
// disjoint and valid only for the duration of the call. Pass exact byte sizes
// for the two arrays (count * sizeof(element)) and for the state structure.
// A batch transport error leaves controls and results unchanged. A successful
// batch executes every event in order, including those after individual errors.
// Check each result.status before handling its action. Never replay the batch.
NOVA_UI_CONTROLS_API uint32_t NOVA_UI_CONTROLS_CALL
nova_ui_controls_batch(NovaUiLayout* layout, uint32_t abi, const NovaUiControlEvent* events, uint32_t eventBytes,
                       NovaUiControlResult* results, uint32_t resultBytes, uint32_t count) NOVA_UI_CONTROLS_NOEXCEPT;

// Use NOVA_UI_NONE to read only the keyboard. Capacities and returned sizes
// are UTF-8 bytes without a terminator. A null buffer requires zero capacity.
// On NOVA_UI_CAPACITY the state reports both sizes and neither string is copied.
// Other errors leave all output storage untouched.
NOVA_UI_CONTROLS_API uint32_t NOVA_UI_CONTROLS_CALL nova_ui_controls_read(
    const NovaUiLayout* layout, uint32_t abi, uint32_t row, NovaUiControlState* state, uint32_t stateBytes, char* text,
    uint32_t textCapacity, char* preedit, uint32_t preeditCapacity) NOVA_UI_CONTROLS_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_UI_CONTROLS_NOEXCEPT
#undef NOVA_UI_CONTROLS_CALL
#undef NOVA_UI_CONTROLS_API
#endif
