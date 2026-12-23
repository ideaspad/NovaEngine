#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "binding/pipeline.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "emitter.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx::analytic {

inline constexpr uint32_t kAnalyticBirthRecordBytes = 64u;
inline constexpr uint32_t kAnalyticFrameUniformBytes = 128u;
inline constexpr uint32_t kAnalyticViewportUniformBytes = 32u;
inline constexpr uint32_t kAnalyticGeometryVertexBytes = 20u;
inline constexpr uint32_t kAnalyticMaxLiveAgeSteps = 1u << 24u;
inline constexpr uint32_t kAnalyticCurveTableWidth = 256u;
inline constexpr uint32_t kAnalyticCurveDefaultHeight = 8u;
inline constexpr uint32_t kAnalyticMaxCurveRecordsPerRow = 64u;
inline constexpr uint32_t kAnalyticCurveRowBytes = kAnalyticCurveTableWidth * sizeof(float);
inline constexpr uint32_t kAnalyticMaxCurveTableHeight = 4096u;
inline constexpr uint32_t kAnalyticMaxBatchEmitters = 16u;

// Canonical curve row assignments in the R32Float analytic curve page (particle-analytic.md §3.1).
// Multi-emitter batches allocate disjoint slices of kAnalyticCurveSliceRowCount rows per emitter.
inline constexpr uint32_t kCurveRowVelX = 0u;
inline constexpr uint32_t kCurveRowVelY = 1u;
inline constexpr uint32_t kCurveRowAlpha = 2u;
inline constexpr uint32_t kCurveRowSizeMin = 3u;
inline constexpr uint32_t kCurveRowSizeMax = 4u;
inline constexpr uint32_t kCurveRowColorR = 5u;
inline constexpr uint32_t kCurveRowColorG = 6u;
inline constexpr uint32_t kCurveRowColorB = 7u;
inline constexpr uint32_t kCurveRowAngularVel = 8u;
inline constexpr uint32_t kAnalyticCurveSliceRowCount = 9u;

// Deterministic RNG channel indices (docs/architecture/presentation/vfx.md §4.2).
inline constexpr uint32_t kRngChannelLifetime = 1u;
inline constexpr uint32_t kRngChannelShapeX = 2u;
inline constexpr uint32_t kRngChannelShapeY = 3u;
inline constexpr uint32_t kRngChannelShapeZ = 4u;
inline constexpr uint32_t kRngChannelVelX = 5u;
inline constexpr uint32_t kRngChannelVelY = 6u;
inline constexpr uint32_t kRngChannelRadialSpeed = 7u;
inline constexpr uint32_t kRngChannelSizeX = 8u;
inline constexpr uint32_t kRngChannelSizeY = 9u;
inline constexpr uint32_t kRngChannelInitAngle = 10u;
inline constexpr uint32_t kRngChannelCenterRadialDir = 11u;
inline constexpr uint32_t kRngChannelInitAngularVel = 12u;
inline constexpr uint32_t kRngChannelInitColorR = 13u;
inline constexpr uint32_t kRngChannelInitColorG = 14u;
inline constexpr uint32_t kRngChannelInitColorB = 15u;
inline constexpr uint32_t kRngChannelInitColorA = 16u;
inline constexpr uint32_t kRngChannelFlipbookStart = 17u;
inline constexpr uint32_t kRngChannelVelCurveWeightX = 32u;
inline constexpr uint32_t kRngChannelVelCurveWeightY = 33u;
inline constexpr uint32_t kRngChannelSizeCurveWeightX = 34u;
inline constexpr uint32_t kRngChannelSizeCurveWeightY = 35u;
inline constexpr uint32_t kRngChannelAngularVelCurveWeight = 36u;

// Feature flags packed into the upper 16 bits of AnalyticFrameUniforms::velYRecordCount.
enum AnalyticFeatureFlags : uint16_t {
    AnalyticFeature_None = 0u,
    AnalyticFeature_VelocityStretch = 1u << 0u,
    AnalyticFeature_FlipbookLoop = 1u << 1u,
    AnalyticFeature_FlipbookRandomStart = 1u << 2u,
    AnalyticFeature_FlipbookUseFps = 1u << 3u,
    AnalyticFeature_PremultiplyAlpha = 1u << 4u,
    AnalyticFeature_SizeSeparateXY = 1u << 5u,
};

// Explicit stateful-module classification mask for strict analytic eligibility enforcement.
// Any bit set here requires stateful per-step integration or history and MUST be rejected from Analytic.
enum AnalyticStatefulModuleFlags : uint32_t {
    AnalyticStateful_None = 0u,
    AnalyticStateful_SpeedLimit = 1u << 0u,
    AnalyticStateful_DynamicForces = 1u << 1u,
    AnalyticStateful_NoiseCurl = 1u << 2u,
    AnalyticStateful_Collision = 1u << 3u,
    AnalyticStateful_DeathCascade = 1u << 4u,
    AnalyticStateful_TrailHistory = 1u << 5u,
    AnalyticStateful_Drag = 1u << 6u,
    AnalyticStateful_CustomFeedback = 1u << 7u,
};

// Per-emitter slice inside a shared AnalyticCurvePage.
struct AnalyticCurveSlice {
    uint32_t baseRow = 0u;
    uint32_t rowCount = kAnalyticCurveSliceRowCount;
    uint32_t velXRow = kCurveRowVelX;
    uint32_t velYRow = kCurveRowVelY;
    uint32_t alphaRow = kCurveRowAlpha;
    uint32_t sizeMinRow = kCurveRowSizeMin;
    uint32_t sizeMaxRow = kCurveRowSizeMax;
    uint32_t colorRRow = kCurveRowColorR;
    uint32_t colorGRow = kCurveRowColorG;
    uint32_t colorBRow = kCurveRowColorB;
    uint32_t angularVelRow = kCurveRowAngularVel;
    bool hasColorGradient = false;
    bool hasAngularVelCurve = false;
};

[[nodiscard]] constexpr AnalyticCurveSlice MakeAnalyticCurveSlice(uint32_t baseRow,
                                                                  uint32_t rowCount = kAnalyticCurveSliceRowCount) noexcept {
    AnalyticCurveSlice slice{};
    slice.baseRow = baseRow;
    slice.rowCount = rowCount;
    slice.velXRow = baseRow + kCurveRowVelX;
    slice.velYRow = baseRow + kCurveRowVelY;
    slice.alphaRow = baseRow + kCurveRowAlpha;
    slice.sizeMinRow = baseRow + kCurveRowSizeMin;
    slice.sizeMaxRow = baseRow + kCurveRowSizeMax;
    slice.colorRRow = baseRow + kCurveRowColorR;
    slice.colorGRow = baseRow + kCurveRowColorG;
    slice.colorBRow = baseRow + kCurveRowColorB;
    slice.angularVelRow = baseRow + kCurveRowAngularVel;
    return slice;
}

// Velocity-aligned stretch billboard configuration (analytic closed-form velocity elongation).
struct AnalyticStretchConfig {
    bool enabled = false;
    float lengthScale = 1.0f;   // Base length multiplier along velocity axis (>= 0)
    float velocityScale = 0.0f; // Extra length multiplier per unit speed (>= 0)
    float maxStretch = 0.0f;    // Optional upper cap on total stretch factor (0 = unclamped, <= 255.99)
};

// Flipbook / texture atlas frame-over-life UV stepping configuration.
struct AnalyticFlipbookConfig {
    uint16_t columns = 1u;          // Atlas columns (1..255)
    uint16_t rows = 1u;             // Atlas rows (1..255)
    uint16_t frameCount = 1u;       // Active animation frames (1..columns*rows)
    uint16_t startFrame = 0u;       // First cell index in atlas (0..columns*rows - 1, <= 255)
    float fps = 0.0f;               // 0 = normalized age over life; >0 = floor(ageSec * fps) (<= 255.99)
    bool loop = true;               // Wrap frame index when fps/randomStart exceeds frameCount
    bool randomStartFrame = false;  // Deterministic per-particle start offset via RNG channel 17
};

// Linear RGBA gradient key for analytic color-over-life curve baking.
struct AnalyticColorGradientKey {
    float u = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    bool isStep = false;
};

// 64-byte analytic birth record bound at vertex slot 1 with per-instance step rate 1.
// Locations 3..9 map directly to the Slang / GLSL ES 3.00 analytic vertex shader
// (docs/architecture/presentation/particle-analytic.md §2.1 & vfx.md §5.1).
struct alignas(16) AnalyticBirthRecord {
    float posX = 0.0f;             // loc 3.x @ 0
    float posY = 0.0f;             // loc 3.y @ 4
    float velX = 0.0f;             // loc 3.z @ 8
    float velY = 0.0f;             // loc 3.w @ 12
    float sizeX = 1.0f;            // loc 4.x @ 16
    float sizeY = 1.0f;            // loc 4.y @ 20
    float initAngle = 0.0f;        // loc 4.z @ 24
    float baseAngularVel = 0.0f;   // loc 4.w @ 28
    float lifetimeSec = 1.0f;      // loc 5.x @ 32
    float depth = 0.0f;            // loc 5.y @ 36
    float orbitRadius = 0.0f;      // loc 5.z @ 40
    float orbitPhase = 0.0f;       // loc 5.w @ 44
    uint32_t birthStepLo = 0u;     // loc 6   @ 48 (Uint32)
    uint32_t birthSeqLo = 0u;      // loc 7   @ 52 (Uint32)
    uint32_t birthSeqHi = 0u;      // loc 8   @ 56 (Uint32)
    uint32_t initialColorRGBA = 0xFFFFFFFFu; // loc 9 @ 60 (Uint32 linear RGBA8, R in LSB)
};
static_assert(sizeof(AnalyticBirthRecord) == kAnalyticBirthRecordBytes);
static_assert(alignof(AnalyticBirthRecord) == 16u);
static_assert(offsetof(AnalyticBirthRecord, posX) == 0u);
static_assert(offsetof(AnalyticBirthRecord, posY) == 4u);
static_assert(offsetof(AnalyticBirthRecord, velX) == 8u);
static_assert(offsetof(AnalyticBirthRecord, velY) == 12u);
static_assert(offsetof(AnalyticBirthRecord, sizeX) == 16u);
static_assert(offsetof(AnalyticBirthRecord, sizeY) == 20u);
static_assert(offsetof(AnalyticBirthRecord, initAngle) == 24u);
static_assert(offsetof(AnalyticBirthRecord, baseAngularVel) == 28u);
static_assert(offsetof(AnalyticBirthRecord, lifetimeSec) == 32u);
static_assert(offsetof(AnalyticBirthRecord, depth) == 36u);
static_assert(offsetof(AnalyticBirthRecord, orbitRadius) == 40u);
static_assert(offsetof(AnalyticBirthRecord, orbitPhase) == 44u);
static_assert(offsetof(AnalyticBirthRecord, birthStepLo) == 48u);
static_assert(offsetof(AnalyticBirthRecord, birthSeqLo) == 52u);
static_assert(offsetof(AnalyticBirthRecord, birthSeqHi) == 56u);
static_assert(offsetof(AnalyticBirthRecord, initialColorRGBA) == 60u);

// 128-byte VS constant block bound at group 1 binding 1 (particle-analytic.md §2.2).
// Every row is 16 bytes for std140 parity across SPIR-V, GLSL ES 3.00, DXIL, and MSL.
struct alignas(16) AnalyticFrameUniforms {
    uint32_t completedStepLo = 0u;
    uint32_t instanceSeedLo = 0u;
    uint32_t instanceSeedHi = 0u;
    uint32_t emitterIdLo = 0u;

    uint32_t emitterIdHi = 0u;
    uint32_t velXCurveRow = kCurveRowVelX;
    uint32_t velYCurveRow = kCurveRowVelY;
    uint32_t alphaCurveRow = kCurveRowAlpha;

    float stepSec = 1.0f / 60.0f;
    float accelX = 0.0f;
    float accelY = 0.0f;
    float orbitAngularVel = 0.0f;

    // Simulation-plane to viewport-pixel 2D affine rows: dot(row.xyz, float3(x, y, 1)), w = 0.
    float affineRow0[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    float affineRow1[4] = {0.0f, 1.0f, 0.0f, 0.0f};

    uint32_t velXRecordCount = 2u;
    uint32_t velYRecordCount = 2u;
    uint32_t alphaRecordCount = 2u;
    uint32_t curveTableHeight = kAnalyticCurveDefaultHeight;

    uint32_t sizeMinCurveRow = kCurveRowSizeMin;
    uint32_t sizeMaxCurveRow = kCurveRowSizeMax;
    uint32_t sizeMinRecordCount = 2u;
    uint32_t sizeMaxRecordCount = 2u;

    float tintRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(AnalyticFrameUniforms) == kAnalyticFrameUniformBytes);
static_assert(alignof(AnalyticFrameUniforms) == 16u);
static_assert(offsetof(AnalyticFrameUniforms, completedStepLo) == 0u);
static_assert(offsetof(AnalyticFrameUniforms, emitterIdHi) == 16u);
static_assert(offsetof(AnalyticFrameUniforms, stepSec) == 32u);
static_assert(offsetof(AnalyticFrameUniforms, affineRow0) == 48u);
static_assert(offsetof(AnalyticFrameUniforms, affineRow1) == 64u);
static_assert(offsetof(AnalyticFrameUniforms, velXRecordCount) == 80u);
static_assert(offsetof(AnalyticFrameUniforms, sizeMinCurveRow) == 96u);
static_assert(offsetof(AnalyticFrameUniforms, tintRGBA) == 112u);

// Local-space 20-byte geometry vertex matching Renderer2D Vertex2D layout (slot 0, per-vertex).
struct AnalyticGeomVertex {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(AnalyticGeomVertex) == kAnalyticGeometryVertexBytes);
static_assert(offsetof(AnalyticGeomVertex, x) == 0u);
static_assert(offsetof(AnalyticGeomVertex, y) == 4u);
static_assert(offsetof(AnalyticGeomVertex, colorRGBA) == 8u);
static_assert(offsetof(AnalyticGeomVertex, u) == 12u);
static_assert(offsetof(AnalyticGeomVertex, v) == 16u);

enum class AnalyticGeometryKind : uint8_t {
    Quad = 0u,
    SharedMesh = 1u,
};

struct AnalyticGeometrySlice {
    AnalyticGeometryKind kind = AnalyticGeometryKind::Quad;
    rhi::BufferHandle vertexBuffer{};
    rhi::BufferHandle indexBuffer{};
    uint64_t vertexByteOffset = 0u;
    uint64_t indexByteOffset = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    uint32_t maxIndexValue = 0u;
};

// Unit quad with corners at +/-0.5, white vertex color, and caller-provided UV rectangle.
struct AnalyticUnitQuadData {
    FixedArray<AnalyticGeomVertex, 4> vertices{};
    FixedArray<uint16_t, 6> indices{};
};

[[nodiscard]] inline AnalyticUnitQuadData MakeAnalyticUnitQuad(float u0 = 0.0f, float v0 = 0.0f,
                                                               float u1 = 1.0f, float v1 = 1.0f) noexcept {
    AnalyticUnitQuadData q{};
    q.vertices[0] = AnalyticGeomVertex{-0.5f, -0.5f, 0xFFFFFFFFu, u0, v0};
    q.vertices[1] = AnalyticGeomVertex{0.5f, -0.5f, 0xFFFFFFFFu, u1, v0};
    q.vertices[2] = AnalyticGeomVertex{0.5f, 0.5f, 0xFFFFFFFFu, u1, v1};
    q.vertices[3] = AnalyticGeomVertex{-0.5f, 0.5f, 0xFFFFFFFFu, u0, v1};
    q.indices[0] = 0u;
    q.indices[1] = 1u;
    q.indices[2] = 2u;
    q.indices[3] = 0u;
    q.indices[4] = 2u;
    q.indices[5] = 3u;
    return q;
}

inline void SetAffineFromMat3(AnalyticFrameUniforms& uniforms, const Mat3& m) noexcept {
    uniforms.affineRow0[0] = m.m[0][0];
    uniforms.affineRow0[1] = m.m[0][1];
    uniforms.affineRow0[2] = m.m[0][2];
    uniforms.affineRow1[0] = m.m[1][0];
    uniforms.affineRow1[1] = m.m[1][1];
    uniforms.affineRow1[2] = m.m[1][2];
}

// ============================================================================
// 128-Byte AnalyticFrameUniforms Bit-Packing Helpers (Zero ABI Growth)
//
// Backward-compatible with P17: when upper bits are 0, behavior matches legacy
// single-emitter Analytic GPU evaluation with zero extra curve fetches.
//   velXCurveRow       : [0..15] velXRow        | [16..31] colorRRow
//   velYCurveRow       : [0..15] velYRow        | [16..31] colorGRow
//   alphaCurveRow      : [0..15] alphaRow       | [16..31] colorBRow
//   sizeMinCurveRow    : [0..15] sizeMinRow     | [16..31] angularVelRow
//   sizeMaxCurveRow    : [0..15] sizeMaxRow     | [16..31] flipbookFpsFixed8 (fps * 256)
//   velXRecordCount    : [0..7] velXCnt | [8..15] colorRCnt | [16..23] colorGCnt | [24..31] colorBCnt
//   velYRecordCount    : [0..7] velYCnt | [8..15] angVelCnt | [16..31] featureFlags
//   alphaRecordCount   : [0..7] alphaCnt | [8..15] flipCols | [16..23] flipRows | [24..31] flipStart
//   curveTableHeight   : [0..15] tableHeight    | [16..31] flipFrameCount
//   sizeMinRecordCount : [0..7] sizeMinCnt      | [8..23] stretchMaxFixed8 (maxStretch * 256)
//   sizeMaxRecordCount : [0..7] sizeMaxCnt
//   affineRow0[3]      : velocityStretchScale (float)
//   affineRow1[3]      : stretchBaseLengthScale (float)
// ============================================================================

[[nodiscard]] constexpr uint32_t PackAnalyticU16Pair(uint32_t lo, uint32_t hi) noexcept {
    return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16u);
}

[[nodiscard]] constexpr uint32_t UnpackAnalyticLo16(uint32_t v) noexcept { return v & 0xFFFFu; }
[[nodiscard]] constexpr uint32_t UnpackAnalyticHi16(uint32_t v) noexcept { return (v >> 16u) & 0xFFFFu; }

[[nodiscard]] constexpr uint16_t EncodeAnalyticFixed8(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0u;
    }
    const float scaled = v * 256.0f + 0.5f;
    if (scaled >= 65535.0f) {
        return 65535u;
    }
    return static_cast<uint16_t>(scaled);
}

[[nodiscard]] constexpr float DecodeAnalyticFixed8(uint32_t fixed8) noexcept {
    return static_cast<float>(fixed8 & 0xFFFFu) * (1.0f / 256.0f);
}

[[nodiscard]] constexpr uint16_t GetAnalyticFeatureFlags(const AnalyticFrameUniforms& u) noexcept {
    return static_cast<uint16_t>((u.velYRecordCount >> 16u) & 0xFFFFu);
}

inline void SetAnalyticFeatureFlags(AnalyticFrameUniforms& u, uint16_t flags) noexcept {
    u.velYRecordCount = (u.velYRecordCount & 0x0000FFFFu) | (static_cast<uint32_t>(flags) << 16u);
}

inline void EnableAnalyticFeatureFlags(AnalyticFrameUniforms& u, uint16_t flags) noexcept {
    SetAnalyticFeatureFlags(u, static_cast<uint16_t>(GetAnalyticFeatureFlags(u) | flags));
}

inline void SetAnalyticBaseCurveRows(AnalyticFrameUniforms& u, uint32_t velXRow, uint32_t velYRow, uint32_t alphaRow,
                                     uint32_t sizeMinRow, uint32_t sizeMaxRow) noexcept {
    u.velXCurveRow = (u.velXCurveRow & 0xFFFF0000u) | (velXRow & 0xFFFFu);
    u.velYCurveRow = (u.velYCurveRow & 0xFFFF0000u) | (velYRow & 0xFFFFu);
    u.alphaCurveRow = (u.alphaCurveRow & 0xFFFF0000u) | (alphaRow & 0xFFFFu);
    u.sizeMinCurveRow = (u.sizeMinCurveRow & 0xFFFF0000u) | (sizeMinRow & 0xFFFFu);
    u.sizeMaxCurveRow = (u.sizeMaxCurveRow & 0xFFFF0000u) | (sizeMaxRow & 0xFFFFu);
}

inline void SetAnalyticBaseRecordCounts(AnalyticFrameUniforms& u, uint32_t velXCnt, uint32_t velYCnt, uint32_t alphaCnt,
                                        uint32_t sizeMinCnt, uint32_t sizeMaxCnt, uint32_t tableHeight) noexcept {
    u.velXRecordCount = (u.velXRecordCount & 0xFFFFFF00u) | (velXCnt & 0xFFu);
    u.velYRecordCount = (u.velYRecordCount & 0xFFFFFF00u) | (velYCnt & 0xFFu);
    u.alphaRecordCount = (u.alphaRecordCount & 0xFFFFFF00u) | (alphaCnt & 0xFFu);
    u.sizeMinRecordCount = (u.sizeMinRecordCount & 0xFFFFFF00u) | (sizeMinCnt & 0xFFu);
    u.sizeMaxRecordCount = (u.sizeMaxRecordCount & 0xFFFFFF00u) | (sizeMaxCnt & 0xFFu);
    u.curveTableHeight = (u.curveTableHeight & 0xFFFF0000u) | (tableHeight & 0xFFFFu);
}

inline void SetAnalyticColorCurveUniforms(AnalyticFrameUniforms& u, uint32_t colorRRow, uint32_t colorGRow,
                                          uint32_t colorBRow, uint32_t colorRCnt, uint32_t colorGCnt,
                                          uint32_t colorBCnt) noexcept {
    u.velXCurveRow = (u.velXCurveRow & 0x0000FFFFu) | ((colorRRow & 0xFFFFu) << 16u);
    u.velYCurveRow = (u.velYCurveRow & 0x0000FFFFu) | ((colorGRow & 0xFFFFu) << 16u);
    u.alphaCurveRow = (u.alphaCurveRow & 0x0000FFFFu) | ((colorBRow & 0xFFFFu) << 16u);
    u.velXRecordCount = (u.velXRecordCount & 0x000000FFu) | ((colorRCnt & 0xFFu) << 8u) |
                        ((colorGCnt & 0xFFu) << 16u) | ((colorBCnt & 0xFFu) << 24u);
}

inline void SetAnalyticAngularVelCurveUniforms(AnalyticFrameUniforms& u, uint32_t angularVelRow,
                                               uint32_t angularVelCnt) noexcept {
    u.sizeMinCurveRow = (u.sizeMinCurveRow & 0x0000FFFFu) | ((angularVelRow & 0xFFFFu) << 16u);
    u.velYRecordCount = (u.velYRecordCount & 0xFFFF00FFu) | ((angularVelCnt & 0xFFu) << 8u);
}

inline void SetAnalyticStretchUniforms(AnalyticFrameUniforms& u, const AnalyticStretchConfig& stretch) noexcept {
    uint16_t flags = static_cast<uint16_t>(GetAnalyticFeatureFlags(u) & ~AnalyticFeature_VelocityStretch);
    if (stretch.enabled) {
        flags = static_cast<uint16_t>(flags | AnalyticFeature_VelocityStretch);
        u.affineRow0[3] = stretch.velocityScale;
        u.affineRow1[3] = stretch.lengthScale;
        const uint32_t maxFixed = EncodeAnalyticFixed8(stretch.maxStretch);
        u.sizeMinRecordCount = (u.sizeMinRecordCount & 0xFF0000FFu) | ((maxFixed & 0xFFFFu) << 8u);
    } else {
        u.affineRow0[3] = 0.0f;
        u.affineRow1[3] = 0.0f;
        u.sizeMinRecordCount = (u.sizeMinRecordCount & 0xFF0000FFu);
    }
    SetAnalyticFeatureFlags(u, flags);
}

inline void SetAnalyticFlipbookUniforms(AnalyticFrameUniforms& u, const AnalyticFlipbookConfig& fb) noexcept {
    uint16_t flags = static_cast<uint16_t>(
        GetAnalyticFeatureFlags(u) &
        ~(AnalyticFeature_FlipbookLoop | AnalyticFeature_FlipbookRandomStart | AnalyticFeature_FlipbookUseFps));
    const bool active = (fb.columns > 1u || fb.rows > 1u) && fb.columns > 0u && fb.rows > 0u;
    if (active) {
        const uint32_t cols = fb.columns <= 255u ? fb.columns : 255u;
        const uint32_t rows = fb.rows <= 255u ? fb.rows : 255u;
        const uint32_t totalCells = cols * rows;
        const uint32_t start = fb.startFrame <= 255u ? fb.startFrame : 255u;
        const uint32_t frames = (fb.frameCount == 0u || fb.frameCount > totalCells) ? totalCells : fb.frameCount;
        u.alphaRecordCount = (u.alphaRecordCount & 0x000000FFu) | (cols << 8u) | (rows << 16u) | (start << 24u);
        u.curveTableHeight = (u.curveTableHeight & 0x0000FFFFu) | ((frames & 0xFFFFu) << 16u);
        const uint16_t fpsFixed = EncodeAnalyticFixed8(fb.fps);
        u.sizeMaxCurveRow = (u.sizeMaxCurveRow & 0x0000FFFFu) | (static_cast<uint32_t>(fpsFixed) << 16u);
        if (fb.loop) {
            flags = static_cast<uint16_t>(flags | AnalyticFeature_FlipbookLoop);
        }
        if (fb.randomStartFrame) {
            flags = static_cast<uint16_t>(flags | AnalyticFeature_FlipbookRandomStart);
        }
        if (fb.fps > 0.0f && fpsFixed > 0u) {
            flags = static_cast<uint16_t>(flags | AnalyticFeature_FlipbookUseFps);
        }
    } else {
        u.alphaRecordCount = (u.alphaRecordCount & 0x000000FFu);
        u.curveTableHeight = (u.curveTableHeight & 0x0000FFFFu);
        u.sizeMaxCurveRow = (u.sizeMaxCurveRow & 0x0000FFFFu);
    }
    SetAnalyticFeatureFlags(u, flags);
}

[[nodiscard]] inline bool ValidateAnalyticStretchConfig(const AnalyticStretchConfig& stretch) noexcept {
    if (!stretch.enabled) {
        return true;
    }
    if (!IsFiniteFloat(stretch.lengthScale) || !IsFiniteFloat(stretch.velocityScale) ||
        !IsFiniteFloat(stretch.maxStretch)) {
        return false;
    }
    if (stretch.lengthScale < 0.0f || stretch.velocityScale < 0.0f || stretch.maxStretch < 0.0f) {
        return false;
    }
    if (stretch.maxStretch > 255.99f) {
        return false;
    }
    return true;
}

[[nodiscard]] inline bool ValidateAnalyticFlipbookConfig(const AnalyticFlipbookConfig& fb) noexcept {
    if (fb.columns == 0u || fb.rows == 0u || fb.columns > 255u || fb.rows > 255u) {
        return false;
    }
    const uint32_t totalCells = static_cast<uint32_t>(fb.columns) * static_cast<uint32_t>(fb.rows);
    if (fb.frameCount == 0u || fb.frameCount > totalCells) {
        return false;
    }
    if (fb.startFrame > 255u || fb.startFrame >= totalCells) {
        return false;
    }
    if (!IsFiniteFloat(fb.fps) || fb.fps < 0.0f || fb.fps > 255.99f) {
        return false;
    }
    return true;
}

// Dual-stream vertex layout spec: slot 0 = 20 B Vertex2D, slot 1 = 64 B AnalyticBirthRecord.
struct AnalyticDualStreamLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 2> buffers{};
    FixedArray<rhi::VertexAttribute, 10> attributes{};
    uint32_t attributeCount = 10u;

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{
            buffers.AsSpan(),
            Span<const rhi::VertexAttribute>(attributes.Data(), attributeCount),
        };
    }
};

// Full shader variant includes locations 0..9 (with birthSeqLo/Hi at 7, 8).
// No-RNG variant may omit locations 7 & 8 while keeping location 9 at offset 60 and stride 64.
[[nodiscard]] inline AnalyticDualStreamLayoutSpec MakeAnalyticDualStreamLayout(bool includeRngSeq = true) noexcept {
    AnalyticDualStreamLayoutSpec spec{};
    spec.buffers[0] = rhi::VertexBufferLayout{0u, kAnalyticGeometryVertexBytes, false};
    spec.buffers[1] = rhi::VertexBufferLayout{1u, kAnalyticBirthRecordBytes, true};

    uint32_t idx = 0u;
    spec.attributes[idx++] = rhi::VertexAttribute{0u, 0u, rhi::VertexFormat::Float32x2, 0u};
    spec.attributes[idx++] = rhi::VertexAttribute{1u, 0u, rhi::VertexFormat::Unorm8x4, 8u};
    spec.attributes[idx++] = rhi::VertexAttribute{2u, 0u, rhi::VertexFormat::Float32x2, 12u};
    spec.attributes[idx++] = rhi::VertexAttribute{3u, 1u, rhi::VertexFormat::Float32x4, 0u};
    spec.attributes[idx++] = rhi::VertexAttribute{4u, 1u, rhi::VertexFormat::Float32x4, 16u};
    spec.attributes[idx++] = rhi::VertexAttribute{5u, 1u, rhi::VertexFormat::Float32x4, 32u};
    spec.attributes[idx++] = rhi::VertexAttribute{6u, 1u, rhi::VertexFormat::Uint32, 48u};
    if (includeRngSeq) {
        spec.attributes[idx++] = rhi::VertexAttribute{7u, 1u, rhi::VertexFormat::Uint32, 52u};
        spec.attributes[idx++] = rhi::VertexAttribute{8u, 1u, rhi::VertexFormat::Uint32, 56u};
    }
    spec.attributes[idx++] = rhi::VertexAttribute{9u, 1u, rhi::VertexFormat::Uint32, 60u};
    spec.attributeCount = idx;
    return spec;
}

enum class AnalyticRejectReason : uint8_t {
    None = 0u,
    InvalidLayoutStride = 1u,
    InvalidLayoutStepRate = 2u,
    WrongIntegerInterpretation = 3u,
    MissingRequiredAttribute = 4u,
    DuplicateAttributeLocation = 5u,
    AttributeOutOfStride = 6u,
    MissingCurveSlot = 7u,
    MissingVertexTextureUnits = 8u,
    MissingFragmentTextureUnits = 9u,
    MissingCombinedTextureUnits = 10u,
    R32FloatNotSampleable = 11u,
    CurveTextureDimensionExceeded = 12u,
    UniformBlockBudgetExceeded = 13u,
    VertexBufferOrAttrLimitExceeded = 14u,
    IntegerVertexInputUnsupported = 15u,
    RequiresHistoryOrFeedback = 16u,
    LiveAgeExceeds24BitBound = 17u,
    BufferRangeOutOfBounds = 18u,
    PagePoolExhausted = 19u,
    DeviceLost = 20u,
    InvalidGeometrySlice = 21u,
    NoEquivalentCpuFallback = 22u,
    // C18 strict stateful-integration & analytic feature rejection codes:
    StatefulSpeedLimit = 23u,
    StatefulDynamicForces = 24u,
    StatefulNoiseCurl = 25u,
    StatefulCollision = 26u,
    StatefulDeathCascade = 27u,
    StatefulTrailHistory = 28u,
    StatefulDrag = 29u,
    StatefulCustomFeedback = 30u,
    UnsupportedCurveApproximation = 31u,
    FlipbookConfigInvalid = 32u,
    StretchConfigInvalid = 33u,
    EmitterSliceBudgetExceeded = 34u,
};

[[nodiscard]] inline const char* AnalyticRejectReasonName(AnalyticRejectReason reason) noexcept {
    switch (reason) {
        case AnalyticRejectReason::None: return "None";
        case AnalyticRejectReason::InvalidLayoutStride: return "InvalidLayoutStride";
        case AnalyticRejectReason::InvalidLayoutStepRate: return "InvalidLayoutStepRate";
        case AnalyticRejectReason::WrongIntegerInterpretation: return "WrongIntegerInterpretation";
        case AnalyticRejectReason::MissingRequiredAttribute: return "MissingRequiredAttribute";
        case AnalyticRejectReason::DuplicateAttributeLocation: return "DuplicateAttributeLocation";
        case AnalyticRejectReason::AttributeOutOfStride: return "AttributeOutOfStride";
        case AnalyticRejectReason::MissingCurveSlot: return "MissingCurveSlot";
        case AnalyticRejectReason::MissingVertexTextureUnits: return "MissingVertexTextureUnits";
        case AnalyticRejectReason::MissingFragmentTextureUnits: return "MissingFragmentTextureUnits";
        case AnalyticRejectReason::MissingCombinedTextureUnits: return "MissingCombinedTextureUnits";
        case AnalyticRejectReason::R32FloatNotSampleable: return "R32FloatNotSampleable";
        case AnalyticRejectReason::CurveTextureDimensionExceeded: return "CurveTextureDimensionExceeded";
        case AnalyticRejectReason::UniformBlockBudgetExceeded: return "UniformBlockBudgetExceeded";
        case AnalyticRejectReason::VertexBufferOrAttrLimitExceeded: return "VertexBufferOrAttrLimitExceeded";
        case AnalyticRejectReason::IntegerVertexInputUnsupported: return "IntegerVertexInputUnsupported";
        case AnalyticRejectReason::RequiresHistoryOrFeedback: return "RequiresHistoryOrFeedback";
        case AnalyticRejectReason::LiveAgeExceeds24BitBound: return "LiveAgeExceeds24BitBound";
        case AnalyticRejectReason::BufferRangeOutOfBounds: return "BufferRangeOutOfBounds";
        case AnalyticRejectReason::PagePoolExhausted: return "PagePoolExhausted";
        case AnalyticRejectReason::DeviceLost: return "DeviceLost";
        case AnalyticRejectReason::InvalidGeometrySlice: return "InvalidGeometrySlice";
        case AnalyticRejectReason::NoEquivalentCpuFallback: return "NoEquivalentCpuFallback";
        case AnalyticRejectReason::StatefulSpeedLimit: return "StatefulSpeedLimit";
        case AnalyticRejectReason::StatefulDynamicForces: return "StatefulDynamicForces";
        case AnalyticRejectReason::StatefulNoiseCurl: return "StatefulNoiseCurl";
        case AnalyticRejectReason::StatefulCollision: return "StatefulCollision";
        case AnalyticRejectReason::StatefulDeathCascade: return "StatefulDeathCascade";
        case AnalyticRejectReason::StatefulTrailHistory: return "StatefulTrailHistory";
        case AnalyticRejectReason::StatefulDrag: return "StatefulDrag";
        case AnalyticRejectReason::StatefulCustomFeedback: return "StatefulCustomFeedback";
        case AnalyticRejectReason::UnsupportedCurveApproximation: return "UnsupportedCurveApproximation";
        case AnalyticRejectReason::FlipbookConfigInvalid: return "FlipbookConfigInvalid";
        case AnalyticRejectReason::StretchConfigInvalid: return "StretchConfigInvalid";
        case AnalyticRejectReason::EmitterSliceBudgetExceeded: return "EmitterSliceBudgetExceeded";
    }
    return "Unknown";
}

// Recommended planner routing target when an emitter/group is excluded from Analytic GPU.
enum class AnalyticFallbackTarget : uint8_t {
    None = 0u,         // Eligible for Analytic GPU
    ComputeOrCpu = 1u, // Stateful integration/history required -> route to Compute GPU or CPU
    CpuOnly = 2u,      // GPU paths unavailable -> route to CPU if equivalent path exists
    Invalid = 3u,      // Authoring/config invalid -> reject outright
};

// Complete module descriptor for deterministic Analytic GPU eligibility classification.
struct AnalyticEligibilityDesc {
    uint32_t emitterId = 0u;
    uint32_t statefulModuleMask = AnalyticStateful_None;

    // Explicit stateful module flags (merged deterministically into statefulModuleMask).
    bool hasSpeedLimit = false;
    bool hasDynamicForces = false;
    bool hasNoiseCurl = false;
    bool hasCollision = false;
    bool hasDeathCascade = false;
    bool hasTrailHistory = false;
    bool hasDrag = false;
    bool hasCustomFeedback = false;

    // Analytic-compatible module parameters validated for bounds.
    uint32_t maxLiveAgeSteps = 1024u;
    bool usesColorGradientCurve = false;
    bool usesSizeOverLifeCurve = false;
    bool usesAngularVelCurve = false;
    bool usesVelocityCurve = false;
    bool usesVelocityStretch = false;
    bool usesFlipbook = false;
    AnalyticStretchConfig stretch{};
    AnalyticFlipbookConfig flipbook{};
    uint32_t requiredCurveRows = kAnalyticCurveSliceRowCount;
};

struct AnalyticEligibilityResult {
    bool eligible = false;
    AnalyticRejectReason firstRejectReason = AnalyticRejectReason::None;
    uint32_t rejectedStatefulMask = AnalyticStateful_None;
    uint32_t offendingEmitterId = 0u;
    AnalyticFallbackTarget recommendedFallback = AnalyticFallbackTarget::None;
    StringView reasonText{};
};

[[nodiscard]] inline AnalyticRejectReason FirstStatefulRejectReason(uint32_t statefulMask,
                                                                    StringView& outText) noexcept {
    if ((statefulMask & AnalyticStateful_SpeedLimit) != 0u) {
        outText = StringView("speed limit module requires per-step stateful velocity integration");
        return AnalyticRejectReason::StatefulSpeedLimit;
    }
    if ((statefulMask & AnalyticStateful_DynamicForces) != 0u) {
        outText = StringView("dynamic force field requires stateful per-step integration");
        return AnalyticRejectReason::StatefulDynamicForces;
    }
    if ((statefulMask & AnalyticStateful_NoiseCurl) != 0u) {
        outText = StringView("curl noise turbulence requires stateful velocity/position integration");
        return AnalyticRejectReason::StatefulNoiseCurl;
    }
    if ((statefulMask & AnalyticStateful_Collision) != 0u) {
        outText = StringView("particle collision requires stateful bounce/kill feedback");
        return AnalyticRejectReason::StatefulCollision;
    }
    if ((statefulMask & AnalyticStateful_DeathCascade) != 0u) {
        outText = StringView("death cascade sub-emitter requires parent death event queue");
        return AnalyticRejectReason::StatefulDeathCascade;
    }
    if ((statefulMask & AnalyticStateful_TrailHistory) != 0u) {
        outText = StringView("trail/ribbon output requires per-particle motion history buffer");
        return AnalyticRejectReason::StatefulTrailHistory;
    }
    if ((statefulMask & AnalyticStateful_Drag) != 0u) {
        outText = StringView("velocity drag requires stateful semi-implicit integration");
        return AnalyticRejectReason::StatefulDrag;
    }
    if ((statefulMask & AnalyticStateful_CustomFeedback) != 0u) {
        outText = StringView("custom feedback module requires previous-step state");
        return AnalyticRejectReason::StatefulCustomFeedback;
    }
    outText = StringView{};
    return AnalyticRejectReason::None;
}

// Deterministic classifier for Analytic GPU eligibility (docs/vfx.md §4).
// Rejects any stateful module with a specific reason code so the planner routes to Compute or CPU.
[[nodiscard]] inline AnalyticEligibilityResult ClassifyAnalyticEligibility(
    const AnalyticEligibilityDesc& desc) noexcept {
    AnalyticEligibilityResult res{};
    res.offendingEmitterId = desc.emitterId;

    uint32_t mask = desc.statefulModuleMask;
    if (desc.hasSpeedLimit) mask |= AnalyticStateful_SpeedLimit;
    if (desc.hasDynamicForces) mask |= AnalyticStateful_DynamicForces;
    if (desc.hasNoiseCurl) mask |= AnalyticStateful_NoiseCurl;
    if (desc.hasCollision) mask |= AnalyticStateful_Collision;
    if (desc.hasDeathCascade) mask |= AnalyticStateful_DeathCascade;
    if (desc.hasTrailHistory) mask |= AnalyticStateful_TrailHistory;
    if (desc.hasDrag) mask |= AnalyticStateful_Drag;
    if (desc.hasCustomFeedback) mask |= AnalyticStateful_CustomFeedback;

    res.rejectedStatefulMask = mask;
    if (mask != AnalyticStateful_None) {
        res.eligible = false;
        res.firstRejectReason = FirstStatefulRejectReason(mask, res.reasonText);
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        return res;
    }

    if (desc.maxLiveAgeSteps == 0u || desc.maxLiveAgeSteps > kAnalyticMaxLiveAgeSteps) {
        res.eligible = false;
        res.firstRejectReason = AnalyticRejectReason::LiveAgeExceeds24BitBound;
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        res.reasonText = StringView("particle live age exceeds 2^24 step precision bound");
        return res;
    }

    if (desc.usesVelocityStretch && !ValidateAnalyticStretchConfig(desc.stretch)) {
        res.eligible = false;
        res.firstRejectReason = AnalyticRejectReason::StretchConfigInvalid;
        res.recommendedFallback = AnalyticFallbackTarget::Invalid;
        res.reasonText = StringView("invalid velocity-aligned stretch billboard parameters");
        return res;
    }

    if (desc.usesFlipbook && !ValidateAnalyticFlipbookConfig(desc.flipbook)) {
        res.eligible = false;
        res.firstRejectReason = AnalyticRejectReason::FlipbookConfigInvalid;
        res.recommendedFallback = AnalyticFallbackTarget::Invalid;
        res.reasonText = StringView("invalid flipbook/atlas frame stepping configuration");
        return res;
    }

    if (desc.requiredCurveRows > kAnalyticMaxCurveTableHeight) {
        res.eligible = false;
        res.firstRejectReason = AnalyticRejectReason::EmitterSliceBudgetExceeded;
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        res.reasonText = StringView("required analytic curve rows exceed maximum curve table height");
        return res;
    }

    res.eligible = true;
    res.firstRejectReason = AnalyticRejectReason::None;
    res.recommendedFallback = AnalyticFallbackTarget::None;
    res.reasonText = StringView("eligible for Analytic GPU evaluation");
    return res;
}

// Directly classifies a runtime EmitterDesc for Analytic GPU eligibility.
[[nodiscard]] inline AnalyticEligibilityResult ClassifyEmitterDescForAnalytic(
    const EmitterDesc& desc, uint32_t stepHz = 60u, uint32_t extraStatefulMask = AnalyticStateful_None) noexcept {
    AnalyticEligibilityDesc ed{};
    ed.emitterId = static_cast<uint32_t>(desc.emitterId & UINT64_C(0xFFFFFFFF));
    ed.statefulModuleMask = extraStatefulMask;
    ed.hasDeathCascade = (desc.deathSubEmitterKey != 0u);
    ed.hasDrag = (desc.drag > 0.0f);
    ed.hasTrailHistory = desc.ribbon.enabled;
    for (uint32_t i = 0u; i < desc.outputCount && i < kMaxOutputsPerEmitter; ++i) {
        if (desc.outputs[i].type == OutputType::CanvasTrail) {
            ed.hasTrailHistory = true;
        }
    }

    if (stepHz == 0u || !IsFiniteFloat(desc.lifetimeMax) || desc.lifetimeMax <= 0.0f) {
        ed.maxLiveAgeSteps = kAnalyticMaxLiveAgeSteps + 1u;
    } else {
        const double steps = static_cast<double>(desc.lifetimeMax) * static_cast<double>(stepHz);
        if (steps > static_cast<double>(kAnalyticMaxLiveAgeSteps)) {
            ed.maxLiveAgeSteps = kAnalyticMaxLiveAgeSteps + 1u;
        } else {
            const uint32_t s = static_cast<uint32_t>(steps);
            ed.maxLiveAgeSteps = (static_cast<double>(s) < steps) ? (s + 1u) : (s > 0u ? s : 1u);
        }
    }

    ed.usesColorGradientCurve = (desc.colorOverLife.keyCount > 0u || desc.alphaOverLife.keyCount > 0u);
    ed.usesSizeOverLifeCurve = (desc.sizeOverLife.keyCount > 0u);
    const bool hasSubUv = (desc.subUv.columns > 1u || desc.subUv.rows > 1u || desc.subUv.frameCount > 1u ||
                           desc.subUv.columns == 0u || desc.subUv.rows == 0u || desc.subUv.frameCount == 0u);
    if (hasSubUv) {
        ed.usesFlipbook = true;
        ed.flipbook.columns =
            desc.subUv.columns <= 0xFFFFu ? static_cast<uint16_t>(desc.subUv.columns) : static_cast<uint16_t>(0xFFFFu);
        ed.flipbook.rows =
            desc.subUv.rows <= 0xFFFFu ? static_cast<uint16_t>(desc.subUv.rows) : static_cast<uint16_t>(0xFFFFu);
        ed.flipbook.frameCount = desc.subUv.frameCount <= 0xFFFFu ? static_cast<uint16_t>(desc.subUv.frameCount)
                                                                  : static_cast<uint16_t>(0xFFFFu);
        ed.flipbook.fps = desc.subUv.fps;
        ed.flipbook.loop = desc.subUv.loop;
    }

    return ClassifyAnalyticEligibility(ed);
}

struct AnalyticLayoutDiagnostic {
    bool valid = false;
    AnalyticRejectReason reason = AnalyticRejectReason::None;
    uint32_t location = 0u;
    uint32_t bufferSlot = 0u;
    uint64_t expectedOffset = 0u;
    uint64_t actualOffset = 0u;
    rhi::VertexFormat expectedFormat = rhi::VertexFormat::Float32;
    rhi::VertexFormat actualFormat = rhi::VertexFormat::Float32;
    StringView detail{};
};

// Validates dual-stream layout strictly before pipeline/draw use:
// rejects 1-byte short stride, Float32 on integer locations 6..9, missing high word (loc 8),
// wrong buffer slot/step rate, duplicate locations, or attribute overflow past stride.
[[nodiscard]] inline AnalyticLayoutDiagnostic ValidateAnalyticDualStreamLayout(
    const rhi::VertexLayoutDesc& desc, bool requireRngSeq = true) noexcept {
    AnalyticLayoutDiagnostic diag{};

    const rhi::VertexBufferLayout* slot0 = nullptr;
    const rhi::VertexBufferLayout* slot1 = nullptr;
    for (size_t i = 0u; i < desc.buffers.Size(); ++i) {
        if (desc.buffers[i].slot == 0u) {
            slot0 = &desc.buffers[i];
        } else if (desc.buffers[i].slot == 1u) {
            slot1 = &desc.buffers[i];
        }
    }
    if (slot0 == nullptr || slot1 == nullptr) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = slot0 == nullptr ? 0u : 1u;
        diag.detail = StringView("analytic dual-stream requires vertex buffer slots 0 and 1");
        return diag;
    }
    if (slot0->stride != kAnalyticGeometryVertexBytes) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = 0u;
        diag.expectedOffset = kAnalyticGeometryVertexBytes;
        diag.actualOffset = slot0->stride;
        diag.detail = StringView("slot 0 geometry stride must be 20 bytes");
        return diag;
    }
    if (slot0->perInstance) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
        diag.bufferSlot = 0u;
        diag.detail = StringView("slot 0 geometry must be per-vertex");
        return diag;
    }
    if (slot1->stride != kAnalyticBirthRecordBytes) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = 1u;
        diag.expectedOffset = kAnalyticBirthRecordBytes;
        diag.actualOffset = slot1->stride;
        diag.detail = StringView("slot 1 birth stream stride must be 64 bytes");
        return diag;
    }
    if (!slot1->perInstance) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
        diag.bufferSlot = 1u;
        diag.detail = StringView("slot 1 birth stream must be per-instance");
        return diag;
    }

    // Check duplicates and bounds first.
    uint32_t seenMask = 0u;
    for (size_t i = 0u; i < desc.attributes.Size(); ++i) {
        const rhi::VertexAttribute& a = desc.attributes[i];
        if (a.location < 32u) {
            const uint32_t bit = 1u << a.location;
            if ((seenMask & bit) != 0u) {
                diag.reason = AnalyticRejectReason::DuplicateAttributeLocation;
                diag.location = a.location;
                diag.bufferSlot = a.bufferSlot;
                diag.detail = StringView("duplicate vertex attribute location");
                return diag;
            }
            seenMask |= bit;
        }
        const uint64_t stride = (a.bufferSlot == 0u) ? slot0->stride : (a.bufferSlot == 1u ? slot1->stride : 0u);
        const uint32_t elemBytes = rhi::VertexFormatByteSize(a.format);
        if (elemBytes == 0u || a.offset > stride || static_cast<uint64_t>(elemBytes) > stride - a.offset) {
            diag.reason = AnalyticRejectReason::AttributeOutOfStride;
            diag.location = a.location;
            diag.bufferSlot = a.bufferSlot;
            diag.actualOffset = a.offset;
            diag.actualFormat = a.format;
            diag.detail = StringView("vertex attribute exceeds buffer stride");
            return diag;
        }
    }

    const AnalyticDualStreamLayoutSpec expected = MakeAnalyticDualStreamLayout(requireRngSeq);
    for (uint32_t i = 0u; i < expected.attributeCount; ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        const rhi::VertexAttribute* found = nullptr;
        for (size_t j = 0u; j < desc.attributes.Size(); ++j) {
            if (desc.attributes[j].location == want.location) {
                found = &desc.attributes[j];
                break;
            }
        }
        if (found == nullptr) {
            diag.reason = AnalyticRejectReason::MissingRequiredAttribute;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedOffset = want.offset;
            diag.expectedFormat = want.format;
            diag.detail = StringView("missing required analytic vertex attribute");
            return diag;
        }
        if (found->bufferSlot != want.bufferSlot) {
            diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
            diag.location = want.location;
            diag.bufferSlot = found->bufferSlot;
            diag.detail = StringView("analytic attribute bound to wrong vertex buffer slot");
            return diag;
        }
        if (found->format != want.format) {
            const bool wantInt = (want.location >= 6u && want.location <= 9u);
            diag.reason = wantInt ? AnalyticRejectReason::WrongIntegerInterpretation
                                  : AnalyticRejectReason::InvalidLayoutStride;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedFormat = want.format;
            diag.actualFormat = found->format;
            diag.expectedOffset = want.offset;
            diag.actualOffset = found->offset;
            diag.detail = wantInt ? StringView("analytic integer channel must use unnormalized Uint32")
                                  : StringView("analytic vertex attribute format mismatch");
            return diag;
        }
        if (found->offset != want.offset) {
            diag.reason = AnalyticRejectReason::InvalidLayoutStride;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedOffset = want.offset;
            diag.actualOffset = found->offset;
            diag.detail = StringView("analytic attribute byte offset mismatch");
            return diag;
        }
    }

    diag.valid = true;
    diag.reason = AnalyticRejectReason::None;
    return diag;
}

// Explicit device capability report for Analytic GPU particle routing (particle-analytic.md §5).
struct AnalyticDeviceCapabilities {
    rhi::BackendType backend = rhi::BackendType::WebGL2;
    rhi::DeviceTier tier = rhi::DeviceTier::Tier0;
    uint32_t maxVertexTextureUnits = 1u;
    uint32_t maxFragmentTextureUnits = 8u;
    uint32_t maxCombinedTextureUnits = 16u;
    uint32_t maxVertexBuffers = 8u;
    uint32_t maxVertexAttributes = 16u;
    uint32_t maxTextureDimension2D = 4096u;
    uint64_t maxUniformBufferBindingSize = 16384u;
    bool supportsIntegerVertexAttributes = true;
    bool r32FloatSampleable = true;
    bool r32FloatCopyDst = true;
    bool deviceLost = false;
};

struct AnalyticRouteRequest {
    SimMode requestedMode = SimMode::Auto;
    bool hasEquivalentCpuPath = true;
    bool hasEquivalentComputePath = false;
    bool requiresHistoryOrFeedback = false;
    uint32_t statefulModuleMask = AnalyticStateful_None;
    bool requiresCurveTexture = true;
    bool hasValidCurveSlotBinding = true;
    bool requireRngSeqAttributes = true;
    bool usesVelocityStretch = false;
    bool usesFlipbook = false;
    AnalyticStretchConfig stretch{};
    AnalyticFlipbookConfig flipbook{};
    uint32_t curveTableWidth = kAnalyticCurveTableWidth;
    uint32_t curveTableHeight = kAnalyticCurveDefaultHeight;
    uint32_t requiredVsTextureUnits = 1u;
    uint32_t requiredFsTextureUnits = 1u;
    uint32_t maxLiveAgeSteps = 1024u;
    const rhi::VertexLayoutDesc* vertexLayout = nullptr;
};

enum class AnalyticResolvedPath : uint8_t {
    Rejected = 0u,
    Cpu = 1u,
    AnalyticGpu = 2u,
    ComputeGpu = 3u,
};

struct AnalyticRoutingResult {
    bool ok = false;
    AnalyticResolvedPath resolvedPath = AnalyticResolvedPath::Rejected;
    ErrorCode errorCode = ErrorCode::Ok;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    AnalyticRejectReason firstRejectReason = AnalyticRejectReason::None;
    uint32_t rejectedStatefulMask = AnalyticStateful_None;
    uint32_t detailLocation = 0u;
    StringView reasonText{};
};

[[nodiscard]] inline AnalyticRoutingResult EvaluateAnalyticRouting(
    const AnalyticDeviceCapabilities& caps, const AnalyticRouteRequest& req) noexcept {
    AnalyticRoutingResult res{};
    if (caps.deviceLost) {
        res.errorCode = ErrorCode::DeviceLost;
        res.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        res.firstRejectReason = AnalyticRejectReason::DeviceLost;
        res.reasonText = StringView("device is lost");
        return res;
    }

    if (req.requestedMode == SimMode::CpuOnly) {
        if (!req.hasEquivalentCpuPath) {
            res.errorCode = ErrorCode::UnsupportedPlatform;
            res.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
            res.firstRejectReason = AnalyticRejectReason::NoEquivalentCpuFallback;
            res.reasonText = StringView("CpuOnly requested without equivalent CPU path");
            return res;
        }
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::Cpu;
        res.diagnostic = CapabilityDiagnosticCode::Ok;
        res.reasonText = StringView("CpuOnly requested");
        return res;
    }

    // Evaluate Analytic GPU preconditions in strict priority order, keeping the first failure reason.
    AnalyticRejectReason reject = AnalyticRejectReason::None;
    uint32_t rejectLoc = 0u;
    StringView rejectMsg{};
    bool isContentOrLayoutError = false;

    res.rejectedStatefulMask = req.statefulModuleMask;

    if (req.statefulModuleMask != AnalyticStateful_None) {
        reject = FirstStatefulRejectReason(req.statefulModuleMask, rejectMsg);
    } else if (req.requiresHistoryOrFeedback) {
        reject = AnalyticRejectReason::RequiresHistoryOrFeedback;
        rejectMsg = StringView("dependency group requires history, feedback, or per-particle events");
    } else if (req.usesVelocityStretch && !ValidateAnalyticStretchConfig(req.stretch)) {
        reject = AnalyticRejectReason::StretchConfigInvalid;
        rejectMsg = StringView("invalid velocity-aligned stretch billboard parameters");
        isContentOrLayoutError = true;
    } else if (req.usesFlipbook && !ValidateAnalyticFlipbookConfig(req.flipbook)) {
        reject = AnalyticRejectReason::FlipbookConfigInvalid;
        rejectMsg = StringView("invalid flipbook/atlas frame stepping configuration");
        isContentOrLayoutError = true;
    } else if (req.maxLiveAgeSteps == 0u || req.maxLiveAgeSteps > kAnalyticMaxLiveAgeSteps) {
        reject = AnalyticRejectReason::LiveAgeExceeds24BitBound;
        rejectMsg = StringView("particle live age exceeds 2^24 step precision bound");
    } else if (!caps.supportsIntegerVertexAttributes) {
        reject = AnalyticRejectReason::IntegerVertexInputUnsupported;
        rejectMsg = StringView("device lacks integer vertex attribute support");
    } else if (caps.maxVertexBuffers < 2u || caps.maxVertexAttributes < (req.requireRngSeqAttributes ? 10u : 8u)) {
        reject = AnalyticRejectReason::VertexBufferOrAttrLimitExceeded;
        rejectMsg = StringView("device lacks dual-stream vertex slots or 10 vertex attributes");
    } else if (caps.maxUniformBufferBindingSize < kAnalyticFrameUniformBytes) {
        reject = AnalyticRejectReason::UniformBlockBudgetExceeded;
        rejectMsg = StringView("device uniform buffer binding size below 128 B analytic block");
    } else if (req.vertexLayout != nullptr) {
        const AnalyticLayoutDiagnostic layoutDiag =
            ValidateAnalyticDualStreamLayout(*req.vertexLayout, req.requireRngSeqAttributes);
        if (!layoutDiag.valid) {
            reject = layoutDiag.reason;
            rejectLoc = layoutDiag.location;
            rejectMsg = layoutDiag.detail;
            isContentOrLayoutError = true;
        }
    }

    if (reject == AnalyticRejectReason::None) {
        const uint32_t needVsTex = req.requiresCurveTexture ? req.requiredVsTextureUnits : 0u;
        const uint32_t needFsTex = req.requiredFsTextureUnits;
        const uint32_t needCombined = needVsTex + needFsTex;
        if (req.requiresCurveTexture && !req.hasValidCurveSlotBinding) {
            reject = AnalyticRejectReason::MissingCurveSlot;
            rejectMsg = StringView("missing analytic curve texture or sampler binding at group 1 binding 2/3");
            isContentOrLayoutError = true;
        } else if (needVsTex > caps.maxVertexTextureUnits) {
            reject = AnalyticRejectReason::MissingVertexTextureUnits;
            rejectMsg = StringView("insufficient vertex shader texture units for analytic curve page");
        } else if (needFsTex > caps.maxFragmentTextureUnits) {
            reject = AnalyticRejectReason::MissingFragmentTextureUnits;
            rejectMsg = StringView("insufficient fragment shader texture units");
        } else if (needCombined > caps.maxCombinedTextureUnits) {
            reject = AnalyticRejectReason::MissingCombinedTextureUnits;
            rejectMsg = StringView("insufficient combined texture units across VS and FS");
        } else if (req.requiresCurveTexture && (!caps.r32FloatSampleable || !caps.r32FloatCopyDst)) {
            reject = AnalyticRejectReason::R32FloatNotSampleable;
            rejectMsg = StringView("R32Float curve texture not uploadable and sampleable");
        } else if (req.requiresCurveTexture &&
                   (req.curveTableWidth > caps.maxTextureDimension2D ||
                    req.curveTableHeight > caps.maxTextureDimension2D || req.curveTableWidth == 0u ||
                    req.curveTableHeight == 0u)) {
            reject = AnalyticRejectReason::CurveTextureDimensionExceeded;
            rejectMsg = StringView("curve texture dimensions exceed device 2D texture limit");
        }
    }

    if (reject == AnalyticRejectReason::None) {
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::AnalyticGpu;
        res.errorCode = ErrorCode::Ok;
        res.diagnostic = CapabilityDiagnosticCode::Ok;
        res.reasonText = StringView("Analytic GPU vertex evaluation selected");
        return res;
    }

    res.firstRejectReason = reject;
    res.detailLocation = rejectLoc;
    res.reasonText = rejectMsg;

    // If Analytic was rejected for non-content reasons (e.g. stateful module or missing VS curve support)
    // and an equivalent Compute GPU path is verified & available, route to ComputeGpu in both Auto and ForceGpu.
    if (!isContentOrLayoutError && req.hasEquivalentComputePath) {
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::ComputeGpu;
        res.errorCode = ErrorCode::Ok;
        res.diagnostic = CapabilityDiagnosticCode::Ok;
        return res;
    }

    if (req.requestedMode == SimMode::ForceGpu) {
        res.ok = false;
        res.resolvedPath = AnalyticResolvedPath::Rejected;
        res.errorCode = isContentOrLayoutError ? ErrorCode::InvalidArgument : ErrorCode::UnsupportedPlatform;
        res.diagnostic = isContentOrLayoutError ? CapabilityDiagnosticCode::InvalidConfig
                                                : CapabilityDiagnosticCode::UnsupportedCapability;
        return res;
    }

    // Auto mode: fall back to CPU only when an equivalent CPU path exists and config itself is not invalid.
    if (req.hasEquivalentCpuPath &&
        reject != AnalyticRejectReason::FlipbookConfigInvalid &&
        reject != AnalyticRejectReason::StretchConfigInvalid) {
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::Cpu;
        res.errorCode = ErrorCode::Ok;
        res.diagnostic = CapabilityDiagnosticCode::FallbackToCpu;
        return res;
    }

    res.ok = false;
    res.resolvedPath = AnalyticResolvedPath::Rejected;
    res.errorCode = isContentOrLayoutError ? ErrorCode::InvalidArgument : ErrorCode::UnsupportedPlatform;
    res.diagnostic = isContentOrLayoutError ? CapabilityDiagnosticCode::InvalidConfig
                                            : CapabilityDiagnosticCode::UnsupportedCapability;
    return res;
}

} // namespace nova::vfx::analytic
