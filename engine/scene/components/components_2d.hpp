#pragma once

#include <foundation.hpp>
#include <stdint.h>
#include <type_traits>

namespace nova {

// Lightweight 2D component types stored in SceneWorld sparse-set pools (RFC-0012 WP-04).
// Pure Foundation value types: zero STL, zero RHI/Asset/Kernel/Script header coupling.

struct MetaComponent {
    StringName name{};
    StringName tag{};
    uint32_t kind = 0u;
    uint32_t flags = 0u;
    uint32_t layerMask = 1u;
    bool active = true;
};
static_assert(std::is_trivially_copyable_v<MetaComponent>);

struct PrevTransform2DComponent {
    Transform2D local{};
    Transform2D worldMatrix{};
    Vec2 position{0.0f, 0.0f};
    float rotation = 0.0f;
    Vec2 scale{1.0f, 1.0f};
    bool valid = false;
};
static_assert(std::is_trivially_copyable_v<PrevTransform2DComponent>);

enum class SpriteShape2D : uint8_t {
    Sprite = 0u,
    SdfRect = 1u,
};

enum class SpriteBlendMode2D : uint8_t {
    Alpha = 0u,
    Opaque = 1u,
    Additive = 2u,
    PremultipliedAlpha = 3u,
    Multiply = 4u,
};

enum class SpriteSamplerMode2D : uint8_t {
    Linear = 0u,
    Nearest = 1u,
};

struct Sprite2DComponent {
    uint64_t textureAssetId = 0u;
    uint32_t materialSlotId = 0u;
    uint32_t atlasTileIndex = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
    Vec2 size{32.0f, 32.0f};
    Vec2 pivot{0.5f, 0.5f};
    uint32_t colorRgba = 0xFFFFFFFFu;
    float cornerRadius = 0.0f;
    float zOrder = 0.0f;
    uint16_t canvasId = 0u;
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    SpriteShape2D shape = SpriteShape2D::Sprite;
    SpriteBlendMode2D blend = SpriteBlendMode2D::Alpha;
    SpriteSamplerMode2D sampler = SpriteSamplerMode2D::Linear;
    bool useExplicitUv = false;
    bool visible = true;
};
static_assert(std::is_trivially_copyable_v<Sprite2DComponent>);

struct EntityPropsComponent {
    Vec2 velocity{0.0f, 0.0f};
    float angularVelocity = 0.0f;
    float width = 24.0f;
    float height = 24.0f;
    float rotation = 0.0f;
    int32_t hp = 100;
    int64_t custom[4]{};
};
static_assert(std::is_trivially_copyable_v<EntityPropsComponent>);

} // namespace nova
