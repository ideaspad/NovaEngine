#pragma once

#include "../components/components_2d.hpp"
#include "entity.hpp"
#include <stdint.h>
#include <type_traits>

namespace nova {

class SceneWorld;

// Controls how spatial 2D queries interpret each entity's world-space geometry.
enum class SpatialBoundsMode : uint8_t {
    // Overlap queries (rect/radius) use EntityPropsComponent or Sprite2DComponent world AABB
    // when present with positive extents, falling back to world position point;
    // FindNearestEntity measures distance to world position.
    Auto = 0u,
    // Always evaluate against the entity's world-space origin (worldMatrix.m02, worldMatrix.m12).
    PositionOnly = 1u,
    // Always evaluate against the entity's world-space AABB (closest-point distance for radius/nearest).
    EntityBounds = 2u,
};

// Zero-allocation filter for deterministic 2D spatial gameplay queries.
// Entities without a MetaComponent are treated as layerMask = 1u, flags = 0u, active = true.
struct SpatialQueryFilter {
    // Bitmask checked against MetaComponent::layerMask: matches when (entityLayerMask & layerMask) != 0.
    // A zero layerMask matches nothing (fail-closed).
    uint32_t layerMask = 0xFFFFFFFFu;
    // Optional bitmask checked against MetaComponent::flags: when non-zero, requires (entityFlags & tagMask) != 0.
    uint32_t tagMask = 0u;
    // Optional exact StringName tag filter: when valid, requires MetaComponent with meta->tag == requiredTag.
    StringName requiredTag{};
    // When true, skips entities whose MetaComponent::active is false.
    bool activeOnly = true;
    // Optional entity handle to exclude (e.g. self-exclusion around a querying actor).
    EntityHandle exclude{};
    // Optional zero-allocation user predicate invoked only after spatial + mask checks succeed.
    bool (*predicate)(const SceneWorld& world, EntityHandle entity, void* userData) noexcept = nullptr;
    void* predicateUserData = nullptr;
    // How entity bounds are evaluated.
    SpatialBoundsMode boundsMode = SpatialBoundsMode::Auto;
};
static_assert(std::is_trivially_copyable_v<SpatialQueryFilter>);

// Bounded output summary for QueryEntitiesInRect / QueryEntitiesInRadius.
// On error, caller's output span is left unmodified.
struct SpatialQueryResult {
    // Number of handles written into caller's output span (<= outHandles.Size()), sorted in canonical EntityUUID order.
    uint32_t written = 0u;
    // Total number of matching entities in the world (may exceed outHandles.Size()).
    uint32_t totalMatched = 0u;
    // True iff totalMatched > outHandles.Size().
    bool truncated = false;
};
static_assert(std::is_trivially_copyable_v<SpatialQueryResult>);

// Deterministic nearest match returned by SceneWorld::FindNearestEntity.
struct NearestEntityMatch {
    EntityHandle handle{};
    EntityUUID id{};
    Vec2 worldPosition{};
    float distanceSquared = 0.0f;
};
static_assert(std::is_trivially_copyable_v<NearestEntityMatch>);

// Authoritative world-space 2D bounds resolved from SceneWorld hierarchy + EntityProps/Sprite2D.
// Exact double extents match QueryEntitiesInRect / QueryEntitiesInRadius / FindNearestEntity bit-for-bit.
struct SpatialEntityBounds {
    Vec2 worldPosition{};
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    bool hasExtent = false;
};
static_assert(std::is_trivially_copyable_v<SpatialEntityBounds>);

} // namespace nova
