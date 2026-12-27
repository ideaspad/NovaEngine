// Compare the installed native and decoded creation paths with the same
// project providers and texture catalog. No internal World headers are used.
#include <nova/services.hpp>
#include <nova/world_prefab.hpp>
#include <project/halo_adapter.hpp>
#include <project/test_catalog.hpp>

#include <stdio.h>
#include <string.h>

namespace {
using nova::Status;
using namespace nova::world;
using namespace world_test;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "world_prefab failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                           \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Expect((__VA_ARGS__), Status::Ok, Reason::None))

bool Expect(Outcome value, Status status, Reason reason) {
    if (value.status == status && value.reason == reason) {
        return true;
    }
    fprintf(stderr, "got status=%u reason=%u command=%u field=%llu, expected status=%u reason=%u\n",
            static_cast<unsigned>(value.status), static_cast<unsigned>(value.reason), value.index,
            static_cast<unsigned long long>(value.field), static_cast<unsigned>(status), static_cast<unsigned>(reason));
    return false;
}

constexpr uint64_t kOuter = 0xc500000000000001ULL;
constexpr uint64_t kBranch = 0xc500000000000002ULL;
constexpr uint64_t kLeaf = 0xc500000000000003ULL;
constexpr uint64_t kMain = 0xc300000000000021ULL;
constexpr uint64_t kPreview = 0xc300000000000022ULL;
constexpr TextureKey kBlade{0xc300000000000012ULL, 7, 1, 0};
constexpr uint64_t kLeft[] = {91, 4};
constexpr uint64_t kRight[] = {17, 4};
constexpr Origin kRoot{kOuter, kOuter, 1};
constexpr Origin kLeftBranch{kOuter, kBranch, 1, kLeft, 1};
constexpr Origin kRightBranch{kOuter, kBranch, 1, kRight, 1};
constexpr Origin kLeftLeaf{kOuter, kLeaf, 9, kLeft, 2};
constexpr Origin kRightLeaf{kOuter, kLeaf, 9, kRight, 2};
constexpr Origin kOrigins[]{kRoot, kLeftBranch, kLeftLeaf, kRightBranch, kRightLeaf};
constexpr Matrix kLocals[]{
    {2, 1, 3, 0, 3, 5}, {0, -1, 4, 1, 0, 6}, {1, 0, -3, 0, 1, 2}, {1, 0, -2, 0, 1, 3}, {-1, 0, 1, 0, 2, -1}};
constexpr Matrix kWorlds[]{
    {2, 1, 3, 0, 3, 5}, {1, -2, 17, 3, 0, 23}, {1, -2, 10, 3, 0, 14}, {2, 1, 2, 0, 3, 14}, {-2, 2, 3, 0, 6, 11}};

bool Same(const Matrix& a, const Matrix& b) {
    // All products in this fixture are small integers, exactly representable in float32.
    return a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02 && a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12;
}

bool Same(const Origin& a, const Origin& b) {
    if (a.root != b.root || a.asset != b.asset || a.node != b.node || a.siteCount != b.siteCount) {
        return false;
    }
    for (uint32_t i = 0; i < a.siteCount; ++i) {
        if (!a.sites || !b.sites || a.sites[i] != b.sites[i]) {
            return false;
        }
    }
    return true;
}

// Input files are fixed-size test vectors, not an engine limit. Offset by
// one byte to exercise unaligned little-endian decoding on every request.
struct Inputs {
    alignas(8) uint8_t bytes[5][264]{};

    bool Load(const char* folder) {
        const char* names[]{"outer", "branch", "leaf", "main", "preview"};
        const uint32_t sizes[]{200, 136, 120, 104, 104};
        for (uint32_t i = 0; i < 5; ++i) {
            char path[4096]{};
            const int n = snprintf(path, sizeof(path), "%s/%s.nbl1", folder, names[i]);
            CHECK(n > 0 && static_cast<size_t>(n) < sizeof(path));
#ifdef _MSC_VER
            FILE* file = nullptr;
            CHECK(fopen_s(&file, path, "rb") == 0 && file);
#else
            FILE* file = fopen(path, "rb");
            CHECK(file);
#endif
            const size_t read = fread(bytes[i] + 1, 1, sizes[i] + 1, file);
            const bool good = !ferror(file);
            CHECK(fclose(file) == 0 && good && read == sizes[i]);
        }
        return true;
    }
};

Field Alpha(float value) {
    return {2, FieldKind::Float32, value};
}

struct Recipe {
    PrefabBlock blocks[5]{};
    PrefabNode nodes[9]{};
    PrefabValue anchors[2]{};
    PrefabComponent components[4]{};
    PrefabOverride changes[4]{};
    PrefabRequest request{};

    explicit Recipe(const Inputs& input, uint32_t layers = 3, float argument = 0.25f) {
        const uint64_t assets[]{kOuter, kBranch, kLeaf, kMain, kPreview};
        const uint32_t sizes[]{200, 136, 120, 104, 104};
        for (uint32_t i = 0; i < 5; ++i) {
            blocks[i] = {assets[i], input.bytes[i] + 1, sizes[i]};
        }
        // The block lists 17 before 91. The requested order is deliberately reversed.
        nodes[0] = {kRoot, {}, {}, kLocals[0]};
        nodes[1] = {{kOuter, kOuter, 91}, {}, {}, {}, true};
        nodes[2] = {kLeftBranch, kRoot, {}, kLocals[1]};
        nodes[3] = {{kOuter, kBranch, 4, kLeft, 1}, {}, {}, {}, true};
        nodes[4] = {kLeftLeaf, kLeftBranch, {}, kLocals[2]};
        nodes[5] = {{kOuter, kOuter, 17}, {}, {}, {}, true};
        nodes[6] = {kRightBranch, kRoot, {}, kLocals[3]};
        nodes[7] = {{kOuter, kBranch, 4, kRight, 1}, {}, {}, {}, true};
        nodes[8] = {kRightLeaf, kRightBranch, {}, kLocals[4]};
        for (uint32_t side = 0; side < 2; ++side) {
            const Origin leaf = side ? kRightLeaf : kLeftLeaf;
            anchors[side] = {{1, FieldKind::Entity}, leaf};
            components[2 * side] = {leaf, kAnchorType, 12, PrefabSource::Attached, 0, &anchors[side], 1};
            components[2 * side + 1] = {leaf, kHaloType, 11, PrefabSource::Component};
        }
        changes[0] = {kRightLeaf, kHaloType, 11, PrefabLayer::Placement, {Alpha(0.5f)}};
        changes[1] = {kRightLeaf, kHaloType, 11, PrefabLayer::Scene, {Alpha(0.625f)}};
        changes[2] = {kRightLeaf, kHaloType, 11, PrefabLayer::Argument, {Alpha(argument)}};
        request = {kOuter, blocks, 5, nodes, 9, components, 4, changes, layers};
    }

    Recipe(const Recipe&) = delete;
    Recipe& operator=(const Recipe&) = delete;
};

// Only for the final validation tests. Allow a real lease to be acquired,
// then report that exact lease as stale when World validates the candidate.
struct LeaseProbe {
    Resources catalog{};
    uint64_t reject = 0;
    bool selectNext = false;
    bool hit = false;

    Resources Wrap(Resources source) {
        catalog = source;
        return {this,
                [](void* p, Version& version) noexcept {
                    const auto& r = static_cast<LeaseProbe*>(p)->catalog;
                    return r.current(r.context, version);
                },
                [](void* p, const TextureKey& key, const Version& version, Binding& result) noexcept {
                    auto& probe = *static_cast<LeaseProbe*>(p);
                    const auto& r = probe.catalog;
                    const Status status = r.acquire(r.context, key, version, result);
                    if (status == Status::Ok && probe.selectNext) {
                        probe.reject = result.lease;
                        probe.selectNext = false;
                    }
                    return status;
                },
                [](void* p, const Binding& binding, Binding& result) noexcept {
                    const auto& r = static_cast<LeaseProbe*>(p)->catalog;
                    return r.retain(r.context, binding, result);
                },
                [](void* p, const Binding& binding, TextureView& result) noexcept {
                    const auto& r = static_cast<LeaseProbe*>(p)->catalog;
                    return r.read(r.context, binding, result);
                },
                [](void* p, const Binding& binding, const Version& version) noexcept {
                    auto& probe = *static_cast<LeaseProbe*>(p);
                    const auto& r = probe.catalog;
                    const Status status = r.check(r.context, binding, version);
                    if (status == Status::Ok && probe.reject && binding.lease == probe.reject) {
                        probe.hit = true;
                        return Status::Stale;
                    }
                    return status;
                },
                [](void* p, Binding& binding) noexcept {
                    const auto& r = static_cast<LeaseProbe*>(p)->catalog;
                    r.release(r.context, binding);
                }};
    }
};

struct App {
    nova::modules::ServiceSet services;
    nova::RuntimeToken runtime{};
    ServiceConfig config{};
    Project project{};
    Catalog catalog{};

    bool Start(const char* texture, LeaseProbe* probe = nullptr) {
        CHECK(OpenProject(project) == Status::Ok);
        config.types = project.types;
        config.typeCount = 2;
        const nova::modules::Service service{0x6001, nullptr, 0, &config, WorldService};
        nova::modules::ServicePath chain;
        CHECK(services.Create(&service, 1, chain, runtime) == Status::Ok);
        CHECK(OpenCatalog(catalog, runtime, texture) == Status::Ok);
        config.resources = probe ? probe->Wrap(catalog.resources) : catalog.resources;
        CHECK(nova::Start(runtime) == Status::Ok && config.store);
        CHECK(services.Query(runtime, service.id) == Status::Ok);
        return true;
    }

    bool Stats(ProjectStats& objects, CatalogStats& leases) const {
        CHECK(InspectProject(project, objects) == Status::Ok);
        CHECK(InspectCatalog(catalog, leases) == Status::Ok);
        CHECK(objects.prepared == objects.live + objects.retired && leases.acquired == leases.live + leases.released);
        return true;
    }

    bool Finish() {
        CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok && !config.store);
        ProjectStats objects;
        CatalogStats leases;
        CHECK(Stats(objects, leases));
        CHECK(!objects.live && !objects.contexts && !leases.live && leases.reads);
        printf("prepared=%llu retired=%llu acquired=%llu released=%llu reads=%llu\n",
               static_cast<unsigned long long>(objects.prepared), static_cast<unsigned long long>(objects.retired),
               static_cast<unsigned long long>(leases.acquired), static_cast<unsigned long long>(leases.released),
               static_cast<unsigned long long>(leases.reads));
        CHECK(CloseProject(project) == Status::Ok && CloseCatalog(catalog) == Status::Ok);
        CHECK(nova::Release(runtime) == Status::Ok);
        return true;
    }
};

struct Instance {
    CollectionRef owner{};
    EntityRef entities[5]{};
    ComponentRef components[4]{};
};

bool Counts(Store& store, WorldRef world, uint32_t instances, uint64_t* revision = nullptr) {
    WorldInfo info;
    OK(QueryWorld(store, world, info));
    CHECK(info.collections == instances && info.entities == instances * 5 && info.components == instances * 4);
    CHECK(info.advances == 0);
    if (revision) {
        *revision = info.revision;
    }
    return true;
}

// This path has no block, decoder, override or filesystem inputs.
bool Native(Store& store, WorldRef world, Edit& edit, float right) {
    OK(Begin(store, world, edit));
    Draft owner;
    OK(StageCollection(store, edit, kOuter, owner));
    Draft nodes[5]{};
    const uint32_t parent[]{0, 0, 1, 0, 3};
    for (uint32_t i = 0; i < 5; ++i) {
        EntityDesc entity;
        entity.owner.draft = owner;
        if (i) {
            entity.parent.draft = nodes[parent[i]];
        }
        entity.local = kLocals[i];
        entity.origin = kOrigins[i];
        OK(StageEntity(store, edit, entity, nodes[i]));
    }
    for (uint32_t side = 0; side < 2; ++side) {
        const EntityTarget leaf{{}, nodes[side ? 4 : 2]};
        const Field anchor{1, FieldKind::Entity, 0, {}, leaf};
        const Field halo[]{{1, FieldKind::Texture, 0, kBlade}, Alpha(right)};
        Draft component;
        OK(StageComponent(store, edit, {leaf, kAnchorType, 12, &anchor, 1}, component));
        OK(StageComponent(store, edit, {leaf, kHaloType, 11, halo, side && right != 1.0f ? 2u : 1u}, component));
    }
    return true;
}

bool Prepare(Store& store, WorldRef world, const Recipe& recipe, bool decoded, Edit& edit, float expected) {
    if (!decoded) {
        return Native(store, world, edit, expected);
    }
    PrefabLocation failure;
    OK(PreparePrefab(store, world, recipe.request, edit, failure));
    CHECK(edit.serial && edit.world == world);
    return true;
}

bool Publish(Store& store, Edit edit, Instance& instance) {
    Published created[10]{};
    uint32_t required = 0;
    created[0].entity.generation = 37;
    CHECK(Expect(Commit(store, edit, created, 9, required), Status::Capacity, Reason::Capacity));
    CHECK(required == 10 && created[0].entity.generation == 37);
    OK(Commit(store, edit, created, 10, required));
    CHECK(required == 10);
    for (uint32_t i = 0; i < 10; ++i) {
        const Kind kind = i == 0 ? Kind::Collection : (i < 6 ? Kind::Entity : Kind::Component);
        CHECK(created[i].draft == Draft{edit, kind, i});
    }
    instance.owner = created[0].collection;
    for (uint32_t i = 0; i < 5; ++i) {
        instance.entities[i] = created[i + 1].entity;
    }
    for (uint32_t i = 0; i < 4; ++i) {
        instance.components[i] = created[i + 6].component;
    }
    return true;
}

bool ReadHalo(const App& app, const ComponentView& view, float alpha) {
    CHECK(view.localId == 11 && view.ref.type == kHaloType && view.fieldCount == 2 && view.fields);
    const Field& texture = view.fields[view.fields[0].id == 1 ? 0 : 1];
    const Field& opacity = view.fields[view.fields[0].id == 2 ? 0 : 1];
    CHECK(texture.id == 1 && texture.kind == FieldKind::Texture && texture.texture == kBlade);
    CHECK(opacity.id == 2 && opacity.kind == FieldKind::Float32 && opacity.scalar == alpha);
    CHECK(view.bindingCount == 1 && view.bindings && view.bindings[0].field == 1);
    const Resources& res = app.config.resources;
    const Binding& binding = view.bindings[0].binding;
    CHECK(binding.key == kBlade && binding.version.runtime == app.runtime && !binding.version.device);
    TextureView image;
    CHECK(res.read(res.context, binding, image) == Status::Ok);
    CHECK(image.rgba && image.bytes == 16 && image.width == 2 && image.height == 2 && image.stride == 8);
    CHECK(!image.x && !image.y && image.sliceWidth == 1 && image.sliceHeight == 1);
    CHECK(image.rgba[0] == 255 && !image.rgba[1] && !image.rgba[2] && image.rgba[3] == 255);
    return true;
}

// Both live views and retained snapshots must agree with these independently
// specified origins, links, matrices, internal references and project values.
bool Verify(const App& app, const Instance& instance, float right, const SnapshotView* old = nullptr) {
    Store& store = *app.config.store;
    for (uint32_t i = 0; i < 5; ++i) {
        EntityView entity;
        const EntityRef ref = instance.entities[i];
        if (old) {
            for (uint32_t j = 0; j < old->info.entities; ++j) {
                if (old->entities[j].ref == ref) {
                    entity = old->entities[j];
                }
            }
        } else {
            OK(ReadEntity(store, ref, entity));
        }
        const EntityRef parent = i == 0 ? EntityRef{} : instance.entities[i == 2 || i == 4 ? i - 1 : 0];
        CHECK(entity.ref == ref && entity.owner == instance.owner && entity.parent == parent);
        CHECK(Same(entity.origin, kOrigins[i]) && Same(entity.local, kLocals[i]) && Same(entity.world, kWorlds[i]));
    }
    for (uint32_t i = 0; i < 4; ++i) {
        const ComponentRef ref = instance.components[i];
        ComponentView component;
        if (old) {
            for (uint32_t j = 0; j < old->info.components; ++j) {
                if (old->components[j].ref == ref) {
                    component = old->components[j];
                }
            }
        } else {
            OK(ReadComponent(store, ref, component));
        }
        const EntityRef leaf = instance.entities[i < 2 ? 2 : 4];
        CHECK(component.ref == ref && ref.entity == leaf);
        if (i & 1) {
            CHECK(ReadHalo(app, component, i == 1 ? 1.0f : right));
        } else {
            CHECK(component.localId == 12 && ref.type == kAnchorType && component.fieldCount == 1 && component.fields);
            const Field& target = component.fields[0];
            CHECK(target.id == 1 && target.kind == FieldKind::Entity && target.target.ref == leaf);
            CHECK(target.target.draft == Draft{});
        }
    }
    return true;
}

bool VerifyOld(const App& app, Snapshot snapshot, const Instance& instance, uint64_t revision) {
    SnapshotView view;
    OK(ReadSnapshot(*app.config.store, snapshot, view));
    CHECK(view.entities && view.components && view.info.revision == revision && !view.info.advances);
    CHECK(view.info.collections == 1 && view.info.entities == 5 && view.info.components == 4);
    return Verify(app, instance, 0.625f, &view);
}

bool FinishEdit(Store& store, Edit edit) {
    uint32_t required = UINT32_MAX;
    OK(Commit(store, edit, nullptr, 0, required));
    CHECK(!required);
    return true;
}

bool Unload(Store& store, CollectionRef owner) {
    Edit edit;
    OK(Begin(store, owner.world, edit));
    OK(StageUnload(store, edit, owner));
    return FinishEdit(store, edit);
}

bool LastFieldFailure(App& app, WorldRef world, bool decoded, const Inputs& inputs, const Instance& first,
                      Snapshot snapshot, uint64_t revision, Instance& second) {
    Store& store = *app.config.store;
    ProjectStats before;
    CatalogStats oldLeases;
    CHECK(app.Stats(before, oldLeases));
    Recipe recipe(inputs, 3, 1.5f);
    Edit edit;
    CHECK(Prepare(store, world, recipe, decoded, edit, 1.5f));
    CHECK(Counts(store, world, 1) && Verify(app, first, 0.625f));
    Published unpublished[10]{};
    uint32_t count = 0;
    const Outcome error = Commit(store, edit, unpublished, 10, count);
    CHECK(Expect(error, Status::Invalid, Reason::Field) && error.index == 9 && error.field == 2);
    CHECK(error.origin.entity.world == world && !error.origin.entity.generation && !error.origin.generation);
    for (const Published& entry : unpublished) {
        CHECK(entry.draft == Draft{} && !entry.entity.generation && !entry.component.generation &&
              !entry.collection.generation);
    }
    OK(Discard(store, edit));
    if (decoded) {
        // Mapping a failed command needs the placement and field tables only.
        PrefabRequest ids = recipe.request;
        ids.blocks = nullptr;
        ids.blockCount = 0;
        const PrefabLocation at = LocatePrefab(ids, error);
        CHECK(Same(at.origin, kRightLeaf) && at.type == kHaloType && at.localId == 11);
        CHECK(at.field == 2 && at.layer == PrefabLayer::Argument);
    }
    ProjectStats after;
    CatalogStats leases;
    CHECK(app.Stats(after, leases));
    CHECK(after.live == before.live && after.prepared == before.prepared + 3 && after.retired == before.retired + 3);
    CHECK(leases.live == oldLeases.live && leases.acquired == oldLeases.acquired + 1 &&
          leases.released == oldLeases.released + 1);
    uint64_t observed = 0;
    CHECK(Counts(store, world, 1, &observed) && observed == revision);
    CHECK(Verify(app, first, 0.625f) && VerifyOld(app, snapshot, first, revision));

    // Correct only the bad argument. The left branch still uses its default.
    recipe.changes[2].value.field.scalar = 0.25f;
    CHECK(Prepare(store, world, recipe, decoded, edit, 0.25f));
    CHECK(Publish(store, edit, second));
    CHECK(Counts(store, world, 2, &observed) && observed == revision + 1);
    CHECK(second.owner != first.owner && second.entities[4] != first.entities[4]);
    CHECK(Verify(app, first, 0.625f) && Verify(app, second, 0.25f) && VerifyOld(app, snapshot, first, revision));
    printf("%s: command 9 right [17,4]/9 Halo 11 field 2 rejected 1.5, retired 3, released 1, retry 0.25 -> 10/8\n",
           decoded ? "decoded" : "native");
    return true;
}

bool Scenario(App& app, const Inputs& input, bool decoded, WorldRef world, Instance& first) {
    Store& store = *app.config.store;
    const float expected[]{1.0f, 0.5f, 0.625f};
    for (uint32_t layers = 0; layers < 3; ++layers) {
        Edit edit;
        {
            Inputs transient = input;
            Recipe recipe(transient, layers);
            if (layers == 2) {
                // A lower layer appearing last must not win over the scene.
                const PrefabOverride placement = recipe.changes[0];
                recipe.changes[0] = recipe.changes[1];
                recipe.changes[1] = placement;
            }
            CHECK(Prepare(store, world, recipe, decoded, edit, expected[layers]));
            memset(transient.bytes, 0, sizeof(transient.bytes));
            recipe.changes[0].value.field.scalar = 1.5f;
        }
        CHECK(Counts(store, world, 0));
        CHECK(Publish(store, edit, first));
        CHECK(Counts(store, world, 1) && Verify(app, first, expected[layers]));
        if (layers < 2) {
            CHECK(Unload(store, first.owner));
        }
    }
    uint64_t revision = 0;
    CHECK(Counts(store, world, 1, &revision));
    Snapshot snapshot;
    OK(Capture(store, world, snapshot));
    CHECK(VerifyOld(app, snapshot, first, revision));
    Instance second;
    CHECK(LastFieldFailure(app, world, decoded, input, first, snapshot, revision, second));

    Edit update;
    OK(Begin(store, world, update));
    OK(StageField(store, update, second.components[3], Alpha(0.75f)));
    CHECK(FinishEdit(store, update));
    CHECK(Verify(app, second, 0.75f) && Verify(app, first, 0.625f));
    CHECK(Unload(store, second.owner));
    ComponentView removed;
    CHECK(Expect(ReadComponent(store, second.components[3], removed), Status::Stale, Reason::StaleComponent));
    CHECK(Counts(store, world, 1) && Verify(app, first, 0.625f));
    CHECK(VerifyOld(app, snapshot, first, revision));
    OK(ReleaseSnapshot(store, snapshot));
    printf("%s: template=1 placement=0.5 scene=0.625, update and unload isolated, retained snapshot intact\n",
           decoded ? "decoded" : "native");
    return true;
}

bool ImageBindings(App& app, const Inputs& input) {
    Store& store = *app.config.store;
    WorldRef world;
    OK(OpenWorld(store, world));
    const uint64_t roots[]{kMain, kPreview};
    ComponentRef images[2]{};
    CollectionRef owners[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        Recipe recipe(input);
        const Origin origin{roots[i], roots[i], 1};
        const PrefabNode node{origin};
        const PrefabComponent image{origin, kHaloType, 11, PrefabSource::Image, 1};
        const PrefabRequest request{roots[i], recipe.blocks, 5, &node, 1, &image, 1};
        Edit edit;
        PrefabLocation failure;
        OK(PreparePrefab(store, world, request, edit, failure));
        Published records[3]{};
        uint32_t required = 0;
        OK(Commit(store, edit, records, 3, required));
        CHECK(required == 3 && records[2].component.entity == records[1].entity);
        owners[i] = records[0].collection;
        images[i] = records[2].component;
        EntityView entity;
        OK(ReadEntity(store, records[1].entity, entity));
        CHECK(Same(entity.origin, origin) && entity.owner == owners[i]);
    }
    ComponentView mainImage;
    ComponentView preview;
    OK(ReadComponent(store, images[0], mainImage));
    OK(ReadComponent(store, images[1], preview));
    CHECK(ReadHalo(app, mainImage, 1.0f) && ReadHalo(app, preview, 1.0f));
    CHECK(mainImage.bindings[0].binding.lease != preview.bindings[0].binding.lease);
    CHECK(mainImage.bindings[0].binding.version == preview.bindings[0].binding.version);
    CHECK(Unload(store, owners[0]));
    OK(ReadComponent(store, images[1], preview));
    CHECK(ReadHalo(app, preview, 1.0f));
    OK(CloseWorld(store, world));
    puts("V05: main and preview image -> Halo 11 field 1, independent leases, red RGBA8 slice 7");
    return true;
}

// NBL1 test mutations operate on private copies. Never reinterpret a packed
// row as a C++ object or make the decoder produce its own test input.
void Wire(uint8_t* dst, uint64_t value, unsigned size = 8) {
    for (unsigned i = 0; i < size; ++i) {
        dst[i] = static_cast<uint8_t>(value & 255u);
        value >>= 8;
    }
}

// A project-defined tile index has no texture binding. Its full unsigned
// range is meaningful, including values not exactly representable by float.
constexpr uint64_t kTileType = 0xd500000000000041ULL;
constexpr uint64_t kTileField = 0x100000007ULL;
constexpr uint64_t kTileAsset = 0xc500000000000041ULL;
constexpr Origin kTileOrigin{kTileAsset, kTileAsset, 23};

Field TileIndex(uint32_t value) {
    Field field{kTileField, FieldKind::UInt32};
    field.integer = value;
    return field;
}

struct TileProvider {
    struct Object {
        Field index{};
        bool active = false;
    };
    Object slots[4]{};
    uint32_t prepared = 0;
    uint32_t rejected = 0;
    uint32_t retired = 0;

    static Status Prepare(void* context, const void* old, const Field* fields, uint32_t count, void*& fresh,
                          uint64_t& failed) noexcept {
        auto& provider = *static_cast<TileProvider*>(context);
        if (old && !static_cast<const Object*>(old)->active) {
            return Status::Stale;
        }
        if (count != 1 || !fields || fields->id != kTileField || fields->kind != FieldKind::UInt32) {
            failed = count && fields ? fields->id : kTileField;
            ++provider.rejected;
            return Status::Invalid;
        }
        for (Object& slot : provider.slots) {
            if (!slot.active) {
                slot = {TileIndex(fields->integer), true};
                fresh = &slot;
                ++provider.prepared;
                return Status::Ok;
            }
        }
        return Status::Capacity;
    }
    static Status Read(void*, const void* data, const Field*& fields, uint32_t& count) noexcept {
        const auto& slot = *static_cast<const Object*>(data);
        if (!slot.active) {
            return Status::Stale;
        }
        fields = &slot.index;
        count = 1;
        return Status::Ok;
    }
    static void Retire(void* context, void* data) noexcept {
        *static_cast<Object*>(data) = {};
        ++static_cast<TileProvider*>(context)->retired;
    }
};

bool StageTile(Store& store, WorldRef world, Edit& edit, uint32_t value, bool decoded, uint32_t layers) {
    if (!decoded) {
        OK(Begin(store, world, edit));
        Draft owner, node, component;
        OK(StageCollection(store, edit, kTileAsset, owner));
        EntityDesc desc;
        desc.owner.draft = owner;
        desc.origin = kTileOrigin;
        OK(StageEntity(store, edit, desc, node));
        const Field index = TileIndex(value);
        OK(StageComponent(store, edit, {{{}, node}, kTileType, 41, &index, 1}, component));
        return true;
    }

    // Independent one-node NBL1 block. The intrinsic row is empty. The
    // project row owns one tag 4 field with no target or subresource.
    uint8_t data[120]{'N', 'B', 'L', '1', 1, 0, 2};
    Wire(data + 8, kTileAsset);
    Wire(data + 16, sizeof(data), 4);
    Wire(data + 24, 1, 4);
    Wire(data + 28, 2, 4);
    Wire(data + 32, 1, 4);
    Wire(data + 40, kTileOrigin.node);
    Wire(data + 52, 2, 4);
    Wire(data + 56, 0xb500000000000002ULL);
    Wire(data + 72, kTileType);
    Wire(data + 84, 1, 4);
    Wire(data + 88, kTileField);
    Wire(data + 104, value);
    data[112] = 4;
    const PrefabBlock block{kTileAsset, data, sizeof(data)};
    const PrefabNode node{kTileOrigin};
    const PrefabComponent component{kTileOrigin, kTileType, 41};
    PrefabOverride overrides[]{{kTileOrigin, kTileType, 41, PrefabLayer::Argument, {TileIndex(16777217)}},
                               {kTileOrigin, kTileType, 41, PrefabLayer::Scene, {TileIndex(0)}},
                               {kTileOrigin, kTileType, 41, PrefabLayer::Placement, {TileIndex(UINT32_MAX)}}};
    CHECK(layers <= 3);
    const PrefabRequest request{kTileAsset, &block, 1, &node, 1, &component, 1, overrides + (3 - layers), layers};
    PrefabLocation where;
    if (layers == 3) {
        overrides[0].value.field.kind = FieldKind::Float32;
        const Outcome result = PreparePrefab(store, world, request, edit, where);
        CHECK(Expect(result, Status::Invalid, Reason::Field) && edit == Edit{} && result.field == kTileField);
        CHECK(Same(where.origin, kTileOrigin) && where.type == kTileType && where.localId == 41 &&
              where.field == kTileField && where.layer == PrefabLayer::Argument);
        overrides[0].value.field = TileIndex(16777217);
    }
    OK(PreparePrefab(store, world, request, edit, where));
    memset(data, 0, sizeof(data));
    return true;
}

bool ExactTile(const ComponentView& view, ComponentRef ref, uint32_t expected) {
    CHECK(view.ref == ref && view.ref.type == kTileType && view.localId == 41 && !view.bindingCount);
    CHECK(view.fieldCount == 1 && view.fields && view.fields->id == kTileField);
    CHECK(view.fields->kind == FieldKind::UInt32 && view.fields->integer == expected);
    return true;
}

bool TileCase(Store& store, WorldRef world, TileProvider& project, bool decoded, uint32_t value, uint32_t layers = 0) {
    const uint32_t expected = layers == 0 ? value : (layers == 1 ? UINT32_MAX : (layers == 2 ? 0u : 16777217u));
    const uint32_t changed = expected == 16777217 ? UINT32_MAX : 16777217u;
    const uint32_t prepared = project.prepared;
    const uint32_t rejected = project.rejected;
    Edit edit;
    CHECK(StageTile(store, world, edit, value, decoded, layers));
    CHECK(project.prepared == prepared && project.rejected == rejected);
    Published out[3]{};
    uint32_t required = 0;
    OK(Commit(store, edit, out, 3, required));
    const ComponentRef ref = out[2].component;
    CHECK(required == 3 && ref.entity == out[1].entity && project.prepared == prepared + 1);
    ComponentView live;
    OK(ReadComponent(store, ref, live));
    CHECK(ExactTile(live, ref, expected));
    Snapshot snapshot;
    OK(Capture(store, world, snapshot));
    WorldInfo prior;
    OK(QueryWorld(store, world, prior));
    CHECK(prior.collections == 1 && prior.entities == 1 && prior.components == 1 && !prior.advances);

    // A valid private update followed by a type error must leave the
    // published object and its snapshot unchanged, even for UINT32_MAX.
    OK(Begin(store, world, edit));
    OK(StageField(store, edit, ref, TileIndex(changed)));
    OK(StageField(store, edit, ref, {kTileField, FieldKind::Float32, 1.0f}));
    const Outcome failure = Commit(store, edit, nullptr, 0, required);
    CHECK(Expect(failure, Status::Invalid, Reason::Field) && failure.index == 1 && failure.origin == ref &&
          failure.field == kTileField);
    OK(Discard(store, edit));
    CHECK(project.prepared == prepared + 2 && project.rejected == rejected + 1 && project.retired == prepared + 1);
    WorldInfo info;
    OK(QueryWorld(store, world, info));
    CHECK(info.revision == prior.revision && info.collections == 1 && info.entities == 1 && info.components == 1);
    OK(ReadComponent(store, ref, live));
    CHECK(ExactTile(live, ref, expected));
    OK(Begin(store, world, edit));
    OK(StageField(store, edit, ref, TileIndex(changed)));
    CHECK(FinishEdit(store, edit));
    OK(ReadComponent(store, ref, live));
    CHECK(ExactTile(live, ref, changed));
    OK(QueryWorld(store, world, info));
    CHECK(info.revision == prior.revision + 1 && !info.advances);
    CHECK(Unload(store, out[0].collection));
    CHECK(Expect(ReadComponent(store, ref, live), Status::Stale, Reason::StaleComponent));
    SnapshotView previous;
    OK(ReadSnapshot(store, snapshot, previous));
    CHECK(previous.info.components == 1 && previous.components && previous.info.revision == prior.revision);
    CHECK(ExactTile(previous.components[0], ref, expected));
    OK(ReleaseSnapshot(store, snapshot));
    CHECK(project.prepared == prepared + 3 && project.retired == project.prepared && Counts(store, world, 0));
    return true;
}

bool Integers() {
    TileProvider project;
    const TypeOps type{kTileType, false, &project, TileProvider::Prepare, TileProvider::Read, TileProvider::Retire};
    ServiceConfig config{&type, 1};
    const nova::modules::Service service{0x6001, nullptr, 0, &config, WorldService};
    nova::modules::ServiceSet services;
    nova::modules::ServicePath chain;
    nova::RuntimeToken runtime;
    CHECK(services.Create(&service, 1, chain, runtime) == Status::Ok);
    CHECK(nova::Start(runtime) == Status::Ok && config.store);
    Store& store = *config.store;
    WorldRef world;
    OK(OpenWorld(store, world));
    const uint32_t values[]{0, 16777217, UINT32_MAX};
    for (uint32_t value : values) {
        CHECK(TileCase(store, world, project, false, value));
        CHECK(TileCase(store, world, project, true, value));
    }
    for (uint32_t layers = 1; layers <= 3; ++layers) {
        CHECK(TileCase(store, world, project, true, 17, layers));
    }
    OK(CloseWorld(store, world));
    CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok && !config.store);
    CHECK(nova::Release(runtime) == Status::Ok);
    CHECK(project.prepared == 27 && project.retired == 27 && project.rejected == 9);
    puts("uint32: native and NBL1 exact 0 16777217 4294967295, overrides, wrong type, rollback and retry ok");
    return true;
}

enum class Bad {
    Short,
    Count,
    Padding,
    MissingBlock,
    Loop,
    DuplicateSource,
    DuplicateBinding,
    AmbiguousBinding,
    DuplicateWrite,
    UnknownComponent,
    MissingTarget,
    MismatchedKind,
    Integer,
    IntegerHigh,
    IntegerTarget,
    IntegerLocal,
    LocalPresence,
    CountCases
};

bool RejectInput(App& app, const Inputs& original, const Instance& first, Bad which) {
    Store& store = *app.config.store;
    const WorldRef world = first.owner.world;
    Inputs input = original;
    Recipe recipe(input);
    uint8_t* leaf = input.bytes[2] + 1;
    uint8_t* branch = input.bytes[1] + 1;
    Reason reason = Reason::Field;
    Status status = Status::Invalid;
    switch (which) {
        case Bad::Short:
            --recipe.blocks[2].byteCount;
            break;
        case Bad::Count:
            Wire(leaf + 24, UINT32_MAX, 4);
            break;
        case Bad::Padding:
            leaf[114] = 0x7f;
            break;
        case Bad::MissingBlock:
            Wire(branch + 112, kOuter + 100);
            status = Status::Unavailable;
            reason = Reason::Missing;
            break;
        case Bad::Loop:
            Wire(branch + 112, kOuter);
            status = Status::Conflict;
            reason = Reason::Cycle;
            break;
        case Bad::DuplicateSource:
            // A valid second Halo row has its own contiguous field. There is
            // no component LocalId in the wire format to disambiguate them.
            memmove(leaf + 104, leaf + 88, 32);
            memcpy(leaf + 136, leaf + 104, 32);
            memcpy(leaf + 88, leaf + 72, 16);
            Wire(leaf + 96, 1, 4);
            Wire(leaf + 16, 168, 4);
            Wire(leaf + 28, 3, 4);
            Wire(leaf + 32, 2, 4);
            Wire(leaf + 52, 3, 4);
            recipe.blocks[2].byteCount = 168;
            status = Status::Conflict;
            reason = Reason::Ambiguous;
            break;
        case Bad::DuplicateBinding:
        case Bad::AmbiguousBinding:
            recipe.components[2] = recipe.components[3];
            status = Status::Conflict;
            reason = Reason::Duplicate;
            if (which == Bad::AmbiguousBinding) {
                recipe.components[2].localId = 13;
                reason = Reason::Ambiguous;
            }
            break;
        case Bad::DuplicateWrite:
            recipe.changes[3] = recipe.changes[2];
            recipe.changes[3].value.field.scalar = 0.75f;
            recipe.request.overrideCount = 4;
            status = Status::Conflict;
            reason = Reason::Duplicate;
            break;
        case Bad::UnknownComponent:
            recipe.changes[2].localId += uint64_t{1} << 32;
            status = Status::Unavailable;
            reason = Reason::Missing;
            break;
        case Bad::MissingTarget:
            recipe.anchors[1].internalTarget.node += uint64_t{1} << 32;
            status = Status::Unavailable;
            reason = Reason::Missing;
            break;
        case Bad::MismatchedKind:
            recipe.changes[2].value.field.id = 1; // A float cannot replace the texture.
            break;
        case Bad::Integer:
        case Bad::IntegerHigh:
        case Bad::IntegerTarget:
        case Bad::IntegerLocal:
            // Preserve the original tag 4, value 7 test. It is a legal NBL1
            // integer, but the installed Halo factory requires a texture here.
            Wire(leaf + 96, 0);
            leaf[112] = 4;
            leaf[113] = 0;
            if (which == Bad::IntegerHigh) {
                leaf[108] = 1;
            } else if (which == Bad::IntegerTarget) {
                Wire(leaf + 96, kBlade.guid);
            } else if (which == Bad::IntegerLocal) {
                leaf[113] = 1;
            }
            break;
        case Bad::LocalPresence:
            leaf[113] = 0; // LocalId 7 is still present in the value bytes.
            break;
        case Bad::CountCases:
            return false;
    }
    uint64_t before = 0;
    CHECK(Counts(store, world, 1, &before));
    Edit rejected;
    PrefabLocation location;
    const Outcome result = PreparePrefab(store, world, recipe.request, rejected, location);
    if (which == Bad::Integer) {
        OK(result);
        ProjectStats objects;
        CatalogStats leases;
        CHECK(app.Stats(objects, leases));
        Published out[10]{};
        uint32_t count = UINT32_MAX;
        const Outcome error = Commit(store, rejected, out, 10, count);
        CHECK(Expect(error, Status::Invalid, Reason::Field) && error.index == 7 && error.field == 1);
        CHECK(count == UINT32_MAX && !out[0].collection.generation && !out[7].component.generation);
        const PrefabLocation at = LocatePrefab(recipe.request, error);
        CHECK(Same(at.origin, kLeftLeaf) && at.type == kHaloType && at.localId == 11);
        CHECK(at.field == 1 && at.layer == PrefabLayer::Template);
        OK(Discard(store, rejected));
        ProjectStats retired;
        CatalogStats returned;
        CHECK(app.Stats(retired, returned));
        CHECK(retired.live == objects.live && retired.prepared == objects.prepared + 1 &&
              retired.retired == objects.retired + 1);
        CHECK(returned.live == leases.live && returned.acquired == leases.acquired &&
              returned.released == leases.released);
    } else if (!Expect(result, status, reason) || rejected != Edit{}) {
        fprintf(stderr, "bad input case=%u\n", static_cast<unsigned>(which));
        return false;
    }
    if (which == Bad::IntegerHigh || which == Bad::IntegerTarget || which == Bad::IntegerLocal) {
        CHECK(result.field == 1 && location.field == 1 && location.type == kHaloType && location.localId == 11);
    }
    if (which == Bad::DuplicateWrite || which == Bad::UnknownComponent || which == Bad::MismatchedKind) {
        CHECK(Same(location.origin, kRightLeaf) && location.type == kHaloType);
        CHECK(location.field == recipe.changes[2].value.field.id && location.localId == recipe.changes[2].localId);
        CHECK(location.layer == PrefabLayer::Argument);
    }
    uint64_t after = 0;
    CHECK(Counts(store, world, 1, &after) && after == before && Verify(app, first, 0.625f));
    // A failed decode must not leave an edit locked. Reprepare the unmutated
    // request and cancel this candidate, keeping the baseline for the next case.
    Recipe restored(original);
    Edit retry;
    OK(PreparePrefab(store, world, restored.request, retry, location));
    if (which == Bad::Integer) {
        Instance second;
        CHECK(Publish(store, retry, second) && Counts(store, world, 2));
        CHECK(Verify(app, first, 0.625f) && Verify(app, second, 0.25f));
        CHECK(Unload(store, second.owner) && Counts(store, world, 1) && Verify(app, first, 0.625f));
        puts("tag 4 value 7: NBL1 accepted, Halo texture rejected at command 7 field 1, repaired and published");
    } else {
        OK(Discard(store, retry));
    }
    return true;
}

bool BadCommits(App& app, const Inputs& input, const Instance& first, EntityRef foreignParent) {
    Store& store = *app.config.store;
    const WorldRef world = first.owner.world;
    uint64_t revision = 0;
    CHECK(Counts(store, world, 1, &revision));
    for (uint32_t mode = 0; mode < 3; ++mode) {
        Inputs bad = input;
        Recipe recipe(bad);
        uint8_t* leaf = bad.bytes[2] + 1;
        if (mode == 0) {
            recipe.nodes[0].externalParent = foreignParent;
        } else if (mode == 1) {
            // Valid table, but no required project texture field.
            Wire(leaf + 16, 88, 4);
            Wire(leaf + 32, 0, 4);
            Wire(leaf + 84, 0, 4);
            recipe.blocks[2].byteCount = 88;
        } else {
            Wire(leaf + 104, 8); // Exists in no loaded slice.
        }
        Edit edit;
        PrefabLocation location;
        OK(PreparePrefab(store, world, recipe.request, edit, location));
        OK(StageUnload(store, edit, first.owner));
        Published entries[10]{};
        uint32_t count = 0;
        const Outcome error = Commit(store, edit, entries, 10, count);
        const PrefabLocation at = LocatePrefab(recipe.request, error);
        if (!mode) {
            CHECK(Expect(error, Status::Invalid, Reason::WrongWorld));
            CHECK(error.index == 1 && error.origin.entity == foreignParent && Same(at.origin, kRoot));
        } else {
            CHECK(mode == 1 ? Expect(error, Status::Invalid, Reason::Field)
                            : Expect(error, Status::Unavailable, Reason::Resource));
            CHECK(error.index == 7 && error.field == 1 && at.field == 1);
            CHECK(Same(at.origin, kLeftLeaf) && at.type == kHaloType && at.localId == 11);
        }
        OK(Discard(store, edit));
        uint64_t after = 0;
        CHECK(Counts(store, world, 1, &after) && after == revision && Verify(app, first, 0.625f));
    }
    puts("replacement rejected: cross-world parent, missing required texture, missing slice 8, old collection still "
         "live");
    return true;
}

bool Replace(App& app, const Inputs& input, const Instance& original) {
    Store& store = *app.config.store;
    const WorldRef world = original.owner.world;
    uint64_t before = 0;
    Snapshot snapshot;
    CHECK(Counts(store, world, 1, &before));
    OK(Capture(store, world, snapshot));
    Recipe recipe(input);
    Edit edit;
    PrefabLocation failure;
    OK(PreparePrefab(store, world, recipe.request, edit, failure));
    OK(StageUnload(store, edit, original.owner));
    CHECK(Verify(app, original, 0.625f));
    Instance replacement;
    CHECK(Publish(store, edit, replacement));
    uint64_t after = 0;
    CHECK(Counts(store, world, 1, &after) && after == before + 1);
    CHECK(Verify(app, replacement, 0.25f) && VerifyOld(app, snapshot, original, before));
    EntityView lost;
    CHECK(Expect(ReadEntity(store, original.entities[0], lost), Status::Stale, Reason::StaleEntity));
    OK(ReleaseSnapshot(store, snapshot));
    CHECK(Unload(store, replacement.owner));
    CHECK(Counts(store, world, 0));
    return true;
}

enum class Fault { Transform, NewLease, OldLease };

// These errors occur only after the final command. An unrelated command
// appended by the caller must not change which origin is reported.
bool FinalValidation(App& app, LeaseProbe& probe, const Inputs& input, Fault fault, bool append, bool& precise) {
    Store& store = *app.config.store;
    WorldRef world;
    OK(OpenWorld(store, world));
    Edit edit;
    Instance first;
    CHECK(Native(store, world, edit, 0.625f) && Publish(store, edit, first));
    uint64_t before = 0;
    CHECK(Counts(store, world, 1, &before));
    Snapshot snapshot;
    OK(Capture(store, world, snapshot));
    ProjectStats objects;
    CatalogStats leases;
    CHECK(app.Stats(objects, leases));
    ComponentView left;
    OK(ReadComponent(store, first.components[1], left));
    CHECK(ReadHalo(app, left, 1.0f));
    const uint64_t oldLease = left.bindings[0].binding.lease;
    Recipe recipe(input);
    if (fault == Fault::Transform) {
        // Finite inputs, but the product with the root's 2.0f overflows.
        recipe.nodes[2].local.m00 = 3.0e38f;
    }
    CHECK(Prepare(store, world, recipe, true, edit, 0.25f));
    if (append) {
        Draft extra;
        OK(StageEntity(store, edit, {}, extra));
    }
    probe.hit = false;
    probe.selectNext = fault == Fault::NewLease;
    probe.reject = fault == Fault::OldLease ? oldLease : 0;
    Published out[11]{};
    uint32_t count = UINT32_MAX;
    const Outcome error = Commit(store, edit, out, 11, count);
    const PrefabLocation at = LocatePrefab(recipe.request, error);
    CHECK(count == UINT32_MAX);
    for (const Published& item : out) {
        CHECK(item.draft == Draft{} && item.collection == CollectionRef{} && item.entity == EntityRef{} &&
              item.component == ComponentRef{});
    }
    const uint32_t expected = fault == Fault::Transform ? 2u : (fault == Fault::NewLease ? 7u : UINT32_MAX);
    bool located = error.index == expected;
    if (fault == Fault::Transform) {
        CHECK(Expect(error, Status::Invalid, Reason::Field) && !error.field && !probe.hit);
        located = located && Same(at.origin, kLeftBranch) && !at.type && !at.field;
    } else {
        CHECK(Expect(error, Status::Stale, Reason::Resource) && error.field == 1 && probe.hit);
        if (fault == Fault::NewLease) {
            CHECK(probe.reject != oldLease && !error.origin.generation && !error.origin.entity.generation);
            located = located && Same(at.origin, kLeftLeaf) && at.type == kHaloType && at.localId == 11 &&
                      at.field == 1 && at.layer == PrefabLayer::Template;
        } else {
            CHECK(error.origin == first.components[1]);
            located = located && Same(at.origin, {}) && !at.type && !at.field;
        }
    }
    probe.reject = 0;
    OK(Discard(store, edit));
    ProjectStats after;
    CatalogStats returned;
    CHECK(app.Stats(after, returned));
    CHECK(after.live == objects.live && after.prepared == objects.prepared + 4 && after.retired == objects.retired + 4);
    CHECK(returned.live == leases.live && returned.acquired == leases.acquired + 2 &&
          returned.released == leases.released + 2);
    uint64_t revision = 0;
    CHECK(Counts(store, world, 1, &revision) && revision == before);
    CHECK(Verify(app, first, 0.625f) && VerifyOld(app, snapshot, first, before));
    recipe.nodes[2].local = kLocals[1];
    Instance second;
    CHECK(Prepare(store, world, recipe, true, edit, 0.25f) && Publish(store, edit, second));
    CHECK(Counts(store, world, 2, &revision) && revision == before + 1);
    CHECK(Verify(app, second, 0.25f) && Verify(app, first, 0.625f) && VerifyOld(app, snapshot, first, before));
    OK(ReleaseSnapshot(store, snapshot));
    OK(CloseWorld(store, world));
    const char* label = fault == Fault::Transform ? "branch" : (fault == Fault::NewLease ? "new lease" : "old lease");
    printf("final validation %s appended=%d expected=%u actual=%u located=%d rollback and retry ok\n", label, append,
           expected, error.index, located);
    precise = precise && located;
    return true;
}

bool Diagnostics(const char* texture, const Inputs& input) {
    LeaseProbe probe;
    App app;
    CHECK(app.Start(texture, &probe));
    bool precise = true;
    const Fault cases[]{Fault::Transform, Fault::NewLease, Fault::OldLease};
    for (Fault fault : cases) {
        CHECK(FinalValidation(app, probe, input, fault, false, precise));
        CHECK(FinalValidation(app, probe, input, fault, true, precise));
    }
    CHECK(app.Finish());
    CHECK(precise);
    return true;
}

bool Run(const char* texture, const char* folder) {
    Inputs input;
    CHECK(input.Load(folder));
    const Inputs unchanged = input;
    CHECK(Integers());
    CHECK(Diagnostics(texture, input));
    App app;
    CHECK(app.Start(texture));
    Store& store = *app.config.store;
    WorldRef code;
    WorldRef data;
    OK(OpenWorld(store, code));
    OK(OpenWorld(store, data));
    Instance native;
    Instance decoded;
    CHECK(Scenario(app, input, false, code, native));
    CHECK(Scenario(app, input, true, data, decoded));
    CHECK(Verify(app, native, 0.625f));
    CHECK(ImageBindings(app, input));
    for (unsigned i = 0; i < static_cast<unsigned>(Bad::CountCases); ++i) {
        CHECK(RejectInput(app, input, decoded, static_cast<Bad>(i)));
    }
    printf("rejected %u malformed or ambiguous requests, every edit reusable\n",
           static_cast<unsigned>(Bad::CountCases) - 1);
    CHECK(BadCommits(app, input, decoded, native.entities[0]));
    CHECK(Replace(app, input, decoded));
    CHECK(Verify(app, native, 0.625f) && Counts(store, code, 1));
    CHECK(memcmp(input.bytes, unchanged.bytes, sizeof(input.bytes)) == 0);
    OK(CloseWorld(store, data));
    OK(CloseWorld(store, code));
    return app.Finish();
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        fputs("usage: world_prefab blade.nrg1 block_directory\n", stderr);
        return 2;
    }
    if (!Run(argv[1], argv[2])) {
        return 1;
    }
    puts("world_prefab=ok");
    return 0;
}
