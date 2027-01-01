#include <nova/direct_preview.hpp>

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
using namespace nova::preview;

static_assert(kMaxTextures == 3 && kMaxTextureCapacity == 32 && kWhite == 0);
static_assert(sizeof(Quad) == 40 && sizeof(Image) == 40 && sizeof(Receipt) == 56 && sizeof(Stats) == 48);
constexpr uint32_t kWidth = 4 * (kMaxTextureCapacity + 1);
constexpr uint32_t kHeight = 8;

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            fprintf(stderr, "capacity.cpp(%d): %s\n", __LINE__, #test);                                                \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

bool Contract() {
    Display display = 0;
    CHECK(Open(nullptr, kWidth, kHeight, display) == Status::Invalid && !display);
    CHECK(OpenWithCapacity(nullptr, kWidth, kHeight, 32, display) == Status::Invalid && !display);
    Texture texture = 0;
    CHECK(Stage(display, {}, texture) == Status::Stale && !texture);
    Stats stats{123};
    CHECK(Query(display, stats) == Status::Stale && stats.device == 123);
    CHECK(Close(display) == Status::Stale);
    puts("contract ok (no window)");
    return true;
}

bool CheckStats(Display display, uint32_t live, uint64_t frame) {
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        Stats stats{};
        CHECK(Query(display, stats) == Status::Ok);
        CHECK(stats.device == display && stats.live == live);
        CHECK(stats.textureBytes == 4ull * (stats.live + stats.retired));
        CHECK(stats.lastSequence == frame && stats.presented == frame && stats.submitted == frame);
        if (!stats.retired) {
            return true;
        }
        CHECK(GetTickCount64() - start < 10000);
        Sleep(1);
    }
}

Status Upload(Display display, uint8_t tag, Texture& texture) {
    const uint8_t pixel[4]{tag, 80, 120, 255};
    return Stage(display, {pixel, sizeof(pixel), 1, 1, 0, 0, 1, 1}, texture);
}

bool Render(Display display, uint32_t capacity, uint64_t frame, const Quad* rows) {
    uint8_t pixels[4 * kWidth * kHeight]{};
    Receipt receipt{};
    CHECK(Draw(display, frame, rows, capacity + 1, {pixels, sizeof(pixels)}, receipt) == Status::Ok);
    CHECK(receipt.device == display && receipt.frame == frame && receipt.completion && receipt.epoch);
    CHECK(receipt.readback == Status::Ok && receipt.present == Status::Ok);
    CHECK(receipt.records == capacity + 1 && receipt.drawCalls == capacity + 1);
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint32_t column = x / 4;
            const uint8_t* p = pixels + (y * kWidth + x) * 4;
            if (column < capacity) {
                const uint32_t tag = frame == 2 && column + 1 == capacity ? 211 : column + 1;
                CHECK(p[0] == tag && p[1] == 80 && p[2] == 120 && p[3] == 255);
            } else {
                CHECK(p[0] == 36 && p[1] == 72 && p[2] == 108 && p[3] == 255);
            }
        }
    }
    printf("capacity=%u device=%llu frame=%llu vendor=%u adapter=%u draws=%u pixels=%u\n", capacity, display, frame,
           receipt.adapterVendor, receipt.adapterDevice, receipt.drawCalls, kWidth * kHeight);
    return true;
}

bool Exercise(Display display, uint32_t capacity) {
    CHECK(CheckStats(display, 0, 0));
    Quad rows[kMaxTextureCapacity + 1]{};
    for (uint32_t i = 0; i < capacity; ++i) {
        Texture texture = 0;
        CHECK(Upload(display, static_cast<uint8_t>(i + 1), texture) == Status::Ok && texture != kWhite);
        rows[i] = {texture, 4, 0, static_cast<float>(i * 4), 0, kHeight, 0};
    }
    // A full display still has its independent white brush.
    rows[capacity] = {kWhite, static_cast<float>(kWidth - 4 * capacity), 0, static_cast<float>(4 * capacity),
                      0,      kHeight,                                  0, 0x24486cff};
    Texture extra = 0;
    CHECK(Upload(display, 209, extra) == Status::Capacity && !extra);
    CHECK(CheckStats(display, capacity, 0) && Render(display, capacity, 1, rows));
    const Texture last = rows[capacity - 1].texture;
    CHECK(Release(display, last) == Status::Ok && Release(display, last) == Status::Stale);
    CHECK(CheckStats(display, capacity - 1, 1));
    CHECK(Upload(display, 211, extra) == Status::Ok && extra && extra != last);
    Receipt unchanged{123};
    CHECK(Draw(display, 2, rows, capacity + 1, {}, unchanged) == Status::Stale && unchanged.frame == 123);
    CHECK(CheckStats(display, capacity, 1));
    rows[capacity - 1].texture = extra;
    CHECK(Render(display, capacity, 2, rows));
    for (uint32_t i = 0; i < capacity; ++i) {
        CHECK(Release(display, rows[i].texture) == Status::Ok);
    }
    return CheckStats(display, 0, 2);
}

bool Device(HWND window) {
    const uint32_t invalid[]{0, kMaxTextureCapacity + 1, UINT32_MAX};
    Display display = 0;
    for (uint32_t capacity : invalid) {
        CHECK(OpenWithCapacity(window, kWidth, kHeight, capacity, display) == Status::Invalid && !display);
    }
    const uint32_t sizes[]{kMaxTextures, 1, 16, kMaxTextureCapacity, kMaxTextures};
    for (uint32_t capacity : sizes) {
        display = 0;
        const Status status = capacity == kMaxTextures
                                  ? Open(window, kWidth, kHeight, display)
                                  : OpenWithCapacity(window, kWidth, kHeight, capacity, display);
        CHECK(status == Status::Ok && display);
        const bool ok = Exercise(display, capacity);
        Status closed = Close(display);
        if (closed == Status::Busy) {
            closed = Close(display);
        }
        CHECK(closed == Status::Ok && ok);
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (!Contract()) {
        return 1;
    }
    if (argc == 1) {
        return 0;
    }
    if (argc != 2 || strcmp(argv[1], "--device") != 0) {
        return 2;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Preview capacity", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        return 3;
    }
    const bool ok = Device(window);
    return DestroyWindow(window) && ok ? 0 : 1;
}
