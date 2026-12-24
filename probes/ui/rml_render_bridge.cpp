#include "rml_render_bridge.hpp"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/RenderInterface.h>
#include <limits.h>
#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>

namespace nova::ui_probe {
namespace {

void SaturatingInc(int32_t& value) noexcept {
    if (value < INT32_MAX) {
        ++value;
    }
}

void SaturatingAdd(int32_t& value, int32_t delta) noexcept {
    if (delta <= 0) {
        return;
    }
    if (value > INT32_MAX - delta) {
        value = INT32_MAX;
    } else {
        value += delta;
    }
}

int32_t SafeRoundToInt32(float value) noexcept {
    if (!isfinite(value)) {
        return 0;
    }
    const double rounded = floor(static_cast<double>(value) + 0.5);
    if (rounded <= static_cast<double>(INT32_MIN)) {
        return INT32_MIN;
    }
    if (rounded >= static_cast<double>(INT32_MAX)) {
        return INT32_MAX;
    }
    return static_cast<int32_t>(rounded);
}

} // namespace

struct NovaRmlRenderBridge::Impl final : public Rml::RenderInterface {
    static constexpr uint32_t kMaxGeometries = NovaRmlRenderBridge::kMaxGeometries;
    static constexpr uint32_t kMaxTextures = NovaRmlRenderBridge::kMaxTextures;
    static constexpr uint32_t kMaxDrawCommands = NovaRmlRenderBridge::kMaxDrawCommands;
    static constexpr uint32_t kSlotMask = NovaRmlRenderBridge::kSlotMask;
    static constexpr uint32_t kGenerationShift = NovaRmlRenderBridge::kGenerationShift;
    static constexpr uint32_t kGenerationMask = NovaRmlRenderBridge::kGenerationMask;
    static constexpr int32_t kMaxTextureDim = NovaRmlRenderBridge::kMaxTextureDim;
    static constexpr uint64_t kMaxTextureBytes = NovaRmlRenderBridge::kMaxTextureBytes;
    static constexpr size_t kMaxVerticesPerGeometry = NovaRmlRenderBridge::kMaxVerticesPerGeometry;
    static constexpr size_t kMaxIndicesPerGeometry = NovaRmlRenderBridge::kMaxIndicesPerGeometry;

    Impl() noexcept {
        ResetAll();
    }

    ~Impl() override = default;

    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const int> indices) override {
        const size_t vCount = vertices.size();
        const size_t iCount = indices.size();
        if (!vertices.data() || !indices.data() ||
            vCount == 0u || iCount == 0u ||
            vCount > kMaxVerticesPerGeometry || iCount > kMaxIndicesPerGeometry) {
            return 0;
        }
        if ((iCount % 3u) != 0u) {
            SaturatingInc(m_invalidIndexRejections);
            return 0;
        }

        // Per docs/ui.md §2.1: validate every index against vertex count before accepting.
        for (size_t i = 0; i < iCount; ++i) {
            const int idx = indices[i];
            if (idx < 0 || static_cast<size_t>(idx) >= vCount) {
                SaturatingInc(m_invalidIndexRejections);
                return 0;
            }
        }

        uint32_t freeSlot = kMaxGeometries;
        for (uint32_t i = 0; i < kMaxGeometries; ++i) {
            if (!m_geometries[i].alive) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= kMaxGeometries) {
            return 0;
        }

        // Field-by-field conversion into NovaVertex2D (never assuming binary layout compatibility).
        if (!isfinite(vertices[0].position.x) || !isfinite(vertices[0].position.y) ||
            !isfinite(vertices[0].tex_coord.x) || !isfinite(vertices[0].tex_coord.y)) {
            return 0;
        }
        float minX = vertices[0].position.x;
        float minY = vertices[0].position.y;
        float maxX = vertices[0].position.x;
        float maxY = vertices[0].position.y;
        for (size_t i = 0; i < vCount; ++i) {
            const Rml::Vertex& src = vertices[i];
            if (!isfinite(src.position.x) || !isfinite(src.position.y) ||
                !isfinite(src.tex_coord.x) || !isfinite(src.tex_coord.y)) {
                return 0;
            }
            const NovaVertex2D converted = {
                src.position.x,
                src.position.y,
                src.tex_coord.x,
                src.tex_coord.y,
                src.colour.red,
                src.colour.green,
                src.colour.blue,
                src.colour.alpha,
            };
            if (converted.x < minX) {
                minX = converted.x;
            }
            if (converted.y < minY) {
                minY = converted.y;
            }
            if (converted.x > maxX) {
                maxX = converted.x;
            }
            if (converted.y > maxY) {
                maxY = converted.y;
            }
        }

        GeometrySlot& slot = m_geometries[freeSlot];
        slot.alive = true;
        slot.vertexCount = static_cast<int32_t>(vCount);
        slot.indexCount = static_cast<int32_t>(iCount);
        slot.minX = minX;
        slot.minY = minY;
        slot.maxX = maxX;
        slot.maxY = maxY;

        SaturatingInc(m_compiledGeometries);
        SaturatingInc(m_activeGeometries);

        return static_cast<Rml::CompiledGeometryHandle>(EncodeHandle(freeSlot, slot.generation));
    }

    void RenderGeometry(
        Rml::CompiledGeometryHandle geometry,
        Rml::Vector2f translation,
        Rml::TextureHandle texture) override {
        uint32_t geoSlotIndex = 0;
        uint32_t geoGeneration = 0;
        if (!DecodeHandle(geometry, kMaxGeometries, geoSlotIndex, geoGeneration)) {
            SaturatingInc(m_staleGeometryRejections);
            return;
        }
        const GeometrySlot& geoSlot = m_geometries[geoSlotIndex];
        if (!geoSlot.alive || geoSlot.generation != geoGeneration) {
            SaturatingInc(m_staleGeometryRejections);
            return;
        }

        // Validate generational texture handle if textured. Never let a stale handle hit a reused page.
        if (texture != 0) {
            uint32_t texSlotIndex = 0;
            uint32_t texGeneration = 0;
            if (!DecodeHandle(texture, kMaxTextures, texSlotIndex, texGeneration)) {
                SaturatingInc(m_staleTextureRejections);
                return;
            }
            TextureSlot& texSlot = m_textures[texSlotIndex];
            if (!texSlot.alive || texSlot.generation != texGeneration) {
                SaturatingInc(m_staleTextureRejections);
                return;
            }
            SaturatingInc(texSlot.drawHits);
        }

        if (m_drawCommandsLastFrame >= 0 &&
            static_cast<uint32_t>(m_drawCommandsLastFrame) < kMaxDrawCommands) {
            DrawCommandRecord& cmd = m_drawCommands[m_drawCommandsLastFrame];
            cmd.geometryHandle = static_cast<uint32_t>(geometry);
            cmd.textureHandle = static_cast<uint32_t>(texture);
            cmd.vertexCount = geoSlot.vertexCount;
            cmd.indexCount = geoSlot.indexCount;
            cmd.translationX = SafeRoundToInt32(translation.x);
            cmd.translationY = SafeRoundToInt32(translation.y);
            cmd.scissorEnabled = m_scissorEnabled;
            cmd.scissorRect = m_scissorRect;
        }
        SaturatingInc(m_drawCommandsLastFrame);
        SaturatingAdd(m_verticesLastFrame, geoSlot.vertexCount);
        SaturatingAdd(m_indicesLastFrame, geoSlot.indexCount);
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override {
        uint32_t geoSlotIndex = 0;
        uint32_t geoGeneration = 0;
        if (!DecodeHandle(geometry, kMaxGeometries, geoSlotIndex, geoGeneration)) {
            return;
        }
        GeometrySlot& slot = m_geometries[geoSlotIndex];
        if (!slot.alive || slot.generation != geoGeneration) {
            return;
        }
        slot.alive = false;
        slot.generation = (slot.generation + 1u) & kGenerationMask;
        if (slot.generation == 0u) {
            slot.generation = 1u;
        }
        if (m_activeGeometries > 0) {
            --m_activeGeometries;
        }
        SaturatingInc(m_releasedGeometries);
    }

    Rml::TextureHandle LoadTexture(
        Rml::Vector2i& textureDimensions,
        const Rml::String& /*source*/) override {
        // M0 UI probe does not load disk images; manifest-driven textures come in M1.
        textureDimensions = Rml::Vector2i(0, 0);
        return 0;
    }

    Rml::TextureHandle GenerateTexture(
        Rml::Span<const Rml::byte> source,
        Rml::Vector2i sourceDimensions) override {
        if (!source.data() ||
            sourceDimensions.x <= 0 || sourceDimensions.y <= 0 ||
            sourceDimensions.x > kMaxTextureDim || sourceDimensions.y > kMaxTextureDim) {
            return 0;
        }
        const uint64_t expectedBytes =
            static_cast<uint64_t>(sourceDimensions.x) * static_cast<uint64_t>(sourceDimensions.y) * 4ull;
        if (expectedBytes == 0ull || expectedBytes > kMaxTextureBytes ||
            static_cast<uint64_t>(source.size()) < expectedBytes) {
            return 0;
        }

        uint32_t freeSlot = kMaxTextures;
        for (uint32_t i = 0; i < kMaxTextures; ++i) {
            if (!m_textures[i].alive) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= kMaxTextures) {
            return 0;
        }

        TextureSlot& slot = m_textures[freeSlot];
        slot.alive = true;
        slot.width = sourceDimensions.x;
        slot.height = sourceDimensions.y;
        slot.drawHits = 0;

        SaturatingInc(m_texturesGenerated);
        SaturatingInc(m_activeTextures);

        return static_cast<Rml::TextureHandle>(EncodeHandle(freeSlot, slot.generation));
    }

    void ReleaseTexture(Rml::TextureHandle texture) override {
        uint32_t texSlotIndex = 0;
        uint32_t texGeneration = 0;
        if (!DecodeHandle(texture, kMaxTextures, texSlotIndex, texGeneration)) {
            return;
        }
        TextureSlot& slot = m_textures[texSlotIndex];
        if (!slot.alive || slot.generation != texGeneration) {
            return;
        }
        slot.alive = false;
        slot.generation = (slot.generation + 1u) & kGenerationMask;
        if (slot.generation == 0u) {
            slot.generation = 1u;
        }
        if (m_activeTextures > 0) {
            --m_activeTextures;
        }
        SaturatingInc(m_texturesReleased);
    }

    void EnableScissorRegion(bool enable) override {
        m_scissorEnabled = enable;
        if (enable) {
            SaturatingInc(m_scissorEnableCalls);
        } else {
            SaturatingInc(m_scissorDisableCalls);
        }
    }

    void SetScissorRegion(Rml::Rectanglei region) override {
        // Per docs/ui.md §2.1: SetScissorRegion replaces current clip region (no stack push).
        m_scissorRect.x = region.Left();
        m_scissorRect.y = region.Top();
        m_scissorRect.width = region.Width() > 0 ? region.Width() : 0;
        m_scissorRect.height = region.Height() > 0 ? region.Height() : 0;
        SaturatingInc(m_scissorSetCalls);
    }

    void SetTransform(const Rml::Matrix4f* transform) override {
        m_hasCustomTransform = (transform != nullptr);
        SaturatingInc(m_transformSetCalls);
    }

    void ResetAll() noexcept {
        for (uint32_t i = 0; i < kMaxGeometries; ++i) {
            m_geometries[i] = {};
        }
        for (uint32_t i = 0; i < kMaxTextures; ++i) {
            m_textures[i] = {};
        }
        for (uint32_t i = 0; i < kMaxDrawCommands; ++i) {
            m_drawCommands[i] = {};
        }
        m_compiledGeometries = 0;
        m_activeGeometries = 0;
        m_releasedGeometries = 0;
        m_invalidIndexRejections = 0;
        m_drawCommandsLastFrame = 0;
        m_verticesLastFrame = 0;
        m_indicesLastFrame = 0;
        m_scissorEnabled = false;
        m_scissorRect = {};
        m_scissorEnableCalls = 0;
        m_scissorDisableCalls = 0;
        m_scissorSetCalls = 0;
        m_texturesGenerated = 0;
        m_activeTextures = 0;
        m_texturesReleased = 0;
        m_staleTextureRejections = 0;
        m_staleGeometryRejections = 0;
        m_hasCustomTransform = false;
        m_transformSetCalls = 0;
    }

    void BeginFrame() noexcept {
        m_drawCommandsLastFrame = 0;
        m_verticesLastFrame = 0;
        m_indicesLastFrame = 0;
    }

    void GetStats(NovaUiRenderStats& outStats) const noexcept {
        outStats = {};
        outStats.compiledGeometries = m_compiledGeometries;
        outStats.activeGeometries = m_activeGeometries;
        outStats.releasedGeometries = m_releasedGeometries;
        outStats.invalidIndexRejections = m_invalidIndexRejections;
        outStats.drawCommandsLastFrame = m_drawCommandsLastFrame;
        outStats.verticesLastFrame = m_verticesLastFrame;
        outStats.indicesLastFrame = m_indicesLastFrame;
        outStats.scissorEnableCalls = m_scissorEnableCalls;
        outStats.scissorDisableCalls = m_scissorDisableCalls;
        outStats.scissorSetCalls = m_scissorSetCalls;
        outStats.lastScissorRect = m_scissorRect;
        outStats.texturesGenerated = m_texturesGenerated;
        outStats.activeTextures = m_activeTextures;
        outStats.texturesReleased = m_texturesReleased;
        outStats.staleTextureRejections = m_staleTextureRejections;
        outStats.staleGeometryRejections = m_staleGeometryRejections;
        outStats.transformSetCalls = m_transformSetCalls;
    }

    bool RunStaleTextureSelfTest(NovaUiStaleTextureResult& outResult) noexcept {
        outResult = {};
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
            return false;
        }

        const Rml::TextureHandle texA =
            GenerateTexture(Rml::Span<const Rml::byte>(pixelA, 4), Rml::Vector2i(1, 1));
        if (texA == 0) {
            ReleaseGeometry(geo);
            return false;
        }
        ReleaseTexture(texA);

        const Rml::TextureHandle texB =
            GenerateTexture(Rml::Span<const Rml::byte>(pixelB, 4), Rml::Vector2i(1, 1));
        if (texB == 0) {
            ReleaseGeometry(geo);
            return false;
        }

        uint32_t slotA = 0;
        uint32_t genA = 0;
        uint32_t slotB = 0;
        uint32_t genB = 0;
        const bool decodedA = DecodeHandle(texA, kMaxTextures, slotA, genA);
        const bool decodedB = DecodeHandle(texB, kMaxTextures, slotB, genB);

        const int32_t rejectionsBefore = m_staleTextureRejections;
        const int32_t drawsBefore = m_drawCommandsLastFrame;

        // Submit stale handle A after slot reuse by B: MUST be rejected and NEVER hit texB!
        RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texA);
        const bool staleRejected =
            (m_staleTextureRejections == rejectionsBefore + 1) &&
            (m_drawCommandsLastFrame == drawsBefore) &&
            decodedB && (m_textures[slotB].drawHits == 0);

        // Submit valid handle B: MUST succeed and hit texB exactly once.
        const int32_t drawsBeforeB = m_drawCommandsLastFrame;
        RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texB);
        const bool newAccepted =
            (m_drawCommandsLastFrame == drawsBeforeB + 1) &&
            decodedB && (m_textures[slotB].drawHits == 1);

        const uint32_t expectedNextGen = ((genA + 1u) & kGenerationMask) == 0u ? 1u : ((genA + 1u) & kGenerationMask);
        outResult.oldHandle = static_cast<uint32_t>(texA);
        outResult.newHandle = static_cast<uint32_t>(texB);
        outResult.reusedSameSlot = (decodedA && decodedB && slotA == slotB && genB == expectedNextGen) ? 1 : 0;
        outResult.staleRejected = staleRejected ? 1 : 0;
        outResult.newAccepted = newAccepted ? 1 : 0;
        outResult.newTextureDrawHits = decodedB ? m_textures[slotB].drawHits : 0;
        outResult.staleRejectionCountAfter = m_staleTextureRejections;

        ReleaseTexture(texB);
        ReleaseGeometry(geo);
        return true;
    }

private:
    struct GeometrySlot {
        bool alive = false;
        uint32_t generation = 1;
        int32_t vertexCount = 0;
        int32_t indexCount = 0;
        float minX = 0.0f;
        float minY = 0.0f;
        float maxX = 0.0f;
        float maxY = 0.0f;
    };

    struct TextureSlot {
        bool alive = false;
        uint32_t generation = 1;
        int32_t width = 0;
        int32_t height = 0;
        int32_t drawHits = 0;
    };

    struct DrawCommandRecord {
        uint32_t geometryHandle = 0;
        uint32_t textureHandle = 0;
        int32_t vertexCount = 0;
        int32_t indexCount = 0;
        int32_t translationX = 0;
        int32_t translationY = 0;
        bool scissorEnabled = false;
        NovaUiRect scissorRect = {};
    };

    static uint32_t EncodeHandle(uint32_t slotIndex, uint32_t generation) noexcept {
        if (slotIndex >= kSlotMask || generation == 0u) {
            return 0u;
        }
        return ((generation & kGenerationMask) << kGenerationShift) | ((slotIndex + 1u) & kSlotMask);
    }

    static bool DecodeHandle(
        uintptr_t handle,
        uint32_t maxSlots,
        uint32_t& outSlotIndex,
        uint32_t& outGeneration) noexcept {
        const uint32_t raw = static_cast<uint32_t>(handle);
        if (raw == 0u || static_cast<uintptr_t>(raw) != handle) {
            return false;
        }
        const uint32_t oneBasedSlot = raw & kSlotMask;
        const uint32_t generation = raw >> kGenerationShift;
        if (oneBasedSlot == 0u || oneBasedSlot > maxSlots || generation == 0u) {
            return false;
        }
        outSlotIndex = oneBasedSlot - 1u;
        outGeneration = generation;
        return true;
    }

    GeometrySlot m_geometries[kMaxGeometries] = {};
    TextureSlot m_textures[kMaxTextures] = {};
    DrawCommandRecord m_drawCommands[kMaxDrawCommands] = {};

    int32_t m_compiledGeometries = 0;
    int32_t m_activeGeometries = 0;
    int32_t m_releasedGeometries = 0;
    int32_t m_invalidIndexRejections = 0;
    int32_t m_drawCommandsLastFrame = 0;
    int32_t m_verticesLastFrame = 0;
    int32_t m_indicesLastFrame = 0;

    bool m_scissorEnabled = false;
    NovaUiRect m_scissorRect = {};
    int32_t m_scissorEnableCalls = 0;
    int32_t m_scissorDisableCalls = 0;
    int32_t m_scissorSetCalls = 0;

    int32_t m_texturesGenerated = 0;
    int32_t m_activeTextures = 0;
    int32_t m_texturesReleased = 0;
    int32_t m_staleTextureRejections = 0;
    int32_t m_staleGeometryRejections = 0;

    bool m_hasCustomTransform = false;
    int32_t m_transformSetCalls = 0;
};

NovaRmlRenderBridge::NovaRmlRenderBridge() noexcept = default;

NovaRmlRenderBridge::~NovaRmlRenderBridge() noexcept {
    Shutdown();
}

bool NovaRmlRenderBridge::Initialize() noexcept {
    if (m_impl) {
        Shutdown();
    }
    m_impl = new (std::nothrow) Impl();
    return m_impl != nullptr;
}

void NovaRmlRenderBridge::Shutdown() noexcept {
    Detach();
    delete m_impl;
    m_impl = nullptr;
}

bool NovaRmlRenderBridge::IsReady() const noexcept {
    return m_impl != nullptr;
}

bool NovaRmlRenderBridge::Attach() noexcept {
    if (!m_impl) {
        return false;
    }
    Rml::SetRenderInterface(m_impl);
    m_attached = true;
    return true;
}

void NovaRmlRenderBridge::Detach() noexcept {
    if (m_attached) {
        Rml::SetRenderInterface(nullptr);
        m_attached = false;
    }
}

void NovaRmlRenderBridge::ResetAll() noexcept {
    if (m_impl) {
        m_impl->ResetAll();
    }
}

void NovaRmlRenderBridge::BeginFrame() noexcept {
    if (m_impl) {
        m_impl->BeginFrame();
    }
}

void NovaRmlRenderBridge::GetStats(NovaUiRenderStats& outStats) const noexcept {
    outStats = {};
    if (m_impl) {
        m_impl->GetStats(outStats);
    }
}

bool NovaRmlRenderBridge::RunStaleTextureSelfTest(NovaUiStaleTextureResult& outResult) noexcept {
    outResult = {};
    if (!m_impl) {
        return false;
    }
    return m_impl->RunStaleTextureSelfTest(outResult);
}

} // namespace nova::ui_probe
