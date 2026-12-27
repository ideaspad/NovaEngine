// CPU consumer of the installed World/Resources services and the sample scene.
#include "app.hpp"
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
using nova::Status;

#define REQUIRE(...)                                                                                                   \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "scene failed at %d: %s\n", __LINE__, #__VA_ARGS__);                                       \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) REQUIRE((__VA_ARGS__).status == Status::Ok)

constexpr uint64_t kPrefabs[]{0xc300000000000021ULL, 0xc300000000000022ULL};
constexpr uint64_t kSprite = 0xb720000000000010ULL;
constexpr w::TextureKey kBlade{0xc300000000000012ULL, 7, 1, 0};

bool Source(const w::Origin& origin, uint32_t i) {
    return origin.root == kPrefabs[i] && origin.asset == kPrefabs[i] && origin.node == 1 && !origin.siteCount;
}

bool Placed(const w::Matrix& m, uint32_t i) {
    return m.m00 == 16 && m.m11 == 16 && m.m02 == (i ? 16 : 0) && !m.m01 && !m.m10 && !m.m12;
}

bool Red(const w::TextureView& image) {
    return image.rgba && image.width == 2 && image.height == 2 && image.bytes == 16 && image.stride == 8 && !image.x &&
           !image.y && image.sliceWidth == 1 && image.sliceHeight == 1 && image.rgba[0] == 255 && !image.rgba[1] &&
           !image.rgba[2] && image.rgba[3] == 255;
}

struct Test {
    sample::Files files[2]{};
    r::MountInput inputs[2]{};
    r::MountInfo first{};
    r::MountInfo current{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    nova::RuntimeToken runtime{};
    sample_app::ScenePair pair{};
    w::ComponentRef components[2]{};
    w::CollectionRef owners[2]{};
    w::Snapshot saved[2]{};
    w::Version version{};
    r::Change change{};
    uint32_t submitted = 0;

    static Status Lifecycle(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        auto& test = *static_cast<Test*>(context);
        if (stage == nova::Stage::Start) {
            const auto status = r::ResourceService(&test.resources, token, stage, test.ownsResources);
            return status == Status::Ok ? w::WorldService(&test.worlds, token, stage, test.ownsWorlds) : status;
        }
        const auto scene = test.ownsWorlds ? w::WorldService(&test.worlds, token, stage, test.ownsWorlds) : Status::Ok;
        const auto assets =
            test.ownsResources ? r::ResourceService(&test.resources, token, stage, test.ownsResources) : Status::Ok;
        return scene == Status::Ok ? assets : scene;
    }

    bool Readers(uint32_t expected) const {
        r::Stats stats{};
        OK(r::Inspect(*resources.store, stats));
        return stats.readers == expected && !stats.work && !stats.receipts && !stats.reserved && !stats.scratch;
    }

    bool Mount(const char* const* args) {
        REQUIRE(sample::Parse(args, files[0], inputs[0]) && sample::Parse(args + 6, files[1], inputs[1]));
        REQUIRE(inputs[0].delivery != inputs[1].delivery);
        pair.Configure(worlds);
        resources.supports = sample::Supports;
        resources.limits.readers = 8;
        worlds.resources = r::WorldResources(resources);
        const nova::RuntimeConfig config{this, Lifecycle};
        REQUIRE(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok &&
                nova::Start(runtime) == Status::Ok);
        REQUIRE(worlds.store && resources.store);
        OK(r::Mount(*resources.store, inputs[0], first));
        OK(r::EnableChanges(*resources.store));
        OK(r::IncludeWorlds(*resources.store, worlds));
        REQUIRE(first.version.runtime == runtime && !first.version.device && first.version.mount &&
                first.delivery == inputs[0].delivery && first.sourceMap != r::Digest{} && first.startup == 2 &&
                first.onDemand == 1 && !files[0].Count(r::File::OnDemand).reads);
        return true;
    }

    bool Stop() {
        REQUIRE(Readers(0));
        REQUIRE(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
        REQUIRE(!worlds.store && !resources.store && nova::Release(runtime) == Status::Ok);
        for (auto& source : files) {
            REQUIRE(!source.refs.load() && source.retains.load() == source.releases.load());
        }
        return true;
    }

    bool Start(const char* const* args) {
        REQUIRE(Mount(args));
        // The same delivery on a different Runtime cannot supply this World's source.
        auto* peer = new (std::nothrow) Test;
        const bool separate = peer && peer->Mount(args) && peer->runtime != runtime &&
                              !pair.Open(*peer->resources.store, *worlds.store) && Readers(0) && peer->Stop();
        delete peer;
        REQUIRE(separate);
        // Missing preview must not leave a half-open main or pending notifications.
        files[0].missing = r::File::OnDemand;
        REQUIRE(!pair.Open(*resources.store, *worlds.store) && Readers(0));
        files[0].missing = r::File::None;
        REQUIRE(pair.Open(*resources.store, *worlds.store) && files[0].Count(r::File::OnDemand).bytes && Readers(2));
        REQUIRE(!pair.Open(*resources.store, *worlds.store) && pair.Validate(*worlds.store));
        for (uint32_t i = 0; i < 2; ++i) {
            components[i] = pair.sprites[i];
            owners[i] = pair.collections[i];
            REQUIRE(components[i].type == kSprite && components[i].generation && components[i].entity.generation &&
                    components[i].entity.world == pair.worlds[i] && owners[i].world == pair.worlds[i] &&
                    owners[i].generation);
            OK(w::Capture(*worlds.store, pair.worlds[i], saved[i]));
        }
        return pair.worlds[0] != pair.worlds[1] && components[0] != components[1] && owners[0] != owners[1] &&
               Readers(4);
    }

    bool Inspect(uint32_t i, const w::WorldInfo& info, const w::EntityView& node, const w::ComponentView& sprite,
                 const r::Version& expected) const {
        REQUIRE(info.collections == 1 && info.entities == 1 && info.components == 1 && info.revision == 2 &&
                !info.advances);
        REQUIRE(node.ref == components[i].entity && node.owner == owners[i] && node.parent == w::EntityRef{} &&
                Source(node.origin, i) && Placed(node.local, i) && Placed(node.world, i));
        REQUIRE(sprite.ref == components[i] && sprite.localId == 11 && sprite.fieldCount == 2 && sprite.fields &&
                sprite.fields[0].id == 1 && sprite.fields[0].kind == w::FieldKind::Texture &&
                sprite.fields[0].texture == kBlade && sprite.fields[1].id == 2 &&
                sprite.fields[1].kind == w::FieldKind::UInt32 && sprite.fields[1].integer == 0xa5010001u + i &&
                sprite.bindingCount == 1 && sprite.bindings && sprite.bindings[0].field == 1);
        const auto& binding = sprite.bindings[0].binding;
        REQUIRE(binding.lease && binding.key == kBlade && binding.version.runtime == runtime &&
                !binding.version.device && binding.version.mount == expected.mount &&
                !memcmp(binding.version.revision, expected.revision.bytes, sizeof(binding.version.revision)));
        const auto& bridge = worlds.resources;
        w::TextureView image{};
        REQUIRE(bridge.read(bridge.context, binding, image) == Status::Ok && Red(image));
        return bridge.check(bridge.context, binding, version) ==
               (expected == current.version ? Status::Ok : Status::Stale);
    }

    bool Verify() const {
        REQUIRE(pair.Validate(*worlds.store));
        for (uint32_t i = 0; i < 2; ++i) {
            w::WorldInfo info{};
            w::EntityView node{};
            w::ComponentView sprite{};
            OK(w::QueryWorld(*worlds.store, pair.worlds[i], info));
            OK(w::ReadEntity(*worlds.store, components[i].entity, node));
            OK(w::ReadComponent(*worlds.store, pair.sprites[i], sprite));
            REQUIRE(Inspect(i, info, node, sprite, current.version));
            w::SnapshotView old{};
            w::SnapshotView fresh{};
            OK(w::ReadSnapshot(*worlds.store, saved[i], old));
            OK(w::ReadSnapshot(*worlds.store, pair.snapshots[i], fresh));
            REQUIRE(old.entities && old.components && fresh.entities && fresh.components &&
                    Inspect(i, old.info, *old.entities, *old.components, first.version) &&
                    Inspect(i, fresh.info, *fresh.entities, *fresh.components, current.version));
            const uint64_t live = sprite.bindings[0].binding.lease;
            const uint64_t before = old.components[0].bindings[0].binding.lease;
            const uint64_t after = fresh.components[0].bindings[0].binding.lease;
            REQUIRE(live == pair.leases[i] && live != before && live != after && before != after);
        }
        return Readers(6);
    }

    bool RejectPartialCapture() {
        // Four live/saved readers plus three extra readers leave one slot for two worlds.
        constexpr r::Key key{kBlade.guid, kBlade.localId, 1, r::Kind::Texture};
        r::Lease extra[3]{};
        for (auto& lease : extra) {
            OK(r::Acquire(*resources.store, key, first.version, lease));
        }
        REQUIRE(Readers(7) && !pair.Capture(*worlds.store) && Readers(7) && !pair.snapshots[0].serial &&
                !pair.snapshots[1].serial);
        for (auto& lease : extra) {
            OK(r::Release(*resources.store, lease));
        }
        return Readers(4) && pair.Validate(*worlds.store);
    }

    bool Receive(const w::DrawFrame& frame) {
        REQUIRE(frame.frame.runtime == runtime && frame.frame.frameId == submitted + 1 &&
                frame.submission == frame.frame.frameId && frame.version == version &&
                !memcmp(frame.buildId, current.buildId.bytes, sizeof(frame.buildId)) && frame.viewCount == 1 &&
                frame.recordCount == 2 && frame.runCount == 1 && frame.runs && frame.runs[0].count == 2 &&
                frame.runs[0].slotCount == 1 && frame.records);
        for (uint32_t i = 0; i < 2; ++i) {
            const auto& row = frame.records[i];
            REQUIRE(row.span == i && !row.item && row.snapshot.world == pair.worlds[i] &&
                    row.snapshot.serial == pair.snapshots[i].serial && row.component == components[i] &&
                    row.localId == 11 && row.textureField == 1 && Source(row.origin, i) && Placed(row.transform, i));
            REQUIRE(row.texture.key == kBlade && row.texture.version == version && row.texture.lease &&
                    Red(row.image) && row.opacity == 1 && row.style.rgba == 0xffffffffu && !row.textureSlot);
        }
        ++submitted;
        return true;
    }

    static Status Sink(void* context, const w::DrawFrame& frame) noexcept {
        return static_cast<Test*>(context)->Receive(frame) ? Status::Ok : Status::Failed;
    }

    bool Draw(nova::FrameToken token) {
        w::DrawSpan spans[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            spans[i].scene = {pair.snapshots[i], components[i], 1};
        }
        const w::DrawView view{1, 1, 1, 0, spans, 2};
        w::DrawRequest request{};
        request.frame = token;
        request.submission = token.frameId;
        request.version = version;
        memcpy(request.buildId, current.buildId.bytes, sizeof(request.buildId));
        request.views = &view;
        request.viewCount = 1;
        const auto attempt = [&]() { return w::SubmitDraws(*worlds.store, token, request, this, Sink); };
        const auto reject = [&](Status status, w::Reason reason) {
            const auto result = attempt();
            return result.outcome.status == status && result.outcome.reason == reason && result.view == 0 &&
                   result.span == 1 && !result.records && !result.runs && submitted + 1 == token.frameId && Readers(6);
        };
        // Keep a valid first record. Rejection of the second cannot reach the sink.
        auto& last = spans[1].scene;
        last.component = components[0];
        REQUIRE(reject(Status::Invalid, w::Reason::WrongWorld));
        last.component = components[1];
        last.component.generation ^= 0x80000000u;
        REQUIRE(reject(Status::Stale, w::Reason::StaleComponent));
        last.component = components[1];
        last.opacityField = 2;
        REQUIRE(reject(Status::Invalid, w::Reason::Field));
        last.opacityField = 0;
        if (current.version != first.version) {
            last.snapshot = saved[1];
            REQUIRE(reject(Status::Stale, w::Reason::Resource));
            last.snapshot = pair.snapshots[1];
        }
        const auto result = attempt();
        return result.outcome.status == Status::Ok && result.records == 2 && result.runs == 1 &&
               submitted == token.frameId;
    }

    bool Capture(nova::FrameToken token, bool moved) {
        OK(r::FrameMount(*resources.store, token, current));
        const auto& bridge = worlds.resources;
        REQUIRE(bridge.current(bridge.context, version) == Status::Ok && version.mount == current.version.mount);
        REQUIRE(current.buildId == first.buildId && current.version.revision == first.version.revision &&
                current.version.runtime == runtime && !current.version.device);
        if (moved) {
            r::Revision receipt{};
            OK(r::InspectChange(*resources.store, change, receipt));
            REQUIRE(receipt.phase == r::Phase::Published && receipt.effective == token &&
                    receipt.before == first.version && receipt.after == current.version &&
                    current.version.mount == first.version.mount + 1 && current.delivery == inputs[1].delivery &&
                    current.sourceMap != r::Digest{} && current.sourceMap != first.sourceMap);
        } else {
            REQUIRE(current.version == first.version && current.delivery == first.delivery &&
                    current.sourceMap == first.sourceMap);
        }
        REQUIRE(pair.Capture(*worlds.store) && !pair.Capture(*worlds.store) && Verify());
        return true;
    }

    bool Frame(bool moved) {
        nova::FrameToken token{};
        REQUIRE(nova::BeginFrame(runtime, {(submitted + 1) * 16666667ULL}, token) == Status::Ok);
        const bool captured = Capture(token, moved);
        const nova::FrameWork work{this, [](void*, const nova::FrameView&) noexcept { return Status::Ok; },
                                   [](void* ptr, nova::FrameToken frame) noexcept {
                                       return static_cast<Test*>(ptr)->Draw(frame) ? Status::Ok : Status::Failed;
                                   }};
        const auto dispatched = captured ? nova::DispatchFrame(runtime, token, work) : Status::Failed;
        nova::FrameReport report{};
        const auto ended = nova::EndFrame(runtime, token, report);
        REQUIRE(dispatched == Status::Ok && ended == Status::Ok && report.entered && report.closed && report.submitted);
        const auto expired = pair.snapshots[1];
        REQUIRE(pair.Release(*worlds.store) && pair.Release(*worlds.store) && Readers(4));
        w::SnapshotView empty{};
        const auto stale = w::ReadSnapshot(*worlds.store, expired, empty);
        return stale.status == Status::Stale && stale.reason == w::Reason::StaleSnapshot;
    }

    bool Move(bool missing) {
        files[1].missing = missing ? r::File::Startup : r::File::None;
        change = {};
        OK(r::QueueChange(*resources.store, first.version, inputs[1], change));
        r::Revision receipt{};
        for (uint32_t i = 0; i < 8; ++i) {
            const auto status = nova::Pump(runtime);
            REQUIRE(status == Status::Ok || status == Status::Pending);
            OK(r::InspectChange(*resources.store, change, receipt));
            if (receipt.phase == r::Phase::Ready || receipt.phase == r::Phase::Rejected) {
                break;
            }
        }
        r::MountInfo now{};
        OK(r::Current(*resources.store, now));
        REQUIRE(now.version == first.version && now.sourceMap == first.sourceMap && !receipt.effective.frameId &&
                pair.Validate(*worlds.store));
        if (missing) {
            REQUIRE(receipt.phase == r::Phase::Rejected && receipt.result.status == Status::Unavailable &&
                    receipt.result.file == r::File::Startup && receipt.result.fault == r::Fault::Missing && Readers(4));
        } else {
            REQUIRE(receipt.phase == r::Phase::Ready && receipt.bindings == 2 && !receipt.placeholders);
        }
        return Frame(!missing);
    }

    bool Run(const char* const* args) {
        REQUIRE(Start(args) && RejectPartialCapture());
        // Reject even a same-value write to the prefab's image. Game state stays intact.
        w::Edit edit{};
        OK(w::Begin(*worlds.store, pair.worlds[1], edit));
        OK(w::StageField(*worlds.store, edit, components[1], {1, w::FieldKind::Texture, 0, kBlade}));
        uint32_t count = 0;
        const auto rejected = w::Commit(*worlds.store, edit, nullptr, 0, count);
        REQUIRE(rejected.status == Status::Invalid && rejected.reason == w::Reason::Field && rejected.field == 1 &&
                rejected.origin == components[1] && rejected.index == 0 && !count);
        OK(w::Discard(*worlds.store, edit));
        REQUIRE(Frame(false) && Move(true) && Move(false) && submitted == 3);
        REQUIRE(pair.Close(*worlds.store) && pair.Close(*worlds.store) && Readers(2));
        for (uint32_t i = 0; i < 2; ++i) {
            w::ComponentView gone{};
            REQUIRE(w::ReadComponent(*worlds.store, components[i], gone).status == Status::Stale);
            w::SnapshotView old{};
            OK(w::ReadSnapshot(*worlds.store, saved[i], old));
            REQUIRE(old.entities && old.components &&
                    Inspect(i, old.info, *old.entities, *old.components, first.version));
            OK(w::ReleaseSnapshot(*worlds.store, saved[i]));
        }
        REQUIRE(Stop() && files[0].retains.load() && files[1].retains.load());
        printf("scene=ok worlds=2 frames=%u foreign=rejected preview=recovered capture=recovered move=recovered "
               "old_snapshot=readable old_submit=stale readers=0\n",
               submitted);
        return true;
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 13) {
        return 2;
    }
    auto* test = new (std::nothrow) Test;
    const bool ok = test && test->Run(argv + 1);
    delete test;
    return ok ? 0 : 1;
}
