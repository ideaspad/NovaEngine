#include "scene.hpp"

namespace fixture {
namespace {
namespace w = nova::world;
using nova::Status;

constexpr uint64_t kSprite = 0xb720000000000010ull;
constexpr uint64_t kTexture = 1;

// This fixture creates two immutable sprites. A zero field ID marks a free slot.
Status Prepare(void* context, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
               uint64_t& failed) noexcept {
    if (previous || fresh || count != 1 || !fields || fields->id != kTexture || fields->kind != w::FieldKind::Texture ||
        !fields->texture.guid) {
        failed = kTexture;
        return Status::Invalid;
    }
    auto* slots = static_cast<w::Field*>(context);
    for (uint32_t i = 0; i < 2; ++i) {
        if (!slots[i].id) {
            slots[i] = *fields;
            fresh = &slots[i];
            return Status::Ok;
        }
    }
    return Status::Capacity;
}

Status Read(void*, const void* sprite, const w::Field*& fields, uint32_t& count) noexcept {
    fields = static_cast<const w::Field*>(sprite);
    count = 1;
    return Status::Ok;
}

void Retire(void*, void* sprite) noexcept {
    *static_cast<w::Field*>(sprite) = {};
}

bool Same(const w::Matrix& a, const w::Matrix& b) noexcept {
    return a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02 && a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12;
}

bool StagePair(w::Store& store, w::Edit edit, w::TextureKey texture, const w::Matrix* transforms) noexcept {
    const w::Field field{kTexture, w::FieldKind::Texture, 0, texture};
    for (uint32_t i = 0; i < 2; ++i) {
        w::Draft entity{}, component{};
        w::EntityDesc desc{};
        desc.local = transforms[i];
        if (w::StageEntity(store, edit, desc, entity).status != Status::Ok ||
            w::StageComponent(store, edit, {{{}, entity}, kSprite, i + 1, &field, 1}, component).status != Status::Ok) {
            return false;
        }
    }
    return true;
}
} // namespace

void Scene::Configure(w::ServiceConfig& config) noexcept {
    m_type = {kSprite, false, m_fields, Prepare, Read, Retire};
    config.types = &m_type;
    config.typeCount = 1;
}

bool Scene::Open(w::Store& store, w::TextureKey texture, const w::Matrix* transforms) noexcept {
    if (!transforms || m_world.generation || w::OpenWorld(store, m_world).status != Status::Ok) {
        return false;
    }
    w::Edit edit{};
    w::Published created[4]{};
    uint32_t count = 0;
    if (w::Begin(store, m_world, edit).status != Status::Ok || !StagePair(store, edit, texture, transforms) ||
        w::Commit(store, edit, created, 4, count).status != Status::Ok) {
        if (edit.serial) {
            static_cast<void>(w::Discard(store, edit));
        }
        static_cast<void>(Close(store));
        return false;
    }
    m_texture = texture;
    for (uint32_t i = 0; i < 2; ++i) {
        m_sprites[i] = created[2 * i + 1].component;
        m_transforms[i] = transforms[i];
    }
    w::WorldInfo info{};
    if (count != 4 || !Check(store, info)) {
        static_cast<void>(Close(store));
        return false;
    }
    return true;
}

bool Scene::Capture(w::Store& store, w::SceneDraw* pair) noexcept {
    w::Snapshot snapshot{};
    if (!pair || pair[0].snapshot.serial || pair[1].snapshot.serial ||
        w::Capture(store, m_world, snapshot).status != Status::Ok) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        pair[i] = {snapshot, m_sprites[i], kTexture};
    }
    return true;
}

bool Scene::Release(w::Store& store, w::SceneDraw* pair) noexcept {
    if (!pair || !pair[0].snapshot.serial || pair[0].snapshot.serial != pair[1].snapshot.serial ||
        pair[0].snapshot.world != pair[1].snapshot.world ||
        w::ReleaseSnapshot(store, pair[0].snapshot).status != Status::Ok) {
        return false;
    }
    pair[0] = {};
    pair[1] = {};
    return true;
}

bool Scene::Check(w::Store& store, w::WorldInfo& info) const noexcept {
    if (w::QueryWorld(store, m_world, info).status != Status::Ok || info.entities != 2 || info.components != 2 ||
        info.advances || m_sprites[0].entity == m_sprites[1].entity) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        w::EntityView entity{};
        w::ComponentView sprite{};
        if (w::ReadEntity(store, m_sprites[i].entity, entity).status != Status::Ok ||
            !Same(entity.local, m_transforms[i]) || !Same(entity.world, m_transforms[i]) ||
            w::ReadComponent(store, m_sprites[i], sprite).status != Status::Ok || sprite.localId != i + 1 ||
            sprite.fieldCount != 1 || sprite.fields[0].id != kTexture || sprite.fields[0].texture != m_texture ||
            sprite.bindingCount != 1 || sprite.bindings[0].field != kTexture ||
            sprite.bindings[0].binding.key != m_texture || !sprite.bindings[0].binding.lease) {
            return false;
        }
    }
    return true;
}

bool Scene::Close(w::Store& store) noexcept {
    if (!m_world.generation) {
        return true;
    }
    if (w::CloseWorld(store, m_world).status != Status::Ok) {
        return false;
    }
    w::WorldInfo info{};
    const bool expired = w::QueryWorld(store, m_world, info).status == Status::Stale;
    m_world = {};
    return expired && !m_fields[0].id && !m_fields[1].id;
}
} // namespace fixture
