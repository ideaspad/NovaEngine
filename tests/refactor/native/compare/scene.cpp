#include "scene.hpp"

namespace fixture {
namespace {
namespace w = nova::world;
using nova::Status;

constexpr uint64_t kSprite = 0xb720000000000010ull;
constexpr uint64_t kTexture = 1;

// Only transforms change during the run. The immutable fields live in fixed slots.
Status Prepare(void* context, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
               uint64_t& failed) noexcept {
    if (previous || fresh || count != 1 || !fields || fields->id != kTexture || fields->kind != w::FieldKind::Texture ||
        !fields->texture.guid) {
        failed = kTexture;
        return Status::Invalid;
    }
    auto* slots = static_cast<w::Field*>(context);
    for (uint32_t i = 0; i < Scene::kCapacity; ++i) {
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

bool StageSprites(w::Store& store, w::Edit edit, w::TextureKey texture, uint32_t count) noexcept {
    const w::Field field{kTexture, w::FieldKind::Texture, 0, texture};
    for (uint32_t i = 0; i < count; ++i) {
        w::Draft entity{}, component{};
        if (w::StageEntity(store, edit, {}, entity).status != Status::Ok ||
            w::StageComponent(store, edit, {{{}, entity}, kSprite, i + 1, &field, 1}, component).status != Status::Ok) {
            return false;
        }
    }
    return true;
}

bool Same(const w::Matrix& a, const w::Matrix& b) noexcept {
    return a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02 && a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12;
}

// Creation order is the common case. Snapshot arrays may use a different physical order.
template <class View, class Ref> const View* Find(const View* views, uint32_t count, uint32_t hint, Ref ref) noexcept {
    if (views[hint].ref == ref) {
        return &views[hint];
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (views[i].ref == ref) {
            return &views[i];
        }
    }
    return nullptr;
}
} // namespace

void Scene::Configure(w::ServiceConfig& config) noexcept {
    m_type = {kSprite, false, m_fields, Prepare, Read, Retire};
    config.types = &m_type;
    config.typeCount = 1;
}

bool Scene::Open(w::Store& store, w::TextureKey texture, uint32_t count) noexcept {
    if (!count || count > kCapacity || m_world.generation || w::OpenWorld(store, m_world).status != Status::Ok) {
        return false;
    }
    w::Edit edit{};
    w::Published created[2 * kCapacity]{};
    uint32_t written = 0;
    if (w::Begin(store, m_world, edit).status != Status::Ok || !StageSprites(store, edit, texture, count) ||
        w::Commit(store, edit, created, 2 * count, written).status != Status::Ok) {
        if (edit.serial) {
            static_cast<void>(w::Discard(store, edit));
        }
        static_cast<void>(Close(store));
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const w::ComponentRef sprite = created[2 * i + 1].component;
        if (written != 2 * count || sprite.entity != created[2 * i].entity || sprite.entity.world != m_world ||
            sprite.type != kSprite) {
            static_cast<void>(Close(store));
            return false;
        }
        m_sprites[i] = sprite;
    }
    m_count = count;
    m_texture = texture;
    return true;
}

bool Scene::Update(w::Store& store, const w::Matrix* transforms) noexcept {
    w::Edit edit{};
    if (!transforms || !m_count || w::Begin(store, m_world, edit).status != Status::Ok) {
        return false;
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        if (w::StageTransform(store, edit, {m_sprites[i].entity}, transforms[i]).status != Status::Ok) {
            static_cast<void>(w::Discard(store, edit));
            return false;
        }
    }
    uint32_t created = 0;
    if (w::Commit(store, edit, nullptr, 0, created).status != Status::Ok) {
        static_cast<void>(w::Discard(store, edit));
        return false;
    }
    return created == 0;
}

bool Scene::Capture(w::Store& store, w::SceneDraw* rows) noexcept {
    if (!rows || !m_count || m_snapshots == UINT32_MAX) {
        return false;
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        if (rows[i].snapshot.serial) {
            return false;
        }
    }
    w::Snapshot snapshot{};
    if (w::Capture(store, m_world, snapshot).status != Status::Ok) {
        return false;
    }
    ++m_snapshots;
    for (uint32_t i = 0; i < m_count; ++i) {
        rows[i] = {snapshot, m_sprites[i], kTexture};
    }
    return true;
}

bool Scene::Release(w::Store& store, w::SceneDraw* rows) noexcept {
    if (!rows || !m_snapshots || !rows[0].snapshot.serial) {
        return false;
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        if (rows[i].snapshot.world != m_world || rows[i].snapshot.serial != rows[0].snapshot.serial) {
            return false;
        }
    }
    if (w::ReleaseSnapshot(store, rows[0].snapshot).status != Status::Ok) {
        return false;
    }
    --m_snapshots;
    for (uint32_t i = 0; i < m_count; ++i) {
        rows[i] = {};
    }
    return true;
}

bool Scene::Check(w::Store& store, const w::SceneDraw* rows, const w::Matrix* transforms) const noexcept {
    w::SnapshotView view{};
    if (!rows || !transforms || !m_count || w::ReadSnapshot(store, rows[0].snapshot, view).status != Status::Ok ||
        view.info.entities != m_count || view.info.components != m_count || !view.entities || !view.components) {
        return false;
    }
    for (uint32_t i = 0; i < m_count; ++i) {
        const w::SceneDraw& draw = rows[i];
        if (draw.snapshot.world != m_world || draw.snapshot.serial != rows[0].snapshot.serial ||
            draw.component != m_sprites[i] || draw.textureField != kTexture) {
            return false;
        }
        const auto* entity = Find(view.entities, m_count, i, draw.component.entity);
        const auto* sprite = Find(view.components, m_count, i, draw.component);
        if (!entity || !Same(entity->local, transforms[i]) || !Same(entity->world, transforms[i]) || !sprite ||
            sprite->localId != i + 1 || sprite->fieldCount != 1 || !sprite->fields ||
            sprite->fields[0].id != kTexture || sprite->fields[0].kind != w::FieldKind::Texture ||
            sprite->fields[0].texture != m_texture || sprite->bindingCount != 1 || !sprite->bindings ||
            sprite->bindings[0].field != kTexture || !sprite->bindings[0].binding.lease ||
            sprite->bindings[0].binding.key != m_texture) {
            return false;
        }
    }
    return true;
}

bool Scene::Info(w::Store& store, w::WorldInfo& info) const noexcept {
    return m_count && w::QueryWorld(store, m_world, info).status == Status::Ok && info.entities == m_count &&
           info.components == m_count;
}

bool Scene::Close(w::Store& store) noexcept {
    if (!m_world.generation) {
        return true;
    }
    if (m_snapshots || w::CloseWorld(store, m_world).status != Status::Ok) {
        return false;
    }
    m_world = {};
    m_count = 0;
    for (const auto& field : m_fields) {
        if (field.id) {
            return false;
        }
    }
    return true;
}
} // namespace fixture
