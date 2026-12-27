// A prepared prefab owns decoded field values before any resource binding exists.
#include "project/io.hpp"

#include <nova/resources_change.hpp>
#include <nova/world_prefab.hpp>
#include <nova/world_resources_bridge.hpp>

#include <new>
#include <stdio.h>
#include <string.h>

namespace {
using nova::Status;
namespace r = nova::resources;
namespace w = nova::world;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "edits failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                                  \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

bool Good(r::Result result) {
    if (result.status == Status::Ok && result.fault == r::Fault::None) {
        return true;
    }
    fprintf(stderr, "resource status=%u fault=%u file=%u\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.fault), static_cast<unsigned>(result.file));
    return false;
}

bool Good(w::Outcome result) {
    if (result.status == Status::Ok && result.reason == w::Reason::None) {
        return true;
    }
    fprintf(stderr, "world status=%u reason=%u index=%u\n", static_cast<unsigned>(result.status),
            static_cast<unsigned>(result.reason), result.index);
    return false;
}

constexpr r::Key kMain{0xc300000000000021ull, 0, 0, r::Kind::Prefab};
constexpr uint64_t kTexture = 0xc300000000000012ull;
constexpr uint64_t kSprite = 0xd500000000000087ull;
constexpr uint64_t kImageField = 1;
enum Input : uint32_t { Zero, Seven, Green, Count };

// Project policy maps the intrinsic image to a one-field sprite. Count entry
// into the constructor, including any attempt subsequently rolled back.
struct Factory {
    uint32_t entered = 0;
    uint32_t read = 0;
    uint32_t retired = 0;

    static Status Prepare(void* context, const void* previous, const w::Field* fields, uint32_t count, void*& fresh,
                          uint64_t& failed) noexcept {
        ++static_cast<Factory*>(context)->entered;
        if (previous || count != 1 || !fields || fields[0].id != kImageField ||
            fields[0].kind != w::FieldKind::Texture || fields[0].texture.guid != kTexture) {
            failed = kImageField;
            return Status::Invalid;
        }
        fresh = new (std::nothrow) w::Field(fields[0]);
        return fresh ? Status::Ok : Status::Capacity;
    }

    static Status Read(void* context, const void* object, const w::Field*& fields, uint32_t& count) noexcept {
        ++static_cast<Factory*>(context)->read;
        fields = static_cast<const w::Field*>(object);
        count = 1;
        return Status::Ok;
    }

    static void Retire(void* context, void* object) noexcept {
        ++static_cast<Factory*>(context)->retired;
        delete static_cast<w::Field*>(object);
    }
};

Status UnexpectedBinding(void*, w::ComponentRef, const w::BoundField&) noexcept {
    return Status::Failed;
}

struct Test {
    sample::Files files[Count]{};
    r::MountInput inputs[Count]{};
    r::MountInfo current{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    Factory factory{};
    w::TypeOps type{kSprite, false, &factory, Factory::Prepare, Factory::Read, Factory::Retire};
    nova::RuntimeToken runtime{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    uint32_t committed = 0;
    uint64_t frames = 0;

    static Status Lifecycle(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        auto& self = *static_cast<Test*>(context);
        if (stage == nova::Stage::Start) {
            const Status result = r::ResourceService(&self.resources, token, stage, self.ownsResources);
            return result == Status::Ok ? w::WorldService(&self.worlds, token, stage, self.ownsWorlds) : result;
        }
        const Status scene =
            self.ownsWorlds ? w::WorldService(&self.worlds, token, stage, self.ownsWorlds) : Status::Ok;
        const Status store =
            self.ownsResources ? r::ResourceService(&self.resources, token, stage, self.ownsResources) : Status::Ok;
        return scene == Status::Ok ? store : scene;
    }

    bool Start(const char* const* args) {
        for (uint32_t i = 0; i < Count; ++i) {
            CHECK(sample::Parse(args + 6 * i, files[i], inputs[i]));
        }
        resources.supports = sample::Supports;
        worlds.types = &type;
        worlds.typeCount = 1;
        worlds.resources = r::WorldResources(resources);
        const nova::RuntimeConfig config{this, Lifecycle};
        CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        CHECK(nova::Start(runtime) == Status::Ok && resources.store && worlds.store);
        CHECK(Good(r::Mount(*resources.store, inputs[Zero], current)));
        CHECK(Good(r::EnableChanges(*resources.store)));
        CHECK(Good(r::IncludeWorlds(*resources.store, worlds)));
        return true;
    }

    bool Idle() {
        uint64_t coverage = UINT64_MAX;
        CHECK(Good(w::VisitBindings(*worlds.store, nullptr, UnexpectedBinding, coverage)) && coverage == 0);
        r::Stats stats{};
        CHECK(Good(r::Inspect(*resources.store, stats)) && !stats.readers);
        CHECK(factory.entered == committed && factory.read == committed && factory.retired == committed);
        return true;
    }

    bool Prepare(w::WorldRef world, w::Edit& edit) {
        r::Lease lease{};
        CHECK(Good(r::Acquire(*resources.store, kMain, current.version, lease)));
        r::View view{};
        const r::Result read = r::Read(*resources.store, lease, view);
        const w::Origin origin{kMain.guid, kMain.guid, 1};
        const w::PrefabBlock block{kMain.guid, view.data, view.bytes};
        const w::PrefabNode node{origin};
        const w::PrefabComponent sprite{origin, kSprite, 11, w::PrefabSource::Image, kImageField};
        const w::PrefabRequest request{kMain.guid, &block, 1, &node, 1, &sprite, 1};
        w::PrefabLocation location{};
        const bool prepared = Good(read) && Good(w::PreparePrefab(*worlds.store, world, request, edit, location));
        CHECK(Good(r::Release(*resources.store, lease)) && !lease.serial);
        CHECK(prepared && edit.serial && edit.world == world && Idle());
        return true;
    }

    bool Ready(Input target, r::Change& ticket) {
        r::Store& store = *resources.store;
        CHECK(Good(r::QueueChange(store, current.version, inputs[target], ticket)));
        r::Revision revision{};
        for (uint32_t step = 0; step < 4; ++step) {
            const Status pumped = nova::Pump(runtime);
            CHECK(pumped == Status::Ok || pumped == Status::Pending);
            CHECK(Good(r::InspectChange(store, ticket, revision)) && revision.before == current.version);
            if (revision.phase == r::Phase::Ready) {
                break;
            }
            CHECK(revision.phase == r::Phase::Startup || revision.phase == r::Phase::OnDemand);
        }
        CHECK(revision.phase == r::Phase::Ready && !revision.bindings && !revision.after.mount);
        r::MountInfo active{};
        CHECK(Good(r::Current(store, active)) && active.version == current.version && Idle());
        return true;
    }

    bool Switch(Input target) {
        r::Store& store = *resources.store;
        r::Change ticket{};
        CHECK(Ready(target, ticket));
        nova::FrameReport report{};
        const nova::FrameWork work{nullptr, [](void*, const nova::FrameView&) noexcept { return Status::Ok; }};
        CHECK(nova::RunHeadlessFrame(runtime, {++frames}, work, report) == Status::Ok && report.entered &&
              report.closed);
        r::MountInfo frame{};
        r::Revision revision{};
        CHECK(Good(r::FrameMount(store, report.token, frame)) && Good(r::InspectChange(store, ticket, revision)));
        CHECK(revision.phase == r::Phase::Published && revision.effective == report.token &&
              revision.before == current.version && revision.after == frame.version && !revision.bindings &&
              frame.version.mount > current.version.mount && frame.delivery == inputs[target].delivery);
        CHECK(Good(r::Current(store, current)) && current.version == frame.version && Idle());
        return true;
    }

    bool RejectOld(w::Edit edit) {
        w::Store& store = *worlds.store;
        w::Published untouched{};
        untouched.draft = {edit, w::Kind::Component, 71};
        untouched.collection.world = edit.world;
        untouched.entity.world = edit.world;
        untouched.component.type = kSprite;
        w::Published out[]{untouched, untouched, untouched};
        uint32_t count = 91;
        const w::Outcome result = w::Commit(store, edit, out, 3, count);
        CHECK(result.status == Status::Stale && result.reason == w::Reason::StaleEdit && result.index == UINT32_MAX &&
              result.origin == w::ComponentRef{{edit.world}} && count == 91);
        for (const w::Published& item : out) {
            CHECK(item.draft == untouched.draft && item.collection == untouched.collection &&
                  item.entity == untouched.entity && item.component == untouched.component);
        }
        w::WorldInfo info{};
        CHECK(Good(w::QueryWorld(store, edit.world, info)) && !info.collections && !info.entities && !info.components &&
              !info.advances && !info.revision && Idle());
        w::Edit other{};
        const w::Outcome busy = w::Begin(store, edit.world, other);
        CHECK(busy.status == Status::Conflict && busy.reason == w::Reason::Busy && !other.serial);
        return true;
    }

    bool Publish(w::Edit edit, Input target) {
        w::Published out[3]{};
        uint32_t count = 0;
        CHECK(Good(w::Commit(*worlds.store, edit, out, 3, count)) && count == 3);
        ++committed;
        CHECK(factory.entered == committed && factory.read == committed && factory.retired == committed - 1);
        w::ComponentView sprite{};
        CHECK(Good(w::ReadComponent(*worlds.store, out[2].component, sprite)));
        const w::TextureKey expected{kTexture, target == Zero ? 0ull : 7ull, 1, 0};
        CHECK(sprite.ref.entity.world == edit.world && sprite.ref.entity == out[1].entity &&
              sprite.ref.type == kSprite && sprite.localId == 11 && sprite.fieldCount == 1 &&
              sprite.fields[0].texture == expected && sprite.bindingCount == 1 &&
              sprite.bindings[0].field == kImageField);
        const w::Binding& binding = sprite.bindings[0].binding;
        const w::Resources& bridge = worlds.resources;
        w::TextureView image{};
        CHECK(binding.key == expected && binding.lease && binding.version.runtime == runtime &&
              binding.version.mount == current.version.mount && binding.version.device == current.version.device &&
              !memcmp(binding.version.revision, current.version.revision.bytes, sizeof(binding.version.revision)));
        CHECK(bridge.check(bridge.context, binding, binding.version) == Status::Ok &&
              bridge.read(bridge.context, binding, image) == Status::Ok);
        CHECK(image.rgba && image.bytes == 16 && image.width == 2 && image.height == 2 && !image.x && !image.y &&
              image.sliceWidth == 1 && image.sliceHeight == 1 && image.rgba[0] == (target == Green ? 0 : 255) &&
              image.rgba[1] == (target == Green ? 255 : 0) && image.rgba[2] == 0 && image.rgba[3] == 255);
        CHECK(Good(w::CloseWorld(*worlds.store, edit.world)) && Idle());
        return true;
    }

    bool Delayed(Input target, bool returnToZero = false) {
        w::Store& store = *worlds.store;
        w::WorldRef scene{}, plain{};
        CHECK(Good(w::OpenWorld(store, scene)) && Good(w::OpenWorld(store, plain)));
        w::Edit old{}, ordinary{};
        w::Draft collection{};
        CHECK(Prepare(scene, old) && Good(w::Begin(store, plain, ordinary)));
        CHECK(Good(w::StageCollection(store, ordinary, kMain.guid, collection)));
        uint32_t required = 0;
        if (returnToZero) {
            // Only this case retries a capacity failure. All other cases defer
            // the first commit attempt until the new directory is published.
            const w::Outcome small = w::Commit(store, old, nullptr, 0, required);
            CHECK(small.status == Status::Capacity && small.reason == w::Reason::Capacity && required == 3 && Idle());
        }

        const r::Version before = current.version;
        CHECK(Switch(target) && RejectOld(old));
        if (returnToZero) {
            // Returning to identical content must not resurrect the original edit.
            CHECK(Switch(Zero) && current.version.revision == before.revision && RejectOld(old));
            target = Zero;
        }
        w::Published created{};
        CHECK(Good(w::Commit(store, ordinary, &created, 1, required)) && required == 1 && created.draft == collection &&
              created.collection.world == plain);
        CHECK(Good(w::CloseWorld(store, plain)) && Good(w::Discard(store, old)) && Idle());
        w::Edit fresh{};
        CHECK(Prepare(scene, fresh) && fresh != old && Publish(fresh, target));
        return true;
    }

    bool Run(const char* const* args) {
        CHECK(Start(args));
        // Preparing and then cancelling a candidate leaves the edit usable.
        w::WorldRef scene{};
        w::Edit edit{};
        r::Change change{};
        CHECK(Good(w::OpenWorld(*worlds.store, scene)) && Prepare(scene, edit));
        CHECK(Ready(Seven, change) && Good(r::CancelChange(*resources.store, change)) && Publish(edit, Zero));
        CHECK(Delayed(Seven));
        CHECK(Delayed(Green)); // Same prefab bytes, different texture.
        CHECK(Delayed(Zero));
        CHECK(Delayed(Seven, true));
        const r::Version original = current.version;
        CHECK(Delayed(Zero) && current.version.revision == original.revision);
        CHECK(committed == 6 && frames == 6 && Idle());
        return true;
    }

    bool Stop() {
        if (runtime != nova::RuntimeToken{}) {
            CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
            nova::RuntimeInfo state{};
            CHECK(nova::QueryRuntime(runtime, state) == Status::Ok && state.state == nova::RuntimeState::Stopped &&
                  state.firstError == Status::Ok && state.cleanupError == Status::Ok && !ownsWorlds && !ownsResources &&
                  !worlds.store && !resources.store);
            CHECK(nova::Release(runtime) == Status::Ok);
        }
        for (const auto& source : files) {
            CHECK(!source.refs.load() && source.retains.load() == source.releases.load());
        }
        return true;
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 19) {
        fprintf(stderr, "edits requires v05zero, v05 and v05B input groups\n");
        return 2;
    }
    Test test{};
    const bool success = test.Run(argv + 1);
    if (!test.Stop() || !success) {
        return 1;
    }
    puts("edits=ok");
    return 0;
}
