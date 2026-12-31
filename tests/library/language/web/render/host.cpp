#include "fixture.hpp"
#include "project/io.hpp"
#include <nova/language_host.hpp>
#include <nova/resources_change.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_resources_bridge.hpp>

#include <stdio.h>
#include <string.h>

#if defined(NOVA_WEBGL)
#include <nova/graphics.hpp>
#endif
#if defined(NOVA_NATIVE_GAME)
bool BindNative(NovaLangGame& game) noexcept;
#endif

namespace {
using namespace nova;
namespace r = nova::resources;
namespace w = nova::world;
constexpr r::Key kBlade{0xc300000000000012ull, 7, 1, r::Kind::Texture};

struct Application {
    NovaLangGame game{};
    NovaLangScope session{};
    NovaLangRequest delivered{};
    RuntimeToken runtime{};
    FrameToken frame{};
    sample::Files files{};
    r::MountInput input{};
    r::ServiceConfig assets{};
    w::ServiceConfig worlds{};
    r::MountInfo mount{};
    r::Batch batch{};
    uint32_t sourceFrame = 0;
    uint32_t alpha = 0;
    uint32_t submissions = 0;
    bool attached = false;
    bool ownsAssets = false;
    bool ownsWorlds = false;
#if defined(NOVA_WEBGL)
    graphics::Config config{};
#endif
};

// Applications are strictly sequential. The language ABI validates the current
// registration. This route lives only between Attach and successful Detach.
Application* active = nullptr;

uint32_t NOVA_LANG_CALL Deliver(const NovaLangRequest* ticket, uint64_t value) noexcept {
    if (!active || !ticket || !ticket->serial) {
        return NOVA_LANG_STALE;
    }
    Application& app = *active;
    const uint32_t source = static_cast<uint32_t>(value >> 32);
    if (ticket->registration != app.session.registration || ticket->id != app.runtime.id ||
        ticket->generation != app.runtime.generation || source != app.sourceFrame + 1 ||
        app.frame.frameId != uint64_t{source} + 1 || app.game.deliver(ticket, value) != NOVA_LANG_OK) {
        return NOVA_LANG_STALE;
    }
    const uint32_t bits = static_cast<uint32_t>(value);
    float opacity = 0;
    static_assert(sizeof(opacity) == sizeof(bits));
    memcpy(&opacity, &bits, sizeof(bits));
    if (!(opacity >= 0.0f && opacity <= 1.0f)) {
        return NOVA_LANG_INVALID;
    }
    app.sourceFrame = source;
    app.alpha = static_cast<uint32_t>(opacity * 255.0f + 0.5f);
    app.delivered = *ticket;
    printf("VALUE source=%u frame=%llu serial=%llu bits=%08x alpha=%u\n", source, app.frame.frameId, ticket->serial,
           bits, app.alpha);
    return NOVA_LANG_OK;
}

Status Service(void* context, RuntimeToken runtime, Stage stage) noexcept {
    Application& app = *static_cast<Application*>(context);
    if (stage == Stage::Start) {
        const Status ready = r::ResourceService(&app.assets, runtime, stage, app.ownsAssets);
        return ready == Status::Ok ? w::WorldService(&app.worlds, runtime, stage, app.ownsWorlds) : ready;
    }
    const Status world = app.ownsWorlds ? w::WorldService(&app.worlds, runtime, stage, app.ownsWorlds) : Status::Ok;
    const Status store = app.ownsAssets ? r::ResourceService(&app.assets, runtime, stage, app.ownsAssets) : Status::Ok;
    return world == Status::Ok ? store : world;
}

Status Play(void* context, const FrameView& view) noexcept {
    Application& app = *static_cast<Application*>(context);
    if (view.token != app.frame || app.sourceFrame + 1 != view.token.frameId ||
        r::FrameMount(*app.assets.store, view.token, app.mount).status != Status::Ok ||
        app.mount.delivery != app.input.delivery || app.mount.compatibility != app.input.compatibility) {
        return Status::Stale;
    }
    NovaLangScope frame{};
    if (language::EnterFrame(app.session, view, frame) != NOVA_LANG_OK) {
        return Status::Failed;
    }
    const uint32_t played = app.game.frame(&frame, view.monotonicNs, view.elapsedNs);
    const uint32_t left = language::LeaveFrame(frame);
    return language::ToRuntime(left == NOVA_LANG_OK ? played : left);
}

void Hex(const uint8_t* bytes, size_t count) noexcept {
    constexpr char kDigits[] = "0123456789abcdef";
    char output[512]{};
    while (count) {
        const size_t n = count < sizeof(output) / 2 ? count : sizeof(output) / 2;
        for (size_t i = 0; i < n; ++i) {
            output[i * 2] = kDigits[bytes[i] >> 4];
            output[i * 2 + 1] = kDigits[bytes[i] & 15];
        }
        fwrite(output, 2, n, stdout);
        bytes += n;
        count -= n;
    }
}

#if defined(NOVA_WEBGL)
namespace g = nova::graphics;
constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 32;
bool Render(Application& app, const w::DrawRequest& request) noexcept {
    uint8_t pixels[kWidth * kHeight * 4]{};
    const g::BatchItem item{0, 0, 0, app.batch};
    const g::Output output{nullptr, 0, &item, 1, {pixels, sizeof(pixels)}};
    g::Receipt receipt{};
    g::Display& display = *app.config.display;
    const Status submitted = g::Draw(display, *app.worlds.store, app.frame, request, output, receipt);
    if (submitted != Status::Ok || receipt.frame != app.frame || receipt.submission != request.submission ||
        receipt.mount.version != app.mount.version || receipt.mount.buildId != app.mount.buildId ||
        receipt.mount.delivery != app.input.delivery || receipt.width != kWidth || receipt.height != kHeight ||
        receipt.target != 1 || receipt.targetGeneration != 1 || receipt.records != 1 || receipt.redrawn ||
        receipt.token.runtime != app.runtime || !receipt.token.device || !receipt.token.epoch || !receipt.token.value ||
        receipt.present != Status::Ok || receipt.readback != Status::Ok) {
        fprintf(stderr, "Draw status=%u present=%u readback=%u\n", static_cast<unsigned>(submitted),
                static_cast<unsigned>(receipt.present), static_cast<unsigned>(receipt.readback));
        return false;
    }
    FrameToken first{};
    g::Stats stats{};
    if (g::First(display, app.batch, kBlade, first) != Status::Ok || first != FrameToken{app.runtime, 2} ||
        g::Inspect(display, stats) != Status::Ok || stats.state != g::State::Ready ||
        receipt.token.device != stats.device || stats.submitted != request.submission ||
        stats.presented != stats.submitted) {
        return false;
    }
    // The CPU asset mount and the graphics queue have independent device identities.
    printf("GPU device=%llu frame=%llu first=%llu epoch=%llu fence=%llu presented=%llu pixels=", receipt.token.device,
           receipt.frame.frameId, first.frameId, receipt.token.epoch, receipt.token.value, stats.presented);
    Hex(pixels, sizeof(pixels));
    putchar('\n');
    return true;
}
#else
Status InspectBatch(void* context, const w::DrawFrame& actual) noexcept {
    const Application& app = *static_cast<Application*>(context);
    if (actual.frame != app.frame || actual.submission != app.submissions || actual.recordCount != 1 ||
        !actual.records || actual.version.device || actual.viewCount != 1) {
        return Status::Failed;
    }
    const w::DrawRecord& record = actual.records[0];
    const w::TextureView& image = record.image;
    if (record.style.rgba != (0xffffff00u | app.alpha) || record.texture.key.guid != kBlade.guid ||
        record.texture.key.localId != kBlade.localId || !image.rgba || image.bytes < 16 || image.width != 2 ||
        image.height != 2 || image.x || image.y || image.sliceWidth != 1 || image.sliceHeight != 1 ||
        image.rgba[0] != 255 || image.rgba[1] || image.rgba[2] || image.rgba[3] != 255) {
        return Status::Invalid;
    }
    printf("CPU frame=%llu records=1 rgba=%08x texel=ff0000ff\n", actual.frame.frameId, record.style.rgba);
    return Status::Ok;
}

bool Render(Application& app, const w::DrawRequest& request) noexcept {
    return w::SubmitDraws(*app.worlds.store, app.frame, request, &app, InspectBatch).outcome.status == Status::Ok;
}
#endif

Status Submit(void* context, FrameToken frame) noexcept {
    Application& app = *static_cast<Application*>(context);
    r::Lease lease{};
    if (frame != app.frame || app.sourceFrame + 1 != frame.frameId ||
        r::AcquireBatch(*app.assets.store, app.batch, lease).status != Status::Ok) {
        return Status::Stale;
    }
    w::DirectDraw row{};
    row.texture.key = {lease.key.guid, lease.key.localId, lease.key.hasLocalId, lease.key.variant};
    const r::Version& version = lease.version;
    row.texture.version = {version.runtime, {}, version.mount, version.device};
    memcpy(row.texture.version.revision, version.revision.bytes, sizeof(version.revision.bytes));
    row.texture.lease = lease.serial;
    row.transform = {16, 0, 0, 0, 16, 0};
    row.style.rgba = 0xffffff00u | app.alpha;
    w::DrawSpan span{};
    span.direct = &row;
    span.count = 1;
    const w::DrawView view{1, 1, 1, 0, &span, 1};
    w::DrawRequest request{frame, {}, row.texture.version, ++app.submissions, &view, 1};
    memcpy(request.buildId, app.mount.buildId.bytes, sizeof(request.buildId));
    const bool ok = lease.key == kBlade && version == app.mount.version && Render(app, request);
    printf("DRAW id=%u generation=%u frame=%llu source=%u submission=%llu mount=%llu device=%llu alpha=%u revision=",
           frame.runtime.id, frame.runtime.generation, frame.frameId, app.sourceFrame, request.submission,
           version.mount, version.device, app.alpha);
    Hex(version.revision.bytes, 32);
    printf(" contentBuild=");
    Hex(request.buildId, 32);
    putchar('\n');
    const bool released = r::Release(*app.assets.store, lease).status == Status::Ok;
    return ok && released ? Status::Ok : Status::Failed;
}

// One application frame per call. A pending graphics fence must yield to the browser.
enum class StageId { Idle, Open, Play, Close, Drain, Done };
struct Program {
    NovaLangGame game{};
    Application generations[2]{};
    NovaLangRequest retired{};
    unsigned pass = 0;
    unsigned frame = 0;
    unsigned failure = 0;
    StageId phase = StageId::Idle;
};
Program program{};

unsigned Open(Application& app) noexcept {
    app.game = program.game;
    app.assets.supports = sample::Supports;
    app.worlds.resources = r::WorldResources(app.assets);
    const RuntimeConfig config{&app, Service};
    const char* const input[]{"/pack", "web", "shipping", "3", kCompatibility, kDelivery};
    if (!sample::Parse(input, app.files, app.input) ||
        CreateRuntime(kRuntimeVersion, sizeof(config), &config, app.runtime) != Status::Ok ||
        Start(app.runtime) != Status::Ok || !app.assets.store || !app.worlds.store) {
        return 10;
    }
    const r::Result mounted = r::Mount(*app.assets.store, app.input, app.mount);
    if (mounted.status != Status::Ok) {
        printf("REJECT mount=%u\n", static_cast<unsigned>(mounted.status));
        return 11;
    }
    if (r::EnableChanges(*app.assets.store).status != Status::Ok ||
        r::IncludeWorlds(*app.assets.store, app.worlds).status != Status::Ok) {
        return 12;
    }
#if defined(NOVA_WEBGL)
    app.config.surface = {nullptr, "#canvas", kWidth, kHeight, 1, 1};
    if (g::Open(*app.assets.store, app.config) != Status::Ok || !app.config.display) {
        return 13;
    }
#endif
    const language::HostHooks hooks{nullptr, nullptr, Deliver, app.game.settle};
    if (r::Track(*app.assets.store, {kBlade}, app.batch).status != Status::Ok ||
        language::Attach(app.runtime, app.game.api, hooks, app.session) != NOVA_LANG_OK) {
        return 14;
    }
    app.attached = true;
    active = &app;
    if (app.game.start(&app.session) != NOVA_LANG_OK ||
        (program.retired.serial && app.game.api->postCompletion(&program.retired, 0) != NOVA_LANG_STALE)) {
        return 15;
    }
    printf("START id=%u generation=%u registration=%llu retired=%u\n", app.runtime.id, app.runtime.generation,
           app.session.registration, program.retired.serial ? 1u : 0u);
    return 0;
}

bool Advance(Application& app, unsigned index) noexcept {
    const Status pump = Pump(app.runtime);
    if ((pump != Status::Ok && pump != Status::Pending) ||
        BeginFrame(app.runtime, {index * 16666667ull}, app.frame) != Status::Ok) {
        return false;
    }
    const Status played = DispatchFrame(app.runtime, app.frame, {&app, Play, index == 1 ? nullptr : Submit});
    FrameReport report{};
    const Status ended = EndFrame(app.runtime, app.frame, report);
    if (played != Status::Ok || ended != Status::Ok || report.token != app.frame || app.frame.frameId != index ||
        !report.entered || !report.closed || report.submitted != (index > 1)) {
        printf("REJECT frame=%u play=%u close=%u\n", index, static_cast<unsigned>(played),
               static_cast<unsigned>(ended));
        return false;
    }
    printf("FRAME id=%u closed=1 submitted=%u\n", index, report.submitted ? 1u : 0u);
    return true;
}

unsigned Finish(unsigned code) noexcept {
    program.phase = StageId::Done;
    printf("FINAL released=%u status=%u\n", program.pass, code);
    return code;
}

unsigned Close(Application& app) noexcept {
    if (!app.runtime.id) {
        return Finish(20);
    }
    if (app.attached) {
        const uint32_t quiet = language::Quiesce(app.session);
        if (quiet == NOVA_LANG_PENDING) {
            const Status pump = Pump(app.runtime);
            return pump == Status::Ok || pump == Status::Pending ? 1 : Finish(21);
        }
        if (quiet != NOVA_LANG_OK) {
            return Finish(22);
        }
        if (app.game.stop(&app.session) != NOVA_LANG_OK && !program.failure) {
            program.failure = 23;
        }
        if (language::Detach(app.session) != NOVA_LANG_OK || app.session.registration) {
            return Finish(24);
        }
        active = nullptr;
        app.attached = false;
    }
    if (app.batch.serial && r::Untrack(*app.assets.store, app.batch).status != Status::Ok) {
        return Finish(25);
    }
    if (RequestStop(app.runtime) != Status::Ok) {
        return Finish(26);
    }
    program.phase = StageId::Drain;
    return 1;
}

unsigned PumpAndRelease(RuntimeToken token, RuntimeInfo& info) noexcept {
    const Status pump = Pump(token);
    if (QueryRuntime(token, info) != Status::Ok) {
        return 27;
    }
    // A failed drain still owns the runtime. Pump again on a later turn.
    // Cleanup can return an error and reach Stopped in the same call.
    if (info.state == RuntimeState::Stopping && (pump == Status::Pending || info.cleanupError != Status::Ok)) {
        return 1;
    }
    if (info.state != RuntimeState::Stopped) {
        return 27;
    }
    RuntimeInfo retired{};
    if (Release(token) != Status::Ok || QueryRuntime(token, retired) != Status::Stale) {
        return 30;
    }
    return 0;
}

// Exercise the same shutdown path before the two rendering generations.
// A rejected Start enters Stopping with a nonzero firstError.
bool VerifyFailedStart() noexcept {
    const auto reject = [](void*, RuntimeToken, Stage stage) noexcept {
        return stage == Stage::Start ? Status::Failed : Status::Ok;
    };
    const RuntimeConfig config{nullptr, reject};
    RuntimeToken token{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) != Status::Ok) {
        return false;
    }
    const Status started = Start(token);
    const Status stop = RequestStop(token);
    RuntimeInfo info{};
    const unsigned result = PumpAndRelease(token, info);
    return started == Status::Failed && stop == Status::Ok && !result && info.firstError == Status::Failed &&
           info.failedStage == Stage::Start && info.cleanupError == Status::Ok;
}

unsigned Drain(Application& app) noexcept {
    RuntimeInfo info{};
    const unsigned result = PumpAndRelease(app.runtime, info);
    if (result) {
        return result == 1 ? 1 : Finish(result);
    }
    ++program.pass;
    if (app.assets.store || app.worlds.store || app.ownsAssets || app.ownsWorlds || app.files.refs.load() ||
        app.files.retains.load() != app.files.releases.load()) {
        return Finish(28);
    }
#if defined(NOVA_WEBGL)
    if (app.config.display) {
        return Finish(29);
    }
#endif
    if (!program.failure && (info.firstError != Status::Ok || info.cleanupError != Status::Ok)) {
        program.failure = 28;
    }
    printf("STOP released=1 sources=%u\n", app.files.refs.load());
    if (program.failure || program.pass == 2) {
        return Finish(program.failure);
    }
    program.retired = app.delivered;
    program.phase = StageId::Open;
    return 1;
}
} // namespace

#if !defined(NOVA_NATIVE_GAME)
// Keep the typed float call in the Mono interpreter's generated table.
extern "C" uint32_t NovaWebOpacity(void* scope, void* token, float value, void* out) noexcept {
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    if (NovaLangBind(words, count, &api, &badWord) != NOVA_LANG_OK || !api || !api->haloSetOpacity) {
        return NOVA_LANG_INCOMPATIBLE;
    }
    return api->haloSetOpacity(static_cast<const NovaLangScope*>(scope), static_cast<const NovaLangHaloToken*>(token),
                               value, static_cast<NovaLangHaloResult*>(out));
}
#endif

extern "C" uint32_t NovaRenderStart(void* entry) noexcept {
    static_assert(sizeof(void*) == 4);
    if (program.phase != StageId::Idle) {
        return 2;
    }
    NovaLangGame& game = program.game;
#if defined(NOVA_NATIVE_GAME)
    if (entry || !BindNative(game)) {
        return 3;
    }
    constexpr unsigned managed = 0;
#else
    if (!entry || reinterpret_cast<NovaLangEntryFn>(entry)(&NovaLangBind, &game) != NOVA_LANG_OK) {
        return 3;
    }
    constexpr unsigned managed = 1;
#endif
#if defined(NOVA_WEBGL)
    constexpr unsigned graphics = 1;
#else
    constexpr unsigned graphics = 0;
#endif
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    if (NovaLangBind(words, count, &api, &badWord) != NOVA_LANG_OK || !api || game.version != NOVA_LANG_VERSION ||
        game.bytes != sizeof(game) || game.api != api || !game.start || !game.frame || !game.stop || !game.deliver ||
        !game.settle) {
        return 4;
    }
    if (!VerifyFailedStart()) {
        return 5;
    }
    printf("HOST managed=%u graphics=%u build=%s\n", managed, graphics, NOVA_LANG_BUILD_ID);
    program.phase = StageId::Open;
    return 1;
}

extern "C" uint32_t NovaRenderTick() noexcept {
    if (program.pass >= 2) {
        return 31;
    }
    Application& app = program.generations[program.pass];
    switch (program.phase) {
        case StageId::Open:
            program.frame = 0;
            program.failure = Open(app);
            program.phase = program.failure ? StageId::Close : StageId::Play;
            return 1;
        case StageId::Play:
            if (!Advance(app, ++program.frame)) {
                program.failure = 16;
            } else if (program.frame == 3 && (app.submissions != 2 || !app.delivered.serial)) {
                program.failure = 17;
            }
            if (program.failure || program.frame == 3) {
                program.phase = StageId::Close;
            }
            return 1;
        case StageId::Close:
            return Close(app);
        case StageId::Drain:
            return Drain(app);
        default:
            return 32;
    }
}
