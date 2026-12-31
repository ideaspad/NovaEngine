#include <nova/direct.hpp>

#include "assets.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <string.h>

nova::Status OpenExtension(void* extension) noexcept;

namespace {
namespace draw = nova::direct;
namespace res = nova::resources;
using nova::Status;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 48;
constexpr uint32_t kX = 7;
constexpr uint32_t kY = 13;
constexpr uint32_t kScale = 12;
static_assert(kX + fixture::kWidth * kScale < kWidth && kY + fixture::kHeight * kScale < kHeight);

bool Check(bool ok, int line, const char* expression) noexcept {
    if (!ok) {
        fprintf(stderr, "direct_sprite failure at line %d (%s)\n", line, expression);
    }
    return ok;
}
#define CHECK(...) Check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

struct Host {
    res::ServiceConfig service{};
    bool owns = false;
    draw::Config config{};
    draw::Sprite sprite{};
    draw::Receipt receipt{};
    nova::FrameToken frame{};
    uint32_t games = 0;
    uint32_t submits = 0;
    uint8_t pixels[kWidth * kHeight * 4]{};
    LONGLONG frameTicks = 0;
    LONGLONG ticksPerSecond = 0;
};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& host = *static_cast<Host*>(context);
    if (!host.owns && stage != nova::Stage::Start) {
        return Status::Ok;
    }
    return res::ResourceService(&host.service, runtime, stage, host.owns);
}

Status Game(void* context, const nova::FrameView& view) noexcept {
    auto& host = *static_cast<Host*>(context);
    ++host.games;
    return host.frame == view.token ? Status::Ok : Status::Stale;
}

Status Submit(void* context, nova::FrameToken frame) noexcept {
    auto& h = *static_cast<Host*>(context);
    ++h.submits;
    auto& display = *h.config.display;
    const draw::Pixels pixels{h.pixels, sizeof(h.pixels)};
    draw::Receipt untouched{};
    untouched.completion = 91;
    const draw::Pixels shortBuffer{h.pixels, sizeof(h.pixels) - 1};
    auto invalid = h.sprite;
    ++invalid.batch.serial;
    if (!CHECK(draw::Draw(display, frame, &h.sprite, 1, shortBuffer, untouched) == Status::Capacity) ||
        !CHECK(draw::Draw(display, frame, &invalid, 1, pixels, untouched) == Status::Stale) ||
        !CHECK(untouched.completion == 91 && untouched.records == 0)) {
        return Status::Failed;
    }
    const Status status = draw::Draw(display, frame, &h.sprite, 1, pixels, h.receipt);
    if (status != Status::Ok) {
        fprintf(stderr, "Direct submission failed %u\n", static_cast<unsigned>(status));
        return status;
    }
    if (!CHECK(draw::Draw(display, frame, &h.sprite, 1, pixels, untouched) == Status::Conflict) ||
        !CHECK(untouched.completion == 91 && untouched.records == 0)) {
        return Status::Failed;
    }
    return Status::Ok;
}

bool Match(const Host& h) noexcept {
    constexpr uint8_t kClear[]{0, 0, 0, 255};
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint8_t* expected = kClear;
            if (x >= kX && x < kX + fixture::kWidth * kScale && y >= kY && y < kY + fixture::kHeight * kScale) {
                const uint32_t texel = ((y - kY) / kScale) * fixture::kWidth + (x - kX) / kScale;
                expected = fixture::kRgba + texel * 4;
            }
            const auto* actual = h.pixels + (y * kWidth + x) * 4;
            if (memcmp(expected, actual, 4)) {
                fprintf(stderr, "pixel (%u,%u) read %u %u %u %u\n", x, y, actual[0], actual[1], actual[2], actual[3]);
                return false;
            }
        }
    }
    return true;
}

bool Render(Host& h, nova::RuntimeToken runtime, const fixture::Assets& assets) noexcept {
    res::MountInfo mount{};
    auto& store = *h.service.store;
    auto& sprite = h.sprite;
    if (!CHECK(res::Mount(store, assets.input, mount).status == Status::Ok && mount.entries == 1) ||
        !CHECK(res::EnableChanges(store).status == Status::Ok) ||
        !CHECK(draw::Open(store, h.config) == Status::Ok && h.config.display) ||
        !CHECK(draw::Open(store, h.config) == Status::Conflict) ||
        !CHECK(res::Track(store, {assets.key}, sprite.batch).status == Status::Ok) ||
        !CHECK(res::AcquireBatch(store, sprite.batch, sprite.texture).status == Status::Ok) ||
        !CHECK(nova::Pump(runtime) == Status::Ok)) {
        return false;
    }
    sprite.m00 = static_cast<float>(fixture::kWidth * kScale);
    sprite.m11 = static_cast<float>(fixture::kHeight * kScale);
    sprite.m02 = static_cast<float>(kX);
    sprite.m12 = static_cast<float>(kY);
    LARGE_INTEGER rate{}, start{}, end{};
    if (!CHECK(QueryPerformanceFrequency(&rate) && rate.QuadPart > 0 && QueryPerformanceCounter(&start)) ||
        !CHECK(nova::BeginFrame(runtime, {1}, h.frame) == Status::Ok)) {
        return false;
    }
    const auto dispatched = nova::DispatchFrame(runtime, h.frame, {&h, Game, Submit});
    nova::FrameReport report{};
    const auto finished = nova::EndFrame(runtime, h.frame, report);
    if (!CHECK(QueryPerformanceCounter(&end) && end.QuadPart >= start.QuadPart)) {
        return false;
    }
    h.frameTicks = end.QuadPart - start.QuadPart;
    h.ticksPerSecond = rate.QuadPart;
    const auto& result = h.receipt;
    return CHECK(dispatched == Status::Ok && finished == Status::Ok && report.firstError == Status::Ok) &&
           CHECK(report.entered && report.closed && report.submitted && report.token == h.frame) &&
           CHECK(h.games == 1 && h.submits == 1 && result.frame == h.frame && result.version == mount.version) &&
           CHECK(result.adapterVendor && result.adapterDevice && result.device && result.epoch && result.completion) &&
           CHECK(result.records == 1 && result.drawCalls == 1) &&
           CHECK(result.readback == Status::Ok && result.present == Status::Ok) && Match(h);
}

bool Stop(Host& host, nova::RuntimeToken runtime) noexcept {
    bool ok = true;
    if (host.sprite.texture.serial) {
        ok = CHECK(res::Release(*host.service.store, host.sprite.texture).status == Status::Ok);
    }
    if (host.sprite.batch.serial) {
        ok = CHECK(res::Untrack(*host.service.store, host.sprite.batch).status == Status::Ok) && ok;
    }
    ok = CHECK(nova::RequestStop(runtime) == Status::Ok) && ok;
    const ULONGLONG start = GetTickCount64();
    do {
        const auto status = nova::Pump(runtime);
        if (status == Status::Pending) {
            Sleep(1);
            continue;
        }
        nova::RuntimeInfo info{};
        const auto queried = nova::QueryRuntime(runtime, info);
        const auto released = nova::Release(runtime);
        return CHECK(status == Status::Ok && queried == Status::Ok && info.state == nova::RuntimeState::Stopped) &&
               CHECK(!host.service.store && !host.config.display && !host.owns) &&
               CHECK(released == Status::Ok && nova::QueryRuntime(runtime, info) == Status::Stale) && ok;
    } while (GetTickCount64() - start < 30000);
    fprintf(stderr, "Resource drain timed out\n");
    return false;
}

bool Run(HWND window, char** args) noexcept {
    fixture::Assets assets;
    Host host{};
    host.config = {window, kWidth, kHeight};
    const nova::RuntimeConfig config{&host, Lifecycle};
    nova::RuntimeToken runtime{};
    if (!CHECK(OpenExtension(nullptr) == Status::Ok && assets.Open(args[1], args[2], args[3])) ||
        !CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok)) {
        return false;
    }
    const bool rendered =
        CHECK(nova::Start(runtime) == Status::Ok && host.service.store) && Render(host, runtime, assets);
    if (!Stop(host, runtime) || !rendered || !CHECK(assets.Released())) {
        return false;
    }
    FILE* image = nullptr;
    if (!CHECK(fopen_s(&image, args[4], "wb") == 0 && image)) {
        return false;
    }
    const auto written = fwrite(host.pixels, 1, sizeof(host.pixels), image);
    if (!CHECK(fclose(image) == 0 && written == sizeof(host.pixels))) {
        return false;
    }
    const auto& rc = host.receipt;
    printf("adapter=%04x:%04x frame=%llu epoch=%llu completion=%llu records=%u draws=%u pixels=%u "
           "frameTicks=%lld ticksPerSecond=%lld\n",
           rc.adapterVendor, rc.adapterDevice, host.frame.frameId, rc.epoch, rc.completion, rc.records, rc.drawCalls,
           kWidth * kHeight, host.frameTicks, host.ticksPerSecond);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        return 2;
    }
    // A hidden Win32 window gives D3D12 a real swap chain without stealing focus.
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Direct sprite", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!CHECK(window != nullptr)) {
        return 1;
    }
    const bool ok = Run(window, argv);
    if (!CHECK(DestroyWindow(window))) {
        return 1;
    }
    if (!ok) {
        return 1;
    }
    puts("direct_sprite=ok capacity=refused invalidBatch=refused replay=refused readback=ok present=ok cleanup=ok");
    return 0;
}
