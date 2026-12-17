#include "rml_render_bridge.hpp"

#include <math.h>
#include <stddef.h>

namespace nova::ui_probe {

NovaRmlRenderInterface::NovaRmlRenderInterface() {
    ResetAll();
}

NovaRmlRenderInterface::~NovaRmlRenderInterface() = default;

uint32_t NovaRmlRenderInterface::EncodeHandle(uint32_t slotIndex, uint32_t generation) noexcept {
    return (generation << kGenerationShift) | ((slotIndex + 1u) & kSlotMask);
}

bool NovaRmlRenderInterface::DecodeHandle(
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

Rml::CompiledGeometryHandle NovaRmlRenderInterface::CompileGeometry(
    Rml::Span<const Rml::Vertex> vertices,
    Rml::Span<const int> indices) {
    const size_t vCount = vertices.size();
    const size_t iCount = indices.size();
    if (vCount == 0 || iCount == 0) {
        return 0;
    }

    // Per docs/ui.md §2.1: validate every index against vertex count before accepting.
    for (size_t i = 0; i < iCount; ++i) {
        const int idx = indices[i];
        if (idx < 0 || static_cast<size_t>(idx) >= vCount) {
            ++m_invalidIndexRejections;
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
    float minX = vertices[0].position.x;
    float minY = vertices[0].position.y;
    float maxX = vertices[0].position.x;
    float maxY = vertices[0].position.y;
    for (size_t i = 0; i < vCount; ++i) {
        const Rml::Vertex& src = vertices[i];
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

    ++m_compiledGeometries;
    ++m_activeGeometries;

    return static_cast<Rml::CompiledGeometryHandle>(EncodeHandle(freeSlot, slot.generation));
}

void NovaRmlRenderInterface::RenderGeometry(
    Rml::CompiledGeometryHandle geometry,
    Rml::Vector2f translation,
    Rml::TextureHandle texture) {
    uint32_t geoSlotIndex = 0;
    uint32_t geoGeneration = 0;
    if (!DecodeHandle(geometry, kMaxGeometries, geoSlotIndex, geoGeneration)) {
        ++m_staleGeometryRejections;
        return;
    }
    const GeometrySlot& geoSlot = m_geometries[geoSlotIndex];
    if (!geoSlot.alive || geoSlot.generation != geoGeneration) {
        ++m_staleGeometryRejections;
        return;
    }

    // Validate generational texture handle if textured. Never let a stale handle hit a reused page.
    if (texture != 0) {
        uint32_t texSlotIndex = 0;
        uint32_t texGeneration = 0;
        if (!DecodeHandle(texture, kMaxTextures, texSlotIndex, texGeneration)) {
            ++m_staleTextureRejections;
            return;
        }
        TextureSlot& texSlot = m_textures[texSlotIndex];
        if (!texSlot.alive || texSlot.generation != texGeneration) {
            ++m_staleTextureRejections;
            return;
        }
        ++texSlot.drawHits;
    }

    if (m_drawCommandsLastFrame < static_cast<int32_t>(kMaxDrawCommands)) {
        DrawCommandRecord& cmd = m_drawCommands[m_drawCommandsLastFrame];
        cmd.geometryHandle = static_cast<uint32_t>(geometry);
        cmd.textureHandle = static_cast<uint32_t>(texture);
        cmd.vertexCount = geoSlot.vertexCount;
        cmd.indexCount = geoSlot.indexCount;
        cmd.translationX = static_cast<int32_t>(floorf(translation.x + 0.5f));
        cmd.translationY = static_cast<int32_t>(floorf(translation.y + 0.5f));
        cmd.scissorEnabled = m_scissorEnabled;
        cmd.scissorRect = m_scissorRect;
    }
    ++m_drawCommandsLastFrame;
    m_verticesLastFrame += geoSlot.vertexCount;
    m_indicesLastFrame += geoSlot.indexCount;
}

void NovaRmlRenderInterface::ReleaseGeometry(Rml::CompiledGeometryHandle geometry) {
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
    slot.generation = (slot.generation + 1u) & 0xFFFFFu;
    if (slot.generation == 0u) {
        slot.generation = 1u;
    }
    --m_activeGeometries;
    ++m_releasedGeometries;
}

Rml::TextureHandle NovaRmlRenderInterface::LoadTexture(
    Rml::Vector2i& textureDimensions,
    const Rml::String& /*source*/) {
    // M0 UI probe does not load disk images; manifest-driven textures come in M1.
    textureDimensions = Rml::Vector2i(0, 0);
    return 0;
}

Rml::TextureHandle NovaRmlRenderInterface::GenerateTexture(
    Rml::Span<const Rml::byte> source,
    Rml::Vector2i sourceDimensions) {
    if (sourceDimensions.x <= 0 || sourceDimensions.y <= 0) {
        return 0;
    }
    const size_t expectedBytes =
        static_cast<size_t>(sourceDimensions.x) * static_cast<size_t>(sourceDimensions.y) * 4u;
    if (source.size() < expectedBytes) {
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

    ++m_texturesGenerated;
    ++m_activeTextures;

    return static_cast<Rml::TextureHandle>(EncodeHandle(freeSlot, slot.generation));
}

void NovaRmlRenderInterface::ReleaseTexture(Rml::TextureHandle texture) {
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
    slot.generation = (slot.generation + 1u) & 0xFFFFFu;
    if (slot.generation == 0u) {
        slot.generation = 1u;
    }
    --m_activeTextures;
    ++m_texturesReleased;
}

void NovaRmlRenderInterface::EnableScissorRegion(bool enable) {
    m_scissorEnabled = enable;
    if (enable) {
        ++m_scissorEnableCalls;
    } else {
        ++m_scissorDisableCalls;
    }
}

void NovaRmlRenderInterface::SetScissorRegion(Rml::Rectanglei region) {
    // Per docs/ui.md §2.1: SetScissorRegion replaces current clip region (no stack push).
    m_scissorRect.x = region.Left();
    m_scissorRect.y = region.Top();
    m_scissorRect.width = region.Width();
    m_scissorRect.height = region.Height();
    ++m_scissorSetCalls;
}

void NovaRmlRenderInterface::SetTransform(const Rml::Matrix4f* transform) {
    m_hasCustomTransform = (transform != nullptr);
    ++m_transformSetCalls;
}

void NovaRmlRenderInterface::ResetAll() noexcept {
    for (uint32_t i = 0; i < kMaxGeometries; ++i) {
        m_geometries[i] = {};
    }
    for (uint32_t i = 0; i < kMaxTextures; ++i) {
        m_textures[i] = {};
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

void NovaRmlRenderInterface::BeginFrame() noexcept {
    m_drawCommandsLastFrame = 0;
    m_verticesLastFrame = 0;
    m_indicesLastFrame = 0;
}

void NovaRmlRenderInterface::GetStats(NovaUiRenderStats& outStats) const noexcept {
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

bool NovaRmlRenderInterface::RunStaleTextureSelfTest(NovaUiStaleTextureResult& outResult) noexcept {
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

    const Rml::TextureHandle texA = GenerateTexture(Rml::Span<const Rml::byte>(pixelA, 4), Rml::Vector2i(1, 1));
    ReleaseTexture(texA);
    const Rml::TextureHandle texB = GenerateTexture(Rml::Span<const Rml::byte>(pixelB, 4), Rml::Vector2i(1, 1));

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

    outResult.oldHandle = static_cast<uint32_t>(texA);
    outResult.newHandle = static_cast<uint32_t>(texB);
    outResult.reusedSameSlot = (decodedA && decodedB && slotA == slotB && genB == genA + 1u) ? 1 : 0;
    outResult.staleRejected = staleRejected ? 1 : 0;
    outResult.newAccepted = newAccepted ? 1 : 0;
    outResult.newTextureDrawHits = decodedB ? m_textures[slotB].drawHits : 0;
    outResult.staleRejectionCountAfter = m_staleTextureRejections;

    ReleaseTexture(texB);
    ReleaseGeometry(geo);
    return true;
}

} // namespace nova::ui_probe
