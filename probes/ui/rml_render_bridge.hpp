#pragma once

#include "nova_ui_probe.h"

#include <RmlUi/Core/RenderInterface.h>
#include <stdint.h>

namespace nova::ui_probe {

// Nova 20-byte vertex format matching docs/ui.md §2.1 & docs/roadmap.md §1.1.
struct NovaVertex2D {
    float x;
    float y;
    float u;
    float v;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};
static_assert(sizeof(NovaVertex2D) == 20, "NovaVertex2D must be 20 bytes");

// Custom Rml::RenderInterface recording compiled geometry, draw commands, scissor regions,
// and enforcing generational texture & geometry handles (RML-03).
class NovaRmlRenderInterface final : public Rml::RenderInterface {
public:
    static constexpr uint32_t kMaxGeometries = 256;
    static constexpr uint32_t kMaxTextures = 64;
    static constexpr uint32_t kMaxDrawCommands = 512;
    static constexpr uint32_t kSlotMask = 0xFFFu;
    static constexpr uint32_t kGenerationShift = 12u;

    NovaRmlRenderInterface();
    ~NovaRmlRenderInterface() override;

    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const int> indices) override;

    void RenderGeometry(
        Rml::CompiledGeometryHandle geometry,
        Rml::Vector2f translation,
        Rml::TextureHandle texture) override;

    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;

    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i sourceDimensions) override;
    void ReleaseTexture(Rml::TextureHandle texture) override;

    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;
    void SetTransform(const Rml::Matrix4f* transform) override;

    // Frame & probe inspection helpers.
    void ResetAll() noexcept;
    void BeginFrame() noexcept;
    void GetStats(NovaUiRenderStats& outStats) const noexcept;
    bool RunStaleTextureSelfTest(NovaUiStaleTextureResult& outResult) noexcept;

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

    static uint32_t EncodeHandle(uint32_t slotIndex, uint32_t generation) noexcept;
    static bool DecodeHandle(uintptr_t handle, uint32_t maxSlots, uint32_t& outSlotIndex, uint32_t& outGeneration) noexcept;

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

} // namespace nova::ui_probe
