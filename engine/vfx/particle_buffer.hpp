#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "hash/hash.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::vfx {

// Lightweight vector value types for SoA particle columns (2D uses Vec3.z as zDepth).
struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() noexcept = default;
    constexpr Vec3(float xVal, float yVal, float zVal) noexcept : x(xVal), y(yVal), z(zVal) {}

    [[nodiscard]] constexpr Vec3 operator+(Vec3 other) const noexcept {
        return Vec3(x + other.x, y + other.y, z + other.z);
    }
    [[nodiscard]] constexpr Vec3 operator-(Vec3 other) const noexcept {
        return Vec3(x - other.x, y - other.y, z - other.z);
    }
    [[nodiscard]] constexpr Vec3 operator*(float scalar) const noexcept {
        return Vec3(x * scalar, y * scalar, z * scalar);
    }
    constexpr Vec3& operator+=(Vec3 other) noexcept {
        x += other.x;
        y += other.y;
        z += other.z;
        return *this;
    }
    constexpr Vec3& operator*=(float scalar) noexcept {
        x *= scalar;
        y *= scalar;
        z *= scalar;
        return *this;
    }
};

struct Vec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;

    constexpr Vec4() noexcept = default;
    constexpr Vec4(float xVal, float yVal, float zVal, float wVal) noexcept
        : x(xVal), y(yVal), z(zVal), w(wVal) {}
};

// Memory-order RGBA8 packing matching Renderer2D: byte 0 = R, byte 1 = G, byte 2 = B, byte 3 = A.
[[nodiscard]] constexpr uint32_t PackRGBA8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) noexcept {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) |
           (static_cast<uint32_t>(b) << 16u) | (static_cast<uint32_t>(a) << 24u);
}

[[nodiscard]] constexpr uint8_t UnpackR(uint32_t rgba) noexcept { return static_cast<uint8_t>(rgba & 0xFFu); }
[[nodiscard]] constexpr uint8_t UnpackG(uint32_t rgba) noexcept { return static_cast<uint8_t>((rgba >> 8u) & 0xFFu); }
[[nodiscard]] constexpr uint8_t UnpackB(uint32_t rgba) noexcept { return static_cast<uint8_t>((rgba >> 16u) & 0xFFu); }
[[nodiscard]] constexpr uint8_t UnpackA(uint32_t rgba) noexcept { return static_cast<uint8_t>((rgba >> 24u) & 0xFFu); }

// Canonical VFX blend modes matching Renderer2D BlendMode2D (0..4) without Renderer2D header dependency.
enum class BlendMode : uint8_t {
    Alpha = 0u,
    Opaque = 1u,
    Additive = 2u,
    PremultipliedAlpha = 3u,
    Multiply = 4u,
    Count = 5u,
};

[[nodiscard]] constexpr bool IsValidBlendMode(uint8_t blendMode) noexcept {
    return blendMode < static_cast<uint8_t>(BlendMode::Count);
}

[[nodiscard]] constexpr bool IsOpaqueBlendMode(uint8_t blendMode) noexcept {
    return blendMode == static_cast<uint8_t>(BlendMode::Opaque);
}

// Deterministic rounded straight-to-premultiplied RGBA8 conversion (bit-identical across x64 & wasm32).
[[nodiscard]] constexpr uint32_t PremultiplyRGBA8(uint32_t rgba) noexcept {
    const uint32_t a = static_cast<uint32_t>(UnpackA(rgba));
    const uint32_t r = (static_cast<uint32_t>(UnpackR(rgba)) * a + 127u) / 255u;
    const uint32_t g = (static_cast<uint32_t>(UnpackG(rgba)) * a + 127u) / 255u;
    const uint32_t b = (static_cast<uint32_t>(UnpackB(rgba)) * a + 127u) / 255u;
    return PackRGBA8(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b),
                     static_cast<uint8_t>(a));
}

// Scales the alpha channel of a straight RGBA8 color by a factor clamped to [0, 1] (NaN -> 0).
[[nodiscard]] inline uint32_t ScaleAlphaRGBA8(uint32_t rgba, float alphaScale) noexcept {
    float clamped = alphaScale;
    if (!(clamped > 0.0f)) {
        clamped = 0.0f;
    } else if (clamped > 1.0f) {
        clamped = 1.0f;
    }
    const float scaled = static_cast<float>(UnpackA(rgba)) * clamped + 0.5f;
    uint8_t outA = 0u;
    if (scaled >= 255.0f) {
        outA = 255u;
    } else if (scaled > 0.0f) {
        outA = static_cast<uint8_t>(scaled);
    }
    return PackRGBA8(UnpackR(rgba), UnpackG(rgba), UnpackB(rgba), outA);
}

// Encodes straight RGBA8 color for GPU submission under the target BlendMode:
// - Alpha / Additive: straight RGBA (GPU srcFactor=SrcAlpha modulates RGB by alpha).
// - Opaque: forces alpha=255 so opaque batches satisfy Renderer2D opaque invariants.
// - PremultipliedAlpha / Multiply: premultiplies RGB by alpha so fade-out reaches neutral dst cleanly.
[[nodiscard]] constexpr uint32_t EncodeColorForBlendMode(uint32_t straightRgba, uint8_t blendMode) noexcept {
    switch (static_cast<BlendMode>(blendMode)) {
        case BlendMode::Opaque:
            return (straightRgba & 0x00FFFFFFu) | 0xFF000000u;
        case BlendMode::PremultipliedAlpha:
        case BlendMode::Multiply:
            return PremultiplyRGBA8(straightRgba);
        case BlendMode::Alpha:
        case BlendMode::Additive:
        case BlendMode::Count:
        default:
            return straightRgba;
    }
}

[[nodiscard]] inline uint32_t LerpRGBA8(uint32_t a, uint32_t b, float t) noexcept {
    float clamped = t;
    if (!(clamped > 0.0f)) {
        clamped = 0.0f;
    } else if (clamped > 1.0f) {
        clamped = 1.0f;
    }
    const auto lerpByte = [clamped](uint8_t c0, uint8_t c1) noexcept -> uint8_t {
        const float f0 = static_cast<float>(c0);
        const float f1 = static_cast<float>(c1);
        const float v = f0 + (f1 - f0) * clamped + 0.5f;
        if (!(v > 0.0f)) {
            return 0u;
        }
        if (v >= 255.0f) {
            return 255u;
        }
        return static_cast<uint8_t>(v);
    };
    return PackRGBA8(lerpByte(UnpackR(a), UnpackR(b)), lerpByte(UnpackG(a), UnpackG(b)),
                     lerpByte(UnpackB(a), UnpackB(b)), lerpByte(UnpackA(a), UnpackA(b)));
}

[[nodiscard]] inline bool IsFiniteFloat(float value) noexcept { return isfinite(value) != 0; }

// Canonical little-endian float bits with -0.0f normalized to +0.0f for cross-platform hashing.
[[nodiscard]] inline uint32_t CanonicalFloatBits(float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    if (bits == 0x80000000u) {
        bits = 0u;
    }
    return bits;
}

// Particle attribute bitmask (docs/vfx.md §2, FX-02).
// Dynamic SoA storage allocates ONLY columns enabled in attributeMask.
enum ParticleAttrBits : uint32_t {
    Attr_None = 0u,
    Attr_Position = 1u << 0, // Vec3 (2D uses z = zDepth)
    Attr_Velocity = 1u << 1, // Vec3
    Attr_Color = 1u << 2,    // uint32_t RGBA8
    Attr_Age = 1u << 3,      // float
    Attr_Lifetime = 1u << 4, // float
    Attr_Size = 1u << 5,     // Vec2
    Attr_Rotation = 1u << 6, // float (radians in 2D)
    Attr_SubUV = 1u << 7,    // uint16_t sprite-sheet frame index
    Attr_Custom0 = 1u << 8,  // Vec4 user custom parameters
    Attr_AllKnown = (1u << 9) - 1u,
    Attr_Default2D = Attr_Position | Attr_Velocity | Attr_Color | Attr_Age | Attr_Lifetime | Attr_Size,
};

// Dynamic Structure-of-Arrays particle buffer (FX-02).
// Disabled attribute columns retain Capacity()==0 and Data()==nullptr (zero bytes allocated).
// Dead particles are recycled via O(1) swap-remove across all enabled columns in lockstep.
struct ParticleBufferSoA {
    uint32_t capacity = 0;
    uint32_t aliveCount = 0;
    uint32_t attrMask = 0;
    uint64_t totalSpawned = 0;
    uint64_t totalKilled = 0;
    uint64_t droppedSpawns = 0;

    Array<Vec3> positions;
    Array<Vec3> velocities;
    Array<uint32_t> colorsRGBA;
    Array<float> ages;
    Array<float> lifetimes;
    Array<Vec2> sizes;
    Array<float> rotations;
    Array<uint16_t> subUvFrames;
    Array<Vec4> custom0;

    ParticleBufferSoA() noexcept = default;
    ~ParticleBufferSoA() = default;
    ParticleBufferSoA(const ParticleBufferSoA&) = delete;
    ParticleBufferSoA& operator=(const ParticleBufferSoA&) = delete;
    ParticleBufferSoA(ParticleBufferSoA&&) noexcept = default;
    ParticleBufferSoA& operator=(ParticleBufferSoA&&) noexcept = default;

    // Allocates ONLY the columns present in attributeMask up to exact maxParticles capacity.
    // Fails with InvalidArgument if maxParticles == 0, attributeMask == 0, or unknown bits exist.
    [[nodiscard]] Result<void> Allocate(AllocatorContext allocator, uint32_t maxParticles,
                                        uint32_t attributeMask) noexcept;

    // Releases all storage and resets capacity, counts, and mask to zero.
    void Reset() noexcept;

    // Clears all active particles while preserving preallocated column capacities.
    void ClearParticles() noexcept;

    // Resets lifetime counters without touching active particles or storage.
    void ResetCounters() noexcept;

    // Copies all active particle columns & counters from `src`, reusing existing column buffers
    // with zero heap allocations whenever capacity and attrMask already match.
    [[nodiscard]] Result<void> CopyFrom(const ParticleBufferSoA& src, AllocatorContext allocator) noexcept;

    [[nodiscard]] bool HasAttr(uint32_t bit) const noexcept { return (attrMask & bit) == bit; }
    [[nodiscard]] bool IsAllocated() const noexcept { return capacity > 0u && attrMask != 0u; }
    [[nodiscard]] size_t AllocatedColumnBytes() const noexcept;

    // Allocates one slot within budget. When aliveCount == capacity, increments droppedSpawns
    // and returns false without overflowing or reallocating.
    [[nodiscard]] bool TryAllocateSlot(uint32_t& outIndex) noexcept;

    // Adds count to droppedSpawns in O(1); returns false on uint64_t overflow without mutating state.
    [[nodiscard]] bool TryAddDroppedSpawns(uint64_t count) noexcept;

    // O(1) swap-remove of particle at index across all enabled attribute columns.
    [[nodiscard]] bool SwapRemove(uint32_t index) noexcept;

    // Stable birth-order compaction across all enabled attribute columns (vfx.md §4.1).
    // `aliveFlags` must have size >= aliveCount (non-zero = keep, 0 = kill/recycle).
    // Returns number of particles removed; increments totalKilled accordingly.
    [[nodiscard]] uint32_t StableCompact(Span<const uint8_t> aliveFlags) noexcept;

    // Deterministic canonical 64-bit state fingerprint across alive particles and counters.
    [[nodiscard]] uint64_t ComputeFingerprint(uint64_t seed = 0u) const noexcept;
};

} // namespace nova::vfx
