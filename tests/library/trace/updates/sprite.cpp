#include "../app.hpp"

#include <new>

namespace sample_app {
namespace {

constexpr uint64_t kType = 0xb720000000000010ULL;
constexpr uint64_t kMain = 0xc300000000000021ULL;
constexpr uint64_t kPreview = 0xc300000000000022ULL;
constexpr uint64_t kLayout = 0xc300000000000023ULL;
constexpr uint64_t kImage = 1;
constexpr uint64_t kState = 2;
constexpr w::TextureKey kRed{kBlade.guid, kBlade.localId, kBlade.hasLocalId, kBlade.variant};
constexpr w::TextureKey kGreen{0xc300000000000013ULL, 8, 1};

struct Sprite {
    w::Field fields[2]{{kImage, w::FieldKind::Texture}, {kState, w::FieldKind::UInt32}};
};

Status Prepare(void*, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
               uint64_t& failed) noexcept {
    if (fresh || !fields || count != 1) {
        failed = fields && count ? fields->id : kImage;
        return Status::Invalid;
    }
    const bool image = fields->id == kImage && fields->kind == w::FieldKind::Texture &&
                       (fields->texture == kRed || fields->texture == kGreen);
    if (!image && !(previous && fields->id == kState && fields->kind == w::FieldKind::UInt32)) {
        failed = fields->id;
        return Status::Invalid;
    }
    auto* sprite = new (std::nothrow) Sprite;
    if (!sprite) {
        return Status::Capacity;
    }
    if (previous) {
        *sprite = *static_cast<const Sprite*>(previous);
    }
    if (image) {
        sprite->fields[0].texture = fields->texture;
    } else {
        sprite->fields[1].integer = fields->integer;
    }
    fresh = sprite;
    return Status::Ok;
}

Status Read(void*, const void* instance, const w::Field*& fields, uint32_t& count) noexcept {
    if (!instance) {
        return Status::Invalid;
    }
    fields = static_cast<const Sprite*>(instance)->fields;
    count = 2;
    return Status::Ok;
}

void Retire(void*, void* instance) noexcept {
    delete static_cast<Sprite*>(instance);
}

// Only the reference identifies an instance. The two placements can have the
// same prefab, local IDs, and texture. A snapshot owns a different lease.
struct LiveSprites {
    w::ComponentRef refs[3]{};
    w::Binding bindings[3]{};

    static Status Visit(void* context, w::ComponentRef ref, const w::BoundField& field) noexcept {
        auto& live = *static_cast<LiveSprites*>(context);
        for (uint32_t i = 0; i < 3; ++i) {
            if (ref == live.refs[i]) {
                if (field.field != kImage || !field.binding.lease || live.bindings[i].lease) {
                    return Status::Conflict;
                }
                live.bindings[i] = field.binding;
                return Status::Ok;
            }
        }
        // The temporary image on the layout parent must have been retired.
        // Independent Worlds can register bindings in this store as well.
        if (ref.entity.world == live.refs[0].entity.world || ref.entity.world == live.refs[1].entity.world) {
            return Status::Conflict;
        }
        return Status::Ok;
    }
};

bool Matches(const w::ComponentView& view, const w::Binding& live) noexcept {
    if (view.localId != 11 || view.fieldCount != 2 || !view.fields || view.fields[0].id != kImage ||
        view.fields[0].kind != w::FieldKind::Texture || view.fields[0].texture != live.key ||
        view.fields[1].id != kState || view.fields[1].kind != w::FieldKind::UInt32 || view.bindingCount != 1 ||
        !view.bindings || view.bindings[0].field != kImage) {
        return false;
    }
    const w::Binding& value = view.bindings[0].binding;
    return live.lease && live.version.mount && value.lease == live.lease && value.key == live.key &&
           value.version == live.version;
}

} // namespace

void ScenePair::ConfigureUpdate(w::ServiceConfig& config) noexcept {
    static constexpr w::TypeOps type{kType, false, nullptr, Prepare, Read, Retire};
    config.types = &type;
    config.typeCount = 1;
}

bool ScenePair::InspectUpdate(w::Store& store, w::TextureUpdate& target, uint32_t (&states)[3]) const noexcept {
    const uint32_t count = nested ? 3u : 2u;
    LiveSprites live{{sprites[0], sprites[1], nested ? sibling : w::ComponentRef{}}};
    uint64_t coverage = 0;
    if (worlds[0] == worlds[1] || w::VisitBindings(store, &live, LiveSprites::Visit, coverage).status != Status::Ok ||
        coverage < count) {
        return false;
    }
    w::TextureUpdate update{};
    uint32_t values[3]{};
    for (uint32_t i = 0; i < count; ++i) {
        const auto& ref = live.refs[i];
        const auto& binding = live.bindings[i];
        const uint32_t index = i == 0 ? 0u : 1u;
        const auto world = worlds[index];
        w::EntityView entity{};
        w::ComponentView view{};
        if (ref.type != kType || ref.entity.world != world || collections[index].world != world ||
            w::ReadEntity(store, ref.entity, entity).status != Status::Ok || entity.ref != ref.entity ||
            entity.owner != collections[index] || entity.parent != w::EntityRef{} ||
            w::ReadComponent(store, ref, view).status != Status::Ok || view.ref != ref || !Matches(view, binding) ||
            binding.version.runtime != world.runtime || binding.version != live.bindings[0].version ||
            (binding.key != kRed && !(i == 1 && binding.key == kGreen))) {
            return false;
        }

        const auto& origin = entity.origin;
        const uint64_t asset = index == 0 ? kMain : kPreview;
        const uint64_t site = nested && index == 1 ? (i == 1 ? 20u : 10u) : 0u;
        if (origin.asset != asset || origin.root != (site ? kLayout : asset) || origin.node != 1 ||
            origin.siteCount != (site ? 1u : 0u) || (site && (!origin.sites || origin.sites[0] != site))) {
            return false;
        }

        values[i] = view.fields[1].integer;
        if (i == 1) {
            w::WorldInfo info{};
            if (w::QueryWorld(store, world, info).status != Status::Ok || !info.revision) {
                return false;
            }
            update.component = ref;
            update.collection = entity.owner;
            update.revision = info.revision;
            update.localId = view.localId;
            update.field = kImage;
            update.root = origin.root;
            update.asset = origin.asset;
            update.node = origin.node;
            update.siteCount = origin.siteCount;
            if (site) {
                update.sites[0] = origin.sites[0];
            }
            update.before = binding;
            update.after = kGreen;
        }
    }

    target = update;
    for (uint32_t i = 0; i < 3; ++i) {
        states[i] = values[i];
    }
    return true;
}

} // namespace sample_app
