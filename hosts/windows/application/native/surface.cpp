#include "surface.hpp"

namespace surface {
static_assert(sizeof(void*) == 8 && sizeof(float) == 4 && sizeof(NovaSurfaceReceipt) == 64);
static_assert(alignof(NovaSurfaceReceipt) == 8 && offsetof(NovaSurfaceReceipt, vendor) == 32 &&
              offsetof(NovaSurfaceReceipt, presented) == 56);

Owner owner{};
static SRWLOCK gate = SRWLOCK_INIT;

Call::Call() noexcept : entered(TryAcquireSRWLockExclusive(&gate) != FALSE) {}

Call::~Call() {
    if (entered) {
        ReleaseSRWLockExclusive(&gate);
    }
}

uint32_t Call::Check() const noexcept {
    if (!entered || !owner.ready) {
        return Error(Step::State, entered ? Code::Conflict : Code::Reentrant);
    }
    return owner.thread == GetCurrentThreadId() ? 0 : Error(Step::State, Code::WrongThread);
}

static bool Decode(const char* text, Digest& digest) noexcept {
    if (!text) {
        return false;
    }
    for (uint8_t& byte : digest.bytes) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < 2; ++i) {
            const char c = *text++;
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value += c - '0';
            } else if (c >= 'a' && c <= 'f') {
                value += c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                value += c - 'A' + 10;
            } else {
                return false;
            }
        }
        byte = static_cast<uint8_t>(value);
    }
    return *text == 0;
}

static bool Absolute(const wchar_t* path) noexcept {
    return path && path[0] && path[1] &&
           ((path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
            (path[0] == L'\\' && path[1] == L'\\'));
}

static uint32_t Close() noexcept {
    owner.ready = false;
    const uint32_t status = Stop();
    if (!status) {
        owner = {};
    }
    return status;
}
} // namespace surface

extern "C" uint32_t __cdecl LiveOpen(void* window, uint32_t width, uint32_t height, const wchar_t* directory,
                                     const char* compatibilityHex, const char* deliveryHex, uint64_t firstGuid) noexcept {
    using namespace surface;
    Call call;
    if (!call.entered || owner.thread) {
        return Error(Step::State, call.entered ? Code::Conflict : Code::Reentrant);
    }
    Digest compatibility;
    Digest delivery;
    const auto hwnd = static_cast<HWND>(window);
    if (!hwnd || !width || !height || uint64_t{width} * height > UINT32_MAX / 4 ||
        !firstGuid || firstGuid > UINT64_MAX - (kSlots - 1) || !Absolute(directory) ||
        !Decode(compatibilityHex, compatibility) || !Decode(deliveryHex, delivery)) {
        return Error(Step::Input);
    }
    if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) {
        return Error(Step::State, Code::WrongThread);
    }
    owner = {GetCurrentThreadId(), hwnd, width, height};
    const uint32_t result = Start(directory, compatibility, delivery, firstGuid);
    if (result) {
        const uint32_t cleanup = Close();
        return cleanup ? cleanup : result;
    }
    owner.ready = true;
    return 0;
}

extern "C" uint32_t __cdecl ViewDraw(const uint32_t* rows, uint32_t count, uint8_t* rgba, uint64_t bytes,
                                     NovaSurfaceReceipt* receipt) noexcept {
    using namespace surface;
    if (!receipt) {
        return Error(Step::Input);
    }
    *receipt = {};
    Call call;
    if (const uint32_t status = call.Check()) {
        return status;
    }
    if (!rows || !count || count > kSprites || !rgba || bytes / 4 < uint64_t{owner.width} * owner.height) {
        return Error(Step::Input);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t* row = rows + i * kWords;
        if (row[8] >= kSlots) {
            return Error(Step::Input);
        }
        for (uint32_t j = 0; j < 6; ++j) {
            if ((row[j] & 0x7f800000u) == 0x7f800000u) {
                return Error(Step::Input);
            }
        }
    }
    const uint32_t status = Draw(rows, count, rgba, bytes, *receipt);
    if (status) {
        return status;
    }
    if (!receipt->submitted || !receipt->device || !receipt->epoch || !receipt->completion ||
        receipt->records != count || !receipt->drawCalls || !receipt->readback || !receipt->presented) {
        return Error(Step::Receipt, Code::Failed);
    }
    return 0;
}

// Blit only to the separate visible client owned by this thread. The managed
// viewport already chose one source texel per destination pixel.
extern "C" uint32_t __cdecl ViewBlit(void* window, int32_t width, int32_t height, const uint8_t* bgra,
                                     int32_t bytes) noexcept {
    using namespace surface;
    Call call;
    if (const uint32_t status = call.Check()) {
        return status;
    }
    const auto hwnd = static_cast<HWND>(window);
    if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) != owner.thread) {
        return Error(Step::State, Code::WrongThread);
    }
    RECT area{};
    if (hwnd == owner.window || !bgra || width <= 0 || height <= 0 || width > INT16_MAX || height > INT16_MAX ||
        int64_t{width} * height * 4 != bytes || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
        !GetClientRect(hwnd, &area) || area.right != width || area.bottom != height) {
        return Error(Step::Input);
    }
    HDC dc = GetDC(hwnd);
    if (!dc) {
        return Error(Step::Present, Code::Unavailable);
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    const DWORD w = static_cast<DWORD>(width);
    const DWORD h = static_cast<DWORD>(height);
    const int copied = SetDIBitsToDevice(dc, 0, 0, w, h, 0, 0, 0, h, bgra, &info, DIB_RGB_COLORS);
    const bool flushed = GdiFlush() != FALSE;
    const bool released = ReleaseDC(hwnd, dc) != 0;
    return copied == height && flushed && released ? 0 : Error(Step::Present, Code::Failed);
}

extern "C" uint32_t __cdecl ViewClose() noexcept {
    using namespace surface;
    Call call;
    if (!call.entered || (owner.thread && owner.thread != GetCurrentThreadId())) {
        return Error(Step::State, call.entered ? Code::WrongThread : Code::Reentrant);
    }
    return owner.thread ? Close() : 0;
}
