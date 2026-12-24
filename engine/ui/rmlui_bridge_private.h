#pragma once

// Strictly PRIVATE internal header shared ONLY across engine/ui/rmlui_*.cpp translation units.
// Intentionally named .h (not .hpp) so engine/ui/*.hpp remains exclusively the 4 public zero-RmlUi headers.
// NEVER included by public headers or external modules (ADR-0012).

#if !defined(NOVA_UI_INTERNAL_BRIDGE)
#error "rmlui_bridge_private.h is a private implementation header of nova_ui and must not be included externally"
#endif

#include "ui_system.hpp"
#include "internal/ui_window_stack_bridge.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlTextArea.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/TextInputContext.h>
#include <RmlUi/Core/TextInputHandler.h>

#include <cmath>
#include <new>
#include <string.h>
#include <stdlib.h>
#include <utility>

#include "commands/command_encoder.hpp"
#include "draw_types.hpp"
#include "hash/flat_hash_map.hpp"
#include "hash/hash.hpp"
#include "resources/deferred_deletion.hpp"
#include "text/string.hpp"
#include "text/utf8.hpp"

namespace nova::ui::detail {

inline constexpr uint32_t kMaxContexts = 16u;
inline constexpr uint32_t kMaxDataModelsPerContext = 8u;
inline constexpr uint32_t kMaxFieldsPerModel = 512u;
inline constexpr uint32_t kMaxActionsPerModel = 16u;
inline constexpr uint32_t kMaxElementSlotsHardLimit = 16384u;
inline constexpr uint32_t kMaxActionQueue = 128u;
inline constexpr uint32_t kMaxStepDedup = 128u;
inline constexpr uint32_t kMaxCompiledGeometries = 2048u;
inline constexpr uint32_t kMaxBridgeTextures = 256u;
inline constexpr uint32_t kMaxFontFaces = 64u;
inline constexpr uint32_t kMaxCachedParagraphLayouts = 16u;
inline constexpr uint32_t kHandleSlotMask = 0xFFFu;
inline constexpr uint32_t kHandleGenShift = 12u;
inline constexpr uint32_t kHandleGenMask = 0xFFFFFu;
inline constexpr size_t kMaxModelFieldTextBytes = 16384u;

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_UI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_UI_NOINLINE __declspec(noinline)
#else
#define NOVA_UI_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_UI_LABEL(lit) StringView{}
[[nodiscard]] NOVA_UI_NOINLINE Error MakeUiErrorCode(ErrorCode code, uint32_t position = 0u) noexcept;
[[nodiscard]] inline Error MakeUiError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return MakeUiErrorCode(code, position);
}
#else
#define NOVA_UI_LABEL(lit) StringView(lit)
[[nodiscard]] NOVA_UI_NOINLINE Error MakeUiError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept;
#endif
[[nodiscard]] uint64_t EncodeBridgeHandle(uint32_t slotIndex, uint32_t generation) noexcept;
[[nodiscard]] bool DecodeBridgeHandle(uintptr_t handle, uint32_t maxSlots, uint32_t& outSlotIndex,
                                      uint32_t& outGeneration) noexcept;
[[nodiscard]] uint32_t BumpGen20(uint32_t gen) noexcept;
[[nodiscard]] uint32_t HashStringView32(StringView view) noexcept;
[[nodiscard]] int32_t RoundToInt32(float v) noexcept;
[[nodiscard]] uint64_t AlignUpU64(uint64_t value, uint64_t alignment) noexcept;
[[nodiscard]] Rml::String ToRmlStringSafe(StringView view);
[[nodiscard]] bool ResizeBytes(Array<uint8_t>& arr, size_t count) noexcept;

// Shared helpers defined in rmlui_bridge.cpp.
[[nodiscard]] bool ValidateRcssSyntax(StringView rcss) noexcept;
[[nodiscard]] bool ExtractLinkedRcssHrefs(StringView rml, Array<UiFixedText<128>>& outHrefs) noexcept;
[[nodiscard]] bool ValidateInlineStyleBlocks(StringView rml) noexcept;
[[nodiscard]] bool IsElementVisibleChain(Rml::Element* element) noexcept;
[[nodiscard]] UiRectI ReadElementBorderRect(Rml::Element* element) noexcept;
void ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept;
[[nodiscard]] bool SetElementPlainTextSafe(Rml::Element* element, StringView utf8Text) noexcept;
[[nodiscard]] bool IsDocumentAliveInContext(Rml::Context* rmlCtx, const Rml::ElementDocument* doc) noexcept;
[[nodiscard]] Rml::ElementDocument* FindTopLiveDocument(Rml::Context* rmlCtx,
                                                        const Rml::ElementDocument* excludeDoc = nullptr) noexcept;
[[nodiscard]] Rml::Input::KeyIdentifier TranslateKeyCodeToRml(uint32_t keyCode) noexcept;
[[nodiscard]] int TranslateModifiersToRml(uint32_t modifiers) noexcept;

// UTF-8 UAX #29 grapheme cluster, word, line, and codepoint boundary helpers (implemented in rmlui_bridge.cpp).
[[nodiscard]] uint32_t SnapUtf8ToClusterBoundary(StringView utf8, uint32_t byteOffset,
                                                 bool snapForward = false) noexcept;
[[nodiscard]] uint32_t FindNextClusterBoundary(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t FindPrevClusterBoundary(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t FindNextWordBoundary(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t FindPrevWordBoundary(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t FindLineStartOffset(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t FindLineEndOffset(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t ConvertUtf8ByteToCodepointOffset(StringView utf8, uint32_t byteOffset) noexcept;
[[nodiscard]] uint32_t ConvertCodepointToUtf8ByteOffset(StringView utf8, int32_t codepointOffset) noexcept;
[[nodiscard]] bool IsRtlStrongCodepoint(uint32_t cp) noexcept;
[[nodiscard]] bool IsLtrStrongCodepoint(uint32_t cp) noexcept;

// Web Canvas TextMetrics cluster/selection probe & fallback bridge (implemented in web_canvas_glyph.cpp).
void QueryWebCanvasTextMetricsCaps(bool& outHostAvailable, bool& outGetIndexFromOffset, bool& outGetTextClusters,
                                   bool& outGetSelectionRects) noexcept;
[[nodiscard]] bool MeasureWebCanvasLineClusters(StringView family, uint16_t pixelSize, uint16_t weight, uint8_t style,
                                                float scale, bool rtl, StringView lineUtf8,
                                                Span<const uint32_t> clusterByteEnds, Span<float> outClusterLeadingX,
                                                Span<float> outClusterTrailingX,
                                                bool& outUsedTextMetricsClusterApi) noexcept;

class NovaTrackedDocument final : public Rml::ElementDocument {
public:
    RMLUI_RTTI_DefineWithParent(NovaTrackedDocument, Rml::ElementDocument)

    explicit NovaTrackedDocument(const Rml::String& tag) : Rml::ElementDocument(tag) {}
    ~NovaTrackedDocument() override = default;

    // Element forwards to its owner document, including for the document itself.
    void InvalidateLayout() noexcept { Rml::Element::DirtyLayout(); }

    // RmlUi can lay out a document while loading it or applying its style,
    // before its first Context::Update. Publish only accepted documents.
    // Context slots have fixed addresses and unload their documents before reuse.
    void PublishLayouts(UiContextStats& owner) noexcept {
        if (m_owner) return;
        m_owner = &owner;
        owner.layoutCount += m_pendingLayouts;
        owner.layoutVersion += m_pendingLayouts;
        m_pendingLayouts = 0u;
    }

protected:
    void OnLayout() override {
        if (m_owner) {
            ++m_owner->layoutCount;
            ++m_owner->layoutVersion;
        } else {
            ++m_pendingLayouts;
        }
        Rml::ElementDocument::OnLayout();
    }

private:
    UiContextStats* m_owner = nullptr;
    uint64_t m_pendingLayouts = 0u;
};

struct KeyboardCaret {
    Rml::Vector2f position{};
    float lineHeight = 0.0f;
};

class NovaRmlSystemInterface final : public Rml::SystemInterface {
public:
    double GetElapsedTime() override { return m_elapsedSeconds; }

    void RouteKeyboard(KeyboardCaret* caret) noexcept { m_destination = caret; }

    void ActivateKeyboard(Rml::Vector2f position, float lineHeight) override {
        if (m_destination != nullptr) *m_destination = KeyboardCaret{position, lineHeight};
    }

    // Deactivation has no source parameter. The context's TextInputHandler
    // clears only its own caret, even when another context has just typed.
    void DeactivateKeyboard() override {}

    bool LogMessage(Rml::Log::Type type, const Rml::String& /*message*/) override {
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT) {
            ++m_errorCount;
        } else if (type == Rml::Log::LT_WARNING) {
            ++m_warningCount;
        }
        return true;
    }

    void AdvanceSeconds(double dt) noexcept {
        if (dt > 0.0) {
            m_elapsedSeconds += dt;
        }
    }

    void Reset() noexcept {
        m_destination = nullptr;
        m_elapsedSeconds = 0.0;
        m_errorCount = 0u;
        m_warningCount = 0u;
    }

    [[nodiscard]] uint64_t ErrorCount() const noexcept { return m_errorCount; }
    [[nodiscard]] uint64_t WarningCount() const noexcept { return m_warningCount; }

private:
    KeyboardCaret* m_destination = nullptr;
    double m_elapsedSeconds = 0.0;
    uint64_t m_errorCount = 0u;
    uint64_t m_warningCount = 0u;
};

class NovaRmlFileInterface final : public Rml::FileInterface {
public:
    static constexpr size_t kMaxOpenHandles = 16u;

    explicit NovaRmlFileInterface(AllocatorContext allocator) noexcept : m_allocator(allocator), m_files(allocator) {}

    [[nodiscard]] Result<void> SetFile(StringView path, StringView contentUtf8) noexcept;
    void RemoveFile(StringView path) noexcept;
    void SetPathFailure(StringView path, bool shouldFail) noexcept;
    [[nodiscard]] const String* TryReadFile(StringView path, bool* outFailed = nullptr) noexcept;

    Rml::FileHandle Open(const Rml::String& path) override;
    void Close(Rml::FileHandle file) override;
    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
    bool Seek(Rml::FileHandle file, long offset, int origin) override;
    size_t Tell(Rml::FileHandle file) override;
    size_t Length(Rml::FileHandle file) override;

    [[nodiscard]] uint64_t LoadFailureCount() const noexcept { return m_loadFailures; }

private:
    struct VirtualFile {
        UiFixedText<128> path{};
        String content;
        bool failOnOpen = false;
        bool removed = false;
    };

    struct OpenHandle {
        bool open = false;
        size_t fileIndex = 0u;
        size_t offset = 0u;
    };

    [[nodiscard]] int32_t FindFileIndex(StringView path) const noexcept;

    AllocatorContext m_allocator{};
    Array<VirtualFile> m_files;
    FixedArray<OpenHandle, kMaxOpenHandles> m_handles{};
    uint64_t m_loadFailures = 0u;
};

// RenderInterface bridge (implemented in rmlui_render_bridge.cpp).
class NovaRmlRenderInterface final : public Rml::RenderInterface {
public:
    NovaRmlRenderInterface() noexcept = default;
    ~NovaRmlRenderInterface() override { Shutdown(); }

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice* device,
                                          render::Graphics2D* graphics2D, uint16_t canvasId, int32_t canvasOrder,
                                          uint16_t viewportId,
                                          UiMeshSubmitMode meshSubmitMode = UiMeshSubmitMode::Auto) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] Result<void> RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                    Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> RegisterExternalTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                            rhi::TextureHandle texture, uint64_t assetVersion) noexcept;
    void UnregisterTextureAsset(StringView path) noexcept;
    void SetTextureAssetProvider(UiTextureAssetResolveFn fn, void* userData) noexcept;
    void SetTextureInvalidationCallback(UiTextureInvalidatedFn fn, void* userData) noexcept;
    void NotifyExternalInvalidation(rhi::TextureHandle texture, UiBridgeTextureInvalidationReason reason) noexcept;

    void BeginContextRender(render::Graphics2D* overrideG2D, float dpr) noexcept;
    void EndContextRender() noexcept;

    void SetGlyphSource(DynamicGlyphAtlas* atlas, uint32_t pageIndex, uint32_t pageGeneration) noexcept;
    [[nodiscard]] Rml::TextureHandle LastGeneratedGlyphTextureHandle() const noexcept {
        return m_lastGeneratedGlyphTexture;
    }

    // In-place premultiplied RGBA8 dirty-rect upload onto an existing stable glyph page texture (G11 / WP-08).
    // Converts ONLY dirty sub-rects, updates slot.cpuRgba in-place for device-lost rebuild,
    // uploads via staging ring with zero full-page rebuild, zero GPU readback, and zero regular WaitIdle().
    [[nodiscard]] bool UpdateGlyphPageDirtyRects(Rml::TextureHandle bridgeTexture, uint32_t pageWidth,
                                                 uint32_t pageHeight, Span<const uint8_t> pageR8,
                                                 Span<const AtlasDirtyRect> dirtyRects) noexcept;

    [[nodiscard]] bool RenderFailed() const noexcept { return m_renderFailed; }
    NOVA_UI_NOINLINE void RejectDraw() noexcept;

    void NotifyFrameSubmitted(rhi::SubmissionToken token, bool finalBatch = true,
                              Span<const rhi::TextureHandle> sampledTextures = {}) noexcept;
    [[nodiscard]] size_t CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice) noexcept;

    // Rml::RenderInterface overrides.
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override;
    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                        Rml::TextureHandle texture) override;
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;
    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i sourceDimensions) override;
    void ReleaseTexture(Rml::TextureHandle texture) override;
    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;
    void SetTransform(const Rml::Matrix4f* transform) override;

    [[nodiscard]] UiRenderStats GetStats() const noexcept;
    [[nodiscard]] Span<const UiDrawRecord> LastFrameDraws() const noexcept { return m_lastFrameDraws.AsSpan(); }

#if !defined(NOVA_SHIPPING) || (NOVA_SHIPPING == 0)
    [[nodiscard]] bool RunInvalidIndexSelfTest() noexcept;
    [[nodiscard]] UiStaleTextureTestResult RunStaleTextureSelfTest() noexcept;
#endif

private:
    struct GlyphSource {
        DynamicGlyphAtlas* atlas = nullptr;
        uint32_t pageIndex = 0u;
        uint32_t pageGeneration = 0u;
    };

    struct GeometrySlot {
        bool alive = false;
        uint32_t generation = 1u;
        uint32_t vertexCount = 0u;
        uint32_t indexCount = 0u;
        uint32_t deviceEpoch = 0u;
        rhi::BufferHandle vertexBuffer{};
        rhi::BufferHandle indexBuffer{};
        rhi::SubmissionToken lastUsedToken{};
        bool drawnInCurrentFrame = false;
        bool needsGpuRebuild = false;
        GlyphSource glyphUvs{};
        uint64_t key = 0u;
        bool cached = false;
        uint32_t prev = kMaxCompiledGeometries;
        uint32_t next = kMaxCompiledGeometries;
        Array<render::Vertex2D> cpuVertices;
        Array<uint32_t> cpuIndices;
        Array<uint16_t> cpuIndices16;
    };

    struct TextureSlot {
        bool alive = false;
        bool externalOwned = false;
        uint32_t generation = 1u;
        int32_t width = 0;
        int32_t height = 0;
        uint32_t drawHits = 0u;
        uint32_t deviceEpoch = 0u;
        rhi::TextureHandle rhiTexture{};
        rhi::SubmissionToken lastUsedToken{};
        bool drawnInCurrentFrame = false;
        Array<uint8_t> cpuRgba;
        GlyphSource source{};
    };

    struct RegisteredTextureAsset {
        UiFixedText<128> path{};
        uint32_t width = 0u;
        uint32_t height = 0u;
        bool externalOwned = false;
        rhi::TextureHandle externalTexture{};
        uint64_t assetVersion = 0u;
        Array<uint8_t> rgba;
    };

    struct StagingSpan {
        uint64_t offset = 0u;
        uint64_t size = 0u;
        rhi::SubmissionToken token{};
    };

    static constexpr uint32_t kMaxStagingSpans = 64u;
    static constexpr uint64_t kDefaultStagingRingBytes = 256u * 1024u;

    void RemoveCached(GeometrySlot& slot) noexcept;
    [[nodiscard]] static bool Matches(const GeometrySlot& slot, Rml::Span<const Rml::Vertex> vertices,
                                      Rml::Span<const int> indices) noexcept;
    [[nodiscard]] uint32_t PendingDeferredCount() const noexcept;
    void Retire(rhi::ResourceKind kind, uint64_t& raw, rhi::SubmissionToken lastUse) noexcept;
    void RetireGeometry(GeometrySlot& slot) noexcept;
    void RetireTexture(TextureSlot& slot) noexcept;
    [[nodiscard]] bool ShouldSubmitCpuMesh() const noexcept;
    static void DeferredDestroyCallback(void* ctx, const rhi::DeletionRecord& record) noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE bool UploadGeometryGpuBuffers(GeometrySlot& slot) noexcept;
    NOVA_UI_NOINLINE void ReclaimCompletedStagingSpans() noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE bool AllocateStagingRegion(uint64_t alignedBytes, uint64_t& outOffset) noexcept;
    void RecordStagingSpanToken(uint64_t offset, uint64_t alignedBytes, rhi::SubmissionToken token) noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE bool UploadTexturePixels(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                            Span<const uint8_t> rgbaPixels,
                                                            rhi::SubmissionToken* outToken) noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE bool StageDirtyRectSubImage(TextureSlot& slot, rhi::CommandEncoder& encoder,
                                                               uint64_t stagingOffset, uint32_t pageWidth, uint32_t rx,
                                                               uint32_t ry, uint32_t w, uint32_t h) noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE bool FinishAndSubmitDirtyRectUpload(TextureSlot& slot, rhi::CommandEncoder& encoder,
                                                                       uint64_t baseOffset,
                                                                       uint64_t alignedBytes) noexcept;
    [[nodiscard]] NOVA_UI_NOINLINE Rml::TextureHandle BindExternalTexture(uint32_t width, uint32_t height,
                                                                          rhi::TextureHandle externalTex) noexcept;
    NOVA_UI_NOINLINE void ReleaseDeviceResources(bool releaseOld) noexcept;

    AllocatorContext m_allocator{};
    rhi::IDevice* m_device = nullptr;
    uint32_t m_deviceEpoch = 0u;
    render::Graphics2D* m_defaultGraphics2D = nullptr;
    render::Graphics2D* m_activeGraphics2D = nullptr;
    uint16_t m_canvasId = 2u;
    int32_t m_canvasOrder = render::kScreenCanvasDefaultOrder;
    uint16_t m_viewportId = 1u;
    UiMeshSubmitMode m_meshSubmitMode = UiMeshSubmitMode::Auto;
    bool m_initialized = false;

    FixedArray<GeometrySlot, kMaxCompiledGeometries> m_geometries{};
    FixedArray<uint32_t, kMaxCompiledGeometries> m_cacheHeads{};
    uint32_t m_freeCursor = 0u;
    uint32_t m_cpuReuseEnd = 0u;
    FixedArray<TextureSlot, kMaxBridgeTextures> m_textures{};

    // Ring-managed staging buffer eliminating regular WaitIdle() on incremental glyph/texture uploads.
    rhi::BufferHandle m_textureStagingBuffer{};
    uint64_t m_textureStagingCapacity = 0u;
    uint64_t m_stagingWritePos = 0u;
    uint64_t m_stagingReadPos = 0u;
    FixedArray<StagingSpan, kMaxStagingSpans> m_stagingSpans{};
    uint32_t m_stagingSpanHead = 0u;
    uint32_t m_stagingSpanCount = 0u;
    rhi::SubmissionToken m_stagingToken{};
    Array<uint8_t> m_dirtyRectScratch;

    rhi::DeferredDeletionQueue m_deferredQueue;
    uint32_t m_unqueuedResources = 0u;
    uint64_t m_nextDeferredId = 0u;
    rhi::SubmissionToken m_lastSubmittedToken{};

    Array<UiDrawRecord> m_lastFrameDraws;
    Array<RegisteredTextureAsset> m_textureAssets;
    UiTextureAssetResolveFn m_assetProviderFn = nullptr;
    void* m_assetProviderUserData = nullptr;
    UiTextureInvalidatedFn m_textureInvalidatedFn = nullptr;
    void* m_textureInvalidatedUserData = nullptr;
    GlyphSource m_glyphSource{};
    Rml::TextureHandle m_lastGeneratedGlyphTexture = 0u;
    bool m_renderFailed = false;
    bool m_rendering = false;

    bool m_scissorEnabled = false;
    rhi::Rect2D m_scissorRect{};
    bool m_hasCustomTransform = false;
    Mat3 m_currentTransform = Mat3::Identity();
    UiRenderStats m_stats{};
};

// FontEngineInterface bridge (implemented in rmlui_font_bridge.cpp).
class NovaRmlFontEngine final : public Rml::FontEngineInterface {
public:
    NovaRmlFontEngine() noexcept = default;
    ~NovaRmlFontEngine() override { ReleaseFontResources(); }

    void Configure(AllocatorContext allocator, DynamicGlyphAtlas* atlas, IGlyphRasterizer* rasterizer,
                   NovaRmlRenderInterface* render, NovaRmlFileInterface* files) noexcept;
    void SetRasterizer(IGlyphRasterizer* rasterizer) noexcept;
    void SetActiveScale(float scale) noexcept;

    void Initialize() override {}
    void Shutdown() override { ReleaseFontResources(); }
    bool LoadFontFace(const Rml::String& fileName, int faceIndex, bool fallbackFace,
                      Rml::Style::FontWeight weight) override;
    bool LoadFontFace(Rml::Span<const Rml::byte> data, int faceIndex, const Rml::String& family,
                      Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool fallbackFace) override;
    Rml::FontFaceHandle GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
                                          Rml::Style::FontWeight weight, int size) override;
    Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle handle,
                                              const Rml::FontEffectList& fontEffects) override;
    const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle) override;
    int GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView text,
                       const Rml::TextShapingContext& textShapingContext, Rml::Character priorCharacter) override;
    int GenerateString(Rml::RenderManager& renderManager, Rml::FontFaceHandle faceHandle,
                       Rml::FontEffectsHandle fontEffectsHandle, Rml::StringView text, Rml::Vector2f position,
                       Rml::ColourbPremultiplied colour, float opacity,
                       const Rml::TextShapingContext& textShapingContext, Rml::TexturedMeshList& meshList) override;
    int GetVersion(Rml::FontFaceHandle handle) override;
    void ReleaseFontResources() override;

    [[nodiscard]] bool TakeWebFontChange() noexcept;
    void CheckPageVersions() noexcept;
    // Uploads pending dirty glyph rects in-place onto existing stable RGBA8 page textures (0 full rebuilds).
    [[nodiscard]] uint32_t SyncDirtyPageTextures() noexcept;
    void PinUploadedColorPages() noexcept;
    void NotifyColorPagesSubmitted(rhi::SubmissionToken token, bool finalBatch) noexcept;
    void MarkColorPageTexturesDirty() noexcept;
    void OnAtlasPageEvicted() noexcept;
    void BumpAllFaceVersions() noexcept;
    [[nodiscard]] Result<UiTextMetrics> MeasureDetailed(StringView utf8, int32_t pixelSize, float scale) noexcept;
    [[nodiscard]] Result<void> QueryParagraphLayout(StringView utf8, const UiTextLayoutRequest& request,
                                                    AllocatorContext allocator,
                                                    UiTextParagraphLayout& outLayout) noexcept;
    [[nodiscard]] bool TryQueryDirectWriteCaret(const UiTextParagraphLayout& layout, uint32_t byteOffset,
                                                UiCaretGeometry& outCaret) const noexcept;
    [[nodiscard]] bool TryHitTestDirectWritePoint(const UiTextParagraphLayout& layout, float x, float y,
                                                  uint32_t& outByteOffset) const noexcept;
    [[nodiscard]] bool TryQueryDirectWriteSelectionRects(const UiTextParagraphLayout& layout, uint32_t loByte,
                                                         uint32_t hiByte, Span<UiRectF> outRects,
                                                         uint32_t& outCount) const noexcept;
    [[nodiscard]] uint64_t LayoutEpoch() const noexcept { return m_layoutEpoch; }
    void InvalidateLayoutCache() noexcept;
    [[nodiscard]] int32_t PrimaryFontVersion(int32_t pixelSize) const noexcept;
    [[nodiscard]] uint64_t VersionBumpCount() const noexcept { return m_versionBumps; }
    [[nodiscard]] uint64_t GenerateStringCallCount() const noexcept { return m_generateStringCalls; }

#if defined(_WIN32)
    struct DWriteUnitEntry {
        uint32_t utf8ByteStart = 0u;
        uint32_t utf8ByteLength = 0u;
        uint32_t clusterIndex = 0u;
    };

    struct DWriteLineEntry {
        uint32_t utf16Start = 0u;
        uint32_t utf16Length = 0u;
        uint32_t newlineLength = 0u;
        float top = 0.0f;
        float height = 0.0f;
    };
#endif

private:
    struct FaceEntry {
        bool used = false;
        UiFixedText<64> family{};
        uint32_t familyHash = 1u;
        uint16_t pixelSize = 20u;
        uint16_t weight = 400u;
        uint8_t style = 0u;
        int32_t version = 1;
        FontFaceMetrics cachedMetrics{};
        Rml::FontMetrics rmlMetrics{};
    };

    struct CachedParagraphLayout {
        bool valid = false;
        uint64_t lastUseSeq = 0u;
        uint64_t textHash = 0u;
        uint64_t layoutEpoch = 0u;
        uint32_t familyHash = 0u;
        uint32_t fontVersion = 0u;
        int32_t pixelSize = 0;
        uint16_t scaleMilli = 1000u;
        int32_t maxWidthMilli = 0;
        UiTextDirection requestedDirection = UiTextDirection::Auto;
        UiTextDirection resolvedDirection = UiTextDirection::Ltr;
        UiTextLayoutSource source = UiTextLayoutSource::AtlasClusterMetrics;
        uint32_t lineCount = 0u;
        float totalWidthPx = 0.0f;
        float totalHeightPx = 0.0f;
        float lineHeightPx = 0.0f;
        float ascentPx = 0.0f;
        float descentPx = 0.0f;
        bool certifiedShaping = false;
        bool webCanvasClusterApiAvailable = false;
        bool usedWebCanvasFallback = false;
        bool hasMissingGlyphs = false;
        bool hasUtf8Errors = false;
        String text{};
        Array<UiTextRunInfo> runs{};
        Array<UiTextClusterInfo> clusters{};
#if defined(_WIN32)
        void* dwriteLayout = nullptr;
        uint32_t dwriteUtf16Length = 0u;
        Array<DWriteUnitEntry> dwriteUnits{};
        Array<DWriteLineEntry> dwriteLines{};
#endif
    };

    void RefreshFaceMetrics(FaceEntry& face) noexcept;
    NOVA_UI_NOINLINE void HandleWebFontRegistered() noexcept;
    [[nodiscard]] GlyphKey MakeGlyphKey(const FaceEntry* face, uint32_t familyHash, uint32_t cp,
                                        uint16_t pixelSize) const noexcept;
    [[nodiscard]] int32_t FindOrCreateFaceIndex(StringView family, int32_t sizePx, uint16_t weight,
                                                uint8_t style) noexcept;
    [[nodiscard]] FaceEntry* ResolveFace(Rml::FontFaceHandle handle) noexcept;
    [[nodiscard]] const FaceEntry* ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept;
    Rml::Texture EnsurePageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex);
    bool UploadPageTextureToRml(uint32_t pageIndex, const Rml::CallbackTextureInterface& texInterface);
    [[nodiscard]] bool SyncSinglePageDirtyRects(uint32_t pageIndex) noexcept;
    Rml::Texture EnsureColorPageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex);
    bool UploadColorPageTextureToRml(uint32_t pageIndex, const Rml::CallbackTextureInterface& texInterface);
    void ReleaseColorPageResources() noexcept;
#if defined(_WIN32)
    [[nodiscard]] bool EnsureDirectWriteInitialized() noexcept;
    void ReleaseDirectWrite() noexcept;
    static void ReleaseCachedDWriteLayout(CachedParagraphLayout& slot) noexcept;
    [[nodiscard]] const CachedParagraphLayout* FindMatchingCachedDWriteLayout(
        const UiTextParagraphLayout& layout) const noexcept;
    [[nodiscard]] bool TryBuildDirectWriteParagraphLayout(
        StringView utf8, StringView family, int32_t clampedSize, float effectiveScale, float maxWidth, bool baseRtl,
        AllocatorContext allocator, UiTextParagraphLayout& outLayout, void*& outDWriteLayout,
        uint32_t& outUtf16Length, Array<DWriteUnitEntry>& outUnits, Array<DWriteLineEntry>& outLines) noexcept;
#endif

    AllocatorContext m_allocator{};
    DynamicGlyphAtlas* m_atlas = nullptr;
    NovaRmlRenderInterface* m_render = nullptr;
    NovaRmlFileInterface* m_files = nullptr;
    IGlyphRasterizer* m_rasterizer = nullptr;
    float m_activeScale = 1.0f;
    uint32_t m_lastWebFontGen = 0u;
    uint8_t m_fontKeyVersion = 1u;
    bool m_webFontChanged = false;
    FixedArray<FaceEntry, kMaxFontFaces> m_faces{};
    FixedArray<CachedParagraphLayout, kMaxCachedParagraphLayouts> m_layoutCache{};
    uint64_t m_layoutEpoch = 1u;
    uint64_t m_layoutCacheSeq = 0u;
    FixedArray<Rml::CallbackTexture, kMaxAtlasPagesHardLimit> m_pageTextures{};
    FixedArray<Rml::TextureHandle, kMaxAtlasPagesHardLimit> m_pageBridgeHandles{};
    FixedArray<uint32_t, kMaxAtlasPagesHardLimit> m_pageUploadedGen{};
    FixedArray<bool, kMaxAtlasPagesHardLimit> m_pageUploaded{};
    FixedArray<bool, kMaxAtlasPagesHardLimit> m_pageTextureDirty{};
    FixedArray<Rml::CallbackTexture, kMaxColorAtlasPagesHardLimit> m_colorPageTextures{};
    FixedArray<uint32_t, kMaxColorAtlasPagesHardLimit> m_colorPageUploadedGen{};
    FixedArray<uint32_t, kMaxColorAtlasPagesHardLimit> m_colorPageUploadedGlyphCount{};
    FixedArray<bool, kMaxColorAtlasPagesHardLimit> m_colorPageUploaded{};
    FixedArray<bool, kMaxColorAtlasPagesHardLimit> m_colorPageTextureDirty{};
    FixedArray<uint32_t, kMaxColorAtlasPagesHardLimit> m_colorPagePinnedGen{};
#if defined(_WIN32)
    void* m_dwriteFactory = nullptr;
    void* m_dwriteCollection = nullptr;
    void* m_dwriteLoadedModule = nullptr;
#endif
    uint64_t m_versionBumps = 0u;
    uint64_t m_generateStringCalls = 0u;
};

enum class ModelFieldKind : uint8_t {
    Int32 = 0,
    Float32 = 1,
    Bool = 2,
    Text = 3,
};

struct DataModelSlot;
struct ModelFieldSlot {
    DataModelSlot* owner = nullptr;
    uint64_t sourceId = 0;
    ModelFieldSlot* nextSource = nullptr;
    ModelFieldSlot* nextName = nullptr;
    ModelFieldSlot* nextPending = nullptr;
    bool pending = false;
    int32_t pendingInt = 0;
    float pendingFloat = 0.0f;
    bool pendingBool = false;
    String pendingText{};
    bool used = false;
    UiFixedText<64> name{};
    ModelFieldKind kind = ModelFieldKind::Int32;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    bool boolValue = false;
    String textValue{};
};

struct DataModelSlot {
    bool used = false;
    UiFixedText<64> name{};
    Rml::DataModelConstructor constructor{};
    Rml::DataModelHandle handle{};
    // Reserve once: Rml getters and both intrusive lists borrow stable addresses.
    Array<ModelFieldSlot> fields{};
    FixedArray<ModelFieldSlot*, 256> byName{};
    bool declared = false;
    uint32_t fieldCount = 0u;
    uint32_t actionCount = 0u;
};

struct ElementHandleSlot {
    bool alive = false;
    uint32_t generation = 1u;
    uint32_t documentGeneration = 0u;
    Rml::Element* element = nullptr;
    Rml::ElementDocument* ownerDocument = nullptr;
};

struct DedupKey {
    uint64_t targetTick = 0u;
    uint32_t actionId = 0u;
    UiFixedText<64> sourceElementId{};
};

struct ContextSlot;

// RmlUi dispatches the caret through its process-wide SystemInterface just
// before TextInputHandler::OnActivate. Capture the triggering event first.
struct ContextKeyboard final : Rml::TextInputHandler, Rml::EventListener {
    NovaRmlSystemInterface* system = nullptr;
    ContextSlot* owner = nullptr;
    Rml::TextInputContext* input = nullptr;
    uint64_t generation = 0u;
    KeyboardCaret caret{};

    void ProcessEvent(Rml::Event&) override { system->RouteKeyboard(&caret); }
    void OnActivate(Rml::TextInputContext* active) override;
    void OnDeactivate(Rml::TextInputContext* active) override;
    void OnDestroy(Rml::TextInputContext* active) override { OnDeactivate(active); }
};

struct ContextSlot {
    bool alive = false;
    uint32_t generation = 1u;
    UiFixedText<64> name{};
    int32_t width = 0;
    int32_t height = 0;
    float dpr = 1.0f;
    bool pendingResize = false;
    UiRectI viewport{};

    Rml::Context* rmlContext = nullptr;
    Rml::ElementDocument* activeDocument = nullptr;
    Rml::ElementDocument* primaryDocument = nullptr;
    uint32_t primaryDocumentGeneration = 0u;
    uint32_t documentGeneration = 0u;
    bool initialLayoutDone = false;
    bool inputEnabled = false;
    bool localeBlocked = false;
    // Ignore a delayed commit from the old control until the IME starts a
    // new composition or explicitly cancels the interrupted one.
    bool imeInterrupted = false;
    uint64_t imeCompositionGen = 0u;
    ContextKeyboard keyboard{};
    UiInputModalityState inputModality{};
    bool gamepadConfirmHeld = false;
    bool gamepadCancelHeld = false;
    double lastUpdateTime = 0.0;
    bool dirty = false;
    bool retryFontLayout = false;
    bool fontWaitingOnGpu = false;
    enum class FontRedraw : uint8_t { Idle, Rejected, Ready };
    FontRedraw fontRedraw = FontRedraw::Idle;

    uint64_t worldKey = 1u;
    uint64_t targetTick = 0u;
    uint64_t entityRef = 0u;
    uint64_t nextSourceSequence = 1u;

    bool modalActive = false;
    UiFixedText<64> modalBackdropId{};
    UiKeyCaptureState keyCapture{};
    UiImeState ime{};
    struct TextEditSession {
        Rml::Element* element = nullptr;
        uint64_t generation = 0u;
        uint64_t syncedTextHash = 0u;
        uint32_t syncedTextLen = 0u;
        int32_t syncedRmlStart = -1;
        int32_t syncedRmlEnd = -1;
        uint32_t anchorByte = 0u;
        uint32_t focusByte = 0u;
        float preferredCaretX = -1.0f;
        bool hasPreferredCaretX = false;
        bool initialized = false;
    };
    TextEditSession editSession{};
    Rml::Element* focusedElement = nullptr;
    Rml::ElementDocument* focusedElementOwner = nullptr;

    UiDocumentHandle subscription{};
    FixedArray<ModelFieldSlot*, 256> sources{};
    ModelFieldSlot* pendingFields = nullptr;
    FixedArray<DataModelSlot, kMaxDataModelsPerContext> dataModels{};

    // Dynamic element handle storage & O(1) element->slot index (fixes 256-slot CaptureDomSnapshot exhaustion).
    // Uses uint64_t key (not uintptr_t) so HashKey is unambiguous on both wasm32 (unsigned long) and 64-bit.
    Array<ElementHandleSlot> elements{};
    FlatHashMap<uint64_t, uint32_t> elementIndex{};
    // Layout-cached hidden element rects (eliminates full-DOM DFS scan on every empty click).
    Array<UiRectI> hiddenElementRects{};

    FixedArray<UiActionEvent, kMaxActionQueue> actionQueue{};
    uint32_t actionQueueCount = 0u;
    FixedArray<DedupKey, kMaxStepDedup> stepDedup{};
    uint32_t stepDedupCount = 0u;

    UiContextStats stats{};
};

// Shared DataModel helpers defined in rmlui_data_model.cpp.
[[nodiscard]] bool ValidFieldText(StringView text) noexcept;
void QueueField(ContextSlot& ctx, ModelFieldSlot& field) noexcept;
void FinishFields(ContextSlot& ctx, bool publish) noexcept;
void Unsubscribe(ContextSlot& ctx) noexcept;

} // namespace nova::ui::detail

namespace nova::ui {

struct UiSystemImpl {
    AllocatorContext allocator{};
    bool initialized = false;
    uint64_t frameCounter = 0u;
    uint32_t updatedContextMask = 0u;
    bool frameSubmitted = false;
    uint64_t globalLateEventsIgnored = 0u;

    detail::NovaRmlSystemInterface systemInterface;
    detail::NovaRmlFileInterface fileInterface;
#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
    DesktopGlyphRasterizer desktopRasterizer;
#endif
    IGlyphRasterizer* activeRasterizer = nullptr;
    DynamicGlyphAtlas atlas;
    detail::NovaRmlFontEngine fontEngine;
    detail::NovaRmlRenderInterface renderInterface;
    Rml::ElementInstancerGeneric<detail::NovaTrackedDocument> documentInstancer;

    FixedArray<detail::ContextSlot, detail::kMaxContexts> contexts{};

    explicit UiSystemImpl(AllocatorContext alloc) noexcept : allocator(alloc), fileInterface(alloc) {}

    [[nodiscard]] detail::ContextSlot* ResolveContext(UiContextHandle handle) noexcept;
    [[nodiscard]] const detail::ContextSlot* ResolveContextConst(UiContextHandle handle) const noexcept;
    [[nodiscard]] detail::DataModelSlot* FindDataModel(detail::ContextSlot& ctx, StringView modelName) noexcept;
    [[nodiscard]] detail::ModelFieldSlot* FindModelField(detail::DataModelSlot& model, StringView fieldName) noexcept;
    [[nodiscard]] Rml::ElementDocument* ResolveDocumentHandle(detail::ContextSlot& ctx,
                                                              UiDocumentHandle doc) const noexcept;
    void InvalidateDocumentElementHandles(detail::ContextSlot& ctx) noexcept;
    void PruneStaleElementHandles(detail::ContextSlot& ctx, const Rml::ElementDocument* closedDoc = nullptr) noexcept;
    [[nodiscard]] Rml::Element* ResolveElementHandle(UiElementHandle handle,
                                                     detail::ContextSlot** outCtx = nullptr) noexcept;
    [[nodiscard]] UiElementHandle RegisterElementHandle(detail::ContextSlot& ctx, uint32_t ctxSlot1Based,
                                                        Rml::Element* element) noexcept;
    void RefreshHiddenElementRectCache(detail::ContextSlot& ctx) noexcept;
    void PushActionEvent(detail::ContextSlot& ctx, uint32_t actionId, StringView actionName, Rml::Event& event,
                         const Rml::VariantList& args) noexcept;
    [[nodiscard]] Result<void> ValidateRmlStylesheets(StringView rmlUtf8, detail::ContextSlot& ctx,
                                                      StringView sourceName) noexcept;
};

} // namespace nova::ui
