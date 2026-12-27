#pragma once
#include <nova/world.hpp>

namespace nova::world {

// A borrowed little-endian NBL1 Prefab block, already separated from its pack.
// The resource service supplies a block for each reachable asset.
struct PrefabBlock {
    uint64_t guid = 0;
    const uint8_t* bytes = nullptr;
    uint32_t byteCount = 0;
};

// Give every source node at every placement one explicit origin. Sites are
// the containing Prefab node IDs from outermost to innermost. Zero is a valid
// node or site. Only a pure inclusion may be a marker without an entity.
// For an entity, select an earlier entity by origin, a live parent or neither.
struct PrefabNode {
    Origin origin{};
    Origin parent{};
    EntityRef externalParent{};
    Matrix local{};
    bool markerOnly = false;
};

// Entity fields select either internalTarget or field.target.ref. Caller
// drafts are forbidden. Internal entities can be forward references.
struct PrefabValue {
    Field field{};
    Origin internalTarget{};
};

enum class PrefabSource : uint32_t { Component, Image, Attached };
// Component binds the unique block component of this type. Image maps the
// intrinsic image to imageField on this type. Only Attached supplies fields.
// Assign a stable nonzero component LocalId, including on repeat placements.
struct PrefabComponent {
    Origin origin{};
    uint64_t type = 0;
    uint64_t localId = 0;
    PrefabSource source = PrefabSource::Component;
    uint64_t imageField = 0;
    const PrefabValue* fields = nullptr;
    uint32_t fieldCount = 0;
};

enum class PrefabLayer : uint32_t { Template, Placement, Scene, Argument };
// Template denotes the original definition. Overrides use the other three
// layers in increasing priority, with one write per layer and target field.
struct PrefabOverride {
    Origin origin{};
    uint64_t type = 0;
    uint64_t localId = 0;
    PrefabLayer layer = PrefabLayer::Argument;
    PrefabValue value{};
};

struct PrefabRequest {
    uint64_t root = 0;
    const PrefabBlock* blocks = nullptr;
    uint32_t blockCount = 0;
    const PrefabNode* nodes = nullptr;
    uint32_t nodeCount = 0;
    const PrefabComponent* components = nullptr;
    uint32_t componentCount = 0;
    const PrefabOverride* overrides = nullptr;
    uint32_t overrideCount = 0;
};

// Locations borrow their sites from the corresponding request.
struct PrefabLocation {
    Origin origin{};
    uint64_t type = 0;
    uint64_t localId = 0;
    uint64_t field = 0;
    PrefabLayer layer = PrefabLayer::Template;
};

// Owner thread only. Borrow arrays for the call (null only with zero count).
// Success stages one collection, the non-marker nodes and the components in
// table order. The edit owns copies. Commit or Discard using the World API.
// Failure reports a location when known and leaves out and live data intact.
[[nodiscard]] Outcome PreparePrefab(Store&, WorldRef, const PrefabRequest&,
                                    Edit& out, PrefabLocation& failure) noexcept;

// Locate a command rejected by Commit using the original, unchanged node,
// component and override tables. No block bytes or live edit are needed.
// An absent command or one appended by the caller has no Prefab location.
[[nodiscard]] PrefabLocation LocatePrefab(const PrefabRequest&, const Outcome&) noexcept;

} // namespace nova::world
