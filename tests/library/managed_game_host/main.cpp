#include "project.hpp"
#include "world_objects.hpp"

#include <nova/coreclr.hpp>
#include <nova/resources_change.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_resources_bridge.hpp>

#include <errno.h>
#include <locale.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace {
using namespace nova;
namespace r = nova::resources;
namespace w = nova::world;
constexpr w::TextureKey kBlade{0xc300000000000012ull, 7, 1};
constexpr w::TextureKey kOrb{0xc300000000000013ull, 0, 0};
constexpr uint64_t kSprite = 0x1122aa0101010001ull;

// Each read gets a separate stream. Source lifetime spans the entire Runtime,
// including service cleanup on a rejected delivery.
struct Files {
    const wchar_t* root = nullptr;
    uint32_t refs = 0;
    bool invalidRelease = false;

    static Status Retain(void* ctx) noexcept {
        auto& files = *static_cast<Files*>(ctx);
        if (files.refs == UINT32_MAX) {
            return Status::Capacity;
        }
        ++files.refs;
        return Status::Ok;
    }
    static void Drop(void* ctx) noexcept {
        auto& files = *static_cast<Files*>(ctx);
        if (files.refs) {
            --files.refs;
        } else {
            files.invalidRelease = true;
        }
    }
    static Status Open(void* ctx, r::File file, FILE*& stream) noexcept {
        constexpr const wchar_t* names[]{L"", L"delivery.json", L"catalog.json", L"startup.pack", L"onDemand.pack"};
        if (file < r::File::Delivery || file > r::File::OnDemand) {
            return Status::Invalid;
        }
        wchar_t path[32768]{};
        if (_snwprintf_s(path, _TRUNCATE, L"%ls/%ls", static_cast<Files*>(ctx)->root,
                         names[static_cast<uint32_t>(file)]) < 0) {
            return Status::Capacity;
        }
        const int error = _wfopen_s(&stream, path, L"rb");
        return stream ? Status::Ok : (error == ENOENT ? Status::Unavailable : Status::Failed);
    }
    static Status Size(void* ctx, r::File file, uint64_t& size) noexcept {
        size = 0;
        FILE* stream = nullptr;
        const Status status = Open(ctx, file, stream);
        if (status != Status::Ok) {
            return status;
        }
        const int64_t length = _fseeki64(stream, 0, SEEK_END) ? -1 : _ftelli64(stream);
        if (fclose(stream) || length < 0) {
            return Status::Failed;
        }
        size = static_cast<uint64_t>(length);
        return Status::Ok;
    }
    static Status Read(void* ctx, r::File file, uint64_t, uint64_t offset, uint8_t* data, uint32_t count,
                       uint32_t& actual) noexcept {
        actual = 0;
        if ((!data && count) || offset > static_cast<uint64_t>(INT64_MAX) - count) {
            return Status::Invalid;
        }
        FILE* stream = nullptr;
        const Status status = Open(ctx, file, stream);
        if (status != Status::Ok) {
            return status;
        }
        const int error = _fseeki64(stream, static_cast<int64_t>(offset), SEEK_SET);
        if (!error && count) {
            actual = static_cast<uint32_t>(fread(data, 1, count, stream));
        }
        const bool failed = error || ferror(stream);
        return fclose(stream) || failed ? Status::Failed : Status::Ok;
    }
};

bool Decode(const wchar_t* text, r::Digest& result) noexcept {
    if (wcslen(text) != 2 * sizeof(result.bytes)) {
        return false;
    }
    for (uint8_t& byte : result.bytes) {
        uint32_t value = 0;
        for (unsigned i = 0; i < 2; ++i) {
            const wchar_t c = *text++;
            if (c >= L'0' && c <= L'9') {
                value = value * 16 + (c - L'0');
            } else if (c >= L'a' && c <= L'f') {
                value = value * 16 + (c - L'a' + 10);
            } else {
                return false;
            }
        }
        byte = static_cast<uint8_t>(value);
    }
    return true;
}

// A project component owns the texture field. World acquires its actual V05
// binding and retains the pixel data for each snapshot.
Status Prepare(void*, const void* previous, const w::Field* fields, uint32_t count, void*& object,
               uint64_t& failed) noexcept {
    if (previous || count != 1 || !fields || fields[0].id != 1 || fields[0].kind != w::FieldKind::Texture ||
        (fields[0].texture != kBlade && fields[0].texture != kOrb)) {
        failed = 1;
        return Status::Invalid;
    }
    object = new (std::nothrow) w::Field(fields[0]);
    return object ? Status::Ok : Status::Capacity;
}

Status Read(void*, const void* object, const w::Field*& fields, uint32_t& count) noexcept {
    fields = static_cast<const w::Field*>(object);
    count = 1;
    return Status::Ok;
}

void Retire(void*, void* object) noexcept {
    delete static_cast<w::Field*>(object);
}

struct App {
    Files files{};
    r::MountInput input{};
    r::MountInfo mount{};
    r::ServiceConfig assets{};
    w::ServiceConfig worlds{};
    bool ownsAssets = false;
    bool ownsWorlds = false;
    RuntimeToken runtime{};
    project::Game game{};
    nova::app::WorldObjects objects{};
    w::EntityRef first[2]{};
    w::WorldRef world{};
    w::ComponentRef sprites[2]{};
    InputEdge edges[kInputCapacity]{};
    uint32_t count = 0;
    project::FrameOutput output{};
    uint32_t submissions = 0;
};

Status Service(void* context, RuntimeToken runtime, Stage stage) noexcept {
    auto& app = *static_cast<App*>(context);
    if (stage == Stage::Start) {
        const Status ready = r::ResourceService(&app.assets, runtime, stage, app.ownsAssets);
        return ready == Status::Ok ? w::WorldService(&app.worlds, runtime, stage, app.ownsWorlds) : ready;
    }
    const Status world = app.ownsWorlds ? w::WorldService(&app.worlds, runtime, stage, app.ownsWorlds) : Status::Ok;
    const Status assets = app.ownsAssets ? r::ResourceService(&app.assets, runtime, stage, app.ownsAssets) : Status::Ok;
    return world == Status::Ok ? assets : world;
}

bool CreateSprites(App& app) noexcept {
    auto& store = *app.worlds.store;
    w::Edit edit{};
    if (w::OpenWorld(store, app.world).status != Status::Ok ||
        w::Begin(store, app.world, edit).status != Status::Ok) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& key = app.game.textures[i % app.game.textureCount];
        const w::Field texture{1, w::FieldKind::Texture, 0, {key.guid, key.localId, key.hasLocalId, key.variant}};
        w::Draft entity{}, component{};
        if (w::StageEntity(store, edit, {}, entity).status != Status::Ok ||
            w::StageComponent(store, edit, {{{}, entity}, kSprite, i + 1, &texture, 1}, component).status != Status::Ok) {
            (void)w::Discard(store, edit);
            return false;
        }
    }
    w::Published rows[4]{};
    uint32_t required = 0;
    if (w::Commit(store, edit, rows, 4, required).status != Status::Ok) {
        (void)w::Discard(store, edit);
        return false;
    }
    app.sprites[0] = rows[1].component;
    app.sprites[1] = rows[3].component;
    return required == 4 && app.sprites[0].entity != app.sprites[1].entity;
}

// Check the actual shared application synchronization code independently of
// the two resource-bearing components used to inspect CPU submission below.
bool CheckObjects(App& app, uint64_t frame) noexcept {
    const bool multi = app.game.textureCount == 2;
    auto& objects = app.objects;
    auto& store = *app.worlds.store;
    if (nova::app::SyncWorldObjects(store, objects, app.output) != Status::Ok ||
        objects.count != (multi ? (frame == 3 ? 1u : 2u) : 0u)) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& sprite = app.output.sprites[i];
        const uint32_t actor = multi && frame == 2 ? 1 - i : i;
        const uint32_t slot = multi ? (frame == 4 ? 1 - actor : actor) : 0;
        const uint32_t id = !multi ? 0 : !actor ? 500 : frame == 3 ? 0 : UINT32_MAX;
        if (sprite.tag != actor + 1 || sprite.texture != slot || sprite.objectId != id) {
            return false;
        }
        if (!id) {
            continue;
        }
        const auto& entry = objects.live[i];
        w::EntityView view{};
        if (entry.id != id || w::ReadEntity(store, entry.entity, view).status != Status::Ok ||
            view.origin.node != id || view.world.m02 != sprite.x || view.world.m12 != sprite.y) {
            return false;
        }
        if (frame == 1) {
            app.first[actor] = entry.entity;
        } else if ((app.first[actor] == entry.entity) != (actor == 0 || frame != 4)) {
            return false;
        }
    }
    w::EntityView retired{};
    return !multi || frame < 3 || w::ReadEntity(store, app.first[1], retired).reason == w::Reason::StaleEntity;
}

void Collect(void* context, const InputEdge& edge) noexcept {
    auto& app = *static_cast<App*>(context);
    app.edges[app.count++] = edge;
}

Status Play(void* context, const FrameView& view) noexcept {
    auto& app = *static_cast<App*>(context);
    r::MountInfo current{};
    app.count = 0;
    if (r::FrameMount(*app.assets.store, view.token, current).status != Status::Ok ||
        current.delivery != app.input.delivery || current.compatibility != app.input.compatibility ||
        current.version != app.mount.version || RouteInput(view.token, {&app, nullptr, Collect}) != Status::Ok) {
        return Status::Failed;
    }
    project::FrameInput input{app.edges, app.count, {}, 0, 320, 180};
    if (app.count != (view.token.frameId == 1 ? 0u : 2u) || QueryInput(app.runtime, input.state) != Status::Ok) {
        return Status::Invalid;
    }
    const Status result = project::Play(app.game, view, input, app.output);
    if (result != Status::Ok) {
        return result;
    }
    if (app.output.count != 2 || app.output.guid != kBlade.guid ||
        app.output.localId != kBlade.localId || app.output.outfit || !CheckObjects(app, view.token.frameId)) {
        return Status::Invalid;
    }
    auto& store = *app.worlds.store;
    w::Edit edit{};
    if (w::Begin(store, app.world, edit).status != Status::Ok) {
        return Status::Failed;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& sprite = app.output.sprites[i];
        const w::Matrix local{sprite.m00, sprite.m01, sprite.x, sprite.m10, sprite.m11, sprite.y};
        const auto component = app.sprites[app.game.textureCount == 2 ? sprite.texture : i];
        if (w::StageTransform(store, edit, {component.entity}, local).status != Status::Ok) {
            (void)w::Discard(store, edit);
            return Status::Invalid;
        }
    }
    uint32_t required = 0;
    if (w::Commit(store, edit, nullptr, 0, required).status != Status::Ok) {
        (void)w::Discard(store, edit);
        return Status::Failed;
    }
    w::WorldInfo info{};
    return !required && w::QueryWorld(store, app.world, info).status == Status::Ok && info.entities == 2 &&
                   info.components == 2 && info.revision == view.token.frameId + 1
               ? Status::Ok
               : Status::Failed;
}

Status Inspect(void* context, const w::DrawFrame& frame) noexcept {
    auto& app = *static_cast<App*>(context);
    const bool split = app.game.textureCount == 2 && frame.frame.frameId % 2 == 1;
    if (frame.frame.runtime != app.runtime || frame.frame.frameId != app.submissions + 1 ||
        frame.recordCount != 2 || !frame.records || frame.viewCount != 1 || !frame.runs ||
        frame.runCount != (split ? 2u : 1u)) {
        return Status::Failed;
    }
    for (uint32_t i = 0; i < frame.runCount; ++i) {
        const auto& run = frame.runs[i];
        if (run.first != i || run.count != 2 / frame.runCount ||
            run.slotCount != app.game.textureCount / frame.runCount) {
            return Status::Invalid;
        }
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& record = frame.records[i];
        const auto& m = record.transform;
        const auto& image = record.image;
        const uint32_t actor = app.output.sprites[i].tag - 1;
        const bool orb = app.output.sprites[i].texture == 1;
        const auto component = app.sprites[app.game.textureCount == 2 ? app.output.sprites[i].texture : i];
        const float x = (actor ? 234.0f : 24.0f) + (frame.frame.frameId >= actor + 2 ? 4.0f : 0.0f);
        const uint32_t color = actor ? 0xff853bffu : 0x56cfafffu;
        const uint32_t side = orb ? 2u : 1u;
        if (record.component != component || record.style.tag != actor + 1 || record.stableOrder != i + 1 ||
            record.textureSlot != (frame.runs[0].slotCount == 2 ? i : 0) ||
            record.style.rgba != color || record.texture.key != (orb ? kOrb : kBlade) ||
            !image.rgba || image.bytes < 16 || image.width != 2 || image.height != 2 ||
            image.x || image.y || image.sliceWidth != side || image.sliceHeight != side ||
            image.rgba[0] != (orb ? 0 : 255) || image.rgba[1] != (orb ? 255 : 0) ||
            image.rgba[2] || image.rgba[3] != 255 ||
            m.m00 != 32 || m.m01 != 0 || m.m02 != x || m.m10 != 0 || m.m11 != 32 || m.m12 != 64) {
            return Status::Invalid;
        }
    }
    ++app.submissions;
    printf("DRAW frame=%u x=%.0f,%.0f runs=%u objects=%u records=2\n", app.submissions,
           frame.records[0].transform.m02, frame.records[1].transform.m02, frame.runCount, app.objects.count);
    return Status::Ok;
}

Status Submit(void* context, FrameToken token) noexcept {
    auto& app = *static_cast<App*>(context);
    auto& store = *app.worlds.store;
    w::Snapshot snapshot{};
    if (w::Capture(store, app.world, snapshot).status != Status::Ok) {
        return Status::Failed;
    }
    w::DrawSpan spans[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& sprite = app.output.sprites[i];
        const auto component = app.sprites[app.game.textureCount == 2 ? sprite.texture : i];
        spans[i].scene = {snapshot, component, 1, 0, {sprite.tag, sprite.rgba}};
    }
    const w::DrawView view{1, 1, 1, 0, spans, 2, token.frameId % 2 ? 1u : app.game.textureCount};
    const auto& version = app.mount.version;
    w::DrawRequest request{token, {}, {version.runtime, {}, version.mount, version.device}, token.frameId, &view, 1};
    memcpy(request.version.revision, version.revision.bytes, sizeof(request.version.revision));
    memcpy(request.buildId, app.mount.buildId.bytes, sizeof(request.buildId));
    const auto result = w::SubmitDraws(store, token, request, &app, Inspect);
    const auto released = w::ReleaseSnapshot(store, snapshot);
    return result.outcome.status == Status::Ok && result.records == 2 && released.status == Status::Ok
               ? Status::Ok
               : Status::Failed;
}

bool Frame(App& app, uint32_t index) noexcept {
    const Status pump = Pump(app.runtime);
    if (pump != Status::Ok && pump != Status::Pending) {
        return false;
    }
    uint64_t serials[2]{};
    if (index > 1) {
        InputState input{};
        if (QueryInput(app.runtime, input) != Status::Ok || !input.focused || input.captured) {
            return false;
        }
        const int32_t x = index == 2 ? 40 : 250;
        for (uint32_t i = 0; i < 2; ++i) {
            const InputEdge edge{input.generation, i ? InputKind::Uncapture : InputKind::Capture, 1, false, x, 80, true};
            if (QueueInput(app.runtime, edge, serials[i]) != Status::Ok) {
                return false;
            }
        }
    }
    FrameToken token{};
    if (BeginFrame(app.runtime, {16666667ull * index}, token) != Status::Ok) {
        return false;
    }
    const Status played = DispatchFrame(app.runtime, token, {&app, Play, Submit});
    FrameReport report{};
    const Status ended = EndFrame(app.runtime, token, report);
    if (played == Status::Incompatible && ended == played && report.token == token && report.entered &&
        report.closed && !report.submitted && !app.game.frames && !app.output.count && !app.submissions) {
        puts("PROTOCOL_INCOMPATIBLE frames=0 sprites=0 submissions=0");
    }
    if (played != Status::Ok || ended != Status::Ok || report.token != token || token.frameId != index ||
        !report.entered || !report.closed || !report.submitted || app.submissions != index) {
        fprintf(stderr, "Frame %u failed dispatch=%u end=%u sprites=%u\n", index, static_cast<unsigned>(played),
                static_cast<unsigned>(ended), app.output.count);
        return false;
    }
    for (uint32_t i = 0; i < app.count; ++i) {
        InputReceipt receipt{};
        if (TakeInputReceipt(app.runtime, receipt) != Status::Ok || receipt.frame != token ||
            receipt.result != InputResult::Game || receipt.serial != serials[i]) {
            return false;
        }
    }
    return true;
}

bool Run(App& app, const NovaLangGame& table, uint64_t previousRegistration) noexcept {
    if (Start(app.runtime) != Status::Ok || !app.assets.store || !app.worlds.store) {
        return false;
    }
    auto& assets = *app.assets.store;
    const auto mounted = r::Mount(assets, app.input, app.mount);
    if (mounted.status != Status::Ok) {
        fprintf(stderr, "Mount failed status=%u fault=%u file=%u\n", static_cast<unsigned>(mounted.status),
                static_cast<unsigned>(mounted.fault), static_cast<unsigned>(mounted.file));
        return false;
    }
    if (r::EnableChanges(assets).status != Status::Ok || r::IncludeWorlds(assets, app.worlds).status != Status::Ok ||
        SetFocus(app.runtime, true) != Status::Ok ||
        project::Attach(app.game, app.runtime, table) != Status::Ok || !app.game.managed ||
        app.game.session.registration == previousRegistration || app.game.textureCount < 1 ||
        app.game.textureCount > 2 || !CreateSprites(app)) {
        fprintf(stderr, "World or game startup failed\n");
        return false;
    }
    const uint32_t frames = app.game.textureCount == 2 ? 4 : 3;
    for (uint32_t i = 1; i <= frames; ++i) {
        if (!Frame(app, i)) {
            return false;
        }
    }
    return app.game.frames == frames;
}

bool Stop(App& app) noexcept {
    bool clean = project::Stop(app.game) == Status::Ok;
    RuntimeInfo info{};
    if (QueryRuntime(app.runtime, info) != Status::Ok) {
        return false;
    }
    // A failed frame has already cancelled edits. In this case WorldService
    // drains all worlds and their resource leases at shutdown.
    if (!info.stopRequested) {
        if (app.objects.world.generation && w::CloseWorld(*app.worlds.store, app.objects.world).status != Status::Ok) {
            clean = false;
        }
        if (app.world.generation && w::CloseWorld(*app.worlds.store, app.world).status != Status::Ok) {
            clean = false;
        }
    }
    const Status requested = RequestStop(app.runtime);
    if (requested != Status::Ok && requested != Status::Pending) {
        return false;
    }
    for (uint32_t i = 0; i < 64; ++i) {
        const Status status = Pump(app.runtime);
        if ((status != Status::Ok && status != Status::Pending) || QueryRuntime(app.runtime, info) != Status::Ok) {
            return false;
        }
        if (info.state == RuntimeState::Stopped) {
            clean = clean && info.firstError == Status::Ok && info.cleanupError == Status::Ok &&
                    !app.assets.store && !app.worlds.store && !app.ownsAssets && !app.ownsWorlds &&
                    !app.files.refs && !app.files.invalidRelease;
            return Release(app.runtime) == Status::Ok && QueryRuntime(app.runtime, info) == Status::Stale && clean;
        }
    }
    return false;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 7 || !setlocale(LC_CTYPE, ".UTF8")) {
        return 2;
    }
    const nova::coreclr::Config config{argv[1], argv[2], argv[3], L"Desktop.Game, Game", L"Enter", NOVA_LANG_BUILD_ID};
    NovaLangGame table{};
    const auto loaded = nova::coreclr::Load(config, table);
    if (loaded.status != NOVA_LANG_OK) {
        fprintf(stderr, "CoreCLR load failed status=%u stage=%u\n", loaded.status, static_cast<unsigned>(loaded.stage));
        return 3;
    }
    const w::TypeOps sprite{kSprite, false, nullptr, Prepare, Read, Retire};
    uint64_t registration = 0;
    RuntimeToken retired{};
    uint32_t frames = 0;
    for (unsigned pass = 1; pass <= 2; ++pass) {
        App app{};
        app.files.root = argv[4];
        app.input = {{&app.files, Files::Retain, Files::Drop, Files::Size, Files::Read},
                     r::Target::Windows, r::Profile::Shipping, 3};
        if (!Decode(argv[5], app.input.compatibility) || !Decode(argv[6], app.input.delivery)) {
            return 2;
        }
        app.assets.supports = project::Supports;
        app.worlds = {&sprite, 1, r::WorldResources(app.assets)};
        const RuntimeConfig runtime{&app, Service};
        if (CreateRuntime(kRuntimeVersion, sizeof(runtime), &runtime, app.runtime) != Status::Ok) {
            return 4;
        }
        const bool ran = app.runtime != retired && Run(app, table, registration);
        frames += app.submissions;
        registration = app.game.session.registration;
        retired = app.runtime;
        const bool stopped = Stop(app);
        printf("SESSION pass=%u generation=%u registration=%llu ran=%u stopped=%u\n", pass, retired.generation,
               registration, static_cast<unsigned>(ran), static_cast<unsigned>(stopped));
        if (!ran || !stopped) {
            return 5;
        }
    }
    printf("MANAGED_GAME_PASS sessions=2 frames=%u records=%u\n", frames, 2 * frames);
    return 0;
}
