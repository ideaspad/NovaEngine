// Installed SDK consumer. No simulation step is needed for structural edits.
#include <nova/services.hpp>
#include <nova/world.hpp>
#include <project/halo_adapter.hpp>
#include <project/test_catalog.hpp>

#include <math.h>
#include <stdio.h>

namespace {
using nova::RuntimeInfo;
using nova::RuntimeState;
using nova::RuntimeToken;
using nova::Status;
using namespace nova::world;
using namespace world_test;

constexpr uint64_t kService = 0x6001;
constexpr TextureKey kBlade{0xc300000000000012ULL, 7, 1, 0};
constexpr Matrix kX{2, 1, 3, 0, 3, 5};
constexpr Matrix kY{0, -1, 4, 1, 0, 6};
constexpr Matrix kZ{1, 2, 1, 1, 4, 2};
constexpr Matrix kT{1, 0, -3, 0, 1, 2};
constexpr Matrix kS{1, 1, 1, 2, 2, 2};
// Independent row-major affine products for column vectors, including shear.
constexpr Matrix kXY{1, -2, 17, 3, 0, 23};
constexpr Matrix kXYT{1, -2, 10, 3, 0, 14};
constexpr Matrix kInverseZXY{-1, -4, 11, 1, 1, 2.5f};
constexpr Matrix kSZ{2, 6, 4, 4, 12, 8};
constexpr Matrix kZY{2, -1, 17, 4, -1, 30};

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "world_lifetime failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                         \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Matches((__VA_ARGS__), Status::Ok))

bool Matches(const Outcome& out, Status status, Reason reason = Reason::None, uint32_t index = UINT32_MAX) {
    if (out.status == status && out.reason == reason && (index == UINT32_MAX || out.index == index)) {
        return true;
    }
    fprintf(stderr, "got status=%u reason=%u index=%u field=%llu, expected status=%u reason=%u index=%u\n",
            static_cast<unsigned>(out.status), static_cast<unsigned>(out.reason), out.index,
            static_cast<unsigned long long>(out.field), static_cast<unsigned>(status), static_cast<unsigned>(reason),
            index);
    return false;
}

bool Matches(Status actual, Status expected) {
    if (actual != expected) {
        fprintf(stderr, "got status=%u expected=%u\n", static_cast<unsigned>(actual), static_cast<unsigned>(expected));
        return false;
    }
    return true;
}

bool Same(const Matrix& a, const Matrix& b) {
    constexpr float kTolerance = 1e-5f;
    return fabsf(a.m00 - b.m00) <= kTolerance && fabsf(a.m01 - b.m01) <= kTolerance &&
           fabsf(a.m02 - b.m02) <= kTolerance && fabsf(a.m10 - b.m10) <= kTolerance &&
           fabsf(a.m11 - b.m11) <= kTolerance && fabsf(a.m12 - b.m12) <= kTolerance;
}

struct Application {
    nova::modules::ServiceSet services;
    RuntimeToken runtime{};
    Project project{};
    Catalog catalog{};
    ServiceConfig config{};

    bool Open(const char* path, const char* invalid) {
        OK(OpenProject(project));
        config.types = project.types;
        config.typeCount = 2;
        const nova::modules::Service service{kService, nullptr, 0, &config, WorldService};
        nova::modules::ServicePath chain;
        OK(services.Create(&service, 1, chain, runtime));
        CHECK(OpenCatalog(catalog, runtime, invalid) == Status::Invalid && !catalog.state);
        OK(OpenCatalog(catalog, runtime, path));
        config.resources = catalog.resources;
        OK(nova::Start(runtime));
        OK(services.Query(runtime, kService));
        CHECK(config.store);
        return true;
    }

    bool Finish() {
        OK(nova::Pump(runtime));
        RuntimeInfo info;
        OK(nova::QueryRuntime(runtime, info));
        CHECK(info.state == RuntimeState::Stopped && info.firstError == Status::Ok && info.cleanupError == Status::Ok &&
              !config.store);
        ProjectStats objects;
        CatalogStats leases;
        OK(InspectProject(project, objects));
        OK(InspectCatalog(catalog, leases));
        CHECK(!objects.live && !objects.contexts && objects.prepared == objects.retired && objects.prepared);
        CHECK(!leases.live && leases.acquired == leases.released && leases.reads);
        printf("runtime=%u prepared=%llu retired=%llu acquired=%llu released=%llu reads=%llu\n", runtime.id,
               static_cast<unsigned long long>(objects.prepared), static_cast<unsigned long long>(objects.retired),
               static_cast<unsigned long long>(leases.acquired), static_cast<unsigned long long>(leases.released),
               static_cast<unsigned long long>(leases.reads));
        OK(CloseProject(project));
        OK(CloseCatalog(catalog));
        OK(nova::Release(runtime));
        CHECK(nova::QueryRuntime(runtime, info) == Status::Stale);
        return true;
    }
};

bool CheckCounts(Store& store, WorldRef world, uint32_t collections, uint32_t entities, uint32_t components,
                 uint64_t* revision = nullptr) {
    WorldInfo info;
    OK(QueryWorld(store, world, info));
    CHECK(info.collections == collections && info.entities == entities && info.components == components);
    CHECK(info.advances == 0);
    if (revision) {
        *revision = info.revision;
    }
    return true;
}

bool CheckEntity(Store& store, EntityRef ref, EntityRef parent, const Matrix& local, const Matrix& world) {
    EntityView view;
    OK(ReadEntity(store, ref, view));
    CHECK(view.ref == ref && view.parent == parent);
    CHECK(Same(view.local, local) && Same(view.world, world));
    return true;
}

Field Opacity(float value) {
    Field field;
    field.id = 2;
    field.kind = FieldKind::Float32;
    field.scalar = value;
    return field;
}

bool AddHalo(Store& store, Edit edit, EntityTarget entity, uint64_t id, float alpha, Draft& result,
             TextureKey texture = kBlade) {
    Field fields[2]{};
    fields[0].id = 1;
    fields[0].kind = FieldKind::Texture;
    fields[0].texture = texture;
    fields[1] = Opacity(alpha);
    OK(StageComponent(store, edit, {entity, kHaloType, id, fields, 2}, result));
    // Staging must own its input before the caller modifies or releases it.
    fields[0].texture = {};
    fields[1] = Opacity(1.5f);
    return true;
}

bool AddAnchor(Store& store, Edit edit, EntityTarget entity, uint64_t id, EntityTarget destination, Draft& result) {
    Field target;
    target.id = 1;
    target.kind = FieldKind::Entity;
    target.target = destination;
    OK(StageComponent(store, edit, {entity, kAnchorType, id, &target, 1}, result));
    return true;
}

bool CheckAnchor(Store& store, ComponentRef ref, EntityRef destination) {
    ComponentView view;
    OK(ReadComponent(store, ref, view));
    CHECK(view.fields && view.fieldCount == 1 && view.fields[0].kind == FieldKind::Entity);
    CHECK(view.fields[0].id == 1 && view.fields[0].target.ref == destination);
    CHECK(view.fields[0].target.draft.kind == Kind::None);
    return true;
}

bool CheckHaloView(const ComponentView& view, ComponentRef ref, float alpha, const Resources& resources) {
    CHECK(view.ref == ref && view.fieldCount == 2 && view.fields);
    const Field& texture = view.fields[view.fields[0].id == 1 ? 0 : 1];
    const Field& opacity = view.fields[view.fields[0].id == 2 ? 0 : 1];
    CHECK(texture.id == 1 && texture.kind == FieldKind::Texture && texture.texture == kBlade);
    CHECK(opacity.id == 2 && opacity.kind == FieldKind::Float32 && opacity.scalar == alpha);
    CHECK(view.bindingCount == 1 && view.bindings && view.bindings[0].field == texture.id);
    const Binding& binding = view.bindings[0].binding;
    CHECK(binding.key == kBlade && binding.version.runtime == ref.entity.world.runtime && !binding.version.device);
    TextureView image;
    OK(resources.read(resources.context, binding, image));
    CHECK(image.rgba && image.width == 2 && image.height == 2 && image.stride == 8 && image.bytes == 16);
    CHECK(image.x == 0 && image.y == 0 && image.sliceWidth == 1 && image.sliceHeight == 1);
    CHECK(image.rgba[0] == 255 && image.rgba[1] == 0 && image.rgba[2] == 0 && image.rgba[3] == 255);
    return true;
}

bool CheckHalo(Application& app, ComponentRef ref, float alpha) {
    ComponentView view;
    OK(ReadComponent(*app.config.store, ref, view));
    return CheckHaloView(view, ref, alpha, app.config.resources);
}

bool PublishEdits(Store& store, Edit edit) {
    uint32_t required = UINT32_MAX;
    OK(Commit(store, edit, nullptr, 0, required));
    CHECK(required == 0);
    return true;
}

bool SetOpacity(Store& store, ComponentRef target, float value) {
    Edit edit;
    OK(Begin(store, target.entity.world, edit));
    OK(StageField(store, edit, target, Opacity(value)));
    return PublishEdits(store, edit);
}

struct Level {
    WorldRef world{};
    CollectionRef town{};
    EntityRef x{}; // Town owns X. The world owns Y, T, Z, S and P.
    EntityRef y{};
    EntityRef t{};
    EntityRef z{};
    EntityRef s{};
    EntityRef p{};
    ComponentRef building{};
    ComponentRef left{};
    ComponentRef right{};
    ComponentRef anchor{};
};

bool CreateLevel(Application& app, Level& level) {
    Store& store = *app.config.store;
    OK(OpenWorld(store, level.world));
    Edit edit;
    OK(Begin(store, level.world, edit));
    constexpr uint32_t kCreated = 11;
    Draft draft[kCreated]{};
    OK(StageCollection(store, edit, 0x7001, draft[0]));
    const Matrix locals[]{kX, kY, kT, kZ, kS, kZ};
    const uint32_t parents[]{0, 1, 2, 0, 0, 5};
    for (uint32_t i = 1; i <= 6; ++i) {
        EntityDesc entity;
        if (i == 1) {
            entity.owner.draft = draft[0];
        }
        if (parents[i - 1]) {
            entity.parent.draft = draft[parents[i - 1]];
        }
        entity.local = locals[i - 1];
        uint64_t sites[]{11, 42};
        if (i == 2) {
            entity.origin = {0x7101, 0x7201, 0x7301, sites, 2};
        }
        OK(StageEntity(store, edit, entity, draft[i]));
        sites[0] = 99;
    }
    CHECK(AddHalo(store, edit, {{}, draft[1]}, 1, 1.0f, draft[7]));
    CHECK(AddHalo(store, edit, {{}, draft[2]}, 10, 0.5f, draft[8]));
    CHECK(AddHalo(store, edit, {{}, draft[2]}, 11, 0.75f, draft[9]));
    CHECK(AddAnchor(store, edit, {{}, draft[3]}, 12, {{}, draft[1]}, draft[10]));
    CHECK(CheckCounts(store, level.world, 0, 0, 0));
    Published created[kCreated]{};
    created[0].entity.generation = 0x1234;
    uint32_t required = 0;
    CHECK(Matches(Commit(store, edit, created, kCreated - 1, required), Status::Capacity, Reason::Capacity));
    CHECK(required == kCreated && created[0].entity.generation == 0x1234);
    CHECK(CheckCounts(store, level.world, 0, 0, 0));
    OK(Commit(store, edit, created, kCreated, required));
    CHECK(required == kCreated);
    for (uint32_t i = 0; i < kCreated; ++i) {
        const Kind kind = i == 0 ? Kind::Collection : (i <= 6 ? Kind::Entity : Kind::Component);
        CHECK(draft[i].kind == kind && draft[i].index == i);
        CHECK(created[i].draft == draft[i] && draft[i].edit == edit);
    }
    level.town = created[0].collection;
    level.x = created[1].entity;
    level.y = created[2].entity;
    level.t = created[3].entity;
    level.z = created[4].entity;
    level.s = created[5].entity;
    level.p = created[6].entity;
    level.building = created[7].component;
    level.left = created[8].component;
    level.right = created[9].component;
    level.anchor = created[10].component;
    CHECK(Matches(Commit(store, edit, created, kCreated, required), Status::Stale, Reason::StaleEdit));
    CHECK(CheckCounts(store, level.world, 1, 6, 4));
    CHECK(CheckEntity(store, level.y, level.x, kY, kXY));
    CHECK(CheckEntity(store, level.t, level.y, kT, kXYT));
    CHECK(CheckEntity(store, level.p, level.s, kZ, kSZ));
    EntityView view;
    OK(ReadEntity(store, level.y, view));
    CHECK(view.origin.root == 0x7101 && view.origin.asset == 0x7201 && view.origin.node == 0x7301);
    CHECK(view.origin.sites && view.origin.siteCount == 2 && view.origin.sites[0] == 11 && view.origin.sites[1] == 42);
    CHECK(!view.owner.generation);
    OK(ReadEntity(store, level.x, view));
    CHECK(view.owner == level.town);
    CHECK(CheckAnchor(store, level.anchor, level.x));
    CHECK(CheckHalo(app, level.building, 1.0f) && CheckHalo(app, level.left, 0.5f) &&
          CheckHalo(app, level.right, 0.75f));
    puts("frozen create: capacity retry, 6 entities, 4 components, draft resolution, deep input copies");
    return true;
}

struct Peer {
    WorldRef world{};
    EntityRef entity{};
    ComponentRef halo{};
};

bool CreatePeer(Application& app, Peer& peer) {
    Store& store = *app.config.store;
    OK(OpenWorld(store, peer.world));
    Edit edit;
    OK(Begin(store, peer.world, edit));
    Draft entity;
    Draft halo;
    OK(StageEntity(store, edit, {}, entity));
    CHECK(AddHalo(store, edit, {{}, entity}, 1, 0.5f, halo));
    Published entries[2]{};
    uint32_t count = 0;
    OK(Commit(store, edit, entries, 2, count));
    CHECK(count == 2);
    peer.entity = entries[0].entity;
    peer.halo = entries[1].component;
    return CheckHalo(app, peer.halo, 0.5f);
}

bool RejectParent(Store& store, const Level& level, EntityRef child, EntityRef parent, Status status, Reason reason) {
    uint64_t before = 0;
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &before));
    Edit edit;
    OK(Begin(store, level.world, edit));
    OK(StageParent(store, edit, {level.y}, {level.z}, ParentMode::KeepWorld));
    OK(StageParent(store, edit, {child}, {parent}, ParentMode::KeepWorld));
    CHECK(CheckEntity(store, level.y, level.x, kY, kXY));
    uint32_t required = 0;
    const Outcome failure = Commit(store, edit, nullptr, 0, required);
    CHECK(Matches(failure, status, reason, 1));
    if (reason == Reason::WrongRuntime || reason == Reason::WrongWorld) {
        CHECK(failure.origin.entity == parent);
    }
    OK(Discard(store, edit));
    uint64_t after = 0;
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &after) && after == before);
    CHECK(CheckEntity(store, level.y, level.x, kY, kXY));
    CHECK(CheckEntity(store, level.t, level.y, kT, kXYT));
    CHECK(CheckEntity(store, level.z, {}, kZ, kZ));
    OK(Begin(store, level.world, edit));
    OK(StageParent(store, edit, {level.y}, {level.z}, ParentMode::KeepWorld));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &after) && after == before + 1);
    CHECK(CheckEntity(store, level.y, level.z, kInverseZXY, kXY));
    CHECK(CheckEntity(store, level.t, level.y, kT, kXYT));
    OK(Begin(store, level.world, edit));
    OK(StageParent(store, edit, {level.y}, {level.x}, ParentMode::KeepWorld));
    CHECK(PublishEdits(store, edit));
    return CheckEntity(store, level.y, level.x, kY, kXY);
}

bool Hierarchy(Store& store, const Level& level, const Peer& otherWorld, const Peer& otherRuntime) {
    // P has an invertible local transform. Its world transform S*Z is singular.
    CHECK(RejectParent(store, level, level.y, level.p, Status::Invalid, Reason::Singular));
    // Z is an ancestor of T only in the pending candidate.
    CHECK(RejectParent(store, level, level.z, level.t, Status::Conflict, Reason::Cycle));
    CHECK(RejectParent(store, level, level.y, otherWorld.entity, Status::Invalid, Reason::WrongWorld));
    CHECK(RejectParent(store, level, level.y, otherRuntime.entity, Status::Invalid, Reason::WrongRuntime));
    Edit edit;
    OK(Begin(store, level.world, edit));
    OK(StageParent(store, edit, {level.y}, {level.z}, ParentMode::KeepLocal));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckEntity(store, level.y, level.z, kY, kZY));
    CHECK(CheckEntity(store, level.t, level.y, kT, {2, -1, 9, 4, -1, 16}));
    OK(Begin(store, level.world, edit));
    OK(StageParent(store, edit, {level.y}, {level.x}, ParentMode::KeepLocal));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckEntity(store, level.y, level.x, kY, kXY));
    puts("hierarchy: singular, candidate cycle, wrong world/runtime rejected at index 1, keepWorld and keepLocal");
    return true;
}

bool FailedEdits(Application& app, const Level& level) {
    Store& store = *app.config.store;
    ProjectStats before;
    CatalogStats oldLeases;
    OK(InspectProject(app.project, before));
    OK(InspectCatalog(app.catalog, oldLeases));
    uint64_t original = 0;
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &original));
    Edit edit;
    OK(Begin(store, level.world, edit));
    OK(StageField(store, edit, level.left, Opacity(0.25f)));
    OK(StageField(store, edit, level.right, Opacity(1.5f)));
    uint32_t required = 0;
    const Outcome invalid = Commit(store, edit, nullptr, 0, required);
    CHECK(Matches(invalid, Status::Invalid, Reason::Field, 1) && invalid.field == 2);
    OK(Discard(store, edit));
    uint64_t revision = 0;
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &revision) && revision == original);
    CHECK(CheckHalo(app, level.left, 0.5f) && CheckHalo(app, level.right, 0.75f));
    ProjectStats after;
    CatalogStats leases;
    OK(InspectProject(app.project, after));
    OK(InspectCatalog(app.catalog, leases));
    CHECK(after.live == before.live && leases.live == oldLeases.live);
    // An unrelated success must not publish a dirty value left by the failed batch.
    CHECK(SetOpacity(store, level.right, 1.0f));
    CHECK(CheckHalo(app, level.left, 0.5f) && CheckHalo(app, level.right, 1.0f));
    OK(Begin(store, level.world, edit));
    OK(StageField(store, edit, level.left, Opacity(0.25f)));
    OK(StageField(store, edit, level.right, Opacity(0.25f)));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckCounts(store, level.world, 1, 6, 4, &revision) && revision == original + 2);
    CHECK(CheckHalo(app, level.left, 0.25f) && CheckHalo(app, level.right, 0.25f));
    Draft draft;
    Published output;
    OK(Begin(store, level.world, edit));
    CHECK(AddAnchor(store, edit, {level.t}, 13, {level.y}, draft));
    CHECK(Matches(Commit(store, edit, &output, 1, required), Status::Conflict, Reason::Duplicate, 0));
    OK(Discard(store, edit));
    CHECK(CheckAnchor(store, level.anchor, level.x));
    ComponentRef single;
    OK(FindSingle(store, level.t, kAnchorType, single));
    CHECK(single == level.anchor);
    puts("component rollback: field 2=1.5 at index 1, unrelated commit clean, corrected pair=0.25, singleton enforced");
    return true;
}

struct Visit {
    Store& store;
    Edit edit;
    uint32_t seen = 0;
    Outcome nested{};
};

Status DuringVisit(void* context, ComponentRef, const BoundField&) noexcept {
    Visit& visit = *static_cast<Visit*>(context);
    if (visit.seen++ == 0) {
        uint32_t count = 0;
        visit.nested = Commit(visit.store, visit.edit, nullptr, 0, count);
    }
    return Status::Ok;
}

bool BusyRetry(Application& app, const Level& level) {
    Store& store = *app.config.store;
    Visit visit{store, {}};
    OK(Begin(store, level.world, visit.edit));
    OK(StageField(store, visit.edit, level.right, Opacity(0.75f)));
    uint64_t coverage = 0;
    OK(VisitBindings(store, &visit, DuringVisit, coverage));
    CHECK(coverage == 4 && visit.seen == coverage);
    CHECK(Matches(visit.nested, Status::Conflict, Reason::Busy));
    CHECK(CheckHalo(app, level.right, 0.25f));
    CHECK(PublishEdits(store, visit.edit));
    CHECK(CheckHalo(app, level.right, 0.75f));
    puts("busy: commit during binding visit rejected, same edit published after traversal");
    return true;
}

bool MultiInstance(Application& app, Level& level) {
    Store& store = *app.config.store;
    ComponentRef one;
    CHECK(Matches(FindSingle(store, level.y, kHaloType, one), Status::Conflict, Reason::Ambiguous));
    ComponentRef list[2]{};
    list[0] = level.building;
    uint32_t count = 0;
    CHECK(Matches(ListComponents(store, level.y, kHaloType, list, 1, count), Status::Capacity, Reason::Capacity));
    CHECK(count == 2 && list[0] == level.building);
    OK(ListComponents(store, level.y, kHaloType, list, 2, count));
    CHECK(count == 2 && list[0] != list[1]);
    CHECK((list[0] == level.left && list[1] == level.right) || (list[1] == level.left && list[0] == level.right));
    Edit edit;
    OK(Begin(store, level.world, edit));
    OK(StageRemove(store, edit, level.left));
    CHECK(CheckHalo(app, level.left, 0.25f));
    CHECK(PublishEdits(store, edit));
    OK(FindSingle(store, level.y, kHaloType, one));
    CHECK(one == level.right && CheckHalo(app, one, 0.75f));
    ComponentView removed;
    CHECK(Matches(ReadComponent(store, level.left, removed), Status::Stale, Reason::StaleComponent));

    Draft halo;
    Published output;
    TextureKey absent = kBlade;
    absent.localId = 8;
    OK(Begin(store, level.world, edit));
    CHECK(AddHalo(store, edit, {level.y}, 10, 0.5f, halo, absent));
    const Outcome missing = Commit(store, edit, &output, 1, count);
    CHECK(Matches(missing, Status::Unavailable, Reason::Resource, 0) && missing.field == 1);
    // Diagnostics may identify the owner and type but must never issue a
    // candidate token that becomes valid after the next successful creation.
    CHECK(missing.origin.entity == level.y && missing.origin.type == kHaloType && !missing.origin.generation);
    OK(Discard(store, edit));
    CHECK(CheckCounts(store, level.world, 1, 6, 3) && CheckHalo(app, level.right, 0.75f));
    OK(Begin(store, level.world, edit));
    CHECK(AddHalo(store, edit, {level.y}, 10, 0.5f, halo));
    OK(Commit(store, edit, &output, 1, count));
    const ComponentRef replacement = output.component;
    CHECK(count == 1 && replacement.entity == level.y && replacement.type == kHaloType);
    CHECK(replacement.slot == level.left.slot && replacement.generation != level.left.generation);
    CHECK(Matches(ReadComponent(store, missing.origin, removed), Status::Stale, Reason::StaleComponent));
    OK(Begin(store, level.world, edit));
    OK(StageField(store, edit, level.left, Opacity(0.0f)));
    const Outcome stale = Commit(store, edit, nullptr, 0, count);
    CHECK(Matches(stale, Status::Stale, Reason::StaleComponent, 0) && stale.origin == level.left);
    OK(Discard(store, edit));
    CHECK(CheckHalo(app, replacement, 0.5f) && CheckHalo(app, level.right, 0.75f));
    CHECK(SetOpacity(store, replacement, 1.0f));
    CHECK(CheckHalo(app, replacement, 1.0f) && CheckHalo(app, level.right, 0.75f));
    printf("multi: ambiguous, removed slot=%u generation=%u, missing slice 8, replaced generation=%u, stale write "
           "rejected\n",
           level.left.slot, level.left.generation, replacement.generation);
    level.left = replacement;
    return true;
}

bool CheckOldSnapshot(Application& app, Snapshot snapshot, const Level& old) {
    SnapshotView view;
    OK(ReadSnapshot(*app.config.store, snapshot, view));
    CHECK(view.info.collections == 1 && view.info.entities == 6 && view.info.components == 4 && !view.info.advances);
    CHECK(view.entities && view.components);
    bool sawY = false;
    bool sawX = false;
    for (uint32_t i = 0; i < view.info.entities; ++i) {
        const EntityView& entity = view.entities[i];
        if (entity.ref == old.y) {
            CHECK(entity.parent == old.x && Same(entity.local, kY) && Same(entity.world, kXY));
            CHECK(entity.origin.siteCount == 2 && entity.origin.sites && entity.origin.sites[0] == 11 &&
                  entity.origin.sites[1] == 42);
            sawY = true;
        }
        if (entity.ref == old.x) {
            sawX = true;
        }
    }
    CHECK(sawX && sawY);
    for (uint32_t i = 0; i < view.info.components; ++i) {
        if (view.components[i].ref == old.left) {
            return CheckHaloView(view.components[i], old.left, 0.5f, app.config.resources);
        }
    }
    return false;
}

bool Unload(Application& app, const Level& level) {
    Store& store = *app.config.store;
    Edit edit;
    OK(Begin(store, level.world, edit));
    OK(StageUnload(store, edit, level.town));
    CHECK(CheckCounts(store, level.world, 1, 6, 4));
    CHECK(CheckEntity(store, level.y, level.x, kY, kXY));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckCounts(store, level.world, 0, 5, 3));
    CHECK(CheckEntity(store, level.y, {}, kXY, kXY));
    CHECK(CheckEntity(store, level.t, level.y, kT, kXYT));
    CHECK(CheckHalo(app, level.left, 1.0f) && CheckHalo(app, level.right, 0.75f));
    // Ordinary references in an Anchor must not extend X's lifetime.
    CHECK(CheckAnchor(store, level.anchor, level.x));
    EntityView removed;
    CHECK(Matches(ReadEntity(store, level.x, removed), Status::Stale, Reason::StaleEntity));
    ComponentView dead;
    CHECK(Matches(ReadComponent(store, level.building, dead), Status::Stale, Reason::StaleComponent));
    Snapshot current;
    SnapshotView view;
    OK(Capture(store, level.world, current));
    OK(ReadSnapshot(store, current, view));
    CHECK(view.info.entities == 5 && view.info.components == 3 && view.entities && !view.info.advances);
    bool foundY = false;
    for (uint32_t i = 0; i < view.info.entities; ++i) {
        const EntityView& entity = view.entities[i];
        CHECK(entity.ref != level.x);
        if (entity.ref == level.y) {
            CHECK(!entity.parent.generation && Same(entity.local, kXY) && Same(entity.world, kXY));
            foundY = true;
        }
    }
    CHECK(foundY);
    OK(ReleaseSnapshot(store, current));
    CHECK(Matches(ReadSnapshot(store, current, view), Status::Stale, Reason::StaleSnapshot));
    CHECK(Matches(ReleaseSnapshot(store, current), Status::Stale, Reason::StaleSnapshot));
    OK(Begin(store, level.world, edit));
    OK(StageUnload(store, edit, level.town));
    uint32_t count = 0;
    CHECK(Matches(Commit(store, edit, nullptr, 0, count), Status::Stale, Reason::StaleCollection, 0));
    OK(Discard(store, edit));

    // Reuse the local entity slot with a different owner and generation.
    OK(Begin(store, level.world, edit));
    Draft entity;
    OK(StageEntity(store, edit, {}, entity));
    Published replacement;
    OK(Commit(store, edit, &replacement, 1, count));
    CHECK(count == 1 && replacement.entity.slot == level.x.slot && replacement.entity.generation != level.x.generation);
    OK(Begin(store, level.world, edit));
    OK(StageRemove(store, edit, level.x));
    const Outcome stale = Commit(store, edit, nullptr, 0, count);
    CHECK(Matches(stale, Status::Stale, Reason::StaleEntity, 0) && stale.origin.entity == level.x);
    OK(Discard(store, edit));
    CHECK(CheckEntity(store, replacement.entity, {}, {}, {}));
    OK(Begin(store, level.world, edit));
    OK(StageRemove(store, edit, replacement.entity));
    CHECK(PublishEdits(store, edit));
    CHECK(CheckCounts(store, level.world, 0, 5, 3));
    puts("unload: X expired, Y detached [1,-2,17,3,0,23], T [1,-2,10,3,0,14], stale refs rejected, advances=0");
    return true;
}

bool DraftIsolation(Store& store, const Level& level, const Peer& peer) {
    Edit first;
    Edit second;
    OK(Begin(store, level.world, first));
    CHECK(Matches(Begin(store, level.world, second), Status::Conflict, Reason::Busy));
    OK(Begin(store, peer.world, second));
    Draft a;
    Draft b;
    OK(StageEntity(store, first, {}, a));
    OK(StageEntity(store, second, {}, b));
    CHECK(a.index == b.index && a.kind == b.kind && a.edit != b.edit);
    // A draft is private even when the other world staged the exact same index.
    OK(StageParent(store, second, {peer.entity}, {{}, a}, ParentMode::KeepLocal));
    uint32_t count = 0;
    Published result;
    CHECK(Matches(Commit(store, second, &result, 1, count), Status::Stale, Reason::StaleEdit, 1));
    CHECK(result.draft.kind == Kind::None && !result.entity.generation);
    OK(Discard(store, second));
    CHECK(CheckCounts(store, peer.world, 0, 1, 1) && CheckEntity(store, peer.entity, {}, {}, {}));
    CHECK(CheckCounts(store, level.world, 1, 6, 4));
    OK(Commit(store, first, &result, 1, count));
    CHECK(count == 1 && result.draft == a && CheckEntity(store, result.entity, {}, {}, {}));
    // The same world's next edit cannot address the now-published draft by index.
    OK(Begin(store, level.world, second));
    OK(StageParent(store, second, {level.x}, {{}, a}, ParentMode::KeepLocal));
    CHECK(Matches(Commit(store, second, nullptr, 0, count), Status::Stale, Reason::StaleEdit, 0));
    OK(Discard(store, second));
    OK(Begin(store, level.world, second));
    OK(StageRemove(store, second, result.entity));
    CHECK(PublishEdits(store, second));
    CHECK(CheckEntity(store, level.x, {}, kX, kX) && CheckCounts(store, level.world, 1, 6, 4));
    puts("drafts: independent edits, foreign and prior drafts rejected, published entity removed by live reference");
    return true;
}

bool ForeignWrite(Application& receiver, const Peer& target, ComponentRef wrong, Status status, Reason reason) {
    Store& store = *receiver.config.store;
    uint64_t before = 0;
    CHECK(CheckCounts(store, target.world, 0, 1, 1, &before));
    Edit edit;
    OK(Begin(store, target.world, edit));
    OK(StageField(store, edit, wrong, Opacity(1.0f)));
    uint32_t count = 0;
    const Outcome failure = Commit(store, edit, nullptr, 0, count);
    CHECK(Matches(failure, status, reason, 0) && failure.origin == wrong);
    OK(Discard(store, edit));
    uint64_t after = 0;
    CHECK(CheckCounts(store, target.world, 0, 1, 1, &after) && before == after);
    CHECK(CheckHalo(receiver, target.halo, 0.5f));
    CHECK(SetOpacity(store, target.halo, 0.75f) && CheckHalo(receiver, target.halo, 0.75f));
    return SetOpacity(store, target.halo, 0.5f);
}

bool ReuseWorld(Application& app, const Level& expired, const Peer& peer) {
    Store& store = *app.config.store;
    Edit unfinished;
    Draft pending;
    OK(Begin(store, expired.world, unfinished));
    OK(StageEntity(store, unfinished, {}, pending));
    OK(CloseWorld(store, expired.world));
    WorldRef next;
    OK(OpenWorld(store, next));
    CHECK(next.slot == expired.world.slot && next.generation != expired.world.generation);
    Published ignored;
    uint32_t required = 0;
    const Outcome late = Commit(store, unfinished, &ignored, 1, required);
    CHECK(Matches(late, Status::Stale, Reason::StaleWorld) && late.origin.entity.world == expired.world);
    CHECK(CheckCounts(store, next, 0, 0, 0));
    CHECK(ForeignWrite(app, peer, expired.building, Status::Stale, Reason::StaleWorld));
    Edit edit;
    OK(Begin(store, peer.world, edit));
    OK(StageRemove(store, edit, expired.x));
    const Outcome wrong = Commit(store, edit, nullptr, 0, required);
    CHECK(Matches(wrong, Status::Stale, Reason::StaleWorld, 0) && wrong.origin.entity == expired.x);
    OK(Discard(store, edit));
    CHECK(CheckHalo(app, peer.halo, 0.5f));

    constexpr uint32_t kHalos = 65;
    OK(Begin(store, next, edit));
    Draft entity;
    OK(StageEntity(store, edit, {}, entity));
    for (uint32_t i = 0; i < kHalos; ++i) {
        Draft component;
        CHECK(AddHalo(store, edit, {{}, entity}, 1000 + i, i & 1 ? 0.75f : 0.25f, component));
        CHECK(component.index == i + 1);
    }
    Published entries[kHalos + 1]{};
    OK(Commit(store, edit, entries, kHalos + 1, required));
    CHECK(required == kHalos + 1 && CheckCounts(store, next, 0, 1, kHalos));
    ComponentRef listed[kHalos]{};
    OK(ListComponents(store, entries[0].entity, kHaloType, listed, kHalos, required));
    CHECK(required == kHalos && CheckHalo(app, peer.halo, 0.5f));
    for (uint32_t i = 0; i < kHalos; ++i) {
        const ComponentRef halo = entries[i + 1].component;
        CHECK(halo.entity == entries[0].entity && CheckHalo(app, halo, i & 1 ? 0.75f : 0.25f));
        uint32_t matches = 0;
        for (uint32_t j = 0; j < kHalos; ++j) {
            if (listed[j] == halo) {
                ++matches;
            }
        }
        CHECK(matches == 1);
    }
    ProjectStats stats;
    OK(InspectProject(app.project, stats));
    CHECK(stats.contexts >= 2 && stats.live >= kHalos + 1);
    printf("world reuse: generation %u -> %u, stale completion rejected, halos=%u contexts=%u\n",
           expired.world.generation, next.generation, kHalos, stats.contexts);
    OK(CloseWorld(store, next));
    return CheckHalo(app, peer.halo, 0.5f);
}

bool Run(const char* path, const char* truncated, const char* altered) {
    Application app;
    Application other;
    CHECK(app.Open(path, truncated) && other.Open(path, altered));
    CHECK(app.runtime != other.runtime && app.config.store != other.config.store);
    Store& store = *app.config.store;
    Level level;
    Peer peer;
    Peer foreign;
    CHECK(CreateLevel(app, level) && CreatePeer(app, peer) && CreatePeer(other, foreign));
    CHECK(level.x.slot == peer.entity.slot && level.x.generation == peer.entity.generation);
    CHECK(level.x.slot == foreign.entity.slot && level.x.generation == foreign.entity.generation);
    CHECK(level.building.slot == peer.halo.slot && level.building.generation == peer.halo.generation);
    CHECK(level.world.slot == foreign.world.slot && level.world.generation == foreign.world.generation);
    CHECK(DraftIsolation(store, level, peer));
    CHECK(ForeignWrite(app, peer, level.building, Status::Invalid, Reason::WrongWorld));
    CHECK(ForeignWrite(other, foreign, level.building, Status::Invalid, Reason::WrongRuntime));
    CHECK(CheckHalo(app, level.building, 1.0f));
    Snapshot snapshot;
    const Level original = level;
    OK(Capture(store, level.world, snapshot));
    CHECK(CheckOldSnapshot(app, snapshot, original));
    CHECK(Hierarchy(store, level, peer, foreign));
    CHECK(FailedEdits(app, level));
    CHECK(BusyRetry(app, level));
    CHECK(MultiInstance(app, level));
    CHECK(Unload(app, level));
    CHECK(CheckOldSnapshot(app, snapshot, original));
    CHECK(ReuseWorld(app, level, peer));
    CHECK(CheckOldSnapshot(app, snapshot, original));

    OK(nova::RequestStop(app.runtime));
    CHECK(nova::Pump(app.runtime) == Status::Pending && app.config.store);
    nova::modules::ServiceReport report;
    OK(app.services.Inspect(app.runtime, report));
    CHECK(report.waiting == kService && nova::Release(app.runtime) == Status::Pending);
    CHECK(CloseCatalog(app.catalog) == Status::Conflict);
    WorldRef rejected;
    CHECK(Matches(OpenWorld(store, rejected), Status::Cancelled, Reason::StaleRuntime));
    CHECK(CheckOldSnapshot(app, snapshot, original));
    CHECK(CheckHalo(other, foreign.halo, 0.5f));
    OK(ReleaseSnapshot(store, snapshot));
    CHECK(app.Finish());
    CHECK(ForeignWrite(other, foreign, original.building, Status::Stale, Reason::StaleRuntime));
    CHECK(CheckHalo(other, foreign.halo, 0.5f));
    OK(nova::RequestStop(other.runtime));
    CHECK(other.Finish());
    puts("snapshot: retained across unload, world reuse and drain, second runtime independent");
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        fputs("usage: world_lifetime blade.nrg1 truncated.nrg1 altered.nrg1\n", stderr);
        return 2;
    }
    if (!Run(argv[1], argv[2], argv[3])) {
        return 1;
    }
    puts("world_lifetime=ok");
    return 0;
}
