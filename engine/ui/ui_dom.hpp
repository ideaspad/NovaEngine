#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "math/transform2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::ui {

class UiSystem;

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

// ---- Game UI Theme Token Registry & Transactional Theme Switch Types (C15/C16) ----

enum class UiThemeTokenKind : uint8_t {
    Color = 0,
    SpacingPx = 1,
    FontScale = 2,
};

struct UiThemeColor {
    uint8_t r = 0u;
    uint8_t g = 0u;
    uint8_t b = 0u;
    uint8_t a = 255u;

    [[nodiscard]] constexpr bool operator==(const UiThemeColor& other) const noexcept {
        return r == other.r && g == other.g && b == other.b && a == other.a;
    }
    [[nodiscard]] constexpr bool operator!=(const UiThemeColor& other) const noexcept { return !(*this == other); }
};

struct UiThemeToken {
    UiFixedText<64> name{};
    UiThemeTokenKind kind = UiThemeTokenKind::Color;
    UiThemeColor color{};
    float floatValue = 0.0f;

    [[nodiscard]] static UiThemeToken MakeColor(StringView tokenName, uint8_t r, uint8_t g, uint8_t b,
                                                uint8_t a = 255u) noexcept {
        UiThemeToken t{};
        t.name.Assign(tokenName);
        t.kind = UiThemeTokenKind::Color;
        t.color = UiThemeColor{r, g, b, a};
        return t;
    }

    [[nodiscard]] static UiThemeToken MakeSpacing(StringView tokenName, float spacingPx) noexcept {
        UiThemeToken t{};
        t.name.Assign(tokenName);
        t.kind = UiThemeTokenKind::SpacingPx;
        t.floatValue = spacingPx;
        return t;
    }

    [[nodiscard]] static UiThemeToken MakeFontScale(StringView tokenName, float fontScale) noexcept {
        UiThemeToken t{};
        t.name.Assign(tokenName);
        t.kind = UiThemeTokenKind::FontScale;
        t.floatValue = fontScale;
        return t;
    }
};

struct UiThemeDescriptor {
    StringView themeId{};
    Span<const UiThemeToken> tokens{};
    StringView stylesheetPathOrContent{};
    bool applyStylesheet = false;
    bool isInlineStylesheet = false;
    bool verifyCriticalHitTargets = true;
};

struct UiThemeState {
    UiFixedText<64> activeThemeId{};
    UiFixedText<64> pendingThemeId{};
    uint64_t themeGeneration = 0u;
    uint32_t registeredThemeCount = 0u;
    uint32_t activeTokenCount = 0u;
    bool hasPendingSwitch = false;
    bool pendingInvalidated = false;
};

// ---- Virtualized List / Recycled Viewport-Window Data-Model Controller (C15) ----

enum class UiVirtualListScrollAlign : uint8_t {
    Nearest = 0,
    Top = 1,
    Center = 2,
    Bottom = 3,
};

struct UiVirtualListConfig {
    AllocatorContext allocator{};
    float viewportHeightPx = 0.0f;
    float itemStridePx = 0.0f;
    uint32_t overscanRows = 2u;
    // Bounded recycled slot/DOM-node pool size. If 0, auto-sized from viewportHeightPx / itemStridePx + overscan.
    uint32_t maxPoolRows = 32u;
    uint32_t totalItemCount = 0u;
};

struct UiVirtualListRowBinding {
    uint32_t poolSlot = 0u;
    uint32_t itemIndex = 0u;
    uint64_t itemKey = 0u;
    uint64_t bindGeneration = 0u;
    float offsetPx = 0.0f;
    bool active = false;
    bool selected = false;
    bool isOverscan = false;
};

struct UiVirtualListRange {
    uint32_t totalItemCount = 0u;
    uint32_t visibleStart = 0u;
    uint32_t visibleEnd = 0u;
    uint32_t renderStart = 0u;
    uint32_t renderEnd = 0u;
    uint32_t activeSlotCount = 0u;
    uint32_t poolCapacity = 0u;
    bool truncatedByPoolCap = false;
    float viewportHeightPx = 0.0f;
    float itemStridePx = 0.0f;
    float scrollOffsetPx = 0.0f;
    float maxScrollOffsetPx = 0.0f;
    float totalHeightPx = 0.0f;
    float topSpacerPx = 0.0f;
    float bottomSpacerPx = 0.0f;
    int32_t selectedItemIndex = -1;
    uint64_t selectedItemKey = 0u;
    uint64_t revision = 0u;
};

struct UiVirtualListItemData {
    uint64_t stableKey = 0u;
    UiFixedText<128> primaryText{};
    UiFixedText<128> secondaryText{};
    int32_t badgeValue = 0;
    bool enabled = true;
};

using UiVirtualListItemProviderFn = bool (*)(void* userData, uint32_t itemIndex,
                                             UiVirtualListItemData& outItem) noexcept;

struct UiVirtualListStats {
    uint64_t scrollUpdates = 0u;
    uint64_t slotRecycles = 0u;
    uint64_t slotPreservedHits = 0u;
    uint64_t modelFieldWrites = 0u;
    uint64_t modelSyncCalls = 0u;
    uint64_t resizeEvents = 0u;
    uint64_t itemCountChanges = 0u;
    uint64_t asyncCommitsAccepted = 0u;
    uint64_t staleAsyncCommitsRejected = 0u;
    uint32_t peakActiveSlots = 0u;
    uint32_t poolCapacity = 0u;
};

struct UiVirtualListModelBindingConfig {
    UiSystem* uiSystem = nullptr;
    UiContextHandle context{};
    StringView modelName{};
    UiVirtualListItemProviderFn itemProvider = nullptr;
    void* itemProviderUserData = nullptr;
};

struct UiVirtualizedListImpl;

// Bounded-memory viewport-window virtualized list controller (inventory, chat, leaderboards).
// Maintains O(poolCapacity) recycled slots independent of totalItemCount (1,000+ items),
// with stable modular slot recycling, scroll clamping, dynamic insert/remove selection preservation,
// and diff-suppressed RmlUi DataModel synchronization (zero-STL public boundary per ADR-0012).
class UiVirtualizedListController {
public:
    static constexpr uint32_t kMaxOverscanRows = 32u;
    static constexpr uint32_t kMaxBoundPoolRows = 64u;
    static constexpr uint32_t kMaxPoolRowsHardLimit = 256u;

    UiVirtualizedListController() noexcept = default;
    ~UiVirtualizedListController();
    UiVirtualizedListController(const UiVirtualizedListController&) = delete;
    UiVirtualizedListController& operator=(const UiVirtualizedListController&) = delete;

    [[nodiscard]] Result<void> Initialize(const UiVirtualListConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] Result<void> BindToDataModel(const UiVirtualListModelBindingConfig& config) noexcept;
    void UnbindDataModel() noexcept;
    [[nodiscard]] bool IsBoundToDataModel() const noexcept;
    void SetItemProvider(UiVirtualListItemProviderFn provider, void* userData) noexcept;

    [[nodiscard]] Result<void> SetTotalItemCount(uint32_t newTotalCount) noexcept;
    [[nodiscard]] Result<void> NotifyItemsInserted(uint32_t insertIndex, uint32_t insertCount) noexcept;
    [[nodiscard]] Result<void> NotifyItemsRemoved(uint32_t removeIndex, uint32_t removeCount) noexcept;

    [[nodiscard]] Result<void> SetScrollOffset(float scrollOffsetPx) noexcept;
    [[nodiscard]] Result<void> ScrollBy(float deltaPx) noexcept;
    [[nodiscard]] Result<void> ScrollToIndex(uint32_t itemIndex,
                                             UiVirtualListScrollAlign align = UiVirtualListScrollAlign::Nearest) noexcept;
    [[nodiscard]] Result<void> SetViewportHeight(float viewportHeightPx) noexcept;
    [[nodiscard]] Result<void> SetItemStride(float itemStridePx) noexcept;

    [[nodiscard]] Result<void> SelectIndex(int32_t itemIndex, uint64_t stableKey = 0u) noexcept;
    void ClearSelection() noexcept;
    void InvalidateItem(uint32_t itemIndex) noexcept;
    void InvalidateAllItems() noexcept;

    // Guarded async row-data commit (CORE-47 / G-04): rejects stale completions when uninitialized,
    // out of range, inactive, bindGeneration mismatched, itemKey mismatched (when expectedItemKey != 0),
    // payload stableKey mismatched, or UTF-8 invalid. On match, stages the payload zero-alloc and
    // marks the slot dirty for the next SyncDataModel().
    [[nodiscard]] bool TryCommitAsyncRowData(uint32_t slotIndex, uint64_t expectedBindGeneration,
                                             const UiVirtualListItemData& itemData,
                                             uint64_t expectedItemKey = 0u) noexcept;

    // Pushes only changed summary/slot fields to the bound DataModel. Returns count of field updates queued.
    [[nodiscard]] Result<uint32_t> SyncDataModel() noexcept;

    [[nodiscard]] UiVirtualListRange GetRange() const noexcept;
    [[nodiscard]] Span<const UiVirtualListRowBinding> GetPoolBindings() const noexcept;
    [[nodiscard]] const UiVirtualListRowBinding* FindBindingForItem(uint32_t itemIndex) const noexcept;
    [[nodiscard]] UiVirtualListStats GetStats() const noexcept;

private:
    UiVirtualizedListImpl* m_impl = nullptr;
};

// ---- Safe Rich-Text Inline Span Parser & RML Sanitizer (C15) ----

enum class UiRichTextStyleFlags : uint32_t {
    None = 0u,
    Bold = 1u << 0u,
    Italic = 1u << 1u,
    HasColor = 1u << 2u,
    HasLink = 1u << 3u,
    IsIcon = 1u << 4u,
};

[[nodiscard]] constexpr UiRichTextStyleFlags operator|(UiRichTextStyleFlags a, UiRichTextStyleFlags b) noexcept {
    return static_cast<UiRichTextStyleFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr UiRichTextStyleFlags operator&(UiRichTextStyleFlags a, UiRichTextStyleFlags b) noexcept {
    return static_cast<UiRichTextStyleFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr bool HasRichTextStyle(UiRichTextStyleFlags mask, UiRichTextStyleFlags flag) noexcept {
    return (static_cast<uint32_t>(mask) & static_cast<uint32_t>(flag)) != 0u;
}

struct UiRichTextParseOptions {
    static constexpr uint32_t kDefaultMaxSpans = 64u;
    static constexpr uint32_t kHardMaxSpans = 256u;
    static constexpr uint32_t kDefaultMaxDepth = 8u;
    static constexpr uint32_t kHardMaxDepth = 16u;
    static constexpr uint32_t kDefaultMaxInputBytes = 4096u;
    static constexpr uint32_t kHardMaxInputBytes = 16384u;

    uint32_t maxSpans = kDefaultMaxSpans;
    uint32_t maxDepth = kDefaultMaxDepth;
    uint32_t maxInputBytes = kDefaultMaxInputBytes;
};

struct UiRichTextSpan {
    UiRichTextStyleFlags style = UiRichTextStyleFlags::None;
    UiThemeColor color{255u, 255u, 255u, 255u};
    UiFixedText<64> linkId{};
    UiFixedText<64> iconId{};
    UiFixedText<256> text{};
    uint32_t sourceOffset = 0u;
    uint32_t sourceLength = 0u;

    [[nodiscard]] bool IsIcon() const noexcept {
        return HasRichTextStyle(style, UiRichTextStyleFlags::IsIcon);
    }
    [[nodiscard]] bool IsBold() const noexcept {
        return HasRichTextStyle(style, UiRichTextStyleFlags::Bold);
    }
    [[nodiscard]] bool IsItalic() const noexcept {
        return HasRichTextStyle(style, UiRichTextStyleFlags::Italic);
    }
    [[nodiscard]] bool HasColor() const noexcept {
        return HasRichTextStyle(style, UiRichTextStyleFlags::HasColor);
    }
    [[nodiscard]] bool HasLink() const noexcept {
        return HasRichTextStyle(style, UiRichTextStyleFlags::HasLink);
    }
};

struct UiRichTextDocument {
    Array<UiRichTextSpan> spans;
    uint32_t maxObservedDepth = 0u;
    uint32_t unclosedTagCount = 0u;
    uint32_t malformedTagCount = 0u;
    uint32_t droppedSpanCount = 0u;
    bool spanCapReached = false;
    bool depthCapReached = false;
    bool inputTruncated = false;

    UiRichTextDocument() noexcept = default;
    explicit UiRichTextDocument(AllocatorContext allocator) noexcept : spans(allocator) {}

    void Clear() noexcept {
        spans.Clear();
        maxObservedDepth = 0u;
        unclosedTagCount = 0u;
        malformedTagCount = 0u;
        droppedSpanCount = 0u;
        spanCapReached = false;
        depthCapReached = false;
        inputTruncated = false;
    }

    [[nodiscard]] size_t SpanCount() const noexcept { return spans.Size(); }
    [[nodiscard]] bool IsEmpty() const noexcept { return spans.IsEmpty(); }
};

// Parses safe inline game markup ([b], [i], [color=#RRGGBB], [icon=id], [link=id], plain UTF-8 & emoji)
// into flat bounded spans without crashing on unclosed/malformed tags.
[[nodiscard]] Result<void> ParseSafeRichText(StringView markupUtf8, AllocatorContext allocator,
                                             UiRichTextDocument& outDoc,
                                             const UiRichTextParseOptions* options = nullptr) noexcept;

// Renders a parsed rich-text document to strictly XML-escaped RML (escapes < > & " ' so user text can
// never inject raw RML/HTML tags or attributes).
[[nodiscard]] Result<void> RenderRichTextToSafeRml(const UiRichTextDocument& doc, String& outRml) noexcept;

// Convenience helper: parses markup and renders directly to strictly sanitized RML.
[[nodiscard]] Result<void> RenderRichTextToSafeRml(StringView markupUtf8, AllocatorContext allocator, String& outRml,
                                                   const UiRichTextParseOptions* options = nullptr) noexcept;

// ---- Virtualized Chat Log & Input History Controller (C15) ----

struct UiChatLogConfig {
    AllocatorContext allocator{};
    uint32_t maxMessages = 256u;
    uint32_t maxInputHistory = 32u;
    float viewportHeightPx = 240.0f;
    float rowStridePx = 24.0f;
    uint32_t overscanRows = 2u;
    uint32_t maxPoolRows = 32u;
    uint32_t initialChannelMask = 0xFFFFFFFFu;
    float bottomStickyEpsilonPx = 2.0f;
};

struct UiChatMessage {
    uint64_t messageId = 0u;
    uint64_t timestampMs = 0u;
    uint32_t channelBit = 1u;
    UiFixedText<64> sender{};
    UiFixedText<256> rawText{};
};

struct UiChatLogStats {
    uint64_t totalPushed = 0u;
    uint64_t evictedCount = 0u;
    uint32_t storedMessageCount = 0u;
    uint32_t filteredMessageCount = 0u;
    uint32_t unreadCount = 0u;
    uint32_t channelFilterMask = 0xFFFFFFFFu;
    uint32_t inputHistoryCount = 0u;
    int32_t inputHistoryCursor = -1;
    bool pinnedToBottom = true;
};

struct UiChatLogImpl;

// Bounded ring-buffer chat log composed with UiVirtualizedListController + bounded input-history recall.
// Steady-state message pushes, ring eviction, channel filtering, and scrolling perform zero heap allocations.
class UiChatLogController {
public:
    static constexpr uint32_t kMaxMessagesHardLimit = 4096u;
    static constexpr uint32_t kMaxInputHistoryHardLimit = 256u;

    UiChatLogController() noexcept = default;
    ~UiChatLogController();
    UiChatLogController(const UiChatLogController&) = delete;
    UiChatLogController& operator=(const UiChatLogController&) = delete;

    [[nodiscard]] Result<void> Initialize(const UiChatLogConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] Result<void> BindToDataModel(UiSystem* uiSystem, UiContextHandle context,
                                               StringView modelName) noexcept;
    void UnbindDataModel() noexcept;
    [[nodiscard]] bool IsBoundToDataModel() const noexcept;
    [[nodiscard]] Result<uint32_t> SyncDataModel() noexcept;

    [[nodiscard]] Result<uint64_t> PushMessage(uint32_t channelBit, StringView sender, StringView rawText,
                                               uint64_t timestampMs = 0u) noexcept;
    void ClearMessages() noexcept;

    [[nodiscard]] Result<void> SetChannelFilterMask(uint32_t channelMask) noexcept;
    [[nodiscard]] uint32_t GetChannelFilterMask() const noexcept;

    [[nodiscard]] Result<void> SetScrollOffset(float scrollOffsetPx) noexcept;
    [[nodiscard]] Result<void> ScrollBy(float deltaPx) noexcept;
    [[nodiscard]] Result<void> ScrollToBottom() noexcept;
    [[nodiscard]] Result<void> SetViewportHeight(float viewportHeightPx) noexcept;
    [[nodiscard]] Result<void> SetRowStride(float rowStridePx) noexcept;
    void MarkAllRead() noexcept;

    [[nodiscard]] bool IsPinnedToBottom() const noexcept;
    [[nodiscard]] uint32_t GetUnreadCount() const noexcept;
    [[nodiscard]] uint32_t GetStoredMessageCount() const noexcept;
    [[nodiscard]] uint32_t GetFilteredMessageCount() const noexcept;
    [[nodiscard]] const UiChatMessage* GetFilteredMessage(uint32_t filteredIndex) const noexcept;
    [[nodiscard]] const UiChatMessage* FindMessageById(uint64_t messageId) const noexcept;

    [[nodiscard]] UiVirtualListRange GetVirtualListRange() const noexcept;
    [[nodiscard]] Span<const UiVirtualListRowBinding> GetPoolBindings() const noexcept;
    [[nodiscard]] const UiVirtualizedListController* GetVirtualList() const noexcept;
    [[nodiscard]] UiChatLogStats GetStats() const noexcept;

    // Bounded input-history recall with live draft preservation.
    [[nodiscard]] Result<void> PushInputHistory(StringView utf8Text) noexcept;
    [[nodiscard]] bool RecallPrevHistory(StringView currentInput, UiFixedText<256>& outText) noexcept;
    [[nodiscard]] bool RecallNextHistory(UiFixedText<256>& outText) noexcept;
    void ResetInputHistoryCursor() noexcept;
    void ClearInputHistory() noexcept;
    [[nodiscard]] uint32_t GetInputHistoryCount() const noexcept;
    [[nodiscard]] int32_t GetInputHistoryCursor() const noexcept;
    [[nodiscard]] StringView GetSavedDraft() const noexcept;

private:
    UiChatLogImpl* m_impl = nullptr;
};

} // namespace nova::ui
