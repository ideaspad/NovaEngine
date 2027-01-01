#pragma once

#include "surface.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string.h>

namespace surface {
constexpr uint32_t kSlots = 16;
constexpr uint32_t kSprites = 128;
constexpr uint32_t kWords = 10;

enum class Step : uint32_t {
    Input = 1, State, Files, Create, Start, Mount, Enable, Display, Track, Acquire,
    Pump, Begin, Dispatch, Submit, End, Readback, Present, Receipt,
    ReleaseTexture, Untrack, Stop, Drain, ReleaseRuntime, Cleanup, Images = 27, Retire
};

// The low two digits use the public Runtime status values even in the
// preview DLL, which never links the runtime directly.
enum class Code : uint32_t {
    Ok = 0, Pending = 1, Unavailable = 3, Invalid = 4, Stale = 5, Capacity = 6, Conflict = 7,
    Failed = 9, WrongThread = 11, Reentrant = 12
};

template <typename T = Code>
constexpr uint32_t Error(Step step, T status = Code::Invalid) noexcept {
    return static_cast<uint32_t>(step) * 100 + static_cast<uint32_t>(status);
}

struct Owner {
    DWORD thread = 0;
    HWND window = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool ready = false;
};
extern Owner owner;

// Window messages may reenter while presenting. Never wait for that same
// thread to leave a native call.
class Call {
public:
    Call() noexcept;
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;
    ~Call();
    [[nodiscard]] uint32_t Check() const noexcept;
    const bool entered;
};

struct Digest {
    uint8_t bytes[32]{};
};

[[nodiscard]] uint32_t Start(const wchar_t* directory, const Digest& compatibility, const Digest& delivery,
                             uint64_t firstGuid) noexcept;
[[nodiscard]] uint32_t Draw(const uint32_t* words, uint32_t count, uint8_t* rgba, uint64_t bytes,
                            NovaSurfaceReceipt& receipt) noexcept;
[[nodiscard]] uint32_t Stop() noexcept;

inline float ReadFloat(uint32_t word) noexcept {
    float value;
    memcpy(&value, &word, sizeof(value));
    return value;
}

// Caller validated the rows, including slot indices, before touching the
// runtime. The two backends consume the same pixel-space transforms.
template <typename Sprite>
void Apply(Sprite& sprite, const uint32_t* row) noexcept {
    sprite.m00 = ReadFloat(row[0]);
    sprite.m01 = ReadFloat(row[1]);
    sprite.m02 = ReadFloat(row[2]);
    sprite.m10 = ReadFloat(row[3]);
    sprite.m11 = ReadFloat(row[4]);
    sprite.m12 = ReadFloat(row[5]);
    sprite.rgba = row[6];
}
} // namespace surface
