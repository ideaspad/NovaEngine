// External CPU consumer of the installed resource, world and project services.
#include "project/halo_adapter.hpp"
#include "project/io.hpp"

#include <nova/services.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_prefab.hpp>
#include <nova/world_resources_bridge.hpp>

#include <new>
#include <stdio.h>
#include <string.h>

namespace {
namespace r = nova::resources;
namespace w = nova::world;
using nova::RequestToken;
using nova::Status;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "worlds failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                                 \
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
    fprintf(stderr, "world status=%u reason=%u index=%u field=%llu\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.reason), result.index, static_cast<unsigned long long>(result.field));
    return false;
}

constexpr r::Key kBlade{0xc300000000000012ULL, 0, 0, r::Kind::Texture};
constexpr r::Key kMain{0xc300000000000021ULL, 0, 0, r::Kind::Prefab};
constexpr r::Key kPreview{0xc300000000000022ULL, 0, 0, r::Kind::Prefab};
constexpr uint64_t kStep = 16666667;

struct Inbox {
    r::Store* store;
    uint64_t owner;
    uint64_t generation;
    RequestToken request{};
    r::Notice notice{};
    r::Lease ready{};
    uint32_t deliveries = 0;
    uint32_t settlements = 0;
    Status settled = Status::Pending;

    static bool Alive(void* context, uint64_t id, uint64_t epoch) noexcept {
        const Inbox& self = *static_cast<Inbox*>(context);
        return self.owner == id && self.generation == epoch;
    }

    static Status Deliver(void* context, RequestToken token, const r::Notice& value) noexcept {
        Inbox& self = *static_cast<Inbox*>(context);
        if (self.request != token || self.deliveries++ || self.settlements || value.key != kPreview ||
            !Alive(context, value.owner, value.generation)) {
            return Status::Failed;
        }
        self.notice = value;
        // Convert the temporary notification hold to an independent reader before settle.
        if (value.result.status == Status::Ok) {
            return r::Acquire(*self.store, value.key, value.version, self.ready).status;
        }
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken token, Status status) noexcept {
        Inbox& self = *static_cast<Inbox*>(context);
        ++self.settlements;
        self.settled = self.request == token ? status : Status::Failed;
    }

    bool Subscribe() {
        const r::Listener listener{this, owner, generation, Alive, Deliver, Settle};
        OK(r::Request(*store, kPreview, listener, request));
        CHECK(request.serial);
        return true;
    }
};

struct Scene {
    r::Key key;
    float x;
    w::WorldRef world{};
    w::Snapshot snapshot{};
    w::ComponentRef component{};
    uint32_t components = 1;
};

struct App {
    sample::Files files{};
    nova::modules::ServiceSet services;
    nova::RuntimeToken runtime{};
    world_test::Project project{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    r::MountInfo mount{};
    Scene combat{kMain, 40};
    Scene preview{kPreview, 71};
    w::Binding direct{};
    const uint8_t* pixels = nullptr;
    Inbox* pending = nullptr;
    uint32_t frames = 0;
    uint32_t received = 0;

    bool Untouched() const {
        const sample::Counts count = files.Count(r::File::OnDemand);
        return !count.sizes && !count.reads && !count.bytes;
    }

    bool Start(const char* const* args, uint64_t localId, bool hasHalo) {
        r::MountInput input{};
        CHECK(sample::Parse(args, files, input));
        files.missing = r::File::OnDemand;
        CHECK(world_test::OpenProject(project) == Status::Ok);
        resources.supports = sample::Supports;
        worlds.types = project.types;
        worlds.typeCount = 2;
        worlds.resources = r::WorldResources(resources);
        constexpr uint64_t dependency = 10;
        const nova::modules::Service list[]{{5, &dependency, 1, &worlds, w::WorldService},
                                            {dependency, nullptr, 0, &resources, r::ResourceService}};
        nova::modules::ServicePath path{};
        CHECK(services.Create(list, 2, path, runtime) == Status::Ok && nova::Start(runtime) == Status::Ok);
        CHECK(services.Query(runtime, 5) == Status::Ok && services.Query(runtime, dependency) == Status::Ok &&
              resources.store && worlds.store);
        OK(r::Mount(*resources.store, input, mount));
        CHECK(mount.version.runtime == runtime && mount.version.mount && !mount.version.device && mount.entries == 3 &&
              mount.startup == 2 && mount.onDemand == 1 && mount.delivery == input.delivery &&
              mount.compatibility == input.compatibility && mount.buildId != r::Digest{} && Untouched());
        combat.components = hasHalo ? 2 : 1;
        constexpr r::Key roots[]{kMain, kPreview};
        for (const r::Key& key : roots) {
            r::Description description{};
            r::Key target{};
            OK(r::Describe(*resources.store, key, description));
            OK(r::Dependency(*resources.store, key, 0, target));
            CHECK(description.dependencies == 1 && target == kBlade && description.resident == (key == kMain) &&
                  description.pack == (key == kMain ? r::File::Startup : r::File::OnDemand));
        }
        r::Lease absent{};
        const r::Result unloaded = r::Acquire(*resources.store, kPreview, mount.version, absent);
        CHECK(unloaded.status == Status::Unavailable && unloaded.fault == r::Fault::NotResident && !absent.serial);

        const w::Resources& bridge = worlds.resources;
        w::Version version{};
        CHECK(bridge.current(bridge.context, version) == Status::Ok && version.runtime == runtime &&
              version.mount == mount.version.mount && version.device == mount.version.device &&
              !memcmp(version.revision, mount.version.revision.bytes, sizeof(version.revision)));
        const w::TextureKey slice{kBlade.guid, localId, 1, 0};
        w::Binding source{};
        CHECK(bridge.acquire(bridge.context, slice, version, source) == Status::Ok);
        CHECK(bridge.retain(bridge.context, source, direct) == Status::Ok && direct.lease != source.lease &&
              direct.key == slice && direct.version == version);
        bridge.release(bridge.context, source);
        w::TextureView image{};
        CHECK(!source.lease && bridge.read(bridge.context, direct, image) == Status::Ok && image.rgba);
        pixels = image.rgba;
        // Omitted and explicit zero select different rectangles of the same physical block.
        r::Lease whole{};
        r::View full{};
        OK(r::Acquire(*resources.store, kBlade, mount.version, whole));
        OK(r::Read(*resources.store, whole, full));
        CHECK(full.pixels == pixels && full.sliceWidth == 2 && full.sliceHeight == 2 && image.sliceWidth == 1 &&
              image.sliceHeight == 1);
        OK(r::Release(*resources.store, whole));
        return Untouched();
    }

    bool Instantiate(Scene& scene, r::Lease& lease) {
        CHECK(lease.key == scene.key && lease.version == mount.version);
        r::View view{};
        OK(r::Read(*resources.store, lease, view));
        const uint64_t guid = scene.key.guid;
        const w::PrefabBlock block{guid, view.data, view.bytes};
        const w::Origin origin{guid, guid, 1};
        const w::PrefabNode node{origin, {}, {}, {1, 0, scene.x, 0, 1, 5}};
        // Image adaptation is project policy. An authored Halo is a second
        // component, with its own local ID and unmodified opacity from NBL1.
        const w::PrefabComponent components[]{{origin, world_test::kHaloType, 11, w::PrefabSource::Image, 1},
                                              {origin, world_test::kHaloType, 12, w::PrefabSource::Component}};
        const w::PrefabOverride opacity{
            origin, world_test::kHaloType, 11, w::PrefabLayer::Argument, {{2, w::FieldKind::Float32, 0.5f}}};
        const w::PrefabRequest request{guid, &block, 1, &node, 1, components, scene.components, &opacity, 1};
        w::Edit edit{};
        w::PrefabLocation location{};
        const w::Outcome prepared = w::PreparePrefab(*worlds.store, scene.world, request, edit, location);
        OK(r::Release(*resources.store, lease));
        OK(prepared);
        w::Published out[4]{};
        uint32_t count = 0;
        OK(w::Commit(*worlds.store, edit, out, 4, count));
        CHECK(count == scene.components + 2 && out[1].entity.world == scene.world);
        scene.component = out[count - 1].component;
        CHECK(scene.component.entity == out[1].entity && scene.component.type == world_test::kHaloType);
        if (scene.key == kPreview) {
            OK(w::Advance(*worlds.store, scene.world, kStep));
        }
        OK(w::Capture(*worlds.store, scene.world, scene.snapshot));
        return Verify(scene);
    }

    bool Verify(const Scene& scene) const {
        w::SnapshotView snapshot{};
        w::WorldInfo live{};
        OK(w::ReadSnapshot(*worlds.store, scene.snapshot, snapshot));
        OK(w::QueryWorld(*worlds.store, scene.world, live));
        CHECK(live.revision == snapshot.info.revision && live.collections == 1 && live.entities == 1 &&
              live.components == scene.components && live.advances == (scene.key == kPreview ? 1u : 0u) &&
              snapshot.info.advances == live.advances && snapshot.info.components == live.components &&
              snapshot.info.entities == 1 && snapshot.entities[0].ref == scene.component.entity &&
              snapshot.entities[0].world.m02 == scene.x);
        for (uint32_t i = 0; i < scene.components; ++i) {
            const w::ComponentView& stored = snapshot.components[i];
            w::ComponentView current{};
            OK(w::ReadComponent(*worlds.store, stored.ref, current));
            CHECK(stored.ref.entity == scene.component.entity && stored.ref.type == world_test::kHaloType &&
                  stored.localId == 11 + i && stored.fieldCount == 2 && stored.fields[0].texture == direct.key &&
                  stored.fields[1].scalar == (i ? 0.25f : 0.5f) && stored.bindingCount == 1 &&
                  current.bindingCount == 1 && stored.bindings[0].field == 1);
            const w::Binding& saved = stored.bindings[0].binding;
            CHECK(saved.key == direct.key && saved.version == direct.version && saved.lease &&
                  saved.lease != direct.lease && saved.lease != current.bindings[0].binding.lease);
        }
        return true;
    }

    bool RejectBadSlice() {
        r::Stats before{}, after{};
        OK(r::Inspect(*resources.store, before));
        w::Edit edit{};
        OK(w::Begin(*worlds.store, combat.world, edit));
        // Fail the last acquisition after a valid one. Neither prepared
        // component may consume a reader or change the live generation.
        for (uint32_t i = 0; i < 2; ++i) {
            w::Field field{1, w::FieldKind::Texture, 0, direct.key};
            field.texture.localId += i;
            const w::ComponentDesc desc{{combat.component.entity}, world_test::kHaloType, 20 + i, &field, 1};
            w::Draft draft{};
            OK(w::StageComponent(*worlds.store, edit, desc, draft));
        }
        w::Published out[2]{};
        uint32_t count = 0;
        const w::Outcome failure = w::Commit(*worlds.store, edit, out, 2, count);
        CHECK(failure.status == Status::Invalid && failure.reason == w::Reason::Resource && failure.index == 1 &&
              failure.field == 1 && !out[0].component.generation && !out[1].component.generation);
        OK(w::Discard(*worlds.store, edit));
        OK(r::Inspect(*resources.store, after));
        return before.readers == after.readers && before.active == after.active && Verify(combat);
    }

    bool Receive(const w::DrawFrame& frame) {
        const uint32_t views = preview.snapshot.serial ? 2u : 1u;
        const uint32_t perView = combat.snapshot.serial ? 2u : 1u;
        CHECK(frame.frame.runtime == runtime && frame.frame.frameId == frames && frame.submission == frames &&
              frame.version == direct.version && !memcmp(frame.buildId, mount.buildId.bytes, sizeof(frame.buildId)) &&
              frame.viewCount == views && frame.runCount == views && frame.recordCount == views * perView);
        for (uint32_t i = 0; i < views; ++i) {
            const Scene& scene = i ? preview : combat;
            const w::DrawPartition& part = frame.views[i];
            const w::DrawRun& run = frame.runs[i];
            CHECK(part.viewport == 1 + i && part.target == 91 + i && part.first == i * perView &&
                  part.count == perView && part.firstRun == i && part.runCount == 1 && run.first == part.first &&
                  run.count == part.count && run.slotCount == 1);
            for (uint32_t j = 0; j < perView; ++j) {
                const w::DrawRecord& record = frame.records[part.first + j];
                const w::TextureView& image = record.image;
                CHECK(record.texture.key == direct.key && record.texture.version == direct.version &&
                      record.texture.lease && record.texture.lease != direct.lease && record.textureSlot == 0 &&
                      image.rgba == pixels && image.bytes == 16 && image.width == 2 && image.height == 2 &&
                      image.stride == 8 && !image.x && !image.y && image.sliceWidth == 1 && image.sliceHeight == 1 &&
                      pixels[0] == 255 && !pixels[1] && !pixels[2] && pixels[3] == 255);
                if (j + 1 == perView) {
                    CHECK(!record.component.generation && !record.snapshot.serial && !record.origin.root &&
                          record.transform.m02 == 90);
                } else {
                    CHECK(record.snapshot.world == scene.world && record.snapshot.serial == scene.snapshot.serial &&
                          record.component == scene.component && record.origin.root == scene.key.guid &&
                          record.origin.asset == scene.key.guid && record.origin.node == 1 &&
                          record.textureField == 1 && record.localId == 10 + scene.components &&
                          record.transform.m02 == scene.x && record.opacity == (scene.components == 2 ? 0.25f : 0.5f));
                }
            }
        }
        ++received;
        return true;
    }

    static Status Sink(void* context, const w::DrawFrame& frame) noexcept {
        return static_cast<App*>(context)->Receive(frame) ? Status::Ok : Status::Failed;
    }

    struct LargeBatch {
        static constexpr uint32_t kRecords = 65536;
        App& app;
        uint32_t count = 0;
        uint32_t calls = 0;

        static Status Receive(void* context, const w::DrawFrame& frame) noexcept {
            auto& batch = *static_cast<LargeBatch*>(context);
            ++batch.calls;
            r::Stats stats{};
            if (r::Inspect(*batch.app.resources.store, stats).status != Status::Ok || stats.readers != 2 ||
                frame.recordCount != batch.count || frame.runCount != 1 || frame.runs[0].count != batch.count) {
                return Status::Failed;
            }
            const uint64_t pin = frame.records[0].texture.lease;
            for (uint32_t i = 0; i < batch.count; ++i) {
                const w::DrawRecord& row = frame.records[i];
                if (!pin || pin == batch.app.direct.lease || row.texture.lease != pin ||
                    row.image.rgba != batch.app.pixels || row.item != i || row.stableOrder != i + 1) {
                    return Status::Failed;
                }
            }
            return Status::Ok;
        }

        bool Run(w::DrawRequest request, w::DirectDraw* items) {
            w::DrawSpan span{};
            span.direct = items;
            w::DrawView view{1, 91, 1, 0, &span, 1};
            request.views = &view;
            request.viewCount = 1;
            r::Stats stats{};
            CHECK(app.resources.limits.readers == 4096);
            const uint32_t sizes[]{4096, kRecords};
            for (const uint32_t size : sizes) {
                count = span.count = size;
                ++request.submission;
                const auto result = w::SubmitDraws(*app.worlds.store, request.frame, request, this, Receive);
                if (result.outcome.status != Status::Ok) {
                    fprintf(stderr, "large batch size=%u failed at item=%u\n", size, result.item);
                }
                OK(result.outcome);
                CHECK(result.records == size && result.runs == 1);
                OK(r::Inspect(*app.resources.store, stats));
                CHECK(stats.readers == 1);
            }
            // An unissued key on a live serial and an expired serial on the right
            // key must both fail, even after thousands of hits on the valid binding.
            const w::Resources& bridge = app.worlds.resources;
            w::Binding other{};
            CHECK(bridge.retain(bridge.context, app.direct, other) == Status::Ok);
            w::Binding invalid[]{app.direct, other};
            ++invalid[0].key.localId;
            bridge.release(bridge.context, other);
            for (const auto& binding : invalid) {
                items[count - 1].texture = binding;
                ++request.submission;
                const auto result = w::SubmitDraws(*app.worlds.store, request.frame, request, this, Receive);
                CHECK(result.outcome.status == Status::Stale && result.outcome.reason == w::Reason::Resource &&
                      result.view == 0 && result.span == 0 && result.item == count - 1 &&
                      !result.records && !result.runs);
                OK(r::Inspect(*app.resources.store, stats));
                CHECK(stats.readers == 1);
            }
            // Independent leases for one slice still consume distinct readers.
            // Leave 2047 free slots, then require all 2047 pins to roll back.
            count = span.count = app.resources.limits.readers / 2;
            uint32_t acquired = 0;
            for (; acquired < count; ++acquired) {
                w::Binding source{};
                if (bridge.retain(bridge.context, app.direct, source) != Status::Ok) {
                    break;
                }
                items[acquired].texture = source;
            }
            ++request.submission;
            const auto full = w::SubmitDraws(*app.worlds.store, request.frame, request, this, Receive);
            for (uint32_t i = 0; i < acquired; ++i) {
                bridge.release(bridge.context, items[i].texture);
            }
            CHECK(acquired == count && full.outcome.status == Status::Capacity &&
                  full.outcome.reason == w::Reason::Resource && full.view == 0 && full.span == 0 &&
                  full.item == count - 1 && !full.records && !full.runs);
            OK(r::Inspect(*app.resources.store, stats));
            CHECK(stats.readers == 1);
            return calls == 2;
        }
    };

    static Status Submit(void* context, nova::FrameToken token) noexcept {
        App& self = *static_cast<App*>(context);
        const w::DirectDraw batch{{1, 0, 90, 0, 1, 5}, self.direct};
        w::DrawSpan spans[2][2]{};
        w::DrawView views[2]{};
        const uint32_t count = self.preview.snapshot.serial ? 2u : 1u;
        for (uint32_t i = 0; i < count; ++i) {
            const Scene& scene = i ? self.preview : self.combat;
            const uint32_t start = scene.snapshot.serial ? 0u : 1u;
            if (!start) {
                spans[i][0].scene = {scene.snapshot, scene.component, 1, 2};
            }
            spans[i][1].direct = &batch;
            spans[i][1].count = 1;
            views[i] = {1 + i, 91 + i, 1, 0, &spans[i][start], 2 - start};
        }
        w::DrawRequest request{};
        request.frame = token;
        memcpy(request.buildId, self.mount.buildId.bytes, sizeof(request.buildId));
        request.version = self.direct.version;
        request.submission = self.frames;
        request.views = views;
        request.viewCount = count;
        if (self.frames == 1) {
            auto* items = new (std::nothrow) w::DirectDraw[LargeBatch::kRecords];
            if (!items) {
                return Status::Capacity;
            }
            for (uint32_t i = 0; i < LargeBatch::kRecords; ++i) {
                items[i] = batch;
            }
            LargeBatch large{self};
            const bool passed = large.Run(request, items);
            delete[] items;
            if (!passed) {
                return Status::Failed;
            }
        }
        const w::DrawResult draw = w::SubmitDraws(*self.worlds.store, token, request, context, Sink);
        return Good(draw.outcome) && draw.runs == count ? Status::Ok : Status::Failed;
    }

    static Status Game(void* context, const nova::FrameView&) noexcept {
        App& self = *static_cast<App*>(context);
        Inbox* const inbox = self.pending;
        if (!inbox) {
            return Status::Ok;
        }
        if (inbox->deliveries != 1 || inbox->settlements != 1 || inbox->settled != Status::Ok ||
            inbox->notice.version != self.mount.version) {
            return Status::Failed;
        }
        if (inbox->notice.result.status == Status::Ok) {
            return self.Instantiate(self.preview, inbox->ready) ? Status::Ok : Status::Failed;
        }
        return Status::Ok;
    }

    bool Frame(Inbox* inbox = nullptr) {
        pending = inbox;
        nova::FrameToken token{};
        const uint64_t time = (++frames) * kStep;
        if (pending) {
            CHECK(nova::BeginFrame(runtime, {time, false}, token) == Status::Unavailable && !token.frameId &&
                  !pending->deliveries && !pending->settlements);
        }
        CHECK(nova::BeginFrame(runtime, {time}, token) == Status::Ok);
        const Status dispatched = nova::DispatchFrame(runtime, token, {this, Game, Submit});
        nova::FrameReport report{};
        const Status ended = nova::EndFrame(runtime, token, report);
        pending = nullptr;
        CHECK(dispatched == Status::Ok && ended == Status::Ok && report.closed && report.entered && report.submitted &&
              received == frames);
        const w::Resources& bridge = worlds.resources;
        CHECK(bridge.check(bridge.context, direct, direct.version) == Status::Ok);
        return true;
    }

    bool Preview(bool missing) {
        r::Store& store = *resources.store;
        const uint64_t generation = missing ? 1 : 2;
        Inbox cancelled{&store, 41, generation};
        Inbox selected{&store, 42, generation};
        r::Stats before{}, shared{}, after{};
        OK(r::Inspect(store, before));
        CHECK(cancelled.Subscribe() && selected.Subscribe() && cancelled.request != selected.request);
        OK(r::Inspect(store, shared));
        CHECK(shared.work == 1 && shared.receipts == 2 && shared.reserved == 104 && shared.scratch == 104);
        r::Ticket ticket{}, extra{};
        OK(r::TakeWork(store, ticket));
        CHECK(ticket.runtime == runtime && ticket.mount == mount.version.mount && ticket.serial);
        CHECK(r::TakeWork(store, extra).status == Status::Pending && !extra.serial);
        OK(r::Cancel(store, cancelled.request));
        CHECK(cancelled.settlements == 1 && cancelled.settled == Status::Cancelled && !cancelled.deliveries &&
              !selected.settlements && !files.cancels.load());
        OK(r::RunWork(store, ticket));
        uint32_t processed = 0;
        OK(r::PumpReads(store, 1, processed));
        CHECK(processed == 1 && !selected.deliveries && !selected.settlements);
        CHECK(Frame(&selected));
        CHECK(!cancelled.deliveries && cancelled.settlements == 1 && !selected.ready.serial && !files.cancels.load());
        OK(r::Inspect(store, after));
        CHECK(!after.reserved && !after.scratch && !after.work && !after.receipts &&
              after.readsStarted == before.readsStarted + 1 && after.readsFinished == before.readsFinished + 1);
        r::Description previewInfo{};
        OK(r::Describe(store, kPreview, previewInfo));
        const r::Result result = selected.notice.result;
        if (missing) {
            CHECK(result.status == Status::Unavailable && result.fault == r::Fault::Missing &&
                  result.file == r::File::OnDemand && !previewInfo.resident && !preview.snapshot.serial &&
                  after.active == before.active && after.readers == before.readers);
            w::WorldInfo empty{};
            OK(w::QueryWorld(*worlds.store, preview.world, empty));
            CHECK(!empty.collections && !empty.entities && !empty.components && !empty.advances);
        } else {
            OK(result);
            CHECK(previewInfo.resident && after.active == before.active + previewInfo.bytes &&
                  after.readers == before.readers + 2 && Verify(preview));
        }
        return Verify(combat);
    }

    bool Finish() {
        OK(w::CloseWorld(*worlds.store, preview.world));
        OK(w::CloseWorld(*worlds.store, combat.world));
        // The original snapshot leases still draw after both live worlds close.
        CHECK(Frame());
        OK(w::ReleaseSnapshot(*worlds.store, preview.snapshot));
        OK(w::ReleaseSnapshot(*worlds.store, combat.snapshot));
        preview.snapshot = {};
        combat.snapshot = {};
        CHECK(Frame());
        r::Stats stats{};
        OK(r::Inspect(*resources.store, stats));
        CHECK(stats.readers == 1 && !stats.receipts && !stats.work);
        const w::Resources& bridge = worlds.resources;
        bridge.release(bridge.context, direct);
        pixels = nullptr;
        CHECK(!direct.lease);
        r::Reclaimed reclaimed{};
        OK(r::Reclaim(*resources.store, stats.active, reclaimed));
        CHECK(reclaimed.bytes == stats.active && !reclaimed.shortage);
        OK(r::Inspect(*resources.store, stats));
        CHECK(!stats.readers && !stats.active && !stats.retired && !stats.reserved && !stats.scratch && !stats.fixed);
        const sample::Counts demand = files.Count(r::File::OnDemand);
        CHECK(demand.sizes && demand.reads && demand.bytes);
        CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
        nova::RuntimeInfo info{};
        CHECK(nova::QueryRuntime(runtime, info) == Status::Ok && info.state == nova::RuntimeState::Stopped &&
              info.firstError == Status::Ok && info.cleanupError == Status::Ok && !worlds.store && !resources.store &&
              !files.refs.load() && files.retains.load() && files.retains.load() == files.releases.load());
        world_test::ProjectStats objects{};
        CHECK(world_test::InspectProject(project, objects) == Status::Ok && !objects.live && !objects.contexts &&
              objects.prepared == objects.retired && objects.prepared);
        CHECK(world_test::CloseProject(project) == Status::Ok && nova::Release(runtime) == Status::Ok);
        printf("frames=%u submitted=%u preview=missing,recovered jobs=%llu bytes=%llu prepared=%llu readers=%u "
               "active=%llu\n",
               frames, received, static_cast<unsigned long long>(stats.readsFinished),
               static_cast<unsigned long long>(demand.bytes), static_cast<unsigned long long>(objects.prepared),
               stats.readers, static_cast<unsigned long long>(stats.active));
        return true;
    }

    bool Run(const char* const* args, uint64_t localId, bool hasHalo) {
        CHECK(Start(args, localId, hasHalo));
        CHECK(Frame()); // Pure direct draw before the first World even exists.
        OK(w::OpenWorld(*worlds.store, combat.world));
        OK(w::OpenWorld(*worlds.store, preview.world));
        CHECK(combat.world != preview.world);
        r::Lease main{};
        OK(r::Acquire(*resources.store, kMain, mount.version, main));
        CHECK(Instantiate(combat, main) && RejectBadSlice() && Frame() && Untouched());
        const w::Snapshot original = combat.snapshot;
        const w::ComponentRef component = combat.component;
        const w::Binding binding = direct;
        CHECK(Preview(true));
        files.missing = r::File::None;
        CHECK(Preview(false));
        CHECK(Frame() && Verify(combat) && Verify(preview));
        CHECK(original.world == combat.snapshot.world && original.serial == combat.snapshot.serial &&
              component == combat.component && binding.lease == direct.lease && binding.version == direct.version &&
              direct.key.hasLocalId == 1 && direct.key.localId == localId);
        return Finish();
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 19) {
        return 2;
    }
    const char* names[]{"v05", "v05zero", "halo"};
    for (uint32_t i = 0; i < 3; ++i) {
        // ServiceSet and per-runtime storage stay off the wasm32 stack.
        App* const app = new (std::nothrow) App;
        if (!app) {
            return 1;
        }
        printf("sample=%s ", names[i]);
        const bool passed = app->Run(argv + 1 + 6 * i, i == 1 ? 0 : 7, i == 2);
        delete app;
        if (!passed) {
            return 1;
        }
    }
    puts("worlds=ok");
    return 0;
}
