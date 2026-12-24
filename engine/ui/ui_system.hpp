#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "glyph_atlas.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"
#include "ui_dom.hpp"

namespace nova::ui {

// Tracks held keys across modal/pause boundaries so resuming gameplay requires
// release-then-press before generating a new gameplay pressed edge (HUD-02).
class UiKeyCaptureState {
public:
    static constexpr size_t kMaxTrackedKeys = 64u;

    void Reset() noexcept {
        for (size_t i = 0; i < kMaxTrackedKeys; ++i) {
            m_slots[i] = KeySlot{};
        }
    }

    // Call when entering or leaving modal UI (e.g. pause menu open/close).
    void SuppressHeldKeysUntilRelease() noexcept {
        for (size_t i = 0; i < kMaxTrackedKeys; ++i) {
            if (m_slots[i].used && m_slots[i].down) {
                m_slots[i].requiresRelease = true;
                m_slots[i].pendingEdge = false;
            }
        }
    }

    // Processes a raw key transition. Returns true if a NEW gameplay press edge was produced.
    [[nodiscard]] bool OnKeyEvent(uint32_t keyCode, bool pressed, bool modalCaptured) noexcept {
        KeySlot* slot = FindOrAllocate(keyCode);
        if (slot == nullptr) {
            return false;
        }
        if (pressed) {
            const bool wasDown = slot->down;
            slot->down = true;
            if (modalCaptured) {
                slot->requiresRelease = true;
                slot->pendingEdge = false;
                return false;
            }
            if (slot->requiresRelease || wasDown) {
                return false;
            }
            slot->pendingEdge = true;
            return true;
        }
        slot->down = false;
        slot->requiresRelease = false;
        return false;
    }

    [[nodiscard]] bool IsKeyDown(uint32_t keyCode) const noexcept {
        const KeySlot* slot = Find(keyCode);
        return slot != nullptr && slot->down;
    }

    [[nodiscard]] bool RequiresRelease(uint32_t keyCode) const noexcept {
        const KeySlot* slot = Find(keyCode);
        return slot != nullptr && slot->requiresRelease;
    }

    [[nodiscard]] bool ConsumePendingEdge(uint32_t keyCode) noexcept {
        KeySlot* slot = Find(keyCode);
        if (slot != nullptr && slot->pendingEdge) {
            slot->pendingEdge = false;
            return true;
        }
        return false;
    }

private:
    struct KeySlot {
        bool used = false;
        uint32_t keyCode = 0u;
        bool down = false;
        bool requiresRelease = false;
        bool pendingEdge = false;
    };

    [[nodiscard]] KeySlot* Find(uint32_t keyCode) noexcept {
        for (size_t i = 0; i < kMaxTrackedKeys; ++i) {
            if (m_slots[i].used && m_slots[i].keyCode == keyCode) {
                return &m_slots[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] const KeySlot* Find(uint32_t keyCode) const noexcept {
        for (size_t i = 0; i < kMaxTrackedKeys; ++i) {
            if (m_slots[i].used && m_slots[i].keyCode == keyCode) {
                return &m_slots[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] KeySlot* FindOrAllocate(uint32_t keyCode) noexcept {
        if (KeySlot* existing = Find(keyCode); existing != nullptr) {
            return existing;
        }
        for (size_t i = 0; i < kMaxTrackedKeys; ++i) {
            if (!m_slots[i].used) {
                m_slots[i] = KeySlot{};
                m_slots[i].used = true;
                m_slots[i].keyCode = keyCode;
                return &m_slots[i];
            }
        }
        return nullptr;
    }

    FixedArray<KeySlot, kMaxTrackedKeys> m_slots{};
};

// Controls how compiled RmlUi geometry is submitted to Graphics2D::DrawMesh.
// - Auto: submits CPU vertices/indices with finalTransform baked on real GPU backends
//   (Vulkan/WebGL2/etc., or when no RHI device is attached), while preserving external GPU
//   buffer submission on NullDevice for GEOM-01 parity.
// - CpuTransformed: always submits CPU vertices/indices with finalTransform baked
//   (Uint16 indices when vertexCount <= 65535, else Uint32).
// - ExternalGpuBuffers: submits compiled RHI vertex/index buffers when available.
enum class UiMeshSubmitMode : uint8_t {
    Auto = 0,
    CpuTransformed = 1,
    ExternalGpuBuffers = 2,
};

struct UiSystemConfig {
    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    render::Graphics2D* graphics2D = nullptr;
    // Null selects the synthetic replay fixture. Pass a host rasterizer for legible text.
    IGlyphRasterizer* rasterizer = nullptr;
    GlyphAtlasConfig atlasConfig{};
    uint16_t uiCanvasId = 2u;
    int32_t uiCanvasOrder = render::kScreenCanvasDefaultOrder;
    uint16_t uiViewportId = 1u;
    UiMeshSubmitMode meshSubmitMode = UiMeshSubmitMode::Auto;
};

struct UiSystemImpl;

// Cluster-aware caret movement operations (C15).
enum class UiCaretMove : uint8_t {
    PrevCluster = 0,
    NextCluster = 1,
    PrevWord = 2,
    NextWord = 3,
    LineStart = 4,
    LineEnd = 5,
    LineUp = 6,
    LineDown = 7,
    DocumentStart = 8,
    DocumentEnd = 9,
};

// Explicit paragraph direction for text layout queries (docs/localization.md §6.1).
enum class UiTextDirection : uint8_t {
    Auto = 0,
    Ltr = 1,
    Rtl = 2,
};

// Honest provenance for paragraph/run layout queries.
// Fallback paths never silently claim certified complex-script shaping.
enum class UiTextLayoutSource : uint8_t {
    AtlasClusterMetrics = 0,
    WebCanvasTextMetrics = 1,
    WebCanvasPrefixFallback = 2,
};

// Directional selection and caret state in UTF-8 byte offsets.
struct UiTextSelection {
    uint32_t anchorByte = 0u;
    uint32_t focusByte = 0u;
    uint32_t startByte = 0u;
    uint32_t endByte = 0u;
    uint32_t textLengthBytes = 0u;
    bool hasSelection = false;
    bool isMultiLine = false;
};

// Floating-point rectangle in UI layout coordinates (px).
struct UiRectF {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return !(width > 0.0f) || !(height > 0.0f); }
};

// Per-grapheme-cluster logical/visual mapping returned by paragraph layout queries.
struct UiTextClusterInfo {
    uint32_t logicalStartByte = 0u;
    uint32_t logicalEndByte = 0u;
    uint32_t lineIndex = 0u;
    uint32_t visualOrder = 0u;
    uint8_t bidiLevel = 0u;
    bool isRtl = false;
    bool isLineBreak = false;
    float leadingX = 0.0f;
    float trailingX = 0.0f;
    float minX = 0.0f;
    float maxX = 0.0f;
    float y = 0.0f;
    float height = 0.0f;
};

// Per-run logical/visual segment within a laid-out paragraph.
struct UiTextRunInfo {
    uint32_t logicalStartByte = 0u;
    uint32_t logicalEndByte = 0u;
    uint32_t lineIndex = 0u;
    uint32_t visualOrder = 0u;
    uint32_t clusterStart = 0u;
    uint32_t clusterCount = 0u;
    uint8_t bidiLevel = 0u;
    bool isRtl = false;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// Caret position and metrics returned from paragraph layout queries.
struct UiCaretGeometry {
    uint32_t byteOffset = 0u;
    uint32_t lineIndex = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float height = 0.0f;
    bool isRtl = false;
};

// Parameters for paragraph/run layout queries.
struct UiTextLayoutRequest {
    StringView family{};
    int32_t pixelSize = 20;
    float scale = 1.0f;
    float maxWidthPx = 0.0f;
    UiTextDirection direction = UiTextDirection::Auto;
};

// Zero-STL paragraph/run layout snapshot backed by caller-provided Foundation allocator.
// layoutEpoch invalidates cleanly on font version bump, atlas page eviction, or locale swap.
struct UiTextParagraphLayout {
    uint64_t layoutEpoch = 0u;
    uint32_t fontVersion = 0u;
    uint32_t textLengthBytes = 0u;
    uint32_t lineCount = 0u;
    float totalWidthPx = 0.0f;
    float totalHeightPx = 0.0f;
    float lineHeightPx = 0.0f;
    float ascentPx = 0.0f;
    float descentPx = 0.0f;
    UiTextDirection resolvedDirection = UiTextDirection::Ltr;
    UiTextLayoutSource source = UiTextLayoutSource::AtlasClusterMetrics;
    bool certifiedShaping = false;
    bool webCanvasClusterApiAvailable = false;
    bool usedWebCanvasFallback = false;
    bool fromCache = false;
    bool hasMissingGlyphs = false;
    bool hasUtf8Errors = false;
    Array<UiTextRunInfo> runs;
    Array<UiTextClusterInfo> clusters;
};

// Honest Web Canvas TextMetrics extended API probe (docs/localization.md §6.1).
struct UiWebCanvasTextCapabilities {
    bool hostAvailable = false;
    bool hasGetIndexFromOffset = false;
    bool hasGetTextClusters = false;
    bool hasGetSelectionRects = false;
    bool certifiedShaping = false;
};

// Active UI input modality across KBM, Gamepad, and Touch transitions (CORE-46 / GAP-46-01).
enum class UiInputModality : uint8_t {
    KeyboardMouse = 0,
    Gamepad = 1,
    Touch = 2,
};

// Normalized gamepad UI navigation, confirm, and cancel actions (CORE-46 / GAP-46-01).
enum class UiGamepadNavAction : uint8_t {
    Up = 0,
    Down = 1,
    Left = 2,
    Right = 3,
    FocusNext = 4,
    FocusPrev = 5,
    Confirm = 6,
    Cancel = 7,
};

// Observable UI input modality state for focus/prompt switching without pointer crosstalk.
struct UiInputModalityState {
    UiInputModality activeModality = UiInputModality::KeyboardMouse;
    UiInputModality previousModality = UiInputModality::KeyboardMouse;
    uint64_t switchCount = 0u;
    bool pointerHoverSuppressed = false;
};

// Engine-facing RmlUi runtime owner (UI-01..03, GEOM-01..03, FONT-01..06, MODEL-01..04, HUD-01..02).
// Public header strictly hides all RmlUi and STL types per ADR-0012.
class UiSystem {
public:
    UiSystem() noexcept = default;
    ~UiSystem();
    UiSystem(const UiSystem&) = delete;
    UiSystem& operator=(const UiSystem&) = delete;

    [[nodiscard]] Result<void> Initialize(const UiSystemConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    // Virtual file / texture provider for RmlUi FileInterface & LoadTexture (UI-01, UI-02, GEOM-01).
    [[nodiscard]] Result<void> SetMemoryFile(StringView path, StringView contentUtf8) noexcept;
    void RemoveMemoryFile(StringView path) noexcept;
    void SetFileLoadFailure(StringView path, bool shouldFail) noexcept;
    [[nodiscard]] Result<void> RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                    Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> RegisterExternalTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                            rhi::TextureHandle texture,
                                                            uint64_t assetVersion = 1u) noexcept;
    void UnregisterTextureAsset(StringView path) noexcept;
    void SetTextureAssetProvider(UiTextureAssetResolveFn fn, void* userData) noexcept;
    void SetTextureInvalidationCallback(UiTextureInvalidatedFn fn, void* userData) noexcept;
    void NotifyExternalTextureInvalidation(rhi::TextureHandle texture,
                                           UiBridgeTextureInvalidationReason reason) noexcept;

    // Per-viewport UI context lifecycle (UI-01).
    [[nodiscard]] Result<UiContextHandle> CreateContext(StringView name, int32_t width, int32_t height,
                                                        float dpr = 1.0f) noexcept;
    [[nodiscard]] Result<void> DestroyContext(UiContextHandle context) noexcept;
    [[nodiscard]] bool IsContextAlive(UiContextHandle context) const noexcept;

    // Viewport resize & HiDPI DPR (UI-03, GEOM-02).
    [[nodiscard]] Result<void> ResizeContext(UiContextHandle context, int32_t width, int32_t height,
                                             float dpr = 1.0f) noexcept;

    // Layout and hit test within a drawable subrectangle. Coordinates, DOM
    // measurements, clipping and draw commands remain in full-target pixels.
    [[nodiscard]] Result<void> SetContextViewport(UiContextHandle context, int32_t width, int32_t height,
                                                  float dpr, UiRectI viewport) noexcept;

    // Run a zero-time layout pass for a surface transaction. A failed font
    // measurement rejects publication rather than waiting for the draw pass.
    [[nodiscard]] Result<void> UpdateViewportLayout(UiContextHandle context) noexcept;

    // Document & stylesheet lifecycle (UI-01, UI-02, FONT-06).
    [[nodiscard]] Result<UiDocumentHandle> LoadDocumentFromFile(UiContextHandle context,
                                                                StringView virtualPath) noexcept;
    [[nodiscard]] Result<UiDocumentHandle> LoadDocumentFromMemory(UiContextHandle context, StringView rmlUtf8,
                                                                  StringView sourceName) noexcept;
    [[nodiscard]] Result<void> ApplyThemeStylesheet(UiContextHandle context, UiDocumentHandle doc,
                                                    StringView rcssContentOrPath, bool isInlineContent) noexcept;
    [[nodiscard]] Result<void> CloseDocument(UiContextHandle context, UiDocumentHandle doc) noexcept;
    [[nodiscard]] bool IsInputEnabled(UiContextHandle context) const noexcept;

    // Frame boundary & batched relayout / render pass (UI-03, GEOM-01..03, multi-viewport atlas lock).
    void BeginFrame() noexcept;
    [[nodiscard]] Result<void> UpdateContext(UiContextHandle context, double advanceSeconds = 0.0) noexcept;
    [[nodiscard]] Result<void> RenderContext(UiContextHandle context,
                                             render::Graphics2D* overrideGraphics2D = nullptr) noexcept;

    // GPU lifetime & device epoch rebuild (GEOM-03, FONT-04, FONT-05).
    // Report every successful batch, then finalize (invalid token abandons the
    // remaining draws). Empty texture list conservatively covers all draws.
    void NotifyBatchSubmitted(rhi::SubmissionToken token, bool finalBatch,
                              Span<const rhi::TextureHandle> sampledTextures = {}) noexcept;
    void NotifyFrameSubmitted(rhi::SubmissionToken token) noexcept;
    [[nodiscard]] size_t CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice) noexcept;
    [[nodiscard]] Result<uint32_t> FlushAtlasUploads(rhi::SubmissionToken* outToken = nullptr) noexcept;
    [[nodiscard]] Result<uint32_t> FlushGlyphPageDirtyRects() noexcept;

    // Font & rasterizer controls (FONT-01..05).
    void SetRasterizer(IGlyphRasterizer* rasterizer) noexcept;
#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
    [[nodiscard]] DesktopGlyphRasterizer* GetDesktopRasterizer() noexcept;
#endif
    [[nodiscard]] Result<void> LoadFontFaceFromMemory(StringView family, Span<const uint8_t> fontBytes,
                                                      uint16_t weight = 400u, bool italic = false,
                                                      bool fallback = false) noexcept;
    [[nodiscard]] DynamicGlyphAtlas* GetAtlas() noexcept;
    [[nodiscard]] const DynamicGlyphAtlas* GetAtlas() const noexcept;
    [[nodiscard]] Result<UiTextMetrics> MeasureText(StringView utf8, int32_t pixelSize, float scale = 1.0f) noexcept;
    void InvalidateCodepointAndBumpFonts(uint32_t codepoint) noexcept;
    [[nodiscard]] int32_t GetPrimaryFontVersion(int32_t pixelSize = 20) const noexcept;

    // Use a fresh context for a replacement. SetDispatchContext fixes the
    // world/entity before loading. Document handles are subscription tickets.
    [[nodiscard]] Result<UiDocumentHandle> LoadBoundDocument(
        UiContextHandle context, StringView rml, StringView source, StringView expectedSha, StringView actualSha,
        Span<const UiProperty> properties, Span<const UiBinding> bindings, Span<const UiActionBinding> actions,
        UiBindingError& error) noexcept;
    [[nodiscard]] Result<void> SetBoundInt32(UiDocumentHandle doc, uint64_t id, int32_t value) noexcept;
    [[nodiscard]] Result<void> SetBoundFloat32(UiDocumentHandle doc, uint64_t id, float value) noexcept;
    [[nodiscard]] Result<void> SetBoundText(UiDocumentHandle doc, uint64_t id, StringView value) noexcept;
    [[nodiscard]] Result<void> SetBoundBool(UiDocumentHandle doc, uint64_t id, bool value) noexcept;
    void DiscardPendingFields(UiContextHandle context) noexcept;

    // DataModel reflection binding (MODEL-01).
    [[nodiscard]] Result<void> CreateDataModel(UiContextHandle context, StringView modelName) noexcept;
    [[nodiscard]] Result<void> RegisterFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                                  int32_t initialValue) noexcept;
    [[nodiscard]] Result<void> RegisterFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                                    float initialValue) noexcept;
    [[nodiscard]] Result<void> RegisterFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                                 bool initialValue) noexcept;
    [[nodiscard]] Result<void> RegisterFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                                 StringView initialValue) noexcept;
    [[nodiscard]] Result<void> BindActionCallback(UiContextHandle context, StringView modelName,
                                                  StringView callbackName, uint32_t actionId) noexcept;
    [[nodiscard]] Result<void> SetFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                             int32_t value) noexcept;
    [[nodiscard]] Result<void> SetFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                               float value) noexcept;
    [[nodiscard]] Result<void> SetFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                            bool value) noexcept;
    [[nodiscard]] Result<void> SetFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                            StringView value) noexcept;

    // Upstream action event queue for Stage::First with same-step deduplication (MODEL-02).
    [[nodiscard]] Result<void> SetDispatchContext(UiContextHandle context, uint64_t worldKey, uint64_t targetTick,
                                                  uint64_t entityRef) noexcept;
    [[nodiscard]] Result<void> BeginStep(UiContextHandle context, uint64_t targetTick) noexcept;
    [[nodiscard]] Span<const UiActionEvent> PendingActionEvents(UiContextHandle context) const noexcept;
    [[nodiscard]] size_t DrainActionEvents(UiContextHandle context, Span<UiActionEvent> outEvents) noexcept;

    // Safe generational script element handles (MODEL-03).
    [[nodiscard]] Result<UiElementHandle> FindElementById(UiContextHandle context, UiDocumentHandle doc,
                                                          StringView elementId) noexcept;
    [[nodiscard]] Result<void> SetElementText(UiElementHandle element, StringView utf8Text) noexcept;
    [[nodiscard]] Result<void> GetElementText(UiElementHandle element, UiFixedText<256>& outText) const noexcept;
    [[nodiscard]] Result<void> SetElementClass(UiElementHandle element, StringView className, bool active) noexcept;
    [[nodiscard]] Result<void> SetElementVisible(UiElementHandle element, bool visible) noexcept;
    [[nodiscard]] Result<UiRectI> GetElementRect(UiElementHandle element) const noexcept;
    // Hidden or occluded elements can retain their old nonempty layout box.
    [[nodiscard]] bool IsHitTarget(UiElementHandle element) const noexcept;

    // Observable DOM snapshot exporter (MODEL-04).
    [[nodiscard]] Result<void> CaptureDomSnapshot(UiContextHandle context, UiDocumentHandle doc,
                                                  AllocatorContext allocator, UiDomSnapshot& outSnapshot) const noexcept;

    // Input routing, hit-testing, modal backdrop, key capture & IME (UI-02, UI-03, FONT-06, MODEL-04, HUD-01..02).
    [[nodiscard]] Result<bool> ProcessPointerMove(UiContextHandle context, int32_t x, int32_t y,
                                                  uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerMoveWithModifiers(UiContextHandle context, int32_t x, int32_t y,
                                                               uint32_t modifiers, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerButton(UiContextHandle context, int32_t buttonIndex, bool pressed,
                                                    int32_t x, int32_t y, uint32_t modifiers = 0u,
                                                    uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerWheel(UiContextHandle context, float deltaX, float deltaY,
                                                   uint32_t modifiers = 0u, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<void> ProcessMouseLeave(UiContextHandle context) noexcept;
    [[nodiscard]] Result<bool> ProcessPointerClick(UiContextHandle context, int32_t x, int32_t y,
                                                   uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<void> SetModalActive(UiContextHandle context, bool modalActive,
                                              StringView backdropElementId = StringView()) noexcept;
    [[nodiscard]] Result<bool> ProcessKeyEvent(UiContextHandle context, uint32_t keyCode, bool pressed,
                                               uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessKeyEventWithModifiers(UiContextHandle context, uint32_t keyCode, bool pressed,
                                                            uint32_t modifiers, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<bool> ProcessTextInput(UiContextHandle context, StringView utf8Text,
                                                uint64_t sequence = 0u) noexcept;
    [[nodiscard]] bool ConsumeGameplayKeyEdge(UiContextHandle context, uint32_t keyCode) noexcept;

    // Input modality tracking & gamepad UI navigation (CORE-46 / GAP-46-01).
    [[nodiscard]] Result<void> SetInputModality(UiContextHandle context, UiInputModality modality) noexcept;
    [[nodiscard]] UiInputModalityState GetInputModalityState(UiContextHandle context) const noexcept;
    [[nodiscard]] Result<bool> ProcessGamepadNavigation(UiContextHandle context, UiGamepadNavAction action,
                                                        bool pressed, uint64_t sequence = 0u) noexcept;

    [[nodiscard]] Result<void> FocusElement(UiElementHandle element) noexcept;
    [[nodiscard]] bool WantsTextInput(UiContextHandle context) const noexcept;
    // Opaque per-activation identity. Zero while the editable focus is unavailable.
    [[nodiscard]] uint64_t TextInputGeneration(UiContextHandle context) const noexcept;
    // The system keyboard's caret in absolute UI coordinates while editing.
    [[nodiscard]] bool QueryTextCaret(UiContextHandle context, float& x, float& y, float& height) const noexcept;
    [[nodiscard]] Result<void> ImeSetComposition(UiContextHandle context, StringView preeditUtf8) noexcept;
    [[nodiscard]] Result<void> ImeCommitComposition(UiContextHandle context, StringView commitUtf8) noexcept;
    [[nodiscard]] Result<void> ImeCancelComposition(UiContextHandle context) noexcept;
    [[nodiscard]] UiImeState GetImeState(UiContextHandle context) const noexcept;

    // Pure UTF-8 UAX #29 grapheme cluster boundary helpers (never split codepoints, combining marks, or ZWJ emoji).
    [[nodiscard]] static uint32_t SnapToGraphemeBoundary(StringView utf8, uint32_t byteOffset,
                                                         bool snapForward = false) noexcept;
    [[nodiscard]] static uint32_t NextGraphemeCluster(StringView utf8, uint32_t byteOffset) noexcept;
    [[nodiscard]] static uint32_t PrevGraphemeCluster(StringView utf8, uint32_t byteOffset) noexcept;

    // Cluster-aware caret movement, selection manipulation, and grapheme-safe editing on the focused editable control.
    [[nodiscard]] Result<UiTextSelection> GetTextSelection(UiContextHandle context) const noexcept;
    [[nodiscard]] Result<UiTextSelection> SetTextSelection(UiContextHandle context, uint32_t anchorByte,
                                                           uint32_t focusByte) noexcept;
    [[nodiscard]] Result<UiTextSelection> SelectAllText(UiContextHandle context) noexcept;
    [[nodiscard]] Result<UiTextSelection> MoveTextCaret(UiContextHandle context, UiCaretMove move,
                                                        bool extendSelection = false) noexcept;
    [[nodiscard]] Result<bool> DeleteTextSelection(UiContextHandle context) noexcept;
    [[nodiscard]] Result<UiTextSelection> ReplaceTextSelection(UiContextHandle context,
                                                               StringView replacementUtf8) noexcept;
    [[nodiscard]] Result<bool> DeleteTextBackward(UiContextHandle context, bool byWord = false) noexcept;
    [[nodiscard]] Result<bool> DeleteTextForward(UiContextHandle context, bool byWord = false) noexcept;
    [[nodiscard]] Result<uint32_t> GetEditableText(UiContextHandle context, Span<char> outUtf8,
                                                   uint32_t* outRequiredBytes = nullptr) const noexcept;

    // Paragraph/run layout queries exposing logical UTF-8 offsets, visual order, caret x/y/height, and selection rects.
    [[nodiscard]] Result<void> QueryParagraphLayout(StringView utf8, const UiTextLayoutRequest& request,
                                                    AllocatorContext allocator,
                                                    UiTextParagraphLayout& outLayout) noexcept;
    [[nodiscard]] Result<UiCaretGeometry> QueryLayoutCaret(const UiTextParagraphLayout& layout,
                                                           uint32_t byteOffset) const noexcept;
    [[nodiscard]] Result<uint32_t> HitTestLayoutPoint(const UiTextParagraphLayout& layout, float x,
                                                      float y) const noexcept;
    [[nodiscard]] Result<uint32_t> QueryLayoutSelectionRects(const UiTextParagraphLayout& layout, uint32_t startByte,
                                                             uint32_t endByte, Span<UiRectF> outRects) const noexcept;
    [[nodiscard]] uint64_t GetTextLayoutEpoch() const noexcept;
    [[nodiscard]] bool IsParagraphLayoutCurrent(const UiTextParagraphLayout& layout) const noexcept;
    void InvalidateTextLayoutCache() noexcept;
    [[nodiscard]] UiWebCanvasTextCapabilities GetWebCanvasTextCapabilities() const noexcept;

    // Diagnostics & self-tests for private render bridge boundary (GEOM-01..03).
    [[nodiscard]] UiRenderStats GetRenderStats() const noexcept;
    [[nodiscard]] Span<const UiDrawRecord> LastFrameDraws() const noexcept;
    [[nodiscard]] UiContextStats GetContextStats(UiContextHandle context) const noexcept;
#if !defined(NOVA_SHIPPING) || (NOVA_SHIPPING == 0)
    [[nodiscard]] Result<bool> TestInvalidIndexRejection() noexcept;
    [[nodiscard]] Result<UiStaleTextureTestResult> TestStaleTextureRejection() noexcept;
#endif

private:
    friend struct UiWindowStackBridge;
    template<class CheckedConsumer, class Snapshot> friend class UiLocaleConsumer;
    void SetLocaleParticipation(UiContextHandle context, bool enabled, bool retire) noexcept;
    UiSystemImpl* m_impl = nullptr;
};

} // namespace nova::ui

namespace nova::ui {

// A single owner routes both draw and input via the published view. The window
// owner supplies the anchor whose hit box must be valid before publication.
struct UiLocaleView {
    UiContextHandle context{};
    UiDocumentHandle document{};
    UiElementHandle anchor{};
};

// Instantiate with i18n::ICheckedLocaleConsumer and i18n::LocaleSnapshot in
// the host. UI needs neither a link dependency on the server nor a copy of a
// snapshot's borrowed strings. All calls run at the UI owner's safe point.
template <class CheckedConsumer, class Snapshot>
class UiLocaleConsumer : public CheckedConsumer {
public:
    explicit UiLocaleConsumer(UiSystem& ui) noexcept : m_ui(ui) {}
    UiLocaleConsumer(const UiLocaleConsumer&) = delete;
    UiLocaleConsumer& operator=(const UiLocaleConsumer&) = delete;

    // Detach from the server and drain readers/submissions before teardown.
    ~UiLocaleConsumer() override {
        Discard(m_pending);
        Discard(m_retired);
        Discard(m_live);
    }

    [[nodiscard]] uint64_t AppliedGeneration() const noexcept final { return m_live.generation; }
    [[nodiscard]] Error RecoveryError() const noexcept final { return m_recovery; }

    [[nodiscard]] Result<void> PrepareLocale(const Snapshot& candidate, const Snapshot& current) noexcept final {
        if (m_preparing || m_pending.view.context.IsValid() || m_retired.view.context.IsValid() ||
            (m_live.view.context.IsValid() &&
             (current.generation != m_live.generation || candidate.generation <= current.generation))) {
            return Failure(ErrorCode::InvalidState, "locale busy or out of sequence");
        }
        m_recovery = {};
        // Normal HUD updates may have changed layout since the previous switch.
        if (m_live.view.context.IsValid()) m_live.layout = m_ui.GetContextStats(m_live.view.context).layoutVersion;
        m_preparing = true;
        m_pending.generation = candidate.generation;
        auto result = BuildLocale(m_ui, candidate, m_pending.view);
        m_preparing = false;
        if (m_pending.view.context == m_live.view.context && m_live.view.context.IsValid()) {
            m_pending.view = {};
            result = Failure(ErrorCode::InvalidHandle, "locale candidate aliases live context");
        }
        if (result) {
            m_ui.SetLocaleParticipation(m_pending.view.context, false, false);
            result = m_ui.UpdateContext(m_pending.view.context);
        }
        if (result) {
            m_pending.layout = m_ui.GetContextStats(m_pending.view.context).layoutVersion;
            if (!Valid(m_pending)) result = Failure(ErrorCode::InvalidState, "invalid candidate layout");
        }
        if (result) {
            const auto upload = m_ui.FlushAtlasUploads();
            if (!upload) result = Result<void>::Failure(upload.GetError());
        }
        if (!result) Discard(m_pending);
        return result;
    }

    [[nodiscard]] Result<void> ValidateBeforeCommit(const Snapshot& candidate) noexcept final {
        if (m_preparing || candidate.generation != m_pending.generation || !Valid(m_pending) ||
            (m_live.view.context.IsValid() && !Valid(m_live))) {
            return Failure(ErrorCode::StaleLease, "locale view or page changed");
        }
        return ValidateOwner(candidate, m_pending.view);
    }

    // The checked server guarantees successful validation and no intervening
    // mutation. Only handle/reader accounting changes during this exchange.
    void CommitLocale(const Snapshot&) noexcept final {
        m_ui.SetLocaleParticipation(m_live.view.context, false, true);
        m_ui.SetLocaleParticipation(m_pending.view.context, true, false);
        m_retired = m_live;
        m_live = m_pending;
        m_pending = {};
    }
    void RollbackLocale(const Snapshot&) noexcept final { Discard(m_pending); }

    [[nodiscard]] UiLocaleView AcquireView() noexcept {
        if (!m_live.view.context.IsValid() || m_live.readers == UINT32_MAX) return {};
        ++m_live.readers;
        return m_live.view;
    }

    // Pair each read with one release. For a draw, pass the last actual
    // successful batch token, including when a later chunk failed.
    [[nodiscard]] bool ReleaseView(UiDocumentHandle doc, rhi::SubmissionToken last = {}) noexcept {
        Layout& layout = doc == m_live.view.document ? m_live : m_retired;
        if (doc != layout.view.document || layout.readers == 0u) return false;
        if (last.IsValid() &&
            (!layout.lastDraw.IsValid() || last.epoch > layout.lastDraw.epoch ||
             (last.epoch == layout.lastDraw.epoch && last.value > layout.lastDraw.value))) {
            layout.lastDraw = last;
        }
        --layout.readers;
        return true;
    }

    // Bound residency to two layouts. Apply backpressure to another locale
    // switch until both the CPU and the submission timeline release the old one.
    [[nodiscard]] bool CollectRetired(const rhi::IDevice& device) noexcept {
        const auto token = m_retired.lastDraw;
        if (m_retired.readers || (token.IsValid() && token.epoch == device.GetEpoch() && !device.IsComplete(token))) {
            return false;
        }
        Discard(m_retired);
        return m_recovery.IsOk();
    }

protected:
    // Transfer ownership of a fresh isolated context into out.context as soon
    // as it exists. Build the model/document there and preflight every required
    // text run via RequireText using its actual size and scale.
    [[nodiscard]] virtual Result<void> BuildLocale(UiSystem&, const Snapshot&, UiLocaleView& out) noexcept = 0;
    // Recheck the request, world, surface, window set and host-specific layout
    // constraints. Freeze them through the server's no-fail commit barrier.
    [[nodiscard]] virtual Result<void> ValidateOwner(const Snapshot&, const UiLocaleView&) noexcept = 0;

    [[nodiscard]] Result<void> RequireText(StringView text, int32_t size, float scale = 1.0f) noexcept {
        if (!m_preparing) return Failure(ErrorCode::InvalidState, "no pending locale");
        const auto measured = m_ui.MeasureText(text, size, scale);
        if (!measured) return Result<void>::Failure(measured.GetError());
        if (measured.Value().utf8Errors || measured.Value().missingCount) {
            return Failure(ErrorCode::IncompatibleContent, "required glyph unavailable");
        }
        auto* atlas = m_ui.GetAtlas();
        if (atlas == nullptr) {
            return Failure(ErrorCode::InvalidState, "glyph atlas unavailable");
        }
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            if ((measured.Value().pageMask & (1u << p)) == 0u || m_pending.pages[p]) continue;
            const uint32_t generation = atlas->PageGeneration(p);
            if (!atlas->PinPage(p, generation)) return Failure(ErrorCode::StaleLease, "glyph page expired");
            m_pending.pages[p] = generation;
        }
        return Result<void>::Success();
    }

private:
    struct Layout {
        UiLocaleView view{};
        uint64_t generation = 0;
        uint64_t layout = 0;
        uint32_t readers = 0;
        FixedArray<uint32_t, kMaxAtlasPagesHardLimit> pages{};
        rhi::SubmissionToken lastDraw{};
    };
    [[nodiscard]] static Result<void> Failure(ErrorCode code, const char* message) noexcept {
        return Result<void>::Failure(Error{code, StringView("UI.Locale"), StringView(message)});
    }
    [[nodiscard]] bool Valid(const Layout& layout) const noexcept {
        const auto& view = layout.view;
        if (view.context.slot != view.document.contextSlot || view.context.generation != view.document.contextGeneration ||
            view.anchor.contextSlot != view.context.slot || view.anchor.contextGeneration != view.context.generation ||
            view.anchor.documentGeneration != view.document.documentGeneration ||
            m_ui.GetContextStats(view.context).layoutVersion != layout.layout) return false;
        if (!m_ui.IsHitTarget(view.anchor)) return false;
        const auto* atlas = m_ui.GetAtlas();
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            if (layout.pages[p] && (atlas == nullptr || layout.pages[p] != atlas->PageGeneration(p))) return false;
        }
        return true;
    }
    void Discard(Layout& layout) noexcept {
        if (m_ui.IsContextAlive(layout.view.context)) {
            const auto result = m_ui.DestroyContext(layout.view.context);
            if (!result) {
                m_recovery = result.GetError();
                return;
            }
        }
        if (auto* atlas = m_ui.GetAtlas()) {
            for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
                if (layout.pages[p]) atlas->UnpinPage(p, layout.pages[p]);
            }
        }
        layout = {};
    }
    UiSystem& m_ui;
    Layout m_live{}, m_pending{}, m_retired{};
    Error m_recovery{};
    bool m_preparing = false;
};

} // namespace nova::ui
