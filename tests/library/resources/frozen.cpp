// Exercise both live Worlds even when only the frozen combat view is submitted.
#include "project/io.hpp"

#include <nova/resources_change.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_resources_bridge.hpp>

#include <new>
#include <stdio.h>
#include <string.h>

namespace {
namespace r = nova::resources;
namespace w = nova::world;
using nova::FrameToken;
using nova::Stage;
using nova::Status;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "frozen failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                                 \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Good(__VA_ARGS__))

bool Good(r::Result result) {
    if (result.status == Status::Ok && result.fault == r::Fault::None) {
        return true;
    }
    fprintf(stderr, "resource status=%u fault=%u file=%u guid=%llx\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.fault), static_cast<unsigned>(result.file),
            static_cast<unsigned long long>(result.guid));
    return false;
}

bool Good(w::Outcome result) {
    if (result.status == Status::Ok && result.reason == w::Reason::None) {
        return true;
    }
    fprintf(stderr, "world status=%u reason=%u command=%u field=%llu\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.reason), result.index, static_cast<unsigned long long>(result.field));
    return false;
}

constexpr uint64_t kBlade = 0xc300000000000012ULL;
constexpr uint64_t kSprite = 0xb720000000000010ULL;
constexpr uint64_t kStep = 16666667;

w::Version ToWorld(const r::Version& value) {
    w::Version result{value.runtime, {}, value.mount, value.device};
    memcpy(result.revision, value.revision.bytes, sizeof(result.revision));
    return result;
}

bool Same(const w::Binding& a, const w::Binding& b) {
    return a.lease == b.lease && a.key == b.key && a.version == b.version;
}

// The project owns immutable texture fields. Switching a directory must not
// reconstruct an instance or edit a field, even for a World omitted from draws.
struct Factory {
    uint32_t created = 0;
    uint32_t retired = 0;

    static Status Prepare(void* context, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
                          uint64_t& failedField) noexcept {
        if (previous || fresh || count != 1 || !fields || fields->id != 1 || fields->kind != w::FieldKind::Texture) {
            failedField = 1;
            return Status::Invalid;
        }
        fresh = new (std::nothrow) w::Field(*fields);
        if (!fresh) {
            return Status::Capacity;
        }
        ++static_cast<Factory*>(context)->created;
        return Status::Ok;
    }

    static Status Read(void*, const void* instance, const w::Field*& fields, uint32_t& count) noexcept {
        fields = static_cast<const w::Field*>(instance);
        count = 1;
        return Status::Ok;
    }

    static void Retire(void* context, void* instance) noexcept {
        delete static_cast<w::Field*>(instance);
        ++static_cast<Factory*>(context)->retired;
    }
};

struct Scene {
    w::TextureKey texture;
    float x;
    w::WorldRef world{};
    w::ComponentRef sprite{};
    uint64_t revision = 0;
    w::Binding live{}; // Copy by value. Never dereference an expired ComponentView.
    w::Snapshot snapshot[3]{};
    w::Binding retained[3]{};
    uint64_t firstUse[3]{};

    bool Matches(const w::WorldInfo& info) const {
        return !info.advances && info.revision == revision && !info.collections && info.entities == 1 &&
               info.components == 1;
    }

    bool Matches(const w::ComponentView& view) const {
        return view.ref == sprite && view.localId == 11 && view.fieldCount == 1 && view.fields[0].id == 1 &&
               view.fields[0].kind == w::FieldKind::Texture && view.fields[0].texture == texture &&
               view.bindingCount == 1 && view.bindings[0].field == 1 && view.bindings[0].binding.key == texture;
    }

    bool Matches(const w::TextureView& image, bool green) const {
        const uint32_t size = texture.hasLocalId ? 1u : 2u;
        const uint8_t* const rgba = image.rgba;
        CHECK(rgba && image.width == 2 && image.height == 2 && image.bytes == 16 && image.stride == 8 && !image.x &&
              !image.y && image.sliceWidth == size && image.sliceHeight == size);
        for (uint32_t i = 0; i < 16; i += 4) {
            const bool changed = !i && green;
            CHECK(rgba[i] == (changed ? 0 : 255) && rgba[i + 1] == (changed ? 255 : 0) && !rgba[i + 2] &&
                  rgba[i + 3] == 255);
        }
        return true;
    }

    bool Open(w::Store& store) {
        OK(w::OpenWorld(store, world));
        w::Edit edit{};
        OK(w::Begin(store, world, edit));
        w::Draft entity{}, component{};
        w::EntityDesc node{};
        node.local.m02 = x;
        OK(w::StageEntity(store, edit, node, entity));
        const w::Field field{1, w::FieldKind::Texture, 0, texture};
        OK(w::StageComponent(store, edit, {{{}, entity}, kSprite, 11, &field, 1}, component));
        w::Published published[2]{};
        uint32_t count = 0;
        OK(w::Commit(store, edit, published, 2, count));
        sprite = published[1].component;
        CHECK(count == 2 && sprite.type == kSprite && sprite.entity == published[0].entity &&
              sprite.entity.world == world);
        w::WorldInfo info{};
        w::ComponentView view{};
        OK(w::QueryWorld(store, world, info));
        revision = info.revision;
        OK(w::ReadComponent(store, sprite, view));
        CHECK(Matches(info) && Matches(view));
        live = view.bindings[0].binding;
        CHECK(live.lease);
        return true;
    }
};

struct App {
    sample::Files files[3]{};
    r::MountInput inputs[3]{};
    nova::RuntimeToken runtime{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    r::ServiceConfig resources{};
    Factory factory{};
    w::TypeOps type{kSprite, false, &factory, Factory::Prepare, Factory::Read, Factory::Retire};
    w::ServiceConfig worlds{&type, 1, r::WorldResources(resources)};
    Scene scenes[2]{{{kBlade}, 40}, {{kBlade, 7, 1}, 71}};
    r::MountInfo mounts[3]{}; // A, B, A again with a fresh generation
    uint32_t generation = 0;
    uint32_t visited = 0;
    uint32_t visible = 1;
    uint32_t delivered = 0;
    uint32_t rejected = 0;
    uint64_t sequence = 0;
    FrameToken frame{};

    static Status Lifecycle(void* context, nova::RuntimeToken token, Stage stage) noexcept {
        App& app = *static_cast<App*>(context);
        if (stage == Stage::Start) {
            const Status ready = r::ResourceService(&app.resources, token, stage, app.ownsResources);
            return ready == Status::Ok ? w::WorldService(&app.worlds, token, stage, app.ownsWorlds) : ready;
        }
        const Status world = app.ownsWorlds ? w::WorldService(&app.worlds, token, stage, app.ownsWorlds) : Status::Ok;
        const Status store =
            app.ownsResources ? r::ResourceService(&app.resources, token, stage, app.ownsResources) : Status::Ok;
        return world == Status::Ok ? store : world;
    }

    static Status Visit(void* context, w::ComponentRef ref, const w::BoundField& field) noexcept {
        App& app = *static_cast<App*>(context);
        if (app.visited >= 2) {
            return Status::Failed;
        }
        const Scene& scene = app.scenes[app.visited++];
        return ref == scene.sprite && field.field == 1 && Same(field.binding, scene.live) ? Status::Ok : Status::Failed;
    }

    bool Start(const char* const* args) {
        for (uint32_t i = 0; i < 3; ++i) {
            CHECK(sample::Parse(args + 6 * i, files[i], inputs[i]));
        }
        resources.supports = sample::Supports;
        const nova::RuntimeConfig config{this, Lifecycle};
        CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        CHECK(nova::Start(runtime) == Status::Ok && resources.store && worlds.store);
        OK(r::Mount(*resources.store, inputs[0], mounts[0]));
        OK(r::EnableChanges(*resources.store));
        OK(r::IncludeWorlds(*resources.store, worlds));
        CHECK(scenes[0].Open(*worlds.store) && scenes[1].Open(*worlds.store));
        CHECK(scenes[0].world != scenes[1].world && scenes[0].live.lease != scenes[1].live.lease);
        return true;
    }

    bool InspectLive(bool changed) {
        const w::Version current = ToWorld(mounts[generation].version);
        const w::Resources& bridge = worlds.resources;
        w::Version checked{};
        CHECK(bridge.current(bridge.context, checked) == Status::Ok && checked == current);
        for (Scene& scene : scenes) {
            w::WorldInfo info{};
            w::EntityView entity{};
            w::ComponentView view{};
            OK(w::QueryWorld(*worlds.store, scene.world, info));
            OK(w::ReadEntity(*worlds.store, scene.sprite.entity, entity));
            OK(w::ReadComponent(*worlds.store, scene.sprite, view));
            CHECK(scene.Matches(info) && scene.Matches(view) && entity.local.m02 == scene.x &&
                  entity.world.m02 == scene.x);
            const w::Binding binding = view.bindings[0].binding;
            CHECK(binding.lease == scene.live.lease && binding.version == current);
            w::TextureView image{};
            if (changed) {
                w::Binding extra{};
                CHECK(scene.live.version != current);
                CHECK(bridge.read(bridge.context, scene.live, image) == Status::Stale);
                CHECK(bridge.check(bridge.context, scene.live, scene.live.version) == Status::Stale);
                CHECK(bridge.retain(bridge.context, scene.live, extra) == Status::Stale && !extra.lease);
                scene.live = binding;
            } else {
                CHECK(Same(binding, scene.live));
            }
            CHECK(bridge.check(bridge.context, binding, current) == Status::Ok);
            CHECK(bridge.read(bridge.context, binding, image) == Status::Ok && scene.Matches(image, generation == 1));
        }
        visited = 0;
        uint64_t coverage = 0;
        OK(w::VisitBindings(*worlds.store, this, Visit, coverage));
        CHECK(coverage == 2 && visited == 2 && factory.created == 2 && !factory.retired);
        return true;
    }

    bool Snapshots(bool capture) {
        const w::Resources& bridge = worlds.resources;
        const w::Version current = ToWorld(mounts[generation].version);
        for (Scene& scene : scenes) {
            if (capture) {
                OK(w::Capture(*worlds.store, scene.world, scene.snapshot[generation]));
            }
            for (uint32_t i = 0; i <= generation; ++i) {
                w::SnapshotView view{};
                OK(w::ReadSnapshot(*worlds.store, scene.snapshot[i], view));
                CHECK(scene.Matches(view.info) && view.entities[0].ref == scene.sprite.entity &&
                      view.entities[0].world.m02 == scene.x && scene.Matches(view.components[0]));
                const w::Binding& saved = view.components[0].bindings[0].binding;
                if (capture && i == generation) {
                    scene.retained[i] = saved;
                }
                CHECK(Same(saved, scene.retained[i]) && saved.version == ToWorld(mounts[i].version) && saved.lease &&
                      saved.lease != scene.live.lease);
                w::TextureView image{};
                CHECK(bridge.read(bridge.context, saved, image) == Status::Ok && scene.Matches(image, i == 1));
                CHECK(bridge.check(bridge.context, saved, current) == (i == generation ? Status::Ok : Status::Stale));
                if (i != generation) {
                    CHECK(bridge.check(bridge.context, saved, saved.version) == Status::Stale);
                }
            }
        }
        return true;
    }

    bool Unchanged() {
        r::MountInfo current{}, previous{};
        OK(r::Current(*resources.store, current));
        OK(r::FrameMount(*resources.store, frame, previous));
        const r::MountInfo& expected = mounts[generation];
        CHECK(current.version == expected.version && current.delivery == expected.delivery &&
              previous.version == expected.version && previous.delivery == expected.delivery);
        return InspectLive(false) && Snapshots(false);
    }

    bool Prepare(uint32_t input, r::Change& ticket) {
        const bool missing = input == 1;
        r::Store& store = *resources.store;
        r::Stats before{}, after{};
        OK(r::Inspect(store, before));
        CHECK(nova::SetSuspended(runtime, true) == Status::Ok);
        const r::Version& base = mounts[generation].version;
        OK(r::QueueChange(store, base, inputs[input], ticket));
        r::Revision receipt{};
        OK(r::InspectChange(store, ticket, receipt));
        CHECK(ticket.serial && ticket.runtime == runtime && ticket.base == base.mount &&
              receipt.phase == r::Phase::Directory && receipt.result.status == Status::Pending);
        // These textures are in startup. Preparation never needs the on-demand prefab.
        const uint32_t steps = missing ? 1u : 2u;
        for (uint32_t i = 0; i < steps; ++i) {
            const Status pumped = nova::Pump(runtime);
            OK(r::InspectChange(store, ticket, receipt));
            CHECK(receipt.ticket == ticket && receipt.before == base && receipt.after == r::Version{} &&
                  receipt.effective == FrameToken{} && Unchanged());
            if (i + 1 < steps) {
                CHECK(pumped == Status::Pending && receipt.phase == r::Phase::Startup &&
                      receipt.result.status == Status::Pending);
            } else {
                CHECK(pumped == Status::Ok && receipt.phase == (missing ? r::Phase::Rejected : r::Phase::Ready));
            }
        }
        FrameToken unavailable{};
        CHECK(nova::BeginFrame(runtime, {(frame.frameId + 1) * kStep}, unavailable) == Status::Unavailable &&
              !unavailable.frameId && Unchanged());
        CHECK(nova::Pump(runtime) == Status::Ok && Unchanged());
        OK(r::InspectChange(store, ticket, receipt));
        CHECK(receipt.effective == FrameToken{} && receipt.after == r::Version{});
        if (missing) {
            const r::Result error = receipt.result;
            printf("missing-slice status=%u fault=%u guid=%llx\n", static_cast<unsigned>(error.status),
                   static_cast<unsigned>(error.fault), static_cast<unsigned long long>(error.guid));
            CHECK(receipt.phase == r::Phase::Rejected && error.status == Status::Invalid &&
                  error.fault == r::Fault::LocalId && error.file == r::File::Catalog && error.guid == kBlade);
            OK(r::Inspect(store, after));
            CHECK(before.active == after.active && before.readers == after.readers && before.retired == after.retired &&
                  before.reserved == after.reserved && before.scratch == after.scratch && before.fixed == after.fixed &&
                  before.work == after.work && before.receipts == after.receipts && !files[input].refs.load());
        } else {
            OK(receipt.result);
            CHECK(receipt.phase == r::Phase::Ready && receipt.bindings == 2 && !receipt.placeholders);
        }
        CHECK(nova::SetSuspended(runtime, false) == Status::Ok);
        CHECK(nova::BeginFrame(runtime, {(frame.frameId + 1) * kStep, false}, unavailable) == Status::Unavailable &&
              !unavailable.frameId && Unchanged());
        return true;
    }

    bool Publish(r::Change ticket, const r::MountInfo& active) {
        const r::MountInfo& previous = mounts[generation];
        r::Revision receipt{};
        OK(r::InspectChange(*resources.store, ticket, receipt));
        OK(receipt.result);
        CHECK(receipt.phase == r::Phase::Published && receipt.before == previous.version &&
              receipt.after == active.version && receipt.effective == frame && receipt.bindings == 2 &&
              !receipt.placeholders);
        CHECK(active.version.mount == previous.version.mount + 1 && active.version.runtime == runtime &&
              active.version.revision != previous.version.revision && active.buildId == previous.buildId &&
              active.delivery == inputs[generation ? 0 : 2].delivery);
        mounts[++generation] = active;
        if (generation == 2) {
            CHECK(active.version.revision == mounts[0].version.revision && active.version != mounts[0].version);
        }
        // Read through both Worlds before dispatch. Neither World gets a game tick here.
        return InspectLive(true) && Snapshots(true);
    }

    bool Receive(const w::DrawFrame& draw) {
        CHECK(draw.frame == frame && draw.submission == sequence &&
              draw.version == ToWorld(mounts[generation].version) &&
              !memcmp(draw.buildId, mounts[generation].buildId.bytes, sizeof(draw.buildId)));
        CHECK(draw.viewCount == visible && draw.recordCount == visible && draw.runCount == visible);
        for (uint32_t i = 0; i < visible; ++i) {
            Scene& scene = scenes[i];
            const w::DrawRecord& record = draw.records[i];
            CHECK(draw.views[i].first == i && draw.views[i].count == 1 && draw.views[i].viewport == i + 1 &&
                  draw.views[i].target == 11 + i && draw.runs[i].first == i && draw.runs[i].count == 1);
            CHECK(record.snapshot.world == scene.world && record.snapshot.serial == scene.snapshot[generation].serial &&
                  record.component == scene.sprite && record.transform.m02 == scene.x &&
                  record.texture.version == draw.version && record.texture.key == scene.texture &&
                  scene.Matches(record.image, generation == 1));
            if (!scene.firstUse[generation]) {
                scene.firstUse[generation] = frame.frameId;
            }
        }
        return true;
    }

    static Status Sink(void* context, const w::DrawFrame& draw) noexcept {
        App& app = *static_cast<App*>(context);
        ++app.delivered;
        return app.Receive(draw) ? Status::Ok : Status::Failed;
    }

    bool Draw() {
        w::DrawSpan spans[2]{};
        w::DrawView views[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            const Scene& scene = scenes[i];
            spans[i].scene = {scene.snapshot[generation], scene.sprite, 1};
            views[i] = {i + 1, 11 + i, 1, 0, &spans[i], 1};
        }
        w::DrawRequest request{};
        request.frame = frame;
        memcpy(request.buildId, mounts[generation].buildId.bytes, sizeof(request.buildId));
        request.version = ToWorld(mounts[generation].version);
        request.views = views;
        const uint32_t before = delivered;
        // A stale second view must suppress the valid first one too. On the return
        // to A the old red image even has the current digest, but not its mount.
        for (uint32_t old = 0; old < generation; ++old) {
            for (uint32_t i = 0; i < visible; ++i) {
                const Scene& scene = scenes[i];
                spans[i].scene.snapshot = scene.snapshot[old];
                request.viewCount = i + 1;
                request.submission = ++sequence;
                const w::DrawResult bad = w::SubmitDraws(*worlds.store, frame, request, this, Sink);
                CHECK(bad.outcome.status == Status::Stale && bad.outcome.reason == w::Reason::Resource &&
                      bad.outcome.origin == scene.sprite && bad.outcome.field == 1 && bad.view == i && !bad.span &&
                      !bad.item && !bad.records && !bad.runs && delivered == before);
                ++rejected;
                spans[i].scene.snapshot = scene.snapshot[generation];
            }
        }
        request.viewCount = visible;
        request.submission = ++sequence;
        const w::DrawResult accepted = w::SubmitDraws(*worlds.store, frame, request, this, Sink);
        OK(accepted.outcome);
        CHECK(accepted.records == visible && accepted.runs == visible && delivered == before + 1);
        return true;
    }

    static Status Game(void* context, const nova::FrameView& view) noexcept {
        App& app = *static_cast<App*>(context);
        return view.token == app.frame && app.Unchanged() ? Status::Ok : Status::Failed;
    }

    static Status Submit(void* context, FrameToken token) noexcept {
        App& app = *static_cast<App*>(context);
        return token == app.frame && app.Draw() ? Status::Ok : Status::Failed;
    }

    bool Frame(uint32_t views, r::Change ticket = {}) {
        visible = views;
        const FrameToken previous = frame;
        frame = {};
        CHECK(nova::BeginFrame(runtime, {(previous.frameId + 1) * kStep}, frame) == Status::Ok);
        CHECK(frame.runtime == runtime && frame.frameId == previous.frameId + 1);
        r::MountInfo selected{};
        OK(r::FrameMount(*resources.store, frame, selected));
        if (previous.frameId) {
            r::MountInfo stale{};
            CHECK(r::FrameMount(*resources.store, previous, stale).status == Status::Stale);
        }
        if (ticket.serial) {
            CHECK(Publish(ticket, selected));
        }
        CHECK(selected.version == mounts[generation].version);
        const Status dispatched = nova::DispatchFrame(runtime, frame, {this, Game, Submit});
        nova::FrameReport report{};
        const Status ended = nova::EndFrame(runtime, frame, report);
        CHECK(dispatched == Status::Ok && ended == Status::Ok && report.entered && report.closed && report.submitted &&
              report.token == frame && delivered == frame.frameId && Unchanged());
        return true;
    }

    bool Switch(uint32_t input) {
        r::Change ticket{};
        CHECK(Prepare(input, ticket));
        CHECK(Frame(1, ticket));
        const uint64_t effective = frame.frameId;
        CHECK(scenes[0].firstUse[generation] == effective && !scenes[1].firstUse[generation]);
        CHECK(Frame(1) && !scenes[1].firstUse[generation]);
        CHECK(Frame(2) && scenes[1].firstUse[generation] == effective + 2);
        r::Revision receipt{};
        OK(r::InspectChange(*resources.store, ticket, receipt));
        CHECK(receipt.effective.frameId == effective && receipt.after == mounts[generation].version);
        printf("mount=%llu effective=%llu combat=%llu preview=%llu advances=0,0\n",
               static_cast<unsigned long long>(receipt.after.mount), static_cast<unsigned long long>(effective),
               static_cast<unsigned long long>(scenes[0].firstUse[generation]),
               static_cast<unsigned long long>(scenes[1].firstUse[generation]));
        return true;
    }

    bool Finish() {
        r::Stats stats{};
        OK(r::Inspect(*resources.store, stats));
        CHECK(stats.readers == 8 && stats.retired && !stats.reserved && !stats.scratch);
        for (const Scene& scene : scenes) {
            OK(w::CloseWorld(*worlds.store, scene.world));
        }
        CHECK(factory.created == 2 && factory.retired == 2 && Snapshots(false));
        OK(r::Inspect(*resources.store, stats));
        CHECK(stats.readers == 6);
        for (uint32_t i = 0; i <= generation; ++i) {
            const uint64_t held = stats.retired;
            OK(w::ReleaseSnapshot(*worlds.store, scenes[0].snapshot[i]));
            OK(r::Inspect(*resources.store, stats));
            CHECK(stats.retired == held && stats.readers == 5 - 2 * i);
            w::TextureView view{};
            const w::Resources& bridge = worlds.resources;
            CHECK(bridge.read(bridge.context, scenes[1].retained[i], view) == Status::Ok &&
                  scenes[1].Matches(view, i == 1));
            OK(w::ReleaseSnapshot(*worlds.store, scenes[1].snapshot[i]));
            CHECK(nova::Pump(runtime) == Status::Ok);
            OK(r::Inspect(*resources.store, stats));
            CHECK(stats.readers == 4 - 2 * i && (i == generation ? !stats.retired : stats.retired < held));
        }
        r::Reclaimed reclaimed{};
        OK(r::Reclaim(*resources.store, stats.active, reclaimed));
        CHECK(reclaimed.bytes == stats.active && !reclaimed.shortage);
        OK(r::Inspect(*resources.store, stats));
        CHECK(!stats.active && !stats.retired && !stats.fixed && !stats.readers && !stats.reserved && !stats.scratch &&
              !stats.work && !stats.receipts);
        CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
        nova::RuntimeInfo info{};
        CHECK(nova::QueryRuntime(runtime, info) == Status::Ok && info.state == nova::RuntimeState::Stopped &&
              info.firstError == Status::Ok && info.cleanupError == Status::Ok);
        CHECK(!worlds.store && !resources.store && !ownsResources && !ownsWorlds);
        for (const sample::Files& source : files) {
            CHECK(!source.refs.load() && source.retains.load() && source.retains.load() == source.releases.load() &&
                  !source.Count(r::File::OnDemand).reads);
        }
        CHECK(nova::Release(runtime) == Status::Ok);
        printf("submitted=%u stale=%u created=%u retired=%u readers=%u active=%llu old=%llu\n", delivered, rejected,
               factory.created, factory.retired, stats.readers, static_cast<unsigned long long>(stats.active),
               static_cast<unsigned long long>(stats.retired));
        return true;
    }

    bool Run(const char* const* args) {
        CHECK(Start(args) && InspectLive(false) && Snapshots(true) && Frame(1));
        // Both versions have a whole texture. Only the offscreen binding
        // at the end of the inventory requires slice 7, absent in v05zero.
        r::Change failed{};
        CHECK(Prepare(1, failed) && Frame(1));
        CHECK(Switch(2) && Switch(0));
        CHECK(delivered == 8 && rejected == 12);
        return Finish();
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 19) {
        fprintf(stderr, "frozen requires v05, v05zero and v05B input groups\n");
        return 2;
    }
    App* const app = new (std::nothrow) App;
    if (!app) {
        fprintf(stderr, "frozen application allocation failed\n");
        return 1;
    }
    const bool passed = app->Run(argv + 1);
    delete app;
    if (!passed) {
        return 1;
    }
    puts("frozen=ok");
    return 0;
}
