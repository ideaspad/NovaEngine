#include "../app.hpp"

#include <string.h>

namespace sample_app {
namespace {

constexpr r::Key kMain{0xc300000000000021ULL, 0, 0, r::Kind::Prefab};
constexpr r::Key kPreview{0xc300000000000022ULL, 0, 0, r::Kind::Prefab};
constexpr r::Key kLayout{0xc300000000000023ULL, 0, 0, r::Kind::Prefab};
constexpr uint64_t kSpriteType = 0xb720000000000010ULL;
constexpr w::TextureKey kInitial{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};
constexpr uint32_t kStates[]{0xa5010001u, 0xa5010002u, 0xa5010003u};

// A and B have identical public keys. Only A's starting slice is red.
bool InitialImage(r::Store& resources, const r::Version& version) noexcept {
    r::Lease lease{};
    if (r::Acquire(resources, kBlade, version, lease).status != Status::Ok) {
        return false;
    }
    r::View view{};
    const bool red = r::Read(resources, lease, view).status == Status::Ok && view.pixels && !view.x && !view.y &&
                     view.sliceWidth == 1 && view.sliceHeight == 1 && view.pixels[0] == 255 && !view.pixels[1] &&
                     !view.pixels[2] && view.pixels[3] == 255;
    return r::Release(resources, lease).status == Status::Ok && red;
}

// Startup owns this synchronous pack read. Withdraw the completion before
// taking a separate lease, so opening the scene consumes no game frame.
bool Load(r::Store& resources, const r::Key& key, const r::Version& version) noexcept {
    r::Stats stats{};
    if (r::Inspect(resources, stats).status != Status::Ok || stats.work) {
        return false;
    }
    const r::Listener listener{
        nullptr,
        key.guid,
        version.mount,
        nullptr,
        [](void*, nova::RequestToken, const r::Notice& notice) noexcept { return notice.result.status; },
        [](void*, nova::RequestToken, Status) noexcept {}};
    nova::RequestToken request{};
    if (r::Request(resources, key, listener, request).status != Status::Ok) {
        return false;
    }
    r::Ticket ticket{};
    uint32_t processed = 0;
    const bool read = r::TakeWork(resources, ticket).status == Status::Ok &&
                      r::RunWork(resources, ticket).status == Status::Ok &&
                      r::PumpReads(resources, 1, processed).status == Status::Ok && processed == 1;
    return r::Cancel(resources, request).status == Status::Ok && read;
}

bool ReadBlock(r::Store& resources, const r::Version& version, const r::Key& key, r::Lease& lease,
               w::PrefabBlock& block) noexcept {
    auto result = r::Acquire(resources, key, version, lease);
    if (result.fault == r::Fault::NotResident && Load(resources, key, version)) {
        result = r::Acquire(resources, key, version, lease);
    }
    r::View view{};
    if (result.status != Status::Ok || r::Read(resources, lease, view).status != Status::Ok) {
        return false;
    }
    block = {key.guid, view.data, view.bytes};
    return true;
}

constexpr w::Matrix Placement(bool right) noexcept {
    return {16, 0, right ? 16.0f : 0.0f, 0, 16, 0};
}

bool Stage(w::Store& store, w::WorldRef world, const w::PrefabBlock* blocks, bool right, w::Edit& edit) noexcept {
    w::PrefabLocation location{};
    const uint64_t root = blocks[0].guid;
    if (root != kLayout.guid) {
        const w::Origin origin{root, root, 1};
        const w::PrefabNode node{origin, {}, {}, Placement(right)};
        const w::PrefabComponent sprite{origin, kSpriteType, 11, w::PrefabSource::Image, 1};
        const w::PrefabRequest request{root, blocks, 1, &node, 1, &sprite, 1};
        return w::PreparePrefab(store, world, request, edit, location).status == Status::Ok;
    }

    // Placement is project policy. Site 10 is a pure inclusion. Site 20 also owns
    // an image, so it needs a temporary component until its decoded value is checked.
    constexpr uint64_t sites[]{10, 20};
    const w::Origin parent{root, root, 20};
    const w::Origin sibling{root, kPreview.guid, 1, sites, 1};
    const w::Origin preview{root, kPreview.guid, 1, sites + 1, 1};
    const w::PrefabNode nodes[]{{{root, root, 10}, {}, {}, {}, true},
                                {parent},
                                {sibling, {}, {}, Placement(false)},
                                {preview, {}, {}, Placement(true)}};
    const w::PrefabComponent sprites[]{{parent, kSpriteType, 12, w::PrefabSource::Image, 1},
                                       {sibling, kSpriteType, 11, w::PrefabSource::Image, 1},
                                       {preview, kSpriteType, 11, w::PrefabSource::Image, 1}};
    const w::PrefabOverride placement{
        preview, kSpriteType, 11, w::PrefabLayer::Placement, {{1, w::FieldKind::Texture, 0, kInitial}}};
    const w::PrefabRequest request{root, blocks, 2, nodes, 4, sprites, 3, &placement, 1};
    return w::PreparePrefab(store, world, request, edit, location).status == Status::Ok;
}

bool InitialLease(w::Store& store, w::ComponentRef sprite, const r::Version& version, uint64_t& lease) noexcept {
    w::ComponentView view{};
    if (w::ReadComponent(store, sprite, view).status != Status::Ok || view.bindingCount != 1 ||
        view.bindings[0].field != 1) {
        return false;
    }
    const auto& binding = view.bindings[0].binding;
    lease = binding.lease;
    return lease && binding.key == kInitial && binding.version.runtime == version.runtime &&
           binding.version.mount == version.mount && binding.version.device == version.device &&
           !memcmp(binding.version.revision, version.revision.bytes, sizeof(binding.version.revision));
}

bool State(w::Store& store, w::Edit edit, w::ComponentRef sprite, uint32_t value) noexcept {
    w::Field field{2, w::FieldKind::UInt32};
    field.integer = value;
    return w::StageField(store, edit, sprite, field).status == Status::Ok;
}

bool Spawn(ScenePair& pair, uint32_t index, r::Store& resources, const r::Version& version, w::Store& store) noexcept {
    auto& world = pair.worlds[index];
    if (w::OpenWorld(store, world).status != Status::Ok || world.runtime != version.runtime) {
        return false;
    }
    const bool layout = index == 1 && pair.nested;
    const auto& root = layout ? kLayout : (index ? kPreview : kMain);
    r::Lease leases[2]{};
    w::PrefabBlock blocks[2]{};
    w::Edit edit{};
    bool staged = ReadBlock(resources, version, root, leases[0], blocks[0]) &&
                  (!layout || ReadBlock(resources, version, kPreview, leases[1], blocks[1])) &&
                  Stage(store, world, blocks, index == 1, edit);
    for (auto& lease : leases) {
        if (lease.serial && r::Release(resources, lease).status != Status::Ok) {
            staged = false;
        }
    }

    // Commit returns the collection, non-marker entities, then the component
    // table in request order. The last row is always the displayed sprite.
    w::Published out[7]{};
    uint32_t count = 0;
    if (!staged || w::Commit(store, edit, out, 7, count).status != Status::Ok || count != (layout ? 7u : 3u)) {
        return false;
    }
    pair.collections[index] = out[0].collection;
    pair.sprites[index] = out[count - 1].component;

    w::Edit setup{};
    if (w::Begin(store, world, setup).status != Status::Ok) {
        return false;
    }
    if (layout) {
        const auto parent = out[4].component;
        uint64_t temporary = 0;
        // P's placement must agree with the authored image. Retire it before
        // exposing this scene, leaving one live binding to update at site 20.
        if (!InitialLease(store, parent, version, temporary) ||
            w::StageRemove(store, setup, parent).status != Status::Ok) {
            return false;
        }
        pair.sibling = out[5].component;
        if (!State(store, setup, pair.sibling, kStates[2])) {
            return false;
        }
    }
    return State(store, setup, pair.sprites[index], kStates[index]) &&
           w::Commit(store, setup, nullptr, 0, count).status == Status::Ok && !count &&
           InitialLease(store, pair.sprites[index], version, pair.leases[index]) &&
           (!layout || InitialLease(store, pair.sibling, version, pair.siblingLease));
}

} // namespace

bool ScenePair::OpenUpdate(r::Store& resources, w::Store& store) noexcept {
    r::MountInfo mount{};
    if (worlds[0].generation || worlds[1].generation || snapshots[0].serial || snapshots[1].serial ||
        r::Current(resources, mount).status != Status::Ok || mount.profile != r::Profile::Development ||
        mount.entries != (nested ? 5u : 3u) || !InitialImage(resources, mount.version)) {
        return false;
    }
    sibling = {};
    siblingLease = 0;
    w::TextureUpdate target{};
    uint32_t states[3]{};
    if (!Spawn(*this, 0, resources, mount.version, store) || !Spawn(*this, 1, resources, mount.version, store) ||
        !InspectUpdate(store, target, states) || target.before.key != kInitial || target.before.lease != leases[1] ||
        states[0] != kStates[0] || states[1] != kStates[1] || states[2] != (nested ? kStates[2] : 0u)) {
        // Closing both worlds also discards a partially staged initialization.
        if (Close(store)) {
            sibling = {};
            siblingLease = 0;
        }
        return false;
    }
    return true;
}

bool ScenePair::CaptureUpdate(w::Store& store) noexcept {
    w::TextureUpdate target{};
    uint32_t states[3]{};
    if (snapshots[0].serial || snapshots[1].serial || !InspectUpdate(store, target, states)) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (w::Capture(store, worlds[i], snapshots[i]).status != Status::Ok) {
            Release(store);
            return false;
        }
    }
    return true;
}

} // namespace sample_app
