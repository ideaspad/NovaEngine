#pragma once

#include "canvas_composer.hpp"
#include "world/world.hpp"

namespace nova::render {

struct SceneSpriteBinding {
    EntityHandle entity{};
    // Supply persistent creation/paint order. Zero uses the live, generation-tagged
    // entity identity within this world only, independent of visible-list compaction.
    uint64_t stableOrder = 0;
    SpriteVisualDesc visual{};
};

// A per-entity value copy for the main and secondary cameras. No pointers
// into the component stores survive a read.
struct ExtractedSprite2D {
    Sprite2DComponent sprite{};
    uint32_t kind = 0u;
    bool hasSprite = false;
};

// This adapter is the only renderer-facing layer that reads live Scene data.
struct SceneExtractor2D {
    [[nodiscard]] static bool ReadSprite(const SceneWorld& world, EntityHandle entity,
                                         ExtractedSprite2D& output) noexcept;
    [[nodiscard]] static Result<void> ExtractFromScene(FrozenScene2DSnapshot& output,
                                                       const SceneWorld& world, Span<const SceneSpriteBinding> bindings,
                                                       AllocatorContext allocator, ClockSource clock = {}) noexcept;

    // CAN-02: Generic world entity anchor projection through Camera2DSystem::WorldToScreen2D.
    // Destroyed / hidden entities are cleanly marked hidden (visible = false). Caller draws any marker.
    [[nodiscard]] static Result<void> ProjectEntityAnchor(const SceneWorld& world, EntityHandle target,
                                                          Vec2 worldOffset, bool entityVisible,
                                                          const camera::Camera2DSystem& cameraSystem,
                                                          const camera::SnapshotToken& token,
                                                          camera::CameraSample sample,
                                                          WorldAnchorProjection2D& out) noexcept;
};

} // namespace nova::render
