#include "scene.hpp"
#include "suite.hpp"

#include <new>

namespace check {
namespace {

constexpr uint64_t kSprite = 0xb720000000000010ULL;
constexpr uint64_t kTexture = 1;
constexpr w::TextureKey kInitial{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};

// Each successful preparation owns its field until retire. An update stages a
// replacement on the same component and leaves the old texture live on failure.
Status Prepare(void*, const void*, const w::Field* fields, uint32_t count, void*& fresh, uint64_t& failed) noexcept {
    if (fresh || !fields || count != 1 || fields->id != kTexture || fields->kind != w::FieldKind::Texture ||
        !fields->texture.guid || fields->texture.hasLocalId != 1 || fields->texture.localId != kInitial.localId ||
        fields->texture.variant != kInitial.variant) {
        failed = kTexture;
        return Status::Invalid;
    }
    fresh = new (std::nothrow) w::Field(*fields);
    return fresh ? Status::Ok : Status::Capacity;
}

Status Read(void*, const void* instance, const w::Field*& fields, uint32_t& count) noexcept {
    fields = static_cast<const w::Field*>(instance);
    count = 1;
    return Status::Ok;
}

void RetireSprite(void*, void* instance) noexcept {
    delete static_cast<w::Field*>(instance);
}

bool Matches(w::Store& store, w::ComponentRef sprite, w::TextureKey texture) noexcept {
    w::WorldInfo info{};
    w::ComponentView view{};
    return w::QueryWorld(store, sprite.entity.world, info).status == Status::Ok && !info.advances &&
           info.entities == 1 && info.components == 1 && w::ReadComponent(store, sprite, view).status == Status::Ok &&
           view.ref == sprite && view.localId == 11 && view.fieldCount == 1 && view.fields[0].id == kTexture &&
           view.fields[0].texture == texture && view.bindingCount == 1 && view.bindings[0].field == kTexture &&
           view.bindings[0].binding.key == texture && view.bindings[0].binding.lease;
}

} // namespace

void ScenePair::Configure(Suite& s) noexcept {
    m_type = {kSprite, false, nullptr, Prepare, Read, RetireSprite};
    s.worlds.types = &m_type;
    s.worlds.typeCount = 1;
}

bool ScenePair::Spawn(Suite& s, uint32_t index) noexcept {
    auto& store = s.Worlds();
    NOVA_CHECK(w::OpenWorld(store, m_worlds[index]).status == Status::Ok);
    w::Edit edit{};
    NOVA_CHECK(w::Begin(store, m_worlds[index], edit).status == Status::Ok);
    w::Draft entity{}, component{};
    w::EntityDesc node{};
    node.local = {16, 0, index ? 16.0f : 0.0f, 0, 16, 0};
    NOVA_CHECK(w::StageEntity(store, edit, node, entity).status == Status::Ok);
    const w::Field field{kTexture, w::FieldKind::Texture, 0, kInitial};
    NOVA_CHECK(w::StageComponent(store, edit, {{{}, entity}, kSprite, 11, &field, 1}, component).status == Status::Ok);
    w::Published out[2]{};
    uint32_t count = 0;
    NOVA_CHECK(w::Commit(store, edit, out, 2, count).status == Status::Ok && count == 2);
    sprites[index] = out[1].component;
    NOVA_CHECK(sprites[index].entity == out[0].entity && out[0].entity.world == m_worlds[index]);
    return Matches(store, sprites[index], kInitial);
}

bool ScenePair::Open(Suite& s) noexcept {
    NOVA_CHECK(s.worlds.store && !m_worlds[0].generation && !m_worlds[1].generation);
    if (!Spawn(s, 0) || !Spawn(s, 1)) {
        Close(s);
        return false;
    }
    return true;
}

bool ScenePair::Update(Suite& s, uint32_t index, w::TextureKey texture) noexcept {
    NOVA_CHECK(index < 2 && s.worlds.store && m_worlds[index].generation);
    auto& store = s.Worlds();
    w::Edit edit{};
    NOVA_CHECK(w::Begin(store, m_worlds[index], edit).status == Status::Ok);
    const w::Field field{kTexture, w::FieldKind::Texture, 0, texture};
    uint32_t created = 0;
    if (w::StageField(store, edit, sprites[index], field).status != Status::Ok ||
        w::Commit(store, edit, nullptr, 0, created).status != Status::Ok) {
        NOVA_CHECK(w::Discard(store, edit).status == Status::Ok);
        return false;
    }
    return !created && Matches(store, sprites[index], texture);
}

bool ScenePair::Draw(Suite& s) noexcept {
    NOVA_CHECK(s.worlds.store && s.visible && s.visible <= 2);
    w::DrawSpan spans[2]{};
    uint32_t captured = 0;
    for (; captured < s.visible; ++captured) {
        auto& scene = spans[captured].scene;
        if (w::Capture(s.Worlds(), m_worlds[captured], scene.snapshot).status != Status::Ok) {
            break;
        }
        scene.component = sprites[captured];
        scene.textureField = kTexture;
    }
    const w::DrawView view{1, 1, 1, 0, spans, captured};
    bool ok = captured == s.visible && s.Draw(&view, 1);
    // Even a rejected second capture or submission must return every reader.
    while (captured) {
        const auto snapshot = spans[--captured].scene.snapshot;
        if (w::ReleaseSnapshot(s.Worlds(), snapshot).status != Status::Ok) {
            ok = false;
        }
    }
    return ok;
}

bool ScenePair::Close(Suite& s) noexcept {
    bool ok = true;
    for (uint32_t i = 2; i > 0; --i) {
        auto& world = m_worlds[i - 1];
        if (!world.generation) {
            continue;
        }
        if (!s.worlds.store || w::CloseWorld(s.Worlds(), world).status != Status::Ok) {
            ok = false;
            continue;
        }
        world = {};
        sprites[i - 1] = {};
    }
    return ok;
}

} // namespace check
