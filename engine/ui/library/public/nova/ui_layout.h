#ifndef NOVA_UI_LAYOUT_H
#define NOVA_UI_LAYOUT_H

#include <stdint.h>

#if defined(_WIN32)
#if defined(NOVA_UI_BINDING_EXPORTS)
#define NOVA_UI_API __declspec(dllexport)
#else
#define NOVA_UI_API __declspec(dllimport)
#endif
#define NOVA_UI_CALL __cdecl
#else
#if defined(NOVA_UI_BINDING_EXPORTS) && defined(__GNUC__)
#define NOVA_UI_API __attribute__((visibility("default")))
#else
#define NOVA_UI_API
#endif
#define NOVA_UI_CALL
#endif

#ifdef __cplusplus
#define NOVA_UI_NOEXCEPT noexcept
extern "C" {
#else
#define NOVA_UI_NOEXCEPT
#endif

typedef struct NovaUiLayout NovaUiLayout;

#define NOVA_UI_NONE UINT32_MAX

enum {
    NOVA_UI_ABI = 1,
    NOVA_UI_OK = 0,
    NOVA_UI_INVALID_ARGUMENT = 1,
    NOVA_UI_INVALID_TREE = 2,
    NOVA_UI_INVALID_ACTION = 3,
    NOVA_UI_MISSING_RESOURCE = 4,
    NOVA_UI_MEASURE_FAILED = 5,
    NOVA_UI_CAPACITY = 6,
    NOVA_UI_STALE = 7,
    NOVA_UI_NOT_PRESENTED = 8,
    NOVA_UI_UNAVAILABLE = 9,
    NOVA_UI_REENTRANT = 10,
    NOVA_UI_INCOMPATIBLE_ABI = 11
};

// Use natural alignment. All strings are UTF-8 byte spans, with no trailing NUL.
// All input storage is borrowed only during the call. Pass valid, disjoint ranges.
typedef struct NovaUiUtf8 {
    const char* data;
    uint32_t size;
} NovaUiUtf8;

enum {
    NOVA_UI_PANEL = 0,
    NOVA_UI_BUTTON = 1,
    NOVA_UI_TEXT = 2,
    NOVA_UI_IMAGE = 3,
    NOVA_UI_EFFECT_SLOT = 4,
    NOVA_UI_SCROLL = 5,
    NOVA_UI_LIST = 6,
    NOVA_UI_TEXT_INPUT = 7,
    NOVA_UI_LAYER = 8
};

enum { NOVA_UI_STACK = 0, NOVA_UI_ROW = 1, NOVA_UI_COLUMN = 2 };

enum { NOVA_UI_START = 0, NOVA_UI_CENTER = 1, NOVA_UI_END = 2, NOVA_UI_STRETCH = 3 };

enum { NOVA_UI_PASS = 0, NOVA_UI_BLOCK = 1, NOVA_UI_RECEIVE = 2 };

enum { NOVA_UI_ALPHA = 0, NOVA_UI_OPAQUE = 1, NOVA_UI_ADDITIVE = 2, NOVA_UI_PREMULTIPLIED_ALPHA = 3 };

enum { NOVA_UI_NO_ACTION = 0, NOVA_UI_INVOKE = 1 };

enum {
    NOVA_UI_COLOR = 1,
    NOVA_UI_FAMILY = 2,
    NOVA_UI_FONT_SIZE = 4,
    NOVA_UI_WEIGHT = 8,
    NOVA_UI_PADDING = 16,
    NOVA_UI_GAP = 32,
    NOVA_UI_MOTION = 64
};

typedef struct NovaUiInsets {
    float left;
    float top;
    float right;
    float bottom;
} NovaUiInsets;

typedef struct NovaUiRect {
    float x;
    float y;
    float width;
    float height;
} NovaUiRect;

// Only mask-selected fields override the prior style. Color is 0xRRGGBBAA.
typedef struct NovaUiStyle {
    uint32_t mask;
    uint32_t color;
    NovaUiUtf8 family;
    float fontSize;
    uint32_t weight;
    float padding;
    float gap;
    float motionMs;
} NovaUiStyle;

// Node order is the submitted tree order. Parent uses NOVA_UI_NONE at the root.
// Width and height use -1 for automatic sizing. All boolean values are 0 or 1.
typedef struct NovaUiNode {
    uint64_t rootGuid;
    uint64_t instance;
    uint64_t generation;
    uint64_t localId;
    uint64_t component;
    const uint64_t* placements;
    uint32_t placementCount;
    uint32_t parent;
    uint32_t kind;
    uint32_t flow;
    uint32_t horizontal;
    uint32_t vertical;
    uint32_t input;
    uint32_t blend;
    uint32_t clip;
    uint32_t enabled;
    float x;
    float y;
    float width;
    float height;
    float minWidth;
    float minHeight;
    float maxWidth;
    float maxHeight;
    float opacity;
    NovaUiStyle local;
    NovaUiStyle instanceStyle;
    NovaUiUtf8 text;
    uint64_t payload;
    uint64_t action;
    uint32_t signature;
    uint32_t wrap;
} NovaUiNode;

typedef struct NovaUiRequest {
    const NovaUiNode* nodes;
    uint32_t count;
    uint32_t nodeBytes;
    uint64_t frame;
    uint64_t version;
    uint64_t bindingGeneration;
    uint64_t target;
    uint64_t targetGeneration;
    float width;
    float height;
    float scale;
    NovaUiInsets safe;
    NovaUiStyle theme;
    NovaUiUtf8 language;
} NovaUiRequest;

typedef struct NovaUiReceipt {
    uint64_t frame;
    uint64_t version;
    uint64_t target;
    uint64_t targetGeneration;
    uint64_t submission;
    uint32_t presented;
} NovaUiReceipt;

// Numeric projection in request order. Look up variable-sized source data
// (placement paths, text, and style families) by row in the matching request
// revision. No pointers into the service or the input cross back to the caller.
typedef struct NovaUiRow {
    uint64_t rootGuid;
    uint64_t instance;
    uint64_t generation;
    uint64_t localId;
    uint64_t component;
    uint64_t payload;
    uint64_t action;
    uint32_t parent;
    uint32_t kind;
    uint32_t input;
    uint32_t blend;
    uint32_t enabled;
    float m00;
    float m01;
    float m02;
    float m10;
    float m11;
    float m12;
    NovaUiRect bounds;
    NovaUiRect clip;
    float opacity;
    uint32_t color;
    float fontSize;
    uint32_t weight;
    float padding;
    float gap;
    float motionMs;
    uint32_t themeMask;
    uint32_t localMask;
    uint32_t instanceMask;
    float textWidth;
    float textHeight;
    float baseline;
    uint32_t lines;
    uint32_t fallbacks;
} NovaUiRow;

typedef struct NovaUiSnapshot {
    uint64_t frame;
    uint64_t version;
    uint64_t bindingGeneration;
    uint64_t target;
    uint64_t targetGeneration;
    uint64_t submission;
    uint32_t count;
} NovaUiSnapshot;

typedef struct NovaUiHit {
    uint32_t input;
    uint32_t row;
    uint64_t action;
} NovaUiHit;

// Each handle owns one native layout service. Serialize operations on the owner
// thread. Destroy once, after the last call. Only a successful create writes out.
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_create(uint32_t abi, uint32_t requestSize, uint32_t nodeSize,
                                                 uint32_t rowSize, NovaUiLayout** out) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_destroy(NovaUiLayout* layout) NOVA_UI_NOEXCEPT;

// Submit a contiguous batch. nodeBytes is the available byte length at nodes.
// Only a matching successful presentation publishes new hit geometry and focus.
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_prepare(NovaUiLayout* layout, const NovaUiRequest* request) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_present(NovaUiLayout* layout, const NovaUiReceipt* receipt) NOVA_UI_NOEXCEPT;

// shown=0 reads the candidate, shown=1 the last presentation. On insufficient
// capacity, out reports the required row count and no rows are written. Other
// failures leave outputs untouched. A null row buffer requires zero capacity.
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_snapshot(const NovaUiLayout* layout, uint32_t shown, NovaUiRow* rows,
                                                   uint32_t capacity, NovaUiSnapshot* out) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_hit_test(const NovaUiLayout* layout, float x, float y,
                                                   NovaUiHit* out) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_focus(NovaUiLayout* layout, uint32_t row) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_focused(const NovaUiLayout* layout, uint32_t* out) NOVA_UI_NOEXCEPT;
NOVA_UI_API uint32_t NOVA_UI_CALL nova_ui_invalidate(NovaUiLayout* layout) NOVA_UI_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef NOVA_UI_NOEXCEPT
#undef NOVA_UI_CALL
#undef NOVA_UI_API
#endif
