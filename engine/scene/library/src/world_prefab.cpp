#include <nova/world_prefab.hpp>

#include "world_internal.hpp"
#include "hash/flat_hash_map.hpp"
#include "math/vec2.hpp"
#include "memory/capacity.hpp"

#include <string.h>

namespace nova::world {
namespace {

constexpr uint64_t kPrefab = 0xb500000000000002ULL;
constexpr uint64_t kTexture = 0xb500000000000001ULL;
constexpr uint32_t kPrefabV1 = 1u | (2u << 16); // Version, Prefab type and zero flags.
constexpr uint32_t kNone = UINT32_MAX;

bool Empty(const Origin& origin) noexcept {
    return !origin.root && !origin.asset && !origin.node && !origin.sites && !origin.siteCount;
}

bool ValidPath(const PrefabRequest& request, const Origin& origin) noexcept {
    // An origin needs a distinct source node for each site plus the node
    // itself. Check this bound before touching or hashing any path bytes.
    size_t bytes = 0;
    return origin.root == request.root && origin.asset && origin.siteCount < request.nodeCount &&
           (!origin.siteCount || origin.sites) && CheckByteSize(origin.siteCount, sizeof(uint64_t), bytes);
}

bool Same(const Origin& a, const Origin& b) noexcept {
    if (a.root != b.root || a.asset != b.asset || a.node != b.node || a.siteCount != b.siteCount) {
        return false;
    }
    if (!a.siteCount) {
        return true;
    }
    size_t bytes = 0;
    return a.sites && b.sites && CheckByteSize(a.siteCount, sizeof(uint64_t), bytes) &&
           memcmp(a.sites, b.sites, bytes) == 0;
}

struct NodeKey {
    Origin origin;
    bool operator==(const NodeKey& other) const noexcept { return Same(origin, other.origin); }
};

uint64_t HashKey(NodeKey key) noexcept {
    const Origin& path = key.origin;
    return Hash64(path.sites, static_cast<size_t>(path.siteCount) * sizeof(uint64_t),
                  Mix64(path.asset) ^ Mix64(path.node));
}

// A block component has no per-instance ID. The same source must map to the
// same project slot at every placement, independent of table or sibling order.
struct SourceKey {
    uint64_t asset;
    uint64_t node;
    uint64_t type;
    bool operator==(const SourceKey&) const noexcept = default;
};

uint64_t HashKey(SourceKey key) noexcept {
    return Mix64(key.asset ^ Mix64(key.node ^ Mix64(key.type)));
}

bool Identity(const Matrix& m) noexcept {
    return m.m00 == 1 && m.m01 == 0 && m.m02 == 0 && m.m10 == 0 && m.m11 == 1 && m.m12 == 0;
}

uint32_t Read32(const uint8_t* data) noexcept {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t Read64(const uint8_t* data) noexcept {
    return Read32(data) | (static_cast<uint64_t>(Read32(data + 4)) << 32);
}

struct Block {
    const PrefabBlock* input = nullptr;
    bool active = false;
};

// Node and component ranges in NBL1 are contiguous and exhaustive. Consume
// them in order so that gaps, aliases, trailing records and wraparound fail.
struct Cursor {
    Block* block = nullptr;
    PrefabLocation entry{};
    const uint8_t* nodes = nullptr;
    const uint8_t* components = nullptr;
    const uint8_t* fields = nullptr;
    uint32_t nodeCount = 0;
    uint32_t componentCount = 0;
    uint32_t fieldCount = 0;
    uint32_t node = 0;
    uint32_t component = 0;
    uint32_t field = 0;

    bool Open(Block& source) noexcept {
        const PrefabBlock& input = *source.input;
        const uint8_t* data = input.bytes;
        if (!data || input.byteCount < 40 || memcmp(data, "NBL1", 4) != 0 ||
            Read32(data + 4) != kPrefabV1 || Read64(data + 8) != input.guid ||
            Read32(data + 16) != input.byteCount || Read32(data + 20) || Read32(data + 36)) {
            return false;
        }
        nodeCount = Read32(data + 24);
        componentCount = Read32(data + 28);
        fieldCount = Read32(data + 32);
        // Widen before computing any byte offset, including on Wasm32.
        const uint64_t size = 40 + 16ULL * nodeCount + 16ULL * componentCount + 32ULL * fieldCount;
        if (size != input.byteCount) {
            return false;
        }
        nodes = data + 40;
        components = nodes + nodeCount * 16;
        fields = components + componentCount * 16;
        block = &source;
        return true;
    }
};

struct Placement {
    bool matched = false;
    uint32_t parent = kNone;
    uint32_t firstComponent = kNone;
    Draft draft{};
};

struct Value {
    Field field{};
    uint32_t target = kNone;
    PrefabLayer layer = PrefabLayer::Template;
};

struct ComponentPlan {
    ComponentPlan(AllocatorContext allocator, uint32_t owner, uint32_t sibling) noexcept
        : node(owner), next(sibling), values(allocator) {}
    uint32_t node;
    uint32_t next;
    bool matched = false;
    Array<Value> values;
};

struct Decoder {
    Decoder(const PrefabRequest& input, PrefabLocation& error, AllocatorContext memory) noexcept
        : request(input), location(error), allocator(memory), assets(memory), indices(memory),
          sources(memory), nodes(memory), components(memory) {}

    const PrefabRequest& request;
    PrefabLocation& location;
    const AllocatorContext allocator;
    FlatHashMap<uint64_t, Block> assets;
    FlatHashMap<NodeKey, uint32_t> indices;
    FlatHashMap<SourceKey, uint32_t> sources;
    Array<Placement> nodes;
    Array<ComponentPlan> components;

    Outcome Fail(Reason reason = Reason::Field, Status status = Status::Invalid) const noexcept {
        return detail::Error(status, reason, {}, location.field);
    }
    Outcome Missing() const noexcept { return Fail(Reason::Missing, Status::Unavailable); }
    Outcome Duplicate() const noexcept { return Fail(Reason::Duplicate, Status::Conflict); }
    uint32_t Find(const Origin& origin) const noexcept;
    Outcome Index() noexcept;
    Outcome Bind(uint32_t index) noexcept;
    Outcome Expand() noexcept;
    Outcome Enter(uint64_t asset, Array<Cursor>& stack) noexcept;
    Outcome DecodeNode(Cursor& cursor, const Array<uint64_t>& path, uint64_t& child) noexcept;
    Outcome DecodeFields(Cursor& cursor, uint32_t owner, uint64_t type, uint32_t count, uint64_t& child) noexcept;
    Outcome Match(uint32_t owner, uint64_t type, uint32_t& index) noexcept;
    Outcome Merge(uint32_t index, const PrefabValue& input, PrefabLayer layer) noexcept;
    Outcome ApplyOverrides() noexcept;
    Outcome Stage(Store& store, Edit edit) noexcept;
};

uint32_t Decoder::Find(const Origin& origin) const noexcept {
    if (!ValidPath(request, origin)) {
        return kNone;
    }
    const uint32_t* index = indices.Find({origin});
    return index ? *index : kNone;
}

Outcome Decoder::Index() noexcept {
    location = {{request.root, request.root}};
    if (!request.root || !request.blockCount || !request.blocks || (request.nodeCount && !request.nodes) ||
        (request.componentCount && !request.components) || (request.overrideCount && !request.overrides)) {
        return Fail();
    }
    if (!assets.Reserve(request.blockCount) || !indices.Reserve(request.nodeCount) ||
        !sources.Reserve(request.componentCount) || !nodes.Reserve(request.nodeCount) ||
        !components.Reserve(request.componentCount)) {
        return detail::Full();
    }
    for (uint32_t i = 0; i < request.blockCount; ++i) {
        const PrefabBlock& input = request.blocks[i];
        location.origin.asset = input.guid;
        if (!input.guid || !input.bytes) {
            return Fail();
        }
        if (assets.Contains(input.guid)) {
            return Duplicate();
        }
        if (assets.TryInsert(input.guid, Block{&input}) != decltype(assets)::MapStatus::Ok) {
            return detail::Full();
        }
    }
    for (uint32_t i = 0; i < request.nodeCount; ++i) {
        const PrefabNode& input = request.nodes[i];
        const Origin& origin = input.origin;
        location = {origin};
        if (!ValidPath(request, origin)) {
            return Fail();
        }
        if (indices.Contains({origin})) {
            return Duplicate();
        }
        if (!nodes.TryEmplaceBack() || indices.TryInsert(NodeKey{origin}, i) != decltype(indices)::MapStatus::Ok) {
            return detail::Full();
        }
        if (input.markerOnly &&
            (!Identity(input.local) || !Empty(input.parent) || input.externalParent != EntityRef{})) {
            return Fail();
        }
        if (!Empty(input.parent)) {
            if (input.externalParent != EntityRef{}) {
                return Fail();
            }
            const uint32_t parent = Find(input.parent);
            if (parent == i) {
                return Fail(Reason::Cycle, Status::Conflict);
            }
            if (parent == kNone || request.nodes[parent].markerOnly) {
                return Missing();
            }
            nodes[i].parent = parent;
        }
    }
    for (uint32_t i = 0; i < request.componentCount; ++i) {
        const Outcome result = Bind(i);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    return {};
}

Outcome Decoder::Bind(uint32_t index) noexcept {
    const PrefabComponent& input = request.components[index];
    location = {input.origin, input.type, input.localId};
    const uint32_t owner = Find(input.origin);
    if (owner == kNone || request.nodes[owner].markerOnly) {
        return Missing();
    }
    const bool attached = input.source == PrefabSource::Attached;
    const bool image = input.source == PrefabSource::Image;
    if (!input.type || input.type == kPrefab || input.type == kTexture || !input.localId ||
        (!attached && !image && input.source != PrefabSource::Component) ||
        image != (input.imageField != 0) || (!attached && (input.fields || input.fieldCount)) ||
        (input.fieldCount && !input.fields)) {
        return Fail();
    }
    Placement& placement = nodes[owner];
    for (uint32_t i = placement.firstComponent; i != kNone; i = components[i].next) {
        const PrefabComponent& peer = request.components[i];
        if (input.localId == peer.localId) {
            return Duplicate();
        }
        if (!attached && peer.source == input.source && (image || peer.type == input.type)) {
            return Fail(Reason::Ambiguous, Status::Conflict);
        }
    }
    if (!attached) {
        const SourceKey key{input.origin.asset, input.origin.node, image ? kPrefab : input.type};
        if (const uint32_t* first = sources.Find(key)) {
            const PrefabComponent& peer = request.components[*first];
            if (peer.localId != input.localId || peer.type != input.type || peer.imageField != input.imageField) {
                return Fail(Reason::Ambiguous, Status::Conflict);
            }
        } else if (sources.TryInsert(key, index) != decltype(sources)::MapStatus::Ok) {
            return detail::Full();
        }
    }
    if (!components.TryEmplaceBack(allocator, owner, placement.firstComponent)) {
        return detail::Full();
    }
    placement.firstComponent = index;
    components[index].matched = attached;
    for (uint32_t i = 0; i < input.fieldCount; ++i) {
        const Outcome result = Merge(index, input.fields[i], PrefabLayer::Template);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    return {};
}

Outcome Decoder::Enter(uint64_t asset, Array<Cursor>& stack) noexcept {
    Block* source = assets.Find(asset);
    if (!source) {
        return Missing();
    }
    if (source->active) {
        return Fail(Reason::Cycle, Status::Conflict);
    }
    Cursor cursor{};
    cursor.entry = location;
    if (!cursor.Open(*source)) {
        location = {{request.root, asset}};
        return Fail();
    }
    if (!detail::Grow(stack) || !stack.TryPushBack(cursor)) {
        return detail::Full();
    }
    source->active = true;
    return {};
}

Outcome Decoder::Expand() noexcept {
    // An iterative traversal follows only real block edges. Each nonempty
    // descent has to consume a distinct requested node before expanding again.
    Array<Cursor> stack(allocator);
    Array<uint64_t> sites(allocator);
    location = {{request.root, request.root}};
    Outcome result = Enter(request.root, stack);
    while (result.status == Status::Ok && !stack.IsEmpty()) {
        Cursor& cursor = stack[stack.Size() - 1];
        if (cursor.node == cursor.nodeCount) {
            if (cursor.component != cursor.componentCount || cursor.field != cursor.fieldCount) {
                location = cursor.entry;
                return Fail();
            }
            cursor.block->active = false;
            stack.PopBack();
            sites.PopBack();
            continue;
        }
        uint64_t child = 0;
        result = DecodeNode(cursor, sites, child);
        if (result.status == Status::Ok && child) {
            if (!detail::Grow(sites) || !sites.TryPushBack(location.origin.node)) {
                return detail::Full();
            }
            result = Enter(child, stack);
        }
    }
    if (result.status != Status::Ok) {
        return result;
    }
    for (uint32_t i = 0; i < request.nodeCount; ++i) {
        if (!nodes[i].matched) {
            location = {request.nodes[i].origin};
            return Missing();
        }
    }
    for (uint32_t i = 0; i < request.componentCount; ++i) {
        if (!components[i].matched) {
            const PrefabComponent& input = request.components[i];
            location = {input.origin, input.type, input.localId};
            return Missing();
        }
    }
    return {};
}

Outcome Decoder::DecodeNode(Cursor& cursor, const Array<uint64_t>& path, uint64_t& child) noexcept {
    const uint8_t* row = cursor.nodes + cursor.node++ * 16;
    const uint64_t asset = cursor.block->input->guid;
    const Origin origin{request.root, asset, Read64(row), path.Data(), static_cast<uint32_t>(path.Size())};
    const uint32_t owner = Find(origin);
    if (owner == kNone) {
        // The traversal path belongs to the temporary stack. Diagnose the
        // containing edge if the request has no origin we could safely borrow.
        location = cursor.entry;
        if (path.IsEmpty()) {
            location.origin.node = origin.node;
        }
        return Missing();
    }
    const PrefabNode& input = request.nodes[owner];
    location = {input.origin};
    if (nodes[owner].matched) {
        return Duplicate();
    }
    nodes[owner].matched = true;
    const uint32_t count = Read32(row + 12);
    if (!count || Read32(row + 8) != cursor.component || count > cursor.componentCount - cursor.component) {
        return Fail();
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* component = cursor.components + cursor.component++ * 16;
        const uint64_t type = Read64(component);
        const uint32_t fields = Read32(component + 12);
        location = {input.origin, type};
        if (!type || type == kTexture || (i == 0) != (type == kPrefab) ||
            Read32(component + 8) != cursor.field || fields > cursor.fieldCount - cursor.field) {
            return Fail();
        }
        const Outcome result = DecodeFields(cursor, owner, type, fields, child);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    if (input.markerOnly && (!child || count != 1)) {
        return Fail();
    }
    if (child) {
        location = {input.origin, kPrefab, 0, 2};
    }
    return {};
}

Outcome Decoder::Match(uint32_t owner, uint64_t type, uint32_t& index) noexcept {
    for (uint32_t i = nodes[owner].firstComponent; i != kNone; i = components[i].next) {
        const PrefabComponent& candidate = request.components[i];
        if (type == kPrefab ? candidate.source == PrefabSource::Image
                            : candidate.source == PrefabSource::Component && candidate.type == type) {
            location.type = candidate.type;
            location.localId = candidate.localId;
            if (components[i].matched) {
                return Fail(Reason::Ambiguous, Status::Conflict);
            }
            index = i;
            components[i].matched = true;
            return {};
        }
    }
    return Missing();
}

Outcome Decoder::DecodeFields(Cursor& cursor, uint32_t owner, uint64_t type, uint32_t count, uint64_t& child) noexcept {
    const bool intrinsic = type == kPrefab;
    uint32_t index = kNone;
    if (!intrinsic) {
        const Outcome match = Match(owner, type, index);
        if (match.status != Status::Ok) {
            return match;
        }
    }
    uint64_t previous = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* row = cursor.fields + cursor.field++ * 32;
        const uint64_t id = Read64(row);
        const uint64_t target = Read64(row + 8);
        const uint64_t value = Read64(row + 16);
        const uint8_t kind = row[24];
        const uint8_t present = row[25];
        if (intrinsic) {
            location = {request.nodes[owner].origin, kPrefab};
        }
        location.field = id;
        if (id <= previous || present > 1 || (Read64(row + 24) >> 16)) {
            return Fail();
        }
        previous = id;
        if (intrinsic && id == 2) {
            if (kind != 2 || !target || present || value) {
                return Fail();
            }
            child = target;
            continue;
        }
        Field field{};
        field.id = id;
        if (intrinsic) {
            if (id != 1 || kind != 1 || !present) {
                return Fail();
            }
            const Outcome match = Match(owner, type, index);
            if (match.status != Status::Ok) {
                return match;
            }
            field.id = request.components[index].imageField;
        }
        if (kind == 1) {
            if (!target || (!present && value)) {
                return Fail();
            }
            field.kind = FieldKind::Texture;
            field.texture = {target, value, present};
        } else {
            if (target || present || value > UINT32_MAX) {
                return Fail();
            }
            const uint32_t bits = static_cast<uint32_t>(value);
            if (kind == 4) {
                field.kind = FieldKind::UInt32;
                field.integer = bits;
            } else if (kind == 3 && (bits & 0x7f800000u) != 0x7f800000u) {
                static_assert(sizeof(field.scalar) == sizeof(bits));
                memcpy(&field.scalar, &bits, sizeof(bits));
            } else {
                return Fail();
            }
        }
        Array<Value>& values = components[index].values;
        if (!detail::Grow(values) || !values.TryPushBack(Value{field})) {
            return detail::Full();
        }
    }
    return {};
}

Outcome Decoder::Merge(uint32_t index, const PrefabValue& input, PrefabLayer layer) noexcept {
    const Field& field = input.field;
    location.field = field.id;
    if (!field.id || field.target.draft != Draft{}) {
        return Fail();
    }
    Value value{field, kNone, layer};
    if (field.kind == FieldKind::Entity) {
        if (!Empty(input.internalTarget)) {
            if (field.target.ref != EntityRef{}) {
                return Fail();
            }
            value.target = Find(input.internalTarget);
            if (value.target == kNone || request.nodes[value.target].markerOnly) {
                return Missing();
            }
        } else if (field.target.ref == EntityRef{}) {
            return Missing();
        }
    } else {
        if (!Empty(input.internalTarget) || field.target.ref != EntityRef{}) {
            return Fail();
        }
        if (field.kind == FieldKind::Texture) {
            if (!field.texture.guid || field.texture.hasLocalId > 1 ||
                (!field.texture.hasLocalId && field.texture.localId)) {
                return Fail();
            }
        } else if (field.kind == FieldKind::Float32) {
            if (!IsFiniteFloat(field.scalar)) {
                return Fail();
            }
        } else if (field.kind != FieldKind::UInt32) {
            return Fail();
        }
    }
    Array<Value>& values = components[index].values;
    for (Value& slot : values) {
        if (slot.field.id == field.id) {
            if (slot.layer == layer) {
                return Duplicate();
            }
            if (slot.field.kind != field.kind) {
                return Fail();
            }
            slot = value;
            return {};
        }
    }
    return detail::Grow(values) && values.TryPushBack(value) ? Outcome{} : detail::Full();
}

Outcome Decoder::ApplyOverrides() noexcept {
    // Merge low to high even when the caller supplies an interleaved list.
    constexpr PrefabLayer layers[] = {PrefabLayer::Placement, PrefabLayer::Scene, PrefabLayer::Argument};
    for (const PrefabLayer layer : layers) {
        for (uint32_t i = 0; i < request.overrideCount; ++i) {
            const PrefabOverride& input = request.overrides[i];
            if (input.layer == PrefabLayer::Template || input.layer > PrefabLayer::Argument) {
                location = {input.origin, input.type, input.localId, input.value.field.id, input.layer};
                return Fail();
            }
            if (input.layer != layer) {
                continue;
            }
            location = {input.origin, input.type, input.localId, input.value.field.id, input.layer};
            const uint32_t owner = Find(input.origin);
            if (owner == kNone) {
                return Missing();
            }
            uint32_t index = nodes[owner].firstComponent;
            while (index != kNone && (request.components[index].type != input.type ||
                                      request.components[index].localId != input.localId)) {
                index = components[index].next;
            }
            if (index == kNone) {
                return Missing();
            }
            const Outcome result = Merge(index, input.value, layer);
            if (result.status != Status::Ok) {
                return result;
            }
        }
    }
    return {};
}

Outcome Decoder::Stage(Store& store, Edit edit) noexcept {
    Draft collection{};
    location = {{request.root, request.root}};
    Outcome result = StageCollection(store, edit, request.root, collection);
    if (result.status != Status::Ok) {
        return result;
    }
    for (uint32_t i = 0; i < request.nodeCount; ++i) {
        const PrefabNode& input = request.nodes[i];
        if (input.markerOnly) {
            continue;
        }
        location = {input.origin};
        EntityDesc desc{};
        desc.owner.draft = collection;
        desc.parent.ref = input.externalParent;
        if (nodes[i].parent != kNone) {
            desc.parent.draft = nodes[nodes[i].parent].draft;
        }
        desc.local = input.local;
        desc.origin = input.origin;
        result = StageEntity(store, edit, desc, nodes[i].draft);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    // World has now issued all entity drafts. The temporary field buffer is
    // reused only after StageComponent has copied each complete definition.
    Array<Field> fields(allocator);
    for (uint32_t i = 0; i < request.componentCount; ++i) {
        const PrefabComponent& input = request.components[i];
        const ComponentPlan& plan = components[i];
        location = {input.origin, input.type, input.localId};
        fields.Clear();
        if (!fields.Reserve(plan.values.Size())) {
            return detail::Full();
        }
        for (const Value& value : plan.values) {
            Field field = value.field;
            if (value.target != kNone) {
                field.target.draft = nodes[value.target].draft;
            }
            if (!fields.TryPushBack(field)) {
                return detail::Full();
            }
        }
        const EntityTarget entity{{}, nodes[plan.node].draft};
        const ComponentDesc desc{entity, input.type, input.localId, fields.Data(),
                                 static_cast<uint32_t>(fields.Size())};
        Draft draft{};
        result = StageComponent(store, edit, desc, draft);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    return {};
}

} // namespace

Outcome PreparePrefab(Store& store, WorldRef world, const PrefabRequest& request,
                      Edit& out, PrefabLocation& failure) noexcept {
    failure = {};
    Outcome result = detail::Access(store, true);
    if (result.status == Status::Ok) {
        result = detail::ValidateWorld(store, world, {{world}});
    }
    if (result.status != Status::Ok) {
        return result;
    }
    Decoder decoder(request, failure, store.heap.Context());
    result = decoder.Index();
    if (result.status == Status::Ok) {
        result = decoder.Expand();
    }
    if (result.status == Status::Ok) {
        result = decoder.ApplyOverrides();
    }
    if (result.status != Status::Ok) {
        return result;
    }
    failure = {};
    Edit edit{};
    result = Begin(store, world, edit);
    if (result.status != Status::Ok) {
        return result;
    }
    result = decoder.Stage(store, edit);
    if (result.status != Status::Ok) {
        const Outcome discarded = Discard(store, edit);
        return discarded.status == Status::Ok ? result : discarded;
    }
    // Staging copied the source definitions. A later rebind can update live
    // bindings but cannot reconstruct this edit from the new directory.
    store.worlds[world.slot].value->prefabEdit = true;
    out = edit;
    failure = {};
    return {};
}

PrefabLocation LocatePrefab(const PrefabRequest& request, const Outcome& result) noexcept {
    if (result.status == Status::Ok || result.index == kNone || (request.nodeCount && !request.nodes) ||
        (request.componentCount && !request.components) || (request.overrideCount && !request.overrides)) {
        return {};
    }
    if (result.index == 0) {
        return {{request.root, request.root}};
    }
    uint32_t index = result.index - 1;
    for (uint32_t i = 0; i < request.nodeCount; ++i) {
        if (!request.nodes[i].markerOnly) {
            if (!index) {
                return {request.nodes[i].origin};
            }
            --index;
        }
    }
    if (index >= request.componentCount) {
        return {};
    }
    const PrefabComponent& component = request.components[index];
    PrefabLocation location{component.origin, component.type, component.localId, result.field};
    for (uint32_t i = 0; i < request.overrideCount; ++i) {
        const PrefabOverride& input = request.overrides[i];
        if (input.type == component.type && input.localId == component.localId &&
            input.value.field.id == result.field && input.layer > location.layer &&
            Same(input.origin, component.origin)) {
            location.layer = input.layer;
        }
    }
    return location;
}

} // namespace nova::world
