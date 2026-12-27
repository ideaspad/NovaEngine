#include "app.hpp"

#include <nova/world_prefab.hpp>

#include <new>
#include <string.h>

namespace sample_app {
namespace {

using nova::Status;
constexpr uint64_t kSpriteType = 0xb720000000000010ULL;
constexpr uint64_t kImageField = 1;
constexpr uint64_t kStateField = 2;
constexpr r::Key kRoots[]{{0xc300000000000021ULL, 0, 0, r::Kind::Prefab},
                          {0xc300000000000022ULL, 0, 0, r::Kind::Prefab}};
constexpr w::TextureKey kSlice{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};
constexpr uint32_t kState[]{0xa5010001u, 0xa5010002u};

struct Sprite {
    w::Field fields[2]{{kImageField, w::FieldKind::Texture}, {kStateField, w::FieldKind::UInt32}};
};

// The prefab owns the image. Gameplay can independently write one exact UInt32.
Status PrepareSprite(void*, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
                     uint64_t& failed) noexcept {
    const uint64_t expected = previous ? kStateField : kImageField;
    if (fresh || !fields || count != 1 || fields->id != expected ||
        (previous ? fields->kind != w::FieldKind::UInt32
                  : fields->kind != w::FieldKind::Texture || fields->texture != kSlice)) {
        failed = fields && count ? fields->id : expected;
        return Status::Invalid;
    }
    auto* sprite = new (std::nothrow) Sprite;
    if (!sprite) {
        return Status::Capacity;
    }
    if (previous) {
        *sprite = *static_cast<const Sprite*>(previous);
        sprite->fields[1].integer = fields->integer;
    } else {
        sprite->fields[0].texture = fields->texture;
    }
    fresh = sprite;
    return Status::Ok;
}

Status ReadSprite(void*, const void* instance, const w::Field*& fields, uint32_t& count) noexcept {
    fields = static_cast<const Sprite*>(instance)->fields;
    count = 2;
    return Status::Ok;
}

void RetireSprite(void*, void* instance) noexcept {
    delete static_cast<Sprite*>(instance);
}

// Startup owns this one read. Pump the real pack without advancing a game
// frame, then withdraw the notification since Open reads the block itself.
bool LoadPreview(r::Store& resources, const r::Version& version) noexcept {
    r::Stats stats{};
    if (r::Inspect(resources, stats).status != Status::Ok || stats.work) {
        return false;
    }
    const r::Listener listener{
        nullptr,
        kRoots[1].guid,
        version.mount,
        nullptr,
        [](void*, nova::RequestToken, const r::Notice& notice) noexcept { return notice.result.status; },
        [](void*, nova::RequestToken, Status) noexcept {}};
    nova::RequestToken request{};
    if (r::Request(resources, kRoots[1], listener, request).status != Status::Ok) {
        return false;
    }
    r::Ticket ticket{};
    uint32_t processed = 0;
    const bool read = r::TakeWork(resources, ticket).status == Status::Ok &&
                      r::RunWork(resources, ticket).status == Status::Ok &&
                      r::PumpReads(resources, 1, processed).status == Status::Ok && processed == 1;
    return r::Cancel(resources, request).status == Status::Ok && read;
}

w::Matrix Placement(uint32_t index) noexcept {
    return {16, 0, index ? 16.0f : 0.0f, 0, 16, 0};
}

bool StagePrefab(r::Store& resources, const r::Version& version, w::Store& store, w::WorldRef world, uint32_t index,
                 w::Edit& edit) noexcept {
    const r::Key& root = kRoots[index];
    r::Lease lease{};
    auto result = r::Acquire(resources, root, version, lease);
    if (index == 1 && result.fault == r::Fault::NotResident && LoadPreview(resources, version)) {
        result = r::Acquire(resources, root, version, lease);
    }
    if (result.status != Status::Ok) {
        return false;
    }

    r::View view{};
    bool staged = false;
    if (r::Read(resources, lease, view).status == Status::Ok) {
        const w::PrefabBlock block{root.guid, view.data, view.bytes};
        const w::Origin origin{root.guid, root.guid, 1};
        const w::PrefabNode node{origin, {}, {}, Placement(index)};
        const w::PrefabComponent image{origin, kSpriteType, 11, w::PrefabSource::Image, kImageField};
        const w::PrefabRequest request{root.guid, &block, 1, &node, 1, &image, 1};
        w::PrefabLocation failure{};
        staged = w::PreparePrefab(store, world, request, edit, failure).status == Status::Ok;
    }
    // PreparePrefab owns its copies. Never hold the source while committing.
    return r::Release(resources, lease).status == Status::Ok && staged;
}

bool Spawn(ScenePair& pair, uint32_t index, r::Store& resources, const r::Version& version, w::Store& store) noexcept {
    auto& world = pair.worlds[index];
    w::Edit edit{};
    w::Published out[3]{};
    uint32_t count = 0;
    if (w::OpenWorld(store, world).status != Status::Ok || world.runtime != version.runtime ||
        !StagePrefab(resources, version, store, world, index, edit) ||
        w::Commit(store, edit, out, 3, count).status != Status::Ok || count != 3 || out[0].collection.world != world ||
        out[1].entity.world != world || out[2].component.entity != out[1].entity) {
        return false;
    }
    pair.collections[index] = out[0].collection;
    pair.sprites[index] = out[2].component;

    // This belongs to the running instance. Reloading the prefab would lose it.
    w::Field state{kStateField, w::FieldKind::UInt32};
    state.integer = kState[index];
    w::Edit update{};
    w::ComponentView view{};
    if (w::Begin(store, world, update).status != Status::Ok ||
        w::StageField(store, update, pair.sprites[index], state).status != Status::Ok ||
        w::Commit(store, update, nullptr, 0, count).status != Status::Ok || count ||
        w::ReadComponent(store, pair.sprites[index], view).status != Status::Ok || view.bindingCount != 1) {
        return false;
    }
    const auto& binding = view.bindings[0].binding;
    pair.leases[index] = binding.lease;
    return binding.version.runtime == version.runtime && binding.version.mount == version.mount &&
           binding.version.device == version.device &&
           !memcmp(binding.version.revision, version.revision.bytes, sizeof(binding.version.revision));
}

bool SamePlacement(const w::Matrix& actual, const w::Matrix& expected) noexcept {
    return actual.m00 == expected.m00 && actual.m01 == expected.m01 && actual.m02 == expected.m02 &&
           actual.m10 == expected.m10 && actual.m11 == expected.m11 && actual.m12 == expected.m12;
}

} // namespace

void ScenePair::Configure(w::ServiceConfig& config) noexcept {
    static constexpr w::TypeOps type{kSpriteType, false, nullptr, PrepareSprite, ReadSprite, RetireSprite};
    config.types = &type;
    config.typeCount = 1;
}

bool ScenePair::Open(r::Store& resources, w::Store& store) noexcept {
    r::MountInfo mount{};
    if (worlds[0].generation || worlds[1].generation || snapshots[0].serial || snapshots[1].serial ||
        r::Current(resources, mount).status != Status::Ok) {
        return false;
    }
    if (!Spawn(*this, 0, resources, mount.version, store) || !Spawn(*this, 1, resources, mount.version, store) ||
        !Validate(store)) {
        // Closing an incomplete World also discards an uncommitted prefab edit.
        Close(store);
        return false;
    }
    return true;
}

bool ScenePair::Validate(w::Store& store) const noexcept {
    w::Version shared{};
    for (uint32_t i = 0; i < 2; ++i) {
        w::WorldInfo info{};
        w::EntityView entity{};
        w::ComponentView view{};
        if (w::QueryWorld(store, worlds[i], info).status != Status::Ok || info.collections != 1 || info.entities != 1 ||
            info.components != 1 || info.revision != 2 || info.advances ||
            w::ReadEntity(store, sprites[i].entity, entity).status != Status::Ok ||
            w::ReadComponent(store, sprites[i], view).status != Status::Ok) {
            return false;
        }
        const auto& origin = entity.origin;
        const auto expected = Placement(i);
        if (entity.ref != sprites[i].entity || entity.ref.world != worlds[i] || entity.owner != collections[i] ||
            entity.parent != w::EntityRef{} || origin.root != kRoots[i].guid || origin.asset != kRoots[i].guid ||
            origin.node != 1 || origin.siteCount || !SamePlacement(entity.local, expected) ||
            !SamePlacement(entity.world, expected)) {
            return false;
        }
        if (view.ref != sprites[i] || view.ref.type != kSpriteType || view.localId != 11 || view.fieldCount != 2 ||
            view.fields[0].id != kImageField || view.fields[0].kind != w::FieldKind::Texture ||
            view.fields[0].texture != kSlice || view.fields[1].id != kStateField ||
            view.fields[1].kind != w::FieldKind::UInt32 || view.fields[1].integer != kState[i] ||
            view.bindingCount != 1 || view.bindings[0].field != kImageField) {
            return false;
        }
        const auto& binding = view.bindings[0].binding;
        if (!leases[i] || binding.lease != leases[i] || binding.key != kSlice || !binding.version.mount ||
            binding.version.runtime != worlds[i].runtime || (i && binding.version != shared)) {
            return false;
        }
        shared = binding.version;
    }
    return worlds[0] != worlds[1] && leases[0] != leases[1];
}

bool ScenePair::Capture(w::Store& store) noexcept {
    if (snapshots[0].serial || snapshots[1].serial || !Validate(store)) {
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

bool ScenePair::Release(w::Store& store) noexcept {
    bool ok = true;
    for (uint32_t i = 2; i > 0; --i) {
        auto& snapshot = snapshots[i - 1];
        if (snapshot.serial) {
            if (w::ReleaseSnapshot(store, snapshot).status == Status::Ok) {
                snapshot = {};
            } else {
                ok = false;
            }
        }
    }
    return ok;
}

bool ScenePair::Close(w::Store& store) noexcept {
    bool ok = Release(store);
    for (uint32_t i = 2; i > 0; --i) {
        const uint32_t index = i - 1;
        if (worlds[index].generation) {
            if (w::CloseWorld(store, worlds[index]).status == Status::Ok) {
                worlds[index] = {};
                collections[index] = {};
                sprites[index] = {};
                leases[index] = 0;
            } else {
                ok = false;
            }
        }
    }
    return ok;
}

} // namespace sample_app
