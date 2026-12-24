#pragma once
#include "ai_probe.hpp"

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <stddef.h>
#include <stdint.h>

namespace nova::probe::detail {
static_assert(kMaxBytes > 0u && kMaxBytes < SIZE_MAX, "kMaxBytes must fit in size_t with NUL room");
static_assert(kMaxCaptureDimension > 0u && kMaxCaptureDimension <= 16384u,
              "kMaxCaptureDimension out of safe RGBA8 bounds");

enum class RangeStatus : uint8_t {
    Ok = 0,
    InvalidOffset = 1,
    OutOfCapacity = 2,
};

[[nodiscard]] inline constexpr Error Fail(ErrorCode code, StringView message) noexcept {
    return {code, StringView("Probe", 5u), message};
}

// Overflow-safe byte-range validation (CPP_STYLE §4).
[[nodiscard]] inline constexpr RangeStatus CheckRange(size_t capacity, size_t offset, size_t count) noexcept {
    if (offset > capacity) {
        return RangeStatus::InvalidOffset;
    }
    if (count > capacity - offset) {
        return RangeStatus::OutOfCapacity;
    }
    return RangeStatus::Ok;
}

[[nodiscard]] inline constexpr bool CheckedAdd(size_t a, size_t b, size_t& out) noexcept {
    out = 0u;
    if (b > SIZE_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline constexpr bool CheckedMul(size_t a, size_t b, size_t& out) noexcept {
    out = 0u;
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] inline constexpr bool CheckedRgbaByteSize(unsigned width, unsigned height, size_t& outBytes) noexcept {
    outBytes = 0u;
    if (width == 0u || height == 0u || width > kMaxCaptureDimension || height > kMaxCaptureDimension) {
        return false;
    }
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixels > UINT64_MAX / 4ull) {
        return false;
    }
    const uint64_t bytes = pixels * 4ull;
    if (bytes > static_cast<uint64_t>(SIZE_MAX)) {
        return false;
    }
    outBytes = static_cast<size_t>(bytes);
    return true;
}

[[nodiscard]] inline constexpr bool HasEmbeddedNul(StringView text) noexcept {
    if (text.Size() == 0u) {
        return false;
    }
    if (text.Data() == nullptr) {
        return true;
    }
    for (size_t i = 0u; i < text.Size(); ++i) {
        if (text[i] == '\0') {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline constexpr bool BoundedStrLen(const char* buffer, size_t capacity, size_t& outLen) noexcept {
    outLen = 0u;
    if (buffer == nullptr || capacity == 0u) {
        return false;
    }
    for (size_t i = 0u; i < capacity; ++i) {
        if (buffer[i] == '\0') {
            outLen = i;
            return true;
        }
    }
    return false;
}

// Fail-closed bounded copy with NUL termination. Refuses silent truncation and
// (by default) embedded NUL bytes; always NUL-terminates dst when dstCap > 0.
[[nodiscard]] inline constexpr bool CopyBoundedNul(char* dst, size_t dstCap, StringView src, size_t& outWritten,
                                                   bool rejectEmbeddedNul = true) noexcept {
    outWritten = 0u;
    if (dst == nullptr || dstCap == 0u) {
        return false;
    }
    dst[0] = '\0';
    if (src.Size() > 0u && src.Data() == nullptr) {
        return false;
    }
    if (src.Size() >= dstCap) {
        return false;
    }
    if (rejectEmbeddedNul && HasEmbeddedNul(src)) {
        return false;
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        dst[i] = src[i];
    }
    dst[src.Size()] = '\0';
    outWritten = src.Size();
    return true;
}

inline constexpr char kDefault[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 1
    write_field(host, 7, score)
    return score
}
)";
static_assert(sizeof(kDefault) - 1u <= kMaxBytes, "kDefault exceeds kMaxBytes");

struct Patch {
    uint64_t id = 0, digest = 0;
    bool script = false;
    int delta = 1, left = 2;
    bool bindScore = true;
    char source[kMaxBytes + 1]{};
};

// Copies a non-empty, NUL-free script patch source into Patch::source atomically.
[[nodiscard]] inline constexpr bool CopyPatchSource(Patch& patch, StringView src) noexcept {
    if (src.IsEmpty() || src.Size() > kMaxBytes || src.Data() == nullptr || HasEmbeddedNul(src)) {
        return false;
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        patch.source[i] = src[i];
    }
    for (size_t i = src.Size(); i < sizeof(patch.source); ++i) {
        patch.source[i] = '\0';
    }
    patch.script = true;
    return true;
}

// Returns a bounded view of Patch::source, rejecting unterminated buffers.
[[nodiscard]] inline constexpr bool PatchSourceView(const Patch& patch, StringView& outView) noexcept {
    outView = StringView{};
    size_t len = 0u;
    if (!BoundedStrLen(patch.source, sizeof(patch.source), len)) {
        return false;
    }
    outView = StringView(patch.source, len);
    return true;
}

static_assert(CheckRange(8u, 2u, 6u) == RangeStatus::Ok);
static_assert(CheckRange(8u, 8u, 0u) == RangeStatus::Ok);
static_assert(CheckRange(8u, 9u, 0u) == RangeStatus::InvalidOffset);
static_assert(CheckRange(8u, 7u, 2u) == RangeStatus::OutOfCapacity);
static_assert(CheckRange(8u, 1u, SIZE_MAX) == RangeStatus::OutOfCapacity);
static_assert(!HasEmbeddedNul(StringView("abc", 3u)));
static_assert(HasEmbeddedNul(StringView("a\0b", 3u)));

[[nodiscard]] script::ScriptAsset Asset(script::IScriptLanguage&, StringView);
[[nodiscard]] script::IScriptLanguage& Rules();
[[nodiscard]] CompileCheckReport Validate(Span<const FileUpdate>, Patch&, script::IScriptLanguage&, WorldKey);
[[nodiscard]] Result<Array<uint8_t>> Png(AllocatorContext, const Pixels&);
} // namespace nova::probe::detail
#endif // !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
