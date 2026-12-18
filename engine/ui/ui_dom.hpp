#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "math/transform2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "text/string_view.hpp"

namespace nova::ui {

// Fixed-capacity UTF-8 text buffer for trivially copyable DOM/event/model snapshots.
template <size_t Capacity>
struct UiFixedText {
    static_assert(Capacity >= 2u, "UiFixedText capacity must fit at least one byte and NUL");

    char data[Capacity]{};
    uint32_t length = 0u;

    void Clear() noexcept {
        data[0] = '\0';
        length = 0u;
    }

    void Assign(StringView view) noexcept {
        if (view.Data() == nullptr || view.Size() == 0u) {
            Clear();
            return;
        }
        const size_t copyLen = view.Size() < (Capacity - 1u) ? view.Size() : (Capacity - 1u);
        memcpy(data, view.Data(), copyLen);
        data[copyLen] = '\0';
        length = static_cast<uint32_t>(copyLen);
    }

    void Append(StringView view) noexcept {
        if (view.Data() == nullptr || view.Size() == 0u || static_cast<size_t>(length) >= (Capacity - 1u)) {
            return;
        }
        const size_t avail = (Capacity - 1u) - static_cast<size_t>(length);
        const size_t copyLen = view.Size() < avail ? view.Size() : avail;
        if (copyLen == 0u) {
            return;
        }
        memcpy(data + length, view.Data(), copyLen);
        length += static_cast<uint32_t>(copyLen);
        data[length] = '\0';
    }

    [[nodiscard]] const char* CStr() const noexcept { return data; }
    [[nodiscard]] StringView View() const noexcept { return StringView(data, length); }
    [[nodiscard]] bool IsEmpty() const noexcept { return length == 0u; }
    [[nodiscard]] bool Equals(StringView other) const noexcept { return View() == other; }
};

// Views borrow generated data for the duration of LoadBoundDocument only.
// Each document binds one frozen source type. Int64/Float64 transport requires
// an explicit exact-type GUID for a narrower display type.
enum class UiFieldType : uint8_t { Int32, Bool, Text, Float32 };
struct UiProperty {
    uint64_t id;
    StringView typeName;
    uint64_t exactTypeGuid;
    uint32_t flags;
    StringView defaultRepr;
};
struct UiBinding {
    uint64_t id;
    StringView model;
    StringView variable;
    StringView typeName;
    uint64_t exactTypeGuid;
    UiFieldType target = UiFieldType::Text;
};
struct UiActionBinding {
    StringView model;
    StringView callback;
    uint32_t actionId;
};
struct UiBindingError {
    UiFixedText<128> document{};
    UiFixedText<128> field{};
    uint64_t id = 0;
};

struct UiContextHandle {
    uint32_t slot = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return slot != 0u && generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const UiContextHandle& other) const noexcept {
        return slot == other.slot && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const UiContextHandle& other) const noexcept { return !(*this == other); }
};

struct UiDocumentHandle {
    uint32_t contextSlot = 0u;
    uint32_t contextGeneration = 0u;
    uint32_t documentGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return contextSlot != 0u && contextGeneration != 0u && documentGeneration != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiDocumentHandle& other) const noexcept {
        return contextSlot == other.contextSlot && contextGeneration == other.contextGeneration &&
               documentGeneration == other.documentGeneration;
    }
    [[nodiscard]] constexpr bool operator!=(const UiDocumentHandle& other) const noexcept { return !(*this == other); }
};

// Safe generational script handle for UI elements (MODEL-03).
// Closing the owning document increments documentGeneration, immediately invalidating all handles.
struct UiElementHandle {
    uint32_t slot = 0u;
    uint32_t generation = 0u;
    uint32_t documentGeneration = 0u;
    uint32_t contextSlot = 0u;
    uint32_t contextGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return slot != 0u && generation != 0u && documentGeneration != 0u && contextSlot != 0u &&
               contextGeneration != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiElementHandle& other) const noexcept {
        return slot == other.slot && generation == other.generation &&
               documentGeneration == other.documentGeneration && contextSlot == other.contextSlot &&
               contextGeneration == other.contextGeneration;
    }
    [[nodiscard]] constexpr bool operator!=(const UiElementHandle& other) const noexcept { return !(*this == other); }
};

struct UiRectI {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return width <= 0 || height <= 0; }
    [[nodiscard]] constexpr bool Contains(int32_t px, int32_t py) const noexcept {
        if (IsEmpty()) {
            return false;
        }
        const int64_t x0 = static_cast<int64_t>(x);
        const int64_t y0 = static_cast<int64_t>(y);
        const int64_t x1 = x0 + static_cast<int64_t>(width);
        const int64_t y1 = y0 + static_cast<int64_t>(height);
        return static_cast<int64_t>(px) >= x0 && static_cast<int64_t>(py) >= y0 &&
               static_cast<int64_t>(px) < x1 && static_cast<int64_t>(py) < y1;
    }
    [[nodiscard]] constexpr int32_t CenterX() const noexcept {
        const int64_t v = static_cast<int64_t>(x) + static_cast<int64_t>(width) / 2;
        if (v < INT32_MIN) {
            return INT32_MIN;
        }
        if (v > INT32_MAX) {
            return INT32_MAX;
        }
        return static_cast<int32_t>(v);
    }
    [[nodiscard]] constexpr int32_t CenterY() const noexcept {
        const int64_t v = static_cast<int64_t>(y) + static_cast<int64_t>(height) / 2;
        if (v < INT32_MIN) {
            return INT32_MIN;
        }
        if (v > INT32_MAX) {
            return INT32_MAX;
        }
        return static_cast<int32_t>(v);
    }
};

// Observable DOM node entry (MODEL-04, AI Probe introspection).
struct UiDomNodeSnapshot {
    UiFixedText<64> id{};
    UiFixedText<32> tag{};
    UiFixedText<256> text{};
    UiRectI hitRect{};
    bool visible = false;
    bool clickable = false;
    bool overflowsViewport = false;
    bool zeroSize = false;
    UiElementHandle handle{};
};

struct UiDomSnapshot {
    uint64_t layoutVersion = 0u;
    int32_t viewportWidth = 0;
    int32_t viewportHeight = 0;
    float dpr = 1.0f;
    Array<UiDomNodeSnapshot> nodes;
    uint32_t visibleCount = 0u;
    uint32_t hiddenCount = 0u;
    uint32_t overflowCount = 0u;

    [[nodiscard]] const UiDomNodeSnapshot* FindById(StringView id) const noexcept {
        for (size_t i = 0; i < nodes.Size(); ++i) {
            if (nodes.Data()[i].id.Equals(id)) {
                return &nodes.Data()[i];
            }
        }
        return nullptr;
    }
};

// Stage targeting for upstream UI action events (MODEL-02, docs/ui.md §2.3).
enum class UiDispatchStage : uint8_t {
    First = 0,
};

enum class UiActionArgType : uint8_t {
    None = 0,
    Int64 = 1,
    Float64 = 2,
    Bool = 3,
    Text = 4,
};

struct UiActionArg {
    UiActionArgType type = UiActionArgType::None;
    int64_t intValue = 0;
    double floatValue = 0.0;
    bool boolValue = false;
    UiFixedText<64> textValue{};
};

// Typed upstream business command copied out of RmlUi event callbacks (MODEL-02).
struct UiActionEvent {
    uint64_t worldKey = 0u;
    uint64_t targetTick = 0u;
    uint64_t sourceSequence = 0u;
    uint32_t actionId = 0u;
    uint64_t entityRef = 0u;
    UiDispatchStage targetStage = UiDispatchStage::First;
    UiFixedText<64> windowId{};
    UiFixedText<64> actionName{};
    UiFixedText<64> sourceElementId{};
    UiActionArg arg{};
};

// Modifier bitmask for keyboard/mouse/wheel input forwarding into RmlUi.
// Aligned 1:1 with nova::input::kMod* (engine/input/key_codes.hpp).
enum class UiKeyModifier : uint32_t {
    None = 0u,
    Shift = 1u << 0u,
    Ctrl = 1u << 1u,
    Alt = 1u << 2u,
    Meta = 1u << 3u,
};

// Explicit bridge-level external texture invalidation reasons (G11 / RFC-0012 Pillar 5-6).
// Distinct from UiWindowStack's UiTextureInvalidationReason to avoid namespace collision.
enum class UiBridgeTextureInvalidationReason : uint8_t {
    TextureReleased = 0u,
    GlyphPageEvicted = 1u,
    FontChanged = 2u,
    LocaleChanged = 3u,
    DocumentClosed = 4u,
    DeviceRebound = 5u,
};

using UiTextureInvalidatedFn = void (*)(void* userData, rhi::TextureHandle texture,
                                        UiBridgeTextureInvalidationReason reason) noexcept;

// Pluggable texture asset resolution descriptor for RmlUi LoadTexture -> asset registry / TextureHydrator.
// Keeps nova_ui decoupled from nova_asset per Architecture §5.
struct UiResolvedTextureAsset {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Span<const uint8_t> rgbaPixels{};
    bool isPremultiplied = true;
    rhi::TextureHandle externalTexture{};
    uint64_t assetVersion = 0u;
};

using UiTextureAssetResolveFn = bool (*)(void* userData, StringView path, UiResolvedTextureAsset& outAsset) noexcept;

// IME composition state separating preedit candidates from committed input value (FONT-06).
struct UiImeState {
    bool composing = false;
    UiFixedText<128> preeditText{};
    UiFixedText<256> committedValue{};
    UiFixedText<64> focusedElementId{};
    int32_t caretPos = 0;
};

struct UiTextMetrics {
    uint32_t pageMask = 0u;
    int32_t widthPx = 0;
    int32_t lineHeightPx = 0;
    int32_t ascentPx = 0;
    int32_t descentPx = 0;
    uint32_t codepointCount = 0u;
    uint32_t cjkCount = 0u;
    uint32_t asciiCount = 0u;
    uint32_t missingCount = 0u;
    uint32_t utf8Errors = 0u;
    uint32_t actualFontId = 0u;
    float actualScale = 1.0f;
};

struct UiDrawRecord {
    uint64_t geometryHandle = 0u;
    uint64_t textureHandle = 0u;
    rhi::BufferHandle vertexBuffer{};
    rhi::BufferHandle indexBuffer{};
    rhi::TextureHandle rhiTexture{};
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    float translationX = 0.0f;
    float translationY = 0.0f;
    bool scissorEnabled = false;
    rhi::Rect2D scissorRect{};
    bool hasCustomTransform = false;
    Mat3 transform = Mat3::Identity();
};

struct UiRenderStats {
    uint64_t geometryRequests = 0u;
    uint64_t geometryCacheHits = 0u;
    uint64_t cpuTransformBytes = 0u;
    uint64_t geometryUploadBytes = 0u;
    uint64_t textureUploadBytes = 0u;
    uint64_t clipRejections = 0u;
    uint64_t submissionRejections = 0u;
    uint64_t pageSamples = 0u;
    uint64_t glyphPageFullRebuilds = 0u;
    uint64_t glyphPageDirtyUploads = 0u;
    uint64_t glyphPageDirtyUploadBytes = 0u;
    uint64_t regularWaitIdleCount = 0u;

    uint32_t compiledGeometries = 0u;
    uint32_t activeGeometries = 0u;
    uint32_t releasedGeometries = 0u;
    uint32_t deferredPendingGeometries = 0u;
    uint32_t deferredDestroyedGeometries = 0u;
    uint32_t epochRebuiltGeometries = 0u;
    uint32_t invalidIndexRejections = 0u;
    uint32_t staleTextureRejections = 0u;
    uint32_t staleGeometryRejections = 0u;
    uint32_t drawCommandsLastFrame = 0u;
    uint32_t verticesLastFrame = 0u;
    uint32_t indicesLastFrame = 0u;
    uint32_t scissorEnableCalls = 0u;
    uint32_t scissorDisableCalls = 0u;
    uint32_t scissorSetCalls = 0u;
    uint32_t transformSetCalls = 0u;
    uint32_t transformResetCalls = 0u;
    uint32_t texturesGenerated = 0u;
    uint32_t activeTextures = 0u;
    uint32_t texturesReleased = 0u;
    uint32_t graphics2DSubmissions = 0u;
    rhi::Rect2D lastScissorRect{};
};

struct UiContextStats {
    uint64_t dirtyNotifications = 0u;
    uint64_t layoutCount = 0u;
    uint64_t layoutVersion = 0u;
    uint64_t updatePassCount = 0u;
    uint64_t lateEventsIgnored = 0u;
    uint64_t inputBlockedBeforeLayoutCount = 0u;
    uint64_t duplicateActionEventsDropped = 0u;
    uint64_t hiddenClickRejections = 0u;
    uint64_t modalBlockedClicks = 0u;
    uint64_t malformedStyleRejections = 0u;
    uint64_t fileLoadFailures = 0u;
    uint64_t fontVersionBumps = 0u;
    uint64_t generateStringCalls = 0u;
};

struct UiStaleTextureTestResult {
    uint64_t oldHandle = 0u;
    uint64_t newHandle = 0u;
    bool reusedSameSlot = false;
    bool staleRejected = false;
    bool newAccepted = false;
    uint32_t newTextureDrawHits = 0u;
    uint32_t staleRejectionCountAfter = 0u;
};

} // namespace nova::ui
