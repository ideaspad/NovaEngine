#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "commands/command_encoder.hpp"
#include "device/device.hpp"
#include "device/device_base.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/barrier_compiler.hpp"
#include "text/string_view.hpp"

namespace nova::rhi::conformance {

inline constexpr u32 kWidth = 64;
inline constexpr u32 kHeight = 64;
inline constexpr u32 kPixelCount = kWidth * kHeight;
inline constexpr u32 kImageBytes = kPixelCount * 4u;

static_assert(kWidth > 0u && kHeight > 0u, "Conformance image dimensions must be positive");
static_assert((kWidth % 2u) == 0u && (kHeight % 2u) == 0u, "Conformance image dimensions must be even");
static_assert(kWidth <= UINT32_MAX / kHeight, "Conformance pixel count must not overflow u32");
static_assert(kPixelCount <= UINT32_MAX / 4u, "Conformance byte size must not overflow u32");
static_assert(kImageBytes == kPixelCount * 4u, "Conformance RGBA8 byte size mismatch");

// Pre-registered golden policy for batchId m2-rhi-conformance-20261215-v1.
// Must match golden_manifest.json and verify.py PINNED_BATCHES.
inline constexpr u32 kSceneAMaxChannelDiff = 2;
inline constexpr u32 kSceneAMaxDiffPixels = 32;
inline constexpr u32 kSceneBMaxChannelDiff = 2;
inline constexpr u32 kSceneBMaxDiffPixels = 32;
inline constexpr u32 kSceneCMaxChannelDiff = 3;
inline constexpr u32 kSceneCMaxDiffPixels = 512;
inline constexpr u32 kRecoveryMaxChannelDiff = 2;
inline constexpr u32 kRecoveryMaxDiffPixels = 32;

[[nodiscard]] constexpr bool IsPowerOfTwo(size_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool IsAligned(size_t value, size_t alignment) noexcept {
    return IsPowerOfTwo(alignment) && (value & (alignment - 1u)) == 0u;
}

[[nodiscard]] inline bool IsPointerAligned(const void* ptr, size_t alignment) noexcept {
    return ptr != nullptr && IsPowerOfTwo(alignment) &&
           (reinterpret_cast<uintptr_t>(ptr) & (alignment - 1u)) == 0u;
}

[[nodiscard]] constexpr bool AlignUpChecked(size_t value, size_t alignment, size_t& outAligned) noexcept {
    outAligned = 0u;
    if (!IsPowerOfTwo(alignment)) {
        return false;
    }
    const size_t mask = alignment - 1u;
    if (value > SIZE_MAX - mask) {
        return false;
    }
    outAligned = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulSize(size_t a, size_t b, size_t& outProduct) noexcept {
    outProduct = 0u;
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    outProduct = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedSubrange(size_t totalSize, size_t offset, size_t count) noexcept {
    if (offset > totalSize) {
        return false;
    }
    return count <= totalSize - offset;
}

[[nodiscard]] constexpr bool CheckedRgbaImageBytes(u32 width, u32 height, size_t& outBytes) noexcept {
    outBytes = 0u;
    if (width == 0u || height == 0u) {
        return false;
    }
    size_t pixels = 0u;
    if (!CheckedMulSize(static_cast<size_t>(width), static_cast<size_t>(height), pixels)) {
        return false;
    }
    return CheckedMulSize(pixels, 4u, outBytes);
}

[[nodiscard]] constexpr bool CheckedPixelOffset(u32 x, u32 y, u32 width, u32 height, size_t& outOffset) noexcept {
    outOffset = 0u;
    if (width == 0u || height == 0u || x >= width || y >= height) {
        return false;
    }
    size_t imageBytes = 0u;
    if (!CheckedRgbaImageBytes(width, height, imageBytes)) {
        return false;
    }
    const size_t pixelIndex = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
    outOffset = pixelIndex * 4u;
    return CheckedSubrange(imageBytes, outOffset, 4u);
}

[[nodiscard]] constexpr bool IsValidGoldenPolicy(u32 maxChannelDiff, u32 maxDiffPixels,
                                                 u32 totalPixels = kPixelCount) noexcept {
    return totalPixels > 0u && maxChannelDiff <= 255u && maxDiffPixels <= totalPixels;
}

[[nodiscard]] constexpr bool IsSafeArtifactStem(const char* stem) noexcept {
    if (stem == nullptr || stem[0] == '\0' || stem[0] == '.') {
        return false;
    }
    size_t len = 0u;
    for (; stem[len] != '\0'; ++len) {
        if (len >= 128u) {
            return false;
        }
        const unsigned char ch = static_cast<unsigned char>(stem[len]);
        const bool allowed = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                             (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!allowed) {
            return false;
        }
    }
    return len > 0u;
}

[[nodiscard]] inline const char* SafeCString(const char* value, const char* fallback = "unknown") noexcept {
    return (value != nullptr && value[0] != '\0') ? value : fallback;
}

[[nodiscard]] constexpr u32 SaturateSizeToU32(size_t value) noexcept {
    return value > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<u32>(value);
}

static_assert(IsPowerOfTwo(kCommandRecordAlignment) && kCommandRecordAlignment == 64u,
              "RHI command records require 64-byte power-of-two alignment");
static_assert(sizeof(CommandRecordHeader) + sizeof(CommandBarriersPayload) <= kCommandRecordAlignment,
              "Barriers record header + payload must fit within one aligned command record slot");
static_assert(IsValidGoldenPolicy(kSceneAMaxChannelDiff, kSceneAMaxDiffPixels), "Invalid Scene A golden policy");
static_assert(IsValidGoldenPolicy(kSceneBMaxChannelDiff, kSceneBMaxDiffPixels), "Invalid Scene B golden policy");
static_assert(IsValidGoldenPolicy(kSceneCMaxChannelDiff, kSceneCMaxDiffPixels), "Invalid Scene C golden policy");
static_assert(IsValidGoldenPolicy(kRecoveryMaxChannelDiff, kRecoveryMaxDiffPixels), "Invalid Recovery golden policy");
static_assert(!IsValidGoldenPolicy(256u, 0u), "Channel tolerance > 255 must be rejected");
static_assert(!IsValidGoldenPolicy(0u, kPixelCount + 1u), "Diff pixel tolerance > totalPixels must be rejected");
static_assert(!IsValidGoldenPolicy(0u, 0u, 0u), "Zero-pixel policy must be rejected");
static_assert(IsSafeArtifactStem("scene_a") && IsSafeArtifactStem("webgl2-recovery_01"),
              "Valid artifact stems must be accepted");
static_assert(!IsSafeArtifactStem(nullptr) && !IsSafeArtifactStem("") && !IsSafeArtifactStem(".hidden") &&
              !IsSafeArtifactStem("../escape") && !IsSafeArtifactStem("a/b") && !IsSafeArtifactStem("a\\b"),
              "Unsafe artifact stems must be rejected");
static_assert([]() constexpr {
    size_t out = 0u;
    if (!CheckedRgbaImageBytes(kWidth, kHeight, out) || out != kImageBytes) return false;
    if (CheckedRgbaImageBytes(0u, kHeight, out) || CheckedRgbaImageBytes(kWidth, 0u, out)) return false;
    if constexpr (sizeof(size_t) == 4u) {
        if (CheckedRgbaImageBytes(65536u, 65536u, out)) return false;
    }
    if (!CheckedPixelOffset(0u, 0u, kWidth, kHeight, out) || out != 0u) return false;
    if (!CheckedPixelOffset(kWidth - 1u, kHeight - 1u, kWidth, kHeight, out) || out != kImageBytes - 4u) return false;
    if (CheckedPixelOffset(kWidth, 0u, kWidth, kHeight, out) || CheckedPixelOffset(0u, kHeight, kWidth, kHeight, out)) {
        return false;
    }
    if (!CheckedSubrange(64u, 64u, 0u) || CheckedSubrange(64u, 65u, 0u) || CheckedSubrange(64u, 1u, SIZE_MAX)) {
        return false;
    }
    if (!AlignUpChecked(65u, 64u, out) || out != 128u) return false;
    if (AlignUpChecked(1u, 3u, out) || AlignUpChecked(SIZE_MAX, 64u, out)) return false;
    return IsAligned(kImageBytes, 4u) && !IsAligned(3u, 4u) && !IsAligned(4u, 3u);
}(), "Conformance overflow/alignment/bounds compile-time self-test failed");

enum class SceneId : u8 {
    SceneA = 0,
    SceneB,
    SceneC,
    Recovery,
};

inline const char* SceneName(SceneId id) noexcept {
    switch (id) {
        case SceneId::SceneA: return "scene_a";
        case SceneId::SceneB: return "scene_b";
        case SceneId::SceneC: return "scene_c";
        case SceneId::Recovery: return "recovery";
    }
    return "unknown";
}

inline void PutPixel(u8* image, u32 x, u32 y, u8 r, u8 g, u8 b, u8 a) noexcept {
    size_t offset = 0u;
    if (image == nullptr || !CheckedPixelOffset(x, y, kWidth, kHeight, offset)) {
        return;
    }
    u8* p = image + offset;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

inline const u8* ImagePixel(const u8* image, u32 x, u32 y) noexcept {
    size_t offset = 0u;
    if (image == nullptr || !CheckedPixelOffset(x, y, kWidth, kHeight, offset)) {
        return nullptr;
    }
    return image + offset;
}

// Scene A: four solid quadrants matching a four-corner colored quad
// (TL red, TR green, BL blue, BR yellow) re-sampled through a second pass.
inline void FillSceneAReference(u8* image) noexcept {
    if (image == nullptr) {
        return;
    }
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            if (y < kHeight / 2u) {
                if (x < kWidth / 2u) {
                    PutPixel(image, x, y, 255, 0, 0, 255);
                } else {
                    PutPixel(image, x, y, 0, 255, 0, 255);
                }
            } else {
                if (x < kWidth / 2u) {
                    PutPixel(image, x, y, 0, 0, 255, 255);
                } else {
                    PutPixel(image, x, y, 255, 255, 0, 255);
                }
            }
        }
    }
}

// Scene B: near green quad [16,48) in front of a far red full-screen quad.
inline void FillSceneBReference(u8* image) noexcept {
    if (image == nullptr) {
        return;
    }
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const bool nearQuad = x >= 16u && x < 48u && y >= 16u && y < 48u;
            if (nearQuad) {
                PutPixel(image, x, y, 0, 255, 0, 255);
            } else {
                PutPixel(image, x, y, 255, 0, 0, 255);
            }
        }
    }
}

// Scene C: background (40,80,120,255) with a scissor-clipped [8,32)x[8,28)
// semi-transparent foreground (0.8, 0.2, 0.4, 0.5, SrcAlpha/OneMinusSrcAlpha,
// alpha One/Zero).
inline void FillSceneCReference(u8* image) noexcept {
    if (image == nullptr) {
        return;
    }
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const bool inside = x >= 8u && x < 32u && y >= 8u && y < 28u;
            if (inside) {
                PutPixel(image, x, y, 122, 66, 111, 128);
            } else {
                PutPixel(image, x, y, 40, 80, 120, 255);
            }
        }
    }
}

inline void FillReference(SceneId id, u8* image) noexcept {
    if (image == nullptr) {
        return;
    }
    switch (id) {
        case SceneId::SceneA:
        case SceneId::Recovery:
            FillSceneAReference(image);
            break;
        case SceneId::SceneB:
            FillSceneBReference(image);
            break;
        case SceneId::SceneC:
            FillSceneCReference(image);
            break;
    }
}

inline void PrintPixel(const char* tag, const u8* image, u32 x, u32 y) noexcept {
    const char* safeTag = SafeCString(tag, "pixel");
    const u8* p = ImagePixel(image, x, y);
    if (p == nullptr) {
        printf("%s=(invalid)\n", safeTag);
        return;
    }
    printf("%s=(%u,%u,%u,%u)\n", safeTag, static_cast<unsigned>(p[0]), static_cast<unsigned>(p[1]),
           static_cast<unsigned>(p[2]), static_cast<unsigned>(p[3]));
}

struct ImageDiff {
    u32 maxChannelDiff = 0;
    u32 diffPixels = 0;
    u32 totalPixels = 0;
    u32 worstX = 0;
    u32 worstY = 0;
    u32 worstChannel = 0;
    u8 worstLeft = 0;
    u8 worstRight = 0;
};

inline ImageDiff CompareImages(Span<const u8> left, Span<const u8> right) noexcept {
    ImageDiff result;
    if (left.Data() == nullptr || right.Data() == nullptr ||
        left.Size() < kImageBytes || right.Size() < kImageBytes) {
        result.maxChannelDiff = 255;
        result.diffPixels = kPixelCount;
        result.totalPixels = 0;
        return result;
    }
    result.totalPixels = kPixelCount;
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const size_t base = (static_cast<size_t>(y) * kWidth + x) * 4u;
            bool differs = false;
            for (u32 c = 0; c < 4u; ++c) {
                const u8 a = left[base + c];
                const u8 b = right[base + c];
                const u32 diff = a > b ? static_cast<u32>(a - b) : static_cast<u32>(b - a);
                if (diff != 0) {
                    differs = true;
                }
                if (diff > result.maxChannelDiff) {
                    result.maxChannelDiff = diff;
                    result.worstX = x;
                    result.worstY = y;
                    result.worstChannel = c;
                    result.worstLeft = a;
                    result.worstRight = b;
                }
            }
            if (differs) {
                ++result.diffPixels;
            }
        }
    }
    return result;
}

[[nodiscard]] constexpr bool WithinGolden(const ImageDiff& diff, u32 maxChannelDiff, u32 maxDiffPixels) noexcept {
    if (diff.totalPixels != kPixelCount) {
        return false;
    }
    if (!IsValidGoldenPolicy(maxChannelDiff, maxDiffPixels, diff.totalPixels)) {
        return false;
    }
    if (diff.maxChannelDiff > 255u || diff.diffPixels > diff.totalPixels) {
        return false;
    }
    return diff.maxChannelDiff <= maxChannelDiff && diff.diffPixels <= maxDiffPixels;
}

static_assert(!WithinGolden(ImageDiff{}, kSceneAMaxChannelDiff, kSceneAMaxDiffPixels),
              "Uncompared default ImageDiff must fail closed");
static_assert(WithinGolden(ImageDiff{2u, 32u, kPixelCount, 0u, 0u, 0u, 0u, 0u},
                           kSceneAMaxChannelDiff, kSceneAMaxDiffPixels),
              "Exact boundary ImageDiff must pass WithinGolden");
static_assert(!WithinGolden(ImageDiff{3u, 32u, kPixelCount, 0u, 0u, 0u, 0u, 0u},
                            kSceneAMaxChannelDiff, kSceneAMaxDiffPixels),
              "Exceeded channel diff must fail WithinGolden");
static_assert(!WithinGolden(ImageDiff{2u, 33u, kPixelCount, 0u, 0u, 0u, 0u, 0u},
                            kSceneAMaxChannelDiff, kSceneAMaxDiffPixels),
              "Exceeded diff pixel count must fail WithinGolden");
static_assert(!WithinGolden(ImageDiff{255u, kPixelCount, 0u, 0u, 0u, 0u, 0u, 0u}, 255u, kPixelCount),
              "Invalid comparison sentinel (totalPixels==0) must fail closed even at max tolerances");
static_assert(!WithinGolden(ImageDiff{0u, 0u, kPixelCount, 0u, 0u, 0u, 0u, 0u}, 256u, 0u),
              "Out-of-range channel tolerance must fail closed");

inline void PrintSceneCheck(const char* backend, SceneId scene, const ImageDiff& diff, u32 maxChannelDiff,
                            u32 maxDiffPixels) noexcept {
    const bool pass = WithinGolden(diff, maxChannelDiff, maxDiffPixels);
    printf("CONF03_SCENE backend=%s scene=%s maxChannelDiff=%u diffPixels=%u allowedChannelDiff=%u "
           "allowedDiffPixels=%u worstX=%u worstY=%u status=%s\n",
           SafeCString(backend), SceneName(scene), diff.maxChannelDiff, diff.diffPixels, maxChannelDiff,
           maxDiffPixels, diff.worstX, diff.worstY, pass ? "PASS" : "FAIL");
}

inline FILE* OpenBinaryWrite(const char* path) noexcept {
    if (path == nullptr || path[0] == '\0') {
        return nullptr;
    }
#if defined(_MSC_VER)
    FILE* file = nullptr;
    if (fopen_s(&file, path, "wb") != 0) {
        return nullptr;
    }
    return file;
#else
    return fopen(path, "wb");
#endif
}

inline bool WriteRgbaFile(const char* path, const u8* pixels, u32 width = kWidth, u32 height = kHeight) noexcept {
    size_t bytes = 0u;
    if (path == nullptr || path[0] == '\0' || pixels == nullptr ||
        !CheckedRgbaImageBytes(width, height, bytes)) {
        fprintf(stderr, "invalid RGBA write arguments\n");
        return false;
    }
    FILE* file = OpenBinaryWrite(path);
    if (file == nullptr) {
        fprintf(stderr, "cannot open RGBA output %s\n", path);
        return false;
    }
    const bool wrote = fwrite(pixels, 1, bytes, file) == bytes;
    const bool closed = fclose(file) == 0;
    const bool ok = wrote && closed;
    if (!ok) {
        fprintf(stderr, "cannot write RGBA output %s\n", path);
    }
    return ok;
}

inline bool WritePpmFile(const char* path, const u8* pixels, u32 width = kWidth, u32 height = kHeight) noexcept {
    size_t totalBytes = 0u;
    if (path == nullptr || path[0] == '\0' || pixels == nullptr ||
        !CheckedRgbaImageBytes(width, height, totalBytes)) {
        fprintf(stderr, "invalid PPM write arguments\n");
        return false;
    }
    FILE* file = OpenBinaryWrite(path);
    if (file == nullptr) {
        fprintf(stderr, "cannot open PPM output %s\n", path);
        return false;
    }
    bool ok = fprintf(file, "P6\n%u %u\n255\n", width, height) > 0;
    if (ok) {
        const size_t pixelCount = totalBytes / 4u;
        for (size_t i = 0u; i < pixelCount; ++i) {
            if (fwrite(pixels + i * 4u, 1, 3, file) != 3) {
                ok = false;
                break;
            }
        }
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        fprintf(stderr, "cannot write PPM output %s\n", path);
    }
    return ok;
}

inline bool WriteArtifactPair(const char* directory, const char* stem, const u8* pixels) noexcept {
    if (directory == nullptr || directory[0] == '\0' || !IsSafeArtifactStem(stem) || pixels == nullptr) {
        return false;
    }
    char rgbaPath[512];
    char ppmPath[512];
    const int rgbaLen = snprintf(rgbaPath, sizeof(rgbaPath), "%s/%s.rgba", directory, stem);
    const int ppmLen = snprintf(ppmPath, sizeof(ppmPath), "%s/%s.ppm", directory, stem);
    if (rgbaLen <= 0 || static_cast<size_t>(rgbaLen) >= sizeof(rgbaPath) ||
        ppmLen <= 0 || static_cast<size_t>(ppmLen) >= sizeof(ppmPath)) {
        return false;
    }
    return WriteRgbaFile(rgbaPath, pixels) && WritePpmFile(ppmPath, pixels);
}

struct CommandTraceCounts {
    u32 beginPass = 0;
    u32 endPass = 0;
    u32 setPipeline = 0;
    u32 setBindGroup = 0;
    u32 setVertexBuffer = 0;
    u32 setIndexBuffer = 0;
    u32 setViewport = 0;
    u32 setScissor = 0;
    u32 draw = 0;
    u32 drawIndexed = 0;
    u32 copyBufferToBuffer = 0;
    u32 copyBufferToTexture = 0;
    u32 barriers = 0;
    u32 barrierOps = 0;
    u32 commands = 0;
    char barrierOrder[64] = "";
};

inline CommandTraceCounts CountCommandTrace(const CommandBuffer& commandBuffer) noexcept {
    CommandTraceCounts counts;
    counts.commands = commandBuffer.CommandCount();
    counts.barriers = SaturateSizeToU32(commandBuffer.Barriers().Size());
    size_t orderLen = 0;
    counts.barrierOrder[0] = '\0';
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView record;
    while (reader.Next(record)) {
        switch (record.op) {
            case CommandOp::BeginRenderPass: ++counts.beginPass; break;
            case CommandOp::EndRenderPass: ++counts.endPass; break;
            case CommandOp::SetPipeline: ++counts.setPipeline; break;
            case CommandOp::SetBindGroup: ++counts.setBindGroup; break;
            case CommandOp::SetVertexBuffer: ++counts.setVertexBuffer; break;
            case CommandOp::SetIndexBuffer: ++counts.setIndexBuffer; break;
            case CommandOp::SetViewport: ++counts.setViewport; break;
            case CommandOp::SetScissor: ++counts.setScissor; break;
            case CommandOp::Draw: ++counts.draw; break;
            case CommandOp::DrawIndexed: ++counts.drawIndexed; break;
            case CommandOp::CopyBufferToBuffer: ++counts.copyBufferToBuffer; break;
            case CommandOp::CopyBufferToTexture: ++counts.copyBufferToTexture; break;
            case CommandOp::Barriers: {
                ++counts.barrierOps;
                CommandBarriersPayload bp{};
                if (record.ReadPayload(bp) && orderLen + 1u < sizeof(counts.barrierOrder)) {
                    const size_t remaining = sizeof(counts.barrierOrder) - orderLen;
                    const int wrote = snprintf(counts.barrierOrder + orderLen, remaining, "%s%u:%u",
                                               orderLen > 0 ? "," : "", bp.first, bp.count);
                    if (wrote > 0 && static_cast<size_t>(wrote) < remaining) {
                        orderLen += static_cast<size_t>(wrote);
                    } else {
                        counts.barrierOrder[orderLen] = '\0';
                        orderLen = sizeof(counts.barrierOrder) - 1u;
                    }
                }
                break;
            }
        }
    }
    return counts;
}

inline bool TraceCountsEqual(const CommandTraceCounts& a, const CommandTraceCounts& b) noexcept {
    return a.beginPass == b.beginPass && a.endPass == b.endPass && a.setPipeline == b.setPipeline &&
           a.setBindGroup == b.setBindGroup && a.setVertexBuffer == b.setVertexBuffer &&
           a.setIndexBuffer == b.setIndexBuffer && a.setViewport == b.setViewport &&
           a.setScissor == b.setScissor && a.draw == b.draw && a.drawIndexed == b.drawIndexed &&
           a.copyBufferToBuffer == b.copyBufferToBuffer && a.copyBufferToTexture == b.copyBufferToTexture &&
           a.barriers == b.barriers && a.barrierOps == b.barrierOps && a.commands == b.commands &&
           strcmp(a.barrierOrder, b.barrierOrder) == 0;
}

inline void PrintValidTrace(const char* backend, const CommandTraceCounts& counts) noexcept {
    printf("CONF02_VALID backend=%s beginPass=%u endPass=%u setPipeline=%u setBindGroup=%u "
           "setVertexBuffer=%u setIndexBuffer=%u setViewport=%u setScissor=%u draw=%u drawIndexed=%u "
           "copyBufferToBuffer=%u copyBufferToTexture=%u barriers=%u barrierOps=%u barrierOrder=%s "
           "commands=%u status=PASS\n",
           SafeCString(backend), counts.beginPass, counts.endPass, counts.setPipeline, counts.setBindGroup,
           counts.setVertexBuffer, counts.setIndexBuffer, counts.setViewport, counts.setScissor, counts.draw,
           counts.drawIndexed, counts.copyBufferToBuffer, counts.copyBufferToTexture, counts.barriers,
           counts.barrierOps, counts.barrierOrder[0] != '\0' ? counts.barrierOrder : "none", counts.commands);
}

inline void PrintInvalidTrace(const char* backend, const char* caseName, const Error& error) noexcept {
    printf("CONF02_INVALID backend=%s case=%s code=%u position=%u status=REJECTED\n", SafeCString(backend),
           SafeCString(caseName), static_cast<unsigned>(error.code), static_cast<unsigned>(error.position));
}

inline void PrintZeroWriteCheck(const char* backend, const char* caseName, ErrorCode code, size_t byteOffset,
                                u32 publishedSegments, bool unchanged, bool pass) noexcept {
    printf("CONF02_ZERO_WRITE backend=%s case=%s code=%u byteOffset=%zu published=%u unchanged=%u status=%s\n",
           SafeCString(backend), SafeCString(caseName), static_cast<unsigned>(code), byteOffset, publishedSegments,
           unchanged ? 1u : 0u, pass ? "PASS" : "FAIL");
}

inline Result<TextureViewHandle> CreateView(IDevice& device, TextureHandle texture,
                                            TextureAspect aspect = TextureAspect::Color) noexcept {
    TextureViewDesc desc;
    desc.label = StringView("view");
    desc.viewType = TextureViewType::Default;
    desc.range.aspect = aspect;
    desc.range.baseMipLevel = 0;
    desc.range.mipLevelCount = 1;
    desc.range.baseArrayLayer = 0;
    desc.range.layerCount = 1;
    return device.CreateTextureView(texture, desc);
}

inline Result<TextureHandle> CreateTexture2D(IDevice& device, Format format, TextureUsage usage) noexcept {
    TextureDesc desc;
    desc.label = StringView("conformance_texture");
    desc.dimension = TextureDimension::Dim2D;
    desc.format = format;
    desc.extent.width = kWidth;
    desc.extent.height = kHeight;
    desc.extent.depth = 1;
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.sampleCount = 1;
    desc.usage = usage;
    return device.CreateTexture(desc);
}

inline Result<TextureHandle> CreateTexture2DEx(IDevice& device, u32 width, u32 height, Format format,
                                               TextureUsage usage) noexcept {
    TextureDesc desc;
    desc.label = StringView("conformance_texture");
    desc.dimension = TextureDimension::Dim2D;
    desc.format = format;
    desc.extent.width = width;
    desc.extent.height = height;
    desc.extent.depth = 1;
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.sampleCount = 1;
    desc.usage = usage;
    return device.CreateTexture(desc);
}

inline Result<PipelineLayoutHandle> CreateEmptyPipelineLayout(IDevice& device) noexcept {
    PipelineLayoutDesc desc;
    desc.label = StringView("empty_pipeline_layout");
    return device.CreatePipelineLayout(desc);
}

inline Result<BufferHandle> CreateAndWriteBuffer(IDevice& device, const void* data, size_t bytes,
                                                 BufferUsage usage) noexcept {
    BufferDesc desc;
    desc.label = StringView("conformance_buffer");
    desc.usage = usage;
    desc.memory = MemoryType::Auto;
    desc.size = bytes;
    Result<BufferHandle> buffer = device.CreateBuffer(desc);
    if (buffer.IsErr()) {
        return buffer;
    }
    if (data != nullptr && bytes != 0) {
        Result<void> written =
                device.WriteBuffer(buffer.Value(), 0, Span<const u8>(static_cast<const u8*>(data), bytes));
        if (written.IsErr()) {
            (void)device.DestroyBuffer(buffer.Value());
            return Result<BufferHandle>::Failure(written.GetError());
        }
    }
    return buffer;
}

inline ColorTargetState MakeColorTarget(Format format = Format::RGBA8Unorm, bool blendEnabled = false) noexcept {
    ColorTargetState target;
    target.format = format;
    target.writeMask = 0x0Fu;
    target.blend.enabled = blendEnabled;
    target.blend.color.srcFactor = BlendFactor::SrcAlpha;
    target.blend.color.dstFactor = BlendFactor::OneMinusSrcAlpha;
    target.blend.color.operation = BlendOp::Add;
    target.blend.alpha.srcFactor = BlendFactor::One;
    target.blend.alpha.dstFactor = BlendFactor::Zero;
    target.blend.alpha.operation = BlendOp::Add;
    return target;
}

inline Result<RenderPipelineHandle> CreatePipelineSimple(
        IDevice& device, PipelineLayoutHandle layout, ShaderModuleHandle vertexShader,
        ShaderModuleHandle fragmentShader, const VertexBufferLayout* buffers, size_t bufferCount,
        const VertexAttribute* attributes, size_t attributeCount, const ColorTargetState* colors,
        size_t colorCount, Format depthFormat = Format::Undefined, CompareOp depthCompare = CompareOp::Always,
        bool depthWriteEnabled = false, PrimitiveTopology topology = PrimitiveTopology::TriangleStrip) noexcept {
    if ((buffers == nullptr && bufferCount != 0u) ||
        (attributes == nullptr && attributeCount != 0u) ||
        (colors == nullptr && colorCount != 0u)) {
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("CONF"), StringView("null array with nonzero count"), 0});
    }
    RenderPipelineDesc desc;
    desc.label = StringView("conformance_pipeline");
    desc.layout = layout;
    desc.vertexShader = vertexShader;
    desc.fragmentShader = fragmentShader;
    desc.vertexLayout.buffers = Span<const VertexBufferLayout>(buffers, bufferCount);
    desc.vertexLayout.attributes = Span<const VertexAttribute>(attributes, attributeCount);
    desc.primitive.topology = topology;
    desc.primitive.cullMode = CullMode::None;
    desc.primitive.frontFace = FrontFace::CounterClockwise;
    desc.depthStencil.format = depthFormat;
    desc.depthStencil.depthCompare = depthCompare;
    desc.depthStencil.depthWriteEnabled = depthWriteEnabled;
    desc.colorTargets = Span<const ColorTargetState>(colors, colorCount);
    desc.sampleCount = 1;
    return device.CreateRenderPipeline(desc);
}

inline Result<void> FinishSubmitWait(IDevice& device, CommandEncoder& encoder) noexcept {
    Result<CommandBuffer> finished = encoder.Finish();
    if (finished.IsErr()) {
        return Result<void>::Failure(finished.GetError());
    }
    Result<SubmissionToken> submitted = device.Submit(finished.Value());
    if (submitted.IsErr()) {
        return Result<void>::Failure(submitted.GetError());
    }
    return device.WaitIdle();
}

inline Result<void> SubmitSingleDrawPass(IDevice& device, AllocatorContext allocator, TextureViewHandle colorView,
                                         ColorF clearColor, RenderPipelineHandle pipeline, BindGroupHandle bindGroup,
                                         bool hasBindGroup, BufferHandle vertexBuffer, u32 vertexCount,
                                         u32 instanceCount = 1, BufferHandle indices = {},
                                         IndexFormat format = IndexFormat::Uint16, u32 firstIndex = 0) noexcept {
    CommandEncoder encoder;
    CommandEncoderDescriptor encoderDesc;
    encoderDesc.label = StringView("single_draw_pass");
    Result<void> step = encoder.Initialize(device, allocator, encoderDesc);
    if (step.IsErr()) {
        return step;
    }
    RenderPassColorAttachment colorAttachment;
    colorAttachment.view = colorView;
    colorAttachment.loadOp = LoadOp::Clear;
    colorAttachment.storeOp = StoreOp::Store;
    colorAttachment.clearValue = clearColor;
    RenderPassDesc pass;
    pass.label = StringView("conformance_pass");
    pass.colorAttachments = Span<const RenderPassColorAttachment>(&colorAttachment, 1);
    step = encoder.BeginRenderPass(pass);
    if (step.IsOk()) step = encoder.SetPipeline(pipeline);
    if (step.IsOk() && hasBindGroup) step = encoder.SetBindGroup(0, bindGroup);
    if (step.IsOk()) step = encoder.SetVertexBuffer(0, vertexBuffer, 0);
    ViewportRect viewport;
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(kWidth);
    viewport.height = static_cast<float>(kHeight);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    if (step.IsOk()) step = encoder.SetViewport(viewport);
    Rect2D scissor{0, 0, kWidth, kHeight};
    if (step.IsOk()) step = encoder.SetScissor(scissor);
    if (step.IsOk() && indices.IsValid()) step = encoder.SetIndexBuffer(indices, format);
    if (step.IsOk()) {
        step = indices.IsValid() ? encoder.DrawIndexed(vertexCount, instanceCount, firstIndex)
                                 : encoder.Draw(vertexCount, instanceCount, 0, 0);
    }
    if (step.IsOk()) step = encoder.EndRenderPass();
    if (step.IsErr()) {
        encoder.Abort();
        return step;
    }
    return FinishSubmitWait(device, encoder);
}

inline Result<void> SubmitSceneBDepthPass(IDevice& device, AllocatorContext allocator, TextureViewHandle colorView,
                                          TextureViewHandle depthView, RenderPipelineHandle depthPipeline,
                                          BufferHandle nearBuffer, BufferHandle farBuffer) noexcept {
    CommandEncoder encoder;
    CommandEncoderDescriptor encoderDesc;
    encoderDesc.label = StringView("scene_b_depth_pass");
    Result<void> step = encoder.Initialize(device, allocator, encoderDesc);
    if (step.IsErr()) {
        return step;
    }
    RenderPassColorAttachment colorAttachment;
    colorAttachment.view = colorView;
    colorAttachment.loadOp = LoadOp::Clear;
    colorAttachment.storeOp = StoreOp::Store;
    colorAttachment.clearValue = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
    RenderPassDepthStencilAttachment depthAttachment;
    depthAttachment.view = depthView;
    depthAttachment.depthLoadOp = LoadOp::Clear;
    depthAttachment.depthStoreOp = StoreOp::Store;
    depthAttachment.depthClearValue = 1.0f;
    depthAttachment.stencilLoadOp = LoadOp::Load;
    depthAttachment.stencilStoreOp = StoreOp::Discard;
    depthAttachment.depthReadOnly = false;
    RenderPassDesc pass;
    pass.label = StringView("scene_b_pass");
    pass.colorAttachments = Span<const RenderPassColorAttachment>(&colorAttachment, 1);
    pass.depthStencil = &depthAttachment;
    step = encoder.BeginRenderPass(pass);
    if (step.IsOk()) step = encoder.SetPipeline(depthPipeline);
    ViewportRect viewport;
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(kWidth);
    viewport.height = static_cast<float>(kHeight);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    Rect2D scissor{0, 0, kWidth, kHeight};
    if (step.IsOk()) step = encoder.SetViewport(viewport);
    if (step.IsOk()) step = encoder.SetScissor(scissor);
    if (step.IsOk()) step = encoder.SetVertexBuffer(0, nearBuffer, 0);
    if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
    if (step.IsOk()) step = encoder.SetVertexBuffer(0, farBuffer, 0);
    if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
    if (step.IsOk()) step = encoder.EndRenderPass();
    if (step.IsErr()) {
        encoder.Abort();
        return step;
    }
    return FinishSubmitWait(device, encoder);
}

inline Result<void> SubmitSceneCBlendScissorPass(IDevice& device, AllocatorContext allocator,
                                                 TextureViewHandle colorView, ColorF clearColor,
                                                 RenderPipelineHandle blendPipeline, BufferHandle foregroundBuffer,
                                                 Rect2D scissorRect) noexcept {
    CommandEncoder encoder;
    CommandEncoderDescriptor encoderDesc;
    encoderDesc.label = StringView("scene_c_blend_scissor_pass");
    Result<void> step = encoder.Initialize(device, allocator, encoderDesc);
    if (step.IsErr()) {
        return step;
    }
    RenderPassColorAttachment colorAttachment;
    colorAttachment.view = colorView;
    colorAttachment.loadOp = LoadOp::Clear;
    colorAttachment.storeOp = StoreOp::Store;
    colorAttachment.clearValue = clearColor;
    RenderPassDesc pass;
    pass.label = StringView("scene_c_pass");
    pass.colorAttachments = Span<const RenderPassColorAttachment>(&colorAttachment, 1);
    step = encoder.BeginRenderPass(pass);
    if (step.IsOk()) step = encoder.SetPipeline(blendPipeline);
    if (step.IsOk()) step = encoder.SetVertexBuffer(0, foregroundBuffer, 0);
    ViewportRect viewport;
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(kWidth);
    viewport.height = static_cast<float>(kHeight);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    if (step.IsOk()) step = encoder.SetViewport(viewport);
    if (step.IsOk()) step = encoder.SetScissor(scissorRect);
    if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
    if (step.IsOk()) step = encoder.EndRenderPass();
    if (step.IsErr()) {
        encoder.Abort();
        return step;
    }
    return FinishSubmitWait(device, encoder);
}

struct TraceSupportResources {
    PipelineLayoutHandle layout{};
    RenderPipelineHandle pipeline{};
    TextureHandle texture{};
    TextureViewHandle view{};
    BufferHandle vertexBuffer{};
    BufferHandle copySource{};
    BufferHandle copyDestination{};

    void Destroy(IDevice& device) noexcept {
        if (view.IsValid()) (void)device.DestroyTextureView(view);
        if (texture.IsValid()) (void)device.DestroyTexture(texture);
        if (vertexBuffer.IsValid()) (void)device.DestroyBuffer(vertexBuffer);
        if (copySource.IsValid()) (void)device.DestroyBuffer(copySource);
        if (copyDestination.IsValid()) (void)device.DestroyBuffer(copyDestination);
        if (pipeline.IsValid()) (void)device.DestroyRenderPipeline(pipeline);
        if (layout.IsValid()) (void)device.DestroyPipelineLayout(layout);
        view = {};
        texture = {};
        vertexBuffer = {};
        copySource = {};
        copyDestination = {};
        pipeline = {};
        layout = {};
    }
};

// Shared valid command sequence used by CONF-02 across Null, Vulkan and WebGL2.
inline bool RunValidCommandTrace(IDevice& device, AllocatorContext allocator, ShaderModuleHandle vertexShader,
                                 ShaderModuleHandle fragmentShader, const char* backend) noexcept {
    const char* safeBackend = SafeCString(backend);
    const float quad[24] = {
            -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f,
            -1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
             1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
    };
    const u8 copyData[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    TraceSupportResources res;
    bool ok = true;
    auto fail = [&](const char* what, const Error& error) {
        printf("FAIL CONF02_VALID backend=%s step=%s code=%u position=%u\n", safeBackend, SafeCString(what),
               static_cast<unsigned>(error.code), static_cast<unsigned>(error.position));
        ok = false;
    };
    Result<PipelineLayoutHandle> layout = CreateEmptyPipelineLayout(device);
    if (layout.IsErr()) {
        fail("layout", layout.GetError());
    } else {
        res.layout = layout.Value();
        VertexBufferLayout bufferLayout{0, 24, false};
        VertexAttribute attributes[2] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Float32x4, 8},
        };
        ColorTargetState colorTarget = MakeColorTarget();
        Result<RenderPipelineHandle> pipeline = CreatePipelineSimple(
                device, res.layout, vertexShader, fragmentShader, &bufferLayout, 1, attributes, 2, &colorTarget, 1);
        if (pipeline.IsErr()) {
            fail("pipeline", pipeline.GetError());
        } else {
            res.pipeline = pipeline.Value();
        }
    }
    if (ok) {
        Result<TextureHandle> texture =
                CreateTexture2D(device, Format::RGBA8Unorm, TextureUsage::ColorAttachment | TextureUsage::CopySrc);
        if (texture.IsErr()) {
            fail("texture", texture.GetError());
        } else {
            res.texture = texture.Value();
            Result<TextureViewHandle> view = CreateView(device, res.texture);
            if (view.IsErr()) {
                fail("view", view.GetError());
            } else {
                res.view = view.Value();
            }
        }
    }
    if (ok) {
        Result<BufferHandle> vb =
                CreateAndWriteBuffer(device, quad, sizeof(quad), BufferUsage::Vertex | BufferUsage::CopyDst);
        if (vb.IsErr()) {
            fail("vertex_buffer", vb.GetError());
        } else {
            res.vertexBuffer = vb.Value();
        }
    }
    if (ok) {
        Result<BufferHandle> src = CreateAndWriteBuffer(device, copyData, sizeof(copyData),
                                                        BufferUsage::CopySrc | BufferUsage::CopyDst);
        if (src.IsErr()) {
            fail("copy_source", src.GetError());
        } else {
            res.copySource = src.Value();
        }
    }
    if (ok) {
        Result<BufferHandle> dst =
                CreateAndWriteBuffer(device, nullptr, sizeof(copyData), BufferUsage::CopyDst);
        if (dst.IsErr()) {
            fail("copy_destination", dst.GetError());
        } else {
            res.copyDestination = dst.Value();
        }
    }
    if (ok) {
        CommandEncoder encoder;
        CommandEncoderDescriptor encDesc;
        encDesc.label = StringView("conf02_valid");
        Result<void> step = encoder.Initialize(device, allocator, encDesc);
        if (step.IsErr()) {
            fail("encoder", step.GetError());
            ok = false;
        } else {
            Barrier preCopyBarriers[2]{};
            preCopyBarriers[0].kind = ResourceKind::Buffer;
            preCopyBarriers[0].handle = res.copySource.value;
            preCopyBarriers[0].bufferSize = sizeof(copyData);
            preCopyBarriers[0].srcStageMask = PipelineStage::Host;
            preCopyBarriers[0].srcAccessMask = AccessFlags::MemoryWrite;
            preCopyBarriers[0].dstStageMask = PipelineStage::Transfer;
            preCopyBarriers[0].dstAccessMask = AccessFlags::TransferRead;
            preCopyBarriers[1].kind = ResourceKind::Buffer;
            preCopyBarriers[1].handle = res.copyDestination.value;
            preCopyBarriers[1].bufferSize = sizeof(copyData);
            preCopyBarriers[1].srcStageMask = PipelineStage::Host;
            preCopyBarriers[1].srcAccessMask = AccessFlags::MemoryWrite;
            preCopyBarriers[1].dstStageMask = PipelineStage::Transfer;
            preCopyBarriers[1].dstAccessMask = AccessFlags::TransferWrite;
            Barrier midPassBarrier{};
            midPassBarrier.kind = ResourceKind::Texture;
            midPassBarrier.handle = res.texture.value;
            midPassBarrier.oldLayout = ResourceLayout::ColorAttachment;
            midPassBarrier.newLayout = ResourceLayout::ColorAttachment;
            midPassBarrier.srcStageMask = PipelineStage::ColorAttachmentOutput;
            midPassBarrier.srcAccessMask = AccessFlags::ColorAttachmentWrite;
            midPassBarrier.dstStageMask = PipelineStage::ColorAttachmentOutput;
            midPassBarrier.dstAccessMask = AccessFlags::ColorAttachmentWrite;
            Array<Barrier> merged(allocator);
            if (BarrierCompiler::Merge(Span<const Barrier>(preCopyBarriers, 2), merged).IsErr()) {
                fail("barrier_merge", Error{ErrorCode::InvalidState, StringView("CONF"), StringView("merge failed"), 0});
                ok = false;
            } else {
                step = encoder.RecordBarriers(merged.AsSpan());
                if (step.IsOk()) step = encoder.CopyBufferToBuffer(res.copySource, 0, res.copyDestination, 0, 16);
                RenderPassColorAttachment attachment;
                attachment.view = res.view;
                attachment.loadOp = LoadOp::Clear;
                attachment.storeOp = StoreOp::Store;
                attachment.clearValue = ColorF{0.1f, 0.2f, 0.3f, 1.0f};
                RenderPassDesc pass;
                pass.label = StringView("conf02_pass");
                pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
                ViewportRect viewport{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0f, 1.0f};
                Rect2D scissor{0, 0, kWidth, kHeight};
                for (u32 passIndex = 0; passIndex < 2u && step.IsOk(); ++passIndex) {
                    if (passIndex == 1u) {
                        step = encoder.RecordBarriers(Span<const Barrier>(&midPassBarrier, 1));
                    }
                    if (step.IsOk()) step = encoder.BeginRenderPass(pass);
                    if (step.IsOk()) step = encoder.SetPipeline(res.pipeline);
                    if (step.IsOk()) step = encoder.SetVertexBuffer(0, res.vertexBuffer, 0);
                    if (step.IsOk()) step = encoder.SetViewport(viewport);
                    if (step.IsOk()) step = encoder.SetScissor(scissor);
                    if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
                    if (step.IsOk()) step = encoder.EndRenderPass();
                }
                if (step.IsErr()) {
                    fail("encode", step.GetError());
                    encoder.Abort();
                } else {
                    Result<CommandBuffer> finished = encoder.Finish();
                    if (finished.IsErr()) {
                        fail("finish", finished.GetError());
                    } else {
                        CommandTraceCounts counts = CountCommandTrace(finished.Value());
                        Result<SubmissionToken> submitted = device.Submit(finished.Value());
                        if (submitted.IsErr()) {
                            fail("submit", submitted.GetError());
                        } else {
                            Result<void> waited = device.WaitIdle();
                            if (waited.IsErr()) {
                                fail("wait_idle", waited.GetError());
                            } else {
                                PrintValidTrace(backend, counts);
                            }
                        }
                    }
                }
            }
        }
    }
    res.Destroy(device);
    (void)device.WaitIdle();
    return ok;
}

// Shared invalid command sequence used by CONF-02 across Null, Vulkan and WebGL2.
inline bool RunInvalidCommandTrace(DeviceBase& device, AllocatorContext allocator, ShaderModuleHandle vertexShader,
                                   ShaderModuleHandle fragmentShader, const char* backend) noexcept {
    const char* safeBackend = SafeCString(backend);
    TraceSupportResources res;
    bool ok = true;
    Result<PipelineLayoutHandle> layout = CreateEmptyPipelineLayout(device);
    if (layout.IsOk()) res.layout = layout.Value();
    Result<TextureHandle> texture =
            CreateTexture2D(device, Format::RGBA8Unorm, TextureUsage::ColorAttachment | TextureUsage::CopySrc);
    if (texture.IsOk()) {
        res.texture = texture.Value();
        Result<TextureViewHandle> view = CreateView(device, res.texture);
        if (view.IsOk()) res.view = view.Value();
    }
    if (res.layout.IsValid()) {
        VertexBufferLayout bufferLayout{0, 24, false};
        VertexAttribute attributes[2] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Float32x4, 8},
        };
        ColorTargetState colorTarget = MakeColorTarget();
        Result<RenderPipelineHandle> pipeline = CreatePipelineSimple(
                device, res.layout, vertexShader, fragmentShader, &bufferLayout, 1, attributes, 2, &colorTarget, 1);
        if (pipeline.IsOk()) res.pipeline = pipeline.Value();
    }
    if (!res.layout.IsValid() || !res.view.IsValid() || !res.pipeline.IsValid()) {
        printf("FAIL CONF02_INVALID backend=%s setup_failed\n", safeBackend);
        ok = false;
    } else {
        RenderPassColorAttachment attachment;
        attachment.view = res.view;
        attachment.loadOp = LoadOp::Clear;
        attachment.storeOp = StoreOp::Store;
        attachment.clearValue = ColorF{0.2f, 0.4f, 0.6f, 1.0f};
        RenderPassDesc pass;
        pass.label = StringView("conf02_invalid_pass");
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        {
            CommandEncoder encoder;
            CommandEncoderDescriptor encDesc;
            encDesc.label = StringView("conf02_invalid_draw");
            if (encoder.Initialize(device, allocator, encDesc).IsErr()) {
                ok = false;
            } else {
                Result<void> step = encoder.BeginRenderPass(pass);
                if (step.IsErr()) {
                    printf("FAIL CONF02_INVALID backend=%s begin_failed code=%u position=%u\n", safeBackend,
                           static_cast<unsigned>(step.Code()), step.GetError().position);
                    ok = false;
                } else {
                    Result<void> draw = encoder.Draw(4, 1, 0, 0);
                    if (draw.IsErr()) {
                        PrintInvalidTrace(safeBackend, "draw_without_pipeline", draw.GetError());
                    } else {
                        printf("FAIL CONF02_INVALID backend=%s draw_without_pipeline unexpectedly accepted\n",
                               safeBackend);
                        ok = false;
                    }
                    encoder.Abort();
                }
            }
        }
        {
            CommandEncoder encoder;
            CommandEncoderDescriptor encDesc;
            encDesc.label = StringView("conf02_invalid_finish");
            if (encoder.Initialize(device, allocator, encDesc).IsErr()) {
                ok = false;
            } else {
                Result<void> step = encoder.BeginRenderPass(pass);
                if (step.IsErr()) {
                    printf("FAIL CONF02_INVALID backend=%s finish_begin_failed code=%u position=%u\n", safeBackend,
                           static_cast<unsigned>(step.Code()), step.GetError().position);
                    ok = false;
                } else {
                    Result<CommandBuffer> finished = encoder.Finish();
                    if (finished.IsErr()) {
                        PrintInvalidTrace(safeBackend, "unfinished_pass", finished.GetError());
                    } else {
                        printf("FAIL CONF02_INVALID backend=%s unfinished_pass unexpectedly finished\n", safeBackend);
                        ok = false;
                    }
                    encoder.Abort();
                }
            }
        }
        {
            // Barrier inside render pass must be rejected at encode time identically across backends.
            CommandEncoder encoder;
            CommandEncoderDescriptor encDesc;
            encDesc.label = StringView("conf02_invalid_barrier_in_pass");
            if (encoder.Initialize(device, allocator, encDesc).IsErr()) {
                ok = false;
            } else {
                Result<void> step = encoder.BeginRenderPass(pass);
                if (step.IsErr()) {
                    ok = false;
                } else {
                    Barrier insideBarrier{};
                    insideBarrier.kind = ResourceKind::Texture;
                    insideBarrier.handle = res.texture.value;
                    Result<void> br = encoder.RecordBarriers(Span<const Barrier>(&insideBarrier, 1));
                    if (br.IsErr()) {
                        PrintInvalidTrace(safeBackend, "barrier_inside_pass", br.GetError());
                    } else {
                        printf("FAIL CONF02_INVALID backend=%s barrier_inside_pass unexpectedly accepted\n",
                               safeBackend);
                        ok = false;
                    }
                    encoder.Abort();
                }
            }
        }
#if NOVA_RHI_ENABLE_TEST_HOOKS
        {
            // G03 / RFC-0013 §07 full-stream pre-validation & segmented-submit zero-write negatives.
            const u8 dummyBytes[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
            Result<BufferHandle> srcBuf = CreateAndWriteBuffer(device, dummyBytes, sizeof(dummyBytes),
                                                               BufferUsage::CopySrc | BufferUsage::CopyDst);
            Result<BufferHandle> dstBuf = CreateAndWriteBuffer(device, nullptr, sizeof(dummyBytes),
                                                               BufferUsage::CopyDst | BufferUsage::CopySrc);
            Result<BufferHandle> staleBuf = CreateAndWriteBuffer(device, dummyBytes, sizeof(dummyBytes),
                                                                 BufferUsage::CopySrc | BufferUsage::CopyDst);
            if (srcBuf.IsErr() || dstBuf.IsErr() || staleBuf.IsErr()) {
                ok = false;
            } else {
                res.copySource = srcBuf.Value();
                res.copyDestination = dstBuf.Value();
                Barrier three[3]{};
                three[0].kind = ResourceKind::Buffer;
                three[0].handle = srcBuf.Value().value;
                three[0].bufferSize = sizeof(dummyBytes);
                three[1].kind = ResourceKind::Buffer;
                three[1].handle = dstBuf.Value().value;
                three[1].bufferSize = sizeof(dummyBytes);
                three[2].kind = ResourceKind::Texture;
                three[2].handle = res.texture.value;

                CommandEncoder baseEnc;
                CommandEncoderDescriptor encDesc;
                encDesc.label = StringView("conf02_barriers_base");
                CommandBuffer baseBuf;
                constexpr size_t kTwoRecordsBytes = 2u * kCommandRecordAlignment;
                bool baseOk = baseEnc.Initialize(device, allocator, encDesc).IsOk() &&
                              baseEnc.RecordBarriers(Span<const Barrier>(three, 2)).IsOk() &&
                              baseEnc.RecordBarriers(Span<const Barrier>(three + 2, 1)).IsOk() &&
                              baseEnc.FinishInto(baseBuf).IsOk() &&
                              baseBuf.Bytes().Data() != nullptr &&
                              baseBuf.Bytes().Size() == kTwoRecordsBytes &&
                              IsPointerAligned(baseBuf.Bytes().Data(), kCommandRecordAlignment);
                const u32 epoch = device.GetEpoch();
                if (!baseOk) {
                    ok = false;
                } else {
                    auto runSyntheticCase = [&](const char* caseName, Span<const u8> bytes, u32 cmdCount,
                                                ErrorCode expectedCode, size_t expectedByteOffset) {
                        const CommandStreamValidationResult pre =
                                ValidateCommandStream(bytes, cmdCount, baseBuf.Barriers().Size());
                        Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                                allocator, bytes, baseBuf.Barriers(), baseBuf.UsageSummary(),
                                baseBuf.ReferencedHandles(), cmdCount, epoch);
                        if (syn.IsErr()) {
                            PrintZeroWriteCheck(safeBackend, caseName, syn.Code(), 0u, 0u, false, false);
                            ok = false;
                            return;
                        }
                        const u64 tokBefore = device.LastSubmittedToken().value;
                        const Result<SubmissionToken> sub = device.Submit(syn.Value());
                        const bool unchanged = device.LastSubmittedToken().value == tokBefore;
                        const bool pass = sub.IsErr() && sub.Code() == expectedCode && !pre.ok &&
                                          pre.byteOffset == expectedByteOffset && unchanged;
                        PrintZeroWriteCheck(safeBackend, caseName, sub.IsErr() ? sub.Code() : ErrorCode::Ok,
                                            pre.byteOffset, 0u, unchanged, pass);
                        if (!pass) {
                            ok = false;
                        }
                    };

                    // Unknown opcode at offset 64.
                    {
                        alignas(kCommandRecordAlignment) u8 mutated[kTwoRecordsBytes]{};
                        memcpy(mutated, baseBuf.Bytes().Data(), kTwoRecordsBytes);
                        CommandRecordHeader hdr{};
                        memcpy(&hdr, mutated + kCommandRecordAlignment, sizeof(hdr));
                        hdr.op = 99u;
                        memcpy(mutated + kCommandRecordAlignment, &hdr, sizeof(hdr));
                        runSyntheticCase("unknown_op_zero_write", Span<const u8>(mutated, kTwoRecordsBytes), 2u,
                                         ErrorCode::InvalidArgument, kCommandRecordAlignment);
                    }
                    // Bad barrier ranges (1,1), (3,1), (2,0) at offset 64.
                    const char* rangeNames[3] = {"bad_barrier_overlap_1_1", "bad_barrier_oob_3_1",
                                                 "bad_barrier_zero_2_0"};
                    const CommandBarriersPayload badPayloads[3] = {{1u, 1u}, {3u, 1u}, {2u, 0u}};
                    for (u32 ri = 0; ri < 3u; ++ri) {
                        alignas(kCommandRecordAlignment) u8 mutated[kTwoRecordsBytes]{};
                        memcpy(mutated, baseBuf.Bytes().Data(), kTwoRecordsBytes);
                        memcpy(mutated + kCommandRecordAlignment + sizeof(CommandRecordHeader), &badPayloads[ri],
                               sizeof(CommandBarriersPayload));
                        runSyntheticCase(rangeNames[ri], Span<const u8>(mutated, kTwoRecordsBytes), 2u,
                                         ErrorCode::InvalidArgument, kCommandRecordAlignment);
                    }
                    // Deleted 2nd barrier op -> unconsumed tail at bytes.Size() == 64.
                    runSyntheticCase("bad_barrier_tail_missing",
                                     Span<const u8>(baseBuf.Bytes().Data(), kCommandRecordAlignment), 1u,
                                     ErrorCode::InvalidState, kCommandRecordAlignment);

                    // Valid prefix + bad tail command (stale buffer on 2nd copy) -> zero writes.
                    CommandEncoder tailEnc;
                    CommandBuffer tailBuf;
                    bool tailOk = tailEnc.Initialize(device, allocator, encDesc).IsOk() &&
                                  tailEnc.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 8).IsOk() &&
                                  tailEnc.CopyBufferToBuffer(staleBuf.Value(), 0, dstBuf.Value(), 8, 8).IsOk() &&
                                  tailEnc.FinishInto(tailBuf).IsOk();
                    // Prepare 2-segment buffers before destroying staleBuf.
                    CommandEncoder seg0Enc;
                    CommandBuffer seg0Buf;
                    CommandEncoder seg1StaleEnc;
                    CommandBuffer seg1StaleBuf;
                    bool segOk = seg0Enc.Initialize(device, allocator, encDesc).IsOk() &&
                                 seg0Enc.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 8).IsOk() &&
                                 seg0Enc.FinishInto(seg0Buf).IsOk() &&
                                 seg0Buf.Bytes().Data() != nullptr &&
                                 seg0Buf.Bytes().Size() == kCommandRecordAlignment &&
                                 seg1StaleEnc.Initialize(device, allocator, encDesc).IsOk() &&
                                 seg1StaleEnc.CopyBufferToBuffer(staleBuf.Value(), 0, dstBuf.Value(), 8, 8).IsOk() &&
                                 seg1StaleEnc.FinishInto(seg1StaleBuf).IsOk();
                    (void)device.DestroyBuffer(staleBuf.Value());
                    if (!tailOk || !segOk) {
                        ok = false;
                    } else {
                        const u64 tokBeforeTail = device.LastSubmittedToken().value;
                        const PlannedSegmentDesc tailSegment{&tailBuf, 0};
                        SubmissionToken tailToken{};
                        const SegmentedSubmitResult tailPreflight = SubmitCommandSegments(
                                device, Span<const PlannedSegmentDesc>(&tailSegment, 1),
                                Span<SubmissionToken>(&tailToken, 1));
                        const Result<SubmissionToken> tailSub = device.Submit(tailBuf);
                        const bool tailUnchanged = device.LastSubmittedToken().value == tokBeforeTail;
                        const bool tailPass = tailSub.IsErr() && tailSub.Code() == ErrorCode::InvalidHandle &&
                                              !tailPreflight.ok && tailPreflight.error.code == tailSub.Code() &&
                                              tailPreflight.errorByteOffset == kCommandRecordAlignment &&
                                              tailPreflight.errorCommandPosition == 2u && tailUnchanged;
                        PrintZeroWriteCheck(safeBackend, "bad_tail_command_zero_write",
                                            tailPreflight.error.code, tailPreflight.errorByteOffset,
                                            tailPreflight.publishedSegmentCount, tailUnchanged, tailPass);
                        if (!tailPass) {
                            ok = false;
                        }

                        // Segmented submit: corrupted 2nd segment -> 0 segments published, exact byteOffset 0.
                        alignas(kCommandRecordAlignment) u8 badSegBytes[kCommandRecordAlignment]{};
                        memcpy(badSegBytes, seg0Buf.Bytes().Data(), kCommandRecordAlignment);
                        CommandRecordHeader badHdr{};
                        memcpy(&badHdr, badSegBytes, sizeof(badHdr));
                        badHdr.op = 77u;
                        memcpy(badSegBytes, &badHdr, sizeof(badHdr));
                        Result<CommandBuffer> seg1Bad = CommandBuffer::CreateSyntheticForTest(
                                allocator, Span<const u8>(badSegBytes, kCommandRecordAlignment), Span<const Barrier>(),
                                seg0Buf.UsageSummary(), seg0Buf.ReferencedHandles(), 1u, epoch);
                        if (seg1Bad.IsErr()) {
                            ok = false;
                        } else {
                            const PlannedSegmentDesc badPair[2] = {{&seg0Buf, 0}, {&seg1Bad.Value(), 1}};
                            SubmissionToken outToks[2]{};
                            const u64 tokBeforeSeg = device.LastSubmittedToken().value;
                            const SegmentedSubmitResult sr = SubmitCommandSegments(
                                    device, Span<const PlannedSegmentDesc>(badPair, 2),
                                    Span<SubmissionToken>(outToks, 2));
                            const bool segUnchanged = device.LastSubmittedToken().value == tokBeforeSeg;
                            const bool segPass = !sr.ok && sr.publishedSegmentCount == 0u &&
                                                 sr.failedSegmentIndex == 1u && sr.errorByteOffset == 0u &&
                                                 sr.error.code == ErrorCode::InvalidArgument && segUnchanged;
                            PrintZeroWriteCheck(safeBackend, "segmented_bad_second_zero_write", sr.error.code,
                                                sr.errorByteOffset, sr.publishedSegmentCount, segUnchanged, segPass);
                            if (!segPass) {
                                ok = false;
                            }
                        }

                        // A resource already stale at preflight must prevent the entire frame.
                        {
                            const PlannedSegmentDesc stalePair[2] = {{&seg0Buf, 0}, {&seg1StaleBuf, 1}};
                            SubmissionToken outToks[2]{};
                            const u64 before = device.LastSubmittedToken().value;
                            const SegmentedSubmitResult stale = SubmitCommandSegments(
                                    device, Span<const PlannedSegmentDesc>(stalePair, 2),
                                    Span<SubmissionToken>(outToks, 2));
                            const bool unchanged = device.LastSubmittedToken().value == before;
                            const bool stalePass = !stale.ok && stale.publishedSegmentCount == 0u &&
                                                   stale.failedSegmentIndex == 1u && stale.errorByteOffset == 0u &&
                                                   stale.error.code == ErrorCode::InvalidHandle && unchanged;
                            PrintZeroWriteCheck(safeBackend, "segmented_stale_second_zero_write", stale.error.code,
                                                stale.errorByteOffset, stale.publishedSegmentCount, unchanged,
                                                stalePass);
                            ok = ok && stalePass;
                        }

                        // Both segments are valid at preflight. Drop the source only after the first submission.
                        {
                            const PlannedSegmentDesc partPair[2] = {{&seg0Buf, 0}, {&seg0Buf, 1}};
                            SegmentFaultInjection inject{};
                            inject.context = &res.copySource;
                            inject.beforeSubmit = [](IDevice& target, u32 index, void* data) {
                                if (data == nullptr) {
                                    return;
                                }
                                auto* source = static_cast<BufferHandle*>(data);
                                if (index == 1u && target.DestroyBuffer(*source).IsOk()) {
                                    *source = BufferHandle{};
                                }
                            };
                            SubmissionToken outToks[2]{};
                            const u64 tokBeforePart = device.LastSubmittedToken().value;
                            const SegmentedSubmitResult pr = SubmitCommandSegments(
                                    device, Span<const PlannedSegmentDesc>(partPair, 2),
                                    Span<SubmissionToken>(outToks, 2), inject);
                            const bool prefixOnly = device.LastSubmittedToken().value == tokBeforePart + 1u;
                            const bool partPass = !pr.ok && pr.publishedSegmentCount == 1u &&
                                                  pr.failedSegmentIndex == 1u &&
                                                  pr.error.code == ErrorCode::InvalidHandle &&
                                                  outToks[0].value == tokBeforePart + 1u && outToks[1].value == 0u &&
                                                  prefixOnly;
                            PrintZeroWriteCheck(safeBackend, "segmented_runtime_second_prefix", pr.error.code,
                                                pr.errorByteOffset, pr.publishedSegmentCount, prefixOnly, partPass);
                            if (!partPass) {
                                ok = false;
                            }
                        }
                    }
                }
            }
        }
#endif
    }
    res.Destroy(device);
    (void)device.WaitIdle();
    return ok;
}

struct StressResult {
    bool ok = false;
    u32 frames = 0;
    u32 maxPendingDeferred = 0;
    u32 perFrameFailures = 0;
};

struct StressFrameResources {
    TextureHandle targetTexture{};
    TextureViewHandle targetView{};
    TextureHandle sourceTexture{};
    TextureViewHandle sourceView{};
    BufferHandle uploadBuffer{};
    BufferHandle vertexBuffer{};
    SamplerHandle sampler{};
    BindGroupLayoutHandle bindGroupLayout{};
    PipelineLayoutHandle pipelineLayout{};
    BindGroupHandle bindGroup{};
    RenderPipelineHandle pipeline{};

    void DestroyAll(IDevice& device) noexcept {
        if (pipeline.IsValid()) (void)device.DestroyRenderPipeline(pipeline);
        if (bindGroup.IsValid()) (void)device.DestroyBindGroup(bindGroup);
        if (pipelineLayout.IsValid()) (void)device.DestroyPipelineLayout(pipelineLayout);
        if (targetView.IsValid()) (void)device.DestroyTextureView(targetView);
        if (targetTexture.IsValid()) (void)device.DestroyTexture(targetTexture);
        if (sourceView.IsValid()) (void)device.DestroyTextureView(sourceView);
        if (sourceTexture.IsValid()) (void)device.DestroyTexture(sourceTexture);
        if (sampler.IsValid()) (void)device.DestroySampler(sampler);
        if (uploadBuffer.IsValid()) (void)device.DestroyBuffer(uploadBuffer);
        if (vertexBuffer.IsValid()) (void)device.DestroyBuffer(vertexBuffer);
        if (bindGroupLayout.IsValid()) (void)device.DestroyBindGroupLayout(bindGroupLayout);
        pipeline = {};
        bindGroup = {};
        pipelineLayout = {};
        targetView = {};
        targetTexture = {};
        sourceView = {};
        sourceTexture = {};
        sampler = {};
        uploadBuffer = {};
        vertexBuffer = {};
        bindGroupLayout = {};
    }
};

// CONF-04 dynamic destroy stress shared by Null, Vulkan and WebGL2.
// Each frame creates buffers/textures/views/samplers/bind groups/pipelines,
// submits a copy + render pass using them, destroys everything immediately
// while the submission is in-flight, records pending deferred work, then
// waits for completion before starting the next frame.
inline bool RunDestroyStress(DeviceBase& device, AllocatorContext allocator, ShaderModuleHandle vertexShader,
                             ShaderModuleHandle fragmentShader, u32 frames, StressResult& out) noexcept {
    out = StressResult{};
    if (frames == 0u) {
        return false;
    }
    bool ok = true;
    alignas(16) u8 uploadPixels[64]{};
    for (u32 i = 0; i < 64u; ++i) {
        uploadPixels[i] = static_cast<u8>((i * 7u + 3u) & 0xFFu);
    }
    const float vertexData[16] = {
            -1.0f, -1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 0.0f,
    };
    for (u32 frame = 0; frame < frames; ++frame) {
        StressFrameResources res;
        bool frameOk = true;
        auto fail = [&](const char* what, const Error& error) {
            printf("FAIL CONF04_STRESS_FRAME backend_frame=%u step=%s code=%u position=%u\n", frame, what,
                   static_cast<unsigned>(error.code), static_cast<unsigned>(error.position));
            frameOk = false;
        };
        Result<TextureHandle> target = CreateTexture2DEx(
                device, 16, 16, Format::RGBA8Unorm, TextureUsage::ColorAttachment | TextureUsage::CopySrc);
        if (target.IsErr()) {
            fail("target_texture", target.GetError());
        } else {
            res.targetTexture = target.Value();
            Result<TextureViewHandle> view = CreateView(device, res.targetTexture);
            if (view.IsErr()) fail("target_view", view.GetError());
            else res.targetView = view.Value();
        }
        if (frameOk) {
            Result<TextureHandle> source =
                    CreateTexture2DEx(device, 4, 4, Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::CopyDst);
            if (source.IsErr()) {
                fail("source_texture", source.GetError());
            } else {
                res.sourceTexture = source.Value();
                Result<TextureViewHandle> view = CreateView(device, res.sourceTexture);
                if (view.IsErr()) fail("source_view", view.GetError());
                else res.sourceView = view.Value();
            }
        }
        if (frameOk) {
            Result<BufferHandle> upload =
                    CreateAndWriteBuffer(device, uploadPixels, sizeof(uploadPixels),
                                         BufferUsage::CopySrc | BufferUsage::CopyDst);
            if (upload.IsErr()) fail("upload_buffer", upload.GetError());
            else res.uploadBuffer = upload.Value();
        }
        if (frameOk) {
            SamplerDesc samplerDesc;
            samplerDesc.label = StringView("stress_sampler");
            samplerDesc.minFilter = FilterMode::Nearest;
            samplerDesc.magFilter = FilterMode::Nearest;
            samplerDesc.mipmapFilter = FilterMode::Nearest;
            samplerDesc.addressU = AddressMode::ClampToEdge;
            samplerDesc.addressV = AddressMode::ClampToEdge;
            samplerDesc.addressW = AddressMode::ClampToEdge;
            Result<SamplerHandle> sampler = device.CreateSampler(samplerDesc);
            if (sampler.IsErr()) fail("sampler", sampler.GetError());
            else res.sampler = sampler.Value();
        }
        if (frameOk) {
            BindingLayoutEntry entries[2] = {
                    {0, BindingType::SampledTexture, ShaderStage::Fragment, 1},
                    {1, BindingType::Sampler, ShaderStage::Fragment, 1},
            };
            BindGroupLayoutDesc layoutDesc;
            layoutDesc.label = StringView("stress_bind_layout");
            layoutDesc.group = 0;
            layoutDesc.entries = Span<const BindingLayoutEntry>(entries, 2);
            Result<BindGroupLayoutHandle> layout = device.CreateBindGroupLayout(layoutDesc);
            if (layout.IsErr()) {
                fail("bind_group_layout", layout.GetError());
            } else {
                res.bindGroupLayout = layout.Value();
                PipelineLayoutDesc pipelineLayoutDesc;
                pipelineLayoutDesc.label = StringView("stress_pipeline_layout");
                pipelineLayoutDesc.layouts = Span<const BindGroupLayoutHandle>(&res.bindGroupLayout, 1);
                Result<PipelineLayoutHandle> pipelineLayout = device.CreatePipelineLayout(pipelineLayoutDesc);
                if (pipelineLayout.IsErr()) fail("pipeline_layout", pipelineLayout.GetError());
                else res.pipelineLayout = pipelineLayout.Value();
            }
        }
        if (frameOk) {
            Result<BufferHandle> vb = CreateAndWriteBuffer(device, vertexData, sizeof(vertexData),
                                                           BufferUsage::Vertex | BufferUsage::CopyDst);
            if (vb.IsErr()) fail("vertex_buffer", vb.GetError());
            else res.vertexBuffer = vb.Value();
        }
        if (frameOk) {
            BindGroupEntry entries[2] = {
                    {0, BindGroupResource::FromTextureView(res.sourceView)},
                    {1, BindGroupResource::FromSampler(res.sampler)},
            };
            BindGroupDesc groupDesc;
            groupDesc.label = StringView("stress_bind_group");
            groupDesc.layout = res.bindGroupLayout;
            groupDesc.entries = Span<const BindGroupEntry>(entries, 2);
            Result<BindGroupHandle> group = device.CreateBindGroup(groupDesc);
            if (group.IsErr()) fail("bind_group", group.GetError());
            else res.bindGroup = group.Value();
        }
        if (frameOk) {
            VertexBufferLayout bufferLayout{0, 16, false};
            VertexAttribute attributes[2] = {
                    {0, 0, VertexFormat::Float32x2, 0},
                    {1, 0, VertexFormat::Float32x2, 8},
            };
            ColorTargetState colorTarget = MakeColorTarget(Format::RGBA8Unorm);
            Result<RenderPipelineHandle> pipeline = CreatePipelineSimple(
                    device, res.pipelineLayout, vertexShader, fragmentShader, &bufferLayout, 1, attributes, 2,
                    &colorTarget, 1);
            if (pipeline.IsErr()) fail("pipeline", pipeline.GetError());
            else res.pipeline = pipeline.Value();
        }
        if (frameOk) {
            CommandEncoder encoder;
            CommandEncoderDescriptor encDesc;
            encDesc.label = StringView("stress_frame");
            Result<void> step = encoder.Initialize(device, allocator, encDesc);
            if (step.IsOk()) {
                Barrier hostBarrier;
                hostBarrier.kind = ResourceKind::Buffer;
                hostBarrier.handle = res.uploadBuffer.value;
                hostBarrier.bufferSize = sizeof(uploadPixels);
                hostBarrier.srcStageMask = PipelineStage::Host;
                hostBarrier.srcAccessMask = AccessFlags::MemoryWrite;
                hostBarrier.dstStageMask = PipelineStage::Transfer;
                hostBarrier.dstAccessMask = AccessFlags::TransferRead;
                Array<Barrier> merged(allocator);
                step = BarrierCompiler::Merge(Span<const Barrier>(&hostBarrier, 1), merged);
                if (step.IsOk()) step = encoder.RecordBarriers(merged.AsSpan());
            }
            if (step.IsOk()) {
                BufferTextureCopy copy;
                copy.buffer = res.uploadBuffer;
                copy.bufferOffset = 0;
                copy.bytesPerRow = 16;
                copy.rowsPerImage = 4;
                copy.texture = res.sourceTexture;
                copy.mipLevel = 0;
                copy.arrayLayer = 0;
                copy.origin = {0, 0, 0};
                copy.extent = {4, 4, 1};
                step = encoder.CopyBufferToTexture(copy);
            }
            if (step.IsOk()) {
                RenderPassColorAttachment attachment;
                attachment.view = res.targetView;
                attachment.loadOp = LoadOp::Clear;
                attachment.storeOp = StoreOp::Store;
                attachment.clearValue = ColorF{0.1f, 0.2f, 0.3f, 1.0f};
                RenderPassDesc pass;
                pass.label = StringView("stress_pass");
                pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
                step = encoder.BeginRenderPass(pass);
                if (step.IsOk()) step = encoder.SetPipeline(res.pipeline);
                if (step.IsOk()) step = encoder.SetBindGroup(0, res.bindGroup);
                if (step.IsOk()) step = encoder.SetVertexBuffer(0, res.vertexBuffer, 0);
                ViewportRect viewport{0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f};
                Rect2D scissor{0, 0, 16, 16};
                if (step.IsOk()) step = encoder.SetViewport(viewport);
                if (step.IsOk()) step = encoder.SetScissor(scissor);
                if (step.IsOk()) step = encoder.Draw(4, 1, 0, 0);
                if (step.IsOk()) step = encoder.EndRenderPass();
            }
            if (step.IsErr()) {
                fail("encode", step.GetError());
                encoder.Abort();
            } else {
                Result<CommandBuffer> finished = encoder.Finish();
                if (finished.IsErr()) {
                    fail("finish", finished.GetError());
                } else {
                    Result<SubmissionToken> submitted = device.Submit(finished.Value());
                    if (submitted.IsErr()) {
                        fail("submit", submitted.GetError());
                    }
                }
            }
        }

        // Destroy immediately after Submit while the token is still in flight.
        res.DestroyAll(device);
        const u32 pending = SaturateSizeToU32(device.PendingDeferredCount());
        if (pending > out.maxPendingDeferred) {
            out.maxPendingDeferred = pending;
        }
        Result<void> waited = device.WaitIdle();
        if (waited.IsErr()) {
            fail("wait_idle", waited.GetError());
        }
        if (device.PendingDeferredCount() != 0) {
            fail("pending_after_wait", Error{ErrorCode::InvalidState, StringView("CONF04"),
                                             StringView("pending deferred not reclaimed"), 0});
        }
        if (device.LiveBufferCount() != 0 || device.LiveTextureCount() != 0 ||
            device.LiveTextureViewCount() != 0 || device.LiveSamplerCount() != 0 ||
            device.LiveBindGroupCount() != 0 || device.LiveBindGroupLayoutCount() != 0 ||
            device.LivePipelineLayoutCount() != 0 || device.LiveRenderPipelineCount() != 0) {
            fail("live_count_nonzero", Error{ErrorCode::InvalidState, StringView("CONF04"),
                                             StringView("resource live count nonzero after frame"), frame});
        }
        if (!frameOk) {
            ++out.perFrameFailures;
            ok = false;
            break;
        }
        ++out.frames;
    }
    out.ok = ok && out.perFrameFailures == 0 && out.frames == frames;
    return out.ok;
}

} // namespace nova::rhi::conformance
