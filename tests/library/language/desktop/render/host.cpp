#include "project/io.hpp"
#include <nova/resources_change.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_resources_bridge.hpp>

#if defined(NOVA_DESKTOP_D3D12)
#include <nova/graphics.hpp>
#endif
#if defined(NOVA_DESKTOP_MANAGED)
#include <nova/coreclr.hpp>
#else
#include <nova/language_host.hpp>
bool BindNative(NovaLangGame& game) noexcept;
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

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
    bool ownsAssets = false;
    bool ownsWorlds = false;
#if defined(NOVA_DESKTOP_D3D12)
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

#if defined(NOVA_DESKTOP_D3D12)
namespace g = nova::graphics;
constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 32;
constexpr wchar_t kClass[] = L"NovaDesktopHalo";

LRESULT CALLBACK WindowProc(HWND handle, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_CLOSE) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(handle, message, key, data);
}

bool Poll() noexcept {
    MSG next{};
    for (uint32_t i = 0; i < 128 && PeekMessageW(&next, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (next.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&next);
        DispatchMessageW(&next);
    }
    return true;
}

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
        stats.presented != stats.submitted || !stats.adapterVendor || !stats.adapterDevice ||
        stats.adapterVendor == 0x1414) {
        return false;
    }
    // The CPU asset mount and the graphics queue have independent device identities.
    printf(
        "GPU device=%llu frame=%llu first=%llu vendor=%04x adapter=%04x epoch=%llu fence=%llu presented=%llu pixels=",
        receipt.token.device, receipt.frame.frameId, first.frameId, stats.adapterVendor, stats.adapterDevice,
        receipt.token.epoch, receipt.token.value, stats.presented);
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

bool Run(Application& app, const NovaLangRequest& retired, HWND window) noexcept {
    if (Start(app.runtime) != Status::Ok || !app.assets.store || !app.worlds.store ||
        r::Mount(*app.assets.store, app.input, app.mount).status != Status::Ok ||
        r::EnableChanges(*app.assets.store).status != Status::Ok ||
        r::IncludeWorlds(*app.assets.store, app.worlds).status != Status::Ok) {
        fprintf(stderr, "Service startup failed\n");
        return false;
    }
#if defined(NOVA_DESKTOP_D3D12)
    app.config.surface = {window, nullptr, kWidth, kHeight, 1, 1};
    if (g::Open(*app.assets.store, app.config) != Status::Ok || !app.config.display) {
        fprintf(stderr, "Graphics startup failed\n");
        return false;
    }
#else
    static_cast<void>(window);
#endif
    const language::HostHooks hooks{nullptr, nullptr, Deliver, app.game.settle};
    if (r::Track(*app.assets.store, {kBlade}, app.batch).status != Status::Ok ||
        language::Attach(app.runtime, app.game.api, hooks, app.session) != NOVA_LANG_OK) {
        fprintf(stderr, "Track or attach failed\n");
        return false;
    }
    active = &app;
    if (app.game.start(&app.session) != NOVA_LANG_OK ||
        (retired.serial && app.game.api->postCompletion(&retired, 0) != NOVA_LANG_STALE)) {
        return false;
    }
    printf("START id=%u generation=%u registration=%llu retired=%u\n", app.runtime.id, app.runtime.generation,
           app.session.registration, retired.serial ? 1u : 0u);
    for (uint32_t i = 1; i <= 3; ++i) {
#if defined(NOVA_DESKTOP_D3D12)
        if (!Poll()) {
            return false;
        }
#endif
        const Status pump = Pump(app.runtime);
        if ((pump != Status::Ok && pump != Status::Pending) ||
            BeginFrame(app.runtime, {i * 16666667ull}, app.frame) != Status::Ok) {
            return false;
        }
        const Status played = DispatchFrame(app.runtime, app.frame, {&app, Play, i == 1 ? nullptr : Submit});
        FrameReport report{};
        const Status result = EndFrame(app.runtime, app.frame, report);
        if (played != Status::Ok || result != Status::Ok || report.token != app.frame || app.frame.frameId != i ||
            !report.entered || !report.closed || report.submitted != (i > 1)) {
            fprintf(stderr, "Frame %u play=%u close=%u\n", i, static_cast<unsigned>(played),
                    static_cast<unsigned>(result));
            return false;
        }
    }
    return app.submissions == 2 && app.delivered.serial;
}

bool Stop(Application& app) noexcept {
    bool ok = true;
    if (app.session.registration) {
        uint32_t quiet = language::Quiesce(app.session);
        if (quiet == NOVA_LANG_PENDING) {
            const Status pump = Pump(app.runtime);
            if (pump == Status::Ok || pump == Status::Pending) {
                quiet = language::Quiesce(app.session);
            }
        }
        if (quiet != NOVA_LANG_OK) {
            return false;
        }
        ok = app.game.stop(&app.session) == NOVA_LANG_OK;
        if (language::Detach(app.session) != NOVA_LANG_OK) {
            return false;
        }
        active = nullptr;
    }
    if (app.batch.serial && r::Untrack(*app.assets.store, app.batch).status != Status::Ok) {
        ok = false;
    }
    if (RequestStop(app.runtime) != Status::Ok) {
        return false;
    }
    RuntimeInfo info{};
    do {
        const Status status = Pump(app.runtime);
        if ((status != Status::Ok && status != Status::Pending) || QueryRuntime(app.runtime, info) != Status::Ok) {
            return false;
        }
        if (info.state != RuntimeState::Stopped) {
#if defined(NOVA_DESKTOP_D3D12)
            if (!Poll()) {
                ok = false;
            }
#endif
            Sleep(1);
        }
    } while (info.state != RuntimeState::Stopped);
    if (info.firstError != Status::Ok || info.cleanupError != Status::Ok || app.assets.store || app.worlds.store ||
        app.ownsAssets || app.ownsWorlds || app.files.refs.load() ||
        app.files.retains.load() != app.files.releases.load()) {
        ok = false;
    }
#if defined(NOVA_DESKTOP_D3D12)
    if (app.config.display) {
        return false;
    }
#endif
    const bool released = Release(app.runtime) == Status::Ok && QueryRuntime(app.runtime, info) == Status::Stale;
    printf("STOP released=%u sources=%u\n", released ? 1u : 0u, app.files.refs.load());
    return ok && released;
}

bool Exercise(const NovaLangGame& game, const char* const* input, HWND window) noexcept {
    NovaLangRequest retired{};
    for (unsigned pass = 0; pass < 2; ++pass) {
        Application app{};
        app.game = game;
        app.assets.supports = sample::Supports;
        app.worlds.resources = r::WorldResources(app.assets);
        const RuntimeConfig config{&app, Service};
        if (!sample::Parse(input, app.files, app.input) ||
            CreateRuntime(kRuntimeVersion, sizeof(config), &config, app.runtime) != Status::Ok) {
            return false;
        }
        const bool ran = Run(app, retired, window);
        const bool stopped = Stop(app);
        if (!ran || !stopped) {
            return false;
        }
        retired = app.delivered;
    }
    return true;
}

bool VmLoaded() noexcept {
    return GetModuleHandleW(L"hostfxr.dll") || GetModuleHandleW(L"coreclr.dll") || GetModuleHandleW(L"clr.dll") ||
           GetModuleHandleW(L"hostpolicy.dll") || GetModuleHandleW(L"mscoree.dll");
}

bool ToHash(const wchar_t* src, char (&dst)[65]) noexcept {
    if (wcslen(src) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; ++i) {
        if (!(src[i] >= L'0' && src[i] <= L'9') && !(src[i] >= L'a' && src[i] <= L'f')) {
            return false;
        }
        dst[i] = static_cast<char>(src[i]);
    }
    return true;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
#if defined(NOVA_DESKTOP_MANAGED)
    // hostfxr writes wide paths through the test process's CRT to its trace file.
    if (!setlocale(LC_CTYPE, ".UTF8")) {
        fprintf(stderr, "UTF-8 loader tracing unavailable\n");
        return 2;
    }
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(NOVA_DESKTOP_D3D12)
    constexpr const wchar_t* kMode = L"--d3d12";
#else
    constexpr const wchar_t* kMode = L"--cpu";
#endif
#if defined(NOVA_DESKTOP_MANAGED)
    constexpr bool kManaged = true;
#else
    constexpr bool kManaged = false;
#endif
    char compatibility[65]{};
    char delivery[65]{};
    if (argc != (kManaged ? 7 : 4) || wcscmp(argv[1], kMode) || !ToHash(argv[2], compatibility) ||
        !ToHash(argv[3], delivery) || VmLoaded()) {
        return 2;
    }
    const char* input[]{"pack", "windows", "shipping", "3", compatibility, delivery};
    NovaLangGame game{};
#if defined(NOVA_DESKTOP_MANAGED)
    const nova::coreclr::Config config{argv[4],  argv[5],           argv[6], L"Desktop.Game, Desktop",
                                       L"Enter", NOVA_LANG_BUILD_ID};
    const auto load = nova::coreclr::Load(config, game);
    if (load.status != NOVA_LANG_OK) {
        fprintf(stderr, "LOAD status=%u stage=%u\n", load.status, static_cast<unsigned>(load.stage));
        return 3;
    }
#else
    if (!BindNative(game)) {
        return 3;
    }
#endif
    HWND window = nullptr;
#if defined(NOVA_DESKTOP_D3D12)
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        return 4;
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    if (!wc.hInstance || !RegisterClassW(&wc)) {
        return 4;
    }
    window = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"Nova", WS_POPUP, 0, 0, kWidth, kHeight, nullptr, nullptr,
                             wc.hInstance, nullptr);
    RECT size{};
    if (!window || IsWindowVisible(window) || !GetClientRect(window, &size) ||
        size.right != static_cast<LONG>(kWidth) || size.bottom != static_cast<LONG>(kHeight)) {
        return 4;
    }
#endif
    const bool ok = Exercise(game, input, window);
#if defined(NOVA_DESKTOP_D3D12)
    if (!DestroyWindow(window) || !UnregisterClassW(kClass, wc.hInstance) || !ok) {
        return 5;
    }
#endif
    const bool clr = GetModuleHandleW(L"coreclr.dll") != nullptr;
    printf("FINAL pid=%lu vm=%u coreclr=%u build=%s ok=%u\n", GetCurrentProcessId(), VmLoaded() ? 1u : 0u,
           clr ? 1u : 0u, NOVA_LANG_BUILD_ID, ok ? 1u : 0u);
    return ok && VmLoaded() == kManaged && clr == kManaged ? 0 : 5;
}
