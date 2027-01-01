#include "content_source.hpp"

#include <nova/direct.hpp>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>

namespace {
namespace res = nova::resources;
namespace draw = nova::direct;
using nova::Status;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 48;

struct App {
    res::ServiceConfig resources{};
    bool ownsResources = false;
    draw::Config surface{};
    draw::Sprite sprite{};
    draw::Receipt receipt{};
    uint8_t pixels[kWidth * kHeight * 4]{};
    bool exitAfterFrame = false;
};

bool Ok(Status status, const char* operation) noexcept {
    if (status != Status::Ok) {
        fprintf(stderr, "%s failed (status %u)\n", operation, static_cast<unsigned>(status));
        return false;
    }
    return true;
}

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    App& app = *static_cast<App*>(context);
    if (stage != nova::Stage::Start && !app.ownsResources) {
        return Status::Ok;
    }
    return res::ResourceService(&app.resources, runtime, stage, app.ownsResources);
}

bool Prepare(App& app) noexcept {
    res::Store& store = *app.resources.store;
    res::MountInfo mount{};
    const res::Result loaded = res::Mount(store, first_frame::Content(), mount);
    if (!Ok(loaded.status, "Mount")) {
        fprintf(stderr, "file=%u fault=%u\n", static_cast<unsigned>(loaded.file), static_cast<unsigned>(loaded.fault));
        return false;
    }
    constexpr char kKey[] = "native:art/tile";
    res::Key key{};
    return Ok(res::EnableChanges(store).status, "EnableChanges") &&
           Ok(draw::Open(store, app.surface), "Open") &&
           Ok(res::ResolveKey(store, kKey, sizeof(kKey) - 1, res::Kind::Texture, key).status, "ResolveKey") &&
           Ok(res::Track(store, {key}, app.sprite.batch).status, "Track") &&
           Ok(res::AcquireBatch(store, app.sprite.batch, app.sprite.texture).status, "AcquireBatch");
}

Status Update(void* context, const nova::FrameView&) noexcept {
    App& app = *static_cast<App*>(context);
    // Map the unit square to a 40 x 30 rectangle at client pixel (12, 9).
    app.sprite.m00 = 40;
    app.sprite.m11 = 30;
    app.sprite.m02 = 12;
    app.sprite.m12 = 9;
    app.exitAfterFrame = true;
    return Status::Ok;
}

Status Submit(void* context, nova::FrameToken token) noexcept {
    App& app = *static_cast<App*>(context);
    const draw::Pixels readback{app.pixels, sizeof(app.pixels)};
    return draw::Draw(*app.surface.display, token, &app.sprite, 1, readback, app.receipt);
}

bool Run(App& app, nova::RuntimeToken runtime) noexcept {
    while (!app.exitAfterFrame) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                return false;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        nova::FrameToken token{};
        const nova::FrameOpportunity opportunity{GetTickCount64() * 1000000ull};
        if (!Ok(nova::Pump(runtime), "Pump") || !Ok(nova::BeginFrame(runtime, opportunity, token), "BeginFrame")) {
            return false;
        }
        // Every successfully opened frame must close, even on a failed update.
        nova::FrameReport report{};
        const Status update = nova::DispatchFrame(runtime, token, {&app, Update, Submit});
        const Status end = nova::EndFrame(runtime, token, report);
        const draw::Receipt& rc = app.receipt;
        if (!Ok(update, "DispatchFrame") || !Ok(end, "EndFrame") || !Ok(rc.present, "Present") ||
            !Ok(rc.readback, "Readback") || !report.entered || !report.closed || !report.submitted ||
            report.token != token || rc.frame != token || rc.version != app.sprite.texture.version || !rc.completion) {
            return false;
        }
    }
    return true;
}

bool Stop(App& app, nova::RuntimeToken runtime) noexcept {
    bool ok = true;
    if (app.sprite.texture.serial) {
        ok = Ok(res::Release(*app.resources.store, app.sprite.texture).status, "Release texture");
    }
    if (app.sprite.batch.serial) {
        ok = Ok(res::Untrack(*app.resources.store, app.sprite.batch).status, "Untrack") && ok;
    }
    ok = Ok(nova::RequestStop(runtime), "RequestStop") && ok;
    // Keep the surface and service configurations alive until the GPU drains.
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < 30000) {
        const Status status = nova::Pump(runtime);
        if (status == Status::Pending) {
            Sleep(1);
            continue;
        }
        ok = Ok(status, "Drain") && ok;
        return Ok(nova::Release(runtime), "Release runtime") && !app.resources.store && !app.surface.display &&
               !app.ownsResources && ok;
    }
    fputs("Timed out waiting for resource cleanup\n", stderr);
    return false;
}

bool Capture(const App& app, const wchar_t* path) noexcept {
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL saved = WriteFile(file, app.pixels, sizeof(app.pixels), &written, nullptr);
    return CloseHandle(file) && saved && written == sizeof(app.pixels);
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 2) {
        fputs("Usage: nova_first_frame.exe [new-file.rgba]\n", stderr);
        return 2;
    }
    // This hidden Win32 window owns a real D3D12 swap chain without taking focus.
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Nova", WS_POPUP, 0, 0, kWidth, kHeight,
                                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        fprintf(stderr, "CreateWindowExW failed (%lu)\n", GetLastError());
        return 1;
    }
    App app{};
    app.surface = {window, kWidth, kHeight};
    const nova::RuntimeConfig config{&app, Lifecycle};
    nova::RuntimeToken runtime{};
    bool ok = Ok(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime), "CreateRuntime");
    if (ok) {
        ok = Ok(nova::Start(runtime), "Start") && app.resources.store && Prepare(app) && Run(app, runtime);
        ok = Stop(app, runtime) && ok;
    }
    if (!DestroyWindow(window) || !ok) {
        return 1;
    }
    if (argc == 2 && !Capture(app, argv[1])) {
        fputs("Cannot write the capture. Choose a new file in a writable directory.\n", stderr);
        return 1;
    }
    const draw::Receipt& rc = app.receipt;
    printf("frame=%llu adapter=%04x:%04x completion=%llu records=%u draws=%u width=%u height=%u "
           "present=ok readback=ok cleanup=ok\n",
           rc.frame.frameId, rc.adapterVendor, rc.adapterDevice, rc.completion, rc.records, rc.drawCalls, kWidth,
           kHeight);
    return 0;
}
