// Installed SDK consumer. The game owns simulation and input. The frame
// receiver owns a copy of the accepted CPU commands, never borrowed pointers.
#include <nova/services.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_prefab.hpp>
#include <project/draw_catalog.hpp>
#include <project/halo_adapter.hpp>

#include <new>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::world;
using namespace world_test;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "world_draw failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                             \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Is((__VA_ARGS__), Status::Ok, Reason::None))

bool Is(Outcome result, Status expected, Reason reason) {
    if (result.status == expected && result.reason == reason) {
        return true;
    }
    fprintf(stderr, "status=%u reason=%u, expected %u %u\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.reason), static_cast<unsigned>(expected), static_cast<unsigned>(reason));
    return false;
}

constexpr TextureKey kBlade{0xc300000000000012ULL, 7, 1};
constexpr TextureKey kOther{0xc300000000000013ULL, 7, 1};
constexpr uint64_t kMain = 0xc300000000000021ULL;
constexpr uint64_t kPreview = 0xc300000000000022ULL;
constexpr uint64_t kOuter = 0xc500000000000001ULL;
constexpr uint64_t kBranch = 0xc500000000000002ULL;
constexpr uint64_t kLeaf = 0xc500000000000003ULL;
constexpr uint64_t kWide = 0x10000000bULL;
constexpr uint32_t kLimit = 32;

bool BuildId(const char* input, uint8_t* bytes) {
    CHECK(strlen(input) == 64);
    const char* alphabet = "0123456789abcdef";
    uint8_t any = 0;
    for (uint32_t i = 0; i < 32; ++i) {
        const char* a = strchr(alphabet, input[2 * i]);
        const char* b = strchr(alphabet, input[2 * i + 1]);
        CHECK(a && b);
        bytes[i] = static_cast<uint8_t>(16 * (a - alphabet) + (b - alphabet));
        any |= bytes[i];
    }
    return any != 0;
}

struct Blocks {
    uint8_t bytes[5][201]{};
    PrefabBlock blocks[5]{};
    bool Load(const char* path) {
        const char* names[]{"main", "preview", "outer", "branch", "leaf"};
        const uint64_t ids[]{kMain, kPreview, kOuter, kBranch, kLeaf};
        const uint32_t sizes[]{104, 104, 200, 136, 120};
        for (uint32_t i = 0; i < 5; ++i) {
            char file[4096]{};
            const int n = snprintf(file, sizeof(file), "%s/%s.nbl1", path, names[i]);
            CHECK(n > 0 && static_cast<size_t>(n) < sizeof(file));
#ifdef _MSC_VER
            FILE* source = nullptr;
            CHECK(fopen_s(&source, file, "rb") == 0 && source);
#else
            FILE* source = fopen(file, "rb");
            CHECK(source);
#endif
            const size_t size = fread(bytes[i], 1, sizeof(bytes[i]), source);
            const bool good = !ferror(source);
            CHECK(fclose(source) == 0 && good && size == sizes[i]);
            blocks[i] = {ids[i], bytes[i], sizes[i]};
        }
        return true;
    }
};

struct Scene {
    WorldRef world{};
    CollectionRef owner{};
    ComponentRef component{};
    Snapshot snapshot{};
};

Matrix At(float x) {
    return {1, 0, x, 0, 1, 5};
}

bool Image(Store& store, const Blocks& blocks, uint64_t asset, float x, Scene& scene) {
    if (!scene.world.generation) {
        OK(OpenWorld(store, scene.world));
    }
    const Origin origin{asset, asset, 1};
    const PrefabNode node{origin, {}, {}, At(x)};
    const PrefabComponent image{origin, kHaloType, 11, PrefabSource::Image, 1};
    const PrefabOverride alpha{origin, kHaloType, 11, PrefabLayer::Argument, {{2, FieldKind::Float32, 0.5f}}};
    const PrefabRequest request{asset, blocks.blocks, 5, &node, 1, &image, 1, &alpha, 1};
    PrefabLocation location;
    Edit edit;
    OK(PreparePrefab(store, scene.world, request, edit, location));
    if (scene.owner.generation) {
        OK(StageUnload(store, edit, scene.owner));
    }
    Published out[3]{};
    uint32_t count = 0;
    OK(Commit(store, edit, out, 3, count));
    CHECK(count == 3 && out[2].component.entity == out[1].entity);
    scene.owner = out[0].collection;
    scene.component = out[2].component;
    EntityView entity;
    OK(ReadEntity(store, out[1].entity, entity));
    CHECK(entity.world.m02 == x && entity.origin.asset == asset && entity.owner == scene.owner);
    return true;
}

struct App {
    modules::ServiceSet services;
    RuntimeToken runtime{};
    Project project{};
    DrawCatalog catalog{};
    ServiceConfig config{};
    uint8_t build[32]{};
    const Blocks* blocks = nullptr;
    Scene battle{};
    Scene preview{};
    uint32_t received = 0;
    uint32_t events = 0;
    uint32_t pose = 70;
    uint64_t serial = 0;
    uint64_t time = 0;
    uint64_t sequence = 0;
    FrameToken last{};

    Store& WorldStore() const {
        return *config.store;
    }

    bool StartApp(const Blocks& data, const char* texture, const char* identity) {
        blocks = &data;
        CHECK(BuildId(identity, build));
        CHECK(OpenProject(project) == Status::Ok);
        config.types = project.types;
        config.typeCount = 2;
        const modules::Service service{0x6031, nullptr, 0, &config, WorldService};
        modules::ServicePath chain;
        CHECK(services.Create(&service, 1, chain, runtime) == Status::Ok);
        CHECK(OpenDrawCatalog(catalog, runtime, texture) == Status::Ok);
        config.resources = catalog.resources;
        CHECK(Start(runtime) == Status::Ok && config.store && services.Query(runtime, service.id) == Status::Ok);
        return true;
    }

    bool Current(Version& version) const {
        const Resources& r = config.resources;
        CHECK(r.current(r.context, version) == Status::Ok && version.runtime == runtime);
        return true;
    }

    bool Acquire(TextureKey key, Binding& binding) const {
        const Resources& r = config.resources;
        Version version;
        CHECK(Current(version) && r.acquire(r.context, key, version, binding) == Status::Ok);
        CHECK(binding.key == key && binding.version == version && binding.lease);
        return true;
    }

    void Return(Binding& binding) const {
        const Resources& r = config.resources;
        r.release(r.context, binding);
    }

    bool Stats(DrawCatalogStats& stats) const {
        CHECK(InspectDrawCatalog(catalog, stats) == Status::Ok);
        CHECK(stats.acquired == stats.live + stats.released);
        return true;
    }

    bool Input() {
        Store& store = WorldStore();
        CHECK(Image(store, *blocks, kMain, 40, battle));
        CHECK(Image(store, *blocks, kPreview, 70, preview));
        CHECK(SetFocus(runtime, true) == Status::Ok);
        InputState state;
        CHECK(QueryInput(runtime, state) == Status::Ok && state.focused);
        CHECK(QueueInput(runtime, {state.generation, InputKind::Press, 12, true}, serial) == Status::Ok && serial);
        return true;
    }

    bool Step() {
        CHECK(received == 1 && !events && pose == 70);
        Store& store = WorldStore();
        OK(Advance(store, preview.world, 16666667));
        ++events;
        ++pose;
        CHECK(Image(store, *blocks, kPreview, static_cast<float>(pose), preview));
        OK(Capture(store, battle.world, battle.snapshot));
        OK(Capture(store, preview.world, preview.snapshot));
        return true;
    }

    bool Frozen() const {
        CHECK(received == 1 && events == 1 && pose == 71);
        const Scene* worlds[]{&battle, &preview};
        for (const Scene* scene : worlds) {
            WorldInfo info;
            OK(QueryWorld(WorldStore(), scene->world, info));
            CHECK(info.collections == 1 && info.entities == 1 && info.components == 1);
            CHECK(info.advances == (scene == &battle ? 0u : 1u));
            EntityView entity;
            OK(ReadEntity(WorldStore(), scene->component.entity, entity));
            CHECK(entity.world.m02 == (scene == &battle ? 40.0f : 71.0f));
        }
        InputReceipt empty;
        CHECK(TakeInputReceipt(runtime, empty) == Status::Pending);
        return true;
    }

    bool Finish() {
        RuntimeInfo info;
        CHECK(QueryRuntime(runtime, info) == Status::Ok && info.state == RuntimeState::Stopped && !config.store);
        ProjectStats objects;
        DrawCatalogStats stats;
        CHECK(InspectProject(project, objects) == Status::Ok && !objects.live && !objects.contexts);
        CHECK(objects.retired == objects.prepared && Stats(stats) && !stats.live);
        CHECK(CloseDrawCatalog(catalog) == Status::Ok && CloseProject(project) == Status::Ok);
        CHECK(Release(runtime) == Status::Ok);
        printf("runtime=%u/%u frames=%llu prepared=%llu retired=%llu acquired=%llu released=%llu retained=%llu "
               "reads=%llu checks=%llu\n",
               runtime.id, runtime.generation, static_cast<unsigned long long>(sequence),
               static_cast<unsigned long long>(objects.prepared), static_cast<unsigned long long>(objects.retired),
               static_cast<unsigned long long>(stats.acquired), static_cast<unsigned long long>(stats.released),
               static_cast<unsigned long long>(stats.retained), static_cast<unsigned long long>(stats.reads),
               static_cast<unsigned long long>(stats.checks));
        return true;
    }
};

constexpr const char* kRevisionA = "de265a2d1b028ed793692573f7433e7340a19b4a5009ced61eefdccca62c32f4";
constexpr const char* kRevisionB = "746e74b62537f1edde90207ac8034343ce917768f11a3d389708e84c028f4206";

bool VersionIs(Version version, DrawVersion value) {
    uint8_t bytes[32]{};
    CHECK(BuildId(value.alternate ? kRevisionB : kRevisionA, bytes));
    CHECK(memcmp(version.revision, bytes, 32) == 0 && version.mount == value.mount && version.device == value.device);
    return true;
}

bool Same(DrawGroup a, DrawGroup b) {
    return a.canvas == b.canvas && a.canvasCreation == b.canvasCreation && a.canvasOrder == b.canvasOrder &&
           a.sortingLayer == b.sortingLayer && a.zIndex == b.zIndex && a.groupOrder == b.groupOrder && a.mode == b.mode;
}

bool Same(DrawStyle a, DrawStyle b) {
    return a.tag == b.tag && a.rgba == b.rgba && a.depth == b.depth;
}

bool Same(Matrix a, Matrix b) {
    return a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02 && a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12;
}

// Do not store the callback's image address, origin chain or loaned lease.
struct SavedRecord {
    DrawRecord value{};
    uint64_t sites[2]{};
    uint8_t rgba[4]{};
};

struct Receipt {
    FrameToken frame{};
    uint64_t submission = 0;
    Version version{};
    uint8_t build[32]{};
    uint32_t partitions = 0;
    uint32_t records = 0;
    uint32_t runs = 0;
    uint32_t pins = 0;
    DrawPartition views[2]{};
    SavedRecord items[kLimit]{};
    DrawRun batches[kLimit]{};

    bool Record(Store& store, const DrawRecord& row, const DrawView& view, SavedRecord& copy, Binding& original) const {
        CHECK(row.span < view.spanCount);
        const DrawSpan& span = view.spans[row.span];
        CHECK(Same(row.group, span.group));
        uint64_t declared = 1;
        for (uint32_t i = 0; i < row.span; ++i) {
            declared += view.spans[i].direct ? view.spans[i].count : 1u;
        }
        CHECK(row.stableOrder == declared + row.item && row.texture.version == version && row.texture.lease);
        if (span.direct) {
            CHECK(row.item < span.count);
            const DirectDraw& direct = span.direct[row.item];
            CHECK(Same(row.transform, direct.transform) && Same(row.style, direct.style) && row.opacity == 1.0f);
            CHECK(row.component == ComponentRef{} && row.snapshot.world == WorldRef{} && !row.snapshot.serial);
            CHECK(!row.localId && !row.textureField && !row.origin.root && !row.origin.node && !row.origin.asset &&
                  !row.origin.sites && !row.origin.siteCount);
            original = direct.texture;
        } else {
            const SceneDraw& scene = span.scene;
            CHECK(!row.item && row.component == scene.component && row.snapshot.world == scene.snapshot.world &&
                  row.snapshot.serial == scene.snapshot.serial && row.textureField == scene.textureField &&
                  Same(row.style, scene.style));
            SnapshotView source;
            OK(ReadSnapshot(store, scene.snapshot, source));
            const EntityView* entity = nullptr;
            const ComponentView* component = nullptr;
            for (uint32_t i = 0; i < source.info.entities; ++i) {
                if (source.entities[i].ref == scene.component.entity) {
                    entity = &source.entities[i];
                }
            }
            for (uint32_t i = 0; i < source.info.components; ++i) {
                if (source.components[i].ref == scene.component) {
                    component = &source.components[i];
                }
            }
            CHECK(entity && component && component->localId == row.localId && Same(entity->world, row.transform));
            const Origin& origin = entity->origin;
            CHECK(row.origin.root == origin.root && row.origin.asset == origin.asset && row.origin.node == origin.node);
            CHECK(row.origin.siteCount == origin.siteCount && origin.siteCount <= 2);
            for (uint32_t i = 0; i < origin.siteCount; ++i) {
                CHECK(row.origin.sites && row.origin.sites[i] == origin.sites[i]);
                copy.sites[i] = row.origin.sites[i];
            }
            CHECK(component->bindingCount == 1 && component->bindings[0].field == scene.textureField);
            original = component->bindings[0].binding;
            float opacity = scene.opacityField ? -1.0f : 1.0f;
            for (uint32_t i = 0; i < component->fieldCount; ++i) {
                const Field& field = component->fields[i];
                if (field.id == scene.opacityField && field.kind == FieldKind::Float32) {
                    opacity = field.scalar;
                }
            }
            CHECK(row.opacity == opacity);
        }
        CHECK(row.texture.key == original.key && row.texture.version == original.version &&
              row.texture.lease != original.lease);
        const TextureView& image = row.image;
        CHECK(image.rgba && image.bytes == 16 && image.width == 2 && image.height == 2 && image.stride == 8);
        CHECK(image.sliceWidth == 1 && image.sliceHeight == 1 && image.x == 0 && image.y == 0);
        copy.value = row;
        copy.value.texture.lease = 0;
        copy.value.image.rgba = nullptr;
        copy.value.origin.sites = nullptr;
        memcpy(copy.rgba, image.rgba, 4);
        CHECK(copy.rgba[3] == 255);
        if (original.key == kOther) {
            CHECK(copy.rgba[0] == 0 && !copy.rgba[1] && copy.rgba[2] == 255);
        } else {
            uint8_t a[32]{};
            CHECK(original.key == kBlade && BuildId(kRevisionA, a));
            const bool red = memcmp(a, version.revision, 32) == 0;
            CHECK(copy.rgba[0] == (red ? 255 : 0) && copy.rgba[1] == (red ? 0 : 255) && !copy.rgba[2]);
        }
        return true;
    }

    bool Copy(Store& store, const DrawRequest& request, const DrawFrame& result) {
        CHECK(request.frame == result.frame && request.submission == result.submission &&
              request.version == result.version && memcmp(request.buildId, result.buildId, 32) == 0);
        CHECK(result.viewCount == request.viewCount && result.viewCount <= 2 && result.views);
        CHECK(result.recordCount <= kLimit && result.runCount <= kLimit && result.records && result.runs);
        frame = result.frame;
        submission = result.submission;
        version = result.version;
        memcpy(build, result.buildId, 32);
        partitions = result.viewCount;
        records = result.recordCount;
        runs = result.runCount;
        pins = 0;
        Binding sources[kLimit]{};
        uint32_t index = 0;
        uint32_t batch = 0;
        for (uint32_t v = 0; v < partitions; ++v) {
            const DrawView& input = request.views[v];
            const DrawPartition& view = result.views[v];
            CHECK(view.viewport == input.viewport && view.target == input.target && view.pass == input.pass &&
                  view.targetGeneration == input.targetGeneration && view.first == index && view.firstRun == batch);
            views[v] = view;
            uint32_t expected = 0;
            for (uint32_t s = 0; s < input.spanCount; ++s) {
                expected += input.spans[s].direct ? input.spans[s].count : 1u;
            }
            CHECK(view.count == expected && view.count <= records - index && view.runCount <= runs - batch);
            bool seen[kLimit]{};
            for (uint32_t run = 0; run < view.runCount; ++run, ++batch) {
                const DrawRun& range = result.runs[batch];
                CHECK(range.first == index && range.count && range.count <= view.first + view.count - index);
                batches[batch] = range;
                TextureKey slots[8]{};
                uint32_t used = 0;
                for (uint32_t j = 0; j < range.count; ++j, ++index) {
                    const DrawRecord& row = result.records[index];
                    CHECK(Record(store, row, input, items[index], sources[index]));
                    CHECK(row.stableOrder && row.stableOrder <= view.count && !seen[row.stableOrder - 1]);
                    seen[row.stableOrder - 1] = true;
                    CHECK(Same(row.group, result.records[range.first].group));
                    uint32_t slot = 0;
                    while (slot < used && slots[slot] != row.texture.key) {
                        ++slot;
                    }
                    if (slot == used) {
                        CHECK(used < 8 && used < input.textureSlots);
                        slots[used++] = row.texture.key;
                    }
                    CHECK(row.textureSlot == slot);
                    bool shared = false;
                    for (uint32_t p = 0; p < index; ++p) {
                        const bool same = sources[p].lease == sources[index].lease &&
                                          sources[p].key == sources[index].key &&
                                          sources[p].version == sources[index].version;
                        CHECK((result.records[p].texture.lease == row.texture.lease) == same);
                        shared |= same;
                    }
                    if (!shared) {
                        ++pins;
                    }
                }
                CHECK(used == range.slotCount);
            }
            CHECK(index == view.first + view.count);
        }
        CHECK(index == records && batch == runs);
        return true;
    }
};
enum class Mode { Normal, Input, Reenter, OldFrame, FailSink, PendingSink, FailGame, StopGame };

struct Driver {
    App& app;
    Receipt accepted{};
    Receipt candidate{};
    uint8_t prior[sizeof(Receipt)]{};
    DrawRequest request{};
    DrawResult result{};
    Mode mode = Mode::Normal;
    SceneDraw* initialA = nullptr;
    SceneDraw* initialC = nullptr;
    uint32_t games = 0;
    uint32_t submissions = 0;
    uint32_t callbacks = 0;
    uint32_t published = 0;
    bool inside = false;
    uint64_t temporary = 0;

    static void Deliver(void* context, const InputEdge& edge) noexcept {
        auto& self = *static_cast<Driver*>(context);
        self.app.received += edge.code == 12 && edge.kind == InputKind::Press && edge.injected ? 1u : 1000u;
    }

    static Status Game(void* context, const FrameView& frame) noexcept {
        auto& self = *static_cast<Driver*>(context);
        ++self.games;
        if (RouteInput(frame.token, {context, nullptr, Deliver}) != Status::Ok) {
            return Status::Failed;
        }
        if (self.mode == Mode::FailGame) {
            return Status::Failed;
        }
        if (self.mode == Mode::StopGame) {
            return RequestStop(frame.token.runtime);
        }
        if (self.mode == Mode::Input) {
            if (!self.initialA || !self.initialC || !self.app.Step()) {
                return Status::Failed;
            }
            self.initialA->snapshot = self.app.battle.snapshot;
            self.initialA->component = self.app.battle.component;
            self.initialC->snapshot = self.app.preview.snapshot;
            self.initialC->component = self.app.preview.component;
            self.initialA = self.initialC = nullptr;
        }
        self.request.frame = self.mode == Mode::OldFrame ? self.app.last : frame.token;
        return Status::Ok;
    }

    bool Busy(const DrawFrame& frame) {
        Store& store = app.WorldStore();
        CHECK(Is(SubmitDraws(store, frame.frame, request, this, Receive).outcome, Status::Conflict, Reason::Busy));
        CHECK(Is(ReleaseSnapshot(store, app.battle.snapshot), Status::Conflict, Reason::Busy));
        CHECK(Is(Advance(store, app.preview.world, 1), Status::Conflict, Reason::Busy));
        Edit edit;
        CHECK(Is(Begin(store, app.battle.world, edit), Status::Conflict, Reason::Busy));
        FrameReport report;
        CHECK(EndFrame(app.runtime, frame.frame, report) == Status::Reentrant && !report.closed);
        return true;
    }

    static Status Receive(void* context, const DrawFrame& frame) noexcept {
        auto& self = *static_cast<Driver*>(context);
        ++self.callbacks;
        if (self.inside) {
            return Status::Failed;
        }
        self.inside = true;
        Receipt& next = self.candidate;
        const bool good = self.mode != Mode::Reenter || self.Busy(frame);
        self.inside = false;
        if (!good || !next.Copy(self.app.WorldStore(), self.request, frame)) {
            return Status::Invalid;
        }
        if (self.mode == Mode::FailSink) {
            return Status::Failed;
        }
        if (self.mode == Mode::PendingSink) {
            return Status::Pending;
        }
        self.accepted = next;
        ++self.published;
        return Status::Ok;
    }

    static Status Submit(void* context, FrameToken token) noexcept {
        auto& self = *static_cast<Driver*>(context);
        ++self.submissions;
        self.result = SubmitDraws(self.app.WorldStore(), token, self.request, context, Receive);
        return self.result.outcome.status;
    }

    bool Frame(const DrawView* views, uint32_t count, Status status = Status::Ok, Reason reason = Reason::None,
               Mode action = Mode::Normal) {
        memcpy(prior, &accepted, sizeof(prior));
        mode = action;
        request = {};
        request.submission = 0x100000000ULL + (++app.sequence);
        request.views = views;
        request.viewCount = count;
        memcpy(request.buildId, app.build, 32);
        CHECK(app.Current(request.version));
        FrameToken token;
        app.time += 16666667;
        CHECK(BeginFrame(app.runtime, {app.time}, token) == Status::Ok);
        CHECK(token.runtime == app.runtime && token.frameId == app.sequence);
        RuntimeFailures failures;
        CHECK(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok &&
              failures.lastFrame.point == FailurePoint::None);
        if (app.last.frameId) {
            FrameReport stale;
            CHECK(DispatchFrame(app.runtime, app.last, {}) == Status::Stale);
            CHECK(EndFrame(app.runtime, app.last, stale) == Status::Stale && !stale.closed);
        }
        games = submissions = callbacks = 0;
        const uint32_t previous = published;
        const FrameWork work{this, Game, Submit};
        const Status dispatched = DispatchFrame(app.runtime, token, work);
        CHECK(dispatched == (action == Mode::FailGame ? Status::Failed : Status::Ok));
        CHECK(DispatchFrame(app.runtime, token, work) == Status::Conflict && games == 1 && !submissions);
        DrawCatalogStats before;
        CHECK(app.Stats(before));
        FrameReport report;
        const Status ended = EndFrame(app.runtime, token, report);
        if (ended != status) {
            fprintf(stderr, "frame=%llu result=%u reason=%u expected=%u view/span/item=%u/%u/%u\n",
                    static_cast<unsigned long long>(token.frameId), static_cast<unsigned>(ended),
                    static_cast<unsigned>(result.outcome.reason), static_cast<unsigned>(status), result.view,
                    result.span, result.item);
            return false;
        }
        CHECK(report.token == token && report.entered && report.closed && report.firstError == status &&
              report.submitted == (status == Status::Ok));
        FrameReport duplicate;
        CHECK(EndFrame(app.runtime, token, duplicate) == Status::Stale && !duplicate.closed);
        app.last = token;
        DrawCatalogStats after;
        CHECK(app.Stats(after));
        temporary = after.retained - before.retained;
        CHECK(after.live == before.live && after.acquired == before.acquired + temporary &&
              after.released == before.released + temporary);
        const bool stopped = action == Mode::StopGame || action == Mode::FailGame;
        const bool sinkFailed = action == Mode::FailSink || action == Mode::PendingSink;
        CHECK(submissions == (stopped ? 0u : 1u) && callbacks == ((status == Status::Ok || sinkFailed) ? 1u : 0u));
        CHECK(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        if (status == Status::Ok) {
            CHECK(Is(result.outcome, status, Reason::None) && result.records == accepted.records &&
                  result.runs == accepted.runs);
            CHECK(temporary == accepted.pins && after.reads == before.reads + temporary &&
                  after.checks == before.checks + result.records);
            CHECK(published == previous + 1 && accepted.frame == token &&
                  failures.lastFrame.point == FailurePoint::None);
        } else {
            CHECK(published == previous && memcmp(prior, &accepted, sizeof(prior)) == 0);
            if (!stopped) {
                CHECK(result.outcome.status == status && !result.records && !result.runs);
                if (!sinkFailed) {
                    CHECK(Is(result.outcome, status, reason));
                }
                CHECK(failures.first.point == FailurePoint::None && failures.lastFrame.point == FailurePoint::Submit &&
                      failures.lastFrame.status == status && failures.lastFrame.frameId == token.frameId);
            } else if (action == Mode::FailGame) {
                CHECK(failures.first.point == FailurePoint::Game && failures.first.status == Status::Failed);
            }
        }
        if (action == Mode::Input) {
            InputReceipt receipt;
            CHECK(TakeInputReceipt(app.runtime, receipt) == Status::Ok && receipt.serial == app.serial &&
                  receipt.frame == token && receipt.result == InputResult::Game);
        }
        if (app.events && !stopped) {
            CHECK(app.Frozen());
        }
        return true;
    }

    bool Declined(Status lastStatus) const {
        FrameToken token;
        CHECK(BeginFrame(app.runtime, {app.time + 1, false}, token) == Status::Unavailable && token == FrameToken{});
        RuntimeFailures failures;
        CHECK(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        CHECK(failures.lastFrame.status == lastStatus && failures.first.point == FailurePoint::None);
        return true;
    }
};
DrawStyle Style(char name) {
    if (name == 'A') {
        return {0x200000041ULL, 0xff0000ff, 0.5f};
    }
    if (name == 'C') {
        return {0x100000043ULL, 0x0000ffff, 0.5f};
    }
    if (name == 'X') {
        return {0, 0xff77bb80, 0.5f};
    }
    const uint32_t colors[]{0xffff0080, 0xff00ff80, 0x00ff0080, 0x88888880};
    const unsigned i = static_cast<unsigned>(name - '0');
    // Descending IDs with identical low halves must not affect draw order.
    return {(static_cast<uint64_t>(8 - i) << 32) | 0x30u, colors[i % 4], 0.5f};
}

DrawSpan Picture(const Scene& scene, char label) {
    return {{}, {scene.snapshot, scene.component, 1, 2, Style(label)}};
}
DrawSpan Batch(const DirectDraw* items, uint32_t count) {
    return {{}, {}, items, count};
}
DrawView Camera(uint32_t number, const DrawSpan* spans, uint32_t count, uint32_t slots = 1) {
    return {number, number == 9 ? 91u : 21u, 4, 1, spans, count, slots};
}

bool Order(const Receipt& saved, uint32_t view, const char* labels, bool sequential = true) {
    CHECK(view < saved.partitions);
    const DrawPartition& part = saved.views[view];
    CHECK(part.count == strlen(labels));
    for (uint32_t i = 0; i < part.count; ++i) {
        const DrawRecord& row = saved.items[part.first + i].value;
        CHECK(row.style.tag == Style(labels[i]).tag);
        if (sequential) {
            CHECK(row.stableOrder == i + 1);
        }
    }
    return true;
}

struct Pixel {
    uint32_t rgb[3]{};
    void Add(const DrawRecord& item) {
        const uint32_t alpha = static_cast<uint32_t>(static_cast<float>(item.style.rgba & 255u) * item.opacity + 0.5f);
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t channel = (item.style.rgba >> (24 - 8 * i)) & 255u;
            rgb[i] = (alpha * channel + (255 - alpha) * rgb[i] + 127) / 255;
        }
    }
    bool Equals(uint32_t r, uint32_t g, uint32_t b) const {
        return rgb[0] == r && rgb[1] == g && rgb[2] == b;
    }
};

bool Composite(const Receipt& saved, uint32_t v) {
    CHECK(Order(saved, v, "A012C"));
    const DrawPartition& part = saved.views[v];
    const SavedRecord* items = saved.items + part.first;
    CHECK(items[0].value.origin.asset == kMain && items[0].value.transform.m02 == 40 && items[0].value.opacity == 0.5f);
    CHECK(items[4].value.origin.asset == kPreview && items[4].value.transform.m02 == 71 &&
          items[4].value.opacity == 0.5f);
    Pixel each;
    Pixel adjacent;
    Pixel swapped;
    for (uint32_t j = 0; j < 5; ++j) {
        each.Add(items[j].value);
    }
    for (uint32_t i = 0; i < part.runCount; ++i) {
        const DrawRun& run = saved.batches[part.firstRun + i];
        for (uint32_t j = 0; j < run.count; ++j) {
            adjacent.Add(saved.items[run.first + j].value);
        }
    }
    const unsigned fault[]{0, 1, 2, 4, 3};
    for (unsigned j : fault) {
        swapped.Add(items[j].value);
    }
    // Independent integer source-over reference over opaque black. These
    // pixels use the sample colors, not a simulation of a hardware shader.
    CHECK(each.Equals(56, 80, 160) && adjacent.Equals(56, 80, 160) && swapped.Equals(56, 144, 96));
    const DrawRun* runs = saved.batches + part.firstRun;
    if (v == 0) {
        CHECK(part.runCount == 3 && runs[0].count == 1 && runs[1].count == 3 && runs[2].count == 1);
    } else {
        CHECK(part.runCount == 1 && runs[0].count == 5 && runs[0].slotCount == 2);
    }
    return true;
}

bool DirectOnly(Driver& driver, Binding binding) {
    ProjectStats previous;
    CHECK(InspectProject(driver.app.project, previous) == Status::Ok && !previous.prepared);
    DirectDraw items[8]{};
    for (unsigned i = 0; i < 8; ++i) {
        items[i] = {At(90 + static_cast<float>(i)), binding, Style(static_cast<char>('0' + i))};
    }
    const uint32_t lengths[]{1, 2, 8};
    for (uint32_t length : lengths) {
        DrawSpan span = Batch(items, length);
        DrawView view = Camera(9, &span, 1);
        CHECK(driver.Frame(&view, 1) && driver.accepted.runs == 1);
        CHECK(Order(driver.accepted, 0, length == 1 ? "0" : (length == 2 ? "01" : "01234567")));
    }
    DrawSpan spans[]{Batch(items, 2), Batch(items, 3)};
    DrawView views[]{Camera(9, spans, 1), Camera(2, spans + 1, 1)};
    CHECK(driver.Frame(views, 2));
    CHECK(Order(driver.accepted, 0, "01") && Order(driver.accepted, 1, "012"));
    CHECK(driver.accepted.views[1].first == 2 && driver.accepted.views[1].firstRun == 1);
    for (DirectDraw& item : items) {
        item = {};
    }
    CHECK(driver.accepted.items[4].value.transform.m02 == 92 && driver.accepted.items[4].rgba[2] == 255);
    ProjectStats after;
    CHECK(InspectProject(driver.app.project, after) == Status::Ok && !after.prepared && !after.live);
    puts("direct: 1,2,8 and independent 2/3 views before any World, no scene identities or project objects");
    return true;
}

struct Mixed {
    DirectDraw direct[3]{};
    DrawSpan spans[3]{};
    DrawView views[2]{};
    Mixed(const App& app, Binding texture) {
        for (unsigned i = 0; i < 3; ++i) {
            direct[i] = {At(20 + static_cast<float>(i)), texture, Style(static_cast<char>('0' + i))};
        }
        spans[0] = Picture(app.battle, 'A');
        spans[1] = Batch(direct, 3);
        spans[2] = Picture(app.preview, 'C');
        for (DrawSpan& span : spans) {
            span.group.mode = DrawOrder::TransparentDepth;
        }
        views[0] = Camera(9, spans, 3);
        views[1] = Camera(2, spans, 3, 2);
    }
    Mixed(const Mixed&) = delete;
    Mixed& operator=(const Mixed&) = delete;

    bool Submit(Driver& driver, Mode mode = Mode::Normal) {
        CHECK(driver.Frame(views, 2, Status::Ok, Reason::None, mode));
        CHECK(driver.accepted.records == 10 && driver.accepted.runs == 4);
        CHECK(Composite(driver.accepted, 0) && Composite(driver.accepted, 1));
        return true;
    }
};

bool Simulate(Driver& driver, Mixed& mixed) {
    App& app = driver.app;
    CHECK(app.Input() && driver.Declined(Status::Ok));
    driver.initialA = &mixed.spans[0].scene;
    driver.initialC = &mixed.spans[2].scene;
    CHECK(mixed.Submit(driver, Mode::Input));
    const Snapshot origin = app.preview.snapshot;
    CHECK(mixed.Submit(driver, Mode::Reenter));
    mixed.views[1].maxRecords = 4;
    CHECK(driver.Frame(mixed.views, 2, Status::Capacity, Reason::Capacity));
    CHECK(driver.result.view == 1 && driver.result.span == 2 && !driver.result.item && !driver.temporary);
    CHECK(driver.Declined(Status::Capacity));
    mixed.views[1].maxRecords = 5;
    CHECK(mixed.Submit(driver));
    CHECK(driver.accepted.items[9].value.snapshot.serial == origin.serial && app.Frozen());
    CHECK(driver.Frame(mixed.views, 2, Status::Stale, Reason::StaleRuntime, Mode::OldFrame));
    CHECK(mixed.Submit(driver));
    CHECK(driver.Frame(mixed.views, 2, Status::Failed, Reason::None, Mode::FailSink));
    CHECK(driver.temporary == 3 && mixed.Submit(driver));
    CHECK(driver.Frame(mixed.views, 2, Status::Invalid, Reason::None, Mode::PendingSink));
    CHECK(driver.temporary == 3 && mixed.Submit(driver));
    puts("two views: targets 91/4,21/4, A012C stable 1..5, K1=1/3/1 K2=5 source-over=56,80,160 A01C2=56,144,96");
    puts("frame: input=1 battle=40/0 preview=71/1 event=1 snapshot reused after capacity, stale frame and sink "
         "failures");
    return true;
}
bool Sorting(Driver& driver, const Mixed& mixed, Binding blade) {
    // Split an all-red direct batch into single-item spans. The two scene
    // snapshots use separate leases to the same texture and still join the run.
    DirectDraw items[8]{};
    DrawSpan spans[8]{};
    for (unsigned i = 0; i < 8; ++i) {
        items[i] = {At(static_cast<float>(i)), blade, Style(static_cast<char>('0' + i))};
        spans[i] = Batch(items + i, 1);
    }
    DrawSpan split[]{mixed.spans[0], spans[0], spans[1], spans[2], mixed.spans[2]};
    for (DrawSpan& part : split) {
        part.group.mode = DrawOrder::Painter;
    }
    DrawView camera = Camera(9, split, 5);
    CHECK(driver.Frame(&camera, 1) && Order(driver.accepted, 0, "A012C") && driver.accepted.runs == 1);

    DirectDraw x[]{{At(2), blade, Style('X')}, {At(3), blade, Style('X')}};
    DrawSpan prefix[]{Batch(x, 2), mixed.spans[0], mixed.spans[1], mixed.spans[2]};
    prefix[0].group.mode = DrawOrder::TransparentDepth;
    camera = Camera(2, prefix, 4, 2);
    CHECK(driver.Frame(&camera, 1) && Order(driver.accepted, 0, "XXA012C") && driver.accepted.runs == 1);
    CHECK(driver.accepted.items[0].value.transform.m02 == 2 && driver.accepted.items[1].value.transform.m02 == 3);

    // Each row lowers one key only. Source order is reversed. Equal-key
    // painter rows 7 and 6 retain declaration order despite differing depths.
    for (unsigned i = 0; i < 8; ++i) {
        DrawSpan& part = spans[7 - i];
        part = Batch(items + i, 1);
        part.group = {5, 5, 5, 5, 5, 5};
    }
    spans[7].group.canvasOrder = -1;
    spans[6].group.canvasCreation = 4;
    spans[5].group.canvas = 4;
    spans[4].group.sortingLayer = -1;
    spans[3].group.zIndex = -1;
    spans[2].group.groupOrder = -1;
    items[7].style.depth = 0;
    items[6].style.depth = 1;
    camera = Camera(9, spans, 8, 8);
    CHECK(driver.Frame(&camera, 1) && Order(driver.accepted, 0, "01234576", false));
    CHECK(driver.accepted.runs == 7 && driver.accepted.batches[6].count == 2);
    DrawSpan depth = Batch(items, 4);
    depth.group.mode = DrawOrder::TransparentDepth;
    items[0].style.depth = 0.125f;
    items[1].style.depth = items[2].style.depth = 1;
    items[3].style.depth = 0.25f;
    camera = Camera(2, &depth, 1, 4);
    CHECK(driver.Frame(&camera, 1) && Order(driver.accepted, 0, "1230", false) && driver.accepted.runs == 1);
    puts("order: split A012C one run, prefix XXA012C, six group keys 01234576, transparent depth 1230");
    return true;
}

bool Nested(Driver& driver, Mixed& mixed) {
    Store& store = driver.app.WorldStore();
    WorldRef world;
    OK(OpenWorld(store, world));
    Scene saved;
    saved.world = world;
    {
        const uint64_t left[]{91, 4};
        const uint64_t right[]{17, 4};
        const Origin root{kOuter, kOuter, 1};
        const Origin branchA{kOuter, kBranch, 1, left, 1};
        const Origin branchB{kOuter, kBranch, 1, right, 1};
        const Origin leafA{kOuter, kLeaf, 9, left, 2};
        const Origin leafB{kOuter, kLeaf, 9, right, 2};
        const PrefabNode nodes[]{{root, {}, {}, At(40)},      {{kOuter, kOuter, 91}, {}, {}, {}, true},
                                 {branchA, root, {}, At(8)},  {{kOuter, kBranch, 4, left, 1}, {}, {}, {}, true},
                                 {leafA, branchA, {}, At(2)}, {{kOuter, kOuter, 17}, {}, {}, {}, true},
                                 {branchB, root, {}, At(9)},  {{kOuter, kBranch, 4, right, 1}, {}, {}, {}, true},
                                 {leafB, branchB, {}, At(3)}};
        const PrefabComponent parts[]{{leafA, kHaloType, kWide}, {leafB, kHaloType, kWide}};
        const PrefabRequest input{kOuter, driver.app.blocks->blocks, 5, nodes, 9, parts, 2};
        PrefabLocation location;
        Edit edit;
        OK(PreparePrefab(store, world, input, edit, location));
        Published out[8]{};
        uint32_t count = 0;
        OK(Commit(store, edit, out, 8, count));
        CHECK(count == 8);
        saved.component = out[6].component;
        OK(Capture(store, world, saved.snapshot));
    }
    OK(CloseWorld(store, world));
    WorldRef reused;
    OK(OpenWorld(store, reused));
    CHECK(world.slot == reused.slot && world.generation != reused.generation);
    DrawSpan span = Picture(saved, 'A');
    span.scene.opacityField = 0;
    DrawView target = Camera(9, &span, 1);
    CHECK(driver.Frame(&target, 1));
    OK(ReleaseSnapshot(store, saved.snapshot));
    const SavedRecord& old = driver.accepted.items[0];
    CHECK(old.value.localId == kWide && old.value.transform.m02 == 50 && old.value.transform.m12 == 15);
    CHECK(old.value.origin.root == kOuter && old.value.origin.asset == kLeaf && old.value.origin.node == 9 &&
          old.value.origin.siteCount == 2 && old.sites[0] == 91 && old.sites[1] == 4 && old.value.opacity == 1);
    CHECK(driver.Frame(&target, 1, Status::Stale, Reason::StaleSnapshot));
    CHECK(old.sites[0] == 91 && old.sites[1] == 4 && old.rgba[0] == 255);
    CHECK(mixed.Submit(driver));
    OK(CloseWorld(store, reused));
    puts("snapshot: closed and reused World, origin [91,4]/9 and LocalId 4294967307 copied, expired snapshot refused");
    return true;
}

bool InvalidRequests(Driver& driver, Mixed& mixed, const Scene& peer) {
    // Break only the second view. Every rejection must leave the previous
    // full result intact, and the next real frame must accept the same input.
    DrawSpan last[]{mixed.spans[0], mixed.spans[1], mixed.spans[2]};
    DrawView pair[]{mixed.views[0], mixed.views[1]};
    pair[1].spans = last;
    const auto reject = [&](Status status, Reason reason) {
        CHECK(driver.Frame(pair, 2, status, reason) && driver.result.view == 1);
        CHECK(mixed.Submit(driver));
        return true;
    };
    last[2].scene.component = mixed.spans[0].scene.component;
    CHECK(reject(Status::Invalid, Reason::WrongWorld));
    last[2] = mixed.spans[2];
    ++last[2].scene.component.generation;
    CHECK(reject(Status::Stale, Reason::StaleComponent));
    last[2] = Picture(peer, 'C');
    last[2].group = mixed.spans[0].group;
    CHECK(reject(Status::Invalid, Reason::WrongRuntime));
    last[2] = mixed.spans[2];
    last[2].scene.textureField = 1 + (uint64_t{1} << 32);
    CHECK(reject(Status::Invalid, Reason::Field));
    last[2] = mixed.spans[2];
    // Report the first conflict in declaration order, before grouping or
    // sorting. Span 1 expands into three records, span 2 is a scene item.
    const DrawOrder modes[]{DrawOrder::Painter, DrawOrder::TransparentDepth};
    bool precise = true;
    for (DrawOrder mode : modes) {
        for (DrawSpan& span : last) {
            span.group.mode = mode;
        }
        for (uint32_t bad = 1; bad <= 2; ++bad) {
            last[bad].group.mode = mode == DrawOrder::Painter ? DrawOrder::TransparentDepth : DrawOrder::Painter;
            CHECK(driver.Frame(pair, 2, Status::Conflict, Reason::Duplicate));
            const DrawResult& error = driver.result;
            CHECK(!driver.temporary);
            printf("group mode=%u expected span=%u actual view/span/item=%u/%u/%u\n", static_cast<unsigned>(mode), bad,
                   error.view, error.span, error.item);
            precise = precise && error.view == 1 && error.span == bad && error.item == 0 &&
                      error.outcome.origin == last[bad].scene.component;
            last[bad].group.mode = mode;
            CHECK(driver.Frame(pair, 2) && Composite(driver.accepted, 0) && Composite(driver.accepted, 1));
        }
    }
    CHECK(precise);
    pair[1] = pair[0];
    CHECK(reject(Status::Conflict, Reason::Duplicate));
    pair[1] = mixed.views[1];
    pair[1].spans = last;
    pair[1].textureSlots = 3;
    CHECK(reject(Status::Invalid, Reason::Field));
    pair[1].textureSlots = 2;
    // The final span below expands from one scene record to three direct
    // records. Allow all seven so capacity cannot mask the last bad item.
    pair[1].maxRecords = 7;
    DirectDraw invalid[]{mixed.direct[0], mixed.direct[1], mixed.direct[2]};
    last[2] = Batch(invalid, 3);
    last[2].group = mixed.spans[0].group;
    invalid[2].style.depth = 1.25f;
    CHECK(driver.Frame(pair, 2, Status::Invalid, Reason::Field) && driver.result.view == 1 && driver.result.span == 2 &&
          driver.result.item == 2 && !driver.temporary);
    CHECK(mixed.Submit(driver));
    invalid[2] = mixed.direct[2];
    const uint32_t nan = 0x7fc00000u;
    memcpy(&invalid[2].transform.m02, &nan, sizeof(nan));
    CHECK(reject(Status::Invalid, Reason::Field));
    invalid[2] = mixed.direct[2];
    invalid[2].texture.version.revision[31] ^= 1;
    CHECK(driver.Frame(pair, 2, Status::Stale, Reason::Resource) && driver.result.view == 1 &&
          driver.result.span == 2 && driver.result.item == 2);
    CHECK(mixed.Submit(driver));
    Binding lease;
    CHECK(driver.app.Acquire(kOther, lease));
    invalid[2].texture = lease;
    driver.app.Return(lease);
    CHECK(driver.app.Acquire(kOther, lease));
    CHECK(lease.lease != invalid[2].texture.lease &&
          static_cast<uint32_t>(lease.lease) == static_cast<uint32_t>(invalid[2].texture.lease));
    CHECK(reject(Status::Stale, Reason::Resource));
    invalid[2].texture = lease;
    CHECK(driver.Frame(pair, 2));
    driver.app.Return(lease);
    puts("atomic: other Runtime, World, generation, field, group, duplicate partition, slots, depth, NaN, revision and "
         "expired lease rejected");
    return true;
}
bool OldReader(App& app, Binding binding) {
    const Resources& r = app.config.resources;
    Version current;
    CHECK(app.Current(current) && current != binding.version);
    CHECK(r.check(r.context, binding, current) == Status::Stale);
    TextureView image;
    CHECK(r.read(r.context, binding, image) == Status::Ok && image.rgba && image.rgba[0] == 255);
    return true;
}

struct Generation {
    Scene scene{};
    Binding direct{};
    bool Prepare(App& app, DrawVersion expected) {
        CHECK(Image(app.WorldStore(), *app.blocks, kMain, 40, scene));
        OK(Capture(app.WorldStore(), scene.world, scene.snapshot));
        CHECK(app.Acquire(kBlade, direct) && VersionIs(direct.version, expected));
        return true;
    }

    bool Draw(Driver& driver, const Scene& expired, Binding old) const {
        const DirectDraw items[]{{At(1), direct, Style('0')}, {At(2), old, Style('1')}};
        DrawSpan spans[]{Picture(scene, 'A'), Batch(items, 1)};
        DrawView pair[]{Camera(9, spans, 2), Camera(2, spans, 2)};
        CHECK(driver.Frame(pair, 2) && Order(driver.accepted, 0, "A0") && Order(driver.accepted, 1, "A0"));
        DrawSpan wrong = Picture(expired, 'A');
        pair[1].spans = &wrong;
        pair[1].spanCount = 1;
        CHECK(driver.Frame(pair, 2, Status::Stale, Reason::Resource));
        CHECK(driver.result.view == 1 && driver.result.span == 0 && driver.result.outcome.origin == expired.component);
        pair[1] = Camera(2, spans, 2);
        CHECK(driver.Frame(pair, 2));
        wrong = Batch(items, 2);
        pair[1] = Camera(2, &wrong, 1);
        CHECK(driver.Frame(pair, 2, Status::Stale, Reason::Resource));
        CHECK(driver.result.view == 1 && driver.result.span == 0 && driver.result.item == 1);
        pair[1] = Camera(2, spans, 2);
        CHECK(driver.Frame(pair, 2));
        return true;
    }

    bool Close(App& app) {
        app.Return(direct);
        OK(ReleaseSnapshot(app.WorldStore(), scene.snapshot));
        OK(CloseWorld(app.WorldStore(), scene.world));
        return true;
    }
};

bool Versions(Driver& driver, Mixed& mixed, Binding original) {
    App& app = driver.app;
    CHECK(VersionIs(original.version, {}));
    CHECK(mixed.Submit(driver));
    // Change on the tenth successful check, after the last item in view
    // two. Only the final version check can detect this particular switch.
    const DrawVersion alternate{true, 1, 0};
    CHECK(ChangeOnCheck(app.catalog, 10, alternate) == Status::Ok);
    CHECK(driver.Frame(mixed.views, 2, Status::Stale, Reason::Resource));
    CHECK(driver.result.view == UINT32_MAX && driver.result.span == UINT32_MAX && driver.result.item == UINT32_MAX &&
          driver.temporary == 3);
    CHECK(OldReader(app, original));
    Generation green;
    CHECK(green.Prepare(app, alternate) && green.Draw(driver, app.battle, original));

    // With the same content and mount, switch at the penultimate check
    // and require the last direct item to be rejected before the sink.
    const DrawVersion device{true, 1, 8};
    const DirectDraw item{At(9), green.direct, Style('0')};
    DrawSpan spans[]{Picture(green.scene, 'A'), Batch(&item, 1)};
    DrawView views[]{Camera(9, spans, 2), Camera(2, spans, 2)};
    CHECK(ChangeOnCheck(app.catalog, 3, device) == Status::Ok);
    CHECK(driver.Frame(views, 2, Status::Stale, Reason::Resource));
    CHECK(driver.temporary == 2 && driver.result.view == 1 && driver.result.span == 1 && driver.result.item == 0);
    Generation firstDevice;
    CHECK(firstDevice.Prepare(app, device) && firstDevice.Draw(driver, green.scene, green.direct));
    const DrawVersion replacement{true, 1, 9};
    CHECK(SelectDrawVersion(app.catalog, replacement) == Status::Ok);
    Generation nextDevice;
    CHECK(nextDevice.Prepare(app, replacement) && nextDevice.Draw(driver, firstDevice.scene, firstDevice.direct));
    const DrawVersion remount{false, 2, 0};
    CHECK(SelectDrawVersion(app.catalog, remount) == Status::Ok);
    Generation nextMount;
    CHECK(nextMount.Prepare(app, remount));
    CHECK(memcmp(nextMount.direct.version.revision, original.version.revision, 32) == 0);
    CHECK(OldReader(app, original) && nextMount.Draw(driver, app.battle, original));
    CHECK(nextMount.Close(app) && nextDevice.Close(app) && firstDevice.Close(app) && green.Close(app));
    puts("versions: final check 10/10 and last record 4/4 refused, A1 -> B1 -> device 8 -> 9 -> A2, old readers "
         "preserved");
    return true;
}

bool Terminal(Driver& driver, Mode mode) {
    App& app = driver.app;
    Binding live;
    CHECK(app.Acquire(kOther, live));
    DirectDraw item{At(1), live, Style('0')};
    DrawSpan span = Batch(&item, 1);
    DrawView view = Camera(9, &span, 1);
    CHECK(driver.Frame(&view, 1));
    CHECK(driver.Frame(&view, 1, mode == Mode::FailGame ? Status::Failed : Status::Cancelled, Reason::None, mode));
    app.Return(live);
    FrameToken none;
    CHECK(BeginFrame(app.runtime, {app.time + 1}, none) == Status::Conflict && !none.frameId);
    CHECK(Pump(app.runtime) == Status::Pending && Release(app.runtime) == Status::Pending);
    CHECK(CloseDrawCatalog(app.catalog) == Status::Conflict);
    SnapshotView saved;
    OK(ReadSnapshot(app.WorldStore(), app.battle.snapshot, saved));
    CHECK(saved.info.entities == 1 && !saved.info.advances);
    OK(ReleaseSnapshot(app.WorldStore(), app.battle.snapshot));
    if (app.preview.snapshot.serial) {
        CHECK(Pump(app.runtime) == Status::Pending);
        OK(ReleaseSnapshot(app.WorldStore(), app.preview.snapshot));
    }
    CHECK(Pump(app.runtime) == Status::Ok && app.Finish());
    return true;
}

// Keep both receivers and their previous/candidate copies off the frame
// callback stack, including on targets with a small default WebAssembly stack.
struct Applications {
    App primary;
    App other;
    Driver driver{primary};
    Driver peer{other};
};

bool Run(Applications& applications, const char* texture, const char* folder, const char* build) {
    Blocks blocks;
    CHECK(blocks.Load(folder));
    App& primary = applications.primary;
    App& other = applications.other;
    CHECK(primary.StartApp(blocks, texture, build) && other.StartApp(blocks, texture, build));
    CHECK(primary.runtime != other.runtime);
    Driver& driver = applications.driver;
    Driver& peer = applications.peer;
    Binding blade, blue, second;
    CHECK(primary.Acquire(kBlade, blade) && primary.Acquire(kOther, blue) && other.Acquire(kOther, second));
    CHECK(DirectOnly(driver, blue) && DirectOnly(peer, second));
    CHECK(Image(other.WorldStore(), blocks, kMain, 20, other.battle));
    OK(Capture(other.WorldStore(), other.battle.world, other.battle.snapshot));
    Mixed mixed(primary, blue);
    CHECK(Simulate(driver, mixed));
    CHECK(Sorting(driver, mixed, blade));
    CHECK(Nested(driver, mixed));
    CHECK(InvalidRequests(driver, mixed, other.battle));
    CHECK(Versions(driver, mixed, blade));
    primary.Return(blue);
    primary.Return(blade);
    CHECK(Terminal(driver, Mode::FailGame));
    // The peer is still active with its original revision, leases and snapshot.
    DrawSpan picture = Picture(other.battle, 'A');
    DrawView view = Camera(2, &picture, 1);
    CHECK(peer.Frame(&view, 1) && VersionIs(peer.accepted.version, {}));
    other.Return(second);
    CHECK(Terminal(peer, Mode::StopGame));
    puts("shutdown: game failure and stop suppress submit, drain waits for snapshots, independent peer, live=0");
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        fputs("usage: world_draw blade.nrg1 blocks build_id\n", stderr);
        return 2;
    }
    auto* applications = new (std::nothrow) Applications;
    if (!applications) {
        return 1;
    }
    const bool passed = Run(*applications, argv[1], argv[2], argv[3]);
    delete applications;
    if (!passed) {
        return 1;
    }
    puts("world_draw=ok");
    return 0;
}
