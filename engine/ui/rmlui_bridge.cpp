#include "ui_system.hpp"
#include "internal/ui_window_stack_bridge.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/RenderManager.h>

#include <cmath>
#include <new>
#include <string.h>
#include <stdlib.h>
#include <utility>

#include "commands/command_encoder.hpp"
#include "draw_types.hpp"
#include "hash/hash.hpp"
#include "resources/deferred_deletion.hpp"
#include "text/string.hpp"
#include "text/utf8.hpp"

namespace nova::ui {

namespace {

constexpr uint32_t kMaxContexts = 16u;
constexpr uint32_t kMaxDataModelsPerContext = 8u;
constexpr uint32_t kMaxFieldsPerModel = 512u;
constexpr uint32_t kMaxActionsPerModel = 16u;
constexpr uint32_t kMaxElementSlots = 256u;
constexpr uint32_t kMaxActionQueue = 128u;
constexpr uint32_t kMaxStepDedup = 128u;
constexpr uint32_t kMaxCompiledGeometries = 2048u;
constexpr uint32_t kMaxBridgeTextures = 256u;
constexpr uint32_t kMaxFontFaces = 64u;
constexpr uint32_t kHandleSlotMask = 0xFFFu;
constexpr uint32_t kHandleGenShift = 12u;
constexpr uint32_t kHandleGenMask = 0xFFFFFu;

[[nodiscard]] Error MakeUiError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("UI.System"), StringView(message), position};
}

[[nodiscard]] uint64_t EncodeBridgeHandle(uint32_t slotIndex, uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation & kHandleGenMask) << kHandleGenShift) |
           static_cast<uint64_t>((slotIndex + 1u) & kHandleSlotMask);
}

[[nodiscard]] bool DecodeBridgeHandle(uintptr_t handle, uint32_t maxSlots, uint32_t& outSlotIndex,
                                      uint32_t& outGeneration) noexcept {
    const uint64_t raw = static_cast<uint64_t>(handle);
    if (raw == 0u || raw > 0xFFFFFFFFu) {
        return false;
    }
    const uint32_t oneBasedSlot = static_cast<uint32_t>(raw) & kHandleSlotMask;
    const uint32_t gen = (static_cast<uint32_t>(raw) >> kHandleGenShift) & kHandleGenMask;
    if (oneBasedSlot == 0u || oneBasedSlot > maxSlots || gen == 0u) {
        return false;
    }
    outSlotIndex = oneBasedSlot - 1u;
    outGeneration = gen;
    return true;
}

[[nodiscard]] uint32_t BumpGen20(uint32_t gen) noexcept {
    const uint32_t next = (gen + 1u) & kHandleGenMask;
    return next == 0u ? 1u : next;
}

[[nodiscard]] uint32_t HashStringView32(StringView view) noexcept {
    if (view.IsEmpty()) {
        return 1u;
    }
    const uint32_t h = static_cast<uint32_t>(Hash64(view.Data(), view.Size(), UINT64_C(0x55495354)));
    return h == 0u ? 1u : h;
}

[[nodiscard]] int32_t RoundToInt32(float v) noexcept { return static_cast<int32_t>(floorf(v + 0.5f)); }

[[nodiscard]] uint64_t AlignUpU64(uint64_t value, uint64_t alignment) noexcept {
    const uint64_t mask = alignment - 1u;
    return (value + mask) & ~mask;
}

[[nodiscard]] bool ResizeBytes(Array<uint8_t>& arr, size_t count) noexcept {
    if (!arr.Reserve(count)) {
        return false;
    }
    while (arr.Size() > count) {
        arr.PopBack();
    }
    while (arr.Size() < count) {
        if (!arr.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

// Strict structural RCSS validator used before replacing live documents or themes (UI-02, FONT-06).
[[nodiscard]] bool ValidateRcssSyntax(StringView rcss) noexcept {
    if (rcss.IsEmpty()) {
        return false;
    }
    int32_t braceDepth = 0;
    bool inComment = false;
    bool inQuote = false;
    char quoteChar = '\0';
    bool hasRule = false;
    bool sawColonInDecl = false;
    bool sawTokenInDecl = false;

    const char* data = rcss.Data();
    const size_t len = rcss.Size();
    for (size_t i = 0; i < len; ++i) {
        const char c = data[i];
        if (inComment) {
            if (c == '*' && i + 1u < len && data[i + 1u] == '/') {
                inComment = false;
                ++i;
            }
            continue;
        }
        if (inQuote) {
            if (c == '\\' && i + 1u < len) {
                ++i;
                continue;
            }
            if (c == quoteChar) {
                inQuote = false;
            }
            continue;
        }
        if (c == '/' && i + 1u < len && data[i + 1u] == '*') {
            inComment = true;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            inQuote = true;
            quoteChar = c;
            if (braceDepth > 0) {
                sawTokenInDecl = true;
            }
            continue;
        }
        if (c == '{') {
            ++braceDepth;
            hasRule = true;
            sawColonInDecl = false;
            sawTokenInDecl = false;
        } else if (c == '}') {
            if (braceDepth <= 0) {
                return false;
            }
            if (sawTokenInDecl && !sawColonInDecl) {
                return false;
            }
            --braceDepth;
            sawColonInDecl = false;
            sawTokenInDecl = false;
        } else if (braceDepth > 0) {
            if (c == ':') {
                sawColonInDecl = true;
            } else if (c == ';') {
                if (sawTokenInDecl && !sawColonInDecl) {
                    return false;
                }
                sawColonInDecl = false;
                sawTokenInDecl = false;
            } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                sawTokenInDecl = true;
            }
        }
    }
    return !inComment && !inQuote && braceDepth == 0 && hasRule;
}

// Extracts <link ... href="..."/> RCSS hrefs and inline <style>...</style> blocks from RML.
[[nodiscard]] bool ExtractLinkedRcssHrefs(StringView rml, Array<UiFixedText<128>>& outHrefs) noexcept {
    const char* data = rml.Data();
    const size_t len = rml.Size();
    size_t pos = 0u;
    while (pos + 5u < len) {
        if (data[pos] == '<' && memcmp(data + pos, "<link", 5u) == 0) {
            size_t end = pos + 5u;
            while (end < len && data[end] != '>') {
                ++end;
            }
            if (end >= len) {
                return false;
            }
            const StringView tag(data + pos, end - pos + 1u);
            // Check for href="..."
            for (size_t k = 0; k + 6u < tag.Size(); ++k) {
                if (memcmp(tag.Data() + k, "href=", 5u) == 0) {
                    const char q = tag.Data()[k + 5u];
                    if (q == '"' || q == '\'') {
                        size_t valStart = k + 6u;
                        size_t valEnd = valStart;
                        while (valEnd < tag.Size() && tag.Data()[valEnd] != q) {
                            ++valEnd;
                        }
                        if (valEnd < tag.Size() && valEnd > valStart) {
                            UiFixedText<128> href;
                            href.Assign(StringView(tag.Data() + valStart, valEnd - valStart));
                            (void)outHrefs.TryPushBack(href);
                        }
                    }
                }
            }
            pos = end + 1u;
        } else {
            ++pos;
        }
    }
    return true;
}

[[nodiscard]] bool ValidateInlineStyleBlocks(StringView rml) noexcept {
    const char* data = rml.Data();
    const size_t len = rml.Size();
    size_t pos = 0u;
    while (pos + 7u < len) {
        if (data[pos] == '<' && memcmp(data + pos, "<style", 6u) == 0) {
            size_t openEnd = pos + 6u;
            while (openEnd < len && data[openEnd] != '>') {
                ++openEnd;
            }
            if (openEnd >= len) {
                return false;
            }
            const size_t bodyStart = openEnd + 1u;
            size_t closePos = bodyStart;
            bool foundClose = false;
            while (closePos + 8u <= len) {
                if (memcmp(data + closePos, "</style>", 8u) == 0) {
                    foundClose = true;
                    break;
                }
                ++closePos;
            }
            if (!foundClose) {
                return false;
            }
            const StringView cssBody(data + bodyStart, closePos - bodyStart);
            if (!ValidateRcssSyntax(cssBody)) {
                return false;
            }
            pos = closePos + 8u;
        } else {
            ++pos;
        }
    }
    return true;
}

[[nodiscard]] bool IsElementVisibleChain(Rml::Element* element) noexcept {
    Rml::Element* cur = element;
    while (cur != nullptr) {
        if (cur->GetDisplay() == Rml::Style::Display::None) {
            return false;
        }
        const Rml::Property* vis = cur->GetProperty(Rml::PropertyId::Visibility);
        if (vis != nullptr && vis->Get<Rml::Style::Visibility>() != Rml::Style::Visibility::Visible) {
            return false;
        }
        cur = cur->GetParentNode();
    }
    return true;
}

[[nodiscard]] UiRectI ReadElementBorderRect(Rml::Element* element) noexcept {
    UiRectI rect{};
    if (element == nullptr) {
        return rect;
    }
    const Rml::Vector2f pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    rect.x = RoundToInt32(pos.x);
    rect.y = RoundToInt32(pos.y);
    rect.width = RoundToInt32(size.x);
    rect.height = RoundToInt32(size.y);
    return rect;
}

void ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept {
    outText.Clear();
    if (element == nullptr) {
        return;
    }
    const int childCount = element->GetNumChildren(false);
    for (int i = 0; i < childCount; ++i) {
        const Rml::Element* child = element->GetChild(i);
        if (child != nullptr && child->GetTagName() == "#text") {
            const Rml::ElementText* textNode = rmlui_dynamic_cast<const Rml::ElementText*>(child);
            if (textNode != nullptr) {
                const Rml::String& t = textNode->GetText();
                outText.Append(StringView(t.c_str(), t.size()));
            }
        }
    }
    if (outText.IsEmpty()) {
        const Rml::String valAttr = element->GetAttribute<Rml::String>("value", "");
        if (!valAttr.empty()) {
            outText.Assign(StringView(valAttr.c_str(), valAttr.size()));
        }
    }
}

struct ContextSlot;

class NovaTrackedDocument final : public Rml::ElementDocument {
public:
    RMLUI_RTTI_DefineWithParent(NovaTrackedDocument, Rml::ElementDocument)

    explicit NovaTrackedDocument(const Rml::String& tag) : Rml::ElementDocument(tag) {}
    ~NovaTrackedDocument() override = default;

    static void SetActiveLayoutCounter(uint64_t* layoutCountPtr, uint64_t* layoutVersionPtr) noexcept {
        s_layoutCount = layoutCountPtr;
        s_layoutVersion = layoutVersionPtr;
    }

protected:
    void OnLayout() override {
        if (s_layoutCount != nullptr) {
            ++(*s_layoutCount);
        }
        if (s_layoutVersion != nullptr) {
            ++(*s_layoutVersion);
        }
        Rml::ElementDocument::OnLayout();
    }

private:
    static inline uint64_t* s_layoutCount = nullptr;
    static inline uint64_t* s_layoutVersion = nullptr;
};

class NovaRmlSystemInterface final : public Rml::SystemInterface {
public:
    double GetElapsedTime() override { return m_elapsedSeconds; }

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
        m_elapsedSeconds = 0.0;
        m_errorCount = 0u;
        m_warningCount = 0u;
    }

    [[nodiscard]] uint64_t ErrorCount() const noexcept { return m_errorCount; }
    [[nodiscard]] uint64_t WarningCount() const noexcept { return m_warningCount; }

private:
    double m_elapsedSeconds = 0.0;
    uint64_t m_errorCount = 0u;
    uint64_t m_warningCount = 0u;
};

class NovaRmlFileInterface final : public Rml::FileInterface {
public:
    static constexpr size_t kMaxOpenHandles = 16u;

    explicit NovaRmlFileInterface(AllocatorContext allocator) noexcept : m_allocator(allocator), m_files(allocator) {}

    [[nodiscard]] Result<void> SetFile(StringView path, StringView contentUtf8) noexcept {
        if (path.IsEmpty()) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "virtual file path is empty", 1));
        }
        for (size_t i = 0; i < m_files.Size(); ++i) {
            if (m_files.Data()[i].path.Equals(path)) {
                if (!m_files.Data()[i].content.TryAssign(contentUtf8)) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file update OOM", 2));
                }
                m_files.Data()[i].removed = false;
                return Result<void>::Success();
            }
        }
        VirtualFile entry;
        entry.path.Assign(path);
        entry.content = String(m_allocator);
        if (!entry.content.TryAssign(contentUtf8)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file content OOM", 3));
        }
        if (m_files.Size() >= m_files.Capacity()) {
            if (!m_files.Reserve(m_files.Capacity() * 2u + 16u)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file table OOM", 4));
            }
        }
        if (!m_files.TryPushBack(std::move(entry))) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "virtual file push failed", 5));
        }
        return Result<void>::Success();
    }

    void RemoveFile(StringView path) noexcept {
        for (size_t i = 0; i < m_files.Size(); ++i) {
            if (m_files.Data()[i].path.Equals(path)) {
                m_files.Data()[i].removed = true;
                m_files.Data()[i].content.Clear();
                return;
            }
        }
    }

    void SetPathFailure(StringView path, bool shouldFail) noexcept {
        for (size_t i = 0; i < m_files.Size(); ++i) {
            if (m_files.Data()[i].path.Equals(path)) {
                m_files.Data()[i].failOnOpen = shouldFail;
                return;
            }
        }
        if (shouldFail) {
            VirtualFile entry;
            entry.path.Assign(path);
            entry.content = String(m_allocator);
            entry.failOnOpen = true;
            entry.removed = true;
            if (m_files.Size() >= m_files.Capacity()) {
                (void)m_files.Reserve(m_files.Capacity() * 2u + 16u);
            }
            (void)m_files.TryPushBack(std::move(entry));
        }
    }

    [[nodiscard]] const String* TryReadFile(StringView path, bool* outFailed = nullptr) noexcept {
        if (outFailed != nullptr) {
            *outFailed = false;
        }
        const int32_t idx = FindFileIndex(path);
        if (idx < 0) {
            if (outFailed != nullptr) {
                *outFailed = true;
            }
            ++m_loadFailures;
            return nullptr;
        }
        const VirtualFile& vf = m_files.Data()[static_cast<size_t>(idx)];
        if (vf.failOnOpen || vf.removed) {
            if (outFailed != nullptr) {
                *outFailed = true;
            }
            ++m_loadFailures;
            return nullptr;
        }
        return &vf.content;
    }

    Rml::FileHandle Open(const Rml::String& path) override {
        const StringView view(path.c_str(), path.size());
        const int32_t idx = FindFileIndex(view);
        if (idx < 0 || m_files.Data()[static_cast<size_t>(idx)].failOnOpen ||
            m_files.Data()[static_cast<size_t>(idx)].removed) {
            ++m_loadFailures;
            return 0;
        }
        for (size_t i = 0; i < kMaxOpenHandles; ++i) {
            if (!m_handles[i].open) {
                m_handles[i].open = true;
                m_handles[i].fileIndex = static_cast<size_t>(idx);
                m_handles[i].offset = 0u;
                return static_cast<Rml::FileHandle>(i + 1u);
            }
        }
        return 0;
    }

    void Close(Rml::FileHandle file) override {
        if (file == 0u || file > kMaxOpenHandles) {
            return;
        }
        m_handles[file - 1u].open = false;
        m_handles[file - 1u].offset = 0u;
    }

    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override {
        if (buffer == nullptr || file == 0u || file > kMaxOpenHandles) {
            return 0u;
        }
        OpenHandle& h = m_handles[file - 1u];
        if (!h.open || h.fileIndex >= m_files.Size()) {
            return 0u;
        }
        const String& content = m_files.Data()[h.fileIndex].content;
        if (h.offset >= content.Size()) {
            return 0u;
        }
        const size_t remaining = content.Size() - h.offset;
        const size_t toRead = size < remaining ? size : remaining;
        memcpy(buffer, content.Data() + h.offset, toRead);
        h.offset += toRead;
        return toRead;
    }

    bool Seek(Rml::FileHandle file, long offset, int origin) override {
        if (file == 0u || file > kMaxOpenHandles) {
            return false;
        }
        OpenHandle& h = m_handles[file - 1u];
        if (!h.open || h.fileIndex >= m_files.Size()) {
            return false;
        }
        const size_t len = m_files.Data()[h.fileIndex].content.Size();
        long base = 0;
        if (origin == SEEK_SET) {
            base = 0;
        } else if (origin == SEEK_CUR) {
            base = static_cast<long>(h.offset);
        } else if (origin == SEEK_END) {
            base = static_cast<long>(len);
        } else {
            return false;
        }
        const long next = base + offset;
        if (next < 0 || static_cast<size_t>(next) > len) {
            return false;
        }
        h.offset = static_cast<size_t>(next);
        return true;
    }

    size_t Tell(Rml::FileHandle file) override {
        if (file == 0u || file > kMaxOpenHandles) {
            return 0u;
        }
        return m_handles[file - 1u].offset;
    }

    size_t Length(Rml::FileHandle file) override {
        if (file == 0u || file > kMaxOpenHandles) {
            return 0u;
        }
        const OpenHandle& h = m_handles[file - 1u];
        if (!h.open || h.fileIndex >= m_files.Size()) {
            return 0u;
        }
        return m_files.Data()[h.fileIndex].content.Size();
    }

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

    [[nodiscard]] int32_t FindFileIndex(StringView path) const noexcept {
        // Exact match first.
        for (size_t i = 0; i < m_files.Size(); ++i) {
            if (m_files.Data()[i].path.Equals(path)) {
                return static_cast<int32_t>(i);
            }
        }
        // Suffix match for relative RML link resolution (e.g., "./hud.rcss" -> "hud.rcss").
        for (size_t i = 0; i < m_files.Size(); ++i) {
            const StringView candidate = m_files.Data()[i].path.View();
            if (candidate.Size() > 0u && path.Size() >= candidate.Size()) {
                const size_t diff = path.Size() - candidate.Size();
                if (memcmp(path.Data() + diff, candidate.Data(), candidate.Size()) == 0 &&
                    (diff == 0u || path.Data()[diff - 1u] == '/' || path.Data()[diff - 1u] == '\\')) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    }

    AllocatorContext m_allocator{};
    Array<VirtualFile> m_files;
    FixedArray<OpenHandle, kMaxOpenHandles> m_handles{};
    uint64_t m_loadFailures = 0u;
};

// RenderInterface bridge: compiles RmlUi geometry to RHI buffers (with field-by-field 20B Vertex2D
// conversion & index range check), submits to Graphics2D::DrawMesh, handles replace-semantics scissor,
// transform reset, HiDPI DPR, DeferredDeletionQueue, and device epoch rebuild (GEOM-01..03).
class NovaRmlRenderInterface final : public Rml::RenderInterface {
public:
    NovaRmlRenderInterface() noexcept = default;
    ~NovaRmlRenderInterface() override { Shutdown(); }

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice* device,
                                          render::Graphics2D* graphics2D, uint16_t canvasId, int32_t canvasOrder,
                                          uint16_t viewportId,
                                          UiMeshSubmitMode meshSubmitMode = UiMeshSubmitMode::Auto) noexcept {
        Shutdown();
        m_allocator = allocator;
        m_device = device;
        m_deviceEpoch = device != nullptr ? device->GetEpoch() : 0u;
        m_defaultGraphics2D = graphics2D;
        m_activeGraphics2D = graphics2D;
        m_canvasId = canvasId;
        m_canvasOrder = canvasOrder;
        m_viewportId = viewportId;
        m_meshSubmitMode = meshSubmitMode;

        m_lastFrameDraws = Array<UiDrawRecord>(allocator);
        m_textureAssets = Array<RegisteredTextureAsset>(allocator);
        if (!m_lastFrameDraws.Reserve(kMaxCompiledGeometries) || !m_textureAssets.Reserve(16u)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "render bridge reserve failed", 1));
        }
        const Result<void> defInit = m_deferredQueue.Initialize(allocator, 512u);
        if (defInit.IsErr()) {
            return defInit;
        }

        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            m_geometries[i] = GeometrySlot{};
            m_geometries[i].cpuVertices = Array<render::Vertex2D>(allocator);
            m_geometries[i].cpuIndices = Array<uint32_t>(allocator);
            m_geometries[i].cpuIndices16 = Array<uint16_t>(allocator);
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            m_textures[i] = TextureSlot{};
            m_textures[i].cpuRgba = Array<uint8_t>(allocator);
        }
        m_textureStagingBuffer = rhi::BufferHandle{};
        m_textureStagingCapacity = 0u;
        m_stagingToken = {};
        m_lastSubmittedToken = {};
        m_freeCursor = 0u;
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            m_cacheHeads[i] = kMaxCompiledGeometries;
        }
        m_stats = UiRenderStats{};
        m_initialized = true;
        return Result<void>::Success();
    }

    void Shutdown() noexcept {
        if (!m_initialized) {
            return;
        }
        NotifyFrameSubmitted({}, true);
        if (m_device != nullptr && !m_device->IsLost()) {
            (void)m_device->WaitIdle();
        }
        (void)m_deferredQueue.DestroyAll(&NovaRmlRenderInterface::DeferredDestroyCallback, this);
        if (m_device != nullptr && !m_device->IsLost()) {
            if (m_textureStagingBuffer.IsValid()) {
                (void)m_device->DestroyBuffer(m_textureStagingBuffer);
            }
            for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
                DestroyGeometryGpuBuffersNow(m_geometries[i]);
            }
            for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
                if (m_textures[i].rhiTexture.IsValid()) {
                    (void)m_device->DestroyTexture(m_textures[i].rhiTexture);
                    m_textures[i].rhiTexture = rhi::TextureHandle{};
                }
            }
        }
        m_textureStagingBuffer = rhi::BufferHandle{};
        m_textureStagingCapacity = 0u;
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            m_geometries[i].cpuVertices.Reset();
            m_geometries[i].cpuIndices.Reset();
            m_geometries[i].cpuIndices16.Reset();
            m_geometries[i].alive = false;
            m_geometries[i].vertexBuffer = rhi::BufferHandle{};
            m_geometries[i].indexBuffer = rhi::BufferHandle{};
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            m_textures[i].cpuRgba.Reset();
            m_textures[i].alive = false;
            m_textures[i].rhiTexture = rhi::TextureHandle{};
            m_textures[i].lastUsedToken = rhi::SubmissionToken{};
            m_textures[i].drawnInCurrentFrame = false;
        }
        m_deferredQueue.Reset();
        m_unqueuedResources = 0u;
        m_lastFrameDraws.Reset();
        m_textureAssets.Reset();
        m_glyphSource = {};
        m_device = nullptr;
        m_defaultGraphics2D = nullptr;
        m_activeGraphics2D = nullptr;
        m_initialized = false;
    }

    [[nodiscard]] Result<void> RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                    Span<const uint8_t> rgbaPixels) noexcept {
        if (path.IsEmpty() || width == 0u || height == 0u) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid texture asset", 1));
        }
        if (width > INT32_MAX || height > INT32_MAX || width > SIZE_MAX / 4u / height) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "texture asset size overflow"));
        }
        const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        if (rgbaPixels.Size() < expected) {
            return Result<void>::Failure(MakeUiError(ErrorCode::BufferTooSmall, "texture RGBA bytes too small", 2));
        }
        RegisteredTextureAsset asset;
        asset.path.Assign(path);
        asset.width = width;
        asset.height = height;
        asset.rgba = Array<uint8_t>(m_allocator);
        if (!ResizeBytes(asset.rgba, expected)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset copy OOM", 3));
        }
        memcpy(asset.rgba.Data(), rgbaPixels.Data(), expected);
        if (m_textureAssets.Size() >= m_textureAssets.Capacity()) {
            if (!m_textureAssets.Reserve(m_textureAssets.Capacity() * 2u + 8u)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset table OOM", 4));
            }
        }
        (void)m_textureAssets.TryPushBack(std::move(asset));
        return Result<void>::Success();
    }

    void BeginContextRender(render::Graphics2D* overrideG2D, float /*dpr*/) noexcept {
        m_renderFailed = false;
        m_rendering = true;
        m_activeGraphics2D = overrideG2D != nullptr ? overrideG2D : m_defaultGraphics2D;
        m_scissorEnabled = false;
        m_scissorRect = rhi::Rect2D{};
        m_hasCustomTransform = false;
        m_currentTransform = Mat3::Identity();
        m_lastFrameDraws.Clear();
        m_stats.drawCommandsLastFrame = 0u;
        m_stats.verticesLastFrame = 0u;
        m_stats.indicesLastFrame = 0u;
        // Multiple contexts can contribute to one submission. Only the final batch retires their reads.
        if (m_activeGraphics2D != nullptr && m_activeGraphics2D->IsInitialized()) {
            m_activeGraphics2D->SetActiveCanvas(m_canvasId, m_canvasOrder, 0u, m_viewportId);
        }
    }

    void EndContextRender() noexcept {
        m_rendering = false;
        // Ensure zero scissor or transform state ever leaks into subsequent world Graphics2D draws!
        m_scissorEnabled = false;
        m_hasCustomTransform = false;
        m_currentTransform = Mat3::Identity();
    }

    void SetGlyphSource(DynamicGlyphAtlas* atlas, uint32_t pageIndex, uint32_t pageGeneration) noexcept {
        m_glyphSource = {atlas, pageIndex, pageGeneration};
    }

    [[nodiscard]] bool RenderFailed() const noexcept { return m_renderFailed; }

    void RejectDraw() noexcept {
        m_renderFailed = true;
        ++m_stats.submissionRejections;
    }

    // A chunk can reference a texture whose callback was already released. Keep the slot and the
    // page pin until the final acknowledgement. An empty final token cancels only unsubmitted work.
    void NotifyFrameSubmitted(rhi::SubmissionToken token, bool finalBatch = true,
                              Span<const rhi::TextureHandle> sampledTextures = {}) noexcept {
        if (token.IsValid() && (token.epoch != m_deviceEpoch || token.value < m_lastSubmittedToken.value)) {
            return;
        }
        if (token.IsValid()) {
            m_lastSubmittedToken = token;
        }
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            GeometrySlot& slot = m_geometries[i];
            if (!slot.drawnInCurrentFrame) {
                continue;
            }
            if (token.IsValid() && token.value > slot.lastUsedToken.value) {
                slot.lastUsedToken = token;
            }
            if (finalBatch) {
                slot.drawnInCurrentFrame = false;
                if (!slot.alive) {
                    RetireGeometry(slot);
                }
            }
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            TextureSlot& slot = m_textures[i];
            if (!slot.drawnInCurrentFrame) {
                continue;
            }
            bool sampled = sampledTextures.IsEmpty();
            for (size_t j = 0; !sampled && j < sampledTextures.Size(); ++j) {
                sampled = sampledTextures[j] == slot.rhiTexture;
            }
            const GlyphSource& source = slot.source;
            if (sampled && token.IsValid()) {
                if (token.value > slot.lastUsedToken.value) {
                    slot.lastUsedToken = token;
                }
                if (source.atlas != nullptr &&
                    source.atlas->NotifyPageSubmitted(source.pageIndex, source.pageGeneration, token)) {
                    ++m_stats.pageSamples;
                }
            }
            if (finalBatch) {
                if (source.atlas != nullptr) {
                    source.atlas->UnpinPage(source.pageIndex, source.pageGeneration);
                }
                slot.drawnInCurrentFrame = false;
                if (!slot.alive) {
                    RetireTexture(slot);
                }
            }
        }
    }

    [[nodiscard]] size_t CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept {
        if (m_device == nullptr || completedToken.epoch != m_deviceEpoch || !m_device->IsComplete(completedToken)) {
            return 0u;
        }
        const size_t destroyed =
            m_deferredQueue.CollectCompleted(completedToken, &NovaRmlRenderInterface::DeferredDestroyCallback, this);
        if (m_unqueuedResources != 0u) {
            for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
                GeometrySlot& slot = m_geometries[i];
                if (!slot.alive && !slot.drawnInCurrentFrame) {
                    RetireGeometry(slot);
                }
            }
            for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
                TextureSlot& slot = m_textures[i];
                if (!slot.alive && !slot.drawnInCurrentFrame) {
                    RetireTexture(slot);
                }
            }
        }
        m_stats.deferredPendingGeometries = PendingDeferredCount();
        m_stats.deferredDestroyedGeometries = static_cast<uint32_t>(m_deferredQueue.DestroyedCount());
        return destroyed;
    }

    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice) noexcept {
        // Flush pending deletions on old device if still alive, then detach old epoch resources.
        if (newDevice != nullptr && newDevice->IsLost()) {
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "replacement device lost"));
        }
        NotifyFrameSubmitted({}, true);
        if (m_device != nullptr && m_device->GetEpoch() == m_deviceEpoch) {
            if (!m_device->IsLost()) {
                const Result<void> idle = m_device->WaitIdle();
                if (idle.IsErr()) {
                    return idle;
                }
                (void)m_deferredQueue.DestroyAll(&NovaRmlRenderInterface::DeferredDestroyCallback, this);

                if (m_textureStagingBuffer.IsValid()) {
                    (void)m_device->DestroyBuffer(m_textureStagingBuffer);
                }
                for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
                    DestroyGeometryGpuBuffersNow(m_geometries[i]);
                }
                for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
                    if (m_textures[i].rhiTexture.IsValid()) {
                        (void)m_device->DestroyTexture(m_textures[i].rhiTexture);
                        m_textures[i].rhiTexture = rhi::TextureHandle{};
                    }
                }
            }
        }
        m_textureStagingBuffer = rhi::BufferHandle{};
        m_textureStagingCapacity = 0u;
        m_unqueuedResources = 0u;
        m_deferredQueue.Reset();
        const Result<void> defInit = m_deferredQueue.Initialize(m_allocator, 512u);
        if (defInit.IsErr()) {
            return defInit;
        }

        m_device = newDevice;
        m_deviceEpoch = newDevice != nullptr ? newDevice->GetEpoch() : 0u;
        m_stagingToken = {};
        m_lastSubmittedToken = {};

        // Invalidate old-epoch GPU handles so cached geometries regenerate cleanly on next render!
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            GeometrySlot& slot = m_geometries[i];
            slot.vertexBuffer = rhi::BufferHandle{};
            slot.indexBuffer = rhi::BufferHandle{};
            slot.deviceEpoch = 0u;
            slot.lastUsedToken = rhi::SubmissionToken{};
            if (slot.alive) {
                slot.needsGpuRebuild = true;
            }
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            TextureSlot& tslot = m_textures[i];
            tslot.rhiTexture = rhi::TextureHandle{};
            tslot.deviceEpoch = 0u;
            tslot.lastUsedToken = rhi::SubmissionToken{};
            tslot.drawnInCurrentFrame = false;
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            TextureSlot& tslot = m_textures[i];
            if (tslot.alive && m_device != nullptr && !m_device->IsLost() && tslot.width > 0 && tslot.height > 0) {
                rhi::TextureDesc td;
                td.label = StringView("UI.RebuiltTexture");
                td.dimension = rhi::TextureDimension::Dim2D;
                td.format = rhi::Format::RGBA8Unorm;
                td.extent = rhi::Extent3D{static_cast<uint32_t>(tslot.width), static_cast<uint32_t>(tslot.height), 1u};
                td.mipLevels = 1u;
                td.arrayLayers = 1u;
                td.sampleCount = 1u;
                td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
                const Result<rhi::TextureHandle> created = m_device->CreateTexture(td);
                if (created.IsOk()) {
                    const size_t expectedBytes =
                        static_cast<size_t>(tslot.width) * static_cast<size_t>(tslot.height) * 4u;
                    bool uploadOk = false;
                    rhi::SubmissionToken uploadToken{};
                    if (tslot.cpuRgba.Size() >= expectedBytes) {
                        uploadOk = UploadTexturePixels(created.Value(), static_cast<uint32_t>(tslot.width),
                                                       static_cast<uint32_t>(tslot.height),
                                                       Span<const uint8_t>(tslot.cpuRgba.Data(), expectedBytes),
                                                       &uploadToken);
                    }
                    if (uploadOk) {
                        tslot.rhiTexture = created.Value();
                        tslot.deviceEpoch = m_deviceEpoch;
                        tslot.lastUsedToken = uploadToken;
                    } else {
                        // Partial chunk uploads may still be using the texture.
                        if (!uploadToken.IsValid() || m_device->IsComplete(uploadToken) || m_device->WaitIdle().IsOk()) {
                            (void)m_device->DestroyTexture(created.Value());
                        }
                    }
                }
                if (!tslot.rhiTexture.IsValid()) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UI texture rebuild failed", i));
                }
            }
        }
        m_stats.deferredPendingGeometries = 0u;
        return Result<void>::Success();
    }

    // ---- Rml::RenderInterface overrides ----
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override {
        ++m_stats.geometryRequests;
        const size_t vCount = vertices.size();
        const size_t iCount = indices.size();
        if (vCount == 0u || iCount == 0u || iCount % 3u != 0u || vCount > UINT32_MAX || iCount > UINT32_MAX) {
            RejectDraw();
            return 0;
        }
        // Explicit index range validation (docs/ui.md §2.1, GEOM-01).
        for (size_t i = 0; i < iCount; ++i) {
            const int idx = indices[i];
            if (idx < 0 || static_cast<size_t>(idx) >= vCount) {
                ++m_stats.invalidIndexRejections;
                RejectDraw();
                return 0;
            }
        }

        // RmlUi can release and request all text meshes during a single document layout.
        // Hash only for lookup. Validate every field and index before reusing the converted payload.
        const bool cpu = ShouldSubmitCpuMesh();
        const uint64_t key = cpu ? Hash64(vertices.data(), vCount * sizeof(Rml::Vertex),
                                          Hash64(indices.data(), iCount * sizeof(int), 0x433135u)) : 0u;
        if (cpu) {
            uint32_t index = m_cacheHeads[key % kMaxCompiledGeometries];
            for (uint32_t probe = 0; index < kMaxCompiledGeometries && probe < 16u; ++probe) {
                GeometrySlot& cached = m_geometries[index];
                if (cached.key == key && Matches(cached, vertices, indices)) {
                    RemoveCached(cached);
                    cached.alive = true;
                    cached.glyphUvs = {};
                    cached.needsGpuRebuild = false;
                    ++m_stats.geometryCacheHits;
                    ++m_stats.activeGeometries;
                    return static_cast<Rml::CompiledGeometryHandle>(EncodeBridgeHandle(index, cached.generation));
                }
                index = cached.next;
            }
        }

        uint32_t freeSlot = kMaxCompiledGeometries;
        for (uint32_t count = 0; count < kMaxCompiledGeometries; ++count) {
            const uint32_t i = m_freeCursor;
            m_freeCursor = (m_freeCursor + 1u) % kMaxCompiledGeometries;
            if (!m_geometries[i].alive && !m_geometries[i].drawnInCurrentFrame &&
                !m_geometries[i].vertexBuffer.IsValid() && !m_geometries[i].indexBuffer.IsValid()) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= kMaxCompiledGeometries) {
            RejectDraw();
            return 0;
        }

        GeometrySlot& slot = m_geometries[freeSlot];
        RemoveCached(slot);
        slot.key = key;
        slot.cpuVertices.Clear();
        slot.cpuIndices.Clear();
        slot.cpuIndices16.Clear();
        if (!slot.cpuVertices.Reserve(vCount) || !slot.cpuIndices.Reserve(iCount) ||
            (vCount <= UINT16_MAX && !slot.cpuIndices16.Reserve(iCount))) {
            RejectDraw();
            return 0;
        }

        // Strict field-by-field conversion to 20B nova::render::Vertex2D (NEVER binary cast!).
        for (size_t i = 0; i < vCount; ++i) {
            const Rml::Vertex& src = vertices[i];
            render::Vertex2D dst;
            dst.x = src.position.x;
            dst.y = src.position.y;
            dst.colorRGBA = render::PackRGBA8(src.colour.red, src.colour.green, src.colour.blue, src.colour.alpha);
            dst.u = src.tex_coord.x;
            dst.v = src.tex_coord.y;
            (void)slot.cpuVertices.TryPushBack(dst);
        }
        for (size_t i = 0; i < iCount; ++i) {
            (void)slot.cpuIndices.TryPushBack(static_cast<uint32_t>(indices[i]));
            if (vCount <= UINT16_MAX) {
                (void)slot.cpuIndices16.TryPushBack(static_cast<uint16_t>(indices[i]));
            }
        }

        slot.alive = true;
        slot.glyphUvs = {};
        slot.vertexCount = static_cast<uint32_t>(vCount);
        slot.indexCount = static_cast<uint32_t>(iCount);
        slot.vertexBuffer = rhi::BufferHandle{};
        slot.indexBuffer = rhi::BufferHandle{};
        slot.deviceEpoch = 0u;
        slot.lastUsedToken = rhi::SubmissionToken{};
        slot.drawnInCurrentFrame = false;
        slot.needsGpuRebuild = false;

        if (!ShouldSubmitCpuMesh() && !UploadGeometryGpuBuffers(slot)) {
            RejectDraw();
            slot.alive = false;
            return 0;
        }

        ++m_stats.compiledGeometries;
        ++m_stats.activeGeometries;
        return static_cast<Rml::CompiledGeometryHandle>(EncodeBridgeHandle(freeSlot, slot.generation));
    }

    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                        Rml::TextureHandle texture) override {
        // RmlUi can return a null handle after a failed callback texture. Never draw such meshes as solids.
        if (m_rendering && m_renderFailed) {
            return;
        }
        uint32_t geoSlotIdx = 0u;
        uint32_t geoGen = 0u;
        if (!DecodeBridgeHandle(geometry, kMaxCompiledGeometries, geoSlotIdx, geoGen) ||
            !m_geometries[geoSlotIdx].alive || m_geometries[geoSlotIdx].generation != geoGen ||
            (m_device != nullptr && (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch))) {
            ++m_stats.staleGeometryRejections;
            RejectDraw();
            return;
        }
        GeometrySlot& geoSlot = m_geometries[geoSlotIdx];
        TextureSlot* texSlot = nullptr;
        rhi::TextureHandle resolvedRhiTex{};
        if (texture != 0) {
            uint32_t texSlotIdx = 0u;
            uint32_t texGen = 0u;
            if (!DecodeBridgeHandle(texture, kMaxBridgeTextures, texSlotIdx, texGen)) {
                ++m_stats.staleTextureRejections;
                RejectDraw();
                return;
            }
            texSlot = &m_textures[texSlotIdx];
            resolvedRhiTex = texSlot->rhiTexture;
            const GlyphSource& source = texSlot->source;
            if (!texSlot->alive || texSlot->generation != texGen ||
                (m_device != nullptr && (texSlot->deviceEpoch != m_deviceEpoch ||
                 resolvedRhiTex.DeviceEpoch() != m_deviceEpoch || m_device->GetTextureDesc(resolvedRhiTex).IsErr())) ||
                (source.atlas != nullptr && source.atlas->PageGeneration(source.pageIndex) != source.pageGeneration)) {
                ++m_stats.staleTextureRejections;
                RejectDraw();
                return;
            }
        }

        // RmlUi stores a reusable callback index. Keep UV provenance, never the draw's texture handle.
        const GlyphSource source = texSlot != nullptr ? texSlot->source : GlyphSource{};
        const GlyphSource& uvs = geoSlot.glyphUvs;
        if (uvs.atlas != nullptr && (uvs.atlas != source.atlas || uvs.pageIndex != source.pageIndex ||
                                     uvs.pageGeneration != source.pageGeneration)) {
            ++m_stats.staleGeometryRejections;
            RejectDraw();
            return;
        }
        geoSlot.glyphUvs = source;

        // Graphics2D owns transformed vertices on real devices. External buffers carry no per-draw
        // matrix, so preserve translation and opacity through the CPU path when needed.
        const bool submitCpu = ShouldSubmitCpuMesh() ||
            (m_device->GetBackendType() != rhi::BackendType::Null &&
             (m_hasCustomTransform || translation.x != 0.0f || translation.y != 0.0f ||
              (m_activeGraphics2D != nullptr && m_activeGraphics2D->IsInitialized() &&
               m_activeGraphics2D->CurrentOpacity() != 1.0f)));
        if (!submitCpu && geoSlot.needsGpuRebuild) {
            if (!UploadGeometryGpuBuffers(geoSlot)) {
                RejectDraw();
                return;
            }
            geoSlot.needsGpuRebuild = false;
            ++m_stats.epochRebuiltGeometries;
        }
        if (!submitCpu && (geoSlot.deviceEpoch != m_deviceEpoch || geoSlot.vertexBuffer.DeviceEpoch() != m_deviceEpoch ||
            geoSlot.indexBuffer.DeviceEpoch() != m_deviceEpoch || m_device->GetBufferDesc(geoSlot.vertexBuffer).IsErr() ||
            m_device->GetBufferDesc(geoSlot.indexBuffer).IsErr())) {
            ++m_stats.staleGeometryRejections;
            RejectDraw();
            return;
        }

        Mat3 transMat = Mat3::Identity();
        transMat.m[0][2] = translation.x;
        transMat.m[1][2] = translation.y;
        const Mat3 finalTransform = m_hasCustomTransform ? m_currentTransform.Multiply(transMat) : transMat;
        const rhi::Rect2D scissorToSubmit = m_scissorRect;
        if (m_lastFrameDraws.Size() == m_lastFrameDraws.Capacity()) {
            RejectDraw();
            return;
        }
        if (m_activeGraphics2D != nullptr) {
            if (!m_activeGraphics2D->IsInitialized()) {
                RejectDraw();
                return;
            }
            if (m_scissorEnabled && m_activeGraphics2D->PushClipRect(scissorToSubmit).IsErr()) {
                ++m_stats.clipRejections;
                RejectDraw();
                return;
            }
            render::Mesh2DData mesh;
            mesh.vertexCount = geoSlot.vertexCount;
            mesh.indexCount = geoSlot.indexCount;
            if (!submitCpu) {
                mesh.indexFormat = rhi::IndexFormat::Uint32;
                mesh.vertexBuffer = geoSlot.vertexBuffer;
                mesh.indexBuffer = geoSlot.indexBuffer;
            } else {
                mesh.vertices = geoSlot.cpuVertices.AsSpan();
                if (!geoSlot.cpuIndices16.IsEmpty()) {
                    mesh.indexFormat = rhi::IndexFormat::Uint16;
                    mesh.indices16 = geoSlot.cpuIndices16.AsSpan();
                } else {
                    mesh.indexFormat = rhi::IndexFormat::Uint32;
                    mesh.indices32 = geoSlot.cpuIndices.AsSpan();
                }
            }
            mesh.texture = resolvedRhiTex;
            mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
            mesh.transform = finalTransform;

            // DrawMesh copies CPU payloads into Graphics2D's frame storage. Only a recorded
            // item can read a texture. Empty intersections return success without an item.
            const bool needPin = source.atlas != nullptr && m_device != nullptr && !texSlot->drawnInCurrentFrame;
            const size_t itemsBefore = m_activeGraphics2D->Items().Size();
            const bool pinned = !needPin || source.atlas->PinPage(source.pageIndex, source.pageGeneration);
            const bool ok = pinned && m_activeGraphics2D->DrawMesh(mesh).IsOk();
            if (m_scissorEnabled && m_activeGraphics2D->PopClipRect().IsErr()) {
                RejectDraw();
            }
            if (!ok || itemsBefore == m_activeGraphics2D->Items().Size()) {
                if (needPin && pinned) {
                    source.atlas->UnpinPage(source.pageIndex, source.pageGeneration);
                }
                if (!ok) {
                    RejectDraw();
                }
                return;
            }
            if (!submitCpu) {
                geoSlot.drawnInCurrentFrame = true;
            }
            if (texSlot != nullptr && m_device != nullptr) {
                texSlot->drawnInCurrentFrame = true;
            }
            if (submitCpu) {
                m_stats.cpuTransformBytes += static_cast<uint64_t>(mesh.vertexCount) * sizeof(render::Vertex2D);
            }
            ++m_stats.graphics2DSubmissions;
        }
        if (texSlot != nullptr) {
            ++texSlot->drawHits;
        }

        UiDrawRecord rec;
        rec.geometryHandle = static_cast<uint64_t>(geometry);
        rec.textureHandle = static_cast<uint64_t>(texture);
        rec.vertexBuffer = geoSlot.vertexBuffer;
        rec.indexBuffer = geoSlot.indexBuffer;
        rec.rhiTexture = resolvedRhiTex;
        rec.vertexCount = geoSlot.vertexCount;
        rec.indexCount = geoSlot.indexCount;
        rec.translationX = translation.x;
        rec.translationY = translation.y;
        rec.scissorEnabled = m_scissorEnabled;
        rec.scissorRect = scissorToSubmit;
        rec.hasCustomTransform = m_hasCustomTransform;
        rec.transform = finalTransform;

        (void)m_lastFrameDraws.TryPushBack(rec);
        ++m_stats.drawCommandsLastFrame;
        m_stats.verticesLastFrame += geoSlot.vertexCount;
        m_stats.indicesLastFrame += geoSlot.indexCount;
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override {
        uint32_t geoSlotIdx = 0u;
        uint32_t geoGen = 0u;
        if (!DecodeBridgeHandle(geometry, kMaxCompiledGeometries, geoSlotIdx, geoGen)) {
            return;
        }
        GeometrySlot& slot = m_geometries[geoSlotIdx];
        if (!slot.alive || slot.generation != geoGen) {
            return;
        }

        slot.alive = false;
        slot.generation = BumpGen20(slot.generation);
        if (ShouldSubmitCpuMesh() && !slot.drawnInCurrentFrame && !slot.vertexBuffer.IsValid()) {
            uint32_t& head = m_cacheHeads[slot.key % kMaxCompiledGeometries];
            if (head < kMaxCompiledGeometries) {
                m_geometries[head].prev = geoSlotIdx;
            }
            slot.next = head;
            slot.cached = true;
            head = geoSlotIdx;
        }
        m_unqueuedResources += static_cast<uint32_t>(slot.vertexBuffer.IsValid()) +
                               static_cast<uint32_t>(slot.indexBuffer.IsValid());
        if (!slot.drawnInCurrentFrame) {
            RetireGeometry(slot);
        }
        slot.needsGpuRebuild = false;
        if (m_stats.activeGeometries > 0u) {
            --m_stats.activeGeometries;
        }
        ++m_stats.releasedGeometries;
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override {
        const StringView path(source.c_str(), source.size());
        for (size_t i = 0; i < m_textureAssets.Size(); ++i) {
            const RegisteredTextureAsset& asset = m_textureAssets.Data()[i];
            const StringView assetPath = asset.path.View();
            bool match = asset.path.Equals(path);
            if (!match && assetPath.Size() > 0u && path.Size() >= assetPath.Size()) {
                const size_t diff = path.Size() - assetPath.Size();
                if (memcmp(path.Data() + diff, assetPath.Data(), assetPath.Size()) == 0 &&
                    (diff == 0u || path.Data()[diff - 1u] == '/' || path.Data()[diff - 1u] == '\\')) {
                    match = true;
                }
            }
            if (match) {
                textureDimensions =
                    Rml::Vector2i(static_cast<int>(asset.width), static_cast<int>(asset.height));
                return GenerateTexture(Rml::Span<const Rml::byte>(asset.rgba.Data(), asset.rgba.Size()),
                                       textureDimensions);
            }
        }
        textureDimensions = Rml::Vector2i(0, 0);
        return 0;
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i sourceDimensions) override {
        if (sourceDimensions.x <= 0 || sourceDimensions.y <= 0 ||
            static_cast<size_t>(sourceDimensions.x) > SIZE_MAX / 4u / static_cast<size_t>(sourceDimensions.y) ||
            (m_device != nullptr && (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch))) {
            RejectDraw();
            return 0;
        }
        const size_t expectedBytes =
            static_cast<size_t>(sourceDimensions.x) * static_cast<size_t>(sourceDimensions.y) * 4u;
        if (source.size() < expectedBytes) {
            RejectDraw();
            return 0;
        }
        uint32_t freeSlot = kMaxBridgeTextures;
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            if (!m_textures[i].alive && !m_textures[i].drawnInCurrentFrame && !m_textures[i].rhiTexture.IsValid()) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= kMaxBridgeTextures) {
            RejectDraw();
            return 0;
        }
        TextureSlot& slot = m_textures[freeSlot];
        if (!ResizeBytes(slot.cpuRgba, expectedBytes)) {
            RejectDraw();
            return 0;
        }
        memcpy(slot.cpuRgba.Data(), source.data(), expectedBytes);

        rhi::TextureHandle rhiTex{};
        rhi::SubmissionToken uploadToken{};
        uint32_t texEpoch = 0u;

        if (m_device != nullptr && !m_device->IsLost()) {
            rhi::TextureDesc desc;
            desc.label = StringView("UI.GeneratedTexture");
            desc.dimension = rhi::TextureDimension::Dim2D;
            desc.format = rhi::Format::RGBA8Unorm;
            desc.extent =
                rhi::Extent3D{static_cast<uint32_t>(sourceDimensions.x), static_cast<uint32_t>(sourceDimensions.y), 1u};
            desc.mipLevels = 1u;
            desc.arrayLayers = 1u;
            desc.sampleCount = 1u;
            desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            const Result<rhi::TextureHandle> created = m_device->CreateTexture(desc);
            if (created.IsErr()) {
                slot.cpuRgba.Reset();
                RejectDraw();
                return 0;
            }
            if (!UploadTexturePixels(created.Value(), static_cast<uint32_t>(sourceDimensions.x),
                                     static_cast<uint32_t>(sourceDimensions.y),
                                     Span<const uint8_t>(slot.cpuRgba.Data(), expectedBytes), &uploadToken)) {
                slot.rhiTexture = created.Value();
                slot.lastUsedToken = uploadToken;
                ++m_unqueuedResources;
                RetireTexture(slot);
                slot.cpuRgba.Reset();
                RejectDraw();
                return 0;
            }
            rhiTex = created.Value();
            texEpoch = m_deviceEpoch;
        }

        slot.alive = true;
        slot.source = m_glyphSource;
        slot.width = sourceDimensions.x;
        slot.height = sourceDimensions.y;
        slot.drawHits = 0u;
        slot.rhiTexture = rhiTex;
        slot.deviceEpoch = texEpoch;
        slot.lastUsedToken = uploadToken;
        slot.drawnInCurrentFrame = false;

        ++m_stats.texturesGenerated;
        ++m_stats.activeTextures;
        return static_cast<Rml::TextureHandle>(EncodeBridgeHandle(freeSlot, slot.generation));
    }

    void ReleaseTexture(Rml::TextureHandle texture) override {
        uint32_t texSlotIdx = 0u;
        uint32_t texGen = 0u;
        if (!DecodeBridgeHandle(texture, kMaxBridgeTextures, texSlotIdx, texGen)) {
            return;
        }
        TextureSlot& slot = m_textures[texSlotIdx];
        if (!slot.alive || slot.generation != texGen) {
            return;
        }
        m_unqueuedResources += static_cast<uint32_t>(slot.rhiTexture.IsValid());
        if (!slot.drawnInCurrentFrame) {
            RetireTexture(slot);
        }
        slot.cpuRgba.Reset();
        slot.alive = false;
        slot.generation = BumpGen20(slot.generation);
        if (m_stats.activeTextures > 0u) {
            --m_stats.activeTextures;
        }
        ++m_stats.texturesReleased;
    }

    void EnableScissorRegion(bool enable) override {
        m_scissorEnabled = enable;
        if (enable) {
            ++m_stats.scissorEnableCalls;
        } else {
            ++m_stats.scissorDisableCalls;
        }
    }

    void SetScissorRegion(Rml::Rectanglei region) override {
        // Replace semantics (NEVER stack push!).
        m_scissorRect.x = region.Left();
        m_scissorRect.y = region.Top();
        m_scissorRect.width = region.Width() > 0 ? static_cast<uint32_t>(region.Width()) : 0u;
        m_scissorRect.height = region.Height() > 0 ? static_cast<uint32_t>(region.Height()) : 0u;
        m_stats.lastScissorRect = m_scissorRect;
        ++m_stats.scissorSetCalls;
    }

    void SetTransform(const Rml::Matrix4f* transform) override {
        if (transform == nullptr) {
            m_hasCustomTransform = false;
            m_currentTransform = Mat3::Identity();
            ++m_stats.transformResetCalls;
            return;
        }
        m_hasCustomTransform = true;
        Mat3 m = Mat3::Identity();
        m.m[0][0] = (*transform)[0][0];
        m.m[0][1] = (*transform)[1][0];
        m.m[0][2] = (*transform)[3][0];
        m.m[1][0] = (*transform)[0][1];
        m.m[1][1] = (*transform)[1][1];
        m.m[1][2] = (*transform)[3][1];
        m_currentTransform = m;
        ++m_stats.transformSetCalls;
    }

    [[nodiscard]] UiRenderStats GetStats() const noexcept {
        UiRenderStats out = m_stats;
        out.deferredPendingGeometries = PendingDeferredCount();
        out.deferredDestroyedGeometries = static_cast<uint32_t>(m_deferredQueue.DestroyedCount());
        return out;
    }

    [[nodiscard]] Span<const UiDrawRecord> LastFrameDraws() const noexcept { return m_lastFrameDraws.AsSpan(); }

    [[nodiscard]] bool RunInvalidIndexSelfTest() noexcept {
        const Rml::Vertex quad[3] = {
            {Rml::Vector2f(0.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 0.0f)},
            {Rml::Vector2f(10.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 0.0f)},
            {Rml::Vector2f(10.0f, 10.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 1.0f)},
        };
        const int badIndicesOob[3] = {0, 1, 5};
        const int badIndicesNeg[3] = {0, -1, 2};
        const uint32_t before = m_stats.invalidIndexRejections;
        const Rml::CompiledGeometryHandle g1 =
            CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 3), Rml::Span<const int>(badIndicesOob, 3));
        const Rml::CompiledGeometryHandle g2 =
            CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 3), Rml::Span<const int>(badIndicesNeg, 3));
        return g1 == 0 && g2 == 0 && m_stats.invalidIndexRejections == before + 2u;
    }

    [[nodiscard]] UiStaleTextureTestResult RunStaleTextureSelfTest() noexcept {
        UiStaleTextureTestResult out{};
        const Rml::byte pixelA[4] = {255u, 0u, 0u, 255u};
        const Rml::byte pixelB[4] = {0u, 255u, 0u, 255u};
        const Rml::Vertex quad[4] = {
            {Rml::Vector2f(0.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 0.0f)},
            {Rml::Vector2f(16.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 0.0f)},
            {Rml::Vector2f(16.0f, 16.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 1.0f)},
            {Rml::Vector2f(0.0f, 16.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 1.0f)},
        };
        const int indices[6] = {0, 1, 2, 0, 2, 3};

        const Rml::CompiledGeometryHandle geo =
            CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 4), Rml::Span<const int>(indices, 6));
        if (geo == 0) {
            return out;
        }

        const Rml::TextureHandle texA = GenerateTexture(Rml::Span<const Rml::byte>(pixelA, 4), Rml::Vector2i(1, 1));
        ReleaseTexture(texA);
        const Rml::TextureHandle texB = GenerateTexture(Rml::Span<const Rml::byte>(pixelB, 4), Rml::Vector2i(1, 1));

        uint32_t slotA = 0u, genA = 0u, slotB = 0u, genB = 0u;
        const bool decA = DecodeBridgeHandle(texA, kMaxBridgeTextures, slotA, genA);
        const bool decB = DecodeBridgeHandle(texB, kMaxBridgeTextures, slotB, genB);

        const uint32_t rejBefore = m_stats.staleTextureRejections;
        const uint32_t drawsBefore = m_stats.drawCommandsLastFrame;

        RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texA);
        const bool staleRejected = (m_stats.staleTextureRejections == rejBefore + 1u) &&
                                   (m_stats.drawCommandsLastFrame == drawsBefore) && decB &&
                                   (m_textures[slotB].drawHits == 0u);

        const uint32_t drawsBeforeB = m_stats.drawCommandsLastFrame;
        RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texB);
        const bool newAccepted =
            (m_stats.drawCommandsLastFrame == drawsBeforeB + 1u) && decB && (m_textures[slotB].drawHits == 1u);

        out.oldHandle = static_cast<uint64_t>(texA);
        out.newHandle = static_cast<uint64_t>(texB);
        out.reusedSameSlot = decA && decB && slotA == slotB && genB == BumpGen20(genA);
        out.staleRejected = staleRejected;
        out.newAccepted = newAccepted;
        out.newTextureDrawHits = decB ? m_textures[slotB].drawHits : 0u;
        out.staleRejectionCountAfter = m_stats.staleTextureRejections;

        ReleaseTexture(texB);
        ReleaseGeometry(geo);
        return out;
    }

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

    void RemoveCached(GeometrySlot& slot) noexcept {
        if (!slot.cached) {
            return;
        }
        if (slot.prev < kMaxCompiledGeometries) {
            m_geometries[slot.prev].next = slot.next;
        } else {
            m_cacheHeads[slot.key % kMaxCompiledGeometries] = slot.next;
        }
        if (slot.next < kMaxCompiledGeometries) {
            m_geometries[slot.next].prev = slot.prev;
        }
        slot.prev = slot.next = kMaxCompiledGeometries;
        slot.cached = false;
    }

    [[nodiscard]] static bool Matches(const GeometrySlot& slot, Rml::Span<const Rml::Vertex> vertices,
                                      Rml::Span<const int> indices) noexcept {
        const GlyphSource& uvs = slot.glyphUvs;
        if (slot.cpuVertices.Size() != vertices.size() || slot.cpuIndices.Size() != indices.size() ||
            (uvs.atlas != nullptr && uvs.atlas->PageGeneration(uvs.pageIndex) != uvs.pageGeneration)) {
            return false;
        }
        for (size_t i = 0; i < vertices.size(); ++i) {
            const Rml::Vertex& src = vertices[i];
            const render::Vertex2D& dst = slot.cpuVertices.Data()[i];
            if (dst.x != src.position.x || dst.y != src.position.y || dst.u != src.tex_coord.x ||
                dst.v != src.tex_coord.y ||
                dst.colorRGBA != render::PackRGBA8(src.colour.red, src.colour.green, src.colour.blue, src.colour.alpha)) {
                return false;
            }
        }
        for (size_t i = 0; i < indices.size(); ++i) {
            if (slot.cpuIndices.Data()[i] != static_cast<uint32_t>(indices[i])) {
                return false;
            }
        }
        return true;
    }

    struct TextureSlot {
        bool alive = false;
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
        Array<uint8_t> rgba;
    };

    [[nodiscard]] uint32_t PendingDeferredCount() const noexcept {
        return static_cast<uint32_t>(m_deferredQueue.PendingCount()) + m_unqueuedResources;
    }

    // When the queue is full the invalidated slot remains unavailable until collection can retry.
    // This avoids allocations, early destruction, and lost handles under release pressure.
    void Retire(rhi::ResourceKind kind, uint64_t& raw, rhi::SubmissionToken lastUse) noexcept {
        if (raw == 0u) {
            return;
        }
        if (m_device != nullptr && !m_device->IsLost() && m_device->GetEpoch() == m_deviceEpoch) {
            if (!lastUse.IsValid() || m_device->IsComplete(lastUse)) {
                (void)m_device->DestroyResource(kind, raw);
            } else if (m_deferredQueue.Enqueue(++m_nextDeferredId, kind, raw, raw, lastUse).IsErr()) {
                return;
            }
        }
        raw = 0u;
        --m_unqueuedResources;
    }

    void RetireGeometry(GeometrySlot& slot) noexcept {
        Retire(rhi::ResourceKind::Buffer, slot.vertexBuffer.value, slot.lastUsedToken);
        Retire(rhi::ResourceKind::Buffer, slot.indexBuffer.value, slot.lastUsedToken);
    }

    void RetireTexture(TextureSlot& slot) noexcept {
        Retire(rhi::ResourceKind::Texture, slot.rhiTexture.value, slot.lastUsedToken);
    }

    [[nodiscard]] bool ShouldSubmitCpuMesh() const noexcept {
        return m_device == nullptr || m_meshSubmitMode == UiMeshSubmitMode::CpuTransformed ||
               (m_meshSubmitMode == UiMeshSubmitMode::Auto && m_device->GetBackendType() != rhi::BackendType::Null);
    }

    static void DeferredDestroyCallback(void* ctx, const rhi::DeletionRecord& record) noexcept {
        auto* self = static_cast<NovaRmlRenderInterface*>(ctx);
        if (self == nullptr || self->m_device == nullptr || self->m_device->IsLost()) {
            return;
        }
        if (record.kind == rhi::ResourceKind::Buffer) {
            (void)self->m_device->DestroyBuffer(rhi::BufferHandle(record.handleRaw));
        } else if (record.kind == rhi::ResourceKind::Texture) {
            (void)self->m_device->DestroyTexture(rhi::TextureHandle(record.handleRaw));
        }
    }

    [[nodiscard]] bool UploadGeometryGpuBuffers(GeometrySlot& slot) noexcept {
        if (m_device == nullptr || m_device->IsLost()) {
            return false;
        }
        const uint64_t vbBytes = static_cast<uint64_t>(slot.cpuVertices.Size()) * sizeof(render::Vertex2D);
        const uint64_t ibBytes = static_cast<uint64_t>(slot.cpuIndices.Size()) * sizeof(uint32_t);

        rhi::BufferDesc vbDesc;
        vbDesc.label = StringView("UI.CompiledVB");
        vbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        vbDesc.memory = rhi::MemoryType::CPUToGPU;
        vbDesc.size = AlignUpU64(vbBytes, 4u);

        const Result<rhi::BufferHandle> vbRes = m_device->CreateBuffer(vbDesc);
        if (vbRes.IsErr()) {
            return false;
        }
        Result<void> vbWrite = m_device->WriteBuffer(
            vbRes.Value(), 0u,
            Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuVertices.Data()), static_cast<size_t>(vbBytes)));
        if (vbWrite.IsErr() && vbWrite.Code() == ErrorCode::OutOfCapacity) {
            m_device->Poll();
            vbWrite = m_device->WriteBuffer(
                vbRes.Value(), 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuVertices.Data()),
                                    static_cast<size_t>(vbBytes)));
            if (vbWrite.IsErr() && vbWrite.Code() == ErrorCode::OutOfCapacity && m_device->WaitIdle().IsOk()) {
                vbWrite = m_device->WriteBuffer(
                    vbRes.Value(), 0u,
                    Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuVertices.Data()),
                                        static_cast<size_t>(vbBytes)));
            }
        }
        if (vbWrite.IsErr()) {
            (void)m_device->DestroyBuffer(vbRes.Value());
            return false;
        }

        m_stats.geometryUploadBytes += vbBytes;
        rhi::BufferDesc ibDesc;
        ibDesc.label = StringView("UI.CompiledIB");
        ibDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        ibDesc.memory = rhi::MemoryType::CPUToGPU;
        ibDesc.size = AlignUpU64(ibBytes, 4u);

        const Result<rhi::BufferHandle> ibRes = m_device->CreateBuffer(ibDesc);
        if (ibRes.IsErr()) {
            (void)m_device->DestroyBuffer(vbRes.Value());
            return false;
        }
        Result<void> ibWrite = m_device->WriteBuffer(
            ibRes.Value(), 0u,
            Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuIndices.Data()), static_cast<size_t>(ibBytes)));
        if (ibWrite.IsErr() && ibWrite.Code() == ErrorCode::OutOfCapacity) {
            m_device->Poll();
            ibWrite = m_device->WriteBuffer(
                ibRes.Value(), 0u,
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuIndices.Data()),
                                    static_cast<size_t>(ibBytes)));
            if (ibWrite.IsErr() && ibWrite.Code() == ErrorCode::OutOfCapacity && m_device->WaitIdle().IsOk()) {
                ibWrite = m_device->WriteBuffer(
                    ibRes.Value(), 0u,
                    Span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot.cpuIndices.Data()),
                                        static_cast<size_t>(ibBytes)));
            }
        }
        if (ibWrite.IsErr()) {
            (void)m_device->DestroyBuffer(vbRes.Value());
            (void)m_device->DestroyBuffer(ibRes.Value());
            return false;
        }

        m_stats.geometryUploadBytes += ibBytes;
        slot.vertexBuffer = vbRes.Value();
        slot.indexBuffer = ibRes.Value();
        slot.deviceEpoch = m_deviceEpoch;
        return true;
    }

    [[nodiscard]] bool UploadTexturePixels(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                           Span<const uint8_t> rgbaPixels,
                                           rhi::SubmissionToken* outToken) noexcept {
        if (m_device == nullptr || m_device->IsLost() || !texture.IsValid() || width == 0u || height == 0u) {
            return false;
        }
        const uint64_t bytesPerRow64 = static_cast<uint64_t>(width) * 4u;
        if (bytesPerRow64 == 0u || bytesPerRow64 > UINT32_MAX) {
            return false;
        }
        const uint32_t bytesPerRow = static_cast<uint32_t>(bytesPerRow64);
        const uint64_t totalBytes = bytesPerRow64 * static_cast<uint64_t>(height);
        if (rgbaPixels.Size() < totalBytes) {
            return false;
        }

        const size_t ringCapacity = m_device->GetUploadRing().CapacityBytes();
        const size_t ringFree = m_device->GetUploadRing().FreeBytes();
        uint32_t maxRowsPerChunk = height;
        if (ringCapacity > 0u) {
            const uint64_t halfRing = static_cast<uint64_t>(ringCapacity / 2u);
            if (totalBytes > ringFree || (halfRing >= bytesPerRow64 && totalBytes > halfRing)) {
                const uint64_t chunkBudget = halfRing >= bytesPerRow64 ? halfRing : static_cast<uint64_t>(ringCapacity);
                const uint64_t rows = chunkBudget / bytesPerRow64;
                maxRowsPerChunk = rows > 0u ? static_cast<uint32_t>(rows < height ? rows : height) : 1u;
            }
        }

        if (m_stagingToken.epoch == m_deviceEpoch && !m_device->IsComplete(m_stagingToken) &&
            m_device->WaitIdle().IsErr()) {
            return false;
        }
        const uint64_t neededStaging = AlignUpU64(static_cast<uint64_t>(maxRowsPerChunk) * bytesPerRow64, 4u);
        if (!m_textureStagingBuffer.IsValid() || m_textureStagingCapacity < neededStaging) {
            if (m_textureStagingBuffer.IsValid()) {
                (void)m_device->DestroyBuffer(m_textureStagingBuffer);
                m_textureStagingBuffer = rhi::BufferHandle{};
                m_textureStagingCapacity = 0u;
            }
            rhi::BufferDesc bdesc;
            bdesc.label = StringView("UI.TextureStaging");
            bdesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
            bdesc.memory = rhi::MemoryType::CPUToGPU;
            bdesc.size = neededStaging;
            const Result<rhi::BufferHandle> created = m_device->CreateBuffer(bdesc);
            if (created.IsErr()) {
                return false;
            }
            m_textureStagingBuffer = created.Value();
            m_textureStagingCapacity = neededStaging;
        }

        rhi::SubmissionToken lastToken{};
        uint32_t rowOffset = 0u;
        while (rowOffset < height) {
            const uint32_t remaining = height - rowOffset;
            const uint32_t chunkRows = remaining < maxRowsPerChunk ? remaining : maxRowsPerChunk;
            const size_t chunkBytes = static_cast<size_t>(chunkRows) * static_cast<size_t>(bytesPerRow);
            const size_t srcByteOffset = static_cast<size_t>(rowOffset) * static_cast<size_t>(bytesPerRow);
            const Span<const uint8_t> chunkSpan(rgbaPixels.Data() + srcByteOffset, chunkBytes);

            if (rowOffset > 0u && lastToken.IsValid() && !m_device->IsComplete(lastToken)) {
                if (m_device->WaitIdle().IsErr()) {
                    return false;
                }
            }

            Result<void> writeRes = m_device->WriteBuffer(m_textureStagingBuffer, 0u, chunkSpan);
            if (writeRes.IsErr() && writeRes.Code() == ErrorCode::OutOfCapacity) {
                m_device->Poll();
                writeRes = m_device->WriteBuffer(m_textureStagingBuffer, 0u, chunkSpan);
                if (writeRes.IsErr() && writeRes.Code() == ErrorCode::OutOfCapacity) {
                    if (m_device->WaitIdle().IsOk()) {
                        writeRes = m_device->WriteBuffer(m_textureStagingBuffer, 0u, chunkSpan);
                    }
                }
            }
            if (writeRes.IsErr()) {
                return false;
            }

            rhi::CommandEncoder encoder;
            rhi::CommandEncoderDescriptor encDesc;
            encDesc.label = StringView("UI.GenerateTextureUpload");
            if (encoder.Initialize(*m_device, m_allocator, encDesc).IsErr()) {
                return false;
            }

            rhi::BufferTextureCopy copy;
            copy.buffer = m_textureStagingBuffer;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = bytesPerRow;
            copy.rowsPerImage = chunkRows;
            copy.texture = texture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{0u, rowOffset, 0u};
            copy.extent = rhi::Extent3D{width, chunkRows, 1u};
            if (encoder.CopyBufferToTexture(copy).IsErr()) {
                return false;
            }

            const Result<rhi::CommandBuffer> cmdBuf = encoder.Finish();
            if (cmdBuf.IsErr()) {
                return false;
            }
            const Result<rhi::SubmissionToken> submitRes = m_device->Submit(cmdBuf.Value());
            if (submitRes.IsErr()) {
                return false;
            }
            lastToken = submitRes.Value();
            m_stats.textureUploadBytes += chunkBytes;
            if (outToken != nullptr) {
                *outToken = lastToken;
            }
            m_stagingToken = lastToken;
            rowOffset += chunkRows;
        }

        if (outToken != nullptr) {
            *outToken = lastToken;
        }
        return true;
    }

    void DestroyGeometryGpuBuffersNow(GeometrySlot& slot) noexcept {
        if (m_device != nullptr && !m_device->IsLost() && slot.deviceEpoch == m_deviceEpoch) {
            if (slot.vertexBuffer.IsValid()) {
                (void)m_device->DestroyBuffer(slot.vertexBuffer);
            }
            if (slot.indexBuffer.IsValid()) {
                (void)m_device->DestroyBuffer(slot.indexBuffer);
            }
        }
        slot.vertexBuffer = rhi::BufferHandle{};
        slot.indexBuffer = rhi::BufferHandle{};
        slot.deviceEpoch = 0u;
    }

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
    FixedArray<TextureSlot, kMaxBridgeTextures> m_textures{};
    rhi::BufferHandle m_textureStagingBuffer{};
    uint64_t m_textureStagingCapacity = 0u;
    rhi::SubmissionToken m_stagingToken{};
    rhi::DeferredDeletionQueue m_deferredQueue;
    uint32_t m_unqueuedResources = 0u;
    uint64_t m_nextDeferredId = 0u;
    rhi::SubmissionToken m_lastSubmittedToken{};

    Array<UiDrawRecord> m_lastFrameDraws;
    Array<RegisteredTextureAsset> m_textureAssets;
    GlyphSource m_glyphSource{};
    bool m_renderFailed = false;
    bool m_rendering = false;

    bool m_scissorEnabled = false;
    rhi::Rect2D m_scissorRect{};
    bool m_hasCustomTransform = false;
    Mat3 m_currentTransform = Mat3::Identity();
    UiRenderStats m_stats{};
};

// FontEngineInterface bridge backed by DynamicGlyphAtlas & IGlyphRasterizer (FONT-01..05, zero FreeType).
class NovaRmlFontEngine final : public Rml::FontEngineInterface {
public:
    NovaRmlFontEngine() noexcept = default;
    ~NovaRmlFontEngine() override { ReleaseFontResources(); }

    void Configure(AllocatorContext allocator, DynamicGlyphAtlas* atlas, IGlyphRasterizer* rasterizer,
                   NovaRmlRenderInterface* render) noexcept {
        m_render = render;
        m_allocator = allocator;
        m_atlas = atlas;
        m_rasterizer = rasterizer;
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            m_faces[i] = FaceEntry{};
        }
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            m_pageTextures[p].Release();
            m_pageUploadedGen[p] = 0u;
            m_pageUploadedGlyphCount[p] = 0u;
            m_pageUploaded[p] = false;
            m_pageTextureDirty[p] = true;
        }
        m_versionBumps = 0u;
        m_generateStringCalls = 0u;
        m_activeScale = 1.0f;
        (void)FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
    }

    void SetRasterizer(IGlyphRasterizer* rasterizer) noexcept {
        m_rasterizer = rasterizer;
        BumpAllFaceVersions();
    }

    void SetActiveScale(float scale) noexcept {
        const float clamped = scale > 0.25f ? scale : 1.0f;
        if (fabsf(clamped - m_activeScale) > 1e-4f) {
            m_activeScale = clamped;
            for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
                if (m_faces[i].used) {
                    RefreshFaceMetrics(m_faces[i]);
                }
            }
            BumpAllFaceVersions();
        }
    }

    void Initialize() override {}

    void Shutdown() override { ReleaseFontResources(); }

    bool LoadFontFace(const Rml::String& fileName, int /*faceIndex*/, bool /*fallbackFace*/,
                      Rml::Style::FontWeight weight) override {
        const StringView family(fileName.c_str(), fileName.size());
        (void)FindOrCreateFaceIndex(family, 20, static_cast<uint16_t>(weight), 0u);
        return true;
    }

    bool LoadFontFace(Rml::Span<const Rml::byte> /*data*/, int /*faceIndex*/, const Rml::String& family,
                      Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool /*fallbackFace*/) override {
        const StringView fam(family.c_str(), family.size());
        (void)FindOrCreateFaceIndex(fam, 20, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
        return true;
    }

    Rml::FontFaceHandle GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
                                          Rml::Style::FontWeight weight, int size) override {
        const StringView fam(family.c_str(), family.size());
        const int32_t idx = FindOrCreateFaceIndex(fam, size > 0 ? size : 20, static_cast<uint16_t>(weight),
                                                  static_cast<uint8_t>(style));
        return idx >= 0 ? static_cast<Rml::FontFaceHandle>(idx + 1) : 0;
    }

    Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle /*handle*/,
                                              const Rml::FontEffectList& /*fontEffects*/) override {
        return 0;
    }

    const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle) override {
        FaceEntry* face = ResolveFace(handle);
        if (face == nullptr) {
            const int32_t idx = FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
            face = &m_faces[static_cast<size_t>(idx)];
        }
        return face->rmlMetrics;
    }

    int GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView text,
                       const Rml::TextShapingContext& textShapingContext,
                       Rml::Character /*priorCharacter*/) override {
        if (m_atlas == nullptr || m_rasterizer == nullptr) {
            return 0;
        }
        FaceEntry* face = ResolveFace(handle);
        const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
        const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
        const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
        const int32_t letterSpacingPx = static_cast<int32_t>(textShapingContext.letter_spacing);

        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
        const size_t len = text.size();
        size_t offset = 0u;
        int32_t totalWidth = 0;
        bool evictedAny = false;

        while (offset < len) {
            const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
            uint32_t cp = 0xFFFDu;
            if (dec.error == Utf8Error::Ok) {
                cp = dec.codePoint;
                offset += dec.byteLength;
            } else {
                offset += 1u;
            }
            GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
            bool pageEvicted = false;
            const AtlasGlyphEntry entry = m_atlas->ResolveGlyph(key, family, *m_rasterizer, &pageEvicted);
            if (pageEvicted) {
                evictedAny = true;
            }
            totalWidth += entry.advancePx + letterSpacingPx;
        }

        if (evictedAny) {
            OnAtlasPageEvicted();
        }
        return totalWidth > 0 ? totalWidth : 0;
    }

    int GenerateString(Rml::RenderManager& renderManager, Rml::FontFaceHandle faceHandle,
                       Rml::FontEffectsHandle /*fontEffectsHandle*/, Rml::StringView text, Rml::Vector2f position,
                       Rml::ColourbPremultiplied colour, float /*opacity*/,
                       const Rml::TextShapingContext& textShapingContext, Rml::TexturedMeshList& meshList) override {
        ++m_generateStringCalls;
        meshList.clear();
        if (m_atlas == nullptr || m_rasterizer == nullptr) {
            return 0;
        }

        FaceEntry* face = ResolveFace(faceHandle);
        const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
        const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
        const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
        const int32_t letterSpacingPx = static_cast<int32_t>(textShapingContext.letter_spacing);

        const float originX = floorf(position.x + 0.5f);
        const float baselineY = floorf(position.y + 0.5f);

        const GlyphAtlasStats& aStats = m_atlas->Stats();
        const float invW = aStats.pageWidth > 0u ? (1.0f / static_cast<float>(aStats.pageWidth)) : 1.0f;
        const float invH = aStats.pageHeight > 0u ? (1.0f / static_cast<float>(aStats.pageHeight)) : 1.0f;

        FixedArray<int32_t, kMaxAtlasPagesHardLimit> pageMeshIdx{};
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            pageMeshIdx[p] = -1;
        }

        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
        const size_t len = text.size();
        size_t offset = 0u;
        int32_t penX = 0;
        bool evictedAny = false;

        while (offset < len) {
            const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
            uint32_t cp = 0xFFFDu;
            if (dec.error == Utf8Error::Ok) {
                cp = dec.codePoint;
                offset += dec.byteLength;
            } else {
                offset += 1u;
            }

            GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
            bool pageEvicted = false;
            const AtlasGlyphEntry glyph = m_atlas->ResolveGlyph(key, family, *m_rasterizer, &pageEvicted);
            if (pageEvicted) {
                evictedAny = true;
            }

            if (glyph.bitmapWidth > 0 && glyph.bitmapHeight > 0 && glyph.pageIndex < kMaxAtlasPagesHardLimit) {
                const uint32_t p = glyph.pageIndex;
                if (pageMeshIdx[p] < 0) {
                    pageMeshIdx[p] = static_cast<int32_t>(meshList.size());
                    meshList.resize(meshList.size() + 1u);
                }
                Rml::Mesh& mesh = meshList[static_cast<size_t>(pageMeshIdx[p])].mesh;

                const float x0 = originX + static_cast<float>(penX + glyph.bearingX);
                const float y0 = baselineY - static_cast<float>(glyph.bearingY);
                const float x1 = x0 + static_cast<float>(glyph.bitmapWidth);
                const float y1 = y0 + static_cast<float>(glyph.bitmapHeight);

                const float u0 = static_cast<float>(glyph.atlasX) * invW;
                const float v0 = static_cast<float>(glyph.atlasY) * invH;
                const float u1 = static_cast<float>(glyph.atlasX + static_cast<uint32_t>(glyph.bitmapWidth)) * invW;
                const float v1 = static_cast<float>(glyph.atlasY + static_cast<uint32_t>(glyph.bitmapHeight)) * invH;

                const int baseVertex = static_cast<int>(mesh.vertices.size());
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y0), colour, Rml::Vector2f(u0, v0)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y0), colour, Rml::Vector2f(u1, v0)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y1), colour, Rml::Vector2f(u1, v1)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y1), colour, Rml::Vector2f(u0, v1)});

                mesh.indices.push_back(baseVertex + 0);
                mesh.indices.push_back(baseVertex + 1);
                mesh.indices.push_back(baseVertex + 2);
                mesh.indices.push_back(baseVertex + 0);
                mesh.indices.push_back(baseVertex + 2);
                mesh.indices.push_back(baseVertex + 3);
            }

            penX += glyph.advancePx + letterSpacingPx;
        }

        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            if (pageMeshIdx[p] >= 0) {
                meshList[static_cast<size_t>(pageMeshIdx[p])].texture = EnsurePageTexture(renderManager, p);
            }
        }

        if (evictedAny) {
            OnAtlasPageEvicted();
        }
        return penX > 0 ? penX : 0;
    }

    int GetVersion(Rml::FontFaceHandle handle) override {
        const FaceEntry* face = ResolveFaceConst(handle);
        return face != nullptr ? face->version : 0;
    }

    void ReleaseFontResources() override {
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            m_pageTextures[p].Release();
            m_pageTextureDirty[p] = true;
            m_pageUploadedGen[p] = 0u;
            m_pageUploadedGlyphCount[p] = 0u;
            m_pageUploaded[p] = false;
        }
    }

    void CheckPageVersions() noexcept {
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            if (m_pageTextures[p] && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
                OnAtlasPageEvicted();
                break;
            }
        }
    }

    void OnAtlasPageEvicted() noexcept {
        for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
            if (m_atlas != nullptr && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
                m_pageTextures[p].Release();
                m_pageTextureDirty[p] = true;
                m_pageUploadedGlyphCount[p] = 0u;
                m_pageUploaded[p] = false;
            }
        }
        BumpAllFaceVersions();
    }

    void BumpAllFaceVersions() noexcept {
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (m_faces[i].used) {
                ++m_faces[i].version;
            }
        }
        ++m_versionBumps;
    }

    [[nodiscard]] Result<UiTextMetrics> MeasureDetailed(StringView utf8, int32_t pixelSize, float scale) noexcept {
        if (m_atlas == nullptr || m_rasterizer == nullptr) {
            return Result<UiTextMetrics>::Failure(MakeUiError(ErrorCode::InvalidState, "font engine not configured", 1));
        }
        const int32_t clampedSize = pixelSize > 0 ? pixelSize : 20;
        const float effectiveScale = scale > 0.25f ? scale : 1.0f;
        const FontFaceMetrics fm =
            m_rasterizer->QueryFaceMetrics(StringView("NovaCJK"), static_cast<uint16_t>(clampedSize), 400u, effectiveScale);

        UiTextMetrics out{};
        out.lineHeightPx = RoundToInt32(fm.lineSpacing);
        out.ascentPx = RoundToInt32(fm.ascent);
        out.descentPx = RoundToInt32(fm.descent);
        out.actualFontId = fm.actualFontId;
        out.actualScale = fm.scale;

        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
        const size_t len = utf8.Size();
        size_t offset = 0u;
        bool evictedAny = false;
        const uint32_t familyHash = HashStringView32(StringView("NovaCJK"));

        while (offset < len) {
            const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
            uint32_t cp = 0xFFFDu;
            if (dec.error == Utf8Error::Ok) {
                cp = dec.codePoint;
                offset += dec.byteLength;
            } else {
                ++out.utf8Errors;
                offset += 1u;
            }
            ++out.codepointCount;
            if (IsCjkCodepoint(cp)) {
                ++out.cjkCount;
            } else if (IsAsciiPrintable(cp)) {
                ++out.asciiCount;
            }

            GlyphKey key;
            key.fontFamilyHash = familyHash;
            key.codepoint = cp;
            key.pixelSize = static_cast<uint16_t>(clampedSize);
            key.weight = 400u;
            key.scaleMilli = static_cast<uint16_t>(RoundToInt32(fm.scale * 1000.0f));
            key.style = 0u;
            key.fontVersion = 1u;

            bool pageEvicted = false;
            const AtlasGlyphEntry entry = m_atlas->ResolveGlyph(key, StringView("NovaCJK"), *m_rasterizer, &pageEvicted);
            if (pageEvicted) {
                evictedAny = true;
            }
            if (!entry.isPlaceholder && entry.bitmapWidth > 0 && entry.pageIndex < kMaxAtlasPagesHardLimit) {
                out.pageMask |= 1u << entry.pageIndex;
            }
            out.widthPx += entry.advancePx;
            if (entry.isPlaceholder) {
                ++out.missingCount;
            }
        }
        if (evictedAny) {
            OnAtlasPageEvicted();
        }
        return Result<UiTextMetrics>::Success(out);
    }

    [[nodiscard]] int32_t PrimaryFontVersion(int32_t pixelSize) const noexcept {
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (m_faces[i].used && m_faces[i].pixelSize == static_cast<uint16_t>(pixelSize)) {
                return m_faces[i].version;
            }
        }
        return m_faces[0].used ? m_faces[0].version : 0;
    }

    [[nodiscard]] uint64_t VersionBumpCount() const noexcept { return m_versionBumps; }
    [[nodiscard]] uint64_t GenerateStringCallCount() const noexcept { return m_generateStringCalls; }

private:
    struct FaceEntry {
        bool used = false;
        UiFixedText<64> family{};
        uint32_t familyHash = 1u;
        uint16_t pixelSize = 20u;
        uint16_t weight = 400u;
        uint8_t style = 0u;
        int32_t version = 1;
        Rml::FontMetrics rmlMetrics{};
    };

    void RefreshFaceMetrics(FaceEntry& face) noexcept {
        if (m_rasterizer == nullptr) {
            return;
        }
        const FontFaceMetrics fm = m_rasterizer->QueryFaceMetrics(face.family.View(), face.pixelSize, face.weight, m_activeScale);
        face.rmlMetrics.size = fm.pixelSize;
        face.rmlMetrics.ascent = fm.ascent;
        face.rmlMetrics.descent = fm.descent;
        face.rmlMetrics.line_spacing = fm.lineSpacing;
        face.rmlMetrics.x_height = fm.xHeight;
        face.rmlMetrics.underline_position = fm.underlinePosition;
        face.rmlMetrics.underline_thickness = fm.underlineThickness;
    }

    [[nodiscard]] GlyphKey MakeGlyphKey(const FaceEntry* face, uint32_t familyHash, uint32_t cp,
                                        uint16_t pixelSize) const noexcept {
        const float effectiveScale =
            m_rasterizer != nullptr
                ? m_rasterizer->QueryFaceMetrics(face != nullptr ? face->family.View() : StringView("NovaCJK"),
                                                 pixelSize, face != nullptr ? face->weight : 400u, m_activeScale)
                      .scale
                : m_activeScale;
        GlyphKey key;
        key.fontFamilyHash = familyHash;
        key.codepoint = cp;
        key.pixelSize = pixelSize;
        key.weight = face != nullptr ? face->weight : 400u;
        key.scaleMilli = static_cast<uint16_t>(RoundToInt32(effectiveScale * 1000.0f));
        key.style = face != nullptr ? face->style : 0u;
        key.fontVersion = 1u;
        return key;
    }

    [[nodiscard]] int32_t FindOrCreateFaceIndex(StringView family, int32_t sizePx, uint16_t weight,
                                                uint8_t style) noexcept {
        const uint16_t clamped = static_cast<uint16_t>(sizePx < 8 ? 8 : (sizePx > 96 ? 96 : sizePx));
        const uint32_t fHash = HashStringView32(family.IsEmpty() ? StringView("NovaCJK") : family);
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (m_faces[i].used && m_faces[i].familyHash == fHash && m_faces[i].pixelSize == clamped &&
                m_faces[i].weight == weight && m_faces[i].style == style) {
                return static_cast<int32_t>(i);
            }
        }
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (!m_faces[i].used) {
                FaceEntry& f = m_faces[i];
                f.used = true;
                f.family.Assign(family.IsEmpty() ? StringView("NovaCJK") : family);
                f.familyHash = fHash;
                f.pixelSize = clamped;
                f.weight = weight;
                f.style = style;
                f.version = 1;
                RefreshFaceMetrics(f);
                return static_cast<int32_t>(i);
            }
        }
        return 0;
    }

    [[nodiscard]] FaceEntry* ResolveFace(Rml::FontFaceHandle handle) noexcept {
        if (handle == 0u || handle > kMaxFontFaces) {
            return nullptr;
        }
        FaceEntry& f = m_faces[handle - 1u];
        return f.used ? &f : nullptr;
    }

    [[nodiscard]] const FaceEntry* ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept {
        if (handle == 0u || handle > kMaxFontFaces) {
            return nullptr;
        }
        const FaceEntry& f = m_faces[handle - 1u];
        return f.used ? &f : nullptr;
    }

    Rml::Texture EnsurePageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex) {
        if (m_atlas == nullptr || pageIndex >= kMaxAtlasPagesHardLimit) {
            return Rml::Texture{};
        }
        const uint32_t curGen = m_atlas->PageGeneration(pageIndex);
        const uint32_t curGlyphCount = m_atlas->GetPageInfo(pageIndex).glyphCount;
        const bool newGlyphsAfterUpload = m_pageUploaded[pageIndex] && curGlyphCount != m_pageUploadedGlyphCount[pageIndex];
        if (!m_pageTextures[pageIndex] || m_pageTextureDirty[pageIndex] || m_pageUploadedGen[pageIndex] != curGen ||
            newGlyphsAfterUpload) {
            m_pageTextures[pageIndex].Release();
            m_pageTextureDirty[pageIndex] = false;
            m_pageUploadedGen[pageIndex] = curGen;
            m_pageUploaded[pageIndex] = false;
            m_pageTextures[pageIndex] = renderManager.MakeCallbackTexture(
                [this, pageIndex, curGen](const Rml::CallbackTextureInterface& texInterface) -> bool {
                    if (m_atlas->PageGeneration(pageIndex) != curGen) {
                        m_render->RejectDraw();
                        return false;
                    }
                    if (UploadPageTextureToRml(pageIndex, texInterface)) return true;
                    m_render->RejectDraw();
                    return false;
                });
        }
        return Rml::Texture(m_pageTextures[pageIndex]);
    }

    bool UploadPageTextureToRml(uint32_t pageIndex, const Rml::CallbackTextureInterface& texInterface) {
        if (m_atlas == nullptr) {
            return false;
        }
        const Span<const uint8_t> r8 = m_atlas->PagePixelsR8(pageIndex);
        const GlyphAtlasStats& st = m_atlas->Stats();
        const size_t pixelCount = static_cast<size_t>(st.pageWidth) * static_cast<size_t>(st.pageHeight);
        if (r8.Size() < pixelCount || pixelCount == 0u) {
            return false;
        }
        // Expand R8 coverage into RGBA8 premultiplied only at RmlUi's GenerateTexture boundary.
        Array<uint8_t> rgba(m_allocator);
        if (!ResizeBytes(rgba, pixelCount * 4u)) {
            return false;
        }
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint8_t a = r8[i];
            rgba.Data()[i * 4u + 0u] = a;
            rgba.Data()[i * 4u + 1u] = a;
            rgba.Data()[i * 4u + 2u] = a;
            rgba.Data()[i * 4u + 3u] = a;
        }
        m_render->SetGlyphSource(m_atlas, pageIndex, m_atlas->PageGeneration(pageIndex));
        const bool ok = texInterface.GenerateTexture(
            Rml::Span<const Rml::byte>(rgba.Data(), rgba.Size()),
            Rml::Vector2i(static_cast<int>(st.pageWidth), static_cast<int>(st.pageHeight)));
        m_render->SetGlyphSource(nullptr, 0, 0);
        if (ok && pageIndex < kMaxAtlasPagesHardLimit) {
            m_pageUploaded[pageIndex] = true;
            m_pageUploadedGlyphCount[pageIndex] = m_atlas->GetPageInfo(pageIndex).glyphCount;
        }
        return ok;
    }

    AllocatorContext m_allocator{};
    DynamicGlyphAtlas* m_atlas = nullptr;
    NovaRmlRenderInterface* m_render = nullptr;
    IGlyphRasterizer* m_rasterizer = nullptr;
    float m_activeScale = 1.0f;
    FixedArray<FaceEntry, kMaxFontFaces> m_faces{};
    FixedArray<Rml::CallbackTexture, kMaxAtlasPagesHardLimit> m_pageTextures{};
    FixedArray<uint32_t, kMaxAtlasPagesHardLimit> m_pageUploadedGen{};
    FixedArray<uint32_t, kMaxAtlasPagesHardLimit> m_pageUploadedGlyphCount{};
    FixedArray<bool, kMaxAtlasPagesHardLimit> m_pageUploaded{};
    FixedArray<bool, kMaxAtlasPagesHardLimit> m_pageTextureDirty{};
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
    float pendingFloat = 0;
    bool pendingBool = false;
    UiFixedText<128> pendingText{};
    bool used = false;
    UiFixedText<64> name{};
    ModelFieldKind kind = ModelFieldKind::Int32;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    bool boolValue = false;
    UiFixedText<128> textValue{};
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

[[nodiscard]] bool IsDocumentAliveInContext(Rml::Context* rmlCtx, const Rml::ElementDocument* doc) noexcept {
    if (rmlCtx == nullptr || doc == nullptr) {
        return false;
    }
    const int numDocs = rmlCtx->GetNumDocuments();
    for (int i = 0; i < numDocs; ++i) {
        if (rmlCtx->GetDocument(i) == doc) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] Rml::ElementDocument* FindTopLiveDocument(
    Rml::Context* rmlCtx, const Rml::ElementDocument* excludeDoc = nullptr) noexcept {
    if (rmlCtx == nullptr) {
        return nullptr;
    }
    Rml::ElementDocument* fallbackDoc = nullptr;
    const int numDocs = rmlCtx->GetNumDocuments();
    for (int i = numDocs - 1; i >= 0; --i) {
        Rml::ElementDocument* doc = rmlCtx->GetDocument(i);
        if (doc == nullptr || doc == excludeDoc) {
            continue;
        }
        if (doc->IsVisible()) {
            return doc;
        }
        if (fallbackDoc == nullptr) {
            fallbackDoc = doc;
        }
    }
    return fallbackDoc;
}

struct DedupKey {
    uint64_t targetTick = 0u;
    uint32_t actionId = 0u;
    UiFixedText<64> sourceElementId{};
};

struct ContextSlot {
    bool alive = false;
    uint32_t generation = 1u;
    UiFixedText<64> name{};
    int32_t width = 0;
    int32_t height = 0;
    float dpr = 1.0f;
    bool pendingResize = false;

    Rml::Context* rmlContext = nullptr;
    Rml::ElementDocument* activeDocument = nullptr;
    Rml::ElementDocument* primaryDocument = nullptr;
    uint32_t primaryDocumentGeneration = 0u;
    uint32_t documentGeneration = 0u;
    bool initialLayoutDone = false;
    bool inputEnabled = false;
    bool localeBlocked = false;
    double lastUpdateTime = 0.0;
    bool dirty = false;

    uint64_t worldKey = 1u;
    uint64_t targetTick = 0u;
    uint64_t entityRef = 0u;
    uint64_t nextSourceSequence = 1u;

    bool modalActive = false;
    UiFixedText<64> modalBackdropId{};
    UiKeyCaptureState keyCapture{};
    UiImeState ime{};
    Rml::Element* focusedElement = nullptr;
    Rml::ElementDocument* focusedElementOwner = nullptr;

    UiDocumentHandle subscription{};
    FixedArray<ModelFieldSlot*, 256> sources{};
    ModelFieldSlot* pendingFields = nullptr;
    FixedArray<DataModelSlot, kMaxDataModelsPerContext> dataModels{};
    FixedArray<ElementHandleSlot, kMaxElementSlots> elements{};
    FixedArray<UiActionEvent, kMaxActionQueue> actionQueue{};
    uint32_t actionQueueCount = 0u;
    FixedArray<DedupKey, kMaxStepDedup> stepDedup{};
    uint32_t stepDedupCount = 0u;

    UiContextStats stats{};
};

[[nodiscard]] bool ValidFieldText(StringView text) noexcept {
    return text.Size() < 128u && ValidateUtf8(text.Data(), text.Size()).IsValid() &&
           (text.IsEmpty() || memchr(text.Data(), 0, text.Size()) == nullptr);
}

void QueueField(ContextSlot& ctx, ModelFieldSlot& field) noexcept {
    if (!field.pending) {
        field.nextPending = ctx.pendingFields;
        ctx.pendingFields = &field;
        field.pending = true;
    }
}

// Compare against the last displayed value, never an intermediate simulation step.
void FinishFields(ContextSlot& ctx, bool publish) noexcept {
    while (ctx.pendingFields != nullptr) {
        ModelFieldSlot& f = *ctx.pendingFields;
        ctx.pendingFields = f.nextPending;
        f.pending = false;
        if (!publish) {
            continue;
        }
        switch (f.kind) {
        case ModelFieldKind::Int32:
            if (f.intValue == f.pendingInt) continue;
            f.intValue = f.pendingInt;
            break;
        case ModelFieldKind::Bool:
            if (f.boolValue == f.pendingBool) continue;
            f.boolValue = f.pendingBool;
            break;
        case ModelFieldKind::Float32:
            if (f.floatValue == f.pendingFloat) continue;
            f.floatValue = f.pendingFloat;
            break;
        case ModelFieldKind::Text:
            if (f.textValue.Equals(f.pendingText.View())) continue;
            f.textValue = f.pendingText;
            break;
        }
        f.owner->handle.DirtyVariable(Rml::String(f.name.CStr(), f.name.length));
        ++ctx.stats.dirtyNotifications;
        ctx.dirty = true;
    }
}

void Unsubscribe(ContextSlot& ctx) noexcept {
    if (ctx.subscription.IsValid()) {
        FinishFields(ctx, false);
        ctx.subscription = {};
        ctx.sources.Fill(nullptr);
        ctx.actionQueueCount = 0;
        ctx.stepDedupCount = 0;
    }
}

} // namespace

struct UiSystemImpl {
    AllocatorContext allocator{};
    bool initialized = false;
    uint64_t frameCounter = 0u;
    uint32_t updatedContextMask = 0u;
    bool frameSubmitted = false;
    uint64_t globalLateEventsIgnored = 0u;

    NovaRmlSystemInterface systemInterface;
    NovaRmlFileInterface fileInterface;
    DesktopGlyphRasterizer desktopRasterizer;
    IGlyphRasterizer* activeRasterizer = nullptr;
    DynamicGlyphAtlas atlas;
    NovaRmlFontEngine fontEngine;
    NovaRmlRenderInterface renderInterface;
    Rml::ElementInstancerGeneric<NovaTrackedDocument> documentInstancer;

    FixedArray<ContextSlot, kMaxContexts> contexts{};

    explicit UiSystemImpl(AllocatorContext alloc) noexcept : allocator(alloc), fileInterface(alloc) {}

    [[nodiscard]] ContextSlot* ResolveContext(UiContextHandle handle) noexcept {
        if (!handle.IsValid() || handle.slot > kMaxContexts) {
            return nullptr;
        }
        ContextSlot& ctx = contexts[handle.slot - 1u];
        if (!ctx.alive || ctx.generation != handle.generation) {
            return nullptr;
        }
        return &ctx;
    }

    [[nodiscard]] const ContextSlot* ResolveContextConst(UiContextHandle handle) const noexcept {
        if (!handle.IsValid() || handle.slot > kMaxContexts) {
            return nullptr;
        }
        const ContextSlot& ctx = contexts[handle.slot - 1u];
        if (!ctx.alive || ctx.generation != handle.generation) {
            return nullptr;
        }
        return &ctx;
    }

    [[nodiscard]] DataModelSlot* FindDataModel(ContextSlot& ctx, StringView modelName) noexcept {
        for (uint32_t i = 0; i < kMaxDataModelsPerContext; ++i) {
            if (ctx.dataModels[i].used && ctx.dataModels[i].name.Equals(modelName)) {
                return &ctx.dataModels[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] ModelFieldSlot* FindModelField(DataModelSlot& model, StringView fieldName) noexcept {
        for (auto* field = model.byName[HashStringView32(fieldName) & 255u]; field; field = field->nextName) {
            if (field->name.Equals(fieldName)) return field;
        }
        return nullptr;
    }

    [[nodiscard]] Rml::ElementDocument* ResolveDocumentHandle(ContextSlot& ctx, UiDocumentHandle doc) const noexcept {
        if (!doc.IsValid() || doc.contextGeneration != ctx.generation || doc.contextSlot == 0 ||
            doc.contextSlot > kMaxContexts || &contexts[doc.contextSlot - 1] != &ctx || ctx.rmlContext == nullptr) {
            return nullptr;
        }
        if (ctx.primaryDocument != nullptr && doc.documentGeneration == ctx.primaryDocumentGeneration &&
            IsDocumentAliveInContext(ctx.rmlContext, ctx.primaryDocument)) {
            return ctx.primaryDocument;
        }
        return nullptr;
    }

    void InvalidateDocumentElementHandles(ContextSlot& ctx) noexcept {
        ++ctx.documentGeneration;
        if (ctx.documentGeneration == 0u) {
            ctx.documentGeneration = 1u;
        }
        for (uint32_t i = 0; i < kMaxElementSlots; ++i) {
            if (ctx.elements[i].alive) {
                ctx.elements[i].alive = false;
                ctx.elements[i].element = nullptr;
                ctx.elements[i].ownerDocument = nullptr;
                ctx.elements[i].generation = BumpGen20(ctx.elements[i].generation);
            }
        }
        ctx.focusedElement = nullptr;
        ctx.focusedElementOwner = nullptr;
        ctx.ime = UiImeState{};
    }

    void PruneStaleElementHandles(ContextSlot& ctx, const Rml::ElementDocument* closedDoc = nullptr) noexcept {
        for (uint32_t i = 0; i < kMaxElementSlots; ++i) {
            ElementHandleSlot& es = ctx.elements[i];
            if (!es.alive) {
                continue;
            }
            const Rml::ElementDocument* owner = es.ownerDocument;
            const bool ownerDead = (es.element == nullptr) || (owner == nullptr) ||
                                   (closedDoc != nullptr && owner == closedDoc) ||
                                   !IsDocumentAliveInContext(ctx.rmlContext, owner);
            if (ownerDead) {
                es.alive = false;
                es.element = nullptr;
                es.ownerDocument = nullptr;
                es.generation = BumpGen20(es.generation);
            }
        }
        if (ctx.focusedElement != nullptr) {
            const Rml::ElementDocument* focusOwner = ctx.focusedElementOwner;
            if (focusOwner == nullptr || (closedDoc != nullptr && focusOwner == closedDoc) ||
                !IsDocumentAliveInContext(ctx.rmlContext, focusOwner)) {
                ctx.focusedElement = nullptr;
                ctx.focusedElementOwner = nullptr;
                ctx.ime = UiImeState{};
            }
        }
        if (ctx.primaryDocument != nullptr &&
            ((closedDoc != nullptr && ctx.primaryDocument == closedDoc) ||
             !IsDocumentAliveInContext(ctx.rmlContext, ctx.primaryDocument))) {
            ctx.primaryDocument = nullptr;
            ctx.primaryDocumentGeneration = 0u;
        }
    }

    [[nodiscard]] Rml::Element* ResolveElementHandle(UiElementHandle handle, ContextSlot** outCtx = nullptr) noexcept {
        if (!handle.IsValid() || handle.contextSlot > kMaxContexts || handle.slot > kMaxElementSlots) {
            return nullptr;
        }
        ContextSlot& ctx = contexts[handle.contextSlot - 1u];
        if (!ctx.alive || ctx.generation != handle.contextGeneration) {
            return nullptr;
        }
        if (ctx.activeDocument == nullptr || ctx.documentGeneration != handle.documentGeneration) {
            return nullptr;
        }
        ElementHandleSlot& es = ctx.elements[handle.slot - 1u];
        if (!es.alive || es.generation != handle.generation || es.documentGeneration != ctx.documentGeneration ||
            es.element == nullptr) {
            return nullptr;
        }
        if (es.ownerDocument != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, es.ownerDocument)) {
            return nullptr;
        }
        if (outCtx != nullptr) {
            *outCtx = &ctx;
        }
        return es.element;
    }

    [[nodiscard]] UiElementHandle RegisterElementHandle(ContextSlot& ctx, uint32_t ctxSlot1Based,
                                                        Rml::Element* element) noexcept {
        if (element == nullptr || ctx.activeDocument == nullptr) {
            return UiElementHandle{};
        }
        Rml::ElementDocument* ownerDoc = element->GetOwnerDocument();
        if (ownerDoc != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, ownerDoc)) {
            return UiElementHandle{};
        }
        for (uint32_t i = 0; i < kMaxElementSlots; ++i) {
            if (ctx.elements[i].alive && ctx.elements[i].element == element &&
                ctx.elements[i].documentGeneration == ctx.documentGeneration) {
                ctx.elements[i].ownerDocument = ownerDoc;
                return UiElementHandle{i + 1u, ctx.elements[i].generation, ctx.documentGeneration, ctxSlot1Based,
                                       ctx.generation};
            }
        }
        for (uint32_t i = 0; i < kMaxElementSlots; ++i) {
            if (!ctx.elements[i].alive) {
                ctx.elements[i].alive = true;
                ctx.elements[i].element = element;
                ctx.elements[i].ownerDocument = ownerDoc;
                ctx.elements[i].documentGeneration = ctx.documentGeneration;
                return UiElementHandle{i + 1u, ctx.elements[i].generation, ctx.documentGeneration, ctxSlot1Based,
                                       ctx.generation};
            }
        }
        return UiElementHandle{};
    }

    void PushActionEvent(ContextSlot& ctx, uint32_t actionId, StringView actionName, Rml::Event& event,
                         const Rml::VariantList& args) noexcept {
        UiFixedText<64> srcId{};
        if (Rml::Element* target = event.GetCurrentElement(); target != nullptr) {
            const Rml::String& id = target->GetId();
            srcId.Assign(StringView(id.c_str(), id.size()));
        } else if (Rml::Element* orig = event.GetTargetElement(); orig != nullptr) {
            const Rml::String& id = orig->GetId();
            srcId.Assign(StringView(id.c_str(), id.size()));
        }

        // Deduplicate same-step repeated/re-entrant dispatch (MODEL-02).
        for (uint32_t i = 0; i < ctx.stepDedupCount; ++i) {
            if (ctx.stepDedup[i].targetTick == ctx.targetTick && ctx.stepDedup[i].actionId == actionId &&
                ctx.stepDedup[i].sourceElementId.Equals(srcId.View())) {
                ++ctx.stats.duplicateActionEventsDropped;
                return;
            }
        }
        if (ctx.stepDedupCount < kMaxStepDedup) {
            ctx.stepDedup[ctx.stepDedupCount].targetTick = ctx.targetTick;
            ctx.stepDedup[ctx.stepDedupCount].actionId = actionId;
            ctx.stepDedup[ctx.stepDedupCount].sourceElementId = srcId;
            ++ctx.stepDedupCount;
        }

        if (ctx.actionQueueCount >= kMaxActionQueue) {
            return;
        }
        UiActionEvent ev{};
        ev.worldKey = ctx.worldKey;
        ev.targetTick = ctx.targetTick;
        ev.sourceSequence = ctx.nextSourceSequence++;
        ev.actionId = actionId;
        ev.entityRef = ctx.entityRef;
        ev.targetStage = UiDispatchStage::First;
        ev.actionName.Assign(actionName);
        ev.sourceElementId = srcId;

        if (!args.empty()) {
            const Rml::Variant& v = args[0];
            switch (v.GetType()) {
                case Rml::Variant::BOOL:
                    ev.arg.type = UiActionArgType::Bool;
                    ev.arg.boolValue = v.Get<bool>();
                    break;
                case Rml::Variant::BYTE:
                case Rml::Variant::CHAR:
                case Rml::Variant::INT:
                case Rml::Variant::INT64:
                case Rml::Variant::UINT:
                case Rml::Variant::UINT64:
                    ev.arg.type = UiActionArgType::Int64;
                    ev.arg.intValue = v.Get<int64_t>();
                    break;
                case Rml::Variant::FLOAT:
                case Rml::Variant::DOUBLE: {
                    const double dv = v.Get<double>();
                    const double rounded = floor(dv);
                    if (dv == rounded && dv >= -9007199254740992.0 && dv <= 9007199254740992.0) {
                        ev.arg.type = UiActionArgType::Int64;
                        ev.arg.intValue = static_cast<int64_t>(dv);
                        ev.arg.floatValue = dv;
                    } else {
                        ev.arg.type = UiActionArgType::Float64;
                        ev.arg.floatValue = dv;
                    }
                    break;
                }
                case Rml::Variant::STRING: {
                    ev.arg.type = UiActionArgType::Text;
                    const Rml::String s = v.Get<Rml::String>();
                    ev.arg.textValue.Assign(StringView(s.c_str(), s.size()));
                    break;
                }
                default:
                    break;
            }
        }

        ctx.actionQueue[ctx.actionQueueCount++] = ev;
    }

    [[nodiscard]] Result<void> ValidateRmlStylesheets(StringView rmlUtf8, ContextSlot& ctx) noexcept {
        if (!ValidateInlineStyleBlocks(rmlUtf8)) {
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed inline <style> RCSS", 1));
        }

        Array<UiFixedText<128>> hrefs(allocator);
        if (!hrefs.Reserve(8u)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "href list OOM", 2));
        }
        if (!ExtractLinkedRcssHrefs(rmlUtf8, hrefs)) {
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed <link> tag in RML", 3));
        }
        for (size_t i = 0; i < hrefs.Size(); ++i) {
            bool loadFailed = false;
            const String* css = fileInterface.TryReadFile(hrefs.Data()[i].View(), &loadFailed);
            if (loadFailed || css == nullptr) {
                ++ctx.stats.fileLoadFailures;
                ++ctx.stats.malformedStyleRejections;
                return Result<void>::Failure(
                    MakeUiError(ErrorCode::IOError, "linked RCSS stylesheet missing or failed to load", 4));
            }
            if (!ValidateRcssSyntax(css->View())) {
                ++ctx.stats.malformedStyleRejections;
                return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed linked RCSS syntax", 5));
            }
            const uint64_t errBefore = systemInterface.ErrorCount();
            Rml::SharedPtr<Rml::StyleSheetContainer> parsed =
                Rml::Factory::InstanceStyleSheetString(Rml::String(css->Data(), css->Size()));
            if (!parsed || systemInterface.ErrorCount() > errBefore) {
                ++ctx.stats.malformedStyleRejections;
                return Result<void>::Failure(
                    MakeUiError(ErrorCode::CompileFailed, "RmlUi rejected malformed RCSS stylesheet", 6));
            }
        }
        return Result<void>::Success();
    }
};

// ---- UiSystem public method implementations ----

UiSystem::~UiSystem() { Shutdown(); }

Result<void> UiSystem::Initialize(const UiSystemConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "UiSystem requires valid allocator", 1));
    }

    void* mem = config.allocator.AllocateRaw(sizeof(UiSystemImpl), alignof(UiSystemImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "UiSystemImpl allocation failed", 2));
    }
    UiSystemImpl* impl = ::new (mem) UiSystemImpl(config.allocator);

    const Result<void> atlasRes = impl->atlas.Initialize(config.allocator, config.atlasConfig, config.device);
    if (atlasRes.IsErr()) {
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return atlasRes;
    }

    impl->activeRasterizer = config.rasterizer != nullptr ? config.rasterizer : &impl->desktopRasterizer;
    impl->fontEngine.Configure(config.allocator, &impl->atlas, impl->activeRasterizer, &impl->renderInterface);

    const Result<void> renderRes = impl->renderInterface.Initialize(
        config.allocator, config.device, config.graphics2D, config.uiCanvasId, config.uiCanvasOrder,
        config.uiViewportId, config.meshSubmitMode);
    if (renderRes.IsErr()) {
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return renderRes;
    }

    impl->systemInterface.Reset();
    Rml::SetSystemInterface(&impl->systemInterface);
    Rml::SetFileInterface(&impl->fileInterface);
    Rml::SetFontEngineInterface(&impl->fontEngine);
    Rml::SetRenderInterface(&impl->renderInterface);

    if (!Rml::Initialise()) {
        Rml::SetFontEngineInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml::Initialise failed", 3));
    }

    Rml::Factory::RegisterElementInstancer("body", &impl->documentInstancer);
    Rml::LoadFontFace("NovaCJK", true);

    impl->initialized = true;
    m_impl = impl;
    return Result<void>::Success();
}

void UiSystem::Shutdown() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    UiSystemImpl* impl = m_impl;
    m_impl = nullptr;

    if (impl->initialized) {
        NovaTrackedDocument::SetActiveLayoutCounter(nullptr, nullptr);
        for (uint32_t i = 0; i < kMaxContexts; ++i) {
            ContextSlot& ctx = impl->contexts[i];
            if (ctx.alive) {
                if (ctx.activeDocument != nullptr) {
                    ctx.activeDocument->Close();
                    ctx.activeDocument = nullptr;
                }
                ctx.primaryDocument = nullptr;
                ctx.primaryDocumentGeneration = 0u;
                if (ctx.rmlContext != nullptr) {
                    ctx.rmlContext->UnloadAllDocuments();
                    ctx.rmlContext->Update();
                    Rml::RemoveContext(Rml::String(ctx.name.CStr(), ctx.name.length));
                    ctx.rmlContext = nullptr;
                }
                ctx.alive = false;
            }
        }
        impl->fontEngine.ReleaseFontResources();
        Rml::Shutdown();
        Rml::SetFontEngineInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        impl->renderInterface.Shutdown();
        impl->atlas.Shutdown();
        impl->initialized = false;
    }

    const AllocatorContext alloc = impl->allocator;
    impl->~UiSystemImpl();
    alloc.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
}

bool UiSystem::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

Result<void> UiSystem::SetMemoryFile(StringView path, StringView contentUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->fileInterface.SetFile(path, contentUtf8);
}

void UiSystem::RemoveMemoryFile(StringView path) noexcept {
    if (IsInitialized()) {
        m_impl->fileInterface.RemoveFile(path);
    }
}

void UiSystem::SetFileLoadFailure(StringView path, bool shouldFail) noexcept {
    if (IsInitialized()) {
        m_impl->fileInterface.SetPathFailure(path, shouldFail);
    }
}

Result<void> UiSystem::RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                            Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->renderInterface.RegisterTextureAsset(path, width, height, rgbaPixels);
}

Result<UiContextHandle> UiSystem::CreateContext(StringView name, int32_t width, int32_t height, float dpr) noexcept {
    if (!IsInitialized()) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (name.IsEmpty() || name.Size() >= 64u || width <= 0 || height <= 0 || !(dpr > 0.0f)) {
        return Result<UiContextHandle>::Failure(
            MakeUiError(ErrorCode::InvalidArgument, "invalid context name, dimensions, or DPR", 2));
    }
    uint32_t freeSlot = kMaxContexts;
    for (uint32_t i = 0; i < kMaxContexts; ++i) {
        if (m_impl->contexts[i].alive && m_impl->contexts[i].name.Equals(name)) {
            return Result<UiContextHandle>::Failure(
                MakeUiError(ErrorCode::AlreadyExists, "context with this name already exists", 3));
        }
        if (!m_impl->contexts[i].alive && freeSlot == kMaxContexts) {
            freeSlot = i;
        }
    }
    if (freeSlot >= kMaxContexts) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max UI contexts reached", 4));
    }

    Rml::Context* rmlCtx = Rml::CreateContext(Rml::String(name.Data(), name.Size()), Rml::Vector2i(width, height));
    if (rmlCtx == nullptr) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::InternalError, "Rml::CreateContext failed", 5));
    }
    rmlCtx->SetDensityIndependentPixelRatio(dpr);

    ContextSlot& ctx = m_impl->contexts[freeSlot];
    const uint32_t gen = ctx.generation;
    ctx.subscription = {};
    ctx.pendingFields = nullptr;
    ctx.alive = true;
    ctx.generation = gen;
    ctx.name.Assign(name);
    ctx.width = width;
    ctx.height = height;
    ctx.dpr = dpr;
    ctx.pendingResize = false;
    ctx.rmlContext = rmlCtx;
    ctx.activeDocument = nullptr;
    ctx.primaryDocument = nullptr;
    ctx.primaryDocumentGeneration = 0u;
    ctx.documentGeneration = 1u;
    ctx.initialLayoutDone = false;
    ctx.inputEnabled = false;
    ctx.localeBlocked = false;
    ctx.lastUpdateTime = 0.0;
    ctx.dirty = false;
    ctx.worldKey = 1u;
    ctx.targetTick = 0u;
    ctx.entityRef = 0u;
    ctx.nextSourceSequence = 1u;
    ctx.modalActive = false;
    ctx.modalBackdropId.Clear();
    ctx.keyCapture.Reset();
    ctx.ime = UiImeState{};
    ctx.focusedElement = nullptr;
    ctx.focusedElementOwner = nullptr;
    for (uint32_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        ctx.dataModels[i].used = false;
        ctx.dataModels[i].fieldCount = 0u;
        ctx.dataModels[i].actionCount = 0u;
        ctx.dataModels[i].fields.Reset();
    }
    for (uint32_t i = 0; i < kMaxElementSlots; ++i) {
        ctx.elements[i].alive = false;
        ctx.elements[i].element = nullptr;
        ctx.elements[i].ownerDocument = nullptr;
        ctx.elements[i].documentGeneration = 0u;
    }
    ctx.actionQueueCount = 0u;
    ctx.stepDedupCount = 0u;
    ctx.stats = UiContextStats{};

    return Result<UiContextHandle>::Success(UiContextHandle{freeSlot + 1u, ctx.generation});
}

Result<void> UiSystem::DestroyContext(UiContextHandle context) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "context handle invalid or stale", 2));
    }
    if (ctx->activeDocument != nullptr) {
        ctx->activeDocument->Close();
        ctx->activeDocument = nullptr;
    }
    ctx->primaryDocument = nullptr;
    ctx->primaryDocumentGeneration = 0u;
    m_impl->InvalidateDocumentElementHandles(*ctx);
    if (ctx->rmlContext != nullptr) {
        ctx->rmlContext->UnloadAllDocuments();
        ctx->rmlContext->Update();
        Rml::RemoveContext(Rml::String(ctx->name.CStr(), ctx->name.length));
        ctx->rmlContext = nullptr;
    }
    Unsubscribe(*ctx);
    ctx->pendingFields = nullptr;
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) ctx->dataModels[i].fields.Reset();
    ctx->alive = false;
    ctx->inputEnabled = false;
    ctx->generation = BumpGen20(ctx->generation);
    m_impl->updatedContextMask &= ~(1u << (context.slot - 1u));
    return Result<void>::Success();
}

bool UiSystem::IsContextAlive(UiContextHandle context) const noexcept {
    return IsInitialized() && m_impl->ResolveContextConst(context) != nullptr;
}

Result<void> UiSystem::ResizeContext(UiContextHandle context, int32_t width, int32_t height, float dpr) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "context closed or invalid", 2));
    }
    if (width <= 0 || height <= 0 || !(dpr > 0.0f)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid resize dimensions or DPR", 3));
    }
    if (ctx->width == width && ctx->height == height && ctx->dpr == dpr) return Result<void>::Success();
    // Deferred into next UpdateContext() so multiple resizes + mutations batch into ONE relayout pass (UI-03).
    ctx->width = width;
    ctx->height = height;
    ctx->dpr = dpr;
    ctx->pendingResize = true;
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<UiDocumentHandle> UiSystem::LoadDocumentFromFile(UiContextHandle context, StringView virtualPath) noexcept {
    if (!IsInitialized()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    bool loadFailed = false;
    const String* rmlContent = m_impl->fileInterface.TryReadFile(virtualPath, &loadFailed);
    if (loadFailed || rmlContent == nullptr || rmlContent->IsEmpty()) {
        ++ctx->stats.fileLoadFailures;
        return Result<UiDocumentHandle>::Failure(
            MakeUiError(ErrorCode::IOError, "RML document file missing or failed to open", 3));
    }
    return LoadDocumentFromMemory(context, rmlContent->View(), virtualPath);
}

Result<UiDocumentHandle> UiSystem::LoadDocumentFromMemory(UiContextHandle context, StringView rmlUtf8,
                                                          StringView sourceName) noexcept {
    if (!IsInitialized()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (rmlUtf8.IsEmpty()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidArgument, "empty RML content", 3));
    }

    // Validate all linked/inline RCSS BEFORE closing or corrupting the existing valid document (UI-02).
    const Result<void> cssValid = m_impl->ValidateRmlStylesheets(rmlUtf8, *ctx);
    if (cssValid.IsErr()) {
        return Result<UiDocumentHandle>::Failure(cssValid.GetError());
    }

    Rml::Factory::ClearStyleSheetCache();
    const uint64_t errBefore = m_impl->systemInterface.ErrorCount();
    const Rml::String srcUrl = sourceName.IsEmpty() ? Rml::String("memory.rml")
                                                    : Rml::String(sourceName.Data(), sourceName.Size());
    Rml::ElementDocument* candidate =
        ctx->rmlContext->LoadDocumentFromMemory(Rml::String(rmlUtf8.Data(), rmlUtf8.Size()), srcUrl);
    if (candidate == nullptr || m_impl->systemInterface.ErrorCount() > errBefore) {
        if (candidate != nullptr) {
            candidate->Close();
        }
        ++ctx->stats.malformedStyleRejections;
        return Result<UiDocumentHandle>::Failure(
            MakeUiError(ErrorCode::CompileFailed, "failed to load RML document cleanly", 4));
    }

    Unsubscribe(*ctx);
    // Candidate succeeded: close previous primary document (if any) and invalidate its element handles.
    Rml::ElementDocument* prevDoc =
        (ctx->primaryDocument != nullptr && IsDocumentAliveInContext(ctx->rmlContext, ctx->primaryDocument))
            ? ctx->primaryDocument
            : ctx->activeDocument;
    if (prevDoc != nullptr && prevDoc != candidate) {
        prevDoc->Close();
    }
    if (FindTopLiveDocument(ctx->rmlContext, candidate) == nullptr) {
        m_impl->InvalidateDocumentElementHandles(*ctx);
    } else {
        m_impl->PruneStaleElementHandles(*ctx, prevDoc);
        ctx->documentGeneration = BumpGen20(ctx->documentGeneration);
    }

    ctx->primaryDocument = candidate;
    ctx->primaryDocumentGeneration = ctx->documentGeneration;
    ctx->activeDocument = candidate;
    ctx->activeDocument->Show();
    // UI-02: input stays disabled until initial UpdateContext() layout pass completes!
    ctx->initialLayoutDone = false;
    ctx->inputEnabled = false;
    ctx->dirty = true;

    return Result<UiDocumentHandle>::Success(
        UiDocumentHandle{context.slot, context.generation, ctx->primaryDocumentGeneration});
}

Result<void> UiSystem::ApplyThemeStylesheet(UiContextHandle context, UiDocumentHandle doc, StringView rcssContentOrPath,
                                            bool isInlineContent) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "document handle invalid or stale", 2));
    }

    StringView cssView = rcssContentOrPath;
    if (!isInlineContent) {
        bool loadFailed = false;
        const String* fileCss = m_impl->fileInterface.TryReadFile(rcssContentOrPath, &loadFailed);
        if (loadFailed || fileCss == nullptr) {
            ++ctx->stats.fileLoadFailures;
            ++ctx->stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::IOError, "theme RCSS file load failed", 3));
        }
        cssView = fileCss->View();
    }

    if (!ValidateRcssSyntax(cssView)) {
        ++ctx->stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed theme RCSS syntax", 4));
    }

    const uint64_t errBefore = m_impl->systemInterface.ErrorCount();
    Rml::SharedPtr<Rml::StyleSheetContainer> sheet =
        Rml::Factory::InstanceStyleSheetString(Rml::String(cssView.Data(), cssView.Size()));
    if (!sheet || m_impl->systemInterface.ErrorCount() > errBefore) {
        ++ctx->stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "theme RCSS parse failed", 5));
    }

    // Preserve focused element & committed input value across theme swap (FONT-06).
    Rml::Element* prevFocus =
        (ctx->focusedElement != nullptr && IsDocumentAliveInContext(ctx->rmlContext, ctx->focusedElementOwner))
            ? ctx->focusedElement
            : nullptr;
    Rml::ElementDocument* prevFocusOwner = prevFocus != nullptr ? ctx->focusedElementOwner : nullptr;
    targetDoc->SetStyleSheetContainer(sheet);
    if (prevFocus != nullptr) {
        prevFocus->Focus();
        ctx->focusedElement = prevFocus;
        ctx->focusedElementOwner = prevFocusOwner;
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::CloseDocument(UiContextHandle context, UiDocumentHandle doc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    Rml::ElementDocument* targetDoc = m_impl->ResolveDocumentHandle(*ctx, doc);
    if (targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "document handle stale or already closed", 3));
    }
    const bool wasActive = (targetDoc == ctx->activeDocument);
    if (targetDoc == ctx->primaryDocument) {
        Unsubscribe(*ctx);
        ctx->primaryDocument = nullptr;
        ctx->primaryDocumentGeneration = 0u;
    }
    targetDoc->Close();
    Rml::ElementDocument* remainingTop = FindTopLiveDocument(ctx->rmlContext, targetDoc);
    if (remainingTop != nullptr) {
        ctx->activeDocument = remainingTop;
        if (wasActive) {
            ctx->modalActive = remainingTop->IsModal();
            if (!ctx->modalActive) {
                ctx->modalBackdropId.Clear();
            }
        }
        m_impl->PruneStaleElementHandles(*ctx, targetDoc);
        if (ctx->focusedElement == nullptr && ctx->rmlContext != nullptr) {
            Rml::Element* rmlFocus = ctx->rmlContext->GetFocusElement();
            if (rmlFocus != nullptr) {
                Rml::ElementDocument* rmlFocusOwner = rmlFocus->GetOwnerDocument();
                if (IsDocumentAliveInContext(ctx->rmlContext, rmlFocusOwner)) {
                    ctx->focusedElement = rmlFocus;
                    ctx->focusedElementOwner = rmlFocusOwner;
                    const Rml::String& id = rmlFocus->GetId();
                    ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
                }
            }
        }
    } else {
        ctx->activeDocument = nullptr;
        ctx->initialLayoutDone = false;
        ctx->inputEnabled = false;
        ctx->modalActive = false;
        ctx->modalBackdropId.Clear();
        m_impl->InvalidateDocumentElementHandles(*ctx);
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

void UiSystem::SetLocaleParticipation(UiContextHandle context, bool enabled, bool retire) noexcept {
    if (auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr) {
        ctx->localeBlocked = !enabled;
        ctx->actionQueueCount = 0;
        ctx->stepDedupCount = 0;
        if (retire) Unsubscribe(*ctx);
    }
}

bool UiSystem::IsInputEnabled(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return false;
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    return ctx != nullptr && !ctx->localeBlocked && ctx->inputEnabled && ctx->activeDocument != nullptr;
}

void UiSystem::BeginFrame() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->atlas.BeginFrame(++m_impl->frameCounter);
    m_impl->updatedContextMask = 0u;
    m_impl->frameSubmitted = false;
}

Result<void> UiSystem::UpdateContext(UiContextHandle context, double advanceSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context closed or invalid", 2));
    }
    if (advanceSeconds > 0.0) {
        m_impl->systemInterface.AdvanceSeconds(advanceSeconds);
    }

    if (ctx->pendingResize) {
        ctx->rmlContext->SetDimensions(Rml::Vector2i(ctx->width, ctx->height));
        ctx->rmlContext->SetDensityIndependentPixelRatio(ctx->dpr);
        ctx->pendingResize = false;
        ctx->dirty = true;
    }

    FinishFields(*ctx, true);
    const double now = m_impl->systemInterface.GetElapsedTime();
    if (!ctx->dirty && ctx->initialLayoutDone && ctx->rmlContext->GetNextUpdateDelay() > now - ctx->lastUpdateTime) {
        return Result<void>::Success();
    }

    const uint32_t ctxBit = 1u << (context.slot - 1u);
    if (m_impl->frameCounter == 0u || m_impl->frameSubmitted || (m_impl->updatedContextMask & ctxBit) != 0u) {
        m_impl->atlas.BeginFrame(++m_impl->frameCounter);
        m_impl->updatedContextMask = 0u;
        m_impl->frameSubmitted = false;
    }
    m_impl->updatedContextMask |= ctxBit;
    const uint64_t layoutVerBefore = ctx->stats.layoutVersion;
    NovaTrackedDocument::SetActiveLayoutCounter(&ctx->stats.layoutCount, &ctx->stats.layoutVersion);
    ctx->lastUpdateTime = now;
    // Execute at most ONE Rml::Context::Update() relayout pass for all batched mutations (UI-03).
    ctx->rmlContext->Update();
    NovaTrackedDocument::SetActiveLayoutCounter(nullptr, nullptr);

    ++ctx->stats.updatePassCount;
    if (ctx->activeDocument != nullptr && ctx->stats.layoutVersion == layoutVerBefore && !ctx->initialLayoutDone) {
        ++ctx->stats.layoutVersion;
    }
    ctx->dirty = false;
    if (ctx->activeDocument != nullptr && !ctx->initialLayoutDone) {
        ctx->initialLayoutDone = true;
        ctx->inputEnabled = true;
    }
    ctx->stats.fontVersionBumps = m_impl->fontEngine.VersionBumpCount();
    ctx->stats.generateStringCalls = m_impl->fontEngine.GenerateStringCallCount();
    return Result<void>::Success();
}

Result<void> UiSystem::RenderContext(UiContextHandle context, render::Graphics2D* overrideGraphics2D) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context closed or invalid", 2));
    }
    m_impl->fontEngine.CheckPageVersions();
    m_impl->renderInterface.BeginContextRender(overrideGraphics2D, ctx->dpr);
    ctx->rmlContext->Render();
    m_impl->renderInterface.EndContextRender();
    if (m_impl->renderInterface.RenderFailed()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UI draw rejected"));
    }
    ctx->stats.fontVersionBumps = m_impl->fontEngine.VersionBumpCount();
    ctx->stats.generateStringCalls = m_impl->fontEngine.GenerateStringCallCount();
    return Result<void>::Success();
}

void UiSystem::NotifyFrameSubmitted(rhi::SubmissionToken token) noexcept {
    NotifyBatchSubmitted(token, true);
}

void UiSystem::NotifyBatchSubmitted(rhi::SubmissionToken token, bool finalBatch,
                                    Span<const rhi::TextureHandle> sampledTextures) noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->renderInterface.NotifyFrameSubmitted(token, finalBatch, sampledTextures);
    if (token.IsValid()) {
        m_impl->frameSubmitted = true;
    }
}

size_t UiSystem::CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept {
    if (!IsInitialized()) {
        return 0u;
    }
    return m_impl->renderInterface.CollectDeferredDeletions(completedToken);
}

Result<void> UiSystem::RebindDevice(rhi::IDevice* newDevice) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    const Result<void> renderRes = m_impl->renderInterface.RebindDevice(newDevice);
    if (renderRes.IsErr()) {
        return renderRes;
    }
    const Result<void> atlasRes = m_impl->atlas.RebindDevice(newDevice);
    if (atlasRes.IsErr()) {
        return atlasRes;
    }
    m_impl->fontEngine.CheckPageVersions();
    return Result<void>::Success();
}

Result<uint32_t> UiSystem::FlushAtlasUploads(rhi::SubmissionToken* outToken) noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->atlas.FlushDirtyUploads(outToken);
}

void UiSystem::SetRasterizer(IGlyphRasterizer* rasterizer) noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->activeRasterizer = rasterizer != nullptr ? rasterizer : &m_impl->desktopRasterizer;
    m_impl->fontEngine.SetRasterizer(m_impl->activeRasterizer);
}

DesktopGlyphRasterizer* UiSystem::GetDesktopRasterizer() noexcept {
    return IsInitialized() ? &m_impl->desktopRasterizer : nullptr;
}

DynamicGlyphAtlas* UiSystem::GetAtlas() noexcept { return IsInitialized() ? &m_impl->atlas : nullptr; }

const DynamicGlyphAtlas* UiSystem::GetAtlas() const noexcept { return IsInitialized() ? &m_impl->atlas : nullptr; }

Result<UiTextMetrics> UiSystem::MeasureText(StringView utf8, int32_t pixelSize, float scale) noexcept {
    if (!IsInitialized()) {
        return Result<UiTextMetrics>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->fontEngine.MeasureDetailed(utf8, pixelSize, scale);
}

void UiSystem::InvalidateCodepointAndBumpFonts(uint32_t codepoint) noexcept {
    if (!IsInitialized()) {
        return;
    }
    (void)m_impl->atlas.InvalidateCodepoint(codepoint);
    m_impl->fontEngine.OnAtlasPageEvicted();
    for (uint32_t i = 0; i < kMaxContexts; ++i) {
        if (m_impl->contexts[i].alive) {
            m_impl->contexts[i].dirty = true;
        }
    }
}

int32_t UiSystem::GetPrimaryFontVersion(int32_t pixelSize) const noexcept {
    if (!IsInitialized()) {
        return 0;
    }
    return m_impl->fontEngine.PrimaryFontVersion(pixelSize);
}

namespace {

struct BindingDefault {
    int32_t integer = 0;
    float real = 0;
    bool boolean = false;
    StringView text{};
};

[[nodiscard]] bool ReadDefault(const UiBinding& binding, const UiProperty& prop, BindingDefault& out) noexcept {
    const auto repr = prop.defaultRepr;
    if (!(prop.flags & (1u << 3)) || prop.typeName != binding.typeName ||
        prop.exactTypeGuid != binding.exactTypeGuid || !ValidFieldText(repr)) return false;
    UiFixedText<128> buffer{};
    buffer.Assign(repr);
    char* end = nullptr;
    switch (binding.target) {
    case UiFieldType::Int32: {
        if (prop.typeName != "Int32" && !(prop.typeName == "Int64" && prop.exactTypeGuid)) return false;
        const auto n = strtoll(buffer.CStr(), &end, 10);
        if (repr.IsEmpty() || *end || n < INT32_MIN || n > INT32_MAX) return false;
        out.integer = static_cast<int32_t>(n);
        return true;
    }
    case UiFieldType::Float32:
        if (prop.typeName != "Float32" && !(prop.typeName == "Float64" && prop.exactTypeGuid)) return false;
        out.real = strtof(buffer.CStr(), &end);
        return !repr.IsEmpty() && !*end && std::isfinite(out.real);
    case UiFieldType::Bool:
        out.boolean = repr == "true";
        return prop.typeName == "Bool" && (out.boolean || repr == "false");
    case UiFieldType::Text:
        out.text = repr;
        return prop.typeName == "String";
    }
    return false;
}

[[nodiscard]] bool ValidBindingName(StringView name) noexcept {
    return !name.IsEmpty() && name.Size() < 64u && ValidFieldText(name);
}

[[nodiscard]] size_t SourceBucket(uint64_t id) noexcept {
    return (id ^ (id >> 32u)) & 255u;
}

template<class Write>
Result<void> QueueBound(UiSystemImpl* impl, UiDocumentHandle doc, uint64_t id, ModelFieldKind kind,
                        Write write) noexcept {
    ContextSlot* ctx = impl ? impl->ResolveContext({doc.contextSlot, doc.contextGeneration}) : nullptr;
    if (!ctx || ctx->localeBlocked || !doc.IsValid() || doc != ctx->subscription || !impl->ResolveDocumentHandle(*ctx, doc)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "expired UI subscription"));
    }
    bool found = false;
    for (auto* f = ctx->sources[SourceBucket(id)]; f; f = f->nextSource) {
        if (f->sourceId != id) continue;
        // Every subscriber was validated against one frozen source type.
        if (f->kind != kind) return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "source type mismatch"));
        write(*f);
        QueueField(*ctx, *f);
        found = true;
    }
    if (!found) return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unbound stable field"));
    return Result<void>::Success();
}

void ReleaseBoundModels(ContextSlot& ctx) noexcept {
    ctx.sources.Fill(nullptr);
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        auto& model = ctx.dataModels[i];
        if (!model.used) continue;
        ctx.rmlContext->RemoveDataModel(Rml::String(model.name.CStr(), model.name.length));
        model.used = false;
        model.fields.Reset();
    }
}

} // namespace

Result<UiDocumentHandle> UiSystem::LoadBoundDocument(
    UiContextHandle context, StringView rml, StringView source, StringView expectedSha, StringView actualSha,
    Span<const UiProperty> properties, Span<const UiBinding> bindings, Span<const UiActionBinding> actions,
    UiBindingError& error) noexcept {
    using Load = Result<UiDocumentHandle>;
    error = {};
    error.document.Assign(source);
    auto reject = [](ErrorCode code, const char* message) { return Load::Failure(MakeUiError(code, message)); };
    if (expectedSha.Size() != 64 || expectedSha != actualSha) {
        return reject(ErrorCode::VersionMismatch, "UI schema digest mismatch");
    }
    for (size_t i = 0; i < expectedSha.Size(); ++i) {
        char c = expectedSha[i];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) {
            return reject(ErrorCode::VersionMismatch, "invalid schema digest");
        }
    }
    auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr;
    if (!ctx) return reject(ErrorCode::InvalidHandle, "invalid binding context");
    // Validate the entire declaration before touching a model or closing a document.
    Array<BindingDefault> defaults(m_impl->allocator);
    if (bindings.Size() > kMaxFieldsPerModel * kMaxDataModelsPerContext ||
        actions.Size() > kMaxActionsPerModel * kMaxDataModelsPerContext || !defaults.Reserve(bindings.Size())) {
        return reject(ErrorCode::OutOfCapacity, "binding table too large");
    }
    for (size_t i = 0; i < bindings.Size(); ++i) {
        const auto& b = bindings[i];
        error.id = b.id;
        error.field.Assign(b.variable);
        if (!b.id || !ValidBindingName(b.model) || !ValidBindingName(b.variable)) {
            return reject(ErrorCode::InvalidArgument, "invalid model variable");
        }
        for (size_t j = 0; j < i; ++j) {
            if (bindings[j].model == b.model && bindings[j].variable == b.variable) {
                return reject(ErrorCode::DuplicateKey, "multiple writers for UI variable");
            }
        }
        const UiProperty* found = nullptr;
        for (size_t p = 0; p < properties.Size(); ++p) {
            if (properties[p].id != b.id) continue;
            if (found) return reject(ErrorCode::DuplicateKey, "ambiguous source field");
            found = &properties[p];
        }
        if (!found) return reject(ErrorCode::NotFound, "missing source field");
        BindingDefault value;
        if (!ReadDefault(b, *found, value) || !defaults.TryPushBack(value)) {
            return reject(ErrorCode::IncompatibleContent, "unobservable field or incompatible type/default");
        }
    }
    for (size_t i = 0; i < actions.Size(); ++i) {
        const auto& a = actions[i];
        error.id = a.actionId;
        error.field.Assign(a.callback);
        if (!a.actionId || !ValidBindingName(a.model) || !ValidBindingName(a.callback)) {
            return reject(ErrorCode::InvalidArgument, "invalid UI action");
        }
        for (size_t j = 0; j < i; ++j) {
            if (actions[j].actionId == a.actionId ||
                (actions[j].model == a.model && actions[j].callback == a.callback)) {
                return reject(ErrorCode::DuplicateKey, "duplicate UI action");
            }
        }
        for (size_t j = 0; j < bindings.Size(); ++j) {
            if (bindings[j].model == a.model && bindings[j].variable == a.callback) {
                return reject(ErrorCode::DuplicateKey, "action conflicts with UI variable");
            }
        }
    }
    if (ctx->rmlContext->GetNumDocuments()) return reject(ErrorCode::InvalidState, "use isolated candidate context");
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        if (ctx->dataModels[i].used && !ctx->dataModels[i].declared) {
            return reject(ErrorCode::InvalidState, "candidate context has explicit models");
        }
    }
    // A closed document can leave its detached Rml model until the next load.
    // Drain deferred document destruction before reusing any bound field address.
    if (ctx->dataModels[0].used) {
        FinishFields(*ctx, false);
        ctx->rmlContext->Update();
        ReleaseBoundModels(*ctx);
    }

    for (size_t i = 0; i < bindings.Size() + actions.Size(); ++i) {
        const auto* b = i < bindings.Size() ? &bindings[i] : nullptr;
        const auto* a = b ? nullptr : &actions[i - bindings.Size()];
        const auto name = b ? b->model : a->model;
        error.field.Assign(b ? b->variable : a->callback);
        error.id = b ? b->id : a->actionId;
        auto result = m_impl->FindDataModel(*ctx, name) ? Result<void>::Success() : CreateDataModel(context, name);
        if (result.IsOk() && b) {
            const auto& v = defaults.Data()[i];
            switch (b->target) {
            case UiFieldType::Int32: result = RegisterFieldInt32(context, name, b->variable, v.integer); break;
            case UiFieldType::Bool: result = RegisterFieldBool(context, name, b->variable, v.boolean); break;
            case UiFieldType::Text: result = RegisterFieldText(context, name, b->variable, v.text); break;
            case UiFieldType::Float32: result = RegisterFieldFloat32(context, name, b->variable, v.real); break;
            }
            if (result.IsOk()) {
                auto& model = *m_impl->FindDataModel(*ctx, name);
                model.declared = true;
                auto& f = model.fields.Data()[model.fieldCount - 1];
                auto& head = ctx->sources[SourceBucket(b->id)];
                f.sourceId = b->id;
                f.nextSource = head;
                head = &f;
            }
        } else if (result.IsOk()) {
            m_impl->FindDataModel(*ctx, name)->declared = true;
            result = BindActionCallback(context, name, a->callback, a->actionId);
        }
        if (result.IsErr()) {
            ReleaseBoundModels(*ctx);
            return Load::Failure(result.GetError());
        }
    }
    const auto warnings = m_impl->systemInterface.WarningCount();
    auto loaded = LoadDocumentFromMemory(context, rml, source);
    if (!loaded || m_impl->systemInterface.WarningCount() != warnings) {
        if (loaded) (void)CloseDocument(context, loaded.Value());
        ctx->rmlContext->Update();
        ReleaseBoundModels(*ctx);
        return loaded ? reject(ErrorCode::CompileFailed, "RML binding warning") : loaded;
    }
    ctx->subscription = loaded.Value();
    error = {};
    return loaded;
}

void UiSystem::DiscardPendingFields(UiContextHandle context) noexcept {
    if (auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr) FinishFields(*ctx, false);
}

Result<void> UiSystem::SetBoundText(UiDocumentHandle doc, uint64_t id, StringView value) noexcept {
    if (!ValidFieldText(value)) return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid UI text"));
    return QueueBound(m_impl, doc, id, ModelFieldKind::Text, [value](auto& f) { f.pendingText.Assign(value); });
}

Result<void> UiSystem::SetBoundInt32(UiDocumentHandle doc, uint64_t id, int32_t value) noexcept {
    return QueueBound(m_impl, doc, id, ModelFieldKind::Int32, [value](auto& f) { f.pendingInt = value; });
}

Result<void> UiSystem::SetBoundFloat32(UiDocumentHandle doc, uint64_t id, float value) noexcept {
    return QueueBound(m_impl, doc, id, ModelFieldKind::Float32, [value](auto& f) { f.pendingFloat = value; });
}

Result<void> UiSystem::SetBoundBool(UiDocumentHandle doc, uint64_t id, bool value) noexcept {
    return QueueBound(m_impl, doc, id, ModelFieldKind::Bool, [value](auto& f) { f.pendingBool = value; });
}

Result<void> UiSystem::CreateDataModel(UiContextHandle context, StringView modelName) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (modelName.IsEmpty() || modelName.Size() >= 64u) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "empty data model name", 3));
    }
    if (m_impl->FindDataModel(*ctx, modelName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "data model already exists", 4));
    }
    uint32_t freeIdx = kMaxDataModelsPerContext;
    for (uint32_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        if (!ctx->dataModels[i].used) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx >= kMaxDataModelsPerContext) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max data models reached", 5));
    }

    DataModelSlot& slot = ctx->dataModels[freeIdx];
    slot.fields = Array<ModelFieldSlot>(m_impl->allocator);
    if (!slot.fields.Reserve(kMaxFieldsPerModel)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "model storage unavailable"));
    }
    Rml::DataModelConstructor ctor = ctx->rmlContext->CreateDataModel(Rml::String(modelName.Data(), modelName.Size()));
    if (!ctor) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml CreateDataModel failed", 6));
    }

    slot.used = true;
    slot.name.Assign(modelName);
    slot.constructor = ctor;
    slot.byName.Fill(nullptr);
    slot.declared = false;
    slot.handle = ctor.GetModelHandle();
    slot.fieldCount = 0u;
    slot.actionCount = 0u;
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                          int32_t initialValue) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || m_impl->FindModelField(*model, fieldName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "field empty or already registered", 4));
    }
    if (model->fieldCount >= kMaxFieldsPerModel || !model->fields.TryEmplaceBack()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max fields reached", 5));
    }
    const uint32_t fIdx = model->fieldCount++;
    ModelFieldSlot& f = model->fields.Data()[fIdx];
    f.owner = model;
    f.used = true;
    f.name.Assign(fieldName);
    f.kind = ModelFieldKind::Int32;
    f.intValue = initialValue;

    ModelFieldSlot* fieldPtr = &f;
    const bool bound = model->constructor.BindFunc(
        Rml::String(fieldName.Data(), fieldName.Size()),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->intValue; },
        [fieldPtr](const Rml::Variant& in) { if (fieldPtr->sourceId == 0) fieldPtr->intValue = in.Get<int32_t>(); });
    if (!bound) {
        model->fields.PopBack();
        --model->fieldCount;
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Int32 failed", 6));
    }
    auto& head = model->byName[HashStringView32(fieldName) & 255u];
    f.nextName = head;
    head = &f;
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                            float initialValue) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || m_impl->FindModelField(*model, fieldName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "field empty or already registered", 4));
    }
    if (model->fieldCount >= kMaxFieldsPerModel || !model->fields.TryEmplaceBack()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max fields reached", 5));
    }
    const uint32_t fIdx = model->fieldCount++;
    ModelFieldSlot& f = model->fields.Data()[fIdx];
    f.owner = model;
    f.used = true;
    f.name.Assign(fieldName);
    f.kind = ModelFieldKind::Float32;
    f.floatValue = initialValue;

    ModelFieldSlot* fieldPtr = &f;
    const bool bound = model->constructor.BindFunc(
        Rml::String(fieldName.Data(), fieldName.Size()),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->floatValue; },
        [fieldPtr](const Rml::Variant& in) { if (fieldPtr->sourceId == 0) fieldPtr->floatValue = in.Get<float>(); });
    if (!bound) {
        model->fields.PopBack();
        --model->fieldCount;
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Float32 failed", 6));
    }
    auto& head = model->byName[HashStringView32(fieldName) & 255u];
    f.nextName = head;
    head = &f;
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                         bool initialValue) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || m_impl->FindModelField(*model, fieldName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "field empty or already registered", 4));
    }
    if (model->fieldCount >= kMaxFieldsPerModel || !model->fields.TryEmplaceBack()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max fields reached", 5));
    }
    const uint32_t fIdx = model->fieldCount++;
    ModelFieldSlot& f = model->fields.Data()[fIdx];
    f.owner = model;
    f.used = true;
    f.name.Assign(fieldName);
    f.kind = ModelFieldKind::Bool;
    f.boolValue = initialValue;

    ModelFieldSlot* fieldPtr = &f;
    const bool bound = model->constructor.BindFunc(
        Rml::String(fieldName.Data(), fieldName.Size()),
        [fieldPtr](Rml::Variant& out) { out = fieldPtr->boolValue; },
        [fieldPtr](const Rml::Variant& in) { if (fieldPtr->sourceId == 0) fieldPtr->boolValue = in.Get<bool>(); });
    if (!bound) {
        model->fields.PopBack();
        --model->fieldCount;
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Bool failed", 6));
    }
    auto& head = model->byName[HashStringView32(fieldName) & 255u];
    f.nextName = head;
    head = &f;
    return Result<void>::Success();
}

Result<void> UiSystem::RegisterFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                         StringView initialValue) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || m_impl->FindModelField(*model, fieldName) != nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::AlreadyExists, "field empty or already registered", 4));
    }
    if (!ValidFieldText(initialValue)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid model text or capacity"));
    }
    if (model->fieldCount >= kMaxFieldsPerModel || !model->fields.TryEmplaceBack()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max fields reached", 5));
    }
    const uint32_t fIdx = model->fieldCount++;
    ModelFieldSlot& f = model->fields.Data()[fIdx];
    f.owner = model;
    f.used = true;
    f.name.Assign(fieldName);
    f.kind = ModelFieldKind::Text;
    f.textValue.Assign(initialValue);

    ModelFieldSlot* fieldPtr = &f;
    const bool bound = model->constructor.BindFunc(
        Rml::String(fieldName.Data(), fieldName.Size()),
        [fieldPtr](Rml::Variant& out) {
            out = Rml::String(fieldPtr->textValue.CStr(), fieldPtr->textValue.length);
        },
        [fieldPtr](const Rml::Variant& in) {
            const Rml::String s = in.Get<Rml::String>();
            const StringView text(s.c_str(), s.size());
            if (fieldPtr->sourceId == 0 && ValidFieldText(text)) fieldPtr->textValue.Assign(text);
        });
    if (!bound) {
        model->fields.PopBack();
        --model->fieldCount;
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindFunc Text failed", 6));
    }
    auto& head = model->byName[HashStringView32(fieldName) & 255u];
    f.nextName = head;
    head = &f;
    return Result<void>::Success();
}

Result<void> UiSystem::BindActionCallback(UiContextHandle context, StringView modelName, StringView callbackName,
                                          uint32_t actionId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    if (callbackName.IsEmpty() || callbackName.Size() >= 64u || model->actionCount >= kMaxActionsPerModel) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid callback name or limit", 4));
    }
    UiFixedText<64> nameCopy{};
    nameCopy.Assign(callbackName);
    UiSystemImpl* impl = m_impl;
    const bool bound = model->constructor.BindEventCallback(
        Rml::String(callbackName.Data(), callbackName.Size()),
        [impl, context, actionId, nameCopy, declared = model->declared](Rml::DataModelHandle /*handle*/, Rml::Event& event,
                                            const Rml::VariantList& args) {
            ContextSlot* liveCtx = impl->ResolveContext(context);
            if (liveCtx == nullptr || liveCtx->localeBlocked || liveCtx->activeDocument == nullptr ||
                (declared && (!liveCtx->subscription.IsValid() || event.GetTargetElement() == nullptr ||
                              event.GetTargetElement()->GetOwnerDocument() != liveCtx->primaryDocument))) {
                ++impl->globalLateEventsIgnored;
                return;
            }
            impl->PushActionEvent(*liveCtx, actionId, nameCopy.View(), event, args);
        });
    if (!bound) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml BindEventCallback failed", 5));
    }
    ++model->actionCount;
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldInt32(UiContextHandle context, StringView modelName, StringView fieldName,
                                     int32_t value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    ModelFieldSlot* field = m_impl->FindModelField(*model, fieldName);
    if (field == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unregistered field rejected", 4));
    }
    if (field->kind != ModelFieldKind::Int32) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "field type mismatch (Int32)", 5));
    }
    if (field->sourceId != 0) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "use document subscription"));
    }
    field->pendingInt = value;
    QueueField(*ctx, *field);
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldFloat32(UiContextHandle context, StringView modelName, StringView fieldName,
                                       float value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    ModelFieldSlot* field = m_impl->FindModelField(*model, fieldName);
    if (field == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unregistered field rejected", 4));
    }
    if (field->kind != ModelFieldKind::Float32) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "field type mismatch (Float32)", 5));
    }
    if (field->sourceId != 0) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "use document subscription"));
    }
    field->pendingFloat = value;
    QueueField(*ctx, *field);
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldBool(UiContextHandle context, StringView modelName, StringView fieldName,
                                    bool value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    ModelFieldSlot* field = m_impl->FindModelField(*model, fieldName);
    if (field == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unregistered field rejected", 4));
    }
    if (field->kind != ModelFieldKind::Bool) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "field type mismatch (Bool)", 5));
    }
    if (field->sourceId != 0) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "use document subscription"));
    }
    field->pendingBool = value;
    QueueField(*ctx, *field);
    return Result<void>::Success();
}

Result<void> UiSystem::SetFieldText(UiContextHandle context, StringView modelName, StringView fieldName,
                                    StringView value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    DataModelSlot* model = m_impl->FindDataModel(*ctx, modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "data model not found", 3));
    }
    ModelFieldSlot* field = m_impl->FindModelField(*model, fieldName);
    if (field == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::NotFound, "unregistered field rejected", 4));
    }
    if (field->kind != ModelFieldKind::Text) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "field type mismatch (Text)", 5));
    }
    if (!ValidFieldText(value)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid model text or capacity"));
    }
    if (field->sourceId != 0) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "use document subscription"));
    }
    field->pendingText.Assign(value);
    QueueField(*ctx, *field);
    return Result<void>::Success();
}

Result<void> UiSystem::SetDispatchContext(UiContextHandle context, uint64_t worldKey, uint64_t targetTick,
                                          uint64_t entityRef) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (ctx->worldKey != worldKey || ctx->entityRef != entityRef) {
        Unsubscribe(*ctx);
        ctx->actionQueueCount = 0;
        ctx->stepDedupCount = 0;
    }
    ctx->worldKey = worldKey;
    ctx->targetTick = targetTick;
    ctx->entityRef = entityRef;
    return Result<void>::Success();
}

Result<void> UiSystem::BeginStep(UiContextHandle context, uint64_t targetTick) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    ctx->targetTick = targetTick;
    ctx->stepDedupCount = 0u;
    return Result<void>::Success();
}

Span<const UiActionEvent> UiSystem::PendingActionEvents(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return Span<const UiActionEvent>{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        return Span<const UiActionEvent>{};
    }
    return Span<const UiActionEvent>(ctx->actionQueue.Data(), ctx->actionQueueCount);
}

size_t UiSystem::DrainActionEvents(UiContextHandle context, Span<UiActionEvent> outEvents) noexcept {
    if (!IsInitialized()) {
        return 0u;
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->actionQueueCount == 0u) {
        return 0u;
    }
    const size_t count =
        outEvents.Size() < ctx->actionQueueCount ? outEvents.Size() : static_cast<size_t>(ctx->actionQueueCount);
    for (size_t i = 0; i < count; ++i) {
        outEvents[i] = ctx->actionQueue[i];
    }
    const uint32_t remaining = ctx->actionQueueCount - static_cast<uint32_t>(count);
    for (uint32_t i = 0; i < remaining; ++i) {
        ctx->actionQueue[i] = ctx->actionQueue[i + count];
    }
    ctx->actionQueueCount = remaining;
    return count;
}

Result<UiElementHandle> UiSystem::FindElementById(UiContextHandle context, UiDocumentHandle doc,
                                                  StringView elementId) noexcept {
    if (!IsInitialized()) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<UiElementHandle>::Failure(
            MakeUiError(ErrorCode::StaleLease, "document handle is stale or closed", 2));
    }
    Rml::Element* el = targetDoc->GetElementById(Rml::String(elementId.Data(), elementId.Size()));
    if (el == nullptr) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::NotFound, "element id not found", 3));
    }
    const UiElementHandle h = m_impl->RegisterElementHandle(*ctx, context.slot, el);
    if (!h.IsValid()) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "element handle table full", 4));
    }
    return Result<UiElementHandle>::Success(h);
}

Result<void> UiSystem::SetElementText(UiElementHandle element, StringView utf8Text) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    el->SetInnerRML(Rml::String(utf8Text.Data(), utf8Text.Size()));
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::GetElementText(UiElementHandle element, UiFixedText<256>& outText) const noexcept {
    outText.Clear();
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    Rml::Element* el = m_impl->ResolveElementHandle(element);
    if (el == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    ExtractElementPlainText(el, outText);
    return Result<void>::Success();
}

Result<void> UiSystem::SetElementClass(UiElementHandle element, StringView className, bool active) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    el->SetClass(Rml::String(className.Data(), className.Size()), active);
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::SetElementVisible(UiElementHandle element, bool visible) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    el->SetProperty("display", visible ? "block" : "none");
    ctx->dirty = true;
    return Result<void>::Success();
}

bool UiSystem::IsHitTarget(UiElementHandle element) const noexcept {
    ContextSlot* ctx = nullptr;
    auto* el = m_impl ? m_impl->ResolveElementHandle(element, &ctx) : nullptr;
    if (!el || ctx->pendingResize || !ctx->inputEnabled || !IsElementVisibleChain(el)) return false;
    const auto r = ReadElementBorderRect(el);
    if (r.IsEmpty()) return false;
    auto* hit = ctx->rmlContext->GetElementAtPoint(Rml::Vector2f(static_cast<float>(r.CenterX()), static_cast<float>(r.CenterY())));
    for (; hit; hit = hit->GetParentNode()) {
        if (hit == el) return true;
    }
    return false;
}

Result<UiRectI> UiSystem::GetElementRect(UiElementHandle element) const noexcept {
    if (!IsInitialized()) {
        return Result<UiRectI>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    Rml::Element* el = m_impl->ResolveElementHandle(element);
    if (el == nullptr) {
        return Result<UiRectI>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    return Result<UiRectI>::Success(ReadElementBorderRect(el));
}

Result<void> UiSystem::CaptureDomSnapshot(UiContextHandle context, UiDocumentHandle doc, AllocatorContext allocator,
                                          UiDomSnapshot& outSnapshot) const noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid snapshot allocator", 2));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "document handle is stale or closed", 3));
    }

    outSnapshot.layoutVersion = ctx->stats.layoutVersion;
    outSnapshot.viewportWidth = ctx->width;
    outSnapshot.viewportHeight = ctx->height;
    outSnapshot.dpr = ctx->dpr;
    outSnapshot.nodes = Array<UiDomNodeSnapshot>(allocator);
    outSnapshot.visibleCount = 0u;
    outSnapshot.hiddenCount = 0u;
    outSnapshot.overflowCount = 0u;
    if (!outSnapshot.nodes.Reserve(64u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM snapshot reserve failed", 4));
    }

    // Iterative DFS using Nova Array stack (zero recursion overflow risk, zero STL).
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(64u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM traverse stack OOM", 5));
    }
    (void)stack.TryPushBack(targetDoc);

    while (!stack.IsEmpty()) {
        Rml::Element* el = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (el == nullptr) {
            continue;
        }
        const Rml::String& tagName = el->GetTagName();
        if (tagName == "#text") {
            continue;
        }

        UiDomNodeSnapshot node{};
        const Rml::String& idStr = el->GetId();
        node.id.Assign(StringView(idStr.c_str(), idStr.size()));
        node.tag.Assign(StringView(tagName.c_str(), tagName.size()));
        ExtractElementPlainText(el, node.text);
        node.hitRect = ReadElementBorderRect(el);

        const bool visChain = IsElementVisibleChain(el);
        node.zeroSize = node.hitRect.IsEmpty();
        node.visible = visChain && !node.zeroSize;
        node.overflowsViewport = node.visible &&
                                 (node.hitRect.x < 0 || node.hitRect.y < 0 ||
                                  (node.hitRect.x + node.hitRect.width) > ctx->width ||
                                  (node.hitRect.y + node.hitRect.height) > ctx->height);

        const bool hasClickAttr = el->HasAttribute("data-event-click") || tagName == "button" || tagName == "input";
        node.clickable = node.visible && hasClickAttr;
        node.handle = m_impl->RegisterElementHandle(*ctx, context.slot, el);

        if (node.visible) {
            ++outSnapshot.visibleCount;
        } else {
            ++outSnapshot.hiddenCount;
        }
        if (node.overflowsViewport) {
            ++outSnapshot.overflowCount;
        }

        if (outSnapshot.nodes.Size() >= outSnapshot.nodes.Capacity()) {
            if (!outSnapshot.nodes.Reserve(outSnapshot.nodes.Capacity() * 2u + 32u)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM snapshot grow failed", 6));
            }
        }
        (void)outSnapshot.nodes.TryPushBack(node);

        const int childCount = el->GetNumChildren(false);
        for (int i = childCount - 1; i >= 0; --i) {
            Rml::Element* child = el->GetChild(i);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    (void)stack.Reserve(stack.Capacity() * 2u + 32u);
                }
                (void)stack.TryPushBack(child);
            }
        }
    }

    return Result<void>::Success();
}

Result<bool> UiSystem::ProcessPointerMove(UiContextHandle context, int32_t x, int32_t y,
                                          uint64_t /*sequence*/) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    const bool notConsumed = ctx->rmlContext->ProcessMouseMove(x, y, 0);
    ctx->dirty = true;
    return Result<bool>::Success(!notConsumed || ctx->modalActive);
}

Result<bool> UiSystem::ProcessPointerClick(UiContextHandle context, int32_t x, int32_t y, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }

    // Check hit element visibility: hidden elements (display:none / visibility:hidden) MUST NEVER accept clicks!
    Rml::Element* hitEl = ctx->rmlContext->GetElementAtPoint(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y)));
    if (hitEl != nullptr && !IsElementVisibleChain(hitEl)) {
        ++ctx->stats.hiddenClickRejections;
        if (ctx->modalActive) {
            ++ctx->stats.modalBlockedClicks;
            return Result<bool>::Success(true);
        }
        return Result<bool>::Success(false);
    }

    // Detect if any hidden element's rect overlaps this point when RmlUi skipped it (diagnostic counter).
    if (hitEl == nullptr || hitEl == ctx->activeDocument) {
        Array<Rml::Element*> scan(m_impl->allocator);
        if (scan.Reserve(32u)) {
            (void)scan.TryPushBack(ctx->activeDocument);
            while (!scan.IsEmpty()) {
                Rml::Element* e = scan.Data()[scan.Size() - 1u];
                scan.PopBack();
                if (e != ctx->activeDocument && !IsElementVisibleChain(e)) {
                    const UiRectI r = ReadElementBorderRect(e);
                    if (r.Contains(x, y)) {
                        ++ctx->stats.hiddenClickRejections;
                        break;
                    }
                }
                const int n = e->GetNumChildren(false);
                for (int i = 0; i < n; ++i) {
                    Rml::Element* c = e->GetChild(i);
                    if (c != nullptr && c->GetTagName() != "#text") {
                        if (scan.Size() >= scan.Capacity()) {
                            (void)scan.Reserve(scan.Capacity() * 2u + 16u);
                        }
                        (void)scan.TryPushBack(c);
                    }
                }
            }
        }
    }

    const bool uiHitElement = (hitEl != nullptr && hitEl != ctx->activeDocument && IsElementVisibleChain(hitEl));
    if (uiHitElement) {
        ctx->rmlContext->ProcessMouseMove(x, y, 0);
        (void)ctx->rmlContext->ProcessMouseButtonDown(0, 0);
        (void)ctx->rmlContext->ProcessMouseButtonUp(0, 0);
        ctx->dirty = true;
    }

    if (ctx->modalActive) {
        if (!uiHitElement ||
            (!ctx->modalBackdropId.IsEmpty() && hitEl != nullptr &&
             StringView(hitEl->GetId().c_str(), hitEl->GetId().size()) == ctx->modalBackdropId.View())) {
            ++ctx->stats.modalBlockedClicks;
        }
        // Modal backdrop ALWAYS blocks click-through to gameplay (HUD-02).
        return Result<bool>::Success(true);
    }

    return Result<bool>::Success(uiHitElement);
}

Result<void> UiSystem::SetModalActive(UiContextHandle context, bool modalActive,
                                      StringView backdropElementId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (ctx->modalActive != modalActive) {
        // Transitioning modal state requires held keys to be released before generating a new edge (HUD-02).
        ctx->keyCapture.SuppressHeldKeysUntilRelease();
    }
    ctx->modalActive = modalActive;
    ctx->modalBackdropId.Assign(backdropElementId);
    return Result<void>::Success();
}

Result<bool> UiSystem::ProcessKeyEvent(UiContextHandle context, uint32_t keyCode, bool pressed,
                                       uint64_t /*sequence*/) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    const bool newGameplayEdge = ctx->keyCapture.OnKeyEvent(keyCode, pressed, ctx->modalActive);
    return Result<bool>::Success(newGameplayEdge);
}

bool UiSystem::ConsumeGameplayKeyEdge(UiContextHandle context, uint32_t keyCode) noexcept {
    if (!IsInitialized()) {
        return false;
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return false;
    }
    return ctx->keyCapture.ConsumePendingEdge(keyCode);
}

Result<void> UiSystem::FocusElement(UiElementHandle element) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    el->Focus();
    ctx->focusedElement = el;
    ctx->focusedElementOwner = el->GetOwnerDocument();
    const Rml::String& id = el->GetId();
    ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
    ExtractElementPlainText(el, ctx->ime.committedValue);
    ctx->ime.caretPos = static_cast<int32_t>(ctx->ime.committedValue.length);
    return Result<void>::Success();
}

Result<void> UiSystem::ImeSetComposition(UiContextHandle context, StringView preeditUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->focusedElement == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "no focused element for IME", 3));
    }
    // Strictly separate preedit text from committed input value (FONT-06)!
    ctx->ime.composing = !preeditUtf8.IsEmpty();
    ctx->ime.preeditText.Assign(preeditUtf8);
    ctx->focusedElement->SetAttribute("data-ime-preedit", Rml::String(preeditUtf8.Data(), preeditUtf8.Size()));
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::ImeCommitComposition(UiContextHandle context, StringView commitUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->focusedElement == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "no focused element for IME", 3));
    }
    ctx->ime.composing = false;
    ctx->ime.preeditText.Clear();
    ctx->ime.committedValue.Append(commitUtf8);
    ctx->ime.caretPos = static_cast<int32_t>(ctx->ime.committedValue.length);
    ctx->focusedElement->SetAttribute("data-ime-preedit", "");
    const Rml::String committed(ctx->ime.committedValue.CStr(), ctx->ime.committedValue.length);
    ctx->focusedElement->SetAttribute("value", committed);
    if (ctx->focusedElement->GetTagName() != "input") {
        ctx->focusedElement->SetInnerRML(committed);
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::ImeCancelComposition(UiContextHandle context) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    ctx->ime.composing = false;
    ctx->ime.preeditText.Clear();
    if (ctx->focusedElement != nullptr) {
        ctx->focusedElement->SetAttribute("data-ime-preedit", "");
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

UiImeState UiSystem::GetImeState(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return UiImeState{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    return ctx != nullptr ? ctx->ime : UiImeState{};
}

UiRenderStats UiSystem::GetRenderStats() const noexcept {
    if (!IsInitialized()) {
        return UiRenderStats{};
    }
    return m_impl->renderInterface.GetStats();
}

Span<const UiDrawRecord> UiSystem::LastFrameDraws() const noexcept {
    if (!IsInitialized()) {
        return Span<const UiDrawRecord>{};
    }
    return m_impl->renderInterface.LastFrameDraws();
}

UiContextStats UiSystem::GetContextStats(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return UiContextStats{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        UiContextStats st{};
        st.lateEventsIgnored = m_impl->globalLateEventsIgnored;
        return st;
    }
    UiContextStats st = ctx->stats;
    st.fontVersionBumps = m_impl->fontEngine.VersionBumpCount();
    st.generateStringCalls = m_impl->fontEngine.GenerateStringCallCount();
    return st;
}

Result<bool> UiSystem::TestInvalidIndexRejection() noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return Result<bool>::Success(m_impl->renderInterface.RunInvalidIndexSelfTest());
}

Result<UiStaleTextureTestResult> UiSystem::TestStaleTextureRejection() noexcept {
    if (!IsInitialized()) {
        return Result<UiStaleTextureTestResult>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return Result<UiStaleTextureTestResult>::Success(m_impl->renderInterface.RunStaleTextureSelfTest());
}

// ---- UiWindowStackBridge internal accessors ----

AllocatorContext UiWindowStackBridge::GetAllocator(const UiSystem& ui) noexcept {
    return ui.IsInitialized() ? ui.m_impl->allocator : AllocatorContext{};
}

Rml::Context* UiWindowStackBridge::GetRmlContext(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return nullptr;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    return ctx != nullptr ? ctx->rmlContext : nullptr;
}

const Rml::Context* UiWindowStackBridge::GetRmlContextConst(const UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return nullptr;
    }
    const ContextSlot* ctx = ui.m_impl->ResolveContextConst(context);
    return ctx != nullptr ? ctx->rmlContext : nullptr;
}

const String* UiWindowStackBridge::ReadVirtualFile(UiSystem& ui, UiContextHandle context, StringView path,
                                                   bool* outFailed) noexcept {
    if (!ui.IsInitialized()) {
        if (outFailed != nullptr) {
            *outFailed = true;
        }
        return nullptr;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    const String* content = ui.m_impl->fileInterface.TryReadFile(path, outFailed);
    if ((content == nullptr || (outFailed != nullptr && *outFailed)) && ctx != nullptr) {
        ++ctx->stats.fileLoadFailures;
    }
    return content;
}

Result<void> UiWindowStackBridge::ValidateRmlStylesheets(UiSystem& ui, UiContextHandle context,
                                                         StringView rmlUtf8) noexcept {
    if (!ui.IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    return ui.m_impl->ValidateRmlStylesheets(rmlUtf8, *ctx);
}

bool UiWindowStackBridge::ValidateRcssSyntax(StringView rcss) noexcept {
    return ::nova::ui::ValidateRcssSyntax(rcss);
}

uint64_t UiWindowStackBridge::GetSystemErrorCount(const UiSystem& ui) noexcept {
    return ui.IsInitialized() ? ui.m_impl->systemInterface.ErrorCount() : 0u;
}

void UiWindowStackBridge::RecordMalformedStyleRejection(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.malformedStyleRejections;
    }
}

void UiWindowStackBridge::RecordFileLoadFailure(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.fileLoadFailures;
    }
}

void UiWindowStackBridge::RecordModalBlockedClick(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.modalBlockedClicks;
    }
}

void UiWindowStackBridge::RecordHiddenClickRejection(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.hiddenClickRejections;
    }
}

void UiWindowStackBridge::SyncContextState(UiSystem& ui, UiContextHandle context, Rml::ElementDocument* topDocument,
                                           bool modalBarrierActive, StringView modalBackdropId,
                                           Rml::Element* focusedElement, bool markDirty, bool enableInput) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return;
    }
    ui.m_impl->PruneStaleElementHandles(*ctx);
    Rml::ElementDocument* effectiveTop =
        (topDocument != nullptr && IsDocumentAliveInContext(ctx->rmlContext, topDocument)) ? topDocument : nullptr;
    if (effectiveTop == nullptr) {
        effectiveTop = FindTopLiveDocument(ctx->rmlContext);
    }
    ctx->activeDocument = effectiveTop;
    ctx->modalActive = modalBarrierActive;
    ctx->modalBackdropId.Assign(modalBackdropId);
    Rml::Element* effectiveFocus = nullptr;
    Rml::ElementDocument* effectiveFocusOwner = nullptr;
    if (focusedElement != nullptr) {
        Rml::ElementDocument* fOwner = focusedElement->GetOwnerDocument();
        if (IsDocumentAliveInContext(ctx->rmlContext, fOwner)) {
            effectiveFocus = focusedElement;
            effectiveFocusOwner = fOwner;
        }
    } else if (effectiveTop != nullptr && ctx->rmlContext != nullptr) {
        Rml::Element* rmlFocus = ctx->rmlContext->GetFocusElement();
        if (rmlFocus != nullptr) {
            Rml::ElementDocument* fOwner = rmlFocus->GetOwnerDocument();
            if (IsDocumentAliveInContext(ctx->rmlContext, fOwner)) {
                effectiveFocus = rmlFocus;
                effectiveFocusOwner = fOwner;
            }
        }
    }
    ctx->focusedElement = effectiveFocus;
    ctx->focusedElementOwner = effectiveFocusOwner;
    if (effectiveFocus != nullptr) {
        const Rml::String& id = effectiveFocus->GetId();
        ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
    } else {
        ctx->ime.focusedElementId.Clear();
        ctx->ime.composing = false;
        ctx->ime.preeditText.Clear();
    }
    if (effectiveTop == nullptr) {
        ctx->initialLayoutDone = false;
        ctx->inputEnabled = false;
    } else if (enableInput) {
        ctx->initialLayoutDone = true;
        ctx->inputEnabled = true;
    }
    if (markDirty) {
        ctx->dirty = true;
    }
}

void UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ctx->keyCapture.SuppressHeldKeysUntilRelease();
    }
}

bool UiWindowStackBridge::ProcessKeyCapture(UiSystem& ui, UiContextHandle context, uint32_t keyCode, bool pressed,
                                            bool modalBarrierActive) noexcept {
    if (!ui.IsInitialized()) {
        return false;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return false;
    }
    return ctx->keyCapture.OnKeyEvent(keyCode, pressed, modalBarrierActive);
}

void UiWindowStackBridge::SetNextSourceSequence(UiSystem& ui, UiContextHandle context, uint64_t sequence) noexcept {
    if (!ui.IsInitialized() || sequence == 0u) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ctx->nextSourceSequence = sequence;
    }
}

bool UiWindowStackBridge::GetContextViewport(const UiSystem& ui, UiContextHandle context, int32_t& outWidth,
                                             int32_t& outHeight, float& outDpr, uint64_t& outLayoutVersion) noexcept {
    if (!ui.IsInitialized()) {
        return false;
    }
    const ContextSlot* ctx = ui.m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        return false;
    }
    outWidth = ctx->width;
    outHeight = ctx->height;
    outDpr = ctx->dpr;
    outLayoutVersion = ctx->stats.layoutVersion;
    return true;
}

void UiWindowStackBridge::FlushContextUpdate(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->rmlContext == nullptr) {
        return;
    }
    FinishFields(*ctx, true);
    NovaTrackedDocument::SetActiveLayoutCounter(&ctx->stats.layoutCount, &ctx->stats.layoutVersion);
    ctx->rmlContext->Update();
    NovaTrackedDocument::SetActiveLayoutCounter(nullptr, nullptr);
    ++ctx->stats.updatePassCount;
    ctx->dirty = false;
    ctx->stats.fontVersionBumps = ui.m_impl->fontEngine.VersionBumpCount();
    ctx->stats.generateStringCalls = ui.m_impl->fontEngine.GenerateStringCallCount();
}

UiElementHandle UiWindowStackBridge::RegisterElementHandle(UiSystem& ui, UiContextHandle context,
                                                           Rml::Element* element) noexcept {
    if (!ui.IsInitialized() || element == nullptr) {
        return UiElementHandle{};
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return UiElementHandle{};
    }
    return ui.m_impl->RegisterElementHandle(*ctx, context.slot, element);
}

bool UiWindowStackBridge::IsElementVisibleChain(Rml::Element* element) noexcept {
    return ::nova::ui::IsElementVisibleChain(element);
}

UiRectI UiWindowStackBridge::ReadElementBorderRect(Rml::Element* element) noexcept {
    return ::nova::ui::ReadElementBorderRect(element);
}

void UiWindowStackBridge::ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept {
    ::nova::ui::ExtractElementPlainText(element, outText);
}

} // namespace nova::ui
