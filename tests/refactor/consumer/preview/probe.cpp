#include <nova/direct_preview.hpp>

#include <limits>
#include <stdio.h>
#include <string.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {
using namespace nova::preview;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 48;
constexpr uint32_t kSize = 4 * kWidth * kHeight;
static_assert(kMaxTextures == 3 && kMaxQuads == 65536 && kWhite == 0);

bool Check(bool condition, int line, const char* text) {
    if (!condition) {
        fprintf(stderr, "probe.cpp(%d): %s\n", line, text);
    }
    return condition;
}

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!Check((test), __LINE__, #test)) {                                                                         \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

// One fixed caller buffer reused for every revision. Poison it after every Stage.
struct Atlas {
    uint8_t bytes[64] = {};

    Image Fill(uint8_t tag) {
        memset(bytes, 0xff, sizeof(bytes));
        for (uint32_t y = 1; y <= 2; ++y) {
            for (uint32_t x = 1; x <= 2; ++x) {
                uint8_t* p = bytes + 4 * (4 * y + x);
                p[0] = tag;
                p[1] = static_cast<uint8_t>(x * 80);
                p[2] = static_cast<uint8_t>(y * 100);
            }
        }
        return {bytes, sizeof(bytes), 4, 4, 1, 1, 2, 2};
    }

    bool Upload(Display display, uint8_t tag, Texture& handle) {
        const Image image = Fill(tag);
        CHECK(Stage(display, image, handle) == Status::Ok && handle != kWhite);
        memset(bytes, 0, sizeof(bytes));
        return true;
    }
};

struct Output {
    uint8_t pixels[kSize + 1] = {};
    Pixels full{pixels, kSize};

    bool Save(const char* file) const {
        FILE* out = nullptr;
        CHECK(fopen_s(&out, file, "wbx") == 0);
        const bool ok = fwrite(pixels, 1, kSize, out) == kSize;
        CHECK(fclose(out) == 0 && ok);
        return true;
    }

    bool Submit(Display display, uint64_t frame, const Quad* list, uint32_t count, Status expected,
                const char* file = nullptr) {
        memset(pixels, 0x7d, sizeof(pixels));
        Pixels view = full;
        if (expected == Status::Unavailable) {
            view = {};
        } else if (expected == Status::Capacity) {
            --view.bytes;
        }
        Receipt receipt{};
        CHECK(Draw(display, frame, list, count, view, receipt) == Status::Ok);
        printf("frame %llu %llu %llu %llu %u %u %u %u %u %u\n", receipt.device, receipt.frame, receipt.epoch,
               receipt.completion, receipt.adapterVendor, receipt.adapterDevice, receipt.records, receipt.drawCalls,
               static_cast<uint32_t>(receipt.readback), static_cast<uint32_t>(receipt.present));
        CHECK(receipt.frame == frame && receipt.device == display && receipt.completion && receipt.epoch);
        CHECK(receipt.readback == expected && receipt.present == Status::Ok && receipt.records == count);
        CHECK(pixels[kSize] == 0x7d);
        if (file) {
            CHECK(expected == Status::Ok && Save(file));
        } else {
            for (const uint8_t value : pixels) {
                CHECK(value == 0x7d);
            }
        }
        return true;
    }

    bool Reject(Display display, uint64_t frame, const Quad* list, uint32_t count, Status expected, Pixels view) {
        Receipt receipt{7, 8, 9, 10, 11, 12, 13, 14, Status::Failed, Status::Busy};
        const Receipt prior = receipt;
        memset(pixels, 0xab, sizeof(pixels));
        const Status actual = Draw(display, frame, list, count, view, receipt);
        printf("reject %llu %u\n", frame, static_cast<uint32_t>(actual));
        CHECK(actual == expected && memcmp(&prior, &receipt, sizeof(receipt)) == 0);
        for (const uint8_t value : pixels) {
            CHECK(value == 0xab);
        }
        return true;
    }
};

bool Drain(Display display, uint32_t live, uint64_t accepted) {
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        Stats value{};
        CHECK(Query(display, value) == Status::Ok);
        CHECK(value.device == display && value.live == live && value.retired <= kMaxTextures - live);
        CHECK(value.textureBytes == 64ull * (live + value.retired));
        CHECK(value.lastSequence == accepted && value.submitted == accepted && value.presented == accepted);
        if (!value.retired) {
            printf("stats %llu %llu %llu %llu %llu %u %u\n", display, value.submitted, value.presented,
                   value.lastSequence, value.textureBytes, value.live, value.retired);
            return true;
        }
        CHECK(GetTickCount64() - start < 10000);
        Sleep(1);
    }
}

struct WrongThread {
    Display display;
    Texture texture;

    static DWORD WINAPI Test(void* user) {
        const auto& input = *static_cast<const WrongThread*>(user);
        Stats untouched{};
        untouched.device = 456;
        if (Query(input.display, untouched) != Status::Stale || untouched.device != 456 ||
            Release(input.display, input.texture) != Status::Stale || Close(input.display) != Status::Stale) {
            return 1;
        }
        return 0;
    }
};

bool CheckOwner(Display display, Texture handle) {
    WrongThread input{display, handle};
    const HANDLE worker = CreateThread(nullptr, 0, WrongThread::Test, &input, 0, nullptr);
    CHECK(worker != nullptr);
    const DWORD waited = WaitForSingleObject(worker, INFINITE);
    DWORD code = 1;
    const BOOL obtained = GetExitCodeThread(worker, &code);
    CHECK(CloseHandle(worker) && waited == WAIT_OBJECT_0 && obtained && code == 0);
    printf("wrong-thread rejected\n");
    return true;
}

bool BadImages(Display display, Texture live) {
    Atlas atlas{};
    const Image image = atlas.Fill(11);
    Texture output = live;
    CHECK(Stage(display, image, output) == Status::Invalid && output == live);
    output = 0;
    Image bad[] = {image, image, image, image, image, image, image, image};
    bad[0].rgba = nullptr;
    --bad[1].bytes;
    ++bad[2].bytes;
    bad[3].sliceWidth = 0;
    bad[4].x = UINT32_MAX;
    bad[5].sliceHeight = 4;
    bad[6].width = 0;
    bad[7].y = UINT32_MAX;
    for (const Image& item : bad) {
        CHECK(Stage(display, item, output) == Status::Invalid && output == 0);
    }
    CHECK(Release(display, kWhite) == Status::Invalid);
    printf("bad-images 9\n");
    return true;
}

bool First(Display display, Texture& survivor) {
    Atlas atlas{};
    Output out{};
    Texture old = 0;
    Texture next = 0;
    Texture third = 0;
    CHECK(Drain(display, 0, 0) && atlas.Upload(display, 32, old));
    CHECK(CheckOwner(display, old) && BadImages(display, old) && Drain(display, 1, 0));
    CHECK(atlas.Upload(display, 96, next) && atlas.Upload(display, 160, third));
    CHECK(old != next && old != third && next != third);
    CHECK(Stage(display, atlas.Fill(9), survivor) == Status::Capacity && survivor == 0);
    CHECK(Drain(display, 3, 0));

    // The white stripe hides both sides. A third generation overlays its middle.
    Quad list[] = {{old, 32, 0, 0, 0, 48, 0},
                   {next, 32, 0, 32, 0, 48, 0},
                   {kWhite, 8, 0, 28, 0, 48, 0, 0x112233ff},
                   {third, 16, 0, 24, 0, 16, 16}};
    CHECK(out.Reject(display, 0, list, 2, Status::Invalid, out.full));
    CHECK(out.Reject(display, 1, nullptr, 1, Status::Invalid, out.full));
    CHECK(out.Reject(display, 1, list, 2, Status::Invalid, {nullptr, kSize}));
    Quad nan = list[1];
    nan.m00 = std::numeric_limits<float>::quiet_NaN();
    CHECK(out.Reject(display, 1, &nan, 1, Status::Invalid, out.full));
    static const Quad excessive[kMaxQuads + 1]{};
    CHECK(out.Reject(display, 1, excessive, kMaxQuads + 1, Status::Capacity, out.full));
    CHECK(Drain(display, 3, 0));
    CHECK(out.Submit(display, 1, list, 2, Status::Ok, "pair.rgba"));
    CHECK(out.Reject(display, 1, list, 4, Status::Stale, out.full));
    CHECK(out.Submit(display, 2, list, 4, Status::Ok, "overlay.rgba"));
    CHECK(out.Submit(display, 3, list, 4, Status::Unavailable));
    CHECK(out.Submit(display, 4, list, 4, Status::Capacity));
    CHECK(out.Reject(display, 3, list, 4, Status::Stale, out.full));
    CHECK(out.Reject(display, 4, list, 4, Status::Stale, out.full));

    CHECK(Release(display, next) == Status::Ok && Release(display, next) == Status::Stale);
    CHECK(out.Reject(display, 5, list, 4, Status::Stale, out.full));
    CHECK(Drain(display, 2, 4));
    CHECK(atlas.Upload(display, 224, survivor));
    CHECK(survivor != next && survivor != old && survivor != third);
    CHECK(out.Reject(display, 5, list, 4, Status::Stale, out.full));
    list[1].texture = survivor;
    CHECK(out.Submit(display, 5, list, 2, Status::Ok, "reused.rgba"));
    CHECK(Release(display, old) == Status::Ok && Release(display, third) == Status::Ok);
    CHECK(Drain(display, 1, 5));
    printf("handles %llu %llu %llu %llu\n", old, next, third, survivor);
    // Close owns the outstanding image. Its handle must never alias the next session.
    return true;
}

bool Reopen(Display display, Texture stale) {
    Atlas atlas{};
    Output out{};
    Texture current = 0;
    CHECK(Drain(display, 0, 0));
    CHECK(atlas.Upload(display, 96, current) && stale != current);
    CHECK(Release(display, stale) == Status::Stale);
    Quad list[] = {{current, 32, 0, 0, 0, 48, 0}, {stale, 32, 0, 32, 0, 48, 0}};
    CHECK(out.Reject(display, 1, list, 2, Status::Stale, out.full));
    list[1].texture = current;
    CHECK(out.Submit(display, 1, list, 2, Status::Ok, "reopened.rgba"));
    CHECK(Release(display, current) == Status::Ok && Drain(display, 0, 1));
    printf("fresh %llu\n", current);
    return true;
}

bool Shutdown(Display display) {
    Status status = Close(display);
    if (status == Status::Busy) {
        status = Close(display);
    }
    CHECK(status == Status::Ok);
    Stats value{};
    value.device = 456;
    CHECK(Query(display, value) == Status::Stale && value.device == 456);
    CHECK(Close(display) == Status::Stale);
    printf("closed %llu\n", display);
    return true;
}

bool Run(HWND window) {
    Display display = 0;
    CHECK(Open(nullptr, kWidth, kHeight, display) == Status::Invalid && !display);
    CHECK(Open(window, kWidth, kHeight, display) == Status::Ok && display);
    Texture stale = 0;
    const bool first = First(display, stale);
    CHECK(Shutdown(display) && first);
    Display fresh = 0;
    CHECK(Open(window, kWidth, kHeight, fresh) == Status::Ok && fresh && fresh != display);
    Stats previous{};
    const bool second = Query(display, previous) == Status::Stale && Reopen(fresh, stale);
    CHECK(Shutdown(fresh) && second);
    return true;
}
} // namespace

int main() {
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Preview probe", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        return 2;
    }
    const bool ok = Run(window);
    return DestroyWindow(window) && ok ? 0 : 1;
}
